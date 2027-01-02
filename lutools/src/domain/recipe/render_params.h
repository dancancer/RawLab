#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/lut_parser.h"
#include "codecs/raster/icc_profiles.h"
#include "base/pixel_buffer.h"
#include "codecs/raster/tiff_encoder.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_display_v5_exposure.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/color/photo_bw_mixer.h"
#include "domain/color/photo_calibration.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_color_grading.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/recipe/analog_internal.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/color/photo_point_color.h"
#include "domain/color/photo_selective_color.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/tone/photo_tone_controls.h"
#include "domain/tone/photo_tone_curve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace sony2fuji {

enum class RenderInputType : int32_t {
    Raw = 0,
    Buffer = 1,
    DisplayBuffer = 2
};

enum class RenderWhiteBalanceMode : int32_t {
    Camera = 0,
    Auto = 1,
    Custom = 2,
    Temperature = 3,
    Relative = 4
};

enum class RawExposureMode : int32_t {
    Scene = 0,
    Preview = 1,
    Sensor = 2,
    PreviewDisplay = 3
};

// 配方从这个版本起接受 exposure.mode: "preview_display"。
inline constexpr uint32_t kPreviewDisplaySchemaVersion = 29;
// 配方从这个版本起接受 edits.tone.curve.algorithm: "hue_preserving" 与 refine_saturation。
inline constexpr uint32_t kHuePreservingCurveSchemaVersion = 30;

inline bool matchesEmbeddedPreview(RawExposureMode mode) noexcept {
    return mode == RawExposureMode::Preview || mode == RawExposureMode::PreviewDisplay;
}

enum class OutputSharpening : int32_t {
    Off = 0,
    Low = 1,
    Standard = 2,
    High = 3
};

enum class RenderOutputTarget : int32_t {
    File = 0,
    Buffer = 1,
    GpuSurface = 2
};

enum class GpuSurfaceKind : uint32_t {
    None = 0,
    MetalIOSurface = 1,
    D3D11SharedHandle = 2,
    AndroidHardwareBuffer = 3,
    LinuxDmabuf = 4
};

struct GpuSurfaceDesc {
    GpuSurfaceKind kind = GpuSurfaceKind::None;
    uint32_t pixelFormat = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t strideBytes = 0;
    uint32_t flags = 0;
    void* nativeHandle = nullptr;
    uint64_t resourceOffset = 0;
    uint32_t usageFlags = 0;
    uint32_t adapterLuidLow = 0;
    int32_t adapterLuidHigh = 0;
};

struct ImageStats;

struct GpuRenderStatsRequest {
    bool computeHistogram = false;
    bool computeClipping = false;
    ImageStats* output = nullptr;
    bool computed = false;
    bool clippingComputed = false;
};

enum class RenderOutputFormat : int32_t {
    JPEG = 0,
    PNG = 1,
    RGB8 = 2,
    RGBA8 = 3,
    DNG = 4,
    TIFF = 5
};

enum class RenderSizeMode : int32_t {
    Exact = 0,
    FitLongEdge = 1,
    FitShortEdge = 2,
    Native = 3,
    LimitLongEdge = 4
};

enum class RenderIntent : int32_t {
    Preview = 0,
    Final = 1
};

struct RenderParams {
    RenderInputType inputType = RenderInputType::Raw;
    std::string inputPath;
    const void* inputPixels = nullptr;
    uint32_t inputWidth = 0;
    uint32_t inputHeight = 0;
    PixelBufferFormat inputPixelFormat = PixelBufferFormat::RGB8;
    ColorSpace inputColorSpace = ColorSpace::sRGB;
    bool inputIsLinear = false;

    RenderWhiteBalanceMode wbMode = RenderWhiteBalanceMode::Camera;
    float temperature = 6500.0f;
    float tint = 0.0f;
    std::array<float, 3> wbMul{1.0f, 1.0f, 1.0f};
    RGB relativeWB{1.0f, 1.0f, 1.0f};
    DisplayV5ExposureWbParams displayV5ExpWb{};

