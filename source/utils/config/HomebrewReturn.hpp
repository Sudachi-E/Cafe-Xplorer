#pragma once
#include <string>

class HomebrewReturn {
public:

    static void ApplySettingOnStartup();

    static bool InstallPlugin();

    static void RemovePlugin();

    static void ResetReturnFiles();

    static void SetCurrentFolder(const std::string &folder);

    static bool ArmLaunch(const std::string &folder);
    static bool ArmLaunch();

    static void CancelLaunch();

    static std::string TakeResumeFolder();
};
