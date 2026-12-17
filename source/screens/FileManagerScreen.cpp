#include "FileManagerScreen.hpp"
#include "TextEditorScreen.hpp"
#include "ImageViewerScreen.hpp"
#include "GifViewerScreen.hpp"
#include "PdfViewerScreen.hpp"
#include "VideoPlayerScreen.hpp"
#include "AudioPlayerScreen.hpp"
#include "SettingsScreen.hpp"
#include "ArchiveViewerScreen.hpp"
#include "AppStoreScreen.hpp"
#include "../Gfx.hpp"
#include "../utils/ui/Keyboard.hpp"
#include "../utils/config/Settings.hpp"
#include "../utils/config/HomebrewReturn.hpp"
#include "../utils/fs/FilesystemManager.hpp"
#include "../utils/archive/ArchiveExtractor.hpp"
#include "../filemanager/PathConverter.hpp"
#include "../audio/Sfx.hpp"
#include <whb/log.h>
#include <dirent.h>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <fstream>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <sysapp/launch.h>
#include <rpxloader/rpxloader.h>

static bool IsGifFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower.ends_with(".gif");
}

static bool IsPdfFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower.ends_with(".pdf");
}

static bool IsEpubFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    return lower.ends_with(".epub");
}

static std::string BaseName(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    return (lastSlash == std::string::npos) ? path : path.substr(lastSlash + 1);
}

static std::string FormatInfoSize(uint64_t bytes) {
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

static std::string ParentPath(const std::string& path) {
    if (path.size() < 2) {
        return "/";
    }
    std::string trimmed = path;
    if (trimmed.back() == '/') {
        trimmed.pop_back();
    }
    const size_t lastSlash = trimmed.find_last_of('/');
    if (lastSlash == std::string::npos || lastSlash == 0) {
        return "/";
    }
    return trimmed.substr(0, lastSlash);
}

static std::string BrickSensitiveRoot(const std::string& path) {
    return FileManager::BrickSensitiveRoot(path);
}

static bool IsBrickSensitivePath(const std::string& path) {
    return !BrickSensitiveRoot(path).empty();
}

static bool IsCreationRestrictedVolume(const std::string& path) {
    static const char* kRestrictedRoots[] = {
        "slccmpt01", "storage_slc", "storage_mlc",
        "storage_odd_tickets", "storage_odd_updates", "storage_odd_content",
        "storage_odd_content2", "storage_usb"
    };
    if (path.size() < 2 || path[0] != '/') {
        return false;
    }
    size_t nextSlash = path.find('/', 1);
    std::string root = path.substr(1, nextSlash == std::string::npos ? std::string::npos : nextSlash - 1);
    for (const char* restrictedRoot : kRestrictedRoots) {
        if (root == restrictedRoot) {
            return true;
        }
    }
    return false;
}

static bool IsPathOrChild(const std::string& path, const std::string& prefix) {
    if (path == prefix) {
        return true;
    }
    return path.size() > prefix.size() &&
           path.compare(0, prefix.size(), prefix) == 0 &&
           path[prefix.size()] == '/';
}

static bool IsEntryRestrictedPath(const std::string& path) {
    static const char* kExemptPaths[] = {"/fs/vol/external01"};
    static const char* kRestrictedPaths[] = {"/fs"};
    for (const char* exemptPath : kExemptPaths) {
        if (IsPathOrChild(path, exemptPath)) {
            return false;
        }
    }
    for (const char* restrictedPath : kRestrictedPaths) {
        if (IsPathOrChild(path, restrictedPath)) {
            return true;
        }
    }
    return false;
}

static constexpr const char *BOTTOM_BAR_CENTER_HINT = "B: Back";
static constexpr const char *BOTTOM_BAR_RIGHT_HINT  = "HOME: Exit";

static int sStoreHintX = 0;
static int sStoreHintW = 0;
static int sHomebrewHintX = 0;
static int sHomebrewHintW = 0;
static int sFileManagerHintX = 0;
static int sFileManagerHintW = 0;

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Select" || label == "Toggle") return Input::BUTTON_A;
    if (label == "Menu" || label == "Actions")   return Input::BUTTON_X;
    if (label == "Settings")                     return Input::BUTTON_Y;
    if (label == "Back")                         return Input::BUTTON_B;
    if (label == "Open")                         return Input::BUTTON_A;
    if (label == "Forwarder")                    return Input::BUTTON_Y;
    if (label == "File manager")                  return Input::BUTTON_R;
    if (label == "Homebrew")                      return Input::BUTTON_L;
    return 0;
}

static constexpr int DATE_COLUMN_X = 1480;
static constexpr int LIST_ROW_TOP = 75;
static constexpr int LIST_ROW_HEIGHT = 60;
static constexpr int LIST_DRAG_DISTANCE = 20;
// How long touch is held to open the context menu opens.
static constexpr uint32_t LIST_HOLD_MS = 450;
static constexpr int NAME_FONT_SIZE = 28;
static constexpr int DATE_FONT_SIZE = 26;

FileManagerScreen::FileManagerScreen() : mSelectedIndex(0), mScrollOffset(0),
      mSplitSelectedIndex(0), mSplitScrollOffset(0), mSplitActive(false), mSplitPane(0),
      mSplitDividerX(static_cast<int>(Gfx::SCREEN_WIDTH) / 2), mSplitDividerDragging(false),
      mPointerDividerDragging(false), mShowContextMenu(false), mContextMenuSelection(0), mClipboardIsDirectory(false), mClipboardIsMove(false), mShowDeletionModal(false), mShowLoadingModal(false), mLoadingStartTime(0), mShowLaunchConfirmModal(false), mLaunchModalSelection(0), mShowForwarderTargetModal(false), mForwarderTargetSelection(0), mShowForwarderProgressModal(false), mLastUpdateTick(0), mHoldTimer(0.0f), mRepeatAccum(0.0f), mShowCopyProgressModal(false), mCopyProgressBytes(0), mCopyProgressTotal(0), mCopyProgressIsMove(false), mCopyProgressIsExtract(false), mShowDeleteConfirmModal(false), mDeleteConfirmSelection(0), mShowBrickWarningModal(false), mBrickWarningSelection(0), mBrickWarningAction(BrickWarningAction::Delete), mShowOverwriteModal(false), mOverwriteSelection(0), mPendingOverwriteIndex(0), mPendingOverwriteAction(PendingAction::None), mPendingPasteIsMove(false), mSelectionMode(false), mMultiClipboardIsMove(false), mShowMessageModal(false), mShowInfoModal(false), mTouchTracking(false), mTouchScrolling(false),
      mTouchStartY(0), mTouchLastY(0), mTouchAccum(0), mTouchTapIndex(0), mLiveRenameIndex(static_cast<size_t>(-1)), mTouchHoldTick(0), mTouchHoldFired(false), mPointerValid(false), mPointerX(0), mPointerY(0), mPointerHint(-1), mPointerHintButton(0) {
    Settings::Initialize();

    const int savedDividerX = Settings::GetSplitDividerX();
    if (savedDividerX > 0) {
        SetSplitDivider(savedDividerX);
    }

    mFileManager.ScanDirectory("/");

    const std::string resumeFolder = HomebrewReturn::TakeResumeFolder();
    if (!resumeFolder.empty() && !mFileManager.ScanDirectory(resumeFolder)) {
        WHBLogPrintf("[return] cannot open saved folder: %s", resumeFolder.c_str());
        mFileManager.ScanDirectory("/");
    }

    AppStoreScreen::Prefetch();
}

FileManagerScreen::~FileManagerScreen() {
    CloseHomebrewView();
}

