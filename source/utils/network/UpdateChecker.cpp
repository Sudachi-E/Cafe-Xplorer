#include "UpdateChecker.hpp"

#include "../../Gfx.hpp"
#include "FtpServer.hpp"
#include "UpdateNet.hpp"

#include <SDL.h>
#include <coreinit/thread.h>
#include <nn/acp.h>
#include <nn/act/client_cpp.h>
#include <rpxloader/rpxloader.h>
#include <sys/errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <whb/log.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

const std::string kCurrentVersion = "V3.1.1";

constexpr const char *kReleaseApiUrl =
    "https://api.github.com/repos/Sudachi-E/Cafe-Xplorer/releases/latest";
constexpr const char *kUserAgent  = "Cafe-Xplorer-WiiU";
constexpr const char *kApiHeaders = "X-GitHub-Api-Version: 2022-11-28";
constexpr const char *kReleaseDownloadPrefix =
    "https://github.com/Sudachi-E/Cafe-Xplorer/releases/download/";

constexpr uint32_t LED_PULSE_PATTERN = 1;

constexpr int BANNER_W      = 620;
constexpr int BANNER_H      = 132;
constexpr int BANNER_MARGIN = 40;
constexpr int BANNER_Y      = 100;

constexpr const char *kBundleName      = "Cafe-Xplorer.wuhb";
constexpr const char *kAppFolder       = "wiiu/apps/Cafe-Xplorer/";
constexpr const char *kFlatBundlePath  = "wiiu/apps/Cafe-Xplorer.wuhb";

UpdateInfo sInfo;

bool     sBannerActive = false;
uint32_t sBannerEndsMs = 0;

bool sAcpOwned = false;
bool sLedOn    = false;

OSThread sInstallThread;
uint8_t  sInstallStack[128 * 1024];
bool     sInstallRunning  = false;
volatile int sInstallStateValue = static_cast<int>(InstallState::Idle);
volatile int sInstallPercentValue = 0;
volatile int sInstallKbValue      = 0;
volatile int sInstallTotalKbValue = 0;
volatile bool sInstallCancel      = false;
std::string  sInstallMessage;
bool         sExitRequested = false;

UpdateInfo *volatile sPendingCheck = nullptr;
uint32_t sLaunchNoticeMs = 0;

bool     sAutoCheckWanted  = false;
bool     sAutoCheckStarted = false;
uint32_t sAutoCheckFromMs  = 0;

bool TimeReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

uint32_t PersistentId() {
    static uint32_t sPid     = 0;
    static bool     sQueried = false;
    if (sQueried) {
        return sPid;
    }
    sQueried = true;

    nn::act::Initialize();
    sPid = nn::act::GetPersistentId();
    for (uint8_t slot = 1; !sPid && slot <= 12; slot++) {
        sPid = nn::act::GetPersistentIdEx(slot);
    }
    nn::act::Finalize();
    return sPid;
}

void LedOn() {
    const uint32_t pid = PersistentId();
    if (!pid) {
        WHBLogPrintf("[Update] no account id, LED pulse skipped");
        return;
    }

    if (!sAcpOwned) {
        ACPInitialize();
        sAcpOwned = true;
    }

    ACPTurnOnDrcLed(pid, LED_PULSE_PATTERN);
    sLedOn = true;
    WHBLogPrintf("[Update] LED pulse on (pid %u)", pid);
}

void LedOff() {
    if (!sAcpOwned || !sLedOn) {
        return;
    }
    ACPTurnOffDrcLed();
    sLedOn = false;
}

void ReleaseAcp() {
    if (!sAcpOwned) {
        return;
    }

    if (!FtpServer::IsRunning()) {
        ACPFinalize();
    }
    sAcpOwned = false;
}

