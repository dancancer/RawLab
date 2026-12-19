#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
struct IDXGIAdapter;
#endif

namespace sony2fuji {

// 计划器（core/gpu_execution_plan.h 的 planGpuExecution）读取的显存额度。各后端用一个小适配器填写；
// 0 表示未知，计划器不据此放行常驻。#933 G1 接 D3D11，G7 接入 iOS os_proc_available_memory 与 Android 内存提示。
enum class GpuBudgetSource : uint8_t {
    Unknown = 0,
    DxgiBudget = 1,             // IDXGIAdapter3::QueryVideoMemoryInfo 的本地段 Budget
    AdapterMemory = 2,          // 拿不到 Budget 时退回适配器描述里的显存大小
    Fixed = 3,                  // 设备建好之前的默认值和 WARP 测试构建
    IosProcAvailableMemory = 4, // iOS os_proc_available_memory() 进程可用余量（#933 G7）
    AndroidMemoryHint = 5,      // Android ActivityManager.MemoryInfo / onTrimMemory 提示（#933 G7）
    ProcMemInfo = 6             // Android/Linux 无显式提示时回退读取 /proc/meminfo（#933 G7）
};

constexpr bool isMobileBudgetSource(GpuBudgetSource source) noexcept {
    return source == GpuBudgetSource::IosProcAvailableMemory ||
        source == GpuBudgetSource::AndroidMemoryHint ||
        source == GpuBudgetSource::ProcMemInfo;
}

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

// --- #933 G7：移动端统一内存预算（iOS os_proc_available_memory + Android 内存提示 / /proc/meminfo）---
// 移动端 GPU 与宿主共享同一份物理/进程内存（jetsam / LMK）：
// - GPU 总预算占可用进程余量的 50%，留出 50% 给宿主解码/UI/系统缓冲；
// - T1 宿主中转预算占可用余量的 35%；
// - macOS（!TARGET_OS_IPHONE）不经过这些路径，保持 physicalMemory / 2 * 0.65 不变（决策 #7）。
inline constexpr uint64_t kMobileGpuBudgetPercent = 50;
inline constexpr uint64_t kMobileHostStagingPercent = 35;
inline constexpr uint64_t kIosDefaultResidentBufferBytes = uint64_t(48) << 20;
inline constexpr uint64_t kGlesDefaultResidentBufferBytes = uint64_t(64) << 20;

// iOS 进程可用内存余量（纯函数，单源公式）：
// - procAvailableBytes > 0 时直接使用 os_proc_available_memory()；
// - procAvailableBytes == 0 时：模拟器回退 min(physicalMemory / 4, 2 GiB)；真机保持 0（贴近 jetsam，禁止猜桌面比例）。
uint64_t iosAvailableMemoryBytes(
    uint64_t procAvailableBytes, uint64_t physicalMemoryBytes, bool isSimulator) noexcept;

// 读取当前 iOS 进程可用余量（真机/模拟器调用 os_proc_available_memory()；若设置了单测覆盖则优先返回覆盖值）。
uint64_t iosProcessAvailableMemoryBytes() noexcept;

// 仅测试用 RAII 覆盖缝：在当前进程内确定性注入 os_proc_available_memory() 返回值（含 0）。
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
    uint64_t procAvailableBytes = 0;            // os_proc_available_memory()
    uint64_t physicalMemoryBytes = 0;           // NSProcessInfo.processInfo.physicalMemory
    bool isSimulator = false;                   // TARGET_OS_SIMULATOR
    uint64_t recommendedMaxWorkingSetBytes = 0; // MTLDevice.recommendedMaxWorkingSetSize（若可用）
    uint64_t maxBufferLength = 0;               // MTLDevice.maxBufferLength
    uint64_t simulatedVramBytes = 0;            // SONY2FUJI_SIMULATED_VRAM_BYTES（0 表示关闭）
    uint64_t defaultBandBytes = uint64_t(16) << 20;
};

// 纯函数：由 iOS 进程余量与 Metal 设备上限推导 GpuMemoryBudget。
GpuMemoryBudget iosMetalMemoryBudget(const IosMetalMemoryInput& input) noexcept;

