#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"
#include "sony2fuji/lens_correction.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"
#include "domain/gpu_plan/gpu_execution_report.h"
#include "base/hdr_progress.h"
#include "domain/color/hsl_probe.h"
#include "codecs/raw/preview_exposure.h"
#include "base/processing_cancellation.h"
#include "domain/recipe/processing_migration.h"
#include "domain/recipe/render_params.h"
#include "domain/effects/wavelet_cache.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace sony2fuji {

enum class AutoAdjustScene : int32_t;
struct AutoAdjustReport;
struct CanonicalEditState;
struct CanonicalSdrRecipe;
struct PipelineEditState;
struct PipelineFieldCaches;
struct PipelineRawCache;
class PipelineRenderEngine;
struct PipelineRuntimeState;
struct PipelineViewportCache;

enum class RenderBackend : int32_t {
    Cpu = 0,
    Metal = 1,
    Gles = 2,
    D3d11 = 3
};

enum class UnsupportedReason : int32_t {
    None = 0,
    ForceGpu = 1
};

enum class GpuFallbackReason : int32_t {
    None = 0,
    BasicV3Controls = 1,
    Atmosphere = 2,
    Curves = 3,
    C5Wavelet = 4,
    DcpLook = 5,
    LutContract = 6,
    Geometry = 7,
    DisplayInput = 8,
    GpuDisabled = 9,
    NoAdapter = 10,
    Cooldown = 11,
    DeviceError = 12,
    FilterError = 13,
    UnsupportedCapability = 14,
    VramBudget = 15
};

enum class LookFormat : int32_t {
    Unknown = 0,
    Cube = 1,
    Rlook = 2,
    Vlt = 3
};

enum class MigrationDisposition : int32_t {
    Unchanged = 0,
    Accepted = 1,
    Rejected = 2
};

enum class AiBackendPreference : int32_t {
    Cpu = 0,
    CoreML = 1,
    Auto = 2,
    DirectML = 3
};

struct AiDenoiseConfig {
    bool enabled = false;
    AiBackendPreference backend = AiBackendPreference::Auto;
    std::string modelDirectory;
    std::string cacheDirectory;
};

struct ProcessingMigrationResult {
    int32_t sourceVersion = 0;
    int32_t targetVersion = 3;
    MigrationDisposition disposition = MigrationDisposition::Unchanged;
    uint32_t evaluationCount = 0;
    MigrationParameters fitted{};
    MigrationQuality quality{};
};

struct RecipeWbRequest {
    std::string inputPath;
    ProcessingVersion processingVersion = ProcessingVersion::Legacy;
    X3fMode x3fMode = X3fMode::Legacy;
    RawExposureMode exposureMode = RawExposureMode::Scene;
    bool recipeActive = false;
    float recipeStrength = 1.0f;
    bool customWb = false;
    float temperature = 6500.0f;
    float tint = 0.0f;
};

struct RecipeWbResult {
    RenderWhiteBalanceMode wbMode = RenderWhiteBalanceMode::Camera;
    float temperature = 6500.0f;
    float tint = 0.0f;
    float cameraTemperature = 0.0f;
    float cameraTint = 0.0f;
    bool cameraCalibrated = false;
};

enum class WbProbeAvailability : int32_t {
    Available = 0,
    Overexposed = 1,
    Outside = 2,
    Unavailable = 3
};

struct WbProbeQuery {
    float normX = 0.0f;
    float normY = 0.0f;
    uint32_t windowSize = 3;
};

struct WbProbeResult {
    WbProbeAvailability availability = WbProbeAvailability::Unavailable;
    uint32_t validPixelCount = 0;
    uint32_t rejectedOverexposedCount = 0;
    float temperature = 6500.0f;
    float tint = 0.0f;
    std::array<float, 3> sampledRgb{};
    std::array<float, 3> wbMul{1.0f, 1.0f, 1.0f};
};

class Pipeline {
public:
    using AiProgressCallback = std::function<bool(int32_t phase, uint64_t completed, uint64_t total)>;

    Pipeline();
    ~Pipeline();
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    static RenderStatus validateLook(const char* path, LookFormat* format, uint32_t* formatVersion);
    static int32_t inspectLutColor(const char* path);

    static bool x3fAvailable();
    static RenderStatus x3fDefaultMode(const char* inputPath, X3fMode& outMode);

