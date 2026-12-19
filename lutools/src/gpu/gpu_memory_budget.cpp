#include "gpu/gpu_memory_budget.h"
#include "gpu/simulated_vram.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <mutex>
#include <string>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <os/proc.h>
#endif
#endif

#if defined(_WIN32)
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

namespace sony2fuji {
namespace {

constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr uint64_t kGiB = uint64_t(1) << 30;
constexpr uint64_t kDefaultMobileBandBytes = 16u * kMiB;

uint64_t percentOf(uint64_t bytes, uint64_t percent) noexcept {
    return bytes / 100u * percent + bytes % 100u * percent / 100u;
}

uint64_t applyAndroidTrimLevel(uint64_t headroomBytes, int32_t trimLevel) noexcept {
    // ComponentCallbacks2 数值定义（Android SDK 冻结常量）：
    // RUNNING_MODERATE=5, RUNNING_LOW=10, RUNNING_CRITICAL=15,
    // UI_HIDDEN=20, BACKGROUND=40, MODERATE=60, COMPLETE=80。
    if (headroomBytes == 0u || trimLevel <= 0) return headroomBytes;
    if (trimLevel >= 80) return 0u;
    if (trimLevel >= 60 || trimLevel == 15) return headroomBytes / 4u;
    if (trimLevel >= 40 || (trimLevel >= 10 && trimLevel < 15)) return headroomBytes / 2u;
    if (trimLevel >= 5) return headroomBytes / 4u * 3u + (headroomBytes % 4u) * 3u / 4u;
    return headroomBytes;
}

std::mutex& mobileMemoryStateMutex() noexcept {
    static auto* const m = new std::mutex();
    return *m;
}

struct MobileMemoryRuntimeState {
    bool hasIosOverride = false;
    uint64_t iosOverrideBytes = 0;
    AndroidMemoryHint androidHint{};
    int32_t pendingAndroidTrimLevel = 0;
};

MobileMemoryRuntimeState& mobileMemoryState() noexcept {
    static auto* const s = new MobileMemoryRuntimeState();
    return *s;
}

bool parseProcKbLine(const char* line, size_t len, const char* prefix, uint64_t& outBytes) noexcept {
    const size_t prefixLen = std::strlen(prefix);
    if (len < prefixLen || std::memcmp(line, prefix, prefixLen) != 0) return false;
    size_t pos = prefixLen;
    while (pos < len && (line[pos] == ' ' || line[pos] == '\t')) ++pos;
    if (pos >= len || line[pos] < '0' || line[pos] > '9') return false;
    uint64_t kb = 0;
    while (pos < len && line[pos] >= '0' && line[pos] <= '9') {
        const uint64_t digit = static_cast<uint64_t>(line[pos] - '0');
        if (kb > (std::numeric_limits<uint64_t>::max() - digit) / 10u) return false;
        kb = kb * 10u + digit;
        ++pos;
    }
    if (kb > std::numeric_limits<uint64_t>::max() / 1024u) {
        outBytes = std::numeric_limits<uint64_t>::max();
    } else {
        outBytes = kb * 1024u;
    }
    return true;
}

void raiseTo(std::atomic<uint64_t>& peak, uint64_t value) noexcept {
    uint64_t seen = peak.load(std::memory_order_relaxed);
    while (seen < value && !peak.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {}
}

void subtractClamped(std::atomic<uint64_t>& live, uint64_t bytes) noexcept {
    uint64_t seen = live.load(std::memory_order_relaxed);
    while (!live.compare_exchange_weak(seen, seen > bytes ? seen - bytes : 0u, std::memory_order_relaxed)) {}
}

} // namespace

uint64_t d3d11MaxResourceBytes(uint64_t adapterBytes) noexcept {
    // D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_A_TERM = 128, B_TERM = 0.25, C_TERM = 2048。
    return std::min(std::max(128u * kMiB, adapterBytes / 4u), 2048u * kMiB);
}

GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t simulatedVramBytes,
    uint64_t bandBytes) noexcept {
    GpuMemoryBudget budget;
    const uint64_t adapterBytes = capVramBytes(
        adapter.dedicatedVideoMemory > 0 ? adapter.dedicatedVideoMemory : adapter.sharedSystemMemory,
        simulatedVramBytes);
    if (adapter.hasVideoMemoryInfo && adapter.localBudget > 0) {
        // 模拟开关先截断额度，再扣其他占用：等于“同样的进程跑在一块小卡上”，门禁才测得到。
        budget.deviceBudgetBytes = capVramBytes(adapter.localBudget, simulatedVramBytes);
        budget.deviceUsageBytes = adapter.localCurrentUsage;
        budget.otherUsageBytes = adapter.localCurrentUsage > adapter.ledgerLiveBytes
            ? adapter.localCurrentUsage - adapter.ledgerLiveBytes : 0u;
        budget.source = GpuBudgetSource::DxgiBudget;
    } else {
        budget.deviceBudgetBytes = adapterBytes;
        budget.source = adapterBytes > 0 ? GpuBudgetSource::AdapterMemory : GpuBudgetSource::Unknown;
    }
    const uint64_t available = budget.deviceBudgetBytes > budget.otherUsageBytes
        ? budget.deviceBudgetBytes - budget.otherUsageBytes : 0u;
    budget.residentBudgetBytes = available / 100u * kResidentBudgetPercent +
        available % 100u * kResidentBudgetPercent / 100u;
    budget.bandBudgetBytes = bandBytes;
    budget.maxBufferBytes = d3d11MaxResourceBytes(adapterBytes);
    // 与 simulated_vram.h 的 d3d11ResidentBudget 同一公式（那边在函数内读环境变量，这里显式传入模拟值）。
    budget.legacyResidentBufferBytes = std::min(std::max(adapterBytes / 16u, bandBytes), 1024u * kMiB);
    return budget;
}

GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t bandBytes) noexcept {
    return d3d11MemoryBudget(adapter, simulatedVramBytes(), bandBytes);
}

