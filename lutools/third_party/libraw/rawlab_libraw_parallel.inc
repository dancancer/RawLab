/*
 * Shared bounded parallel dispatcher for RawLab LibRaw patches.
 * Supports:
 *   1. Host C parallel hook (CpuExecutor::parallelForC via rawlab_libraw_set_parallel_for)
 *   2. OpenMP when LIBRAW_USE_OPENMP is active and no host hook is registered
 *   3. Apple GCD dispatch_apply_f with concurrency capping
 *   4. Portable lazy persistent bounded worker pool (Android / Windows / Linux non-OpenMP)
 *
 * Available under LGPL-2.1 or CDDL-1.0, as with the original LibRaw source.
 */
#ifndef RAWLAB_LIBRAW_PARALLEL_INC
#define RAWLAB_LIBRAW_PARALLEL_INC

typedef void (*RawlabLibRawTaskFn)(void *context, int index);
typedef void (*RawlabLibRawParallelForFn)(void *context, int count, RawlabLibRawTaskFn task);

#ifdef __cplusplus
extern "C" {
#endif
DllDef void rawlab_libraw_set_parallel_for(RawlabLibRawParallelForFn callback);
DllDef void rawlab_libraw_set_max_threads(int max_threads);
#ifdef __cplusplus
}
#endif

int rawlab_libraw_effective_max_threads();
void rawlab_libraw_parallel_for(int count, void *context, RawlabLibRawTaskFn task);

template <typename Fn>
inline void rawlab_libraw_parallel_for_each(int count, Fn &&fn) {
    if (count <= 0) {
        return;
    }
    struct Adapter {
        static void invoke(void *ctx, int index) {
            (*static_cast<Fn *>(ctx))(index);
        }
    };
    rawlab_libraw_parallel_for(count, const_cast<void *>(static_cast<const void *>(&fn)), &Adapter::invoke);
}

#ifdef RAWLAB_LIBRAW_PARALLEL_IMPL

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__APPLE__) && !defined(RAWLAB_VNG_FORCE_STD_THREAD)
#include <dispatch/dispatch.h>
#endif

#ifdef LIBRAW_USE_OPENMP
#include <omp.h>
#endif