std::string JsonUnescape(const std::string &raw) {
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); i++) {
        const char c = raw[i];
        if (c != '\\' || i + 1 >= raw.size()) {
            out += c;
            continue;
        }
        const char escape = raw[++i];
        switch (escape) {
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += ' ';  break;
            case 'b':
            case 'f': break;
            case 'u': {
                if (i + 4 >= raw.size()) {
                    break;
                }
                unsigned code = 0;
                for (int digit = 1; digit <= 4; digit++) {
                    const char h = raw[i + digit];
                    code <<= 4;
                    if (h >= '0' && h <= '9')      code |= static_cast<unsigned>(h - '0');
                    else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                }

                i += 4;

                if (code >= 0x20 && code < 0x7f) {
                    out += static_cast<char>(code);
                }
                break;
            }
            default: out += escape; break;
        }
    }
    return out;
}

bool JsonString(const std::string &json, const char *key, size_t from,
                std::string &out, size_t *after) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle, from);
    if (pos == std::string::npos) {
        return false;
    }
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return false;
    }
    pos++;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        pos++;
    }
    if (pos >= json.size() || json[pos] != '"') {
        return false;
    }

    std::string raw;
    for (pos++; pos < json.size(); pos++) {
        const char c = json[pos];
        if (c == '\\' && pos + 1 < json.size()) {
            raw += c;
            raw += json[++pos];
            continue;
        }
        if (c == '"') {
            break;
        }
        raw += c;
    }

    out = JsonUnescape(raw);
    if (after) {
        *after = pos + 1;
    }
    return true;
}

std::string CleanChangelogLine(const std::string &source) {
    std::string line;
    for (char c : source) {
        if (c != '\r') line += c;
    }
    size_t start = line.find_first_not_of(" \t");
    if (start == std::string::npos) {
        return std::string();
    }
    line = line.substr(start);

    while (!line.empty() && (line[0] == '-' || line[0] == '*' || line[0] == '#')) {
        line.erase(line.begin());
        line.erase(0, line.find_first_not_of(' '));
    }
    if (line.empty()) {
        return std::string();
    }
    if (line.back() == ':') {
        line.pop_back();
    }

    std::string cleaned;
    for (size_t i = 0; i < line.size(); i++) {
        if (line[i] == '*' && i + 1 < line.size() && line[i + 1] == '*') {
            i++;
            continue;
        }
        if (line[i] == '`') {
            continue;
        }
        cleaned += line[i];
    }
    return cleaned;
}

std::string ToChangelogText(const std::string &body) {
    std::string out;
    size_t start = 0;
    while (start <= body.size()) {
        const size_t end = body.find('\n', start);
        const std::string line =
            body.substr(start, (end == std::string::npos) ? std::string::npos : end - start);
        const std::string cleaned = CleanChangelogLine(line);
        if (!cleaned.empty()) {
            if (!out.empty()) out += '\n';
            out += cleaned;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return out;
}

std::vector<int> VersionParts(const std::string &version) {
    std::vector<int> parts;
    long long current = -1;
    for (size_t i = 0; i <= version.size(); i++) {
        const char c = (i < version.size()) ? version[i] : '\0';
        if (c >= '0' && c <= '9') {
            if (current < 0) current = 0;
            current = current * 10 + (c - '0');
            continue;
        }
        if (current >= 0) {
            parts.push_back(static_cast<int>(current));
            current = -1;
        }
        if (c == '\0') {
            break;
        }
    }
    return parts;
}

bool IsNewer(const std::string &latest, const std::string &installed) {
    const std::vector<int> a = VersionParts(latest);
    if (a.empty()) {
        return false;
    }
    const std::vector<int> b = VersionParts(installed);
    const size_t count = std::max(a.size(), b.size());
    for (size_t i = 0; i < count; i++) {
        const int left  = (i < a.size()) ? a[i] : 0;
        const int right = (i < b.size()) ? b[i] : 0;
        if (left != right) {
            return left > right;
        }
    }
    return false;
}

long long JsonNumber(const std::string &json, const char *key, size_t from, size_t *after) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle, from);
    if (pos == std::string::npos) {
        return -1;
    }
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) {
        return -1;
    }
    pos++;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
        pos++;
    }
    long long value = 0;
    bool any = false;
    while (pos < json.size() && std::isdigit(static_cast<unsigned char>(json[pos]))) {
        value = value * 10 + (json[pos] - '0');
        any = true;
        pos++;
    }
    if (after) {
        *after = pos;
    }
    return any ? value : -1;
}

