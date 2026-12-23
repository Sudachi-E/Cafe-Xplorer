#include "FileManager.h"
#include "PathConverter.hpp"
#include "../utils/DateTimeUtils.hpp"
#include "../utils/logger.h"
#include "../utils/config/Settings.hpp"
#include "../utils/fs/FilesystemManager.hpp"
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
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <atomic>
#include <functional>
#include <memory>
#include "FileWorkPool.hpp"
#include "FileIoLock.hpp"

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

static volatile uint32_t sVolumeSpaceVersion = 0;

static bool IsSdVolumeRealPath(const std::string& realPath) {
    if (realPath == "storage_sd:" || realPath.rfind("storage_sd:/", 0) == 0) {
        return true;
    }
    return realPath == "fs:/vol/external01" ||
           realPath.rfind("fs:/vol/external01/", 0) == 0;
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

    std::string cachedText;
    const bool fresh = ReadCachedVolumeSpace(realPath, cachedText);
    if (fresh) {
        fileEntry.spaceText = cachedText;
        return;
    }
    QueueVolumeSpace(fileEntry.path);
}

struct PasteProgress {
    std::mutex lock;
    std::string name;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    std::atomic<bool> failed{false};
    std::atomic<bool> abort{false};
};

static void SortVectorByMode(std::vector<FileEntry>& entries, FileManager::SortMode mode) {
    auto compareByMode = [mode](const FileEntry& a, const FileEntry& b) {
        switch (mode) {
            case FileManager::SortMode::NameDescending:
                if (a.name != b.name) return a.name > b.name;
                break;
            case FileManager::SortMode::SizeDescending:
                if (a.size != b.size) return a.size > b.size;
                break;
            case FileManager::SortMode::SizeAscending:
                if (a.size != b.size) return a.size < b.size;
                break;
            case FileManager::SortMode::DateDescending:
                if (a.modifiedTime != b.modifiedTime) return a.modifiedTime > b.modifiedTime;
                break;
            case FileManager::SortMode::DateAscending:
                if (a.modifiedTime != b.modifiedTime) return a.modifiedTime < b.modifiedTime;
                break;
            case FileManager::SortMode::NameAscending:
            default:
                if (a.name != b.name) return a.name < b.name;
                break;
        }
        return a.name < b.name;
    };
    std::sort(entries.begin(), entries.end(), [&compareByMode](const FileEntry& a, const FileEntry& b) {
        if (a.isDirectory != b.isDirectory) {
            return a.isDirectory;
        }
        return compareByMode(a, b);
    });
}

