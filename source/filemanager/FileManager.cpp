#include "FileManager.h"
#include "PathConverter.hpp"
#include "../utils/DateTimeUtils.hpp"
#include "../utils/logger.h"
#include "../utils/config/Settings.hpp"
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <map>
#include <set>
#include <deque>
#include <mutex>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>
#include <whb/log.h>
#include <cerrno>
#include <cstring>
#include <sys/statvfs.h>
#include <coreinit/filesystem_fsa.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <mocha/mocha.h>

static std::string FormatSizeText(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unitIndex = 0;
    double size = static_cast<double>(bytes);

    while (size >= 1024.0 && unitIndex < 4) {
        size /= 1024.0;
        unitIndex++;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2) << size << " " << units[unitIndex];
    return oss.str();
}

static std::string FormatDateText(time_t modifiedTime) {
    if (modifiedTime <= 0) {
        return "--";
    }

    struct tm brokenDown;
    if (!gmtime_r(&modifiedTime, &brokenDown)) {
        return "--";
    }
    return FormatCalendarTime(brokenDown);
}

static void PopulateFileEntryDisplay(FileEntry& fileEntry) {
    fileEntry.isHidden = !fileEntry.name.empty() && fileEntry.name[0] == '.';
    fileEntry.displayName = fileEntry.name;
    fileEntry.sizeText = fileEntry.isDirectory ? std::string() : FormatSizeText(fileEntry.size);
    fileEntry.dateText = FormatDateText(fileEntry.modifiedTime);
}

static FSAClientHandle SpaceQueryClient() {
    static FSAClientHandle sClient = -1;
    if (sClient < 0) {
        sClient = FSAAddClient(nullptr);
        if (sClient >= 0) {
            Mocha_UnlockFSClientEx(sClient);
        }
    }
    return sClient;
}

static bool QueryFsaVolumeSpace(const char* mountPath, uint64_t& freeBytes, uint64_t& totalBytes) {
    FSAClientHandle client = SpaceQueryClient();
    if (client < 0) {
        return false;
    }

    FSADeviceInfo deviceInfo;
    memset(&deviceInfo, 0, sizeof(deviceInfo));
    uint64_t freeSpace = 0;

    if (FSAGetFreeSpaceSize(client, mountPath, &freeSpace) < 0) {
        return false;
    }

    if (FSAGetDeviceInfo(client, mountPath, &deviceInfo) < 0 ||
        deviceInfo.deviceSectorSize == 0 || deviceInfo.deviceSizeInSectors == 0) {
        return false;
    }

    freeBytes = freeSpace;
    totalBytes = deviceInfo.deviceSizeInSectors * deviceInfo.deviceSectorSize;
    return totalBytes > 0;
}

static constexpr const char* kSdVolumeRealPath  = "storage_sd:/";
static constexpr const char* kSdVolumeMountPath = "/vol/external01";
static constexpr const char* kSpacePendingText  = "...";
static constexpr uint64_t kSdSpaceStartDelayMs = 3000;

static OSThread       sSdSpaceThread;
static uint8_t        sSdSpaceStack[32 * 1024];
static volatile bool  sSdSpaceStarted  = false;
static volatile bool  sSdSpaceReady    = false;
static volatile bool  sSdSpaceQuerying = false;
static volatile uint32_t sSdSpaceRequestCount = 0;
static uint32_t       sSdSpaceHandledCount = 0;
static uint64_t       sSdFreeBytes     = 0;
static uint64_t       sSdTotalBytes    = 0;
static volatile uint32_t sVolumeSpaceVersion = 0;

static int SdSpaceQueryThread(int, const char*[]) {
    usleep(static_cast<useconds_t>(kSdSpaceStartDelayMs * 1000));

    for (;;) {
        if (sSdSpaceHandledCount == sSdSpaceRequestCount) {
            usleep(100 * 1000);
            continue;
        }

        sSdSpaceQuerying = true;
        uint64_t freeBytes  = 0;
        uint64_t totalBytes = 0;
        const bool ok = QueryFsaVolumeSpace(kSdVolumeMountPath, freeBytes, totalBytes);
        if (ok) {
            sSdFreeBytes  = freeBytes;
            sSdTotalBytes = totalBytes;
        }
        sSdSpaceReady    = true;
        sSdSpaceQuerying = false;
        sSdSpaceHandledCount = sSdSpaceRequestCount;
        sVolumeSpaceVersion = sVolumeSpaceVersion + 1;
    }
    return 0;
}

