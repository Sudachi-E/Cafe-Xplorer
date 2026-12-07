#include "SettingsScreen.hpp"
#include "../Gfx.hpp"
#include "../audio/Bgm.hpp"
#include "../audio/Sfx.hpp"
#include "../utils/Settings.hpp"
#include "../utils/FtpServer.hpp"
#include <whb/log.h>
#include <cmath>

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
static constexpr int CONTENT_HEADER_H = 96;
static constexpr int ROW_H            = 124;
static constexpr int ROW_GAP          = 18;
static constexpr int ROW_INSET        = 40;
static constexpr int ROW_PAD          = 32;
static constexpr int ROW_RADIUS       = 12;
static constexpr int PILL_H           = 36;
static constexpr int PILL_RADIUS      = 10;

static constexpr float    STICK_DEADZONE        = 0.45f;
static constexpr uint32_t STICK_FIRST_REPEAT_MS = 320;
static constexpr uint32_t STICK_NEXT_REPEAT_MS  = 110;

static constexpr int CAT_SYSTEM  = 0;
static constexpr int CAT_NETWORK = 1;
static constexpr int CAT_DISPLAY = 2;
static constexpr int CAT_INPUT   = 3;
static constexpr int CAT_AUDIO   = 4;

struct CategoryInfo {
    const char* name;
    const char* subtitle;
};

static const CategoryInfo kCategories[] = {
    { "System",  "Storage & files" },
    { "Network", "FTP server"      },
    { "Display", "Date & time"     },
    { "Input",   "Keyboard"        },
    { "Audio",   "Sound & music"   },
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
};

