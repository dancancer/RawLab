#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "codecs/raw/raw_focal_length.h"
#include "sony2fuji/pixel_limits.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <string_view>

namespace sony2fuji {

namespace {
float libRawFormatCropFactor(unsigned format, unsigned makerIndex) noexcept {
    switch (format) {
    case LIBRAW_FORMAT_FF: return 1.0f;
    case LIBRAW_FORMAT_APSC: return makerIndex == LIBRAW_CAMERAMAKER_Canon ? 1.6f : 1.5f;
    case LIBRAW_FORMAT_APSH: return 1.3f;
    case LIBRAW_FORMAT_1INCH: return 2.7f;
    case LIBRAW_FORMAT_1div2p3INCH: return 5.6f;
    case LIBRAW_FORMAT_1div1p7INCH: return 4.6f;
    case LIBRAW_FORMAT_FT: return 2.0f;
    case LIBRAW_FORMAT_CROP645: return 0.79f;
    case LIBRAW_FORMAT_LeicaS: return 0.8f;
    case LIBRAW_FORMAT_SigmaAPSC: return 1.7f;
    case LIBRAW_FORMAT_SigmaMerrill: return 1.5f;
    case LIBRAW_FORMAT_SigmaAPSH: return 1.35f;
    default: return 0.0f;
    }
}

float resolveRawPixelPitchUm(const libraw_data_t& data, const FocalPlaneExif& fp) noexcept {
    const double diagPx = std::hypot(double(data.sizes.width), double(data.sizes.height));
    float crop = libRawFormatCropFactor(data.lens.makernotes.CameraFormat, data.idata.maker_index);
    if (crop <= 0.0f && std::isfinite(data.other.focal_len) && data.other.focal_len > 0.0f) {
        const float f35 = resolveRawFocalLength35mm(data);
        const float ratio = f35 / data.other.focal_len;
        if (std::isfinite(ratio) && ratio >= 0.5f && ratio <= 12.0f) crop = ratio;
    }
    const float cropPitch = (crop > 0.0f && diagPx > 64.0) ? float((43270.0 / double(crop)) / diagPx) : 0.0f;
    const bool cropValid = std::isfinite(cropPitch) && cropPitch >= 0.8f && cropPitch <= 15.0f;
    const double unitUm = fp.unit == 2 ? 25400.0 : fp.unit == 3 ? 10000.0 : fp.unit == 4 ? 1000.0 : fp.unit == 5 ? 1.0 : 0.0;
    if (unitUm > 0.0 && fp.xRes > 0.0) {
        const double res = fp.yRes > 0.0 ? 0.5 * (fp.xRes + fp.yRes) : fp.xRes;
        const float fpPitch = float(unitUm / res);
        const double widthMm = double(data.sizes.width) * double(fpPitch) / 1000.0;
        const bool fpPlausible = std::isfinite(fpPitch) && fpPitch >= 0.8f && fpPitch <= 15.0f &&
            widthMm >= 3.0 && widthMm <= 70.0;
        // Reject embedded-JPEG preview FocalPlaneXResolution (e.g., Fujifilm RAF) that disagrees with sensor format.
        if (fpPlausible && (!cropValid || (fpPitch >= 0.80f * cropPitch && fpPitch <= 1.25f * cropPitch))) {
            return fpPitch;
        }
    }
    return cropValid ? cropPitch : 0.0f;
}
}

void captureFocalPlaneExif(void* context, int tag, int type, int len, unsigned int ord, void* ifpRaw, INT64) {
    auto* out = static_cast<FocalPlaneExif*>(context);
    auto* ifp = static_cast<LibRaw_abstract_datastream*>(ifpRaw);
    if (!out || !ifp || len < 1) return;
    const bool isExifIfd = (tag >= 0 && tag <= 0xFFFF);
    const bool isTiffIfd = ((tag >> 20) > 0 && (tag & 0xF0000) == 0);
    if (!isExifIfd && !isTiffIfd) return;
    const int baseTag = tag & 0xFFFF;
    if (baseTag != 0xA20E && baseTag != 0xA20F && baseTag != 0xA210 &&
        baseTag != 0x920E && baseTag != 0x920F && baseTag != 0x9210) return;
    if (out->fromExifIfd && !isExifIfd) return;
    if (isExifIfd && !out->fromExifIfd) { *out = {}; out->fromExifIfd = true; }
    const bool little = (ord == 0x4949u);
    auto u16 = [little](const uint8_t* p) -> uint16_t {
        return little ? uint16_t(p[0] | (uint16_t(p[1]) << 8)) : uint16_t((uint16_t(p[0]) << 8) | p[1]);
    };
    auto u32 = [little](const uint8_t* p) -> uint32_t {
        return little ? (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24))
                      : ((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]));
    };
    if (baseTag == 0xA210 || baseTag == 0x9210) {
        uint8_t b[4]{};
        if (type == 3 && ifp->read(b, 2, 1) == 1) out->unit = u16(b);
        else if (type == 4 && ifp->read(b, 4, 1) == 1) out->unit = uint16_t(u32(b));
        return;
    }
    uint8_t b[8]{};
    double val = 0.0;
    if (type == 5 && ifp->read(b, 8, 1) == 1) {
        const uint32_t num = u32(b), den = u32(b + 4);
        if (den != 0) val = double(num) / double(den);
    } else if (type == 10 && ifp->read(b, 8, 1) == 1) {
        const int32_t num = int32_t(u32(b)), den = int32_t(u32(b + 4));
        if (den != 0 && num > 0) val = double(num) / double(den);
    }
    if (val > 0.0 && std::isfinite(val)) {
        if (baseTag == 0xA20E || baseTag == 0x920E) out->xRes = val;
        else out->yRes = val;
    }
}

