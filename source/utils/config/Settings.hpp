#pragma once
#include <string>

enum class DateFormat {
    DayMonthYear,
    MonthDayYear,
};

enum class KeyboardType {
    System,
    Custom,
};

class Settings {
public:
    static void Initialize();
    static void Load();
    static void Save();
    
    static bool GetFullFilesystemAccess();
    static void SetFullFilesystemAccess(bool enabled);
    static bool GetFtpServerEnabled();
    static void SetFtpServerEnabled(bool enabled);
    static bool GetShowHiddenFiles();
    static void SetShowHiddenFiles(bool enabled);
    static DateFormat GetDateFormat();
    static void SetDateFormat(DateFormat format);
    static KeyboardType GetKeyboardType();
    static void SetKeyboardType(KeyboardType type);
    static bool GetSfxEnabled();
    static void SetSfxEnabled(bool enabled);
    static bool GetVibrationEnabled();
    static void SetVibrationEnabled(bool enabled);
    static bool GetBgmEnabled();
    static void SetBgmEnabled(bool enabled);
    static bool GetBrickWarningEnabled();
    static void SetBrickWarningEnabled(bool enabled);
    static bool GetReturnToFileManager();
    static void SetReturnToFileManager(bool enabled);
    static bool GetDebugLogEnabled();
    static void SetDebugLogEnabled(bool enabled);
    static int GetSplitDividerX();
    static void SetSplitDividerX(int x);
    
private:
    static bool sFullFilesystemAccess;
    static bool sFtpServerEnabled;
    static bool sShowHiddenFiles;
    static DateFormat sDateFormat;
    static KeyboardType sKeyboardType;
    static bool sSfxEnabled;
    static bool sVibrationEnabled;
    static bool sBgmEnabled;
    static bool sBrickWarningEnabled;
    static bool sReturnToFileManager;
    static bool sDebugLogEnabled;
    static int sSplitDividerX;
    static bool sInitialized;
    static std::string GetSettingsPath();
    static std::string GetSavePath();
};
