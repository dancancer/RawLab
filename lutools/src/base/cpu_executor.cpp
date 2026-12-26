#include "base/cpu_executor.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif

namespace sony2fuji {
namespace {

constexpr int kDefaultMaxBudget = 8;
constexpr int kHardMaxThreads = 64;

std::atomic<int> gTestMaxThreads{0};
thread_local int tlsWorkerDepth = 0;

struct WorkerDepthGuard {
    WorkerDepthGuard() { ++tlsWorkerDepth; }
    ~WorkerDepthGuard() { --tlsWorkerDepth; }
};

int parseEnvMaxThreads() {
    const char* raw = std::getenv("SONY2FUJI_MAX_THREADS");
    if (!raw || !*raw) {
        return 0;
    }
    char* end = nullptr;
    const long parsed = std::strtol(raw, &end, 10);
    if (end == raw || parsed <= 0) {
        return 0;
    }
    return static_cast<int>(std::min<long>(parsed, kHardMaxThreads));
}

int defaultHardwareBudget() {
    static const int cached = []() {
        const int envOverride = parseEnvMaxThreads();
        if (envOverride > 0) {
            return std::clamp(envOverride, 1, kHardMaxThreads);
        }
        const unsigned int hw = std::thread::hardware_concurrency();
        const int detected = hw > 0 ? static_cast<int>(hw) : 1;
        return std::clamp(detected, 1, kDefaultMaxBudget);
    }();
    return cached;
}

template <typename JobFn>
void executeWithChunkStealing(size_t totalChunks, int threads, JobFn&& runChunk) {
    if (totalChunks == 0) {
        return;
    }
    if (totalChunks == 1 || threads <= 1 || tlsWorkerDepth > 0) {
        WorkerDepthGuard guard;
        for (size_t chunk = 0; chunk < totalChunks; ++chunk) {
            runChunk(chunk);
        }
        return;
    }

#ifdef __APPLE__
    const size_t workerSlots = std::min<size_t>(static_cast<size_t>(threads), totalChunks);
    struct AppleState {
        std::atomic<size_t> nextChunk{0};
        size_t totalChunks = 0;
        JobFn* runChunk = nullptr;
    } state;
    state.totalChunks = totalChunks;
    state.runChunk = &runChunk;

    dispatch_queue_t queue = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    dispatch_apply_f(
        workerSlots,
        queue,
        &state,
        [](void* ctx, size_t) {
            auto* s = static_cast<AppleState*>(ctx);
            WorkerDepthGuard guard;
            for (;;) {
                const size_t chunk = s->nextChunk.fetch_add(1, std::memory_order_relaxed);
                if (chunk >= s->totalChunks) {
                    break;
                }
                (*s->runChunk)(chunk);
            }
        });
#else
    struct JobDescriptor {
        std::atomic<size_t> nextChunk{0};
        size_t totalChunks = 0;
        void (*run)(void* context, size_t chunk) = nullptr;
        void* context = nullptr;
    };

    class PersistentPool {
    public:
        PersistentPool() = default;
        ~PersistentPool() {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                stopping_ = true;
                workCv_.notify_all();
            }
            for (std::thread& worker : workers_) {
                if (worker.joinable()) {
                    worker.join();
                }
            }
        }

        void dispatch(JobDescriptor& job, int threads) {
            std::unique_lock<std::mutex> acquireLock(acquireMutex_, std::try_to_lock);
            if (!acquireLock.owns_lock()) {
                WorkerDepthGuard guard;
                runJob(job);
                return;
            }

            const size_t desiredWorkers = static_cast<size_t>(
                std::min<size_t>(static_cast<size_t>(std::max(0, threads - 1)), job.totalChunks - 1));
            if (desiredWorkers == 0) {
                WorkerDepthGuard guard;
                runJob(job);
                return;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                ensureWorkersLocked(desiredWorkers);
                ++generation_;
                allowedWorkers_ = desiredWorkers;
                admittedWorkers_ = 0;
                activeWorkers_ = 0;
                currentJob_ = &job;
            }
            workCv_.notify_all();

            {
                WorkerDepthGuard guard;
                runJob(job);
            }

            std::unique_lock<std::mutex> lock(mutex_);
            doneCv_.wait(lock, [&]() { return activeWorkers_ == 0; });
            currentJob_ = nullptr;
        }

    private:
        static void runJob(JobDescriptor& job) {
            for (;;) {
                const size_t chunk = job.nextChunk.fetch_add(1, std::memory_order_relaxed);
                if (chunk >= job.totalChunks) {
                    break;
                }
                job.run(job.context, chunk);
            }
        }

        void ensureWorkersLocked(size_t needed) {
            while (workers_.size() < needed) {
                workers_.emplace_back([this]() { workerLoop(); });
            }
        }

        void workerLoop() {
            uint64_t seenGeneration = 0;
            std::unique_lock<std::mutex> lock(mutex_);
            for (;;) {
                workCv_.wait(lock, [&]() {
                    if (stopping_) {
                        return true;
                    }
                    return currentJob_ != nullptr && seenGeneration != generation_;
                });
                if (stopping_) {
                    return;
                }
                seenGeneration = generation_;
                if (admittedWorkers_ >= allowedWorkers_) {
                    continue;
                }
                JobDescriptor* job = currentJob_;
                ++admittedWorkers_;
                ++activeWorkers_;
                lock.unlock();

                {
                    WorkerDepthGuard guard;
                    runJob(*job);
                }

                lock.lock();
                if (--activeWorkers_ == 0) {
                    doneCv_.notify_all();
                }
            }
        }

        std::mutex acquireMutex_;
        std::mutex mutex_;
        std::condition_variable workCv_;
        std::condition_variable doneCv_;
        std::vector<std::thread> workers_;
        JobDescriptor* currentJob_ = nullptr;
        uint64_t generation_ = 0;
        size_t allowedWorkers_ = 0;
        size_t admittedWorkers_ = 0;
        size_t activeWorkers_ = 0;
        bool stopping_ = false;
    };