float resolveRawFocalLength35mm(const libraw_data_t& data) noexcept {
    const auto usable = [](float v) { return std::isfinite(v) && v > 0.0f; };
    const float exif35mm = static_cast<float>(data.lens.FocalLengthIn35mmFormat);
    if (usable(exif35mm)) return exif35mm;
    if (usable(data.lens.makernotes.FocalLengthIn35mmFormat)) return data.lens.makernotes.FocalLengthIn35mmFormat;
    if (!usable(data.other.focal_len)) return 0.0f;
    const float crop = libRawFormatCropFactor(data.lens.makernotes.CameraFormat, data.idata.maker_index);
    return crop > 0.0f ? data.other.focal_len * crop : 0.0f;
}

LensMetadata lensMetadata(const LibRaw& processor, bool sdkStage3) {
    const auto& data = processor.imgdata;
    LensMetadata metadata;
    metadata.cameraMake = data.idata.make;
    metadata.cameraModel = data.idata.model;
    metadata.lensMake = data.lens.LensMake;
    metadata.lensModel = data.lens.Lens[0] ? data.lens.Lens : data.lens.makernotes.Lens;
    metadata.focalLength = data.other.focal_len;
    metadata.aperture = data.other.aperture;
    if (metadata.focalLength > 0 && data.lens.FocalLengthIn35mmFormat > 0)
        metadata.cropFactor = data.lens.FocalLengthIn35mmFormat / metadata.focalLength;
    metadata.embeddedGeometry = sdkStage3;
    return metadata;
}

