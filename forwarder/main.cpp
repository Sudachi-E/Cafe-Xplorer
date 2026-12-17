#include <coreinit/cache.h>
#include <coreinit/screen.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <mocha/mocha.h>
#include <rpxloader/rpxloader.h>
#include <whb/proc.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

namespace {

void ShowError(const char* line1, const char* line2) {
    OSScreenInit();
    const uint32_t size = OSScreenGetBufferSizeEx(SCREEN_TV);
    void* buffer = memalign(0x100, size);
    if (buffer) {
        OSScreenSetBufferEx(SCREEN_TV, buffer);
        OSScreenSetBufferEx(SCREEN_DRC, buffer);
    }
    OSScreenEnableEx(SCREEN_TV, TRUE);
    OSScreenEnableEx(SCREEN_DRC, TRUE);

    for (int i = 0; i < 2; i++) {
        OSScreenClearBufferEx(SCREEN_TV, 0);
        OSScreenClearBufferEx(SCREEN_DRC, 0);
        OSScreenPutFontEx(SCREEN_TV, 2, 2, line1);
        OSScreenPutFontEx(SCREEN_TV, 2, 3, line2);
        OSScreenPutFontEx(SCREEN_DRC, 2, 2, line1);
        OSScreenPutFontEx(SCREEN_DRC, 2, 3, line2);
        if (buffer) {
            DCFlushRange(buffer, size);
        }
        OSScreenFlipBuffersEx(SCREEN_TV);
        OSScreenFlipBuffersEx(SCREEN_DRC);
    }

    OSSleepTicks(OSSecondsToTicks(5));
    OSScreenShutdown();
    if (buffer) {
        free(buffer);
    }
}

void Trim(char* text) {
    size_t length = std::strlen(text);
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r' ||
                          text[length - 1] == ' ' || text[length - 1] == '\t')) {
        text[--length] = '\0';
    }
    char* start = text;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
        start++;
    }
    if (start != text) {
        std::memmove(text, start, std::strlen(start) + 1);
    }
}

} // namespace

int main(int argc, char** argv) {
    WHBProcInit();

    if (Mocha_InitLibrary() != MOCHA_RESULT_SUCCESS) {
        ShowError("Forwarder error", "Mocha is not available. Start Aroma.");
        WHBProcShutdown();
        return 0;
    }

    if (Mocha_MountFS("storage_sd", nullptr, "/vol/external01") != MOCHA_RESULT_SUCCESS) {
        ShowError("Forwarder error", "Could not mount the SD card.");
        Mocha_DeInitLibrary();
        WHBProcShutdown();
        return 0;
    }

    const uint64_t titleId = OSGetTitleID();
    char configPath[96];
    std::snprintf(configPath, sizeof(configPath), "storage_sd:/wiiu/forwarders/%08X.txt",
                  static_cast<uint32_t>(titleId & 0xFFFFFFFFULL));

    FILE* file = std::fopen(configPath, "rb");
    if (!file) {
        ShowError("Forwarder error", "The forwarder config file is missing.");
        Mocha_UnmountFS("storage_sd");
        Mocha_DeInitLibrary();
        WHBProcShutdown();
        return 0;
    }

    char path[512];
    const size_t length = std::fread(path, 1, sizeof(path) - 1, file);
    std::fclose(file);
    path[length] = '\0';
    Trim(path);

    if (path[0] == '\0') {
        ShowError("Forwarder error", "The forwarder config file is empty.");
        Mocha_UnmountFS("storage_sd");
        Mocha_DeInitLibrary();
        WHBProcShutdown();
        return 0;
    }

    if (RPXLoader_InitLibrary() != RPX_LOADER_RESULT_SUCCESS) {
        ShowError("Forwarder error", "RPXLoader is not available. Start Aroma.");
        Mocha_UnmountFS("storage_sd");
        Mocha_DeInitLibrary();
        WHBProcShutdown();
        return 0;
    }

    const RPXLoaderStatus status = RPXLoader_LaunchHomebrew(path);
    if (status != RPX_LOADER_RESULT_SUCCESS) {
        RPXLoader_DeInitLibrary();
        ShowError("Forwarder error", "Could not start the homebrew. Check the file on the SD card.");
        Mocha_UnmountFS("storage_sd");
        Mocha_DeInitLibrary();
        WHBProcShutdown();
        return 0;
    }

    while (WHBProcIsRunning()) {
        OSSleepTicks(OSMillisecondsToTicks(100));
    }

    RPXLoader_DeInitLibrary();
    Mocha_UnmountFS("storage_sd");
    Mocha_DeInitLibrary();
    WHBProcShutdown();
    return 0;
}
