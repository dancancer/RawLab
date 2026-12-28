#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>
#include <vector>

#if defined(_WIN32)
struct IDXGIAdapter;
#endif

namespace sony2fuji {

enum class GpuBudgetSource : uint8_t {
    Unknown = 0,
    DxgiBudget = 1,
    AdapterMemory = 2,
    Fixed = 3,
    IosProcAvailableMemory = 4,
    AndroidMemoryHint = 5,
    ProcMemInfo = 6
};

constexpr bool isMobileBudgetSource(GpuBudgetSource source) noexcept {
    return source == GpuBudgetSource::IosProcAvailableMemory ||
        source == GpuBudgetSource::AndroidMemoryHint ||
        source == GpuBudgetSource::ProcMemInfo;
}

struct GpuMemoryBudget {
    uint64_t deviceBudgetBytes = 0;
    uint64_t deviceUsageBytes = 0;
    uint64_t otherUsageBytes = 0;
    uint64_t residentBudgetBytes = 0;
    uint64_t bandBudgetBytes = 0;
    uint64_t maxBufferBytes = 0;
    uint64_t legacyResidentBufferBytes = 0;
    uint64_t hostStagingBudgetBytes = 0;
    GpuBudgetSource source = GpuBudgetSource::Unknown;
};

inline constexpr uint64_t kResidentBudgetPercent = 80;

struct D3D11AdapterMemory {
    uint64_t dedicatedVideoMemory = 0;
    uint64_t sharedSystemMemory = 0;
    bool hasVideoMemoryInfo = false;
    uint64_t localBudget = 0;
    uint64_t localCurrentUsage = 0;
    uint64_t ledgerLiveBytes = 0;
};

uint64_t d3d11MaxResourceBytes(uint64_t adapterBytes) noexcept;

GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t simulatedVramBytes,
    uint64_t bandBytes) noexcept;
GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t bandBytes) noexcept;

GpuMemoryBudget defaultD3D11MemoryBudget(uint64_t bandBytes) noexcept;

// 同一张卡，本进程别的部分（如常驻的 AI 模型）一点不占时的预算。
GpuMemoryBudget withoutOtherUsage(GpuMemoryBudget budget) noexcept;

inline constexpr uint64_t kMobileGpuBudgetPercent = 50;
inline constexpr uint64_t kMobileHostStagingPercent = 35;
inline constexpr uint64_t kIosDefaultResidentBufferBytes = uint64_t(48) << 20;
inline constexpr uint64_t kGlesDefaultResidentBufferBytes = uint64_t(64) << 20;

uint64_t iosAvailableMemoryBytes(
    uint64_t procAvailableBytes, uint64_t physicalMemoryBytes, bool isSimulator) noexcept;

uint64_t iosProcessAvailableMemoryBytes() noexcept;

struct IosAvailableMemoryOverrideScope {
    explicit IosAvailableMemoryOverrideScope(uint64_t bytes) noexcept;
    ~IosAvailableMemoryOverrideScope() noexcept;
    IosAvailableMemoryOverrideScope(const IosAvailableMemoryOverrideScope&) = delete;
    IosAvailableMemoryOverrideScope& operator=(const IosAvailableMemoryOverrideScope&) = delete;

private:
    bool hadPrevious_ = false;
    uint64_t previousValue_ = 0;
};

struct IosMetalMemoryInput {
    uint64_t procAvailableBytes = 0;
    uint64_t physicalMemoryBytes = 0;
    bool isSimulator = false;
    uint64_t recommendedMaxWorkingSetBytes = 0;
    uint64_t maxBufferLength = 0;
    uint64_t simulatedVramBytes = 0;
    uint64_t defaultBandBytes = uint64_t(16) << 20;
};

GpuMemoryBudget iosMetalMemoryBudget(const IosMetalMemoryInput& input) noexcept;

struct ProcMemInfo {
    bool valid = false;
    bool hasMemAvailable = false;
    bool hasMemFree = false;
    uint64_t memTotalBytes = 0;
    uint64_t memAvailableBytes = 0;
    uint64_t memFreeBytes = 0;
    uint64_t cachedBytes = 0;
};

ProcMemInfo parseProcMemInfo(const char* text, size_t length) noexcept;
ProcMemInfo readProcMemInfo(const char* path = "/proc/meminfo") noexcept;
uint64_t procMemInfoAvailableHeadroomBytes(const ProcMemInfo& info) noexcept;

struct AndroidMemoryHint {
    bool valid = false;
    uint64_t availMemBytes = 0;
    uint64_t thresholdBytes = 0;
    uint64_t totalMemBytes = 0;
    bool lowMemory = false;
    int32_t trimLevel = 0;
};