bool FindReleaseAsset(const std::string &json, const std::string &name,
                      std::string &url, long long &size, std::string &sha256) {
    const std::string key = "\"name\"";
    for (size_t found = json.find(key); found != std::string::npos;
         found = json.find(key, found + key.size())) {
        std::string value;
        if (!JsonString(json, "name", found, value, nullptr) || value != name) {
            continue;
        }

        const size_t begin = json.rfind('{', found);
        if (begin == std::string::npos) {
            return false;
        }
        int depth = 0;
        size_t end = std::string::npos;
        for (size_t i = begin; i < json.size(); i++) {
            if (json[i] == '{') {
                depth++;
            } else if (json[i] == '}' && --depth == 0) {
                end = i;
                break;
            }
        }
        if (end == std::string::npos) {
            return false;
        }

        if (!JsonString(json, "browser_download_url", begin, url, nullptr)) {
            return false;
        }
        const long long assetSize = JsonNumber(json, "size", begin, nullptr);
        size = (assetSize > 0) ? assetSize : 0;

        std::string digest;
        size_t digestEnd = 0;
        if (JsonString(json, "digest", begin, digest, &digestEnd) && digestEnd <= end) {
            const size_t colon = digest.find(':');
            std::string hex;
            for (size_t i = (colon == std::string::npos) ? 0 : colon + 1; i < digest.size(); i++) {
                const char c =
                    static_cast<char>(std::tolower(static_cast<unsigned char>(digest[i])));
                if (std::isxdigit(static_cast<unsigned char>(c))) {
                    hex += c;
                }
            }
            if (hex.size() == 64) {
                sha256 = hex;
            }
        }
        return true;
    }
    return false;
}

std::string DetectInstalledVersion();

bool FetchLatestRelease(UpdateInfo &info, std::string &error, int attempts,
                        long timeoutSeconds) {
    const int maxAttempts = (attempts < 1) ? 1 : attempts;
    std::string json;
    bool reached = false;
    for (int attempt = 1; attempt <= maxAttempts && !reached; attempt++) {
        if (attempt > 1) {
            usleep(2000 * 1000);
        }
        reached = UpdateNet::Get(kReleaseApiUrl, kApiHeaders, json, error, timeoutSeconds);
        if (!reached) {
            WHBLogPrintf("[Update] check attempt=%d failed: %s", attempt, error.c_str());
        }
    }
    if (!reached) {
        return false;
    }

    if (!JsonString(json, "tag_name", 0, info.latestVersion, nullptr)) {
        error = "GitHub's answer did not make sense";
        return false;
    }

    std::string body;
    if (JsonString(json, "body", 0, body, nullptr)) {
        info.changelog = ToChangelogText(body);
    }

    if (FindReleaseAsset(json, kBundleName, info.downloadUrl, info.downloadSize,
                         info.downloadSha256)) {

        if (info.downloadUrl.rfind(kReleaseDownloadPrefix, 0) != 0) {
            WHBLogPrintf("[Update] the bundle is not on the project's release page: %s",
                         info.downloadUrl.c_str());
            info.downloadUrl.clear();
        }
        if (info.downloadSize < (1 << 20) || info.downloadSize > (256 << 20)) {
            WHBLogPrintf("[Update] the bundle's size looks wrong (%lld bytes)",
                         info.downloadSize);
            info.downloadUrl.clear();
            info.downloadSize = 0;
        }
    } else {
        WHBLogPrintf("[Update] the release has no %s asset", kBundleName);
    }

    const std::string installedVersion = UpdateChecker::CurrentVersion();
    info.currentVersion                = installedVersion;
    info.available = !info.latestVersion.empty() &&
                     IsNewer(info.latestVersion, installedVersion);
    info.succeeded = true;
    return true;
}

