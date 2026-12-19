#include "TitleInstaller.hpp"

#include "CommonKey.hpp"
#include "ForwarderConfig.hpp"
#include "WuhbReader.hpp"
#include "WupPacker.hpp"

#include <coreinit/mcp.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/title.h>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

// Embedded in the makefile using bin2o
#include "defaultIconTex_tga.h"
#include "defaultBootTvTex_tga.h"
#include "defaultBootDrcTex_tga.h"
#include "bootLogoTex_tga.h"
#include "bootMovie_h264.h"
#include "forwarder_loader_rpx.h"

namespace wup {

namespace {

constexpr uint64_t kTitleIdHigh = 0x0005000000000000ULL;

struct ThreadSlot {
    OSThread thread;
    alignas(16) uint8_t stack[128 * 1024];
};

bool StartWorkerThread(OSThreadEntryPointFn entry, int arg) {
    static ThreadSlot slots[2];
    static int next = 0;

    ThreadSlot& slot = slots[next];
    next = (next + 1) % 2;

    if (!OSCreateThread(&slot.thread, entry, arg, nullptr, slot.stack + sizeof(slot.stack),
                        sizeof(slot.stack), 16, OS_THREAD_ATTRIB_DETACHED)) {
        return false;
    }
    OSResumeThread(&slot.thread);
    return true;
}

std::string BaseName(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool EndsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string StripExtension(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    return (dot == std::string::npos || dot == 0) ? name : name.substr(0, dot);
}

std::string Trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' ||
                           text[begin] == '\r' || text[begin] == '\n')) {
        begin++;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                           text[end - 1] == '\r' || text[end - 1] == '\n')) {
        end--;
    }
    return text.substr(begin, end - begin);
}

bool ToSdRelative(const std::string& realPath, std::string& relative) {
    const char* prefixes[] = {"storage_sd:/", "sd:/", "fs:/vol/external01/"};
    for (const char* prefix : prefixes) {
        const size_t length = std::strlen(prefix);
        if (realPath.compare(0, length, prefix) == 0) {
            relative = realPath.substr(length);
            return true;
        }
    }
    if (realPath == "fs:/vol/external01") {
        relative.clear();
        return true;
    }
    return false;
}

std::string ToMcpPath(const std::string& realPath) {
    const char* prefixes[] = {"storage_sd:/", "sd:/", "fs:/vol/external01/"};
    for (const char* prefix : prefixes) {
        const size_t length = std::strlen(prefix);
        if (realPath.compare(0, length, prefix) == 0) {
            return "/vol/app_sd/" + realPath.substr(length);
        }
    }
    if (realPath == "fs:/vol/external01") {
        return "/vol/app_sd";
    }
    return realPath;
}

void RemoveDirectoryRecursive(const std::string& path) {
    DIR* dir = opendir(path.c_str());
    if (!dir) {
        return;
    }
    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        const std::string child = path + "/" + entry->d_name;
        struct stat info{};
        if (stat(child.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) {
            RemoveDirectoryRecursive(child);
        } else {
            std::remove(child.c_str());
        }
    }
    closedir(dir);
    rmdir(path.c_str());
}

bool CopyFile(const std::string& source, const std::string& destination,
              const std::shared_ptr<ForwarderInstallJob>& job, std::string& error) {
    struct stat info{};
    if (stat(source.c_str(), &info) != 0) {
        error = "Could not read the source file.";
        return false;
    }
    const uint64_t total = static_cast<uint64_t>(info.st_size);

    FILE* in = std::fopen(source.c_str(), "rb");
    if (!in) {
        error = "Could not open the source file.";
        return false;
    }
    FILE* out = std::fopen(destination.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        error = "Could not write to the SD card.";
        return false;
    }

    std::vector<uint8_t> buffer(64 * 1024);
    uint64_t copied = 0;
    bool ok = true;
    while (true) {
        if (job->cancel.load()) {
            error = "Cancelled.";
            ok = false;
            break;
        }
        const size_t count = std::fread(buffer.data(), 1, buffer.size(), in);
        if (count == 0) {
            if (std::ferror(in)) {
                error = "Could not read the source file.";
                ok = false;
            }
            break;
        }
        if (std::fwrite(buffer.data(), 1, count, out) != count) {
            error = "Could not write to the SD card.";
            ok = false;
            break;
        }
        copied += count;
        if (total > 0) {
            job->percent.store(static_cast<int>(copied * 100 / total));
        }
    }

    if (std::fclose(in) != 0 && ok) {
        error = "Could not read the source file.";
        ok = false;
    }
    if (std::fclose(out) != 0 && ok) {
        error = "Could not write to the SD card.";
        ok = false;
    }
    if (!ok) {
        std::remove(destination.c_str());
    }
    return ok;
}

