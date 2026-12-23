#include "Gfx.hpp"
#include "Screen.hpp"
#include "audio/AudioMixer.hpp"
#include "audio/Bgm.hpp"
#include "audio/Sfx.hpp"
#include "input/CombinedInput.h"
#include "input/VPADInput.h"
#include "input/WPADInput.h"
#include "screens/FileManagerScreen.hpp"
#include "utils/ui/Keyboard.hpp"
#include "utils/logger.h"
#include "utils/config/Settings.hpp"
#include "utils/config/HomebrewReturn.hpp"
#include "utils/fs/FilesystemManager.hpp"
#include "utils/network/FtpServer.hpp"
#include "utils/network/UpdateChecker.hpp"
#include "utils/network/UpdateNet.hpp"
#include "filemanager/PathConverter.hpp"
#include "filemanager/FileWorkPool.hpp"
#include <coreinit/title.h>
#include <cstdio>
#include <memory>
#include <padscore/kpad.h>
#include <sndcore2/core.h>
#include <sysapp/launch.h>
#include <vpad/input.h>
#include <whb/proc.h>
#include <whb/log.h>

static bool IsHblTitleId(uint64_t titleId) {
    return titleId == 0x0005000013374842ULL ||
           titleId == 0x000500101004A000ULL ||
           titleId == 0x000500101004A100ULL ||
           titleId == 0x000500101004A200ULL;
}