    static bool aiAvailable();
    static bool aiHardwareAvailable();
    static std::string aiDevicesJson();
    static bool hdrCameraAiAvailable();

    static RenderStatus sampleToneCurve(const ToneCurveConfig& config, const double* x, double* y, uint32_t count);
    static RenderStatus sampleToneCurveV2(
        const ToneCurveConfig& config,
        const ToneCurveParametricConfig* parametric,
        const double* x,
        double* y,
        uint32_t count
    );
    static RenderStatus sampleToneCurveV3(
        const std::array<ToneCurveConfig, 4>& curves,
        const ToneCurveParametricConfig& parametric,
        ToneCurveAlgorithm algorithm,
        bool applyToLuminosity,
        float sCurve,
        uint32_t channel,
        bool includeParametric,
        const double* x,
        double* y,
        uint32_t count
    );

    RenderStatus applyParams(const char* recipeJson);
    RenderStatus applyParams(const CanonicalSdrRecipe& recipe);
    RenderStatus applyEditState(const CanonicalEditState& state, bool preserveUnsetAiBlend = false);
    RenderStatus applyEditStateHdr(const CanonicalEditState& state);
    RenderStatus applyEditStateJson(const char* editStateJson);
    RenderStatus applyEditStateBinary(const void* frameBytes, size_t byteSize);

    uint64_t editStateRevision() const noexcept;
    bool hasCommittedEditState() const noexcept;
    bool getCommittedEditState(CanonicalEditState& outState) const;
    bool getCommittedHdrState(CanonicalEditState& outState) const;
    bool requireSdrCommittedState(CanonicalEditState& outState) const;

    void setCancellation(int32_t (*callback)(void*), void* context);
    ProcessingCancellation getCancellation() const noexcept;
    void setHdrProgress(void (*callback)(void*, uint32_t, uint32_t), void* context);
    HdrProgress getHdrProgress() const noexcept;

    void setGpuConfig(GpuMode mode);
    static GpuMode resolveEffectiveGpuMode(GpuMode mode) noexcept;
    GpuMode gpuMode() const noexcept { return gpuConfig_.mode; }

    RenderStatus setProcessingVersion(ProcessingVersion version);
    ProcessingVersion processingVersion() const noexcept;
    bool usesLegacySonyCrop() const noexcept;

    struct ViewportRoiConfig {
        bool enabled = false;
        double normX0 = 0.0;
        double normY0 = 0.0;
        double normX1 = 1.0;
        double normY1 = 1.0;
        uint32_t maxOutputLongEdge = 2048;
    };

    struct ViewportRoiResult {
        bool active = false;
        uint32_t nativeX0 = 0;
        uint32_t nativeY0 = 0;
        uint32_t nativeX1 = 0;
        uint32_t nativeY1 = 0;
        uint32_t fullNativeWidth = 0;
        uint32_t fullNativeHeight = 0;
    };

    void setInteractivePreview(bool enabled) noexcept;
    void setViewportPreview(bool enabled) noexcept;
    void setRetainCachesAcrossExactRender(bool enabled) noexcept;
    RenderStatus setViewportRoi(const ViewportRoiConfig& roi) noexcept;
    ViewportRoiResult viewportRoiResult() const noexcept;

    RenderBackend lastBackend() const noexcept;
    void didRenderCpu() noexcept;
    void didRenderBackend(RenderBackend backend) noexcept;
    UnsupportedReason unsupportedReason() const noexcept;
    GpuFallbackReason gpuFallbackReason() const noexcept;
    GpuExecutionReport gpuExecutionReport() const noexcept;
    const std::string& gpuError() const noexcept;
    const std::string& processingError() const noexcept;
    uint64_t rawDecodeCount() const noexcept;
    uint64_t demosaicCount() const noexcept;
    bool hasWarmCaptureSharpeningCache() const noexcept;
    uint64_t previewAnchorEstimateCount() const noexcept;
    void didDecodeRaw() noexcept;
    uint64_t dehazeAnalysisBuilds() const noexcept;
    uint64_t clarityFieldBuilds() const noexcept;
    uint64_t maskClarityFieldBuilds() const noexcept;
    uint64_t textureV5FieldBuilds() const noexcept;
    size_t textureV5FieldCapacityBytes() const noexcept;
    uint64_t viewportResizeBuilds() const noexcept;
    uint64_t metalSourceUploads() const noexcept;
    uint64_t metalCommandBuffers() const noexcept;
    bool metalLastRenderResident() const noexcept;
    bool metalLastSourceZeroCopy() const noexcept;
    bool metalLastUsedPrecompiledLibrary() const noexcept;
    size_t metalSourceCacheBytes() const noexcept;
    size_t metalWorkspaceBytes() const noexcept;
    PipelineRuntimeState* runtime() noexcept { return runtime_.get(); }
    const PipelineRuntimeState* runtime() const noexcept { return runtime_.get(); }