static void StartSdSpaceQuery() {
    if (sSdSpaceStarted) {
        return;
    }
    sSdSpaceStarted = true;
    sSdSpaceRequestCount = 1;
    if (!OSCreateThread(&sSdSpaceThread, (OSThreadEntryPointFn)SdSpaceQueryThread, 0, nullptr,
                        sSdSpaceStack + sizeof(sSdSpaceStack), sizeof(sSdSpaceStack), 16,
                        OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[space] could not start the SD volume space query");
        return;
    }
    OSResumeThread(&sSdSpaceThread);
}

static void RequestSdSpaceRefresh() {
    if (!sSdSpaceStarted) {
        StartSdSpaceQuery();
        return;
    }
    sSdSpaceRequestCount = sSdSpaceRequestCount + 1;
}

namespace {
bool ReadCachedVolumeSpace(const std::string& volumeRealPath, std::string& text);
void QueueVolumeSpace(const std::string& path);
}

static void PopulateVolumeSpace(FileEntry& fileEntry) {
    if (!fileEntry.isDirectory) {
        return;
    }

    const std::string realPath = PathConverter::ToRealPath(fileEntry.path);
    if (realPath.size() < 2 || realPath.compare(realPath.size() - 2, 2, ":/") != 0) {
        return;
    }

    if (realPath == kSdVolumeRealPath) {
        if (!sSdSpaceReady) {
            StartSdSpaceQuery();
            // The first query after a boot takes a while, needs further testing
            fileEntry.spaceText = kSpacePendingText;
            return;
        }
        if (sSdTotalBytes == 0) {
            return;
        }
        fileEntry.spaceText = FormatSizeText(sSdFreeBytes) + " free / " +
                              FormatSizeText(sSdTotalBytes);
        return;
    }

    std::string cachedText;
    const bool fresh = ReadCachedVolumeSpace(realPath, cachedText);
    if (fresh) {
        fileEntry.spaceText = cachedText;
        return;
    }
    QueueVolumeSpace(fileEntry.path);
}

namespace {

struct VolumeSpaceTextCache {
    std::string text;
    uint64_t    tick = 0;
};

std::map<std::string, VolumeSpaceTextCache> sVolumeSpaceTextCache;

std::mutex              sVolumeSpaceMutex;
std::deque<std::string> sVolumeSpaceQueue;
std::set<std::string>   sVolumeSpaceQueued;

OSThread sVolumeSpaceThread;
uint8_t  sVolumeSpaceStack[32 * 1024];
bool     sVolumeSpaceThreadStarted = false;

constexpr uint64_t kVolumeSpaceMaxAgeMs = 10000;

uint64_t SpaceCacheNow() {
    return OSTicksToMilliseconds(OSGetSystemTime());
}

std::string ComputeVolumeSpaceText(const std::string& volumeRealPath) {
    if (volumeRealPath == kSdVolumeRealPath) {
        if (!sSdSpaceReady) {
            StartSdSpaceQuery();
            return kSpacePendingText;
        }
        if (sSdTotalBytes == 0) {
            return std::string();
        }
        return FormatSizeText(sSdFreeBytes) + " free / " + FormatSizeText(sSdTotalBytes);
    }

    struct statvfs vfs;
    memset(&vfs, 0, sizeof(vfs));
    if (statvfs(volumeRealPath.c_str(), &vfs) != 0 || vfs.f_frsize == 0 || vfs.f_blocks == 0) {
        return std::string();
    }

    const uint64_t totalBytes = static_cast<uint64_t>(vfs.f_blocks) *
                                static_cast<uint64_t>(vfs.f_frsize);
    if (totalBytes == 0) {
        return std::string();
    }
    const uint64_t freeBlocks = std::max(vfs.f_bfree, vfs.f_bavail);
    const uint64_t freeBytes = static_cast<uint64_t>(freeBlocks) *
                               static_cast<uint64_t>(vfs.f_frsize);
    return FormatSizeText(freeBytes) + " free / " + FormatSizeText(totalBytes);
}

bool ReadCachedVolumeSpace(const std::string& volumeRealPath, std::string& text) {
    std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
    const auto cached = sVolumeSpaceTextCache.find(volumeRealPath);
    if (cached == sVolumeSpaceTextCache.end()) {
        return false;
    }
    text = cached->second.text;
    const uint64_t now = SpaceCacheNow();
    return cached->second.tick != 0 && now >= cached->second.tick &&
           now - cached->second.tick < kVolumeSpaceMaxAgeMs;
}

int VolumeSpaceThread(int, const char*[]) {
    for (;;) {
        std::string path;
        {
            std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
            if (!sVolumeSpaceQueue.empty()) {
                path = sVolumeSpaceQueue.front();
                sVolumeSpaceQueue.pop_front();
            }
        }
        if (path.empty()) {
            usleep(50 * 1000);
            continue;
        }

        const std::string text = FileManager::VolumeSpaceText(path);

        {
            std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
            sVolumeSpaceQueued.erase(path);
        }
        if (!text.empty()) {
            sVolumeSpaceVersion = sVolumeSpaceVersion + 1;
        }
    }
    return 0;
}

void StartVolumeSpaceThread() {
    if (sVolumeSpaceThreadStarted) {
        return;
    }
    sVolumeSpaceThreadStarted = true;
    if (!OSCreateThread(&sVolumeSpaceThread, (OSThreadEntryPointFn)VolumeSpaceThread, 0, nullptr,
                        sVolumeSpaceStack + sizeof(sVolumeSpaceStack), sizeof(sVolumeSpaceStack), 16,
                        OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[space] could not start the volume space worker");
        return;
    }
    OSResumeThread(&sVolumeSpaceThread);
}

void QueueVolumeSpace(const std::string& path) {
    {
        std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
        if (!sVolumeSpaceQueued.insert(path).second) {
            return;
        }
        sVolumeSpaceQueue.push_back(path);
    }
    StartVolumeSpaceThread();
}

}

std::string FileManager::VolumeSpaceText(const std::string& path) {
    const std::string realPath = PathConverter::ToRealPath(path);

    std::string volumeRealPath = kSdVolumeRealPath;
    const size_t deviceSeparator = realPath.find(":/");
    if (deviceSeparator != std::string::npos) {
        volumeRealPath = realPath.substr(0, deviceSeparator + 2);
    }

    const uint64_t now = SpaceCacheNow();
    {
        std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
        const auto cached = sVolumeSpaceTextCache.find(volumeRealPath);
        if (cached != sVolumeSpaceTextCache.end()) {
            const uint64_t maxAge = cached->second.text.empty() ? 1000 : 5000;
            if (cached->second.tick != 0 && now >= cached->second.tick &&
                now - cached->second.tick < maxAge) {
                return cached->second.text;
            }
        }
    }

    const std::string text = ComputeVolumeSpaceText(volumeRealPath);
    {
        std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
        VolumeSpaceTextCache& cached = sVolumeSpaceTextCache[volumeRealPath];
        cached.tick = text == kSpacePendingText ? 0 : now;
        cached.text = text;
    }
    return text;
}

uint32_t FileManager::VolumeSpaceVersion() {
    return sVolumeSpaceVersion;
}

bool FileManager::SdSpaceQueryPending() {
    return sSdSpaceQuerying || (sSdSpaceStarted && !sSdSpaceReady);
}

namespace {

constexpr size_t kMaxFolderSizeEntries = 200000;

std::mutex                      sFolderSizeMutex;
std::map<std::string, uint64_t> sFolderSizeCache;
std::map<std::string, uint64_t> sFolderSizeStamp;
std::set<std::string>           sFolderSizePending;
std::deque<std::string>         sFolderSizeQueue;
std::string                     sFolderSizeTarget;
volatile uint32_t               sFolderSizeGeneration = 0;

OSThread sFolderSizeThread;
uint8_t  sFolderSizeStack[48 * 1024];
bool     sFolderSizeThreadStarted = false;

constexpr const char* kFolderSizeCachePath = "storage_sd:/wiiu/apps/Cafe-Xplorer/folder_sizes.cfg";
constexpr uint64_t    kFolderSizeCacheWriteIntervalMs = 2000;

bool        sFolderSizeCacheLoaded = false;
bool        sFolderSizeCacheDirty  = false;
uint64_t    sFolderSizeCacheSaved  = 0;
std::string sFolderSizeValidated;

void LoadFolderSizeCacheLocked() {
    if (sFolderSizeCacheLoaded) {
        return;
    }
    sFolderSizeCacheLoaded = true;

    std::ifstream file(kFolderSizeCachePath);
    if (!file.is_open()) {
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        std::istringstream fields(line);
        uint64_t bytes = 0;
        uint64_t stamp = 0;
        if (!(fields >> bytes >> stamp)) {
            continue;
        }
        std::string path;
        std::getline(fields, path);
        if (path.size() < 2 || path.front() != ' ') {
            continue;
        }
        path.erase(0, 1);
        if (path.empty() || path.front() != '/') {
            continue;
        }
        sFolderSizeCache[path] = bytes;
        sFolderSizeStamp[path] = stamp;
    }
}

void SaveFolderSizeCacheLocked(bool force) {
    if (!sFolderSizeCacheDirty) {
        return;
    }
    const uint64_t now = SpaceCacheNow();
    if (!force && now - sFolderSizeCacheSaved < kFolderSizeCacheWriteIntervalMs) {
        return;
    }

    std::ofstream file(kFolderSizeCachePath, std::ios::trunc);
    if (!file.is_open()) {
        return;
    }
    for (const auto& entry : sFolderSizeCache) {
        const auto stamp = sFolderSizeStamp.find(entry.first);
        file << entry.second << ' ' << (stamp != sFolderSizeStamp.end() ? stamp->second : 0)
             << ' ' << entry.first << '\n';
    }
    sFolderSizeCacheDirty = false;
    sFolderSizeCacheSaved = now;
}

bool FolderSizeStillCurrentLocked(const std::string& displayPath) {
    const auto stamp = sFolderSizeStamp.find(displayPath);
    if (stamp == sFolderSizeStamp.end()) {
        return false;
    }
    struct stat st;
    const std::string realPath = PathConverter::ToRealPath(displayPath);
    if (stat(realPath.c_str(), &st) != 0) {
        return false;
    }
    return static_cast<uint64_t>(st.st_mtime) == stamp->second;
}

bool MeasureDirectoryBytes(const std::string& rootRealPath, uint32_t generation,
                           uint64_t& totalBytes) {
    totalBytes = 0;
    std::vector<std::string> pending;
    pending.push_back(rootRealPath);
    size_t visited = 0;

    while (!pending.empty()) {
        const std::string current = pending.back();
        pending.pop_back();

        DIR* dir = opendir(current.c_str());
        if (!dir) {
            continue;
        }

        struct dirent* entry = nullptr;
        while ((entry = readdir(dir)) != nullptr) {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            const std::string childPath = current + "/" + entry->d_name;
            struct stat st;
            if (stat(childPath.c_str(), &st) != 0) {
                continue;
            }
            if (S_ISDIR(st.st_mode)) {
                pending.push_back(childPath);
            } else if (S_ISREG(st.st_mode)) {
                totalBytes += static_cast<uint64_t>(st.st_size);
            }

            ++visited;
            if (visited >= kMaxFolderSizeEntries) {
                closedir(dir);
                return true;
            }
            if (generation != sFolderSizeGeneration) {
                closedir(dir);
                return false;
            }
        }
        closedir(dir);
    }
    return true;
}

int FolderSizeThread(int, const char*[]) {
    for (;;) {
        std::string job;
        uint32_t jobGeneration = 0;
        {
            std::lock_guard<std::mutex> lock(sFolderSizeMutex);
            if (!sFolderSizeQueue.empty()) {
                job = sFolderSizeQueue.front();
                sFolderSizeQueue.pop_front();
                jobGeneration = sFolderSizeGeneration;
            }
        }

        if (job.empty()) {
            usleep(50 * 1000);
            continue;
        }

        std::string realPath = PathConverter::ToRealPath(job);
        while (realPath.size() > 1 && realPath.back() == '/') {
            realPath.pop_back();
        }

        uint64_t bytes = 0;
        const bool complete = MeasureDirectoryBytes(realPath, jobGeneration, bytes);

        std::lock_guard<std::mutex> lock(sFolderSizeMutex);
        sFolderSizePending.erase(job);
        if (complete && jobGeneration == sFolderSizeGeneration) {
            struct stat st;
            sFolderSizeCache[job] = bytes;
            sFolderSizeStamp[job] = stat(realPath.c_str(), &st) == 0
                                        ? static_cast<uint64_t>(st.st_mtime)
                                        : 0;
            sFolderSizeCacheDirty = true;
            SaveFolderSizeCacheLocked(false);
        }
    }
    return 0;
}

void StartFolderSizeThread() {
    if (sFolderSizeThreadStarted) {
        return;
    }
    sFolderSizeThreadStarted = true;
    if (!OSCreateThread(&sFolderSizeThread, (OSThreadEntryPointFn)FolderSizeThread, 0, nullptr,
                        sFolderSizeStack + sizeof(sFolderSizeStack), sizeof(sFolderSizeStack), 16,
                        OS_THREAD_ATTRIB_DETACHED)) {
        WHBLogPrintf("[space] could not start the folder size worker");
        return;
    }
    OSResumeThread(&sFolderSizeThread);
}

bool sSdSpaceRefreshWanted = false;
int  sMutationDepth = 0;

struct MutationScope {
    MutationScope() { ++sMutationDepth; }
    ~MutationScope() {
        if (--sMutationDepth > 0 || !sSdSpaceRefreshWanted) {
            return;
        }
        sSdSpaceRefreshWanted = false;
        RequestSdSpaceRefresh();
    }
};

void ResetFolderSizes() {
    sFolderSizeGeneration = sFolderSizeGeneration + 1;

    std::lock_guard<std::mutex> lock(sFolderSizeMutex);
    sFolderSizeQueue.clear();
    sFolderSizePending.clear();
    sFolderSizeCache.clear();
    sFolderSizeStamp.clear();
    sFolderSizeValidated.clear();
    sFolderSizeCacheDirty = true;

    sSdSpaceRefreshWanted = true;
}

bool FolderSizePathAllowed(const std::string& directoryPath) {
    std::string displayPath = directoryPath;
    while (displayPath.size() > 1 && displayPath.back() == '/') {
        displayPath.pop_back();
    }
    if (displayPath.empty() || displayPath == "/fs/vol/external01" ||
        PathConverter::IsVirtualDirectory(displayPath)) {
        return false;
    }

    const std::string realPath = PathConverter::ToRealPath(directoryPath);
    return realPath.size() >= 2 && realPath.compare(realPath.size() - 2, 2, ":/") != 0;
}

}

void FileManager::RequestFolderSize(const std::string& directoryPath) {
    if (!FolderSizePathAllowed(directoryPath)) {
        std::lock_guard<std::mutex> lock(sFolderSizeMutex);
        if (!sFolderSizeTarget.empty()) {
            sFolderSizeTarget.clear();
            sFolderSizeGeneration = sFolderSizeGeneration + 1;
            sFolderSizeQueue.clear();
            sFolderSizePending.clear();
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(sFolderSizeMutex);
        LoadFolderSizeCacheLocked();

        if (sFolderSizeCache.find(directoryPath) != sFolderSizeCache.end()) {
            if (sFolderSizeValidated == directoryPath) {
                return;
            }
            sFolderSizeValidated = directoryPath;
            if (FolderSizeStillCurrentLocked(directoryPath)) {
                return;
            }
            sFolderSizeCache.erase(directoryPath);
            sFolderSizeStamp.erase(directoryPath);
            sFolderSizeCacheDirty = true;
        }
        if (sFolderSizePending.find(directoryPath) != sFolderSizePending.end()) {
            return;
        }

        // Only the highlighted folder is measured
        if (sFolderSizeTarget != directoryPath) {
            sFolderSizeTarget = directoryPath;
            sFolderSizeGeneration = sFolderSizeGeneration + 1;
            sFolderSizeQueue.clear();
            sFolderSizePending.clear();
        }

        sFolderSizePending.insert(directoryPath);
        sFolderSizeQueue.push_back(directoryPath);
    }

    StartFolderSizeThread();
}

std::string FileManager::FolderSizeText(const std::string& directoryPath) {
    if (!FolderSizePathAllowed(directoryPath)) {
        return std::string();
    }

    std::lock_guard<std::mutex> lock(sFolderSizeMutex);
    LoadFolderSizeCacheLocked();
    const auto cached = sFolderSizeCache.find(directoryPath);
    if (cached != sFolderSizeCache.end()) {
        return FormatSizeText(cached->second);
    }
    return kSpacePendingText;
}

FileManager::~FileManager() {
    std::lock_guard<std::mutex> lock(sFolderSizeMutex);
    SaveFolderSizeCacheLocked(true);
}

std::string FileManager::JoinPath(const std::string& dir, const std::string& name) {
    if (dir.empty() || dir == "/") {
        return "/" + name;
    }
    if (dir.back() == '/') {
        return dir + name;
    }
    return dir + "/" + name;
}

static std::string GetFileName(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    return (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
}

static std::string GetParentPath(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    if (lastSlash == std::string::npos) {
        return "";
    }
    if (lastSlash == 0) {
        return "/";
    }
    return path.substr(0, lastSlash);
}

static std::string GetDirectoryPath(const std::string& dir) {
    if (dir.empty()) {
        return "/";
    }
    std::string directory = dir;
    while (directory.size() > 1 && directory.back() == '/') {
        directory.pop_back();
    }
    return directory;
}

static bool IsSameOrInsideDirectory(const std::string& path, const std::string& directory) {
    std::string normalizedPath = GetDirectoryPath(path);
    std::string normalizedDirectory = GetDirectoryPath(directory);
    if (normalizedPath == normalizedDirectory) {
        return true;
    }
    return normalizedPath.size() > normalizedDirectory.size() &&
           normalizedPath.compare(0, normalizedDirectory.size(), normalizedDirectory) == 0 &&
           normalizedPath[normalizedDirectory.size()] == '/';
}

FileManager::FileManager() : mCurrentPath("/") {
    PathConverter::Initialize();
}

bool FileManager::ScanDirectory(const std::string& path) {
    mEntries.clear();
    
    WHBLogPrintf("Attempting to open directory: %s", path.c_str());
    
    if (path == "/" || path.empty()) {
        if (PathConverter::IsVirtualDirectory("/")) {
            WHBLogPrintf("Opening virtual root directory");
            mCurrentPath = "/";
            
            auto subdirs = PathConverter::GetVirtualSubdirs("/");
            for (const auto& subdir : subdirs) {
                FileEntry fileEntry;
                fileEntry.name = subdir;
                fileEntry.path = "/" + subdir;
                fileEntry.isDirectory = true;
                fileEntry.size = 0;
                PopulateFileEntryDisplay(fileEntry);
                PopulateVolumeSpace(fileEntry);
                mEntries.push_back(fileEntry);
            }
            
            WHBLogPrintf("Virtual root directory has %zu entries", mEntries.size());
            return true;
        }
    }
    
    std::string realPath = PathConverter::ToRealPath(path);
    WHBLogPrintf("Converted path: %s -> %s", path.c_str(), realPath.c_str());

    DIR* dir = opendir(realPath.c_str());
    
    if (!dir) {
        WHBLogPrintf("Failed to open real directory: %s (errno %d)", realPath.c_str(), errno);
        
        if (PathConverter::IsVirtualDirectory(path)) {
            WHBLogPrintf("Opening virtual directory: %s", path.c_str());
            mCurrentPath = path;
            
            auto subdirs = PathConverter::GetVirtualSubdirs(path);
            for (const auto& subdir : subdirs) {
                FileEntry fileEntry;
                fileEntry.name = subdir;
                if (path == "/") {
                    fileEntry.path = "/" + subdir;
                } else {
                    fileEntry.path = path + "/" + subdir;
                }
                fileEntry.isDirectory = true;
                fileEntry.size = 0;
                PopulateFileEntryDisplay(fileEntry);
                PopulateVolumeSpace(fileEntry);
                mEntries.push_back(fileEntry);
            }
            
            WHBLogPrintf("Virtual directory has %zu entries", mEntries.size());
            return true;
        }
        
        WHBLogPrintf("Not a virtual directory either, giving up");
        return false;
    }

    WHBLogPrintf("Successfully opened directory: %s", realPath.c_str());
    
    mCurrentPath = path;
    WHBLogPrintf("Set current path to: %s", mCurrentPath.c_str());
    
    struct dirent* entry;
    bool showHidden = Settings::GetShowHiddenFiles();
    while ((entry = readdir(dir)) != nullptr) {
        if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") {
            continue;
        }
        if (!showHidden && entry->d_name[0] == '.') {
            continue;
        }
        
        FileEntry fileEntry;
        fileEntry.name = entry->d_name;
        
        if (path.back() == '/') {
            fileEntry.path = path + entry->d_name;
        } else {
            fileEntry.path = path + "/" + entry->d_name;
        }
        
        std::string realEntryPath = PathConverter::ToRealPath(fileEntry.path);
        struct stat st;
        if (stat(realEntryPath.c_str(), &st) == 0) {
            fileEntry.isDirectory = S_ISDIR(st.st_mode);
            fileEntry.size = st.st_size;
            fileEntry.modifiedTime = st.st_mtime;
        } else {
            fileEntry.isDirectory = false;
            fileEntry.size = 0;
        }

        PopulateFileEntryDisplay(fileEntry);
        PopulateVolumeSpace(fileEntry);

        mEntries.push_back(fileEntry);
    }
    closedir(dir);
    
    std::sort(mEntries.begin(), mEntries.end(), [](const FileEntry& a, const FileEntry& b) {
        if (a.isDirectory != b.isDirectory) {
            return a.isDirectory;
        }
        return a.name < b.name;
    });

    for (auto& entry : mEntries) {
        PopulateFileEntryDisplay(entry);
    }
    
    WHBLogPrintf("Loaded %zu entries from directory", mEntries.size());

    return true;
}

bool FileManager::NavigateUp() {
    if (mCurrentPath == "/" || mCurrentPath.empty()) {
        return false;
    }
    
    size_t lastSlash = mCurrentPath.find_last_of('/');
    if (lastSlash == std::string::npos || lastSlash == 0) {
        mCurrentPath = "/";
    } else {
        mCurrentPath = mCurrentPath.substr(0, lastSlash);
        if (mCurrentPath.empty()) {
            mCurrentPath = "/";
        }
    }
    
    return ScanDirectory(mCurrentPath);
}

std::string FileManager::BrickSensitiveRoot(const std::string& displayPath) {
    static const char* kProtectedRoots[] = { "slccmpt01", "storage_slc", "storage_mlc" };
    if (displayPath.size() < 2 || displayPath[0] != '/') {
        return "";
    }
    size_t nextSlash = displayPath.find('/', 1);
    std::string root = displayPath.substr(1, nextSlash == std::string::npos ? std::string::npos : nextSlash - 1);
    for (const char* protectedRoot : kProtectedRoots) {
        if (root == protectedRoot) {
            return root;
        }
    }
    return "";
}

bool FileManager::IsBrickSensitivePath(const std::string& displayPath) {
    return !BrickSensitiveRoot(displayPath).empty();
}

void FileManager::ApproveBrickDelete(const std::string& path) {
    if (std::find(mApprovedBrickDeletes.begin(), mApprovedBrickDeletes.end(), path) ==
        mApprovedBrickDeletes.end()) {
        mApprovedBrickDeletes.push_back(path);
    }
}

void FileManager::ClearApprovedBrickDeletes() {
    mApprovedBrickDeletes.clear();
}

static bool IsPathOrChildApproved(const std::vector<std::string>& approvals, const std::string& path) {
    for (const auto& approved : approvals) {
        if (path == approved) {
            return true;
        }
        if (path.size() > approved.size() &&
            path.compare(0, approved.size(), approved) == 0 &&
            path[approved.size()] == '/') {
            return true;
        }
    }
    return false;
}

bool FileManager::IsBrickDeleteApproved(const std::string& path) const {
    return IsPathOrChildApproved(mApprovedBrickDeletes, path);
}

void FileManager::ApproveBrickRename(const std::string& path) {
    if (std::find(mApprovedBrickRenames.begin(), mApprovedBrickRenames.end(), path) ==
        mApprovedBrickRenames.end()) {
        mApprovedBrickRenames.push_back(path);
    }
}

void FileManager::ClearApprovedBrickRenames() {
    mApprovedBrickRenames.clear();
}

bool FileManager::IsBrickRenameApproved(const std::string& path) const {
    return IsPathOrChildApproved(mApprovedBrickRenames, path);
}

bool FileManager::DeleteEntry(const std::string& path, bool isDirectory) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to delete: %s (isDir: %d)", path.c_str(), isDirectory);

    std::string brickRoot = BrickSensitiveRoot(path);
    if (!brickRoot.empty() && !IsBrickDeleteApproved(path)) {
        WHBLogPrintf("Refusing delete inside %s without confirmation: %s",
                     brickRoot.c_str(), path.c_str());
        return false;
    }

    std::string realPath = PathConverter::ToRealPath(path);
    WHBLogPrintf("Real path for deletion: %s", realPath.c_str());

    if (isDirectory) {
        DIR* dir = opendir(realPath.c_str());
        if (!dir) {
            WHBLogPrintf("Failed to open directory for deletion: %s", realPath.c_str());
            return false;
        }

        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") {
                continue;
            }

            std::string entryPath = path;
            if (path.back() != '/') {
                entryPath += "/";
            }
            entryPath += entry->d_name;

            std::string realEntryPath = PathConverter::ToRealPath(entryPath);
            struct stat st;
            bool entryIsDir = false;
            if (stat(realEntryPath.c_str(), &st) == 0) {
                entryIsDir = S_ISDIR(st.st_mode);
            }

            if (!DeleteEntry(entryPath, entryIsDir)) {
                closedir(dir);
                return false;
            }
        }
        closedir(dir);

        if (rmdir(realPath.c_str()) != 0) {
            WHBLogPrintf("Failed to delete directory: %s", realPath.c_str());
            return false;
        }
    } else {
        if (remove(realPath.c_str()) != 0) {
            WHBLogPrintf("Failed to delete file: %s", realPath.c_str());
            return false;
        }
    }

    WHBLogPrintf("Successfully deleted: %s", path.c_str());
    return true;
}

