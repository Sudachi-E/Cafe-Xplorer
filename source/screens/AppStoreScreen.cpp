#include "AppStoreScreen.hpp"
#include "../Gfx.hpp"
#include "../audio/Sfx.hpp"
#include "../filemanager/FileManager.h"
#include "../utils/archive/ArchiveExtractor.hpp"
#include "../utils/config/HomebrewReturn.hpp"
#include "../utils/network/HttpNet.hpp"
#include "../utils/ui/Keyboard.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdint>

#include <coreinit/thread.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <whb/log.h>

#include <SDL_image.h>

#include <rpxloader/rpxloader.h>

#include <map>
#include <mutex>
#include <set>
#include <vector>

namespace {

constexpr const char *kSdReal         = "fs:/vol/external01";
constexpr const char *kSdDisplay      = "/fs/vol/external01";
constexpr const char *kTempZipReal    = "fs:/vol/external01/store-download.zip";
constexpr const char *kTempZipDisplay = "/fs/vol/external01/store-download.zip";

constexpr const char *kIconDirPath = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/store-icons";
constexpr const char *kInstalledDirReal = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/store-installed";

int gLeaveHintX = 0;
int gLeaveHintW = 0;

constexpr const char *kViewerHint = "Left/Right: Next  B: Back";

uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Info" || label == "Choose" || label == "Install"
        || label == "Select") {
        return Input::BUTTON_A;
    }
    if (label == "Options") return Input::BUTTON_X;
    if (label == "Changelog") return Input::BUTTON_Y;
    if (label == "Retry" || label == "Clear") return Input::BUTTON_Y;
    if (label == "Back" || label == "Close") return Input::BUTTON_B;
    if (label == "Actions") return Input::BUTTON_RIGHT;
    if (label == "Text") return Input::BUTTON_LEFT;
    return 0;
}

const char *kFilterNames[] = {"All", "Games", "Emulators", "Tools",
                              "Advanced", "Aroma", "Legacy", "Misc"};
const char *kSortNames[]   = {"Updated", "Alphabetical", "Size", "Downloads"};
const char *kOrderNames[]  = {"Descending", "Ascending"};

struct ThreadSlot {
    OSThread thread;
    alignas(16) uint8_t stack[128 * 1024];
};

bool StartWorkerThread(OSThreadEntryPointFn entry, int arg) {
    static ThreadSlot slots[2];
    static int        next = 0;

    ThreadSlot &slot = slots[next];
    next = (next + 1) % 2;

    if (!OSCreateThread(&slot.thread, entry, arg, nullptr, slot.stack + sizeof(slot.stack),
                        sizeof(slot.stack), 16, OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[store] could not start a worker thread");
        return false;
    }
    OSResumeThread(&slot.thread);
    return true;
}

struct PictureTask {
    std::string key;
    std::string url;
};

struct PictureFetch {
    std::mutex               lock;
    std::vector<PictureTask> queue;
    std::set<std::string>    queued;
    std::set<std::string>    failed;
    bool                     running = false;
};

PictureFetch sPictureFetch;

bool PictureFileExists(const std::string &path) {
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    std::fclose(file);
    return true;
}

std::string PicturePath(const std::string &key) {
    return std::string(kIconDirPath) + "/" + key + ".png";
}

struct ConfirmBox {
    int x;
    int y;
    int w;
    int h;
    int noX;
    int yesX;
    int buttonY;
    int buttonW;
    int buttonH;
};

ConfirmBox UninstallConfirmBox() {
    ConfirmBox box{};
    box.w       = 900;
    box.h       = 340;
    box.x       = (static_cast<int>(Gfx::SCREEN_WIDTH) - box.w) / 2;
    box.y       = (static_cast<int>(Gfx::SCREEN_HEIGHT) - box.h) / 2;
    box.buttonW = 300;
    box.buttonH = 76;
    box.buttonY = box.y + box.h - box.buttonH - 40;
    box.noX     = box.x + 80;
    box.yesX    = box.x + box.w - 80 - box.buttonW;
    return box;
}

bool InsideBox(int x, int y, int w, int h, int pointX, int pointY) {
    return pointX >= x && pointX < x + w && pointY >= y && pointY < y + h;
}

std::string TrimSpace(const std::string &text) {
    size_t start = 0;
    size_t end   = text.size();
    while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r'
                           || text[start] == '\n')) {
        start++;
    }
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t'
                           || text[end - 1] == '\n' || text[end - 1] == '\r')) {
        end--;
    }
    return text.substr(start, end - start);
}

std::string SafePackageFile(const std::string &packageName, const char *extension) {
    std::string safe;
    for (const char c : packageName) {
        const unsigned char value = static_cast<unsigned char>(c);
        if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
            || (value >= '0' && value <= '9') || value == '-' || value == '_') {
            safe.push_back(c);
        }
    }
    if (safe.empty()) {
        safe = "unknown";
    }
    return std::string(kInstalledDirReal) + "/" + safe + extension;
}

std::string InstalledRecordPath(const std::string &packageName) {
    return SafePackageFile(packageName, ".txt");
}

std::string InstalledManifestPath(const std::string &packageName) {
    return SafePackageFile(packageName, ".files");
}

// Reads the list of files that were unpacked for one package.
std::vector<std::string> ReadInstalledManifest(const std::string &packageName) {
    std::vector<std::string> files;
    FILE *file = std::fopen(InstalledManifestPath(packageName).c_str(), "rb");
    if (!file) {
        return files;
    }

    std::string text;
    char buffer[1024];
    size_t count = 0;
    while (text.size() < 1024 * 1024
           && (count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, count);
    }
    std::fclose(file);

    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string line = TrimSpace(text.substr(start, end - start));
        if (line.rfind("wiiu/", 0) == 0 && line.find("..") == std::string::npos) {
            files.push_back(line);
        }
        start = end + 1;
    }
    return files;
}

void WriteInstalledManifest(const std::string &packageName,
                            const std::vector<std::string> &files) {
    mkdir(kInstalledDirReal, 0777);
    FILE *file = std::fopen(InstalledManifestPath(packageName).c_str(), "wb");
    if (!file) {
        WHBLogPrintf("[store] could not save the file list of %s", packageName.c_str());
        return;
    }
    for (const std::string &path : files) {
        std::fwrite(path.c_str(), 1, path.size(), file);
        std::fputc('\n', file);
    }
    std::fclose(file);
}

void RemoveInstalledManifest(const std::string &packageName) {
    std::remove(InstalledManifestPath(packageName).c_str());
}

std::string ReadInstalledVersion(const std::string &packageName) {
    FILE *file = std::fopen(InstalledRecordPath(packageName).c_str(), "rb");
    if (!file) {
        return std::string();
    }
    char    buffer[128] = {0};
    const size_t count = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    std::fclose(file);
    buffer[count] = '\0';
    return TrimSpace(buffer);
}

void WriteInstalledVersion(const std::string &packageName, const std::string &version) {
    mkdir(kInstalledDirReal, 0777);
    FILE *file = std::fopen(InstalledRecordPath(packageName).c_str(), "wb");
    if (!file) {
        WHBLogPrintf("[store] could not save the version of %s", packageName.c_str());
        return;
    }
    std::fwrite(version.c_str(), 1, version.size(), file);
    std::fclose(file);
}

void RemoveInstalledVersion(const std::string &packageName) {
    std::remove(InstalledRecordPath(packageName).c_str());
}

std::string OfficialPackageDir(const std::string &packageName) {
    if (packageName.empty() || packageName == "." || packageName == ".."
        || packageName.find('/') != std::string::npos
        || packageName.find('\\') != std::string::npos
        || packageName.find("..") != std::string::npos) {
        return std::string();
    }
    return std::string(kSdReal) + "/wiiu/apps/appstore/.get/packages/" + packageName;
}

std::string JsonInfoVersion(const std::string &text) {
    const std::string key = "\"version\"";
    size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string::npos) {
        size_t i = pos + key.size();
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'
                                   || text[i] == '\n')) {
            i++;
        }
        if (i >= text.size() || text[i] != ':') {
            pos += key.size();
            continue;
        }
        i++;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'
                                   || text[i] == '\n')) {
            i++;
        }
        if (i >= text.size() || text[i] != '"') {
            pos += key.size();
            continue;
        }
        std::string value;
        for (i++; i < text.size(); i++) {
            const char c = text[i];
            if (c == '"') {
                return value;
            }
            if (c == '\\' && i + 1 < text.size()) {
                i++;
                const char e = text[i];
                if (e == 'n') value.push_back('\n');
                else if (e == 'r') value.push_back('\r');
                else if (e == 't') value.push_back('\t');
                else value.push_back(e);
            } else {
                value.push_back(c);
            }
        }
        return std::string();
    }
    return std::string();
}

