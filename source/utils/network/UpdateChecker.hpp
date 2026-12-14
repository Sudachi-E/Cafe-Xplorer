#pragma once

#include <cstdint>
#include <string>

struct UpdateInfo {
    bool        checked = false;
    bool        succeeded = false;
    bool        available = false;
    std::string currentVersion;
    std::string latestVersion;
    std::string changelog;
    std::string downloadUrl;
    long long   downloadSize = 0;
    std::string downloadSha256;
};

enum class InstallState {
    Idle,
    Downloading,
    Applying,
    Done,
    Failed,
};

namespace UpdateChecker {

    const std::string &CurrentVersion();

    const UpdateInfo &CheckNow();

    const UpdateInfo &Result();

    void StartLaunchCheck(uint32_t noticeMs);

    void StartBanner(uint32_t durationMs);
    bool IsBannerVisible();

    void Update();

    void DrawBanner();

    void StartInstall();
    void CancelInstall();
    InstallState GetInstallState();
    int  InstallPercent();
    int  InstallDownloadedKb();
    int  InstallTotalKb();
    const std::string &InstallMessage();

    void RequestRestart();
    bool RestartRequested();
}