void FileManagerScreen::Draw() {
    if (mSettingsScreen) {
        mSettingsScreen->Draw();
        return;
    }
    
    if (mTextEditor) {
        mTextEditor->Draw();
        return;
    }
    
    if (mImageViewer) {
        mImageViewer->Draw();
        return;
    }
    
    if (mGifViewer) {
        mGifViewer->Draw();
        return;
    }
    
    if (mPdfViewer) {
        mPdfViewer->Draw();
        return;
    }
    
    if (mVideoPlayer) {
        mVideoPlayer->Draw();
        return;
    }
    
    if (mAudioPlayer) {
        mAudioPlayer->Draw();
        return;
    }
    
    if (mArchiveViewer) {
        mArchiveViewer->Draw();
        return;
    }

    if (mAppStore) {
        mAppStore->Draw();
        return;
    }
    
    Gfx::Clear(Gfx::COLOR_BACKGROUND);
    
    if (mHomebrewView) {
        std::string info;
        if (!mHomebrewItems.empty()) {
            info = std::to_string(mHomebrewSelected + 1) + " / " +
                   std::to_string(mHomebrewItems.size());
        }
        DrawTopBar("Homebrew", info.c_str());
        {
            static constexpr const char *kFileManagerHintLabel = "File manager";
            static constexpr const char *kFileManagerHintGlyph = "\xee\x80\x85"; // R
            const int fmLabelWidth = Gfx::GetTextWidth(26, kFileManagerHintLabel);
            const int fmGlyphWidth = Gfx::GetIconTextWidth(26, kFileManagerHintGlyph);
            const int fmRightX     = sTopBarClockLeft - 30;
            const int fmGlyphX     = fmRightX - fmLabelWidth - 8 - fmGlyphWidth;
            Gfx::PrintIcon(fmGlyphX, 40, 26, Gfx::COLOR_ALT_TEXT, kFileManagerHintGlyph,
                           Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            Gfx::Print(fmGlyphX + fmGlyphWidth + 8, 40, 26, Gfx::COLOR_TEXT,
                       kFileManagerHintLabel, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            sFileManagerHintX = fmGlyphX - 10;
            sFileManagerHintW = fmGlyphWidth + 8 + fmLabelWidth + 20;
        }
        DrawHomebrewGrid();
        DrawBottomBar(BottomBarLeftHint(), "B: Back", nullptr, mPointerHint);
        sStoreHintW = 0;
        sHomebrewHintW = 0;
    } else {
    const std::string topBarPath = CurrentManager().GetCurrentPath();
    std::string topBarSpace;
    
    if (topBarPath != "/") {
        std::string topBarSpacePath = topBarPath;
        const std::vector<FileEntry>& topBarEntries = CurrentManager().GetEntries();
        const size_t topBarSelection = CurrentSelection();
        if (topBarSelection < topBarEntries.size()) {
            topBarSpacePath = topBarEntries[topBarSelection].path;
        }
        topBarSpace = FileManager::VolumeSpaceText(topBarSpacePath);
    }

    DrawTopBar(topBarPath.c_str(), topBarSpace.c_str());

    if (mSelectionMode) {
        std::ostringstream sel;
        sel << "Selected: " << mSelectedIndices.size() << " / " << CurrentManager().GetEntries().size();
        Gfx::Print(sTopBarClockLeft - 30, 40, 26,
                   Gfx::COLOR_TEXT, sel.str(), Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        sStoreHintW = 0;
        sHomebrewHintW = 0;
        sFileManagerHintW = 0;
    } else {

        static constexpr const char *kStoreHintLabel = "App Store";
        static constexpr const char *kStoreHintGlyph = "\xee\x80\x85";
        const int labelWidth = Gfx::GetTextWidth(26, kStoreHintLabel);
        const int glyphWidth = Gfx::GetIconTextWidth(26, kStoreHintGlyph);
        const int rightX     = sTopBarClockLeft - 30;
        const int glyphX     = rightX - labelWidth - 8 - glyphWidth;
        Gfx::PrintIcon(glyphX, 40, 26, Gfx::COLOR_ALT_TEXT, kStoreHintGlyph,
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(glyphX + glyphWidth + 8, 40, 26, Gfx::COLOR_TEXT, kStoreHintLabel,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        sStoreHintX = glyphX - 10;
        sStoreHintW = glyphWidth + 8 + labelWidth + 20;

        static constexpr const char *kHomebrewHintLabel = "Homebrew";
        static constexpr const char *kHomebrewHintGlyph = "\xee\x80\x84"; // L
        const int homeLabelWidth = Gfx::GetTextWidth(26, kHomebrewHintLabel);
        const int homeGlyphWidth = Gfx::GetIconTextWidth(26, kHomebrewHintGlyph);
        const int homeRightX     = glyphX - 28;
        const int homeGlyphX     = homeRightX - homeLabelWidth - 8 - homeGlyphWidth;
        Gfx::PrintIcon(homeGlyphX, 40, 26, Gfx::COLOR_ALT_TEXT, kHomebrewHintGlyph,
                       Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(homeGlyphX + homeGlyphWidth + 8, 40, 26, Gfx::COLOR_TEXT,
                   kHomebrewHintLabel, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        sHomebrewHintX = homeGlyphX - 10;
        sHomebrewHintW = homeGlyphWidth + 8 + homeLabelWidth + 20;
    }
    
    DrawBottomBar(BottomBarLeftHint(), BOTTOM_BAR_CENTER_HINT, BOTTOM_BAR_RIGHT_HINT, mPointerHint);
    
    int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / LIST_ROW_HEIGHT;
    if (Keyboard::IsActive()) {
        // Keep the list clear of the keyboard sheet.
        const int listBottom = Keyboard::PanelTop() - 60;
        if (listBottom > 160) {
            visibleItems = (listBottom - 80) / LIST_ROW_HEIGHT;
        }
    }
    if (visibleItems < 1) {
        visibleItems = 1;
    }

    if (mSplitActive) {
        const int divider = ClampedSplitDividerX();
        DrawPane(mFileManager, mSelectedIndex, mScrollOffset, 0, divider - 2,
                 visibleItems, mSplitPane == 0);
        DrawPane(mSplitManager, mSplitSelectedIndex, mSplitScrollOffset, divider + 2,
                 static_cast<int>(Gfx::SCREEN_WIDTH) - divider - 2, visibleItems,
                 mSplitPane == 1);
        DrawActivePaneBorder();
        DrawSplitDivider();
    } else {
        DrawPane(mFileManager, mSelectedIndex, mScrollOffset, 0,
                 static_cast<int>(Gfx::SCREEN_WIDTH), visibleItems, true);
    }
    }

    if (mShowDeleteConfirmModal) {
        DrawDeleteConfirmModal();
    }
    
    if (mShowBrickWarningModal) {
        DrawBrickWarningModal();
    }
    
    if (mShowOverwriteModal) {
        DrawOverwriteModal();
    }
    
    if (mShowContextMenu) {
        DrawContextMenu();
    }
    
    if (mShowDeletionModal) {
        DrawDeletionModal();
    }
    
    if (mShowLoadingModal) {
        DrawLoadingModal();
    }
    
    if (mShowLaunchConfirmModal) {
        DrawLaunchConfirmModal();
    }
    
    if (mShowForwarderTargetModal) {
        DrawForwarderTargetModal();
    }
    
    if (mShowForwarderProgressModal) {
        DrawForwarderProgressModal();
    }
    
    if (mShowCopyProgressModal) {
        DrawCopyProgressModal();
    }
    
    if (mShowMessageModal) {
        DrawMessageModal();
    }

    if (mShowInfoModal) {
        DrawInfoModal();
    }

    if (mSdCardRemoved) {
        DrawSdCardModal();
    }

    if (mPointerValid && !Keyboard::IsActive()) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

void FileManagerScreen::ApplyTouch(Input &input) {
    const int tx = input.data.touchX;
    const int ty = input.data.touchY;
    auto inside = [tx, ty](const ButtonRect& r) { return r.Contains(tx, ty); };

    // The screens run their own touch handling.
    if (mSettingsScreen || mTextEditor || mImageViewer || mGifViewer ||
        mPdfViewer || mVideoPlayer || mAudioPlayer || mArchiveViewer || mAppStore) {
        mTouchTracking = false;
        return;
    }

    if (mShowInfoModal) {
        mTouchTracking = false;
        input.data.buttons_d |= Input::BUTTON_A;
        return;
    }

    if (mShowMessageModal) {
        mTouchTracking = false;
        input.data.buttons_d |= Input::BUTTON_A;
        return;
    }

    if (mShowLoadingModal || mShowCopyProgressModal || mShowDeletionModal) {
        mTouchTracking = false;
        return;
    }

    if (!(mShowLaunchConfirmModal || mShowBrickWarningModal || mShowDeleteConfirmModal ||
          mShowOverwriteModal || mShowContextMenu || mShowForwarderTargetModal ||
          mShowForwarderProgressModal)) {
        if (mHomebrewView) {
            if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(),
                             "B: Back", "",
                             mPointerHint, mPointerHintButton)) {
                mTouchTracking = false;
                return;
            }
            const bool fmHintTap = input.data.touchPressed
                                || (input.data.touched && !mTouchTracking);
            if (sFileManagerHintW > 0 && fmHintTap && !Keyboard::IsActive()
                && input.data.touchY < TOP_BAR_HEIGHT
                && input.data.touchX >= sFileManagerHintX
                && input.data.touchX < sFileManagerHintX + sFileManagerHintW) {
                mTouchTracking = false;
                sfx::play(sfx::Id::Back);
                CloseHomebrewView();
                return;
            }
            ApplyHomebrewTouch(input);
            return;
        }

        const bool hintTap = input.data.touchPressed
                          || (input.data.touched && !mTouchTracking);
        if (sHomebrewHintW > 0 && hintTap && !Keyboard::IsActive()
            && input.data.touchY < TOP_BAR_HEIGHT
            && input.data.touchX >= sHomebrewHintX
            && input.data.touchX < sHomebrewHintX + sHomebrewHintW) {
            mTouchTracking = false;
            sfx::play(sfx::Id::Select);
            OpenHomebrewView();
            return;
        }
        if (sStoreHintW > 0 && hintTap && !Keyboard::IsActive()
            && input.data.touchY < TOP_BAR_HEIGHT
            && input.data.touchX >= sStoreHintX
            && input.data.touchX < sStoreHintX + sStoreHintW) {
            mTouchTracking = false;
            sfx::play(sfx::Id::Select);
            HomebrewReturn::SetCurrentFolder(CurrentManager().GetCurrentPath());
            mAppStore = std::make_unique<AppStoreScreen>();
            return;
        }
        if (ApplySplitDividerTouch(input)) {
            mTouchTracking = false;
            return;
        }
        if (ApplyHintTap(input, HintButtonForLabel, BottomBarLeftHint(),
                         BOTTOM_BAR_CENTER_HINT, BOTTOM_BAR_RIGHT_HINT,
                         mPointerHint, mPointerHintButton)) {
            mTouchTracking = false;
            return;
        }
        ApplyListTouch(input);
        return;
    }

    mTouchTracking = false;
    if (!input.data.touchPressed) return;

    if (mShowForwarderProgressModal) {
        const ButtonRect panel = ModalPanelRect(900, 360);
        const ButtonRect cancel = OverwriteButtonRect(panel.x, panel.w, 1, 0, panel.y + 250);
        if (inside(cancel)) {
            if (mForwarderJob) {
                mForwarderJob->cancel.store(true);
            }
        }
        return;
    }

    if (mShowForwarderTargetModal) {
        const ButtonRect panel = ModalPanelRect(1000, 340);
        for (int i = 0; i < 3; i++) {
            if (inside(OverwriteButtonRect(panel.x, panel.w, 3, i, panel.y + 215))) {
                mForwarderTargetSelection = i;
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
        }
        input.data.buttons_d |= Input::BUTTON_B;
        return;
    }

    if (mShowLaunchConfirmModal) {
        const ButtonRect panel = ModalPanelRect(900, 300);
        const ButtonRect yes   = ModalButtonRect(panel.x, panel.w, panel.y + 190, 200, 50, 0);
        const ButtonRect no    = ModalButtonRect(panel.x, panel.w, panel.y + 190, 200, 50, 1);
        if (inside(yes)) {
            mLaunchModalSelection = 0;
            input.data.buttons_d |= Input::BUTTON_A;
        } else if (inside(no)) {
            mLaunchModalSelection = 1;
            input.data.buttons_d |= Input::BUTTON_A;
        } else {
            input.data.buttons_d |= Input::BUTTON_B;
        }
        return;
    }

    if (mShowBrickWarningModal) {
        const ButtonRect panel   = ModalPanelRect(1000, 360);
        const ButtonRect cancel  = ModalButtonRect(panel.x, panel.w, panel.y + 265, 260, 50, 0);
        const ButtonRect confirm = ModalButtonRect(panel.x, panel.w, panel.y + 265, 260, 50, 1);
        if (inside(cancel)) {
            mBrickWarningSelection = 0;
            input.data.buttons_d |= Input::BUTTON_A;
        } else if (inside(confirm)) {
            mBrickWarningSelection = 1;
            input.data.buttons_d |= Input::BUTTON_A;
        } else {
            input.data.buttons_d |= Input::BUTTON_B;
        }
        return;
    }

    if (mShowDeleteConfirmModal) {
        const ButtonRect panel  = ModalPanelRect(900, 280);
        const ButtonRect cancel = ModalButtonRect(panel.x, panel.w, panel.y + 190, 200, 50, 0);
        const ButtonRect remove = ModalButtonRect(panel.x, panel.w, panel.y + 190, 200, 50, 1);
        if (inside(cancel)) {
            mDeleteConfirmSelection = 0;
            input.data.buttons_d |= Input::BUTTON_A;
        } else if (inside(remove)) {
            mDeleteConfirmSelection = 1;
            input.data.buttons_d |= Input::BUTTON_A;
        } else {
            input.data.buttons_d |= Input::BUTTON_B;
        }
        return;
    }

    if (mShowOverwriteModal) {
        const int optionCount  = OverwriteOptionCount();
        const ButtonRect panel = ModalPanelRect(1000, 340);
        for (int i = 0; i < optionCount; i++) {
            if (inside(OverwriteButtonRect(panel.x, panel.w, optionCount, i, panel.y + 215))) {
                mOverwriteSelection = i;
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
        }
        input.data.buttons_d |= Input::BUTTON_B;
        return;
    }

    if (mShowContextMenu) {
        const int optionCount  = ContextMenuOptionCount();
        const ButtonRect menu  = ContextMenuPanelRect(optionCount);
        for (int i = 0; i < optionCount; i++) {
            if (inside(ContextMenuItemRect(menu, i))) {
                mContextMenuSelection = i;
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
        }
        input.data.buttons_d |= Input::BUTTON_B;
        return;
    }
}

void FileManagerScreen::ScrollListBy(int rows) {
    const auto& entries = CurrentManager().GetEntries();
    if (entries.empty() || rows == 0) {
        return;
    }

    const int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / LIST_ROW_HEIGHT;
    const int maxOffset = (static_cast<int>(entries.size()) > visibleItems)
                        ? static_cast<int>(entries.size()) - visibleItems : 0;
    int offset = static_cast<int>(CurrentScroll()) + rows;
    if (offset < 0) offset = 0;
    if (offset > maxOffset) offset = maxOffset;
    CurrentScroll() = static_cast<size_t>(offset);

    if (CurrentSelection() < CurrentScroll()) {
        CurrentSelection() = CurrentScroll();
    } else if (CurrentSelection() >= CurrentScroll() + static_cast<size_t>(visibleItems)) {
        CurrentSelection() = CurrentScroll() + static_cast<size_t>(visibleItems) - 1;
    }
    if (CurrentSelection() >= entries.size()) {
        CurrentSelection() = entries.size() - 1;
    }
}

void FileManagerScreen::ApplyListTouch(Input &input) {
    if (mSplitActive) {
        const bool overRightPane = input.data.touchX >= ClampedSplitDividerX();
        // A selection SHOULD only be on currently active pane, ignores touches on other ones.
        if (mSelectionMode && overRightPane != (mSplitPane == 1)) {
            mTouchTracking = false;
            return;
        }
        if (input.data.touchPressed && !mSelectionMode && !Keyboard::IsActive()) {
            mSplitPane = overRightPane ? 1 : 0;
        }
    }

    const auto& entries = CurrentManager().GetEntries();

    if (input.data.touchPressed) {
        const int ty = input.data.touchY;
        mTouchTracking  = ty >= LIST_ROW_TOP;
        mTouchScrolling = false;
        mTouchStartY    = ty;
        mTouchLastY     = ty;
        mTouchAccum     = 0;
        mTouchTapIndex  = entries.size();
        mTouchHoldTick  = SDL_GetTicks();
        mTouchHoldFired = false;

        if (mTouchTracking) {
            const int row = (ty - LIST_ROW_TOP) / LIST_ROW_HEIGHT;
            const int touchVisibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / LIST_ROW_HEIGHT;
            const size_t index = CurrentScroll() + static_cast<size_t>(row);
            if (row < touchVisibleItems && index < entries.size()) {
                mTouchTapIndex = index;
            }
        }
        return;
    }

    if (!mTouchTracking) {
        return;
    }

    if (!input.data.touched) {
        if (!mTouchScrolling && !mTouchHoldFired && mTouchTapIndex < entries.size()) {
            CurrentSelection() = mTouchTapIndex;
            input.data.buttons_d |= Input::BUTTON_A;
        }
        mTouchTracking  = false;
        mTouchScrolling = false;
        mTouchHoldFired = false;
        mTouchTapIndex  = 0;
        return;
    }

    const int ty = input.data.touchY;

    if (!mTouchScrolling) {
        const int travel = ty - mTouchStartY;
        if (travel > -LIST_DRAG_DISTANCE && travel < LIST_DRAG_DISTANCE) {

            if (!mTouchHoldFired && mTouchTapIndex < entries.size() &&
                SDL_GetTicks() - mTouchHoldTick >= LIST_HOLD_MS) {
                mTouchHoldFired       = true;
                CurrentSelection()    = mTouchTapIndex;
                mShowContextMenu      = true;
                mContextMenuSelection = 0;
                mHoldTimer            = 0.0f;
                mRepeatAccum          = 0.0f;
                sfx::play(sfx::Id::Select);
            }
            return;
        }
        mTouchScrolling = true;
        mTouchLastY     = mTouchStartY;
        mTouchAccum     = 0;
    }

    // The list follows the finger, one row per row-height of travel.
    mTouchAccum += ty - mTouchLastY;
    mTouchLastY = ty;
    while (mTouchAccum <= -LIST_ROW_HEIGHT) {
        mTouchAccum += LIST_ROW_HEIGHT;
        ScrollListBy(1);
    }
    while (mTouchAccum >= LIST_ROW_HEIGHT) {
        mTouchAccum -= LIST_ROW_HEIGHT;
        ScrollListBy(-1);
    }
}

const char *FileManagerScreen::BottomBarLeftHint() const {
    if (mHomebrewView) {
        return "A: Open  Y: Forwarder";
    }
    if (mSelectionMode) {
        return "A: Toggle  X: Actions";
    }
    if (mSplitActive) {
        return "A: Select  X: Menu  Y: Settings";
    }
    return "A: Select  X: Menu  Y: Settings";
}

void FileManagerScreen::ApplyPointer(Input &input) {
    const int previousX = mPointerX;
    const int previousY = mPointerY;

    mPointerValid      = input.data.pointerValid;
    mPointerX          = input.data.pointerX;
    mPointerY          = input.data.pointerY;
    // Touch resting on a hint keeps it lit until the touch ends.
    if (!input.data.touched) {
        mPointerHint       = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid) {
        if (mPointerDividerDragging) {
            mPointerDividerDragging = false;
            PersistSplitDivider();
        }
        return;
    }

    if (input.data.touched || input.data.touchPressed) {
        return;
    }
    if (mSettingsScreen || mTextEditor || mImageViewer || mGifViewer || mPdfViewer ||
        mVideoPlayer || mAudioPlayer || mArchiveViewer || mAppStore ||
        mShowInfoModal || mShowMessageModal || mShowLaunchConfirmModal || mShowBrickWarningModal ||
        mShowDeleteConfirmModal || mShowOverwriteModal || mShowContextMenu ||
        mShowDeletionModal || mShowLoadingModal || mShowCopyProgressModal ||
        mShowForwarderTargetModal || mShowForwarderProgressModal) {
        return;
    }

    if (mSplitActive) {
        const bool confirmHeld = (input.data.buttons_h & Input::BUTTON_A) != 0;
        if (mPointerDividerDragging) {
            if (confirmHeld) {
                SetSplitDivider(mPointerX);
                return;
            }
            mPointerDividerDragging = false;
            PersistSplitDivider();
        }
        if (confirmHeld && mPointerY >= LIST_ROW_TOP &&
            mPointerY < static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT &&
            std::abs(mPointerX - ClampedSplitDividerX()) <= 26) {
            mPointerDividerDragging = true;
            mPointerHint            = -1;
            mPointerHintButton      = 0;
            SetSplitDivider(mPointerX);
            return;
        }
    }

    const char *centerHint = mHomebrewView ? "B: Back" : BOTTOM_BAR_CENTER_HINT;
    const char *rightHint  = mHomebrewView ? "" : BOTTOM_BAR_RIGHT_HINT;
    const std::vector<Screen::HintBox> hints =
        BottomBarHints(BottomBarLeftHint(), centerHint, rightHint);
    for (size_t i = 0; i < hints.size(); i++) {
        if (!hints[i].Contains(mPointerX, mPointerY)) {
            continue;
        }
        const uint32_t button = HintButtonForLabel(hints[i].label);
        if (button != 0) {
            mPointerHint       = static_cast<int>(i);
            mPointerHintButton = button;
        }
        break;
    }

    const int dx = mPointerX - previousX;
    const int dy = mPointerY - previousY;
    if (dx > -2 && dx < 2 && dy > -2 && dy < 2) {
        return;
    }

    if (mPointerHint >= 0) {
        return;
    }

    if (mHomebrewView) {
        HomebrewHover(mPointerX, mPointerY);
        return;
    }

    if (mSplitActive) {
        const int divider = ClampedSplitDividerX();
        if (std::abs(mPointerX - divider) <= 26) {
            return;
        }
        const int hoveredPane = (mPointerX >= divider) ? 1 : 0;
        if (hoveredPane != mSplitPane) {
            return;
        }
    }

    const auto& entries = CurrentManager().GetEntries();
    const int visibleItems = (static_cast<int>(Gfx::SCREEN_HEIGHT) - 160) / LIST_ROW_HEIGHT;
    if (mPointerY < LIST_ROW_TOP) {
        return;
    }
    const int row = (mPointerY - LIST_ROW_TOP) / LIST_ROW_HEIGHT;
    if (row >= visibleItems) {
        return;
    }
    const size_t index = CurrentScroll() + static_cast<size_t>(row);
    if (index < entries.size()) {
        CurrentSelection() = index;
    }
}

FileManagerScreen::ButtonRect FileManagerScreen::ModalPanelRect(int width, int height) {
    return ButtonRect{static_cast<int>(Gfx::SCREEN_WIDTH - width) / 2,
                      static_cast<int>(Gfx::SCREEN_HEIGHT - height) / 2,
                      width, height};
}

FileManagerScreen::ButtonRect FileManagerScreen::ModalButtonRect(int modalX, int modalWidth, int y,
                                                                 int buttonWidth, int spacing,
                                                                 int index) {
    const int leftX = modalX + (modalWidth / 2) - buttonWidth - (spacing / 2);
    const int x = (index == 0) ? leftX : leftX + buttonWidth + spacing;
    return ButtonRect{x, y, buttonWidth, 60};
}

FileManagerScreen::ButtonRect FileManagerScreen::OverwriteButtonRect(int modalX, int modalWidth,
                                                                    int optionCount, int index,
                                                                    int y) {
    constexpr int buttonWidth = 220;
    constexpr int buttonSpacing = 40;
    const int totalWidth = optionCount * buttonWidth + (optionCount - 1) * buttonSpacing;
    const int firstX = modalX + (modalWidth - totalWidth) / 2;
    return ButtonRect{firstX + index * (buttonWidth + buttonSpacing), y, buttonWidth, 60};
}

FileManagerScreen::ButtonRect FileManagerScreen::ContextMenuPanelRect(int optionCount) {
    constexpr int menuWidth = 400;
    const int menuHeight = 80 + optionCount * 60;
    int menuY = (Gfx::SCREEN_HEIGHT - menuHeight) / 2;
    if (menuY < TOP_BAR_HEIGHT) {
        menuY = TOP_BAR_HEIGHT;
    }
    return ButtonRect{static_cast<int>(Gfx::SCREEN_WIDTH - menuWidth - 50),
                      menuY, menuWidth, menuHeight};
}

FileManagerScreen::ButtonRect FileManagerScreen::ContextMenuItemRect(const ButtonRect& panel,
                                                                    int index) {
    return ButtonRect{panel.x + 10, panel.y + 50 + index * 60 - 5, panel.w - 20, 50};
}

bool FileManagerScreen::Update(Input &input) {
    ApplyPointer(input);

    AppStoreScreen::Prefetch();
    AppStoreScreen::PollPrefetch();
    AppStoreScreen::ScanInstalled();

    if (mPointerDividerDragging) {
        input.data.buttons_d &= ~static_cast<uint32_t>(Input::BUTTON_A);
    }

    const bool subScreenOpen = mSettingsScreen || mTextEditor || mImageViewer ||
                               mGifViewer || mPdfViewer || mVideoPlayer ||
                               mAudioPlayer || mArchiveViewer || mAppStore;
    if (!subScreenOpen) {
        const uint32_t spaceVersion = FileManager::VolumeSpaceVersion();
        if (spaceVersion != mVolumeSpaceVersion) {
            mVolumeSpaceVersion = spaceVersion;
            RefreshPanes();
        }

        const FilesystemManager::SdCardEvent sdEvent = FilesystemManager::PollSdCard();
        if (sdEvent == FilesystemManager::SdCardEvent::Removed) {
            mSdCardRemoved = true;
        }
        if (mSdCardRemoved) {
            if (sdEvent == FilesystemManager::SdCardEvent::Inserted) {
                mSdCardRemoved = false;
                RefreshPanes();
                mSelectedIndex = 0;
                mScrollOffset = 0;
                if (mSplitActive) {
                    mSplitSelectedIndex = 0;
                    mSplitScrollOffset = 0;
                }
            } else {
                return true;
            }
        }
    }

    ApplyTouch(input);

    if ((input.data.buttons_d & Input::BUTTON_A) != 0 && mPointerHintButton != 0) {
        input.data.buttons_d = (input.data.buttons_d & ~static_cast<uint32_t>(Input::BUTTON_A)) |
                               mPointerHintButton;
    }

    if (mShowForwarderProgressModal) {
        PollForwarderJob();
        if (mShowForwarderProgressModal) {
            if (input.data.buttons_d & Input::BUTTON_B) {
                if (mForwarderJob) {
                    mForwarderJob->cancel.store(true);
                }
            }
        }
        return true;
    }

    if (mShowForwarderTargetModal) {
        if (input.data.buttons_d & Input::BUTTON_LEFT) {
            mForwarderTargetSelection = (mForwarderTargetSelection + 2) % 3;
        }
        if (input.data.buttons_d & Input::BUTTON_RIGHT) {
            mForwarderTargetSelection = (mForwarderTargetSelection + 1) % 3;
        }
        if (input.data.buttons_d & Input::BUTTON_A) {
            const int selection = mForwarderTargetSelection;
            mShowForwarderTargetModal = false;
            mForwarderTargetSelection = 0;
            if (selection == 0) {
                StartForwarderInstall(false);
            } else if (selection == 1) {
                StartForwarderInstall(true);
            }
        }
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowForwarderTargetModal = false;
            mForwarderTargetSelection = 0;
        }
        return true;
    }

    if (mShowInfoModal) {
        if (input.data.buttons_d & (Input::BUTTON_A | Input::BUTTON_B)) {
            mShowInfoModal = false;
            sfx::play(sfx::Id::Back);
        }
        return true;
    }

    if (mShowMessageModal) {
        if (input.data.buttons_d & (Input::BUTTON_A | Input::BUTTON_B)) {
            mShowMessageModal = false;
        }
        return true;
    }
    
    if (mShowLaunchConfirmModal) {
        if (input.data.buttons_d & Input::BUTTON_LEFT || input.data.buttons_d & Input::BUTTON_RIGHT) {
            mLaunchModalSelection = 1 - mLaunchModalSelection;
        }
        
        if (input.data.buttons_d & Input::BUTTON_A) {
            if (mLaunchModalSelection == 0) {
                LaunchHomebrew(mLaunchFilePath);
            }
            mShowLaunchConfirmModal = false;
            mLaunchModalSelection = 0;
        }
        
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowLaunchConfirmModal = false;
            mLaunchModalSelection = 0;
        }
        
        return true;
    }
    
    if (mShowBrickWarningModal) {
        if (input.data.buttons_d & Input::BUTTON_LEFT || input.data.buttons_d & Input::BUTTON_RIGHT) {
            mBrickWarningSelection = 1 - mBrickWarningSelection;
        }
        if (input.data.buttons_d & Input::BUTTON_A) {
            mShowBrickWarningModal = false;
            if (mBrickWarningSelection == 1) {
                if (mBrickWarningAction == BrickWarningAction::Rename) {
                    PerformRename(mPendingRenamePath, mPendingRenameName);
                } else {
                    PerformPendingDelete();
                }
            } else {
                CancelPendingBrickAction();
            }
            mBrickWarningSelection = 0;
        }
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowBrickWarningModal = false;
            mBrickWarningSelection = 0;
            CancelPendingBrickAction();
        }
        return true;
    }
    
    if (mShowDeleteConfirmModal) {
        if (input.data.buttons_d & Input::BUTTON_LEFT || input.data.buttons_d & Input::BUTTON_RIGHT) {
            mDeleteConfirmSelection = 1 - mDeleteConfirmSelection;
        }
        if (input.data.buttons_d & Input::BUTTON_A) {
            mShowDeleteConfirmModal = false;
            if (mDeleteConfirmSelection == 1) {
                if (Settings::GetBrickWarningEnabled() && PendingDeleteTargetsCriticalStorage()) {
                    mBrickWarningAction = BrickWarningAction::Delete;
                    mShowBrickWarningModal = true;
                    mBrickWarningSelection = 0;
                    return true;
                }
                PerformPendingDelete();
            } else {
                ClearPendingDelete();
            }
        }
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowDeleteConfirmModal = false;
            ClearPendingDelete();
        }
        return true;
    }
    
    if (mShowOverwriteModal) {
        int optionCount = OverwriteOptionCount();
        if (input.data.buttons_d & Input::BUTTON_LEFT) {
            mOverwriteSelection = (mOverwriteSelection - 1 + optionCount) % optionCount;
        }
        if (input.data.buttons_d & Input::BUTTON_RIGHT) {
            mOverwriteSelection = (mOverwriteSelection + 1) % optionCount;
        }
        
        bool confirmed = (input.data.buttons_d & Input::BUTTON_A) != 0;
        bool declined  = (input.data.buttons_d & Input::BUTTON_B) != 0;
        bool hasDuplicateOption = optionCount == 3;
        bool choosingDuplicate = confirmed && hasDuplicateOption && mOverwriteSelection == 1;
        bool choosingReplace = confirmed && mOverwriteSelection == (hasDuplicateOption ? 2 : 1);
        
        if (choosingDuplicate) {
            PendingAction action = mPendingOverwriteAction;
            std::string duplicatePath = mPendingDuplicatePath;
            ClearPendingOverwrite();
            mShowOverwriteModal = false;
            mOverwriteSelection = 0;
            RunPendingAction(action, duplicatePath, std::string());
        } else if (choosingReplace) {
            CurrentManager().ApproveOverwrite(mPendingOverwritePaths[mPendingOverwriteIndex]);
            mPendingOverwriteIndex++;
            
            if (mPendingOverwriteIndex < mPendingOverwritePaths.size()) {
                mOverwriteSelection = 0;
                return true;
            }
            
            PendingAction action = mPendingOverwriteAction;
            std::string targetPath = mPendingTargetPath;
            std::string targetName = mPendingTargetName;
            ClearPendingOverwrite();
            mShowOverwriteModal = false;
            RunPendingAction(action, targetPath, targetName);
        } else if (confirmed || declined) {
            CurrentManager().ClearApprovedOverwrites();
            ClearPendingPaste();
            ClearPendingOverwrite();
            mShowOverwriteModal = false;
            mOverwriteSelection = 0;
            CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
        }
        
        return true;
    }
    
    if (mHomebrewView) {
        if (input.data.buttons_d & (Input::BUTTON_B | Input::BUTTON_R)) {
            sfx::play(sfx::Id::Back);
            CloseHomebrewView();
            return true;
        }
        if (input.data.buttons_d & Input::BUTTON_LEFT) {
            MoveHomebrewSelection(-1, 0);
        }
        if (input.data.buttons_d & Input::BUTTON_RIGHT) {
            MoveHomebrewSelection(1, 0);
        }
        if (input.data.buttons_d & Input::BUTTON_UP) {
            MoveHomebrewSelection(0, -1);
        }
        if (input.data.buttons_d & Input::BUTTON_DOWN) {
            MoveHomebrewSelection(0, 1);
        }
        if (input.data.buttons_d & Input::BUTTON_A) {
            if (mHomebrewSelected < mHomebrewItems.size()) {
                sfx::play(sfx::Id::Select);
                LaunchHomebrew(mHomebrewItems[mHomebrewSelected].displayPath);
            }
            return true;
        }
        if (input.data.buttons_d & Input::BUTTON_Y) {
            if (mHomebrewSelected < mHomebrewItems.size()) {
                sfx::play(sfx::Id::Select);
                const HomebrewEntry& item = mHomebrewItems[mHomebrewSelected];
                mForwarderSourcePath = item.displayPath;
                mForwarderSourceName = item.name;
                mForwarderTargetSelection = 0;
                mShowForwarderTargetModal = true;
            }
            return true;
        }
        return true;
    }

    if (mSettingsScreen) {
        if (!mSettingsScreen->Update(input) || mSettingsScreen->ShouldClose()) {
            if (mSettingsScreen->SettingsChanged()) {
                CloseSplit();
                PathConverter::ClearRootDirectory();
                PathConverter::AddRootDirectory("fs");
                
                if (Settings::GetFullFilesystemAccess()) {
                    WHBLogPrintf("Mounting filesystems after settings change");
                    FilesystemManager::MountAllFilesystems();
                    CurrentManager().ScanDirectory("/");
                } else {
                    WHBLogPrintf("Switching to SD-only mode");
                    DIR* testSd = opendir("storage_sd:/");
                    if (testSd) {
                        closedir(testSd);
                        PathConverter::AddRootDirectory("storage_sd");
                    }
                    if (FilesystemManager::IsFatUsbMounted()) {
                        PathConverter::AddRootDirectory("fat_usb");
                    } else if (FilesystemManager::IsNtfsUsbMounted()) {
                        PathConverter::AddRootDirectory("ntfs_usb");
                    } else {
                        FilesystemManager::MountFatUsb();
                    }
                    CurrentManager().ScanDirectory("/");
                }
                CurrentVisitedStack().clear();
                CurrentSelection() = 0;
                CurrentScroll() = 0;
            }
            mSettingsScreen.reset();
        }
        return true;
    }
    
    if (mTextEditor) {
        if (!mTextEditor->Update(input) || mTextEditor->ShouldClose()) {
            mTextEditor.reset();
            CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
        }
        return true;
    }
    
    if (mImageViewer) {
        if (!mImageViewer->Update(input) || mImageViewer->ShouldClose()) {
            const bool savedCopy = mImageViewer->SavedCopy();
            mImageViewer.reset();
            if (savedCopy) {
                CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
            }
        }
        return true;
    }
    
    if (mGifViewer) {
        if (!mGifViewer->Update(input) || mGifViewer->ShouldClose()) {
            mGifViewer.reset();
        }
        return true;
    }
    
    if (mPdfViewer) {
        if (!mPdfViewer->Update(input) || mPdfViewer->ShouldClose()) {
            const bool savedCopy = mPdfViewer->SavedCopy();
            mPdfViewer.reset();
            if (savedCopy) {
                CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
            }
        }
        return true;
    }
    
    if (mVideoPlayer) {
        if (!mVideoPlayer->Update(input) || mVideoPlayer->ShouldClose()) {
            mVideoPlayer.reset();
        }
        return true;
    }
    
    if (mAudioPlayer) {
        if (!mAudioPlayer->Update(input) || mAudioPlayer->ShouldClose()) {
            mAudioPlayer.reset();
        }
        return true;
    }
    
    if (mArchiveViewer) {
        if (!mArchiveViewer->Update(input) || mArchiveViewer->ShouldClose()) {
            mArchiveViewer.reset();
            CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
            const auto& entries = CurrentManager().GetEntries();
            if (CurrentSelection() >= entries.size()) {
                CurrentSelection() = entries.empty() ? 0 : entries.size() - 1;
            }
        }
        return true;
    }

    if (mAppStore) {
        if (!mAppStore->Update(input) || mAppStore->ShouldClose()) {
            const bool installed = mAppStore->InstalledSomething();
            mAppStore.reset();
            if (installed) {
                CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
            }
        }
        return true;
    }
    
    if (mSplitActive && !Keyboard::IsActive() && !mTouchTracking &&
        (input.data.buttons_d & (Input::BUTTON_LEFT | Input::BUTTON_RIGHT))) {
        const int targetPane = (input.data.buttons_d & Input::BUTTON_RIGHT) ? 1 : 0;
        if (targetPane != mSplitPane) {
            mSplitPane = targetPane;
            if (mSelectionMode) {
                mSelectionMode = false;
                mSelectedIndices.clear();
            }
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
            sfx::play(sfx::Id::Move);
        }
        return true;
    }

    if ((input.data.buttons_d & Input::BUTTON_L) && !Keyboard::IsActive() &&
        !mSelectionMode) {
        sfx::play(sfx::Id::Select);
        OpenHomebrewView();
        return true;
    }

    if ((input.data.buttons_d & Input::BUTTON_R) && !Keyboard::IsActive()) {
        sfx::play(sfx::Id::Select);
        HomebrewReturn::SetCurrentFolder(CurrentManager().GetCurrentPath());
        mAppStore = std::make_unique<AppStoreScreen>();
        return true;
    }

    if (input.data.buttons_d & (Input::BUTTON_Y | Input::BUTTON_MINUS)) {
        sfx::play(sfx::Id::Select);
        const uint64_t openStart = OSTicksToMilliseconds(OSGetSystemTime());
        mSettingsScreen = std::make_unique<SettingsScreen>();
        WHBLogPrintf("[settings] open took %llu ms",
                     static_cast<unsigned long long>(
                         OSTicksToMilliseconds(OSGetSystemTime()) - openStart));
        return true;
    }
    
    if (input.data.buttons_d & (Input::BUTTON_X | Input::BUTTON_PLUS)) {
        mShowContextMenu = !mShowContextMenu;
        mContextMenuSelection = 0;
        mHoldTimer = 0.0f;
        mRepeatAccum = 0.0f;
        sfx::play(mShowContextMenu ? sfx::Id::Select : sfx::Id::Back);
        return true;
    }
    
    int contextMenuOptionCount = ContextMenuOptionCount();
    
    if (mShowContextMenu) {
        uint32_t now = SDL_GetTicks();
        float dt = (mLastUpdateTick > 0) ? (now - mLastUpdateTick) / 1000.0f : 0.016f;
        mLastUpdateTick = now;
        if (dt <= 0.0f || dt > 0.25f) {
            dt = 0.016f;
        }

        bool holdingDown = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
        bool holdingUp   = (input.data.buttons_h & Input::BUTTON_UP)   != 0;
        bool holding     = holdingDown || holdingUp;

        int navDelta = 0;

        if (input.data.buttons_d & Input::BUTTON_DOWN) {
            navDelta     = 1;
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (input.data.buttons_d & Input::BUTTON_UP) {
            navDelta     = -1;
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (holding) {
            mHoldTimer += dt;
            if (mHoldTimer >= 0.3f) {
                float interval = (mHoldTimer < 1.5f) ? 0.12f : 0.04f;
                mRepeatAccum += dt;
                while (mRepeatAccum >= interval) {
                    mRepeatAccum -= interval;
                    navDelta += holdingDown ? 1 : -1;
                }
            }
        } else {
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        }

        if (navDelta != 0) {
            sfx::play(sfx::Id::Move);
            int steps = std::min(std::abs(navDelta), contextMenuOptionCount);
            for (int s = 0; s < steps; s++) {
                mContextMenuSelection = (mContextMenuSelection + (navDelta > 0 ? 1 : -1) + contextMenuOptionCount) % contextMenuOptionCount;
            }
        }
        
        if (input.data.buttons_d & Input::BUTTON_A) {
            mShowContextMenu = false;
            sfx::play(sfx::Id::Select);
            
            if (mSelectionMode) {
                const auto& selEntries = CurrentManager().GetEntries();
                if (selEntries.empty()) return true;
                
                if (mContextMenuSelection == 0) {
                    // Copy Selected
                    mMultiClipboardPaths.clear();
                    mMultiClipboardIsDirectory.clear();
                    for (size_t idx : mSelectedIndices) {
                        if (idx < selEntries.size()) {
                            mMultiClipboardPaths.push_back(selEntries[idx].path);
                            mMultiClipboardIsDirectory.push_back(selEntries[idx].isDirectory);
                        }
                    }
                    mMultiClipboardIsMove = false;
                    mSelectionMode = false;
                    mSelectedIndices.clear();
                } else if (mContextMenuSelection == 1) {
                    // Move Selected
                    mMultiClipboardPaths.clear();
                    mMultiClipboardIsDirectory.clear();
                    for (size_t idx : mSelectedIndices) {
                        if (idx < selEntries.size()) {
                            mMultiClipboardPaths.push_back(selEntries[idx].path);
                            mMultiClipboardIsDirectory.push_back(selEntries[idx].isDirectory);
                        }
                    }
                    mMultiClipboardIsMove = true;
                    mSelectionMode = false;
                    mSelectedIndices.clear();
                } else if (mContextMenuSelection == 2 && CanDeleteInCurrentPath()) {
                    // Delete Selected
                    mPendingDeletePaths.clear();
                    mPendingDeleteIsDirectories.clear();
                    mPendingDeleteFileNames.clear();
                    for (size_t idx : mSelectedIndices) {
                        if (idx < selEntries.size()) {
                            mPendingDeletePaths.push_back(selEntries[idx].path);
                            mPendingDeleteIsDirectories.push_back(selEntries[idx].isDirectory);
                            mPendingDeleteFileNames.push_back(selEntries[idx].name);
                        }
                    }
                    mShowDeleteConfirmModal = true;
                    mDeleteConfirmSelection = 0;
                    mSelectionMode = false;
                    mSelectedIndices.clear();
                    CurrentManager().ScanDirectory(CurrentManager().GetCurrentPath());
                } else if (mContextMenuSelection == 3) {
                    // Select All / Deselect All
                    if (mSelectedIndices.size() == selEntries.size()) {
                        mSelectedIndices.clear();
                    } else {
                        for (size_t idx = 0; idx < selEntries.size(); idx++) {
                            mSelectedIndices.insert(idx);
                        }
                    }
                    mShowContextMenu = true;
                    mContextMenuSelection = 0;
                    mHoldTimer = 0.0f;
                    mRepeatAccum = 0.0f;
                } else if (mContextMenuSelection == 4) {
                    // Exit Selection
                    mSelectionMode = false;
                    mSelectedIndices.clear();
                }
            } else {
                if (mContextMenuSelection == 0 && CanCreateInCurrentPath()) {
                    BeginNewEntry(false);
                } else if (mContextMenuSelection == 1 && CanCreateInCurrentPath()) {
                    BeginNewEntry(true);
                } else if (mContextMenuSelection == 2 && CanSelectInCurrentPath()) {
                    // Select — enter selection mode and highlighted entry selected
                    mSelectionMode = true;
                    mSelectedIndices.clear();
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        mSelectedIndices.insert(CurrentSelection());
                    }
                } else if (mContextMenuSelection == 3 && CanSelectInCurrentPath()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        const auto& entry = entries[CurrentSelection()];
                        mClipboardPath = entry.path;
                        mClipboardIsDirectory = entry.isDirectory;
                        mClipboardIsMove = false;
                    }
                } else if (mContextMenuSelection == 4 && CanSelectInCurrentPath()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        const auto& entry = entries[CurrentSelection()];
                        mClipboardPath = entry.path;
                        mClipboardIsDirectory = entry.isDirectory;
                        mClipboardIsMove = true;
                    }
                } else if (mContextMenuSelection == 5 && CanPasteInCurrentPath()) {
                    StartPaste();
                } else if (mContextMenuSelection == 6 && CanRenameInCurrentPath()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        const auto& entry = entries[CurrentSelection()];
                        Keyboard::RequestKeyboard(entry.name, "Enter new name", [this, entry](bool confirmed, const std::string& text) {
                            if (!confirmed || text.empty() || text == entry.name) {
                                return;
                            }
                            
                            std::string directory = entry.path;
                            size_t lastSlash = directory.find_last_of('/');
                            if (lastSlash != std::string::npos) {
                                directory = directory.substr(0, lastSlash + 1);
                            }
                            std::string newPath = directory + text;
                            
                            if (FileManager::PathExists(newPath)) {
                                AskToOverwrite(PendingAction::Rename, entry.path, text);
                                return;
                            }
                            
                            RequestRename(entry.path, text);
                        });
                    }
                } else if (mContextMenuSelection == 7 && CanDeleteInCurrentPath()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        const auto& entry = entries[CurrentSelection()];
                        mPendingDeletePaths = {entry.path};
                        mPendingDeleteIsDirectories = {entry.isDirectory};
                        mPendingDeleteFileNames = {entry.name};
                        mShowDeleteConfirmModal = true;
                        mDeleteConfirmSelection = 0;
                    }
                } else if (mContextMenuSelection == InstallForwarderMenuItemIndex() && CanInstallForwarderSelectedEntry()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        const auto& entry = entries[CurrentSelection()];
                        mForwarderSourcePath = entry.path;
                        mForwarderSourceName = entry.name;
                        mForwarderTargetSelection = 0;
                        mShowForwarderTargetModal = true;
                    }
                } else if (mContextMenuSelection == 8 && CanExtractSelectedEntry()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        ExtractArchiveEntry(entries[CurrentSelection()]);
                    }
                } else if (mContextMenuSelection == InfoMenuItemIndex() && CanShowInfoOption()) {
                    const auto& entries = CurrentManager().GetEntries();
                    if (!entries.empty() && CurrentSelection() < entries.size()) {
                        ShowFolderInfo(entries[CurrentSelection()]);
                    }
                } else if (mContextMenuSelection == SplitMenuItemIndex()) {
                    if (mSplitActive) {
                        CloseSplit();
                    } else {
                        BeginSplit();
                    }
                }
            }
        }
        
        if (input.data.buttons_d & Input::BUTTON_B) {
            mShowContextMenu = false;
            sfx::play(sfx::Id::Back);
        }
        return true;
    }
    
    const auto& entries = CurrentManager().GetEntries();
    
    if (!entries.empty()) {
        uint32_t now = SDL_GetTicks();
        float dt = (mLastUpdateTick > 0) ? (now - mLastUpdateTick) / 1000.0f : 0.016f;
        mLastUpdateTick = now;

        bool holdingDown = (input.data.buttons_h & Input::BUTTON_DOWN) != 0;
        bool holdingUp   = (input.data.buttons_h & Input::BUTTON_UP)   != 0;
        bool holding     = holdingDown || holdingUp;

        int navDelta = 0;

        if (input.data.buttons_d & Input::BUTTON_DOWN) {
            navDelta    = 1;
            mHoldTimer  = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (input.data.buttons_d & Input::BUTTON_UP) {
            navDelta    = -1;
            mHoldTimer  = 0.0f;
            mRepeatAccum = 0.0f;
        } else if (holding) {
            mHoldTimer += dt;
            if (mHoldTimer >= 0.3f) {
                float interval = (mHoldTimer < 1.5f) ? 0.12f : 0.04f;
                mRepeatAccum += dt;
                while (mRepeatAccum >= interval) {
                    mRepeatAccum -= interval;
                    navDelta += holdingDown ? 1 : -1;
                }
            }
        } else {
            mHoldTimer   = 0.0f;
            mRepeatAccum = 0.0f;
        }

        if (navDelta != 0) {
            sfx::play(sfx::Id::Move);
            int steps = std::min(std::abs(navDelta), (int)entries.size());
            int dir   = (navDelta > 0) ? 1 : -1;
            for (int s = 0; s < steps; s++) {
                if (dir > 0) {
                    CurrentSelection() = (CurrentSelection() + 1) % entries.size();
                } else {
                    CurrentSelection() = (CurrentSelection() == 0) ? entries.size() - 1 : CurrentSelection() - 1;
                }
            }

        }
    }
    
    if (input.data.buttons_d & Input::BUTTON_A) {
        if (!entries.empty() && CurrentSelection() < entries.size()) {
            sfx::play(sfx::Id::Select);
            if (mSelectionMode) {
                size_t idx = CurrentSelection();
                if (mSelectedIndices.count(idx)) {
                    mSelectedIndices.erase(idx);
                } else {
                    mSelectedIndices.insert(idx);
                }
            } else {
                const auto& entry = entries[CurrentSelection()];
                if (entry.isDirectory) {
                    std::string dirPath = entry.path;
                    std::string dirName = entry.name;
                    
                    if (ScanDirectoryWithModal(dirPath)) {
                        CurrentVisitedStack().push_back(dirName);
                        CurrentSelection() = 0;
                        CurrentScroll() = 0;
                    }
                } else {
                    if (ArchiveExtractor::IsArchive(entry.name)) {
                        mArchiveViewer = std::make_unique<ArchiveViewerScreen>(entry.path);
                    }
                    else if (IsTextFile(entry.name)) {
                        mTextEditor = std::make_unique<TextEditorScreen>(entry.path);
                    }
                    else if (IsImageFile(entry.name)) {
                        mImageViewer = std::make_unique<ImageViewerScreen>(entry.path);
                    }
                    else if (IsGifFile(entry.name)) {
                        mGifViewer = std::make_unique<GifViewerScreen>(entry.path);
                    }
                    else if (IsPdfFile(entry.name) || IsEpubFile(entry.name)) {
                        mPdfViewer = std::make_unique<PdfViewerScreen>(entry.path);
                    }
                    else if (IsVideoFile(entry.name)) {
                        mVideoPlayer = std::make_unique<VideoPlayerScreen>(entry.path);
                    }
                    else if (IsAudioFile(entry.name)) {
                        mAudioPlayer = std::make_unique<AudioPlayerScreen>(entry.path);
                    }
                    else if (IsRPXFile(entry.name) || IsWUHBFile(entry.name)) {
                        mLaunchFileName = entry.name;
                        mLaunchFilePath = entry.path;
                        mShowLaunchConfirmModal = true;
                        mLaunchModalSelection = 0;
                    }
                }
            }
        }
    }
    
    if (input.data.buttons_d & Input::BUTTON_B) {
        if (mSelectionMode) {
            mSelectionMode = false;
            mSelectedIndices.clear();
            sfx::play(sfx::Id::Back);
            return true;
        }
        if (mSplitActive && mSplitPane == 1 && CurrentManager().GetCurrentPath() == "/") {
            CloseSplit();
            sfx::play(sfx::Id::Back);
            return true;
        }
        std::string currentPath = CurrentManager().GetCurrentPath();
        if (currentPath != "/" && !currentPath.empty()) {
            sfx::play(sfx::Id::Back);
            mLoadingPath = "..";
            mLoadingStartTime = OSGetSystemTime();
            mShowLoadingModal = false;
            
            CurrentManager().SetProgressCallback([this]() {
                uint64_t currentTime = OSGetSystemTime();
                uint64_t elapsedMs = OSTicksToMilliseconds(currentTime - mLoadingStartTime);
                
                if (elapsedMs >= 1500 && !mShowLoadingModal) {
                    mShowLoadingModal = true;
                    Draw();
                    Gfx::Render();
                }
            });
            
            if (CurrentManager().NavigateUp()) {
                std::string lastVisitedDir;
                if (!CurrentVisitedStack().empty()) {
                    lastVisitedDir = CurrentVisitedStack().back();
                    CurrentVisitedStack().pop_back();
                }
                
                CurrentSelection() = 0;
                CurrentScroll() = 0;
                
                if (!lastVisitedDir.empty()) {
                    const auto& newEntries = CurrentManager().GetEntries();
                    for (size_t i = 0; i < newEntries.size(); i++) {
                        if (newEntries[i].name == lastVisitedDir && newEntries[i].isDirectory) {
                            CurrentSelection() = i;
                            CurrentScroll() = 0;
                            break;
                        }
                    }
                }
            }
            
            CurrentManager().SetProgressCallback(nullptr);
            mShowLoadingModal = false;
        }
    }
    
    if (FilesystemManager::PollDrives()) {
        RefreshPanes();
    }
    
    return true;
}


FileManager& FileManagerScreen::CurrentManager() {
    return (mSplitActive && mSplitPane == 1) ? mSplitManager : mFileManager;
}

size_t& FileManagerScreen::CurrentSelection() {
    return (mSplitActive && mSplitPane == 1) ? mSplitSelectedIndex : mSelectedIndex;
}

size_t& FileManagerScreen::CurrentScroll() {
    return (mSplitActive && mSplitPane == 1) ? mSplitScrollOffset : mScrollOffset;
}

std::vector<std::string>& FileManagerScreen::CurrentVisitedStack() {
    return (mSplitActive && mSplitPane == 1) ? mSplitVisitedDirStack : mVisitedDirStack;
}

void FileManagerScreen::RecoverPane(FileManager& manager, size_t& selectedIndex,
                                    size_t& scrollOffset, std::vector<std::string>& visitedStack) {
    std::string path = manager.GetCurrentPath();
    if (manager.ScanDirectory(path)) {
        return;
    }

    int levelsUp = 0;
    while (path != "/") {
        path = ParentPath(path);
        ++levelsUp;
        if (manager.ScanDirectory(path)) {
            for (int i = 0; i < levelsUp && !visitedStack.empty(); ++i) {
                visitedStack.pop_back();
            }
            selectedIndex = 0;
            scrollOffset  = 0;
            return;
        }
    }

    manager.ScanDirectory("/");
    visitedStack.clear();
    selectedIndex = 0;
    scrollOffset  = 0;
}

void FileManagerScreen::RefreshPanes() {
    RecoverPane(mFileManager, mSelectedIndex, mScrollOffset, mVisitedDirStack);
    if (mSplitActive) {
        RecoverPane(mSplitManager, mSplitSelectedIndex, mSplitScrollOffset, mSplitVisitedDirStack);
    }
}

int FileManagerScreen::ClampedSplitDividerX() const {
    constexpr int kMinPaneWidth = 480;
    const int screenWidth = static_cast<int>(Gfx::SCREEN_WIDTH);
    if (mSplitDividerX < kMinPaneWidth) {
        return kMinPaneWidth;
    }
    if (mSplitDividerX > screenWidth - kMinPaneWidth) {
        return screenWidth - kMinPaneWidth;
    }
    return mSplitDividerX;
}

void FileManagerScreen::SetSplitDivider(int x) {
    constexpr int kMinPaneWidth = 480;
    const int screenWidth = static_cast<int>(Gfx::SCREEN_WIDTH);
    mSplitDividerX = std::clamp(x, kMinPaneWidth, screenWidth - kMinPaneWidth);
}

void FileManagerScreen::PersistSplitDivider() {
    Settings::SetSplitDividerX(ClampedSplitDividerX());
    Settings::Save();
}

bool FileManagerScreen::ApplySplitDividerTouch(Input &input) {
    if (!mSplitActive) {
        return false;
    }

    constexpr int kGrabDistance = 26;
    const int tx = input.data.touchX;

    if (mSplitDividerDragging) {
        if (input.data.touched || input.data.touchPressed) {
            SetSplitDivider(tx);
        } else {
            mSplitDividerDragging = false;
            PersistSplitDivider();
        }
        return true;
    }

    if (input.data.touchPressed && input.data.touchY >= LIST_ROW_TOP &&
        input.data.touchY < static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT &&
        std::abs(tx - ClampedSplitDividerX()) <= kGrabDistance) {
        mSplitDividerDragging = true;
        mTouchTracking        = false;
        SetSplitDivider(tx);
        return true;
    }
    return false;
}

bool FileManagerScreen::CanSplitSelectedEntry() {
    if (mSelectionMode) {
        return false;
    }
    const auto& entries = CurrentManager().GetEntries();
    const size_t index = CurrentSelection();
    return index < entries.size() && entries[index].isDirectory;
}

bool FileManagerScreen::CanShowSplitOption() {
    return !mSelectionMode && (mSplitActive || CanSplitSelectedEntry());
}

int FileManagerScreen::SplitMenuItemIndex() {
    return 8 + (CanExtractSelectedEntry() ? 1 : 0) +
           (CanInstallForwarderSelectedEntry() ? 1 : 0);
}

int FileManagerScreen::InstallForwarderMenuItemIndex() {
    return 8 + (CanExtractSelectedEntry() ? 1 : 0);
}

bool FileManagerScreen::CanInstallForwarderSelectedEntry() {
    if (mSelectionMode) {
        return false;
    }
    const auto& entries = CurrentManager().GetEntries();
    if (entries.empty() || CurrentSelection() >= entries.size()) {
        return false;
    }
    const FileEntry& entry = entries[CurrentSelection()];
    return !entry.isDirectory && (IsWUHBFile(entry.name) || IsRPXFile(entry.name));
}

int FileManagerScreen::ContextMenuOptionCount() {
    if (mSelectionMode) {
        return 5;
    }
    return 8 + (CanExtractSelectedEntry() ? 1 : 0) +
           (CanInstallForwarderSelectedEntry() ? 1 : 0) +
           (CanShowSplitOption() ? 1 : 0) +
           (CanShowInfoOption() ? 1 : 0);
}

bool FileManagerScreen::CanShowInfoOption() {
    if (mSelectionMode) {
        return false;
    }
    const auto& entries = CurrentManager().GetEntries();
    if (entries.empty() || CurrentSelection() >= entries.size()) {
        return false;
    }
    return entries[CurrentSelection()].isDirectory;
}

int FileManagerScreen::InfoMenuItemIndex() {
    return 8 + (CanExtractSelectedEntry() ? 1 : 0) +
           (CanInstallForwarderSelectedEntry() ? 1 : 0) +
           (CanShowSplitOption() ? 1 : 0);
}

void FileManagerScreen::BeginSplit() {
    const auto& entries = CurrentManager().GetEntries();
    const size_t index = CurrentSelection();
    if (index >= entries.size() || !entries[index].isDirectory) {
        return;
    }

    const std::string path = entries[index].path;
    if (!mSplitManager.ScanDirectory(path)) {
        ShowMessage("Split", "Could not open this folder.");
        return;
    }

    mSplitActive        = true;
    mSplitPane          = 1;
    mSplitSelectedIndex = 0;
    mSplitScrollOffset  = 0;
    mSplitVisitedDirStack.clear();
    SetSplitDivider(ClampedSplitDividerX());
}

void FileManagerScreen::CloseSplit() {
    mSplitActive            = false;
    mSplitPane              = 0;
    mSplitDividerDragging   = false;
    mPointerDividerDragging = false;
    mSplitSelectedIndex     = 0;
    mSplitScrollOffset      = 0;
    mSplitVisitedDirStack.clear();
}

void FileManagerScreen::DrawPane(FileManager& manager, size_t& selectedIndex, size_t& scrollOffset,
                                 int paneX, int paneWidth, int visibleItems, bool active) {
    const auto& entries = manager.GetEntries();

    if (entries.empty()) {
        const int midY = 80 + (visibleItems * LIST_ROW_HEIGHT) / 2;
        Gfx::DrawRectFilled(paneX + paneWidth / 2 - 190, midY - 40, 380, 80,
                            Gfx::COLOR_ALT_BACKGROUND);
        Gfx::Print(paneX + paneWidth / 2, midY, 26, Gfx::COLOR_ALT_TEXT,
                   "Empty directory", Gfx::ALIGN_CENTER);
        return;
    }

    if (selectedIndex >= entries.size()) {
        selectedIndex = entries.size() - 1;
    }
    if (selectedIndex < scrollOffset) {
        scrollOffset = selectedIndex;
    } else if (selectedIndex >= scrollOffset + static_cast<size_t>(visibleItems)) {
        scrollOffset = selectedIndex - static_cast<size_t>(visibleItems) + 1;
    }
    const size_t maxOffset = entries.size() > static_cast<size_t>(visibleItems)
                           ? entries.size() - static_cast<size_t>(visibleItems) : 0;
    if (scrollOffset > maxOffset) {
        scrollOffset = maxOffset;
    }

    const int paneRight = paneX + paneWidth;
    const int dateColumnWidth = Gfx::GetTextWidth(DATE_FONT_SIZE, DATE_TEXT_SAMPLE);
    const int sizeColumnWidth = Gfx::GetTextWidth(DATE_FONT_SIZE, "999.99 GB");
    const int spaceColumnWidth = Gfx::GetTextWidth(DATE_FONT_SIZE, "999.99 GB free / 999.99 GB");
    bool hasVolumeSpace = false;
    for (size_t i = scrollOffset;
         i < entries.size() && i < scrollOffset + static_cast<size_t>(visibleItems); i++) {
        if (!entries[i].spaceText.empty()) {
            hasVolumeSpace = true;
            break;
        }
    }
    const int detailColumnWidth = hasVolumeSpace ? std::max(sizeColumnWidth, spaceColumnWidth)
                                                 : sizeColumnWidth;
    const bool showSize = paneWidth >= 560;
    const bool showDate = paneWidth >= 820;
    const int sizeRight = std::min(paneRight - 30, static_cast<int>(Gfx::SCREEN_WIDTH) - 60);
    
    const int dateRight = showDate
        ? std::min(DATE_COLUMN_X, showSize ? sizeRight - detailColumnWidth - 40 : paneRight - 20)
        : paneRight - 20;
    const bool showSelectionBoxes = mSelectionMode && active;
    const int textX = paneX + (showSelectionBoxes ? 108 : 73);
    const int iconX = paneX + (showSelectionBoxes ? 55 : 20);
    const int nameRight = showDate
        ? dateRight - dateColumnWidth - 30
        : (showSize ? sizeRight - detailColumnWidth - 30 : paneRight - 24);
    const int nameMaxWidth = std::max(60, nameRight - textX);

    int y = 80;
    for (size_t i = scrollOffset;
         i < entries.size() && i < scrollOffset + static_cast<size_t>(visibleItems); i++) {
        const bool isSelected = active && (i == selectedIndex);
        const bool isCheckSelected = showSelectionBoxes && mSelectedIndices.count(i) > 0;
        const auto& entry = entries[i];

        const int rowCenterY = y + LIST_ROW_HEIGHT / 2 - 5;

        Gfx::DrawRectFilled(paneX, y - 5, paneWidth, LIST_ROW_HEIGHT,
                            isSelected ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_ALT_BACKGROUND);

        if (showSelectionBoxes) {
            const int boxSize = 30;
            const int boxX = paneX + 15;
            const int boxY = y + (LIST_ROW_HEIGHT - boxSize) / 2;
            Gfx::DrawRectFilled(boxX, boxY, boxSize, boxSize, Gfx::COLOR_BACKGROUND);
            if (isCheckSelected) {
                Gfx::DrawRectFilled(boxX + 4, boxY + 4, boxSize - 8, boxSize - 8,
                                    Gfx::COLOR_HIGHLIGHTED);
            }
            Gfx::DrawRectFilled(boxX, boxY, boxSize, 2, Gfx::COLOR_WHITE);
            Gfx::DrawRectFilled(boxX, boxY + boxSize - 2, boxSize, 2, Gfx::COLOR_WHITE);
            Gfx::DrawRectFilled(boxX, boxY, 2, boxSize, Gfx::COLOR_WHITE);
            Gfx::DrawRectFilled(boxX + boxSize - 2, boxY, 2, boxSize, Gfx::COLOR_WHITE);
        }

        const SDL_Color nameColor = isSelected ? Gfx::COLOR_WHITE
                                 : (entry.isHidden ? Gfx::COLOR_HIDDEN : Gfx::COLOR_TEXT);
        const SDL_Color detailColor = isSelected ? Gfx::COLOR_WHITE
                                   : (entry.isHidden ? Gfx::COLOR_HIDDEN : Gfx::COLOR_WHITE);

        DrawEntryIcon(entry, iconX, rowCenterY, 40, detailColor);

        const bool liveRenaming = active && (i == mLiveRenameIndex);
        const std::string& shownName = liveRenaming ? mLiveRenameName : entry.displayName;
        const std::string truncatedName =
            Gfx::TruncateToWidth(shownName, NAME_FONT_SIZE, nameMaxWidth);
        Gfx::Print(textX, rowCenterY, NAME_FONT_SIZE, nameColor, truncatedName,
                   Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

        if (liveRenaming && (SDL_GetTicks() / 500) % 2 == 0) {
            const int caretX = textX + Gfx::GetTextWidth(NAME_FONT_SIZE, truncatedName);
            Gfx::DrawRectFilled(caretX + 1, rowCenterY - NAME_FONT_SIZE / 2, 3, NAME_FONT_SIZE,
                                Gfx::COLOR_WHITE);
        }

        if (showDate) {
            Gfx::Print(dateRight, rowCenterY, DATE_FONT_SIZE, detailColor,
                       entry.dateText, Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        }
        if (showSize && !entry.spaceText.empty()) {
            Gfx::Print(sizeRight, rowCenterY, DATE_FONT_SIZE, detailColor,
                       entry.spaceText, Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        } else if (showSize && !entry.isDirectory) {
            Gfx::Print(sizeRight, rowCenterY, DATE_FONT_SIZE, detailColor,
                       entry.sizeText, Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);
        }

        y += LIST_ROW_HEIGHT;
    }
}

void FileManagerScreen::DrawActivePaneBorder() {
    constexpr int kThickness = 4;
    const int divider = ClampedSplitDividerX();
    const int top = TOP_BAR_HEIGHT - 5;
    const int bottom = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT;
    const bool leftPane = (mSplitPane == 0);
    const int x = leftPane ? 0 : divider + 2;
    const int width = leftPane ? divider - 2
                               : static_cast<int>(Gfx::SCREEN_WIDTH) - divider - 2;
    const int height = bottom - top;

    Gfx::DrawRectFilled(x, top, width, kThickness, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(x, top + height - kThickness, width, kThickness, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(x, top, kThickness, height, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(x + width - kThickness, top, kThickness, height, Gfx::COLOR_WHITE);
}

void FileManagerScreen::DrawSplitDivider() {
    const int divider = ClampedSplitDividerX();
    const int top = TOP_BAR_HEIGHT;
    const int bottom = static_cast<int>(Gfx::SCREEN_HEIGHT) - BOTTOM_BAR_HEIGHT;

    Gfx::DrawRectFilled(divider - 2, top, 4, bottom - top, Gfx::COLOR_BARS);

    const int gripY = (top + bottom) / 2 - 50;
    Gfx::DrawRectFilled(divider - 8, gripY, 17, 100, Gfx::COLOR_HIGHLIGHTED);
    for (int i = 0; i < 3; i++) {
        Gfx::DrawRectFilled(divider - 3, gripY + 18 + i * 24, 7, 3, Gfx::COLOR_ALT_TEXT);
    }

}

bool FileManagerScreen::IsTextFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    // Check for text file extensions
    return lower.ends_with(".txt") ||
           lower.ends_with(".json") ||
           lower.ends_with(".log") ||
           lower.ends_with(".ini") ||
           lower.ends_with(".cfg") ||
           lower.ends_with(".xml") ||
           lower.ends_with(".md") ||
           lower.ends_with(".ignore");
}

bool FileManagerScreen::IsImageFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    return lower.ends_with(".png") || lower.ends_with(".jpg") || lower.ends_with(".jpeg");
}

bool FileManagerScreen::IsVideoFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    return lower.ends_with(".mp4") || 
           lower.ends_with(".avi") || 
           lower.ends_with(".mkv") ||
           lower.ends_with(".mov");
}

bool FileManagerScreen::IsAudioFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    return lower.ends_with(".mp3") || lower.ends_with(".wav") ||
           lower.ends_with(".ogg") || lower.ends_with(".flac");
}

bool FileManagerScreen::IsRPXFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    return lower.ends_with(".rpx");
}

bool FileManagerScreen::IsWUHBFile(const std::string& filename) {
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    
    return lower.ends_with(".wuhb");
}

void FileManagerScreen::DrawEntryIcon(const FileEntry& entry, int x, int y, int size, SDL_Color color) {
    const Gfx::AlignFlags align = Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL;

    if (entry.isDirectory) {
        Gfx::DrawFolderIcon(x, y, size, color, align);
    } else if (IsRPXFile(entry.name) || IsWUHBFile(entry.name)) {
        Gfx::DrawDiscIcon(x, y, size, color, align);
    } else if (IsVideoFile(entry.name)) {
        Gfx::DrawReelIcon(x, y, size, color, align);
    } else if (IsAudioFile(entry.name)) {
        Gfx::DrawMusicIcon(x, y, size, color, align);
    } else {
        Gfx::DrawFileIcon(x, y, size, color, align);
    }
}

static const char* ExtractMenuLabel(const std::string& fileName) {
    return (ArchiveExtractor::DetectFormat(fileName) == ArchiveExtractor::Format::Rar)
        ? "Extract RAR"
        : "Extract ZIP";
}

bool FileManagerScreen::CanExtractSelectedEntry() {
    if (mSelectionMode) {
        return false;
    }
    
    const auto& entries = CurrentManager().GetEntries();
    if (entries.empty() || CurrentSelection() >= entries.size()) {
        return false;
    }
    
    const FileEntry& entry = entries[CurrentSelection()];
    return !entry.isDirectory && ArchiveExtractor::IsArchive(entry.name);
}

bool FileManagerScreen::CanDeleteInCurrentPath() {
    const std::string& path = CurrentManager().GetCurrentPath();
    if (IsEntryRestrictedPath(path)) {
        return false;
    }
    return !path.empty() && path != "/";
}

bool FileManagerScreen::CanRenameInCurrentPath() {
    const std::string& path = CurrentManager().GetCurrentPath();
    if (IsEntryRestrictedPath(path)) {
        return false;
    }
    return !path.empty() && path != "/";
}

bool FileManagerScreen::CanSelectInCurrentPath() {
    const std::string& path = CurrentManager().GetCurrentPath();
    if (IsEntryRestrictedPath(path)) {
        return false;
    }
    return !path.empty() && path != "/";
}

bool FileManagerScreen::CanPasteInCurrentPath() {
    const std::string& path = CurrentManager().GetCurrentPath();
    if (IsEntryRestrictedPath(path)) {
        return false;
    }
    return !path.empty() && path != "/";
}

bool FileManagerScreen::CanCreateInCurrentPath() {
    const std::string& path = CurrentManager().GetCurrentPath();
    if (IsEntryRestrictedPath(path)) {
        return false;
    }
    return !path.empty() && path != "/" && !IsCreationRestrictedVolume(path);
}

void FileManagerScreen::DrawContextMenu() {
    bool canExtract = CanExtractSelectedEntry();
    int optionCount = ContextMenuOptionCount();
    const ButtonRect menu = ContextMenuPanelRect(optionCount);
    int menuWidth = menu.w;
    int menuHeight = menu.h;
    int menuX = menu.x;
    int menuY = menu.y;
    
    Gfx::DrawPanel(menuX, menuY, menuWidth, menuHeight);
    
    const char* selectionItems[] = {"Copy Selected", "Move Selected", "Delete Selected",
                                    "Select / Deselect All", "Exit Selection"};
    const char* items[] = {"New File", "New Folder", "Select", "Copy", "Move", "Paste", "Rename",
                           "Delete"};
    const int pasteItemIndex = 5;
    const int extractItemIndex = 8;
    const bool canInstall = CanInstallForwarderSelectedEntry();
    const int installItemIndex = canInstall ? InstallForwarderMenuItemIndex() : -1;
    const bool canShowInfo = CanShowInfoOption();
    const int infoItemIndex = canShowInfo ? InfoMenuItemIndex() : -1;
    const int splitItemIndex = SplitMenuItemIndex();
    bool canPaste = (!mClipboardPath.empty() || !mMultiClipboardPaths.empty()) &&
                     CanPasteInCurrentPath();
    bool canDelete = CanDeleteInCurrentPath();
    bool canCreate = CanCreateInCurrentPath();
    bool canRename = CanRenameInCurrentPath();
    bool canSelect = CanSelectInCurrentPath();
    const int newFileItemIndex = 0;
    const int newFolderItemIndex = 1;
    const int selectItemIndex = 2;
    const int copyItemIndex = 3;
    const int moveItemIndex = 4;
    const int renameItemIndex = 6;
    const int deleteItemIndex = 7;
    const int selectionDeleteItemIndex = 2;
    
    std::string extractLabel;
    if (canExtract && CurrentSelection() < CurrentManager().GetEntries().size()) {
        extractLabel = ExtractMenuLabel(CurrentManager().GetEntries()[CurrentSelection()].name);
    }
    
    Gfx::Print(menuX + menuWidth / 2, menuY + 15, 26, Gfx::COLOR_WHITE,
               mSelectionMode ? "Selection" : "Menu", Gfx::ALIGN_CENTER);
    
    int optionY = menuY + 50;
    int optionSpacing = 60;
    
    for (int i = 0; i < optionCount; i++) {
        std::string label;
        if (mSelectionMode) {
            label = selectionItems[i];
        } else if (i == infoItemIndex) {
            label = "Info";
        } else if (i == splitItemIndex) {
            label = mSplitActive ? "Close Split" : "Split";
        } else if (i == installItemIndex) {
            label = "Install forwarder";
        } else if (i == extractItemIndex) {
            label = extractLabel;
        } else {
            label = items[i];
        }
        bool selected = (mContextMenuSelection == i);
        bool enabled = true;
        if (!mSelectionMode && (i == newFileItemIndex || i == newFolderItemIndex)) {
            enabled = canCreate;
        } else if (!mSelectionMode && i == pasteItemIndex) {
            enabled = canPaste;
        } else if (!mSelectionMode && (i == selectItemIndex || i == copyItemIndex || i == moveItemIndex)) {
            enabled = canSelect;
        } else if (!mSelectionMode && i == renameItemIndex) {
            enabled = canRename;
        } else if (i == (mSelectionMode ? selectionDeleteItemIndex : deleteItemIndex)) {
            enabled = canDelete;
        }
        
        const ButtonRect item = ContextMenuItemRect(menu, i);
        if (selected) {
            Gfx::DrawRectFilled(item.x, item.y, item.w, item.h, Gfx::COLOR_HIGHLIGHTED);
        }
        
        SDL_Color color;
        if (!enabled) {
            color = Gfx::COLOR_ALT_TEXT;
        } else if (selected) {
            color = Gfx::COLOR_WHITE;
        } else {
            color = Gfx::COLOR_TEXT;
        }
        Gfx::Print(menuX + menuWidth / 2, optionY + 20, 28, color, label, Gfx::ALIGN_CENTER);
        
        optionY += optionSpacing;
    }
    
    DrawCenteredHints("A: Select  B: Cancel", menuX + menuWidth / 2,
                      menuY + menuHeight - 30, 30, 22);
}

void FileManagerScreen::BeginNewEntry(bool directory) {
    const std::string currentPath = CurrentManager().GetCurrentPath();
    const std::string defaultName =
        FileManager::GenerateUniqueName(currentPath, directory ? "New Folder" : "New File");
    const std::string fullPath = FileManager::JoinPath(currentPath, defaultName);

    const bool created = directory ? CurrentManager().CreateDirectory(fullPath)
                                   : CurrentManager().CreateFile(fullPath);
    if (!created) {
        WHBLogPrintf("Create failed: %s", fullPath.c_str());
        return;
    }

    RefreshPanes();
    const auto& entries = CurrentManager().GetEntries();
    CurrentSelection() = entries.empty() ? 0 : entries.size() - 1;
    for (size_t i = 0; i < entries.size(); i++) {
        if (entries[i].path == fullPath) {
            CurrentSelection() = i;
            break;
        }
    }

    mLiveRenameIndex = CurrentSelection();
    mLiveRenameName  = defaultName;

    Keyboard::RequestKeyboard(
        defaultName,
        directory ? "Enter folder name" : "Enter filename",
        [this, fullPath, directory](bool confirmed, const std::string& text) {
            mLiveRenameIndex = static_cast<size_t>(-1);
            mLiveRenameName.clear();
            if (!confirmed) {
                CurrentManager().DeleteEntry(fullPath, directory);
                RefreshPanes();
                const auto& remaining = CurrentManager().GetEntries();
                if (CurrentSelection() >= remaining.size()) {
                    CurrentSelection() = remaining.empty() ? 0 : remaining.size() - 1;
                }
                return;
            }

            std::string name = text;
            while (!name.empty() && name.back() == ' ') {
                name.pop_back();
            }
            if (name.empty() || name == BaseName(fullPath)) {
                return;
            }

            std::string directoryPath = fullPath;
            const size_t lastSlash = directoryPath.find_last_of('/');
            if (lastSlash == std::string::npos) {
                return;
            }
            directoryPath = directoryPath.substr(0, lastSlash + 1);

            if (FileManager::PathExists(directoryPath + name)) {
                AskToOverwrite(PendingAction::Rename, fullPath, name);
                return;
            }
            RequestRename(fullPath, name);
        },
        SDL_WIIU_SWKBD_KEYBOARD_MODE_RESTRICTED,
        [this](const std::string& text) {
            mLiveRenameName = text;
        });
}

void FileManagerScreen::CreateNewFile(const std::string& filename) {
    std::string fullPath = FileManager::JoinPath(CurrentManager().GetCurrentPath(), filename);
    
    // Never truncate an existing file without asking first
    if (FileManager::PathExists(fullPath)) {
        AskToOverwrite(PendingAction::CreateFile, fullPath);
        return;
    }
    
    if (CurrentManager().CreateFile(fullPath)) {
        RefreshPanes();
    }
}

void FileManagerScreen::CreateNewFolder(const std::string& foldername) {
    std::string fullPath = FileManager::JoinPath(CurrentManager().GetCurrentPath(), foldername);
    
    // Never silently replace an existing entry with a folder of the same name
    if (FileManager::PathExists(fullPath)) {
        AskToOverwrite(PendingAction::CreateFolder, fullPath);
        return;
    }
    
    if (CurrentManager().CreateDirectory(fullPath)) {
        RefreshPanes();
    }
}

void FileManagerScreen::AskToOverwrite(PendingAction action, const std::string& existingPath,
                                       const std::string& newName) {
    CurrentManager().ClearApprovedOverwrites();
    mPendingOverwriteAction = action;
    mPendingTargetPath = existingPath;
    mPendingTargetName = newName;
    
    std::string currentPath = CurrentManager().GetCurrentPath();
    mPendingDuplicatePath = FileManager::JoinPath(
        currentPath,
        FileManager::GenerateUniqueName(currentPath, BaseName(existingPath)));
    
    mPendingOverwritePaths = {existingPath};
    mPendingOverwriteIndex = 0;
    mOverwriteSelection = 0;
    mShowOverwriteModal = true;
}

int FileManagerScreen::OverwriteOptionCount() const {
    return (mPendingOverwriteAction == PendingAction::CreateFile ||
            mPendingOverwriteAction == PendingAction::CreateFolder) ? 3 : 2;
}

void FileManagerScreen::RunPendingAction(PendingAction action, const std::string& targetPath,
                                         const std::string& targetName) {
    switch (action) {
        case PendingAction::Rename:
            RequestRename(targetPath, targetName);
            break;
        case PendingAction::CreateFile:
            if (CurrentManager().CreateFile(targetPath)) {
                RefreshPanes();
            }
            break;
        case PendingAction::CreateFolder:
            if (CurrentManager().CreateDirectory(targetPath)) {
                RefreshPanes();
            }
            break;
        case PendingAction::Paste:
            PerformPaste();
            break;
        case PendingAction::None:
            break;
    }
}

void FileManagerScreen::ClearPendingPaste() {
    mPendingPastePaths.clear();
    mPendingPasteIsDirectories.clear();
    mPendingPasteIsMove = false;
}

void FileManagerScreen::ClearPendingOverwrite() {
    mPendingOverwritePaths.clear();
    mPendingOverwriteIndex = 0;
    mPendingOverwriteAction = PendingAction::None;
    mPendingTargetPath.clear();
    mPendingTargetName.clear();
    mPendingDuplicatePath.clear();
}

void FileManagerScreen::StartPaste() {
    if (!mMultiClipboardPaths.empty()) {
        QueuePaste(mMultiClipboardPaths, mMultiClipboardIsDirectory, mMultiClipboardIsMove);
    } else if (!mClipboardPath.empty()) {
        QueuePaste({mClipboardPath}, {mClipboardIsDirectory}, mClipboardIsMove);
    }
}

void FileManagerScreen::QueuePaste(const std::vector<std::string>& paths,
                                   const std::vector<bool>& isDirectories, bool isMove) {
    ClearPendingPaste();
    mPendingPastePaths = paths;
    mPendingPasteIsDirectories = isDirectories;
    mPendingPasteIsMove = isMove;
    
    if (mPendingPastePaths.empty()) {
        return;
    }
    
    CurrentManager().ClearApprovedOverwrites();
    ClearPendingOverwrite();
    mPendingOverwriteAction = PendingAction::Paste;
    mPendingTargetPath.clear();
    mPendingTargetName.clear();
    
    std::string destDir = CurrentManager().GetCurrentPath();
    for (size_t i = 0; i < mPendingPastePaths.size(); i++) {
        CurrentManager().CollectPasteConflicts(mPendingPastePaths[i], destDir, mPendingPasteIsDirectories[i],
                                           mPendingOverwritePaths);
    }
    
    if (mPendingOverwritePaths.empty()) {
        PerformPaste();
        return;
    }
    
    mShowOverwriteModal = true;
    mOverwriteSelection = 0;
}

bool FileManagerScreen::PerformPaste() {
    bool cancelled = false;
    bool anySucceeded = false;
    std::string destDir = CurrentManager().GetCurrentPath();
    
    for (size_t i = 0; i < mPendingPastePaths.size(); i++) {
        const std::string& srcPath = mPendingPastePaths[i];
        bool isDir = mPendingPasteIsDirectories[i];
        
        mCopyProgressName = BaseName(srcPath);
        mCopyProgressBytes = 0;
        mCopyProgressTotal = 0;
        mCopyProgressIsMove = mPendingPasteIsMove;
        mShowCopyProgressModal = true;
        Draw();
        Gfx::Render();
        
        CurrentManager().SetCopyProgressCallback([this](uint64_t copied, uint64_t total) {
            mCopyProgressBytes = copied; mCopyProgressTotal = total;
            Draw(); Gfx::Render();
        });
        
        FileManager::OpResult result;
        if (mPendingPasteIsMove) {
            result = CurrentManager().MoveEntry(srcPath, destDir, isDir);
        } else {
            result = CurrentManager().PasteEntry(srcPath, destDir, isDir);
        }
        
        CurrentManager().SetCopyProgressCallback(nullptr);
        mShowCopyProgressModal = false;
        
        if (result == FileManager::OpResult::Success) {
            anySucceeded = true;
        } else if (result == FileManager::OpResult::Cancelled) {
            WHBLogPrintf("Paste cancelled while writing: %s", srcPath.c_str());
            cancelled = true;
            break;
        } else {
            WHBLogPrintf("Paste failed: %s", srcPath.c_str());
        }
    }
    
    // Keep the clipboard when nothing was pasted so the paste can be retried
    if (anySucceeded) {
        mMultiClipboardPaths.clear();
        mMultiClipboardIsDirectory.clear();
        mMultiClipboardIsMove = false;
        mClipboardPath.clear();
        mClipboardIsDirectory = false;
        mClipboardIsMove = false;
    }
    
    ClearPendingPaste();
    CurrentManager().ClearApprovedOverwrites();

    RefreshPanes();

    const auto& entries = CurrentManager().GetEntries();
    if (CurrentSelection() >= entries.size()) {
        CurrentSelection() = entries.empty() ? 0 : entries.size() - 1;
    }
    
    return !cancelled;
}

void FileManagerScreen::DrawDeletionModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    int modalWidth = 800;
    int modalHeight = 200;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    std::string message = "Deleting " + mDeletionFileName;
    Gfx::Print(modalX + modalWidth / 2, modalY + modalHeight / 2 - 30, 30,
               Gfx::COLOR_WHITE, message, Gfx::ALIGN_CENTER);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + modalHeight / 2 + 30, 26,
               Gfx::COLOR_ALT_TEXT, "Please Wait...", Gfx::ALIGN_CENTER);
}

