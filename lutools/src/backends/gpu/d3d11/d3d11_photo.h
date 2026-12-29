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
    bool fitsResidentBudget(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) const noexcept;
    static bool fitsDefaultResidentBudget(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) noexcept;
    bool supportsExecutionPlan(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) const noexcept;
    static bool supportsDefaultExecutionPlan(uint32_t width, uint32_t height,
        GpuStageSet stages = GpuStageSet::core()) noexcept;
    void releaseSourceCache() noexcept;
    void releaseWorkspace() noexcept;
    uint64_t sourceUploadCount() const noexcept;
    uint64_t readbackCount() const noexcept;
    uint64_t textureV5FieldBuilds() const noexcept;
    bool lastRenderResident() const noexcept;
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
    size_t residentBudgetBytes() const noexcept;
    GpuMemoryBudget memoryBudget() const noexcept;
    GpuExecutionPlan lastExecutionPlan() const noexcept;
    GpuExecutionReport lastExecutionReport() const noexcept;
    uint64_t deviceMemoryLiveBytes() const noexcept;
    uint64_t deviceMemoryPeakBytes() const noexcept;
    void resetDeviceMemoryPeak() noexcept;
    void* d3d11DeviceHandle() const noexcept;
    void* d3d11ContextHandle() const noexcept;
    bool adapterLuid(uint32_t& outLow, int32_t& outHigh) const noexcept;
    bool isHardwareAdapter() const noexcept;
    static bool disabledByEnvironment() noexcept;
private:
    bool renderWithTierRetries(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output, GpuRenderOutcome& outcome);
    bool renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output, GpuRenderOutcome& outcome);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    DeviceRetry retry_;
    GpuExecutionTier tierFloor_ = GpuExecutionTier::Resident;
    uint32_t deviceOomTierMask_ = 0;
    GpuExecutionReport lastReport_{};
    bool initUnavailable_ = false;
    std::string lastInitError_;
};

bool d3d11SupportsSharedSurface(uint32_t& outLuidLow, int32_t& outLuidHigh) noexcept;
}
