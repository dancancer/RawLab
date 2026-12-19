#if defined(SONY2FUJI_ENABLE_D3D11)

#include "gpu/hdr_gpu.h"
#include "gpu/hdr_gpu_bands.h"
#include "gpu/d3d11_hdr_shader.h"
#include "gpu/d3d11_allocator.h"
#include "gpu/d3d11_recovery.h"
#include "base/gpu_memory_budget.h"
#include "gpu/d3d11_shader_cache.h"
#include "gpu/device_retry.h"
#include "domain/hdr/hdr_look.h"
#include "domain/geometry/photo_geometry.h"
#include "base/processing_cancellation.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include "gpu/dxgi_adapter_policy.h"
#include "base/simulated_vram.h"
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif

namespace sony2fuji::hdr::detail {
namespace {

using Microsoft::WRL::ComPtr;

struct D3D11CapabilityLimitError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void throwD3D11BandLimit(const char* msg) {
    throw D3D11CapabilityLimitError(std::string("D3D11 ") + msg);
}

void checked(HRESULT hr) {
    if (FAILED(hr)) throw D3D11Failure(hr);
}

void trimDxgiDevice(ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept {
    if (ctx) {
        ctx->Flush();
    }
    if (!dev) return;
    ComPtr<IDXGIDevice3> dxgi3;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi3))) && dxgi3) {
        dxgi3->Trim();
    }
}

struct D3D11Buffer {
    ComPtr<ID3D11Buffer> buf;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    size_t bytes = 0;
    size_t stride = 0;
    bool raw = false;
};

struct D3D11HdrContext {
    std::mutex mutex;
    DeviceRetry retry;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;

    ComPtr<ID3D11ComputeShader> editShader;
    ComPtr<ID3D11ComputeShader> geomShader;
    ComPtr<ID3D11ComputeShader> resampleHShader;
    ComPtr<ID3D11ComputeShader> resampleVShader;
    ComPtr<ID3D11ComputeShader> detailStopsShader;
    ComPtr<ID3D11ComputeShader> detailVeilShader;
    ComPtr<ID3D11ComputeShader> detailApplyShader;
    ComPtr<ID3D11ComputeShader> effectsShader;
    ComPtr<ID3D11ComputeShader> outSharpenShader;
    ComPtr<ID3D11ComputeShader> analyzeShader;
    ComPtr<ID3D11ComputeShader> displayShader;
    ComPtr<ID3D11VertexShader> displaySurfaceVs;
    ComPtr<ID3D11PixelShader> displaySurfacePs;
    ComPtr<ID3D11RasterizerState> displaySurfaceRasterizer;

    ComPtr<ID3D11Buffer> cbEdit;
    ComPtr<ID3D11Buffer> cbCurve;
    ComPtr<ID3D11Buffer> cbGeom;
    ComPtr<ID3D11Buffer> cbResample;
    ComPtr<ID3D11Buffer> cbDetail;
    ComPtr<ID3D11Buffer> cbEffects;
    ComPtr<ID3D11Buffer> cbDisplay;
    ComPtr<ID3D11Buffer> cbDispatch;

    LUID adapterLuid{};
    bool hasAdapterLuid = false;
    bool isSoftwareAdapter = false;
    bool initialized = false;
    // #933 G6：每个入口前按这块适配器重读 DXGI 额度；WARP 测试构建为空，用固定默认预算。
    ComPtr<IDXGIAdapter> budgetAdapter;
    GpuMemoryBudget lastBudget{};
    GpuExecutionPlan lastPlan{};
    std::atomic<uint64_t> bandedDispatches{0};
    std::string initError;

    void resetDeviceState() {
        editShader.Reset();
        geomShader.Reset();
        resampleHShader.Reset();
        resampleVShader.Reset();
        detailStopsShader.Reset();
        detailVeilShader.Reset();
        detailApplyShader.Reset();
        effectsShader.Reset();
        outSharpenShader.Reset();
        analyzeShader.Reset();
        displayShader.Reset();
        displaySurfaceVs.Reset();
        displaySurfacePs.Reset();
        displaySurfaceRasterizer.Reset();
        cbEdit.Reset();
        cbCurve.Reset();
        cbGeom.Reset();
        cbResample.Reset();
        cbDetail.Reset();
        cbEffects.Reset();
        cbDisplay.Reset();
        cbDispatch.Reset();
        context.Reset();
        device.Reset();
        budgetAdapter.Reset();
        adapterLuid = {};
        hasAdapterLuid = false;
        isSoftwareAdapter = false;
        initialized = false;
    }

    bool ensureReady(std::string* outErr = nullptr) {
        std::lock_guard<std::mutex> lock(mutex);
        if (initialized && device && context) return true;
        const auto now = DeviceRetry::Clock::now();
        if (!retry.ready(now)) {
            if (outErr) *outErr = initError.empty() ? "D3D11 HDR retry cooldown active" : initError;
            return false;
        }
        try {
#if defined(RAWLAB_D3D11_TESTING)
            d3d11_test::createDevice(device, context, false);
#else
            ComPtr<IDXGIFactory1> factory;
            checked(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())));
            std::vector<ComPtr<IDXGIAdapter1>> adapters;
            for (UINT i = 0;; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_ADAPTER_DESC1 desc{};
                if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) && isHardwareDxgiAdapterDesc(desc)) {
                    adapters.push_back(adapter);
                }
            }
            std::stable_sort(adapters.begin(), adapters.end(), [](const auto& a, const auto& b) {
                DXGI_ADAPTER_DESC1 x{}, y{};
                a->GetDesc1(&x);
                b->GetDesc1(&y);
                return x.DedicatedVideoMemory > y.DedicatedVideoMemory;
            });
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
            for (const auto& adapter : adapters) {
                if (SUCCEEDED(D3D11CreateDevice(
                        adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                        levels, 1, D3D11_SDK_VERSION, &device, nullptr, &context))) {
                    break;
                }
            }
            if (!device || !context) {
                initError = "No Direct3D 11 hardware adapter";
                retry.failed(now);
                if (outErr) *outErr = initError;
                return false;
            }