void FileManagerScreen::DrawDeleteConfirmModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    const ButtonRect panel = ModalPanelRect(900, 280);
    const int modalWidth  = panel.w;
    const int modalHeight = panel.h;
    const int modalX      = panel.x;
    const int modalY      = panel.y;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    std::string confirmLine = mPendingDeletePaths.size() > 1
        ? "Are you sure you want to delete the selected files?"
        : "Are you sure you want to delete?";
    Gfx::Print(modalX + modalWidth / 2, modalY + 60, 26,
               Gfx::COLOR_WHITE, confirmLine, Gfx::ALIGN_CENTER);
    
    if (mPendingDeletePaths.size() == 1) {
        Gfx::Print(modalX + modalWidth / 2, modalY + 100, 28,
                   Gfx::COLOR_WHITE, mPendingDeleteFileNames[0], Gfx::ALIGN_CENTER);
    }
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 140, 24,
               Gfx::COLOR_WHITE,
               mPendingDeletePaths.size() > 1 ? "They will be deleted permanently." : "It will be deleted permanently.",
               Gfx::ALIGN_CENTER);
    
    const ButtonRect cancelButton = ModalButtonRect(modalX, modalWidth, modalY + 190, 200, 50, 0);
    const ButtonRect deleteButton = ModalButtonRect(modalX, modalWidth, modalY + 190, 200, 50, 1);
    
    Gfx::DrawRectFilled(cancelButton.x, cancelButton.y, cancelButton.w, cancelButton.h,
                        mDeleteConfirmSelection == 0 ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    Gfx::DrawRectFilled(deleteButton.x, deleteButton.y, deleteButton.w, deleteButton.h,
                        mDeleteConfirmSelection == 0 ? Gfx::COLOR_BARS : Gfx::COLOR_HIGHLIGHTED);
    Gfx::Print(cancelButton.x + cancelButton.w / 2, cancelButton.y + cancelButton.h / 2 + 5, 28,
               Gfx::COLOR_WHITE, "Cancel", Gfx::ALIGN_CENTER);
    Gfx::Print(deleteButton.x + deleteButton.w / 2, deleteButton.y + deleteButton.h / 2 + 5, 28,
               Gfx::COLOR_WHITE, "Delete", Gfx::ALIGN_CENTER);
}

