#pragma once

#include <libraw/libraw.h>
#include "sony2fuji/raw_processor.h"
#include "codecs/raw/raw_processor_roi.h"
#include "codecs/raw/raw_processor_dual.h"
#include "codecs/raw/capture_sharpening.h"
#include "codecs/raw/capture_sharpening_psf.h"
#include "codecs/raw/dual_demosaic_weight.h"
#include "codecs/raw/preview_exposure.h"
#include "codecs/raw/white_balance.h"
#include "codecs/raw/file_path.h"
#include "codecs/raw/x3f_processor.h"
#include "codecs/raw/dng_gain_map.h"
#include "codecs/raw/xtrans/xtrans_demosaic.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sony2fuji {

struct PostDemosaicCaptureKey {
    BayerDemosaicMethod bayerDemosaic = BayerDemosaicMethod::Legacy;
    XTransDemosaicMethod xTransDemosaic = XTransDemosaicMethod::Markesteijn;
    bool halfSize = false;
    bool fastAhdDemosaic = false;
    int rawNoiseReduction = 0;
    int wbMode = 0;
    std::array<float, 4> multipliers{};
    X3fMode x3fMode = X3fMode::Legacy;
    bool legacySonyCrop = false;
    bool hasHdrCameraProfile = false;
    std::string hdrProfileModel;
    std::array<std::array<double, 3>, 3> hdrXyzToCamera{};
    std::array<std::array<float, 3>, 3> hdrBalancedToSrgb{};
    bool hasInputProfile = false;
    std::array<uint8_t, 32> inputProfileSha256{};
    InputProfileOptions inputProfileOptions{};

    bool operator==(const PostDemosaicCaptureKey& other) const noexcept;
};

struct PostDemosaicCaptureCache {
    bool valid = false;
    PostDemosaicCaptureKey key{};
    int width = 0;
    int height = 0;
    int channels = 0;
    int flip = 0;
    float green = 1.0f;
    float cameraMatrix[3][4]{};
    std::optional<ResolvedInputTransform> resolvedInput;
    std::vector<uint16_t> packedRgb16;
    CaptureClipMask clipMask;
    bool hasNoiseFit = false;
    noise_model::LumaNoiseFit noiseFit{};
    bool hasPsfEstimate = false;
    CaptureSharpeningPsfEstimate psfEstimate{};
    RAWDualDemosaicReport dualDemosaicReport{};
    RAWXTransDemosaicReport xTransDemosaicReport{};
    RAWInputProfileReport inputProfileReport{};
    bool demosaicMatrixValid = false;
    std::array<std::array<float, 3>, 3> demosaicRgbCam{};
    std::array<float, 3> demosaicWbUsed{1.0f, 1.0f, 1.0f};
    bool calibrationValid = false;
    std::array<std::array<float, 3>, 3> rgbCam{};
    std::array<float, 3> wbUsed{1.0f, 1.0f, 1.0f};
    bool cameraToSrgbValid = false;
    std::array<std::array<float, 3>, 3> cameraToSrgb{};
    bool appliedWbValid = false;
    std::array<float, 3> appliedWbMul{1.0f, 1.0f, 1.0f};

    void reset() noexcept;
};

inline constexpr unsigned kLegacySonyCrop = 1u << 31;

inline bool validBayerDemosaic(BayerDemosaicMethod method) {
    return method == BayerDemosaicMethod::Legacy || method == BayerDemosaicMethod::VNG ||
        method == BayerDemosaicMethod::DHT || method == BayerDemosaicMethod::AAHD ||
        method == BayerDemosaicMethod::DualAAHDVNG;
}

inline bool validXTransDemosaic(XTransDemosaicMethod method) {
    return method == XTransDemosaicMethod::Markesteijn || method == XTransDemosaicMethod::AlignedFreqLslc;
}