#endif
            adapterLuid = {};
            hasAdapterLuid = false;
            isSoftwareAdapter = false;
            budgetAdapter.Reset();
            ComPtr<IDXGIDevice> dxgiDevice;
            if (device && SUCCEEDED(device.As(&dxgiDevice))) {
                ComPtr<IDXGIAdapter> adapter;
                if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
                    ComPtr<IDXGIAdapter1> adapter1;
                    DXGI_ADAPTER_DESC1 adesc{};
                    if (SUCCEEDED(adapter.As(&adapter1)) && adapter1 && SUCCEEDED(adapter1->GetDesc1(&adesc))) {
                        adapterLuid = adesc.AdapterLuid;
                        hasAdapterLuid = true;
                        isSoftwareAdapter = isSoftwareDxgiAdapterDesc(adesc);
#if !defined(RAWLAB_D3D11_TESTING)
                        budgetAdapter = adapter;
#endif
                    }
                }
            }
            auto compileEntry = [&](const char* entry, ComPtr<ID3D11ComputeShader>& outShader) {
                const auto bc = compileD3D11Shader(
                    "RawLab HDR shader", d3d11HdrShaderSource(), entry, "cs_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
                checked(device->CreateComputeShader(bc.data(), bc.size(), nullptr, &outShader));
            };
            compileEntry("hdr_edit_main", editShader);
            compileEntry("hdr_geometry_main", geomShader);
            compileEntry("hdr_resample_h_main", resampleHShader);
            compileEntry("hdr_resample_v_main", resampleVShader);
            compileEntry("hdr_detail_stops_main", detailStopsShader);
            compileEntry("hdr_detail_veil_sample_main", detailVeilShader);
            compileEntry("hdr_detail_apply_main", detailApplyShader);
            compileEntry("hdr_effects_main", effectsShader);
            compileEntry("hdr_output_sharpen_main", outSharpenShader);
            compileEntry("hdr_analyze_luminance_main", analyzeShader);
            compileEntry("hdr_map_display_main", displayShader);

            auto makeCb = [&](UINT size, ComPtr<ID3D11Buffer>& cb) {
                D3D11_BUFFER_DESC desc{};
                desc.ByteWidth = size;
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                checked(d3d11CreateBuffer(device.Get(), &desc, nullptr, &cb));
            };
            makeCb(sizeof(HdrEditGpuParams), cbEdit);
            makeCb(sizeof(HdrCurveGpuParams), cbCurve);
            makeCb(sizeof(HdrGeomGpuParams), cbGeom);
            makeCb(sizeof(HdrResampleGpuParams), cbResample);
            makeCb(sizeof(HdrDetailGpuParams), cbDetail);
            makeCb(sizeof(HdrEffectsGpuParams), cbEffects);
            makeCb(sizeof(HdrDisplayGpuParams), cbDisplay);
            makeCb(16u, cbDispatch);

            retry.succeeded();
            initialized = true;
            return true;
        } catch (const std::exception& e) {
            initError = e.what();
            resetDeviceState();
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }
    }
};

D3D11HdrContext& sharedD3D11Context() {
    static D3D11HdrContext ctx;
    return ctx;
}

D3D11Buffer allocStructured(ID3D11Device* dev, size_t count, size_t stride, bool writable, const void* initial = nullptr) {
    D3D11Buffer out;
    const size_t safeCount = std::max<size_t>(count, 1u);
    if (safeCount > std::numeric_limits<UINT>::max() / stride) {
        throw std::runtime_error("D3D11 HDR buffer size overflow");
    }
    const size_t bytes = safeCount * stride;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(bytes);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (writable ? D3D11_BIND_UNORDERED_ACCESS : 0u);
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = static_cast<UINT>(stride);
    D3D11_SUBRESOURCE_DATA initData{};
    if (initial && count > 0u) {
        initData.pSysMem = initial;
    }
    checked(d3d11CreateBuffer(dev, &desc, (initial && count > 0u) ? &initData : nullptr, &out.buf));
    checked(dev->CreateShaderResourceView(out.buf.Get(), nullptr, &out.srv));
    if (writable) {
        checked(dev->CreateUnorderedAccessView(out.buf.Get(), nullptr, &out.uav));
    }
    out.bytes = bytes;
    out.stride = stride;
    out.raw = false;
    return out;
}

D3D11Buffer allocRawBytes(ID3D11Device* dev, size_t totalBytes) {
    D3D11Buffer out;
    const size_t words = std::max<size_t>(1u, (totalBytes + 3u) / 4u);
    if (words > std::numeric_limits<UINT>::max() / 4u) {
        throw std::runtime_error("D3D11 HDR raw byte buffer overflow");
    }
    const size_t bytes = words * 4u;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(bytes);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    checked(d3d11CreateBuffer(dev, &desc, nullptr, &out.buf));
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.FirstElement = 0;
    uavDesc.Buffer.NumElements = static_cast<UINT>(words);
    uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    checked(dev->CreateUnorderedAccessView(out.buf.Get(), &uavDesc, &out.uav));
    out.bytes = bytes;
    out.stride = 4u;
    out.raw = true;
    return out;
}

