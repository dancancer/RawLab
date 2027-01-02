#include "pipeline/sdr/pipeline.h"

#include "base/demosaic_counter.h"
#include "base/parallel_pixels.h"
#include "codecs/raster/file_detect.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "pipeline/hdr/hdr_pipeline.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_state.h"
#include "platform/sdr_memory_admission.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace sony2fuji {
namespace {

struct MaskPreviewContext {
    ProcessingVersion pv = ProcessingVersion::Legacy;
    X3fMode x3fMode = X3fMode::Legacy;
    CaptureSharpeningConfig csConfig{};
    GeometryOptions geometry{};
    int32_t rawNoiseReduction = 0;
    RenderWhiteBalanceMode wbMode = RenderWhiteBalanceMode::Camera;
    float temperature = 6500.0f;
    float tint = 0.0f;
    CanonicalInputProfile inputProfile{};
    bool hasHdrCameraProfile = false;
    std::string hdrCameraProfilePath;
    std::string hdrCameraProfileSha256;
    bool masterRecipeActive = false;
    bool supported = true;
};

RenderStatus mapMaskPreviewError(ErrorCode code) noexcept {
    return code == ErrorCode::Unsupported ? RenderStatus::Unsupported : mapErrorCode(code);
}

MaskPreviewContext snapshotMaskPreviewContext(const PipelineEditState& state, bool aiEnabled) {
    MaskPreviewContext ctx;
    if (state.hasCommittedEditState && state.committedEditState.isHdr) {
        const auto& hdr = state.committedEditState.hdr;
        if (hdr.inputType == "hdr_raster" || (hdr.hasCameraDevelopment && hdr.cameraDevelopment.useAi)) {
            ctx.supported = false;
            return ctx;
        }
        ctx.pv = (hdr.hasCameraDevelopment && hdr.cameraDevelopment.hasProcessingVersion)
            ? hdr.cameraDevelopment.processingVersion
            : state.processingVersion;
        ctx.csConfig = hdr.hasCameraDevelopment
            ? resolveEffectiveCaptureSharpening(hdr.cameraDevelopment.rawDetail, hdr.cameraDevelopment.captureSharpening)
            : CaptureSharpeningConfig{};
        ctx.geometry = state.committedEditState.geometry;
        ctx.rawNoiseReduction = hdr.hasCameraDevelopment ? static_cast<int32_t>(hdr.cameraDevelopment.fbddLevel) : 0;
        if (hdr.hasCameraDevelopment && hdr.cameraDevelopment.whiteBalance == CameraDevelopmentWbMode::Temperature) {
            ctx.wbMode = RenderWhiteBalanceMode::Temperature;
            ctx.temperature = hdr.cameraDevelopment.temperature;
            ctx.tint = hdr.cameraDevelopment.tint;
        }
        if (hdr.hasCameraDevelopment && !hdr.cameraDevelopment.cameraProfilePath.empty()) {
            ctx.hasHdrCameraProfile = true;
            ctx.hdrCameraProfilePath = hdr.cameraDevelopment.cameraProfilePath;
            ctx.hdrCameraProfileSha256 = hdr.cameraDevelopment.cameraProfileSha256;
        }
        return ctx;
    }
    if ((state.hasCommittedEditState && state.committedEditState.rasterInput) || aiEnabled) {
        ctx.supported = false;
        return ctx;
    }
    ctx.pv = state.processingVersion;
    ctx.x3fMode = state.x3fMode;
    ctx.csConfig = resolveEffectiveCaptureSharpening(state.rawDetail, state.captureSharpening);
    ctx.geometry = state.geometry;
    ctx.rawNoiseReduction = aiEnabled ? 0 : state.rawNoiseReduction;
    ctx.inputProfile = state.inputProfile;
    if (state.hasCommittedEditState) {
        ctx.wbMode = state.committedEditState.whiteBalanceMode;
        ctx.temperature = state.committedEditState.temperatureKelvin;
        ctx.tint = state.committedEditState.tint;
    }
    ctx.masterRecipeActive = state.masterRecipeWb.active;
    return ctx;
}

RenderStatus packMaskPreviewOutput(
    const std::vector<uint8_t>& orientedRgba,
    int orientedW,
    int orientedH,
    const RoiSubRect& orientedSubRect,
    int nativeW,
    int nativeH,
    const GeometryOptions& geometry,
    const OutputRoiPlan& plan,
    OwnedPixelBuffer& outRgba8
) {
    const uint32_t outW = static_cast<uint32_t>(plan.outputWidth);
    const uint32_t outH = static_cast<uint32_t>(plan.outputHeight);
    admitSdrMemory(sdrFrameBytes(outW, outH, 4u));
    OwnedPixelBuffer owned;
    owned.width = outW;
    owned.height = outH;
    owned.strideBytes = outW * 4u;
    owned.format = PixelBufferFormat::RGBA8;
    owned.sizeBytes = static_cast<size_t>(outH) * static_cast<size_t>(owned.strideBytes);
    owned.data = std::malloc(owned.sizeBytes);
    if (!owned.data) return RenderStatus::OutOfMemory;

    const bool directCopy = !geometry.active() &&
        orientedW == plan.outputWidth && orientedH == plan.outputHeight &&
        orientedSubRect.x0 == plan.ox0 && orientedSubRect.y0 == plan.oy0;
    if (directCopy) {
        std::memcpy(owned.data, orientedRgba.data(), owned.sizeBytes);
    } else if (!geometry.active()) {
        const float scaleX = static_cast<float>(plan.ox1 - plan.ox0) / static_cast<float>(outW);
        const float scaleY = static_cast<float>(plan.oy1 - plan.oy0) / static_cast<float>(outH);
        const float baseX = static_cast<float>(plan.ox0 - orientedSubRect.x0);
        const float baseY = static_cast<float>(plan.oy0 - orientedSubRect.y0);
        auto* dst = static_cast<uint8_t*>(owned.data);
        parallelRowRanges(static_cast<int>(outH), static_cast<int>(outW), [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                const float sy = std::clamp(baseY + (static_cast<float>(y) + 0.5f) * scaleY - 0.5f,
                                            0.0f, static_cast<float>(orientedH - 1));
                const int y0 = static_cast<int>(std::floor(sy));
                const int y1 = std::min(y0 + 1, orientedH - 1);
                const float fy = sy - static_cast<float>(y0);
                const uint8_t* row0 = orientedRgba.data() + static_cast<size_t>(y0) * static_cast<size_t>(orientedW) * 4u;
                const uint8_t* row1 = orientedRgba.data() + static_cast<size_t>(y1) * static_cast<size_t>(orientedW) * 4u;
                uint8_t* outRow = dst + static_cast<size_t>(y) * static_cast<size_t>(outW) * 4u;
                for (uint32_t x = 0; x < outW; ++x) {
                    const float sx = std::clamp(baseX + (static_cast<float>(x) + 0.5f) * scaleX - 0.5f,
                                                0.0f, static_cast<float>(orientedW - 1));
                    const int x0 = static_cast<int>(std::floor(sx));
                    const int x1 = std::min(x0 + 1, orientedW - 1);
                    const float fx = sx - static_cast<float>(x0);
                    const uint8_t* p00 = row0 + static_cast<size_t>(x0) * 4u;
                    const uint8_t* p10 = row0 + static_cast<size_t>(x1) * 4u;
                    const uint8_t* p01 = row1 + static_cast<size_t>(x0) * 4u;
                    const uint8_t* p11 = row1 + static_cast<size_t>(x1) * 4u;
                    const float w00 = (1.0f - fx) * (1.0f - fy), w10 = fx * (1.0f - fy);
                    const float w01 = (1.0f - fx) * fy, w11 = fx * fy;
                    for (int c = 0; c < 3; ++c) {
                        const float v = w00 * p00[c] + w10 * p10[c] + w01 * p01[c] + w11 * p11[c];
                        outRow[x * 4u + c] = static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
                    }
                    outRow[x * 4u + 3u] = 255u;
                }
            }
        });
    } else {
        admitSdrMemory(
            sdrFrameBytes(static_cast<uint64_t>(orientedW), static_cast<uint64_t>(orientedH), sizeof(RGB)) +
            sdrFrameBytes(outW, outH, sizeof(RGB)));
        ImageData srcImg(orientedW, orientedH);
        const size_t srcPixels = static_cast<size_t>(orientedW) * static_cast<size_t>(orientedH);
        for (size_t i = 0; i < srcPixels; ++i) {
            srcImg.pixels[i] = RGB(
                static_cast<float>(orientedRgba[i * 4u + 0u]) / 255.0f,
                static_cast<float>(orientedRgba[i * 4u + 1u]) / 255.0f,
                static_cast<float>(orientedRgba[i * 4u + 2u]) / 255.0f);
        }
        const ImageData warped = applyGeometryROI(srcImg, orientedSubRect, nativeW, nativeH, geometry, plan);
        if (warped.width != plan.outputWidth || warped.height != plan.outputHeight) {
            return RenderStatus::ProcessingError;
        }
        auto* dst = static_cast<uint8_t*>(owned.data);
        const size_t dstPixels = static_cast<size_t>(outW) * static_cast<size_t>(outH);
        for (size_t i = 0; i < dstPixels; ++i) {
            const RGB& p = warped.pixels[i];
            dst[i * 4u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(p.r * 255.0f), 0L, 255L));
            dst[i * 4u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(p.g * 255.0f), 0L, 255L));
            dst[i * 4u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(p.b * 255.0f), 0L, 255L));
            dst[i * 4u + 3u] = 255u;
        }
    }
    outRgba8 = std::move(owned);
    return RenderStatus::Ok;
}

} // namespace

