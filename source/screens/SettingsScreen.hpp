#pragma once
#include "Screen.hpp"
#include "../input/Input.h"
#include "../utils/config/Settings.hpp"
#include <string>
#include <vector>

class SettingsScreen : public Screen {
public:
    SettingsScreen();
    ~SettingsScreen() override = default;
    
    void Draw() override;
    bool Update(Input& input) override;
    
    bool ShouldClose() const { return mShouldClose; }
    bool SettingsChanged() const { return mSettingsChanged; }
    
private:
    enum class Focus {
        Sidebar,
        Content,
    };

    int mSelectedCategory;
    int mSelectedRow;
    Focus mFocus;
    bool mShouldClose;
    bool mSettingsChanged;
    bool mFullFilesystemAccess;
    bool mFtpServerEnabled;
    bool mShowHiddenFiles;
    DateFormat mDateFormat;
    KeyboardType mKeyboardType;
    StartPage mStartPage;
    ThemeSetting mTheme;
    bool mVibrationEnabled;
    bool mSfxEnabled;
    bool mBgmEnabled;
    bool mBgmAvailable;
    bool mBrickWarningEnabled;
    bool mReturnToFileManager;
    bool mReturnInstallFailed;
    bool mDebugLogEnabled;
    bool mShowFtpResult;
    int mFtpModalOption;
    std::string mFtpResultIP;
    int mStickDirX;
    int mStickDirY;
    uint32_t mStickNextMs;
    bool mPointerValid;
    int  mPointerX;
    int  mPointerY;
    int  mPointerHint;
    uint32_t mPointerHintButton;

    bool mShowUpdateModal;
    bool mShowReturnRebootModal;
    bool mUpdateChangelog;
    int  mUpdateScroll;
    std::vector<std::string> mUpdateLines;
    
    const char* BottomBarCenterHint() const;
    bool ApplyCenteredHintTap(Input& input, const char* hint, int centerX, int y,
                              int iconSize, int textSize);
    uint32_t PollStickButtons(const Input& input);
    int RowCountForCategory(int category) const;
    void ActivateRow(int category, int row);
    void ApplyTouch(Input& input);
    void ApplyPointer(Input& input);
    void OpenUpdateModal();
    void DrawUpdateModal();
    void DrawReturnRebootModal();

    struct SettingRect {
        int x;
        int y;
        int w;
        int h;

        bool Contains(int px, int py) const {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };
    static SettingRect CategoryRect(int index);
    static SettingRect SettingRowRect(int visibleRow);
    static SettingRect FtpButtonRect(int index);
    static SettingRect UpdateModalRect();
    static SettingRect UpdateCancelRect();

    void ToggleFullFilesystemAccess();
    void ToggleFtpServer();
    void ToggleShowHiddenFiles();
    void ToggleDateFormat();
    void ToggleKeyboardType();
    void CycleStartPage();
    void ToggleTheme();
    void ToggleVibration();
    void ToggleSfx();
    void ToggleBgm();
    void ToggleBrickWarning();
    void ToggleReturnToFileManager();
    void ToggleDebugLogging();
    void SaveSettings();
    void LoadSettings();
};
