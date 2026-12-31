#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/sony2fuji.h"
#include "base/area_resample.h"
#include "base/pixel_buffer.h"
#include "domain/color/photo_gamut.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/tone/photo_tone_curve.h"
#include "domain/recipe/render_params.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace sony2fuji {

struct BasicToneV3Field;
struct ClarityField;
struct DehazeAnalysis;
struct FilmOpticsField;
struct TextureV5Field;

struct CpuStagePass {
    enum class Kind {
        Full,
        RoiGuide,
        RoiTile,
    };
    Kind kind = Kind::Full;
    bool basicV3 = false;
    BasicToneV3 basicTone{};
    bool applyMatrix = false;
    ColorConverter::Matrix3x3 toSrgb{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    RGB exposureWB{1.0f, 1.0f, 1.0f};
    DisplayV5ExposureWbParams displayV5ExpWb{};
    bool displayInput = false;
    GpuConfig lookConfig{};
    int analysisWidth = 0;
    int analysisHeight = 0;
    SubRectMap roiMap{};
    bool stopBeforeHsl = false;
    const BasicToneV3Field* basicField = nullptr;
    BasicToneV3Field* basicFieldOut = nullptr;
    const LocalMaskPreparedAnchors* localMaskAnchors = nullptr;
    LocalMaskPreparedAnchors* localMaskAnchorsOut = nullptr;
    DehazeAnalysis* dehaze = nullptr;
    ClarityField* clarity = nullptr;
    ClarityField* maskClarity = nullptr;
    TextureV5Field* textureV5 = nullptr;
    FilmOpticsField* filmOptics = nullptr;
    const std::vector<ResolvedSpotHealItem>* resolvedSpotHeal = nullptr;
    std::vector<ResolvedSpotHealItem>* resolvedSpotHealOut = nullptr;
    const SpotHealAuxPatchSet* spotHealAuxPatches = nullptr;
};

struct DetailGuideFields {
    ClarityField* clarity = nullptr;
    FilmOpticsField* filmOptics = nullptr;
};

inline float clampFloat(float value, float low, float high) {
    return std::max(low, std::min(high, value));
}

inline float clamp01(float value) {
    return clampFloat(value, 0.0f, 1.0f);
}

RGB whiteBalanceForTempTint(float temperature, float tint);

void applyExposureAndWhiteBalance(RGB& pixel, float exposureScale, const RGB& wb);

RGB sampleBilinear(const ImageData& image, double x, double y);

ImageData resizeBilinear(
    const RGB* pixels,
    int srcWidth,
    int srcHeight,
    uint32_t targetWidth,
    uint32_t targetHeight
);

ImageData resizeBilinear(
    const ImageData& source,
    uint32_t targetWidth,
    uint32_t targetHeight
);

inline ImageData resizeForVersion(
    const RGB* pixels,
    int srcWidth,
    int srcHeight,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ProcessingVersion version
) {
    if (usesBasicV5Controls(version) && srcWidth > 0 && srcHeight > 0 &&
        (targetWidth < static_cast<uint32_t>(srcWidth) || targetHeight < static_cast<uint32_t>(srcHeight))) {
        return resizeAreaOrBilinearCpu(pixels, srcWidth, srcHeight, targetWidth, targetHeight);
    }
    return resizeBilinear(pixels, srcWidth, srcHeight, targetWidth, targetHeight);
}

inline ImageData resizeForVersion(
    const ImageData& source,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ProcessingVersion version
) {
    if (source.width <= 0 || source.height <= 0 ||
        source.pixels.size() < static_cast<size_t>(source.width) * static_cast<size_t>(source.height)) {
        return ImageData(static_cast<int>(targetWidth), static_cast<int>(targetHeight));
    }
    return resizeForVersion(source.pixels.data(), source.width, source.height, targetWidth, targetHeight, version);
}

void applyPostLookStages(
    ImageData& image,
    const RenderParams& params,
    const ToneControlsOptions& toneControls,
    const HslOptions& hsl,
    const ColorGradingOptions& colorGrading,
    const std::array<ToneCurve, 3>& channels,
    bool basicV3,
    bool applyHslAndGrading
);

void applyDetailAdjustments(
    ImageData& image,
    float noiseReduction,
    float sharpening,
    float clarity,
    int sourceWidth,
    int sourceHeight,
    ProcessingVersion version,
    const ClarityField* clarityField = nullptr,
    const SubRectMap& roiMap = {},
    float texture = 0.0f,
    const SharpenV2Options& sharpenV2 = {},
    int textureSourceWidth = 0,
    int textureSourceHeight = 0,
    const FilmOpticsOptions& filmOptics = {},
    const FilmOpticsField* filmOpticsField = nullptr,
    const DetailGuideFields* guideFields = nullptr
);

RenderStatus runCpuStageChain(ImageData& image, RenderParams& params, const CpuStagePass& pass);

void applyOutputSharpening(
    ImageData& image,
    OutputSharpening level,
    bool unbounded = false,
    ExportColorSpace exportColorSpace = ExportColorSpace::sRGB
);

RenderStatus applyPhotoLook(
    ImageData& image,
    const std::shared_ptr<LUT3D>& lut,
    const std::shared_ptr<const DcpLook>& dcp,
    float strength,
    bool displayInput,
    const GpuConfig& config,
    bool sceneGamutCompress = false,
    TargetGamut targetGamut = TargetGamut::sRGB
);

RenderStatus ensureLinear(
    ImageData& image,
    ColorSpace space,
    bool* isLinear
);

RenderStatus loadLUT(
    const char* lutPath,
    std::shared_ptr<LUT3D>* outLut
);

}
