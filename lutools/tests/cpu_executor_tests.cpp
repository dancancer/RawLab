#include "test_harness.h"
#include "base/cpu_executor.h"
// 模拟安卓编译宏，验证安卓端像素与行并行不会被 OpenCV 默认的 2 线程上限卡住。
#ifndef SONY2FUJI_PLATFORM_ANDROID
#define SONY2FUJI_PLATFORM_ANDROID 1
#endif
#include "base/parallel_pixels.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core/utility.hpp>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace sony2fuji;
using rawlab::test::check;
using rawlab::test::checkPass;

namespace {

void testBudgetAndOverrides() {
    const int base = CpuExecutor::budget();
    checkPass(base >= 1 && base <= 8, "default CpuExecutor budget is bounded [1, 8]");

    {
        CpuExecutor::ScopedMaxThreads two(2);
        checkPass(CpuExecutor::budget() == 2, "ScopedMaxThreads(2) sets budget to 2");
        checkPass(CpuExecutor::effectiveThreads() == 2, "effectiveThreads reflects budget override");
        {
            CpuExecutor::ScopedMaxThreads one(1);
            checkPass(CpuExecutor::budget() == 1, "nested ScopedMaxThreads(1) narrows budget");
            checkPass(CpuExecutor::subBudget() == 1, "subBudget respects single-thread budget");
        }
        checkPass(CpuExecutor::budget() == 2, "inner ScopedMaxThreads restores outer override");
    }
    checkPass(CpuExecutor::budget() == base, "outer ScopedMaxThreads restores default budget");
}

void testConcurrencyCapAndWorkCompleteness() {
    CpuExecutor::ScopedMaxThreads cap(2);
    constexpr size_t kItems = 256;
    std::vector<std::atomic<int>> visited(kItems);
    for (auto& v : visited) v.store(0, std::memory_order_relaxed);

    std::atomic<int> active{0};
    std::atomic<int> maxObserved{0};

    CpuExecutor::parallelForRanges(kItems, 4, [&](size_t begin, size_t end) {
        const int now = active.fetch_add(1, std::memory_order_acq_rel) + 1;
        int prev = maxObserved.load(std::memory_order_relaxed);
        while (now > prev && !maxObserved.compare_exchange_weak(prev, now, std::memory_order_relaxed)) {
        }
        check(CpuExecutor::inWorker() || CpuExecutor::effectiveThreads() == 1,
              "worker scope reports inWorker() when executing parallel chunks", __FILE__, __LINE__);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
        for (size_t i = begin; i < end; ++i) {
            visited[i].fetch_add(1, std::memory_order_relaxed);
        }
        active.fetch_sub(1, std::memory_order_acq_rel);
    });

    bool allVisitedOnce = true;
    for (const auto& v : visited) {
        if (v.load(std::memory_order_relaxed) != 1) {
            allVisitedOnce = false;
            break;
        }
    }
    checkPass(allVisitedOnce, "parallelForRanges covers [0, N) exactly once");
    checkPass(maxObserved.load() <= 2, "active concurrency respects ScopedMaxThreads(2)");
    checkPass(!CpuExecutor::inWorker(), "inWorker() resets to false on caller after completion");
}

void testNestedReentrantNoDeadlock() {
    CpuExecutor::ScopedMaxThreads cap(4);
    constexpr int kOuter = 16;
    constexpr int kInner = 32;
    std::vector<int> grid(size_t(kOuter) * kInner, 0);
    std::atomic<bool> subBudgetValid{true};

    CpuExecutor::parallelForRanges(size_t(kOuter), 1, [&](size_t ob, size_t oe) {
        if (CpuExecutor::inWorker() && CpuExecutor::subBudget() != 1) {
            subBudgetValid.store(false, std::memory_order_relaxed);
        }
        for (size_t outer = ob; outer < oe; ++outer) {
            const std::thread::id outerTid = std::this_thread::get_id();
            CpuExecutor::parallelForRanges(size_t(kInner), 1, [&](size_t ib, size_t ie) {
                if (std::this_thread::get_id() != outerTid) {
                    subBudgetValid.store(false, std::memory_order_relaxed);
                }
                for (size_t inner = ib; inner < ie; ++inner) {
                    grid[outer * kInner + inner] += 1;
                }
            });
        }
    });

    const bool exact = std::all_of(grid.begin(), grid.end(), [](int v) { return v == 1; });
    checkPass(exact && subBudgetValid.load(), "nested parallelForRanges executes inline without deadlock");
}

void testSmallRangeInlineAndForkSafe() {
    CpuExecutor::ScopedMaxThreads cap(4);
    const std::thread::id mainTid = std::this_thread::get_id();
    bool sameThread = true;
    std::vector<int> values(1024, 0);
    parallelPixelRanges(values.size(), [&](size_t begin, size_t end) {
        if (std::this_thread::get_id() != mainTid) {
            sameThread = false;
        }
        for (size_t i = begin; i < end; ++i) {
            values[i] = static_cast<int>(i + 1);
        }
    });
    checkPass(sameThread && values.back() == 1024, "pixels < 65536 run inline on caller thread");

#ifndef _WIN32
    const pid_t pid = fork();
    if (pid == 0) {
        std::vector<int> childValues(4096, 0);
        parallelPixelRanges(childValues.size(), [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) childValues[i] = 7;
        });
        const bool ok = std::all_of(childValues.begin(), childValues.end(), [](int v) { return v == 7; });
        _exit(ok ? 0 : 1);
    }
    int status = 0;
    const pid_t waited = waitpid(pid, &status, 0);
    checkPass(waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "fork() after small parallelPixelRanges completes safely in child");
#endif
}

