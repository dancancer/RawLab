#include "gpu/gpu_memory_budget.h"
#include "gpu/simulated_vram.h"

#include <algorithm>

#if defined(_WIN32)
#include <dxgi1_4.h>
#include <wrl/client.h>
#endif

namespace sony2fuji {
namespace {

constexpr uint64_t kMiB = uint64_t(1) << 20;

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