void readbackBufferReuse(
    ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, size_t copyBytes, void* dst,
    ComPtr<ID3D11Buffer>& staging, size_t& stagingBytes) {
    if (copyBytes == 0u) return;
    if (!staging || stagingBytes < copyBytes) {
        staging.Reset();
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(copyBytes);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        checked(d3d11CreateBuffer(dev, &desc, nullptr, &staging));
        stagingBytes = copyBytes;
    }
    D3D11_BOX box{};
    box.right = static_cast<UINT>(copyBytes);
    box.bottom = 1;
    box.back = 1;
    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src, 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    checked(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    std::memcpy(dst, mapped.pData, copyBytes);
    ctx->Unmap(staging.Get(), 0);
}

void readbackBuffer(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, size_t copyBytes, void* dst) {
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;
    readbackBufferReuse(dev, ctx, src, copyBytes, dst, staging, stagingBytes);
}

void ensureStructured(ID3D11Device* dev, D3D11Buffer& buf, size_t count, size_t stride, bool writable) {
    const size_t safeCount = std::max<size_t>(count, 1u);
    if (safeCount > std::numeric_limits<UINT>::max() / stride) {
        throw std::runtime_error("D3D11 HDR buffer size overflow");
    }
    const size_t needBytes = safeCount * stride;
    if (!buf.buf || buf.bytes < needBytes || buf.stride != stride || buf.raw || (writable && !buf.uav)) {
        buf = allocStructured(dev, safeCount, stride, writable, nullptr);
    }
}

void ensureRawBytes(ID3D11Device* dev, D3D11Buffer& buf, size_t totalBytes) {
    const size_t words = std::max<size_t>(1u, (totalBytes + 3u) / 4u);
    const size_t needBytes = words * 4u;
    if (!buf.buf || buf.bytes < needBytes || !buf.raw) {
        buf = allocRawBytes(dev, totalBytes);
    }
}

void uploadBufferBytes(ID3D11DeviceContext* ctx, D3D11Buffer& buf, const void* src, size_t bytes) {
    if (bytes == 0u) return;
    D3D11_BOX box{};
    box.right = static_cast<UINT>(bytes);
    box.bottom = 1;
    box.back = 1;
    ctx->UpdateSubresource(buf.buf.Get(), 0, &box, src, 0, 0);
}

// 设备建好前与 WARP 测试构建沿用改动前的 HDR 默认值：常驻总量 16 MiB、单资源 128 MiB；总额度按 1 GiB 计。
GpuMemoryBudget defaultHdrMemoryBudget() noexcept {
    GpuMemoryBudget budget = defaultD3D11MemoryBudget(kHdrBandBytes);
    budget.maxBufferBytes = d3d11MaxResourceBytes(0u);
    return budget;
}

// #933 G6：每个入口前重读 DXGI 额度（照片渲染器、DirectML、交换链可能在 HDR 设备建好之后才占用显存，
// WDDM 超额时静默换页）。本设备账本上的缓冲不算其他占用。legacyResidentBufferBytes 即改动前的
// HDR 常驻总量上限 clamp(显存 / 16, 16 MiB, 1 GiB)，模拟开关同样生效。
GpuMemoryBudget adapterHdrMemoryBudget(const D3D11HdrContext& ctx) noexcept {
    if (!ctx.budgetAdapter) return defaultHdrMemoryBudget();
    D3D11AdapterMemory memory = queryD3D11AdapterMemory(ctx.budgetAdapter.Get());
    const GpuMemoryLedger* ledger = d3d11DeviceLedger(ctx.device.Get());
    memory.ledgerLiveBytes = ledger ? ledger->liveDeviceBytes() : 0u;
    return d3d11MemoryBudget(memory, kHdrBandBytes);
}

struct HdrAdmission {
    GpuExecutionPlan plan;
    HdrBandBudget bands;
    bool banded() const noexcept { return plan.tier == GpuExecutionTier::Banded; }
};

// 按总占用经共享计划器（planGpuFootprint）选择整幅常驻、分带或不支持，并记下计划供诊断与测试。
// 没有可用的 GPU 层级时按能力上限报错：Auto 退 CPU，Force 如实失败。
// SONY2FUJI_D3D11_HDR_BUDGET_BYTES（测试用）只能调低旧常驻总量上限，同时缩小分带，与改动前一致。
template <typename Footprint>
HdrAdmission admitHdrFootprint(D3D11HdrContext& ctx, Footprint&& footprint) {
    GpuMemoryBudget budget = adapterHdrMemoryBudget(ctx);
    const size_t legacy = static_cast<size_t>(budget.legacyResidentBufferBytes);
    budget.legacyResidentBufferBytes = parseHdrBudgetEnv("SONY2FUJI_D3D11_HDR_BUDGET_BYTES", legacy, legacy);
    HdrAdmission admission{{}, hdrBandBudgetFor(budget)};
    admission.plan = planGpuFootprint(footprint(admission.bands), budget);
    ctx.lastBudget = budget;
    ctx.lastPlan = admission.plan;
    if (admission.plan.tier == GpuExecutionTier::Unsupported) {
        const auto mib = [](uint64_t bytes) {
            return bytes == kHdrNoBandPlan ? std::string("n/a") : std::to_string(bytes >> 20) + " MiB";
        };
        throw D3D11CapabilityLimitError("D3D11 HDR frame exceeds the Direct3D 11 VRAM budget (resident " +
            mib(admission.plan.residentDeviceBytes) + ", banded " + mib(admission.plan.bandedDeviceBytes) +
            ", budget " + mib(budget.residentBudgetBytes) + ", single buffer limit " + mib(budget.maxBufferBytes) + ")");
    }
    return admission;
}

void unbindViews(ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* nullSrvs[4]{};
    ID3D11UnorderedAccessView* nullUavs[4]{};
    ctx->CSSetShaderResources(0, 4, nullSrvs);
    ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
}

void dispatchGrid2D(
    D3D11HdrContext& c, ID3D11ComputeShader* shader, uint64_t items,
    uint32_t dstRowOffset = 0u, uint32_t srcPixelOffset = 0u, uint32_t bandRows = 0u) {
    if (items == 0u) return;
    if (bandRows != 0u) {
        c.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
    }
    const uint64_t groups = (items + 255u) / 256u;
    const UINT gx = static_cast<UINT>(std::min<uint64_t>(groups, 32768u));
    const UINT gy = static_cast<UINT>((groups + gx - 1u) / gx);
    const uint32_t dispatchInfo[4]{static_cast<uint32_t>(gx), dstRowOffset, srcPixelOffset, bandRows};
    c.context->UpdateSubresource(c.cbDispatch.Get(), 0, nullptr, dispatchInfo, 0, 0);
    ID3D11Buffer* cbs[8]{
        c.cbEdit.Get(), c.cbCurve.Get(), c.cbGeom.Get(), c.cbResample.Get(),
        c.cbDetail.Get(), c.cbEffects.Get(), c.cbDisplay.Get(), c.cbDispatch.Get()
    };
    c.context->CSSetConstantBuffers(0, 8, cbs);
    c.context->CSSetShader(shader, nullptr, 0);
    c.context->Dispatch(gx, gy, 1u);
    unbindViews(c.context.Get());
}

void runD3D11DetailBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    const HdrBandBudget& budget) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const HdrDetailGpuParams dp = prepareHdrDetailParams(input, width, height, detail, precomputedVeil, peakLimit);
    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);

    const HdrBandPlan plan = planHdrHaloBands(w, h, hdrDetailHaloRows(detail, width, height), budget);
    D3D11Buffer bandSrc, bandStops, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandStops, maxSrcPixels, sizeof(float), true);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            {
                ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
                ID3D11UnorderedAccessView* uavs[4]{nullptr, bandStops.uav.Get(), nullptr, nullptr};
                ctx.context->CSSetShaderResources(0, 4, srvs);
                ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                dispatchGrid2D(ctx, ctx.detailStopsShader.Get(), srcPixels, 0u, 0u, slice.srcRows);
            }
            {
                ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, bandStops.srv.Get(), nullptr};
                ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
                ctx.context->CSSetShaderResources(0, 4, srvs);
                ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                dispatchGrid2D(ctx, ctx.detailApplyShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);
            }
            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11OutputSharpenBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);

    const HdrBandPlan plan = planHdrHaloBands(w, h, 1u, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11EditBanded(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    RGB* dstPixels,
    float* outPeak,
    const HdrBandBudget& budget) {
    if (plan.editWidth <= 0 || plan.editHeight <= 0) return;

    ctx.context->UpdateSubresource(ctx.cbCurve.Get(), 0, nullptr, &plan.curveParams, 0, 0);
    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, zeroFlags);
    D3D11Buffer bandSrc, bandDst, peakBuf;
    ComPtr<ID3D11Buffer> dstStaging, errStaging, peakStaging;
    size_t dstStagingBytes = 0, errStagingBytes = 0, peakStagingBytes = 0;
    std::vector<float> hostPeaks;

    runHdrBandedEdit(
        srcPlane, plan, budget, dstPixels, outPeak, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const HdrEditGpuParams& ep, const RGB* srcPtr,
            RGB* dstPtr, size_t bandPixels, float* bandPeakOut) {
            const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 255u) / 256u);

            ensureStructured(ctx.device.Get(), bandSrc, bandPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, bandPixels, sizeof(RGB), true);
            ensureStructured(ctx.device.Get(), peakBuf, bandGroups, sizeof(float), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, bandPixels * sizeof(RGB));
            ctx.context->UpdateSubresource(ctx.cbEdit.Get(), 0, nullptr, &ep, 0, 0);

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), lutBuf.srv.Get(), nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), peakBuf.uav.Get(), errBuf.uav.Get(), nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.editShader.Get(), bandPixels, slice.dstY0, 0u, slice.dstRows);

            uint32_t hostFlags[4]{};
            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(),
                sizeof(hostFlags), hostFlags, errStaging, errStagingBytes);
            if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
            if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                bandPixels * sizeof(RGB), dstPtr, dstStaging, dstStagingBytes);

            if (bandPeakOut) {
                hostPeaks.resize(bandGroups);
                readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(),
                    bandGroups * sizeof(float), hostPeaks.data(), peakStaging, peakStagingBytes);
                float localPeak = 1.0f;
                for (float v : hostPeaks) {
                    if (std::isfinite(v)) localPeak = std::max(localPeak, v);
                }
                *bandPeakOut = localPeak;
            }
            return true;
        });
}

