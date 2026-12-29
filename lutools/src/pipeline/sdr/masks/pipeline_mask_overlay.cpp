#include "pipeline/sdr/masks/pipeline_mask_overlay.h"

#include "domain/geometry/display_lens_correction.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_state.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace sony2fuji {
namespace {

// 只有按亮度、颜色选取的组件和自动蒙版笔画要看照片像素。
bool readsPhotoPixels(const LocalMaskLayer& layer) {
    return layer.maskActive() && std::any_of(layer.components.begin(), layer.components.end(), [](const MaskComponent& c) {
        if (!c.enabled || c.opacity <= 0.0f) return false;
        switch (c.kind) {
        case MaskComponentKind::LinearGradient:
        case MaskComponentKind::RadialGradient:
        case MaskComponentKind::Raster:
            return false;
        case MaskComponentKind::Brush:
            return std::any_of(c.brush.strokes.begin(), c.brush.strokes.end(),
                [](const BrushStroke& stroke) { return stroke.autoMask && !stroke.points.empty(); });
        default:
            return true;
        }
    });
}

bool readsPhotoPixels(const LocalMaskStackOptions& masks, const Pipeline::MaskOverlayOptions& overlay) {
    const std::string id = overlay.layerId != nullptr ? overlay.layerId : "";
    for (size_t i = 0; i < masks.layers.size(); ++i) {
        const bool shown = !id.empty() ? masks.layers[i].id == id
            : overlay.layerIndex == -1 || static_cast<size_t>(overlay.layerIndex) == i;
        if (shown && readsPhotoPixels(masks.layers[i])) return true;
    }
    return false;
}

std::string whiteBalanceKey(const RenderParams& params) {
    std::string key = ":wb:" + std::to_string(static_cast<int>(params.wbMode)) + ":" +
        std::to_string(params.temperature) + ":" + std::to_string(params.tint);
    for (const float value : params.wbMul) key += ":" + std::to_string(value);
    return key;
}

}

ImageData Pipeline::MaskOverlaySource::resized(uint32_t width, uint32_t height, ProcessingVersion version) const {
    if (pixels == Pixels::None) return ImageData(static_cast<int>(width), static_cast<int>(height));
    if (pixels == Pixels::SessionRaw) {
        return resizeForVersion(sessionRaw->data(), sessionRaw->width, sessionRaw->height, width, height, version);
    }
    return resizeForVersion(decoded, width, height, version);
}

ImageData Pipeline::MaskOverlaySource::region(const RoiSubRect& rect) const {
    if (pixels == Pixels::None) return ImageData(rect.width(), rect.height());
    if (pixels == Pixels::SessionRaw) {
        return extractImageSubRect(sessionRaw->data(), sessionRaw->width, sessionRaw->height, rect);
    }
    return extractImageSubRect(decoded, rect);
}

BasicToneV3Field Pipeline::MaskOverlaySource::buildBasicToneField(
    const RGB& buildWb, const CameraCalibrationOptions& cal, bool fieldAfterCal,
    ProcessingVersion pv, bool displayInput,
    const DisplayV5ExposureWbParams& displayV5ExpWb
) const {
    if (pixels == Pixels::None) return {};
    const float eps = basicToneFieldVarianceEps(pv);
    const bool unroll = basicToneV5UnrollsDisplayShoulder(pv, !displayInput);
    struct OverlayBasicFieldPostCtx {
        const DisplayV5ExposureWbParams* dv5 = nullptr;
        PreparedCameraCalibration cal{};
        bool applyCal = false;
    };
    OverlayBasicFieldPostCtx postCtx{
        displayV5ExpWb.active ? &displayV5ExpWb : nullptr,
        fieldAfterCal ? prepareCameraCalibration(cal) : PreparedCameraCalibration{},
        false
    };
    postCtx.applyCal = fieldAfterCal && postCtx.cal.active;
    const bool needPost = displayV5ExpWb.active || postCtx.applyCal;
    auto applyPost = [](const RGB& p, const void* ctx) -> RGB {
        const auto& c = *static_cast<const OverlayBasicFieldPostCtx*>(ctx);
        RGB r = c.dv5 ? applyDisplayV5ExposureWb(p, *c.dv5) : p;
        if (c.applyCal) r = applyCameraCalibrationPixel(r, c.cal);
        return r;
    };
    const RGB* ptr = (pixels == Pixels::SessionRaw) ? sessionRaw->data() : decoded.pixels.data();
    const int w = (pixels == Pixels::SessionRaw) ? sessionRaw->width : decoded.width;
    const int h = (pixels == Pixels::SessionRaw) ? sessionRaw->height : decoded.height;
    return buildBasicToneV3Field(ptr, w, h, toSrgb, buildWb,
        needPost ? +applyPost : nullptr, &postCtx, canvasWidth, canvasHeight, eps, unroll);
}

