#pragma once

#include "../Screen.hpp"
#include "../Gfx.hpp"
#include "../filemanager/FileManager.h"
#include "../utils/network/FtpClient.hpp"
#include "../utils/wup/TitleInstaller.hpp"
#include <memory>
#include <set>
#include <coreinit/mcp.h>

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
    bool mLaunchConfirmIsGame = false;
    uint64_t mLaunchConfirmTitleId = 0;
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
    bool mCopyProgressIsCompress;
    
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
    bool mInfoIsFolder = false;
    std::string mInfoTitle;
    std::string mInfoType;
    std::string mInfoLocation;
    std::string mInfoSizeText;
    std::string mInfoSizeOnDiskText;
    std::string mInfoContentsText;
    std::string mInfoModifiedText;

    bool mShowAdvancedMenu;
    int  mAdvancedMenuSelection;
    bool mShowHashMenu;
    int  mHashMenuSelection;
    bool mShowHashModal;
    std::string mHashAlgorithm;
    std::string mHashFileName;
    std::string mHashValue;

    bool mSdCardRemoved = false;

    FtpClient   mFtpClient;
    bool        mFtpConnected = false;
    std::string mFtpPath = "/";
    std::vector<FileEntry> mFtpEntries;
    size_t      mFtpSelectedIndex = 0;
    size_t      mFtpScrollOffset = 0;
    std::vector<std::string> mFtpVisitedDirStack;
    bool        mShowFtpMenu = false;
    int         mFtpMenuSelection = 0;
    int         mFtpMenuScroll = 0;
    bool        mShowFtpPaneMenu = false;
    int         mFtpPaneMenuSelection = 0;
    bool        mShowFtpConnectModal = false;
    int         mFtpConnectSelection = 0;
    std::string mFtpName;
    std::string mFtpHost;
    std::string mFtpPort = "21";
    std::string mFtpUsername;
    std::string mFtpPassword;
    std::string mFtpErrorText;
    int         mFtpEditingField = -1;
    int         mPendingFtpFieldSwitch = -1;
    std::string mFtpEditOriginal;
    bool        mFtpConnecting = false;
    bool        mClipboardIsFtp = false;
    bool        mFtpOpenSessionActive = false;
    std::string mFtpOpenRemotePath;
    std::string mFtpOpenTempName;
    uint64_t    mFtpOpenOriginalHash = 0;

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
        std::string author;
        bool isWuhb = false;
        std::vector<uint8_t> iconTga;
        std::string iconPngPath;
        SDL_Texture* iconTexture = nullptr;
        bool iconTried = false;
    };

    struct GameEntry {
        uint64_t titleId = 0;
        uint32_t appType = 0;
        MCPTitleListType titleInfo{};
        std::string name;
        std::string publisher;
        std::string device;
        SDL_Texture* iconTexture = nullptr;
        bool iconTried = false;
        bool metaPending = false;
    };

    bool mHomebrewView = false;
    std::vector<HomebrewEntry> mHomebrewItems;
    size_t mHomebrewSelected = 0;
    int mHomebrewScrollRow = 0;
    enum GameOptionRow { GAME_OPT_FILTER, GAME_OPT_SORT, GAME_OPT_ORDER, GAME_OPT_SEARCH,
                         GAME_OPT_COUNT };
    enum GameFilterType { GAME_FILTER_ALL, GAME_FILTER_WIIU, GAME_FILTER_WII,
                          GAME_FILTER_NAND, GAME_FILTER_USB, GAME_FILTER_MAX };
    enum GameSortType   { GAME_SORT_NAME, GAME_SORT_PUBLISHER, GAME_SORT_DEVICE,
                          GAME_SORT_ID, GAME_SORT_MAX };
    enum GameOrderType  { GAME_ORDER_DESCENDING, GAME_ORDER_ASCENDING, GAME_ORDER_MAX };

    bool mGamesView = false;
    std::vector<GameEntry> mHomebrewGames;
    std::vector<size_t> mGameVisible;
    size_t mGameSelected = 0;
    int mGameScroll = 0;
    bool mGameOptionsOpen = false;
    int mGameOptionRow = GAME_OPT_FILTER;
    int mGameFilter = GAME_FILTER_ALL;
    int mGameSort = GAME_SORT_NAME;
    int mGameOrder = GAME_ORDER_ASCENDING;
    std::string mGameQuery;
    std::vector<size_t> mPendingGameMeta;
    bool mGameAcpOwned = false;
    bool mGameCacheDirty = false;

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
    void OpenGamesView();
    void CloseGamesView();
    void RefreshHomebrewGames();
    void ProcessGameMetadata();
    void RebuildGamesVisible(uint64_t keepTitleId = 0);
    void DrawGamesOptions();
    void OpenGameSearchKeyboard();
    void SaveGameCache();
    void EnsureGameVisible();
    void GameScrollBy(int rows);
    void MoveGameSelection(int dx, int dy);
    void GamesHover(int x, int y);
    void ApplyGamesTouch(Input& input);
    void DrawGamesGrid();
    SDL_Texture* GameIconTexture(GameEntry& entry);
    void LaunchHomebrewGame(const GameEntry& entry);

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

    void OpenViewerForFile(const std::string& displayPath, bool readOnlyText = false);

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
    bool CanCompressSelectedEntry();
    void CompressSelectedEntry(const FileEntry& entry);
    bool CanShowInfoOption();
    int  InfoMenuItemIndex();
    int  AdvancedMenuItemIndex();
    bool CanHashSelectedEntry();
    void ComputeSelectedHash(const FileEntry& entry, int kind);
    void DrawAdvancedMenu();
    void DrawHashMenu();

    void ApplyTouch(Input &input);
    void ApplyListTouch(Input &input);
    void ApplyPointer(Input &input);
    std::string BottomBarLeftHint() const;
    void ScrollListBy(int rows);
    void ScrollFtpListBy(int rows);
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
    void DrawHashModal();
    void ShowFolderInfo(const FileEntry& entry);
    void DrawSdCardModal();
    bool FtpPaneFocused() const;
    void OpenFtpConnectModal();
    bool CanFtpConnect() const;
    void ConnectFtp(bool showModal = true);
    void DisconnectFtp();
    bool LoadFtpDirectory(const std::string& remotePath);
    void RefreshFtpPane();
    void HandleFtpPaneUpdate(Input& input);
    void OpenFtpFile(const FileEntry& entry);
    void FinishFtpFileSession();
    void DrawFtpConnectModal();
    void OpenFtpFieldKeyboard(int field);
    void OnFtpModalKeyboardOutsideTap(int tx, int ty);
    void DrawFtpMenu();
    void DrawFtpPaneMenu();
    void DrawFtpPane(int paneX, int paneWidth, int visibleItems, bool active);
    void DrawEntryList(const std::vector<FileEntry>& entries, size_t& selectedIndex,
                       size_t& scrollOffset, int paneX, int paneWidth, int visibleItems,
                       bool active, bool localPane);
    void StartFtpDownload(const std::string& remotePath, bool isDirectory, bool isMove, uint64_t fileSize);
    void StartFtpUpload(const std::vector<std::string>& paths,
                        const std::vector<bool>& isDirectories, bool isMove);
    void ShowFtpProgress(const std::string& name, uint64_t bytes, uint64_t total);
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