ErrorCode RAWProcessor::Impl::loadFile(const std::string& filepath, X3fMode mode, bool inspectOnly) {
    RawCancellationScope cancellation(*rawProcessor_);
    invalidateState();
    if (filepath.empty()) return ErrorCode::FileNotFound;
    if (mode != X3fMode::Legacy && mode != X3fMode::Normal) return ErrorCode::InvalidFormat;

    filepath_ = filepath;
    auto& params = rawProcessor_->imgdata.params;
    params.use_camera_matrix = 3;
    params.use_camera_wb = 1;
    params.use_auto_wb = 0;
    params.half_size = 0;
    const bool metadataOnly = inspectOnly || (mode == X3fMode::Normal && hasX3fSignature(filepath));
    const int ret = openAndUnpack(true, false, !metadataOnly);
    if (ret != LIBRAW_SUCCESS) {
        const char* reason = libraw_strerror(ret);
        std::cerr << "无法打开 RAW 文件: " << (reason ? reason : "unknown error") << std::endl;
        std::string detail = unpackFailureDetail_.empty()
            ? formatLibRawStageError("raw_open", ret, *rawProcessor_, filepath_) : std::move(unpackFailureDetail_);
        invalidateState();
        if (ret == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        lastError_ = std::move(detail);
        return decodeError(ret);
    }

    sourceReady_ = true; lastError_ = unpackNotice_;
    identificationCameraWB_ = true;
    identificationAutoWB_ = false;
    snapshotCalibration();
    if (metadataOnly && !inspectOnly) rawProcessor_->recycle_datastream();
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::inspectFile(const std::string& filepath) {
    const auto status = loadFile(filepath, X3fMode::Legacy, true);
    if (status != ErrorCode::Success) return status;
    rawProcessor_->adjust_to_raw_inset_crop(3);
    snapshotCalibration(); lastError_ = unpackNotice_;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::inspectCameraHDR(
    const std::string& filepath, int& width, int& height, uint64_t& sensorPixels
) {
    if (hasX3fSignature(filepath)) { invalidateState(); return ErrorCode::InvalidFormat; }
    const auto status = loadFile(filepath, X3fMode::Legacy, true);
    if (status != ErrorCode::Success) return status;
    auto& data = rawProcessor_->imgdata;
    const auto headerSizes = data.sizes;
    const auto rawSizes = data.rawdata.sizes;
    rawProcessor_->adjust_to_raw_inset_crop(3);
    const auto cropped = data.sizes;
    data.sizes = headerSizes;
    data.rawdata.sizes = rawSizes;
    const bool xTrans = data.idata.colors == 3 && data.idata.filters == 9;
    const auto* decoder = rawProcessor_->unpack_function_name();
    sensorPixels = uint64_t(data.sizes.raw_width) * data.sizes.raw_height;
    if ((!bayerSource_ && !xTrans) || !decoder ||
        isJxlDngPlaceholder(*rawProcessor_) ||
        fujiRotate_ || !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
        cropped.width < 2 || cropped.height < 2 || !sensorPixels || sensorPixels > kMaxSourcePixels ||
        uint64_t(cropped.width) * cropped.height > sensorPixels)
        return ErrorCode::InvalidFormat;
    const bool transpose = (data.sizes.flip & 4) != 0;
    width = transpose ? cropped.height : cropped.width;
    height = transpose ? cropped.width : cropped.height;
    inspectedCameraHDRWidth_ = width;
    inspectedCameraHDRHeight_ = height;
    cameraHDRInspected_ = true;
    return ErrorCode::Success;
}

RAWProcessor::Impl::ProfileCompatibilitySnapshot
RAWProcessor::Impl::buildProfileCompatibilitySnapshot(const libraw_data_t& data) {
    ProfileCompatibilitySnapshot snap;
    snap.valid = true;
    if (data.idata.colors != 3 || data.idata.filters == 0 || data.idata.is_foveon) {
        snap.sourceError = CameraInputProfileError::UnsupportedSource;
        return snap;
    }
    if (data.idata.dng_version) {
        // LibRaw exposes two individual calibrations. DNG 1.6 can carry a third.
        if (data.idata.dng_version >= 0x01060000) {
            snap.sourceError = CameraInputProfileError::DngVersionTooNew;
            return snap;
        }
        const auto& levels = data.color.dng_levels;
        // LibRaw copies these values from the IFD without its parsedfields bits.
        if (!std::all_of(levels.analogbalance, levels.analogbalance + 3, [](float value) { return value == 1; })) {
            snap.sourceError = CameraInputProfileError::NonIdentityDngCalibration;
            return snap;
        }
        for (const auto& color : data.color.dng_color) {
            bool empty = true, identity = true;
            for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
                const float coefficient = color.calibration[row][col];
                empty &= coefficient == 0;
                identity &= coefficient == (row == col ? 1 : 0);
            }
            if (!empty && !identity) {
                snap.sourceError = CameraInputProfileError::NonIdentityDngCalibration;
                return snap;
            }
        }
    }
    snap.sourceError = CameraInputProfileError::None;
    snap.canonicalModel = data.idata.dng_version ? data.color.UniqueCameraModel
        : std::string(data.idata.normalized_make) + ' ' + data.idata.normalized_model;
    return snap;
}

bool RAWProcessor::Impl::checkCameraProfileCompatibility(
    const ProfileCompatibilitySnapshot& snap,
    std::string_view profileModel,
    CameraInputProfileError& reason
) {
    if (!snap.valid) {
        reason = CameraInputProfileError::UnsupportedSource;
        return false;
    }
    if (snap.sourceError != CameraInputProfileError::None) {
        reason = snap.sourceError;
        return false;
    }
    if (!cameraProfileMatchesModel(snap.canonicalModel, profileModel)) {
        reason = CameraInputProfileError::CameraModelMismatch;
        return false;
    }
    reason = CameraInputProfileError::None;
    return true;
}

bool RAWProcessor::Impl::supportsHDRCameraProfile(const HDRCameraProfile& profile) const {
    if (!cameraHDRInspected_) return false;
    CameraInputProfileError unused = CameraInputProfileError::None;
    return checkCameraProfileCompatibility(profileSourceSnapshot_, profile.cameraModel, unused);
}

bool RAWProcessor::Impl::supportsCameraInputProfile(
    const CameraInputProfile& profile,
    CameraInputProfileError* reason
) const {
    CameraInputProfileError localReason = CameraInputProfileError::None;
    if (!sourceReady_ || sdkStage3_ || profile.calibrations.empty()) {
        localReason = CameraInputProfileError::UnsupportedSource;
        if (reason) *reason = localReason;
        return false;
    }
    const bool ok = checkCameraProfileCompatibility(
        profileSourceSnapshot_, profile.uniqueCameraModel, localReason);
    if (reason) *reason = localReason;
    return ok;
}

ErrorCode RAWProcessor::Impl::unpackInspectedCameraHDR() {
    if (!cameraHDRInspected_ || sourceUnpacked_) return ErrorCode::InvalidFormat;
    RawCancellationScope cancellation(*rawProcessor_);
    // Capture dng_version BEFORE unpackPixels(): fatal LibRaw unpack errors call recycle()
    // internally, which clears imgdata.idata.dng_version to 0.
    const bool isDng = rawProcessor_->imgdata.idata.dng_version != 0;
    const bool canRetryWithDngSdk = isDngSdkEnabled() && !usedDngSdk_ && isDng;
    int result = unpackPixels(!canRetryWithDngSdk);
    if (result != LIBRAW_SUCCESS && canRetryWithDngSdk && isRetryableDngUnpackError(result)) {
        recordDngSdkUnpackRetry();
        result = retryUnpackWithDngSdk(identificationCameraWB_, identificationAutoWB_);
    }
    if (result != LIBRAW_SUCCESS) {
        invalidateState();
        if (result == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        return decodeError(result);
    }
    if (usedDngSdk_) {
        rememberFileNeedsDngSdk(filepath_);
        const auto& data = rawProcessor_->imgdata;
        const bool bayer = data.idata.colors == 3 && data.idata.filters > 1000 && !data.idata.is_foveon;
        const bool xTrans = data.idata.colors == 3 && data.idata.filters == 9 && !data.idata.is_foveon;
        const bool transpose = (data.sizes.flip & 4) != 0;
        const int unpackedW = transpose ? data.sizes.height : data.sizes.width;
        const int unpackedH = transpose ? data.sizes.width : data.sizes.height;
        const uint64_t unpackedSensorPixels = uint64_t(data.sizes.raw_width) * data.sizes.raw_height;
        if (sdkStage3_ || (!bayer && !xTrans) ||
            data.rawdata.ioparams.fuji_width != 0 ||
            !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
            unpackedW != inspectedCameraHDRWidth_ || unpackedH != inspectedCameraHDRHeight_ ||
            !unpackedSensorPixels || unpackedSensorPixels > kMaxSourcePixels) {
            invalidateState();
            return ErrorCode::InvalidFormat;
        }
    }
    snapshotCalibration(); lastError_ = unpackNotice_;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    output = {};
    if (!sourceReady_ || !bayerMetadataReady_ || options.useAutoWhiteBalance ||
        !rawProcessor_->imgdata.rawdata.raw_image) return ErrorCode::InvalidFormat;
    output = bayerMetadata_;
    if (options.useTemperatureWhiteBalance) {
        if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, output.whiteBalance.data())) {
            output = {}; return ErrorCode::InvalidFormat;
        }
    } else if (options.useCustomWhiteBalance) {
        std::copy_n(options.customWhiteBalance, 4, output.whiteBalance.begin());
    } else if (!options.useCameraWhiteBalance) {
        output.whiteBalance = bayerDaylightWB_;
    }
    if (output.whiteBalance[3] == 0) output.whiteBalance[3] = output.whiteBalance[1];
    if (!std::all_of(output.whiteBalance.begin(), output.whiteBalance.end(), [](float x) { return std::isfinite(x) && x > 0; })) {
        output = {}; return ErrorCode::InvalidFormat;
    }
    output.pixels.resize(size_t(output.width) * output.height);
    const auto& data = rawProcessor_->imgdata;
    const size_t pitch = data.sizes.raw_pitch / sizeof(uint16_t);
    for (int y = 0; y < output.height; ++y)
        std::copy_n(data.rawdata.raw_image + (size_t(y) + data.sizes.top_margin) * pitch + data.sizes.left_margin,
                    output.width, output.pixels.data() + size_t(y) * output.width);
    return ErrorCode::Success;
}

bool RAWProcessor::Impl::getBayerMetadata(RAWBayerSource& output) const {
    output = sourceReady_ && bayerMetadataReady_ ? bayerMetadata_ : RAWBayerSource{};
    return sourceReady_ && bayerMetadataReady_;
}

ErrorCode RAWProcessor::Impl::readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output) {
    if (bayerMetadataReady_) return readBayerSource(options, output);
    output = {};
    if (!sourceReady_ || !cfaMetadataReady_ || options.useAutoWhiteBalance ||
        !rawProcessor_->imgdata.rawdata.raw_image) return ErrorCode::InvalidFormat;
    output = cfaMetadata_;
    if (options.useTemperatureWhiteBalance) {
        if (!whiteBalance_ || !whiteBalance_->multipliers(options.temperature, options.tint, output.whiteBalance.data())) {
            output = {}; return ErrorCode::InvalidFormat;
        }
    } else if (options.useCustomWhiteBalance) {
        std::copy_n(options.customWhiteBalance, 4, output.whiteBalance.begin());
    } else if (!options.useCameraWhiteBalance) {
        output.whiteBalance = cfaDaylightWB_;
    }
    if (output.whiteBalance[3] == 0) output.whiteBalance[3] = output.whiteBalance[1];
    if (!std::all_of(output.whiteBalance.begin(), output.whiteBalance.end(), [](float x) { return std::isfinite(x) && x > 0; })) {
        output = {}; return ErrorCode::InvalidFormat;
    }
    output.pixels.resize(size_t(output.width) * output.height);
    const auto& data = rawProcessor_->imgdata;
    const size_t pitch = data.sizes.raw_pitch / sizeof(uint16_t);
    for (int y = 0; y < output.height; ++y)
        std::copy_n(data.rawdata.raw_image + (size_t(y) + data.sizes.top_margin) * pitch + data.sizes.left_margin,
                    output.width, output.pixels.data() + size_t(y) * output.width);
    return ErrorCode::Success;
}