std::string ReadInstalledInfoVersion(const std::string &packageName) {
    const std::string dir = OfficialPackageDir(packageName);
    if (dir.empty()) {
        return std::string();
    }
    FILE *file = std::fopen((dir + "/info.json").c_str(), "rb");
    if (!file) {
        return std::string();
    }
    std::string text;
    char        buffer[1024];
    size_t      count = 0;
    while (text.size() < 64 * 1024
           && (count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        text.append(buffer, count);
    }
    std::fclose(file);
    return TrimSpace(JsonInfoVersion(text));
}

void RemoveOfficialPackageInfo(const std::string &packageName) {
    const std::string dir = OfficialPackageDir(packageName);
    if (dir.empty()) {
        return;
    }
    std::remove((dir + "/info.json").c_str());
    std::remove((dir + "/manifest.install").c_str());
    rmdir(dir.c_str());
}

bool HasChangelogText(const std::string &text) {
    const std::string trimmed = TrimSpace(text);
    if (trimmed.empty()) {
        return false;
    }
    std::string lower = trimmed;
    for (char &c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return lower != "n/a" && lower != "none";
}

struct ChangelogBox {
    int x;
    int y;
    int w;
    int h;
    int textX;
    int textY;
    int textW;
    int textH;
    int lineH;
};

ChangelogBox ChangelogModalBox() {
    ChangelogBox box{};
    box.w     = 1000;
    box.h     = 560;
    box.x     = (static_cast<int>(Gfx::SCREEN_WIDTH) - box.w) / 2;
    box.y     = (static_cast<int>(Gfx::SCREEN_HEIGHT) - box.h) / 2;
    box.textX = box.x + 56;
    box.textY = box.y + 124;
    box.textW = box.w - 112 - 24;
    box.textH = box.h - 124 - 76;
    box.lineH = 36;
    return box;
}

constexpr SDL_Color kUninstallFill = {0x7a, 0x2e, 0x2a, 0xff};

}

struct AppStoreScreen::LoadJob {
    std::atomic<int>            stage{0};
    std::vector<store::Package> packages;
    std::string                 error;
};

struct AppStoreScreen::ScanJob {
    std::atomic<int>            stage{0};
    std::vector<store::Package> packages;
    std::vector<uint8_t>        installed;
    std::vector<uint8_t>        update;
};

struct AppStoreScreen::InstallJob {
    std::atomic<int>      stage{0};
    std::atomic<int>      phase{0};
    std::atomic<uint32_t> done{0};
    std::atomic<uint32_t> total{0};
    std::string           title;
    std::string           name;
    std::string           version;
    std::string           zipUrl;
    bool                  update = false;
    std::string           error;
};

namespace {

std::shared_ptr<AppStoreScreen::LoadJob> sPrefetchJob;
std::vector<store::Package>              sPrefetchList;
bool                                     sPrefetchReady   = false;
bool                                     sPrefetchStarted = false;
std::string                              sPrefetchError;

constexpr uint32_t kListMaxAgeMs = 10 * 60 * 1000;
uint32_t           sPrefetchTime = 0;

std::vector<uint8_t> sPrefetchInstalled;
std::vector<uint8_t> sPrefetchUpdate;
size_t               sInstalledScan     = 0;
bool                 sInstalledScanDone = true;
uint32_t             sInstalledScanVersion = 0;
std::shared_ptr<AppStoreScreen::ScanJob> sScanJob;

AppStoreScreen::InstallJob *sProgressJob = nullptr;

template <typename Job>
std::shared_ptr<Job> TakeJob(int arg) {
    auto *holder = reinterpret_cast<std::shared_ptr<Job> *>(static_cast<intptr_t>(arg));
    if (!holder) {
        return {};
    }
    std::shared_ptr<Job> job = *holder;
    delete holder;
    return job;
}

}

void AppStoreScreen::DownloadProgress(long long done, long long total) {
    if (!sProgressJob) {
        return;
    }
    const auto capped = [](long long value) {
        if (value <= 0) {
            return static_cast<uint32_t>(0);
        }
        constexpr long long kMax = 0xFFFFFFFFll;
        return static_cast<uint32_t>(value > kMax ? kMax : value);
    };
    sProgressJob->done = capped(done);

    if (total > 0) {
        sProgressJob->total = capped(total);
    }
}

int AppStoreScreen::ImageThread(int, const char *[]) {
    for (;;) {
        PictureTask task;
        {
            std::lock_guard<std::mutex> guard(sPictureFetch.lock);
            if (sPictureFetch.queue.empty()) {
                sPictureFetch.running = false;
                return 0;
            }
            task = sPictureFetch.queue.front();
            sPictureFetch.queue.erase(sPictureFetch.queue.begin());
            sPictureFetch.queued.erase(task.key);
        }

        const std::string path = PicturePath(task.key);
        if (PictureFileExists(path)) {
            continue;
        }

        const std::string part = path + ".part";
        std::string error;
        if (net::Download(task.url, 0, part, error, nullptr, nullptr)) {
            std::remove(path.c_str());
            if (std::rename(part.c_str(), path.c_str()) != 0) {
                std::remove(part.c_str());
                WHBLogPrintf("[store] picture %s: could not be moved into place",
                             task.key.c_str());
            }
        } else {
            std::remove(part.c_str());
            WHBLogPrintf("[store] picture %s: %s", task.key.c_str(), error.c_str());
            std::lock_guard<std::mutex> guard(sPictureFetch.lock);
            sPictureFetch.failed.insert(task.key);
        }
    }
}

void AppStoreScreen::AskPicture(const std::string &key, const std::string &url) {
    const uint32_t now  = SDL_GetTicks();
    auto           wait = mPictureAsk.find(key);
    if (wait != mPictureAsk.end() && now < wait->second) {
        return;
    }
    mPictureAsk[key] = now + 500;
    RequestPicture(key, url, true);
}

void AppStoreScreen::RequestPicture(const std::string &key, const std::string &url, bool urgent) {
    if (key.empty() || url.empty() || key.find('/') != std::string::npos
        || key.find('\\') != std::string::npos) {
        return;
    }
    if (PictureFileExists(PicturePath(key))) {
        return;
    }

    {
        std::lock_guard<std::mutex> guard(sPictureFetch.lock);
        if (sPictureFetch.failed.count(key) != 0) {
            return;
        }

        auto waiting = sPictureFetch.queued.find(key);
        if (waiting != sPictureFetch.queued.end()) {
            if (!urgent) {
                return;
            }

            sPictureFetch.queue.erase(
                std::remove_if(sPictureFetch.queue.begin(), sPictureFetch.queue.end(),
                               [&key](const PictureTask &task) { return task.key == key; }),
                sPictureFetch.queue.end());
            sPictureFetch.queue.insert(sPictureFetch.queue.begin(), PictureTask{key, url});
            return;
        }

        if (urgent) {
            sPictureFetch.queue.insert(sPictureFetch.queue.begin(), PictureTask{key, url});
        } else {
            sPictureFetch.queue.push_back(PictureTask{key, url});
        }
        sPictureFetch.queued.insert(key);

        if (sPictureFetch.running) {
            return;
        }
        sPictureFetch.running = true;
    }

    static OSThread thread;
    static uint8_t  stack[128 * 1024];
    if (!OSCreateThread(&thread, &AppStoreScreen::ImageThread, 0, nullptr, stack + sizeof(stack),
                        sizeof(stack), 16, OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[store] could not start the picture thread");
        std::lock_guard<std::mutex> guard(sPictureFetch.lock);
        sPictureFetch.running = false;
        sPictureFetch.queue.clear();
        sPictureFetch.queued.clear();
        return;
    }
    OSResumeThread(&thread);
}

void AppStoreScreen::StartImageFetch() {
    mkdir(kIconDirPath, 0777);

    const size_t page  = static_cast<size_t>(ROWS * COLS);
    const size_t limit = page * 2;
    for (size_t position = 0; position < mVisible.size() && position < limit; position++) {
        const size_t index = mVisible[position];
        if (index >= mPackages.size()) {
            continue;
        }
        const store::Package &package = mPackages[index];
        RequestPicture("icon-" + package.name, store::IconUrl(package), position < page);
        if (ShotCount(package) > 0) {
            RequestPicture("shot-" + package.name + "-1", store::ScreenUrl(package, 1), false);
        }
    }
}

SDL_Texture *AppStoreScreen::PictureTexture(const std::string &key) {
    auto found = mPictures.find(key);
    if (found != mPictures.end()) {
        return found->second;
    }

    const uint32_t now = SDL_GetTicks();
    auto           wait = mPictureRetry.find(key);
    if (wait != mPictureRetry.end() && now < wait->second) {
        return nullptr;
    }
    mPictureRetry[key] = now + 500;

    static const bool sImageReady = (IMG_Init(IMG_INIT_PNG) & IMG_INIT_PNG) != 0;
    if (!sImageReady) {
        return nullptr;
    }
    SDL_Surface *surface = IMG_Load(PicturePath(key).c_str());
    if (!surface) {
        return nullptr;
    }
    const int    width   = surface->w;
    const int    height  = surface->h;
    SDL_Texture *texture = SDL_CreateTextureFromSurface(Gfx::GetRenderer(), surface);
    SDL_FreeSurface(surface);
    if (!texture) {
        return nullptr;
    }

    mPictures[key] = texture;
    mPictureOrder.push_back(key);
    mPictureBytes += static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    TrimPictures();
    return texture;
}

void AppStoreScreen::TrimPictures() {

    constexpr size_t kMaxBytes = 96u * 1024u * 1024u;

    while (mPictureBytes > kMaxBytes && !mPictureOrder.empty()) {
        const std::string key = mPictureOrder.front();
        mPictureOrder.erase(mPictureOrder.begin());

        auto found = mPictures.find(key);
        if (found == mPictures.end()) {
            continue;
        }

        int width  = 0;
        int height = 0;
        SDL_QueryTexture(found->second, nullptr, nullptr, &width, &height);
        SDL_DestroyTexture(found->second);
        mPictures.erase(found);
        mPictureRetry.erase(key);

        const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
        mPictureBytes = (mPictureBytes > bytes) ? (mPictureBytes - bytes) : 0;
    }
}

void AppStoreScreen::DrawPicture(int x, int y, int width, int height, const std::string &key,
                                 const std::string &url, bool crop) {

    SDL_Texture *texture = PictureTexture(key);
    if (!texture) {
        AskPicture(key, url);
        Gfx::DrawRectRounded(x, y, width, height, 12, Gfx::COLOR_ALT_BACKGROUND);
        return;
    }

    int sourceW = 0;
    int sourceH = 0;
    if (SDL_QueryTexture(texture, nullptr, nullptr, &sourceW, &sourceH) != 0 || sourceW <= 0
        || sourceH <= 0) {
        return;
    }

    SDL_Rect source{0, 0, sourceW, sourceH};
    SDL_Rect target{x, y, width, height};

    const float boxRatio   = static_cast<float>(width) / static_cast<float>(height);
    const float imageRatio = static_cast<float>(sourceW) / static_cast<float>(sourceH);

    if (crop) {

        if (imageRatio > boxRatio) {
            source.w = static_cast<int>(sourceH * boxRatio);
            source.x = (sourceW - source.w) / 2;
        } else {
            source.h = static_cast<int>(sourceW / boxRatio);
            source.y = (sourceH - source.h) / 2;
        }
    } else {

        const float scale = std::min(static_cast<float>(width) / sourceW,
                                     static_cast<float>(height) / sourceH);
        target.w = static_cast<int>(sourceW * scale);
        target.h = static_cast<int>(sourceH * scale);
        target.x = x + (width - target.w) / 2;
        target.y = y + (height - target.h) / 2;
    }

    SDL_RenderCopy(Gfx::GetRenderer(), texture, &source, &target);
}

void AppStoreScreen::DrawIcon(int x, int y, int size, const store::Package &package) {
    Gfx::DrawRectRounded(x, y, size, size, 16, Gfx::COLOR_ALT_BACKGROUND);

    const std::string key = "icon-" + package.name;
    if (!PictureTexture(key)) {
        AskPicture(key, store::IconUrl(package));
        Gfx::Print(x + size / 2, y + size / 2, (size > 200) ? 110 : 84, Gfx::COLOR_TEXT,
                   FirstGlyph(package.title), Gfx::ALIGN_CENTER);
        return;
    }

    DrawPicture(x, y, size, size, key, store::IconUrl(package), false);
}

int AppStoreScreen::LoadThread(int arg, const char *[]) {
    std::shared_ptr<LoadJob> job = TakeJob<LoadJob>(arg);
    if (!job) {
        return 0;
    }

    net::Start();
    for (int waited = 0; waited < 150 && !net::Connected(); waited++) {
        usleep(100 * 1000);
    }
    if (!net::Connected()) {
        job->error = "The console is not connected to the internet.";
        job->stage = 2;
        return 0;
    }

    std::string body;
    std::string error;
    if (!net::Get(store::kRepoUrl, nullptr, body, error, 60)) {
        job->error = error.empty() ? "The app list could not be downloaded." : error;
        job->stage = 2;
        return 0;
    }

    std::vector<store::Package> packages;
    if (!store::ParseRepo(body, packages, error)) {
        job->error = error.empty() ? "The app list could not be read." : error;
        job->stage = 2;
        return 0;
    }

    job->packages = std::move(packages);
    job->stage = 1;
    return 0;
}

int AppStoreScreen::InstallThread(int arg, const char *[]) {
    std::shared_ptr<InstallJob> job = TakeJob<InstallJob>(arg);
    if (!job) {
        return 0;
    }

    std::remove(kTempZipReal);

    std::string error;
    job->phase = 0;
    if (!net::Download(job->zipUrl, 0, kTempZipReal, error, nullptr,
                       &AppStoreScreen::DownloadProgress)) {
        std::remove(kTempZipReal);
        job->error = error.empty() ? "The download failed." : error;
        job->stage = 2;
        return 0;
    }

    job->phase = 1;
    job->done = 0;
    job->total = 0;

    auto progress = [job](const std::string &, uint64_t done, uint64_t total) {
        constexpr uint64_t kMax = 0xFFFFFFFFull;
        job->done  = static_cast<uint32_t>(done  > kMax ? kMax : done);
        job->total = static_cast<uint32_t>(total > kMax ? kMax : total);
    };

    auto filter = [](const std::string &name) { return name.rfind("wiiu/", 0) == 0; };

    std::vector<ArchiveExtractor::Entry> entries;
    std::string listError;
    const bool listed = ArchiveExtractor::List(kTempZipDisplay, entries, listError);

    std::string extractError;
    const bool extracted = ArchiveExtractor::Extract(kTempZipDisplay, kSdDisplay, progress,
                                                     extractError, filter);
    std::remove(kTempZipReal);

    if (!extracted) {
        job->error = extractError.empty() ? "The package could not be unpacked." : extractError;
        job->stage = 2;
        return 0;
    }

    if (listed) {
        std::vector<std::string> manifest;
        for (const auto &entry : entries) {
            if (entry.isDirectory) {
                continue;
            }
            std::string path = entry.path;
            std::replace(path.begin(), path.end(), '\\', '/');
            while (!path.empty() && path.front() == '/') {
                path.erase(path.begin());
            }
            if (path.rfind("wiiu/", 0) != 0 || path.find("..") != std::string::npos) {
                continue;
            }
            manifest.push_back(path);
        }
        WriteInstalledManifest(job->name, manifest);
    } else {
        WHBLogPrintf("[store] could not list the files of %s: %s", job->name.c_str(),
                     listError.c_str());
    }

    WriteInstalledVersion(job->name, job->version);

    job->stage = 1;
    return 0;
}

AppStoreScreen::AppStoreScreen()
    : mPictureBytes(0),
      mTouchTracking(false), mHintTapSent(false), mTouchScrolling(false), mTouchStartY(0),
      mTouchLastY(0),
      mTouchAccum(0), mTouchTapIndex(0), mTouchTapShot(0),
      mPointerValid(false), mPointerX(0), mPointerY(0), mPointerArrow(0),
      mViewerOpen(false), mViewerShot(1),
      mView(View::Grid), mOptionsOpen(false), mOptionRow(OPT_FILTER),
      mFilter(FILTER_ALL), mSort(SORT_UPDATED), mOrder(ORDER_DESCENDING),
      mSelected(0), mScroll(0), mDetail(0),
      mDetailScroll(0), mDetailScrollMax(0), mDetailColumn(0), mDetailButton(1),
      mShouldClose(false),
      mListTime(0), mInstalledVersion(0), mWaitingScan(false),
      mInstalledSomething(false), mStatusUntil(0),
      mShowChangelog(false), mChangelogScroll(0), mChangelogScrollMax(0),
      mShowInstallError(false),
      mShowUninstallConfirm(false), mUninstallConfirmSel(0),
      mLastTick(0), mHoldTimer(0.0f), mRepeatAccum(0.0f),
      mPointerHint(-1), mPointerHintButton(0) {
    IMG_Init(IMG_INIT_PNG);

    // The list of apps came in at startup, so the store opens at once.
    PollPrefetch();
    if (sPrefetchReady) {
        mPackages = sPrefetchList;
        mInstalledVersion = sInstalledScanVersion;
        mListTime = sPrefetchTime;
        if (sInstalledScanDone && sPrefetchInstalled.size() == mPackages.size()
            && sPrefetchUpdate.size() == mPackages.size()) {
            mInstalled = sPrefetchInstalled;
            mUpdate    = sPrefetchUpdate;
            mWaitingScan = false;
            RebuildVisible();
            StartImageFetch();
        } else {
            mInstalled.assign(mPackages.size(), 0);
            mUpdate.assign(mPackages.size(), 0);
            mWaitingScan = true;
        }
    } else if (sPrefetchJob) {
        mLoad = sPrefetchJob;
    } else {
        BeginLoad();
    }
}

AppStoreScreen::~AppStoreScreen() {
    for (auto &entry : mPictures) {
        SDL_DestroyTexture(entry.second);
    }
    mPictures.clear();
    mPictureOrder.clear();
    mPictureRetry.clear();
    mPictureBytes = 0;
}

std::string AppStoreScreen::SizeText(long long bytes) {
    if (bytes <= 0) {
        return std::string("-");
    }
    char buffer[32] = {0};
    if (bytes < 1024 * 1024) {
        std::snprintf(buffer, sizeof(buffer), "%lld KB", bytes / 1024);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1f MB", bytes / (1024.0 * 1024.0));
    }
    return buffer;
}

std::string AppStoreScreen::CountText(long long count) {
    if (count <= 0) {
        return std::string("-");
    }
    char buffer[32] = {0};
    if (count < 1000) {
        std::snprintf(buffer, sizeof(buffer), "%lld", count);
    } else if (count < 1000000) {
        std::snprintf(buffer, sizeof(buffer), "%.1fK", count / 1000.0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.1fM", count / 1000000.0);
    }
    return buffer;
}

std::string AppStoreScreen::FirstGlyph(const std::string &text) {
    if (text.empty()) {
        return std::string("?");
    }

    size_t length = 1;
    const unsigned char lead = static_cast<unsigned char>(text[0]);
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
    }
    if (length > text.size()) {
        length = text.size();
    }
    std::string glyph = text.substr(0, length);
    if (glyph.front() >= 'a' && glyph.front() <= 'z') {
        glyph.front() = static_cast<char>(glyph.front() - 'a' + 'A');
    }
    return glyph;
}

bool AppStoreScreen::MatchesFilter(const store::Package &package, int filter) {
    if (filter == FILTER_ALL) {
        return true;
    }
    const std::string &category = package.category;
    switch (filter) {
        case FILTER_GAMES:      return category == "game";
        case FILTER_EMULATORS:  return category == "emu";
        case FILTER_TOOLS:      return category == "tool";
        case FILTER_ADVANCED:   return category == "advanced";
        case FILTER_AROMA:      return category == "aroma";
        case FILTER_LEGACY:     return category == "legacy";
        case FILTER_MISC:       return category == "_misc" || category == "concept"
                                       || category.empty();
        default:                return true;
    }
}

bool AppStoreScreen::MatchesQuery(const store::Package &package, const std::string &query) {
    if (query.empty()) {
        return true;
    }

    const auto lower = [](const std::string &text) {
        std::string out = text;
        for (char &c : out) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
    };

    const std::string needle = lower(query);
    return lower(package.title).find(needle) != std::string::npos
        || lower(package.author).find(needle) != std::string::npos
        || lower(package.name).find(needle) != std::string::npos;
}

void AppStoreScreen::OpenSearchKeyboard() {
    mOptionsOpen = false;

    Keyboard::RequestKeyboard(mQuery, "Search apps",
        [this](bool confirmed, const std::string &text) {
            if (!confirmed) {
                return;
            }
            mQuery    = text;
            mSelected = 0;
            mScroll   = 0;
            RebuildVisible();
        });
}

static bool StartFileOf(const store::Package &package, std::string &path) {
    path = package.binary;
    if (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    return path.rfind("wiiu/", 0) == 0 && path.size() > 5;
}

static bool IsAppFileName(const std::string &name) {
    std::string lower;
    lower.reserve(name.size());
    for (const char c : name) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".rpx") == 0)
        || (lower.size() > 5 && lower.compare(lower.size() - 5, 5, ".wuhb") == 0);
}

static std::string SquashAppName(const std::string &text) {
    std::string out;
    for (const char c : text) {
        const unsigned char value = static_cast<unsigned char>(c);
        if (value == '-' || value == ' ' || value == '_' || value == '.') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(value)));
    }
    return out;
}

static const char *FolderAliasOf(const store::Package &package) {
    static const char *const kAliases[][2] = {
        {"SpotifyforWiiU", "spotify-wiiu"},
        {"UfinAWiiUJFClient", "ufin"},
        {"ftpiiu-cbhc", "fpiiu-cbhc"},
    };
    for (const auto &alias : kAliases) {
        if (package.name == alias[0]) {
            return alias[1];
        }
    }
    return nullptr;
}

struct SharedFolderApp {
    const char *package;
    const char *folder;
    const char *const *files;
    size_t fileCount;
};

static const char *const kWupLegacyFiles[] = {
    "meta.xml",
    "icon.png",
    "wup_installer_gx2.elf",
};
static const char *const kWupAromaFiles[] = {
    "wup_installer_gx2.wuhb",
};
static const SharedFolderApp kSharedFolderApps[] = {
    {"wup_installer_gx2", "wup_installer_gx2", kWupLegacyFiles, 3},
    {"wup_installer_gx2_wuhb", "wup_installer_gx2", kWupAromaFiles, 1},
};

static const SharedFolderApp *SharedAppOf(const store::Package &package) {
    for (const auto &app : kSharedFolderApps) {
        if (package.name == app.package) {
            return &app;
        }
    }
    return nullptr;
}

struct InstalledAppEntry {
    std::string                 name;
    bool                        isFile = false;
    const SharedFolderApp      *shared = nullptr;
};

static bool AppNamesMatch(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) {
        return false;
    }
    if (a == b) {
        return true;
    }
    const std::string &shorter = (a.size() < b.size()) ? a : b;
    const std::string &longer  = (a.size() < b.size()) ? b : a;
    return shorter.size() >= 4 && longer.rfind(shorter, 0) == 0;
}

static bool IsSharedDirectory(const std::string &relativeDir) {
    return relativeDir == "wiiu"
        || relativeDir == "wiiu/apps"
        || relativeDir == "wiiu/themes"
        || relativeDir == "wiiu/environments"
        || relativeDir == "wiiu/environments/aroma"
        || relativeDir == "wiiu/environments/aroma/plugins"
        || relativeDir == "wiiu/environments/aroma/modules"
        || relativeDir == "wiiu/environments/aroma/menus";
}

static void RemoveEmptyParents(const std::string &relativeFile) {
    size_t slash = relativeFile.find_last_of('/');
    while (slash != std::string::npos) {
        const std::string dirRel = relativeFile.substr(0, slash);
        if (!IsSharedDirectory(dirRel)) {
            rmdir((std::string(kSdReal) + "/" + dirRel).c_str());
        }
        slash = dirRel.find_last_of('/');
    }
}

