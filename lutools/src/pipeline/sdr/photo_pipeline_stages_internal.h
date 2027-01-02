#pragma once

#include "pipeline/sdr/photo_pipeline_stages.h"

#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/color/photo_color_grading.h"
#include "domain/color/photo_lut_contract.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>

namespace sony2fuji {

struct ClarityField;
struct PhotoEffectsOptions;

namespace pipeline_stages_detail {

inline float lerpFloat(float a, float b, float t) {
    return a + (b - a) * t;
}

inline RGB lerpRGB(const RGB& a, const RGB& b, float t) {
    return RGB(
        lerpFloat(a.r, b.r, t),
        lerpFloat(a.g, b.g, t),
        lerpFloat(a.b, b.b, t)
    );
}

struct ToneCurvePoints {
    float p1;
    float p2;
    float p3;
};

struct PreparedPostLook {
    bool anyActive = false;
    bool bwMixerActive = false;
    bool bwV3Active = false;
    bool bwLegacyActive = false;
    bool toneActive = false;
    bool vibranceActive = false;
    bool hslActive = false;
    bool pointColorActive = false;
    bool selectiveColorActive = false;
    bool gradingActive = false;
    bool basicV3 = false;
    bool basicV5 = false;
    bool unbounded = false;
    bool useCurve = false;
    bool masterActive = false;
    bool channelsActive = false;
    bool curveApplyToLuminosity = false;
    bool huePreservingCurve = false;

    float contrast = 1.0f;
    float saturation = 1.0f;
    float highlights = 0.0f;
    float shadows = 0.0f;
    float curveRefineSaturation = 100.0f;
    float y0Linear = 0.0f;
    TargetGamut targetGamut = TargetGamut::sRGB;
    float lumaYr = 0.2126f;
    float lumaYb = 0.0722f;

    ToneCurvePoints curve{};
    BwMixerOptions bw{};
    ToneControlsOptions toneControls{};
    BasicVibranceV5Params vibranceV5{};
    BasicBlackWhiteV3Prepared bwV3;
    BasicContrastV3Lut contrastLut;
    BasicContrastV5Lut contrastV5Lut;
    ToneCurveParametricLut paramLut;
    ToneCurveLut customLut;
    std::array<ToneCurveLut, 3> channelLuts{};
    HslOptions hsl{};
    PointColorOptions pointColor{};
    SelectiveColorOptions selectiveColor{};
    ColorGradingShaderParams gradingParams{};

    PreparedPostLook(
        const RenderParams& params,
        const ToneControlsOptions& toneCtrls,
        const HslOptions& hslOpts,
        const ColorGradingOptions& cgOpts,
        const std::array<ToneCurve, 3>& channels,
        bool isBasicV3,
        bool applyHslAndGrading
    );

    float evalMaster(float v) const noexcept;
    bool hasPreContrastOps() const noexcept {
        if (bwMixerActive || bwV3Active || bwLegacyActive) return true;
        return toneActive && (highlights != 0.0f || shadows != 0.0f || masterActive || channelsActive ||
            (basicV3 && !basicV5 && contrastLut.active) || (basicV5 && contrastV5Lut.active));
    }
    bool hasPostContrastOps() const noexcept {
        return vibranceActive || hslActive || pointColorActive || selectiveColorActive || gradingActive ||
            (toneActive && ((!basicV3 && contrast != 1.0f) || saturation != 1.0f));
    }
    void applyPreContrastChunk(RGB* block, size_t count) const noexcept;
    void applyPostContrastChunk(RGB* block, size_t count) const noexcept;
    void applyChunk(RGB* block, size_t count) const noexcept {
        if (!anyActive || count == 0) return;
        applyPreContrastChunk(block, count);
        applyPostContrastChunk(block, count);
    }
};

struct PreparedPhotoLook {
    std::shared_ptr<LUT3D> lut;
    std::shared_ptr<const DcpLook> dcp;
    std::unique_ptr<ContractLUTEvaluator> contract;
    float strength = 1.0f;
    bool displayInput = false;
    bool sceneGamutCompress = false;
    TargetGamut targetGamut = TargetGamut::sRGB;
    bool gpuLookTransaction = false;
    bool srgbLookInput = false;
    bool diagnosticBlocks = false;
    bool isVlt = false;
    bool tetrahedral = false;
    int lutSize = 0;
    const RGB* table = nullptr;
    RGB low{};
    RGB high{1.0f, 1.0f, 1.0f};
    LUTTransfer inputTransfer = LUTTransfer::Display;
    LUTTransfer outputTransfer = LUTTransfer::Display;
    float inputMatrixFlat[9]{};

    static RenderStatus create(
        const std::shared_ptr<LUT3D>& inLut,
        const std::shared_ptr<const DcpLook>& inDcp,
        float inStrength,
        bool inDisplayInput,
        const GpuConfig& config,
        PreparedPhotoLook& out,
        bool inSceneGamutCompress = false,
        TargetGamut inTargetGamut = TargetGamut::sRGB
    );

    void convertDisplaySrgbBufferToTarget(RGB* buf, size_t count) const noexcept;
    void encodeDisplaySrgbOnly(const RGB* src, RGB* dst, size_t count) const noexcept;
    void encodeDisplay(const RGB* src, RGB* dst, size_t count) const noexcept;

    void applyCpuChunk(
        const RGB* src,
        RGB* dst,
        size_t count,
        RGB* workBuf,
        RGB* baseBuf,
        GammaConverter::FLog2Diagnostics* localDiag,
        std::atomic<bool>& nonFinite
    ) const noexcept;
};

bool isLutDiagnosticsEnabled();
void logFLog2Diagnostics(const GammaConverter::FLog2Diagnostics& diagnostics);
void applyFLog2Encoding(
    ImageData& image,
    bool clampOnly,
    GammaConverter::FLog2Diagnostics* total = nullptr
);

void applyNoiseReduction(ImageData& image, float amount);
void applySharpening(ImageData& image, float amount, bool unbounded = false);
void applyFusedSpatialTail(
    ImageData& image,
    float clarity,
    const ClarityField* clarityField,
    float texture,
    int textureSourceWidth,
    int textureSourceHeight,
    float sharpening,
    const SharpenV2Options& sharpenV2,
    const PhotoEffectsOptions& effects,
    const SubRectMap& roiMap,
    bool unbounded = false
);

}
}
