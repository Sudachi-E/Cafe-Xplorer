#include "FilesystemManager.hpp"
#include "FatUsbManager.hpp"
#include "NtfsUsbManager.hpp"
#include "../../filemanager/PathConverter.hpp"
#include <mocha/mocha.h>
#include <whb/log.h>
#include <dirent.h>
#include <coreinit/time.h>

bool FilesystemManager::sMochaInitialized = false;
int FilesystemManager::sFatUsbDriveIndex = -1;
int FilesystemManager::sNtfsUsbDriveIndex = -1;
bool FilesystemManager::sWfsMounted[2] = {false, false};
uint64_t FilesystemManager::sLastPollTick = 0;
uint64_t FilesystemManager::sLastWfsPollTick = 0;
bool FilesystemManager::sSdMounted = false;
bool FilesystemManager::sSdAwaitingInsert = false;
int FilesystemManager::sSdFailCount = 0;
uint64_t FilesystemManager::sLastSdPollTick = 0;

void FilesystemManager::Initialize() {
    if (!sMochaInitialized) {
        MochaUtilsStatus status = Mocha_InitLibrary();
        if (status == MOCHA_RESULT_SUCCESS) {
            sMochaInitialized = true;
            WHBLogPrintf("Mocha initialized successfully");
        } else {
            WHBLogPrintf("Failed to initialize Mocha: %d", status);
        }
    }
}

void FilesystemManager::MountAllFilesystems() {
    if (!sMochaInitialized) {
        Initialize();
    }
    
    if (!sMochaInitialized) {
        WHBLogPrintf("Cannot mount filesystems - Mocha not initialized");
        return;
    }
    
    WHBLogPrintf("Mounting all filesystems...");

    static bool sDevoptabsInitialized = false;

    auto oneTimeMount = [&](const char* name, const char* path) -> MochaUtilsStatus {
        if (!sDevoptabsInitialized)
            return Mocha_MountFS(name, nullptr, path);
        return MOCHA_RESULT_SUCCESS;
    };

    MochaUtilsStatus mountRes;

    mountRes = oneTimeMount("slccmpt01", "/vol/storage_slccmpt01");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("slccmpt01 mounted successfully");
        PathConverter::AddRootDirectory("slccmpt01");
    }

    mountRes = oneTimeMount("storage_slc", "/vol/storage_slc01");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("SLC filesystem mounted successfully");
        PathConverter::AddRootDirectory("storage_slc");
    }

    mountRes = oneTimeMount("storage_mlc", "/vol/storage_mlc01");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("MLC filesystem mounted successfully");
        PathConverter::AddRootDirectory("storage_mlc");
    }
    
    mountRes = oneTimeMount("storage_odd_tickets", "/vol/storage_odd01");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("storage_odd_tickets mounted successfully");
        PathConverter::AddRootDirectory("storage_odd_tickets");
    }
    
    mountRes = oneTimeMount("storage_odd_updates", "/vol/storage_odd02");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("storage_odd_updates mounted successfully");
        PathConverter::AddRootDirectory("storage_odd_updates");
    }
    
    mountRes = oneTimeMount("storage_odd_content", "/vol/storage_odd03");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("storage_odd_content mounted successfully");
        PathConverter::AddRootDirectory("storage_odd_content");
    }
    
    mountRes = oneTimeMount("storage_odd_content2", "/vol/storage_odd04");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("storage_odd_content2 mounted successfully");
        PathConverter::AddRootDirectory("storage_odd_content2");
    }

    // Mount WFS volumes first (must happen before raw I/O which corrupts FSA)
    {
        const char* wfsPaths[] = {"/vol/storage_usb01", "/vol/storage_usb02"};
        for (int i = 0; i < 2; i++) {
            char name[32];
            snprintf(name, sizeof(name), "storage_usb%02d", i + 1);
            mountRes = oneTimeMount(name, wfsPaths[i]);
            if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
                std::string dirPath = std::string(name) + ":/";
                DIR* testDir = opendir(dirPath.c_str());
                if (testDir) {
                    closedir(testDir);
                    WHBLogPrintf("WFS USB detected at %s as %s", wfsPaths[i], name);
                    PathConverter::AddRootDirectory(name);
                    sWfsMounted[i] = true;
                } else {
                    WHBLogPrintf("No WFS USB at %s — cleaning up", wfsPaths[i]);
                    if (!sDevoptabsInitialized)
                        Mocha_UnmountFS(name);
                }
            }
        }
    }

    MountFatUsb();

    mountRes = oneTimeMount("storage_sd", "/vol/external01");
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        DIR* testDir = opendir("storage_sd:/");
        if (testDir) {
            closedir(testDir);
            WHBLogPrintf("SD card accessible via storage_sd:/");
            PathConverter::AddRootDirectory("storage_sd");
            PathConverter::AddPathAlias("/fs/vol/external01", "storage_sd:/");
            sSdMounted = true;
            sSdAwaitingInsert = false;
        } else {
            WHBLogPrintf("SD card /vol/external01 not accessible via FSA — cleaning up");
            if (!sDevoptabsInitialized)
                Mocha_UnmountFS("storage_sd");
            sSdAwaitingInsert = sSdMounted;
            sSdMounted = false;
        }
    }

    sDevoptabsInitialized = true;
}

