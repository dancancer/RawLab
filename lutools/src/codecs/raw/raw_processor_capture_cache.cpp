#include "codecs/raw/raw_processor_internal.h"
#include "base/cpu_executor.h"
#include "base/parallel_pixels.h"
#include "platform/sdr_memory_admission.h"
#include "sony2fuji/dcp_compiler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace sony2fuji {
namespace {

constexpr uint64_t kMaxPostDemosaicCachePixels = 64ull * 1000ull * 1000ull;
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__ANDROID__)
constexpr uint64_t kMaxMobilePostDemosaicCacheBytes = 64ull * 1024ull * 1024ull;
#endif

float canonicalFloat(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

} // namespace

namespace detail {
bool buildSensorClipMask(const libraw_data_t& data, int width, int height, CaptureClipMask& mask) {
    const auto& sizes = data.sizes;
    const uint16_t* raw = data.rawdata.raw_image;
    const SensorSaturation saturated(data);
    if (!raw || !saturated.valid() || width <= 0 || height <= 0 || sizes.raw_pitch % sizeof(uint16_t) ||
        sizes.raw_pitch / sizeof(uint16_t) < sizes.raw_width ||
        uint64_t(sizes.left_margin) + uint64_t(width) > sizes.raw_width ||
        uint64_t(sizes.top_margin) + uint64_t(height) > sizes.raw_height)
        return false;
    const size_t pitch = sizes.raw_pitch / sizeof(uint16_t);
    mask.reset(width, height);
    auto* target = &mask;
    CpuExecutor::parallelForRanges(size_t(height), 16, [&](size_t first, size_t last) {
        for (size_t y = first; y < last; ++y) {
            for (int dy = -1; dy <= 1; ++dy) {
                const long row = long(y) + dy;
                if (row < 0 || row >= height) continue;
                const uint16_t* samples = raw + (size_t(row) + sizes.top_margin) * pitch + sizes.left_margin;
                for (int x = 0; x < width; ++x) {
                    if (!saturated(samples[x], int(row), x)) continue;
                    for (int xx = std::max(0, x - 1); xx <= std::min(width - 1, x + 1); ++xx) target->set(xx, int(y));
                }
            }
        }
    });
    return true;
}
} // namespace detail

bool PostDemosaicCaptureKey::operator==(const PostDemosaicCaptureKey& other) const noexcept {
    if (bayerDemosaic != other.bayerDemosaic ||
        xTransDemosaic != other.xTransDemosaic ||
        halfSize != other.halfSize ||
        fastAhdDemosaic != other.fastAhdDemosaic ||
        rawNoiseReduction != other.rawNoiseReduction ||
        wbMode != other.wbMode ||
        x3fMode != other.x3fMode ||
        legacySonyCrop != other.legacySonyCrop ||
        hasHdrCameraProfile != other.hasHdrCameraProfile ||
        hasInputProfile != other.hasInputProfile) {
        return false;
    }
    if (std::memcmp(multipliers.data(), other.multipliers.data(), sizeof(multipliers)) != 0) {
        return false;
    }
    if (hasHdrCameraProfile) {
        if (hdrProfileModel != other.hdrProfileModel ||
            std::memcmp(hdrXyzToCamera.data(), other.hdrXyzToCamera.data(), sizeof(hdrXyzToCamera)) != 0 ||
            std::memcmp(hdrBalancedToSrgb.data(), other.hdrBalancedToSrgb.data(), sizeof(hdrBalancedToSrgb)) != 0) {
            return false;
        }
    }
    if (hasInputProfile) {
        if (inputProfileSha256 != other.inputProfileSha256 ||
            inputProfileOptions.hueSatMap != other.inputProfileOptions.hueSatMap ||
            inputProfileOptions.lookTable != other.inputProfileOptions.lookTable ||
            inputProfileOptions.toneCurve != other.inputProfileOptions.toneCurve) {
            return false;
        }
    }
    return true;
}

