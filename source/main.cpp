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
#include "utils/fs/FilesystemManager.hpp"
#include "utils/network/FtpServer.hpp"
#include "utils/network/UpdateChecker.hpp"
#include "utils/network/UpdateNet.hpp"
#include "filemanager/PathConverter.hpp"
#include <coreinit/title.h>
#include <memory>
#include <padscore/kpad.h>
#include <sndcore2/core.h>
#include <sysapp/launch.h>
#include <vpad/input.h>
#include <whb/proc.h>
#include <whb/log.h>

int main(int argc, char const *argv[]) {
    WHBProcInit();
    
    initLogging();
    WHBLogPrintf("CafeXplorer starting... (UDP logging enabled)");

    Settings::Initialize();
    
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

    bool restartIssued = false;

    while (true) {
        if (!WHBProcIsRunning()) break;

        UpdateChecker::Update();

        if (UpdateChecker::RestartRequested() && !restartIssued) {
            restartIssued = true;
            WHBLogPrintf("[Update] restarting to load the installed bundle");
            SYSRelaunchTitle(0, nullptr);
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
                    SYSLaunchMenu();
                    break;
                }
            }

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
    
    FtpServer::Stop();
    WHBLogPrintf("FTP server stopped");

    fileManagerScreen.reset();
    WHBLogPrintf("FileManagerScreen destroyed");
    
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
    
    if (FilesystemManager::IsMochaInitialized()) {
        FilesystemManager::UnmountAllFilesystems();
        WHBLogPrintf("Filesystems unmounted");
        FilesystemManager::Shutdown();
        WHBLogPrintf("FilesystemManager shutdown complete");
    }
    
    WHBLogPrintf("WHBProc shutdown pending");
    deinitLogging();

    WHBProcShutdown();
    
    return 0;
}