const std::string &SdRoot() {
    static std::string sRoot;
    static bool sQueried = false;
    if (sQueried) {
        return sRoot;
    }
    sQueried = true;

    const char *candidates[] = {"sd:/", "storage_sd:/", "fs:/vol/external01/"};
    for (const char *candidate : candidates) {
        struct stat st;
        if (stat((std::string(candidate) + "wiiu").c_str(), &st) == 0) {
            sRoot = candidate;
            break;
        }
    }
    if (sRoot.empty()) {
        sRoot = "sd:/";
    }
    WHBLogPrintf("[Update] SD root is %s", sRoot.c_str());
    return sRoot;
}

std::string RunningBundlePath() {
    if (RPXLoader_InitLibrary() != RPX_LOADER_RESULT_SUCCESS) {
        return std::string();
    }
    char path[512] = {0};
    const RPXLoaderStatus status =
        RPXLoader_GetPathOfRunningExecutable(path, sizeof(path) - 1);
    RPXLoader_DeInitLibrary();

    if (status != RPX_LOADER_RESULT_SUCCESS || path[0] == '\0') {
        return std::string();
    }
    return SdRoot() + path;
}

std::string TargetPath() {
    struct stat st;
    const std::string running = RunningBundlePath();

    if (!running.empty() && stat(running.c_str(), &st) == 0) {
        return running;
    }

    const std::string root     = SdRoot();
    const std::string inFolder = root + kAppFolder + kBundleName;
    if (stat(inFolder.c_str(), &st) == 0) {
        return inFolder;
    }

    const std::string flat = root + kFlatBundlePath;
    if (stat(flat.c_str(), &st) == 0) {
        return flat;
    }

    mkdir((root + kAppFolder).c_str(), 0777);
    return inFolder;
}

bool ReadVersionMarker(const std::string &target, std::string &version) {
    struct stat bundle;
    if (stat(target.c_str(), &bundle) != 0) {
        return false;
    }

    const std::string marker = target + ".version";
    FILE *file = fopen(marker.c_str(), "rb");
    if (!file) {
        return false;
    }

    char tag[128] = {0};
    long long size = 0;
    long long mtime = 0;
    const bool readOk =
        fgets(tag, sizeof(tag), file) != nullptr &&
        fscanf(file, "%lld %lld", &size, &mtime) == 2;
    fclose(file);
    if (!readOk) {
        return false;
    }

    std::string value(tag);
    while (!value.empty() &&
           (value.back() == '\n' || value.back() == '\r' || value.back() == ' ')) {
        value.pop_back();
    }
    if (value.empty()) {
        return false;
    }
    if (size != static_cast<long long>(bundle.st_size) ||
        mtime != static_cast<long long>(bundle.st_mtime)) {
        WHBLogPrintf("[Update] version marker is for another bundle; ignoring it");
        return false;
    }
    version = value;
    return true;
}

void WriteVersionMarker(const std::string &target, const std::string &version) {
    struct stat bundle;
    if (stat(target.c_str(), &bundle) != 0) {
        WHBLogPrintf("[Update] could not read the new bundle's details");
        return;
    }

    const std::string marker = target + ".version";
    FILE *file = fopen(marker.c_str(), "wb");
    if (!file) {
        WHBLogPrintf("[Update] could not save the installed version");
        return;
    }
    fprintf(file, "%s\n%lld %lld\n", version.c_str(),
            static_cast<long long>(bundle.st_size),
            static_cast<long long>(bundle.st_mtime));
    fclose(file);
    WHBLogPrintf("[Update] installed version saved: %s", version.c_str());
}

std::string DetectInstalledVersion() {
    const std::string target = TargetPath();
    std::string version;
    if (ReadVersionMarker(target, version)) {
        WHBLogPrintf("[Update] installed version is %s (from the last install)",
                     version.c_str());
        return version;
    }
    return kCurrentVersion;
}