inline ErrorCode decodeError(int ret) {
    if (ret == LIBRAW_FILE_UNSUPPORTED) return ErrorCode::InvalidFormat;
    if (ret == LIBRAW_IO_ERROR) return ErrorCode::FileNotFound;
    if (ret == LIBRAW_UNSUFFICIENT_MEMORY || ret == LIBRAW_MEMPOOL_OVERFLOW) return ErrorCode::OutOfMemory;
    return ErrorCode::ProcessingError;
}

inline std::string formatLibRawStageError(
    const char* stage, int code, LibRaw& raw, const std::string& filepath
) {
    const char* reason = libraw_strerror(code);
    const bool isOpen = stage && std::strcmp(stage, "raw_open") == 0;
    std::string out = std::string(isOpen ? "LibRaw open failed" : (stage ? stage : "raw")) + ": " +
        (reason && *reason ? reason : "unknown error") +
        (isOpen ? " (stage=raw_open, code=" : " (code=") + std::to_string(code);
    if (const char* dec = raw.unpack_function_name(); dec && *dec) {
        out += ", decoder=";
        out += dec;
    }
    if (const int errs = raw.error_count(); errs != 0) {
        out += ", err_cnt=" + std::to_string(errs);
    }
    const auto& sz = raw.imgdata.sizes;
    if (sz.raw_width > 0 || sz.raw_height > 0) {
        out += ", raw=" + std::to_string(sz.raw_width) + "x" + std::to_string(sz.raw_height);
    }
    if (!filepath.empty()) {
        std::error_code ec;
        const auto szBytes = std::filesystem::file_size(std::filesystem::u8path(filepath), ec);
        if (!ec) out += ", bytes=" + std::to_string(szBytes);
        else out += ", stat_err=" + std::to_string(ec.value());
    }
    out += ")";
    return out;
}

inline std::string formatLibRawToleratedErrorNotice(LibRaw& raw, int errCount) {
    std::string out = "RAW decoder reported " + std::to_string(errCount) +
        " minor data error(s) (tolerated <= " + std::to_string(kMaxToleratedRawErrorCount);
    if (const char* dec = raw.unpack_function_name(); dec && *dec) {
        out += ", decoder=";
        out += dec;
    }
    out += ")";
    return out;
}

class RawCancellationScope {
    LibRaw& raw_;
    ProcessingCancellation cancellation_ = processingCancellation;
    static int progress(void* context, LibRaw_progress, int, int) {
        return static_cast<ProcessingCancellation*>(context)->cancelled() ? 1 : 0;
    }
public:
    explicit RawCancellationScope(LibRaw& raw) : raw_(raw) {
        cancellation_.check();
        raw_.set_progress_handler(progress, &cancellation_);
    }
    ~RawCancellationScope() { raw_.set_progress_handler(nullptr, nullptr); }
};

struct DualDemosaicRun {
    bool paramsOnly = false;
    bool haveParams = false;
    bool fullFrame = true;
    dual_demosaic::NoiseParams params;
    bool ran = false, estimated = false, blended = false;
    dual_demosaic::BlendStats stats;
};

struct XTransDemosaicRun {
    xtrans::XTransRadialCaModel caModel{};
    float caFixedGreenScale = 1.0f;
    float replacementBlend = 0.0f;
    float effectiveNoiseSigmaG = 0.0f;
    bool reusedCa = false;
    bool ran = false;
    bool applied = false;
    XTransFallbackReason fallbackReason = XTransFallbackReason::None;
};

class RawLabLibRaw final : public LibRaw {
public:
    struct Area {
        int left = 0, top = 0, width = 0, height = 0;
    };

    RawLabLibRaw() { callbacks.post_identify_cb = &RawLabLibRaw::rememberActiveArea; }
    void setDualDemosaic(DualDemosaicRun* run);
    void setXTransDemosaic(XTransDemosaicRun* run);
    // 文件写的 ActiveArea。识别完成后 LibRaw 会把奇数边距进成偶数，那之后 sizes 里就没有原值了。
    const Area& activeArea() const { return activeArea_; }

private:
    static void rememberActiveArea(void* context);
    static void interpolateBayer(void* context);
    static void interpolateXTrans(void* context);
    void reportProgress(int step, int steps);
    void dualInterpolate();
    void xTransInterpolate();