RenderStatus Pipeline::renderCaptureSharpeningMaskPreview(
    const char* inputPath,
    float normX0,
    float normY0,
    float normX1,
    float normY1,
    uint32_t maxOutputLongEdge,
    OwnedPixelBuffer& outRgba8) {
    outRgba8 = {};
    if (!inputPath || !*inputPath) return RenderStatus::InvalidArgument;
    if (!std::isfinite(normX0) || !std::isfinite(normY0) ||
        !std::isfinite(normX1) || !std::isfinite(normY1) ||
        normX0 < 0.0f || normY0 < 0.0f || normX1 > 1.0f || normY1 > 1.0f ||
        normX0 >= normX1 || normY0 >= normY1 || maxOutputLongEdge > 16384u) {
        return RenderStatus::InvalidArgument;
    }

    MaskPreviewContext ctx;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        ctx = snapshotMaskPreviewContext(*state_, aiEnabled());
    }
    if (!ctx.supported || !usesCaptureSharpening(ctx.pv) || isNormalX3f(inputPath, ctx.x3fMode)) {
        return RenderStatus::Unsupported;
    }
    if (ctx.masterRecipeActive) {
        RenderParams wbParams{};
        wbParams.inputType = RenderInputType::Raw;
        wbParams.inputPath = inputPath;
        wbParams.wbMode = ctx.wbMode;
        wbParams.temperature = ctx.temperature;
        wbParams.tint = ctx.tint;
        if (resolveStateWhiteBalanceIfNeeded(wbParams) == RenderStatus::Ok) {
            ctx.wbMode = wbParams.wbMode;
            ctx.temperature = wbParams.temperature;
            ctx.tint = wbParams.tint;
        }
    }

    const FileDetection detected = detectFileKind(inputPath);
    if (detected.status == SONY2FUJI_STATUS_IO_ERROR) return RenderStatus::IoError;
    if (detected.kind == SONY2FUJI_FILE_KIND_RASTER) return RenderStatus::Unsupported;

    try {
        ProcessingCancellationScope cancelScope(fieldCaches_ ? fieldCaches_->cancellation : ProcessingCancellation{});
        checkProcessingCancellation();

        const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(ctx.pv);
        std::string baseSourceKey;
        if (!buildRawSourceIdentityKey(inputPath, legacySonyCrop, baseSourceKey)) return RenderStatus::IoError;

        std::unique_ptr<RAWProcessor> localProcessor;
        RAWProcessor* processor = nullptr;
        if (!aiEnabled() && rawCache_ && rawCache_->rawProcessor && rawCache_->processorKey == baseSourceKey) {
            processor = rawCache_->rawProcessor.get();
        } else {
            localProcessor = std::make_unique<RAWProcessor>(legacySonyCrop);
            const ErrorCode loaded = localProcessor->loadFile(inputPath, ctx.x3fMode);
            if (loaded != ErrorCode::Success) {
                return loaded == ErrorCode::InvalidFormat ? RenderStatus::Unsupported : mapMaskPreviewError(loaded);
            }
            if (!aiEnabled() && rawCache_) {
                rawCache_->rawProcessor = std::move(localProcessor);
                rawCache_->processorKey = baseSourceKey;
                processor = rawCache_->rawProcessor.get();
            } else {
                processor = localProcessor.get();
            }
        }
        if (!processor->supportsCaptureSharpeningSource()) return RenderStatus::Unsupported;

        const auto [nativeW, nativeH] = processor->getNativeOutputSize();
        if (nativeW <= 0 || nativeH <= 0) return RenderStatus::ProcessingError;
        const auto [geomW, geomH] = geometryOutputSize(nativeW, nativeH, ctx.geometry);
        if (geomW <= 0 || geomH <= 0) return RenderStatus::InvalidArgument;

        const OutputRoiPlan plan = computeOutputRoiPlan(
            geomW, geomH, normX0, normY0, normX1, normY1, maxOutputLongEdge);
        if (!plan.valid() || exceedsOutputPixelCap(static_cast<uint32_t>(plan.outputWidth),
                                                   static_cast<uint32_t>(plan.outputHeight))) {
            return RenderStatus::InvalidArgument;
        }
        const RoiSubRect orientedSubRect = computeGeometrySourceBounds(
            nativeW, nativeH, ctx.geometry, plan.ox0, plan.oy0, plan.ox1, plan.oy1, ctx.geometry.active() ? 1 : 0);
        if (orientedSubRect.empty()) return RenderStatus::InvalidArgument;

        std::shared_ptr<const CameraInputProfile> resolvedInputProfile;
        if (ctx.inputProfile.active()) {
            std::string profileErr;
            const RenderStatus profStatus = detail::resolvePipelineInputProfile(
                ctx.inputProfile, inputPath, resolvedInputProfile, profileErr);
            if (profStatus != RenderStatus::Ok) return profStatus;
        }
        std::optional<hdr::CameraProfileResource> resolvedHdrProfile;
        if (ctx.hasHdrCameraProfile) {
            resolvedHdrProfile = hdr::loadCameraProfileResource(
                ctx.hdrCameraProfilePath.c_str(),
                ctx.hdrCameraProfileSha256.size() == 64 ? std::string_view(ctx.hdrCameraProfileSha256) : std::string_view{});
        }

        RAWProcessOptions rawOpts;
        rawOpts.processingVersion = static_cast<int>(ctx.pv);
        rawOpts.legacySonyCrop = legacySonyCrop;
        rawOpts.bayerDemosaic = bayerDemosaicFor(ctx.pv);
        rawOpts.xTransDemosaic = xTransDemosaicFor(ctx.pv);
        rawOpts.useCameraWhiteBalance = (ctx.wbMode != RenderWhiteBalanceMode::Temperature &&
                                         ctx.wbMode != RenderWhiteBalanceMode::Auto);
        rawOpts.useAutoWhiteBalance = (ctx.wbMode == RenderWhiteBalanceMode::Auto);
        rawOpts.useTemperatureWhiteBalance = (ctx.wbMode == RenderWhiteBalanceMode::Temperature);
        rawOpts.temperature = ctx.temperature;
        rawOpts.tint = ctx.tint;
        rawOpts.rawNoiseReduction = processor->supportsNoiseReduction() ? ctx.rawNoiseReduction : 0;
        rawOpts.x3fMode = ctx.x3fMode;
        if (resolvedInputProfile) {
            rawOpts.inputProfile = resolvedInputProfile.get();
            rawOpts.inputProfileOptions.hueSatMap = ctx.inputProfile.hueSatMap;
            rawOpts.inputProfileOptions.lookTable = ctx.inputProfile.lookTable;
            rawOpts.inputProfileOptions.toneCurve = ctx.inputProfile.toneCurve;
        }
        if (resolvedHdrProfile) {
            rawOpts.hdrCameraProfile = &resolvedHdrProfile->profile;
        }
        rawOpts.captureSharpening = true;
        rawOpts.captureSharpeningConfig = ctx.csConfig;

        std::vector<uint8_t> orientedRgba;
        int orientedW = 0, orientedH = 0;
        ErrorCode maskErr = ErrorCode::ProcessingError;
        {
            DemosaicCounterScope demosaicScope(rawCache_ ? &rawCache_->demosaicCount : nullptr);
            maskErr = processor->renderCaptureSharpeningMaskPreview(
                rawOpts, orientedSubRect.x0, orientedSubRect.y0, orientedSubRect.x1, orientedSubRect.y1,
                orientedRgba, orientedW, orientedH);
        }
        if (maskErr != ErrorCode::Success) return mapMaskPreviewError(maskErr);

        return packMaskPreviewOutput(
            orientedRgba, orientedW, orientedH, orientedSubRect, nativeW, nativeH, ctx.geometry, plan, outRgba8);
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const hdr::Error& err) {
        return err.status;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

} // namespace sony2fuji
