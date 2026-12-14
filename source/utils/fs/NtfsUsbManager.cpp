#include "NtfsUsbManager.hpp"
#include "FilesystemManager.hpp"
#include "../../filemanager/PathConverter.hpp"
#include "../ntfs/ntfs.h"
#include "FatUsbManager.hpp"

#include <whb/log.h>
#include <dirent.h>
#include <cerrno>
#include <cstdlib>

namespace {
constexpr const char* kMountName = "ntfs_usb";
constexpr const char* kMountPath = "ntfs_usb:/";

bool HasMedia(int driveIndex) {
    return FatUsbManager::HasMedia(driveIndex);
}

// keeps the raw device handle open between mounts. Drops it so a
// re-inserted or replaced drive is reopened instead of reusing a stale handle.
void CloseDiscInterface() {
    if (Mocha_usb_disc_interface.isInserted()) {
        Mocha_usb_disc_interface.shutdown();
    }
}
}

bool NtfsUsbManager::sMounted[3] = {false, false, false};

bool NtfsUsbManager::MountUSBDrive(int driveIndex) {
    if (driveIndex < 0 || driveIndex >= 3) {
        return false;
    }

    for (bool mounted : sMounted) {
        if (mounted) {
            return true;
        }
    }

    if (!FilesystemManager::IsMochaInitialized()) {
        WHBLogPrintf("[ntfs] mount skipped for drive %d - Mocha not initialized", driveIndex);
        return false;
    }

    if (!HasMedia(driveIndex)) {
        return false;
    }

    sec_t* partitions = nullptr;
    int partitionCount = ntfsFindPartitions(&Mocha_usb_disc_interface, &partitions);
    if (partitionCount < 0) {
        WHBLogPrintf("[ntfs] partition scan failed on drive %d (errno %d)", driveIndex, errno);
        free(partitions);
        CloseDiscInterface();
        return false;
    }

    bool mounted = false;
    for (int i = 0; i < partitionCount && !mounted; i++) {
        mounted = ntfsMount(kMountName, &Mocha_usb_disc_interface, partitions[i],
                            CACHE_DEFAULT_PAGE_COUNT, CACHE_DEFAULT_PAGE_SIZE,
                            NTFS_DEFAULT | NTFS_RECOVER);
        if (!mounted) {
            WHBLogPrintf("[ntfs] mount of partition at sector %u failed (errno %d)",
                         static_cast<unsigned>(partitions[i]), errno);
        }
    }
    free(partitions);

    if (!mounted) {
        mounted = ntfsMount(kMountName, &Mocha_usb_disc_interface, 0,
                            CACHE_DEFAULT_PAGE_COUNT, CACHE_DEFAULT_PAGE_SIZE,
                            NTFS_DEFAULT | NTFS_RECOVER);
        if (!mounted) {
            WHBLogPrintf("[ntfs] no mountable NTFS volume on drive %d (errno %d)",
                         driveIndex, errno);
        }
    }

    if (!mounted) {
        CloseDiscInterface();
        return false;
    }

    PathConverter::AddRootDirectory(kMountName);

    sMounted[driveIndex] = true;

    WHBLogPrintf("[ntfs] drive %d mounted as %s", driveIndex, kMountName);
    return true;
}

void NtfsUsbManager::UnmountUSBDrive(int driveIndex) {
    if (driveIndex < 0 || driveIndex >= 3) {
        return;
    }
    if (!sMounted[driveIndex]) {
        return;
    }

    ntfsUnmount(kMountName, true);
    CloseDiscInterface();

    for (bool& mounted : sMounted) {
        mounted = false;
    }

    WHBLogPrintf("[ntfs] drive %d unmounted", driveIndex);
}

bool NtfsUsbManager::IsMounted(int driveIndex) {
    if (driveIndex < 0 || driveIndex >= 3) {
        return false;
    }
    return sMounted[driveIndex];
}

bool NtfsUsbManager::ProbeDrive(int driveIndex) {
    if (driveIndex < 0 || driveIndex >= 3) {
        return false;
    }

    // Nothing to detect while a volume is already mounted.
    for (bool mounted : sMounted) {
        if (mounted) {
            return false;
        }
    }

    if (!FilesystemManager::IsMochaInitialized()) {
        return false;
    }

    return HasMedia(driveIndex);
}

bool NtfsUsbManager::IsDriveAlive(int driveIndex) {
    if (driveIndex < 0 || driveIndex >= 3 || !sMounted[driveIndex]) {
        return false;
    }

    DIR* dir = opendir(kMountPath);
    if (!dir) {
        return false;
    }
    closedir(dir);
    return true;
}

void NtfsUsbManager::Shutdown() {
    for (int i = 0; i < 3; i++) {
        if (sMounted[i]) {
            UnmountUSBDrive(i);
        }
    }
}