void runD3D11GeomBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = gp.dims[0];
    const uint32_t srcH = gp.dims[1];
    const uint32_t dstW = gp.dims[2];
    const uint32_t dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbGeom.Get(), 0, nullptr, &gp, 0, 0);
    const HdrBandPlan plan = planHdrGeomBands(gp, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * srcW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.geomShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11ResampleHBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t srcW = rp.dims[0];
    const uint32_t srcH = rp.dims[1];
    const uint32_t dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &rp, 0, 0);
    const HdrBandPlan plan = planHdrLinearBands(srcW, dstW, srcH, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, srcW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * srcW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleHShader.Get(), dstPixels, 0u, 0u, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11ResampleVBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    const HdrBandBudget& budget) {
    const uint32_t dstW = rp.dims[2];
    const uint32_t srcH = rp.dims[1];
    const uint32_t dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &rp, 0, 0);
    const HdrBandPlan plan = planHdrResampleVBands(dstW, srcH, dstH, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, dstW, output, dstW, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * dstW);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * dstW);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleVShader.Get(), dstPixels, slice.dstY0, slice.srcPixelOffset, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11EffectsBanded(
    D3D11HdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& ep,
    const HdrBandBudget& budget) {
    const uint32_t w = ep.dims[0];
    const uint32_t h = ep.dims[1];
    if (w == 0u || h == 0u) return;

    ctx.context->UpdateSubresource(ctx.cbEffects.Get(), 0, nullptr, &ep, 0, 0);
    const HdrBandPlan plan = planHdrLinearBands(w, w, h, budget);
    D3D11Buffer bandSrc, bandDst;
    ComPtr<ID3D11Buffer> staging;
    size_t stagingBytes = 0;

    runHdrBandedSpatial(
        plan, input, w, output, w, throwD3D11BandLimit,
        [&](const HdrBandSlice& slice, const RGB* srcPtr, size_t srcPixels, RGB* dstPtr, size_t dstPixels) {
            const size_t maxSrcPixels = std::max(srcPixels, static_cast<size_t>(plan.maxSrcRows) * w);
            const size_t maxDstPixels = std::max(dstPixels, static_cast<size_t>(plan.maxDstRows) * w);
            ensureStructured(ctx.device.Get(), bandSrc, maxSrcPixels, sizeof(RGB), false);
            ensureStructured(ctx.device.Get(), bandDst, maxDstPixels, sizeof(RGB), true);
            uploadBufferBytes(ctx.context.Get(), bandSrc, srcPtr, srcPixels * sizeof(RGB));

            ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bandDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.effectsShader.Get(), dstPixels, slice.dstY0, 0u, slice.dstRows);

            readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), bandDst.buf.Get(),
                dstPixels * sizeof(RGB), dstPtr, staging, stagingBytes);
            return true;
        });
}

void runD3D11DetailPasses(
    D3D11HdrContext& ctx,
    D3D11Buffer*& bufA,
    D3D11Buffer*& bufB,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit) {
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count == 0u) return;

    D3D11Buffer stopsBuf = allocStructured(ctx.device.Get(), static_cast<size_t>(count), sizeof(float), true);

    float veil = precomputedVeil ? *precomputedVeil : 0.0f;
    HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);

    if (!precomputedVeil && detail.dehaze != 0.0f) {
        const uint32_t step = std::max<uint32_t>(1u, (std::max(uint32_t(width), uint32_t(height)) + 127u) / 128u);
        const uint32_t sw = std::max<uint32_t>(1u, (uint32_t(width) + step - 1u) / step);
        const uint32_t sh = std::max<uint32_t>(1u, (uint32_t(height) + step - 1u) / step);
        const size_t gridCount = static_cast<size_t>(sw) * sh;
        D3D11Buffer veilBuf = allocStructured(ctx.device.Get(), gridCount, sizeof(float), true);
        ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, veilBuf.uav.Get(), nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailVeilShader.Get(), gridCount);
        std::vector<float> hostVeil(gridCount);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), veilBuf.buf.Get(), gridCount * sizeof(float), hostVeil.data());
        veil = static_cast<float>(computeVeilFromFloats(hostVeil.data(), gridCount));
        dp.extra[0] = veil;
    }

    ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
    {
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, stopsBuf.uav.Get(), nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailStopsShader.Get(), count);
    }
    {
        ID3D11ShaderResourceView* srvs[4]{bufA->srv.Get(), nullptr, stopsBuf.srv.Get(), nullptr};
        ID3D11UnorderedAccessView* uavs[4]{bufB->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.detailApplyShader.Get(), count);
    }
    std::swap(bufA, bufB);
}

