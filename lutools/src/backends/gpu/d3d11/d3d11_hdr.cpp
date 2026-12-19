#if defined(SONY2FUJI_ENABLE_D3D11)

#include "backends/gpu/d3d11/d3d11_hdr_internal.h"
#include "backends/gpu/common/d3d11_allocator.h"
#ifdef RGB
#undef RGB
#endif

#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <string>

namespace sony2fuji::hdr::detail {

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