void setAndroidMemoryHint(const AndroidMemoryHint& hint) noexcept;
void setAndroidMemoryTrimLevel(int32_t trimLevel) noexcept;
void clearAndroidMemoryHint() noexcept;
AndroidMemoryHint currentAndroidMemoryHint() noexcept;
void currentAndroidMemoryState(AndroidMemoryHint& outHint, int32_t& outPendingTrimLevel) noexcept;
uint64_t applyAndroidTrimLevelBytes(uint64_t headroomBytes, int32_t trimLevel) noexcept;

uint64_t androidAvailableHeadroomBytes(const AndroidMemoryHint& hint) noexcept;

struct ResolvedMobileHeadroom {
    uint64_t headroomBytes = 0;
    uint64_t totalBytes = 0;
    GpuBudgetSource source = GpuBudgetSource::Unknown;
};

ResolvedMobileHeadroom resolveAndroidMemoryHeadroom(
    const AndroidMemoryHint& hint, const ProcMemInfo& procMemInfo) noexcept;
ResolvedMobileHeadroom currentAndroidMemoryHeadroom() noexcept;

struct AndroidGlesMemoryInput {
    uint64_t maxSsboBytes = 0;
    uint64_t headroomBytes = 0;
    GpuBudgetSource source = GpuBudgetSource::Unknown;
    uint64_t simulatedVramBytes = 0;
    uint64_t defaultBandBytes = uint64_t(16) << 20;
};

GpuMemoryBudget androidGlesMemoryBudget(const AndroidGlesMemoryInput& input) noexcept;
GpuMemoryBudget resolveAndroidGlesMemoryBudget(
    uint64_t maxSsboBytes, uint64_t defaultBandBytes = uint64_t(16) << 20) noexcept;

uint64_t androidHostAvailableMemoryBytes(
    const AndroidMemoryHint& hint,
    const ProcMemInfo& procMemInfo,
    uint64_t osTotalBytes,
    uint64_t osAvailableBytes,
    uint64_t processResidentBytes,
    int32_t pendingTrimLevel = 0) noexcept;

class GpuMemoryLedger {
public:
    void allocated(uint64_t bytes, bool deviceLocal) noexcept;
    void released(uint64_t bytes, bool deviceLocal) noexcept;
    void resetPeak() noexcept;
    uint64_t liveDeviceBytes() const noexcept { return liveDevice_.load(std::memory_order_relaxed); }
    uint64_t peakDeviceBytes() const noexcept { return peakDevice_.load(std::memory_order_relaxed); }
    uint64_t liveHostVisibleBytes() const noexcept { return liveHost_.load(std::memory_order_relaxed); }
    uint64_t peakHostVisibleBytes() const noexcept { return peakHost_.load(std::memory_order_relaxed); }
    uint64_t allocationCount() const noexcept { return allocations_.load(std::memory_order_relaxed); }

private:
    std::atomic<uint64_t> liveDevice_{0}, peakDevice_{0}, liveHost_{0}, peakHost_{0}, allocations_{0};
};

namespace gpu_yield_detail {
struct GpuMemoryYieldRegistry {
    std::mutex mutex;
    uint64_t nextToken = 1;
    std::vector<std::pair<uint64_t, std::function<bool()>>> callbacks;
};
inline GpuMemoryYieldRegistry& gpuMemoryYieldRegistry() noexcept {
    static auto* const registry = new GpuMemoryYieldRegistry();
    return *registry;
}
}  // namespace gpu_yield_detail

// 注册可礼让的 GPU 驻留缓存回调（返回 true 表示确实释放了空闲模型）。
inline uint64_t registerGpuMemoryYieldCallback(std::function<bool()> callback) {
    if (!callback) return 0u;
    auto& registry = gpu_yield_detail::gpuMemoryYieldRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const uint64_t token = registry.nextToken++;
    registry.callbacks.emplace_back(token, std::move(callback));
    return token;
}

inline void unregisterGpuMemoryYieldCallback(uint64_t token) noexcept {
    if (token == 0u) return;
    auto& registry = gpu_yield_detail::gpuMemoryYieldRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    auto& list = registry.callbacks;
    for (auto it = list.begin(); it != list.end(); ++it) {
        if (it->first == token) {
            list.erase(it);
            return;
        }
    }
}

// 显存吃紧或大任务（AI 降噪、导出、选择主体）需要显卡时调用，只释放空闲模型。
inline bool requestGpuMemoryYield() noexcept {
    std::vector<std::function<bool()>> snapshot;
    try {
        auto& registry = gpu_yield_detail::gpuMemoryYieldRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        snapshot.reserve(registry.callbacks.size());
        for (const auto& entry : registry.callbacks) snapshot.push_back(entry.second);
    } catch (...) {  // 正是内存不够的时候才来问，抄一份名单也可能失败
        return false;
    }
    bool freed = false;
    for (const auto& callback : snapshot) {
        try {
            if (callback && callback()) freed = true;
        } catch (...) {
        }
    }
    return freed;
}

}
