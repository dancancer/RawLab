#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/capture_sharpening.h"
#include "codecs/raw/capture_sharpening_psf.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/dcp_compiler.h"
#include "base/cpu_executor.h"
#include "base/demosaic_counter.h"
#include "base/parallel_pixels.h"
#include "base/scene_exposure.h"
#include "platform/sdr_memory_admission.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace sony2fuji {

namespace {
float sampleCameraCorrection(const std::vector<RGB>& pixels, int width, int height, int channel, float x, float y) {
    if (!std::isfinite(x) || !std::isfinite(y) || x < -1e-4f || y < -1e-4f ||
        x > width - 1 + 1e-4f || y > height - 1 + 1e-4f) return 0;
    x = std::clamp(x, 0.f, float(width - 1)); y = std::clamp(y, 0.f, float(height - 1));
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
    auto at = [&](int col, int row) {
        const auto& value = pixels[size_t(row) * width + col];
        return channel == 0 ? value.r : channel == 1 ? value.g : value.b;
    };
    const float dx = x - x0, dy = y - y0;
    return ((1 - dx) * at(x0, y0) + dx * at(x1, y0)) * (1 - dy) +
           ((1 - dx) * at(x0, y1) + dx * at(x1, y1)) * dy;
}

class BayerOverrideScope {
public:
    BayerOverrideScope(LibRaw& raw, const RAWBayerSource& source, const RAWBayerOverride* replacement)
        : raw_(raw) {
        if (!replacement) return;
        const float blend = std::clamp(replacement->blend, 0.0f, 1.0f);
        if (blend <= 0.0f) return;
        original_ = raw.imgdata.rawdata.raw_image;
        pitch_ = raw.imgdata.sizes.raw_pitch / sizeof(uint16_t);
        left_ = raw.imgdata.sizes.left_margin; top_ = raw.imgdata.sizes.top_margin;
        width_ = source.width; height_ = source.height;
        backup_.resize(size_t(width_) * height_);
        for (int y = 0; y < height_; ++y)
            std::copy_n(original_ + (size_t(y) + top_) * pitch_ + left_, width_, backup_.data() + size_t(y) * width_);
        for (int y = 0; y < height_; ++y) for (int x = 0; x < width_; ++x) {
            const int ch = source.isXTrans()
                ? int(source.xtransPattern[(y % 6) * 6 + (x % 6)])
                : source.pattern[(y % 2) * 2 + (x % 2)];
            const float black = source.black[ch];
            const float range = source.white - black;
            auto& pixel = original_[(size_t(y) + top_) * pitch_ + left_ + x];
            float value = std::clamp(replacement->normalizedMosaic[size_t(y) * width_ + x], 0.f, 1.f);
            if (blend < 1.0f) {
                const float signal = (pixel - black) / range;
                if (replacement->protectSensorHighlights) {
                    if (signal >= .9f) continue;
                    const float t = std::clamp((signal - .6f) / .3f, 0.f, 1.f);
                    value += t * t * (3.f - 2.f * t) * (signal - value);
                }
                value = signal + blend * (value - signal);
            } else if (replacement->protectSensorHighlights) {
                const float signal = (pixel - black) / range;
                if (signal >= .9f) continue;
                const float t = std::clamp((signal - .6f) / .3f, 0.f, 1.f);
                value += t * t * (3.f - 2.f * t) * (signal - value);
            }
            pixel = uint16_t(std::lround(value * range + black));
        }
    }
    ~BayerOverrideScope() {
        // LibRaw 的致命错误可能自行 recycle，此时原地址已失效。
        if (!original_ || raw_.imgdata.rawdata.raw_image != original_) return;
        for (int y = 0; y < height_; ++y)
            std::copy_n(backup_.data() + size_t(y) * width_, width_, original_ + (size_t(y) + top_) * pitch_ + left_);
    }
private:
    LibRaw& raw_;
    uint16_t* original_ = nullptr;
    size_t pitch_ = 0;
    int left_ = 0, top_ = 0, width_ = 0, height_ = 0;
    std::vector<uint16_t> backup_;
};

}

