#include "codecs/raw/raw_processor_internal.h"
#include "codecs/raw/capture_sharpening.h"
#include "codecs/raw/capture_sharpening_psf.h"
#include "platform/sdr_memory_admission.h"
#include "sony2fuji/dcp_compiler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace {

void mapOrientedToSensor(int ox, int oy, int width, int height, int flip, int& outCol, int& outRow) noexcept {
    int row = oy;
    int col = ox;
    if (flip & 4) std::swap(row, col);
    if (flip & 2) row = height - 1 - row;
    if (flip & 1) col = width - 1 - col;
    outCol = col;
    outRow = row;
}

void unflipMaskRgba(
    const std::vector<uint8_t>& sensorRgba,
    int sensorX0,
    int sensorY0,
    int sensorW,
    int width,
    int height,
    int flip,
    int orientedX0,
    int orientedY0,
    int roiW,
    int roiH,
    std::vector<uint8_t>& outOrientedRgba8
) {
    outOrientedRgba8.resize(static_cast<size_t>(roiW) * static_cast<size_t>(roiH) * 4u);
    for (int dy = 0; dy < roiH; ++dy) {
        for (int dx = 0; dx < roiW; ++dx) {
            int sCol = 0, sRow = 0;
            mapOrientedToSensor(orientedX0 + dx, orientedY0 + dy, width, height, flip, sCol, sRow);
            const size_t srcIdx =
                (static_cast<size_t>(sRow - sensorY0) * static_cast<size_t>(sensorW) +
                 static_cast<size_t>(sCol - sensorX0)) * 4u;
            const size_t dstIdx =
                (static_cast<size_t>(dy) * static_cast<size_t>(roiW) + static_cast<size_t>(dx)) * 4u;
            std::memcpy(outOrientedRgba8.data() + dstIdx, sensorRgba.data() + srcIdx, 4u);
        }
    }
}

void computeSensorRoiBounds(
    int orientedRoiX0,
    int orientedRoiY0,
    int orientedRoiX1,
    int orientedRoiY1,
    int width,
    int height,
    int flip,
    int& sensorX0,
    int& sensorY0,
    int& sensorW,
    int& sensorH
) noexcept {
    const std::array<std::pair<int, int>, 4> corners{{
        {orientedRoiX0, orientedRoiY0}, {orientedRoiX1 - 1, orientedRoiY0},
        {orientedRoiX0, orientedRoiY1 - 1}, {orientedRoiX1 - 1, orientedRoiY1 - 1},
    }};
    int minCol = width, minRow = height, maxCol = -1, maxRow = -1;
    for (const auto& [cx, cy] : corners) {
        int sc = 0, sr = 0;
        mapOrientedToSensor(cx, cy, width, height, flip, sc, sr);
        minCol = std::min(minCol, sc); minRow = std::min(minRow, sr);
        maxCol = std::max(maxCol, sc); maxRow = std::max(maxRow, sr);
    }
    sensorX0 = std::clamp(minCol, 0, width - 1);
    sensorY0 = std::clamp(minRow, 0, height - 1);
    sensorW = std::clamp(maxCol + 1, sensorX0 + 1, width) - sensorX0;
    sensorH = std::clamp(maxRow + 1, sensorY0 + 1, height) - sensorY0;
}

void scaleCameraMatrix(const float (*cameraMatrix)[4], float green, float outCameraToRgb[3][4]) noexcept {
    const float scale = 1.0f / (65535.0f * green);
    for (int dst = 0; dst < 3; ++dst) {
        for (int c = 0; c < 3; ++c) outCameraToRgb[dst][c] = cameraMatrix[dst][c] * scale;
        outCameraToRgb[dst][3] = 0.0f;
    }
}

} // namespace

struct RAWProcessor::Impl::SavedProcessReportState {
    RAWProcessor::Impl& self;
    DualDemosaicRun dualRun;
    RAWDualDemosaicReport dualReport;
    XTransDemosaicRun xTransRun;
    RAWXTransDemosaicReport xTransReport;
    RAWInputProfileReport inputReport;
    bool demosaicValid;
    std::array<std::array<float, 3>, 3> demosaicRgbCam;
    std::array<float, 3> demosaicWb;
    bool calValid;
    std::array<std::array<float, 3>, 3> rgbCam;
    std::array<float, 3> wb;
    bool camSrgbValid;
    std::array<std::array<float, 3>, 3> camSrgb;
    bool appliedWbValid;
    std::array<float, 3> appliedWb;

