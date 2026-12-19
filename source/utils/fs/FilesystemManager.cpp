#include "FilesystemManager.hpp"
#include "FatUsbManager.hpp"
#include "NtfsUsbManager.hpp"
#include "../../filemanager/PathConverter.hpp"
#include "../config/Settings.hpp"
#include "../logger.h"
#include <mocha/mocha.h>
#include <mocha/fsa.h>
#include <whb/log.h>
#include <dirent.h>
#include <coreinit/time.h>
#include <coreinit/filesystem_fsa.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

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

    mountRes = MOCHA_RESULT_SUCCESS;
    if (!sDevoptabsInitialized) {
        // Gives the device path so Mocha can mount it and attach in Tiramisu
        mountRes = Mocha_MountFS("slccmpt01", "/dev/slccmpt01", "/vol/storage_slccmpt01");
        if (mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
            mountRes = Mocha_MountFS("slccmpt01", nullptr, "/vol/storage_slccmpt01");
        }
    }
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        DIR* testDir = opendir("slccmpt01:/");
        if (testDir) {
            closedir(testDir);
            if (!sDevoptabsInitialized)
                WHBLogPrintf("slccmpt01 mounted successfully");
            PathConverter::AddRootDirectory("slccmpt01");
        } else {
            WHBLogPrintf("slccmpt01 mount not accessible via FSA — cleaning up");
            if (!sDevoptabsInitialized)
                Mocha_UnmountFS("slccmpt01");
        }
    } else if (!sDevoptabsInitialized) {
        WHBLogPrintf("Failed to mount slccmpt01: %d", mountRes);
    }

    mountRes = MOCHA_RESULT_SUCCESS;
    if (!sDevoptabsInitialized) {

        // Gives the device path so Mocha can mount it and attach in Tiramisu
        mountRes = Mocha_MountFS("storage_slc", "/dev/slc01", "/vol/storage_slc01");
        if (mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
            mountRes = Mocha_MountFS("storage_slc", nullptr, "/vol/storage_slc01");
        }
    }
    if (mountRes == MOCHA_RESULT_SUCCESS || mountRes == MOCHA_RESULT_ALREADY_EXISTS) {
        if (!sDevoptabsInitialized)
            WHBLogPrintf("SLC filesystem mounted successfully");
        PathConverter::AddRootDirectory("storage_slc");
    } else {
        WHBLogPrintf("Failed to mount storage_slc: %d", mountRes);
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
    setFileLoggingEnabled(Settings::GetDebugLogEnabled() ? 1 : 0);
    return true;
}