ErrorCode RAWProcessor::Impl::validateProcessOptions(const RAWProcessOptions& options) const {
    if (filepath_.empty() || !sourceReady_) return ErrorCode::FileNotFound;
    if (options.rawNoiseReduction < 0 || options.rawNoiseReduction > 2 ||
        (options.rawNoiseReduction > 0 && !supportsNoiseReduction()))
        return ErrorCode::InvalidFormat;
    if (!validBayerDemosaic(options.bayerDemosaic) || !validXTransDemosaic(options.xTransDemosaic)) return ErrorCode::InvalidFormat;
    if (options.outputBitsPerSample != 8 && options.outputBitsPerSample != 16)
        return ErrorCode::InvalidFormat;
    if (!std::isfinite(options.exposure) || !std::isfinite(options.brightness) ||
        options.brightness <= 0 || std::abs(options.exposure) > 20) return ErrorCode::InvalidFormat;
    if (!options.captureSharpeningConfig.isValid()) return ErrorCode::InvalidFormat;
    if (options.x3fMode != X3fMode::Legacy && options.x3fMode != X3fMode::Normal) return ErrorCode::InvalidFormat;
    const auto* cameraProfile = options.hdrCameraProfile;
    if (cameraProfile && (!options.outputLinear || !supportsHDRCameraProfile(*cameraProfile)))
        return ErrorCode::InvalidFormat;
    const auto* inputProfile = options.inputProfile;
    if (inputProfile) {
        if (cameraProfile || options.processingVersion < 4 || !supportsCameraInputProfile(*inputProfile, nullptr))
            return ErrorCode::InvalidFormat;
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::processX3fSource(const RAWProcessOptions& options, ImageData& output) {
    if (!x3fProcessor_) x3fProcessor_ = std::make_unique<X3fProcessor>();
    const auto result = x3fProcessor_->process(filepath_, cameraModel_, rawProcessor_->imgdata.sizes.flip, options, output);
    lastError_ = x3fProcessor_->error();
    if (result != ErrorCode::Success) return result;
    displayReferred_ = true;
    lastAppliedWbValid_ = false;
    baselineExposureEV_ = previewExposureEV_ = 0;
    outputSpace_ = options.outputLinear && options.outputAdobe ? ColorSpace::AdobeRGB :
        (options.outputLinear && options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
    lensReport_ = {};
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::resolveProcessWhiteBalance(
    const RAWProcessOptions& options,
    const HDRCameraProfile* cameraProfile,
    const CameraInputProfile* inputProfile,
    DcrawWhiteBalanceMode& whiteBalance,
    float multipliers[4]
) const {
    const bool customWB = options.useCustomWhiteBalance || options.useTemperatureWhiteBalance;
    const bool cameraWB = options.useCameraWhiteBalance && !customWB && !options.useAutoWhiteBalance;
    const bool autoWB = options.useAutoWhiteBalance && !customWB;
    whiteBalance = customWB ? DcrawWhiteBalanceMode::Custom
        : (autoWB ? DcrawWhiteBalanceMode::Auto
        : (cameraWB ? DcrawWhiteBalanceMode::Camera : DcrawWhiteBalanceMode::None));
    std::copy_n(options.customWhiteBalance, 4, multipliers);
    if (options.useTemperatureWhiteBalance) {
        if (inputProfile) {
            if (!computeInputProfileWhiteBalance(*inputProfile, options.temperature, options.tint, multipliers))
                return ErrorCode::InvalidFormat;
        } else if (rawProcessor_->imgdata.idata.colors == 1) {
            multipliers[0] = multipliers[1] = multipliers[2] = multipliers[3] = 1.0f;
        } else if (rawProcessor_->imgdata.idata.colors == 4) {
            if (!std::isfinite(options.temperature) || !std::isfinite(options.tint) ||
                options.temperature < 2000.0f || options.temperature > 50000.0f ||
                std::abs(options.tint) > 150.0f) {
                return ErrorCode::InvalidFormat;
            }
            whiteBalance = DcrawWhiteBalanceMode::Camera;
        } else if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, multipliers,
            cameraProfile ? &cameraProfile->xyzToCamera : nullptr)) {
            return ErrorCode::InvalidFormat;
        }
    }
    return ErrorCode::Success;
}

bool RAWProcessor::Impl::validateBayerOverride(
    const RAWProcessOptions& options,
    const RAWBayerSource& metadata,
    bool metadataReady,
    bool autoWB
) {
    const auto* replacement = options.bayerOverride;
    if (!replacement) return true;
    return metadataReady && !options.halfSize && options.rawNoiseReduction == 0 && !autoWB &&
        std::isfinite(replacement->blend) && replacement->blend >= 0.0f && replacement->blend <= 1.0f &&
        replacement->width == metadata.width && replacement->height == metadata.height &&
        replacement->normalizedMosaic.size() == size_t(metadata.width) * metadata.height &&
        (replacement->cameraCorrection.empty() || replacement->cameraCorrection.size() == replacement->normalizedMosaic.size()) &&
        std::all_of(replacement->normalizedMosaic.begin(), replacement->normalizedMosaic.end(),
            [](float x) { return std::isfinite(x); }) &&
        std::all_of(replacement->cameraCorrection.begin(), replacement->cameraCorrection.end(),
            [](const RGB& p) { return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b); });
}

ErrorCode RAWProcessor::Impl::admitDemosaicMemory(
    const RAWProcessOptions& options,
    bool effectiveHalfSize,
    bool fullResSingleDemosaic
) const {
    const int baseW = fullIWidth_ > 0 ? fullIWidth_ : rawProcessor_->imgdata.sizes.iwidth;
    const int baseH = fullIHeight_ > 0 ? fullIHeight_ : rawProcessor_->imgdata.sizes.iheight;
    if (baseW > 0 && baseH > 0) {
        const bool halfBuffer = effectiveHalfSize && !fullResSingleDemosaic;
        const uint64_t decW = halfBuffer ? (static_cast<uint64_t>(baseW) + 1u) / 2u : static_cast<uint64_t>(baseW);
        const uint64_t decH = halfBuffer ? (static_cast<uint64_t>(baseH) + 1u) / 2u : static_cast<uint64_t>(baseH);
        try {
            admitSdrMemory(estimateDemosaicAdmissionBytes(options, decW, decH, effectiveHalfSize, fullResSingleDemosaic));
        } catch (const hdr::Error&) {
            return ErrorCode::OutOfMemory;
        }
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::resolveProcessCameraMatrix(
    const RAWProcessOptions& options,
    int channels,
    float green,
    const HDRCameraProfile* cameraProfile,
    const CameraInputProfile* inputProfile,
    const RAWBayerOverride* replacement,
    float profileMatrix[3][4],
    const float (*&cameraMatrix)[4],
    std::optional<ResolvedInputTransform>& resolvedInput
) {
    auto& data = rawProcessor_->imgdata;
    lastDemosaicMatrixValid_ = (channels == 3);
    if (lastDemosaicMatrixValid_) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                lastDemosaicRgbCam_[r][c] = data.color.rgb_cam[r][c];
            }
            lastDemosaicWbUsed_[r] = data.color.pre_mul[r] / green;
        }
    }
    lastCalibrationValid_ = lastDemosaicMatrixValid_ && whiteBalance_ && whiteBalance_->available();
    if (lastCalibrationValid_) {
        lastRgbCam_ = lastDemosaicRgbCam_;
        lastWbUsed_ = lastDemosaicWbUsed_;
    }

    cameraMatrix = data.color.rgb_cam;
    if (cameraProfile) {
        for (int row = 0; row < 3; ++row)
            std::copy(cameraProfile->balancedToSrgb[row].begin(), cameraProfile->balancedToSrgb[row].end(), profileMatrix[row]);
        cameraMatrix = profileMatrix;
    } else if (inputProfile) {
        if (channels != 3 || !std::isfinite(data.color.pre_mul[0]) || !std::isfinite(data.color.pre_mul[2]) ||
            data.color.pre_mul[0] <= 0.0f || data.color.pre_mul[2] <= 0.0f) {
            return ErrorCode::InvalidFormat;
        }
        const std::array<double, 3> cameraNeutral{
            static_cast<double>(green) / static_cast<double>(data.color.pre_mul[0]),
            1.0,
            static_cast<double>(green) / static_cast<double>(data.color.pre_mul[2])};
        resolvedInput = resolveInputTransform(*inputProfile, cameraNeutral, options.inputProfileOptions);
        if (!resolvedInput) return ErrorCode::InvalidFormat;
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                profileMatrix[row][col] = static_cast<float>(resolvedInput->cameraBalancedToLinearSrgb[row * 3 + col]);
            }
        }
        cameraMatrix = profileMatrix;
        lastInputProfile_.applied = true;
        lastInputProfile_.usedForwardMatrix = resolvedInput->usedForwardMatrix;
        lastInputProfile_.appliedHueSatMap = !resolvedInput->hueSatMap.entries.empty();
        lastInputProfile_.appliedLookTable = !resolvedInput->lookTable.entries.empty();
        lastInputProfile_.appliedToneCurve = resolvedInput->applyToneCurve;
        lastInputProfile_.resolvedTemperatureK = resolvedInput->temperatureK;
        lastInputProfile_.weight1 = resolvedInput->weight1;
    }
    snapshotLastAppliedColor(data, channels, green,
        cameraProfile != nullptr || resolvedInput.has_value() || replacement != nullptr);
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::applyProcessCaptureSharpening(
    bool sharpen,
    const RAWProcessOptions& options,
    uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    const float (*cameraMatrix)[4],
    float scale,
    const CaptureClipMask& clipMask,
    PostDemosaicCaptureCache* cacheEntry
) {
    if (!sharpen) return ErrorCode::Success;
    const CaptureSharpeningConfig& config = options.captureSharpeningConfig;
    float cameraToRgb[3][4]{};
    for (int dst = 0; dst < 3; ++dst)
        for (int c = 0; c < 3; ++c) cameraToRgb[dst][c] = cameraMatrix[dst][c] * scale;

    lastCaptureSharpening_.pixelPitchUm = resolvedPixelPitchUm_;
    lastCaptureSharpening_.aperture = exifAperture_;

    noise_model::LumaNoiseFit noise{};
    if (cacheEntry && cacheEntry->valid && cacheEntry->hasNoiseFit) {
        noise = cacheEntry->noiseFit;
    } else {
        noise = estimateCaptureSharpeningNoise(image, width, height, cameraToRgb);
        if (cacheEntry && cacheEntry->valid) {
            cacheEntry->noiseFit = noise;
            cacheEntry->hasNoiseFit = true;
        }
    }

    CaptureSharpeningParams params;
    CaptureSharpeningStats stats;
    if (config.radiusMode == CaptureSharpeningRadiusMode::Auto) {
        CaptureSharpeningPsfEstimate estimate{};
        if (cacheEntry && cacheEntry->valid && cacheEntry->hasPsfEstimate) {
            estimate = cacheEntry->psfEstimate;
        } else {
            const CaptureSharpeningExifHint exifHint{exifAperture_, resolvedPixelPitchUm_, xTransSource_};
            estimate = estimateCaptureSharpeningPsf(
                image, width, height, cameraToRgb, &clipMask, noise, exifHint);
            if (cacheEntry && cacheEntry->valid) {
                cacheEntry->psfEstimate = estimate;
                cacheEntry->hasPsfEstimate = true;
            }
        }
        lastCaptureSharpening_.estimatedAutoSigma = estimate.sigma;
        lastCaptureSharpening_.diffractionSigma = estimate.diffractionSigma;
        lastCaptureSharpening_.imageSigma = estimate.imageSigma;
        lastCaptureSharpening_.autoSource = estimate.source;
        params = resolveCaptureSharpeningParams(config, &estimate);
    } else {
        params = resolveCaptureSharpeningParams(config, nullptr);
    }
    std::vector<uint16_t> uncachedBackup;
    const uint16_t* cleanPacked = (cacheEntry && cacheEntry->valid && cacheEntry->packedRgb16.size() == size_t(width) * size_t(height) * 3u) ? cacheEntry->packedRgb16.data() : nullptr;
    CaptureSharpeningGpuFn gpuFn = options.captureSharpeningGpuFn;
    if (!cleanPacked && gpuFn && !options.captureSharpeningForceGpu && params.iterations > 0 && !(cleanPacked = tryPackCaptureFallback(image, width, height, uncachedBackup))) gpuFn = nullptr;
    const ErrorCode sharpened = applyCaptureSharpening(
        image, width, height, channels, cameraToRgb, &clipMask, params, &stats, &noise,
        gpuFn, options.captureSharpeningGpuContext, options.captureSharpeningForceGpu, cleanPacked);
    if (sharpened != ErrorCode::Success) { if (lastError_.empty()) lastError_ = "capture_sharpening_failed (code=" + std::to_string(static_cast<int>(sharpened)) + ")"; return sharpened; }
    lastCaptureSharpening_.applied = stats.applied;
    lastCaptureSharpening_.noiseTiles = stats.noiseTiles;
    lastCaptureSharpening_.clippedPixels = stats.clippedPixels;
    lastCaptureSharpening_.meanMask = stats.meanMask;
    if (stats.applied) {
        lastCaptureSharpening_.appliedSigma = params.sigma;
        lastCaptureSharpening_.cornerBoost = params.cornerBoost;
        lastCaptureSharpening_.iterations = params.iterations;
    }
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::renderProcessedOutput(
    const RAWProcessOptions& options,
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    int flip,
    const float (*cameraMatrix)[4],
    float scale,
    float gain,
    const CameraCorrection& correction,
    const RAWBayerOverride* replacement,
    const std::optional<ResolvedInputTransform>& resolvedInput,
    ImageData& output
) {
    const int outW = (flip & 4) ? height : width;
    const int outH = (flip & 4) ? width : height;
    try {
        admitSdrMemory(sdrFrameBytes(static_cast<uint64_t>(outW), static_cast<uint64_t>(outH), sizeof(RGB)));
    } catch (const hdr::Error&) {
        return ErrorCode::OutOfMemory;
    }
    output.width = outW;
    output.height = outH;
    output.pixels.resize(static_cast<size_t>(output.width) * output.height);
    ColorSpace target = options.outputAdobe ? ColorSpace::AdobeRGB :
        (options.outputAces ? ColorSpace::ACES2065_1 : ColorSpace::sRGB);
    const auto matrix = ColorConverter::getConversionMatrix(ColorSpace::sRGB, target);
    outputSpace_ = options.outputLinear ? target : ColorSpace::sRGB;
    const bool useNonLinearInput = resolvedInput.has_value() && resolvedInput->hasNonLinearStages();
    const bool applyFileGains = correction.hasFileGains();
    std::atomic<uint64_t> outOfProPhotoTotal{0};
    parallelRowRanges(output.height, output.width, [&](int firstRow, int lastRow) {
        std::vector<float> coordinates;
        if (correction.hasGeometry()) coordinates.resize(static_cast<size_t>(output.width) * 6);
        uint64_t localOutOfProPhoto = 0;
        for (int y = firstRow; y < lastRow; ++y) {
            if (correction.hasGeometry()) {
                if (flip & 4) correction.map((flip & 1) ? width - 1 - y : y, 0, 1, height, coordinates.data());
                else correction.map(0, (flip & 2) ? height - 1 - y : y, width, 1, coordinates.data());
            }
            for (int x = 0; x < output.width; ++x) {
                int row = y, col = x;
                if (flip & 4) std::swap(row, col);
                if (flip & 2) row = height - 1 - row;
                if (flip & 1) col = width - 1 - col;
                const int mappedIndex = (flip & 4) ? row : col;
                const float* coordPtr = coordinates.empty() ? nullptr : coordinates.data() + mappedIndex * 6;
                RGB rgb{};
                if (useNonLinearInput) {
                    const RGB balancedCam = sampleBalancedCameraRGB(image, width, height, channels, scale,
                        correction, replacement, applyFileGains, row, col, coordPtr);
                    rgb = resolvedInput->applyPixel(balancedCam, &localOutOfProPhoto);
                } else {
                    rgb = sampleProcessedRGB(image, width, height, channels, cameraMatrix, scale,
                        correction, replacement, applyFileGains, row, col, coordPtr);
                }
                rgb = RGB(rgb.r * gain, rgb.g * gain, rgb.b * gain);
                RGB pixel = ColorConverter::applyMatrix(rgb, matrix);
                if (!options.outputLinear) {
                    pixel = RGB(neutralDisplay(rgb.r), neutralDisplay(rgb.g), neutralDisplay(rgb.b));
                    if (options.outputBitsPerSample == 8) {
                        pixel.r = std::round(pixel.r * 255) / 255;
                        pixel.g = std::round(pixel.g * 255) / 255;
                        pixel.b = std::round(pixel.b * 255) / 255;
                    }
                }
                output.at(x, y) = pixel;
            }
        }
        if (localOutOfProPhoto > 0) outOfProPhotoTotal.fetch_add(localOutOfProPhoto, std::memory_order_relaxed);
    });
    lastInputProfile_.outOfProPhotoPixels = outOfProPhotoTotal.load(std::memory_order_relaxed);
    if (!unpackNotice_.empty()) lastError_ = unpackNotice_;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::process(const RAWProcessOptions& options, ImageData& output) {
    RawCancellationScope cancellationScope(*rawProcessor_);
    output = {};
    const bool sharpenRequested = options.captureSharpening && options.captureSharpeningConfig.enabled;
    lastCaptureSharpening_ = {};
    lastCaptureSharpening_.requested = sharpenRequested;
    lastDualDemosaic_ = {};
    lastDualDemosaic_.requested = options.bayerDemosaic == BayerDemosaicMethod::DualAAHDVNG;
    lastXTransDemosaic_ = {};
    lastXTransDemosaic_.requested = options.xTransDemosaic == XTransDemosaicMethod::AlignedFreqLslc;
    lastInputProfile_ = {};
    lastInputProfile_.requested = options.inputProfile != nullptr;

    const ErrorCode validationStatus = validateProcessOptions(options);
    if (validationStatus != ErrorCode::Success) return validationStatus;

    displayReferred_ = false;
    lastError_.clear();
    const bool x3fSignature = options.x3fMode == X3fMode::Normal && hasX3fSignature(filepath_);
    if (options.inputProfile && x3fSignature) return ErrorCode::InvalidFormat;
    if (options.x3fMode == X3fMode::Normal && !x3fSignature &&
        (rawProcessor_->imgdata.idata.is_foveon || hasX3fExtension(filepath_))) {
        lastError_ = "The X3F source does not contain a valid FOVb header";
        return ErrorCode::InvalidFormat;
    }
    if (x3fSignature) return processX3fSource(options, output);

    const auto* cameraProfile = options.hdrCameraProfile;
    const auto* inputProfile = options.inputProfile;
    DcrawWhiteBalanceMode wbMode = DcrawWhiteBalanceMode::None;
    std::array<float, 4> multipliers{};
    const ErrorCode wbStatus = resolveProcessWhiteBalance(
        options, cameraProfile, inputProfile, wbMode, multipliers.data());
    if (wbStatus != ErrorCode::Success) return wbStatus;

    const auto* replacement = options.bayerOverride;
    const bool overrideMetadataReady = bayerMetadataReady_ || cfaMetadataReady_;
    const auto& overrideMetadata = bayerMetadataReady_ ? bayerMetadata_ : cfaMetadata_;
    if (!validateBayerOverride(options, overrideMetadata, overrideMetadataReady, wbMode == DcrawWhiteBalanceMode::Auto)) {
        return ErrorCode::InvalidFormat;
    }

    const bool fastViewportOnly = detail::viewportFastDemosaicEnabled();
    const bool effectiveHalfSize = options.halfSize && options.rawNoiseReduction == 0;
    const bool fastViewportAhd = effectiveHalfSize && fastViewportOnly &&
        bayerSource_ && !fujiRotate_ && !replacement && rawProcessor_->imgdata.idata.colors == 3;
    const bool actualHalfSize = effectiveHalfSize && !fastViewportOnly;
    const bool sharpenSource = sharpenRequested && !actualHalfSize && !replacement &&
        detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_);
    const PostDemosaicCaptureKey exactCacheKey = makePostDemosaicCaptureKey(options, wbMode, multipliers, actualHalfSize, false);
    const PostDemosaicCaptureKey cacheKey = makePostDemosaicCaptureKey(options, wbMode, multipliers, actualHalfSize, fastViewportAhd);

    if (!actualHalfSize && !replacement && captureCache_.valid) {
        if (captureCache_.key == exactCacheKey) {
            detail::markViewportFastDemosaicApplied(false);
            return processFromCaptureCache(options, sharpenSource, output);
        }
        if (fastViewportAhd && captureCache_.key == cacheKey) {
            detail::markViewportFastDemosaicApplied(true);
            return processFromCaptureCache(options, sharpenSource, output);
        }
    }

    if (captureCache_.valid && !(captureCache_.key == cacheKey)) {
        captureCache_.reset();
    }
    const ErrorCode memoryStatus = admitDemosaicMemory(options, actualHalfSize, fastViewportAhd);
    if (memoryStatus != ErrorCode::Success) return memoryStatus;

    int width = 0, height = 0, channels = 0;
    float green = 0.0f;
    DcrawProcessRequest dcrawRequest;
    dcrawRequest.whiteBalance = wbMode;
    dcrawRequest.multipliers = multipliers;
    dcrawRequest.halfSize = actualHalfSize;
    dcrawRequest.fastAhdDemosaic = fastViewportAhd;
    dcrawRequest.rawNoiseReduction = options.rawNoiseReduction;
    dcrawRequest.replacement = replacement;
    dcrawRequest.cameraProfile = cameraProfile;
    ErrorCode runResult = ErrorCode::ProcessingError;
    {
        detail::DcrawInterruptionGuard dcrawGuard;
        runResult = runDcrawProcess(options, dcrawRequest, width, height, channels, green);
        dcrawGuard.markCompleted();
    }
    if (runResult != ErrorCode::Success) { reportXTransDemosaic(options); return runResult; }
    detail::markViewportFastDemosaicApplied(fastViewportAhd);

    struct ImageGuard {
        LibRaw* raw;
        ~ImageGuard() { raw->free_image(); }
    } imageGuard{rawProcessor_.get()};
    reportDualDemosaic();
    reportXTransDemosaic(options);
    const int flip = rawProcessor_->imgdata.sizes.flip;
    // 非方形像素会在 LibRaw 末尾被拉伸，图像与原始样本不再一一对应，按范围外处理。
    const bool geometryMatchesSensor = channels == 3 &&
        width == rawProcessor_->imgdata.sizes.iwidth && height == rawProcessor_->imgdata.sizes.iheight;
    const bool canCache = options.processingVersion >= 4 && options.keepDemosaicCache && !actualHalfSize && !replacement &&
        supportsCaptureSharpeningSource_ && geometryMatchesSensor;
    CaptureClipMask clipMask;
    const bool clipReady = (sharpenSource || canCache) && geometryMatchesSensor &&
        detail::buildSensorClipMask(rawProcessor_->imgdata, width, height, clipMask);
    const bool sharpen = sharpenSource && clipReady;
    lastCaptureSharpening_.eligible = sharpen;
    const float scale = 1.0f / (65535.0f * green);

    float profileMatrix[3][4]{};
    const float (*cameraMatrix)[4] = nullptr;
    std::optional<ResolvedInputTransform> resolvedInput;
    const ErrorCode matrixStatus = resolveProcessCameraMatrix(
        options, channels, green, cameraProfile, inputProfile, replacement,
        profileMatrix, cameraMatrix, resolvedInput);
    if (matrixStatus != ErrorCode::Success) return matrixStatus;

    checkProcessingCancellation();
    if (canCache && clipReady) {
        tryPopulateCaptureCache(cacheKey, rawProcessor_->imgdata.image, width, height, channels, flip,
            green, cameraMatrix, resolvedInput, clipMask);
    }
    const auto correction = cameraCorrection(options, width, height, channels, lastDemosaicWbUsed_);
    lensReport_ = correction.report();
    previewExposureEV_ = 0;
    baselineExposureEV_ = measureBaselineEV(rawProcessor_->imgdata.image, width, height, channels, cameraMatrix, scale,
        correction, replacement, options, &previewExposureEV_);
    const float gain = std::exp2(baselineExposureEV_ + options.exposure) * options.brightness;
    if (!std::isfinite(gain) || gain <= 0) return ErrorCode::InvalidFormat;

    checkProcessingCancellation();
    const ErrorCode sharpenStatus = applyProcessCaptureSharpening(
        sharpen, options, rawProcessor_->imgdata.image, width, height, channels, cameraMatrix, scale,
        clipMask, captureCache_.valid ? &captureCache_ : nullptr);
    if (sharpenStatus != ErrorCode::Success) return sharpenStatus;

    checkProcessingCancellation();
    return renderProcessedOutput(
        options, rawProcessor_->imgdata.image, width, height, channels, flip, cameraMatrix, scale, gain,
        correction, replacement, resolvedInput, output);
}

bool RAWProcessor::Impl::validCameraToSrgb(const float matrix[3][3]) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            if (!std::isfinite(matrix[r][c])) return false;
    const float det = matrix[0][0] * (matrix[1][1] * matrix[2][2] - matrix[1][2] * matrix[2][1])
                    - matrix[0][1] * (matrix[1][0] * matrix[2][2] - matrix[1][2] * matrix[2][0])
                    + matrix[0][2] * (matrix[1][0] * matrix[2][1] - matrix[1][1] * matrix[2][0]);
    return std::isfinite(det) && std::abs(det) >= 1e-10f;
}