namespace rawlab_libraw_detail {

constexpr int kDefaultMaxThreads = 8;
constexpr int kHardMaxThreads = 64;

std::atomic<RawlabLibRawParallelForFn> gParallelHook{nullptr};
std::atomic<int> gExplicitMaxThreads{0};
thread_local int tlsInWorker = 0;

struct WorkerGuard {
    WorkerGuard() { ++tlsInWorker; }
    ~WorkerGuard() { --tlsInWorker; }
};

int parseEnvPositiveInt(const char *name) {
    const char *raw = std::getenv(name);
    if (!raw || !*raw) {
        return 0;
    }
    char *end = nullptr;
    const long val = std::strtol(raw, &end, 10);
    if (end == raw || val <= 0) {
        return 0;
    }
    return static_cast<int>(std::min<long>(val, kHardMaxThreads));
}

int defaultMaxThreads() {
    if (const int ompEnv = parseEnvPositiveInt("OMP_NUM_THREADS")) {
        return ompEnv;
    }
    if (const int sonyEnv = parseEnvPositiveInt("SONY2FUJI_MAX_THREADS")) {
        return sonyEnv;
    }
#ifdef LIBRAW_USE_OPENMP
    return std::max(1, std::min(omp_get_max_threads(), kDefaultMaxThreads));
#else
    const unsigned int hw = std::thread::hardware_concurrency();
    const int detected = hw > 0 ? static_cast<int>(hw) : 1;
    return std::clamp(detected, 1, kDefaultMaxThreads);
#endif
}

struct PortableJob {
    std::atomic<int> nextIndex{0};
    int count = 0;
    RawlabLibRawTaskFn task = nullptr;
    void *context = nullptr;
};

class PersistentLibRawPool {
public:
    PersistentLibRawPool() = default;
    ~PersistentLibRawPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            workCv_.notify_all();
        }
        for (std::thread &worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    void run(PortableJob &job, int threads) {
        std::unique_lock<std::mutex> acquireLock(acquireMutex_, std::try_to_lock);
        if (!acquireLock.owns_lock()) {
            WorkerGuard guard;
            executeJob(job);
            return;
        }
        const size_t desiredWorkers = static_cast<size_t>(
            std::min<int>(std::max(0, threads - 1), job.count - 1));
        if (desiredWorkers == 0) {
            WorkerGuard guard;
            executeJob(job);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            while (workers_.size() < desiredWorkers) {
                workers_.emplace_back([this]() { workerLoop(); });
            }
            ++generation_;
            allowedWorkers_ = desiredWorkers;
            admittedWorkers_ = 0;
            activeWorkers_ = 0;
            currentJob_ = &job;
        }
        workCv_.notify_all();

        {
            WorkerGuard guard;
            executeJob(job);
        }

        std::unique_lock<std::mutex> lock(mutex_);
        doneCv_.wait(lock, [&]() { return activeWorkers_ == 0; });
        currentJob_ = nullptr;
    }

private:
    static void executeJob(PortableJob &job) {
        for (;;) {
            const int index = job.nextIndex.fetch_add(1, std::memory_order_relaxed);
            if (index >= job.count) {
                break;
            }
            job.task(job.context, index);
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
            PortableJob *job = currentJob_;
            ++admittedWorkers_;
            ++activeWorkers_;
            lock.unlock();

            {
                WorkerGuard guard;
                executeJob(*job);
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
    PortableJob *currentJob_ = nullptr;
    uint64_t generation_ = 0;
    size_t allowedWorkers_ = 0;
    size_t admittedWorkers_ = 0;
    size_t activeWorkers_ = 0;
    bool stopping_ = false;
};

} // namespace rawlab_libraw_detail

extern "C" {

DllDef void rawlab_libraw_set_parallel_for(RawlabLibRawParallelForFn callback) {
    rawlab_libraw_detail::gParallelHook.store(callback, std::memory_order_release);
}

DllDef void rawlab_libraw_set_max_threads(int max_threads) {
    const int clamped = max_threads > 0
        ? std::clamp(max_threads, 1, rawlab_libraw_detail::kHardMaxThreads)
        : 0;
    rawlab_libraw_detail::gExplicitMaxThreads.store(clamped, std::memory_order_release);
#ifdef LIBRAW_USE_OPENMP
    const int effective = clamped > 0 ? clamped : rawlab_libraw_detail::defaultMaxThreads();
    omp_set_num_threads(effective);
#if _OPENMP >= 200805
    omp_set_max_active_levels(1);
#else
    omp_set_nested(0);
#endif
#endif
}

} // extern "C"

int rawlab_libraw_effective_max_threads() {
    const int explicitLimit = rawlab_libraw_detail::gExplicitMaxThreads.load(std::memory_order_acquire);
    if (explicitLimit > 0) {
        return explicitLimit;
    }
    return rawlab_libraw_detail::defaultMaxThreads();
}

void rawlab_libraw_parallel_for(int count, void *context, RawlabLibRawTaskFn task) {
    if (count <= 0 || !task) {
        return;
    }
    if (count == 1 || rawlab_libraw_detail::tlsInWorker > 0) {
        rawlab_libraw_detail::WorkerGuard guard;
        for (int index = 0; index < count; ++index) {
            task(context, index);
        }
        return;
    }

    const RawlabLibRawParallelForFn hook =
        rawlab_libraw_detail::gParallelHook.load(std::memory_order_acquire);
    if (hook) {
        rawlab_libraw_detail::WorkerGuard guard;
        hook(context, count, task);
        return;
    }

    const int threads = rawlab_libraw_effective_max_threads();
    if (threads <= 1) {
        rawlab_libraw_detail::WorkerGuard guard;
        for (int index = 0; index < count; ++index) {
            task(context, index);
        }
        return;
    }

#ifdef LIBRAW_USE_OPENMP
#pragma omp parallel for schedule(dynamic) num_threads(threads)
    for (int index = 0; index < count; ++index) {
        rawlab_libraw_detail::WorkerGuard guard;
        task(context, index);
    }
#elif defined(__APPLE__) && !defined(RAWLAB_VNG_FORCE_STD_THREAD)
    const size_t slots = static_cast<size_t>(std::min(threads, count));
    struct AppleState {
        std::atomic<int> nextIndex{0};
        int count = 0;
        RawlabLibRawTaskFn task = nullptr;
        void *context = nullptr;
    } state;
    state.count = count;
    state.task = task;
    state.context = context;

    dispatch_apply_f(
        slots,
        dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
        &state,
        [](void *rawCtx, size_t /*slot*/) {
            auto *s = static_cast<AppleState *>(rawCtx);
            rawlab_libraw_detail::WorkerGuard guard;
            for (;;) {
                const int index = s->nextIndex.fetch_add(1, std::memory_order_relaxed);
                if (index >= s->count) {
                    break;
                }
                s->task(s->context, index);
            }
        });
#else
    static rawlab_libraw_detail::PersistentLibRawPool pool;
    rawlab_libraw_detail::PortableJob job;
    job.count = count;
    job.task = task;
    job.context = context;
    pool.run(job, threads);
#endif
}

#endif // RAWLAB_LIBRAW_PARALLEL_IMPL

#endif // RAWLAB_LIBRAW_PARALLEL_INC