void testCancellationAndExceptions() {
    CpuExecutor::ScopedMaxThreads cap(4);

    std::atomic<bool> cancelFlag{false};
    struct CancelGuard {
        ProcessingCancellation prev;
        explicit CancelGuard(std::atomic<bool>* flag) : prev(processingCancellation) {
            processingCancellation = ProcessingCancellation{
                [](void* ctx) -> int32_t { return static_cast<std::atomic<bool>*>(ctx)->load(std::memory_order_acquire) ? 1 : 0; },
                flag,
                nullptr,
            };
        }
        ~CancelGuard() { processingCancellation = prev; }
    };

    {
        CancelGuard guard(&cancelFlag);
        bool caughtCancel = false;
        try {
            parallelPixelRanges(131072, [&](size_t begin, size_t) {
                if (begin == 0) {
                    cancelFlag.store(true, std::memory_order_release);
                }
            });
        } catch (const ProcessingCancelled&) {
            caughtCancel = true;
        }
        checkPass(caughtCancel, "parallelPixelRanges propagates ProcessingCancelled across workers");
    }

    bool caughtError = false;
    try {
        parallelRowRanges(512, 512, [&](int first, int) {
            if (first == 0) {
                throw std::runtime_error("synthetic worker failure");
            }
        });
    } catch (const std::runtime_error& err) {
        caughtError = std::string(err.what()) == "synthetic worker failure";
    }
    checkPass(caughtError, "parallelRowRanges propagates worker exceptions");
}