RGB RAWProcessor::Impl::sampleBalancedCameraRGB(
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    float scale,
    const CameraCorrection& correction,
    const RAWBayerOverride* replacement,
    bool applyFileGains,
    int row,
    int col,
    const float* coordinates
) {
    const auto& raw = image[static_cast<size_t>(row) * width + col];
    float camera[3] = {};
    std::array<float, 3> gains = correction.lensGains(col, row, coordinates);
    const int count = std::min(channels, 3);
    for (int c = 0; c < count; ++c) {
        const float sample = coordinates ? sampleCameraChannel(&image[0][0], width, height, c,
            coordinates[c * 2], coordinates[c * 2 + 1]) : static_cast<float>(raw[c]);
        camera[c] = sample * gains[c] * scale;
    }
    if (applyFileGains) {
        gains = correction.fileGains(col, row, coordinates, {camera[0], camera[1], camera[2]}, 1);
        for (int c = 0; c < count; ++c) camera[c] *= gains[c];
    }
    const float bayerBlend = replacement ? std::clamp(replacement->blend, 0.0f, 1.0f) : 0.0f;
    if (replacement && !replacement->cameraCorrection.empty() && bayerBlend > 0.0f) {
        const auto& value = replacement->cameraCorrection[size_t(row) * width + col];
        for (int c = 0; c < 3; ++c) {
            float delta = coordinates ? sampleCameraCorrection(replacement->cameraCorrection, width, height, c,
                coordinates[c * 2], coordinates[c * 2 + 1]) : (c == 0 ? value.r : (c == 1 ? value.g : value.b));
            if (bayerBlend < 1.0f) delta *= bayerBlend;
            camera[c] += delta * gains[c];
        }
    }
    return RGB(camera[0], camera[1], camera[2]);
}