void runD3D11PlanePipeline(
    D3D11HdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    D3D11Buffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    const uint64_t srcCount = static_cast<uint64_t>(srcPlane.width) * srcPlane.height;
    const uint64_t editCount = static_cast<uint64_t>(plan.editWidth) * plan.editHeight;
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
    const size_t maxPixels = static_cast<size_t>(std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)}));
    const uint32_t detailHalo = plan.hasDetail ? hdrDetailHaloRows(options.detail, plan.outWidth, plan.outHeight) : 0u;
    const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
        return hdrPlanePipelineFootprint(plan, 256u, detailHalo, bands);
    });
    const HdrBandBudget& budget = admission.bands;
    const bool doResampleH = plan.needsResize && (plan.outWidth != plan.geomWidth);
    const bool doResampleV = plan.needsResize && (plan.outHeight != plan.geomHeight);
    const bool needsLaterStages = plan.hasNonIntegerGeometry || doResampleH || doResampleV || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;

    if (admission.banded()) {
        struct D3D11BandedOps {
            D3D11HdrContext& ctx_;
            D3D11Buffer& lutBuf_;
            bool edit(const ImageData& src, const HdrGpuRenderPlan& p, RGB* dst, float* peak, const HdrBandBudget& b) {
                runD3D11EditBanded(ctx_, src, p, lutBuf_, dst, peak, b);
                ctx_.context->Flush();  // Drain deferred buffer destruction before the next stage allocates.
                return true;
            }
            bool geom(const RGB* src, RGB* dst, const HdrGeomGpuParams& gp, const HdrBandBudget& b) {
                runD3D11GeomBanded(ctx_, src, dst, gp, b);
                ctx_.context->Flush();
                return true;
            }
            bool resampleH(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
                runD3D11ResampleHBanded(ctx_, src, dst, rp, b);
                ctx_.context->Flush();
                return true;
            }
            bool resampleV(const RGB* src, RGB* dst, const HdrResampleGpuParams& rp, const HdrBandBudget& b) {
                runD3D11ResampleVBanded(ctx_, src, dst, rp, b);
                ctx_.context->Flush();
                return true;
            }
            bool detail(const RGB* src, RGB* dst, int w, int h, const HDRDetailOptions& d,
                        const float* veil, float peakLimit, const HdrBandBudget& b) {
                runD3D11DetailBanded(ctx_, src, dst, w, h, d, veil, peakLimit, b);
                ctx_.context->Flush();
                return true;
            }
            bool effects(const RGB* src, RGB* dst, const HdrEffectsGpuParams& fx, const HdrBandBudget& b) {
                runD3D11EffectsBanded(ctx_, src, dst, fx, b);
                ctx_.context->Flush();
                return true;
            }
            bool outputSharpen(const RGB* src, RGB* dst, int w, int h, const HdrDetailGpuParams& dp, const HdrBandBudget& b) {
                runD3D11OutputSharpenBanded(ctx_, src, dst, w, h, dp, b);
                ctx_.context->Flush();
                return true;
            }
        } ops{ctx, lutBuf};
        runHdrBandedPlanePipeline(
            srcPlane, reusableDstPlane, options, plan, budget, outEditedHeadroom, outPlane, ops);
        ctx.context->Flush();
        return;
    }

    D3D11Buffer bufSrc = allocStructured(ctx.device.Get(), static_cast<size_t>(srcCount), sizeof(RGB), false, srcPlane.pixels.data());
    D3D11Buffer bufA = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
    D3D11Buffer bufB;
    D3D11Buffer* cur = &bufA;
    D3D11Buffer* nxt = &bufB;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, zeroFlags);
    const size_t editGroups = std::max<size_t>(1u, static_cast<size_t>((editCount + 255u) / 256u));
    D3D11Buffer peakBuf = allocStructured(ctx.device.Get(), editGroups, sizeof(float), true);

    ctx.context->UpdateSubresource(ctx.cbEdit.Get(), 0, nullptr, &plan.editParams, 0, 0);
    ctx.context->UpdateSubresource(ctx.cbCurve.Get(), 0, nullptr, &plan.curveParams, 0, 0);

    {
        ID3D11ShaderResourceView* srvs[4]{bufSrc.srv.Get(), lutBuf.srv.Get(), nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{cur->uav.Get(), peakBuf.uav.Get(), errBuf.uav.Get(), nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.editShader.Get(), editCount);
    }

    uint32_t hostFlags[4]{};
    readbackBuffer(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(), sizeof(hostFlags), hostFlags);
    bufSrc = {};
    errBuf = {};
    if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
    if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

    if (needsLaterStages) {
        bufB = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
        peakBuf = {};
    }

    if (plan.hasNonIntegerGeometry) {
        ctx.context->UpdateSubresource(ctx.cbGeom.Get(), 0, nullptr, &plan.geomParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.geomShader.Get(), geomCount);
        std::swap(cur, nxt);
    }

    if (plan.needsResize) {
        ctx.context->UpdateSubresource(ctx.cbResample.Get(), 0, nullptr, &plan.resampleParams, 0, 0);
        if (plan.outWidth != plan.geomWidth) {
            ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleHShader.Get(), resampHCount);
            std::swap(cur, nxt);
        }
        if (plan.outHeight != plan.geomHeight) {
            ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.resampleVShader.Get(), outCount);
            std::swap(cur, nxt);
        }
    }

    if (plan.hasDetail) {
        runD3D11DetailPasses(
            ctx, cur, nxt, plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit);
    }

    if (plan.hasEffects) {
        ctx.context->UpdateSubresource(ctx.cbEffects.Get(), 0, nullptr, &plan.effectsParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.effectsShader.Get(), outCount);
        std::swap(cur, nxt);
    }

    if (plan.hasOutputSharpening) {
        ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &plan.outputSharpenParams, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{cur->srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nxt->uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), outCount);
        std::swap(cur, nxt);
    }

    *nxt = {};

    if (reusableDstPlane && reusableDstPlane->pixels.size() == outCount) {
        reusableDstPlane->width = plan.outWidth;
        reusableDstPlane->height = plan.outHeight;
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(),
            static_cast<size_t>(outCount) * sizeof(RGB), reusableDstPlane->pixels.data());
        outPlane = std::move(*reusableDstPlane);
    } else {
        outPlane = ImageData(plan.outWidth, plan.outHeight);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(),
            static_cast<size_t>(outCount) * sizeof(RGB), outPlane.pixels.data());
    }
    *cur = {};

    if (outEditedHeadroom) {
        float peak = 1.0f;
        if (!needsLaterStages) {
            std::vector<float> hostPeaks(editGroups);
            readbackBuffer(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(),
                editGroups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) {
                if (std::isfinite(v)) peak = std::max(peak, v);
            }
        } else {
            for (const auto& p : outPlane.pixels) {
                const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                if (!std::isfinite(lum)) throw std::overflow_error("HDR processing produced nonfinite output");
                peak = std::max(peak, lum);
            }
        }
        *outEditedHeadroom = peak;
    }
    peakBuf = {};
    ctx.context->Flush();
}

} // namespace

bool d3d11HdrAvailable() noexcept {
    auto& ctx = sharedD3D11Context();
    return ctx.ensureReady(nullptr);
}