    DualDemosaicRun* dual_ = nullptr;
    XTransDemosaicRun* xTrans_ = nullptr;
    Area activeArea_;
};

class DualDemosaicScope {
public:
    DualDemosaicScope(RawLabLibRaw& raw, DualDemosaicRun* run) : raw_(raw) { raw_.setDualDemosaic(run); }
    ~DualDemosaicScope() { raw_.setDualDemosaic(nullptr); }
    DualDemosaicScope(const DualDemosaicScope&) = delete;
    DualDemosaicScope& operator=(const DualDemosaicScope&) = delete;

private:
    RawLabLibRaw& raw_;
};

class XTransDemosaicScope {
public:
    XTransDemosaicScope(RawLabLibRaw& raw, XTransDemosaicRun* run) : raw_(raw) { raw_.setXTransDemosaic(run); }
    ~XTransDemosaicScope() { raw_.setXTransDemosaic(nullptr); }
    XTransDemosaicScope(const XTransDemosaicScope&) = delete;
    XTransDemosaicScope& operator=(const XTransDemosaicScope&) = delete;

private:
    RawLabLibRaw& raw_;
};

struct DualNoiseKey {
    int cameraWb = 0, autoWb = 0, fbdd = 0;
    std::array<float, 4> userMul{};
    bool operator==(const DualNoiseKey& other) const {
        return cameraWb == other.cameraWb && autoWb == other.autoWb && fbdd == other.fbdd &&
            std::memcmp(userMul.data(), other.userMul.data(), sizeof(userMul)) == 0;
    }
};

struct FocalPlaneExif {
    double xRes = 0.0;
    double yRes = 0.0;
    uint16_t unit = 0;
    bool fromExifIfd = false;
};

void captureFocalPlaneExif(void* context, int tag, int type, int len, unsigned int ord, void* ifpRaw, INT64);

struct FocalPlaneExifScope {
    LibRaw& raw;
    FocalPlaneExifScope(LibRaw& r, FocalPlaneExif& dst) : raw(r) {
        dst = {};
        raw.set_exifparser_handler(&captureFocalPlaneExif, &dst);
    }
    ~FocalPlaneExifScope() { raw.set_exifparser_handler(nullptr, nullptr); }
};

class SensorSaturation {
public:
    explicit SensorSaturation(const libraw_data_t& data)
        : color_(data.rawdata.color), cfa_(data.rawdata.iparams), white_(data.rawdata.color.maximum),
          patternRows_(color_.cblack[4]), patternCols_(color_.cblack[5]) {
        if (!patternRows_ || !patternCols_) patternRows_ = patternCols_ = 0;
        if (uint64_t(patternRows_) * patternCols_ > LIBRAW_CBLACK_SIZE - 6) return;
        int64_t minBlack = *std::min_element(color_.cblack, color_.cblack + 4);
        if (patternRows_)
            minBlack += *std::min_element(color_.cblack + 6, color_.cblack + 6 + patternRows_ * patternCols_);
        minBlack += color_.black;
        valid_ = white_ > 0 && (cfa_.filters > 1000 || cfa_.filters == 9);
        lowest_ = (199 * white_ + minBlack + 199) / 200;
    }
    bool valid() const { return valid_; }
    bool operator()(uint16_t sample, int row, int col) const {
        if (sample < lowest_) return false;
        const int color = cfa_.filters == 9 ? cfa_.xtrans[row % 6][col % 6]
                                            : int(cfa_.filters >> ((((row << 1) & 14) | (col & 1)) << 1) & 3);
        int64_t black = int64_t(color_.black) + color_.cblack[color];
        if (patternRows_) black += color_.cblack[6 + (row % patternRows_) * patternCols_ + col % patternCols_];
        return 200 * int64_t(sample) + white_ - black >= 200 * white_;
    }
private:
    const libraw_colordata_t& color_;
    const libraw_iparams_t& cfa_;
    int64_t white_;
    unsigned patternRows_, patternCols_;
    int64_t lowest_ = 0;
    bool valid_ = false;
};

