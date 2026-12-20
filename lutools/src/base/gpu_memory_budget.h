#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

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

}