std::shared_ptr<const BasicToneV3Field> Pipeline::resolveCachedMaskOverlayBasicToneField(
    const RenderParams& local,
    const PipelineEditState& stateSnap,
    const MaskOverlaySource& source,
    const RGB& wb,
    float exposure,
    bool displayInput
) const {
    if (source.pixels == MaskOverlaySource::Pixels::None) return {};
    const float varianceEps = basicToneFieldVarianceEps(local.processingVersion);
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(local.processingVersion, !displayInput);
    const bool fieldAfterCal = local.inputType == RenderInputType::DisplayBuffer && stateSnap.cameraCalibration.active();

    uint64_t sourceIdentityKey = 0ULL;
    if (source.pixels == MaskOverlaySource::Pixels::SessionRaw) {
        sourceIdentityKey = computeSourceIdentityKey(local, ColorSpace::AdobeRGB, true);
    } else if (local.inputType != RenderInputType::Raw &&
               source.pixels == MaskOverlaySource::Pixels::Decoded) {
        sourceIdentityKey = computeSourceIdentityKey(local, local.inputColorSpace, local.inputIsLinear);
    } else if (local.inputType == RenderInputType::Raw) {
        const std::string& rawOverlayKey = (source.pixels == MaskOverlaySource::Pixels::Reduced)
            ? rawCache_->maskOverlayReduced.key
            : source.reducedKey;
        if (!rawOverlayKey.empty()) {
            uint64_t h = 14695981039346656037ULL;
            for (unsigned char c : rawOverlayKey) {
                h ^= c;
                h *= 1099511628211ULL;
            }
            sourceIdentityKey = h ^ 0x9E3779B97F4A7C15ULL;
        }
    }

    bool scaleable = false;
    RGB buildWb{1.0f, 1.0f, 1.0f};
    float scalarExposure = 1.0f;
    const std::string cacheKey = buildFullResBasicToneFieldCacheKey(
        sourceIdentityKey, local, stateSnap, source.toSrgb, wb, exposure,
        stateSnap.cameraCalibration, fieldAfterCal,
        source.canvasWidth, source.canvasHeight, varianceEps, unrollLuma,
        scaleable, buildWb, scalarExposure);

    auto& cache = fieldCaches_->basicToneFieldCache;
    if (!cacheKey.empty() && cache.baseKey == cacheKey && cache.baseField) {
        return scaleable
            ? resolveBasicToneFieldDerivedExposure(cache, scalarExposure)
            : cache.baseField;
    }

    auto computed = std::make_shared<BasicToneV3Field>(source.buildBasicToneField(
        buildWb, stateSnap.cameraCalibration, fieldAfterCal, local.processingVersion, displayInput,
        local.displayV5ExpWb));
    if (computed->empty()) return {};
    ++fieldCaches_->basicToneFieldBuildCount;

    if (!cacheKey.empty() && source.pixels != MaskOverlaySource::Pixels::Reduced) {
        cache.baseKey = cacheKey;
        cache.baseField = computed;
        cache.baseQuantiles = computed->guideQuantiles;
        cache.hasDerivedExposure = false;
        cache.derivedExposureBits = 0;
        cache.derivedField.reset();
        return scaleable ? resolveBasicToneFieldDerivedExposure(cache, scalarExposure) : cache.baseField;
    }
    return computed;
}

