#pragma once

#include "backends/gpu/common/compute_denoise.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace sony2fuji {

// Pools GPU FilterBuffers by float capacity so repeated and multi-band filter
// passes reuse existing device allocations without buffer churn.
//
// 空闲预算取固定上限与最近 kRecentCalls 次调用中最大同时占用的较大者。分块滤波一次调用
// 同时占用的缓冲可能远超固定上限（Legacy 小波粗尺度一次 24 个约 9 MiB），只按固定上限淘汰
// 会让每个分块都重建这批缓冲（#929，D3D11 延迟销毁后形成约 4 GiB 的显存锯齿）。单次调用的
// 需求不变，但池子的峰值占用可能上升：留下的大缓冲会按最合适容量接走较小的请求（Metal Legacy
// 小波 207→271 MiB）。超出预算时先淘汰最久未用的，
// 同样久的先淘汰小的。调用以「没有借出缓冲时的 trim」为界；分块阶段结束和渲染结束时
// releaseIdle() 把空闲量收回固定上限。
class FilterBufferPool {
public:
    // 要覆盖 x86 上 4 个线程交错提交的 Legacy 小波调用：亮度 4 层与色度 6 层的工作集交替出现。
    static constexpr size_t kRecentCalls = 8;

    explicit FilterBufferPool(size_t maxIdleFloats = 16 * 1024 * 1024)
        : maxIdleFloats_(maxIdleFloats) {}

    FilterBufferPool(const FilterBufferPool&) = delete;
    FilterBufferPool& operator=(const FilterBufferPool&) = delete;

    template <typename CreateFn, typename WriteFn>
    FilterBufferPtr acquire(size_t count, const float* input, CreateFn&& create, WriteFn&& write) {
        std::lock_guard<std::mutex> lock(*mutex_);
        size_t bestIndex = entries_.size();
        for (size_t i = 0; i < entries_.size(); ++i) {
            const auto& entry = entries_[i];
            if (entry->inUse || entry->capacity < count) continue;
            if (bestIndex == entries_.size() || entry->capacity < entries_[bestIndex]->capacity) {
                bestIndex = i;
            }
        }
        if (bestIndex < entries_.size()) {
            // 值拷贝 shared_ptr，避免 trimIdleToBudgetLocked() erase 前置空闲项使 entries_[bestIndex] 引用悬垂或串用。
            auto entry = entries_[bestIndex];
            if (input) write(*entry->backing, count, input);
            entry->inUse = true;
            noteUseLocked(*entry);
            trimIdleToBudgetLocked();
            return std::make_unique<Lease>(std::move(entry), mutex_);
        }

        trimIdleToBudgetLocked(count);
        auto entry = std::make_shared<Entry>();
        entry->backing = create(count, input);
        if (!entry->backing) return nullptr;
        entry->capacity = count;
        entry->inUse = true;
        entries_.push_back(entry);
        noteUseLocked(*entry);
        return std::make_unique<Lease>(std::move(entry), mutex_);
    }

    void trimIdleToBudget(size_t incomingFloats = 0) {
        std::lock_guard<std::mutex> lock(*mutex_);
        trimIdleToBudgetLocked(incomingFloats);
    }

    // 分块阶段或渲染结束时调用：不再为最近的调用保留缓冲，空闲量回到固定上限。
    void releaseIdle() {
        std::lock_guard<std::mutex> lock(*mutex_);
        recentPeaks_.fill(0);
        callPeakFloats_ = 0;
        callActive_ = false;
        evictIdleAboveLocked(maxIdleFloats_);
    }

    size_t idleBudgetFloats() const {
        std::lock_guard<std::mutex> lock(*mutex_);
        return idleBudgetFloatsLocked();
    }

    size_t idleFloats() const {
        std::lock_guard<std::mutex> lock(*mutex_);
        return idleFloatsLocked();
    }

    size_t entryCount() const {
        std::lock_guard<std::mutex> lock(*mutex_);
        return entries_.size();
    }

    void clear() {
        std::lock_guard<std::mutex> lock(*mutex_);
        entries_.clear();
    }

private:
    struct Entry {
        FilterBufferPtr backing;
        size_t capacity = 0;
        uint64_t lastUse = 0;
        bool inUse = false;
    };

    class Lease final : public FilterBuffer {
    public:
        Lease(std::shared_ptr<Entry> entry, std::shared_ptr<std::mutex> mutex)
            : entry_(std::move(entry)), mutex_(std::move(mutex)) {}
        ~Lease() override {
            if (entry_) {
                if (mutex_) {
                    std::lock_guard<std::mutex> lock(*mutex_);
                    entry_->inUse = false;
                } else {
                    entry_->inUse = false;
                }
                entry_.reset();
            }
        }
        FilterBuffer& underlying() override { return *entry_->backing; }
        const FilterBuffer& underlying() const override { return *entry_->backing; }

    private:
        std::shared_ptr<Entry> entry_;
        std::shared_ptr<std::mutex> mutex_;
    };

    void trimIdleToBudgetLocked(size_t incomingFloats = 0) {
        if (callActive_ && inUseFloatsLocked() == 0) {
            recentPeaks_[completedCalls_ % kRecentCalls] = callPeakFloats_;
            ++completedCalls_;
            callPeakFloats_ = 0;
            callActive_ = false;
        }
        const size_t budget = idleBudgetFloatsLocked();
        evictIdleAboveLocked(incomingFloats >= budget ? 0 : budget - incomingFloats);
    }

    size_t idleBudgetFloatsLocked() const {
        size_t budget = maxIdleFloats_;
        for (size_t peak : recentPeaks_) budget = std::max(budget, peak);
        return budget;
    }

    size_t idleFloatsLocked() const {
        size_t total = 0;
        for (const auto& entry : entries_) {
            if (!entry->inUse) total += entry->capacity;
        }
        return total;
    }

    size_t inUseFloatsLocked() const {
        size_t total = 0;
        for (const auto& entry : entries_) {
            if (entry->inUse) total += entry->capacity;
        }
        return total;
    }

    void noteUseLocked(Entry& entry) {
        entry.lastUse = completedCalls_;
        callActive_ = true;
        callPeakFloats_ = std::max(callPeakFloats_, inUseFloatsLocked());
    }

    void evictIdleAboveLocked(size_t keep) {
        size_t idle = idleFloatsLocked();
        while (idle > keep) {
            size_t victim = entries_.size();
            for (size_t i = entries_.size(); i > 0; --i) {
                const auto& entry = *entries_[i - 1];
                if (entry.inUse) continue;
                if (victim == entries_.size()) { victim = i - 1; continue; }
                const auto& current = *entries_[victim];
                if (entry.lastUse < current.lastUse ||
                    (entry.lastUse == current.lastUse && entry.capacity < current.capacity)) {
                    victim = i - 1;
                }
            }
            if (victim == entries_.size()) return;
            idle -= entries_[victim]->capacity;
            entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(victim));
        }
    }

    mutable std::shared_ptr<std::mutex> mutex_ = std::make_shared<std::mutex>();
    size_t maxIdleFloats_;
    std::vector<std::shared_ptr<Entry>> entries_;
    std::array<size_t, kRecentCalls> recentPeaks_{};
    uint64_t completedCalls_ = 0;
    size_t callPeakFloats_ = 0;
    bool callActive_ = false;
};

} // namespace sony2fuji
