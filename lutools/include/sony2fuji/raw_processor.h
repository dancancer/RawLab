#pragma once

#include "sony2fuji/camera_input_profile.h"
#include "sony2fuji/common.h"
#include "sony2fuji/lens_correction.h"
#include <string>
#include <memory>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

namespace sony2fuji {

struct HDRCameraProfile;

enum class BayerDemosaicMethod {
    Legacy,
    VNG,
    DHT,
    AAHD,
    // 处理版本 4：VNG 与 AAHD 各插值一次，按照片自身噪声逐像素混合（平坦噪声区取 VNG，纹理取 AAHD）。
    // 只作用于普通三色 Bayer（非 SuperCCD）；AAHD 保留为单独的选项，供测试对照。
    DualAAHDVNG
};

enum class XTransDemosaicMethod {
    Markesteijn = 0,
    // 处理版本 5：从原始马赛克盲估并单遍对齐红蓝径向横向色差，再执行 8 方向局部最小二乘亮度-双色差解调与导向残差精修。
    AlignedFreqLslc = 1
};

enum class XTransFallbackReason : int32_t {
    None = 0,
    UnrecognizedPattern = 1,
    ImageTooSmall = 2,
    OutOfMemory = 3,
    InternalError = 4
};

enum class X3fMode { Legacy = 0, Normal = 1 };

enum class RawCfaKind : int32_t {
    Unknown = 0,
    Bayer = 1,
    XTrans = 2,
    LinearRaw = 3,
    Foveon = 4,
    FourColor = 5,
    SuperCcd = 6,
    Other = 7
};

enum class CaptureSharpeningRadiusMode : int32_t {
    V4Legacy = 0,
    Auto = 1,
    Manual = 2
};

enum class CaptureSharpeningThresholdMode : int32_t {
    Auto = 0,
    Manual = 1
};

enum class CaptureSharpeningAutoSource : int32_t {
    None = 0,
    ExifDiffractionAndImage = 1,
    ExifDiffractionOnly = 2,
    ImageOnly = 3,
    FallbackBaseline = 4
};

struct CaptureSharpeningConfig {
    bool enabled = true;
    CaptureSharpeningRadiusMode radiusMode = CaptureSharpeningRadiusMode::V4Legacy;
    float radius = 0.80f;
    CaptureSharpeningThresholdMode thresholdMode = CaptureSharpeningThresholdMode::Auto;
    float threshold = 50.0f;
    int iterations = 3;
    bool antiRinging = true;
    float cornerBoost = 0.0f;

    bool isValid() const noexcept {
        const bool validRadiusMode =
            radiusMode == CaptureSharpeningRadiusMode::V4Legacy ||
            radiusMode == CaptureSharpeningRadiusMode::Auto ||
            radiusMode == CaptureSharpeningRadiusMode::Manual;
        const bool validThresholdMode =
            thresholdMode == CaptureSharpeningThresholdMode::Auto ||
            thresholdMode == CaptureSharpeningThresholdMode::Manual;
        return validRadiusMode && validThresholdMode &&
            std::isfinite(radius) && radius >= 0.40f && radius <= 1.50f &&
            std::isfinite(threshold) && threshold >= 0.0f && threshold <= 100.0f &&
            iterations >= 1 && iterations <= 10 &&
            std::isfinite(cornerBoost) && cornerBoost >= 0.0f && cornerBoost <= 0.50f;
    }

    bool isLegacyV4Default() const noexcept {
        return enabled &&
            radiusMode == CaptureSharpeningRadiusMode::V4Legacy &&
            std::abs(radius - 0.80f) <= 1e-5f &&
            thresholdMode == CaptureSharpeningThresholdMode::Auto &&
            std::abs(threshold - 50.0f) <= 1e-5f &&
            iterations == 3 &&
            antiRinging &&
            std::abs(cornerBoost) <= 1e-6f;
    }

    bool isLegacyV4SimpleOff() const noexcept {
        return !enabled &&
            radiusMode == CaptureSharpeningRadiusMode::V4Legacy &&
            std::abs(radius - 0.80f) <= 1e-5f &&
            thresholdMode == CaptureSharpeningThresholdMode::Auto &&
            std::abs(threshold - 50.0f) <= 1e-5f &&
            iterations == 3 &&
            antiRinging &&
            std::abs(cornerBoost) <= 1e-6f;
    }

    bool operator==(const CaptureSharpeningConfig& other) const noexcept {
        return enabled == other.enabled &&
            radiusMode == other.radiusMode &&
            radius == other.radius &&
            thresholdMode == other.thresholdMode &&
            threshold == other.threshold &&
            iterations == other.iterations &&
            antiRinging == other.antiRinging &&
            cornerBoost == other.cornerBoost;
    }