    void setRawExposureMode(RawExposureMode mode) noexcept;
    void setRawNoiseReduction(int32_t level) noexcept;
    RenderStatus setChromaDenoise(int32_t mode);
    RenderStatus setWaveletDenoise(bool enabled, float luma, float chroma, float coarse);

    RenderStatus getRawNoiseReductionSupport(int32_t& supported) const;
    RenderStatus getRawSourceInfo(RawCfaKind& cfaKind, uint32_t& capabilities) const;
    RenderStatus getCaptureSharpeningReport(RAWCaptureSharpeningReport& outReport) const;
    void setHdrCaptureSharpeningReport(const RAWCaptureSharpeningReport* report) noexcept;
    RenderStatus renderCaptureSharpeningMaskPreview(
        const char* inputPath,
        float normX0,
        float normY0,
        float normX1,
        float normY1,
        uint32_t maxOutputLongEdge,
        OwnedPixelBuffer& outRgba8);
    RenderStatus getRawExposure(float& baselineEv, float& metadataEv) const;
    RenderStatus getRawWhiteBalance(float& temperature, float& tint) const;
    RenderStatus getEffectiveRawWhiteBalance(float& temperature, float& tint) const;
    RenderStatus resolveRecipeWhiteBalance(const RecipeWbRequest& request, RecipeWbResult& result);

    RenderStatus setPhotoEffects(const PhotoEffectsOptions& options);
    RenderStatus setHsl(const HslOptions& options);
    RenderStatus setToneControls(const ToneControlsOptions& options);
    RenderStatus setAtmosphere(const AtmosphereOptions& options);
    RenderStatus setColorGrading(const ColorGradingOptions& options);
    RenderStatus setCameraCalibration(const CameraCalibrationOptions& options);
    RenderStatus setPointColor(const PointColorOptions& options);
    RenderStatus setSelectiveColor(const SelectiveColorOptions& options);
    RenderStatus setBwMixer(const BwMixerOptions& options);
    RenderStatus setSharpenV2(const SharpenV2Options& options);
    RenderStatus setDefringe(const DefringeOptions& options);
    RenderStatus setFilmOptics(const FilmOpticsOptions& options);
    RenderStatus setAnalog(const AnalogOptions& options);
    RenderStatus setToneCurve(const ToneCurveConfig& config);
    RenderStatus setToneCurves(const ToneCurveConfig& master, const std::array<ToneCurveConfig, 3>& channels);
    RenderStatus setToneCurvesV2(
        const ToneCurveConfig& master,
        const std::array<ToneCurveConfig, 3>& channels,
        bool applyToLuminosity,
        const ToneCurveParametricConfig& parametric
    );
    RenderStatus setAiDenoiseBlend(float strength) noexcept;

    static bool isNormalX3f(const char* inputPath, X3fMode mode);
    RenderStatus setX3fMode(X3fMode mode);
    void clearX3fError() noexcept;
    const std::string& x3fError() const noexcept;

    void ensureLensDatabase();
    std::shared_ptr<const LensCorrectionDatabase> lensDatabaseShared();
    RenderStatus setLensDatabase(const char* path);
    RenderStatus setLensCorrection(bool distortion, bool tca, bool autoCrop, bool vignetting, const char* profileId, size_t maxProfileIdBytes);
    const LensCorrectionReport& lensReport() const noexcept;
    RenderStatus inspectLensFile(const char* inputPath, LensCorrectionReport& report, std::vector<LensProfile>* outProfiles);
    RenderStatus inspectLensMetadata(const LensMetadata& metadata, LensCorrectionReport& report, std::vector<LensProfile>* outProfiles);
    void clearDisplayLensMetadata();
    void setDisplayLensMetadata(LensMetadata metadata, int orientation);
    std::shared_ptr<const LensCorrectionTransform> lensTransformForFocusPoint(
        const char* inputPath,
        uint32_t activeW,
        uint32_t activeH
    );