namespace {

struct VolumeSpaceTextCache {
    std::string text;
    uint64_t    tick = 0;
    uint64_t    attemptTick = 0;
};

std::map<std::string, VolumeSpaceTextCache> sVolumeSpaceTextCache;

std::mutex              sVolumeSpaceMutex;
std::deque<std::string> sVolumeSpaceQueue;
std::set<std::string>   sVolumeSpaceQueued;

OSThread sVolumeSpaceThread;
uint8_t  sVolumeSpaceStack[32 * 1024];
bool     sVolumeSpaceThreadStarted = false;
volatile bool sVolumeSpaceStop = false;

constexpr uint64_t kVolumeSpaceMaxAgeMs = 10000;

uint64_t SpaceCacheNow() {
    return OSTicksToMilliseconds(OSGetSystemTime());
}

std::string ComputeSdVolumeSpaceText() {
    uint64_t freeBytes = 0;
    uint64_t totalBytes = 0;
    bool freeKnown = false;
    if (!FilesystemManager::GetSdSpace(freeBytes, totalBytes, freeKnown) || totalBytes == 0) {
        return std::string();
    }
    if (!freeKnown) {
        static bool sLoggedTotalOnly = false;
        if (!sLoggedTotalOnly) {
            sLoggedTotalOnly = true;
            WHBLogPrintf("[sdspace] free space unknown, showing the total only");
        }
        return FormatSizeText(totalBytes) + " total";
    }
    return FormatSizeText(freeBytes) + " free / " + FormatSizeText(totalBytes);
}

std::string ComputeVolumeSpaceText(const std::string& volumeRealPath) {
    if (IsSdVolumeRealPath(volumeRealPath)) {
        return ComputeSdVolumeSpaceText();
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

std::string VolumeRealPathFor(const std::string& path) {
    const std::string realPath = PathConverter::ToRealPath(path);
    const size_t deviceSeparator = realPath.find(":/");
    if (deviceSeparator == std::string::npos) {
        return std::string();
    }
    const std::string volumeRealPath = realPath.substr(0, deviceSeparator + 2);
    if (volumeRealPath == "fs:/") {
        return std::string();
    }
    return volumeRealPath;
}

std::string ComputeAndStoreVolumeSpaceText(const std::string& path) {
    const std::string volumeRealPath = VolumeRealPathFor(path);
    if (volumeRealPath.empty()) {
        return std::string();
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
        cached.tick = text.empty() ? 0 : now;
        cached.attemptTick = now;
        cached.text = text;
    }

    return text;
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
    while (!sVolumeSpaceStop) {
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

        const std::string text = ComputeAndStoreVolumeSpaceText(path);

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
                        OS_THREAD_ATTRIB_AFFINITY_ANY)) {
        WHBLogPrintf("[space] could not start the volume space worker");
        return;
    }
    OSResumeThread(&sVolumeSpaceThread);
}

void QueueVolumeSpace(const std::string& path) {
    if (sVolumeSpaceStop) {
        return;
    }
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

void FileManager::StopVolumeSpaceWorker() {
    if (!sVolumeSpaceThreadStarted) {
        return;
    }
    sVolumeSpaceStop = true;
    FilesystemManager::StopSdSpaceScan();
    OSJoinThread(&sVolumeSpaceThread, nullptr);
    sVolumeSpaceThreadStarted = false;
    WHBLogPrintf("[space] volume space worker stopped");
}

std::string FileManager::VolumeSpaceText(const std::string& path) {
    const std::string volumeRealPath = VolumeRealPathFor(path);
    if (volumeRealPath.empty()) {
        return std::string();
    }

    if (IsSdVolumeRealPath(volumeRealPath)) {

        const uint64_t now = SpaceCacheNow();
        std::string text;
        bool needQueue = false;
        {
            std::lock_guard<std::mutex> lock(sVolumeSpaceMutex);
            const auto cached = sVolumeSpaceTextCache.find(volumeRealPath);
            if (cached == sVolumeSpaceTextCache.end()) {
                needQueue = true;
            } else {
                text = cached->second.text;
                if (text.empty()) {
                    const uint64_t attemptAge = (cached->second.attemptTick != 0 &&
                                                 now >= cached->second.attemptTick)
                                                    ? now - cached->second.attemptTick
                                                    : 0;
                    needQueue = attemptAge >= 2000;
                } else if (cached->second.tick != 0 && now >= cached->second.tick &&
                           now - cached->second.tick >= 30000) {
                    needQueue = true;
                }
            }
        }
        if (needQueue) {
            QueueVolumeSpace(path);
        }
        return text;
    }

    return ComputeAndStoreVolumeSpaceText(path);
}

uint32_t FileManager::VolumeSpaceVersion() {
    return sVolumeSpaceVersion;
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

    if (path == "/" || path.empty()) {
        if (PathConverter::IsVirtualDirectory("/")) {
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

            return true;
        }
    }

    std::string realPath = PathConverter::ToRealPath(path);

    DIR* dir = opendir(realPath.c_str());

    if (!dir) {
        WHBLogPrintf("Failed to open real directory: %s (errno %d)", realPath.c_str(), errno);

        if (PathConverter::IsVirtualDirectory(path)) {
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

            return true;
        }

        WHBLogPrintf("Not a virtual directory either, giving up");
        return false;
    }

    std::string realDir = realPath;
    if (!realDir.empty() && realDir.back() != '/') {
        realDir += '/';
    }

    struct RawEntry {
        std::string name;
        std::string displayPath;
        struct stat st;
        bool hasStat = false;
    };
    struct ScanState {
        std::string path;
        std::string realDir;
        bool showHidden = false;
        SortMode sortMode = SortMode::NameAscending;
        std::vector<RawEntry> raw;
        std::vector<FileEntry> entries;
    };

    auto state = std::make_shared<ScanState>();
    state->path = path;
    state->realDir = realDir;
    state->showHidden = Settings::GetShowHiddenFiles();
    state->sortMode = mSortMode;

    auto job = FileWorkPool::Submit([state, dir]() {
        struct dirent* entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") {
                continue;
            }
            if (!state->showHidden && entry->d_name[0] == '.') {
                continue;
            }
            RawEntry raw;
            raw.name = entry->d_name;
            if (state->path.back() == '/') {
                raw.displayPath = state->path + entry->d_name;
            } else {
                raw.displayPath = state->path + "/" + entry->d_name;
            }
            if (entry->d_stat.st_mode != 0) {
                raw.st = entry->d_stat;
                raw.hasStat = true;
            }
            state->raw.push_back(std::move(raw));
        }
        closedir(dir);

        state->entries.resize(state->raw.size());
        const size_t count = state->raw.size();
        const size_t chunkSize = 64;
        std::vector<std::function<void()>> tasks;
        for (size_t start = 0; start < count; start += chunkSize) {
            size_t end = std::min(count, start + chunkSize);
            tasks.emplace_back([state, start, end]() {
                for (size_t i = start; i < end; i++) {
                    const RawEntry& raw = state->raw[i];
                    FileEntry fe{};
                    fe.name = raw.name;
                    fe.path = raw.displayPath;
                    fe.isDirectory = false;
                    fe.size = 0;
                    struct stat st{};
                    bool gotStat = raw.hasStat;
                    if (gotStat) {
                        st = raw.st;
                    } else {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        if (stat((state->realDir + raw.name).c_str(), &st) == 0) {
                            gotStat = true;
                        }
                    }
                    if (gotStat) {
                        fe.isDirectory = S_ISDIR(st.st_mode);
                        fe.size = st.st_size;
                        fe.modifiedTime = st.st_mtime;
                    }
                    state->entries[i] = std::move(fe);
                }
            });
        }
        FileWorkPool::RunParallel(std::move(tasks));

        for (auto& fe : state->entries) {
            PopulateVolumeSpace(fe);
            PopulateFileEntryDisplay(fe);
        }
        SortVectorByMode(state->entries, state->sortMode);
    });

    if (mProgressCallback) {
        FileWorkPool::WaitFor(job, [this]() {
            if (mProgressCallback) {
                mProgressCallback();
            }
        }, 16);
    } else {
        FileWorkPool::WaitFor(job, nullptr, 1);
    }

    mEntries = std::move(state->entries);
    mCurrentPath = path;
    return true;
}

const char* FileManager::SortModeName(SortMode mode) {
    switch (mode) {
        case SortMode::NameDescending: return "Z-A";
        case SortMode::SizeDescending: return "Size \xE2\x86\x91";
        case SortMode::SizeAscending:  return "Size \xE2\x86\x93";
        case SortMode::DateDescending: return "Date new";
        case SortMode::DateAscending:  return "Date old";
        case SortMode::NameAscending:
        default:                       return "A-Z";
    }
}

void FileManager::SetSortMode(SortMode mode) {
    mSortMode = mode;
    SortEntries();
}

FileManager::SortMode FileManager::CycleSortMode(bool reverse) {
    if (reverse) {
        switch (mSortMode) {
            case SortMode::NameAscending:  mSortMode = SortMode::DateAscending; break;
            case SortMode::NameDescending: mSortMode = SortMode::NameAscending; break;
            case SortMode::SizeDescending: mSortMode = SortMode::NameDescending; break;
            case SortMode::SizeAscending:  mSortMode = SortMode::SizeDescending; break;
            case SortMode::DateDescending: mSortMode = SortMode::SizeAscending; break;
            case SortMode::DateAscending:
            default:                       mSortMode = SortMode::DateDescending; break;
        }
    } else {
        switch (mSortMode) {
            case SortMode::NameAscending:  mSortMode = SortMode::NameDescending; break;
            case SortMode::NameDescending: mSortMode = SortMode::SizeDescending; break;
            case SortMode::SizeDescending: mSortMode = SortMode::SizeAscending; break;
            case SortMode::SizeAscending:  mSortMode = SortMode::DateDescending; break;
            case SortMode::DateDescending: mSortMode = SortMode::DateAscending; break;
            case SortMode::DateAscending:
            default:                       mSortMode = SortMode::NameAscending; break;
        }
    }
    SortEntries();
    return mSortMode;
}

void FileManager::SortEntries() {
    SortVectorByMode(mEntries, mSortMode);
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
    std::string brickRoot = BrickSensitiveRoot(path);
    if (!brickRoot.empty() && !IsBrickDeleteApproved(path)) {
        WHBLogPrintf("Refusing delete inside %s without confirmation: %s",
                     brickRoot.c_str(), path.c_str());
        return false;
    }

    std::string realPath = PathConverter::ToRealPath(path);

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

    return true;
}

bool FileManager::CreateFile(const std::string& path) {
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

    return true;
}

bool FileManager::CreateDirectory(const std::string& path) {
    if (ResolveDestinationConflict(path, GetFileName(path)) != OpResult::Success) {
        WHBLogPrintf("Failed to create directory: %s", path.c_str());
        return false;
    }

    std::string realPath = PathConverter::ToRealPath(path);
    if (mkdir(realPath.c_str(), 0777) != 0) {
        WHBLogPrintf("Failed to create directory: %s", realPath.c_str());
        return false;
    }
    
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
    // Calculate total size upfront so progress is reported
    std::string realSourcePath = PathConverter::ToRealPath(sourcePath);
    uint64_t totalBytes = CalculateTotalSize(realSourcePath);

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
        return OpResult::Success;
    }