    static PersistentPool pool;
    JobDescriptor job;
    job.totalChunks = totalChunks;
    job.context = &runChunk;
    job.run = [](void* ctx, size_t chunk) { (*static_cast<JobFn*>(ctx))(chunk); };
    pool.dispatch(job, threads);
#endif
}

// An exception must not leave a chunk directly: on a worker or inside libdispatch it terminates the process, and on the
// calling thread it would unwind the stack that the other workers still use. Keep the first one, let every thread run
// out of chunks, and rethrow on the calling thread.
template <typename JobFn>
void executeChunks(size_t totalChunks, int threads, JobFn&& runChunk) {
    std::atomic<bool> failed{false};
    std::exception_ptr failure;
    executeWithChunkStealing(totalChunks, threads, [&](size_t chunk) {
        if (failed.load(std::memory_order_acquire)) {
            return;
        }
        try {
            runChunk(chunk);
        } catch (...) {
            if (!failed.exchange(true, std::memory_order_acq_rel)) {
                failure = std::current_exception();
            }
        }
    });
    if (failure) {
        std::rethrow_exception(failure);
    }
}

}

int CpuExecutor::budget() {
    const int testOverride = gTestMaxThreads.load(std::memory_order_acquire);
    if (testOverride > 0) {
        return std::clamp(testOverride, 1, kHardMaxThreads);
    }
    return defaultHardwareBudget();
}

int CpuExecutor::effectiveThreads(int callerThreadCap) {
    int threads = budget();
    if (callerThreadCap > 0) {
        threads = std::min(threads, callerThreadCap);
    }
    return std::max(1, threads);
}

int CpuExecutor::subBudget() {
    if (inWorker()) {
        return 1;
    }
    return std::clamp(effectiveThreads(), 1, kDefaultMaxBudget);
}

int CpuExecutor::aiIntraOpThreads() {
    if (inWorker()) {
        return 1;
    }
    return std::clamp(effectiveThreads(), 1, kDefaultMaxBudget);
}

uint32_t CpuExecutor::recommendedConcurrency(ExecutorStageKind stageKind) noexcept {
    const int total = std::max(1, budget());
    switch (stageKind) {
        case ExecutorStageKind::Decode:
        case ExecutorStageKind::Encode: {
            const int half = std::max(2, total / 2);
            return static_cast<uint32_t>(std::clamp(half, 1, total));
        }
        case ExecutorStageKind::Develop:
            return 1u;
        case ExecutorStageKind::All:
        default:
            return static_cast<uint32_t>(total);
    }
}

uint32_t CpuExecutor::recommendedConcurrency(uint32_t stageKind) noexcept {
    return recommendedConcurrency(static_cast<ExecutorStageKind>(stageKind));
}

bool CpuExecutor::inWorker() {
    return tlsWorkerDepth > 0;
}

void CpuExecutor::parallelForRanges(size_t itemCount, size_t minGrain, void* context, RangeCallback callback) {
    parallelForRangesWithCap(itemCount, minGrain, 0, context, callback);
}

void CpuExecutor::parallelForRangesWithCap(
    size_t itemCount, size_t minGrain, int callerThreadCap, void* context, RangeCallback callback) {
    if (itemCount == 0 || callback == nullptr) {
        return;
    }
    const size_t grain = std::max<size_t>(1, minGrain);
    const size_t totalChunks = (itemCount + grain - 1) / grain;
    const int threads = effectiveThreads(callerThreadCap);

    executeChunks(totalChunks, threads, [&](size_t chunk) {
        const size_t begin = chunk * grain;
        const size_t end = std::min<size_t>(itemCount, begin + grain);
        callback(context, begin, end);
    });
}

void CpuExecutor::parallelForC(void* context, int count, CTaskCallback callback) {
    if (count <= 0 || callback == nullptr) {
        return;
    }
    const int threads = effectiveThreads();
    executeChunks(static_cast<size_t>(count), threads, [&](size_t index) {
        callback(context, static_cast<int>(index));
    });
}

void CpuExecutor::setMaxThreadsForTesting(int maxThreads) {
    gTestMaxThreads.store(maxThreads > 0 ? std::clamp(maxThreads, 1, kHardMaxThreads) : 0, std::memory_order_release);
}

int CpuExecutor::maxThreadsForTesting() {
    return gTestMaxThreads.load(std::memory_order_acquire);
}

CpuExecutor::ScopedMaxThreads::ScopedMaxThreads(int maxThreads)
    : previous_(CpuExecutor::maxThreadsForTesting()) {
    CpuExecutor::setMaxThreadsForTesting(maxThreads);
}

CpuExecutor::ScopedMaxThreads::~ScopedMaxThreads() {
    CpuExecutor::setMaxThreadsForTesting(previous_);
}

}
