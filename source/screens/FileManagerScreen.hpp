#pragma once

#include "../Screen.hpp"
#include "../Gfx.hpp"
#include "../filemanager/FileManager.h"
#include "../utils/wup/TitleInstaller.hpp"
#include <memory>
#include <set>

class TextEditorScreen;
class ImageViewerScreen;
class GifViewerScreen;
class PdfViewerScreen;
class VideoPlayerScreen;
class AudioPlayerScreen;
class SettingsScreen;
class ArchiveViewerScreen;
class AppStoreScreen;

class FileManagerScreen : public Screen {
public:
    FileManagerScreen();
    ~FileManagerScreen() override;
    void Draw() override;
    bool Update(Input &input) override;

private:
    enum class PendingAction {
        None,
        Paste,
        Rename,
        CreateFile,
        CreateFolder
    };

    enum class BrickWarningAction {
        Delete,
        Rename
    };

    FileManager mFileManager;
    size_t mSelectedIndex;
    size_t mScrollOffset;
    uint32_t mVolumeSpaceVersion = 0;

    FileManager mSplitManager;
    size_t      mSplitSelectedIndex;
    size_t      mSplitScrollOffset;
    std::vector<std::string> mSplitVisitedDirStack;
    bool        mSplitActive;
    int         mSplitPane;
    int         mSplitDividerX;
    bool        mSplitDividerDragging;
    bool        mPointerDividerDragging;
    std::unique_ptr<TextEditorScreen> mTextEditor;
    std::unique_ptr<ImageViewerScreen> mImageViewer;
    std::unique_ptr<GifViewerScreen> mGifViewer;
    std::unique_ptr<PdfViewerScreen> mPdfViewer;
    std::unique_ptr<VideoPlayerScreen> mVideoPlayer;
    std::unique_ptr<AudioPlayerScreen> mAudioPlayer;
    std::unique_ptr<ArchiveViewerScreen> mArchiveViewer;
    std::unique_ptr<AppStoreScreen> mAppStore;
    std::unique_ptr<SettingsScreen> mSettingsScreen;
    bool mShowContextMenu;
    int mContextMenuSelection;
    std::string mClipboardPath;
    bool mClipboardIsDirectory;
    bool mClipboardIsMove;
    std::vector<std::string> mVisitedDirStack;
    bool mShowDeletionModal;
    std::string mDeletionFileName;
    bool mShowLoadingModal;
    std::string mLoadingPath;
    uint64_t mLoadingStartTime;
    bool mShowLaunchConfirmModal;
    std::string mLaunchFileName;
    std::string mLaunchFilePath;
    int mLaunchModalSelection;
    bool mShowForwarderTargetModal;
    int mForwarderTargetSelection;
    std::string mForwarderSourcePath;
    std::string mForwarderSourceName;
    bool mShowForwarderProgressModal;
    std::shared_ptr<wup::ForwarderInstallJob> mForwarderJob;
    uint64_t mLastUpdateTick;
    float mHoldTimer;
    float mRepeatAccum;
    
    bool mShowCopyProgressModal;
    uint64_t mCopyProgressBytes;
    uint64_t mCopyProgressTotal;
    std::string mCopyProgressName;
    bool mCopyProgressIsMove;
    bool mCopyProgressIsExtract;
    
    bool mShowDeleteConfirmModal;
    int mDeleteConfirmSelection;
    std::vector<std::string> mPendingDeletePaths;
    std::vector<bool> mPendingDeleteIsDirectories;
    std::vector<std::string> mPendingDeleteFileNames;

    bool mShowBrickWarningModal;
    int mBrickWarningSelection;
    BrickWarningAction mBrickWarningAction;
    std::string mPendingRenamePath;
    std::string mPendingRenameName;

    bool mShowOverwriteModal;
    int mOverwriteSelection;
    std::vector<std::string> mPendingOverwritePaths;
    size_t mPendingOverwriteIndex;
    PendingAction mPendingOverwriteAction;
    std::string mPendingTargetPath;
    std::string mPendingTargetName;
    std::string mPendingDuplicatePath;

    std::vector<std::string> mPendingPastePaths;
    std::vector<bool> mPendingPasteIsDirectories;
    bool mPendingPasteIsMove;
    
    bool mSelectionMode;
    std::set<size_t> mSelectedIndices;
    std::vector<std::string> mMultiClipboardPaths;
    std::vector<bool> mMultiClipboardIsDirectory;
    bool mMultiClipboardIsMove;

    bool mShowMessageModal;
    std::string mMessageTitle;
    std::string mMessageText;

    bool mShowInfoModal;
    std::string mInfoTitle;
    std::string mInfoSizeText;

    bool mSdCardRemoved = false;

    bool mShowFtpModal;
    std::string mFtpIp;

    // GamePad touch navigation gesture: a press becomes a tap unless it travels far enough
    // to count as a drag.
    bool   mTouchTracking;
    bool   mTouchScrolling;
    int    mTouchStartY;
    int    mTouchLastY;
    int    mTouchAccum;
    size_t mTouchTapIndex;

    // Row being renamed live by the keyboard after a New File / New Folder.
    size_t      mLiveRenameIndex;
    std::string mLiveRenameName;
    // Resting touch on a row without dragging opens its context menu.
    uint64_t mTouchHoldTick;
    bool     mTouchHoldFired;

    bool mPointerValid;
    int  mPointerX;
    int  mPointerY;
    int      mPointerHint;
    uint32_t mPointerHintButton;

