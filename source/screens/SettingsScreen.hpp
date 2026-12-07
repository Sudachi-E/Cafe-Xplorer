#pragma once
#include "Screen.hpp"
#include "../input/Input.h"
#include "../utils/Settings.hpp"
#include <string>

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
    bool mSfxEnabled;
    bool mBgmEnabled;
    bool mBgmAvailable;
    bool mBrickWarningEnabled;
    bool mShowFtpResult;
    int mFtpModalOption;
    std::string mFtpResultIP;
    int mStickDirX;
    int mStickDirY;
    uint32_t mStickNextMs;
    
    uint32_t PollStickButtons(const Input& input);
    int RowCountForCategory(int category) const;
    void ActivateRow(int category, int row);

    void ToggleFullFilesystemAccess();
    void ToggleFtpServer();
    void ToggleShowHiddenFiles();
    void ToggleDateFormat();
    void ToggleKeyboardType();
    void ToggleSfx();
    void ToggleBgm();
    void ToggleBrickWarning();
    void SaveSettings();
    void LoadSettings();
};