bool Pipeline::useSessionRawForMaskOverlay(const RenderParams& local, MaskOverlaySource& source) const {
    bool usable = false;
    source.toSrgb = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
    if (local.wbMode != RenderWhiteBalanceMode::Camera && local.wbMode != RenderWhiteBalanceMode::Auto &&
        (rawCache_->rawProcessor || rawCache_->hasCachedRawWb)) {
        float targetMul[3]{};
        bool hasTarget = false;
        if (local.wbMode == RenderWhiteBalanceMode::Temperature) {
            hasTarget = rawCache_->computeCachedTemperatureWhiteBalanceMultipliers(
                local.temperature, local.tint, targetMul);
        } else if (local.wbMode == RenderWhiteBalanceMode::Custom &&
                   std::isfinite(local.wbMul[0]) && local.wbMul[0] > 0.0f &&
                   std::isfinite(local.wbMul[1]) && local.wbMul[1] > 0.0f &&
                   std::isfinite(local.wbMul[2]) && local.wbMul[2] > 0.0f) {
            targetMul[0] = local.wbMul[0] / local.wbMul[1];
            targetMul[1] = 1.0f;
            targetMul[2] = local.wbMul[2] / local.wbMul[1];
            hasTarget = true;
        }
        if (hasTarget) {
            float ratio[3]{};
            bool validRatio = true;
            for (int c = 0; c < 3; ++c) {
                const float denom = rawCache_->rawCacheAppliedWbMul[c];
                if (!(denom > 0.0f) || !std::isfinite(targetMul[c]) || !(targetMul[c] > 0.0f)) {
                    validRatio = false;
                    break;
                }
                ratio[c] = targetMul[c] / denom;
            }
            if (validRatio) {
                ColorConverter::Matrix3x3 M;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        M[r][c] = rawCache_->rawCacheCamToSrgb[r][c];
                const auto M_inv = ColorConverter::invertMatrix(M);
                const ColorConverter::Matrix3x3 D{{
                    {ratio[0], 0.0f, 0.0f},
                    {0.0f, ratio[1], 0.0f},
                    {0.0f, 0.0f, ratio[2]}
                }};
                const auto W = ColorConverter::multiplyMatrices(M, ColorConverter::multiplyMatrices(D, M_inv));
                const auto B = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
                const auto T = ColorConverter::multiplyMatrices(W, B);
                bool finiteT = true;
                for (const auto& row : T)
                    for (float v : row)
                        if (!std::isfinite(v)) finiteT = false;
                if (finiteT) {
                    source.toSrgb = T;
                    usable = true;
                }
            }
        }
    } else if (local.wbMode == RenderWhiteBalanceMode::Camera) {
        usable = true;
    }
    if (!usable) return false;
    source.pixels = MaskOverlaySource::Pixels::SessionRaw;
    source.sessionRaw = &rawCache_->rawCache;
    source.canvasWidth = rawCache_->rawNativeSize.first;
    source.canvasHeight = rawCache_->rawNativeSize.second;
    source.focal35mm = rawCache_->rawFocal35mm;
    return true;
}

RenderStatus Pipeline::decodeRawForMaskOverlay(const RenderParams& local, X3fMode x3fMode, MaskOverlaySource& source) {
    RAWProcessor processor(sony2fuji::usesLegacySonyCrop(state_->processingVersion));
    const auto loaded = processor.loadFile(local.inputPath, x3fMode);
    if (loaded != ErrorCode::Success) return mapErrorCode(loaded);
    RAWProcessOptions options = rawWhiteBalanceOptions(local);
    options.halfSize = false;
    options.outputLinear = true;
    options.outputAdobe = true;
    const auto decoded = processor.process(options, source.decoded);
    if (decoded != ErrorCode::Success) return mapErrorCode(decoded);
    ++rawCache_->rawDecodeCount;
    ColorSpace space = processor.isDisplayReferred() ? ColorSpace::sRGB : ColorSpace::AdobeRGB;
    bool linear = !processor.isDisplayReferred();
    const RenderStatus status = ensureLinear(source.decoded, space, &linear);
    if (status != RenderStatus::Ok) return status;
    source.pixels = MaskOverlaySource::Pixels::Decoded;
    source.toSrgb = ColorConverter::getConversionMatrix(space, ColorSpace::sRGB);
    source.canvasWidth = source.decoded.width;
    source.canvasHeight = source.decoded.height;
    source.focal35mm = processor.getFocalLength35mm();
    return RenderStatus::Ok;
}

