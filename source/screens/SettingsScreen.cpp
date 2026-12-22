#include "SettingsScreen.hpp"
#include "../Gfx.hpp"
#include "../audio/Bgm.hpp"
#include "../audio/Sfx.hpp"
#include "../utils/config/Settings.hpp"
#include "../utils/config/HomebrewReturn.hpp"
#include "../utils/logger.h"
#include "../utils/network/FtpServer.hpp"
#include "../utils/network/UpdateChecker.hpp"
#include <whb/log.h>
#include <coreinit/launch.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

static constexpr int PANEL_Y          = 120;
static constexpr int PANEL_H          = 840;
static constexpr int PANEL_RADIUS     = 20;
static constexpr int SIDEBAR_X        = 60;
static constexpr int SIDEBAR_W        = 380;
static constexpr int SIDEBAR_TOP      = 78;
static constexpr int SIDEBAR_ITEM_H   = 84;
static constexpr int SIDEBAR_ITEM_GAP = 10;
static constexpr int SIDEBAR_PAD      = 24;
static constexpr int CONTENT_X        = SIDEBAR_X + SIDEBAR_W + 24;
static constexpr int CONTENT_W        = static_cast<int>(Gfx::SCREEN_WIDTH) - CONTENT_X - 60;
static constexpr int CONTENT_PAD      = 40;
static constexpr int CONTENT_HEADER_H = 116;
static constexpr int ROW_H            = 124;
static constexpr int ROW_GAP          = 18;
static constexpr int ROW_INSET        = 40;
static constexpr int ROW_PAD          = 32;
static constexpr int ROW_RADIUS       = 12;
static constexpr int PILL_H           = 36;
static constexpr int PILL_RADIUS      = 10;

static constexpr int UPDATE_MODAL_W        = 960;
static constexpr int UPDATE_MODAL_H        = 620;
static constexpr int REBOOT_MODAL_W        = 900;
static constexpr int REBOOT_MODAL_H        = 300;
static constexpr int UPDATE_CHANGELOG_ROWS = 8;
static constexpr int UPDATE_LINE_H         = 36;

static constexpr float    STICK_DEADZONE        = 0.45f;
static constexpr uint32_t STICK_FIRST_REPEAT_MS = 320;
static constexpr uint32_t STICK_NEXT_REPEAT_MS  = 110;

static constexpr int CAT_SYSTEM  = 0;
static constexpr int CAT_NETWORK = 1;
static constexpr int CAT_DISPLAY = 2;
static constexpr int CAT_INPUT   = 3;
static constexpr int CAT_AUDIO   = 4;
static constexpr int CAT_DEBUG   = 5;
static constexpr int CAT_STARTUP = 6;

struct CategoryInfo {
    const char* name;
    const char* subtitle;
};

static const CategoryInfo kCategories[] = {
    { "System",  "Storage & files" },
    { "Network", "FTP & updates"  },
    { "Display", "Date & theme"    },
    { "Input",   "Keyboard"        },
    { "Audio",   "Sound & music"   },
    { "Debug",   "Logging"         },
    { "Startup", "Start screen"    },
};
static constexpr int kCategoryCount =
    static_cast<int>(sizeof(kCategories) / sizeof(kCategories[0]));

struct SettingRow {
    int category;
    const char* label;
    std::string description;
    bool value;
    std::string status;
    const char* valueLabel;
    bool badge = false;
};