bool d3d11HdrRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome) {
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }

    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        D3D11Buffer lutBuf;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocStructured(ctx.device.Get(), lutTable.size(), sizeof(RGB), false, lutTable.data());
        } else {
            const RGB dummy{};
            lutBuf = allocStructured(ctx.device.Get(), 1u, sizeof(RGB), false, &dummy);
        }

        float editedHeadroom = 1.0f;
        float editedSdrMax = 0.0f;
        ImageData outHdr;
        ImageData outSdr;
        ImageData* reuseHdr = reusableSource ? &reusableSource->hdr : nullptr;
        ImageData* reuseSdr = reusableSource ? &reusableSource->sdr : nullptr;

        runD3D11PlanePipeline(
            ctx, source.hdr, reuseHdr, options, hdrPlan, lutBuf, &editedHeadroom, outHdr);
        checkProcessingCancellation();
        ImageData derivedSdr;
        const ImageData* sdrSrc = &source.sdr;
        if (!reusableSource && source.sdr.pixels.empty() && source.derivedSdr) {
            derivedSdr = materializeCameraSdr(source.hdr);
            sdrSrc = &derivedSdr;
            reuseSdr = &derivedSdr;
        }
        runD3D11PlanePipeline(
            ctx, *sdrSrc, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax, outSdr);

        const bool inertLater = !options.geometry.active() && !options.hasDetail() &&
            !options.hasPhotoEffects() && options.outputSharpening == OutputSharpening::Off &&
            (options.longEdge == 0 || options.longEdge >= uint32_t(std::max(source.hdr.width, source.hdr.height)));

        outPair = reusableSource ? std::move(*reusableSource) : HDRImagePair{};
        outPair.hdr = std::move(outHdr);
        outPair.sdr = std::move(outSdr);
        outPair.derivedSdr = false;
        outPair.nativeWidth = source.nativeWidth;
        outPair.nativeHeight = source.nativeHeight;
        const auto nativeOut = geometryOutputSize(
            static_cast<int>(source.nativeWidth), static_cast<int>(source.nativeHeight), options.geometry);
        outPair.outputNativeWidth = static_cast<uint32_t>(nativeOut.first);
        outPair.outputNativeHeight = static_cast<uint32_t>(nativeOut.second);
        outPair.sourceHeadroom = source.sourceHeadroom;
        outPair.editedHeadroom = editedHeadroom;
        outPair.editedSdrHeadroom = (inertLater && sdrPlan.hasEdit) ? std::max(1.0f, editedSdrMax) : 0.0f;
        outPair.decodeRevision = source.decodeRevision;
        outPair.sourceQuality = source.sourceQuality;
        outPair.renderQuality = options.intent;
        outPair.isProxy = source.isProxy || options.intent == HDRQuality::Preview;
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::overflow_error&) {
        throw;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrRenderPlane(
    const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome) {
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        D3D11Buffer lutBuf;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocStructured(ctx.device.Get(), lutTable.size(), sizeof(RGB), false, lutTable.data());
        } else {
            const RGB dummy{};
            lutBuf = allocStructured(ctx.device.Get(), 1u, sizeof(RGB), false, &dummy);
        }
        runD3D11PlanePipeline(ctx, sourcePlane, reusablePlane, options, plan, lutBuf, outContentMax, outPlane);
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::overflow_error&) {
        throw;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        const size_t count = static_cast<size_t>(plan.width) * plan.height;
        const uint32_t w = static_cast<uint32_t>(plan.width);
        const uint32_t h = static_cast<uint32_t>(plan.height);
        const uint32_t halo = hdrDetailHaloRows(plan.settings, plan.width, plan.height);
        const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
            return hdrDetailFootprint(w, h, halo, bands);
        });
        const HdrBandBudget& budget = admission.bands;
        const float veil = static_cast<float>(plan.veil);
        if (admission.banded()) {
            runD3D11DetailBanded(ctx, input, output, plan.width, plan.height, plan.settings,
                &veil, static_cast<float>(plan.peak), budget);
        } else {
            D3D11Buffer bufA = allocStructured(ctx.device.Get(), count, sizeof(RGB), true, input);
            D3D11Buffer bufB = allocStructured(ctx.device.Get(), count, sizeof(RGB), true);
            D3D11Buffer* cur = &bufA;
            D3D11Buffer* nxt = &bufB;
            runD3D11DetailPasses(ctx, cur, nxt, plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak));
            *nxt = {};
            readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(), count * sizeof(RGB), output);
        }
        ctx.context->Flush();
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
            return hdrOutputSharpenFootprint(static_cast<uint32_t>(width), static_cast<uint32_t>(height), bands);
        });
        const HdrBandBudget& budget = admission.bands;
        const HdrDetailGpuParams dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        if (admission.banded()) {
            runD3D11OutputSharpenBanded(ctx, input, output, width, height, dp, budget);
        } else {
            D3D11Buffer bufSrc = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, input);
            D3D11Buffer bufDst = allocStructured(ctx.device.Get(), count, sizeof(RGB), true);
            ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
            ID3D11ShaderResourceView* srvs[4]{bufSrc.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{bufDst.uav.Get(), nullptr, nullptr, nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), count);
            bufSrc = {};
            readbackBuffer(ctx.device.Get(), ctx.context.Get(), bufDst.buf.Get(), count * sizeof(RGB), output);
        }
        ctx.context->Flush();
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrAnalyzeLuminance(
    const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome) {
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
            return hdrAnalyzeFootprint(width, height, 256u, bands);
        });
        const HdrBandBudget& budget = admission.bands;
        std::vector<uint32_t> zeroBins(258u, 0u);
        D3D11Buffer binsBuf = allocStructured(ctx.device.Get(), 258u, sizeof(uint32_t), true, zeroBins.data());
        float peak = 1.0f;

        if (admission.banded()) {
            D3D11Buffer bandSrc, peakBuf;
            ComPtr<ID3D11Buffer> peakStaging;
            size_t peakStagingBytes = 0;
            std::vector<float> hostPeaks;
            runHdrBandedAnalyze(
                packedRgb, width, height, budget, peak, throwD3D11BandLimit,
                [&](const HdrBandSlice& slice, const float* bandRgb, size_t bandPixels, float& bandPeak) {
                    const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 255u) / 256u);
                    ensureStructured(ctx.device.Get(), bandSrc, bandPixels, sizeof(RGB), false);
                    ensureStructured(ctx.device.Get(), peakBuf, bandGroups, sizeof(float), true);
                    uploadBufferBytes(ctx.context.Get(), bandSrc, bandRgb, bandPixels * sizeof(RGB));
                    const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
                        static_cast<int>(width), static_cast<int>(slice.dstRows), 1.0f, 1.0f, 0u, 0u);
                    ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);
                    ID3D11ShaderResourceView* srvs[4]{bandSrc.srv.Get(), nullptr, nullptr, nullptr};
                    ID3D11UnorderedAccessView* uavs[4]{nullptr, peakBuf.uav.Get(), binsBuf.uav.Get(), nullptr};
                    ctx.context->CSSetShaderResources(0, 4, srvs);
                    ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                    dispatchGrid2D(ctx, ctx.analyzeShader.Get(), bandPixels, slice.dstY0, 0u, slice.dstRows);
                    hostPeaks.resize(bandGroups);
                    readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(),
                        bandGroups * sizeof(float), hostPeaks.data(), peakStaging, peakStagingBytes);
                    for (float v : hostPeaks) bandPeak = std::max(bandPeak, v);
                    return true;
                });
        } else {
            const size_t groups = std::max<size_t>(1u, (count + 255u) / 256u);
            D3D11Buffer srcBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedRgb);
            D3D11Buffer peakBuf = allocStructured(ctx.device.Get(), groups, sizeof(float), true);
            const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
                static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
            ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);
            ID3D11ShaderResourceView* srvs[4]{srcBuf.srv.Get(), nullptr, nullptr, nullptr};
            ID3D11UnorderedAccessView* uavs[4]{nullptr, peakBuf.uav.Get(), binsBuf.uav.Get(), nullptr};
            ctx.context->CSSetShaderResources(0, 4, srvs);
            ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
            dispatchGrid2D(ctx, ctx.analyzeShader.Get(), count);
            srcBuf = {};
            std::vector<float> hostPeaks(groups);
            readbackBuffer(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(), groups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) peak = std::max(peak, v);
        }

        std::vector<uint32_t> hostBins(258u);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), binsBuf.buf.Get(), 258u * sizeof(uint32_t), hostBins.data());
        ctx.context->Flush();
        if (hostBins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::D3D11, "Nonfinite HDR pixel"};
            return false;
        }
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = hostBins[i];
        result.aboveWhite = hostBins[256];
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrMapDisplay(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    if ((dstStride % 4u) != 0u) {
        outcome = {false, false, HdrGpuBackend::D3D11, "Unaligned dstStride for D3D11 store"};
        return false;
    }
    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t pixelRowBytes = static_cast<size_t>(width) * ((flags & kDisplayBgra8Srgb) ? 4u : 8u);
        const size_t outputBytes = static_cast<size_t>(height - 1u) * dstStride + pixelRowBytes;
        const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
            return hdrDisplayFootprint(width, height, dstStride, pixelRowBytes, bands);
        });
        const HdrBandBudget& budget = admission.bands;
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};

        if (admission.banded()) {
            D3D11Buffer hdrBuf, sdrBuf, outBuf;
            D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, initFlags);
            ComPtr<ID3D11Buffer> errStaging, outStaging;
            size_t errStagingBytes = 0, outStagingBytes = 0;
            bool hitError = false;

            runHdrBandedDisplay(
                packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes, budget, throwD3D11BandLimit,
                [&](const HdrBandSlice& slice, const RGB* hdrPtr, const RGB* sdrPtr,
                    size_t bandPixels, size_t bandOutBytes, std::vector<uint8_t>& hostOut,
                    const uint8_t*& bandOutPtr, bool& earlyStop) {
                    ensureStructured(ctx.device.Get(), hdrBuf, bandPixels, sizeof(RGB), false);
                    ensureStructured(ctx.device.Get(), sdrBuf, bandPixels, sizeof(RGB), false);
                    ensureRawBytes(ctx.device.Get(), outBuf, bandOutBytes);
                    uploadBufferBytes(ctx.context.Get(), hdrBuf, hdrPtr, bandPixels * sizeof(RGB));
                    uploadBufferBytes(ctx.context.Get(), sdrBuf, sdrPtr, bandPixels * sizeof(RGB));
                    uploadBufferBytes(ctx.context.Get(), errBuf, initFlags, sizeof(initFlags));

                    const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
                        static_cast<int>(width), static_cast<int>(slice.dstRows),
                        displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride));
                    ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);
                    ID3D11ShaderResourceView* srvs[4]{hdrBuf.srv.Get(), sdrBuf.srv.Get(), nullptr, nullptr};
                    ID3D11UnorderedAccessView* uavs[4]{nullptr, nullptr, errBuf.uav.Get(), outBuf.uav.Get()};
                    ctx.context->CSSetShaderResources(0, 4, srvs);
                    ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
                    dispatchGrid2D(ctx, ctx.displayShader.Get(), bandPixels, slice.dstY0, 0u, slice.dstRows);

                    uint32_t hostFlags[4]{};
                    readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(),
                        sizeof(hostFlags), hostFlags, errStaging, errStagingBytes);
                    if (hostFlags[0] != 0xFFFFFFFFu || hostFlags[1] != 0xFFFFFFFFu) {
                        if (hostFlags[1] < hostFlags[0]) {
                            outResult = DisplayResult::Unrepresentable;
                            outcome = {true, true, HdrGpuBackend::D3D11, "Half-float overflow"};
                        } else {
                            outResult = DisplayResult::NonFinite;
                            outcome = {true, true, HdrGpuBackend::D3D11, "Nonfinite HDR display input"};
                        }
                        hitError = true;
                        earlyStop = true;
                        return true;
                    }
                    hostOut.resize(bandOutBytes);
                    readbackBufferReuse(ctx.device.Get(), ctx.context.Get(), outBuf.buf.Get(),
                        bandOutBytes, hostOut.data(), outStaging, outStagingBytes);
                    bandOutPtr = nullptr;
                    return true;
                });
            ctx.context->Flush();
            if (!hitError) {
                outcome = {true, true, HdrGpuBackend::D3D11, {}};
            }
            return true;
        }

        D3D11Buffer hdrBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedHdr);
        D3D11Buffer sdrBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedSdr);
        D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, initFlags);
        D3D11Buffer outBuf = allocRawBytes(ctx.device.Get(), outputBytes);
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride));
        ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{hdrBuf.srv.Get(), sdrBuf.srv.Get(), nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, nullptr, errBuf.uav.Get(), outBuf.uav.Get()};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.displayShader.Get(), count);
        hdrBuf = {};
        sdrBuf = {};

        uint32_t hostFlags[4]{};
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(), sizeof(hostFlags), hostFlags);
        if (hostFlags[0] != 0xFFFFFFFFu || hostFlags[1] != 0xFFFFFFFFu) {
            ctx.context->Flush();
            if (hostFlags[1] < hostFlags[0]) {
                outResult = DisplayResult::Unrepresentable;
                outcome = {true, true, HdrGpuBackend::D3D11, "Half-float overflow"};
            } else {
                outResult = DisplayResult::NonFinite;
                outcome = {true, true, HdrGpuBackend::D3D11, "Nonfinite HDR display input"};
            }
            return true;
        }
        std::vector<uint8_t> hostOut(outputBytes);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), outBuf.buf.Get(), outputBytes, hostOut.data());
        ctx.context->Flush();
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        hostOut.data() + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