    bool operator!=(const CaptureSharpeningConfig& other) const noexcept {
        return !(*this == other);
    }
};

enum class ProbeSizeResult {
    Probed,
    DeferredPostDecode,
    Unsupported,
    OpenFailed,
};

struct RawIdentificationMetadata {
    std::string cameraMake;
    std::string cameraModel;
    std::string lensModel;
    float focalLengthMm = 0.0f;
    uint32_t identifiedWidth = 0;
    uint32_t identifiedHeight = 0;
    int orientation = -1; // LibRaw sizes.flip in [0, 7], or -1 when unavailable
    float iso = 0.0f;
    float aperture = 0.0f;
    float shutterSeconds = 0.0f;
    bool hasBaselineExposure = false;
    float baselineExposureEv = 0.0f;
    std::string errorMessage;
};

// 有效 sensor 区域，尚未白平衡或旋转。相机标定与原始 RAW 一起保存。
struct RAWBayerSource {
    int width = 0, height = 0, flip = 0;
    std::vector<uint16_t> pixels;
    std::array<int, 4> pattern{};
    int cfaPeriod = 2; // 2 = Bayer 2x2, 6 = Fuji X-Trans 6x6
    std::array<uint8_t, 36> xtransPattern{}; // row-major 6x6 color index in {0=R, 1=G, 2=B}
    std::array<float, 4> black{}, whiteBalance{};
    float white = 0, iso = 0, shutterSeconds = 0;
    unsigned rawBits = 0, sonyRawType = 0;
    std::string cameraModel;
    std::array<std::array<float, 3>, 3> cameraCalibration{}, cameraToSrgb{};
    bool isXTrans() const noexcept { return cfaPeriod == 6; }
};

// 只在一次 process 调用中覆盖内存像素，不修改源文件或保留的解包数据。
struct RAWBayerOverride {
    int width = 0, height = 0;
    std::vector<float> normalizedMosaic;
    // 未旋转 sensor 坐标；已白平衡并以绿色归一化的相机通道线性修正。
    std::vector<RGB> cameraCorrection;
    bool protectSensorHighlights = false;
    float blend = 1.0f;
};

struct CaptureSharpeningGpuRequest {
    uint16_t (*image)[4] = nullptr;
    int width = 0;
    int height = 0;
    float lumaWeights[3]{};
    const uint8_t* clipBits = nullptr;
    size_t clipRowBytes = 0;
    float sigma = 0.8f;
    int iterations = 3;
    float maskLow = 2.0f;
    float maskHigh = 4.0f;
    float rangeTolerance = 0.0f;
    int clipGuardRadius = 3;
    int bandRows = 0;
    float cornerBoost = 0.0f;
    float noiseA = 0.0f;
    float noiseB = 0.0f;
    float detailNoiseResponse = 0.0f;
    bool collectStats = false;
};

struct CaptureSharpeningGpuResult {
    bool applied = false;
    bool partialMutation = false;
    ErrorCode errorCode = ErrorCode::ProcessingError;
    double meanMask = 0.0;
    int bands = 0;
    size_t clippedPixels = 0;
};

using CaptureSharpeningGpuFn = bool (*)(
    const CaptureSharpeningGpuRequest& request,
    CaptureSharpeningGpuResult* result,
    void* context);

/**
 * @brief RAW 处理选项
 */
struct RAWProcessOptions {
    X3fMode x3fMode = X3fMode::Legacy;
    bool legacySonyCrop = false; // for callers that open a second RAW processor
    bool useAutoWhiteBalance;   // 使用自动白平衡
    bool useCameraWhiteBalance; // 使用相机白平衡
    bool useCustomWhiteBalance;
    bool useTemperatureWhiteBalance;
    float temperature, tint;
    float customWhiteBalance[4];
    float exposure;             // 曝光补偿 (EV)
    float brightness;           // 亮度调整
    bool outputLinear;          // 输出线性数据 (不应用 gamma)
    bool outputAces;            // 输出 ACES 色彩空间
    bool outputAdobe;
    int outputBitsPerSample;    // 8/16 display precision; linear working data stays float
    bool halfSize;              // LibRaw half-resolution demosaic for interactive previews
    int rawNoiseReduction;      // FBDD: 0 off, 1 light, 2 full; requires Bayer RAW
    BayerDemosaicMethod bayerDemosaic; // 非 Bayer 保留各自插值路径
    XTransDemosaicMethod xTransDemosaic = XTransDemosaicMethod::Markesteijn; // 三色 6x6 X-Trans 插值方法
    bool matchEmbeddedPreviewExposure; // Optional JPEG-based approximation, not the default
    bool matchPreviewAfterDisplay = false; // 匹配时把 neutralDisplay 的压暗算进去
    bool applyBaselineExposure; // Scene default + DNG BaselineExposure; ignored by preview match
    std::shared_ptr<const LensCorrectionDatabase> lensDatabase;
    LensCorrectionOptions lensCorrection;
    const RAWBayerOverride* bayerOverride = nullptr;
    const HDRCameraProfile* hdrCameraProfile = nullptr;
    // WP4: Scene-linear DCP camera input profile (SDR ordinary RAW, processingVersion >= 4 only).
    int processingVersion = 0;
    // 是否为反复调节保留去马赛克结果。一次性解码（相机 HDR）关闭，不多占内存。
    bool keepDemosaicCache = true;
    const CameraInputProfile* inputProfile = nullptr;
    InputProfileOptions inputProfileOptions{};
    // 处理版本 4 的捕获锐化（“RAW 细节优化”），CPU 阶段。只作用于整幅 Bayer 与 X-Trans 解码；
    // 半尺寸交互代理、AI Bayer 替换以及其他传感器类型（LinearRaw、四色、SuperCCD、
    // Foveon/X3F、非方形像素）跳过；相机 HDR 的 D65 配置（hdrCameraProfile）使用配置矩阵照常锐化。
    // 调用方只在 v4 时打开。
    bool captureSharpening = false;
    CaptureSharpeningConfig captureSharpeningConfig{};
    CaptureSharpeningGpuFn captureSharpeningGpuFn = nullptr;
    void* captureSharpeningGpuContext = nullptr;
    bool captureSharpeningForceGpu = false;

