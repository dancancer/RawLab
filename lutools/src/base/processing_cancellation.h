#pragma once

#include <atomic>
#include <cstdint>
#include <exception>

namespace sony2fuji {

class ProcessingCancelled : public std::exception {
public:
    const char* what() const noexcept override { return "Processing cancelled"; }
};

struct ProcessingCancellation {
    int32_t (*callback)(void*) = nullptr;
    void* context = nullptr;
    std::atomic<bool>* latch = nullptr;
    bool cancelled() const {
        if (latch && latch->load(std::memory_order_acquire)) return true;
        if (!callback) return false;
        if (callback(context) != 0) {
            if (latch) latch->store(true, std::memory_order_release);
            return true;
        }
        return false;
    }
    void check() const { if (cancelled()) throw ProcessingCancelled(); }
};

inline thread_local ProcessingCancellation processingCancellation;

class ProcessingCancellationScope {
    ProcessingCancellation previous_;
    std::atomic<bool> latched_;
public:
    explicit ProcessingCancellationScope(ProcessingCancellation current)
        : previous_(processingCancellation),
          latched_(previous_.latch != nullptr && previous_.latch->load(std::memory_order_acquire)) {
        current.latch = &latched_;
        processingCancellation = current;
    }
    ~ProcessingCancellationScope() { processingCancellation = previous_; }
};

inline void checkProcessingCancellation() { processingCancellation.check(); }

}
