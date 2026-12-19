#pragma once
#include <cstdint>
#include <string>

class FilesystemManager {
public:
    enum class SdCardEvent {
        None,
        Removed,
        Inserted
    };

    static void Initialize();
    static void MountAllFilesystems();
    static bool MountFatUsb();
    static bool MountSdCard();
    static void UnmountSdCard();
    static bool IsSdCardMounted();
    static bool GetSdSpace(uint64_t& freeBytes, uint64_t& totalBytes, bool& freeKnown);
    static void StopSdSpaceScan();
    static SdCardEvent PollSdCard();
    static void UnmountFatUsb();
    static bool IsFatUsbMounted();
    static bool IsNtfsUsbMounted();
    static bool PollDrives();
    static void UnmountAllFilesystems();
    static void Shutdown();
    static bool IsMochaInitialized();
private:
    static bool sMochaInitialized;
    static int sFatUsbDriveIndex;
    static int sNtfsUsbDriveIndex;
    static bool sWfsMounted[2];
    static uint64_t sLastPollTick;
    static uint64_t sLastWfsPollTick;
    static bool sSdMounted;
    static bool sSdAwaitingInsert;
    static int sSdFailCount;
    static uint64_t sLastSdPollTick;
};