void SetInstallState(InstallState state) {
    if (state != InstallState::Done && state != InstallState::Failed) {
        sInstallMessage.clear();
    }
    sInstallStateValue = static_cast<int>(state);
}

bool LooksLikeBundle(const std::string &path) {
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) {
        return false;
    }
    char magic[4] = {0};
    const size_t read = fread(magic, 1, sizeof(magic), file);
    fclose(file);
    return read == sizeof(magic) && magic[0] == 'W' && magic[1] == 'U' &&
           magic[2] == 'H' && magic[3] == 'B';
}

void DownloadProgress(long long done, long long total) {
    sInstallKbValue = static_cast<int>(done / 1024);
    if (total <= 0) {
        return;
    }
    sInstallTotalKbValue = static_cast<int>(total / 1024);
    int percent = static_cast<int>((done * 100) / total);
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    sInstallPercentValue = percent;
}

bool ApplyBundle(const std::string &downloaded, const std::string &target,
                 std::string &error) {
    bool loaderReady = false;
    if (RPXLoader_InitLibrary() == RPX_LOADER_RESULT_SUCCESS) {
        loaderReady = true;
        RPXLoader_UnmountCurrentRunningBundle();
    } else {
        WHBLogPrintf("[Update] RPX loader unavailable, replacing the file as-is");
    }

    auto releaseLoader = [loaderReady]() {
        if (loaderReady) {
            RPXLoader_EnableContentRedirection();
            RPXLoader_DeInitLibrary();
        }
    };

    const std::string backup = target + ".bak";
    if (std::remove(backup.c_str()) != 0 && errno != ENOENT) {
        error = "Could not remove the kept older version";
        releaseLoader();
        return false;
    }

    if (std::rename(target.c_str(), backup.c_str()) != 0) {
        error = "Could not set the current version aside";
        releaseLoader();
        return false;
    }

    if (std::rename(downloaded.c_str(), target.c_str()) != 0) {
        const std::string why = strerror(errno);
        if (std::rename(backup.c_str(), target.c_str()) == 0) {
            error = "Could not put the new version in place (" + why + ")";
        } else {
            error = "Could not put the new version in place (" + why + "); " + backup +
                    " holds the one that was running";
        }
        releaseLoader();
        return false;
    }

    releaseLoader();
    return true;
}

int InstallThread(int, const char *[]) {
    const UpdateInfo info      = sInfo;
    const std::string target   = TargetPath();
    const std::string download = target + ".download";
    sInstallCancel = false;
    sInstallTotalKbValue =
        (info.downloadSize > 0) ? static_cast<int>(info.downloadSize / 1024) : 0;

    WHBLogPrintf("[Update] downloading %s -> %s", info.downloadUrl.c_str(),
                 download.c_str());

    std::string error;
    bool        installed = false;
    if (UpdateNet::Download(info.downloadUrl, info.downloadSize, download, error,
                            &sInstallCancel, DownloadProgress)) {
        SetInstallState(InstallState::Applying);

        long long   size = 0;
        std::string digest;
        if (!UpdateNet::Sha256File(download, digest, &size)) {
            error = "Could not read the download back";
        } else if (info.downloadSize > 0 && size != info.downloadSize) {
            error = "The download was not the size GitHub said";
        } else if (!LooksLikeBundle(download)) {
            error = "The download is not a Wii U app";
        } else if (info.downloadSha256.empty()) {
            WHBLogPrintf("[Update] the release published no checksum; the size and the "
                         "bundle magic were checked instead");
            installed = ApplyBundle(download, target, error);
        } else if (digest != info.downloadSha256) {
            error = "The download did not match GitHub's checksum";
        } else {
            installed = ApplyBundle(download, target, error);
        }

        if (installed) {
            WriteVersionMarker(target, info.latestVersion);
            sInstallPercentValue = 100;
            sInstallMessage = "Version " + info.latestVersion + " is installed";
            sInstallStateValue = static_cast<int>(InstallState::Done);
            sInstallRunning = false;
            WHBLogPrintf("[Update] installed %s at %s (%s)", info.latestVersion.c_str(),
                         target.c_str(), digest.c_str());
            return 0;
        }
    }

    std::remove(download.c_str());
    sInstallRunning = false;

    if (sInstallCancel) {
        sInstallCancel = false;
        sInstallMessage.clear();
        sInstallStateValue = static_cast<int>(InstallState::Idle);
        WHBLogPrintf("[Update] install cancelled");
        return 0;
    }

    sInstallMessage = error;
    sInstallStateValue = static_cast<int>(InstallState::Failed);
    WHBLogPrintf("[Update] install failed: %s", error.c_str());
    return 0;
}

