#include "HomebrewReturn.hpp"
#include "Settings.hpp"
#include "../logger.h"
#include "CafeXplorerReturnHelper_wps.h"
#include <coreinit/title.h>
#include <dirent.h>
#include <rpxloader/rpxloader.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <fstream>
#include <vector>
#include <whb/log.h>

namespace {
constexpr const char *kSdRootFs       = "fs:/vol/external01/";
constexpr const char *kAppDirFs       = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/";
constexpr const char *kEnvDirFs       = "fs:/vol/external01/wiiu/environments";
constexpr const char *kFlagPathFs     = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/return.flag";
constexpr const char *kResumedPathFs  = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/resumed.flag";
constexpr const char *kResumeDirFs    = "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/resume.dir";
constexpr const char *kPluginFileName = "CafeXplorerReturnHelper.wps";

std::string sLastFolder = "/";

bool DirExists(const std::string &path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool FileExists(const std::string &path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::vector<std::string> PluginDirs() {
    std::vector<std::string> dirs;
    DIR *envDir = opendir(kEnvDirFs);
    if (envDir == nullptr) {
        return dirs;
    }
    struct dirent *entry = nullptr;
    while ((entry = readdir(envDir)) != nullptr) {
        const std::string name = entry->d_name;
        if (name.empty() || name[0] == '.') {
            continue;
        }
        const std::string pluginsDir = std::string(kEnvDirFs) + "/" + name + "/plugins";
        if (DirExists(pluginsDir)) {
            dirs.push_back(pluginsDir);
        }
    }
    closedir(envDir);
    return dirs;
}

bool WriteBytes(const std::string &path, const void *data, size_t size) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        return false;
    }
    if (size > 0) {
        file.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    }
    return file.good();
}

bool WriteText(const std::string &path, const std::string &text) {
    return WriteBytes(path, text.data(), text.size());
}

std::string ReadFirstLine(const std::string &path) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return std::string();
    }
    std::string line;
    std::getline(file, line);
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    return line;
}

std::string RunningExecutable() {
    char buffer[512] = {};
    if (RPXLoader_InitLibrary() == RPX_LOADER_RESULT_SUCCESS) {
        const RPXLoaderStatus status =
            RPXLoader_GetPathOfRunningExecutable(buffer, sizeof(buffer) - 1);
        RPXLoader_DeInitLibrary();
        if (status == RPX_LOADER_RESULT_SUCCESS && buffer[0] != '\0') {
            return std::string(buffer);
        }
    }

    const char *candidates[] = {
        "wiiu/apps/Cafe-Xplorer/Cafe-Xplorer.wuhb",
        "wiiu/apps/Cafe-Xplorer/Cafe-Xplorer.rpx",
        "wiiu/apps/Cafe-Xplorer.wuhb",
        "wiiu/apps/Cafe-Xplorer.rpx",
    };
    for (const char *candidate : candidates) {
        if (FileExists(std::string(kSdRootFs) + candidate)) {
            return std::string(candidate);
        }
    }
    return std::string();
}

bool IsPluginInstalledInAnyEnv() {
    for (const std::string &dir : PluginDirs()) {
        if (FileExists(dir + "/" + kPluginFileName)) {
            return true;
        }
    }
    return false;
}
}

void HomebrewReturn::ApplySettingOnStartup() {
    if (!Settings::GetReturnToFileManager()) {
        RemovePlugin();
        ResetReturnFiles();
        return;
    }
    if (!InstallPlugin()) {
        WHBLogPrintf("[return] helper plugin not installed: no Aroma plugins folder");
    }
}

bool HomebrewReturn::InstallPlugin() {
    const std::vector<std::string> dirs = PluginDirs();
    if (dirs.empty()) {
        return false;
    }

    bool installed = false;
    for (const std::string &dir : dirs) {
        const std::string path = dir + "/" + kPluginFileName;
        const bool existed = FileExists(path);
        const bool written = WriteBytes(path, CafeXplorerReturnHelper_wps,
                                        CafeXplorerReturnHelper_wps_size);
        if (written || existed) {
            installed = true;
            WHBLogPrintf("[return] helper plugin %s in %s",
                         written ? "installed" : "already present", dir.c_str());
        } else {
            WHBLogPrintf("[return] cannot write helper plugin to %s", dir.c_str());
        }
    }
    return installed;
}

void HomebrewReturn::RemovePlugin() {
    for (const std::string &dir : PluginDirs()) {
        const std::string path = dir + "/" + kPluginFileName;
        if (remove(path.c_str()) == 0) {
            WHBLogPrintf("[return] helper plugin removed from %s", dir.c_str());
        }
    }
}

void HomebrewReturn::ResetReturnFiles() {
    remove(kFlagPathFs);
    remove(kResumedPathFs);
    remove(kResumeDirFs);
}

void HomebrewReturn::SetCurrentFolder(const std::string &folder) {
    if (!folder.empty()) {
        sLastFolder = folder;
    }
}

bool HomebrewReturn::ArmLaunch(const std::string &folder) {
    if (!Settings::GetReturnToFileManager()) {
        return false;
    }
    
    const uint64_t titleId = OSGetTitleID();
    if (titleId == 0x0005000013374842ULL ||
        titleId == 0x000500101004A000ULL ||
        titleId == 0x000500101004A100ULL ||
        titleId == 0x000500101004A200ULL) {
        return false;
    }
    if (!IsPluginInstalledInAnyEnv()) {
        WHBLogPrintf("[return] helper plugin is missing, return not armed");
        return false;
    }

    const std::string executable = RunningExecutable();
    if (executable.empty()) {
        WHBLogPrintf("[return] cannot find the Cafe-Xplorer executable path");
        return false;
    }

    const std::string folderToRestore = folder.empty() ? std::string("/") : folder;
    if (!WriteText(kFlagPathFs, executable + "\n")) {
        WHBLogPrintf("[return] cannot write the return flag");
        return false;
    }
    if (!WriteText(kResumeDirFs, folderToRestore + "\n")) {
        WHBLogPrintf("[return] cannot write the resume folder");
        remove(kFlagPathFs);
        return false;
    }
    remove(kResumedPathFs);
    WHBLogPrintf("[return] armed: exe=%s folder=%s", executable.c_str(), folderToRestore.c_str());
    return true;
}

bool HomebrewReturn::ArmLaunch() {
    return ArmLaunch(sLastFolder);
}

void HomebrewReturn::CancelLaunch() {
    remove(kFlagPathFs);
    remove(kResumedPathFs);
    remove(kResumeDirFs);
}

std::string HomebrewReturn::TakeResumeFolder() {
    if (!FileExists(kResumedPathFs)) {
        return std::string();
    }

    const std::string folder = ReadFirstLine(kResumeDirFs);
    remove(kResumedPathFs);
    remove(kResumeDirFs);
    remove(kFlagPathFs);

    if (folder.empty() || folder[0] != '/') {
        return std::string();
    }
    WHBLogPrintf("[return] resume folder: %s", folder.c_str());
    return folder;
}