    explicit SavedProcessReportState(RAWProcessor::Impl& impl)
        : self(impl),
          dualRun(impl.lastDualRun_),
          dualReport(impl.lastDualDemosaic_),
          xTransRun(impl.lastXTransRun_),
          xTransReport(impl.lastXTransDemosaic_),
          inputReport(impl.lastInputProfile_),
          demosaicValid(impl.lastDemosaicMatrixValid_),
          demosaicRgbCam(impl.lastDemosaicRgbCam_),
          demosaicWb(impl.lastDemosaicWbUsed_),
          calValid(impl.lastCalibrationValid_),
          rgbCam(impl.lastRgbCam_),
          wb(impl.lastWbUsed_),
          camSrgbValid(impl.cameraToSrgbValid_),
          camSrgb(impl.cameraToSrgb_),
          appliedWbValid(impl.lastAppliedWbValid_),
          appliedWb(impl.lastAppliedWbMul_) {}

    void restore() const {
        self.lastDualRun_ = dualRun;
        self.lastDualDemosaic_ = dualReport;
        self.lastXTransRun_ = xTransRun;
        self.lastXTransDemosaic_ = xTransReport;
        self.lastInputProfile_ = inputReport;
        self.lastDemosaicMatrixValid_ = demosaicValid;
        self.lastDemosaicRgbCam_ = demosaicRgbCam;
        self.lastDemosaicWbUsed_ = demosaicWb;
        self.lastCalibrationValid_ = calValid;
        self.lastRgbCam_ = rgbCam;
        self.lastWbUsed_ = wb;
        self.cameraToSrgbValid_ = camSrgbValid;
        self.cameraToSrgb_ = camSrgb;
        self.lastAppliedWbValid_ = appliedWbValid;
        self.lastAppliedWbMul_ = appliedWb;
    }
};