static std::vector<std::string> FindLegacyPluginFiles(const store::Package &package) {
    std::vector<std::string> found;
    const std::string wantedName  = SquashAppName(package.name);
    const std::string wantedTitle = SquashAppName(package.title);
    if (wantedName.empty() && wantedTitle.empty()) {
        return found;
    }

    static const char *const kDirs[] = {
        "wiiu/environments/aroma/plugins",
        "wiiu/environments/aroma/modules",
    };
    for (const char *rel : kDirs) {
        const std::string real = std::string(kSdReal) + "/" + rel;
        DIR *dir = opendir(real.c_str());
        if (!dir) {
            continue;
        }
        while (struct dirent *entry = readdir(dir)) {
            const std::string name = entry->d_name;
            if (name == "." || name == "..") {
                continue;
            }
            struct stat info {};
            if (stat((real + "/" + name).c_str(), &info) != 0 || S_ISDIR(info.st_mode)) {
                continue;
            }
            const size_t dot  = name.find_last_of('.');
            const std::string stem = SquashAppName(dot == std::string::npos ? name
                                                                          : name.substr(0, dot));
            if (AppNamesMatch(stem, wantedName) || AppNamesMatch(stem, wantedTitle)) {
                found.push_back(std::string(rel) + "/" + name);
            }
        }
        closedir(dir);
    }
    return found;
}

static InstalledAppEntry FindInstalledApp(const store::Package &package) {
    const std::string prefix = "wiiu/apps/";
    const std::string appsDir = std::string(kSdReal) + "/wiiu/apps";

    InstalledAppEntry result;

    if (const SharedFolderApp *shared = SharedAppOf(package)) {
        const std::string folderPath = appsDir + "/" + shared->folder;
        for (size_t i = 0; i < shared->fileCount; i++) {
            struct stat info {};
            const std::string filePath = folderPath + "/" + shared->files[i];
            if (stat(filePath.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)) {
                result.name   = shared->folder;
                result.shared = shared;
                break;
            }
        }
        return result;
    }

    std::string path;
    if (StartFileOf(package, path) && path.rfind(prefix, 0) == 0) {
        const std::string rest = path.substr(prefix.size());
        const size_t slash = rest.find('/');
        if (slash == std::string::npos) {
            if (!rest.empty()) {
                result.name = rest;
                result.isFile = true;
            }
            return result;
        }
        if (slash > 0) {
            result.name = rest.substr(0, slash);
        }
        return result;
    }

    const auto isFolder = [&appsDir](const std::string &name) {
        struct stat info {};
        const std::string full = appsDir + "/" + name;
        return stat(full.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
    };

    if (const char *alias = FolderAliasOf(package); alias && isFolder(alias)) {
        result.name = alias;
        return result;
    }

    const std::string wantedName = SquashAppName(package.name);
    const std::string wantedTitle = SquashAppName(package.title);
    if (wantedName.empty() && wantedTitle.empty()) {
        return result;
    }

    DIR *dir = opendir(appsDir.c_str());
    if (!dir) {
        return result;
    }

    std::string flat;
    while (struct dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        if (isFolder(name)) {
            const std::string squashed = SquashAppName(name);
            if ((!wantedName.empty() && squashed == wantedName)
                || (!wantedTitle.empty() && squashed == wantedTitle)) {
                result.name = name;
                closedir(dir);
                return result;
            }
        } else if (flat.empty() && IsAppFileName(name)) {
            const size_t dot = name.find_last_of('.');
            const std::string stem = SquashAppName(name.substr(0, dot));
            if ((!wantedName.empty() && stem == wantedName)
                || (!wantedTitle.empty() && stem == wantedTitle)) {
                flat = name;
            }
        }
    }
    closedir(dir);

    if (!flat.empty()) {
        result.name = flat;
        result.isFile = true;
    }
    return result;
}

std::string NormalizeVersion(const std::string &text) {
    std::string out = TrimSpace(text);
    if (out.size() > 1 && (out[0] == 'v' || out[0] == 'V')
        && std::isdigit(static_cast<unsigned char>(out[1]))) {
        out.erase(out.begin());
    }
    for (char &c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return TrimSpace(out);
}

std::string ReadXmlVersion(const std::string &path) {
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return std::string();
    }

    std::string text;
    char        buffer[1024];
    constexpr size_t kMaxBytes = 128 * 1024;
    while (text.size() < kMaxBytes) {
        const size_t count = std::fread(buffer, 1, sizeof(buffer), file);
        if (count == 0) {
            break;
        }
        text.append(buffer, count);
        if (text.find("</version>") != std::string::npos) {
            break;
        }
    }
    std::fclose(file);

    const size_t open = text.find("<version>");
    if (open == std::string::npos) {
        return std::string();
    }
    const size_t start = open + 9;
    const size_t close = text.find("</version>", start);
    if (close == std::string::npos) {
        return std::string();
    }
    return NormalizeVersion(text.substr(start, close - start));
}

std::string ReadInstalledMetaVersion(const store::Package &package) {
    const InstalledAppEntry app = FindInstalledApp(package);
    if (app.name.empty() || app.isFile || app.shared) {
        return std::string();
    }
    const std::string base = std::string(kSdReal) + "/wiiu/apps/" + app.name + "/";
    std::string version = ReadXmlVersion(base + "meta.xml");
    if (version.empty()) {
        version = ReadXmlVersion(base + "app.xml");
    }
    return version;
}

bool AppStoreScreen::HasUpdate(const store::Package &package) {
    const std::string wanted = NormalizeVersion(package.version);
    if (wanted.empty()) {
        return false;
    }

    std::string installed = NormalizeVersion(ReadInstalledInfoVersion(package.name));
    if (installed.empty()) {
        installed = NormalizeVersion(ReadInstalledVersion(package.name));
    }
    if (installed.empty()) {
        installed = ReadInstalledMetaVersion(package);
    }
    if (installed.empty()) {
        return false;
    }
    return installed != wanted;
}

bool AppStoreScreen::IsInstalled(const store::Package &package) {

    const std::vector<std::string> manifest = ReadInstalledManifest(package.name);
    if (!manifest.empty()) {
        for (const std::string &file : manifest) {
            if (FileManager::PathExists(std::string(kSdDisplay) + "/" + file)) {
                return true;
            }
        }
        return false;
    }

    std::string path;
    if (StartFileOf(package, path)) {
        return FileManager::PathExists(std::string(kSdDisplay) + "/" + path);
    }

    const InstalledAppEntry app = FindInstalledApp(package);
    if (app.name.empty()) {
        if (!ReadInstalledVersion(package.name).empty()) {
            for (const std::string &file : FindLegacyPluginFiles(package)) {
                if (FileManager::PathExists(std::string(kSdDisplay) + "/" + file)) {
                    return true;
                }
            }
        }
        return false;
    }
    bool isDirectory = false;
    if (!FileManager::PathExists(std::string(kSdDisplay) + "/wiiu/apps/" + app.name,
                                 &isDirectory)) {
        return false;
    }
    return app.isFile ? !isDirectory : isDirectory;
}

static bool FindStartFile(const std::string &realDir, std::string &found) {
    DIR *dir = opendir(realDir.c_str());
    if (!dir) {
        return false;
    }

    std::string file;
    std::string bundle;
    while (struct dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") {
            continue;
        }

        std::string lower = name;
        for (char &c : lower) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (file.empty() && lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".rpx") == 0) {
            file = name;
        } else if (bundle.empty() && lower.size() > 5
                   && lower.compare(lower.size() - 5, 5, ".wuhb") == 0) {
            bundle = name;
        }
    }
    closedir(dir);

    found = !file.empty() ? file : bundle;
    return !found.empty();
}

static std::map<std::string, std::string> &LaunchFileCache() {
    static std::map<std::string, std::string> cache;
    return cache;
}

static bool LaunchFileOf(const store::Package &package, std::string &path) {
    if (StartFileOf(package, path)) {
        return true;
    }

    auto &cache = LaunchFileCache();
    const std::string key = package.name + "|" + package.binary;
    const auto known = cache.find(key);
    if (known != cache.end()) {
        path = known->second;
        return !path.empty();
    }

    std::string found;
    const InstalledAppEntry app = FindInstalledApp(package);
    if (!app.name.empty()) {
        const std::string base   = "wiiu/apps/" + app.name;
        const std::string real   = std::string(kSdReal) + "/" + base;
        if (app.isFile) {
            found = base;
        } else {
            std::string name;
            if (FindStartFile(real, name)) {
                found = base + "/" + name;
            } else {

                std::string names;
                if (DIR *dir = opendir(real.c_str())) {
                    int count = 0;
                    while (struct dirent *entry = readdir(dir)) {
                        const std::string name = entry->d_name;
                        if (name == "." || name == "..") {
                            continue;
                        }
                        if (count > 0) {
                            names += ", ";
                        }
                        names += name;
                        if (++count >= 8) {
                            names += ", ...";
                            break;
                        }
                    }
                    closedir(dir);
                }
                WHBLogPrintf("[store] no start file: %s has [%s]", base.c_str(), names.c_str());
            }
        }
    }

    cache[key] = found;
    path = found;
    return !found.empty();
}

int AppStoreScreen::CompareNoCase(const std::string &a, const std::string &b) {
    const size_t count = std::min(a.size(), b.size());
    for (size_t i = 0; i < count; i++) {
        const unsigned char ca = static_cast<unsigned char>(std::tolower(a[i]));
        const unsigned char cb = static_cast<unsigned char>(std::tolower(b[i]));
        if (ca != cb) {
            return (ca < cb) ? -1 : 1;
        }
    }
    if (a.size() == b.size()) {
        return 0;
    }
    return (a.size() < b.size()) ? -1 : 1;
}

static std::string UnescapeStoreText(const std::string &text) {
    std::string out;
    out.reserve(text.size());

    for (size_t i = 0; i < text.size(); i++) {
        const char c = text[i];
        if (c != '\\' || i + 1 >= text.size()) {
            out.push_back((c == '\t' || c == '\r') ? ' ' : c);
            continue;
        }

        const char next = text[i + 1];
        if (next == 'n' || next == 'r') {

            if (next == 'r' && i + 3 < text.size() && text[i + 2] == '\\'
                && text[i + 3] == 'n') {
                i += 2;
            }
            out.push_back('\n');
            i += 1;
        } else if (next == 't') {
            out.push_back(' ');
            i += 1;
        } else if (next == '"' || next == '\\' || next == '/') {
            out.push_back(next);
            i += 1;
        } else {
            out.push_back(c);
        }
    }

    return out;
}

std::vector<std::string> AppStoreScreen::WrapText(const std::string &rawText, int size,
                                                  int maxWidth) {
    std::vector<std::string> lines;
    if (rawText.empty() || maxWidth <= 0) {
        return lines;
    }

    const std::string text = UnescapeStoreText(rawText);

    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string paragraph = text.substr(start, end - start);

        const bool paragraphEmpty = paragraph.find_first_not_of(" \t\r") == std::string::npos;
        if (paragraphEmpty) {
            if (!lines.empty() && !lines.back().empty()) {
                lines.push_back(std::string());
            }
            if (end == text.size()) {
                break;
            }
            start = end + 1;
            continue;
        }

        std::string current;
        size_t pos = 0;
        while (pos < paragraph.size()) {
            size_t space = paragraph.find(' ', pos);
            if (space == std::string::npos) {
                space = paragraph.size();
            }
            const std::string word = paragraph.substr(pos, space - pos);
            pos = space + 1;
            if (word.empty()) {
                continue;
            }
            const std::string candidate = current.empty() ? word : current + " " + word;
            if (!current.empty() && Gfx::GetTextWidth(size, candidate) > maxWidth) {
                lines.push_back(current);
                current = word;
            } else {
                current = candidate;
            }
        }
        if (!current.empty()) {
            lines.push_back(current);
        }
        if (end == text.size()) {
            break;
        }
        start = end + 1;
    }

    return lines;
}

size_t AppStoreScreen::CurrentPackageIndex() const {
    const size_t position = (mView == View::Detail) ? mDetail : mSelected;
    if (position >= mVisible.size()) {
        return mPackages.size();
    }
    return mVisible[position];
}

const store::Package *AppStoreScreen::CurrentPackage() const {
    const size_t index = CurrentPackageIndex();
    if (index >= mPackages.size()) {
        return nullptr;
    }
    return &mPackages[index];
}

bool AppStoreScreen::CurrentInstalled() const {
    const size_t index = CurrentPackageIndex();
    if (index >= mInstalled.size()) {
        return false;
    }
    return mInstalled[index] != 0;
}

bool AppStoreScreen::CurrentUpdateAvailable() const {
    const size_t index = CurrentPackageIndex();
    if (index >= mUpdate.size()) {
        return false;
    }
    return mUpdate[index] != 0;
}

static bool SamePackageList(const std::vector<store::Package> &a,
                           const std::vector<store::Package> &b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].name != b[i].name || a[i].version != b[i].version) {
            return false;
        }
    }
    return true;
}

void AppStoreScreen::RefreshInstalled() {
    if (sPrefetchReady && SamePackageList(mPackages, sPrefetchList)
        && sPrefetchInstalled.size() == mPackages.size()
        && sPrefetchUpdate.size() == mPackages.size()) {
        if (!sInstalledScanDone) {
            mInstalled.assign(mPackages.size(), 0);
            mUpdate.assign(mPackages.size(), 0);
            mInstalledVersion = sInstalledScanVersion;
            mWaitingScan = true;
            return;
        }
        mInstalled = sPrefetchInstalled;
        mUpdate    = sPrefetchUpdate;
        mInstalledVersion = sInstalledScanVersion;
        mWaitingScan = false;
        return;
    }

    mWaitingScan = false;
    mInstalled.assign(mPackages.size(), 0);
    mUpdate.assign(mPackages.size(), 0);
    for (size_t i = 0; i < mPackages.size(); i++) {
        mInstalled[i] = IsInstalled(mPackages[i]) ? 1 : 0;
        mUpdate[i]    = (mInstalled[i] && HasUpdate(mPackages[i])) ? 1 : 0;
    }

    if (sPrefetchReady && sPrefetchList.size() == mPackages.size()) {
        sPrefetchInstalled = mInstalled;
        sPrefetchUpdate    = mUpdate;
        sInstalledScan     = mInstalled.size();
        sInstalledScanDone = true;
        sInstalledScanVersion++;
    }
    mInstalledVersion = sInstalledScanVersion;
}

void AppStoreScreen::RebuildVisible() {
    mVisible.clear();
    mVisible.reserve(mPackages.size());
    for (size_t i = 0; i < mPackages.size(); i++) {
        if (!MatchesFilter(mPackages[i], mFilter)) {
            continue;
        }
        if (!MatchesQuery(mPackages[i], mQuery)) {
            continue;
        }
        mVisible.push_back(i);
    }

    const auto less = [this](size_t lhsIndex, size_t rhsIndex) {
        const store::Package &lhs = mPackages[lhsIndex];
        const store::Package &rhs = mPackages[rhsIndex];
        const bool lhsUpdate = (lhsIndex < mUpdate.size()) && mUpdate[lhsIndex] != 0;
        const bool rhsUpdate = (rhsIndex < mUpdate.size()) && mUpdate[rhsIndex] != 0;
        if (lhsUpdate != rhsUpdate) {
            return lhsUpdate;
        }
        const bool lhsInstalled = (lhsIndex < mInstalled.size()) && mInstalled[lhsIndex] != 0;
        const bool rhsInstalled = (rhsIndex < mInstalled.size()) && mInstalled[rhsIndex] != 0;
        if (lhsInstalled != rhsInstalled) {
            return lhsInstalled;
        }

        int cmp = 0;
        switch (mSort) {
            case SORT_ALPHABETICAL: cmp = CompareNoCase(lhs.title, rhs.title); break;
            case SORT_SIZE:         cmp = (lhs.downloadBytes < rhs.downloadBytes) ? -1
                                            : (lhs.downloadBytes > rhs.downloadBytes ? 1 : 0); break;
            case SORT_DOWNLOADS:    cmp = (lhs.downloads < rhs.downloads) ? -1
                                            : (lhs.downloads > rhs.downloads ? 1 : 0); break;
            case SORT_UPDATED:
            default:                cmp = (lhs.updatedNum < rhs.updatedNum) ? -1
                                            : (lhs.updatedNum > rhs.updatedNum ? 1 : 0); break;
        }
        if (cmp == 0) {
            cmp = CompareNoCase(lhs.name, rhs.name);
        }
        return (mOrder == ORDER_ASCENDING) ? (cmp < 0) : (cmp > 0);
    };
    std::stable_sort(mVisible.begin(), mVisible.end(), less);

    if (mVisible.empty()) {
        mSelected = 0;
        mScroll   = 0;
    } else if (mSelected >= mVisible.size()) {
        mSelected = mVisible.size() - 1;
    }
    EnsureVisible();
}

void AppStoreScreen::EnsureVisible() {
    const size_t page = static_cast<size_t>(ROWS * COLS);
    if (mVisible.empty()) {
        mScroll = 0;
        RefreshTileText();
        return;
    }

    const size_t row     = mSelected / COLS;
    const size_t topRow  = mScroll / COLS;
    if (row < topRow) {
        mScroll = row * COLS;
    } else if (row >= topRow + ROWS) {
        mScroll = (row - ROWS + 1) * COLS;
    }
    const size_t maxScroll = (mVisible.size() <= page)
                           ? 0
                           : ((mVisible.size() - page) / COLS) * COLS;
    if (mScroll > maxScroll) {
        mScroll = maxScroll;
    }

    RefreshTileText();
}