RGB RAWProcessor::Impl::sampleProcessedRGB(
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    const float (*cameraMatrix)[4],
    float scale,
    const CameraCorrection& correction,
    const RAWBayerOverride* replacement,
    bool applyFileGains,
    int row,
    int col,
    const float* coordinates
) {
    const auto& raw = image[static_cast<size_t>(row) * width + col];
    float rgb[3] = {};
    float camera[4]{};
    std::array<float, 3> gains = correction.lensGains(col, row, coordinates);
    const int count = std::min(channels, 4);
    for (int c = 0; c < count; ++c) {
        const int mapped = c == 3 ? 1 : c;
        camera[c] = coordinates ? sampleCameraChannel(&image[0][0], width, height, c,
            coordinates[mapped * 2], coordinates[mapped * 2 + 1]) : static_cast<float>(raw[c]);
        camera[c] *= gains[mapped];
    }
    if (applyFileGains) {
        gains = correction.fileGains(col, row, coordinates, {camera[0], camera[1], camera[2]}, scale);
        for (int c = 0; c < count; ++c) camera[c] *= gains[c == 3 ? 1 : c];
    }
    if (channels == 1) {
        const float mono = camera[0] * scale;
        return RGB(mono, mono, mono);
    }
    for (int dst = 0; dst < 3; ++dst)
        for (int c = 0; c < count; ++c)
            rgb[dst] += cameraMatrix[dst][c] * camera[c] * scale;
    const float bayerBlend = replacement ? std::clamp(replacement->blend, 0.0f, 1.0f) : 0.0f;
    if (replacement && !replacement->cameraCorrection.empty() && bayerBlend > 0.0f) {
        const auto& value = replacement->cameraCorrection[size_t(row) * width + col];
        for (int c = 0; c < 3; ++c) {
            float delta = coordinates ? sampleCameraCorrection(replacement->cameraCorrection, width, height, c,
                coordinates[c * 2], coordinates[c * 2 + 1]) : c == 0 ? value.r : c == 1 ? value.g : value.b;
            if (bayerBlend < 1.0f) delta *= bayerBlend;
            if (delta != 0)
                for (int dst = 0; dst < 3; ++dst)
                    rgb[dst] += cameraMatrix[dst][c] * delta * gains[c];
        }
    }
    return RGB(rgb[0], rgb[1], rgb[2]);
}

