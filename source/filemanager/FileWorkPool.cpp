#include "FileWorkPool.hpp"

#include <algorithm>
#include <coreinit/thread.h>
#include <deque>
#include <mutex>
#include <unistd.h>

namespace {

constexpr int kWorkerCount = 3;
constexpr size_t kWorkerStackSize = 1024 * 1024;

struct Batch {
    std::vector<std::function<void()>> tasks;
    std::atomic<size_t> next{0};
    std::atomic<size_t> finished{0};
};

struct PoolState {
    std::mutex mutex;
    std::vector<std::shared_ptr<Batch>> batches;
    std::deque<std::shared_ptr<FileWorkPool::Job>> jobs;
    std::vector<OSThread*> threads;
    std::vector<uint8_t*> stacks;
    bool started = false;
    bool shutdown = false;

    bool TryRunOne() {
        std::shared_ptr<Batch> batch;
        size_t index = 0;
        std::shared_ptr<FileWorkPool::Job> job;
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& candidate : batches) {
                size_t i = candidate->next.fetch_add(1);
                if (i < candidate->tasks.size()) {
                    batch = candidate;
                    index = i;
                    break;
                }
            }
            if (!batch && !jobs.empty()) {
                job = jobs.front();
                jobs.pop_front();
            }
        }
        if (batch) {
            try {
                batch->tasks[index]();
            } catch (...) {
            }
            batch->finished.fetch_add(1);
            return true;
        }
        if (job) {
            try {
                job->fn();
            } catch (...) {
            }
            job->done.store(true);
            return true;
        }
        return false;
    }
};

PoolState* GetPool() {
    static PoolState* pool = new PoolState();
    return pool;
}

int WorkerEntry(int argc, const char**) {
    (void)argc;
    PoolState& pool = *GetPool();
    while (true) {
        while (pool.TryRunOne()) {
        }
        {
            std::lock_guard<std::mutex> lock(pool.mutex);
            if (pool.shutdown) {
                break;
            }
        }
        usleep(1000);
    }
    return 0;
}

void EnsureStartedLocked(PoolState& pool) {
    if (pool.started) {
        return;
    }
    pool.started = true;
    pool.shutdown = false;
    for (int i = 0; i < kWorkerCount; i++) {
        OSThread* thread = new OSThread();
        uint8_t* stack = new uint8_t[kWorkerStackSize];
        if (!OSCreateThread(thread, (OSThreadEntryPointFn)WorkerEntry, 0, nullptr,
                            stack + kWorkerStackSize, kWorkerStackSize, 16,
                            OS_THREAD_ATTRIB_AFFINITY_ANY)) {
            delete thread;
            delete[] stack;
            continue;
        }
        OSResumeThread(thread);
        pool.threads.push_back(thread);
        pool.stacks.push_back(stack);
    }
}

}

namespace FileWorkPool {

std::shared_ptr<Job> Submit(std::function<void()> fn) {
    auto job = std::make_shared<Job>();
    job->fn = std::move(fn);
    PoolState& pool = *GetPool();
    bool hasWorkers = false;
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        EnsureStartedLocked(pool);
        pool.jobs.push_back(job);
        hasWorkers = !pool.threads.empty();
    }
    if (!hasWorkers) {
        job->fn();
        job->done.store(true);
    }
    return job;
}

void WaitFor(const std::shared_ptr<Job>& job, const std::function<void()>& onTick, int tickMs) {
    if (!job) {
        return;
    }
    const int sleepMs = tickMs > 0 ? tickMs : 1;
    while (!job->done.load()) {
        if (onTick) {
            onTick();
        }
        usleep(static_cast<useconds_t>(sleepMs) * 1000u);
    }
}

void RunParallel(std::vector<std::function<void()>> tasks) {
    if (tasks.empty()) {
        return;
    }
    auto batch = std::make_shared<Batch>();
    batch->tasks = std::move(tasks);
    const size_t total = batch->tasks.size();
    PoolState& pool = *GetPool();
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        EnsureStartedLocked(pool);
        pool.batches.push_back(batch);
    }
    while (true) {
        size_t index = batch->next.fetch_add(1);
        if (index >= total) {
            break;
        }
        try {
            batch->tasks[index]();
        } catch (...) {
        }
        batch->finished.fetch_add(1);
    }
    while (batch->finished.load() < total) {
        usleep(1000);
    }
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        auto& list = pool.batches;
        list.erase(std::remove(list.begin(), list.end(), batch), list.end());
    }
}

void Shutdown() {
    PoolState& pool = *GetPool();
    std::vector<OSThread*> threads;
    std::vector<uint8_t*> stacks;
    {
        std::lock_guard<std::mutex> lock(pool.mutex);
        if (!pool.started) {
            return;
        }
        pool.shutdown = true;
        threads = pool.threads;
        stacks = pool.stacks;
        pool.threads.clear();
        pool.stacks.clear();
        pool.batches.clear();
        pool.jobs.clear();
        pool.started = false;
    }
    for (OSThread* thread : threads) {
        int result = 0;
        OSJoinThread(thread, &result);
        delete thread;
    }
    for (uint8_t* stack : stacks) {
        delete[] stack;
    }
}

}