void AppStoreScreen::RefreshTileText() {
    constexpr int kTextWidth = TILE_W - TEXT_OFF - 28;

    mTileText.assign(static_cast<size_t>(ROWS * COLS), TileText{});
    for (int i = 0; i < ROWS * COLS; i++) {
        const size_t position = mScroll + static_cast<size_t>(i);
        if (position >= mVisible.size()) {
            break;
        }
        const size_t index = mVisible[position];
        if (index >= mPackages.size()) {
            continue;
        }

        const store::Package &package = mPackages[index];
        TileText             &text    = mTileText[static_cast<size_t>(i)];

        text.title = Gfx::TruncateToWidth(package.title, 30, kTextWidth);

        const std::string author = package.author.empty() ? std::string("Unknown author")
                                                          : package.author;
        text.author = Gfx::TruncateToWidth(author, 24, kTextWidth);

        std::string version = package.version.empty() ? std::string("v-")
                                                      : ("v" + package.version);
        version += "   " + SizeText(package.downloadBytes);
        text.version = Gfx::TruncateToWidth(version, 24, kTextWidth);
    }
}

void AppStoreScreen::BeginLoad() {
    auto job = std::make_shared<LoadJob>();
    mLoad = job;

    auto *holder = new std::shared_ptr<LoadJob>(job);
    if (!StartWorkerThread(&AppStoreScreen::LoadThread, static_cast<int>(reinterpret_cast<intptr_t>(holder)))) {
        delete holder;
        mLoad.reset();
        mLoadError = "Could not start the download.";
    }
}

void AppStoreScreen::Prefetch() {
    if (sPrefetchStarted) {
        return;
    }

    if (sPrefetchReady && (SDL_GetTicks() - sPrefetchTime) < kListMaxAgeMs) {
        return;
    }
    sPrefetchStarted = true;

    auto job = std::make_shared<LoadJob>();
    sPrefetchJob = job;

    auto *holder = new std::shared_ptr<LoadJob>(job);
    if (!StartWorkerThread(&AppStoreScreen::LoadThread,
                           static_cast<int>(reinterpret_cast<intptr_t>(holder)))) {
        delete holder;
        sPrefetchJob.reset();
        sPrefetchStarted = false;
        sPrefetchError   = "Could not start the download.";
    }
}

void AppStoreScreen::PollPrefetch() {
    if (!sPrefetchJob || sPrefetchJob->stage.load() == 0) {
        return;
    }

    if (sPrefetchJob->stage.load() == 1) {

        sPrefetchList        = sPrefetchJob->packages;
        sPrefetchReady       = true;
        sPrefetchTime        = SDL_GetTicks();
        sPrefetchError.clear();
        sPrefetchInstalled.assign(sPrefetchList.size(), 0);
        sPrefetchUpdate.assign(sPrefetchList.size(), 0);
        sInstalledScan     = 0;
        sInstalledScanDone = sPrefetchList.empty();
        sInstalledScanVersion++;
        StartInstalledScan();
        WHBLogPrintf("[store] preloaded %d packages", static_cast<int>(sPrefetchList.size()));
    } else {
        sPrefetchError   = sPrefetchJob->error;
        sPrefetchStarted = false;
        WHBLogPrintf("[store] preload failed: %s", sPrefetchError.c_str());
    }
    sPrefetchJob.reset();
}

int AppStoreScreen::ScanThread(int arg, const char *[]) {
    std::shared_ptr<ScanJob> job = TakeJob<ScanJob>(arg);
    if (!job) {
        return 0;
    }

    job->installed.assign(job->packages.size(), 0);
    job->update.assign(job->packages.size(), 0);
    for (size_t i = 0; i < job->packages.size(); i++) {
        const bool installed = IsInstalled(job->packages[i]);
        job->installed[i] = installed ? 1 : 0;
        job->update[i] = (installed && HasUpdate(job->packages[i])) ? 1 : 0;
        usleep(1000);
    }
    job->stage = 1;
    return 0;
}

void AppStoreScreen::StartInstalledScan() {
    sScanJob.reset();
    if (sPrefetchList.empty()) {
        sInstalledScanDone = true;
        return;
    }

    auto job = std::make_shared<ScanJob>();
    job->packages = sPrefetchList;
    sScanJob = job;

    auto *holder = new std::shared_ptr<ScanJob>(job);
    struct ScanSlot {
        OSThread thread;
        alignas(16) uint8_t stack[128 * 1024];
    };
    static ScanSlot slots[2];
    static int      next = 0;
    ScanSlot       &slot = slots[next];
    next = (next + 1) % 2;
    if (!OSCreateThread(&slot.thread, &AppStoreScreen::ScanThread,
                        static_cast<int>(reinterpret_cast<intptr_t>(holder)), nullptr,
                        slot.stack + sizeof(slot.stack), sizeof(slot.stack), 20,
                        OS_THREAD_ATTRIB_DETACHED)) {
        delete holder;
        sScanJob.reset();
        sInstalledScanDone = true;
        WHBLogPrintf("[store] could not start the installed scan");
        return;
    }
    OSResumeThread(&slot.thread);
}

void AppStoreScreen::ScanInstalled() {
    if (!sScanJob || sScanJob->stage.load() == 0) {
        return;
    }

    if (sScanJob->installed.size() == sPrefetchList.size()
        && sScanJob->update.size() == sPrefetchList.size()) {
        sPrefetchInstalled = std::move(sScanJob->installed);
        sPrefetchUpdate    = std::move(sScanJob->update);
        sInstalledScan     = sPrefetchList.size();
        sInstalledScanDone = true;
        sInstalledScanVersion++;
        WHBLogPrintf("[store] scanned %d installed packages",
                     static_cast<int>(sPrefetchList.size()));
    }
    sScanJob.reset();
}

void AppStoreScreen::BeginInstall() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    auto job = std::make_shared<InstallJob>();
    job->title   = package->title;
    job->name    = package->name;
    job->version = package->version;
    job->update  = CurrentInstalled();
    job->zipUrl  = store::ZipUrl(*package);
    constexpr long long kMaxBytes = 0xFFFFFFFFll;
    job->total = static_cast<uint32_t>(
        package->downloadBytes > kMaxBytes ? kMaxBytes : package->downloadBytes);

    sProgressJob = job.get();
    mInstall = job;

    auto *holder = new std::shared_ptr<InstallJob>(job);
    if (!StartWorkerThread(&AppStoreScreen::InstallThread, static_cast<int>(reinterpret_cast<intptr_t>(holder)))) {
        delete holder;
        sProgressJob = nullptr;
        mInstall.reset();
        mInstallError = "Could not start the download.";
        mErrorTitle = "The install failed.";
        mShowInstallError = true;
    }
}

void AppStoreScreen::PollJobs() {

    Prefetch();
    PollPrefetch();
    ScanInstalled();

    const bool followingPrefetch = mLoad && sPrefetchJob && mLoad == sPrefetchJob;
    if (followingPrefetch) {
        if (sPrefetchReady) {
            mPackages = sPrefetchList;
            mSelected = 0;
            mScroll   = 0;
            RefreshInstalled();
            RebuildVisible();
            StartImageFetch();
            mListTime = sPrefetchTime;
            mLoad.reset();
        } else if (!sPrefetchJob) {
            mLoadError = sPrefetchError.empty() ? "The app list could not be downloaded."
                                                : sPrefetchError;
            WHBLogPrintf("[store] load failed: %s", mLoadError.c_str());
            mLoad.reset();
        }
    }

    if (mLoad && mLoad->stage.load() != 0) {
        if (mLoad->stage.load() == 1) {
            mPackages = std::move(mLoad->packages);
            mSelected = 0;
            mScroll   = 0;
            RefreshInstalled();
            RebuildVisible();
            StartImageFetch();
            mStatusUntil = SDL_GetTicks() + 4000;
            WHBLogPrintf("[store] loaded %d packages", static_cast<int>(mPackages.size()));
            sPrefetchList  = mPackages;
            sPrefetchReady = true;
            sPrefetchTime  = SDL_GetTicks();
            mListTime      = sPrefetchTime;
        } else {
            mLoadError = mLoad->error;
            WHBLogPrintf("[store] load failed: %s", mLoadError.c_str());
        }
        mLoad.reset();
    }

    if (mInstall && mInstall->stage.load() != 0) {
        if (mInstall->stage.load() == 1) {
            mInstalledSomething = true;
            const bool wasUpdate = mInstall->update;
            mStatusText  = mInstall->title + (wasUpdate ? " updated." : " installed.");
            mStatusUntil = SDL_GetTicks() + 6000;
            WHBLogPrintf("[store] %s %s", wasUpdate ? "updated" : "installed",
                         mInstall->title.c_str());

            const std::string installed = mInstall->name;
            std::string shownName;
            if (const store::Package *shown = CurrentPackage()) {
                shownName = shown->name;
            }

            sScanJob.reset();
            RefreshInstalled();

            LaunchFileCache().clear();

            if (!installed.empty()) {
                for (size_t i = 0; i < mPackages.size(); i++) {
                    if (mPackages[i].name != installed) {
                        continue;
                    }
                    mInstalled[i] = 1;
                    mUpdate[i]    = 0;
                    if (sPrefetchReady && sPrefetchInstalled.size() == mInstalled.size()) {
                        sPrefetchInstalled[i] = 1;
                    }
                    if (sPrefetchReady && sPrefetchUpdate.size() == mUpdate.size()) {
                        sPrefetchUpdate[i] = 0;
                    }
                    break;
                }
            }

            RebuildVisible();
            const std::string keep = shownName.empty() ? installed : shownName;
            if (mView == View::Detail && !keep.empty()) {
                size_t found = mVisible.size();
                for (size_t i = 0; i < mVisible.size(); i++) {
                    if (mPackages[mVisible[i]].name == keep) {
                        found = i;
                        break;
                    }
                }
                if (found < mVisible.size()) {
                    mDetail   = found;
                    mSelected = found;
                    EnsureVisible();
                }
            }
        } else {
            mInstallError     = mInstall->error;
            mErrorTitle       = "The install failed.";
            mShowInstallError = true;
            WHBLogPrintf("[store] install failed: %s", mInstallError.c_str());
        }

        sProgressJob = nullptr;
        mInstall.reset();
    }

    if (sPrefetchReady && !mLoad && sPrefetchTime != mListTime) {
        ApplyNewList();
    }

    if (mInstalledVersion != sInstalledScanVersion && sPrefetchReady
        && SamePackageList(mPackages, sPrefetchList)
        && sPrefetchInstalled.size() == mPackages.size()
        && sPrefetchUpdate.size() == mPackages.size()) {
        std::string chosenName;
        if (const store::Package *package = CurrentPackage()) {
            chosenName = package->name;
        }
        std::string detailName;
        if (mView == View::Detail && mDetail < mPackages.size()) {
            detailName = mPackages[mDetail].name;
        }
        mInstalled = sPrefetchInstalled;
        mUpdate    = sPrefetchUpdate;
        mInstalledVersion = sInstalledScanVersion;
        mWaitingScan = false;
        RebuildVisible();
        StartImageFetch();
        if (!chosenName.empty()) {
            for (size_t i = 0; i < mVisible.size(); i++) {
                if (mPackages[mVisible[i]].name == chosenName) {
                    mSelected = i;
                    break;
                }
            }
        }
        EnsureVisible();
        if (mView == View::Detail) {
            size_t found = mPackages.size();
            for (size_t i = 0; i < mPackages.size(); i++) {
                if (mPackages[i].name == detailName) {
                    found = i;
                    break;
                }
            }
            if (found < mPackages.size()) {
                mDetail = found;
            }
        }
    }

    TrimPictures();
}

void AppStoreScreen::ApplyNewList() {
    mListTime = sPrefetchTime;

    const auto sameList = [this]() {
        if (sPrefetchList.size() != mPackages.size()) {
            return false;
        }
        for (size_t i = 0; i < sPrefetchList.size(); i++) {
            if (sPrefetchList[i].name != mPackages[i].name
                || sPrefetchList[i].version != mPackages[i].version
                || sPrefetchList[i].updatedNum != mPackages[i].updatedNum) {
                return false;
            }
        }
        return true;
    };
    if (sameList()) {
        return;
    }

    std::string chosenName;
    if (const store::Package *package = CurrentPackage()) {
        chosenName = package->name;
    }
    std::string detailName;
    if (mView == View::Detail && mDetail < mPackages.size()) {
        detailName = mPackages[mDetail].name;
    }

    mPackages = sPrefetchList;
    RefreshInstalled();

    mSelected = 0;
    mScroll   = 0;
    RebuildVisible();

    if (!chosenName.empty()) {
        for (size_t i = 0; i < mVisible.size(); i++) {
            if (mPackages[mVisible[i]].name == chosenName) {
                mSelected = i;
                break;
            }
        }
    }
    EnsureVisible();

    if (mView == View::Detail) {
        size_t found = mPackages.size();
        for (size_t i = 0; i < mPackages.size(); i++) {
            if (mPackages[i].name == detailName) {
                found = i;
                break;
            }
        }
        if (found >= mPackages.size()) {
            mView       = View::Grid;
            mViewerOpen = false;
        } else {
            mDetail = found;
        }
    }

    StartImageFetch();
    mStatusText  = "App list updated.";
    mStatusUntil = SDL_GetTicks() + 5000;
    WHBLogPrintf("[store] updated list: %d packages", static_cast<int>(mPackages.size()));
}