    RAWProcessOptions()
        : useAutoWhiteBalance(false)
        , useCameraWhiteBalance(true)
        , useCustomWhiteBalance(false)
        , useTemperatureWhiteBalance(false)
        , temperature(6500), tint(0)
        , customWhiteBalance{1.0f, 1.0f, 1.0f, 1.0f}
        , exposure(0.0f)
        , brightness(1.0f)
        , outputLinear(true)
        , outputAces(false)
        , outputAdobe(false)
        , outputBitsPerSample(16)
        , halfSize(false)
        , rawNoiseReduction(0)
        , bayerDemosaic(BayerDemosaicMethod::Legacy)
        , xTransDemosaic(XTransDemosaicMethod::Markesteijn)
        , matchEmbeddedPreviewExposure(false)
        , applyBaselineExposure(true)
    {}
};

// 最近一次 process() 的捕获锐化结果，供测试与诊断。
struct RAWCaptureSharpeningReport {
    bool requested = false;   // options.captureSharpening && options.captureSharpeningConfig.enabled
    bool eligible = false;    // 输入与解码方式在适用范围内
    bool applied = false;     // 阶段实际运行并写回
    int noiseTiles = 0;
    size_t clippedPixels = 0;  // 3×3 邻域内有饱和原始样本的像素数（外扩 3 像素之前）
    double meanMask = 0;
    float appliedSigma = 0.0f;
    float estimatedAutoSigma = 0.0f;
    float diffractionSigma = 0.0f;
    float imageSigma = 0.0f;
    float pixelPitchUm = 0.0f;
    float aperture = 0.0f;
    CaptureSharpeningAutoSource autoSource = CaptureSharpeningAutoSource::None;
    float cornerBoost = 0.0f;
    int iterations = 0;
};

// 最近一次 process() 的 v4 双去马赛克结果，供测试与诊断。
struct RAWDualDemosaicReport {
    bool requested = false;     // options.bayerDemosaic == DualAAHDVNG
    bool applied = false;       // 两次插值都跑完并已混合
    bool reusedNoise = false;   // 噪声参数取自同一照片、同一白平衡请求先前的整幅解码
    float noiseA = 0, noiseB = 0;   // VNG 亮度噪声 varY = a·Y + b（线性 sRGB，按绿通道归一）
    float kPixel = 0, kWindow = 0;  // 平坦样块上的能量标定中位数
    int flatTiles = 0;
    bool constantNoiseFallback = false;
    double meanWeight = 0;      // 平均 AAHD 权重
    double aahdShare = 0;       // 权重为 1 的像素比例
    double vngShare = 0;        // 权重为 0 的像素比例
};

// 最近一次 process() 的 v5 富士 X-Trans 盲估对齐去马赛克结果，供测试与内部诊断。
struct RAWXTransDemosaicReport {
    bool requested = false;
    bool applied = false;
    bool reusedCaEstimate = false;
    bool redCaApplied = false;
    bool blueCaApplied = false;
    float redA1 = 0.0f;
    float redA3 = 0.0f;
    float redA5 = 0.0f;
    float redMaxRho = 0.0f;
    float blueA1 = 0.0f;
    float blueA3 = 0.0f;
    float blueA5 = 0.0f;
    float blueMaxRho = 0.0f;
    float redInlierWeightFrac = 0.0f;
    float blueInlierWeightFrac = 0.0f;
    float redSplitDiff071 = 0.0f;
    float redSplitDiff100 = 0.0f;
    float blueSplitDiff071 = 0.0f;
    float blueSplitDiff100 = 0.0f;
    bool redRejectedBySplit = false;
    bool blueRejectedBySplit = false;
    int redInliers = 0;
    int blueInliers = 0;
    // 0..3 为四段半径 (0.12-0.35, 0.35-0.55, 0.55-0.75, 0.75-1.00)，4..7 为左/右/上/下四个方位半边（对齐前/后加权中位错位，像素）。
    std::array<float, 8> redZoneBefore{};
    std::array<float, 8> redZoneAfter{};
    std::array<int, 8> redZoneCount{};
    std::array<float, 8> blueZoneBefore{};
    std::array<float, 8> blueZoneAfter{};
    std::array<int, 8> blueZoneCount{};
    float noiseSigmaG = 0.0f;
    float caEstimateMs = 0.0f;
    XTransFallbackReason fallbackReason = XTransFallbackReason::None;
};

// 最近一次 process() 的 WP4 DCP 输入校准报告，供测试与诊断。
struct RAWInputProfileReport {
    bool requested = false;
    bool applied = false;
    bool usedForwardMatrix = false;
    bool appliedHueSatMap = false;
    bool appliedLookTable = false;
    bool appliedToneCurve = false;
    double resolvedTemperatureK = 0.0;
    double weight1 = 0.0;
    uint64_t outOfProPhotoPixels = 0;
};

/**
 * @brief RAW 文件处理器
 *
 * 使用 libraw 解码 Sony RAW 文件
 */
class RAWProcessor {
public:
    RAWProcessor();
    explicit RAWProcessor(bool legacySonyCrop);
    ~RAWProcessor();