ErrorCode RAWProcessor::Impl::renderMaskPreviewFromCache(
    const CaptureSharpeningParams& csParams,
    int orientedRoiX0,
    int orientedRoiY0,
    int orientedRoiX1,
    int orientedRoiY1,
    std::vector<uint8_t>& outOrientedRgba8,
    int& outWidth,
    int& outHeight
) {
    const int width = captureCache_.width, height = captureCache_.height;
    const int channels = captureCache_.channels, flip = captureCache_.flip;
    const int roiW = orientedRoiX1 - orientedRoiX0;
    const int roiH = orientedRoiY1 - orientedRoiY0;
    const int outNativeW = (flip & 4) ? height : width;
    const int outNativeH = (flip & 4) ? width : height;
    if (orientedRoiX1 > outNativeW || orientedRoiY1 > outNativeH) return ErrorCode::InvalidFormat;

    float cameraToRgb[3][4]{};
    scaleCameraMatrix(captureCache_.cameraMatrix, captureCache_.green, cameraToRgb);
    if (!captureCache_.hasNoiseFit) {
        captureCache_.noiseFit = estimateCaptureSharpeningNoisePacked(
            captureCache_.packedRgb16.data(), width, height, cameraToRgb);
        captureCache_.hasNoiseFit = true;
    }

    int sensorX0 = 0, sensorY0 = 0, sensorW = 0, sensorH = 0;
    computeSensorRoiBounds(orientedRoiX0, orientedRoiY0, orientedRoiX1, orientedRoiY1,
                           width, height, flip, sensorX0, sensorY0, sensorW, sensorH);
    const bool directRgba = flip == 0 && sensorX0 == orientedRoiX0 && sensorY0 == orientedRoiY0 &&
                            sensorW == roiW && sensorH == roiH;
    const uint64_t admitBytes = sdrFrameBytes(static_cast<uint64_t>(sensorW), static_cast<uint64_t>(sensorH), 4u) +
        (directRgba ? 0u : sdrFrameBytes(static_cast<uint64_t>(roiW), static_cast<uint64_t>(roiH), 4u));
    try {
        admitSdrMemory(admitBytes);
    } catch (const hdr::Error&) {
        return ErrorCode::OutOfMemory;
    }
    std::vector<uint8_t> sensorRgba(static_cast<size_t>(sensorW) * static_cast<size_t>(sensorH) * 4u);
    const ErrorCode maskStatus = sony2fuji::renderCaptureSharpeningMaskPreviewPacked(
        captureCache_.packedRgb16.data(), width, height, channels, cameraToRgb, &captureCache_.clipMask,
        csParams, &captureCache_.noiseFit, sensorX0, sensorY0, sensorW, sensorH, sensorRgba.data());
    if (maskStatus != ErrorCode::Success) return maskStatus;

    if (directRgba) {
        outOrientedRgba8 = std::move(sensorRgba);
    } else {
        unflipMaskRgba(sensorRgba, sensorX0, sensorY0, sensorW, width, height, flip,
                       orientedRoiX0, orientedRoiY0, roiW, roiH, outOrientedRgba8);
    }
    outWidth = roiW;
    outHeight = roiH;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::renderMaskPreviewColdDecode(
    const RAWProcessOptions& maskOptions,
    DcrawWhiteBalanceMode wbMode,
    const std::array<float, 4>& multipliers,
    const PostDemosaicCaptureKey& cacheKey,
    const CaptureSharpeningParams& csParams,
    int orientedRoiX0,
    int orientedRoiY0,
    int orientedRoiX1,
    int orientedRoiY1,
    std::vector<uint8_t>& outOrientedRgba8,
    int& outWidth,
    int& outHeight
) {
    captureCache_.reset();
    const ErrorCode memoryStatus = admitDemosaicMemory(maskOptions, false);
    if (memoryStatus != ErrorCode::Success) return memoryStatus;

    const SavedProcessReportState savedReports(*this);
    auto restoreSavedReports = [&]() {
        savedReports.restore();
    };

    int width = 0, height = 0, channels = 0;
    float green = 0.0f;
    DcrawProcessRequest dcrawRequest;
    dcrawRequest.whiteBalance = wbMode;
    dcrawRequest.multipliers = multipliers;
    dcrawRequest.halfSize = false;
    dcrawRequest.rawNoiseReduction = maskOptions.rawNoiseReduction;
    dcrawRequest.cameraProfile = maskOptions.hdrCameraProfile;
    const ErrorCode runResult = runDcrawProcess(maskOptions, dcrawRequest, width, height, channels, green);
    if (runResult != ErrorCode::Success) {
        restoreSavedReports();
        return runResult;
    }

    struct ImageGuard {
        LibRaw* raw;
        ~ImageGuard() { raw->free_image(); }
    } imageGuard{rawProcessor_.get()};

    auto& data = rawProcessor_->imgdata;
    if (channels != 3 || width != data.sizes.iwidth || height != data.sizes.iheight) {
        restoreSavedReports();
        return ErrorCode::Unsupported;
    }
    const int flip = data.sizes.flip;
    const int roiW = orientedRoiX1 - orientedRoiX0;
    const int roiH = orientedRoiY1 - orientedRoiY0;
    const int outNativeW = (flip & 4) ? height : width;
    const int outNativeH = (flip & 4) ? width : height;
    if (orientedRoiX1 > outNativeW || orientedRoiY1 > outNativeH) {
        restoreSavedReports();
        return ErrorCode::InvalidFormat;
    }

    CaptureClipMask clipMask;
    if (!detail::buildSensorClipMask(data, width, height, clipMask)) {
        restoreSavedReports();
        return ErrorCode::Unsupported;
    }

    lastDualDemosaic_ = {};
    lastDualDemosaic_.requested = maskOptions.bayerDemosaic == BayerDemosaicMethod::DualAAHDVNG;
    reportDualDemosaic();
    reportXTransDemosaic(maskOptions);
    lastInputProfile_ = {};
    lastInputProfile_.requested = maskOptions.inputProfile != nullptr;
    float profileMatrix[3][4]{};
    const float (*cameraMatrix)[4] = nullptr;
    std::optional<ResolvedInputTransform> resolvedInput;
    const ErrorCode matErr = resolveProcessCameraMatrix(
        maskOptions, channels, green, maskOptions.hdrCameraProfile, maskOptions.inputProfile, nullptr,
        profileMatrix, cameraMatrix, resolvedInput);
    if (matErr != ErrorCode::Success) {
        restoreSavedReports();
        return matErr;
    }

    tryPopulateCaptureCache(cacheKey, data.image, width, height, channels, flip,
                            green, cameraMatrix, resolvedInput, clipMask);
    restoreSavedReports();

    float cameraToRgb[3][4]{};
    scaleCameraMatrix(cameraMatrix, green, cameraToRgb);
    const auto noise = estimateCaptureSharpeningNoise(data.image, width, height, cameraToRgb);
    if (captureCache_.valid) {
        captureCache_.noiseFit = noise;
        captureCache_.hasNoiseFit = true;
    }

    int sensorX0 = 0, sensorY0 = 0, sensorW = 0, sensorH = 0;
    computeSensorRoiBounds(orientedRoiX0, orientedRoiY0, orientedRoiX1, orientedRoiY1,
                           width, height, flip, sensorX0, sensorY0, sensorW, sensorH);
    const bool directRgba = flip == 0 && sensorX0 == orientedRoiX0 && sensorY0 == orientedRoiY0 &&
                            sensorW == roiW && sensorH == roiH;
    const uint64_t admitBytes = sdrFrameBytes(static_cast<uint64_t>(sensorW), static_cast<uint64_t>(sensorH), 4u) +
        (directRgba ? 0u : sdrFrameBytes(static_cast<uint64_t>(roiW), static_cast<uint64_t>(roiH), 4u));
    try {
        admitSdrMemory(admitBytes);
    } catch (const hdr::Error&) {
        captureCache_.reset();
        return ErrorCode::OutOfMemory;
    }
    std::vector<uint8_t> sensorRgba(static_cast<size_t>(sensorW) * static_cast<size_t>(sensorH) * 4u);
    const ErrorCode maskStatus = sony2fuji::renderCaptureSharpeningMaskPreview(
        data.image, width, height, channels, cameraToRgb, &clipMask, csParams, &noise,
        sensorX0, sensorY0, sensorW, sensorH, sensorRgba.data());
    if (maskStatus != ErrorCode::Success) return maskStatus;

    if (directRgba) {
        outOrientedRgba8 = std::move(sensorRgba);
    } else {
        unflipMaskRgba(sensorRgba, sensorX0, sensorY0, sensorW, width, height, flip,
                       orientedRoiX0, orientedRoiY0, roiW, roiH, outOrientedRgba8);
    }
    outWidth = roiW;
    outHeight = roiH;
    return ErrorCode::Success;
}

ErrorCode RAWProcessor::Impl::renderCaptureSharpeningMaskPreview(
    const RAWProcessOptions& options,
    int orientedRoiX0,
    int orientedRoiY0,
    int orientedRoiX1,
    int orientedRoiY1,
    std::vector<uint8_t>& outOrientedRgba8,
    int& outWidth,
    int& outHeight) {
    RawCancellationScope cancellationScope(*rawProcessor_);
    outOrientedRgba8.clear();
    outWidth = 0;
    outHeight = 0;

    if (filepath_.empty() || !sourceReady_) return ErrorCode::FileNotFound;
    if (orientedRoiX0 < 0 || orientedRoiY0 < 0 || orientedRoiX1 <= orientedRoiX0 || orientedRoiY1 <= orientedRoiY0) {
        return ErrorCode::InvalidFormat;
    }
    if ((options.x3fMode == X3fMode::Normal && hasX3fSignature(filepath_)) || !supportsCaptureSharpeningSource()) {
        return ErrorCode::Unsupported;
    }

    RAWProcessOptions maskOptions = options;
    maskOptions.halfSize = false;
    maskOptions.bayerOverride = nullptr;
    const ErrorCode validationStatus = validateProcessOptions(maskOptions);
    if (validationStatus != ErrorCode::Success) return validationStatus;

    DcrawWhiteBalanceMode wbMode = DcrawWhiteBalanceMode::None;
    std::array<float, 4> multipliers{};
    const ErrorCode wbStatus = resolveProcessWhiteBalance(
        maskOptions, maskOptions.hdrCameraProfile, maskOptions.inputProfile, wbMode, multipliers.data());
    if (wbStatus != ErrorCode::Success) return wbStatus;

    CaptureSharpeningConfig previewCfg = maskOptions.captureSharpeningConfig;
    previewCfg.enabled = true;
    const CaptureSharpeningParams csParams = resolveCaptureSharpeningParams(previewCfg, nullptr);
    const PostDemosaicCaptureKey cacheKey = makePostDemosaicCaptureKey(maskOptions, wbMode, multipliers, false);

    if (captureCache_.valid && captureCache_.key == cacheKey && !captureCache_.packedRgb16.empty()) {
        return renderMaskPreviewFromCache(
            csParams, orientedRoiX0, orientedRoiY0, orientedRoiX1, orientedRoiY1,
            outOrientedRgba8, outWidth, outHeight);
    }
    return renderMaskPreviewColdDecode(
        maskOptions, wbMode, multipliers, cacheKey, csParams,
        orientedRoiX0, orientedRoiY0, orientedRoiX1, orientedRoiY1,
        outOrientedRgba8, outWidth, outHeight);
}

} // namespace sony2fuji