void AppStoreScreen::DrawTile(int x, int y, const store::Package &package, bool installed,
                              bool updatable, bool selected, const TileText *text) {
    if (selected) {
        Gfx::DrawHighlightOutline(x, y, TILE_W, TILE_H, 18, 5, Gfx::COLOR_HIGHLIGHTED);
    } else {
        Gfx::DrawRectRounded(x, y, TILE_W, TILE_H, 18, Gfx::COLOR_BARS);
    }

    DrawIcon(x + ICON_PAD, y + (TILE_H - ICON_SIZE) / 2, ICON_SIZE, package);

    const int textX = x + TEXT_OFF;

    if (text) {
        Gfx::Print(textX, y + 52, 30, Gfx::COLOR_TEXT, text->title,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(textX, y + 104, 24, Gfx::COLOR_ALT_TEXT, text->author,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(textX, y + 152, 24, Gfx::COLOR_ALT_TEXT, text->version,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    }

    if (installed) {
        const char *badge  = updatable ? "Update" : "Installed";
        const int badgeWidth = Gfx::GetTextWidth(20, badge) + 30;
        const int badgeX     = x + TILE_W - badgeWidth - 24;
        const int badgeY     = y + TILE_H - 46;
        Gfx::DrawRectRounded(badgeX, badgeY, badgeWidth, 34, 17,
                             updatable ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_ACCENT);
        Gfx::Print(badgeX + badgeWidth / 2, badgeY + 17, 20, Gfx::COLOR_WHITE, badge,
                   Gfx::ALIGN_CENTER);
    }
}

void AppStoreScreen::DrawStatusToast() {
    if (mStatusText.empty() || SDL_GetTicks() >= mStatusUntil) {
        return;
    }
    const int width = Gfx::GetTextWidth(24, mStatusText) + 60;
    const int x     = (static_cast<int>(Gfx::SCREEN_WIDTH) - width) / 2;
    const int y     = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT - 70;
    Gfx::DrawRectRounded(x, y, width, 50, 25, Gfx::COLOR_BARS);
    Gfx::Print(x + width / 2, y + 25, 24, Gfx::COLOR_TEXT, mStatusText, Gfx::ALIGN_CENTER);
}

void AppStoreScreen::DrawGrid() {
    const size_t count = mVisible.size();

    for (int row = 0; row < ROWS; row++) {
        for (int col = 0; col < COLS; col++) {
            const size_t position = mScroll + static_cast<size_t>(row * COLS + col);
            if (position >= count) {
                break;
            }
            const size_t index = mVisible[position];
            const int x = GRID_LEFT + col * (TILE_W + TILE_GAPX);
            const int y = GRID_TOP + row * (TILE_H + TILE_GAPY);
            const bool installed = (index < mInstalled.size()) && mInstalled[index] != 0;
            const bool updatable = (index < mUpdate.size()) && mUpdate[index] != 0;
            const size_t slot    = position - mScroll;
            const TileText *text = (slot < mTileText.size()) ? &mTileText[slot] : nullptr;
            DrawTile(x, y, mPackages[index], installed, updatable, position == mSelected, text);
        }
    }

    const size_t page = static_cast<size_t>(ROWS * COLS);
    if (count > page) {
        const int barX   = GRID_LEFT + COLS * TILE_W + (COLS - 1) * TILE_GAPX + 20;
        const int barW   = 6;
        const int barY   = GRID_TOP;
        const int barH   = ROWS * TILE_H + (ROWS - 1) * TILE_GAPY;
        const int maxScroll = static_cast<int>(count - page);
        const int scroll    = std::min(static_cast<int>(mScroll), maxScroll);
        const int thumbH    = std::max(40, static_cast<int>(
                                    (static_cast<long long>(barH) * static_cast<long long>(page))
                                    / static_cast<long long>(count)));
        const int thumbY    = barY + ((barH - thumbH) * scroll) / maxScroll;

        Gfx::DrawRectRounded(barX, barY, barW, barH, 3, Gfx::COLOR_BAR_BOTTOM_TOP);
        Gfx::DrawRectRounded(barX, thumbY, barW, thumbH, 3, Gfx::COLOR_TEXT);
    }

    if (count == 0) {
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2, 36, Gfx::COLOR_ALT_TEXT,
                   mQuery.empty() ? "Empty!" : "No app matches the search.", Gfx::ALIGN_CENTER);
    }
}

int AppStoreScreen::ShotCount(const store::Package &package) {
    int count = package.screens;
    if (count < 0) {
        count = 0;
    }
    if (count > SHOT_MAX) {
        count = SHOT_MAX;
    }
    return count;
}

AppStoreScreen::DetailLayout AppStoreScreen::GetDetailLayout(const store::Package &package) const {
    DetailLayout layout{};

    layout.bannerX = DETAIL_LEFT_X + DETAIL_PAD;
    layout.bannerY = DETAIL_LEFT_Y + DETAIL_PAD;
    layout.bannerW = DETAIL_LEFT_W - DETAIL_PAD * 2;
    layout.bannerH = DETAIL_BANNER_H;

    layout.headingY = layout.bannerY + layout.bannerH + 38;

    const int leftH = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT - DETAIL_LEFT_Y - 40;
    layout.contentX = layout.bannerX;
    layout.contentY = layout.headingY + 34;
    layout.contentW = layout.bannerW;
    layout.contentH = std::max(0, (DETAIL_LEFT_Y + leftH - DETAIL_PAD) - layout.contentY);

    layout.textHeight = static_cast<int>(mWrapLines.size()) * DETAIL_LINE_H;

    const int shots = ShotCount(package);
    layout.shotRows = (shots > 0) ? ((shots + SHOT_COLS - 1) / SHOT_COLS) : 0;

    int total = layout.textHeight;
    if (layout.shotRows > 0) {
        total += 24 + layout.shotRows * (SHOT_H + SHOT_GAP) - SHOT_GAP;
    }
    layout.contentTotal = std::max(0, total);
    return layout;
}

SDL_Rect AppStoreScreen::ShotRect(const DetailLayout &layout, int shot) const {
    const int row = (shot - 1) / SHOT_COLS;
    const int col = (shot - 1) % SHOT_COLS;

    SDL_Rect rect{};
    rect.x = layout.contentX + col * (SHOT_W + SHOT_GAP);
    rect.y = layout.contentY + layout.textHeight + 24 + row * (SHOT_H + SHOT_GAP) - mDetailScroll;
    rect.w = SHOT_W;
    rect.h = SHOT_H;
    return rect;
}

void AppStoreScreen::DrawContent(const store::Package &package, const DetailLayout &layout) {
    if (layout.contentH <= 0 || layout.contentW <= 0) {
        return;
    }

    const SDL_Rect clip{layout.contentX, layout.contentY, layout.contentW, layout.contentH};
    SDL_RenderSetClipRect(Gfx::GetRenderer(), &clip);

    const int bottom = layout.contentY + layout.contentH;
    for (size_t i = 0; i < mWrapLines.size(); i++) {
        const int lineY = layout.contentY + static_cast<int>(i) * DETAIL_LINE_H - mDetailScroll;
        if (lineY + DETAIL_LINE_H <= layout.contentY) {
            continue;
        }
        if (lineY >= bottom) {
            break;
        }
        Gfx::Print(layout.contentX, lineY, DETAIL_TEXT_SIZE, Gfx::COLOR_ALT_TEXT, mWrapLines[i],
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_TOP);
    }

    const int shots = ShotCount(package);
    for (int shot = 1; shot <= shots; shot++) {
        const SDL_Rect box = ShotRect(layout, shot);
        if (box.y + box.h <= layout.contentY || box.y >= bottom) {
            continue;
        }
        DrawPicture(box.x, box.y, box.w, box.h,
                    "shot-" + package.name + "-" + std::to_string(shot),
                    store::ScreenUrl(package, shot), true);
    }

    SDL_RenderSetClipRect(Gfx::GetRenderer(), nullptr);
}

void AppStoreScreen::ScrollContent(int pixels) {
    if (mDetailScrollMax <= 0) {
        mDetailScroll = 0;
        return;
    }
    mDetailScroll = std::clamp(mDetailScroll + pixels, 0, mDetailScrollMax);
}

void AppStoreScreen::ScrollGrid(int rows) {
    const size_t page = static_cast<size_t>(ROWS * COLS);
    const size_t maxScroll = (mVisible.size() <= page)
                           ? 0
                           : ((mVisible.size() - page) / COLS) * COLS;

    const long long wanted = static_cast<long long>(mScroll)
                           + static_cast<long long>(rows) * COLS;
    size_t next = static_cast<size_t>(
        std::clamp<long long>(wanted, 0, static_cast<long long>(maxScroll)));
    next = (next / COLS) * COLS;
    if (next == mScroll) {
        return;
    }

    mScroll = next;
    if (mSelected < mScroll) {
        mSelected = mScroll;
    }
    const size_t last = std::min(mScroll + page, mVisible.size()) - 1;
    if (mSelected > last) {
        mSelected = last;
    }
    RefreshTileText();
}

void AppStoreScreen::OpenDetail(size_t position) {
    if (position >= mVisible.size()) {
        return;
    }
    mDetail       = position;
    mDetailScroll = 0;
    mDetailColumn = 0;
    mDetailButton = 1;
    mView         = View::Detail;
    mViewerOpen   = false;

    const size_t index = mVisible[position];
    if (index < mPackages.size()) {
        const store::Package &package = mPackages[index];
        RequestPicture("banner-" + package.name, store::BannerUrl(package), false);
        const int shots = ShotCount(package);
        for (int shot = 1; shot <= shots; shot++) {
            RequestPicture("shot-" + package.name + "-" + std::to_string(shot),
                           store::ScreenUrl(package, shot), false);
        }
    }
}

void AppStoreScreen::OpenViewer(int shot) {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }
    const int shots = ShotCount(*package);
    if (shots <= 0) {
        return;
    }
    mViewerShot = std::clamp(shot, 1, shots);
    mViewerOpen = true;
}

void AppStoreScreen::ApplyPointer(Input &input) {
    mPointerValid      = input.data.pointerValid;
    mPointerX          = input.data.pointerX;
    mPointerY          = input.data.pointerY;
    mPointerArrow      = 0;
    mPointerHint       = -1;
    mPointerHintButton = 0;

    if (!mPointerValid || input.data.touched) {
        return;
    }

    const int arrowY = static_cast<int>(Gfx::SCREEN_HEIGHT) / 2;
    const int arrowX = 200;

    if (mViewerOpen) {
        if (mPointerY >= arrowY - 80 && mPointerY <= arrowY + 80) {
            if (mPointerX < arrowX) {
                mPointerArrow = -1;
            } else if (mPointerX > static_cast<int>(Gfx::SCREEN_WIDTH) - arrowX) {
                mPointerArrow = 1;
            }
        }
        return;
    }

    if (mShowChangelog || mOptionsOpen || mView != View::Grid) {
        return;
    }

    const int col = (mPointerX - GRID_LEFT) / (TILE_W + TILE_GAPX);
    const int row = (mPointerY - GRID_TOP) / (TILE_H + TILE_GAPY);
    if (col < 0 || col >= COLS || row < 0 || row >= ROWS) {
        return;
    }
    const int inX = (mPointerX - GRID_LEFT) - col * (TILE_W + TILE_GAPX);
    const int inY = mPointerY - GRID_TOP - row * (TILE_H + TILE_GAPY);
    if (inX >= TILE_W || inY >= TILE_H) {
        return;
    }

    const size_t position = mScroll + static_cast<size_t>(row * COLS + col);
    if (position < mVisible.size() && position != mSelected) {
        mSelected = position;
    }
}

void AppStoreScreen::ApplyTouch(Input &input) {

    if (mShowChangelog) {
        if (mHintTapSent) {
            mTouchTracking = false;
            if (!input.data.touched && !input.data.touchPressed) {
                mHintTapSent = false;
            }
            return;
        }
        if (!input.data.touched && !input.data.touchPressed) {
            if (mTouchTracking) {
                mTouchTracking  = false;
                const bool tap  = !mTouchScrolling;
                mTouchScrolling = false;
                if (tap) {
                    input.data.buttons_d |= Input::BUTTON_B;
                }
            }
            return;
        }
        if (input.data.touched && !mTouchTracking) {
            mTouchTracking  = true;
            mTouchScrolling = false;
            mTouchStartY    = input.data.touchY;
            mTouchLastY     = input.data.touchY;
            mTouchAccum     = 0;
            return;
        }
        if (!mTouchTracking) {
            return;
        }
        if (!mTouchScrolling) {
            const int travel = input.data.touchY - mTouchStartY;
            if (travel > -TOUCH_DRAG && travel < TOUCH_DRAG) {
                return;
            }
            mTouchScrolling = true;
            mTouchLastY     = mTouchStartY;
        }
        const int delta = input.data.touchY - mTouchLastY;
        mTouchLastY     = input.data.touchY;
        ScrollChangelog(-delta);
        return;
    }

    if (!input.data.touched && !input.data.touchPressed && !mTouchTracking) {
        mTouchScrolling = false;
        mHintTapSent = false;
        return;
    }

    if (mShowInstallError || mInstall) {
        mTouchTracking  = false;
        mTouchTapShot   = 0;
        if (input.data.touchPressed) {
            input.data.buttons_d |= Input::BUTTON_A;
        }
        return;
    }

    if (mShowUninstallConfirm) {
        mTouchTracking = false;
        mTouchTapShot  = 0;
        if (!input.data.touchPressed) {
            return;
        }
        const ConfirmBox box = UninstallConfirmBox();
        const int        tx  = input.data.touchX;
        const int        ty  = input.data.touchY;

        if (InsideBox(box.yesX, box.buttonY, box.buttonW, box.buttonH, tx, ty)) {
            mUninstallConfirmSel = 1;
            input.data.buttons_d |= Input::BUTTON_A;
            return;
        }
        mUninstallConfirmSel = 0;
        input.data.buttons_d |= Input::BUTTON_B;
        return;
    }

    if (mViewerOpen) {
        mTouchTracking = false;
        mTouchTapShot  = 0;
        if (!input.data.touchPressed) {
            return;
        }
        const int arrowY = static_cast<int>(Gfx::SCREEN_HEIGHT) / 2;
        const int arrowX = 200;
        const int ty     = input.data.touchY;
        const int tx     = input.data.touchX;
        if (ty >= arrowY - 80 && ty <= arrowY + 80) {
            if (tx < arrowX) {
                input.data.buttons_d |= Input::BUTTON_LEFT;
                return;
            }
            if (tx > static_cast<int>(Gfx::SCREEN_WIDTH) - arrowX) {
                input.data.buttons_d |= Input::BUTTON_RIGHT;
                return;
            }
        }
        if (ApplyHintTap(input, HintButtonForLabel, kViewerHint, "", "", mPointerHint,
                         mPointerHintButton)) {
            mHintTapSent = true;
        }
        return;
    }

    if (mOptionsOpen) {
        if (!input.data.touchPressed || mHintTapSent) {
            return;
        }
        mTouchTracking = false;
        mTouchTapShot  = 0;
        const int width  = 620;
        const int rowH   = 92;
        const int height = 120 + OPT_COUNT * rowH;
        const int x      = static_cast<int>(Gfx::SCREEN_WIDTH) - width - 40;
        const int y      = 110;
        const int tx     = input.data.touchX;
        const int ty     = input.data.touchY;

        if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(), "",
                         BottomBarRightHint(), mPointerHint, mPointerHintButton)) {

            mHintTapSent   = true;
            mTouchTracking = false;
            mTouchTapShot  = 0;
            return;
        }

        if (ty >= static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT) {
            mTouchTracking = false;
            mTouchTapShot  = 0;
            return;
        }

        if (tx < x || tx >= x + width || ty < y || ty >= y + height) {
            input.data.buttons_d |= Input::BUTTON_B;
            return;
        }

        for (int row = 0; row < OPT_COUNT; row++) {
            const int rowY = y + 96 + row * rowH;
            if (ty < rowY || ty >= rowY + rowH - 16) {
                continue;
            }
            if (row != mOptionRow) {
                mOptionRow = row;
                sfx::play(sfx::Id::Move);
                return;
            }

            if (row == OPT_SEARCH) {
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
            input.data.buttons_d |= (tx > x + width / 2) ? Input::BUTTON_RIGHT : Input::BUTTON_LEFT;
            return;
        }
        return;
    }

    if (input.data.touched && !mTouchTracking && !mHintTapSent) {
        input.data.touchPressed = true;
    }

    if (gLeaveHintW > 0 && input.data.touchPressed && input.data.touchY < TOP_BAR_HEIGHT
        && input.data.touchX >= gLeaveHintX && input.data.touchX < gLeaveHintX + gLeaveHintW) {
        mTouchTracking = false;
        mTouchTapShot  = 0;
        input.data.buttons_d |= Input::BUTTON_L;
        return;
    }

    if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(), "",
                     BottomBarRightHint(), mPointerHint, mPointerHintButton)) {

        mHintTapSent   = true;
        mTouchTracking = false;
        mTouchTapShot  = 0;
        return;
    }

    if (mView == View::Grid) {
        const int tx = input.data.touchX;
        const int ty = input.data.touchY;

        if (input.data.touched && !mTouchTracking) {
            mTouchTracking  = true;
            mTouchScrolling = false;
            mTouchStartY    = ty;
            mTouchLastY     = ty;
            mTouchAccum     = 0;
            mTouchTapIndex  = mVisible.size();

            const int col = (tx - GRID_LEFT) / (TILE_W + TILE_GAPX);
            const int row = (ty - GRID_TOP) / (TILE_H + TILE_GAPY);
            const int inX = (tx - GRID_LEFT) - col * (TILE_W + TILE_GAPX);
            const int inY = ty - GRID_TOP - row * (TILE_H + TILE_GAPY);
            if (col >= 0 && col < COLS && row >= 0 && row < ROWS && inX >= 0 && inY >= 0
                && inX < TILE_W && inY < TILE_H) {
                const size_t position = mScroll + static_cast<size_t>(row * COLS + col);
                if (position < mVisible.size()) {
                    mTouchTapIndex = position;
                }
            }
            return;
        }

        if (!mTouchTracking) {
            return;
        }

        if (!input.data.touched) {
            mTouchTracking = false;
            if (mTouchScrolling) {
                mTouchScrolling = false;
                mTouchTapIndex  = mVisible.size();
                return;
            }
            if (mTouchTapIndex < mVisible.size()) {
                mSelected = mTouchTapIndex;
                EnsureVisible();
                input.data.buttons_d |= Input::BUTTON_A;
            }
            mTouchTapIndex = mVisible.size();
            return;
        }

        if (!mTouchScrolling) {
            const int travel = ty - mTouchStartY;
            if (travel > -TOUCH_DRAG && travel < TOUCH_DRAG) {
                return;
            }
            mTouchScrolling = true;
            mTouchLastY     = mTouchStartY;
            mTouchAccum     = 0;
        }

        mTouchAccum += ty - mTouchLastY;
        mTouchLastY  = ty;
        constexpr int kRowStep = TILE_H + TILE_GAPY;
        while (mTouchAccum <= -kRowStep) {
            mTouchAccum += kRowStep;
            ScrollGrid(1);
        }
        while (mTouchAccum >= kRowStep) {
            mTouchAccum -= kRowStep;
            ScrollGrid(-1);
        }
        return;
    }

    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    if (input.data.touched && !mTouchTracking) {
        mTouchTracking  = true;
        mTouchScrolling = false;
        mTouchStartY    = input.data.touchY;
        mTouchLastY     = input.data.touchY;
        mTouchAccum     = 0;
        mTouchTapShot   = 0;

        const int tx = input.data.touchX;
        const int ty = input.data.touchY;

        const DetailButtons buttons = GetDetailButtons(*package, CurrentInstalled(),
                                                       CurrentUpdateAvailable());
        if (buttons.install && tx >= buttons.x && tx < buttons.x + buttons.w
            && ty >= buttons.installY && ty < buttons.installY + buttons.installH) {
            mDetailColumn = 1;
            mDetailButton = 1;
            mTouchTapShot = TOUCH_INSTALL;
            return;
        }
        if (buttons.uninstall && tx >= buttons.x && tx < buttons.x + buttons.w
            && ty >= buttons.uninstallY && ty < buttons.uninstallY + buttons.uninstallH) {
            mDetailColumn = 1;
            mDetailButton = 2;
            mTouchTapShot = TOUCH_UNINSTALL;
            return;
        }
        if (buttons.launch && tx >= buttons.x && tx < buttons.x + buttons.w
            && ty >= buttons.launchY && ty < buttons.launchY + buttons.launchH) {
            mDetailColumn = 1;
            mDetailButton = 0;
            mTouchTapShot = TOUCH_LAUNCH;
            return;
        }

        const DetailLayout layout = GetDetailLayout(*package);
        const bool inContent = tx >= layout.contentX && tx < layout.contentX + layout.contentW
                               && ty >= layout.contentY && ty < layout.contentY + layout.contentH;
        if (inContent) {
            for (int shot = 1; shot <= ShotCount(*package); shot++) {
                const SDL_Rect box = ShotRect(layout, shot);
                if (tx >= box.x && tx < box.x + box.w && ty >= box.y && ty < box.y + box.h) {
                    mTouchTapShot = shot;
                    return;
                }
            }
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        mTouchTracking = false;
        const int shot = mTouchTapShot;
        mTouchTapShot  = 0;
        if (mTouchScrolling) {
            mTouchScrolling = false;
            return;
        }
        if (shot > 0) {
            OpenViewer(shot);
            sfx::play(sfx::Id::Select);
        } else if (shot == TOUCH_INSTALL) {
            input.data.buttons_d |= Input::BUTTON_A;
        } else if (shot == TOUCH_UNINSTALL) {
            input.data.buttons_d |= Input::BUTTON_A;
        } else if (shot == TOUCH_LAUNCH) {
            sfx::play(sfx::Id::Select);
            LaunchCurrent();
        }
        return;
    }

    if (!mTouchScrolling) {
        const int travel = input.data.touchY - mTouchStartY;
        if (travel > -TOUCH_DRAG && travel < TOUCH_DRAG) {
            return;
        }
        mTouchScrolling = true;
        mTouchLastY     = mTouchStartY;
    }

    const int delta = input.data.touchY - mTouchLastY;
    mTouchLastY     = input.data.touchY;
    ScrollContent(-delta);
}