    WHBLogPrintf("Rename failed, falling back to copy+delete");
    OpResult copied = PasteEntry(sourcePath, destDir, isDirectory);
    if (copied != OpResult::Success) {
        return copied;
    }

    if (DeleteEntry(sourcePath, isDirectory)) {
        return OpResult::Success;
    }

    WHBLogPrintf("Failed to delete source after copy: %s", sourcePath.c_str());
    return OpResult::Failed;
}

std::vector<FileManager::OpResult> FileManager::PasteEntries(
    const std::vector<std::string>& sourcePaths,
    const std::vector<bool>& isDirectories,
    const std::string& destDir,
    bool isMove,
    const BatchCopyProgressCallback& progress) {
    const size_t count = std::min(sourcePaths.size(), isDirectories.size());
    std::vector<OpResult> results(sourcePaths.size(), OpResult::Failed);
    auto state = std::make_shared<PasteProgress>();

    auto job = FileWorkPool::Submit([this, sourcePaths, isDirectories, destDir, isMove, count, state, &results]() {
        struct PendingCopyTask {
            std::string realSource;
            std::string realDest;
        };
        using TaskList = std::vector<PendingCopyTask>;

        auto runCopyTasks = [this, &state](const TaskList& tasks, uint64_t totalBytes) -> bool {
            {
                std::lock_guard<std::mutex> lock(state->lock);
                state->bytesDone = 0;
                state->bytesTotal = totalBytes;
            }
            state->failed.store(false);
            state->abort.store(false);
            if (tasks.empty()) {
                return true;
            }
            std::vector<std::function<void()>> runners;
            runners.reserve(tasks.size());
            for (size_t t = 0; t < tasks.size(); t++) {
                runners.emplace_back([this, &state, &tasks, t]() {
                    if (state->abort.load()) {
                        return;
                    }
                    const PendingCopyTask& task = tasks[t];
                    static const size_t CHUNK_SIZE = 256 * 1024;
                    std::vector<char> buffer(CHUNK_SIZE);
                    std::ifstream src;
                    {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        src.open(task.realSource.c_str(), std::ios::binary);
                    }
                    if (!src.is_open()) {
                        WHBLogPrintf("Failed to open source file: %s", task.realSource.c_str());
                        state->failed.store(true);
                        state->abort.store(true);
                        return;
                    }
                    std::ofstream dst;
                    {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        dst.open(task.realDest.c_str(), std::ios::binary | std::ios::trunc);
                    }
                    if (!dst.is_open()) {
                        WHBLogPrintf("Failed to create destination file: %s", task.realDest.c_str());
                        state->failed.store(true);
                        state->abort.store(true);
                        return;
                    }
                    bool ok = true;
                    while (true) {
                        if (state->abort.load()) {
                            ok = false;
                            break;
                        }
                        std::streamsize bytesRead = 0;
                        bool readBad = false;
                        {
                            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                            src.read(buffer.data(), static_cast<std::streamsize>(CHUNK_SIZE));
                            bytesRead = src.gcount();
                            readBad = src.bad();
                        }
                        if (bytesRead <= 0) {
                            if (readBad) {
                                ok = false;
                            }
                            break;
                        }
                        bool writeGood = true;
                        {
                            std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                            dst.write(buffer.data(), bytesRead);
                            writeGood = dst.good();
                        }
                        if (!writeGood) {
                            WHBLogPrintf("Error writing to destination file: %s", task.realDest.c_str());
                            ok = false;
                            break;
                        }
                        {
                            std::lock_guard<std::mutex> lock(state->lock);
                            state->bytesDone += static_cast<uint64_t>(bytesRead);
                        }
                    }
                    {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        src.close();
                        dst.close();
                    }
                    if (!ok || !dst.good()) {
                        state->failed.store(true);
                        state->abort.store(true);
                    }
                });
            }
            FileWorkPool::RunParallel(std::move(runners));
            return !state->failed.load();
        };

        std::function<OpResult(const std::string&, const std::string&, bool, TaskList&, uint64_t&)> buildEntry;
        buildEntry = [this, &buildEntry](const std::string& sourcePath, const std::string& parentDestDir,
                                         bool isDirectory, TaskList& tasks, uint64_t& totalBytes) -> OpResult {
            if (isDirectory && IsSameOrInsideDirectory(parentDestDir, sourcePath)) {
                WHBLogPrintf("Refusing to copy a folder into itself: %s", sourcePath.c_str());
                return OpResult::Failed;
            }
            std::string filename = GetFileName(sourcePath);
            std::string destPath = ResolveDestinationPath(sourcePath, parentDestDir);
            if (sourcePath == destPath) {
                WHBLogPrintf("Source and destination are the same, skipping");
                return OpResult::Failed;
            }
            std::string realSourcePath = PathConverter::ToRealPath(sourcePath);
            std::string realDestPath = PathConverter::ToRealPath(destPath);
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
                    bool created = false;
                    {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        created = mkdir(realDestPath.c_str(), 0777) == 0;
                    }
                    if (!created) {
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
                    if (std::string(entry->d_name) == "." || std::string(entry->d_name) == "..") {
                        continue;
                    }
                    std::string entrySourcePath = JoinPath(sourcePath, entry->d_name);
                    std::string realEntryPath = PathConverter::ToRealPath(entrySourcePath);
                    struct stat st{};
                    bool entryIsDir = false;
                    {
                        std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                        if (stat(realEntryPath.c_str(), &st) == 0) {
                            entryIsDir = S_ISDIR(st.st_mode);
                        }
                    }
                    OpResult result = buildEntry(entrySourcePath, destPath, entryIsDir, tasks, totalBytes);
                    if (result != OpResult::Success) {
                        closedir(dir);
                        return result;
                    }
                }
                closedir(dir);
                return OpResult::Success;
            }

            OpResult conflict = ResolveDestinationConflict(destPath, filename);
            if (conflict != OpResult::Success) {
                return conflict;
            }
            uint64_t size = 0;
            struct stat st{};
            {
                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                if (stat(realSourcePath.c_str(), &st) == 0 && st.st_size > 0) {
                    size = static_cast<uint64_t>(st.st_size);
                }
            }
            tasks.push_back(PendingCopyTask{realSourcePath, realDestPath});
            totalBytes += size;
            return OpResult::Success;
        };

        for (size_t i = 0; i < count; i++) {
            const std::string& srcPath = sourcePaths[i];
            bool isDirectory = isDirectories[i];
            {
                std::lock_guard<std::mutex> lock(state->lock);
                state->name = GetFileName(srcPath);
                state->bytesDone = 0;
                state->bytesTotal = 0;
            }
            state->failed.store(false);
            state->abort.store(false);

            TaskList tasks;
            uint64_t totalBytes = 0;
            OpResult result = OpResult::Success;

            if (isMove) {
                if (isDirectory && IsSameOrInsideDirectory(destDir, srcPath)) {
                    WHBLogPrintf("Refusing to move a folder into itself: %s", srcPath.c_str());
                    result = OpResult::Failed;
                } else {
                    std::string filename = GetFileName(srcPath);
                    std::string destPath = JoinPath(destDir, filename);
                    if (srcPath == destPath) {
                        WHBLogPrintf("Source and destination are the same, skipping");
                        result = OpResult::Failed;
                    } else if (GetParentPath(srcPath) == GetDirectoryPath(destDir)) {
                        WHBLogPrintf("Source and destination folder are the same, skipping move");
                        result = OpResult::Failed;
                    } else {
                        bool destIsDirectory = false;
                        if (PathExists(destPath, &destIsDirectory)) {
                            if (!isDirectory || !destIsDirectory) {
                                result = ResolveDestinationConflict(destPath, filename);
                            }
                        }
                        if (result == OpResult::Success) {
                            std::string realSourcePath = PathConverter::ToRealPath(srcPath);
                            std::string realDestPath = PathConverter::ToRealPath(destPath);
                            bool renamed = false;
                            {
                                std::lock_guard<std::recursive_mutex> lock(FileIoMutex());
                                renamed = rename(realSourcePath.c_str(), realDestPath.c_str()) == 0;
                            }
                            if (!renamed) {
                                WHBLogPrintf("Rename failed, falling back to copy+delete");
                                result = buildEntry(srcPath, destDir, isDirectory, tasks, totalBytes);
                                if (result == OpResult::Success) {
                                    if (!runCopyTasks(tasks, totalBytes)) {
                                        result = OpResult::Failed;
                                    } else if (DeleteEntry(srcPath, isDirectory)) {
                                        result = OpResult::Success;
                                    } else {
                                        WHBLogPrintf("Failed to delete source after copy: %s", srcPath.c_str());
                                        result = OpResult::Failed;
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                result = buildEntry(srcPath, destDir, isDirectory, tasks, totalBytes);
                if (result == OpResult::Success) {
                    if (!runCopyTasks(tasks, totalBytes)) {
                        result = OpResult::Failed;
                    }
                }
            }

            results[i] = result;
            if (result == OpResult::Cancelled) {
                break;
            }
        }
    });

    FileWorkPool::WaitFor(job, [state, progress]() {
        if (!progress) {
            return;
        }
        std::string name;
        uint64_t done = 0;
        uint64_t total = 0;
        {
            std::lock_guard<std::mutex> lock(state->lock);
            name = state->name;
            done = state->bytesDone;
            total = state->bytesTotal;
        }
        progress(name, done, total);
    }, 16);

    return results;
}

bool FileManager::RenameEntry(const std::string& oldPath, const std::string& newName) {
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

    return true;
}
