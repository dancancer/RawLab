#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
struct IDXGIAdapter;
#endif

namespace sony2fuji {

// 计划器（core/gpu_execution_plan.h 的 planGpuExecution）读取的显存额度。各后端用一个小适配器填写；
// 0 表示未知，计划器不据此放行常驻。#933 G1 只接 D3D11，Metal、GLES 和移动端预算在后续步骤。
enum class GpuBudgetSource : uint8_t {
    Unknown = 0,
    DxgiBudget = 1,     // IDXGIAdapter3::QueryVideoMemoryInfo 的本地段 Budget
    AdapterMemory = 2,  // 拿不到 Budget 时退回适配器描述里的显存大小
    Fixed = 3           // 设备建好之前的默认值和 WARP 测试构建
};

struct GpuMemoryBudget {
    uint64_t deviceBudgetBytes = 0;      // 设备给本进程的额度（已套用 SONY2FUJI_SIMULATED_VRAM_BYTES）
    uint64_t deviceUsageBytes = 0;       // 查询时本进程在本地段的全部占用（DXGI CurrentUsage）
    uint64_t otherUsageBytes = 0;        // 其中不在本渲染器账本里的部分（同进程其他设备、驱动开销）
    uint64_t residentBudgetBytes = 0;    // 整幅常驻时全部显存缓冲之和的上限
    uint64_t bandBudgetBytes = 0;        // 分带路径单带缓冲上限
    uint64_t maxBufferBytes = 0;         // 单个资源的硬上限
    // #933 之前的常驻规则：每个缓冲都不超过此值就整幅常驻。D3D11 为 clamp(显存 / 16, 一个分带, 1 GiB)。
    // 能分带的配方只按这条选择，像素和显存占用与改动前一致（见 planGpuExecution）。
    uint64_t legacyResidentBufferBytes = 0;
    uint64_t hostStagingBudgetBytes = 0; // 主机中转预算：主机内存那边（H 系列）接入前为 0，不检查
    GpuBudgetSource source = GpuBudgetSource::Unknown;
};

// 维护者 2026-12-18 的默认值（#933）：常驻总量不超过可用额度的 80%，余量留给桌面和驱动开销。
// 可用额度 = DXGI 额度 - 本进程里不在本渲染器账本上的占用（HDR/AI 设备、交换链等）；
// 其他进程的占用由系统体现在 DXGI 额度变小上。
inline constexpr uint64_t kResidentBudgetPercent = 80;

// D3D11 适配器在查询时报告的显存事实（每次渲染前重读）。
struct D3D11AdapterMemory {
    uint64_t dedicatedVideoMemory = 0;   // DXGI_ADAPTER_DESC1
    uint64_t sharedSystemMemory = 0;
    bool hasVideoMemoryInfo = false;     // QueryVideoMemoryInfo(LOCAL) 成功
    uint64_t localBudget = 0;
    uint64_t localCurrentUsage = 0;
    // 调用方账本上本渲染器已分配的本地显存，已包含在 localCurrentUsage 里；不算作其他占用，
    // 否则上一次渲染留下的常驻缓冲会挡住下一次同样大小的渲染。
    uint64_t ledgerLiveBytes = 0;
};

// D3D11 单个资源上限：min(max(128 MiB, 显存 / 4), 2048 MiB)，即
// D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_{A,B,C}_TERM。显存按“有独占显存用独占，
// 否则用共享内存”取，与原常驻判断一致。
uint64_t d3d11MaxResourceBytes(uint64_t adapterBytes) noexcept;

// 纯函数，模拟开关只在这一层生效：simulatedVramBytes 为 0 表示关闭。
GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t simulatedVramBytes,
    uint64_t bandBytes) noexcept;
// 同上，模拟值读环境变量 SONY2FUJI_SIMULATED_VRAM_BYTES。
GpuMemoryBudget d3d11MemoryBudget(const D3D11AdapterMemory& adapter, uint64_t bandBytes) noexcept;

#if defined(_WIN32)
// 读取适配器描述和本地段 QueryVideoMemoryInfo（IDXGIAdapter3）；后者失败时 hasVideoMemoryInfo 为 false。
D3D11AdapterMemory queryD3D11AdapterMemory(IDXGIAdapter* adapter) noexcept;
#endif

// 设备建好之前（查询接口没有渲染器时）和 WARP 测试构建用的保守默认值：单个缓冲不超过一个分带
// （与原 fitsDefaultResidentBudget 及原 WARP 构建的常驻上限相同），总量按原常驻上限 1 GiB。
GpuMemoryBudget defaultD3D11MemoryBudget(uint64_t bandBytes) noexcept;

// 每个设备一本账：后端经统一分配入口申请的每个资源都记在这里，资源销毁时扣回。
// peak 统计自上次 resetPeak() 以来本地显存（deviceLocal）和 CPU 可见中转缓冲的最高值。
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

} // namespace sony2fuji