GpuMemoryBudget defaultD3D11MemoryBudget(uint64_t bandBytes) noexcept {
    GpuMemoryBudget budget;
    budget.residentBudgetBytes = 1024u * kMiB;
    budget.bandBudgetBytes = bandBytes;
    budget.maxBufferBytes = bandBytes;
    budget.legacyResidentBufferBytes = bandBytes;
    budget.source = GpuBudgetSource::Fixed;
    return budget;
}

uint64_t iosAvailableMemoryBytes(
    uint64_t procAvailableBytes, uint64_t physicalMemoryBytes, bool isSimulator) noexcept {
    if (procAvailableBytes > 0u) {
        return procAvailableBytes;
    }
    if (isSimulator && physicalMemoryBytes > 0u) {
        return std::min<uint64_t>(physicalMemoryBytes / 4u, 2u * kGiB);
    }
    return 0u;
}

uint64_t iosProcessAvailableMemoryBytes() noexcept {
    {
        std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
        const auto& state = mobileMemoryState();
        if (state.hasIosOverride) {
            return state.iosOverrideBytes;
        }
    }
#if defined(__APPLE__) && TARGET_OS_IPHONE
    return static_cast<uint64_t>(os_proc_available_memory());
#else
    return 0u;
#endif
}

IosAvailableMemoryOverrideScope::IosAvailableMemoryOverrideScope(uint64_t bytes) noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    auto& state = mobileMemoryState();
    hadPrevious_ = state.hasIosOverride;
    previousValue_ = state.iosOverrideBytes;
    state.hasIosOverride = true;
    state.iosOverrideBytes = bytes;
}

IosAvailableMemoryOverrideScope::~IosAvailableMemoryOverrideScope() noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    auto& state = mobileMemoryState();
    state.hasIosOverride = hadPrevious_;
    state.iosOverrideBytes = previousValue_;
}