static void DrawSettingRow(int x, int y, int w, const SettingRow& row, bool selected) {
    const SDL_Color rowBg = selected ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BACKGROUND;
    Gfx::DrawRectFilled(x + 3, y + 3, w, ROW_H, SDL_Color{0x00, 0x00, 0x00, 0x28});
    Gfx::DrawRectRounded(x, y, w, ROW_H, ROW_RADIUS, rowBg);

    if (selected) {
        Gfx::DrawHighlightOutline(x, y, w, ROW_H, ROW_RADIUS, 3, rowBg);
        Gfx::DrawRectFilled(x + 4, y, 6, ROW_H, Gfx::COLOR_ACCENT);
    }

    Gfx::Print(x + ROW_PAD, y + 40, 30, Gfx::COLOR_TEXT,
               row.label, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    Gfx::Print(x + ROW_PAD, y + 78, 20, Gfx::COLOR_ALT_TEXT,
               row.description, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    if (!row.status.empty()) {
        const int statusX = x + ROW_PAD + Gfx::GetTextWidth(30, row.label) + 20;
        if (row.badge) {
            const int badgeW = Gfx::GetTextWidth(22, row.status) + 26;
            Gfx::DrawRectRounded(statusX - 13, y + 18, badgeW, 42, 21, Gfx::COLOR_ACCENT);
            Gfx::Print(statusX, y + 40, 22, Gfx::COLOR_WHITE,
                       row.status, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        } else {
            Gfx::Print(statusX, y + 40, 22, Gfx::COLOR_WHITE,
                       row.status, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        }
    }

    const char* valueText = row.valueLabel ? row.valueLabel : (row.value ? "On" : "Off");
    const int pillW = Gfx::GetTextWidth(26, valueText) + 24;
    const int pillX = x + w - ROW_PAD - pillW;
    Gfx::DrawRectRounded(pillX, y + (ROW_H - PILL_H) / 2, pillW, PILL_H,
                         PILL_RADIUS, Gfx::COLOR_BARS);
    Gfx::Print(pillX + pillW / 2, y + ROW_H / 2, 26, Gfx::COLOR_WHITE,
               valueText, Gfx::ALIGN_HORIZONTAL | Gfx::ALIGN_VERTICAL);
}

SettingsScreen::SettingsScreen()
    : mSelectedCategory(0)
    , mSelectedRow(0)
    , mFocus(Focus::Sidebar)
    , mShouldClose(false)
    , mSettingsChanged(false)
    , mFullFilesystemAccess(false)
    , mFtpServerEnabled(false)
    , mShowHiddenFiles(false)
    , mDateFormat(DateFormat::DayMonthYear)
    , mKeyboardType(KeyboardType::System)
    , mStartPage(StartPage::FileManager)
    , mTheme(ThemeSetting::Cafe)
    , mVibrationEnabled(true)
    , mSfxEnabled(true)
    , mBgmEnabled(true)
    , mBgmAvailable(false)
    , mBrickWarningEnabled(true)
    , mReturnToFileManager(false)
    , mReturnInstallFailed(false)
    , mDebugLogEnabled(false)
    , mShowFtpResult(false)
    , mFtpModalOption(0)
    , mStickDirX(0)
    , mStickDirY(0)
    , mStickNextMs(0)
    , mPointerValid(false)
    , mPointerX(0)
    , mPointerY(0)
    , mPointerHint(-1)
    , mPointerHintButton(0)
    , mShowUpdateModal(false)
    , mShowReturnRebootModal(false)
    , mUpdateChangelog(false)
    , mUpdateScroll(0)
{
    LoadSettings();
}

void SettingsScreen::LoadSettings() {
    mFullFilesystemAccess = Settings::GetFullFilesystemAccess();
    mFtpServerEnabled = Settings::GetFtpServerEnabled();
    mShowHiddenFiles = Settings::GetShowHiddenFiles();
    mDateFormat = Settings::GetDateFormat();
    mKeyboardType = Settings::GetKeyboardType();
    mStartPage = Settings::GetStartPage();
    mTheme = Settings::GetTheme();
    if (mTheme == ThemeSetting::White) {
        Gfx::SetTheme(Gfx::Theme::White);
    } else if (mTheme == ThemeSetting::Black) {
        Gfx::SetTheme(Gfx::Theme::Black);
    } else {
        Gfx::SetTheme(Gfx::Theme::Cafe);
    }
    mVibrationEnabled = Settings::GetVibrationEnabled();
    mSfxEnabled = Settings::GetSfxEnabled();
    mBgmEnabled = Settings::GetBgmEnabled();
    mBgmAvailable = bgm::available();
    mBrickWarningEnabled = Settings::GetBrickWarningEnabled();
    mReturnToFileManager = Settings::GetReturnToFileManager();
    mDebugLogEnabled = Settings::GetDebugLogEnabled();
    bgm::set_enabled(mBgmEnabled);
}

void SettingsScreen::SaveSettings() {
    Settings::SetFullFilesystemAccess(mFullFilesystemAccess);
    Settings::SetFtpServerEnabled(mFtpServerEnabled);
    Settings::SetShowHiddenFiles(mShowHiddenFiles);
    Settings::SetDateFormat(mDateFormat);
    Settings::SetKeyboardType(mKeyboardType);
    Settings::SetStartPage(mStartPage);
    Settings::SetTheme(mTheme);
    if (mTheme == ThemeSetting::White) {
        Gfx::SetTheme(Gfx::Theme::White);
    } else if (mTheme == ThemeSetting::Black) {
        Gfx::SetTheme(Gfx::Theme::Black);
    } else {
        Gfx::SetTheme(Gfx::Theme::Cafe);
    }
    Settings::SetVibrationEnabled(mVibrationEnabled);
    Settings::SetSfxEnabled(mSfxEnabled);
    Settings::SetBgmEnabled(mBgmEnabled);
    Settings::SetBrickWarningEnabled(mBrickWarningEnabled);
    Settings::SetReturnToFileManager(mReturnToFileManager);
    Settings::SetDebugLogEnabled(mDebugLogEnabled);
    Settings::Save();

    sfx::set_enabled(mSfxEnabled);
    bgm::set_enabled(mBgmEnabled);
    mSettingsChanged = true;
    WHBLogPrintf("Settings saved: full_filesystem_access=%d ftp_server_enabled=%d show_hidden_files=%d date_format=%s keyboard_type=%s sfx=%d",
                 mFullFilesystemAccess, mFtpServerEnabled, mShowHiddenFiles,
                 mDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY",
                 mKeyboardType == KeyboardType::Custom ? "Custom" : "System",
                 mSfxEnabled);
    WHBLogPrintf("Settings saved: vibration_enabled=%d", mVibrationEnabled);
}

void SettingsScreen::ToggleFullFilesystemAccess() {
    mFullFilesystemAccess = !mFullFilesystemAccess;
    WHBLogPrintf("Toggled full filesystem access: %d", mFullFilesystemAccess);
    SaveSettings();
}

void SettingsScreen::ToggleShowHiddenFiles() {
    mShowHiddenFiles = !mShowHiddenFiles;
    WHBLogPrintf("Toggled show hidden files: %d", mShowHiddenFiles);
    SaveSettings();
}

void SettingsScreen::ToggleDateFormat() {
    mDateFormat = (mDateFormat == DateFormat::DayMonthYear)
                      ? DateFormat::MonthDayYear
                      : DateFormat::DayMonthYear;
    WHBLogPrintf("Toggled date format: %s",
                 mDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY");
    SaveSettings();
}

void SettingsScreen::ToggleKeyboardType() {
    mKeyboardType = (mKeyboardType == KeyboardType::System)
                      ? KeyboardType::Custom
                      : KeyboardType::System;
    WHBLogPrintf("Toggled keyboard type: %s",
                 mKeyboardType == KeyboardType::Custom ? "Custom" : "System");
    SaveSettings();
}

void SettingsScreen::CycleStartPage() {
    if (mStartPage == StartPage::FileManager) {
        mStartPage = StartPage::AppStore;
    } else if (mStartPage == StartPage::AppStore) {
        mStartPage = StartPage::Homebrew;
    } else {
        mStartPage = StartPage::FileManager;
    }
    WHBLogPrintf("Changed start page: %d", static_cast<int>(mStartPage));
    SaveSettings();
}

void SettingsScreen::ToggleTheme() {
    if (mTheme == ThemeSetting::Cafe) {
        mTheme = ThemeSetting::Black;
    } else if (mTheme == ThemeSetting::Black) {
        mTheme = ThemeSetting::White;
    } else {
        mTheme = ThemeSetting::Cafe;
    }
    WHBLogPrintf("Changed theme: %s",
                 mTheme == ThemeSetting::White ? "White"
                 : mTheme == ThemeSetting::Black ? "Black" : "Cafe");
    SaveSettings();
}

void SettingsScreen::ToggleVibration() {
    mVibrationEnabled = !mVibrationEnabled;
    WHBLogPrintf("Toggled vibration: %d", mVibrationEnabled);
    SaveSettings();
}

void SettingsScreen::ToggleSfx() {
    mSfxEnabled = !mSfxEnabled;
    WHBLogPrintf("Toggled sound effects: %d", mSfxEnabled);
    SaveSettings();
}

void SettingsScreen::ToggleBgm() {
    mBgmEnabled = !mBgmEnabled;
    WHBLogPrintf("Toggled background music: %d", mBgmEnabled);
    SaveSettings();
}

void SettingsScreen::ToggleBrickWarning() {
    mBrickWarningEnabled = !mBrickWarningEnabled;
    WHBLogPrintf("Toggled brick-risk warnings: %d", mBrickWarningEnabled);
    SaveSettings();
}

void SettingsScreen::ToggleReturnToFileManager() {
    if (!mReturnToFileManager) {
        if (!HomebrewReturn::InstallPlugin()) {
            mReturnInstallFailed = true;
            WHBLogPrintf("[return] cannot enable: no Aroma plugins folder");
            return;
        }
        mReturnInstallFailed = false;
        mReturnToFileManager = true;
        WHBLogPrintf("[return] enabled");
        SaveSettings();
        mShowReturnRebootModal = true;
    } else {
        mReturnToFileManager = false;
        HomebrewReturn::RemovePlugin();
        HomebrewReturn::ResetReturnFiles();
        WHBLogPrintf("[return] disabled");
        SaveSettings();
    }
}

void SettingsScreen::ToggleDebugLogging() {
    mDebugLogEnabled = !mDebugLogEnabled;
    SaveSettings();
    if (mDebugLogEnabled) {
        setFileLoggingEnabled(1);
    } else {
        removeLogFile();
    }
    WHBLogPrintf("Toggled debug logging: %d", mDebugLogEnabled);
}

void SettingsScreen::ToggleFtpServer() {
    if (mFtpServerEnabled) {
        FtpServer::Stop();
        mFtpServerEnabled = false;
        mShowFtpResult = false;
        WHBLogPrintf("FTP server stopped");
        SaveSettings();
    } else {
        if (FtpServer::Start()) {
            mFtpServerEnabled = true;
            mShowFtpResult = true;
            mFtpModalOption = 0;
            mFtpResultIP = FtpServer::GetLocalIP();
            WHBLogPrintf("FTP server started on %s:%d", mFtpResultIP.c_str(), FtpServer::GetPort());
            SaveSettings();
        } else {
            WHBLogPrintf("FTP server failed to start");
        }
    }
}

uint32_t SettingsScreen::PollStickButtons(const Input& input) {
    int dirX = 0;
    int dirY = 0;
    if (std::abs(input.data.leftStickX) > STICK_DEADZONE) {
        dirX = (input.data.leftStickX > 0.0f) ? 1 : -1;
    }
    if (std::abs(input.data.leftStickY) > STICK_DEADZONE) {
        dirY = (input.data.leftStickY > 0.0f) ? 1 : -1;
    }

    if (dirX != 0 && dirY != 0) {
        if (std::abs(input.data.leftStickX) >= std::abs(input.data.leftStickY)) {
            dirY = 0;
        } else {
            dirX = 0;
        }
    }

    if (dirX == 0 && dirY == 0) {
        mStickDirX = 0;
        mStickDirY = 0;
        return 0;
    }

    const uint32_t now = SDL_GetTicks();
    const bool newDirection = (dirX != mStickDirX) || (dirY != mStickDirY);
    if (!newDirection && now < mStickNextMs) {
        return 0;
    }

    mStickDirX = dirX;
    mStickDirY = dirY;
    mStickNextMs = now + (newDirection ? STICK_FIRST_REPEAT_MS : STICK_NEXT_REPEAT_MS);

    uint32_t buttons = 0;
    if (dirY > 0) buttons |= Input::BUTTON_UP;
    if (dirY < 0) buttons |= Input::BUTTON_DOWN;
    if (dirX > 0) buttons |= Input::BUTTON_RIGHT;
    if (dirX < 0) buttons |= Input::BUTTON_LEFT;
    return buttons;
}

int SettingsScreen::RowCountForCategory(int category) const {
    switch (category) {
        case CAT_SYSTEM:  return 4;
        case CAT_DISPLAY: return 2;
        case CAT_NETWORK: return 2;
        case CAT_AUDIO:   return mBgmAvailable ? 2 : 1;
        case CAT_INPUT:   return 2;
        case CAT_DEBUG:   return 1;
        case CAT_STARTUP: return 1;
        default:         return 1;
    }
}

void SettingsScreen::ActivateRow(int category, int row) {
    switch (category) {
        case CAT_SYSTEM:
            if (row == 0)      ToggleFullFilesystemAccess();
            else if (row == 1) ToggleShowHiddenFiles();
            else if (row == 2) ToggleBrickWarning();
            else               ToggleReturnToFileManager();
            break;
        case CAT_NETWORK:
            if (row == 0) ToggleFtpServer();
            else          OpenUpdateModal();
            break;
        case CAT_DISPLAY:
            if (row == 0) ToggleDateFormat();
            else          ToggleTheme();
            break;
        case CAT_INPUT:
            if (row == 0) ToggleKeyboardType();
            else          ToggleVibration();
            break;
        case CAT_AUDIO:
            if (row == 0) ToggleSfx();
            else          ToggleBgm();
            break;
        case CAT_DEBUG:
            ToggleDebugLogging();
            break;
        case CAT_STARTUP:
            CycleStartPage();
            break;
        default:
            break;
    }
}

void SettingsScreen::OpenUpdateModal() {
    const UpdateInfo& info = UpdateChecker::CheckNow();

    mUpdateChangelog = false;
    mUpdateScroll    = 0;
    mUpdateLines.clear();

    std::string line;
    for (char c : info.changelog) {
        if (c == '\n') {
            if (!line.empty()) mUpdateLines.push_back(line);
            line.clear();
        } else {
            line += c;
        }
    }
    if (!line.empty()) mUpdateLines.push_back(line);

    mShowUpdateModal = true;
    WHBLogPrintf("[Update] modal opened: installed=%s latest=%s available=%d entries=%d",
                 UpdateChecker::CurrentVersion().c_str(), info.latestVersion.c_str(),
                 info.available ? 1 : 0, static_cast<int>(mUpdateLines.size()));
}

SettingsScreen::SettingRect SettingsScreen::CategoryRect(int index) {
    return SettingRect{SIDEBAR_X + SIDEBAR_PAD,
                       PANEL_Y + SIDEBAR_TOP + index * (SIDEBAR_ITEM_H + SIDEBAR_ITEM_GAP),
                       SIDEBAR_W - 2 * SIDEBAR_PAD, SIDEBAR_ITEM_H};
}

SettingsScreen::SettingRect SettingsScreen::SettingRowRect(int visibleRow) {
    return SettingRect{CONTENT_X + ROW_INSET,
                       PANEL_Y + CONTENT_HEADER_H + 24 + visibleRow * (ROW_H + ROW_GAP),
                       CONTENT_W - 2 * ROW_INSET, ROW_H};
}

SettingsScreen::SettingRect SettingsScreen::UpdateModalRect() {
    return SettingRect{(static_cast<int>(Gfx::SCREEN_WIDTH) - UPDATE_MODAL_W) / 2,
                       (static_cast<int>(Gfx::SCREEN_HEIGHT) - UPDATE_MODAL_H) / 2,
                       UPDATE_MODAL_W, UPDATE_MODAL_H};
}

SettingsScreen::SettingRect SettingsScreen::UpdateCancelRect() {
    const SettingRect modal = UpdateModalRect();
    return SettingRect{modal.x + modal.w / 2 - 110, modal.y + 470, 220, 64};
}

SettingsScreen::SettingRect SettingsScreen::FtpButtonRect(int index) {
    constexpr int MODAL_W    = 800;
    constexpr int MODAL_H    = 360;
    constexpr int BUTTON_W   = 280;
    constexpr int BUTTON_H   = 60;
    constexpr int BUTTON_GAP = 40;
    constexpr int BUTTON_TOP = 210;

    const int modalX = (Gfx::SCREEN_WIDTH - MODAL_W) / 2;
    const int modalY = (Gfx::SCREEN_HEIGHT - MODAL_H) / 2;
    const int leftX  = modalX + MODAL_W / 2 - BUTTON_W - BUTTON_GAP / 2;
    return SettingRect{(index == 0) ? leftX : leftX + BUTTON_W + BUTTON_GAP,
                       modalY + BUTTON_TOP, BUTTON_W, BUTTON_H};
}

static constexpr const char *BOTTOM_BAR_LEFT_HINT   = "B: Back";
static constexpr const char *BOTTOM_BAR_RIGHT_HINT  = "HOME: Exit";

static constexpr const char *UPDATE_HINT_ACTIONS   = "A: Install  Y: Changelog  B: Close";
static constexpr const char *UPDATE_HINT_CHANGELOG = "Y: Hide Changelog  A: Install  B: Close";
static constexpr const char *UPDATE_HINT_CLOSE     = "B: Close";
static constexpr const char *UPDATE_HINT_CANCEL    = "B: Cancel download";
static constexpr const char *UPDATE_HINT_CLOSE_APP = "A: Close";
static constexpr const char *UPDATE_HINT_RETRY     = "A: Retry  B: Close";
static constexpr const char *FTP_HINT_CONFIRM      = "A: Confirm";
static constexpr const char *REBOOT_HINT            = "X: Reboot  B: Not now";

static uint32_t HintButtonForLabel(const std::string &label) {
    if (label == "Open" || label == "Toggle" ||
        label == "Install" || label == "Close" || label == "Retry" ||
        label == "Confirm") {
        return Input::BUTTON_A;
    }
    if (label == "Changelog" || label == "Hide Changelog") return Input::BUTTON_Y;
    if (label == "Reboot") return Input::BUTTON_X;
    if (label == "Back" || label == "Close" || label == "Cancel download" ||
        label == "Not now") {
        return Input::BUTTON_B;
    }
    return 0;
}

const char* SettingsScreen::BottomBarCenterHint() const {
    return (mFocus == Focus::Sidebar) ? "A: Open" : "A: Toggle";
}

bool SettingsScreen::ApplyCenteredHintTap(Input& input, const char* hint, int centerX, int y,
                                          int iconSize, int textSize) {
    const std::vector<HintBox> hints = CenteredHints(hint, centerX, y, iconSize, textSize);
    for (const HintBox& box : hints) {
        if (!box.Contains(input.data.touchX, input.data.touchY)) {
            continue;
        }
        const uint32_t button = HintButtonForLabel(box.label);
        if (button == 0) {
            return false;
        }
        input.data.buttons_d |= button;
        return true;
    }
    return false;
}

void SettingsScreen::ApplyTouch(Input& input) {
    if (!input.data.touchPressed) {
        return;
    }

    const int tx = input.data.touchX;
    const int ty = input.data.touchY;

    if (mShowReturnRebootModal) {
        const int hintY = (static_cast<int>(Gfx::SCREEN_HEIGHT) - REBOOT_MODAL_H) / 2 +
                          REBOOT_MODAL_H - 34;
        ApplyCenteredHintTap(input, REBOOT_HINT,
                             static_cast<int>(Gfx::SCREEN_WIDTH) / 2, hintY, 26, 20);
        return;
    }

    if (mShowUpdateModal) {
        const InstallState state = UpdateChecker::GetInstallState();
        const SettingRect modal = UpdateModalRect();
        const int hintX = modal.x + modal.w / 2;
        const int hintY = modal.y + modal.h - 34;

        if (state == InstallState::Downloading) {
            if (ApplyCenteredHintTap(input, UPDATE_HINT_CANCEL, hintX, hintY, 26, 20)) {
                return;
            }
            if (UpdateCancelRect().Contains(tx, ty)) {
                UpdateChecker::CancelInstall();
            }
            return;
        }
        if (state == InstallState::Applying) {
            return;
        }
        if (state == InstallState::Done) {
            if (ApplyCenteredHintTap(input, UPDATE_HINT_CLOSE_APP, hintX, hintY, 26, 20)) {
                return;
            }
            return;
        }

        if (state == InstallState::Failed) {
            if (ApplyCenteredHintTap(input, UPDATE_HINT_RETRY, hintX, hintY, 26, 20)) {
                return;
            }
            return;
        }

        const char* hint = !UpdateChecker::Result().available
                               ? UPDATE_HINT_CLOSE
                               : (mUpdateChangelog ? UPDATE_HINT_CHANGELOG
                                                   : UPDATE_HINT_ACTIONS);
        if (ApplyCenteredHintTap(input, hint, hintX, hintY, 26, 20)) {
            return;
        }

        if (UpdateChecker::Result().available && modal.Contains(tx, ty)) {
            mUpdateChangelog = !mUpdateChangelog;
            mUpdateScroll = 0;
        } else {
            mShowUpdateModal = false;
            mUpdateChangelog = false;
        }
        return;
    }

    if (mShowFtpResult) {
        constexpr int FTP_MODAL_H = 360;
        const int hintY = (static_cast<int>(Gfx::SCREEN_HEIGHT) - FTP_MODAL_H) / 2 +
                          FTP_MODAL_H - 30;
        if (ApplyCenteredHintTap(input, FTP_HINT_CONFIRM,
                                 static_cast<int>(Gfx::SCREEN_WIDTH) / 2, hintY, 26, 20)) {
            return;
        }
        for (int i = 0; i < 2; i++) {
            if (FtpButtonRect(i).Contains(tx, ty)) {
                mFtpModalOption = i;
                input.data.buttons_d |= Input::BUTTON_A;
                return;
            }
        }
        return;
    }

    if (ApplyHintTap(input, HintButtonForLabel, BOTTOM_BAR_LEFT_HINT,
                     BottomBarCenterHint(), BOTTOM_BAR_RIGHT_HINT,
                     mPointerHint, mPointerHintButton)) {
        return;
    }

    for (int i = 0; i < kCategoryCount; i++) {
        if (CategoryRect(i).Contains(tx, ty)) {
            if (mSelectedCategory != i) {
                sfx::play(sfx::Id::Move);
            }
            mSelectedCategory = i;
            mSelectedRow = 0;
            mFocus = (RowCountForCategory(i) > 0) ? Focus::Content : Focus::Sidebar;
            return;
        }
    }

    const int rows = RowCountForCategory(mSelectedCategory);
    for (int i = 0; i < rows; i++) {
        if (SettingRowRect(i).Contains(tx, ty)) {
            mFocus = Focus::Content;
            mSelectedRow = i;
            input.data.buttons_d |= Input::BUTTON_A;
            return;
        }
    }
}

void SettingsScreen::ApplyPointer(Input& input) {
    const int previousX = mPointerX;
    const int previousY = mPointerY;

    mPointerValid = input.data.pointerValid;
    mPointerX     = input.data.pointerX;
    mPointerY     = input.data.pointerY;

    if (!input.data.touched) {
        mPointerHint       = -1;
        mPointerHintButton = 0;
    }

    if (!mPointerValid) {
        return;
    }

    if (input.data.touched || input.data.touchPressed) {
        return;
    }

    if (!mShowFtpResult && !mShowUpdateModal && !mShowReturnRebootModal) {
        const std::vector<HintBox> hints = BottomBarHints(BOTTOM_BAR_LEFT_HINT,
                                                          BottomBarCenterHint(),
                                                          BOTTOM_BAR_RIGHT_HINT);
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
    }

    const int dx = mPointerX - previousX;
    const int dy = mPointerY - previousY;
    if (dx > -2 && dx < 2 && dy > -2 && dy < 2) {
        return;
    }

    if (mShowFtpResult) {
        for (int i = 0; i < 2; i++) {
            if (FtpButtonRect(i).Contains(mPointerX, mPointerY)) {
                mFtpModalOption = i;
                return;
            }
        }
        return;
    }

    if (mShowUpdateModal || mShowReturnRebootModal) {
        return;
    }

    for (int i = 0; i < kCategoryCount; i++) {
        if (!CategoryRect(i).Contains(mPointerX, mPointerY)) {
            continue;
        }
        if (mSelectedCategory != i) {
            mSelectedCategory = i;
            mSelectedRow = 0;
        }
        mFocus = Focus::Sidebar;
        return;
    }

    const int rows = RowCountForCategory(mSelectedCategory);
    for (int i = 0; i < rows; i++) {
        if (SettingRowRect(i).Contains(mPointerX, mPointerY)) {
            mFocus = Focus::Content;
            mSelectedRow = i;
            return;
        }
    }
}

static void PrintWrappedText(int x, int y, int size, SDL_Color color,
                             const std::string& text, int maxWidth, int lineHeight,
                             int maxLines) {
    std::string line;
    int lineY = y;
    int lines = 0;

    size_t index = 0;
    while (index < text.size() && lines < maxLines) {
        const size_t end = text.find(' ', index);
        const std::string word =
            text.substr(index, (end == std::string::npos) ? std::string::npos : end - index);
        const std::string candidate = line.empty() ? word : line + " " + word;

        if (!line.empty() && Gfx::GetTextWidth(size, candidate) > maxWidth) {
            Gfx::Print(x, lineY, size, color, line, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
            lineY += lineHeight;
            lines++;
            line = word;
        } else {
            line = candidate;
        }
        index = (end == std::string::npos) ? text.size() : end + 1;
    }

    if (!line.empty() && lines < maxLines) {
        Gfx::Print(x, lineY, size, color, line, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    }
}

static std::string DownloadSizeText(int downloadedKb, int totalKb) {
    char buffer[64];
    if (totalKb > 0) {
        snprintf(buffer, sizeof(buffer), "%.1f / %.1f MB", downloadedKb / 1024.0,
                 totalKb / 1024.0);
    } else {
        snprintf(buffer, sizeof(buffer), "%.1f MB", downloadedKb / 1024.0);
    }
    return std::string(buffer);
}

void SettingsScreen::DrawUpdateModal() {
    const UpdateInfo& info = UpdateChecker::Result();
    const InstallState state = UpdateChecker::GetInstallState();
    const SettingRect modal = UpdateModalRect();

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    Gfx::DrawPanel(modal.x, modal.y, modal.w, modal.h);

    const bool downloading = (state == InstallState::Downloading);
    const bool applying    = (state == InstallState::Applying);

    const char* title = info.available ? "Update Available" : "Up to Date";
    if (!info.available && !info.succeeded) title = "Check Failed";
    if (state == InstallState::Done)        title = "Update Installed";
    else if (state == InstallState::Failed) title = "Update Failed";
    else if (downloading)                   title = "Downloading Update";
    else if (applying)                      title = "Installing Update";

    Gfx::Print(modal.x + modal.w / 2, modal.y + 56, 38, Gfx::COLOR_WHITE, title,
               Gfx::ALIGN_CENTER);

    if (state == InstallState::Failed) {
        PrintWrappedText(modal.x + 80, modal.y + 170, 26, Gfx::COLOR_TEXT,
                         UpdateChecker::InstallMessage(), modal.w - 160, 36, 4);
        DrawCenteredHints(UPDATE_HINT_RETRY, modal.x + modal.w / 2,
                          modal.y + modal.h - 34, 26, 20);
        return;
    }

    if (downloading || applying) {
        Gfx::Print(modal.x + modal.w / 2, modal.y + 150, 30, Gfx::COLOR_WHITE,
                   info.latestVersion, Gfx::ALIGN_CENTER);

        const int percent = applying ? 100 : UpdateChecker::InstallPercent();
        const int barX = modal.x + 100;
        const int barY = modal.y + 300;
        const int barW = modal.w - 200;

        Gfx::DrawRectRounded(barX, barY, barW, 26, 13, Gfx::COLOR_BARS);
        if (percent > 0) {
            Gfx::DrawRectRounded(barX, barY, barW * percent / 100, 26, 13,
                                 Gfx::COLOR_ACCENT);
        }

        Gfx::Print(modal.x + modal.w / 2, barY + 76, 30, Gfx::COLOR_WHITE,
                   std::to_string(percent) + "%", Gfx::ALIGN_CENTER);
        Gfx::Print(modal.x + modal.w / 2, barY + 118, 24, Gfx::COLOR_ALT_TEXT,
                   DownloadSizeText(UpdateChecker::InstallDownloadedKb(),
                                    UpdateChecker::InstallTotalKb()),
                   Gfx::ALIGN_CENTER);

        if (downloading) {
            const SettingRect cancel = UpdateCancelRect();
            Gfx::DrawRectRounded(cancel.x, cancel.y, cancel.w, cancel.h, 12, Gfx::COLOR_BARS);
            Gfx::Print(cancel.x + cancel.w / 2, cancel.y + cancel.h / 2 + 5, 26,
                       Gfx::COLOR_WHITE, "Cancel (B)", Gfx::ALIGN_CENTER);
            DrawCenteredHints(UPDATE_HINT_CANCEL, modal.x + modal.w / 2,
                              modal.y + modal.h - 34, 26, 20);
        } else {
            DrawCenteredHints("Please wait", modal.x + modal.w / 2,
                              modal.y + modal.h - 34, 26, 20);
        }
        return;
    }

    if (state == InstallState::Done) {
        Gfx::Print(modal.x + modal.w / 2, modal.y + 180, 30, Gfx::COLOR_WHITE,
                   UpdateChecker::InstallMessage(), Gfx::ALIGN_CENTER);
        Gfx::Print(modal.x + modal.w / 2, modal.y + 260, 26, Gfx::COLOR_ALT_TEXT,
                   "Press A to close the app", Gfx::ALIGN_CENTER);
        DrawCenteredHints(UPDATE_HINT_CLOSE_APP, modal.x + modal.w / 2,
                          modal.y + modal.h - 34, 26, 20);
        return;
    }

    Gfx::Print(modal.x + modal.w / 2, modal.y + 124, 28, Gfx::COLOR_WHITE,
               "Installed: " + UpdateChecker::CurrentVersion(), Gfx::ALIGN_CENTER);

    if (info.available) {
        Gfx::Print(modal.x + modal.w / 2, modal.y + 168, 32, Gfx::COLOR_WHITE,
                   "Latest release: " + info.latestVersion, Gfx::ALIGN_CENTER);
    }

    if (mUpdateChangelog && info.available) {
        Gfx::Print(modal.x + 70, modal.y + 232, 24, Gfx::COLOR_WHITE,
                   "CHANGELOG  (Up/Down: Scroll)", Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

        const int firstY = modal.y + 274;
        for (int i = 0; i < UPDATE_CHANGELOG_ROWS; i++) {
            const size_t index = static_cast<size_t>(mUpdateScroll + i);
            if (index >= mUpdateLines.size()) {
                break;
            }
            Gfx::Print(modal.x + 70, firstY + i * UPDATE_LINE_H, 24, Gfx::COLOR_TEXT,
                       mUpdateLines[index], Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        }

        const int total = static_cast<int>(mUpdateLines.size());
        const int maxScroll = std::max(0, total - UPDATE_CHANGELOG_ROWS);
        if (maxScroll > 0) {
            const int trackX = modal.x + modal.w - 56;
            const int trackH = UPDATE_CHANGELOG_ROWS * UPDATE_LINE_H;
            Gfx::DrawRectRounded(trackX, firstY, 10, trackH, 5, Gfx::COLOR_BARS);

            const int thumbH = std::max(24, trackH * UPDATE_CHANGELOG_ROWS / total);
            const int thumbY = firstY + (trackH - thumbH) * mUpdateScroll / maxScroll;
            Gfx::DrawRectRounded(trackX, thumbY, 10, thumbH, 5, Gfx::COLOR_ACCENT);
        }
    } else {
        const char* line = info.available ? "Press A to install, Y for the changelog"
                         : info.succeeded ? "You are running the newest release"
                                          : "Could not reach GitHub - check the internet connection";
        Gfx::Print(modal.x + modal.w / 2, modal.y + 330, 26, Gfx::COLOR_WHITE, line,
                   Gfx::ALIGN_CENTER);
    }

    const char* hint = UPDATE_HINT_CLOSE;
    if (info.available) {
        hint = mUpdateChangelog ? UPDATE_HINT_CHANGELOG : UPDATE_HINT_ACTIONS;
    }
    DrawCenteredHints(hint, modal.x + modal.w / 2, modal.y + modal.h - 34, 26, 20);
}

void SettingsScreen::DrawReturnRebootModal() {
    const int modalX = (static_cast<int>(Gfx::SCREEN_WIDTH) - REBOOT_MODAL_W) / 2;
    const int modalY = (static_cast<int>(Gfx::SCREEN_HEIGHT) - REBOOT_MODAL_H) / 2;

    Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
    Gfx::DrawPanel(modalX, modalY, REBOOT_MODAL_W, REBOOT_MODAL_H);

    Gfx::Print(modalX + REBOOT_MODAL_W / 2, modalY + 58, 36, Gfx::COLOR_WHITE,
               "Reboot Required", Gfx::ALIGN_CENTER);
    Gfx::Print(modalX + REBOOT_MODAL_W / 2, modalY + 140, 28, Gfx::COLOR_TEXT,
               "A reboot is required for this to work.", Gfx::ALIGN_CENTER);
    Gfx::Print(modalX + REBOOT_MODAL_W / 2, modalY + 188, 28, Gfx::COLOR_TEXT,
               "Would you like to reboot now?", Gfx::ALIGN_CENTER);
    DrawCenteredHints(REBOOT_HINT, modalX + REBOOT_MODAL_W / 2,
                      modalY + REBOOT_MODAL_H - 34, 26, 20);
}

void SettingsScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BACKGROUND);

    if (mShowReturnRebootModal) {
        DrawReturnRebootModal();
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    if (mShowUpdateModal) {
        DrawUpdateModal();
        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    if (mShowFtpResult) {
        int modalWidth = 800;
        int modalHeight = 360;
        int modalX = (Gfx::SCREEN_WIDTH - modalWidth) / 2;
        int modalY = (Gfx::SCREEN_HEIGHT - modalHeight) / 2;

        Gfx::DrawRectFilled(0, 0, Gfx::SCREEN_WIDTH, Gfx::SCREEN_HEIGHT, SDL_Color{0, 0, 0, 180});
        Gfx::DrawPanel(modalX, modalY, modalWidth, modalHeight);

        Gfx::Print(modalX + modalWidth / 2, modalY + 50, 28, Gfx::COLOR_WHITE,
                   "FTP Server Running", Gfx::ALIGN_CENTER);

        std::string ipText = "IP: " + mFtpResultIP + " : Port: " + std::to_string(FtpServer::GetPort());
        Gfx::Print(modalX + modalWidth / 2, modalY + 120, 30, Gfx::COLOR_WHITE,
                   ipText, Gfx::ALIGN_CENTER);

        const SettingRect bgButton   = FtpButtonRect(0);
        const SettingRect stopButton = FtpButtonRect(1);

        SDL_Color bgColor = (mFtpModalOption == 0) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS;
        SDL_Color stopColor = (mFtpModalOption == 1) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS;

        Gfx::DrawRectFilled(bgButton.x, bgButton.y, bgButton.w, bgButton.h, bgColor);
        if (mFtpModalOption == 0) {
            Gfx::DrawHighlightOutline(bgButton.x, bgButton.y, bgButton.w, bgButton.h, 0, 3,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        Gfx::Print(bgButton.x + bgButton.w / 2, bgButton.y + bgButton.h / 2 + 5, 26,
                   Gfx::COLOR_WHITE, "Background (A)", Gfx::ALIGN_CENTER);

        Gfx::DrawRectFilled(stopButton.x, stopButton.y, stopButton.w, stopButton.h, stopColor);
        if (mFtpModalOption == 1) {
            Gfx::DrawHighlightOutline(stopButton.x, stopButton.y, stopButton.w, stopButton.h, 0, 3,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        Gfx::Print(stopButton.x + stopButton.w / 2, stopButton.y + stopButton.h / 2 + 5, 26,
                   Gfx::COLOR_WHITE, "Stop (B)", Gfx::ALIGN_CENTER);

        DrawCenteredHints(FTP_HINT_CONFIRM, modalX + modalWidth / 2,
                          modalY + modalHeight - 30, 26, 20);

        if (mPointerValid) {
            Gfx::DrawPointerCursor(mPointerX, mPointerY);
        }
        return;
    }

    DrawTopBar("Settings");
    
    Gfx::Print(sTopBarClockLeft - 30, 40, 26, Gfx::COLOR_TEXT,
               UpdateChecker::CurrentVersion(), Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);

    const int sideX = SIDEBAR_X;
    const int sideY = PANEL_Y;
    const int sideW = SIDEBAR_W;
    const int sideH = PANEL_H;

    Gfx::DrawRectFilled(sideX + 4, sideY + 4, sideW, sideH, SDL_Color{0x00, 0x00, 0x00, 0x30});
    Gfx::DrawPanel(sideX, sideY, sideW, sideH, PANEL_RADIUS);

    Gfx::Print(sideX + SIDEBAR_PAD + 8, sideY + 42, 22, Gfx::COLOR_ALT_TEXT,
               "CATEGORIES", Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    for (int i = 0; i < kCategoryCount; i++) {
        const bool active = (i == mSelectedCategory);
        const bool focused = active && (mFocus == Focus::Sidebar);
        const SettingRect item = CategoryRect(i);

        Gfx::DrawRectRounded(item.x, item.y, item.w, item.h, ROW_RADIUS,
                             active ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_ALT_BACKGROUND);

        if (focused) {
            Gfx::DrawHighlightOutline(item.x, item.y, item.w, item.h, ROW_RADIUS, 3,
                                      Gfx::COLOR_HIGHLIGHTED);
        }
        if (active) {
            Gfx::DrawRectFilled(item.x + 4, item.y, 6, item.h, Gfx::COLOR_ACCENT);
        }

        Gfx::Print(item.x + 30, item.y + 34, 28,
                   active ? Gfx::COLOR_TEXT : Gfx::COLOR_ALT_TEXT,
                   kCategories[i].name, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(item.x + 30, item.y + 62, 18,
                   active ? Gfx::COLOR_ALT_TEXT : Gfx::COLOR_HIDDEN,
                   kCategories[i].subtitle, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    }

    const bool ftpRunning = FtpServer::IsRunning();
    const char* startPageValue = (mStartPage == StartPage::AppStore) ? "App Store"
                               : (mStartPage == StartPage::Homebrew) ? "Homebrew"
                                                                    : "File Manager";
    const SettingRow rows[] = {
        { CAT_SYSTEM,  "Full Wii U Filesystem Access", "Access all system storage",
          mFullFilesystemAccess, "", nullptr },
        { CAT_SYSTEM,  "Show Hidden Files", "Show hidden files/folders",
          mShowHiddenFiles, "", nullptr },
        { CAT_SYSTEM,  "Brick-Risk Warnings", "Ask twice before deleting from system storage",
          mBrickWarningEnabled, "", nullptr },
        { CAT_SYSTEM,  "Return to Cafe-Xplorer",
          (mReturnInstallFailed && !mReturnToFileManager)
              ? "Needs an Aroma environment with a plugins folder"
              : "Open Cafe-Xplorer again when a homebrew app closes",
          mReturnToFileManager, "", nullptr },
        { CAT_NETWORK, "FTP Server",
          ftpRunning ? "FTP active - toggle OFF to stop"
                     : "Start FTP server on port " + std::to_string(FtpServer::GetPort()),
          mFtpServerEnabled,
          ftpRunning ? "Running..." : "", nullptr },
        { CAT_NETWORK, "Check for Updates",
          UpdateChecker::Result().available ? "A newer version is on GitHub"
                                            : "Check for updates",
          false, UpdateChecker::Result().available ? "UPDATE" : "",
          UpdateChecker::CurrentVersion().c_str(), UpdateChecker::Result().available },
        { CAT_DISPLAY, "Date Format", "Order of day and month in dates",
          mDateFormat == DateFormat::DayMonthYear, "",
          mDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY" },
        { CAT_DISPLAY, "Theme", "Color style of the app",
          mTheme != ThemeSetting::Cafe, "",
          mTheme == ThemeSetting::White ? "White"
          : mTheme == ThemeSetting::Black ? "Black" : "Cafe" },
        { CAT_INPUT,   "Keyboard", "Change On-screen keyboard",
          mKeyboardType == KeyboardType::Custom, "",
          mKeyboardType == KeyboardType::Custom ? "Custom" : "System" },
        { CAT_INPUT,   "Vibration", "Vibrate the GamePad on keyboard touch",
          mVibrationEnabled, "", nullptr },
        { CAT_AUDIO,   "Sound Effects", "Blips for moving and selecting",
          mSfxEnabled, "", nullptr },
        { CAT_AUDIO,   "Background Music", "Loop backgroundmusic.mp3 from the app folder",
          mBgmEnabled, "", nullptr },
        { CAT_DEBUG,   "Enable Logging", "Write logs to Cafe-Xplorer.log in the app folder",
          mDebugLogEnabled, "", nullptr },
        { CAT_STARTUP, "Start Page", "Page shown when Cafe-Xplorer opens",
          false, "", startPageValue },
    };
    const int rowCount = static_cast<int>(sizeof(rows) / sizeof(rows[0]));

    const int contentX = CONTENT_X;
    const int contentY = PANEL_Y;
    const int contentW = CONTENT_W;
    const int contentH = PANEL_H;

    Gfx::DrawRectFilled(contentX + 4, contentY + 4, contentW, contentH, SDL_Color{0x00, 0x00, 0x00, 0x30});
    Gfx::DrawPanel(contentX, contentY, contentW, contentH, PANEL_RADIUS);

    Gfx::Print(contentX + CONTENT_PAD, contentY + 58, 36, Gfx::COLOR_TEXT,
               kCategories[mSelectedCategory].name, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    Gfx::Print(contentX + CONTENT_PAD, contentY + 92, 20, Gfx::COLOR_ALT_TEXT,
               kCategories[mSelectedCategory].subtitle, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    Gfx::DrawRectFilled(contentX + CONTENT_PAD, contentY + CONTENT_HEADER_H,
                        contentW - 2 * CONTENT_PAD, 2, Gfx::COLOR_ALT_BACKGROUND);

    int visibleRow = 0;
    for (int i = 0; i < rowCount; i++) {
        if (rows[i].category != mSelectedCategory) continue;

        const bool selected = (mFocus == Focus::Content) && (visibleRow == mSelectedRow);
        const SettingRect row = SettingRowRect(visibleRow);
        DrawSettingRow(row.x, row.y, row.w, rows[i], selected);
        visibleRow++;
    }

    DrawBottomBar(BOTTOM_BAR_LEFT_HINT, BottomBarCenterHint(), BOTTOM_BAR_RIGHT_HINT,
                  mPointerHint, nullptr, true);

    if (mPointerValid) {
        Gfx::DrawPointerCursor(mPointerX, mPointerY);
    }
}

bool SettingsScreen::Update(Input& input) {
    ApplyTouch(input);
    ApplyPointer(input);
    
    ApplyHintPress(input, mPointerHintButton);

    const uint32_t pressed = input.data.buttons_d | PollStickButtons(input);

    if (mShowReturnRebootModal) {
        if (pressed & Input::BUTTON_X) {
            sfx::play(sfx::Id::Select);
            WHBLogPrintf("[return] reboot requested");
            mShowReturnRebootModal = false;
            OSLaunchTitlel(OS_TITLE_ID_REBOOT, 0);
            mShouldClose = true;
            return true;
        }
        if (pressed & Input::BUTTON_B) {
            sfx::play(sfx::Id::Back);
            mShowReturnRebootModal = false;
        }
        return true;
    }

    if (mShowUpdateModal) {
        const InstallState state = UpdateChecker::GetInstallState();

        if (state == InstallState::Downloading) {
            if (pressed & Input::BUTTON_B) {
                UpdateChecker::CancelInstall();
            }
            return true;
        }
        if (state == InstallState::Applying) {
            return true;
        }
        if (state == InstallState::Done) {
            if (pressed & Input::BUTTON_A) {
                UpdateChecker::RequestExit();
            }
            return true;
        }

        if (UpdateChecker::Result().available && (pressed & Input::BUTTON_A)) {
            sfx::play(sfx::Id::Select);
            UpdateChecker::StartInstall();
            return true;
        }

        if ((pressed & Input::BUTTON_Y) && UpdateChecker::Result().available) {
            sfx::play(mUpdateChangelog ? sfx::Id::Back : sfx::Id::Select);
            mUpdateChangelog = !mUpdateChangelog;
            mUpdateScroll = 0;
        }

        if (mUpdateChangelog) {
            const int maxScroll = std::max(0, static_cast<int>(mUpdateLines.size()) -
                                                  UPDATE_CHANGELOG_ROWS);
            if (pressed & Input::BUTTON_DOWN) {
                sfx::play(sfx::Id::Move);
                mUpdateScroll = std::min(maxScroll, mUpdateScroll + 1);
            }
            if (pressed & Input::BUTTON_UP) {
                sfx::play(sfx::Id::Move);
                mUpdateScroll = std::max(0, mUpdateScroll - 1);
            }
        }

        if (pressed & Input::BUTTON_B) {
            sfx::play(sfx::Id::Back);
            if (mUpdateChangelog) {
                mUpdateChangelog = false;
                mUpdateScroll = 0;
            } else {
                mShowUpdateModal = false;
            }
        }
        return true;
    }

    if (mShowFtpResult) {
        if ((pressed & Input::BUTTON_LEFT) && mFtpModalOption != 0) {
            sfx::play(sfx::Id::Move);
            mFtpModalOption = 0;
        }
        if ((pressed & Input::BUTTON_RIGHT) && mFtpModalOption != 1) {
            sfx::play(sfx::Id::Move);
            mFtpModalOption = 1;
        }
        if (pressed & Input::BUTTON_A) {
            sfx::play(sfx::Id::Select);
            if (mFtpModalOption == 0) {
                mShowFtpResult = false;
                mShouldClose = true;
            } else {
                FtpServer::Stop();
                mFtpServerEnabled = false;
                mShowFtpResult = false;
                SaveSettings();
                mShouldClose = true;
            }
        }
        return true;
    }

    if (pressed & Input::BUTTON_B) {
        sfx::play(sfx::Id::Back);
        mShouldClose = true;
        return true;
    }

    if (mFocus == Focus::Sidebar) {
        if (pressed & Input::BUTTON_DOWN) {
            sfx::play(sfx::Id::Move);
            mSelectedCategory = (mSelectedCategory + 1) % kCategoryCount;
            mSelectedRow = 0;
        }
        if (pressed & Input::BUTTON_UP) {
            sfx::play(sfx::Id::Move);
            mSelectedCategory = (mSelectedCategory - 1 + kCategoryCount) % kCategoryCount;
            mSelectedRow = 0;
        }
        if (pressed & (Input::BUTTON_RIGHT | Input::BUTTON_A)) {
            if (RowCountForCategory(mSelectedCategory) > 0) {
                sfx::play(sfx::Id::Move);
                mFocus = Focus::Content;
                mSelectedRow = 0;
            }
        }
    } else {
        const int rows = RowCountForCategory(mSelectedCategory);
        if (rows > 0) {
            if (pressed & Input::BUTTON_DOWN) {
                sfx::play(sfx::Id::Move);
                mSelectedRow = (mSelectedRow + 1) % rows;
            }
            if (pressed & Input::BUTTON_UP) {
                sfx::play(sfx::Id::Move);
                mSelectedRow = (mSelectedRow - 1 + rows) % rows;
            }
        }
        if (pressed & (Input::BUTTON_LEFT | Input::BUTTON_L)) {
            sfx::play(sfx::Id::Move);
            mFocus = Focus::Sidebar;
        }
        if (pressed & Input::BUTTON_A) {
            sfx::play(sfx::Id::Select);
            ActivateRow(mSelectedCategory, mSelectedRow);
        }
    }

    return true;
}