bool FileManagerScreen::PendingDeleteTargetsCriticalStorage() const {
    for (const auto& path : mPendingDeletePaths) {
        if (IsBrickSensitivePath(path)) {
            return true;
        }
    }
    return false;
}

void FileManagerScreen::ClearPendingDelete() {
    mPendingDeletePaths.clear();
    mPendingDeleteIsDirectories.clear();
    mPendingDeleteFileNames.clear();
}

void FileManagerScreen::PerformPendingDelete() {
    for (const auto& path : mPendingDeletePaths) {
        CurrentManager().ApproveBrickDelete(path);
    }
    for (size_t i = 0; i < mPendingDeletePaths.size(); i++) {
        mDeletionFileName = mPendingDeleteFileNames[i];
        mShowDeletionModal = true;
        Draw();
        Gfx::Render();
        if (!CurrentManager().DeleteEntry(mPendingDeletePaths[i], mPendingDeleteIsDirectories[i])) {
            WHBLogPrintf("Delete failed: %s", mPendingDeletePaths[i].c_str());
        }
        mShowDeletionModal = false;
    }
    CurrentManager().ClearApprovedBrickDeletes();
    RefreshPanes();
    ClearPendingDelete();
}

std::string FileManagerScreen::PendingDeleteVolumeText() const {
    std::vector<std::string> roots;
    for (const auto& path : mPendingDeletePaths) {
        std::string root = BrickSensitiveRoot(path);
        if (root.empty()) continue;
        if (std::find(roots.begin(), roots.end(), root) == roots.end()) {
            roots.push_back(root);
        }
    }
    if (roots.empty()) {
        return "system storage";
    }
    std::string text;
    for (size_t i = 0; i < roots.size(); i++) {
        if (i > 0) text += (i + 1 == roots.size()) ? " and " : ", ";
        text += roots[i];
    }
    return text;
}

