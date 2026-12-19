#pragma once

#if defined(SONY2FUJI_ENABLE_D3D11)

#include "backends/gpu/common/hdr_gpu.h"
#include "backends/gpu/common/hdr_gpu_bands.h"
#include "base/gpu_memory_budget.h"
#include "backends/gpu/common/device_retry.h"
#include "domain/hdr/hdr_look.h"
#include "domain/geometry/photo_geometry.h"
#include "base/processing_cancellation.h"

#include "backends/gpu/d3d11/d3d11_recovery.h"
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#ifdef RGB
#undef RGB
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>

namespace sony2fuji::hdr::detail {

struct D3D11CapabilityLimitError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void throwD3D11BandLimit(const char* msg);

inline void checked(HRESULT hr) {
    if (FAILED(hr)) throw D3D11Failure(hr);
}

void trimDxgiDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept;

struct D3D11Buffer {
    Microsoft::WRL::ComPtr<ID3D11Buffer> buf;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    size_t bytes = 0;
    size_t stride = 0;
    bool raw = false;
};

struct D3D11HdrContext {
    std::mutex mutex;
    DeviceRetry retry;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> editShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> geomShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> resampleHShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> resampleVShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> detailStopsShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> detailVeilShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> detailApplyShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> effectsShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> outSharpenShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> analyzeShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> displayShader;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> displaySurfaceVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> displaySurfacePs;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> displaySurfaceRasterizer;

    Microsoft::WRL::ComPtr<ID3D11Buffer> cbEdit;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbCurve;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbGeom;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbResample;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbDetail;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbEffects;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbDisplay;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cbDispatch;

    LUID adapterLuid{};
    bool hasAdapterLuid = false;
    bool isSoftwareAdapter = false;
    bool initialized = false;
    // #933 G6：每个入口前按这块适配器重读 DXGI 额度；WARP 测试构建为空，用固定默认预算。
    Microsoft::WRL::ComPtr<IDXGIAdapter> budgetAdapter;
    GpuMemoryBudget lastBudget{};
    GpuExecutionPlan lastPlan{};
    std::atomic<uint64_t> bandedDispatches{0};
    std::string initError;

    void resetDeviceState();
    bool ensureReady(std::string* outErr = nullptr);
    void ensureDisplaySurfacePipeline();
};

D3D11HdrContext& sharedD3D11Context();

D3D11Buffer allocStructured(ID3D11Device* dev, size_t count, size_t stride, bool writable, const void* initial = nullptr);
D3D11Buffer allocRawBytes(ID3D11Device* dev, size_t totalBytes);
void readbackBufferReuse(
    ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, size_t copyBytes, void* dst,
    Microsoft::WRL::ComPtr<ID3D11Buffer>& staging, size_t& stagingBytes);
void readbackBuffer(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, size_t copyBytes, void* dst);
void ensureStructured(ID3D11Device* dev, D3D11Buffer& buf, size_t count, size_t stride, bool writable);
void ensureRawBytes(ID3D11Device* dev, D3D11Buffer& buf, size_t totalBytes);
void uploadBufferBytes(ID3D11DeviceContext* ctx, D3D11Buffer& buf, const void* src, size_t bytes);

GpuMemoryBudget adapterHdrMemoryBudget(const D3D11HdrContext& ctx) noexcept;
GpuMemoryBudget computeAdmittedHdrBudget(const D3D11HdrContext& ctx) noexcept;
void finalizeHdrAdmission(D3D11HdrContext& ctx, const GpuMemoryBudget& budget, const GpuExecutionPlan& plan);

struct HdrAdmission {
    GpuExecutionPlan plan;
    HdrBandBudget bands;
    bool banded() const noexcept { return plan.tier == GpuExecutionTier::Banded; }
};

template <typename Footprint>
inline HdrAdmission admitHdrFootprint(D3D11HdrContext& ctx, Footprint&& footprint) {
    const GpuMemoryBudget budget = computeAdmittedHdrBudget(ctx);
    HdrAdmission admission{{}, hdrBandBudgetFor(budget)};
    admission.plan = planGpuFootprint(footprint(admission.bands), budget);
    finalizeHdrAdmission(ctx, budget, admission.plan);
    return admission;
}

void unbindViews(ID3D11DeviceContext* ctx);
void dispatchGrid2D(
    D3D11HdrContext& c, ID3D11ComputeShader* shader, uint64_t items,
    uint32_t dstRowOffset = 0u, uint32_t srcPixelOffset = 0u, uint32_t bandRows = 0u);

void runD3D11DetailBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    const HdrBandBudget& budget);

void runD3D11OutputSharpenBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget);

void runD3D11DetailPasses(
    D3D11HdrContext& ctx,
    D3D11Buffer*& bufA,
    D3D11Buffer*& bufB,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit);

void runD3D11PlanePipeline(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane);

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