bool RAWProcessor::Impl::getCfaMetadata(RAWBayerSource& output) const {
    if (sourceReady_ && bayerMetadataReady_) { output = bayerMetadata_; return true; }
    output = sourceReady_ && cfaMetadataReady_ ? cfaMetadata_ : RAWBayerSource{};
    return sourceReady_ && cfaMetadataReady_;
}

int RAWProcessor::Impl::retryUnpackWithDngSdk(bool cameraWB, bool autoWB) {
    rawProcessor_->recycle();
    unpackFailureDetail_.clear(); unpackNotice_.clear();
    RawOpenOptions retryOpts;
    retryOpts.useCameraMatrix = true;
    retryOpts.setWhiteBalanceFlags = true;
    retryOpts.cameraWB = cameraWB;
    retryOpts.autoWB = autoWB;
    retryOpts.forceDngSdk = true;
    RawOpenResult retryInfo;
    FocalPlaneExifScope exifScope(*rawProcessor_, focalPlaneExif_);
    const int sdkOpenResult = openRawFile(*rawProcessor_, filepath_, dngHost_, retryOpts, &retryInfo);
    usedDngSdk_ = retryInfo.usedDngSdk;
    if (sdkOpenResult != LIBRAW_SUCCESS) return sdkOpenResult;
    const int sdkUnpackResult = unpackPixels();
    if (sdkUnpackResult == LIBRAW_SUCCESS && usedDngSdk_) {
        rememberFileNeedsDngSdk(filepath_);
    }
    return sdkUnpackResult;
}