bool FileManager::CreateFile(const std::string& path) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to create file: %s", path.c_str());

    if (ResolveDestinationConflict(path, GetFileName(path)) != OpResult::Success) {
        WHBLogPrintf("Failed to create file: %s", path.c_str());
        return false;
    }

    std::ofstream file(PathConverter::ToRealPath(path));
    if (!file.is_open()) {
        WHBLogPrintf("Failed to create file: %s", path.c_str());
        return false;
    }
    file.close();

    WHBLogPrintf("Successfully created file: %s", path.c_str());
    return true;
}

bool FileManager::CreateDirectory(const std::string& path) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to create directory: %s", path.c_str());

    if (ResolveDestinationConflict(path, GetFileName(path)) != OpResult::Success) {
        WHBLogPrintf("Failed to create directory: %s", path.c_str());
        return false;
    }

    std::string realPath = PathConverter::ToRealPath(path);
    if (mkdir(realPath.c_str(), 0777) != 0) {
        WHBLogPrintf("Failed to create directory: %s", realPath.c_str());
        return false;
    }
    
    WHBLogPrintf("Successfully created directory: %s", path.c_str());
    return true;
}

bool FileManager::PathExists(const std::string& path, bool* isDirectory) {
    if (isDirectory) {
        *isDirectory = false;
    }
    if (path.empty()) {
        return false;
    }

    struct stat st;
    if (stat(PathConverter::ToRealPath(path).c_str(), &st) != 0) {
        return false;
    }

    if (isDirectory) {
        *isDirectory = S_ISDIR(st.st_mode);
    }
    return true;
}