RenderStatus Pipeline::loadMaskOverlaySource(
    const RenderParams& local,
    const PipelineEditState& state,
    const MaskOverlayOptions& overlay,
    bool allowReduced,
    MaskOverlaySource& source
) {
    const bool readsPixels = readsPhotoPixels(state.localMasks, overlay);
    if (local.inputType != RenderInputType::Raw) {
        source.focal35mm = state.displayFocal35mm();
        if (!readsPixels) {
            source.canvasWidth = static_cast<int>(local.inputWidth);
            source.canvasHeight = static_cast<int>(local.inputHeight);
            return RenderStatus::Ok;
        }
        ColorSpace space = ColorSpace::sRGB;
        bool linear = false;
        RenderStatus status = loadBufferImage(local, source.decoded, &space, &linear);
        if (status != RenderStatus::Ok) return status;
        status = ensureLinear(source.decoded, space, &linear);
        if (status != RenderStatus::Ok) return status;
        if (local.inputType == RenderInputType::DisplayBuffer && state.hasDisplayLensMetadata) {
            ensureLensDatabase();
            (void)applyDisplayLensCorrection(source.decoded, state.lensDatabase,
                state.displayLensMetadata, state.lensCorrection, state.displayLensOrientation);
        }
        if (space == ColorSpace::SonyNative) return RenderStatus::Unsupported;
        source.pixels = MaskOverlaySource::Pixels::Decoded;
        source.toSrgb = ColorConverter::getConversionMatrix(space, ColorSpace::sRGB);
        source.canvasWidth = source.decoded.width;
        source.canvasHeight = source.decoded.height;
        return RenderStatus::Ok;
    }

    if (local.inputPath.empty()) return RenderStatus::InvalidArgument;
    std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
    const bool keysOk = buildRawCacheWbKeys(local, baseSourceKey, fileKey, wbBaseKey, previewExposureKey);
    if (keysOk && !readsPixels &&
        probeRawNativeSize(local, baseSourceKey, source.canvasWidth, source.canvasHeight)) {
        return RenderStatus::Ok;
    }
    const auto& raw = *rawCache_;
    if (keysOk && !raw.rawCache.empty() && raw.processorKey == fileKey && !raw.rawDisplayReferred &&
        raw.rawCacheWbValid && raw.rawCacheWbBaseKey == wbBaseKey &&
        raw.rawNativeSize.first > 0 && raw.rawNativeSize.second > 0 &&
        raw.rawCache.width == raw.rawNativeSize.first && raw.rawCache.height == raw.rawNativeSize.second &&
        useSessionRawForMaskOverlay(local, source)) {
        return RenderStatus::Ok;
    }
    const auto& reduced = raw.maskOverlayReduced;
    const std::string reducedKey = wbBaseKey + whiteBalanceKey(local) +
        (usesBasicV5Controls(local.processingVersion) ? ":v5area" : "");
    if (keysOk && allowReduced && reduced.key == reducedKey) {
        source.pixels = MaskOverlaySource::Pixels::Reduced;
        source.decoded = reduced.image;
        source.toSrgb = reduced.toSrgb;
        source.canvasWidth = reduced.canvasWidth;
        source.canvasHeight = reduced.canvasHeight;
        source.focal35mm = reduced.focal35mm;
        return RenderStatus::Ok;
    }
    const RenderStatus status = decodeRawForMaskOverlay(local, state.x3fMode, source);
    if (status != RenderStatus::Ok) return status;
    if (keysOk) {
        // 有些格式只看文件头得不到尺寸，解码过一次就记下来。
        rawCache_->rememberNativeSize(baseSourceKey, state.x3fMode, source.canvasWidth, source.canvasHeight);
        source.reducedKey = reducedKey;
    }
    return RenderStatus::Ok;
}

RenderStatus Pipeline::maskOverlayWorkImage(
    const RenderParams& local,
    const PipelineEditState& state,
    const MaskOverlayOptions& overlay,
    bool interactive,
    uint32_t width,
    uint32_t height,
    MaskOverlaySource& source,
    ImageData& image
) {
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    if (!interactive) rawCache_->maskOverlayExactSize = {width, height};
    if (source.pixels == MaskOverlaySource::Pixels::Reduced) {
        if (source.decoded.width == w && source.decoded.height == h) {
            image = std::move(source.decoded);
            return RenderStatus::Ok;
        }
        // 拖动中用缩小过的图再缩一次，画面差一点但跟得上手指；停下后要和完整解码的结果一致。
        if (!interactive || source.decoded.width < w || source.decoded.height < h) {
            source = {};
            const RenderStatus status = loadMaskOverlaySource(local, state, overlay, false, source);
            if (status != RenderStatus::Ok) return status;
        }
    }
    // 拖动中只要小图，但松手后马上要大图；按大图的尺寸留着，松手就不用再解码一次。
    const auto exact = rawCache_->maskOverlayExactSize;
    if (!source.reducedKey.empty() && interactive && exact.first >= width && exact.second >= height) {
        source.decoded = source.resized(exact.first, exact.second, local.processingVersion);
        rawCache_->maskOverlayReduced = {std::move(source.reducedKey), source.decoded, source.toSrgb,
            source.canvasWidth, source.canvasHeight, source.focal35mm};
        source.reducedKey.clear();
    }
    image = source.decoded.width == w && source.decoded.height == h
        ? std::move(source.decoded) : source.resized(width, height, local.processingVersion);
    if (!source.reducedKey.empty()) {
        rawCache_->maskOverlayReduced = {source.reducedKey, image, source.toSrgb,
            source.canvasWidth, source.canvasHeight, source.focal35mm};
    }
    return RenderStatus::Ok;
}