static void DrawSettingRow(int x, int y, int w, const SettingRow& row, bool selected) {
    const SDL_Color rowBg = selected ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BACKGROUND;
    Gfx::DrawRectFilled(x + 3, y + 3, w, ROW_H, SDL_Color{0x00, 0x00, 0x00, 0x28});
    Gfx::DrawRectRounded(x, y, w, ROW_H, ROW_RADIUS, rowBg);

    if (selected) {
        const float pulse = std::sin(static_cast<float>(SDL_GetTicks()) / 300.0f) * 0.3f + 0.7f;
        const uint8_t alpha = static_cast<uint8_t>(180.0f * pulse + 75.0f);
        const SDL_Color accent = Gfx::COLOR_ACCENT;
        Gfx::DrawRoundedOutline(x, y, w, ROW_H, ROW_RADIUS,
                                SDL_Color{accent.r, accent.g, accent.b, alpha}, 3, rowBg);
        Gfx::DrawRectFilled(x + 4, y, 6, ROW_H, Gfx::COLOR_ACCENT);
    }

    Gfx::Print(x + ROW_PAD, y + 40, 30, Gfx::COLOR_TEXT,
               row.label, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    Gfx::Print(x + ROW_PAD, y + 78, 20, Gfx::COLOR_ALT_TEXT,
               row.description, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    if (!row.status.empty()) {
        const int statusX = x + ROW_PAD + Gfx::GetTextWidth(30, row.label) + 20;
        Gfx::Print(statusX, y + 40, 22, Gfx::COLOR_WHITE,
                   row.status, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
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
    , mSfxEnabled(true)
    , mBgmEnabled(true)
    , mBgmAvailable(false)
    , mBrickWarningEnabled(true)
    , mShowFtpResult(false)
    , mFtpModalOption(0)
    , mStickDirX(0)
    , mStickDirY(0)
    , mStickNextMs(0)
{
    LoadSettings();
}

void SettingsScreen::LoadSettings() {
    mFullFilesystemAccess = Settings::GetFullFilesystemAccess();
    mFtpServerEnabled = Settings::GetFtpServerEnabled();
    mShowHiddenFiles = Settings::GetShowHiddenFiles();
    mDateFormat = Settings::GetDateFormat();
    mKeyboardType = Settings::GetKeyboardType();
    mSfxEnabled = Settings::GetSfxEnabled();
    mBgmEnabled = Settings::GetBgmEnabled();
    mBgmAvailable = bgm::available();
    mBrickWarningEnabled = Settings::GetBrickWarningEnabled();
    bgm::set_enabled(mBgmEnabled);
}

void SettingsScreen::SaveSettings() {
    Settings::SetFullFilesystemAccess(mFullFilesystemAccess);
    Settings::SetFtpServerEnabled(mFtpServerEnabled);
    Settings::SetShowHiddenFiles(mShowHiddenFiles);
    Settings::SetDateFormat(mDateFormat);
    Settings::SetKeyboardType(mKeyboardType);
    Settings::SetSfxEnabled(mSfxEnabled);
    Settings::SetBgmEnabled(mBgmEnabled);
    Settings::SetBrickWarningEnabled(mBrickWarningEnabled);
    Settings::Save();

    sfx::set_enabled(mSfxEnabled);
    bgm::set_enabled(mBgmEnabled);
    mSettingsChanged = true;
    WHBLogPrintf("Settings saved: full_filesystem_access=%d ftp_server_enabled=%d show_hidden_files=%d date_format=%s keyboard_type=%s sfx=%d",
                 mFullFilesystemAccess, mFtpServerEnabled, mShowHiddenFiles,
                 mDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY",
                 mKeyboardType == KeyboardType::Custom ? "Custom" : "System",
                 mSfxEnabled);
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
        case CAT_SYSTEM: return 3;
        case CAT_AUDIO:  return mBgmAvailable ? 2 : 1;
        default:         return 1;
    }
}

void SettingsScreen::ActivateRow(int category, int row) {
    switch (category) {
        case CAT_SYSTEM:
            if (row == 0)      ToggleFullFilesystemAccess();
            else if (row == 1) ToggleShowHiddenFiles();
            else               ToggleBrickWarning();
            break;
        case CAT_NETWORK:
            ToggleFtpServer();
            break;
        case CAT_DISPLAY:
            ToggleDateFormat();
            break;
        case CAT_INPUT:
            ToggleKeyboardType();
            break;
        case CAT_AUDIO:
            if (row == 0) ToggleSfx();
            else          ToggleBgm();
            break;
        default:
            break;
    }
}

void SettingsScreen::Draw() {
    Gfx::Clear(Gfx::COLOR_BACKGROUND);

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

        int buttonY = modalY + 210;
        int buttonWidth = 280;
        int buttonHeight = 60;
        int buttonSpacing = 40;
        int bgX = modalX + (modalWidth / 2) - buttonWidth - (buttonSpacing / 2);
        int stopX = modalX + (modalWidth / 2) + (buttonSpacing / 2);

        SDL_Color bgColor = (mFtpModalOption == 0) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS;
        SDL_Color stopColor = (mFtpModalOption == 1) ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_BARS;

        Gfx::DrawRectFilled(bgX, buttonY, buttonWidth, buttonHeight, bgColor);
        Gfx::Print(bgX + buttonWidth / 2, buttonY + buttonHeight / 2 + 5, 26,
                   Gfx::COLOR_WHITE, "Background (A)", Gfx::ALIGN_CENTER);

        Gfx::DrawRectFilled(stopX, buttonY, buttonWidth, buttonHeight, stopColor);
        Gfx::Print(stopX + buttonWidth / 2, buttonY + buttonHeight / 2 + 5, 26,
                   Gfx::COLOR_WHITE, "Stop (B)", Gfx::ALIGN_CENTER);

        DrawCenteredHints("A: Confirm", modalX + modalWidth / 2,
                          modalY + modalHeight - 30, 26, 20);
        return;
    }

    DrawTopBar("Settings");
    Gfx::Print(sTopBarClockLeft - 30, 40, 26, Gfx::COLOR_TEXT, "v3.0", Gfx::ALIGN_RIGHT | Gfx::ALIGN_VERTICAL);

    const int sideX = SIDEBAR_X;
    const int sideY = PANEL_Y;
    const int sideW = SIDEBAR_W;
    const int sideH = PANEL_H;

    Gfx::DrawRectFilled(sideX + 4, sideY + 4, sideW, sideH, SDL_Color{0x00, 0x00, 0x00, 0x30});
    Gfx::DrawPanel(sideX, sideY, sideW, sideH, PANEL_RADIUS);

    Gfx::Print(sideX + SIDEBAR_PAD + 8, sideY + 42, 22, Gfx::COLOR_ALT_TEXT,
               "CATEGORIES", Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);

    const int itemX = sideX + SIDEBAR_PAD;
    const int itemW = sideW - 2 * SIDEBAR_PAD;

    for (int i = 0; i < kCategoryCount; i++) {
        const bool active = (i == mSelectedCategory);
        const bool focused = active && (mFocus == Focus::Sidebar);
        const int itemY = sideY + SIDEBAR_TOP + i * (SIDEBAR_ITEM_H + SIDEBAR_ITEM_GAP);

        Gfx::DrawRectRounded(itemX, itemY, itemW, SIDEBAR_ITEM_H, ROW_RADIUS,
                             active ? Gfx::COLOR_HIGHLIGHTED : Gfx::COLOR_ALT_BACKGROUND);

        if (focused) {
            const float pulse = std::sin(static_cast<float>(SDL_GetTicks()) / 300.0f) * 0.3f + 0.7f;
            const uint8_t alpha = static_cast<uint8_t>(180.0f * pulse + 75.0f);
            const SDL_Color accent = Gfx::COLOR_ACCENT;
            Gfx::DrawRoundedOutline(itemX, itemY, itemW, SIDEBAR_ITEM_H, ROW_RADIUS,
                                    SDL_Color{accent.r, accent.g, accent.b, alpha}, 3,
                                    Gfx::COLOR_HIGHLIGHTED);
        }
        if (active) {
            Gfx::DrawRectFilled(itemX + 4, itemY, 6, SIDEBAR_ITEM_H, Gfx::COLOR_ACCENT);
        }

        Gfx::Print(itemX + 30, itemY + 34, 28,
                   active ? Gfx::COLOR_TEXT : Gfx::COLOR_ALT_TEXT,
                   kCategories[i].name, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
        Gfx::Print(itemX + 30, itemY + 62, 18,
                   active ? Gfx::COLOR_ALT_TEXT : Gfx::COLOR_HIDDEN,
                   kCategories[i].subtitle, Gfx::ALIGN_LEFT | Gfx::ALIGN_VERTICAL);
    }

    const bool ftpRunning = FtpServer::IsRunning();
    const SettingRow rows[] = {
        { CAT_SYSTEM,  "Full Wii U Filesystem Access", "Access all system storage",
          mFullFilesystemAccess, "", nullptr },
        { CAT_SYSTEM,  "Show Hidden Files", "Show hidden files/folders",
          mShowHiddenFiles, "", nullptr },
        { CAT_SYSTEM,  "Brick-Risk Warnings", "Ask twice before deleting from system storage",
          mBrickWarningEnabled, "", nullptr },
        { CAT_NETWORK, "FTP Server",
          ftpRunning ? "FTP active - toggle OFF to stop"
                     : "Start FTP server on port " + std::to_string(FtpServer::GetPort()),
          mFtpServerEnabled,
          ftpRunning ? "Running..." : "", nullptr },
        { CAT_DISPLAY, "Date Format", "Order of day and month in dates",
          mDateFormat == DateFormat::DayMonthYear, "",
          mDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY" },
        { CAT_INPUT,   "Keyboard", "Change On-screen keyboard",
          mKeyboardType == KeyboardType::Custom, "",
          mKeyboardType == KeyboardType::Custom ? "Custom" : "System" },
        { CAT_AUDIO,   "Sound Effects", "Blips for moving and selecting",
          mSfxEnabled, "", nullptr },
        { CAT_AUDIO,   "Background Music", "Loop backgroundmusic.mp3 from the app folder",
          mBgmEnabled, "", nullptr },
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
                        contentW - 2 * CONTENT_PAD, 2, SDL_Color{0xc9, 0x9a, 0x6a, 0xff});

    const int rowX = contentX + ROW_INSET;
    const int rowW = contentW - 2 * ROW_INSET;
    const int firstRowY = contentY + CONTENT_HEADER_H + 24;

    int visibleRow = 0;
    for (int i = 0; i < rowCount; i++) {
        if (rows[i].category != mSelectedCategory) continue;

        const bool selected = (mFocus == Focus::Content) && (visibleRow == mSelectedRow);
        const int rowY = firstRowY + visibleRow * (ROW_H + ROW_GAP);
        DrawSettingRow(rowX, rowY, rowW, rows[i], selected);
        visibleRow++;
    }

    const char* hint = (mFocus == Focus::Sidebar)
                           ? "A: Open  B: Back"
                           : "A: Toggle  L: Categories  B: Back";
    DrawCenteredHints(hint, contentX + contentW / 2,
                      PANEL_Y + PANEL_H - 44, 26, 22);

    DrawBottomBar(nullptr, nullptr, "HOME: Exit");
}

bool SettingsScreen::Update(Input& input) {
    const uint32_t pressed = input.data.buttons_d | PollStickButtons(input);

    if (mShowFtpResult) {
        if (pressed & Input::BUTTON_LEFT) {
            mFtpModalOption = 0;
        }
        if (pressed & Input::BUTTON_RIGHT) {
            mFtpModalOption = 1;
        }
        if (pressed & Input::BUTTON_A) {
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
        mShouldClose = true;
        return true;
    }

    if (mFocus == Focus::Sidebar) {
        if (pressed & Input::BUTTON_DOWN) {
            mSelectedCategory = (mSelectedCategory + 1) % kCategoryCount;
            mSelectedRow = 0;
        }
        if (pressed & Input::BUTTON_UP) {
            mSelectedCategory = (mSelectedCategory - 1 + kCategoryCount) % kCategoryCount;
            mSelectedRow = 0;
        }
        if (pressed & (Input::BUTTON_RIGHT | Input::BUTTON_A)) {
            if (RowCountForCategory(mSelectedCategory) > 0) {
                mFocus = Focus::Content;
                mSelectedRow = 0;
            }
        }
    } else {
        const int rows = RowCountForCategory(mSelectedCategory);
        if (rows > 0) {
            if (pressed & Input::BUTTON_DOWN) {
                mSelectedRow = (mSelectedRow + 1) % rows;
            }
            if (pressed & Input::BUTTON_UP) {
                mSelectedRow = (mSelectedRow - 1 + rows) % rows;
            }
        }
        if (pressed & (Input::BUTTON_LEFT | Input::BUTTON_L)) {
            mFocus = Focus::Sidebar;
        }
        if (pressed & Input::BUTTON_A) {
            ActivateRow(mSelectedCategory, mSelectedRow);
        }
    }

    return true;
}