std::string FileManager::GenerateUniqueName(const std::string& dir, const std::string& filename) {
    std::string base = filename;
    std::string extension;

    size_t dot = filename.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        base = filename.substr(0, dot);
        extension = filename.substr(dot);
    }

    std::string candidate = filename;
    for (int counter = 1; counter < 10000; counter++) {
        if (!PathExists(JoinPath(dir, candidate))) {
            break;
        }
        candidate = base + "(" + std::to_string(counter) + ")" + extension;
    }
    return candidate;
}

std::string FileManager::ResolveDestinationPath(const std::string& sourcePath, const std::string& destDir) {
    std::string filename = GetFileName(sourcePath);

    if (GetParentPath(sourcePath) == GetDirectoryPath(destDir)) {
        filename = GenerateUniqueName(destDir, filename);
    }

    return JoinPath(destDir, filename);
}

void FileManager::ApproveOverwrite(const std::string& path) {
    mApprovedOverwrites.push_back(path);
    ApproveBrickDelete(path);
}

void FileManager::ClearApprovedOverwrites() {
    mApprovedOverwrites.clear();
    mApprovedBrickDeletes.clear();
}

FileManager::OpResult FileManager::ResolveDestinationConflict(const std::string& destPath,
                                                              const std::string& destName) {
    bool destIsDirectory = false;
    if (!PathExists(destPath, &destIsDirectory)) {
        return OpResult::Success;
    }

    if (std::find(mApprovedOverwrites.begin(), mApprovedOverwrites.end(), destPath) == mApprovedOverwrites.end()) {
        WHBLogPrintf("Destination already exists and was not approved: %s", destName.c_str());
        return OpResult::Cancelled;
    }

    WHBLogPrintf("Replacing existing entry: %s", destName.c_str());
    if (!DeleteEntry(destPath, destIsDirectory)) {
        WHBLogPrintf("Failed to remove existing entry: %s", destPath.c_str());
        return OpResult::Failed;
    }

    return OpResult::Success;
}