int RAWProcessor::Impl::openAndUnpack(bool cameraWB, bool autoWB, bool unpack) {
    // open_file replaces LibRaw's datastream ownership flag before opening.
    // Explicitly close the previous stream first (Windows otherwise leaks a
    // file handle on camera/custom WB mode switches).
    rawProcessor_->recycle();
    sourceUnpacked_ = false; unpackFailureDetail_.clear(); unpackNotice_.clear();
    dualNoise_.clear(); cachedXTransCaReady_ = false; cachedXTransCa_ = {};

    RawOpenOptions openOpts;
    openOpts.useCameraMatrix = true;
    openOpts.setWhiteBalanceFlags = true;
    openOpts.cameraWB = cameraWB;
    openOpts.autoWB = autoWB;
    RawOpenResult openInfo;
    FocalPlaneExifScope exifScope(*rawProcessor_, focalPlaneExif_);
    const int openResult = openRawFile(*rawProcessor_, filepath_, dngHost_, openOpts, &openInfo);
    sdkStage3_ = false;
    usedDngSdk_ = openInfo.usedDngSdk;
    if (openResult != LIBRAW_SUCCESS) return openResult;
    if (!unpack) return LIBRAW_SUCCESS;

    if (!usedDngSdk_ && isDngSdkEnabled() && isJxlDngPlaceholder(*rawProcessor_)) {
        // LibRaw 在 open_file 内根据 Stage2 决定 WB 校正，必须带正确标志重新识别。
        return retryUnpackWithDngSdk(cameraWB, autoWB);
    }

    // Capture dng_version BEFORE unpackPixels(): fatal LibRaw unpack errors call recycle()
    // internally, which zeroes imgdata.idata.dng_version.
    const bool isDng = rawProcessor_->imgdata.idata.dng_version != 0;
    const bool canRetryWithDngSdk = isDngSdkEnabled() && !usedDngSdk_ && isDng;
    const int ret = unpackPixels(!canRetryWithDngSdk);
    if (ret == LIBRAW_SUCCESS) {
        if (usedDngSdk_) rememberFileNeedsDngSdk(filepath_);
        return LIBRAW_SUCCESS;
    }
    if (canRetryWithDngSdk && isRetryableDngUnpackError(ret)) {
        recordDngSdkUnpackRetry();
        return retryUnpackWithDngSdk(cameraWB, autoWB);
    }
    return ret;
}

int RAWProcessor::Impl::unpackPixels(bool allowToleratedErrors) {
    const int unpackResult = rawProcessor_->unpack();
    if (unpackResult != LIBRAW_SUCCESS) { unpackFailureDetail_ = formatLibRawStageError("raw_unpack", unpackResult, *rawProcessor_, filepath_); return unpackResult; }
    sdkStage3_ = (rawProcessor_->imgdata.process_warnings & LIBRAW_WARN_DNG_STAGE3_APPLIED) != 0;
    // 还能改用 DNG SDK 重解时不放过任何坏点；其余情况允许极少量局部坏点并留说明，超过上限照旧拒绝。
    const int errCount = rawProcessor_->error_count();
    if (allowToleratedErrors ? exceedsToleratedRawErrorCount(errCount) : (errCount != 0)) { unpackFailureDetail_ = formatLibRawStageError("raw_unpack_error_count", LIBRAW_DATA_ERROR, *rawProcessor_, filepath_); return LIBRAW_DATA_ERROR; }
    if (errCount > 0) unpackNotice_ = formatLibRawToleratedErrorNotice(*rawProcessor_, errCount);
    rawProcessor_->adjust_to_raw_inset_crop(3);
    snapshotGainMap();
    sourceUnpacked_ = true;
    return LIBRAW_SUCCESS;
}

void RAWProcessor::Impl::snapshotCalibration() {
    const auto& data = rawProcessor_->imgdata;
    profileSourceSnapshot_ = buildProfileCompatibilitySnapshot(data);
    bayerSource_ = data.idata.colors == 3 && data.idata.filters > 1000 && !data.idata.is_foveon;
    xTransSource_ = data.idata.colors == 3 && data.idata.filters == 9 && !data.idata.is_foveon;
    monochromeSource_ = data.idata.colors == 1;
    width_ = data.sizes.width;
    height_ = data.sizes.height;
    fullIWidth_ = data.sizes.iwidth;
    fullIHeight_ = data.sizes.iheight;
    int channels = 0, bits = 0;
    rawProcessor_->get_mem_image_format(&nativeOutputSize_.first, &nativeOutputSize_.second, &channels, &bits);
    cameraMake_ = data.idata.make;
    cameraModel_ = data.idata.model;
    const float dngExposure = data.color.dng_levels.baseline_exposure;
    metadataExposureEV_ = std::isfinite(dngExposure) && std::abs(dngExposure) <= 8 ? dngExposure : 0;
    fujiRotate_ = data.rawdata.ioparams.fuji_width != 0;
    const bool isFoveon = data.idata.is_foveon != 0 || hasX3fSignature(filepath_);
    if (isFoveon) {
        cfaKind_ = RawCfaKind::Foveon;
    } else if (fujiRotate_) {
        cfaKind_ = RawCfaKind::SuperCcd;
    } else if (data.idata.colors == 4) {
        cfaKind_ = RawCfaKind::FourColor;
    } else if (!sdkStage3_ && bayerSource_) {
        cfaKind_ = RawCfaKind::Bayer;
    } else if (!sdkStage3_ && xTransSource_) {
        cfaKind_ = RawCfaKind::XTrans;
    } else if (data.idata.colors == 3 && (data.idata.filters == 0 || sdkStage3_)) {
        cfaKind_ = RawCfaKind::LinearRaw;
    } else {
        cfaKind_ = RawCfaKind::Other;
    }
    supportsDualDemosaicSource_ = !isFoveon && !sdkStage3_ &&
        detail::libRawBayerQuality(bayerSource_, fujiRotate_, BayerDemosaicMethod::DualAAHDVNG) == 12;
    const auto& sizes = data.sizes;
    const bool nonSquarePixel = std::isfinite(sizes.pixel_aspect) &&
        sizes.pixel_aspect > 0.0 && std::abs(sizes.pixel_aspect - 1.0) > 0.005;
    const bool clipMaskPossible = sourceUnpacked_ &&
        data.rawdata.raw_image != nullptr &&
        SensorSaturation(data).valid() &&
        sizes.width > 0 && sizes.height > 0 &&
        sizes.raw_pitch % sizeof(uint16_t) == 0 &&
        sizes.raw_pitch / sizeof(uint16_t) >= sizes.raw_width &&
        uint64_t(sizes.left_margin) + uint64_t(sizes.width) <= sizes.raw_width &&
        uint64_t(sizes.top_margin) + uint64_t(sizes.height) <= sizes.raw_height;
    supportsCaptureSharpeningSource_ = !isFoveon && !sdkStage3_ &&
        detail::captureSharpeningSource(bayerSource_, xTransSource_, fujiRotate_) &&
        !nonSquarePixel && clipMaskPossible;
    resolvedPixelPitchUm_ = resolveRawPixelPitchUm(data, focalPlaneExif_);
    exifAperture_ = (std::isfinite(data.other.aperture) && data.other.aperture >= 0.7f && data.other.aperture <= 64.0f)
        ? data.other.aperture : 0.0f;
    whiteBalance_ = std::make_unique<CameraWhiteBalance>(data);
    cameraColorMatrixValid_ = data.idata.colors == 3;
    const float xyz[3][3] = {
        {.4124564f,.3575761f,.1804375f},
        {.2126729f,.7151522f,.0721750f},
        {.0193339f,.1191920f,.9503041f}
    };
    for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
        cameraColorMatrix_[row][col] = 0;
        for (int k = 0; k < 3; ++k)
            cameraColorMatrix_[row][col] += xyz[row][k] * data.color.rgb_cam[k][col];
    }
    float camSrgb[3][3]{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            camSrgb[r][c] = data.color.rgb_cam[r][c];
    cameraToSrgbValid_ = data.idata.colors == 3 && validCameraToSrgb(camSrgb);
    if (cameraToSrgbValid_) {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                cameraToSrgb_[r][c] = camSrgb[r][c];
    }
    asShotWbValid_ = data.idata.colors == 3 && !data.color.as_shot_wb_applied &&
        std::isfinite(data.color.cam_mul[0]) && data.color.cam_mul[0] > 0 &&
        std::isfinite(data.color.cam_mul[1]) && data.color.cam_mul[1] > 0 &&
        std::isfinite(data.color.cam_mul[2]) && data.color.cam_mul[2] > 0;
    if (asShotWbValid_) {
        const float g = data.color.cam_mul[1];
        asShotWbMul_ = {data.color.cam_mul[0] / g, 1.0f, data.color.cam_mul[2] / g};
    }
    snapshotBayerMetadata();
    snapshotCfaMetadata();
}

