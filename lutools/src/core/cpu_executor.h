#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>

namespace sony2fuji {

// Process-wide bounded CPU concurrency coordinator.
// Caps worker concurrency to min(hardware_concurrency, 8) (clamped >= 1,
// overridable via SONY2FUJI_MAX_THREADS or testing helpers), avoids nested
// oversubscription via thread-local recursion tracking, and preserves inline
// execution for small inputs and single-threaded builds/tests.
class CpuExecutor {
public:
    using RangeCallback = void (*)(void* context, size_t begin, size_t end);
    using CTaskCallback = void (*)(void* context, int index);

    static int budget();
    static int effectiveThreads(int callerThreadCap = 0);
    static int subBudget();
    static int aiIntraOpThreads();
    static uint32_t recommendedConcurrency(uint32_t stageKind) noexcept;
    static bool inWorker();

    static void parallelForRanges(size_t itemCount, size_t minGrain, void* context, RangeCallback callback);
    static void parallelForRangesWithCap(size_t itemCount, size_t minGrain, int callerThreadCap, void* context, RangeCallback callback);

    template <typename Fn>
    static void parallelForRanges(size_t itemCount, size_t minGrain, Fn&& fn) {
        parallelForRangesWithCap(itemCount, minGrain, 0, std::forward<Fn>(fn));
    }

    template <typename Fn>
    static void parallelForRangesWithCap(size_t itemCount, size_t minGrain, int callerThreadCap, Fn&& fn) {
        struct Adapter {
            static void invoke(void* context, size_t begin, size_t end) {
                (*static_cast<Fn*>(context))(begin, end);
            }
        };
        parallelForRangesWithCap(
            itemCount, minGrain, callerThreadCap, const_cast<void*>(static_cast<const void*>(&fn)), &Adapter::invoke);
    }

    static void parallelForC(void* context, int count, CTaskCallback callback);

    static void setMaxThreadsForTesting(int maxThreads);
    static int maxThreadsForTesting();

    class ScopedMaxThreads {
    public:
        explicit ScopedMaxThreads(int maxThreads);
        ~ScopedMaxThreads();
        ScopedMaxThreads(const ScopedMaxThreads&) = delete;
        ScopedMaxThreads& operator=(const ScopedMaxThreads&) = delete;

    private:
        int previous_;
    };
};

} // namespace sony2fuji