std::string FileManagerScreen::PendingBrickVolumeText() const {
    if (mBrickWarningAction == BrickWarningAction::Rename) {
        std::string root = BrickSensitiveRoot(mPendingRenamePath);
        return root.empty() ? std::string("system storage") : root;
    }
    return PendingDeleteVolumeText();
}

std::string FileManagerScreen::BrickWarningSubject() const {
    if (mBrickWarningAction == BrickWarningAction::Rename) {
        if (mPendingRenamePath.empty()) {
            return "";
        }
        return BaseName(mPendingRenamePath) + "  ->  " + mPendingRenameName;
    }
    if (mPendingDeleteFileNames.empty()) {
        return "";
    }
    return mPendingDeletePaths.size() > 1
        ? mPendingDeleteFileNames[0] + " (and " + std::to_string(mPendingDeleteFileNames.size() - 1) + " more)"
        : mPendingDeleteFileNames[0];
}

void FileManagerScreen::CancelPendingBrickAction() {
    if (mBrickWarningAction == BrickWarningAction::Rename) {
        mPendingRenamePath.clear();
        mPendingRenameName.clear();
        CurrentManager().ClearApprovedOverwrites();
    } else {
        ClearPendingDelete();
    }
    mBrickWarningAction = BrickWarningAction::Delete;
}