void RAWProcessor::Impl::snapshotBayerMetadata() {
    bayerMetadataReady_ = false; bayerMetadata_ = {};
    const auto& data = rawProcessor_->imgdata;
    if (!bayerSource_ || sdkStage3_ || fujiRotate_ || !data.rawdata.raw_image ||
        !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
        width_ < 2 || height_ < 2 || uint64_t(width_) * height_ > kMaxSourcePixels ||
        data.sizes.raw_pitch % sizeof(uint16_t) || data.sizes.raw_pitch / sizeof(uint16_t) < data.sizes.raw_width ||
        uint64_t(data.sizes.left_margin) + width_ > data.sizes.raw_width ||
        uint64_t(data.sizes.top_margin) + height_ > data.sizes.raw_height) return;
    double spatialBlack = 0;
    if (data.color.cblack[4] || data.color.cblack[5]) {
        const uint64_t count = uint64_t(data.color.cblack[4]) * data.color.cblack[5];
        if (!count || count > 4096 || !std::all_of(data.color.cblack + 6, data.color.cblack + 6 + count,
                [&](unsigned value) { return value == data.color.cblack[6]; })) return;
        spatialBlack = data.color.cblack[6];
    }
    auto& source = bayerMetadata_;
    source.width = width_; source.height = height_; source.flip = data.sizes.flip;
    source.white = data.color.maximum; source.iso = data.other.iso_speed; source.shutterSeconds = data.other.shutter;
    source.cameraModel = data.idata.model; source.rawBits = data.color.raw_bps;
    source.sonyRawType = data.makernotes.sony.SonyRawFileType;
    for (int c = 0; c < 4; ++c) {
        source.pattern[c] = rawProcessor_->COLOR(c / 2, c % 2);
        source.black[c] = float(double(data.color.black) + data.color.cblack[c] + spatialBlack);
        if (!std::isfinite(source.black[c]) || source.black[c] < 0 || source.white <= source.black[c] || source.white > 65535) return;
        source.whiteBalance[c] = data.color.cam_mul[0] == 0 ? data.color.pre_mul[c] : data.color.cam_mul[c];
        bayerDaylightWB_[c] = data.color.pre_mul[c];
    }
    if (source.whiteBalance[3] == 0) source.whiteBalance[3] = source.whiteBalance[1];
    auto pattern = source.pattern; std::sort(pattern.begin(), pattern.end());
    if (pattern != std::array<int, 4>{0, 1, 2, 3}) return;
    for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
        source.cameraCalibration[row][col] = data.color.cam_xyz[row][col];
        source.cameraToSrgb[row][col] = data.color.rgb_cam[row][col];
    }
    bayerMetadataReady_ = true;
}