void PostDemosaicCaptureCache::reset() noexcept {
    valid = false;
    key = {};
    width = 0;
    height = 0;
    channels = 0;
    flip = 0;
    green = 1.0f;
    std::memset(cameraMatrix, 0, sizeof(cameraMatrix));
    resolvedInput.reset();
    std::vector<uint16_t>().swap(packedRgb16);
    clipMask = {};
    hasNoiseFit = false;
    noiseFit = {};
    hasPsfEstimate = false;
    psfEstimate = {};
    dualDemosaicReport = {};
    xTransDemosaicReport = {};
    inputProfileReport = {};
    demosaicMatrixValid = false;
    demosaicRgbCam = {};
    demosaicWbUsed = {1.0f, 1.0f, 1.0f};
    calibrationValid = false;
    rgbCam = {};
    wbUsed = {1.0f, 1.0f, 1.0f};
    cameraToSrgbValid = false;
    cameraToSrgb = {};
    appliedWbValid = false;
    appliedWbMul = {1.0f, 1.0f, 1.0f};
}

void RAWProcessor::Impl::releaseCaptureSharpeningCache() noexcept {
    captureCache_.reset();
}

bool RAWProcessor::Impl::hasWarmCaptureSharpeningCache() const noexcept {
    return captureCache_.valid && !captureCache_.packedRgb16.empty();
}

PostDemosaicCaptureKey RAWProcessor::Impl::makePostDemosaicCaptureKey(
    const RAWProcessOptions& options,
    DcrawWhiteBalanceMode wbMode,
    const std::array<float, 4>& multipliers,
    bool effectiveHalfSize,
    bool fastAhdDemosaic
) const {
    PostDemosaicCaptureKey key;
    key.bayerDemosaic = options.bayerDemosaic;
    key.xTransDemosaic = options.xTransDemosaic;
    key.halfSize = effectiveHalfSize;
    key.fastAhdDemosaic = fastAhdDemosaic;
    key.rawNoiseReduction = options.rawNoiseReduction;
    key.wbMode = static_cast<int>(wbMode);
    if (wbMode == DcrawWhiteBalanceMode::Custom) {
        for (int c = 0; c < 4; ++c) {
            const float v = (c == 3 && multipliers[c] == 0.0f) ? multipliers[1] : multipliers[c];
            key.multipliers[c] = canonicalFloat(v);
        }
    }
    key.x3fMode = options.x3fMode;
    key.legacySonyCrop = legacySonyCrop_;
    if (options.hdrCameraProfile) {
        key.hasHdrCameraProfile = true;
        key.hdrProfileModel = options.hdrCameraProfile->cameraModel;
        for (size_t r = 0; r < key.hdrXyzToCamera.size(); ++r) {
            for (size_t c = 0; c < key.hdrXyzToCamera[r].size(); ++c) {
                const double v = options.hdrCameraProfile->xyzToCamera[r][c];
                key.hdrXyzToCamera[r][c] = (v == 0.0) ? 0.0 : v;
            }
        }
        for (size_t r = 0; r < key.hdrBalancedToSrgb.size(); ++r) {
            for (size_t c = 0; c < key.hdrBalancedToSrgb[r].size(); ++c) {
                key.hdrBalancedToSrgb[r][c] = canonicalFloat(options.hdrCameraProfile->balancedToSrgb[r][c]);
            }
        }
    }
    if (options.inputProfile) {
        key.hasInputProfile = true;
        key.inputProfileSha256 = options.inputProfile->sha256;
        key.inputProfileOptions = options.inputProfileOptions;
    }
    return key;
}

