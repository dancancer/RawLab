#pragma once
#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/device_retry.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include <string>

namespace sony2fuji {
inline const char* d3d11FilterRgbShaderPrefix() noexcept {
    return R"hlsl(
#define V3 float3
struct RgbPixel { float r; float g; float b; };
cbuffer Parameters : register(b0) {
    uint width, height, step, level;
    uint channels, radius, stage, count;
    float sigma, strength, epsilon;
    uint direction;
    uint sourceRow, outputRow, baseIndex, firmThreshold;
    float4 vignette, grain;
    float4 roiRect;
    uint4 roiFullSize;
};
StructuredBuffer<RgbPixel> sourceA : register(t0);
StructuredBuffer<float> sourceB : register(t1);
RWStructuredBuffer<RgbPixel> outputA : register(u0);
RWStructuredBuffer<float> outputB : register(u1);
float readA(uint i) {
    RgbPixel p = sourceA[i / 3u];
    uint c = i % 3u;
    return c == 0u ? p.r : (c == 1u ? p.g : p.b);
}
float readB(uint i) { return sourceB[i]; }
void writeA(uint i, float value) {
    uint p = i / 3u;
    uint c = i % 3u;
    if (c == 0u) outputA[p].r = value;
    else if (c == 1u) outputA[p].g = value;
    else outputA[p].b = value;
}
void writeB(uint i, float value) { outputB[i] = value; }
)hlsl";
}

inline const char* d3d11FilterProxyShaderPrefix() noexcept {
    return R"hlsl(
#define V3 float3
struct RgbPixel { float r; float g; float b; };
cbuffer Parameters : register(b0) {
    uint width, height, step, level;
    uint channels, radius, stage, count;
    float sigma, strength, epsilon;
    uint direction;
    uint sourceRow, outputRow, baseIndex, firmThreshold;
    float4 vignette, grain;
    float4 roiRect;
    uint4 roiFullSize;
};
StructuredBuffer<RgbPixel> sourceRgb : register(t0);
StructuredBuffer<float> sourceA : register(t1);
StructuredBuffer<float> sourceB : register(t2);
RWStructuredBuffer<float> outputA : register(u0);
RWStructuredBuffer<float> outputB : register(u1);
float readA(uint i) {
    if (stage == 13u) {
        RgbPixel p = sourceRgb[i / 3u];
        uint c = i % 3u;
        return c == 0u ? p.r : (c == 1u ? p.g : p.b);
    }
    return sourceA[i];
}
float readB(uint i) { return sourceB[i]; }
void writeA(uint i, float value) { outputA[i] = value; }
void writeB(uint i, float value) { outputB[i] = value; }
)hlsl";
}

// Session-owned device/context and immutable linear RAW upload cache.
// Calls must be serial, as with the owning C ABI session.
class D3D11PhotoRenderer {
public:
    D3D11PhotoRenderer();
    ~D3D11PhotoRenderer();
    D3D11PhotoRenderer(const D3D11PhotoRenderer&) = delete;
    D3D11PhotoRenderer& operator=(const D3D11PhotoRenderer&) = delete;
    GpuRenderOutcome renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    GpuRenderOutcome renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    GpuRenderOutcome renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, const GpuSurfaceDesc& surface,
        GpuRenderStatsRequest* stats, uint64_t decodeRevision);
    bool render(const ImageData& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    bool isReadyForQuery() const noexcept;
    // 按执行计划判断给定阶段能否整幅常驻（T0）；stages 默认只含基础阶段（上传、调色、读回）。
    bool fitsResidentBudget(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) const noexcept;
    static bool fitsDefaultResidentBudget(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) noexcept;
    // 按执行计划判断给定阶段能否在 GPU 上执行（T0 整幅常驻、T1 部分常驻或 T2 分带，#933 G3）。
    bool supportsExecutionPlan(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) const noexcept;
    static bool supportsDefaultExecutionPlan(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) noexcept;
    void releaseSourceCache() noexcept;
    void releaseWorkspace() noexcept;
    uint64_t sourceUploadCount() const noexcept;
    uint64_t readbackCount() const noexcept;
    bool lastRenderResident() const noexcept;
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
    // 整幅常驻时全部缓冲之和的上限：(DXGI 额度 - 本进程账本之外的占用) 的 80%，最近一次渲染时读取；
    // 设备建好前为 0。
    size_t residentBudgetBytes() const noexcept;
    // 最近一次渲染（或建设备）时读取的显存预算（DXGI 额度，已套用模拟开关）；设备建好前为默认预算。
    GpuMemoryBudget memoryBudget() const noexcept;
    // 最近一次渲染的执行计划（按 memoryBudget() 计算）。
    GpuExecutionPlan lastExecutionPlan() const noexcept;
    // 最近一次渲染的执行层级诊断（#933 G5）：实际层级、首次计划层级、降级重试次数、带高与 halo、峰值与预算。
    // 渲染在计划之前就返回时 planned 为 false。
    GpuExecutionReport lastExecutionReport() const noexcept;
    // 设备账本：经 d3d11_allocator 创建、尚未释放的本地显存字节，以及自 resetDeviceMemoryPeak() 起的峰值。
    uint64_t deviceMemoryLiveBytes() const noexcept;
    uint64_t deviceMemoryPeakBytes() const noexcept;
    void resetDeviceMemoryPeak() noexcept;
    void* d3d11DeviceHandle() const noexcept;
    void* d3d11ContextHandle() const noexcept;
    bool adapterLuid(uint32_t& outLow, int32_t& outHigh) const noexcept;
    bool isHardwareAdapter() const noexcept;
    static bool disabledByEnvironment() noexcept;
private:
    // #933 G5：运行期设备显存不足（E_OUTOFMEMORY，设备仍健康）时降一级执行层级重试，最多 kMaxGpuTierRetries 次；
    // 用尽后返回 Unsupported / VramBudget（Auto 退 CPU，Force 失败）。
    bool renderWithTierRetries(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output, GpuRenderOutcome& outcome);
    bool renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output, GpuRenderOutcome& outcome);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    DeviceRetry retry_;
    GpuExecutionTier tierFloor_ = GpuExecutionTier::Resident;  // 本次尝试的计划起点（降级重试时抬高）
    uint32_t deviceOomTierMask_ = 0;                            // SONY2FUJI_SIMULATED_DEVICE_OOM_TIERS
    GpuExecutionReport lastReport_{};
    bool initUnavailable_ = false;
    std::string lastInitError_;
};

bool d3d11SupportsSharedSurface(uint32_t& outLuidLow, int32_t& outLuidHigh) noexcept;
}