// /proc/meminfo 解析结果（供 Android 原生回退与单测复用）。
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

// Android 应用层（Kotlin）采集的原始系统内存事实；不含任何比例/预算公式（单源公式留在 lutools）。
struct AndroidMemoryHint {
    bool valid = false;          // true 表示应用已推送显式提示
    uint64_t availMemBytes = 0;  // ActivityManager.MemoryInfo.availMem
    uint64_t thresholdBytes = 0; // ActivityManager.MemoryInfo.threshold
    uint64_t totalMemBytes = 0;  // ActivityManager.MemoryInfo.totalMem（未知可为 0）
    bool lowMemory = false;      // ActivityManager.MemoryInfo.lowMemory
    int32_t trimLevel = 0;       // ComponentCallbacks2.onTrimMemory level（0 表示无压力）
};

void setAndroidMemoryHint(const AndroidMemoryHint& hint) noexcept;
void setAndroidMemoryTrimLevel(int32_t trimLevel) noexcept;
void clearAndroidMemoryHint() noexcept;
AndroidMemoryHint currentAndroidMemoryHint() noexcept;
void currentAndroidMemoryState(AndroidMemoryHint& outHint, int32_t& outPendingTrimLevel) noexcept;
uint64_t applyAndroidTrimLevelBytes(uint64_t headroomBytes, int32_t trimLevel) noexcept;

// 纯函数：按 Android MemoryInfo + trimLevel 推导进程可用余量（lowMemory 或 TRIM_MEMORY_COMPLETE 时为 0）。
uint64_t androidAvailableHeadroomBytes(const AndroidMemoryHint& hint) noexcept;

struct ResolvedMobileHeadroom {
    uint64_t headroomBytes = 0;
    uint64_t totalBytes = 0;
    GpuBudgetSource source = GpuBudgetSource::Unknown;
};

// 纯函数：显式 Android 提示优先，否则在有 /proc/meminfo 时退回 ProcMemInfo。
ResolvedMobileHeadroom resolveAndroidMemoryHeadroom(
    const AndroidMemoryHint& hint, const ProcMemInfo& procMemInfo) noexcept;
// 运行时查询：优先当前显式提示；在 __ANDROID__ 上无提示时自动读取 /proc/meminfo。
ResolvedMobileHeadroom currentAndroidMemoryHeadroom() noexcept;

struct AndroidGlesMemoryInput {
    uint64_t maxSsboBytes = 0;       // GL_MAX_SHADER_STORAGE_BLOCK_SIZE（0 表示未知）
    uint64_t headroomBytes = 0;      // 解析后的 Android 进程可用余量
    GpuBudgetSource source = GpuBudgetSource::Unknown;
    uint64_t simulatedVramBytes = 0; // SONY2FUJI_SIMULATED_VRAM_BYTES（0 表示关闭）
    uint64_t defaultBandBytes = uint64_t(16) << 20;
};

// 纯函数：由 Android 进程余量与 GLES SSBO 上限推导 GpuMemoryBudget。
GpuMemoryBudget androidGlesMemoryBudget(const AndroidGlesMemoryInput& input) noexcept;
// 运行时组合：读取 currentAndroidMemoryHeadroom() + SONY2FUJI_SIMULATED_VRAM_BYTES。
GpuMemoryBudget resolveAndroidGlesMemoryBudget(
    uint64_t maxSsboBytes, uint64_t defaultBandBytes = uint64_t(16) << 20) noexcept;

// 宿主内存准入纯函数：结合 Android 提示（或 /proc/meminfo 与待处理 trim 等级）与进程驻留占用，
// 返回可供 0.65 规则使用的可用余量。
uint64_t androidHostAvailableMemoryBytes(
    const AndroidMemoryHint& hint,
    const ProcMemInfo& procMemInfo,
    uint64_t osTotalBytes,
    uint64_t osAvailableBytes,
    uint64_t processResidentBytes,
    int32_t pendingTrimLevel = 0) noexcept;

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