    RenderStatus setGeometry(const GeometryOptions& options);
    RenderStatus setPerspective(float horizontal, float vertical);
    RenderStatus getGeometrySize(uint32_t& width, uint32_t& height) const;
    void clearGeometrySize() noexcept;

    bool aiEnabled() const noexcept;
    uint8_t aiDenoiseMode() const noexcept;
    bool captureSharpeningActive(bool allowAI = true) const noexcept;
    RenderStatus setAiDevice(const char* deviceId);
    std::string aiDiagnosticsJson() const;
    RenderStatus setAiDenoise(const AiDenoiseConfig& config);
    std::string aiError() const;
    std::string aiBackend() const;
    RenderStatus prepareAi(const RenderParams& params, const AiProgressCallback& progress);
    void prepareHdrCameraAi(const char* path, uint64_t fileBytes, const AiProgressCallback& progress);
    std::string hdrCameraAiKey(const char* path);
    RAWBayerOverride loadHdrCameraAi(const std::string& key, const RAWBayerSource& metadata);

    WaveletCacheDiagnostics waveletCacheDiagnostics() const;
    PreviewExposureDiagnostics previewExposureDiagnostics() const;
    uint64_t basicToneFieldBuildCount() const noexcept;
    uint64_t basicToneFieldFullLoadCount() const noexcept;

    struct RenderExecutionOptions {
        RenderInputType inputType = RenderInputType::Raw;
        PixelBufferFormat inputPixelFormat = PixelBufferFormat::RGB8;
        std::string inputPath;
        const void* inputPixels = nullptr;
        uint32_t inputWidth = 0;
        uint32_t inputHeight = 0;
        ColorSpace inputColorSpace = ColorSpace::sRGB;
        bool inputIsLinear = false;

        RenderIntent intent = RenderIntent::Preview;
        RenderSizeMode sizeMode = RenderSizeMode::Native;
        uint32_t targetWidth = 0;
        uint32_t targetHeight = 0;
        uint32_t longEdge = 0;
        uint32_t shortEdge = 0;
        uint32_t previewLongEdge = 0;

        bool interactivePreview = false;
        bool viewportPreview = false;
        ViewportRoiConfig viewportRoi{};

        RenderOutputTarget outputTarget = RenderOutputTarget::Buffer;
        RenderOutputFormat outputFormat = RenderOutputFormat::PNG;
        std::string outputPath;
        uint32_t jpegQuality = 95;
        bool includeLocation = false;
        bool includeSerialNumbers = false;
        const GpuSurfaceDesc* gpuSurface = nullptr;
        GpuRenderStatsRequest* gpuStats = nullptr;
    };

    struct FastFullResGpuQuery {
        RenderInputType inputType = RenderInputType::Raw;
        uint32_t inputWidth = 0;
        uint32_t inputHeight = 0;
        uint32_t maxPixels = 0;
        std::string inputPath;
    };

    RenderStatus supportsFastFullResGpu(
        const FastFullResGpuQuery& query,
        const char* editStateJson,
        bool& outSupported
    ) const;

    RenderStatus process(const RenderParams& params, OwnedPixelBuffer* outBuffer);
    RenderStatus processToImageData(const RenderParams& params, ImageData& outImage);
    RenderStatus previewLutCompatibility(const RenderParams& params, const char* configuration, OwnedPixelBuffer& outBuffer);
    RenderStatus createHslProbe(const RenderParams& params, uint64_t sourceRevision, uint64_t requestRevision, HslProbeData& outProbe);
    RenderStatus sampleWbProbe(const RenderParams& params, const WbProbeQuery& query, WbProbeResult& outResult);
    RenderStatus estimateAutoExposure(const RenderParams& params, float& outExposureEv);
    RenderStatus estimateAutoAdjust(const RenderParams& params, AutoAdjustScene scene, AutoAdjustReport& outReport);
    RenderStatus migrateProcessing(const RenderParams& params, ProcessingMigrationResult& outResult) const;