void RAWProcessor::Impl::tryPopulateCaptureCache(
    const PostDemosaicCaptureKey& key,
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    int flip,
    float green,
    const float (*cameraMatrix)[4],
    const std::optional<ResolvedInputTransform>& resolvedInput,
    const CaptureClipMask& clipMask
) {
    captureCache_.reset();
    if (!image || !cameraMatrix || width <= 0 || height <= 0 || channels != 3 || !supportsCaptureSharpeningSource_) {
        return;
    }
    if (lastXTransDemosaic_.fallbackReason == XTransFallbackReason::OutOfMemory ||
        lastXTransDemosaic_.fallbackReason == XTransFallbackReason::InternalError) {
        return;
    }
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixels == 0 || pixels > kMaxPostDemosaicCachePixels) {
        return;
    }
    const uint64_t packedBytes = sdrFrameBytes(static_cast<uint64_t>(width), static_cast<uint64_t>(height),
                                               3u * sizeof(uint16_t));
    const uint64_t clipBytes = static_cast<uint64_t>(clipMask.bits.size());
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__ANDROID__)
    if (packedBytes + clipBytes > kMaxMobilePostDemosaicCacheBytes) {
        return;
    }
#endif
    try {
        admitSdrMemory(packedBytes + clipBytes);
    } catch (const hdr::Error&) {
        return;
    }

    try {
        captureCache_.packedRgb16.resize(static_cast<size_t>(pixels) * 3u);
    } catch (const std::bad_alloc&) {
        captureCache_.reset();
        return;
    }
    uint16_t* dstAll = captureCache_.packedRgb16.data();
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const uint16_t (*srcRow)[4] = image + static_cast<size_t>(y) * static_cast<size_t>(width);
            uint16_t* dstRow = dstAll + static_cast<size_t>(y) * static_cast<size_t>(width) * 3u;
            for (int x = 0; x < width; ++x) {
                const size_t base = static_cast<size_t>(x) * 3u;
                dstRow[base + 0u] = srcRow[x][0];
                dstRow[base + 1u] = srcRow[x][1];
                dstRow[base + 2u] = srcRow[x][2];
            }
        }
    });

    captureCache_.key = key;
    captureCache_.width = width;
    captureCache_.height = height;
    captureCache_.channels = channels;
    captureCache_.flip = flip;
    captureCache_.green = green;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) {
            captureCache_.cameraMatrix[r][c] = cameraMatrix[r][c];
        }
    }
    captureCache_.resolvedInput = resolvedInput;
    captureCache_.clipMask = clipMask;
    captureCache_.dualDemosaicReport = lastDualDemosaic_;
    captureCache_.xTransDemosaicReport = lastXTransDemosaic_;
    captureCache_.inputProfileReport = lastInputProfile_;
    captureCache_.demosaicMatrixValid = lastDemosaicMatrixValid_;
    captureCache_.demosaicRgbCam = lastDemosaicRgbCam_;
    captureCache_.demosaicWbUsed = lastDemosaicWbUsed_;
    captureCache_.calibrationValid = lastCalibrationValid_;
    captureCache_.rgbCam = lastRgbCam_;
    captureCache_.wbUsed = lastWbUsed_;
    captureCache_.cameraToSrgbValid = cameraToSrgbValid_;
    captureCache_.cameraToSrgb = cameraToSrgb_;
    captureCache_.appliedWbValid = lastAppliedWbValid_;
    captureCache_.appliedWbMul = lastAppliedWbMul_;
    captureCache_.valid = true;
}

ErrorCode RAWProcessor::Impl::unpackCaptureCacheToWorking(
    std::unique_ptr<uint16_t[][4]>& outWorking
) const {
    if (!captureCache_.valid || captureCache_.width <= 0 || captureCache_.height <= 0) {
        return ErrorCode::ProcessingError;
    }
    const int width = captureCache_.width;
    const int height = captureCache_.height;
    const uint64_t bytes = sdrFrameBytes(static_cast<uint64_t>(width), static_cast<uint64_t>(height),
                                         4u * sizeof(uint16_t));
    try {
        admitSdrMemory(bytes);
    } catch (const hdr::Error&) {
        return ErrorCode::OutOfMemory;
    }
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    try {
        outWorking.reset(new uint16_t[pixels][4]);
    } catch (const std::bad_alloc&) {
        return ErrorCode::OutOfMemory;
    }
    const uint16_t* srcAll = captureCache_.packedRgb16.data();
    uint16_t (*dstAll)[4] = outWorking.get();
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const uint16_t* srcRow = srcAll + static_cast<size_t>(y) * static_cast<size_t>(width) * 3u;
            uint16_t (*dstRow)[4] = dstAll + static_cast<size_t>(y) * static_cast<size_t>(width);
            for (int x = 0; x < width; ++x) {
                const size_t base = static_cast<size_t>(x) * 3u;
                dstRow[x][0] = srcRow[base + 0u];
                dstRow[x][1] = srcRow[base + 1u];
                dstRow[x][2] = srcRow[base + 2u];
                dstRow[x][3] = 0;
            }
        }
    });
    return ErrorCode::Success;
}

