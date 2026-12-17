#include <wups.h>
#include <coreinit/debug.h>
#include <coreinit/title.h>
#include <rpxloader/rpxloader.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <string>

WUPS_PLUGIN_NAME("Cafe-Xplorer Return Helper");
WUPS_PLUGIN_DESCRIPTION("Starts Cafe-Xplorer again after a homebrew app closes.");
WUPS_PLUGIN_VERSION("1.0.0");
WUPS_PLUGIN_AUTHOR("SudoTronics");
WUPS_PLUGIN_LICENSE("GPL");

WUPS_USE_WUT_DEVOPTAB();

namespace {
constexpr const char *kFlagPath      = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/return.flag";
constexpr const char *kResumedPath   = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/resumed.flag";
constexpr const char *kSdPrefix      = "fs:/vol/external01/";

bool IsWiiUMenu() {
    const uint64_t titleId = OSGetTitleID();
    return titleId == 0x0005001010040000ULL || // JPN
           titleId == 0x0005001010040100ULL || // USA
           titleId == 0x0005001010040200ULL;   // EUR
}

bool FileExists(const std::string &path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool IsSafeSdRelativePath(const std::string &path) {
    if (path.empty() || path[0] == '/' || path.find(':') != std::string::npos) {
        return false;
    }
    if (path.find("..") != std::string::npos) {
        return false;
    }
    return path.rfind("wiiu/", 0) == 0 &&
           (path.size() > 4 && (path.compare(path.size() - 4, 4, ".rpx") == 0 ||
                                path.compare(path.size() - 5, 5, ".wuhb") == 0));
}

std::string ReadFirstLine(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == nullptr) {
        return std::string();
    }
    char buffer[512] = {};
    const size_t read = fread(buffer, 1, sizeof(buffer) - 1, file);
    fclose(file);
    if (read == 0) {
        return std::string();
    }
    std::string line(buffer, read);
    const size_t end = line.find_first_of("\r\n");
    if (end != std::string::npos) {
        line.resize(end);
    }
    return line;
}

void CreateMarker(const char *path) {
    FILE *file = fopen(path, "wb");
    if (file != nullptr) {
        fclose(file);
    }
}

void RelaunchIfRequested() {
    if (!IsWiiUMenu()) {
        return;
    }

    const std::string launchedPath = ReadFirstLine(kFlagPath);
    if (launchedPath.empty()) {
        return;
    }

    std::remove(kFlagPath);
    if (!IsSafeSdRelativePath(launchedPath)) {
        OSReport("[CafeXplorerReturn] rejected path: %s\n", launchedPath.c_str());
        return;
    }
    if (!FileExists(std::string(kSdPrefix) + launchedPath)) {
        OSReport("[CafeXplorerReturn] missing executable: %s\n", launchedPath.c_str());
        return;
    }

    RPXLoaderStatus status = RPXLoader_InitLibrary();
    if (status != RPX_LOADER_RESULT_SUCCESS) {
        OSReport("[CafeXplorerReturn] RPXLoader init failed: %d\n", status);
        return;
    }

    CreateMarker(kResumedPath);
    status = RPXLoader_LaunchHomebrew(launchedPath.c_str());
    if (status != RPX_LOADER_RESULT_SUCCESS) {
        std::remove(kResumedPath);
        OSReport("[CafeXplorerReturn] launch failed: %s\n", RPXLoader_GetStatusStr(status));
    } else {
        OSReport("[CafeXplorerReturn] relaunching %s\n", launchedPath.c_str());
    }
    RPXLoader_DeInitLibrary();
}
}

ON_APPLICATION_START() {
    RelaunchIfRequested();
}