void AppStoreScreen::DrawViewer() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        mViewerOpen = false;
        return;
    }
    const int shots = ShotCount(*package);
    if (shots <= 0) {
        mViewerOpen = false;
        return;
    }
    mViewerShot = std::clamp(mViewerShot, 1, shots);

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 235});

    const int arrowX = 200;
    const int arrowY = static_cast<int>(Gfx::SCREEN_HEIGHT) / 2;
    const int areaX  = arrowX;
    const int areaY  = 140;
    const int areaW  = static_cast<int>(Gfx::SCREEN_WIDTH) - arrowX * 2;
    const int areaH  = static_cast<int>(Gfx::SCREEN_HEIGHT) - areaY - BOTTOM_BAR_HEIGHT - 60;

    Gfx::Print(areaX, areaY - 48, 30, Gfx::COLOR_TEXT, package->title,
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    char position[32];
    std::snprintf(position, sizeof(position), "%d / %d", mViewerShot, shots);
    Gfx::Print(areaX + areaW, areaY - 48, 26, Gfx::COLOR_ALT_TEXT, position,
               Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);

    DrawPicture(areaX, areaY, areaW, areaH,
                "shot-" + package->name + "-" + std::to_string(mViewerShot),
                store::ScreenUrl(*package, mViewerShot), false);

    const int arrowW = 120;
    const int arrowH = 160;
    const int leftX  = 50;
    const int rightX = static_cast<int>(Gfx::SCREEN_WIDTH) - leftX - arrowW;
    const int arrowTop = arrowY - arrowH / 2;

    Gfx::DrawRectRounded(leftX, arrowTop, arrowW, arrowH, 18,
                         (mPointerArrow == -1) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    if (mPointerArrow == -1) {
        Gfx::DrawHighlightOutline(leftX, arrowTop, arrowW, arrowH, 18, 4,
                                  Gfx::COLOR_HIGHLIGHTED);
    }
    Gfx::Print(leftX + arrowW / 2, arrowY, 56, Gfx::COLOR_TEXT, "<", Gfx::ALIGN_CENTER);

    Gfx::DrawRectRounded(rightX, arrowTop, arrowW, arrowH, 18,
                         (mPointerArrow == 1) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    if (mPointerArrow == 1) {
        Gfx::DrawHighlightOutline(rightX, arrowTop, arrowW, arrowH, 18, 4,
                                  Gfx::COLOR_HIGHLIGHTED);
    }
    Gfx::Print(rightX + arrowW / 2, arrowY, 56, Gfx::COLOR_TEXT, ">", Gfx::ALIGN_CENTER);

    DrawBottomBar(kViewerHint, "", "", mPointerHint);
}

AppStoreScreen::DetailButtons AppStoreScreen::GetDetailButtons(const store::Package &package,
                                                               bool installed,
                                                               bool updateAvailable) const {
    DetailButtons buttons{};

    const int leftH  = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT - DETAIL_LEFT_Y - 40;
    const int rightX = DETAIL_LEFT_X + DETAIL_LEFT_W + 40;
    const int rightW = static_cast<int>(Gfx::SCREEN_WIDTH) - rightX - 60;

    buttons.x = rightX + 40;
    buttons.w = rightW - 80;

    std::string startFile;
    buttons.launch    = installed && LaunchFileOf(package, startFile);
    buttons.install   = !installed || updateAvailable;
    buttons.uninstall = installed && !IsThisApp(package);

    int y = DETAIL_LEFT_Y + leftH - 40;

    buttons.installH = 76;
    buttons.installY = 0;
    if (buttons.install) {
        y -= buttons.installH;
        buttons.installY = y;
        y -= 12;
    }

    buttons.uninstallH = 56;
    buttons.uninstallY = 0;
    if (buttons.uninstall) {
        y -= buttons.uninstallH;
        buttons.uninstallY = y;
        y -= 12;
    }

    buttons.launchH = 56;
    buttons.launchY = 0;
    if (buttons.launch) {
        y -= buttons.launchH;
        buttons.launchY = y;
    }

    return buttons;
}

void AppStoreScreen::LaunchCurrent() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    std::string path;
    if (!LaunchFileOf(*package, path)) {
        return;
    }

    WHBLogPrintf("[store] launching %s", path.c_str());

    const auto failed = []() {
        WHBLogPrintf("[store] launch failed");
    };

    const bool returnArmed = HomebrewReturn::ArmLaunch();

    if (RPXLoader_InitLibrary() != RPX_LOADER_RESULT_SUCCESS) {
        if (returnArmed) {
            HomebrewReturn::CancelLaunch();
        }
        failed();
        mStatusText  = "Could not start the app.";
        mStatusUntil = SDL_GetTicks() + 5000;
        return;
    }

    const RPXLoaderStatus status = RPXLoader_LaunchHomebrew(path.c_str());
    RPXLoader_DeInitLibrary();

    if (status != RPX_LOADER_RESULT_SUCCESS) {
        if (returnArmed) {
            HomebrewReturn::CancelLaunch();
        }
        failed();
        mStatusText  = "Could not start the app.";
        mStatusUntil = SDL_GetTicks() + 5000;
    }
}

static bool AppFolderOf(const store::Package &package, std::string &folder) {
    const std::string prefix = "wiiu/apps/";

    std::string path = package.binary;
    if (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    if (path.rfind(prefix, 0) != 0) {
        return false;
    }

    const std::string rest = path.substr(prefix.size());
    const size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0) {
        return false;
    }

    folder = rest.substr(0, slash);
    if (folder == "." || folder == ".." || folder.find('/') != std::string::npos) {
        return false;
    }
    return true;
}

static std::string SquashName(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const unsigned char value = static_cast<unsigned char>(c);
        if (value == '-' || value == ' ' || value == '_' || value == '.') {
            continue;
        }
        out.push_back(static_cast<char>(std::tolower(value)));
    }
    return out;
}

bool AppStoreScreen::IsThisApp(const store::Package &package) {
    const std::string self = "cafxplorer";

    std::string folder;
    if (AppFolderOf(package, folder) && SquashName(folder) == self) {
        return true;
    }
    return SquashName(package.name) == self || SquashName(package.title) == self;
}

bool AppStoreScreen::RemoveFolder(const std::string &realPath) {
    DIR *dir = opendir(realPath.c_str());
    if (!dir) {
        return false;
    }

    bool ok = true;
    struct dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        const std::string child = realPath + "/" + name;

        struct stat info {};
        if (stat(child.c_str(), &info) != 0) {
            ok = false;
            continue;
        }
        if (S_ISDIR(info.st_mode)) {
            if (!RemoveFolder(child)) {
                ok = false;
            }
        } else if (::remove(child.c_str()) != 0) {
            ok = false;
        }
    }
    closedir(dir);

    if (rmdir(realPath.c_str()) != 0) {
        ok = false;
    }
    return ok;
}

void AppStoreScreen::RequestUninstall() {
    const store::Package *package = CurrentPackage();
    if (!package || IsThisApp(*package)) {
        return;
    }

    mUninstallConfirmSel  = 0;
    mShowUninstallConfirm = true;
}

void AppStoreScreen::PerformUninstall() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    const size_t index      = CurrentPackageIndex();
    const std::string title = package->title;

    const auto failed = [this](const char *reason, const char *message) {
        WHBLogPrintf("[store] uninstall failed: %s", reason);
        mInstallError     = message;
        mErrorTitle       = "The uninstall failed.";
        mShowInstallError = true;
    };

    const std::vector<std::string> manifest = ReadInstalledManifest(package->name);
    if (!manifest.empty()) {
        bool failedAny = false;
        for (const std::string &file : manifest) {
            const std::string full = std::string(kSdReal) + "/" + file;
            struct stat info {};
            if (stat(full.c_str(), &info) != 0) {
                continue;
            }
            if (::remove(full.c_str()) != 0) {
                WHBLogPrintf("[store] could not delete %s", full.c_str());
                failedAny = true;
                continue;
            }
            RemoveEmptyParents(file);
        }
        if (failedAny) {
            failed(package->name.c_str(), "The app could not be deleted.");
            return;
        }
        WHBLogPrintf("[store] removed files of %s", package->name.c_str());
    } else {
        const InstalledAppEntry app = FindInstalledApp(*package);
        std::vector<std::string> pluginFiles;
        if (app.name.empty() && !ReadInstalledVersion(package->name).empty()) {
            for (const std::string &file : FindLegacyPluginFiles(*package)) {
                struct stat info {};
                if (stat((std::string(kSdReal) + "/" + file).c_str(), &info) == 0) {
                    pluginFiles.push_back(file);
                }
            }
        }
        if (app.name.empty() && pluginFiles.empty()) {
            failed("app not found",
                   "The app could not be found on the SD card, so nothing was deleted.");
            return;
        }

        bool removed = true;
        if (!app.name.empty()) {
            const std::string realPath = std::string(kSdReal) + "/wiiu/apps/" + app.name;
            if (app.shared) {
                bool removedAny = false;
                bool failedFile = false;
                for (size_t i = 0; i < app.shared->fileCount; i++) {
                    const std::string filePath = realPath + "/" + app.shared->files[i];
                    struct stat info {};
                    if (stat(filePath.c_str(), &info) != 0) {
                        continue;
                    }
                    if (::remove(filePath.c_str()) == 0) {
                        removedAny = true;
                    } else {
                        failedFile = true;
                    }
                }
                if (!failedFile) {
                    rmdir(realPath.c_str());
                    removed = removedAny;
                } else {
                    removed = false;
                }
            } else if (app.isFile) {
                removed = (std::remove(realPath.c_str()) == 0);
            } else {
                removed = RemoveFolder(realPath);
            }
            if (removed) {
                WHBLogPrintf("[store] removed %s", realPath.c_str());
            }
        }

        bool failedPlugin = false;
        for (const std::string &file : pluginFiles) {
            const std::string full = std::string(kSdReal) + "/" + file;
            if (::remove(full.c_str()) == 0) {
                RemoveEmptyParents(file);
                WHBLogPrintf("[store] removed %s", full.c_str());
            } else {
                failedPlugin = true;
            }
        }
        if (!removed || failedPlugin) {
            failed(package->name.c_str(), "The app could not be deleted.");
            return;
        }
    }

    sScanJob.reset();
    LaunchFileCache().clear();

    RemoveInstalledManifest(package->name);
    RemoveInstalledVersion(package->name);
    RemoveOfficialPackageInfo(package->name);
    if (index < mInstalled.size()) {
        mInstalled[index] = 0;
    }
    if (index < mUpdate.size()) {
        mUpdate[index] = 0;
    }
    if (sPrefetchReady && sPrefetchList.size() == mPackages.size()
        && index < sPrefetchInstalled.size()) {
        sPrefetchInstalled[index] = 0;
    }
    if (sPrefetchReady && sPrefetchList.size() == mPackages.size()
        && index < sPrefetchUpdate.size()) {
        sPrefetchUpdate[index] = 0;
    }

    mInstalledSomething = true;
    mStatusText         = title + " uninstalled.";
    mStatusUntil        = SDL_GetTicks() + 6000;

    RebuildVisible();
    mDetail = mVisible.size();
    for (size_t i = 0; i < mVisible.size(); i++) {
        if (mPackages[mVisible[i]].name == package->name) {
            mDetail = i;
            break;
        }
    }
    if (mDetail >= mVisible.size()) {
        mDetail = mVisible.empty() ? 0 : mVisible.size() - 1;
    }
    mSelected = mDetail;
}

void AppStoreScreen::DrawUninstallConfirm() {
    const store::Package *package = CurrentPackage();
    const ConfirmBox      box     = UninstallConfirmBox();

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    Gfx::DrawPanel(box.x, box.y, box.w, box.h);

    Gfx::Print(box.x + box.w / 2, box.y + 80, 34, Gfx::COLOR_WHITE, "Uninstall this app?",
               Gfx::ALIGN_CENTER);

    const std::string name = package ? package->title : std::string("This app");
    Gfx::Print(box.x + box.w / 2, box.y + 150, 26, Gfx::COLOR_ALT_TEXT,
               Gfx::TruncateToWidth(name + " leaves the SD card.", 26, box.w - 120),
               Gfx::ALIGN_CENTER);

    const bool focusNo  = (mUninstallConfirmSel == 0);
    const bool focusYes = (mUninstallConfirmSel == 1);

    Gfx::DrawRectRounded(box.noX, box.buttonY, box.buttonW, box.buttonH, 16,
                         focusNo ? Gfx::COLOR_ACCENT : Gfx::COLOR_BARS);
    if (focusNo) {
        Gfx::DrawHighlightOutline(box.noX, box.buttonY, box.buttonW, box.buttonH, 16, 6,
                                  Gfx::COLOR_ACCENT);
    } else {
        Gfx::DrawRoundedOutline(box.noX, box.buttonY, box.buttonW, box.buttonH, 16,
                                Gfx::COLOR_HIGHLIGHTED, 4, Gfx::COLOR_BARS);
    }
    Gfx::Print(box.noX + box.buttonW / 2, box.buttonY + box.buttonH / 2, 28,
               focusNo ? Gfx::COLOR_WHITE : Gfx::COLOR_TEXT, "No", Gfx::ALIGN_CENTER);

    Gfx::DrawRectRounded(box.yesX, box.buttonY, box.buttonW, box.buttonH, 16, kUninstallFill);
    if (focusYes) {
        Gfx::DrawHighlightOutline(box.yesX, box.buttonY, box.buttonW, box.buttonH, 16, 6,
                                  kUninstallFill);
    } else {
        Gfx::DrawRoundedOutline(box.yesX, box.buttonY, box.buttonW, box.buttonH, 16,
                                Gfx::COLOR_HIGHLIGHTED, 4, kUninstallFill);
    }
    Gfx::Print(box.yesX + box.buttonW / 2, box.buttonY + box.buttonH / 2, 28,
               Gfx::COLOR_FIXED_WHITE, "Uninstall", Gfx::ALIGN_CENTER);

    DrawBottomBar("Left/Right: Select  A: Choose  B: Cancel", "", "", mPointerHint);
}