RenderStatus writeMaskOverlayOutput(
    const std::vector<float>& outWeights,
    uint32_t outW,
    uint32_t outH,
    const Pipeline::MaskOverlayOptions& overlayOptions,
    const Pipeline::MaskOverlayBaseView* baseImage,
    OwnedPixelBuffer& outOverlay
) {
    const bool defaultTint = overlayOptions.tintR == 0.0f &&
                             overlayOptions.tintG == 0.0f &&
                             overlayOptions.tintB == 0.0f;
    const float tr = (defaultTint ? 1.0f : overlayOptions.tintR) * 255.0f;
    const float tg = (defaultTint ? 0.15f : overlayOptions.tintG) * 255.0f;
    const float tb = (defaultTint ? 0.75f : overlayOptions.tintB) * 255.0f;
    const float opacity = std::clamp(overlayOptions.opacity, 0.0f, 1.0f);

    auto toU8 = [](float v) noexcept -> uint8_t {
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
    };

    if (baseImage != nullptr) {
        const size_t bpp = (baseImage->format == PixelBufferFormat::RGB8) ? 3u : 4u;
        const size_t srcStride = baseImage->strideBytes > 0u
            ? static_cast<size_t>(baseImage->strideBytes)
            : static_cast<size_t>(outW) * bpp;
        const size_t dstStride = static_cast<size_t>(outW) * bpp;
        const size_t totalBytes = static_cast<size_t>(outH) * dstStride;
        void* mem = std::malloc(totalBytes);
        if (!mem) return RenderStatus::OutOfMemory;
        outOverlay.data = mem;
        outOverlay.sizeBytes = totalBytes;
        outOverlay.width = outW;
        outOverlay.height = outH;
        outOverlay.strideBytes = static_cast<uint32_t>(dstStride);
        outOverlay.format = baseImage->format;

        const auto* srcBytes = static_cast<const uint8_t*>(baseImage->data);
        auto* dstBytes = static_cast<uint8_t*>(mem);
        for (uint32_t y = 0u; y < outH; ++y) {
            const uint8_t* srcRow = srcBytes + static_cast<size_t>(y) * srcStride;
            uint8_t* dstRow = dstBytes + static_cast<size_t>(y) * dstStride;
            const float* wRow = outWeights.data() + static_cast<size_t>(y) * static_cast<size_t>(outW);
            for (uint32_t x = 0u; x < outW; ++x) {
                const float a = std::clamp(wRow[x] * opacity, 0.0f, 1.0f);
                const float ia = 1.0f - a;
                const uint8_t* sPx = srcRow + static_cast<size_t>(x) * bpp;
                uint8_t* dPx = dstRow + static_cast<size_t>(x) * bpp;
                if (baseImage->format == PixelBufferFormat::BGRA8) {
                    dPx[0] = toU8(static_cast<float>(sPx[0]) * ia + tb * a);
                    dPx[1] = toU8(static_cast<float>(sPx[1]) * ia + tg * a);
                    dPx[2] = toU8(static_cast<float>(sPx[2]) * ia + tr * a);
                    dPx[3] = sPx[3];
                } else {
                    dPx[0] = toU8(static_cast<float>(sPx[0]) * ia + tr * a);
                    dPx[1] = toU8(static_cast<float>(sPx[1]) * ia + tg * a);
                    dPx[2] = toU8(static_cast<float>(sPx[2]) * ia + tb * a);
                    if (bpp == 4u) {
                        dPx[3] = sPx[3];
                    }
                }
            }
        }
    } else {
        const size_t dstStride = static_cast<size_t>(outW) * 4u;
        const size_t totalBytes = static_cast<size_t>(outH) * dstStride;
        void* mem = std::malloc(totalBytes);
        if (!mem) return RenderStatus::OutOfMemory;
        outOverlay.data = mem;
        outOverlay.sizeBytes = totalBytes;
        outOverlay.width = outW;
        outOverlay.height = outH;
        outOverlay.strideBytes = static_cast<uint32_t>(dstStride);
        outOverlay.format = PixelBufferFormat::RGBA8;

        const uint8_t trU8 = toU8(tr);
        const uint8_t tgU8 = toU8(tg);
        const uint8_t tbU8 = toU8(tb);
        auto* dstBytes = static_cast<uint8_t*>(mem);
        for (size_t i = 0; i < outWeights.size(); ++i) {
            const float a = std::clamp(outWeights[i] * opacity, 0.0f, 1.0f);
            uint8_t* dPx = dstBytes + i * 4u;
            dPx[0] = trU8;
            dPx[1] = tgU8;
            dPx[2] = tbU8;
            dPx[3] = toU8(a * 255.0f);
        }
    }
    return RenderStatus::Ok;
}

}
