#pragma once

#include "../Screen.hpp"
#include "../utils/ArchiveExtractor.hpp"
#include <cstdint>
#include <string>
#include <vector>

class ArchiveViewerScreen : public Screen {
public:
    explicit ArchiveViewerScreen(const std::string& archivePath);
    ~ArchiveViewerScreen() override;

    void Draw() override;
    bool Update(Input &input) override;

    bool ShouldClose() const { return mShouldClose; }

private:
    struct Item {
        std::string name;
        std::string path;
        uint64_t size = 0;
        uint32_t dosDateTime = 0;
        bool isDirectory = false;
    };

    static std::string FormatSize(uint64_t bytes);
    static std::string FormatDate(uint32_t dosDateTime);

    void RebuildItems();
    void OpenSelected();
    void GoUp();
    void ExtractSelected();
    std::string Breadcrumb() const;
    std::string ExtractDestination() const;
    void DrawExtractProgress();
    void DrawMessageModal();

    std::string mArchivePath;
    std::string mArchiveName;
    std::vector<ArchiveExtractor::Entry> mEntries;
    std::vector<Item> mItems;
    std::vector<std::string> mDirectoryStack;
    std::string mCurrentDir;
    std::string mError;
    size_t mSelectedIndex;
    size_t mScrollOffset;
    bool mShouldClose;
    uint64_t mLastUpdateTick;
    float mHoldTimer;
    float mRepeatAccum;

    bool mExtracting;
    std::string mExtractName;
    uint64_t mExtractBytes;
    uint64_t mExtractTotal;
    bool mShowMessageModal;
    std::string mMessageTitle;
    std::string mMessageText;
};