void AppStoreScreen::OpenChangelog() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    const ChangelogBox box = ChangelogModalBox();
    if (HasChangelogText(package->changelog)) {
        mChangelogLines = WrapText(package->changelog, 26, box.textW);
    } else {
        mChangelogLines.clear();
    }
    if (mChangelogLines.empty()) {
        mChangelogLines.push_back("This app has no changelog.");
    }

    const int total = static_cast<int>(mChangelogLines.size()) * box.lineH;
    mChangelogScrollMax = std::max(0, total - box.textH);
    mChangelogScroll    = 0;
    mShowChangelog      = true;
}

void AppStoreScreen::ScrollChangelog(int pixels) {
    if (mChangelogScrollMax <= 0) {
        mChangelogScroll = 0;
        return;
    }
    mChangelogScroll = std::clamp(mChangelogScroll + pixels, 0, mChangelogScrollMax);
}

void AppStoreScreen::DrawChangelogModal() {
    const store::Package *package = CurrentPackage();
    const ChangelogBox    box     = ChangelogModalBox();

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    Gfx::DrawPanel(box.x, box.y, box.w, box.h);

    Gfx::Print(box.x + box.w / 2, box.y + 54, 34, Gfx::COLOR_WHITE, "Changelog",
               Gfx::ALIGN_CENTER);

    std::string subtitle = package ? package->title : std::string();
    if (package && !package->version.empty()) {
        subtitle += "  v" + package->version;
    }
    if (!subtitle.empty()) {
        Gfx::Print(box.x + box.w / 2, box.y + 94, 24, Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(subtitle, 24, box.w - 100), Gfx::ALIGN_CENTER);
    }

    mChangelogScroll = std::clamp(mChangelogScroll, 0, mChangelogScrollMax);

    if (box.textH > 0) {
        const SDL_Rect clip{box.textX, box.textY, box.textW, box.textH};
        SDL_RenderSetClipRect(Gfx::GetRenderer(), &clip);

        const int bottom = box.textY + box.textH;
        for (size_t i = 0; i < mChangelogLines.size(); i++) {
            const int lineY = box.textY + static_cast<int>(i) * box.lineH - mChangelogScroll;
            if (lineY + box.lineH <= box.textY) {
                continue;
            }
            if (lineY >= bottom) {
                break;
            }
            Gfx::Print(box.textX, lineY, 26, Gfx::COLOR_TEXT, mChangelogLines[i],
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_TOP);
        }

        SDL_RenderSetClipRect(Gfx::GetRenderer(), nullptr);
    }

    if (mChangelogScrollMax > 0) {
        const int total  = static_cast<int>(mChangelogLines.size()) * box.lineH;
        const int barX   = box.x + box.w - 36;
        const int barW   = 6;
        const int thumbH = std::max(40, (box.textH * box.textH) / std::max(1, total));
        const int thumbY = box.textY
                         + ((box.textH - thumbH) * mChangelogScroll) / mChangelogScrollMax;
        Gfx::DrawRectRounded(barX, box.textY, barW, box.textH, 3, Gfx::COLOR_BAR_BOTTOM_TOP);
        Gfx::DrawRectRounded(barX, thumbY, barW, thumbH, 3, Gfx::COLOR_TEXT);
    }

    DrawCenteredHints("B: Close  Up/Down: Scroll", box.x + box.w / 2, box.y + box.h - 36, 26, 20);
}