    RenderStatus renderWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        OwnedPixelBuffer* outBuffer,
        ViewportRoiResult* outRoi = nullptr
    );
    RenderStatus renderToImageDataWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        ImageData& outImage
    );
    RenderStatus createHslProbeWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        uint64_t sourceRevision,
        uint64_t requestRevision,
        HslProbeData& outProbe
    );
    RenderStatus estimateAutoExposureWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        float& outExposureEv
    );
    RenderStatus estimateAutoAdjustWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        AutoAdjustScene scene,
        AutoAdjustReport& outReport
    );
    RenderStatus sampleWbProbeWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        const WbProbeQuery& query,
        WbProbeResult& outResult
    );
    RenderStatus prepareAiWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        const AiProgressCallback& progress
    );
    RenderStatus previewLutCompatibilityWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        const char* configuration,
        OwnedPixelBuffer& outBuffer
    );
    RenderStatus migrateProcessingWithOptions(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        ProcessingMigrationResult& outResult
    );

    void clearViewportRawCache() noexcept;
    void releaseWorkspaces() noexcept;
    void releaseCaches() noexcept;
    static size_t activeSessionCount() noexcept;

    struct MaskOverlayOptions {
        int32_t layerIndex = -1;
        const char* layerId = nullptr;
        float opacity = 1.0f;
        float tintR = 0.0f;
        float tintG = 0.0f;
        float tintB = 0.0f;
        bool applyGeometry = true;
    };
    struct MaskOverlayBaseView {
        const void* data = nullptr;
        size_t sizeBytes = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t strideBytes = 0;
        PixelBufferFormat format = PixelBufferFormat::RGBA8;
    };
    RenderStatus renderMaskOverlayWithOptions(
        const RenderExecutionOptions& options,
        const MaskOverlayOptions& overlayOptions,
        const MaskOverlayBaseView* baseImage,
        OwnedPixelBuffer& outOverlay
    );