bool d3d11HdrMapDisplaySurface(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    if (!packedHdr || !packedSdr || width == 0u || height == 0u ||
        surface.kind != sony2fuji::GpuSurfaceKind::D3D11SharedHandle ||
        !surface.nativeHandle || surface.width != width || surface.height != height) {
        outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported target surface for D3D11 HDR display"};
        return false;
    }
    const bool bgra8 = (flags & kDisplayBgra8Srgb) != 0u;
    DXGI_FORMAT expectedFormat = DXGI_FORMAT_UNKNOWN;
    if (bgra8) {
        if (surface.pixelFormat == 3u) {
            expectedFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
        } else if (surface.pixelFormat == 1u) {
            expectedFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        } else {
            outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported 8-bit HDR display surface pixel format"};
            return false;
        }
    } else {
        if (surface.pixelFormat == 2u) {
            expectedFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
        } else {
            outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported float16 HDR display surface pixel format"};
            return false;
        }
    }

    auto& ctx = sharedD3D11Context();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::D3D11, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    try {
        if (ctx.isSoftwareAdapter) {
            outcome = {false, false, HdrGpuBackend::D3D11, "D3D11 WARP/software adapter cannot share DXGI surfaces"};
            return false;
        }
        if ((surface.adapterLuidLow != 0u || surface.adapterLuidHigh != 0) && ctx.hasAdapterLuid &&
            (surface.adapterLuidLow != static_cast<uint32_t>(ctx.adapterLuid.LowPart) ||
             surface.adapterLuidHigh != static_cast<int32_t>(ctx.adapterLuid.HighPart))) {
            outcome = {false, false, HdrGpuBackend::D3D11, "D3D11 HDR surface adapter LUID mismatch"};
            return false;
        }

        ComPtr<ID3D11Texture2D> sharedTex;
        const HRESULT openHr = ctx.device->OpenSharedResource(
            static_cast<HANDLE>(surface.nativeHandle), IID_PPV_ARGS(sharedTex.GetAddressOf()));
        if (FAILED(openHr) || !sharedTex) {
            outcome = {false, false, HdrGpuBackend::D3D11, "Failed to open DXGI shared HDR surface"};
            return false;
        }
        D3D11_TEXTURE2D_DESC texDesc{};
        sharedTex->GetDesc(&texDesc);
        if (texDesc.Width != width || texDesc.Height != height || texDesc.Format != expectedFormat) {
            outcome = {false, false, HdrGpuBackend::D3D11, "DXGI shared HDR surface layout mismatch"};
            return false;
        }
        // 共享表面没有分带路径：整幅 HDR/SDR 上传（及 RT 不可绑定时的中间纹理）放不进额度就拒绝。
        const bool drawsIntoShared = (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u;
        admitHdrFootprint(ctx, [&](const HdrBandBudget&) {
            return hdrDisplaySurfaceFootprint(width, height, drawsIntoShared ? 0u : (bgra8 ? 4u : 8u));
        });

        if (!ctx.displaySurfaceVs || !ctx.displaySurfacePs || !ctx.displaySurfaceRasterizer) {
            const std::string& surfShader = d3d11HdrDisplaySurfaceShaderSource();
            if (!ctx.displaySurfaceVs) {
                const auto vsBc = compileD3D11Shader(
                    "RawLab HDR surface vs", surfShader, "hdr_map_display_surface_vs", "vs_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
                checked(ctx.device->CreateVertexShader(vsBc.data(), vsBc.size(), nullptr, &ctx.displaySurfaceVs));
            }
            if (!ctx.displaySurfacePs) {
                const auto psBc = compileD3D11Shader(
                    "RawLab HDR surface ps", surfShader, "hdr_map_display_surface_ps", "ps_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
                checked(ctx.device->CreatePixelShader(psBc.data(), psBc.size(), nullptr, &ctx.displaySurfacePs));
            }
            if (!ctx.displaySurfaceRasterizer) {
                D3D11_RASTERIZER_DESC rd{};
                rd.FillMode = D3D11_FILL_SOLID;
                rd.CullMode = D3D11_CULL_NONE;
                rd.DepthClipEnable = TRUE;
                checked(ctx.device->CreateRasterizerState(&rd, &ctx.displaySurfaceRasterizer));
            }
        }

        ComPtr<ID3D11Texture2D> drawTex = sharedTex;
        bool needCopyToShared = false;
        if (!drawsIntoShared) {
            D3D11_TEXTURE2D_DESC rtDesc{};
            rtDesc.Width = width;
            rtDesc.Height = height;
            rtDesc.MipLevels = 1u;
            rtDesc.ArraySize = 1u;
            rtDesc.Format = expectedFormat;
            rtDesc.SampleDesc.Count = 1u;
            rtDesc.Usage = D3D11_USAGE_DEFAULT;
            rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
            checked(d3d11CreateTexture2D(ctx.device.Get(), &rtDesc, nullptr, &drawTex));
            needCopyToShared = true;
        }

        ComPtr<ID3D11RenderTargetView> rtv;
        checked(ctx.device->CreateRenderTargetView(drawTex.Get(), nullptr, &rtv));

        // 上传和绘制前先确认未取消：已取消的请求不应再改写共享表面；
        // 下面的围栏等待在 GPU 已完成时一次都不轮询，不能单靠它观察取消。
        checkProcessingCancellation();
        const size_t count = static_cast<size_t>(width) * height;
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
        D3D11Buffer hdrBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedHdr);
        D3D11Buffer sdrBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedSdr);
        D3D11Buffer errBuf = allocStructured(ctx.device.Get(), 4u, sizeof(uint32_t), true, initFlags);

        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, texDesc.Width * (bgra8 ? 4u : 8u));
        ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);

        ID3D11Buffer* cb = ctx.cbDisplay.Get();
        ID3D11ShaderResourceView* srvs[2]{hdrBuf.srv.Get(), sdrBuf.srv.Get()};
        ID3D11RenderTargetView* rtvs[1]{rtv.Get()};
        ID3D11UnorderedAccessView* uavs[1]{errBuf.uav.Get()};
        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        ctx.context->IASetInputLayout(nullptr);
        ctx.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.context->VSSetShader(ctx.displaySurfaceVs.Get(), nullptr, 0);
        ctx.context->PSSetShader(ctx.displaySurfacePs.Get(), nullptr, 0);
        ctx.context->PSSetConstantBuffers(0u, 1u, &cb);
        ctx.context->PSSetShaderResources(0u, 2u, srvs);
        ctx.context->RSSetViewports(1u, &vp);
        ctx.context->RSSetState(ctx.displaySurfaceRasterizer.Get());
        ctx.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
        ctx.context->OMSetDepthStencilState(nullptr, 0u);
        ctx.context->OMSetRenderTargetsAndUnorderedAccessViews(1u, rtvs, nullptr, 2u, 1u, uavs, nullptr);
        ctx.context->Draw(3u, 0u);

        ctx.context->OMSetRenderTargetsAndUnorderedAccessViews(0u, nullptr, nullptr, 0u, 0u, nullptr, nullptr);
        ID3D11ShaderResourceView* nullSrvs[2]{nullptr, nullptr};
        ctx.context->PSSetShaderResources(0u, 2u, nullSrvs);
        if (needCopyToShared) {
            ctx.context->CopyResource(sharedTex.Get(), drawTex.Get());
        }
        hdrBuf = {};
        sdrBuf = {};

        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_EVENT;
        ComPtr<ID3D11Query> fence;
        checked(ctx.device->CreateQuery(&qd, &fence));
        ctx.context->End(fence.Get());
        ctx.context->Flush();
        BOOL done = FALSE;
        for (;;) {
            const HRESULT hr = ctx.context->GetData(fence.Get(), &done, sizeof(done), 0);
            if (hr == S_OK && done) break;
            if (hr != S_FALSE) checked(hr);
            checkProcessingCancellation();
            std::this_thread::yield();
        }
        checked(d3d11DeviceStatus(*ctx.device.Get()));

        uint32_t hostFlags[4]{};
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), errBuf.buf.Get(), sizeof(hostFlags), hostFlags);
        if (hostFlags[0] != 0xFFFFFFFFu || hostFlags[1] != 0xFFFFFFFFu) {
            if (hostFlags[1] < hostFlags[0]) {
                outResult = DisplayResult::Unrepresentable;
                outcome = {true, true, HdrGpuBackend::D3D11, "Half-float overflow"};
            } else {
                outResult = DisplayResult::NonFinite;
                outcome = {true, true, HdrGpuBackend::D3D11, "Nonfinite HDR display input"};
            }
            return true;
        }
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const D3D11CapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::D3D11, e.what()};
        return false;
    } catch (const D3D11Failure& f) {
        if (f.deviceLost()) {
            ctx.resetDeviceState();
            ctx.retry.failed(DeviceRetry::Clock::now());
        }
        outcome = {false, true, HdrGpuBackend::D3D11, f.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::D3D11, e.what()};
        return false;
    }
}