void AppStoreScreen::DrawDetail() {
    const store::Package *package = CurrentPackage();
    if (!package) {
        return;
    }

    const bool installed = CurrentInstalled();
    const bool canUpdate = CurrentUpdateAvailable();

    DrawTopBar(package->title.c_str(),
               ("by " + (package->author.empty() ? std::string("Unknown author")
                                                 : package->author)).c_str());
    DrawLeaveHint(package->title.c_str());

    const int leftX = DETAIL_LEFT_X;
    const int leftY = DETAIL_LEFT_Y;
    const int leftW = DETAIL_LEFT_W;
    const int leftH = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT - leftY - 40;
    Gfx::DrawRectRounded(leftX, leftY, leftW, leftH, 20, Gfx::COLOR_BARS);

    if (mDetailColumn == 0) {
        Gfx::DrawHighlightOutline(leftX, leftY, leftW, leftH, 20, 4, Gfx::COLOR_BARS);
    } else {
        Gfx::DrawRoundedOutline(leftX, leftY, leftW, leftH, 20, Gfx::COLOR_BARS, 4,
                                Gfx::COLOR_BARS);
    }

    std::string body = package->details.empty() ? package->description : package->details;
    if (body.empty()) {
        body = "This app has no description.";
    }

    if (mWrapSource != body) {
        mWrapLines  = WrapText(body, DETAIL_TEXT_SIZE, leftW - DETAIL_PAD * 2);
        mWrapSource = body;
    }

    const DetailLayout layout = GetDetailLayout(*package);

    DrawPicture(layout.bannerX, layout.bannerY, layout.bannerW, layout.bannerH,
                "banner-" + package->name, store::BannerUrl(*package), true);

    Gfx::Print(layout.bannerX, layout.headingY, 30, Gfx::COLOR_TEXT, "About this app",
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    mDetailScrollMax = std::max(0, layout.contentTotal - layout.contentH);
    mDetailScroll    = std::clamp(mDetailScroll, 0, mDetailScrollMax);

    DrawContent(*package, layout);

    if (mDetailScrollMax > 0 && layout.contentTotal > 0 && layout.contentH > 0) {
        const int barX   = leftX + leftW - 24;
        const int barW   = 6;
        const int thumbH = std::max(40, (layout.contentH * layout.contentH) / layout.contentTotal);
        const int thumbY = layout.contentY
                         + ((layout.contentH - thumbH) * mDetailScroll) / mDetailScrollMax;
        Gfx::DrawRectRounded(barX, layout.contentY, barW, layout.contentH, 3,
                             Gfx::COLOR_BAR_BOTTOM_TOP);
        Gfx::DrawRectRounded(barX, thumbY, barW, thumbH, 3, Gfx::COLOR_TEXT);
    }

    const int rightX = leftX + leftW + 40;
    const int rightW = static_cast<int>(Gfx::SCREEN_WIDTH) - rightX - 60;
    Gfx::DrawRectRounded(rightX, leftY, rightW, leftH, 20, Gfx::COLOR_BARS);

    const int iconSize = 220;
    const int iconX    = rightX + (rightW - iconSize) / 2;
    const int iconY    = leftY + 36;
    DrawIcon(iconX, iconY, iconSize, *package);

    struct Fact {
        const char *label;
        std::string value;
    };
    const Fact facts[] = {
        {"Version",   package->version.empty() ? std::string("-") : package->version},
        {"Updated",   package->updated.empty() ? std::string("-") : package->updated},
        {"Category",  package->category.empty() ? std::string("-") : package->category},
        {"Download",  SizeText(package->downloadBytes)},
        {"Installed", SizeText(package->extractedBytes)},
        {"Downloads", CountText(package->downloads)},
    };

    int factY = iconY + iconSize + 40;
    for (const Fact &fact : facts) {
        Gfx::Print(rightX + 40, factY, 26, Gfx::COLOR_ALT_TEXT, fact.label,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(rightX + rightW - 40, factY, 26, Gfx::COLOR_TEXT,
                   Gfx::TruncateToWidth(fact.value, 26, rightW - 260),
                   Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        factY += 44;
    }

    const DetailButtons buttons = GetDetailButtons(*package, installed, canUpdate);
    if (!buttons.install && mDetailButton == 1) {
        mDetailButton = buttons.launch ? 0 : 2;
    }
    if (!buttons.launch && mDetailButton == 0) {
        mDetailButton = buttons.install ? 1 : 2;
    }
    if (!buttons.uninstall && mDetailButton == 2) {
        mDetailButton = buttons.launch ? 0 : 1;
    }

    const bool focusButtons   = (mDetailColumn == 1);
    const bool focusInstall   = focusButtons && (mDetailButton == 1);
    const bool focusLaunch    = focusButtons && buttons.launch && (mDetailButton == 0);
    const bool focusUninstall = focusButtons && buttons.uninstall && (mDetailButton == 2);

    int hover = -1;
    if (mPointerValid) {
        const auto inside = [this](int x, int y, int w, int h) {
            return mPointerX >= x && mPointerX < x + w && mPointerY >= y && mPointerY < y + h;
        };
        if (buttons.launch && inside(buttons.x, buttons.launchY, buttons.w, buttons.launchH)) {
            hover = 0;
        } else if (buttons.uninstall
                   && inside(buttons.x, buttons.uninstallY, buttons.w, buttons.uninstallH)) {
            hover = 2;
        } else if (buttons.install
                   && inside(buttons.x, buttons.installY, buttons.w, buttons.installH)) {
            hover = 1;
        }
    }

    if (buttons.install) {
        Gfx::DrawRectRounded(buttons.x, buttons.installY, buttons.w, buttons.installH, 16,
                             Gfx::COLOR_ACCENT);
        if (focusInstall || hover == 1) {
            Gfx::DrawHighlightOutline(buttons.x, buttons.installY, buttons.w, buttons.installH, 16,
                                      6, Gfx::COLOR_ACCENT);
        } else {
            Gfx::DrawRoundedOutline(buttons.x, buttons.installY, buttons.w, buttons.installH, 16,
                                    Gfx::COLOR_HIGHLIGHTED, 4, Gfx::COLOR_ACCENT);
        }
        Gfx::Print(buttons.x + buttons.w / 2, buttons.installY + buttons.installH / 2, 28,
                   Gfx::COLOR_FIXED_WHITE, installed ? "Update" : "Install", Gfx::ALIGN_CENTER);
    }

    if (buttons.launch) {
        Gfx::DrawRectRounded(buttons.x, buttons.launchY, buttons.w, buttons.launchH, 16,
                             Gfx::COLOR_ACCENT);
        if (focusLaunch || hover == 0) {
            Gfx::DrawHighlightOutline(buttons.x, buttons.launchY, buttons.w, buttons.launchH, 16,
                                      6, Gfx::COLOR_ACCENT);
        } else {
            Gfx::DrawRoundedOutline(buttons.x, buttons.launchY, buttons.w, buttons.launchH, 16,
                                    Gfx::COLOR_HIGHLIGHTED, 4, Gfx::COLOR_ACCENT);
        }
        Gfx::Print(buttons.x + buttons.w / 2, buttons.launchY + buttons.launchH / 2, 26,
                   Gfx::COLOR_FIXED_WHITE, "Launch", Gfx::ALIGN_CENTER);
    }

    if (buttons.uninstall) {
        Gfx::DrawRectRounded(buttons.x, buttons.uninstallY, buttons.w, buttons.uninstallH, 16,
                             kUninstallFill);
        if (focusUninstall || hover == 2) {
            Gfx::DrawHighlightOutline(buttons.x, buttons.uninstallY, buttons.w, buttons.uninstallH,
                                      16, 6, kUninstallFill);
        } else {
            Gfx::DrawRoundedOutline(buttons.x, buttons.uninstallY, buttons.w, buttons.uninstallH,
                                    16, Gfx::COLOR_HIGHLIGHTED, 4, kUninstallFill);
        }
        Gfx::Print(buttons.x + buttons.w / 2, buttons.uninstallY + buttons.uninstallH / 2, 26,
                   Gfx::COLOR_FIXED_WHITE, "Uninstall", Gfx::ALIGN_CENTER);
    }

    DrawStatusToast();

    DrawBottomBar(BottomBarLeftHint(), "", BottomBarRightHint(), mPointerHint, nullptr, true);
}

void AppStoreScreen::DrawOptions() {
    const int width  = 620;
    const int rowH   = 92;
    const int height = 120 + OPT_COUNT * rowH;
    const int x      = static_cast<int>(Gfx::SCREEN_WIDTH) - width - 40;
    const int y      = 110;

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 120});
    Gfx::DrawPanel(x, y, width, height, 18, 4);
    Gfx::Print(x + 34, y + 50, 30, Gfx::COLOR_WHITE, "Options",
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    const char *labels[OPT_COUNT] = {"Filter", "Sort", "Order", "Search"};
    const std::string searchValue = mQuery.empty() ? std::string("")
                                                  : ("\"" + mQuery + "\"");
    const char *values[OPT_COUNT] = {kFilterNames[mFilter], kSortNames[mSort], kOrderNames[mOrder],
                                     searchValue.c_str()};

    for (int row = 0; row < OPT_COUNT; row++) {
        const int rowY = y + 96 + row * rowH;
        const bool selected = (row == mOptionRow);
        if (selected) {
            Gfx::DrawHighlightOutline(x + 18, rowY, width - 36, rowH - 16, 14, 4,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        Gfx::Print(x + 44, rowY + (rowH - 16) / 2, 26, Gfx::COLOR_TEXT, labels[row],
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(x + width - 44, rowY + (rowH - 16) / 2, 26, Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(values[row], 26, width - 320),
                   Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
    }

    DrawBottomBar(BottomBarLeftHint(), "", BottomBarRightHint(), mPointerHint, nullptr, true);
}

void AppStoreScreen::DrawInstallModal() {
    const int width  = 1000;
    const int height = 320;
    const int x      = (static_cast<int>(Gfx::SCREEN_WIDTH) - width) / 2;
    const int y      = (static_cast<int>(Gfx::SCREEN_HEIGHT) - height) / 2;

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    Gfx::DrawPanel(x, y, width, height);

    const int phase = mInstall ? mInstall->phase.load() : 0;
    const uint32_t done  = mInstall ? mInstall->done.load() : 0;
    const uint32_t total = mInstall ? mInstall->total.load() : 0;

    Gfx::Print(x + width / 2, y + 60, 34, Gfx::COLOR_WHITE,
               mInstall ? mInstall->title : std::string(), Gfx::ALIGN_CENTER);
    Gfx::Print(x + width / 2, y + 120, 26, Gfx::COLOR_ALT_TEXT,
               phase == 0 ? "Downloading..." : "Installing...", Gfx::ALIGN_CENTER);

    const int barWidth  = width - 200;
    const int barHeight = 34;
    const int barX      = x + 100;
    const int barY      = y + 180;

    Gfx::DrawRectRounded(barX, barY, barWidth, barHeight, barHeight / 2, Gfx::COLOR_BARS);

    int percent = 0;
    if (total > 0) {
        percent = static_cast<int>((static_cast<uint64_t>(done) * 100) / total);
        percent = std::clamp(percent, 0, 100);
    }
    if (percent > 0) {
        const int fillWidth = std::max(barHeight, (barWidth * percent) / 100);
        Gfx::DrawRectRounded(barX, barY, fillWidth, barHeight, barHeight / 2,
                             Gfx::COLOR_ACCENT);
    }

    char text[64];
    if (total > 0) {
        std::snprintf(text, sizeof(text), "%d%%", percent);
    } else {
        std::snprintf(text, sizeof(text), "%s", " ");
    }
    Gfx::Print(barX + barWidth / 2, barY + barHeight / 2, 24, Gfx::COLOR_WHITE, text,
               Gfx::ALIGN_CENTER);

    Gfx::Print(x + width / 2, y + height - 40, 20, Gfx::COLOR_ALT_TEXT,
               "Keep the console on until this finishes.", Gfx::ALIGN_CENTER);
}

void AppStoreScreen::DrawLeaveHint(const char *title) {
    constexpr int TITLE_SIZE = 35;
    constexpr int TEXT_SIZE  = 26;
    static constexpr const char *kGlyph = "\xee\x80\x84";
    static constexpr const char *kLabel = "File manager";

    const int budget = sTopBarClockLeft - 40 - 60;
    const std::string shown = title ? Gfx::TruncateToWidth(title, TITLE_SIZE, budget)
                                    : std::string();
    const int glyphWidth = Gfx::GetIconTextWidth(TEXT_SIZE, kGlyph);
    const int labelWidth = Gfx::GetTextWidth(TEXT_SIZE, kLabel);
    const int x          = 40 + Gfx::GetTextWidth(TITLE_SIZE, shown) + 18;

    const int limit = static_cast<int>(Gfx::SCREEN_WIDTH) / 2 - 240;
    if (x + glyphWidth + 8 + labelWidth > limit) {
        gLeaveHintW = 0;
        return;
    }

    gLeaveHintX = x - 10;
    gLeaveHintW = glyphWidth + 8 + labelWidth + 20;

    Gfx::PrintIcon(x, 40, TEXT_SIZE, Gfx::COLOR_ALT_TEXT, kGlyph,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    Gfx::Print(x + glyphWidth + 8, 40, TEXT_SIZE, Gfx::COLOR_TEXT, kLabel,
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
}

const char *AppStoreScreen::BottomBarLeftHint() const {
    if (mLoad || mWaitingScan) {
        return "";
    }
    if (!mLoadError.empty()) {
        return "Y: Retry";
    }
    if (mView == View::Detail) {
        const store::Package *package = CurrentPackage();
        if (!package) {
            return "";
        }
        if (mDetailColumn != 1) {
            return "Right: Actions  Y: Changelog  B: Back";
        }
        if (!CurrentInstalled()) {
            return "Left: Text  A: Install  Y: Changelog  B: Back";
        }

        return "Left: Info  Up/Down: Select  Y: Changelog  B: Back";
    }

    if (!mQuery.empty()) {
        return "A: Select  Y: Clear  X: Options";
    }
    return "A: Select  X: Options";
}

const char *AppStoreScreen::BottomBarRightHint() const {
    if (mLoad || !mLoadError.empty() || mView != View::Detail) {
        return "B: Back";
    }
    return "";
}

void AppStoreScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BACKGROUND);

    if (mLoad || mWaitingScan) {
        DrawTopBar("App Store", "Loading...");
        DrawLeaveHint("App Store");
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 40, 38, Gfx::COLOR_TEXT,
                   "Loading...", Gfx::ALIGN_CENTER);
        DrawBottomBar(BottomBarLeftHint(), "", BottomBarRightHint(), mPointerHint, nullptr, true);
        return;
    }

    if (!mLoadError.empty()) {
        DrawTopBar("App Store", "Not loaded");
        DrawLeaveHint("App Store");
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 - 60, 38, Gfx::COLOR_TEXT,
                   "The app list did not load.", Gfx::ALIGN_CENTER);
        Gfx::Print(Gfx::SCREEN_WIDTH / 2, Gfx::SCREEN_HEIGHT / 2 + 10, 26, Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(mLoadError, 26, static_cast<int>(Gfx::SCREEN_WIDTH) - 200),
                   Gfx::ALIGN_CENTER);
        DrawBottomBar(BottomBarLeftHint(), "", BottomBarRightHint(), mPointerHint, nullptr, true);
        return;
    }

    if (mView == View::Detail) {
        DrawDetail();
    } else {
        std::string info = "0 / 0";
        if (!mVisible.empty()) {
            info = std::to_string(mSelected + 1) + " / " + std::to_string(mVisible.size());
        }
        if (!mQuery.empty()) {
            info = "\"" + Gfx::TruncateToWidth(mQuery, 30, 420) + "\"   " + info;
        }
        DrawTopBar("App Store", info.c_str());
        DrawLeaveHint("App Store");
        DrawGrid();
        DrawStatusToast();
        DrawBottomBar(BottomBarLeftHint(), "", BottomBarRightHint(), mPointerHint, nullptr, true);
    }

    if (mOptionsOpen) {
        DrawOptions();
    }

    if (mInstall) {
        DrawInstallModal();
    }

    if (mShowInstallError) {
        const int width  = 900;
        const int height = 320;
        const int x      = (static_cast<int>(Gfx::SCREEN_WIDTH) - width) / 2;
        const int y      = (static_cast<int>(Gfx::SCREEN_HEIGHT) - height) / 2;

        Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
        Gfx::DrawPanel(x, y, width, height);
        Gfx::Print(x + width / 2, y + 80, 34, Gfx::COLOR_WHITE, mErrorTitle,
                   Gfx::ALIGN_CENTER);
        Gfx::Print(x + width / 2, y + 160, 26, Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(mInstallError, 26, width - 120), Gfx::ALIGN_CENTER);
        DrawCenteredHints("A: Close", x + width / 2, y + height - 40, 26, 20);
    }

    if (mShowUninstallConfirm) {
        DrawUninstallConfirm();
    }

    if (mShowChangelog) {
        DrawChangelogModal();
    }

    if (mViewerOpen) {
        DrawViewer();
    }

    if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

bool AppStoreScreen::Update(Input &input) {
    PollJobs();

    ApplyPointer(input);
    ApplyTouch(input);

    const uint32_t pressed = input.data.buttons_d;

    if (mShowChangelog) {
        if (pressed & (Input::BUTTON_B | Input::BUTTON_A | Input::BUTTON_Y
                       | Input::BUTTON_PLUS)) {
            mShowChangelog = false;
            sfx::play(sfx::Id::Back);
            return true;
        }

        const uint32_t now = SDL_GetTicks();
        float dt = (mLastTick > 0) ? (now - mLastTick) / 1000.0f : 0.016f;
        mLastTick = now;
        if (dt <= 0.0f || dt > 0.25f) {
            dt = 0.016f;
        }

        const bool downHeld = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
        const bool upHeld   = (input.data.buttons_h & Input::BUTTON_UP) != 0;

        int move = 0;
        if (pressed & Input::BUTTON_DOWN) {
            move         = 70;
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (pressed & Input::BUTTON_UP) {
            move         = -70;
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (downHeld || upHeld) {
            mHoldTimer += dt;
            if (mHoldTimer >= 0.25f) {
                mRepeatAccum += dt;
                while (mRepeatAccum >= 0.05f) {
                    mRepeatAccum -= 0.05f;
                    move += downHeld ? 26 : -26;
                }
            }
        } else {
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        }

        const float stick = input.data.leftStickY;
        if (stick > 0.35f || stick < -0.35f) {
            move += static_cast<int>(stick * 24.0f);
        }

        if (move != 0) {
            ScrollChangelog(move);
        }
        return true;
    }

    if (mShowUninstallConfirm) {
        if (pressed & (Input::BUTTON_UP | Input::BUTTON_DOWN | Input::BUTTON_LEFT
                       | Input::BUTTON_RIGHT)) {
            mUninstallConfirmSel = (mUninstallConfirmSel == 0) ? 1 : 0;
            sfx::play(sfx::Id::Move);
            return true;
        }
        if (pressed & (Input::BUTTON_A | Input::BUTTON_PLUS)) {
            const bool yes = (mUninstallConfirmSel == 1);
            mShowUninstallConfirm = false;
            if (yes) {
                sfx::play(sfx::Id::Select);
                PerformUninstall();
            } else {
                sfx::play(sfx::Id::Back);
            }
            return true;
        }
        if (pressed & Input::BUTTON_B) {
            mShowUninstallConfirm = false;
            sfx::play(sfx::Id::Back);
        }
        return true;
    }

    if (mViewerOpen) {
        const store::Package *package = CurrentPackage();
        const int shots = package ? ShotCount(*package) : 0;

        if (pressed & (Input::BUTTON_B | Input::BUTTON_PLUS)) {
            mViewerOpen = false;
            sfx::play(sfx::Id::Back);
            return true;
        }

        int step = 0;
        if (pressed & Input::BUTTON_RIGHT) {
            step = 1;
        } else if (pressed & Input::BUTTON_LEFT) {
            step = -1;
        } else if ((pressed & Input::BUTTON_A) && mPointerArrow != 0) {
            step = mPointerArrow;
        }

        if (step != 0 && shots > 0) {
            mViewerShot = ((mViewerShot - 1 + step) % shots + shots) % shots + 1;
            sfx::play(sfx::Id::Move);
        }
        return true;
    }

    if (mShowInstallError) {
        if (pressed & (Input::BUTTON_A | Input::BUTTON_B | Input::BUTTON_PLUS)) {
            mShowInstallError = false;
            sfx::play(sfx::Id::Back);
        }
        return true;
    }

    if (mInstall) {

        return true;
    }

    if (pressed & Input::BUTTON_L) {
        mShouldClose = true;
        sfx::play(sfx::Id::Back);
        return true;
    }

    if (mOptionsOpen) {
        if (pressed & (Input::BUTTON_B | Input::BUTTON_X | Input::BUTTON_PLUS)) {
            mOptionsOpen = false;
            mPointerHint       = -1;
            mPointerHintButton = 0;
            sfx::play(sfx::Id::Back);
            return true;
        }
        if (pressed & (Input::BUTTON_DOWN | Input::BUTTON_UP)) {
            const int step = (pressed & Input::BUTTON_DOWN) ? 1 : OPT_COUNT - 1;
            mOptionRow = (mOptionRow + step) % OPT_COUNT;
            sfx::play(sfx::Id::Move);
            return true;
        }

        int change = 0;
        int limit  = 1;
        if (mOptionRow == OPT_FILTER)     limit = FILTER_MAX;
        if (mOptionRow == OPT_SORT)       limit = SORT_MAX;
        if (mOptionRow == OPT_ORDER)      limit = ORDER_MAX;

        if (mOptionRow == OPT_SEARCH) {
            if (pressed & (Input::BUTTON_A | Input::BUTTON_PLUS)) {
                sfx::play(sfx::Id::Select);
                OpenSearchKeyboard();
                return true;
            }
            if (pressed & Input::BUTTON_Y) {
                mQuery.clear();
                mSelected = 0;
                mScroll   = 0;
                RebuildVisible();
                sfx::play(sfx::Id::Back);
            }
            return true;
        }

        if (pressed & (Input::BUTTON_RIGHT | Input::BUTTON_A)) {
            change = 1;
        } else if (pressed & Input::BUTTON_LEFT) {
            change = -1;
        }

        if (change != 0) {
            int value = 0;
            if (mOptionRow == OPT_FILTER)     value = mFilter;
            if (mOptionRow == OPT_SORT)       value = mSort;
            if (mOptionRow == OPT_ORDER)      value = mOrder;
            value = (value + change + limit) % limit;

            if (mOptionRow == OPT_FILTER)     mFilter = value;
            if (mOptionRow == OPT_SORT)       mSort = value;
            if (mOptionRow == OPT_ORDER)      mOrder = value;

            mSelected = 0;
            mScroll   = 0;
            RebuildVisible();
            sfx::play(sfx::Id::Select);
        }
        return true;
    }

    if (pressed & Input::BUTTON_B) {
        if (mView == View::Detail) {
            mView = View::Grid;
            sfx::play(sfx::Id::Back);
            return true;
        }
        mShouldClose = true;
        sfx::play(sfx::Id::Back);
        return true;
    }

    if (mLoad || mWaitingScan) {
        return true;
    }

    if (!mLoadError.empty()) {
        if (pressed & Input::BUTTON_Y) {
            mLoadError.clear();
            sfx::play(sfx::Id::Select);
            BeginLoad();
        }
        return true;
    }

    if (mView == View::Detail) {
        const store::Package *package = CurrentPackage();
        const bool installed    = package && CurrentInstalled();
        const bool canUpdate    = installed && CurrentUpdateAvailable();
        std::string startFile;
        const bool hasLaunch    = package && installed && LaunchFileOf(*package, startFile);
        const bool hasUninstall = package && installed && !IsThisApp(*package);
        const bool hasInstall   = package && (!installed || canUpdate);

        if (pressed & Input::BUTTON_Y) {
            OpenChangelog();
            sfx::play(sfx::Id::Select);
            return true;
        }
        if (!hasInstall && mDetailButton == 1) {
            mDetailButton = hasLaunch ? 0 : 2;
        }
        if (!hasLaunch && mDetailButton == 0) {
            mDetailButton = hasInstall ? 1 : 2;
        }
        if (!hasUninstall && mDetailButton == 2) {
            mDetailButton = hasLaunch ? 0 : 1;
        }

        int slots[3];
        int slotCount = 0;
        if (hasLaunch) {
            slots[slotCount++] = 0;
        }
        if (hasUninstall) {
            slots[slotCount++] = 2;
        }
        if (hasInstall) {
            slots[slotCount++] = 1;
        }

        if (pressed & Input::BUTTON_RIGHT) {
            if (mDetailColumn != 1) {
                mDetailColumn = 1;
                sfx::play(sfx::Id::Move);
            }
        } else if (pressed & Input::BUTTON_LEFT) {
            if (mDetailColumn != 0) {
                mDetailColumn = 0;
                sfx::play(sfx::Id::Move);
            }
        }

        if (mDetailColumn == 1) {
            if (pressed & (Input::BUTTON_UP | Input::BUTTON_DOWN)) {
                int at = 0;
                for (int i = 0; i < slotCount; i++) {
                    if (slots[i] == mDetailButton) {
                        at = i;
                    }
                }
                at = (pressed & Input::BUTTON_DOWN) ? (at + 1) % slotCount
                                                    : (at + slotCount - 1) % slotCount;
                mDetailButton = slots[at];
                sfx::play(sfx::Id::Move);
            }
        } else {

            const uint32_t now = SDL_GetTicks();
            float dt = (mLastTick > 0) ? (now - mLastTick) / 1000.0f : 0.016f;
            mLastTick = now;
            if (dt <= 0.0f || dt > 0.25f) {
                dt = 0.016f;
            }

            const bool downHeld = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
            const bool upHeld   = (input.data.buttons_h & Input::BUTTON_UP) != 0;

            int move = 0;
            if (pressed & Input::BUTTON_DOWN) {
                move         = 70;
                mHoldTimer   = 0.0f;
                mRepeatAccum = 0.0f;
            } else if (pressed & Input::BUTTON_UP) {
                move         = -70;
                mHoldTimer   = 0.0f;
                mRepeatAccum = 0.0f;
            } else if (downHeld || upHeld) {
                mHoldTimer += dt;
                if (mHoldTimer >= 0.25f) {
                    mRepeatAccum += dt;
                    while (mRepeatAccum >= 0.05f) {
                        mRepeatAccum -= 0.05f;
                        move += downHeld ? 26 : -26;
                    }
                }
            } else {
                mHoldTimer   = 0.0f;
                mRepeatAccum = 0.0f;
            }

            const float stick = input.data.leftStickY;
            if (stick > 0.35f || stick < -0.35f) {
                move += static_cast<int>(stick * 24.0f);
            }

            if (move != 0 && mDetailScrollMax > 0) {
                mDetailScroll = std::clamp(mDetailScroll + move, 0, mDetailScrollMax);
            }
        }

        if (mDetailColumn == 1 && (pressed & (Input::BUTTON_A | Input::BUTTON_PLUS))) {
            if (!package) {
                return true;
            }
            if (mDetailButton == 0 && hasLaunch) {
                sfx::play(sfx::Id::Select);
                LaunchCurrent();
                return true;
            }
            if (mDetailButton == 2 && hasUninstall) {
                sfx::play(sfx::Id::Select);
                RequestUninstall();
                return true;
            }
            if (hasInstall) {
                sfx::play(sfx::Id::Select);
                BeginInstall();
            }
        }
        return true;
    }

    const uint32_t now = SDL_GetTicks();
    float dt = (mLastTick > 0) ? (now - mLastTick) / 1000.0f : 0.016f;
    mLastTick = now;
    if (dt <= 0.0f || dt > 0.25f) {
        dt = 0.016f;
    }

    if ((pressed & Input::BUTTON_Y) && !mQuery.empty()) {
        mQuery.clear();
        mSelected = 0;
        mScroll   = 0;
        RebuildVisible();
        sfx::play(sfx::Id::Back);
        return true;
    }

    if (pressed & Input::BUTTON_X) {
        mOptionsOpen = true;
        mOptionRow   = OPT_FILTER;
        mPointerHint       = -1;
        mPointerHintButton = 0;
        sfx::play(sfx::Id::Select);
        return true;
    }

    if (pressed & (Input::BUTTON_A | Input::BUTTON_PLUS)) {
        if (!mVisible.empty()) {
            OpenDetail(mSelected);
            sfx::play(sfx::Id::Select);
        }
        return true;
    }

    const bool holdingDown = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
    const bool holdingUp   = (input.data.buttons_h & Input::BUTTON_UP) != 0;
    const bool holding     = holdingDown || holdingUp;

    int navDelta = 0;
    if (pressed & Input::BUTTON_DOWN) {
        navDelta     = 1;
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    } else if (pressed & Input::BUTTON_UP) {
        navDelta     = -1;
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    } else if (holding) {
        mHoldTimer += dt;
        if (mHoldTimer >= 0.3f) {
            const float interval = (mHoldTimer < 1.5f) ? 0.12f : 0.04f;
            mRepeatAccum += dt;
            while (mRepeatAccum >= interval) {
                mRepeatAccum -= interval;
                navDelta += holdingDown ? 1 : -1;
            }
        }
    } else {
        mHoldTimer   = 0.0f;
        mRepeatAccum = 0.0f;
    }

    int step = 0;
    if (navDelta > 0) {
        step = navDelta * COLS;
    } else if (navDelta < 0) {
        step = navDelta * COLS;
    } else if (pressed & Input::BUTTON_RIGHT) {
        step = 1;
    } else if (pressed & Input::BUTTON_LEFT) {
        step = -1;
    }

    if (step != 0 && !mVisible.empty()) {
        const long long wanted = static_cast<long long>(mSelected) + step;
        mSelected = static_cast<size_t>(std::clamp<long long>(wanted, 0,
                                                             static_cast<long long>(mVisible.size()) - 1));
        EnsureVisible();
        sfx::play(sfx::Id::Move);
    }

    return true;
}