private:
    friend class PipelineRenderEngine;

    RenderStatus prepareStatefulParams(
        const RenderExecutionOptions& options,
        const char* editStateJson,
        RenderParams& outParams,
        bool resolveMasterWb = true
    );
    RenderStatus resolveStateWhiteBalanceIfNeeded(RenderParams& params);
    RenderStatus processImpl(
        const RenderParams& params,
        OwnedPixelBuffer* outBuffer,
        ImageData* preHsl = nullptr,
        std::shared_ptr<LUT3D> previewLut = nullptr,
        MigrationFrame* migrationFrame = nullptr,
        ImageData* outImage = nullptr
    );

    uint64_t computeSourceIdentityKey(const RenderParams& params, ColorSpace cs, bool isLinear) const;
    uint64_t computePhotoIdentityKey(const RenderParams& params, ColorSpace cs, bool isLinear) const;
    uint64_t computeGuideAppearanceKey(const RenderParams& params, const RGB& wb, float exposure) const;
    void syncSourceIdentityKey(uint64_t key);
    void syncPhotoIdentityKey(uint64_t photoKey);
    void invalidateRawDerivedCaches();

    RAWProcessOptions rawWhiteBalanceOptions(const RenderParams& params) const;
    bool buildRawCacheWbKeys(
        const RenderParams& params,
        std::string& outBaseSourceKey,
        std::string& outFileKey,
        std::string& outWbBaseKey,
        std::string& outPreviewExposureKey,
        bool allowAI = true
    );
    // 只读文件头得到解码后的尺寸；有些格式要解码才知道，返回 false。
    bool probeRawNativeSize(
        const RenderParams& params, const std::string& baseSourceKey, int& knownW, int& knownH);
    struct MaskOverlaySource;
    struct ScopedIsolatedRawDecode;
    bool useSessionRawForMaskOverlay(const RenderParams& local, MaskOverlaySource& source) const;
    RenderStatus decodeRawForMaskOverlay(const RenderParams& local, X3fMode x3fMode, MaskOverlaySource& source);
    // allowReduced：可以返回上次解码后缩小的图，它的像素只够 maskOverlayWorkImage 用。
    RenderStatus loadMaskOverlaySource(
        const RenderParams& local,
        const PipelineEditState& state,
        const MaskOverlayOptions& overlay,
        bool allowReduced,
        MaskOverlaySource& source
    );
    RenderStatus maskOverlayWorkImage(
        const RenderParams& local,
        const PipelineEditState& state,
        const MaskOverlayOptions& overlay,
        bool interactive,
        uint32_t width,
        uint32_t height,
        MaskOverlaySource& source,
        ImageData& image
    );
    RenderStatus loadRawImage(
        const RenderParams& params,
        ImageData& image,
        ColorSpace* space,
        bool* isLinear,
        bool copyImage = true,
        bool applyAI = true,
        bool forceFullResolution = false,
        bool allowViewportHalfSize = false,
        bool allowColdInteractiveHalf = false
    );
    RenderStatus loadRawForWbProbe(const RenderParams& params);
    static void relativeTemperatureTint(const RGB& neutral, double& temperature, double& tint);
    bool solveRawNeutral(const RGB& neutralSrgb, double& temperature, double& tint, std::array<float, 3>* wbMul) const;

    RenderStatus finishGeometry(const RenderParams& params, ImageData& image, uint32_t nativeWidth, uint32_t nativeHeight);

    static RenderStatus loadBufferImage(const RenderParams& params, ImageData& image, ColorSpace* space, bool* isLinear);
    static RenderStatus loadBufferImageROI(const RenderParams& params, const RoiSubRect& rect,
        ImageData& image, ColorSpace* space, bool* isLinear);
    static RenderStatus loadBufferImageDownsampled(const RenderParams& params, uint32_t maxLongEdge,
        ImageData& image, ColorSpace* space, bool* isLinear);
    std::string buildFullResBasicToneFieldCacheKey(
        uint64_t sourceIdentityKey, const RenderParams& local, const PipelineEditState& editState,
        const ColorConverter::Matrix3x3& toSrgb, const RGB& wb, float exposure,
        const CameraCalibrationOptions& cal, bool fieldAfterCal,
        int canvasW, int canvasH, float varianceEps, bool unrollLuma,
        bool& outScaleable, RGB& outBuildWb, float& outScalarExposure) const;
    RenderStatus buildFullResBasicToneFieldForRoi(
        uint64_t sourceIdentityKey, const RenderParams& local, ColorSpace rawColorSpace,
        const ImageData& fullDisplayImage, const RGB& wb, float exposure, bool displayInput,
        int canvasW, int canvasH, std::shared_ptr<const BasicToneV3Field>& outField) const;
    std::shared_ptr<const BasicToneV3Field> resolveCachedMaskOverlayBasicToneField(
        const RenderParams& local, const PipelineEditState& stateSnap,
        const MaskOverlaySource& source, const RGB& wb, float exposure, bool displayInput) const;
    static ImageData extractImageSubRect(const ImageData& source, const RoiSubRect& rect);
    static ImageData extractImageSubRect(const RGB* pixels, int width, int height, const RoiSubRect& rect);
    static RenderStatus writeOutputFile(const RenderParams& params, const ImageData& image);
    static RenderStatus writeOutputBuffer(const RenderParams& params, const ImageData& image, OwnedPixelBuffer* outBuffer);
    RenderStatus finishOutput(
        const RenderParams& params,
        ImageData& image,
        OwnedPixelBuffer* outBuffer,
        uint32_t nativeWidth,
        uint32_t nativeHeight,
        MigrationFrame* migrationFrame = nullptr,
        ImageData* outImage = nullptr,
        bool gpuAppliedGeometry = false,
        bool gpuAppliedOutputSharpening = false,
        bool gpuWroteDirectBuffer = false
    );

    RenderStatus processPreviewRoi(
        const RenderParams& params,
        OwnedPixelBuffer* outBuffer,
        std::shared_ptr<LUT3D> lut,
        std::shared_ptr<const DcpLook> dcp,
        bool displayInput,
        bool normalX3f,
        bool waveletActive,
        bool c5Wavelet,
        bool gpuPipeline,
        int chromaMode,
        bool basicV3,
        float exposure,
        const RGB& wb
    );

    RenderStatus recordAiError(RenderStatus status, const char* message) noexcept;
    void beginAiOperation(const char* name);

    void copyConfigurationFrom(const Pipeline& source);

    GpuConfig gpuConfig_{};
    mutable std::mutex stateMutex_;
    std::unique_ptr<PipelineRuntimeState> runtime_;
    std::shared_ptr<PipelineEditState> state_;
    std::shared_ptr<PipelineRawCache> rawCache_;
    std::shared_ptr<PipelineViewportCache> viewportCache_;
    std::shared_ptr<PipelineFieldCaches> fieldCaches_;
};

}