    // 禁止拷贝
    RAWProcessor(const RAWProcessor&) = delete;
    RAWProcessor& operator=(const RAWProcessor&) = delete;

    /**
     * @brief 加载 RAW 文件
     * @param filepath RAW 文件路径
     * @return 错误码
     */
    ErrorCode loadFile(const std::string& filepath);
    // Normal X3F 只让 LibRaw 识别元数据，像素由专用解码器读取；切回 Legacy 时再解包。
    ErrorCode loadFile(const std::string& filepath, X3fMode mode);
    // 能力探测只识别元数据，不解包 RAW 像素。
    ErrorCode inspectFile(const std::string& filepath);
    // Probes the oriented native output canvas from RAW/DNG metadata without unpacking pixels.
    static ProbeSizeResult probeOutputSize(const std::string& filepath, bool legacySonyCrop,
                                           uint32_t& width, uint32_t& height,
                                           X3fMode x3fMode = X3fMode::Legacy);
    // Compare the two inset rectangles before fitting an automatic color migration.
    static ErrorCode sonyFramingChanged(const std::string& filepath, bool& changed);
    // Inspects a supported camera HDR source without unpacking the mosaic.
    ErrorCode inspectCameraHDR(const std::string& filepath, int& width, int& height, uint64_t& sensorPixels);
    bool supportsHDRCameraProfile(const HDRCameraProfile& profile) const;
    bool supportsCameraInputProfile(const CameraInputProfile& profile,
                                    CameraInputProfileError* reason = nullptr) const;
    ErrorCode unpackInspectedCameraHDR();

    /**
     * @brief 处理 RAW 数据并转换为 ImageData
     * @param options 处理选项
     * @param output 输出图像数据
     * @return 错误码
     */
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
    // Estimates scene/preview-matched baseline EV via camera-WB demosaic without building a full ImageData.
    // Uses half-size Bayer demosaic only when options.halfSize is true and rawNoiseReduction == 0;
    // otherwise (including any FBDD level > 0) runs a full-size decode, so switching FBDD under custom WB
    // incurs an extra full-size decode to re-estimate the anchor.
    ErrorCode estimatePreviewExposure(const RAWProcessOptions& options, float& outBaselineEV);
    ErrorCode readBayerSource(const RAWProcessOptions& options, RAWBayerSource& output);
    bool getBayerMetadata(RAWBayerSource& output) const;
    ErrorCode readCfaSource(const RAWProcessOptions& options, RAWBayerSource& output);
    bool getCfaMetadata(RAWBayerSource& output) const;

