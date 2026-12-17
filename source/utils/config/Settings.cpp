#include "Settings.hpp"
#include <cstdlib>
#include <fstream>
#include <whb/log.h>
#include <sys/stat.h>
#include <errno.h>

bool Settings::sFullFilesystemAccess = false;
bool Settings::sFtpServerEnabled = false;
bool Settings::sShowHiddenFiles = false;
DateFormat Settings::sDateFormat = DateFormat::DayMonthYear;
KeyboardType Settings::sKeyboardType = KeyboardType::System;
bool Settings::sSfxEnabled = true;
bool Settings::sVibrationEnabled = true;
bool Settings::sBgmEnabled = true;
bool Settings::sBrickWarningEnabled = true;
bool Settings::sReturnToFileManager = false;
bool Settings::sDebugLogEnabled = false;
int Settings::sSplitDividerX = 0;
bool Settings::sInitialized = false;

std::string Settings::GetSettingsPath() {
    return "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/settings.cfg";
}

std::string Settings::GetSavePath() {
    return "storage_sd:/wiiu/apps/Cafe-Xplorer/settings.cfg";
}

void Settings::Initialize() {
    if (sInitialized) return;
    Load();
    mkdir("fs:/vol/external01/wiiu", 0777);
    mkdir("fs:/vol/external01/wiiu/apps", 0777);
    mkdir("fs:/vol/external01/wiiu/apps/Cafe-Xplorer", 0777);
    sInitialized = true;
}