    float exposureEV = 0.0f;
    float brightness = 1.0f;
    float contrast = 1.0f;
    float saturation = 1.0f;
    float highlights = 0.0f;
    float shadows = 0.0f;
    float toneCurve = 0.0f;
    float noiseReduction = 0.0f;
    float sharpening = 0.0f;

    std::string lutPath;
    float lutStrength = 1.0f;
    std::shared_ptr<LUT3D> lut;
    std::shared_ptr<const DcpLook> dcp;

    PhotoEffectsOptions effects{};
    FilmOpticsOptions filmOptics{};
    AnalogOptions analog{};
    float exifFocal35mm = 0.0f;
    AtmosphereOptions atmosphere{};
    int chromaDenoise = 0;
    bool waveletActive = false;
    bool preserveSourceResolution = false;
    HslOptions hsl{};
    ToneControlsOptions toneControls{};
    ColorGradingOptions colorGrading{};
    CameraCalibrationOptions calibration{};
    PointColorOptions pointColor{};
    SelectiveColorOptions selectiveColor{};
    BwMixerOptions bw{};
    SharpenV2Options sharpenV2{};
    DefringeOptions defringe{};
    LocalMaskStackOptions localMasks{};
    SpotHealOptions spotHeal{};
    std::shared_ptr<const std::vector<ResolvedSpotHealItem>> resolvedSpotHeal;
    std::shared_ptr<const SpotHealAuxPatchSet> spotHealAuxPatches;
    bool hasPreLookLinearStages() const noexcept {
        return spotHeal.active() || localMasks.active();
    }
    int atmosphereSourceWidth = 0;
    int atmosphereSourceHeight = 0;
    ProcessingVersion processingVersion = ProcessingVersion::C5V2;
    ToneCurve customCurve{};
    std::array<ToneCurve, 3> channelCurves{};
    bool curveApplyToLuminosity = false;
    ToneCurveParametricConfig parametricCurve{};
    ToneCurveAlgorithm curveAlgorithm = ToneCurveAlgorithm::PerChannel;
    float curveRefineSaturation = 100.0f;
    float aiDenoiseBlend = 1.0f;
    OutputSharpening outputSharpening = OutputSharpening::Off;
    bool basicV3 = false;
    BasicToneV3 basicTone{};
    std::shared_ptr<const BasicToneV3Field> basicToneField;
    BasicToneGuideQuantiles basicToneGuideQuantiles{};
    bool computeBasicToneFieldOnGpu = false;
    bool basicToneGpuAfterCalibration = false;
    RGB basicToneGpuUnitWB{1.0f, 1.0f, 1.0f};
    float basicToneGpuScalarExposure = 1.0f;
    uint64_t* basicToneFieldBuildCounter = nullptr;
    DehazeAnalysis* dehazeCache = nullptr;
    ClarityField* clarityCache = nullptr;
    ClarityField* maskClarityCache = nullptr;
    struct TextureV5Field* textureV5Cache = nullptr;
    bool displayInput = false;
    SubRectMap roiMap{};
    GeometryOptions geometry{};
    bool applyGeometryOnGpu = false;
    bool applyOutputSharpeningOnGpu = false;
    OwnedPixelBuffer* directOutBuffer = nullptr;
    const GpuSurfaceDesc* gpuSurface = nullptr;
    GpuRenderStatsRequest* gpuStats = nullptr;
    std::shared_ptr<const DehazeAnalysis> precomputedDehaze;
    std::shared_ptr<const ClarityField> precomputedClarity;
    std::shared_ptr<const ClarityField> precomputedMaskClarity;
    std::shared_ptr<const FilmOpticsField> precomputedFilmOptics;
    bool hasCustomToSrgb = false;
    ColorConverter::Matrix3x3 customToSrgb{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};

    RenderOutputTarget outputTarget = RenderOutputTarget::Buffer;
    RenderOutputFormat outputFormat = RenderOutputFormat::RGB8;
    std::string outputPath;
    uint32_t jpegQuality = 95;
    TiffCompression tiffCompression = TiffCompression::Deflate;
    ExportColorSpace exportColorSpace = ExportColorSpace::sRGB;
    bool includeLocation = false;
    bool includeSerialNumbers = false;