int LaunchCheckThread(int, const char *[]) {
    UpdateInfo *info = new UpdateInfo();
    info->checked        = true;
    info->currentVersion = UpdateChecker::CurrentVersion();

    std::string error;

    for (int waited = 0; waited < 60000 && !UpdateNet::Connected(); waited += 100) {
        usleep(100 * 1000);
    }
    if (!UpdateNet::Connected()) {
        error = "The console is not connected to the internet";
        WHBLogPrintf("[Update] launch check skipped: no address after a minute");
    } else if (!FetchLatestRelease(*info, error, 3, 20)) {
        WHBLogPrintf("[Update] launch check failed: %s", error.c_str());
    }

    WHBLogPrintf("[Update] launch check: installed=%s latest=%s available=%d bundle=%s",
                 info->currentVersion.c_str(), info->latestVersion.c_str(),
                 info->available ? 1 : 0,
                 info->downloadUrl.empty() ? "none" : info->downloadUrl.c_str());

    sPendingCheck = info;
    return 0;
}

void StartCheckThread() {
    static OSThread thread;
    static uint8_t  stack[96 * 1024];
    if (!OSCreateThread(&thread, (OSThreadEntryPointFn)LaunchCheckThread, 0, nullptr,
                        stack + sizeof(stack), sizeof(stack), 16,
                        OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[Update] could not start the launch check");
        return;
    }
    OSResumeThread(&thread);
}

}