FileManager::OpResult FileManager::PasteEntry(const std::string& sourcePath, const std::string& destDir, bool isDirectory) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to paste: %s to %s (isDir: %d)", sourcePath.c_str(), destDir.c_str(), isDirectory);

    // Calculate total size upfront so progress is reported
    std::string realSourcePath = PathConverter::ToRealPath(sourcePath);
    uint64_t totalBytes = CalculateTotalSize(realSourcePath);
    WHBLogPrintf("Total bytes to copy: %llu", (unsigned long long)totalBytes);

    uint64_t bytesCopied = 0;
    return PasteEntryInternal(sourcePath, destDir, isDirectory, bytesCopied, totalBytes);
}

uint64_t FileManager::CalculateTotalSize(const std::string& realPath) {
    struct stat st;
    if (stat(realPath.c_str(), &st) != 0) {
        return 0;
    }

    if (S_ISDIR(st.st_mode)) {
        uint64_t total = 0;
        DIR* dir = opendir(realPath.c_str());
        if (!dir) return 0;

        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") continue;
            std::string childPath = realPath;
            if (childPath.back() != '/') childPath += "/";
            childPath += entry->d_name;
            total += CalculateTotalSize(childPath);
        }
        closedir(dir);
        return total;
    } else {
        return static_cast<uint64_t>(st.st_size);
    }
}