void FileManagerScreen::RequestRename(const std::string& oldPath, const std::string& newName) {
    if (Settings::GetBrickWarningEnabled() && IsBrickSensitivePath(oldPath)) {
        mPendingRenamePath = oldPath;
        mPendingRenameName = newName;
        mBrickWarningAction = BrickWarningAction::Rename;
        mShowBrickWarningModal = true;
        mBrickWarningSelection = 0;
        return;
    }
    PerformRename(oldPath, newName);
}

void FileManagerScreen::PerformRename(const std::string& oldPath, const std::string& newName) {
    if (IsBrickSensitivePath(oldPath)) {
        CurrentManager().ApproveBrickRename(oldPath);
    }
    bool renamed = CurrentManager().RenameEntry(oldPath, newName);
    CurrentManager().ClearApprovedBrickRenames();
    CurrentManager().ClearApprovedOverwrites();
    mPendingRenamePath.clear();
    mPendingRenameName.clear();
    mBrickWarningAction = BrickWarningAction::Delete;
    if (!renamed) {
        WHBLogPrintf("Rename failed: %s", oldPath.c_str());
        return;
    }
    RefreshPanes();
}

void FileManagerScreen::DrawBrickWarningModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    const ButtonRect panel = ModalPanelRect(1000, 360);
    const int modalWidth  = panel.w;
    const int modalHeight = panel.h;
    const int modalX      = panel.x;
    const int modalY      = panel.y;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    const bool renaming = (mBrickWarningAction == BrickWarningAction::Rename);
    const std::string brickLine = renaming
        ? std::string("You are renaming an entry inside ") + PendingBrickVolumeText() + "."
        : std::string("You are deleting from ") + PendingBrickVolumeText() + ".";
    const std::string brickConsequence = renaming
        ? "Renaming the wrong entries here can brick your console permanently."
        : "Removing the wrong files here can brick your console permanently.";
    const std::string brickQuestion = renaming
        ? "Are you sure you want to rename this?"
        : "Are you sure you want to delete this?";
    
    const SDL_Color warningColor = {0xff, 0x50, 0x50, 0xff};
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 40, 30,
               warningColor, "WARNING: Console brick risk", Gfx::ALIGN_CENTER);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 90, 26,
               Gfx::COLOR_WHITE, brickLine, Gfx::ALIGN_CENTER);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 130, 26,
               Gfx::COLOR_WHITE, brickConsequence, Gfx::ALIGN_CENTER);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 170, 26,
               Gfx::COLOR_WHITE, brickQuestion, Gfx::ALIGN_CENTER);
    
    std::string name = BrickWarningSubject();
    if (!name.empty()) {
        Gfx::Print(modalX + modalWidth / 2, modalY + 210, 28,
                   Gfx::COLOR_ALT_TEXT,
                   Gfx::TruncateToWidth(name, 28, modalWidth - 80),
                   Gfx::ALIGN_CENTER);
    }
    
    const ButtonRect cancelButton  = ModalButtonRect(modalX, modalWidth, modalY + 265, 260, 50, 0);
    const ButtonRect confirmButton = ModalButtonRect(modalX, modalWidth, modalY + 265, 260, 50, 1);
    
    Gfx::DrawRectFilled(cancelButton.x, cancelButton.y, cancelButton.w, cancelButton.h,
                        mBrickWarningSelection == 0 ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    Gfx::DrawRectFilled(confirmButton.x, confirmButton.y, confirmButton.w, confirmButton.h,
                        mBrickWarningSelection == 0 ? Gfx::COLOR_BARS : Gfx::COLOR_HIGHLIGHTED);
    Gfx::Print(cancelButton.x + cancelButton.w / 2, cancelButton.y + cancelButton.h / 2 + 5, 26,
               Gfx::COLOR_WHITE, "Cancel", Gfx::ALIGN_CENTER);
    Gfx::Print(confirmButton.x + confirmButton.w / 2, confirmButton.y + confirmButton.h / 2 + 5, 26,
               Gfx::COLOR_WHITE, renaming ? "Rename Anyway" : "Delete Anyway", Gfx::ALIGN_CENTER);
}