namespace UpdateChecker {

const std::string &CurrentVersion() {
    static std::string sVersion;
    static bool sQueried = false;
    if (!sQueried) {
        sQueried = true;
        sVersion = DetectInstalledVersion();
    }
    return sVersion;
}

const UpdateInfo &CheckNow() {

    if (sInfo.checked && sInfo.succeeded) {
        WHBLogPrintf("[Update] check reused: installed=%s latest=%s available=%d",
                     sInfo.currentVersion.c_str(), sInfo.latestVersion.c_str(),
                     sInfo.available ? 1 : 0);
        return sInfo;
    }

    UpdateInfo info;
    info.checked        = true;
    info.currentVersion = CurrentVersion();

    std::string error;

    if (!UpdateNet::Connected()) {
        error = "The console is not connected to the internet";
    } else if (!FetchLatestRelease(info, error, 1, 10)) {
        WHBLogPrintf("[Update] check failed: %s", error.c_str());
    }

    WHBLogPrintf("[Update] check: installed=%s latest=%s available=%d%s%s",
                 info.currentVersion.c_str(), info.latestVersion.c_str(),
                 info.available ? 1 : 0,
                 error.empty() ? "" : " error=", error.c_str());

    sInfo = info;

    // A fresh check starts a fresh install, unless one is already running
    if (!sInstallRunning) {
        SetInstallState(InstallState::Idle);
        sInstallPercentValue = 0;
    }
    return sInfo;
}

const UpdateInfo &Result() {
    return sInfo;
}

void StartLaunchCheck(uint32_t noticeMs) {

    CurrentVersion();

    sLaunchNoticeMs  = noticeMs;
    sAutoCheckWanted = true;
    sAutoCheckFromMs = SDL_GetTicks();
    WHBLogPrintf("[Update] launch check armed");
}

void StartBanner(uint32_t durationMs) {
    sBannerActive = true;
    sBannerEndsMs = SDL_GetTicks() + durationMs;
    LedOn();
    WHBLogPrintf("[Update] notice shown for %u ms", durationMs);
}

bool IsBannerVisible() {
    return sBannerActive && !TimeReached(SDL_GetTicks(), sBannerEndsMs);
}

void Update() {

    if (sAutoCheckWanted && !sAutoCheckStarted && !sInfo.succeeded &&
        UpdateNet::Connected() && (SDL_GetTicks() - sAutoCheckFromMs) > 20000) {
        sAutoCheckStarted = true;
        StartCheckThread();
    }

    UpdateInfo *pending = sPendingCheck;
    if (pending) {
        sPendingCheck = nullptr;
        sInfo = *pending;
        delete pending;

        if (sInfo.available && !sBannerActive) {
            StartBanner(sLaunchNoticeMs);
        }
    }

    if (!sBannerActive) {
        return;
    }

    if (!TimeReached(SDL_GetTicks(), sBannerEndsMs)) {
        return;
    }

    LedOff();
    ReleaseAcp();
    sBannerActive = false;
    WHBLogPrintf("[Update] notice retired");
}

void DrawBanner() {
    if (!IsBannerVisible()) {
        return;
    }

    const UpdateInfo &info = Result();
    const int x = static_cast<int>(Gfx::SCREEN_WIDTH) - BANNER_W - BANNER_MARGIN;

    Gfx::DrawRectFilled(x + 4, BANNER_Y + 4, BANNER_W, BANNER_H, SDL_Color{0x00, 0x00, 0x00, 0x40});
    Gfx::DrawRectRounded(x, BANNER_Y, BANNER_W, BANNER_H, 14, Gfx::COLOR_BARS);
    Gfx::DrawRectFilled(x, BANNER_Y, 8, BANNER_H, Gfx::COLOR_ACCENT);

    Gfx::Print(x + 34, BANNER_Y + 46, 32, Gfx::COLOR_TEXT,
               "Update available", Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    Gfx::Print(x + 34, BANNER_Y + 90, 22, Gfx::COLOR_ALT_TEXT,
               info.latestVersion + " - go to Settings > Network",
               Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
}

void StartInstall() {
    if (sInstallRunning) {
        return;
    }
    if (!sInfo.available || sInfo.downloadUrl.empty()) {
        sInstallMessage = "This release has no bundle to install";
        sInstallStateValue = static_cast<int>(InstallState::Failed);
        return;
    }

    sInstallRunning       = true;
    sInstallPercentValue  = 0;
    sInstallKbValue       = 0;
    sInstallTotalKbValue  = 0;
    sInstallCancel        = false;
    SetInstallState(InstallState::Downloading);

    if (!OSCreateThread(&sInstallThread, (OSThreadEntryPointFn)InstallThread, 0, nullptr,
                        sInstallStack + sizeof(sInstallStack), sizeof(sInstallStack), 16,
                        OS_THREAD_ATTRIB_DETACHED)) {
        sInstallRunning    = false;
        sInstallMessage    = "Could not start the download";
        sInstallStateValue = static_cast<int>(InstallState::Failed);
        WHBLogPrintf("[Update] could not start the install thread");
        return;
    }
    OSResumeThread(&sInstallThread);
    WHBLogPrintf("[Update] install started");
}

void CancelInstall() {
    // Only a download can be stopped
    if (sInstallStateValue == static_cast<int>(InstallState::Downloading)) {
        sInstallCancel = true;
        WHBLogPrintf("[Update] cancel requested");
    }
}

InstallState GetInstallState() {
    return static_cast<InstallState>(sInstallStateValue);
}

int InstallPercent() {
    return sInstallPercentValue;
}

int InstallDownloadedKb() {
    return sInstallKbValue;
}

int InstallTotalKb() {
    return sInstallTotalKbValue;
}

const std::string &InstallMessage() {
    return sInstallMessage;
}

void RequestExit() {
    sExitRequested = true;
}

bool ExitRequested() {
    return sExitRequested;
}

}
