#pragma once

#include <string>
#include <vector>
#include <functional>
#include <ctime>

static constexpr const char* DATE_TEXT_SAMPLE = "2026-09-28 19:35 PM";

struct FileEntry {
    std::string name;
    std::string path;
    bool isDirectory;
    size_t size;
    bool isHidden;
    std::string displayName;
    std::string sizeText;
    time_t modifiedTime = 0;
    std::string dateText;
    std::string spaceText;
};

class FileManager {
public:
    enum class OpResult {
        Success,
        Failed,
        Cancelled
    };

    enum class SortMode {
        NameAscending,
        NameDescending,
        SizeDescending,
        SizeAscending,
        DateDescending,
        DateAscending
    };

    FileManager();
    bool ScanDirectory(const std::string& path);
    const std::vector<FileEntry>& GetEntries() const { return mEntries; }
    std::string GetCurrentPath() const { return mCurrentPath; }
    bool NavigateUp();
    void SetSortMode(SortMode mode);
    SortMode GetSortMode() const { return mSortMode; }
    SortMode CycleSortMode(bool reverse = false);
    static const char* SortModeName(SortMode mode);
    void SortEntries();
    bool DeleteEntry(const std::string& path, bool isDirectory);
    bool CreateFile(const std::string& path);
    bool CreateDirectory(const std::string& path);
    OpResult PasteEntry(const std::string& sourcePath, const std::string& destDir, bool isDirectory);
    OpResult MoveEntry(const std::string& sourcePath, const std::string& destDir, bool isDirectory);

    using BatchCopyProgressCallback = std::function<void(const std::string&, uint64_t, uint64_t)>;
    std::vector<OpResult> PasteEntries(const std::vector<std::string>& sourcePaths,
                                       const std::vector<bool>& isDirectories,
                                       const std::string& destDir,
                                       bool isMove,
                                       const BatchCopyProgressCallback& progress);
    bool RenameEntry(const std::string& oldPath, const std::string& newName);

    void CollectPasteConflicts(const std::string& sourcePath, const std::string& destDir, bool isDirectory,
                               std::vector<std::string>& conflicts);

    void ApproveOverwrite(const std::string& path);
    void ClearApprovedOverwrites();

    static std::string BrickSensitiveRoot(const std::string& displayPath);
    static bool IsBrickSensitivePath(const std::string& displayPath);

    void ApproveBrickDelete(const std::string& path);
    void ClearApprovedBrickDeletes();

    void ApproveBrickRename(const std::string& path);
    void ClearApprovedBrickRenames();

    static bool PathExists(const std::string& path, bool* isDirectory = nullptr);

    static std::string JoinPath(const std::string& dir, const std::string& name);

    static uint32_t VolumeSpaceVersion();

    static std::string VolumeSpaceText(const std::string& path);

    static std::string GenerateUniqueName(const std::string& dir, const std::string& filename);

    static void StopVolumeSpaceWorker();

    void SetProgressCallback(std::function<void()> callback) { mProgressCallback = callback; }

    using CopyProgressCallback = std::function<void(uint64_t, uint64_t)>;
    void SetCopyProgressCallback(CopyProgressCallback callback) { mCopyProgressCallback = callback; }

    static uint64_t CalculateTotalSize(const std::string& realPath);

private:
    std::string ResolveDestinationPath(const std::string& sourcePath, const std::string& destDir);

    OpResult ResolveDestinationConflict(const std::string& destPath, const std::string& destName);
    std::vector<FileEntry> mEntries;
    std::string mCurrentPath;
    SortMode mSortMode = SortMode::NameAscending;
    
    std::function<void()> mProgressCallback;
    CopyProgressCallback mCopyProgressCallback;
    std::vector<std::string> mApprovedOverwrites;
    std::vector<std::string> mApprovedBrickDeletes;
    std::vector<std::string> mApprovedBrickRenames;

    bool IsBrickDeleteApproved(const std::string& path) const;
    bool IsBrickRenameApproved(const std::string& path) const;

    OpResult PasteEntryInternal(const std::string& sourcePath, const std::string& destDir,
                                bool isDirectory, uint64_t& bytesCopied, uint64_t totalBytes);
    void CollectPasteConflictsInternal(const std::string& sourcePath, const std::string& destDir,
                                       bool isDirectory, std::vector<std::string>& conflicts);
};