void Settings::Load() {
    std::ifstream file(GetSettingsPath());
    if (!file.is_open()) {
        WHBLogPrintf("Settings file not found, using defaults");
        sFullFilesystemAccess = false;
        sShowHiddenFiles = false;
        sDateFormat = DateFormat::DayMonthYear;
        sKeyboardType = KeyboardType::System;
        sSfxEnabled = true;
        sVibrationEnabled = true;
        sBgmEnabled = true;
        sBrickWarningEnabled = true;
        sReturnToFileManager = false;
        sDebugLogEnabled = false;
        return;
    }
    
    std::string line;
    while (std::getline(file, line)) {
        if (line.find("full_filesystem_access=") == 0) {
            std::string value = line.substr(23);
            sFullFilesystemAccess = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: full_filesystem_access = %d", sFullFilesystemAccess);
        } else if (line.find("ftp_server_enabled=") == 0) {
            std::string value = line.substr(19);
            sFtpServerEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: ftp_server_enabled = %d", sFtpServerEnabled);
        } else if (line.find("show_hidden_files=") == 0) {
            std::string value = line.substr(18);
            sShowHiddenFiles = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: show_hidden_files = %d", sShowHiddenFiles);
        } else if (line.find("date_format=") == 0) {
            std::string value = line.substr(12);
            sDateFormat = (value == "0" || value == "mdy")
                              ? DateFormat::MonthDayYear
                              : DateFormat::DayMonthYear;
            WHBLogPrintf("Loaded setting: date_format = %s",
                         sDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY");
        } else if (line.find("keyboard_type=") == 0) {
            std::string value = line.substr(14);
            sKeyboardType = (value == "1" || value == "custom")
                              ? KeyboardType::Custom
                              : KeyboardType::System;
            WHBLogPrintf("Loaded setting: keyboard_type = %s",
                         sKeyboardType == KeyboardType::Custom ? "Custom" : "System");
        } else if (line.find("sfx_enabled=") == 0) {
            std::string value = line.substr(12);
            sSfxEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: sfx_enabled = %d", sSfxEnabled);
        } else if (line.find("vibration_enabled=") == 0) {
            std::string value = line.substr(18);
            sVibrationEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: vibration_enabled = %d", sVibrationEnabled);
        } else if (line.find("bgm_enabled=") == 0) {
            std::string value = line.substr(12);
            sBgmEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: bgm_enabled = %d", sBgmEnabled);
        } else if (line.find("brick_warning_enabled=") == 0) {
            std::string value = line.substr(22);
            sBrickWarningEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: brick_warning_enabled = %d", sBrickWarningEnabled);
        } else if (line.find("return_to_file_manager=") == 0) {
            std::string value = line.substr(23);
            sReturnToFileManager = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: return_to_file_manager = %d", sReturnToFileManager);
        } else if (line.find("debug_log_enabled=") == 0) {
            std::string value = line.substr(18);
            sDebugLogEnabled = (value == "1" || value == "true");
            WHBLogPrintf("Loaded setting: debug_log_enabled = %d", sDebugLogEnabled);
        } else if (line.find("split_divider_x=") == 0) {
            std::string value = line.substr(16);
            sSplitDividerX = std::atoi(value.c_str());
            WHBLogPrintf("Loaded setting: split_divider_x = %d", sSplitDividerX);
        }
    }
    
    file.close();
}

void Settings::Save() {
    std::string settingsPath = GetSavePath();
    std::ofstream file(settingsPath);
    if (!file.is_open()) {
        WHBLogPrintf("Failed to save settings file to: %s (dir missing?)", settingsPath.c_str());
        WHBLogPrintf("  setting still applied in memory, may not persist across reboot");
        return;
    }
    
    file << "full_filesystem_access=" << (sFullFilesystemAccess ? "1" : "0") << std::endl;
    file << "ftp_server_enabled=" << (sFtpServerEnabled ? "1" : "0") << std::endl;
    file << "show_hidden_files=" << (sShowHiddenFiles ? "1" : "0") << std::endl;
    file << "date_format=" << (sDateFormat == DateFormat::DayMonthYear ? "1" : "0") << std::endl;
    file << "keyboard_type=" << (sKeyboardType == KeyboardType::Custom ? "1" : "0") << std::endl;
    file << "sfx_enabled=" << (sSfxEnabled ? "1" : "0") << std::endl;
    file << "vibration_enabled=" << (sVibrationEnabled ? "1" : "0") << std::endl;
    file << "bgm_enabled=" << (sBgmEnabled ? "1" : "0") << std::endl;
    file << "brick_warning_enabled=" << (sBrickWarningEnabled ? "1" : "0") << std::endl;
    file << "return_to_file_manager=" << (sReturnToFileManager ? "1" : "0") << std::endl;
    file << "debug_log_enabled=" << (sDebugLogEnabled ? "1" : "0") << std::endl;
    file << "split_divider_x=" << sSplitDividerX << std::endl;
    file.close();

    WHBLogPrintf("Settings saved successfully to: %s", settingsPath.c_str());
    WHBLogPrintf("  full_filesystem_access = %d", sFullFilesystemAccess);
    WHBLogPrintf("  ftp_server_enabled = %d", sFtpServerEnabled);
    WHBLogPrintf("  show_hidden_files = %d", sShowHiddenFiles);
    WHBLogPrintf("  date_format = %s",
                 sDateFormat == DateFormat::DayMonthYear ? "DD/MM/YYYY" : "MM/DD/YYYY");
    WHBLogPrintf("  keyboard_type = %s",
                 sKeyboardType == KeyboardType::Custom ? "Custom" : "System");
    WHBLogPrintf("  sfx_enabled = %d", sSfxEnabled);
    WHBLogPrintf("  bgm_enabled = %d", sBgmEnabled);
    WHBLogPrintf("  brick_warning_enabled = %d", sBrickWarningEnabled);
    WHBLogPrintf("  debug_log_enabled = %d", sDebugLogEnabled);
}

bool Settings::GetFullFilesystemAccess() {
    if (!sInitialized) Initialize();
    return sFullFilesystemAccess;
}

void Settings::SetFullFilesystemAccess(bool enabled) {
    sFullFilesystemAccess = enabled;
}

bool Settings::GetFtpServerEnabled() {
    if (!sInitialized) Initialize();
    return sFtpServerEnabled;
}

void Settings::SetFtpServerEnabled(bool enabled) {
    sFtpServerEnabled = enabled;
}

bool Settings::GetShowHiddenFiles() {
    if (!sInitialized) Initialize();
    return sShowHiddenFiles;
}

void Settings::SetShowHiddenFiles(bool enabled) {
    sShowHiddenFiles = enabled;
}

DateFormat Settings::GetDateFormat() {
    if (!sInitialized) Initialize();
    return sDateFormat;
}

void Settings::SetDateFormat(DateFormat format) {
    sDateFormat = format;
}

KeyboardType Settings::GetKeyboardType() {
    if (!sInitialized) Initialize();
    return sKeyboardType;
}

void Settings::SetKeyboardType(KeyboardType type) {
    sKeyboardType = type;
}

bool Settings::GetSfxEnabled() {
    if (!sInitialized) Initialize();
    return sSfxEnabled;
}

void Settings::SetSfxEnabled(bool enabled) {
    sSfxEnabled = enabled;
}

bool Settings::GetVibrationEnabled() {
    if (!sInitialized) Initialize();
    return sVibrationEnabled;
}

void Settings::SetVibrationEnabled(bool enabled) {
    sVibrationEnabled = enabled;
}

bool Settings::GetBgmEnabled() {
    if (!sInitialized) Initialize();
    return sBgmEnabled;
}

void Settings::SetBgmEnabled(bool enabled) {
    sBgmEnabled = enabled;
}

bool Settings::GetBrickWarningEnabled() {
    if (!sInitialized) Initialize();
    return sBrickWarningEnabled;
}

void Settings::SetBrickWarningEnabled(bool enabled) {
    sBrickWarningEnabled = enabled;
}

bool Settings::GetReturnToFileManager() {
    if (!sInitialized) Initialize();
    return sReturnToFileManager;
}

void Settings::SetReturnToFileManager(bool enabled) {
    sReturnToFileManager = enabled;
}

bool Settings::GetDebugLogEnabled() {
    if (!sInitialized) Initialize();
    return sDebugLogEnabled;
}

void Settings::SetDebugLogEnabled(bool enabled) {
    sDebugLogEnabled = enabled;
}

int Settings::GetSplitDividerX() {
    if (!sInitialized) Initialize();
    return sSplitDividerX;
}

void Settings::SetSplitDividerX(int x) {
    sSplitDividerX = x;
}