GpuMemoryBudget iosMetalMemoryBudget(const IosMetalMemoryInput& input) noexcept {
    GpuMemoryBudget budget;
    const uint64_t available = iosAvailableMemoryBytes(
        input.procAvailableBytes, input.physicalMemoryBytes, input.isSimulator);
    uint64_t effectiveHeadroom = capVramBytes(available, input.simulatedVramBytes);
    if (input.recommendedMaxWorkingSetBytes > 0u) {
        const uint64_t cappedRec = capVramBytes(input.recommendedMaxWorkingSetBytes, input.simulatedVramBytes);
        effectiveHeadroom = std::min(effectiveHeadroom, cappedRec);
    }
    budget.deviceBudgetBytes = effectiveHeadroom;
    budget.residentBudgetBytes = percentOf(effectiveHeadroom, kMobileGpuBudgetPercent);
    budget.hostStagingBudgetBytes = percentOf(effectiveHeadroom, kMobileHostStagingPercent);
    budget.source = GpuBudgetSource::IosProcAvailableMemory;
    const uint64_t deviceMaxBuf = input.maxBufferLength > 0u
        ? input.maxBufferLength : std::numeric_limits<uint64_t>::max();
    budget.maxBufferBytes = budget.residentBudgetBytes > 0u
        ? std::min(deviceMaxBuf, budget.residentBudgetBytes) : 0u;
    budget.legacyResidentBufferBytes = std::min(
        {kIosDefaultResidentBufferBytes, effectiveHeadroom / 16u, budget.maxBufferBytes});
    const uint64_t defaultBand = input.defaultBandBytes > 0u ? input.defaultBandBytes : kDefaultMobileBandBytes;
    budget.bandBudgetBytes = budget.residentBudgetBytes > 0u
        ? std::min({defaultBand, budget.residentBudgetBytes / 6u, budget.maxBufferBytes}) : 0u;
    return budget;
}

ProcMemInfo parseProcMemInfo(const char* text, size_t length) noexcept {
    ProcMemInfo info;
    if (!text || length == 0u) return info;
    size_t pos = 0u;
    while (pos < length) {
        size_t end = pos;
        while (end < length && text[end] != '\n' && text[end] != '\r') ++end;
        const char* line = text + pos;
        const size_t lineLen = end - pos;
        uint64_t val = 0u;
        if (info.memTotalBytes == 0u && parseProcKbLine(line, lineLen, "MemTotal:", val)) {
            info.memTotalBytes = val;
        } else if (!info.hasMemAvailable && parseProcKbLine(line, lineLen, "MemAvailable:", val)) {
            info.memAvailableBytes = val;
            info.hasMemAvailable = true;
        } else if (!info.hasMemFree && parseProcKbLine(line, lineLen, "MemFree:", val)) {
            info.memFreeBytes = val;
            info.hasMemFree = true;
        } else if (info.cachedBytes == 0u && parseProcKbLine(line, lineLen, "Cached:", val)) {
            info.cachedBytes = val;
        }
        pos = end;
        while (pos < length && (text[pos] == '\n' || text[pos] == '\r')) ++pos;
    }
    info.valid = info.hasMemAvailable || info.hasMemFree;
    return info;
}

ProcMemInfo readProcMemInfo(const char* path) noexcept {
    if (!path || !*path) return {};
    try {
        std::ifstream input(path);
        if (!input) return {};
        std::string content;
        std::string line;
        while (std::getline(input, line)) {
            content.append(line);
            content.push_back('\n');
            if (content.size() >= 64u * 1024u) break;
        }
        return parseProcMemInfo(content.data(), content.size());
    } catch (...) {
        return {};
    }
}

uint64_t procMemInfoAvailableHeadroomBytes(const ProcMemInfo& info) noexcept {
    if (!info.valid) return 0u;
    uint64_t available = 0u;
    if (info.hasMemAvailable) {
        available = info.memAvailableBytes;
    } else if (info.hasMemFree) {
        const uint64_t halfCached = info.cachedBytes / 2u;
        available = info.memFreeBytes > std::numeric_limits<uint64_t>::max() - halfCached
            ? std::numeric_limits<uint64_t>::max()
            : info.memFreeBytes + halfCached;
    }
    // 无 ActivityManager.MemoryInfo.threshold 时保留与典型 Android LMK 阈值一致的保守余量。
    const uint64_t lmkReserve = info.memTotalBytes > 0u
        ? std::min<uint64_t>(info.memTotalBytes / 16u, 256u * kMiB) : 0u;
    return available > lmkReserve ? available - lmkReserve : 0u;
}

void setAndroidMemoryHint(const AndroidMemoryHint& hint) noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    auto& state = mobileMemoryState();
    state.androidHint = hint;
    state.pendingAndroidTrimLevel = hint.valid ? hint.trimLevel : 0;
}

void setAndroidMemoryTrimLevel(int32_t trimLevel) noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    auto& state = mobileMemoryState();
    state.pendingAndroidTrimLevel = trimLevel;
    if (state.androidHint.valid) {
        state.androidHint.trimLevel = trimLevel;
    }
}