namespace detail {
DualDemosaicTrace* currentDualDemosaicTrace();
bool buildSensorClipMask(const libraw_data_t& data, int width, int height, CaptureClipMask& mask);
}

LensMetadata lensMetadata(const LibRaw& processor, bool sdkStage3 = false);
void configureLibRawConcurrency();

class RAWProcessor::Impl {
public:
    explicit Impl(bool legacySonyCrop);
    ~Impl();

    ErrorCode loadFile(const std::string& filepath, X3fMode mode = X3fMode::Legacy, bool inspectOnly = false);
    ErrorCode inspectFile(const std::string& filepath);
    ErrorCode inspectCameraHDR(const std::string& filepath, int& width, int& height, uint64_t& sensorPixels);

    struct ProfileCompatibilitySnapshot {
        bool valid = false;
        CameraInputProfileError sourceError = CameraInputProfileError::UnsupportedSource;
        std::string canonicalModel;
    };

    static ProfileCompatibilitySnapshot buildProfileCompatibilitySnapshot(const libraw_data_t& data);
    static bool checkCameraProfileCompatibility(
        const ProfileCompatibilitySnapshot& snap,
        std::string_view profileModel,
        CameraInputProfileError& reason
    );

    bool supportsHDRCameraProfile(const HDRCameraProfile& profile) const;
    bool supportsCameraInputProfile(const CameraInputProfile& profile, CameraInputProfileError* reason) const;
    ErrorCode unpackInspectedCameraHDR();

    ErrorCode process(const RAWProcessOptions& options, ImageData& output);
    ErrorCode renderCaptureSharpeningMaskPreview(
        const RAWProcessOptions& options,
        int orientedRoiX0,
        int orientedRoiY0,
        int orientedRoiX1,
        int orientedRoiY1,
        std::vector<uint8_t>& outOrientedRgba8,
        int& outWidth,
        int& outHeight);
    void releaseCaptureSharpeningCache() noexcept;
    bool hasWarmCaptureSharpeningCache() const noexcept;
    ErrorCode estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV);
    ErrorCode readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output);
    bool getBayerMetadata(RAWBayerSource& output) const;
    ErrorCode readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output);
    bool getCfaMetadata(RAWBayerSource& output) const;

    int getWidth() const;
    int getHeight() const;
    std::pair<int, int> getNativeOutputSize() const;
    std::string getCameraMake() const;
    std::string getCameraModel() const;
    ColorSpace getNativeColorSpace() const;
    float getPreviewExposureEV() const;
    float getBaselineExposureEV() const;
    float getMetadataExposureEV() const;
    float getFocalLength35mm() const;
    bool getAsShotWhiteBalance(float& temperature, float& tint) const;
    bool getAsShotWhiteBalanceMultipliers(float multipliers[3]) const;
    bool computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3]) const;
    bool getLastAppliedWhiteBalanceMultipliers(float multipliers[3]) const;
    bool getCameraToSrgbMatrix(float matrix[3][3]) const;
    bool supportsNoiseReduction() const;
    RawCfaKind getCfaKind() const;
    bool supportsCaptureSharpeningSource() const;
    bool supportsCameraHDRCaptureSharpening() const;
    bool supportsDualDemosaicSource() const;
    bool isDisplayReferred() const;
    bool isMonochrome() const;
    const std::string& getLastError() const;
    LensCorrectionReport getLensCorrectionReport() const;
    RAWCaptureSharpeningReport getCaptureSharpeningReport() const;
    RAWDualDemosaicReport getDualDemosaicReport() const;
    RAWXTransDemosaicReport getXTransDemosaicReport() const;
    RAWInputProfileReport getInputProfileReport() const;
    bool getCameraColorMatrix(float matrix[3][3]) const;
    bool getLastRgbCam(float matrix[3][3]) const;
    bool getLastWbUsed(float multipliers[3]) const;
    bool getWhiteBalanceCalibration(
        double first[3][3],
        double second[3][3],
        double& firstTemperature,
        double& secondTemperature
    ) const;

    ErrorCode applyCameraAIHighlightProtectionROI(
        const RAWProcessOptions& options,
        ImageData& hdrOutput,
        const std::function<void(uint64_t)>& admitBytes,
        detail::BayerHighlightProtectionStats& outStats
    );