void FileManagerScreen::DrawOverwriteModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    const ButtonRect panel = ModalPanelRect(1000, 340);
    const int modalWidth  = panel.w;
    const int modalHeight = panel.h;
    const int modalX      = panel.x;
    const int modalY      = panel.y;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    bool isCreating = mPendingOverwriteAction == PendingAction::CreateFile ||
                      mPendingOverwriteAction == PendingAction::CreateFolder;
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 30, 28,
               Gfx::COLOR_WHITE,
               isCreating ? "This name is already taken" : "This item already exists",
               Gfx::ALIGN_CENTER);
    
    if (mPendingOverwriteIndex < mPendingOverwritePaths.size()) {
        std::string name = BaseName(mPendingOverwritePaths[mPendingOverwriteIndex]);
        Gfx::Print(modalX + modalWidth / 2, modalY + 85, 28,
                   Gfx::COLOR_WHITE,
                   Gfx::TruncateToWidth(name, 28, modalWidth - 80),
                   Gfx::ALIGN_CENTER);
    }
    
    std::string detail = "It will be replaced.";
    if (isCreating) {
        std::string duplicateName = Gfx::TruncateToWidth(BaseName(mPendingDuplicatePath), 24, modalWidth - 300);
        detail = "Duplicate as " + duplicateName + ", or replace it.";
    }
    Gfx::Print(modalX + modalWidth / 2, modalY + 135, 24,
               Gfx::COLOR_WHITE, detail, Gfx::ALIGN_CENTER);
    
    if (mPendingOverwritePaths.size() > 1) {
        std::string counter = "Item " + std::to_string(mPendingOverwriteIndex + 1) +
                              " of " + std::to_string(mPendingOverwritePaths.size());
        Gfx::Print(modalX + modalWidth / 2, modalY + 170, 24,
                   Gfx::COLOR_ALT_TEXT, counter, Gfx::ALIGN_CENTER);
    }
    
    int optionCount = OverwriteOptionCount();
    const char* labels[] = {"Cancel", "Duplicate", "Replace"};
    
    
    for (int i = 0; i < optionCount; i++) {
        const ButtonRect button =
            OverwriteButtonRect(modalX, modalWidth, optionCount, i, modalY + 215);
        Gfx::DrawRectFilled(button.x, button.y, button.w, button.h,
                            mOverwriteSelection == i ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
        Gfx::Print(button.x + button.w / 2, button.y + button.h / 2 + 5, 28,
                   Gfx::COLOR_WHITE, labels[i], Gfx::ALIGN_CENTER);
    }
    
    DrawCenteredHints("A: Select  B: Cancel", modalX + modalWidth / 2,
                      modalY + modalHeight - 30, 30, 22);
}

void FileManagerScreen::DrawLoadingModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    int modalWidth = 800;
    int modalHeight = 200;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + modalHeight / 2 - 30, 30,
               Gfx::COLOR_WHITE, "Loading Directory", Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + modalHeight / 2 + 30, 26,
               Gfx::COLOR_ALT_TEXT, mLoadingPath, Gfx::ALIGN_CENTER);
}

void FileManagerScreen::DrawCopyProgressModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    int modalWidth  = 900;
    int modalHeight = 280;
    int modalX = (Gfx::SCREEN_WIDTH  - modalWidth)  / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;

    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);

    std::string title = mCopyProgressIsMove ? "Moving" : "Copying";
    if (mCopyProgressIsExtract) {
        title = "Extracting";
    }
    Gfx::Print(modalX + modalWidth / 2, modalY + 40, 30,
               Gfx::COLOR_WHITE, title, Gfx::ALIGN_CENTER);

    // Filename
    std::string displayName = mCopyProgressName;
    if (Gfx::GetTextWidth(34, displayName) > modalWidth - 80) {
        while (!displayName.empty() && Gfx::GetTextWidth(34, displayName + "...") > modalWidth - 80) {
            displayName.pop_back();
        }
        displayName += "...";
    }
    Gfx::Print(modalX + modalWidth / 2, modalY + 95, 34,
               Gfx::COLOR_ALT_TEXT, displayName, Gfx::ALIGN_CENTER);

    // Progress bar
    int barMargin  = 50;
    int barY       = modalY + 150;
    int barHeight  = 36;
    int barWidth   = modalWidth - barMargin * 2;
    int barX       = modalX + barMargin;

    // Bar background (dark track)
    Gfx::DrawRectFilled(barX, barY, barWidth, barHeight, Gfx::COLOR_BARS);

    // Filled portion
    float progress = (mCopyProgressTotal > 0)
        ? static_cast<float>(mCopyProgressBytes) / static_cast<float>(mCopyProgressTotal)
        : 0.0f;
    if (progress > 1.0f) progress = 1.0f;

    int filledWidth = static_cast<int>(barWidth * progress);
    if (filledWidth > 0) {
        Gfx::DrawRectFilled(barX, barY, filledWidth, barHeight, Gfx::COLOR_HIGHLIGHTED);
    }

    // Bar border
    Gfx::DrawRectFilled(barX,                    barY,                    barWidth, 2,         Gfx::COLOR_WHITE); // Top
    Gfx::DrawRectFilled(barX,                    barY + barHeight - 2,    barWidth, 2,         Gfx::COLOR_WHITE); // Bottom
    Gfx::DrawRectFilled(barX,                    barY,                    2,        barHeight,  Gfx::COLOR_WHITE); // Left
    Gfx::DrawRectFilled(barX + barWidth - 2,     barY,                    2,        barHeight,  Gfx::COLOR_WHITE); // Right

    // Percentage label
    int percent = static_cast<int>(progress * 100.0f);
    std::string percentStr = std::to_string(percent) + "%";
    Gfx::Print(modalX + modalWidth / 2, barY + barHeight + 28, 26,
               Gfx::COLOR_ALT_TEXT, percentStr, Gfx::ALIGN_CENTER);
}

bool FileManagerScreen::ScanDirectoryWithModal(const std::string& path) {
    size_t lastSlash = path.find_last_of('/');
    mLoadingPath = (lastSlash != std::string::npos) ? path.substr(lastSlash + 1) : path;
    if (mLoadingPath.empty()) {
        mLoadingPath = path;
    }
    
    mLoadingStartTime = OSGetSystemTime();
    mShowLoadingModal = false;
    
    CurrentManager().SetProgressCallback([this]() {
        uint64_t currentTime = OSGetSystemTime();
        uint64_t elapsedMs = OSTicksToMilliseconds(currentTime - mLoadingStartTime);
        
        if (elapsedMs >= 1500 && !mShowLoadingModal) {
            mShowLoadingModal = true;
            Draw();
            Gfx::Render();
        }
    });
    
    bool result = CurrentManager().ScanDirectory(path);
    
    CurrentManager().SetProgressCallback(nullptr);
    
    mShowLoadingModal = false;
    
    return result;
}