void RAWProcessor::Impl::snapshotCfaMetadata() {
    cfaMetadataReady_ = false; cfaMetadata_ = {};
    if (bayerMetadataReady_) {
        cfaMetadata_ = bayerMetadata_;
        cfaDaylightWB_ = bayerDaylightWB_;
        cfaMetadataReady_ = true;
        return;
    }
    const auto& data = rawProcessor_->imgdata;
    if (!xTransSource_ || sdkStage3_ || fujiRotate_ || !data.rawdata.raw_image ||
        !std::isfinite(data.sizes.pixel_aspect) || std::abs(data.sizes.pixel_aspect - 1) > .005 ||
        width_ < 6 || height_ < 6 || uint64_t(width_) * height_ > kMaxSourcePixels ||
        data.sizes.raw_pitch % sizeof(uint16_t) || data.sizes.raw_pitch / sizeof(uint16_t) < data.sizes.raw_width ||
        uint64_t(data.sizes.left_margin) + width_ > data.sizes.raw_width ||
        uint64_t(data.sizes.top_margin) + height_ > data.sizes.raw_height) return;
    double spatialBlack = 0;
    if (data.color.cblack[4] || data.color.cblack[5]) {
        const uint64_t count = uint64_t(data.color.cblack[4]) * data.color.cblack[5];
        if (!count || count > 4096 || !std::all_of(data.color.cblack + 6, data.color.cblack + 6 + count,
                [&](unsigned value) { return value == data.color.cblack[6]; })) return;
        spatialBlack = data.color.cblack[6];
    }
    auto& source = cfaMetadata_;
    source.width = width_; source.height = height_; source.flip = data.sizes.flip;
    source.cfaPeriod = 6;
    source.white = data.color.maximum; source.iso = data.other.iso_speed; source.shutterSeconds = data.other.shutter;
    source.cameraModel = data.idata.model; source.rawBits = data.color.raw_bps;
    source.sonyRawType = data.makernotes.sony.SonyRawFileType;
    std::array<int, 3> colorCounts{};
    for (int r = 0; r < 6; ++r) for (int c = 0; c < 6; ++c) {
        const int color = rawProcessor_->COLOR(r, c);
        if (color < 0 || color > 2) return;
        source.xtransPattern[r * 6 + c] = static_cast<uint8_t>(color);
        ++colorCounts[color];
    }
    if (colorCounts[0] == 0 || colorCounts[1] == 0 || colorCounts[2] == 0) return;
    for (int c = 0; c < 3; ++c) {
        source.black[c] = float(double(data.color.black) + data.color.cblack[c] + spatialBlack);
        if (!std::isfinite(source.black[c]) || source.black[c] < 0 || source.white <= source.black[c] || source.white > 65535) return;
        source.whiteBalance[c] = data.color.cam_mul[0] == 0 ? data.color.pre_mul[c] : data.color.cam_mul[c];
        cfaDaylightWB_[c] = data.color.pre_mul[c];
    }
    source.black[3] = source.black[1];
    source.whiteBalance[3] = source.whiteBalance[1];
    cfaDaylightWB_[3] = cfaDaylightWB_[1];
    for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
        source.cameraCalibration[row][col] = data.color.cam_xyz[row][col];
        source.cameraToSrgb[row][col] = data.color.rgb_cam[row][col];
    }
    cfaMetadataReady_ = true;
}