void d3d11HdrTrimMemory() noexcept {
    auto& ctx = sharedD3D11Context();
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (ctx.initialized && ctx.device && ctx.context) {
        trimDxgiDevice(ctx.device.Get(), ctx.context.Get());
    }
}

uint64_t d3d11HdrBandedDispatchCount() noexcept {
    return sharedD3D11Context().bandedDispatches.load(std::memory_order_relaxed);
}

size_t d3d11HdrResidentBudget() noexcept {
    try {
        auto& ctx = sharedD3D11Context();
        if (!ctx.ensureReady()) return 0u;
        std::lock_guard<std::mutex> lock(ctx.mutex);
        return static_cast<size_t>(adapterHdrMemoryBudget(ctx).legacyResidentBufferBytes);
    } catch (...) {
        return 0u;
    }
}

GpuExecutionPlan d3d11HdrLastExecutionPlan() noexcept {
    auto& ctx = sharedD3D11Context();
    std::lock_guard<std::mutex> lock(ctx.mutex);
    return ctx.lastPlan;
}

GpuMemoryBudget d3d11HdrLastMemoryBudget() noexcept {
    auto& ctx = sharedD3D11Context();
    std::lock_guard<std::mutex> lock(ctx.mutex);
    return ctx.lastBudget;
}

uint64_t d3d11HdrDeviceMemoryPeakBytes(bool reset) noexcept {
    auto& ctx = sharedD3D11Context();
    std::lock_guard<std::mutex> lock(ctx.mutex);
    GpuMemoryLedger* ledger = ctx.device ? d3d11DeviceLedger(ctx.device.Get()) : nullptr;
    if (!ledger) return 0u;
    const uint64_t peak = ledger->peakDeviceBytes();
    if (reset) ledger->resetPeak();
    return peak;
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