void FilesystemManager::UnmountSdCard() {
    WHBLogPrintf("[sd] Unmounting SD card...");
    setFileLoggingEnabled(0);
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

static FSAClientHandle GetSdInfoClient() {
    static FSAClientHandle sInfoClient = -1;
    if (sInfoClient < 0) {
        sInfoClient = FSAAddClient(nullptr);
        if (sInfoClient < 0) {
            WHBLogPrintf("[sdspace] FSAAddClient failed: %d", sInfoClient);
            return -1;
        }
        MochaUtilsStatus status = Mocha_UnlockFSClientEx(sInfoClient);
        if (status != MOCHA_RESULT_SUCCESS) {
            WHBLogPrintf("[sdspace] Mocha_UnlockFSClientEx failed: %d", status);
            FSADelClient(sInfoClient);
            sInfoClient = -1;
        }
    }
    return sInfoClient;
}

namespace {

constexpr uint32_t kAromaFsPatchStart = 0x107F8200u;
constexpr uint32_t kAromaFsPatchEnd   = 0x107F9000u;
constexpr uint32_t kAromaFsWordCount  = (kAromaFsPatchEnd - kAromaFsPatchStart) / 4;

struct SdRawPatchSite {
    uint32_t addr[4];
    uint32_t orig[4];
};

struct SdRawUnblockState {
    SdRawPatchSite sites[4];
    int siteCount;
    bool scanned;
    bool active;
};

SdRawUnblockState g_sdRawUnblock = {{}, 0, false, false};
volatile bool g_sdSpaceStop = false;

bool DecodeMvnImmediate(uint32_t word, uint32_t& imm, uint32_t& rd) {
    if ((word & 0xFFFF0000u) != 0xE3E00000u) return false;
    rd = (word >> 12) & 0xFu;
    uint32_t rotate = (word >> 8) & 0xFu;
    uint32_t value = word & 0xFFu;
    uint32_t shift = (rotate * 2) & 31u;
    imm = shift == 0 ? value : ((value >> shift) | (value << (32 - shift)));
    return true;
}

bool DecodeStrbOffset(uint32_t word, uint32_t& rd, uint32_t& rn, uint32_t& offset) {
    if ((word & 0xFFF00000u) != 0xE5C00000u) return false;
    rd = (word >> 12) & 0xFu;
    rn = (word >> 16) & 0xFu;
    offset = word & 0xFFFu;
    return true;
}

bool ScanAromaSdRawHooks() {
    if (g_sdRawUnblock.scanned) {
        return g_sdRawUnblock.siteCount > 0;
    }
    static uint32_t words[kAromaFsWordCount];
    for (uint32_t i = 0; i < kAromaFsWordCount; i++) {
        if (Mocha_IOSUKernelRead32(kAromaFsPatchStart + i * 4, &words[i]) != MOCHA_RESULT_SUCCESS) {
            WHBLogPrintf("[sdspace] IOS read failed at 0x%08X", kAromaFsPatchStart + i * 4);
            return false;
        }
    }

    int found = 0;
    for (uint32_t i = 0; i + 6 <= kAromaFsWordCount && found < 4; i++) {
        uint32_t imm0 = 0, imm3 = 0, imm4 = 0;
        uint32_t rd0 = 0, rd1 = 0, rd2 = 0, rd3 = 0, rd4 = 0, rd5 = 0;
        uint32_t rn1 = 0, rn2 = 0, rn5 = 0;
        uint32_t off1 = 0, off2 = 0, off5 = 0;
        if (!DecodeMvnImmediate(words[i], imm0, rd0) || imm0 != 0x44) continue;
        if (!DecodeStrbOffset(words[i + 1], rd1, rn1, off1) || off1 != 29 || rd1 != rd0) continue;
        if (!DecodeStrbOffset(words[i + 2], rd2, rn2, off2) || off2 != 30 || rd2 != rd0 || rn2 != rn1) continue;
        if (!DecodeMvnImmediate(words[i + 3], imm3, rd3) || imm3 != 0x40 || rd3 != rd0) continue;
        if (!DecodeMvnImmediate(words[i + 4], imm4, rd4) || imm4 != 0x04) continue;
        if (!DecodeStrbOffset(words[i + 5], rd5, rn5, off5) || off5 != 31 || rd5 != rd3 || rn5 != rn1) continue;

        SdRawPatchSite& site = g_sdRawUnblock.sites[found];
        site.addr[0] = kAromaFsPatchStart + i * 4;
        site.addr[1] = site.addr[0] + 2 * 4;
        site.addr[2] = site.addr[0] + 3 * 4;
        site.addr[3] = site.addr[0] + 5 * 4;
        site.orig[0] = words[i];
        site.orig[1] = words[i + 2];
        site.orig[2] = words[i + 3];
        site.orig[3] = words[i + 5];
        found++;
        i += 5;
    }
    g_sdRawUnblock.siteCount = found;
    g_sdRawUnblock.scanned = true;
    return found > 0;
}

bool WriteWordVerified(uint32_t addr, uint32_t value) {
    if (Mocha_IOSUKernelWrite32(addr, value) != MOCHA_RESULT_SUCCESS) return false;
    uint32_t readBack = 0;
    return Mocha_IOSUKernelRead32(addr, &readBack) == MOCHA_RESULT_SUCCESS && readBack == value;
}

void RestoreSdRawWords(int doneWords) {
    for (int i = 0; i < doneWords; i++) {
        int s = i / 4;
        int w = i % 4;
        Mocha_IOSUKernelWrite32(g_sdRawUnblock.sites[s].addr[w], g_sdRawUnblock.sites[s].orig[w]);
    }
}

bool BeginSdRawAccess() {
    if (g_sdRawUnblock.active) return true;
    if (!ScanAromaSdRawHooks()) return false;
    int done = 0;
    for (int s = 0; s < g_sdRawUnblock.siteCount; s++) {
        const SdRawPatchSite& site = g_sdRawUnblock.sites[s];

        // Swap the mvn/store order so byte 29 gets 0xBF (SD raw open on).
        const uint32_t patched[4] = {site.orig[2], site.orig[3], site.orig[0], site.orig[1]};
        for (int w = 0; w < 4; w++) {
            uint32_t current = 0;
            if (Mocha_IOSUKernelRead32(site.addr[w], &current) != MOCHA_RESULT_SUCCESS ||
                current != site.orig[w]) {
                RestoreSdRawWords(done);
                return false;
            }
            if (!WriteWordVerified(site.addr[w], patched[w])) {
                RestoreSdRawWords(done);
                return false;
            }
            done++;
        }
    }
    g_sdRawUnblock.active = true;
    return true;
}

void EndSdRawAccess() {
    if (!g_sdRawUnblock.active) return;
    RestoreSdRawWords(g_sdRawUnblock.siteCount * 4);
    g_sdRawUnblock.active = false;
}

uint16_t Le16(const uint8_t* p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

uint32_t Le32(const uint8_t* p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

bool IsPowerOfTwo32(uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

bool LooksLikeFat32Boot(const uint8_t* b) {
    uint32_t bytesPerSector = Le16(b + 11);
    uint32_t sectorsPerCluster = b[13];
    uint32_t reservedSectors = Le16(b + 14);
    uint32_t numFats = b[16];
    uint32_t rootEntries = Le16(b + 17);
    uint32_t totalSectors = Le32(b + 32) != 0 ? Le32(b + 32) : Le16(b + 19);
    uint32_t fatSizeSectors = Le32(b + 36);
    if (bytesPerSector != 512) return false;
    if (!IsPowerOfTwo32(sectorsPerCluster) || sectorsPerCluster > 128) return false;
    if (reservedSectors == 0 || numFats == 0 || numFats > 4 || rootEntries != 0) return false;
    if (totalSectors == 0 || fatSizeSectors == 0) return false;
    return true;
}

bool ReadSdSectors(FSAClientHandle client, int32_t handle, uint64_t lba, uint32_t count, void* buffer) {
    FSError res = FSAEx_RawReadEx(client, buffer, 512, count, lba, handle);
    if (res != FS_ERROR_OK) {
        WHBLogPrintf("[sdspace] raw SD read failed: lba=%llu count=%u res=%d",
                     (unsigned long long)lba, count, res);
        return false;
    }
    return true;
}

bool ScanSdFat32FreeSpace(FSAClientHandle client, int32_t handle, uint64_t totalBytes, uint64_t& freeBytes) {
    freeBytes = 0;
    constexpr uint32_t kSectorSize = 512;
    constexpr uint32_t kChunkSectors = 128;
    uint8_t* bootSector = (uint8_t*)aligned_alloc(0x40, kSectorSize);
    uint8_t* fatBuffer = (uint8_t*)aligned_alloc(0x40, kChunkSectors * kSectorSize);
    if (!bootSector || !fatBuffer) {
        free(bootSector);
        free(fatBuffer);
        return false;
    }

    bool result = false;
    do {
        if (!ReadSdSectors(client, handle, 0, 1, bootSector)) break;
        if (bootSector[510] != 0x55 || bootSector[511] != 0xAA) {
            WHBLogPrintf("[sdspace] SD boot sector signature missing");
            break;
        }
        uint64_t baseLba = 0;
        if (!LooksLikeFat32Boot(bootSector)) {
            WHBLogPrintf("[sdspace] boot sector: bps=%u spc=%u rsv=%u nf=%u root=%u tot32=%u tot16=%u fatsz=%u",
                         (unsigned)Le16(bootSector + 11), (unsigned)bootSector[13],
                         (unsigned)Le16(bootSector + 14), (unsigned)bootSector[16],
                         (unsigned)Le16(bootSector + 17), (unsigned)Le32(bootSector + 32),
                         (unsigned)Le16(bootSector + 19), (unsigned)Le32(bootSector + 36));
            WHBLogPrintf("[sdspace] boot head: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
                         bootSector[0], bootSector[1], bootSector[2], bootSector[3],
                         bootSector[4], bootSector[5], bootSector[6], bootSector[7],
                         bootSector[8], bootSector[9], bootSector[10], bootSector[11],
                         bootSector[12], bootSector[13], bootSector[14], bootSector[15]);

            // Try MBR partition entries. Prefer FAT32 types, then try all
            // non-empty entries in case the type byte is not standard.
            uint64_t candidates[8];
            int candidateCount = 0;
            for (int pass = 0; pass < 2 && candidateCount == 0; pass++) {
                for (int i = 0; i < 4 && candidateCount < 8; i++) {
                    const uint8_t* entry = bootSector + 446 + i * 16;
                    uint8_t type = entry[4];
                    uint32_t lba = Le32(entry + 8);
                    uint32_t sectors = Le32(entry + 12);
                    if (pass == 0) {
                        if ((type == 0x0B || type == 0x0C) && lba != 0) {
                            candidates[candidateCount++] = lba;
                        }
                    } else {
                        if (type != 0 && lba != 0 && sectors != 0) {
                            candidates[candidateCount++] = lba;
                        }
                    }
                }
            }
            for (int i = 0; i < 4; i++) {
                const uint8_t* entry = bootSector + 446 + i * 16;
                WHBLogPrintf("[sdspace] mbr[%d]: type=0x%02X lba=%u sectors=%u",
                             i, (unsigned)entry[4], (unsigned)Le32(entry + 8),
                             (unsigned)Le32(entry + 12));
            }
            bool foundPartition = false;
            for (int i = 0; i < candidateCount; i++) {
                uint64_t partitionLba = candidates[i];
                if (!ReadSdSectors(client, handle, partitionLba, 1, bootSector)) continue;
                if (bootSector[510] == 0x55 && bootSector[511] == 0xAA &&
                    LooksLikeFat32Boot(bootSector)) {
                    baseLba = partitionLba;
                    foundPartition = true;
                    break;
                }
            }
            if (!foundPartition) {
                WHBLogPrintf("[sdspace] no FAT32 partition found");
                break;
            }
        }

        uint32_t bytesPerSector = Le16(bootSector + 11);
        uint32_t sectorsPerCluster = bootSector[13];
        uint32_t reservedSectors = Le16(bootSector + 14);
        uint32_t numFats = bootSector[16];
        uint32_t rootEntries = Le16(bootSector + 17);
        uint64_t totalSectors = Le32(bootSector + 32);
        if (totalSectors == 0) totalSectors = Le16(bootSector + 19);
        uint32_t fatSizeSectors = Le32(bootSector + 36);
        uint64_t rootDirSectors = ((uint64_t)rootEntries * 32 + bytesPerSector - 1) / bytesPerSector;
        uint64_t firstDataSector = (uint64_t)reservedSectors +
                                   (uint64_t)numFats * fatSizeSectors +
                                   rootDirSectors;
        if (totalSectors <= firstDataSector) {
            WHBLogPrintf("[sdspace] bad FAT32 geometry");
            break;
        }
        uint64_t totalClusters = (totalSectors - firstDataSector) / sectorsPerCluster;
        uint64_t maxClusters = (uint64_t)fatSizeSectors * bytesPerSector / 4;
        if (maxClusters < 2) break;
        maxClusters -= 2;
        if (totalClusters > maxClusters) totalClusters = maxClusters;
        if (totalClusters == 0) break;

        uint64_t fatStartLba = baseLba + reservedSectors;
        uint64_t lastEntry = totalClusters + 2;
        uint64_t entriesPerSector = bytesPerSector / 4;
        uint64_t sectorsToRead = (lastEntry * 4 + bytesPerSector - 1) / bytesPerSector;
        if (sectorsToRead > fatSizeSectors) sectorsToRead = fatSizeSectors;
        uint64_t freeClusters = 0;
        bool finished = false;
        bool readOk = true;
        for (uint64_t fatSector = 0; fatSector < sectorsToRead && !finished; ) {
            if (g_sdSpaceStop) {
                WHBLogPrintf("[sdspace] raw FAT scan cancelled");
                break;
            }
            uint64_t remaining = sectorsToRead - fatSector;
            uint32_t chunk = (uint32_t)(remaining > kChunkSectors ? kChunkSectors : remaining);
            if (!ReadSdSectors(client, handle, fatStartLba + fatSector, chunk, fatBuffer)) {
                readOk = false;
                break;
            }
            for (uint32_t s = 0; s < chunk && !finished; s++) {
                const uint8_t* sector = fatBuffer + (size_t)s * bytesPerSector;
                for (uint32_t e = 0; e < entriesPerSector; e++) {
                    uint64_t index = (fatSector + s) * entriesPerSector + e;
                    if (index < 2) continue;
                    if (index >= lastEntry) {
                        finished = true;
                        break;
                    }
                    uint32_t value = Le32(sector + (size_t)e * 4) & 0x0FFFFFFFu;
                    if (value == 0) freeClusters++;
                }
            }
            if (!readOk) break;
            fatSector += chunk;
        }
        if (!readOk) break;

        uint64_t scannedFree = freeClusters * (uint64_t)sectorsPerCluster * bytesPerSector;
        if (totalBytes != 0 && scannedFree > totalBytes) {
            WHBLogPrintf("[sdspace] scan gave too much free space");
            break;
        }
        freeBytes = scannedFree;
        result = true;
    } while (false);

    free(bootSector);
    free(fatBuffer);
    return result;
}

}

// Free space comes from a read-only scan of FAT through the raw SD device.
// FSAGetFreeSpaceSize for the SD card stalls the file manager: it blocks IOS-FS
void FilesystemManager::StopSdSpaceScan() {
    g_sdSpaceStop = true;
}

bool FilesystemManager::GetSdSpace(uint64_t& freeBytes, uint64_t& totalBytes, bool& freeKnown) {
    freeBytes = 0;
    totalBytes = 0;
    freeKnown = false;
    if (g_sdSpaceStop) return false;

    FSAClientHandle client = GetSdInfoClient();
    if (client < 0) return false;

    FSADeviceInfo info;
    memset(&info, 0, sizeof(info));
    FSError res = FSAGetDeviceInfo(client, "/vol/external01", &info);
    if (res < 0) {
        WHBLogPrintf("[sdspace] FSAGetDeviceInfo failed: %d", res);
        return false;
    }
    if (info.deviceSectorSize == 0 || info.deviceSizeInSectors == 0) {
        WHBLogPrintf("[sdspace] bad device info: sectors=%llu size=%u",
                     (unsigned long long)info.deviceSizeInSectors,
                     (unsigned)info.deviceSectorSize);
        return false;
    }
    totalBytes = info.deviceSizeInSectors * info.deviceSectorSize;
    if (totalBytes == 0) return false;

    static uint64_t sFreeCacheBytes = 0;
    static uint64_t sFreeCacheTotal = 0;
    static uint64_t sFreeCacheTick = 0;
    static bool sRawOkLogged = false;
    static bool sRawFailLogged = false;
    static bool sRawPatchFailLogged = false;
    constexpr uint64_t kRawFreeCacheMs = 15000;
    const uint64_t now = OSTicksToMilliseconds(OSGetSystemTime());
    if (sFreeCacheTick != 0 && sFreeCacheTotal == totalBytes &&
        now >= sFreeCacheTick && now - sFreeCacheTick < kRawFreeCacheMs) {
        freeBytes = sFreeCacheBytes;
        freeKnown = true;
        return true;
    }

    uint64_t scannedFree = 0;
    bool scanOk = false;
    int32_t rawHandle = -1;
    bool patched = false;
    FSError rawRes = FSAEx_RawOpenEx(client, "/dev/sdcard01", &rawHandle);
    if (rawRes < 0) {
        
        if (BeginSdRawAccess()) {
            patched = true;
            rawRes = FSAEx_RawOpenEx(client, "/dev/sdcard01", &rawHandle);
        } else if (!sRawPatchFailLogged) {
            sRawPatchFailLogged = true;
            WHBLogPrintf("[sdspace] raw SD unblock patch not found");
        }
    }
    if (rawRes >= 0) {
        scanOk = ScanSdFat32FreeSpace(client, rawHandle, totalBytes, scannedFree);
        FSAEx_RawCloseEx(client, rawHandle);
    } else if (!sRawFailLogged) {
        sRawFailLogged = true;
        WHBLogPrintf("[sdspace] raw SD open failed: %d", rawRes);
    }
    if (patched) EndSdRawAccess();

    if (scanOk) {
        freeBytes = scannedFree;
        freeKnown = true;
        sFreeCacheBytes = scannedFree;
        sFreeCacheTotal = totalBytes;
        sFreeCacheTick = now;
        if (!sRawOkLogged) {
            sRawOkLogged = true;
            WHBLogPrintf("[sdspace] raw FAT scan ok: free=%llu total=%llu",
                         (unsigned long long)freeBytes,
                         (unsigned long long)totalBytes);
        }
    }
    return true;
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
    setFileLoggingEnabled(0);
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