bool FilesystemManager::MountFatUsb() {
    if (IsNtfsUsbMounted()) {
        PathConverter::AddRootDirectory("ntfs_usb");
        return true;
    }

    WHBLogPrintf("Attempting to mount FAT32 USB drive...");
    for (int slot = 1; slot <= 2; slot++) {
        if (sWfsMounted[slot - 1]) {
            continue;
        }
        if (FatUsbManager::MountUSBDrive(slot)) {
            sFatUsbDriveIndex = slot;
            return true;
        }
    }
    sFatUsbDriveIndex = -1;

    WHBLogPrintf("No FAT32 volume found, attempting NTFS...");
    for (int slot = 1; slot <= 2; slot++) {
        if (sWfsMounted[slot - 1]) {
            continue;
        }
        if (NtfsUsbManager::MountUSBDrive(slot)) {
            sNtfsUsbDriveIndex = slot;
            return true;
        }
    }
    sNtfsUsbDriveIndex = -1;

    return false;
}

bool FilesystemManager::MountSdCard() {
    if (!sMochaInitialized) {
        WHBLogPrintf("Cannot mount SD card - Mocha not initialized");
        return false;
    }

    auto tryMount = []() -> bool {
        MochaUtilsStatus mountRes = Mocha_MountFS("storage_sd", nullptr, "/vol/external01");
        if (mountRes != MOCHA_RESULT_SUCCESS && mountRes != MOCHA_RESULT_ALREADY_EXISTS) {
            WHBLogPrintf("Mocha_MountFS(storage_sd) failed: %d", mountRes);
            return false;
        }
        DIR* testDir = opendir("storage_sd:/");
        if (!testDir) return false;
        closedir(testDir);
        return true;
    };

    bool mounted = tryMount();
    if (!mounted) {
        Mocha_UnmountFS("storage_sd");
        mounted = tryMount();
    }
    if (!mounted) {
        WHBLogPrintf("SD card /vol/external01 not accessible via FSA — cleaning up");
        Mocha_UnmountFS("storage_sd");
        sSdMounted = false;
        return false;
    }

    WHBLogPrintf("SD card accessible via storage_sd:/");
    PathConverter::AddRootDirectory("storage_sd");
    PathConverter::AddPathAlias("/fs/vol/external01", "storage_sd:/");
    sSdMounted = true;
    sSdAwaitingInsert = false;
    sSdFailCount = 0;
    return true;
}

void FilesystemManager::UnmountSdCard() {
    WHBLogPrintf("[sd] Unmounting SD card...");
    PathConverter::RemoveRootDirectory("storage_sd");
    PathConverter::RemovePathAlias("/fs/vol/external01");
    if (sMochaInitialized) {
        MochaUtilsStatus status = Mocha_UnmountFS("storage_sd");
        if (status != MOCHA_RESULT_SUCCESS) {
            WHBLogPrintf("[sd] Mocha_UnmountFS(storage_sd) returned %d", status);
        }
    }
    sSdMounted = false;
}