void FileManagerScreen::DrawLaunchConfirmModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    const ButtonRect panel = ModalPanelRect(900, 300);
    const int modalWidth  = panel.w;
    const int modalHeight = panel.h;
    const int modalX      = panel.x;
    const int modalY      = panel.y;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    std::string message = "Are you sure you want to open";
    Gfx::Print(modalX + modalWidth / 2, modalY + 60, 28,
               Gfx::COLOR_WHITE, message, Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + 110, 30,
               Gfx::COLOR_WHITE, mLaunchFileName + "?", Gfx::ALIGN_CENTER);
    
    const ButtonRect yesButton = ModalButtonRect(modalX, modalWidth, modalY + 190, 200, 50, 0);
    const ButtonRect noButton  = ModalButtonRect(modalX, modalWidth, modalY + 190, 200, 50, 1);
    
    Gfx::DrawRectFilled(yesButton.x, yesButton.y, yesButton.w, yesButton.h,
                        mLaunchModalSelection == 0 ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    Gfx::Print(yesButton.x + yesButton.w / 2, yesButton.y + yesButton.h / 2 + 5, 28,
               Gfx::COLOR_WHITE, "Yes!", Gfx::ALIGN_CENTER);

    Gfx::DrawRectFilled(noButton.x, noButton.y, noButton.w, noButton.h,
                        mLaunchModalSelection == 1 ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
    Gfx::Print(noButton.x + noButton.w / 2, noButton.y + noButton.h / 2 + 5, 28,
               Gfx::COLOR_WHITE, "Never mind", Gfx::ALIGN_CENTER);
}

void FileManagerScreen::DrawForwarderTargetModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    const ButtonRect panel = ModalPanelRect(1000, 340);
    Gfx::DrawPanel(panel.x, panel.y, panel.w, panel.h);

    Gfx::Print(panel.x + panel.w / 2, panel.y + 40, 30, Gfx::COLOR_WHITE,
               "Install forwarder", Gfx::ALIGN_CENTER);
    Gfx::Print(panel.x + panel.w / 2, panel.y + 95, 26, Gfx::COLOR_ALT_TEXT,
               Gfx::TruncateToWidth(mForwarderSourceName, 26, panel.w - 80), Gfx::ALIGN_CENTER);
    Gfx::Print(panel.x + panel.w / 2, panel.y + 140, 24, Gfx::COLOR_WHITE,
               "Where do you want to install it?", Gfx::ALIGN_CENTER);

    const char* labels[] = {"NAND", "USB", "Cancel"};
    for (int i = 0; i < 3; i++) {
        const ButtonRect button = OverwriteButtonRect(panel.x, panel.w, 3, i, panel.y + 215);
        Gfx::DrawRectFilled(button.x, button.y, button.w, button.h,
                            mForwarderTargetSelection == i ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS);
        Gfx::Print(button.x + button.w / 2, button.y + button.h / 2 + 5, 28,
                   Gfx::COLOR_WHITE, labels[i], Gfx::ALIGN_CENTER);
    }

    DrawCenteredHints("A: Select  B: Cancel", panel.x + panel.w / 2,
                      panel.y + panel.h - 30, 30, 22);
}

void FileManagerScreen::DrawForwarderProgressModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    const ButtonRect panel = ModalPanelRect(900, 360);
    Gfx::DrawPanel(panel.x, panel.y, panel.w, panel.h);

    Gfx::Print(panel.x + panel.w / 2, panel.y + 40, 30, Gfx::COLOR_WHITE,
               "Installing forwarder", Gfx::ALIGN_CENTER);

    const int step = mForwarderJob ? mForwarderJob->step.load() : 0;
    const int percent = mForwarderJob ? mForwarderJob->percent.load() : 0;
    const bool cancelling = mForwarderJob && mForwarderJob->cancel.load();
    Gfx::Print(panel.x + panel.w / 2, panel.y + 95, 28, Gfx::COLOR_ALT_TEXT,
               cancelling ? "Cancelling..." : wup::ForwarderStepText(step), Gfx::ALIGN_CENTER);

    const int barMargin = 50;
    const int barY = panel.y + 150;
    const int barHeight = 36;
    const int barWidth = panel.w - barMargin * 2;
    const int barX = panel.x + barMargin;
    Gfx::DrawRectFilled(barX, barY, barWidth, barHeight, Gfx::COLOR_BARS);
    int clamped = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    const int filled = barWidth * clamped / 100;
    if (filled > 0) {
        Gfx::DrawRectFilled(barX, barY, filled, barHeight, Gfx::COLOR_HIGHLIGHTED);
    }
    Gfx::DrawRectFilled(barX, barY, barWidth, 2, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX, barY + barHeight - 2, barWidth, 2, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX, barY, 2, barHeight, Gfx::COLOR_WHITE);
    Gfx::DrawRectFilled(barX + barWidth - 2, barY, 2, barHeight, Gfx::COLOR_WHITE);
    Gfx::Print(panel.x + panel.w / 2, barY + barHeight + 28, 26, Gfx::COLOR_ALT_TEXT,
               std::to_string(clamped) + "%", Gfx::ALIGN_CENTER);

    const ButtonRect cancel = OverwriteButtonRect(panel.x, panel.w, 1, 0, panel.y + 250);
    Gfx::DrawRectFilled(cancel.x, cancel.y, cancel.w, cancel.h, Gfx::COLOR_BARS);
    Gfx::Print(cancel.x + cancel.w / 2, cancel.y + cancel.h / 2 + 5, 28,
               Gfx::COLOR_WHITE, "Cancel", Gfx::ALIGN_CENTER);

    DrawCenteredHints("B: Cancel", panel.x + panel.w / 2,
                      panel.y + panel.h - 30, 30, 22);
}

void FileManagerScreen::StartForwarderInstall(bool toUsb) {
    if (mForwarderSourcePath.empty()) {
        return;
    }

    auto job = std::make_shared<wup::ForwarderInstallJob>();
    job->sourceRealPath = PathConverter::ToRealPath(mForwarderSourcePath);
    job->toUsb = toUsb;
    job->titleName = mForwarderSourceName;

    if (!wup::StartForwarderInstall(job)) {
        ShowMessage("Install failed", "Could not start the install.");
        return;
    }

    mForwarderJob = job;
    mShowForwarderProgressModal = true;
}

void FileManagerScreen::PollForwarderJob() {
    if (!mForwarderJob) {
        return;
    }

    const int stage = mForwarderJob->stage.load();
    if (stage == 0) {
        return;
    }

    auto job = mForwarderJob;
    mForwarderJob.reset();
    mShowForwarderProgressModal = false;

    if (stage == 1) {
        ShowMessage("Forwarder installed", job->titleName + " is now on the Wii U Menu.");
    } else if (stage == 3) {
        ShowMessage("Install cancelled", "The forwarder was not installed.");
    } else {
        ShowMessage("Install failed", job->error.empty() ? "The forwarder could not be installed." : job->error);
    }
    RefreshPanes();
}

void FileManagerScreen::LaunchHomebrew(const std::string& path) {
    WHBLogPrintf("[launch] %s", path.c_str());
    
    // Convert display path to real path first
    std::string realPath = PathConverter::ToRealPath(path);
    
    bool isGameRPX = false;
    uint64_t titleId = 0;
    
    // Check if path contains "/code/" and extract title ID
    size_t codePos = realPath.find("/code/");
    if (codePos != std::string::npos) {
        // Extract the parent directory (should be the title ID folder)
        std::string beforeCode = realPath.substr(0, codePos);
        size_t lastSlash = beforeCode.find_last_of('/');
        
        if (lastSlash != std::string::npos) {
            std::string titleIdStr = beforeCode.substr(lastSlash + 1);
            
            // Try to parse as hex title ID (8 characters for low part)
            if (titleIdStr.length() == 8) {
                try {
                    uint32_t titleIdLow = std::stoul(titleIdStr, nullptr, 16);
                    
                    // Check for high part in path in (00050000)
                    size_t titleIdPos = beforeCode.find_last_of('/', lastSlash - 1);
                    if (titleIdPos != std::string::npos) {
                        std::string highIdStr = beforeCode.substr(titleIdPos + 1, lastSlash - titleIdPos - 1);
                        
                        if (highIdStr.length() == 8) {
                            uint32_t titleIdHigh = std::stoul(highIdStr, nullptr, 16);
                            titleId = ((uint64_t)titleIdHigh << 32) | titleIdLow;
                            isGameRPX = true;
                        }
                    }
                } catch (...) {
                    WHBLogPrintf("Failed to parse title ID");
                }
            }
        }
    }
    
    if (isGameRPX && titleId != 0) {
        WHBLogPrintf("[launch] game title %016llX", titleId);
        
        // Launch the game using its title ID
        // The system will automatically find the game files on USB... works 85% of the time, semi-placeholder
        //until I figure something better out :)
        _SYSLaunchTitleWithStdArgsInNoSplash(titleId, nullptr);
        
        // If reached here, launch may have failed or is processing
        return;
    }
    
    // Not a game RPX, treat as homebrew (Still needs to be worked on; can sometimes fail)
    
    bool isUSB = (realPath.find("storage_usb:/") == 0);
    std::string launchPath;
    std::string tempFilePath;
    bool needsCleanup = false;
    
    if (isUSB) {
        // RPXLoader only reads the SD card, so the file goes there first.
        
        // Extract filename from path
        size_t lastSlash = realPath.find_last_of('/');
        std::string filename = (lastSlash != std::string::npos) ? realPath.substr(lastSlash + 1) : realPath;
        
        tempFilePath = "sd:/wiiu/temp_rpx_" + filename;
        
        
        // Copy file from USB to SD
        std::ifstream src(realPath, std::ios::binary);
        if (!src.is_open()) {
            WHBLogPrintf("[launch] cannot read %s", realPath.c_str());
            return;
        }
        
        std::ofstream dst(tempFilePath, std::ios::binary);
        if (!dst.is_open()) {
            WHBLogPrintf("[launch] cannot write %s", tempFilePath.c_str());
            src.close();
            return;
        }
        
        dst << src.rdbuf();
        src.close();
        dst.close();
        
        
        launchPath = "wiiu/temp_rpx_" + filename;
        needsCleanup = true;
    }
    else {
        if (realPath.find("sd:/") == 0) {
            launchPath = realPath.substr(4);  // Remove "sd:/"
        }
        else if (realPath.find("storage_sd:/") == 0) {
            launchPath = realPath.substr(12);
        }
        else if (realPath.find("fs:/vol/external01/") == 0) {
            launchPath = realPath.substr(19);  // Remove "fs:/vol/external01/"
        }
        else {
            launchPath = realPath;
        }
    }
    
    const bool returnArmed = HomebrewReturn::ArmLaunch(CurrentManager().GetCurrentPath());

    // Initialize RPXLoader
    RPXLoaderStatus initRes = RPXLoader_InitLibrary();
    if (initRes != RPX_LOADER_RESULT_SUCCESS) {
        if (returnArmed) {
            HomebrewReturn::CancelLaunch();
        }
        WHBLogPrintf("[launch] loader failed: %s", RPXLoader_GetStatusStr(initRes));
        if (needsCleanup) {
            std::remove(tempFilePath.c_str());
        }
        return;
    }

    // Launch homebrew
    RPXLoaderStatus res = RPXLoader_LaunchHomebrew(launchPath.c_str());
    if (res != RPX_LOADER_RESULT_SUCCESS) {
        if (returnArmed) {
            HomebrewReturn::CancelLaunch();
        }
        WHBLogPrintf("[launch] failed: %s", RPXLoader_GetStatusStr(res));
    }
    
    RPXLoader_DeInitLibrary();
    
    if (needsCleanup && res != RPX_LOADER_RESULT_SUCCESS) {
        std::remove(tempFilePath.c_str());
    }
}

void FileManagerScreen::ExtractArchiveEntry(const FileEntry& entry) {
    if (entry.isDirectory || !ArchiveExtractor::IsArchive(entry.name)) {
        return;
    }
    
    std::string folderName = ArchiveExtractor::DestinationName(entry.name);
    if (folderName.empty()) {
        ShowMessage("Extract Failed", "This archive name cannot be used for a folder.");
        return;
    }
    
    std::string destination = FileManager::JoinPath(CurrentManager().GetCurrentPath(), folderName);
    if (FileManager::PathExists(destination)) {
        ShowMessage("Extract Failed", "The folder " + folderName + " already exists.");
        return;
    }
    
    WHBLogPrintf("Extracting archive %s into %s", entry.path.c_str(), destination.c_str());
    
    mCopyProgressName = entry.name;
    mCopyProgressBytes = 0;
    mCopyProgressTotal = 0;
    mCopyProgressIsMove = false;
    mCopyProgressIsExtract = true;
    mShowCopyProgressModal = true;
    Draw();
    Gfx::Render();
    
    std::string error;
    bool extracted = ArchiveExtractor::Extract(entry.path, destination,
        [this](const std::string& currentFile, uint64_t bytesDone, uint64_t bytesTotal) {
            mCopyProgressName = currentFile;
            mCopyProgressBytes = bytesDone;
            mCopyProgressTotal = bytesTotal;
            Draw();
            Gfx::Render();
        }, error);
    
    mShowCopyProgressModal = false;
    mCopyProgressIsExtract = false;
    
    if (!extracted) {
        if (error.empty()) {
            error = "The archive could not be extracted.";
        }
        CurrentManager().DeleteEntry(destination, true);
    }
    
    RefreshPanes();

    if (extracted) {
        const auto& entries = CurrentManager().GetEntries();
        for (size_t i = 0; i < entries.size(); i++) {
            if (entries[i].isDirectory && entries[i].name == folderName) {
                CurrentSelection() = i;
                CurrentScroll() = 0;
                break;
            }
        }
    } else {
        WHBLogPrintf("Extraction failed: %s", error.c_str());
        ShowMessage("Extract Failed", error);
    }
}

void FileManagerScreen::ShowMessage(const std::string& title, const std::string& message) {
    mMessageTitle = title;
    mMessageText = message;
    mShowMessageModal = true;
}

void FileManagerScreen::DrawMessageModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    
    int modalWidth = 900;
    int modalHeight = 260;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;
    
    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 55, 30,
               Gfx::COLOR_WHITE, mMessageTitle, Gfx::ALIGN_CENTER);
    
    Gfx::Print(modalX + modalWidth / 2, modalY + 125, 26,
               Gfx::COLOR_TEXT,
               Gfx::TruncateToWidth(mMessageText, 26, modalWidth - 80),
               Gfx::ALIGN_CENTER);
    
    DrawCenteredHints("A: OK  B: Back", modalX + modalWidth / 2,
                      modalY + modalHeight - 30, 30, 22);
}

void FileManagerScreen::ShowFolderInfo(const FileEntry& entry) {
    mInfoTitle = entry.name;
    mInfoSizeText = "Calculating...";
    mShowInfoModal = true;
    Draw();
    Gfx::Render();

    const std::string realPath = PathConverter::ToRealPath(entry.path);
    const uint64_t bytes = FileManager::CalculateTotalSize(realPath);
    mInfoSizeText = FormatInfoSize(bytes);
}

void FileManagerScreen::DrawInfoModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});

    const ButtonRect panel = ModalPanelRect(900, 280);

    Gfx::DrawPanel(panel.x, panel.y, panel.w, panel.h);

    Gfx::Print(panel.x + panel.w / 2, panel.y + 50, 30,
               Gfx::COLOR_WHITE, "Folder Info", Gfx::ALIGN_CENTER);

    Gfx::Print(panel.x + panel.w / 2, panel.y + 110, 26,
               Gfx::COLOR_TEXT,
               Gfx::TruncateToWidth(mInfoTitle, 26, panel.w - 80),
               Gfx::ALIGN_CENTER);

    Gfx::Print(panel.x + panel.w / 2, panel.y + 170, 28,
               Gfx::COLOR_WHITE, "Size: " + mInfoSizeText, Gfx::ALIGN_CENTER);

    DrawCenteredHints("A: OK  B: Back", panel.x + panel.w / 2,
                      panel.y + panel.h - 30, 30, 22);
}

void FileManagerScreen::DrawSdCardModal() {
    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 200});

    int modalWidth = 900;
    int modalHeight = 280;
    int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
    int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;

    Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);

    Gfx::Print(modalX + modalWidth / 2, modalY + 55, 30,
               Gfx::COLOR_WHITE, "SD Card Ejected", Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + 125, 26,
               Gfx::COLOR_TEXT,
               Gfx::TruncateToWidth("Insert the SD card back in or swap it for another card.",
                                    26, modalWidth - 80),
               Gfx::ALIGN_CENTER);

    Gfx::Print(modalX + modalWidth / 2, modalY + 195, 24,
               Gfx::COLOR_ALT_TEXT, "Waiting for SD card...", Gfx::ALIGN_CENTER);
}