void clearAndroidMemoryHint() noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    auto& state = mobileMemoryState();
    state.androidHint = AndroidMemoryHint{};
    state.pendingAndroidTrimLevel = 0;
}

AndroidMemoryHint currentAndroidMemoryHint() noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    return mobileMemoryState().androidHint;
}

void currentAndroidMemoryState(AndroidMemoryHint& outHint, int32_t& outPendingTrimLevel) noexcept {
    std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
    const auto& state = mobileMemoryState();
    outHint = state.androidHint;
    outPendingTrimLevel = state.pendingAndroidTrimLevel;
}

uint64_t applyAndroidTrimLevelBytes(uint64_t headroomBytes, int32_t trimLevel) noexcept {
    return applyAndroidTrimLevel(headroomBytes, trimLevel);
}

uint64_t androidAvailableHeadroomBytes(const AndroidMemoryHint& hint) noexcept {
    if (!hint.valid || hint.lowMemory) return 0u;
    const uint64_t aboveThreshold = hint.availMemBytes > hint.thresholdBytes
        ? hint.availMemBytes - hint.thresholdBytes : 0u;
    return applyAndroidTrimLevel(aboveThreshold, hint.trimLevel);
}

ResolvedMobileHeadroom resolveAndroidMemoryHeadroom(
    const AndroidMemoryHint& hint, const ProcMemInfo& procMemInfo) noexcept {
    ResolvedMobileHeadroom resolved;
    if (hint.valid) {
        resolved.headroomBytes = androidAvailableHeadroomBytes(hint);
        resolved.totalBytes = hint.totalMemBytes > 0u ? hint.totalMemBytes : procMemInfo.memTotalBytes;
        resolved.source = GpuBudgetSource::AndroidMemoryHint;
        return resolved;
    }
    if (procMemInfo.valid) {
        resolved.headroomBytes = procMemInfoAvailableHeadroomBytes(procMemInfo);
        resolved.totalBytes = procMemInfo.memTotalBytes;
        resolved.source = GpuBudgetSource::ProcMemInfo;
        return resolved;
    }
    return resolved;
}

ResolvedMobileHeadroom currentAndroidMemoryHeadroom() noexcept {
    AndroidMemoryHint hint;
    int32_t pendingTrim = 0;
    {
        std::lock_guard<std::mutex> lock(mobileMemoryStateMutex());
        const auto& state = mobileMemoryState();
        hint = state.androidHint;
        pendingTrim = state.pendingAndroidTrimLevel;
    }
    if (hint.valid) {
        return resolveAndroidMemoryHeadroom(hint, ProcMemInfo{});
    }
#if defined(__ANDROID__)
    const ProcMemInfo procInfo = readProcMemInfo();
    ResolvedMobileHeadroom resolved = resolveAndroidMemoryHeadroom(hint, procInfo);
    if (resolved.source == GpuBudgetSource::ProcMemInfo && pendingTrim > 0) {
        resolved.headroomBytes = applyAndroidTrimLevel(resolved.headroomBytes, pendingTrim);
    }
    return resolved;
#else
    (void)pendingTrim;
    return {};
#endif
}

GpuMemoryBudget androidGlesMemoryBudget(const AndroidGlesMemoryInput& input) noexcept {
    GpuMemoryBudget budget;
    const uint64_t defaultBand = input.defaultBandBytes > 0u ? input.defaultBandBytes : kDefaultMobileBandBytes;
    if (input.source == GpuBudgetSource::Unknown) {
        const uint64_t maxSsbo = input.maxSsboBytes;
        budget.legacyResidentBufferBytes = maxSsbo > 0u
            ? std::min(kGlesDefaultResidentBufferBytes, maxSsbo) : kGlesDefaultResidentBufferBytes;
        budget.bandBudgetBytes = maxSsbo > 0u ? std::min(defaultBand, maxSsbo) : defaultBand;
        budget.maxBufferBytes = maxSsbo > 0u ? maxSsbo : kGlesDefaultResidentBufferBytes;
        budget.source = GpuBudgetSource::Unknown;
        return budget;
    }
    const uint64_t effectiveHeadroom = capVramBytes(input.headroomBytes, input.simulatedVramBytes);
    budget.deviceBudgetBytes = effectiveHeadroom;
    budget.residentBudgetBytes = percentOf(effectiveHeadroom, kMobileGpuBudgetPercent);
    budget.hostStagingBudgetBytes = percentOf(effectiveHeadroom, kMobileHostStagingPercent);
    budget.source = input.source;
    const uint64_t deviceMaxBuf = input.maxSsboBytes > 0u
        ? input.maxSsboBytes : std::numeric_limits<uint64_t>::max();
    budget.maxBufferBytes = budget.residentBudgetBytes > 0u
        ? std::min(deviceMaxBuf, budget.residentBudgetBytes) : 0u;
    budget.legacyResidentBufferBytes = std::min(
        {kGlesDefaultResidentBufferBytes, effectiveHeadroom / 16u, budget.maxBufferBytes});
    budget.bandBudgetBytes = budget.residentBudgetBytes > 0u
        ? std::min({defaultBand, budget.residentBudgetBytes / 6u, budget.maxBufferBytes}) : 0u;
    return budget;
}