bool FilesystemManager::IsSdCardMounted() {
    return sSdMounted;
}

FilesystemManager::SdCardEvent FilesystemManager::PollSdCard() {
    uint64_t now = OSTicksToMilliseconds(OSGetSystemTime());
    if (now - sLastSdPollTick < 1000)
        return SdCardEvent::None;
    sLastSdPollTick = now;

    if (sSdMounted) {
        DIR* testDir = opendir("storage_sd:/");
        if (testDir) {
            closedir(testDir);
            sSdFailCount = 0;
            return SdCardEvent::None;
        }

        if (++sSdFailCount < 2)
            return SdCardEvent::None;

        WHBLogPrintf("[sd] SD card removed");
        UnmountSdCard();
        sSdAwaitingInsert = true;
        sSdFailCount = 0;
        return SdCardEvent::Removed;
    }

    if (!sSdAwaitingInsert)
        return SdCardEvent::None;

    if (MountSdCard()) {
        WHBLogPrintf("[sd] SD card inserted — remounted");
        return SdCardEvent::Inserted;
    }
    return SdCardEvent::None;
}

void FilesystemManager::UnmountFatUsb() {
    if (sNtfsUsbDriveIndex >= 0) {
        WHBLogPrintf("Unmounting NTFS USB drive %d...", sNtfsUsbDriveIndex);
        NtfsUsbManager::UnmountUSBDrive(sNtfsUsbDriveIndex);
        PathConverter::RemoveRootDirectory("ntfs_usb");
        sNtfsUsbDriveIndex = -1;
    }

    if (sFatUsbDriveIndex < 0) {
        WHBLogPrintf("No FAT32 drive to unmount");
        return;
    }
    WHBLogPrintf("Unmounting FAT32 USB drive %d...", sFatUsbDriveIndex);
    FatUsbManager::UnmountUSBDrive(sFatUsbDriveIndex);
    sFatUsbDriveIndex = -1;
}

bool FilesystemManager::IsFatUsbMounted() {
    return sFatUsbDriveIndex >= 0 && FatUsbManager::IsMounted(sFatUsbDriveIndex);
}

bool FilesystemManager::IsNtfsUsbMounted() {
    return sNtfsUsbDriveIndex >= 0 && NtfsUsbManager::IsMounted(sNtfsUsbDriveIndex);
}