private:
    static bool validCameraToSrgb(const float matrix[3][3]);
    static RGB sampleBalancedCameraRGB(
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
    );
    static RGB sampleProcessedRGB(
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
    );
    float measureBaselineEV(
        const uint16_t (*image)[4],
        int width,
        int height,
        int channels,
        const float (*cameraMatrix)[4],
        float scale,
        const CameraCorrection& correction,
        const RAWBayerOverride* replacement,
        const RAWProcessOptions& options,
        float* outPreviewEV
    );
    enum class DcrawWhiteBalanceMode {
        None,
        Camera,
        Auto,
        Custom,
    };

    struct DcrawProcessRequest {
        DcrawWhiteBalanceMode whiteBalance = DcrawWhiteBalanceMode::Camera;
        std::array<float, 4> multipliers{};
        bool halfSize = false;
        bool fastAhdDemosaic = false;
        int rawNoiseReduction = 0;
        const RAWBayerOverride* replacement = nullptr;
        const HDRCameraProfile* cameraProfile = nullptr;
    };

    ErrorCode runDcrawProcess(
        const RAWProcessOptions& options,
        const DcrawProcessRequest& request,
        int& outWidth,
        int& outHeight,
        int& outChannels,
        float& outGreen
    );

    ErrorCode validateProcessOptions(const RAWProcessOptions& options) const;
    ErrorCode processX3fSource(const RAWProcessOptions& options, ImageData& output);
    ErrorCode resolveProcessWhiteBalance(
        const RAWProcessOptions& options,
        const HDRCameraProfile* cameraProfile,
        const CameraInputProfile* inputProfile,
        DcrawWhiteBalanceMode& whiteBalance,
        float multipliers[4]
    ) const;
    static bool validateBayerOverride(
        const RAWProcessOptions& options,
        const RAWBayerSource& metadata,
        bool metadataReady,
        bool autoWB
    );
    ErrorCode admitDemosaicMemory(
        const RAWProcessOptions& options,
        bool effectiveHalfSize,
        bool fullResSingleDemosaic = false
    ) const;
    ErrorCode resolveProcessCameraMatrix(
        const RAWProcessOptions& options,
        int channels,
        float green,
        const HDRCameraProfile* cameraProfile,
        const CameraInputProfile* inputProfile,
        const RAWBayerOverride* replacement,
        float profileMatrix[3][4],
        const float (*&cameraMatrix)[4],
        std::optional<ResolvedInputTransform>& resolvedInput
    );
    ErrorCode applyProcessCaptureSharpening(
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
    );
    ErrorCode renderProcessedOutput(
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
    );
    PostDemosaicCaptureKey makePostDemosaicCaptureKey(
        const RAWProcessOptions& options,
        DcrawWhiteBalanceMode wbMode,
        const std::array<float, 4>& multipliers,
        bool effectiveHalfSize,
        bool fastAhdDemosaic = false
    ) const;
    void tryPopulateCaptureCache(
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
    );
    ErrorCode unpackCaptureCacheToWorking(
        std::unique_ptr<uint16_t[][4]>& outWorking
    ) const;
    void restoreCachedProcessMetadata();
    ErrorCode processFromCaptureCache(
        const RAWProcessOptions& options,
        bool sharpenSource,
        ImageData& output
    );
    ErrorCode renderMaskPreviewFromCache(
        const CaptureSharpeningParams& csParams,
        int orientedRoiX0,
        int orientedRoiY0,
        int orientedRoiX1,
        int orientedRoiY1,
        std::vector<uint8_t>& outOrientedRgba8,
        int& outWidth,
        int& outHeight
    );
    ErrorCode renderMaskPreviewColdDecode(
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
    );
    struct SavedProcessReportState;

    ErrorCode validateAndPrepareRoiMatrix(
        const RAWProcessOptions& options,
        const ImageData& hdrOutput,
        float profileMatrix[3][4],
        float rgbCamMatrix[3][4],
        const float (*&cameraMatrix)[4],
        float& safetyScale,
        float& gain
    ) const;
    ErrorCode prepareRoiWhiteBalance(
        const RAWProcessOptions& options,
        const HDRCameraProfile* cameraProfile,
        bool& customWB,
        bool& cameraWB,
        float multipliers[4]
    ) const;
    ErrorCode configureRoiDcrawParams(
        BayerDemosaicMethod bayerDemosaic,
        bool fullFrame,
        int roiLeft,
        int roiTop,
        int roiW,
        int roiH,
        bool cameraWB,
        bool customWB,
        const float multipliers[4]
    );
    ErrorCode decodeRoiWindow(DualDemosaicRun* dualRun);
    ErrorCode prepareRoiDualDemosaic(
        BayerDemosaicMethod bayerDemosaic,
        int sensorW,
        int sensorH,
        bool hasWindowRoi,
        bool cameraWB,
        bool customWB,
        const float multipliers[4],
        const std::function<void(uint64_t)>& admitBytes,
        DualNoiseKey& dualKey,
        DualDemosaicRun& dualTemplate
    );

    bool dualDemosaicApplies(BayerDemosaicMethod method) const;
    bool xTransAlignedDemosaicApplies(const RAWProcessOptions& options, bool effectiveHalfSize, bool fastAhdDemosaic) const noexcept;
    uint64_t estimateDemosaicAdmissionBytes(const RAWProcessOptions& options, uint64_t decW, uint64_t decH,
                                            bool effectiveHalfSize, bool fullResSingleDemosaic) const noexcept;
    void prepareXTransDemosaicRun(const RAWProcessOptions& options, bool halfSize, bool fastAhdDemosaic,
                                  XTransDemosaicRun& outRun, bool& outEnableCallback);
    void reportXTransDemosaic(const RAWProcessOptions& options) noexcept;
    DualNoiseKey dualNoiseKey() const;
    bool useCachedDualNoise(const DualNoiseKey& key, DualDemosaicRun& run) const;
    void rememberDualNoise(const DualNoiseKey& key, const dual_demosaic::NoiseParams& params);
    void reportDualDemosaic();
    void snapshotLastAppliedColor(const libraw_data_t& data, int channels, float green, bool customOverride);
    void invalidateState();
    int retryUnpackWithDngSdk(bool cameraWB, bool autoWB);
    int openAndUnpack(bool cameraWB, bool autoWB, bool unpack = true);
    int unpackPixels(bool allowToleratedErrors = true);
    void snapshotGainMap();
    // 该处理版本应使用的文件自带亮度校正；没有时为空。
    std::shared_ptr<const DngGainMap> gainMapFor(const RAWProcessOptions& options) const;
    CameraCorrection cameraCorrection(const RAWProcessOptions& options, int width, int height, int channels,
        const std::array<float, 3>& wbUsed) const;
    void snapshotCalibration();
    void snapshotBayerMetadata();
    void snapshotCfaMetadata();
    ErrorCode ensureIdentificationMode(bool cameraWB, bool autoWB);

    // LibRaw 的 SDK 图像释放依赖 host，host 必须比 LibRaw 活得更久。
    RawDngHostPtr dngHost_;
    std::unique_ptr<RawLabLibRaw> rawProcessor_;
    std::unique_ptr<X3fProcessor> x3fProcessor_;
    PreviewExposureCache localPreviewCache_;
    PostDemosaicCaptureCache captureCache_;
    bool legacySonyCrop_ = false;
    bool displayReferred_ = false;
    std::string lastError_;
    std::string unpackFailureDetail_;
    std::string unpackNotice_;
    std::string filepath_;
    std::string cameraMake_;
    std::string cameraModel_;
    std::unique_ptr<CameraWhiteBalance> whiteBalance_;
    std::array<std::array<float,3>,3> cameraColorMatrix_{};
    bool cameraColorMatrixValid_ = false;
    std::array<std::array<float,3>,3> lastRgbCam_{};
    std::array<float,3> lastWbUsed_{1.0f, 1.0f, 1.0f};
    bool lastCalibrationValid_ = false;
    std::array<std::array<float,3>,3> lastDemosaicRgbCam_{};
    std::array<float,3> lastDemosaicWbUsed_{1.0f, 1.0f, 1.0f};
    bool lastDemosaicMatrixValid_ = false;
    std::array<std::array<float,3>,3> cameraToSrgb_{};
    bool cameraToSrgbValid_ = false;
    std::array<float, 3> lastAppliedWbMul_{1.0f, 1.0f, 1.0f};
    bool lastAppliedWbValid_ = false;
    std::array<float, 3> asShotWbMul_{1.0f, 1.0f, 1.0f};
    bool asShotWbValid_ = false;
    bool bayerSource_ = false;
    bool xTransSource_ = false;
    bool monochromeSource_ = false;
    RawCfaKind cfaKind_ = RawCfaKind::Unknown;
    bool supportsCaptureSharpeningSource_ = false;
    bool supportsDualDemosaicSource_ = false;
    RAWCaptureSharpeningReport lastCaptureSharpening_;
    FocalPlaneExif focalPlaneExif_{};
    float resolvedPixelPitchUm_ = 0.0f;
    float exifAperture_ = 0.0f;
    RAWDualDemosaicReport lastDualDemosaic_;
    RAWXTransDemosaicReport lastXTransDemosaic_;
    RAWInputProfileReport lastInputProfile_;
    ProfileCompatibilitySnapshot profileSourceSnapshot_;
    DualDemosaicRun lastDualRun_;
    XTransDemosaicRun lastXTransRun_;
    xtrans::XTransRadialCaModel cachedXTransCa_{};
    float cachedXTransCaGreenScale_ = 1.0f;
    bool cachedXTransCaReady_ = false;
    std::vector<std::pair<DualNoiseKey, dual_demosaic::NoiseParams>> dualNoise_;
    bool sourceReady_ = false;
    bool cameraHDRInspected_ = false;
    int inspectedCameraHDRWidth_ = 0;
    int inspectedCameraHDRHeight_ = 0;
    bool sourceUnpacked_ = false;
    bool identificationCameraWB_ = false;
    bool identificationAutoWB_ = false;
    bool fujiRotate_ = false;
    bool sdkStage3_ = false;
    bool usedDngSdk_ = false;
    LensCorrectionReport lensReport_;
    std::shared_ptr<const DngGainMap> gainMap_;
    int width_ = 0;
    int height_ = 0;
    int fullIWidth_ = 0;
    int fullIHeight_ = 0;
    std::pair<int, int> nativeOutputSize_{};
    ColorSpace outputSpace_ = ColorSpace::sRGB;
    float previewExposureEV_ = 0;
    float baselineExposureEV_ = 0;
    float metadataExposureEV_ = 0;
    RAWBayerSource bayerMetadata_;
    std::array<float, 4> bayerDaylightWB_{};
    bool bayerMetadataReady_ = false;
    RAWBayerSource cfaMetadata_;
    std::array<float, 4> cfaDaylightWB_{};
    bool cfaMetadataReady_ = false;
};

}