GpuMemoryBudget resolveAndroidGlesMemoryBudget(uint64_t maxSsboBytes, uint64_t defaultBandBytes) noexcept {
    const ResolvedMobileHeadroom resolved = currentAndroidMemoryHeadroom();
    AndroidGlesMemoryInput input;
    input.maxSsboBytes = maxSsboBytes;
    input.headroomBytes = resolved.headroomBytes;
    input.source = resolved.source;
    input.simulatedVramBytes = simulatedVramBytes();
    input.defaultBandBytes = defaultBandBytes;
    return androidGlesMemoryBudget(input);
}

uint64_t androidHostAvailableMemoryBytes(
    const AndroidMemoryHint& hint,
    const ProcMemInfo& procMemInfo,
    uint64_t osTotalBytes,
    uint64_t osAvailableBytes,
    uint64_t processResidentBytes,
    int32_t pendingTrimLevel) noexcept {
    const uint64_t effectiveTotal = osTotalBytes > 0u
        ? osTotalBytes
        : (hint.valid && hint.totalMemBytes > 0u ? hint.totalMemBytes : procMemInfo.memTotalBytes);
    const uint64_t processCap = effectiveTotal > 0u
        ? (processResidentBytes < effectiveTotal / 2u ? effectiveTotal / 2u - processResidentBytes : 0u)
        : std::numeric_limits<uint64_t>::max();
    if (hint.valid) {
        return std::min(androidAvailableHeadroomBytes(hint), processCap);
    }
    if (procMemInfo.valid) {
        const uint64_t headroom = applyAndroidTrimLevel(procMemInfoAvailableHeadroomBytes(procMemInfo), pendingTrimLevel);
        return std::min(headroom, processCap);
    }
    const uint64_t scaledOs = applyAndroidTrimLevel(osAvailableBytes, pendingTrimLevel);
    return std::min(scaledOs, processCap);
}

#if defined(_WIN32)
D3D11AdapterMemory queryD3D11AdapterMemory(IDXGIAdapter* adapter) noexcept {
    D3D11AdapterMemory memory;
    if (!adapter) return memory;
    DXGI_ADAPTER_DESC desc{};
    if (SUCCEEDED(adapter->GetDesc(&desc))) {
        memory.dedicatedVideoMemory = desc.DedicatedVideoMemory;
        memory.sharedSystemMemory = desc.SharedSystemMemory;
    }
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(adapter3.GetAddressOf()))) && adapter3 &&
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
        memory.hasVideoMemoryInfo = true;
        memory.localBudget = info.Budget;
        memory.localCurrentUsage = info.CurrentUsage;
    }
    return memory;
}
#endif

void GpuMemoryLedger::allocated(uint64_t bytes, bool deviceLocal) noexcept {
    auto& live = deviceLocal ? liveDevice_ : liveHost_;
    auto& peak = deviceLocal ? peakDevice_ : peakHost_;
    raiseTo(peak, live.fetch_add(bytes, std::memory_order_relaxed) + bytes);
    allocations_.fetch_add(1u, std::memory_order_relaxed);
}

void GpuMemoryLedger::released(uint64_t bytes, bool deviceLocal) noexcept {
    subtractClamped(deviceLocal ? liveDevice_ : liveHost_, bytes);
}

void GpuMemoryLedger::resetPeak() noexcept {
    peakDevice_.store(liveDevice_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    peakHost_.store(liveHost_.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

} // namespace sony2fuji
