#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace wup {

enum ForwarderStep {
    kStepPrepare = 0,
    kStepCopySource = 1,
    kStepReadMeta = 2,
    kStepPack = 3,
    kStepInstall = 4,
    kStepCleanup = 5,
};

struct ForwarderInstallJob {
    std::atomic<int> stage{0};
    std::atomic<int> step{kStepPrepare};
    std::atomic<int> percent{0};
    std::atomic<bool> cancel{false};
    std::string sourceRealPath;
    bool toUsb = false;
    std::string titleName;
    uint32_t titleIdLow = 0;
    std::string error;
};

const char* ForwarderStepText(int step);

bool StartForwarderInstall(const std::shared_ptr<ForwarderInstallJob>& job);

}