// Callers that use CpuExecutor directly rely on it to stop every worker before an exception reaches them:
// the workers still write into the caller's stack.
void testDirectExceptionsWaitForWorkers() {
    CpuExecutor::ScopedMaxThreads cap(4);
    const auto caller = std::this_thread::get_id();
    for (const bool throwOnCaller : {true, false}) {
        std::atomic<int> running{0};
        std::atomic<bool> bothRunning{false};
        std::atomic<int> started{0};
        bool caught = false;
        int runningAtCatch = -1;
        try {
            CpuExecutor::parallelForRanges(1000, 1, [&](size_t, size_t) {
                running.fetch_add(1);
                started.fetch_add(1);
                const bool onCaller = std::this_thread::get_id() == caller;
                // Hold the first chunks until the caller and a worker are both inside the loop.
                for (int i = 0; i < 2000 && !bothRunning.load(); ++i) {
                    if (running.load() >= 2) bothRunning.store(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                if (onCaller == throwOnCaller) {
                    running.fetch_sub(1);
                    throw std::runtime_error("synthetic chunk failure");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                running.fetch_sub(1);
            });
        } catch (const std::runtime_error& error) {
            runningAtCatch = running.load();
            caught = std::string(error.what()) == "synthetic chunk failure";
        }
        checkPass(bothRunning.load(), "the caller and a worker ran at the same time");
        checkPass(caught, throwOnCaller ? "an exception on the calling thread reaches the caller"
                                        : "an exception on a worker thread reaches the caller");
        checkPass(runningAtCatch == 0, "no worker is still running when the exception reaches the caller");
        checkPass(started.load() < 1000, "remaining chunks are skipped after a failure");

        std::atomic<size_t> covered{0};
        CpuExecutor::parallelForRanges(1000, 1, [&](size_t begin, size_t end) { covered.fetch_add(end - begin); });
        checkPass(covered.load() == 1000, "the executor runs the next job completely after a failure");
    }
}

void testCParallelForHookContract() {
    CpuExecutor::ScopedMaxThreads cap(3);
    constexpr int kCount = 48;
    std::vector<std::atomic<int>> hits(kCount);
    for (auto& h : hits) h.store(0, std::memory_order_relaxed);

    CpuExecutor::parallelForC(
        hits.data(),
        kCount,
        [](void* ctx, int index) {
            auto* arr = static_cast<std::atomic<int>*>(ctx);
            arr[index].fetch_add(1, std::memory_order_relaxed);
        });

    const bool ok = std::all_of(hits.begin(), hits.end(), [](const std::atomic<int>& h) {
        return h.load(std::memory_order_relaxed) == 1;
    });
    checkPass(ok, "parallelForC dispatches every index [0, count) exactly once");
}

void testRecommendedConcurrencyContract() {
    const uint32_t budget = static_cast<uint32_t>(CpuExecutor::budget());
    for (uint32_t stage : {0u, 1u, 2u, 3u, 99u}) {
        const uint32_t rec = sony2fuji_executor_recommended_concurrency(stage);
        checkPass(rec >= 1u && rec <= budget, "sony2fuji_executor_recommended_concurrency bounded by CpuExecutor::budget()");
    }
    checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_ALL) == budget,
              "STAGE_ALL matches CpuExecutor::budget()");
    checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_DEVELOP) == 1u,
              "STAGE_DEVELOP serializes GPU stage concurrency to 1");
    {
        CpuExecutor::ScopedMaxThreads two(2);
        checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_ALL) == 2u,
                  "ScopedMaxThreads(2) bounds STAGE_ALL to 2");
        checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_DECODE) <= 2u &&
                  sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_DECODE) >= 1u,
                  "ScopedMaxThreads(2) bounds STAGE_DECODE in [1, 2]");
    }
    {
        CpuExecutor::ScopedMaxThreads one(1);
        checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_DECODE) == 1u,
                  "ScopedMaxThreads(1) clamps STAGE_DECODE to 1");
        checkPass(sony2fuji_executor_recommended_concurrency(SONY2FUJI_EXECUTOR_STAGE_ENCODE) == 1u,
                  "ScopedMaxThreads(1) clamps STAGE_ENCODE to 1");
    }
}