    /**
     * @brief 获取原始图像信息
     */
    int getWidth() const;
    int getHeight() const;
    // Full-resolution canvas from LibRaw, including source orientation.
    std::pair<int, int> getNativeOutputSize() const;
    std::string getCameraMake() const;
    std::string getCameraModel() const;
    // Legacy name: returns the last processed image's working space, not sensor RGB.
    ColorSpace getNativeColorSpace() const;
    float getPreviewExposureEV() const;
    float getBaselineExposureEV() const;
    float getMetadataExposureEV() const;
    float getFocalLength35mm() const;
    bool getAsShotWhiteBalance(float& temperature, float& tint) const;
    bool getAsShotWhiteBalanceMultipliers(float multipliers[3]) const;
    bool computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3]) const;
    bool computeTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3],
                                                   const CameraInputProfile* inputProfile) const;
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
    static ErrorCode readLensMetadata(const std::string& filepath, LensMetadata& metadata);
    // Identification metadata only (no pixel unpack); routes through the shared RAW open helper.
    static ErrorCode inspectIdentificationMetadata(const std::string& filepath, RawIdentificationMetadata& metadata);
    LensCorrectionReport getLensCorrectionReport() const;
    RAWCaptureSharpeningReport getCaptureSharpeningReport() const;
    RAWDualDemosaicReport getDualDemosaicReport() const;
    RAWXTransDemosaicReport getXTransDemosaicReport() const;
    RAWInputProfileReport getInputProfileReport() const;

    /**
     * @brief 获取相机色彩矩阵 (Camera RGB -> XYZ)
     * 用于色彩空间转换
     */
    bool getCameraColorMatrix(float matrix[3][3]) const;
    bool getLastRgbCam(float matrix[3][3]) const;
    bool getLastWbUsed(float multipliers[3]) const;
    bool getWhiteBalanceCalibration(
        double first[3][3],
        double second[3][3],
        double& firstTemperature,
        double& secondTemperature
    ) const;

private:
    class Impl;
    std::unique_ptr<Impl> pImpl_;
};

/**
 * @brief 图像编码器
 *
 * 将 ImageData 保存为 JPEG/PNG/TIFF/DNG
 */
enum class ExportColorSpace : uint32_t;

class ImageEncoder {
public:
    /**
     * @brief 保存图像
     * @param image 图像数据
     * @param filepath 输出文件路径
     * @param format 输出格式
     * @param quality JPEG 质量 (1-100, 仅用于 JPEG)
     * @return 错误码
     * @note 取消语义：装了取消回调（processing_cancellation.h 的 scope/会话回调）时，
     *       取消以重抛 ProcessingCancelled 结束本次保存——ErrorCode 没有 Cancelled
     *       取值，取消不会退化成通用错误码；直接链本库的调用方必须捕获
     *       ProcessingCancelled。FFI 层把它映射为 SONY2FUJI_STATUS_CANCELLED。
     */
    static ErrorCode saveImage(
        const ImageData& image,
        const std::string& filepath,
        OutputFormat format,
        int quality = 95
    );

    static ErrorCode saveImage(
        const ImageData& image,
        const std::string& filepath,
        OutputFormat format,
        int quality,
        ExportColorSpace colorSpace
    );

    /**
     * @brief 保存为 JPEG
     * @note 取消语义同 saveImage：取消重抛 ProcessingCancelled，不退化成错误码。
     */
    static ErrorCode saveJPEG(
        const ImageData& image,
        const std::string& filepath,
        int quality = 95
    );

    static ErrorCode saveJPEG(
        const ImageData& image,
        const std::string& filepath,
        int quality,
        ExportColorSpace colorSpace
    );

    struct PngMetadata {
        std::vector<uint8_t> exif;
        std::string iccProfileName;
        std::vector<uint8_t> iccProfile;
    };

    /**
     * @brief 保存为 PNG
     * @note 取消语义同 saveImage：取消重抛 ProcessingCancelled，不退化成错误码。
     */
    static ErrorCode savePNG(
        const ImageData& image,
        const std::string& filepath,
        const PngMetadata* metadata = nullptr
    );

    static ErrorCode savePNG(
        const ImageData& image,
        const std::string& filepath,
        const PngMetadata* metadata,
        ExportColorSpace colorSpace
    );

    // 将 float [0,1] 转换为 uint16_t
    static uint16_t floatToUint16(float value);

private:
    // 将 float [0,1] 转换为 uint8_t
    static uint8_t floatToUint8(float value);
};

} // namespace sony2fuji