    RenderSizeMode sizeMode = RenderSizeMode::Native;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    uint32_t longEdge = 0;
    uint32_t shortEdge = 0;
    uint32_t previewLongEdge = 0;
    RenderIntent intent = RenderIntent::Final;

    const LocalMaskPreparedAnchors* precomputedLocalMaskAnchors = nullptr;

    bool needsToneAdjustments() const noexcept {
        return exposureEV != 0.0f || brightness != 1.0f ||
               contrast != 1.0f || saturation != 1.0f ||
               temperature != 6500.0f || tint != 0.0f ||
               wbMode == RenderWhiteBalanceMode::Custom ||
               wbMode == RenderWhiteBalanceMode::Relative ||
               relativeWB.r != 1.0f || relativeWB.g != 1.0f || relativeWB.b != 1.0f ||
               highlights != 0.0f || shadows != 0.0f ||
               toneCurve != 0.0f || customCurve.active() ||
               parametricCurve.active() ||
               channelCurves[0].active() || channelCurves[1].active() || channelCurves[2].active();
    }

    bool validForGpu() const noexcept {
        if (!spotHeal.valid() || !localMasks.valid()) {
            return false;
        }
        if (basicTone.active() && !computeBasicToneFieldOnGpu) {
            if (!std::isfinite(basicTone.highlights) || !std::isfinite(basicTone.shadows) ||
                !basicToneField || basicToneField->empty()) {
                return false;
            }
            const size_t fieldCount = static_cast<size_t>(basicToneField->width) * basicToneField->height;
            if (basicToneField->slope.size() != fieldCount || basicToneField->intercept.size() != fieldCount) {
                return false;
            }
        } else if (basicTone.active() && computeBasicToneFieldOnGpu) {
            if (!std::isfinite(basicTone.highlights) || !std::isfinite(basicTone.shadows) ||
                !std::isfinite(basicToneGpuScalarExposure) || basicToneGpuScalarExposure <= 0.0f ||
                !std::isfinite(basicToneGpuUnitWB.r) || !std::isfinite(basicToneGpuUnitWB.g) ||
                !std::isfinite(basicToneGpuUnitWB.b)) {
                return false;
            }
        }
        if (applyGeometryOnGpu) {
            const auto& g = geometry;
            if (!std::isfinite(g.crop_x) || !std::isfinite(g.crop_y) ||
                !std::isfinite(g.crop_width) || !std::isfinite(g.crop_height) ||
                !std::isfinite(g.straighten_degrees) ||
                !std::isfinite(g.perspective_horizontal) || !std::isfinite(g.perspective_vertical) ||
                g.crop_x < 0.0f || g.crop_y < 0.0f || g.crop_x >= 1.0f || g.crop_y >= 1.0f ||
                g.crop_width <= 0.0f || g.crop_height <= 0.0f ||
                double(g.crop_x) + g.crop_width > 1.000001 ||
                double(g.crop_y) + g.crop_height > 1.000001 ||
                g.quarter_turns < 0 || g.quarter_turns > 3 ||
                g.straighten_degrees < -45.0f || g.straighten_degrees > 45.0f ||
                g.perspective_horizontal < -1.0f || g.perspective_horizontal > 1.0f ||
                g.perspective_vertical < -1.0f || g.perspective_vertical > 1.0f) {
                return false;
            }
        }
        if (hasCustomToSrgb) {
            for (const auto& row : customToSrgb) {
                for (float v : row) {
                    if (!std::isfinite(v)) return false;
                }
            }
        }
        if (roiMap.active()) {
            if (!std::isfinite(roiMap.sourceX0) || !std::isfinite(roiMap.sourceY0) ||
                !std::isfinite(roiMap.sourceSpanX) || !std::isfinite(roiMap.sourceSpanY)) {
                return false;
            }
        }
        return std::isfinite(exposureEV) && std::isfinite(brightness) &&
               std::isfinite(contrast) && std::isfinite(saturation) &&
               std::isfinite(temperature) && std::isfinite(tint) &&
               std::isfinite(highlights) && std::isfinite(shadows) &&
               std::isfinite(toneCurve) && std::isfinite(noiseReduction) &&
               std::isfinite(sharpening) && std::isfinite(lutStrength) &&
               std::isfinite(relativeWB.r) && std::isfinite(relativeWB.g) && std::isfinite(relativeWB.b) &&
               effects.valid() && filmOptics.valid() && analog.valid() && atmosphere.valid() &&
               hsl.valid() && toneControls.valid() && colorGrading.valid() &&
               calibration.valid() && pointColor.valid() && selectiveColor.valid() &&
               bw.valid() && sharpenV2.valid() && defringe.valid() &&
               localMasks.valid() && localMasks.gpuSupported() && spotHeal.valid() &&
               customCurve.gpuSupported() && !(customCurve.custom() && toneCurve != 0.0f) &&
               channelCurves[0].gpuSupported() && channelCurves[1].gpuSupported() && channelCurves[2].gpuSupported() &&
               parametricCurve.valid() &&
               (curveAlgorithm == ToneCurveAlgorithm::PerChannel || curveAlgorithm == ToneCurveAlgorithm::HuePreserving) &&
               std::isfinite(curveRefineSaturation) && curveRefineSaturation >= 0.0f && curveRefineSaturation <= 100.0f &&
               !(curveAlgorithm == ToneCurveAlgorithm::HuePreserving &&
                 (toneCurve != 0.0f || curveApplyToLuminosity ||
                  customCurve.active() || parametricCurve.active() ||
                  channelCurves[0].active() || channelCurves[1].active() || channelCurves[2].active())) &&
               std::isfinite(aiDenoiseBlend) && aiDenoiseBlend >= 0.0f && aiDenoiseBlend <= 1.0f &&
               outputSharpening >= OutputSharpening::Off && outputSharpening <= OutputSharpening::High &&
               chromaDenoise >= 0 && chromaDenoise <= 2 &&
               validTiffCompression(tiffCompression) &&
               validExportColorSpace(exportColorSpace);
    }
};