FileManager::OpResult FileManager::PasteEntryInternal(const std::string& sourcePath, const std::string& destDir,
                                                      bool isDirectory, uint64_t& bytesCopied, uint64_t totalBytes) {
    if (isDirectory && IsSameOrInsideDirectory(destDir, sourcePath)) {
        WHBLogPrintf("Refusing to copy a folder into itself: %s", sourcePath.c_str());
        return OpResult::Failed;
    }

    std::string filename = GetFileName(sourcePath);
    std::string destPath = ResolveDestinationPath(sourcePath, destDir);

    if (sourcePath == destPath) {
        WHBLogPrintf("Source and destination are the same, skipping");
        return OpResult::Failed;
    }

    std::string realSourcePath = PathConverter::ToRealPath(sourcePath);
    std::string realDestPath   = PathConverter::ToRealPath(destPath);

    if (isDirectory) {
        bool destIsDirectory = false;
        bool destExists = PathExists(destPath, &destIsDirectory);
        if (destExists && !destIsDirectory) {
            OpResult conflict = ResolveDestinationConflict(destPath, filename);
            if (conflict != OpResult::Success) {
                return conflict;
            }
            destExists = false;
        }

        if (!destExists) {
            if (mkdir(realDestPath.c_str(), 0777) != 0) {
                WHBLogPrintf("Failed to create destination directory: %s", realDestPath.c_str());
                return OpResult::Failed;
            }
        }

        DIR* dir = opendir(realSourcePath.c_str());
        if (!dir) {
            WHBLogPrintf("Failed to open source directory: %s", realSourcePath.c_str());
            return OpResult::Failed;
        }

        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") continue;

            std::string entrySourcePath = JoinPath(sourcePath, entry->d_name);

            struct stat st;
            bool entryIsDir = false;
            if (stat(PathConverter::ToRealPath(entrySourcePath).c_str(), &st) == 0) {
                entryIsDir = S_ISDIR(st.st_mode);
            }

            OpResult result = PasteEntryInternal(entrySourcePath, destPath, entryIsDir, bytesCopied, totalBytes);
            if (result != OpResult::Success) {
                closedir(dir);
                return result;
            }
        }
        closedir(dir);
        return OpResult::Success;
    } else {
        OpResult conflict = ResolveDestinationConflict(destPath, filename);
        if (conflict != OpResult::Success) {
            return conflict;
        }

        // Copy file in chunks so progress is reported correctly
        static const size_t CHUNK_SIZE = 256 * 1024;
        std::vector<char> buffer(CHUNK_SIZE);
        std::ifstream src(realSourcePath.c_str(), std::ios::binary);
        if (!src.is_open()) {
            WHBLogPrintf("Failed to open source file: %s", realSourcePath.c_str());
            return OpResult::Failed;
        }

        std::ofstream dst(realDestPath.c_str(), std::ios::binary);
        if (!dst.is_open()) {
            WHBLogPrintf("Failed to create destination file: %s", realDestPath.c_str());
            return OpResult::Failed;
        }

        while (src) {
            src.read(buffer.data(), CHUNK_SIZE);
            std::streamsize bytesRead = src.gcount();
            if (bytesRead <= 0) break;

            dst.write(buffer.data(), bytesRead);
            if (!dst.good()) {
                WHBLogPrintf("Error writing to destination file: %s", realDestPath.c_str());
                return OpResult::Failed;
            }

            bytesCopied += static_cast<uint64_t>(bytesRead);

            if (mCopyProgressCallback) {
                mCopyProgressCallback(bytesCopied, totalBytes);
            }
        }

        if (!dst.good() && !dst.eof()) {
            WHBLogPrintf("Error writing to destination file: %s", realDestPath.c_str());
            return OpResult::Failed;
        }

        WHBLogPrintf("Successfully copied file: %s to %s", sourcePath.c_str(), destPath.c_str());
        return OpResult::Success;
    }
}

