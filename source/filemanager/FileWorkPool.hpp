#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace FileWorkPool {

struct Job {
    std::function<void()> fn;
    std::atomic<bool> done{false};
};

std::shared_ptr<Job> Submit(std::function<void()> fn);
void WaitFor(const std::shared_ptr<Job>& job, const std::function<void()>& onTick = nullptr,
             int tickMs = 16);
void RunParallel(std::vector<std::function<void()>> tasks);
void Shutdown();

}