    struct HomebrewEntry {
        std::string folder;
        std::string fileName;
        std::string displayPath;
        std::string realPath;
        std::string name;
        bool isWuhb = false;
        std::vector<uint8_t> iconTga;
        std::string iconPngPath;
        SDL_Texture* iconTexture = nullptr;
        bool iconTried = false;
    };

    bool mHomebrewView = false;
    std::vector<HomebrewEntry> mHomebrewItems;
    size_t mHomebrewSelected = 0;
    int mHomebrewScrollRow = 0;

    void OpenHomebrewView();
    void CloseHomebrewView();
    void RefreshHomebrewList();
    void EnsureHomebrewVisible();
    void HomebrewScrollByRows(int rows);
    void MoveHomebrewSelection(int dx, int dy);
    void HomebrewHover(int x, int y);
    void ApplyHomebrewTouch(Input& input);
    void DrawHomebrewGrid();
    SDL_Texture* HomebrewIconTexture(HomebrewEntry& entry);

    static bool IsTextFile(const std::string& filename);
    static bool IsImageFile(const std::string& filename);
    static bool IsVideoFile(const std::string& filename);
    static bool IsAudioFile(const std::string& filename);
    static bool IsRPXFile(const std::string& filename);
    static bool IsWUHBFile(const std::string& filename);
    
    struct ButtonRect {
        int x;
        int y;
        int w;
        int h;

        bool Contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    static ButtonRect ModalPanelRect(int width, int height);
    static ButtonRect ModalButtonRect(int modalX, int modalWidth, int y,
                                      int buttonWidth, int spacing, int index);
    static ButtonRect OverwriteButtonRect(int modalX, int modalWidth, int optionCount,
                                          int index, int y);
    static ButtonRect ContextMenuPanelRect(int optionCount);
    static ButtonRect ContextMenuItemRect(const ButtonRect& panel, int index);

    FileManager& CurrentManager();
    size_t& CurrentSelection();
    size_t& CurrentScroll();
    std::vector<std::string>& CurrentVisitedStack();
    int  ClampedSplitDividerX() const;
    void SetSplitDivider(int x);
    void PersistSplitDivider();
    bool ApplySplitDividerTouch(Input &input);
    void BeginSplit();
    void CloseSplit();
    void RefreshPanes();
    void RecoverPane(FileManager& manager, size_t& selectedIndex, size_t& scrollOffset,
                     std::vector<std::string>& visitedStack);
    bool CanSplitSelectedEntry();
    bool CanShowSplitOption();
    int  ContextMenuOptionCount();
    int  SplitMenuItemIndex();
    bool CanInstallForwarderSelectedEntry();
    int  InstallForwarderMenuItemIndex();
    bool CanShowInfoOption();
    int  InfoMenuItemIndex();

    void ApplyTouch(Input &input);
    void ApplyListTouch(Input &input);
    void ApplyPointer(Input &input);
    const char *BottomBarLeftHint() const;
    void ScrollListBy(int rows);
    static void DrawEntryIcon(const FileEntry& entry, int x, int y, int size, SDL_Color color);
    void DrawContextMenu();
    void DrawPane(FileManager& manager, size_t& selectedIndex, size_t& scrollOffset,
                  int paneX, int paneWidth, int visibleItems, bool active);
    void DrawSplitDivider();
    void DrawActivePaneBorder();
    bool CanExtractSelectedEntry();
    bool CanDeleteInCurrentPath();
    bool CanRenameInCurrentPath();
    bool CanSelectInCurrentPath();
    bool CanPasteInCurrentPath();
    bool CanCreateInCurrentPath();
    void DrawDeletionModal();
    void DrawDeleteConfirmModal();
    void DrawBrickWarningModal();
    bool PendingDeleteTargetsCriticalStorage() const;
    std::string PendingDeleteVolumeText() const;
    std::string PendingBrickVolumeText() const;
    std::string BrickWarningSubject() const;
    void CancelPendingBrickAction();
    void RequestRename(const std::string& oldPath, const std::string& newName);
    void PerformRename(const std::string& oldPath, const std::string& newName);
    void PerformPendingDelete();
    void ClearPendingDelete();
    void DrawOverwriteModal();
    void DrawLoadingModal();
    void DrawLaunchConfirmModal();
    void DrawForwarderTargetModal();
    void DrawForwarderProgressModal();
    void StartForwarderInstall(bool toUsb);
    void PollForwarderJob();
    void DrawCopyProgressModal();
    void DrawMessageModal();
    void DrawInfoModal();
    void ShowFolderInfo(const FileEntry& entry);
    void DrawSdCardModal();
    void DrawFtpModal();
    void CreateNewFile(const std::string& filename);
    void CreateNewFolder(const std::string& foldername);
    void BeginNewEntry(bool directory);
    void AskToOverwrite(PendingAction action, const std::string& existingPath, const std::string& newName = "");
    void RunPendingAction(PendingAction action, const std::string& targetPath, const std::string& targetName);
    int OverwriteOptionCount() const;
    void StartPaste();
    void QueuePaste(const std::vector<std::string>& paths, const std::vector<bool>& isDirectories, bool isMove);
    bool PerformPaste();
    void ExtractArchiveEntry(const FileEntry& entry);
    void ShowMessage(const std::string& title, const std::string& message);
    void ClearPendingPaste();
    void ClearPendingOverwrite();
    bool ScanDirectoryWithModal(const std::string& path);
    void LaunchHomebrew(const std::string& path);
};