void FileManager::CollectPasteConflicts(const std::string& sourcePath, const std::string& destDir,
                                        bool isDirectory, std::vector<std::string>& conflicts) {
    CollectPasteConflictsInternal(sourcePath, destDir, isDirectory, conflicts);
}

void FileManager::CollectPasteConflictsInternal(const std::string& sourcePath, const std::string& destDir,
                                                bool isDirectory, std::vector<std::string>& conflicts) {
    if (isDirectory && IsSameOrInsideDirectory(destDir, sourcePath)) {
        return;
    }

    std::string destPath = ResolveDestinationPath(sourcePath, destDir);

    bool destIsDirectory = false;
    if (!PathExists(destPath, &destIsDirectory)) {
        return;
    }

    if (isDirectory && destIsDirectory) {
        DIR* dir = opendir(PathConverter::ToRealPath(sourcePath).c_str());
        if (!dir) {
            return;
        }

        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") continue;

            std::string entrySourcePath = JoinPath(sourcePath, entry->d_name);

            struct stat st;
            bool entryIsDir = false;
            if (stat(PathConverter::ToRealPath(entrySourcePath).c_str(), &st) == 0) {
                entryIsDir = S_ISDIR(st.st_mode);
            }

            CollectPasteConflictsInternal(entrySourcePath, destPath, entryIsDir, conflicts);
        }
        closedir(dir);
        return;
    }

    conflicts.push_back(destPath);
}

