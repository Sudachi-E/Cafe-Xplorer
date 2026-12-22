#include "Settings.hpp"
#include <cstdio>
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
StartPage Settings::sStartPage = StartPage::FileManager;
ThemeSetting Settings::sTheme = ThemeSetting::Cafe;
bool Settings::sSfxEnabled = true;
bool Settings::sVibrationEnabled = true;
bool Settings::sBgmEnabled = true;
bool Settings::sBrickWarningEnabled = true;
bool Settings::sReturnToFileManager = false;
bool Settings::sDebugLogEnabled = false;
int Settings::sSplitDividerX = 0;
std::vector<FtpSavedConnection> Settings::sFtpConnections;
bool Settings::sFtpConnectionsLoaded = false;
bool Settings::sInitialized = false;

namespace {

constexpr const char* kFtpConnectionsLoadPath =
    "fs:/vol/external01/wiiu/apps/Cafe-Xplorer/ftp_connections.cfg";
constexpr const char* kFtpConnectionsSavePath =
    "storage_sd:/wiiu/apps/Cafe-Xplorer/ftp_connections.cfg";

std::string EncodeFtpField(const std::string& value) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value) {
        if (c == '%' || c == '|' || c == '\n' || c == '\r') {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

int HexDigitValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::string DecodeFtpField(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); i++) {
        if (value[i] == '%' && i + 2 < value.size()) {
            const int high = HexDigitValue(value[i + 1]);
            const int low = HexDigitValue(value[i + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        out.push_back(value[i]);
    }
    return out;
}

}

void Settings::LoadFtpConnections() {
    if (sFtpConnectionsLoaded) return;
    sFtpConnectionsLoaded = true;
    sFtpConnections.clear();
    std::ifstream file(kFtpConnectionsLoadPath);
    if (!file.is_open()) return;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) continue;
        std::vector<std::string> parts;
        size_t start = 0;
        for (size_t i = 0; i <= line.size(); i++) {
            if (i == line.size() || line[i] == '|') {
                parts.push_back(line.substr(start, i - start));
                start = i + 1;
            }
        }
        if (parts.size() != 5) continue;
        FtpSavedConnection connection;
        connection.name = DecodeFtpField(parts[0]);
        connection.host = DecodeFtpField(parts[1]);
        connection.port = DecodeFtpField(parts[2]);
        connection.username = DecodeFtpField(parts[3]);
        connection.password = DecodeFtpField(parts[4]);
        if (connection.name.empty()) continue;
        sFtpConnections.push_back(connection);
    }
    file.close();
}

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
        sStartPage = StartPage::FileManager;
        sTheme = ThemeSetting::Cafe;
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
        } else if (line.find("start_page=") == 0) {
            std::string value = line.substr(11);
            if (value == "1" || value == "app_store") {
                sStartPage = StartPage::AppStore;
            } else if (value == "2" || value == "homebrew") {
                sStartPage = StartPage::Homebrew;
            } else {
                sStartPage = StartPage::FileManager;
            }
            WHBLogPrintf("Loaded setting: start_page = %d", static_cast<int>(sStartPage));
        } else if (line.find("theme=") == 0) {
            std::string value = line.substr(6);
            if (value == "2" || value == "white") {
                sTheme = ThemeSetting::White;
            } else if (value == "1" || value == "black" || value == "deep_black") {
                sTheme = ThemeSetting::Black;
            } else {
                sTheme = ThemeSetting::Cafe;
            }
            WHBLogPrintf("Loaded setting: theme = %s",
                         sTheme == ThemeSetting::White ? "White"
                         : sTheme == ThemeSetting::Black ? "Black" : "Cafe");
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
    file << "start_page=" << static_cast<int>(sStartPage) << std::endl;
    file << "theme=" << static_cast<int>(sTheme) << std::endl;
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

StartPage Settings::GetStartPage() {
    if (!sInitialized) Initialize();
    return sStartPage;
}

void Settings::SetStartPage(StartPage page) {
    sStartPage = page;
}

ThemeSetting Settings::GetTheme() {
    if (!sInitialized) Initialize();
    return sTheme;
}

void Settings::SetTheme(ThemeSetting theme) {
    sTheme = theme;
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

const std::vector<FtpSavedConnection>& Settings::GetFtpConnections() {
    LoadFtpConnections();
    return sFtpConnections;
}

void Settings::SaveFtpConnection(const FtpSavedConnection& connection) {
    LoadFtpConnections();
    bool updated = false;
    for (auto& saved : sFtpConnections) {
        if (saved.name == connection.name) {
            saved = connection;
            updated = true;
            break;
        }
    }
    if (!updated) {
        sFtpConnections.push_back(connection);
    }

    std::ofstream file(kFtpConnectionsSavePath);
    if (!file.is_open()) {
        WHBLogPrintf("Failed to save FTP connections to: %s", kFtpConnectionsSavePath);
        return;
    }
    for (const auto& saved : sFtpConnections) {
        file << EncodeFtpField(saved.name) << '|'
             << EncodeFtpField(saved.host) << '|'
             << EncodeFtpField(saved.port) << '|'
             << EncodeFtpField(saved.username) << '|'
             << EncodeFtpField(saved.password) << std::endl;
    }
    file.close();
    WHBLogPrintf("Saved FTP connections: %d", static_cast<int>(sFtpConnections.size()));
}