ErrorCode RAWProcessor::Impl::ensureIdentificationMode(bool cameraWB, bool autoWB) {
    // LibRaw only alters identification state on use_camera_wb for 4-color CatchLight metadata;
    // retain WB-mode re-identification for 4-color and JPEG XL SDK paths, while 3-color RAWs
    // reuse their unpacked mosaic directly across Camera/Auto/Custom/Temperature WB switches.
    const bool needsWbReidentify = (rawProcessor_->imgdata.idata.colors == 4 && cameraWB != identificationCameraWB_) ||
        (usedDngSdk_ && (cameraWB != identificationCameraWB_ || autoWB != identificationAutoWB_));
    if (sourceUnpacked_ && !needsWbReidentify)
        return ErrorCode::Success;
    const bool needsCalibration = !sourceUnpacked_;
    const int ret = openAndUnpack(cameraWB, autoWB);
    if (ret != LIBRAW_SUCCESS) {
        const char* reason = libraw_strerror(ret);
        std::cerr << "无法重新加载 RAW 文件: " << (reason ? reason : "unknown error") << std::endl;
        invalidateState();
        if (ret == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        lastError_ = std::string("LibRaw open failed: ") + (reason && *reason ? reason : "unknown error");
        return decodeError(ret);
    }
    identificationCameraWB_ = cameraWB;
    identificationAutoWB_ = autoWB;
    sourceReady_ = true; lastError_ = unpackNotice_;
    if (needsCalibration) snapshotCalibration();
    return ErrorCode::Success;
}

ProbeSizeResult RAWProcessor::probeOutputSize(const std::string& filepath, bool legacySonyCrop,
                                              uint32_t& width, uint32_t& height, X3fMode x3fMode) {
    width = 0;
    height = 0;
    if (filepath.empty() || filepath.find('\0') != std::string::npos) return ProbeSizeResult::OpenFailed;
    auto canOpenInput = [&]() -> bool {
#ifdef _WIN32
        std::ifstream testStream(std::filesystem::u8path(filepath), std::ios::binary);
#else
        std::ifstream testStream(filepath, std::ios::binary);
#endif
        return static_cast<bool>(testStream);
    };
    if (!canOpenInput()) return ProbeSizeResult::OpenFailed;
    if (x3fMode == X3fMode::Normal && hasX3fSignature(filepath)) {
        return ProbeSizeResult::DeferredPostDecode;
    }
    ScopedRaw scoped;
    auto& raw = scoped.raw;
    if (legacySonyCrop) raw->imgdata.rawparams.options |= kLegacySonyCrop;
    RawCancellationScope cancellation(*raw);
    const int status = openRawFile(*raw, filepath, scoped.dngHost);
    if (status == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
    if (status != LIBRAW_SUCCESS) {
        return (status == LIBRAW_IO_ERROR && !canOpenInput())
            ? ProbeSizeResult::OpenFailed
            : ProbeSizeResult::Unsupported;
    }
    // JPEG XL DNG applies ActiveArea/DefaultUserCrop/Stage3 opcodes during DNG SDK unpack; verify post-decode.
    if (isJxlDngPlaceholder(*raw)) {
        return ProbeSizeResult::DeferredPostDecode;
    }
    raw->adjust_to_raw_inset_crop(3);
    int outWidth = 0, outHeight = 0, colors = 0, bps = 0;
    raw->get_mem_image_format(&outWidth, &outHeight, &colors, &bps);
    if (outWidth <= 0 || outHeight <= 0) return ProbeSizeResult::DeferredPostDecode;
    width = static_cast<uint32_t>(outWidth);
    height = static_cast<uint32_t>(outHeight);
    return ProbeSizeResult::Probed;
}

ErrorCode RAWProcessor::sonyFramingChanged(const std::string& filepath, bool& changed) {
    changed = false;
    ScopedRaw scoped;
    auto& raw = scoped.raw;
    RawCancellationScope cancellation(*raw);
    auto open = [&] {
        const int status = openRawFile(*raw, filepath, scoped.dngHost);
        if (status == LIBRAW_CANCELLED_BY_CALLBACK) throw ProcessingCancelled();
        return status;
    };
    auto status = open();
    if (status != LIBRAW_SUCCESS) return decodeError(status);
    if (raw->imgdata.idata.dng_version || raw->imgdata.idata.maker_index != LIBRAW_CAMERAMAKER_Sony)
        return ErrorCode::Success;
    auto inset = [&] {
        raw->adjust_to_raw_inset_crop(3);
        const auto& sizes = raw->imgdata.sizes;
        return std::array{sizes.left_margin, sizes.top_margin, sizes.width, sizes.height};
    };
    const auto full = inset();
    raw->recycle();
    raw->imgdata.rawparams.options |= kLegacySonyCrop;
    status = open();
    if (status != LIBRAW_SUCCESS) return decodeError(status);
    changed = full != inset();
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::readLensMetadata(const std::string& filepath, LensMetadata& metadata) {
    metadata = {};
    ScopedRaw scoped;
    const int result = openRawFile(*scoped.raw, filepath, scoped.dngHost);
    if (result != LIBRAW_SUCCESS) return result == LIBRAW_IO_ERROR ? ErrorCode::FileNotFound : ErrorCode::InvalidFormat;
    metadata = lensMetadata(*scoped.raw);
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::inspectIdentificationMetadata(const std::string& filepath, RawIdentificationMetadata& metadata) {
    metadata = {};
    auto trimField = [](const auto& value) -> std::string {
        const size_t n = sizeof(value);
        const std::string name(value, std::find(value, value + n, '\0'));
        const auto first = name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return {};
        return name.substr(first, name.find_last_not_of(" \t\r\n") - first + 1);
    };
    try {
        ScopedRaw scoped;
        auto& raw = *scoped.raw;
        const int code = openRawFile(raw, filepath, scoped.dngHost);
        if (code != LIBRAW_SUCCESS) {
            metadata.errorMessage = libraw_strerror(code);
            if (code == LIBRAW_IO_ERROR || code == LIBRAW_INPUT_CLOSED) return ErrorCode::FileNotFound;
            if (code == LIBRAW_FILE_UNSUPPORTED) return ErrorCode::InvalidFormat;
            if (code == LIBRAW_UNSUFFICIENT_MEMORY || code == LIBRAW_MEMPOOL_OVERFLOW) return ErrorCode::OutOfMemory;
            return ErrorCode::ProcessingError;
        }
        if (exceedsToleratedRawErrorCount(raw.error_count())) {
            metadata.errorMessage = libraw_strerror(LIBRAW_DATA_ERROR);
            return ErrorCode::ProcessingError;
        }
        const auto& data = raw.imgdata;
        const auto& levels = data.color.dng_levels;
        metadata.cameraMake = trimField(data.idata.make);
        metadata.cameraModel = trimField(data.idata.model);
        metadata.lensModel = data.lens.Lens[0]
            ? trimField(data.lens.Lens)
            : trimField(data.lens.makernotes.Lens);
        metadata.focalLengthMm = data.other.focal_len;
        metadata.identifiedWidth = data.sizes.width;
        metadata.identifiedHeight = data.sizes.height;
        metadata.orientation = (data.sizes.flip >= 0 && data.sizes.flip <= 7) ? data.sizes.flip : -1;
        metadata.iso = data.other.iso_speed;
        metadata.aperture = data.other.aperture;
        metadata.shutterSeconds = data.other.shutter;
        // LibRaw 0.22.2 copies the selected IFD's value without its presence bit.
        // The public field remains -999 when absent; an explicit zero is valid.
        metadata.hasBaselineExposure = levels.baseline_exposure != -999.f &&
            std::isfinite(levels.baseline_exposure);
        metadata.baselineExposureEv = metadata.hasBaselineExposure ? levels.baseline_exposure : 0.0f;
        return ErrorCode::Success;
    } catch (const std::bad_alloc&) {
        metadata.errorMessage = libraw_strerror(LIBRAW_UNSUFFICIENT_MEMORY);
        return ErrorCode::OutOfMemory;
    } catch (const std::filesystem::filesystem_error& error) {
        metadata.errorMessage = error.what();
        return ErrorCode::FileNotFound;
    }
}

}
