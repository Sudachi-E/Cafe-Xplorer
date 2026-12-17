#include "logger.h"
#include <coreinit/debug.h>
#include <whb/log.h>
#include <whb/log_udp.h>
#include <whb/log_cafe.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static const char *kLogFilePath = "storage_sd:/wiiu/apps/Cafe-Xplorer/Cafe-Xplorer.log";
static volatile int g_fileLoggingEnabled = 0;
static int g_logFileStarted = 0;
static FILE *g_logFile = NULL;

static void FileLogHandler(const char *msg) {
    if (!g_fileLoggingEnabled || !g_logFile || !msg) {
        return;
    }
    fputs(msg, g_logFile);
    size_t length = strlen(msg);
    if (length == 0 || msg[length - 1] != '\n') {
        fputc('\n', g_logFile);
    }
    fflush(g_logFile);
}

void initLogging() {
    WHBLogUdpInit();
    WHBLogCafeInit();
    WHBAddLogHandler(FileLogHandler);
    WHBLogPrint("Logging initialized (UDP + Cafe console)");
}

void deinitLogging() {
    WHBLogPrint("Logging shutting down");
    WHBRemoveLogHandler(FileLogHandler);
    setFileLoggingEnabled(0);
    WHBLogUdpDeinit();
    WHBLogCafeDeinit();
}

void setFileLoggingEnabled(int enabled) {
    if (enabled) {
        if (g_fileLoggingEnabled) {
            return;
        }
        if (!g_logFile) {
            mkdir("storage_sd:/wiiu/apps/Cafe-Xplorer", 0777);
            g_logFile = fopen(kLogFilePath, g_logFileStarted ? "a" : "w");
            if (g_logFile) {
                g_logFileStarted = 1;
            }
        }
        if (!g_logFile) {
            WHBLogPrintf("Could not open log file: %s", kLogFilePath);
            return;
        }
        g_fileLoggingEnabled = 1;
        fputs("---- Cafe-Xplorer logging enabled ----\n", g_logFile);
        fflush(g_logFile);
    } else {
        if (g_logFile) {
            if (g_fileLoggingEnabled) {
                fputs("---- Cafe-Xplorer logging disabled ----\n", g_logFile);
                fflush(g_logFile);
            }
            fclose(g_logFile);
            g_logFile = NULL;
        }
        g_fileLoggingEnabled = 0;
    }
}

void removeLogFile() {
    if (g_logFile) {
        fclose(g_logFile);
        g_logFile = NULL;
    }
    g_fileLoggingEnabled = 0;
    g_logFileStarted = 0;
    remove(kLogFilePath);
}