bool exceedsOutputPixelCap(uint32_t width, uint32_t height);
bool isJpegFileOutput(const RenderParams& params);
bool isDngFileOutput(const RenderParams& params);
bool isTiffFileOutput(const RenderParams& params);
bool exceedsOutputTargetCap(const RenderParams& params, uint32_t width, uint32_t height);
bool needsSourceSizePreflight(const RenderParams& params);

RenderStatus validateRenderParamsSize(const RenderParams& params);
RenderStatus validateRenderParams(const RenderParams& params, bool hasOutputBuffer);
RenderStatus validateRenderOutputFormat(const RenderParams& params);
RenderStatus computeTargetSize(const RenderParams& params,
                               uint32_t srcWidth,
                               uint32_t srcHeight,
                               uint32_t* outWidth,
                               uint32_t* outHeight);

inline void fillRoiNormalizedRect(const SubRectMap& roiMap, float out[4]) noexcept {
    if (roiMap.active()) {
        const double invW = 1.0 / static_cast<double>(roiMap.fullWidth);
        const double invH = 1.0 / static_cast<double>(roiMap.fullHeight);
        out[0] = static_cast<float>(roiMap.sourceX0 * invW);
        out[1] = static_cast<float>(roiMap.sourceY0 * invH);
        out[2] = static_cast<float>(roiMap.sourceSpanX * invW);
        out[3] = static_cast<float>(roiMap.sourceSpanY * invH);
    } else {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
        out[3] = 1.0f;
    }
}

inline std::pair<int, int> resolveTextureSourceSize(int workW, int workH, const SubRectMap& roiMap) noexcept {
    if (!roiMap.active()) return {workW, workH};
    const int tw = std::max(1, static_cast<int>(std::lround(
        roiMap.fullWidth * static_cast<double>(workW) / std::max(1.0, roiMap.sourceSpanX))));
    const int th = std::max(1, static_cast<int>(std::lround(
        roiMap.fullHeight * static_cast<double>(workH) / std::max(1.0, roiMap.sourceSpanY))));
    return {tw, th};
}

}
