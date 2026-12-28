#include "pipeline/sdr/masks/pipeline_mask_overlay.h"

#include "domain/geometry/display_lens_correction.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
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

ImageData Pipeline::MaskOverlaySource::resized(uint32_t width, uint32_t height) const {
    if (pixels == Pixels::None) return ImageData(static_cast<int>(width), static_cast<int>(height));
    if (pixels == Pixels::SessionRaw) {
        return resizeBilinear(sessionRaw->data(), sessionRaw->width, sessionRaw->height, width, height);
    }
    return resizeBilinear(decoded, width, height);
}

ImageData Pipeline::MaskOverlaySource::region(const RoiSubRect& rect) const {
    if (pixels == Pixels::None) return ImageData(rect.width(), rect.height());
    if (pixels == Pixels::SessionRaw) {
        return extractImageSubRect(sessionRaw->data(), sessionRaw->width, sessionRaw->height, rect);
    }
    return extractImageSubRect(decoded, rect);
}

BasicToneV3Field Pipeline::MaskOverlaySource::buildBasicToneField(
    const RGB& expWB, const CameraCalibrationOptions& cal, bool fieldAfterCal,
    ProcessingVersion pv, bool displayInput
) const {
    if (pixels == Pixels::None) return {};
    const float eps = basicToneFieldVarianceEps(pv);
    const bool unroll = basicToneV5UnrollsDisplayShoulder(pv, !displayInput);
    const PreparedCameraCalibration prepCal = fieldAfterCal ? prepareCameraCalibration(cal) : PreparedCameraCalibration{};
    auto applyCal = [](const RGB& p, const void* ctx) -> RGB {
        return applyCameraCalibrationPixel(p, *static_cast<const PreparedCameraCalibration*>(ctx));
    };
    const RGB* ptr = (pixels == Pixels::SessionRaw) ? sessionRaw->data() : decoded.pixels.data();
    const int w = (pixels == Pixels::SessionRaw) ? sessionRaw->width : decoded.width;
    const int h = (pixels == Pixels::SessionRaw) ? sessionRaw->height : decoded.height;
    return buildBasicToneV3Field(ptr, w, h, toSrgb, expWB,
        (fieldAfterCal && prepCal.active) ? +applyCal : nullptr, &prepCal, canvasWidth, canvasHeight, eps, unroll);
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
    const std::string reducedKey = wbBaseKey + whiteBalanceKey(local);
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
        source.decoded = source.resized(exact.first, exact.second);
        rawCache_->maskOverlayReduced = {std::move(source.reducedKey), source.decoded, source.toSrgb,
            source.canvasWidth, source.canvasHeight, source.focal35mm};
        source.reducedKey.clear();
    }
    image = source.decoded.width == w && source.decoded.height == h
        ? std::move(source.decoded) : source.resized(width, height);
    if (!source.reducedKey.empty()) {
        rawCache_->maskOverlayReduced = {source.reducedKey, image, source.toSrgb,
            source.canvasWidth, source.canvasHeight, source.focal35mm};
    }
    return RenderStatus::Ok;
}

}
