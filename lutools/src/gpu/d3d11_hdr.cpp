#if defined(SONY2FUJI_ENABLE_D3D11)

#include "gpu/hdr_gpu.h"
#include "gpu/d3d11_hdr_shader.h"
#include "gpu/d3d11_recovery.h"
#include "gpu/d3d11_shader_cache.h"
#include "gpu/device_retry.h"
#include "core/hdr_look.h"
#include "core/photo_geometry.h"
#include "core/processing_cancellation.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include "gpu/dxgi_adapter_policy.h"
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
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

void checked(HRESULT hr) {
    if (FAILED(hr)) throw D3D11Failure(hr);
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
                checked(device->CreateBuffer(&desc, nullptr, &cb));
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
    checked(dev->CreateBuffer(&desc, (initial && count > 0u) ? &initData : nullptr, &out.buf));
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
    checked(dev->CreateBuffer(&desc, nullptr, &out.buf));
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

void readbackBuffer(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Buffer* src, size_t copyBytes, void* dst) {
    if (copyBytes == 0u) return;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = static_cast<UINT>(copyBytes);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    checked(dev->CreateBuffer(&desc, nullptr, &staging));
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

void unbindViews(ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* nullSrvs[4]{};
    ID3D11UnorderedAccessView* nullUavs[4]{};
    ctx->CSSetShaderResources(0, 4, nullSrvs);
    ctx->CSSetUnorderedAccessViews(0, 4, nullUavs, nullptr);
}

void dispatchGrid2D(D3D11HdrContext& c, ID3D11ComputeShader* shader, uint64_t items) {
    if (items == 0u) return;
    const uint64_t groups = (items + 255u) / 256u;
    const UINT gx = static_cast<UINT>(std::min<uint64_t>(groups, 32768u));
    const UINT gy = static_cast<UINT>((groups + gx - 1u) / gx);
    const uint32_t dispatchInfo[4]{static_cast<uint32_t>(gx), 0u, 0u, 0u};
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

double computeVeilFromFloats(const float* data, size_t count) {
    if (!data || count == 0u) return 0.0;
    std::vector<double> samples(data, data + count);
    const size_t idx = (samples.size() - 1u) / 10u;
    std::nth_element(samples.begin(), samples.begin() + idx, samples.end());
    return samples[idx];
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

    D3D11Buffer bufSrc = allocStructured(ctx.device.Get(), static_cast<size_t>(srcCount), sizeof(RGB), false, srcPlane.pixels.data());
    D3D11Buffer bufA = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
    D3D11Buffer bufB = allocStructured(ctx.device.Get(), maxPixels, sizeof(RGB), true);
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
    if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
    if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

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

    if (outEditedHeadroom) {
        float peak = 1.0f;
        if (!plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening &&
            !plan.hasNonIntegerGeometry && !plan.needsResize) {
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
        runD3D11PlanePipeline(
            ctx, source.sdr, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax, outSdr);

        const bool inertLater = !options.geometry.active() && !options.hasDetail() &&
            !options.hasPhotoEffects() && options.outputSharpening == OutputSharpening::Off &&
            (options.longEdge == 0 || options.longEdge >= uint32_t(std::max(source.hdr.width, source.hdr.height)));

        outPair = reusableSource ? std::move(*reusableSource) : HDRImagePair{};
        outPair.hdr = std::move(outHdr);
        outPair.sdr = std::move(outSdr);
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
        D3D11Buffer bufA = allocStructured(ctx.device.Get(), count, sizeof(RGB), true, input);
        D3D11Buffer bufB = allocStructured(ctx.device.Get(), count, sizeof(RGB), true);
        D3D11Buffer* cur = &bufA;
        D3D11Buffer* nxt = &bufB;
        const float veil = static_cast<float>(plan.veil);
        runD3D11DetailPasses(ctx, cur, nxt, plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak));
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), cur->buf.Get(), count * sizeof(RGB), output);
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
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
        D3D11Buffer bufSrc = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, input);
        D3D11Buffer bufDst = allocStructured(ctx.device.Get(), count, sizeof(RGB), true);
        const HdrDetailGpuParams dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        ctx.context->UpdateSubresource(ctx.cbDetail.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{bufSrc.srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{bufDst.uav.Get(), nullptr, nullptr, nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.outSharpenShader.Get(), count);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), bufDst.buf.Get(), count * sizeof(RGB), output);
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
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
        const size_t groups = std::max<size_t>(1u, (count + 255u) / 256u);
        std::vector<uint32_t> zeroBins(258u, 0u);
        D3D11Buffer srcBuf = allocStructured(ctx.device.Get(), count, sizeof(RGB), false, packedRgb);
        D3D11Buffer binsBuf = allocStructured(ctx.device.Get(), 258u, sizeof(uint32_t), true, zeroBins.data());
        D3D11Buffer peakBuf = allocStructured(ctx.device.Get(), groups, sizeof(float), true);
        const HdrDisplayGpuParams dp = buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u);
        ctx.context->UpdateSubresource(ctx.cbDisplay.Get(), 0, nullptr, &dp, 0, 0);
        ID3D11ShaderResourceView* srvs[4]{srcBuf.srv.Get(), nullptr, nullptr, nullptr};
        ID3D11UnorderedAccessView* uavs[4]{nullptr, peakBuf.uav.Get(), binsBuf.uav.Get(), nullptr};
        ctx.context->CSSetShaderResources(0, 4, srvs);
        ctx.context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
        dispatchGrid2D(ctx, ctx.analyzeShader.Get(), count);

        std::vector<uint32_t> hostBins(258u);
        std::vector<float> hostPeaks(groups);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), binsBuf.buf.Get(), 258u * sizeof(uint32_t), hostBins.data());
        if (hostBins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::D3D11, "Nonfinite HDR pixel"};
            return false;
        }
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), peakBuf.buf.Get(), groups * sizeof(float), hostPeaks.data());
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = hostBins[i];
        result.aboveWhite = hostBins[256];
        float peak = 1.0f;
        for (float v : hostPeaks) peak = std::max(peak, v);
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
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
        const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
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
        std::vector<uint8_t> hostOut(outputBytes);
        readbackBuffer(ctx.device.Get(), ctx.context.Get(), outBuf.buf.Get(), outputBytes, hostOut.data());
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        hostOut.data() + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::D3D11, {}};
        return true;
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

        if (!ctx.displaySurfaceVs || !ctx.displaySurfacePs || !ctx.displaySurfaceRasterizer) {
            static const std::string surfShader = std::string(R"hlsl(
#define HDR_F2 float2
#define HDR_F3 float3
#define HDR_F4 float4
#define HDR_U2 uint2
#define HDR_U3 uint3
#define HDR_U4 uint4
#define HDR_I2 int2
#define HDR_F2_C(x, y) float2((x), (y))
#define HDR_F3_C(x, y, z) float3((x), (y), (z))
#define HDR_F4_C(x, y, z, w) float4((x), (y), (z), (w))
#define HDR_U3_C(x, y, z) uint3((x), (y), (z))
#define HDR_U4_C(x, y, z, w) uint4((x), (y), (z), (w))
#define HDR_I2_C(x, y) int2((x), (y))
#define HDR_MIX(a, b, t) lerp((a), (b), (t))
#define HDR_MOD(x, y) fmod((x), (y))
#define HDR_F2U(x) asuint(x)
#define HDR_U2F(x) asfloat(x)
#define HDR_CURVE_RANGES(idx) float4(0.0, 0.0, 0.0, 0.0)
#define HDR_CURVE_TANGENTS(idx) float4(0.0, 0.0, 0.0, 0.0)
#define HDR_CURVE_CTX_DECL
#define HDR_CURVE_CTX_ARG
#define HDR_LUT_SIZE 0u
#define HDR_LUT_SAMPLE(idx) float3(0.0, 0.0, 0.0)
#define HDR_LUT_CTX_DECL
#define HDR_LUT_CTX_ARG
#define HDR_SPATIAL_CTX_DECL
#define HDR_SPATIAL_CTX_ARG
cbuffer DisplayParamsCb : register(b0) {
    uint4 dispDims;
    uint4 dispStrides;
    float4 dispHeadroom;
};
StructuredBuffer<float3> srcRgb : register(t0);
StructuredBuffer<float3> auxRgb : register(t1);
RWStructuredBuffer<uint> outFlags : register(u2);
)hlsl") + hdrCommonMathShaderBody() + R"hlsl(
void hdr_map_display_surface_vs(uint id : SV_VertexID, out float4 pos : SV_POSITION) {
    float2 uv = float2((id << 1) & 2u, id & 2u);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 hdr_map_display_surface_ps(float4 pos : SV_POSITION) : SV_TARGET {
    uint w = dispDims.x;
    uint h = dispDims.y;
    uint x = min(uint(pos.x), w - 1u);
    uint y = min(uint(pos.y), h - 1u);
    uint gid = y * w + x;
    float3 hdrPx = srcRgb[gid];
    float3 sdrPx = auxRgb[gid];
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        InterlockedMin(outFlags[0], gid);
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float3 c = hdrMapDisplayColor(hdrPx, sdrPx, dispDims.w, dispHeadroom.x, dispHeadroom.y, dispHeadroom.z);
    if ((dispDims.w & 16u) != 0u) {
        float r = float(hdrLinearToSrgbUint8(c.x)) / 255.0;
        float g = float(hdrLinearToSrgbUint8(c.y)) / 255.0;
        float b = float(hdrLinearToSrgbUint8(c.z)) / 255.0;
        return float4(r, g, b, 1.0);
    }
    if (abs(c.x) > 65504.0 || abs(c.y) > 65504.0 || abs(c.z) > 65504.0) {
        InterlockedMin(outFlags[1], gid);
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    return float4(c.x, c.y, c.z, 1.0);
}
)hlsl";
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
        if (!(texDesc.BindFlags & D3D11_BIND_RENDER_TARGET)) {
            D3D11_TEXTURE2D_DESC rtDesc{};
            rtDesc.Width = width;
            rtDesc.Height = height;
            rtDesc.MipLevels = 1u;
            rtDesc.ArraySize = 1u;
            rtDesc.Format = expectedFormat;
            rtDesc.SampleDesc.Count = 1u;
            rtDesc.Usage = D3D11_USAGE_DEFAULT;
            rtDesc.BindFlags = D3D11_BIND_RENDER_TARGET;
            checked(ctx.device->CreateTexture2D(&rtDesc, nullptr, &drawTex));
            needCopyToShared = true;
        }

        ComPtr<ID3D11RenderTargetView> rtv;
        checked(ctx.device->CreateRenderTargetView(drawTex.Get(), nullptr, &rtv));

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

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
