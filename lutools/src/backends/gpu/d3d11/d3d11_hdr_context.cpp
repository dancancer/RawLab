#if defined(SONY2FUJI_ENABLE_D3D11)

#include "backends/gpu/d3d11/d3d11_hdr_internal.h"
#include "backends/gpu/d3d11/d3d11_hdr_shader.h"
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include "base/simulated_vram.h"
#include "backends/gpu/common/d3d11_allocator.h"
#include "backends/gpu/d3d11/d3d11_shader_cache.h"

#include <d3dcompiler.h>
#if defined(RAWLAB_D3D11_TESTING)
#include "d3d11_test_hooks.h"
#endif
#ifdef RGB
#undef RGB
#endif

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace sony2fuji::hdr::detail {

using Microsoft::WRL::ComPtr;

[[noreturn]] void throwD3D11BandLimit(const char* msg) {
    throw D3D11CapabilityLimitError(std::string("D3D11 ") + msg);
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

void D3D11HdrContext::resetDeviceState() {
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

namespace {

bool acquireD3D11HdrDevice(
    ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context, std::string& initError) {
#if defined(RAWLAB_D3D11_TESTING)
    d3d11_test::createDevice(device, context, false);
    (void)initError;
    return true;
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
        return false;
    }
    return true;
#endif
}

void queryHdrAdapterMetadata(D3D11HdrContext& ctx) {
    ctx.adapterLuid = {};
    ctx.hasAdapterLuid = false;
    ctx.isSoftwareAdapter = false;
    ctx.budgetAdapter.Reset();
    ComPtr<IDXGIDevice> dxgiDevice;
    if (ctx.device && SUCCEEDED(ctx.device.As(&dxgiDevice))) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) && adapter) {
            ComPtr<IDXGIAdapter1> adapter1;
            DXGI_ADAPTER_DESC1 adesc{};
            if (SUCCEEDED(adapter.As(&adapter1)) && adapter1 && SUCCEEDED(adapter1->GetDesc1(&adesc))) {
                ctx.adapterLuid = adesc.AdapterLuid;
                ctx.hasAdapterLuid = true;
                ctx.isSoftwareAdapter = isSoftwareDxgiAdapterDesc(adesc);
#if !defined(RAWLAB_D3D11_TESTING)
                ctx.budgetAdapter = adapter;
#endif
            }
        }
    }
}

void createHdrConstantBuffers(D3D11HdrContext& ctx) {
    auto makeCb = [&](UINT size, ComPtr<ID3D11Buffer>& cb) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = size;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        checked(d3d11CreateBuffer(ctx.device.Get(), &desc, nullptr, &cb));
    };
    makeCb(sizeof(HdrEditGpuParams), ctx.cbEdit);
    makeCb(sizeof(HdrCurveGpuParams), ctx.cbCurve);
    makeCb(sizeof(HdrGeomGpuParams), ctx.cbGeom);
    makeCb(sizeof(HdrResampleGpuParams), ctx.cbResample);
    makeCb(sizeof(HdrDetailGpuParams), ctx.cbDetail);
    makeCb(sizeof(HdrEffectsGpuParams), ctx.cbEffects);
    makeCb(sizeof(HdrDisplayGpuParams), ctx.cbDisplay);
    makeCb(16u, ctx.cbDispatch);
}

} // namespace

bool D3D11HdrContext::ensureReady(std::string* outErr) {
    std::lock_guard<std::mutex> lock(mutex);
    if (initialized && device && context) return true;
    const auto now = DeviceRetry::Clock::now();
    if (!retry.ready(now)) {
        if (outErr) *outErr = initError.empty() ? "D3D11 HDR retry cooldown active" : initError;
        return false;
    }
    try {
        if (!acquireD3D11HdrDevice(device, context, initError)) {
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }
        queryHdrAdapterMetadata(*this);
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

        createHdrConstantBuffers(*this);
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

void D3D11HdrContext::ensureDisplaySurfacePipeline() {
    if (displaySurfaceVs && displaySurfacePs && displaySurfaceRasterizer) return;
    const std::string& surfShader = d3d11HdrDisplaySurfaceShaderSource();
    if (!displaySurfaceVs) {
        const auto vsBc = compileD3D11Shader(
            "RawLab HDR surface vs", surfShader, "hdr_map_display_surface_vs", "vs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreateVertexShader(vsBc.data(), vsBc.size(), nullptr, &displaySurfaceVs));
    }
    if (!displaySurfacePs) {
        const auto psBc = compileD3D11Shader(
            "RawLab HDR surface ps", surfShader, "hdr_map_display_surface_ps", "ps_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS, checked);
        checked(device->CreatePixelShader(psBc.data(), psBc.size(), nullptr, &displaySurfacePs));
    }
    if (!displaySurfaceRasterizer) {
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        checked(device->CreateRasterizerState(&rd, &displaySurfaceRasterizer));
    }
}

D3D11HdrContext& sharedD3D11Context() {
    static D3D11HdrContext ctx;
    return ctx;
}

D3D11Buffer allocStructured(ID3D11Device* dev, size_t count, size_t stride, bool writable, const void* initial) {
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
static GpuMemoryBudget defaultHdrMemoryBudget() noexcept {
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

GpuMemoryBudget computeAdmittedHdrBudget(const D3D11HdrContext& ctx) noexcept {
    GpuMemoryBudget budget = adapterHdrMemoryBudget(ctx);
    const size_t legacy = static_cast<size_t>(budget.legacyResidentBufferBytes);
    budget.legacyResidentBufferBytes = parseHdrBudgetEnv("SONY2FUJI_D3D11_HDR_BUDGET_BYTES", legacy, legacy);
    return budget;
}

void finalizeHdrAdmission(D3D11HdrContext& ctx, const GpuMemoryBudget& budget, const GpuExecutionPlan& plan) {
    ctx.lastBudget = budget;
    ctx.lastPlan = plan;
    if (plan.tier == GpuExecutionTier::Unsupported) {
        const auto mib = [](uint64_t bytes) {
            return bytes == kHdrNoBandPlan ? std::string("n/a") : std::to_string(bytes >> 20) + " MiB";
        };
        throw D3D11CapabilityLimitError("D3D11 HDR frame exceeds the Direct3D 11 VRAM budget (resident " +
            mib(plan.residentDeviceBytes) + ", banded " + mib(plan.bandedDeviceBytes) +
            ", budget " + mib(budget.residentBudgetBytes) + ", single buffer limit " + mib(budget.maxBufferBytes) + ")");
    }
}

void unbindViews(ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* nullSrvs[4]{};
    ID3D11UnorderedAccessView* nullUavs[4]{};
    ctx->CSSetShaderResources(0, 4, nullSrvs);
    ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
}

void dispatchGrid2D(
    D3D11HdrContext& c, ID3D11ComputeShader* shader, uint64_t items,
    uint32_t dstRowOffset, uint32_t srcPixelOffset, uint32_t bandRows) {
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

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