ErrorCode RAWProcessor::Impl::runDcrawProcess(
    const RAWProcessOptions& options,
    const DcrawProcessRequest& request,
    int& outWidth,
    int& outHeight,
    int& outChannels,
    float& outGreen
) {
    const bool cameraWB = (request.whiteBalance == DcrawWhiteBalanceMode::Camera);
    const bool autoWB = (request.whiteBalance == DcrawWhiteBalanceMode::Auto);
    const bool customWB = (request.whiteBalance == DcrawWhiteBalanceMode::Custom);
    auto& params = rawProcessor_->imgdata.params;
    // half_size skips the LibRaw interpolation stage that runs FBDD.
    params.half_size = request.halfSize && request.rawNoiseReduction == 0 ? 1 : 0;
    params.fbdd_noiserd = request.rawNoiseReduction;
    const ErrorCode identificationResult = ensureIdentificationMode(cameraWB, autoWB);
    if (identificationResult != ErrorCode::Success) return identificationResult;
    params.user_qual = request.fastAhdDemosaic
        ? 3
        : detail::libRawBayerQuality(bayerSource_, fujiRotate_, options.bayerDemosaic);
    params.use_camera_matrix = 3;
    if (rawProcessor_->imgdata.idata.colors == 1) {
        params.use_camera_wb = 0;
        params.use_auto_wb = 0;
        params.user_mul[0] = params.user_mul[1] = params.user_mul[2] = params.user_mul[3] = 1.0f;
    } else {
        params.use_camera_wb = cameraWB ? 1 : 0;
        params.use_auto_wb = autoWB ? 1 : 0;
        for (int c = 0; c < 4; ++c) {
            const float value = c == 3 && request.multipliers[c] == 0 ? request.multipliers[1] : request.multipliers[c];
            if (customWB && (!std::isfinite(value) || value <= 0))
                return ErrorCode::InvalidFormat;
            params.user_mul[c] = customWB ? value : 0;
        }
    }
    params.output_color = 0;
    params.output_bps = 16;
    params.no_auto_bright = 1;
    params.no_auto_scale = 0;
    params.adjust_maximum_thr = 0;
    params.highlight = 2;
    params.gamm[0] = params.gamm[1] = 1;
    params.bright = 1;
    params.exp_correc = 0;
    lastDualRun_ = {};
    lastXTransRun_ = {};
    const bool dual = !request.halfSize && !request.fastAhdDemosaic && dualDemosaicApplies(options.bayerDemosaic);
    const bool originalMosaic = !(request.replacement && std::clamp(request.replacement->blend, 0.0f, 1.0f) > 0.0f);
    const DualNoiseKey dualKey = dualNoiseKey();
    DualDemosaicRun dualRun;
    if (dual && originalMosaic) useCachedDualNoise(dualKey, dualRun);
    XTransDemosaicRun xTransRun;
    bool enableXTrans = false;
    // 在 BayerOverrideScope 覆盖 raw_image 之前从原始未改采样估计并缓存径向色差，确保白平衡/AI/裁切绝不影响曲线。
    prepareXTransDemosaicRun(options, params.half_size != 0, request.fastAhdDemosaic, xTransRun, enableXTrans);
    if (request.replacement) xTransRun.replacementBlend = std::clamp(request.replacement->blend, 0.0f, 1.0f);
    BayerOverrideScope overrideScope(*rawProcessor_, bayerMetadataReady_ ? bayerMetadata_ : cfaMetadata_, request.replacement);
    DualDemosaicScope dualScope(*rawProcessor_, dual ? &dualRun : nullptr);
    XTransDemosaicScope xTransScope(*rawProcessor_, enableXTrans ? &xTransRun : nullptr);
    recordDemosaicExecution();
    const int processed = rawProcessor_->dcraw_process();
    lastDualRun_ = dualRun;
    lastXTransRun_ = xTransRun;
    if (processed == LIBRAW_SUCCESS && dualRun.estimated && originalMosaic) rememberDualNoise(dualKey, dualRun.params);
    if (processed != LIBRAW_SUCCESS) {
        // Fatal LibRaw processing errors may recycle unpacked data internally.
        // Require a fresh load rather than advertising a reusable source.
        std::string detail = formatLibRawStageError("dcraw_process", processed, *rawProcessor_, filepath_);
        invalidateState();
        if (processed == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        lastError_ = std::move(detail);
        if (processed == LIBRAW_UNSUFFICIENT_MEMORY || processed == LIBRAW_MEMPOOL_OVERFLOW)
            return ErrorCode::OutOfMemory;
        return ErrorCode::ProcessingError;
    }
    auto& data = rawProcessor_->imgdata;
    const int channels = data.idata.colors;
    if ((channels != 1 && channels != 3 && channels != 4) || (request.cameraProfile && channels != 3)) {
        rawProcessor_->free_image();
        return ErrorCode::InvalidFormat;
    }
    if (!data.image || !data.color.maximum) {
        lastError_ = !data.image ? "dcraw_process: null output image" : "dcraw_process: zero color.maximum";
        rawProcessor_->free_image();
        return ErrorCode::ProcessingError;
    }
    // Bayer half-size keeps the active crop in width/height while image is
    // allocated with iwidth/iheight. Fuji rotation and pixel-aspect stretch
    // instead replace width/height with the postprocess geometry.
    const bool postprocessGeometry = fujiRotate_ ||
        (std::isfinite(data.sizes.pixel_aspect) && data.sizes.pixel_aspect > 0 &&
         std::abs(data.sizes.pixel_aspect - 1.0) > .005);
    const int width = postprocessGeometry ? data.sizes.width : data.sizes.iwidth;
    const int height = postprocessGeometry ? data.sizes.height : data.sizes.iheight;
    if (request.replacement && (width != request.replacement->width || height != request.replacement->height)) {
        rawProcessor_->free_image();
        return ErrorCode::InvalidFormat;
    }
    if (width <= 0 || height <= 0) {
        lastError_ = "dcraw_process: invalid output dimensions";
        rawProcessor_->free_image();
        return ErrorCode::ProcessingError;
    }
    const float green = channels == 1
        ? ((std::isfinite(data.color.pre_mul[0]) && data.color.pre_mul[0] > 0.0f) ? data.color.pre_mul[0] : 1.0f)
        : data.color.pre_mul[1];
    if (!std::isfinite(green) || green <= 0) {
        lastError_ = "dcraw_process: non-finite or non-positive green pre_mul";
        rawProcessor_->free_image();
        return ErrorCode::ProcessingError;
    }
    outWidth = width;
    outHeight = height;
    outChannels = channels;
    outGreen = green;
    return ErrorCode::Success;
}

void RAWProcessor::Impl::snapshotLastAppliedColor(const libraw_data_t& data, int channels, float green, bool customOverride) {
    lastAppliedWbValid_ = false;
    cameraToSrgbValid_ = false;
    if (channels != 3 || customOverride || displayReferred_ || data.color.as_shot_wb_applied) return;
    float m[3][3]{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            m[r][c] = data.color.rgb_cam[r][c];
    if (!validCameraToSrgb(m)) return;
    for (int c = 0; c < 3; ++c) {
        if (!std::isfinite(data.color.pre_mul[c]) || data.color.pre_mul[c] <= 0) return;
    }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            cameraToSrgb_[r][c] = m[r][c];
    cameraToSrgbValid_ = true;
    lastAppliedWbMul_ = {data.color.pre_mul[0] / green, 1.0f, data.color.pre_mul[2] / green};
    lastAppliedWbValid_ = true;
}

}
