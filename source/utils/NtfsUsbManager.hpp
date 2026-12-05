#pragma once

class NtfsUsbManager {
public:
    static bool MountUSBDrive(int driveIndex = 1);
    static void UnmountUSBDrive(int driveIndex = 1);
    static bool IsMounted(int driveIndex = 1);
    static bool IsDriveAlive(int driveIndex);
    static bool ProbeDrive(int driveIndex);
    static void Shutdown();
private:
    static bool sMounted[3];
};