bool FilesystemManager::PollDrives() {
    const uint64_t now = OSTicksToMilliseconds(OSGetSystemTime());
    const bool anyDriveFound = sFatUsbDriveIndex >= 0 || sNtfsUsbDriveIndex >= 0 ||
                               sWfsMounted[0] || sWfsMounted[1];
    const uint64_t interval = anyDriveFound ? 3000 : 60000;

    bool changed = false;

    if (now - sLastPollTick >= interval) {
        sLastPollTick = now;

        // Checks mounted FAT32 drive for removal
        if (sFatUsbDriveIndex >= 0 && !FatUsbManager::ProbeDrive(sFatUsbDriveIndex)) {
            WHBLogPrintf("[hotplug] FAT32 drive %d removed", sFatUsbDriveIndex);
            FatUsbManager::UnmountUSBDrive(sFatUsbDriveIndex);
            PathConverter::RemoveRootDirectory("fat_usb");
            sFatUsbDriveIndex = -1;
            changed = true;
        }

        // Checks mounted NTFS drive for removal
        if (sNtfsUsbDriveIndex >= 0 && !NtfsUsbManager::IsDriveAlive(sNtfsUsbDriveIndex)) {
            WHBLogPrintf("[hotplug] NTFS drive %d removed", sNtfsUsbDriveIndex);
            NtfsUsbManager::UnmountUSBDrive(sNtfsUsbDriveIndex);
            PathConverter::RemoveRootDirectory("ntfs_usb");
            sNtfsUsbDriveIndex = -1;
            changed = true;
        }

        // Detect new drive (skip slots where WFS is mounted)
        if (sFatUsbDriveIndex < 0 && sNtfsUsbDriveIndex < 0) {
            for (int slot = 1; slot <= 2 && sFatUsbDriveIndex < 0 && sNtfsUsbDriveIndex < 0; slot++) {

                if (sWfsMounted[slot - 1]) {
                    continue;
                }

                bool detected = FatUsbManager::ProbeDrive(slot) || NtfsUsbManager::ProbeDrive(slot);
                if (!detected) {
                    continue;
                }

                WHBLogPrintf("[hotplug] drive detected on slot %d, mounting...", slot);
                if (FatUsbManager::MountUSBDrive(slot)) {
                    sFatUsbDriveIndex = slot;
                    changed = true;
                } else if (NtfsUsbManager::MountUSBDrive(slot)) {
                    sNtfsUsbDriveIndex = slot;
                    changed = true;
                }
            }
        }
    }

    constexpr uint64_t kWfsPollIntervalMs = 30000;
    if (now - sLastWfsPollTick >= kWfsPollIntervalMs) {
        sLastWfsPollTick = now;

        const char* wfsNames[] = {"storage_usb01", "storage_usb02"};
        for (int i = 0; i < 2; i++) {
            if (!sWfsMounted[i]) continue;
            std::string testPath = std::string(wfsNames[i]) + ":/";
            DIR* d = opendir(testPath.c_str());
            if (d) {
                closedir(d);
            } else {
                WHBLogPrintf("[hotplug] WFS %s removed", wfsNames[i]);
                Mocha_UnmountFS(wfsNames[i]);
                PathConverter::RemoveRootDirectory(wfsNames[i]);
                sWfsMounted[i] = false;
                changed = true;
            }
        }
    }

    // Need to move WFS runtime detection to the background OSThread
    // as it was causing the console to freeze when left idle.

    if (changed) {
        WHBLogPrintf("[hotplug] Drive state changed");
    }

    return changed;
}

void FilesystemManager::UnmountAllFilesystems() {
    if (!sMochaInitialized) {
        return;
    }
    
    WHBLogPrintf("[unmount] Unmounting all filesystems...");

    WHBLogPrintf("[unmount] Raw FAT32 USB...");
    UnmountFatUsb();
    
    WHBLogPrintf("[unmount] Mocha volumes...");
    Mocha_UnmountFS("storage_odd_tickets"); WHBLogPrintf("[unmount] storage_odd_tickets done");
    Mocha_UnmountFS("storage_odd_updates"); WHBLogPrintf("[unmount] storage_odd_updates done");
    Mocha_UnmountFS("storage_odd_content"); WHBLogPrintf("[unmount] storage_odd_content done");
    Mocha_UnmountFS("storage_odd_content2"); WHBLogPrintf("[unmount] storage_odd_content2 done");
    Mocha_UnmountFS("storage_usb01"); WHBLogPrintf("[unmount] storage_usb01 done");
    Mocha_UnmountFS("storage_usb02"); WHBLogPrintf("[unmount] storage_usb02 done");
    PathConverter::RemovePathAlias("/fs/vol/external01");
    Mocha_UnmountFS("storage_sd"); WHBLogPrintf("[unmount] storage_sd done");
    sSdMounted = false;
    sSdAwaitingInsert = false;
    Mocha_UnmountFS("slccmpt01"); WHBLogPrintf("[unmount] slccmpt01 done");
    Mocha_UnmountFS("storage_slc"); WHBLogPrintf("[unmount] storage_slc done");
    Mocha_UnmountFS("storage_mlc"); WHBLogPrintf("[unmount] storage_mlc done");
    
    for (int i = 0; i < 2; i++)
        sWfsMounted[i] = false;
    
    WHBLogPrintf("[unmount] All filesystems unmounted");
}

void FilesystemManager::Shutdown() {
    if (!sMochaInitialized) {
        return;
    }
    
    WHBLogPrintf("Deinitializing Mocha...");
    Mocha_DeInitLibrary();
    sMochaInitialized = false;
    WHBLogPrintf("Mocha deinitialized");
}

bool FilesystemManager::IsMochaInitialized() {
    return sMochaInitialized;
}
