#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void initLogging();
void deinitLogging();
void setFileLoggingEnabled(int enabled);
void removeLogFile();

#ifdef __cplusplus
}
#endif