FileManager::OpResult FileManager::MoveEntry(const std::string& sourcePath, const std::string& destDir, bool isDirectory) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to move: %s to %s (isDir: %d)", sourcePath.c_str(), destDir.c_str(), isDirectory);

    if (isDirectory && IsSameOrInsideDirectory(destDir, sourcePath)) {
        WHBLogPrintf("Refusing to move a folder into itself: %s", sourcePath.c_str());
        return OpResult::Failed;
    }

    std::string filename = GetFileName(sourcePath);
    std::string destPath = JoinPath(destDir, filename);

    if (sourcePath == destPath) {
        WHBLogPrintf("Source and destination are the same, skipping");
        return OpResult::Failed;
    }

    if (GetParentPath(sourcePath) == GetDirectoryPath(destDir)) {
        WHBLogPrintf("Source and destination folder are the same, skipping move");
        return OpResult::Failed;
    }

    bool destIsDirectory = false;
    if (PathExists(destPath, &destIsDirectory)) {
        if (!isDirectory || !destIsDirectory) {
            OpResult conflict = ResolveDestinationConflict(destPath, filename);
            if (conflict != OpResult::Success) {
                return conflict;
            }
        }
    }

    std::string realSourcePath = PathConverter::ToRealPath(sourcePath);
    std::string realDestPath = PathConverter::ToRealPath(destPath);
    if (rename(realSourcePath.c_str(), realDestPath.c_str()) == 0) {
        WHBLogPrintf("Successfully moved using rename: %s to %s", sourcePath.c_str(), destPath.c_str());
        return OpResult::Success;
    }

    WHBLogPrintf("Rename failed, falling back to copy+delete");
    OpResult copied = PasteEntry(sourcePath, destDir, isDirectory);
    if (copied != OpResult::Success) {
        return copied;
    }

    if (DeleteEntry(sourcePath, isDirectory)) {
        WHBLogPrintf("Successfully moved using copy+delete: %s to %s", sourcePath.c_str(), destPath.c_str());
        return OpResult::Success;
    }

    WHBLogPrintf("Failed to delete source after copy: %s", sourcePath.c_str());
    return OpResult::Failed;
}

bool FileManager::RenameEntry(const std::string& oldPath, const std::string& newName) {
    MutationScope mutationScope;
    ResetFolderSizes();
    WHBLogPrintf("Attempting to rename: %s to %s", oldPath.c_str(), newName.c_str());

    size_t lastSlash = oldPath.find_last_of('/');
    if (lastSlash == std::string::npos) {
        WHBLogPrintf("Invalid path format: %s", oldPath.c_str());
        return false;
    }

    std::string directory = oldPath.substr(0, lastSlash);

    if (directory.empty() || directory == "/") {
        WHBLogPrintf("Refusing to rename a top-level volume: %s", oldPath.c_str());
        return false;
    }

    std::string newPath = directory;
    if (newPath.back() != '/') {
        newPath += "/";
    }
    newPath += newName;

    if (oldPath == newPath) {
        WHBLogPrintf("Source and destination are the same, skipping");
        return false;
    }

    std::string brickRoot = BrickSensitiveRoot(oldPath);
    if (brickRoot.empty()) {
        brickRoot = BrickSensitiveRoot(newPath);
    }
    if (!brickRoot.empty() && !IsBrickRenameApproved(oldPath) && !IsBrickRenameApproved(newPath)) {
        WHBLogPrintf("Refusing rename inside %s without confirmation: %s to %s",
                     brickRoot.c_str(), oldPath.c_str(), newPath.c_str());
        return false;
    }

    if (ResolveDestinationConflict(newPath, newName) != OpResult::Success) {
        WHBLogPrintf("Failed to rename: %s to %s", oldPath.c_str(), newPath.c_str());
        return false;
    }

    std::string realOldPath = PathConverter::ToRealPath(oldPath);
    std::string realNewPath = PathConverter::ToRealPath(newPath);

    if (rename(realOldPath.c_str(), realNewPath.c_str()) != 0) {
        WHBLogPrintf("Failed to rename: %s to %s", oldPath.c_str(), newPath.c_str());
        return false;
    }

    WHBLogPrintf("Successfully renamed: %s to %s", oldPath.c_str(), newPath.c_str());
    return true;
}