int main(int argc, char const *argv[]) {
    WHBProcInit();
    
    const bool fromHbl = IsHblTitleId(OSGetTitleID());

    initLogging();
    WHBLogPrintf("CafeXplorer starting... (UDP logging enabled)");
                 (unsigned long long)OSGetTitleID(), fromHbl ? 1 : 0;

    Settings::Initialize();
    if (Settings::GetTheme() == ThemeSetting::White) {
        Gfx::SetTheme(Gfx::Theme::White);
    } else if (Settings::GetTheme() == ThemeSetting::Black) {
        Gfx::SetTheme(Gfx::Theme::Black);
    } else {
        Gfx::SetTheme(Gfx::Theme::Cafe);
    }
    
    PathConverter::AddRootDirectory("fs");

    // Always initialize Mocha and mount FAT32 USB
    FilesystemManager::Initialize();
    FilesystemManager::MountFatUsb();

    // mount additional filesystems if full access is enabled
    if (Settings::GetFullFilesystemAccess()) {
        WHBLogPrintf("Full filesystem access enabled, mounting all storage");
        FilesystemManager::MountAllFilesystems();
    } else {
        WHBLogPrintf("Full filesystem access disabled, SD card + FAT USB mode");
        FilesystemManager::MountSdCard();
    }

    if (Settings::GetDebugLogEnabled()) {
        setFileLoggingEnabled(1);
    } else {
        removeLogFile();
    }
    WHBLogPrintf("File logging enabled: %d", Settings::GetDebugLogEnabled() ? 1 : 0);

    if (std::remove("fs:/vol/external01/wiiu/apps/Cafe-Xplorer/folder_sizes.cfg") == 0) {
        WHBLogPrintf("Removed old folder_sizes.cfg");
    }

    HomebrewReturn::ApplySettingOnStartup();

    WHBLogPrintf("Background music file found: %d", bgm::available() ? 1 : 0);

    AXInit();
    AXQuit();

    VPADInit();
    KPADInit();
    WPADEnableURCC(TRUE);

    if (!Gfx::Init()) {
        WHBLogPrintf("Failed to initialize graphics");
        WHBProcShutdown();
        return -1;
    }
    
    WHBLogPrintf("Graphics initialized");

    if (!audio::init()) {
        WHBLogPrintf("No audio output, UI sounds disabled");
    } else {
        sfx::set_enabled(Settings::GetSfxEnabled());
        bgm::set_enabled(Settings::GetBgmEnabled());
        WHBLogPrintf("Audio enabled: sfx=%d bgm=%d", Settings::GetSfxEnabled(), bgm::active());
    }

    Keyboard::Init();
    WHBLogPrintf("Keyboard initialized");

    UpdateNet::Start();

    UpdateChecker::StartLaunchCheck(10000);

    std::unique_ptr<Screen> fileManagerScreen = std::make_unique<FileManagerScreen>();
    WHBLogPrintf("FileManagerScreen created");

    CombinedInput baseInput;
    VPadInput vpadInput;
    WPADInput wpadInputs[4] = {
        WPADInput(WPAD_CHAN_0),
        WPADInput(WPAD_CHAN_1),
        WPADInput(WPAD_CHAN_2),
        WPADInput(WPAD_CHAN_3)
    };

    bool exitIssued = false;

    const auto exitToMenu = [&]() {
        if (!fromHbl) {
            SYSLaunchMenu();
            while (WHBProcIsRunning()) {
            }
        }
    };

    while (true) {
        if (!WHBProcIsRunning()) break;

        UpdateChecker::Update();

        if (UpdateChecker::ExitRequested() && !exitIssued) {
            exitIssued = true;
            exitToMenu();
            break;
        }

        Keyboard::Update();
        
        if (!Keyboard::IsActive()) {
            baseInput.reset();
            
            if (vpadInput.update(1280, 720)) {
                baseInput.combine(vpadInput);
            }
            
            for (auto &wpadInput : wpadInputs) {
                if (wpadInput.update(1280, 720)) {
                    baseInput.combine(wpadInput);
                }
            }
            
            baseInput.process();

            {
                Input::eControllerType activeType = Screen::GetActiveControllerType();

                bool wpadActive = false;
                for (auto &wpadInput : wpadInputs) {
                    if (wpadInput.isConnected() &&
                        (wpadInput.data.buttons_h != 0 || wpadInput.data.buttons_d != 0)) {
                        activeType = wpadInput.getControllerType();
                        wpadActive = true;
                        break;
                    }
                }

                if (!wpadActive &&
                    (vpadInput.data.buttons_h != 0 || vpadInput.data.buttons_d != 0)) {
                    activeType = Input::CONTROLLER_TYPE_GAMEPAD;
                }

                Screen::SetActiveControllerType(activeType);
            }

            if (!fileManagerScreen->Update(baseInput)) {
                    exitToMenu();
                    break;
                }
            }

        Screen::SetGamepadBatteryLevel(vpadInput.data.batteryLevel);

        if (!WHBProcIsRunning()) break;

        if (!Keyboard::IsActive()) {
            Gfx::SetPointerTilt(baseInput.data.pointerTilt);
        }

        fileManagerScreen->Draw();
        UpdateChecker::DrawBanner();
        Keyboard::Draw();

        if (!Keyboard::IsActive() && baseInput.data.touched && Screen::TouchCursorVisible()) {
            Gfx::DrawPointerCursor(baseInput.data.touchX, baseInput.data.touchY, 0.0f);
        }

        if (!WHBProcIsRunning()) break;

        Gfx::Render();
    }

    WHBLogPrintf("Starting cleanup sequence...");

    if (fromHbl) {
        WHBProcShutdown();
    }
    
    FileManager::StopVolumeSpaceWorker();

    FtpServer::Stop();
    WHBLogPrintf("FTP server stopped");

    fileManagerScreen.reset();
    WHBLogPrintf("FileManagerScreen destroyed");

    FileWorkPool::Shutdown();
    WHBLogPrintf("File work pool stopped");
    
    Keyboard::Shutdown();
    WHBLogPrintf("Keyboard shutdown complete");

    bgm::stop();
    audio::shutdown();
    WHBLogPrintf("Audio shutdown complete");
    
    Gfx::Shutdown();
    WHBLogPrintf("Graphics shutdown complete");
    
    KPADShutdown();
    VPADShutdown();
    WHBLogPrintf("KPAD/VPAD shutdown complete");
    
    if (fromHbl) {
        // Mocha shutdown for HBL
        FilesystemManager::UnmountFatUsb();
        WHBLogPrintf("Skipped Mocha shutdown on HBL exit");
    } else if (FilesystemManager::IsMochaInitialized()) {
        FilesystemManager::UnmountAllFilesystems();
        WHBLogPrintf("Filesystems unmounted");
        FilesystemManager::Shutdown();
        WHBLogPrintf("FilesystemManager shutdown complete");
    }
    
    WHBLogPrintf("WHBProc shutdown pending");
    deinitLogging();

    if (!fromHbl) {
        WHBProcShutdown();
    }
    
    return 0;
}