uint32_t NextRandom() {
    static uint32_t state = 0;
    if (state == 0) {
        const uint64_t now = static_cast<uint64_t>(OSGetSystemTime());
        state = static_cast<uint32_t>(now ^ (now >> 32) ^ OSGetTitleID()) | 1u;
    }
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

uint32_t GenerateTitleIdLow(int mcpHandle) {
    for (int attempt = 0; attempt < 1000; attempt++) {

        const uint32_t low = 0x10000000u | (NextRandom() & 0x0FFFFFFFu);
        if (low == 0) {
            continue;
        }
        if (ForwarderConfigExists(low)) {
            continue;
        }
        MCPTitleListType info{};
        if (MCP_GetTitleInfo(mcpHandle, kTitleIdHigh | low, &info) == 0) {
            continue;
        }
        return low;
    }
    return 0;
}

struct InstallContext {
    std::atomic<bool> processing{true};
    std::atomic<int32_t> result{0};
};

void InstallCallback(MCPError err, void* data) {
    auto* context = static_cast<InstallContext*>(data);
    if (context->result.load() == 0) {
        context->result.store(static_cast<int32_t>(err));
    }
    context->processing.store(false);
}

int InstallThread(int arg, const char*[]) {
    auto* holder = reinterpret_cast<std::shared_ptr<ForwarderInstallJob>*>(
        static_cast<intptr_t>(arg));
    std::shared_ptr<ForwarderInstallJob> job = *holder;
    delete holder;

    std::string error;
    bool configWritten = false;
    bool sourceCopied = false;
    uint32_t titleIdLow = 0;
    std::string copiedPath;
    std::string tempDir;
    int mcpHandle = -1;

    auto cleanup = [&]() {
        if (!tempDir.empty()) {
            RemoveDirectoryRecursive(tempDir);
        }
        if (configWritten && titleIdLow != 0) {
            RemoveForwarderConfig(titleIdLow);
        }
        if (sourceCopied && !copiedPath.empty()) {
            std::remove(copiedPath.c_str());
            const size_t slash = copiedPath.find_last_of('/');
            if (slash != std::string::npos) {
                rmdir(copiedPath.substr(0, slash).c_str());
            }
        }
    };

    // This reads common key from the console.
    job->step.store(kStepPrepare);
    job->percent.store(0);
    uint8_t commonKey[16];
    if (!ReadCommonKey(commonKey, error)) {
        job->error = error;
        job->stage.store(2);
        return 0;
    }

    mcpHandle = MCP_Open();
    if (mcpHandle < 0) {
        job->error = "Could not open MCP. Start Aroma or Tiramisu.";
        job->stage.store(2);
        return 0;
    }

    titleIdLow = GenerateTitleIdLow(mcpHandle);
    if (titleIdLow == 0) {
        job->error = "Could not make a free title ID.";
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }
    job->titleIdLow = titleIdLow;

    const std::string sourceRealPath = job->sourceRealPath;
    const std::string fileName = BaseName(sourceRealPath);
    if (!EndsWith(Lower(fileName), ".wuhb")) {
        job->error = "Only .wuhb homebrew can be installed as forwarders.";
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }
    std::string relativePath;
    if (!ToSdRelative(sourceRealPath, relativePath)) {
        char folder[32];
        std::snprintf(folder, sizeof(folder), "%08X", titleIdLow);
        relativePath = std::string("wiiu/forwarders/") + folder + "/" + fileName;
        copiedPath = "storage_sd:/" + relativePath;
        EnsureDirectory("storage_sd:/wiiu");
        EnsureDirectory("storage_sd:/wiiu/forwarders");
        EnsureDirectory(std::string("storage_sd:/wiiu/forwarders/") + folder);
        job->step.store(kStepCopySource);
        job->percent.store(0);
        if (!CopyFile(sourceRealPath, copiedPath, job, error)) {
            if (job->cancel.load()) {
                cleanup();
                job->stage.store(3);
                return 0;
            }
            job->error = error;
            cleanup();
            MCP_Close(mcpHandle);
            job->stage.store(2);
            return 0;
        }
        sourceCopied = true;
    }
    if (job->cancel.load()) {
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(3);
        return 0;
    }

    job->step.store(kStepReadMeta);
    job->percent.store(0);
    std::string titleName;
    std::string publisher = "Cafe-Xplorer";
    std::vector<uint8_t> icon;
    std::vector<uint8_t> wuhbMovie;
    std::vector<uint8_t> wuhbLogo;
    std::vector<uint8_t> wuhbTv;
    std::vector<uint8_t> wuhbDrc;
    {
        WuhbInfo info;
        if (!ReadWuhbInfo(sourceRealPath, info, error)) {
            job->error = error;
            cleanup();
            MCP_Close(mcpHandle);
            job->stage.store(2);
            return 0;
        }
        if (!info.longName.empty()) {
            titleName = info.longName;
        } else if (!info.shortName.empty()) {
            titleName = info.shortName;
        }
        if (!info.author.empty()) {
            publisher = info.author;
        }
        if (!info.iconTga.empty()) {
            icon = std::move(info.iconTga);
        }
        if (!info.bootMovie.empty()) {
            wuhbMovie = std::move(info.bootMovie);
        }
        if (!info.bootLogoTex.empty()) {
            wuhbLogo = std::move(info.bootLogoTex);
        }
        if (!info.bootTvTex.empty()) {
            wuhbTv = std::move(info.bootTvTex);
        }
        if (!info.bootDrcTex.empty()) {
            wuhbDrc = std::move(info.bootDrcTex);
        }
    }
    if (titleName.empty()) {
        titleName = StripExtension(fileName);
    }
    titleName = Trim(titleName);
    if (titleName.empty()) {
        titleName = "Forwarder";
    }
    // Adds a suffix so the forwarder is easy to tell apart from Homebrew on Menu entries.
    {
        const std::string suffix = "(WUP)";
        const size_t limit = 64 - suffix.size();
        if (titleName.size() > limit) {
            size_t length = limit;
            while (length > 0 && (static_cast<uint8_t>(titleName[length]) & 0xC0) == 0x80) {
                length--;
            }
            titleName.resize(length);
            titleName = Trim(titleName);
        }
        titleName += suffix;
    }
    if (icon.empty()) {

        icon.assign(defaultIconTex_tga, defaultIconTex_tga + defaultIconTex_tga_size);
    }
    job->titleName = titleName;

    // Packs the title package.
    job->step.store(kStepPack);
    job->percent.store(0);
    char tempName[64];
    std::snprintf(tempName, sizeof(tempName), "storage_sd:/wiiu/tmp/wup_%08X", titleIdLow);
    tempDir = tempName;
    EnsureDirectory("storage_sd:/wiiu");
    EnsureDirectory("storage_sd:/wiiu/tmp");
    RemoveDirectoryRecursive(tempDir);
    EnsureDirectory(tempDir);

    PackRequest request;
    request.titleId = kTitleIdHigh | titleIdLow;
    request.titleName = titleName;
    request.publisher = publisher;
    request.iconTga = std::move(icon);
    request.tvTga = wuhbTv.empty() ? defaultBootTvTex_tga : wuhbTv.data();
    request.tvTgaSize = wuhbTv.empty() ? defaultBootTvTex_tga_size : wuhbTv.size();
    request.drcTga = wuhbDrc.empty() ? defaultBootDrcTex_tga : wuhbDrc.data();
    request.drcTgaSize = wuhbDrc.empty() ? defaultBootDrcTex_tga_size : wuhbDrc.size();
    request.bootMovie = wuhbMovie.empty() ? bootMovie_h264 : wuhbMovie.data();
    request.bootMovieSize = wuhbMovie.empty() ? bootMovie_h264_size : wuhbMovie.size();
    request.bootLogo = wuhbLogo.empty() ? bootLogoTex_tga : wuhbLogo.data();
    request.bootLogoSize = wuhbLogo.empty() ? bootLogoTex_tga_size : wuhbLogo.size();
    request.loaderRpx = forwarder_loader_rpx;
    request.loaderRpxSize = forwarder_loader_rpx_size;
    request.outDirReal = tempDir;
    if (!PackForwarderWup(request, commonKey, job->cancel, job->percent, error)) {
        if (job->cancel.load()) {
            cleanup();
            MCP_Close(mcpHandle);
            job->stage.store(3);
            return 0;
        }
        job->error = error;
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }

    // Writes the config file for the .wuhb loader.
    if (!WriteForwarderConfig(titleIdLow, relativePath, error)) {
        job->error = error;
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }
    configWritten = true;

    // Installs the title with MCP.
    job->step.store(kStepInstall);
    job->percent.store(0);
    const std::string mcpPath = ToMcpPath(tempDir);
    alignas(0x40) MCPInstallTitleInfo titleInfo;
    std::memset(&titleInfo, 0, sizeof(titleInfo));
    MCPError err = MCP_InstallGetInfo(mcpHandle, mcpPath.c_str(),
                                      reinterpret_cast<MCPInstallInfo*>(&titleInfo));
    if (err != 0) {
        job->error = "MCP could not read the package.";
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }
    err = MCP_InstallSetTargetDevice(mcpHandle,
                                     job->toUsb ? MCP_INSTALL_TARGET_USB : MCP_INSTALL_TARGET_MLC);
    if (err != 0) {
        job->error = job->toUsb ? "No USB storage is connected." : "Could not select the NAND.";
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }

    auto* context = new InstallContext();
    uint32_t* header = reinterpret_cast<uint32_t*>(&titleInfo);
    header[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&InstallCallback));
    header[1] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
    err = MCP_InstallTitleAsync(mcpHandle, mcpPath.c_str(), &titleInfo);
    if (err != 0) {
        delete context;
        job->error = "The install could not start.";
        cleanup();
        MCP_Close(mcpHandle);
        job->stage.store(2);
        return 0;
    }

    bool abortSent = false;
    int abortPolls = 0;
    while (context->processing.load()) {
        if (job->cancel.load() && !abortSent) {
            MCP_InstallTitleAbort(mcpHandle);
            abortSent = true;
        }
        alignas(0x40) MCPInstallProgress progress;
        std::memset(&progress, 0, sizeof(progress));
        MCP_InstallGetProgress(mcpHandle, &progress);
        if (progress.sizeTotal > 0) {
            uint64_t value = (progress.sizeProgress * 100) / progress.sizeTotal;
            if (value > 100) {
                value = 100;
            }
            job->percent.store(static_cast<int>(value));
        }
        if (abortSent && ++abortPolls > 200) {
            break;
        }
        OSSleepTicks(OSMillisecondsToTicks(50));
    }

    const bool finished = !context->processing.load();
    const int32_t installResult = context->result.load();
    if (finished) {
        delete context;
    }
    MCP_Close(mcpHandle);
    mcpHandle = -1;

    if (job->cancel.load() || abortSent) {
        cleanup();
        job->stage.store(3);
        return 0;
    }
    if (installResult != 0) {
        char message[96];
        std::snprintf(message, sizeof(message), "The install failed (error 0x%08X).",
                      static_cast<unsigned>(installResult));
        job->error = message;
        cleanup();
        job->stage.store(2);
        return 0;
    }

    // Clean up the temporary package after install.
    job->step.store(kStepCleanup);
    job->percent.store(100);
    RemoveDirectoryRecursive(tempDir);
    job->stage.store(1);
    return 0;
}

}

const char* ForwarderStepText(int step) {
    switch (step) {
        case kStepPrepare: return "Preparing...";
        case kStepCopySource: return "Copying source file...";
        case kStepReadMeta: return "Reading metadata...";
        case kStepPack: return "Building title package...";
        case kStepInstall: return "Installing title...";
        case kStepCleanup: return "Cleaning up...";
        default: return "Working...";
    }
}

bool StartForwarderInstall(const std::shared_ptr<ForwarderInstallJob>& job) {
    auto* holder = new std::shared_ptr<ForwarderInstallJob>(job);
    if (!StartWorkerThread(&InstallThread, static_cast<int>(reinterpret_cast<intptr_t>(holder)))) {
        delete holder;
        return false;
    }
    return true;
}

}