template <typename DispatchFn>
int measurePeakConcurrency(int targetThreads, DispatchFn&& dispatchFn) {
    std::atomic<int> active{0};
    std::atomic<int> maxObserved{0};
    std::atomic<bool> reachedTarget{false};
    // 达到目标就立刻结束；上限放宽到 10 秒，只防止机器很忙时误报。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

    auto onChunk = [&]() {
        const int now = active.fetch_add(1, std::memory_order_acq_rel) + 1;
        int prev = maxObserved.load(std::memory_order_relaxed);
        while (now > prev && !maxObserved.compare_exchange_weak(prev, now, std::memory_order_relaxed)) {
        }
        if (now >= targetThreads) {
            reachedTarget.store(true, std::memory_order_release);
        }
        while (!reachedTarget.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
        active.fetch_sub(1, std::memory_order_acq_rel);
    };

    dispatchFn(onChunk);
    return maxObserved.load(std::memory_order_acquire);
}

void testAndroidPixelParallelFollowsExecutorBudget(const char* argv0) {
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    struct OpenCvThreadGuard {
        int previous = cv::getNumThreads();
        explicit OpenCvThreadGuard(int count) { cv::setNumThreads(count); }
        ~OpenCvThreadGuard() { cv::setNumThreads(previous); }
    } cvGuard(2);
#ifdef __APPLE__
    // 苹果平台的 OpenCV 走 GCD，setNumThreads 不起作用，读到的总是系统上限；
    // “不受 2 线程上限影响”由 Linux 和 Windows 上的同一项测试把关。
    std::cout << "NOTE OpenCV ignores setNumThreads on GCD; the cap itself is covered on Linux and Windows\n";
#else
    checkPass(cv::getNumThreads() == 2, "OpenCV thread cap set to Android default (2)");
#endif
#endif

    {
        CpuExecutor::ScopedMaxThreads four(4);
        constexpr size_t kPixelCount = 8 * 16384;
        std::vector<std::atomic<int>> pixelHits(kPixelCount);
        for (auto& h : pixelHits) h.store(0, std::memory_order_relaxed);
        const int peakPixels = measurePeakConcurrency(4, [&](auto&& onChunk) {
            parallelPixelRanges(kPixelCount, [&](size_t begin, size_t end) {
                onChunk();
                for (size_t i = begin; i < end; ++i) {
                    pixelHits[i].fetch_add(1, std::memory_order_relaxed);
                }
            });
        });
        const bool allPixelsOnce = std::all_of(pixelHits.begin(), pixelHits.end(), [](const std::atomic<int>& h) {
            return h.load(std::memory_order_relaxed) == 1;
        });
        checkPass(allPixelsOnce, "Android parallelPixelRanges covers every pixel once");
        checkPass(peakPixels == 4, "Android parallelPixelRanges follows CpuExecutor budget (4) over OpenCV cap (2)");

        constexpr int kRows = 512;
        constexpr int kCols = 512;
        std::vector<std::atomic<int>> rowHits(kRows);
        for (auto& h : rowHits) h.store(0, std::memory_order_relaxed);
        const int peakRows = measurePeakConcurrency(4, [&](auto&& onChunk) {
            parallelRowRanges(kRows, kCols, [&](int first, int last) {
                onChunk();
                for (int r = first; r < last; ++r) {
                    rowHits[static_cast<size_t>(r)].fetch_add(1, std::memory_order_relaxed);
                }
            });
        });
        const bool allRowsOnce = std::all_of(rowHits.begin(), rowHits.end(), [](const std::atomic<int>& h) {
            return h.load(std::memory_order_relaxed) == 1;
        });
        checkPass(allRowsOnce, "Android parallelRowRanges covers every row once");
        checkPass(peakRows == 4, "Android parallelRowRanges follows CpuExecutor budget (4) over OpenCV cap (2)");
    }

    {
        CpuExecutor::ScopedMaxThreads one(1);
        const int peakSingle = measurePeakConcurrency(1, [&](auto&& onChunk) {
            parallelPixelRanges(8 * 16384, [&](size_t, size_t) { onChunk(); });
        });
        checkPass(peakSingle == 1, "ScopedMaxThreads(1) bounds Android parallelPixelRanges to 1 thread");
    }

#ifndef _WIN32
    if (argv0 && argv0[0] != '\0') {
        const pid_t pid = fork();
        if (pid == 0) {
            setenv("SONY2FUJI_MAX_THREADS", "3", 1);
            execl(argv0, argv0, "--probe-android-env-budget", static_cast<char*>(nullptr));
            _exit(127);
        }
        int status = 0;
        const pid_t waited = waitpid(pid, &status, 0);
        checkPass(waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                  "SONY2FUJI_MAX_THREADS=3 bounds Android parallelPixelRanges to 3 threads over OpenCV cap (2)");
    }
#else
    (void)argv0;
#endif
}

}

int main(int argc, char** argv) {
    if (argc == 2 && argv[1] && std::string(argv[1]) == "--probe-android-env-budget") {
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        cv::setNumThreads(2);
#endif
        if (CpuExecutor::budget() != 3) {
            return 2;
        }
        const int peak = measurePeakConcurrency(3, [](auto&& onChunk) {
            parallelPixelRanges(8 * 16384, [&](size_t, size_t) { onChunk(); });
        });
        return peak == 3 ? 0 : 3;
    }
    rawlab::test::resetFailures();
    testBudgetAndOverrides();
    testConcurrencyCapAndWorkCompleteness();
    testNestedReentrantNoDeadlock();
    testSmallRangeInlineAndForkSafe();
    testCancellationAndExceptions();
    testDirectExceptionsWaitForWorkers();
    testCParallelForHookContract();
    testRecommendedConcurrencyContract();
    testAndroidPixelParallelFollowsExecutorBudget(argc > 0 ? argv[0] : nullptr);
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
