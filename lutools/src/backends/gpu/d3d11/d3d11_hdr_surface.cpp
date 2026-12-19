#if defined(SONY2FUJI_ENABLE_D3D11)

#include "backends/gpu/d3d11/d3d11_hdr_internal.h"
#include "backends/gpu/common/hdr_gpu_band_runners.h"
#include "backends/gpu/common/d3d11_allocator.h"
#ifdef RGB
#undef RGB
#endif

#include <algorithm>
#include <cstring>
#include <thread>
#include <vector>

namespace sony2fuji::hdr::detail {

using Microsoft::WRL::ComPtr;

namespace {

void mapHdrDisplayBanded(
    D3D11HdrContext& ctx,
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, size_t pixelRowBytes,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const HdrBandBudget& budget, DisplayResult& outResult, HdrGpuOutcome& outcome) {
    const uint32_t initFlags[4]{0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u};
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
}

void mapHdrDisplayResident(
    D3D11HdrContext& ctx,
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, size_t pixelRowBytes, size_t outputBytes,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    const size_t count = static_cast<size_t>(width) * height;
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
        return;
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
}

bool validateHdrDisplaySurfaceInput(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DXGI_FORMAT& expectedFormat, bool& bgra8, HdrGpuOutcome& outcome) {
    if (!packedHdr || !packedSdr || width == 0u || height == 0u ||
        surface.kind != sony2fuji::GpuSurfaceKind::D3D11SharedHandle ||
        !surface.nativeHandle || surface.width != width || surface.height != height) {
        outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported target surface for D3D11 HDR display"};
        return false;
    }
    bgra8 = (flags & kDisplayBgra8Srgb) != 0u;
    if (bgra8) {
        if (surface.pixelFormat == 3u) {
            expectedFormat = DXGI_FORMAT_B8G8R8A8_UNORM;
        } else if (surface.pixelFormat == 1u) {
            expectedFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
        } else {
            outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported 8-bit HDR display surface pixel format"};
            return false;
        }
    } else if (surface.pixelFormat == 2u) {
        expectedFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    } else {
        outcome = {false, false, HdrGpuBackend::D3D11, "Unsupported float16 HDR display surface pixel format"};
        return false;
    }
    return true;
}

bool openHdrSharedSurfaceTexture(
    D3D11HdrContext& ctx, uint32_t width, uint32_t height, DXGI_FORMAT expectedFormat,
    const sony2fuji::GpuSurfaceDesc& surface, ComPtr<ID3D11Texture2D>& sharedTex,
    D3D11_TEXTURE2D_DESC& texDesc, HdrGpuOutcome& outcome) {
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
    const HRESULT openHr = ctx.device->OpenSharedResource(
        static_cast<HANDLE>(surface.nativeHandle), IID_PPV_ARGS(sharedTex.GetAddressOf()));
    if (FAILED(openHr) || !sharedTex) {
        outcome = {false, false, HdrGpuBackend::D3D11, "Failed to open DXGI shared HDR surface"};
        return false;
    }
    sharedTex->GetDesc(&texDesc);
    if (texDesc.Width != width || texDesc.Height != height || texDesc.Format != expectedFormat) {
        outcome = {false, false, HdrGpuBackend::D3D11, "DXGI shared HDR surface layout mismatch"};
        return false;
    }
    return true;
}

void drawHdrDisplaySurface(
    D3D11HdrContext& ctx, const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags, bool bgra8, DXGI_FORMAT expectedFormat,
    const ComPtr<ID3D11Texture2D>& sharedTex, const D3D11_TEXTURE2D_DESC& texDesc,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    const bool drawsIntoShared = (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u;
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
        return;
    }
    outcome = {true, true, HdrGpuBackend::D3D11, {}};
}

} // namespace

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
        const size_t pixelRowBytes = static_cast<size_t>(width) * ((flags & kDisplayBgra8Srgb) ? 4u : 8u);
        const size_t outputBytes = static_cast<size_t>(height - 1u) * dstStride + pixelRowBytes;
        const HdrAdmission admission = admitHdrFootprint(ctx, [&](const HdrBandBudget& bands) {
            return hdrDisplayFootprint(width, height, dstStride, pixelRowBytes, bands);
        });
        if (admission.banded()) {
            mapHdrDisplayBanded(ctx, packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes,
                displayHeadroom, contentHeadroom, flags, admission.bands, outResult, outcome);
            return true;
        }
        mapHdrDisplayResident(ctx, packedHdr, packedSdr, width, height, dst, dstStride, pixelRowBytes,
            outputBytes, displayHeadroom, contentHeadroom, flags, outResult, outcome);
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
    DXGI_FORMAT expectedFormat = DXGI_FORMAT_UNKNOWN;
    bool bgra8 = false;
    if (!validateHdrDisplaySurfaceInput(
            packedHdr, packedSdr, width, height, flags, surface, expectedFormat, bgra8, outcome)) {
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
        ComPtr<ID3D11Texture2D> sharedTex;
        D3D11_TEXTURE2D_DESC texDesc{};
        if (!openHdrSharedSurfaceTexture(
                ctx, width, height, expectedFormat, surface, sharedTex, texDesc, outcome)) {
            return false;
        }
        // 共享表面没有分带路径：整幅 HDR/SDR 上传（及 RT 不可绑定时的中间纹理）放不进额度就拒绝。
        const bool drawsIntoShared = (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u;
        admitHdrFootprint(ctx, [&](const HdrBandBudget&) {
            return hdrDisplaySurfaceFootprint(width, height, drawsIntoShared ? 0u : (bgra8 ? 4u : 8u));
        });
        ctx.ensureDisplaySurfacePipeline();
        drawHdrDisplaySurface(ctx, packedHdr, packedSdr, width, height, displayHeadroom, contentHeadroom,
            flags, bgra8, expectedFormat, sharedTex, texDesc, outResult, outcome);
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

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_D3D11