void RAWProcessor::Impl::restoreCachedProcessMetadata() {
    lastDualDemosaic_ = captureCache_.dualDemosaicReport;
    lastXTransDemosaic_ = captureCache_.xTransDemosaicReport;
    lastInputProfile_ = captureCache_.inputProfileReport;
    lastDemosaicMatrixValid_ = captureCache_.demosaicMatrixValid;
    lastDemosaicRgbCam_ = captureCache_.demosaicRgbCam;
    lastDemosaicWbUsed_ = captureCache_.demosaicWbUsed;
    lastCalibrationValid_ = captureCache_.calibrationValid;
    lastRgbCam_ = captureCache_.rgbCam;
    lastWbUsed_ = captureCache_.wbUsed;
    cameraToSrgbValid_ = captureCache_.cameraToSrgbValid;
    cameraToSrgb_ = captureCache_.cameraToSrgb;
    lastAppliedWbValid_ = captureCache_.appliedWbValid;
    lastAppliedWbMul_ = captureCache_.appliedWbMul;
}

ErrorCode RAWProcessor::Impl::processFromCaptureCache(
    const RAWProcessOptions& options,
    bool sharpenSource,
    ImageData& output
) {
    checkProcessingCancellation();
    std::unique_ptr<uint16_t[][4]> working;
    const ErrorCode unpackStatus = unpackCaptureCacheToWorking(working);
    if (unpackStatus != ErrorCode::Success) { if (unpackStatus == ErrorCode::ProcessingError && lastError_.empty()) lastError_ = "capture_cache_invalid"; return unpackStatus; }
    restoreCachedProcessMetadata();
    const int width = captureCache_.width;
    const int height = captureCache_.height;
    const int channels = captureCache_.channels;
    const int flip = captureCache_.flip;
    const float scale = 1.0f / (65535.0f * captureCache_.green);
    const bool sharpen = sharpenSource && channels == 3 && !captureCache_.clipMask.bits.empty();
    lastCaptureSharpening_.eligible = sharpen;
    checkProcessingCancellation();
    const auto correction = cameraCorrection(options, width, height, channels, lastDemosaicWbUsed_);
    lensReport_ = correction.report();
    previewExposureEV_ = 0;
    baselineExposureEV_ = measureBaselineEV(working.get(), width, height, channels, captureCache_.cameraMatrix,
        scale, correction, nullptr, options, &previewExposureEV_);
    const float gain = std::exp2(baselineExposureEV_ + options.exposure) * options.brightness;
    if (!std::isfinite(gain) || gain <= 0) return ErrorCode::InvalidFormat;
    checkProcessingCancellation();
    const ErrorCode sharpenStatus = applyProcessCaptureSharpening(
        sharpen, options, working.get(), width, height, channels, captureCache_.cameraMatrix,
        scale, captureCache_.clipMask, &captureCache_);
    if (sharpenStatus != ErrorCode::Success) return sharpenStatus;
    checkProcessingCancellation();
    return renderProcessedOutput(
        options, working.get(), width, height, channels, flip, captureCache_.cameraMatrix,
        scale, gain, correction, nullptr, captureCache_.resolvedInput, output);
}

} // namespace sony2fuji
