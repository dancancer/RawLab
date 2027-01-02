#pragma once

#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/edit_recipe_params.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sony2fuji::tlv {

inline constexpr uint8_t kFrameMagic[4] = {'R', 'F', 'B', '1'};
inline constexpr uint16_t kWireVersion = 1u;
inline constexpr size_t kFrameHeaderBytes = 16u;
inline constexpr size_t kRecordHeaderBytes = 8u;
inline constexpr size_t kMaxFrameBytes = 1024u * 1024u;
inline constexpr size_t kMaxStringBytes = 4096u;

inline constexpr uint16_t kModeOpMask = 0x0003u;
inline constexpr uint16_t kModeKindBit = 0x0004u;
inline constexpr uint16_t kModeAllowedMask = 0x0007u;
inline constexpr uint8_t kFlagIsNull = 0x01u;

enum class FrameOp : uint16_t {
    FullSnapshot = 0,
    IncrementalPatch = 1
};

enum class FrameMode : uint16_t {
    Sdr = 0,
    Hdr = 1
};

enum class ValueType : uint8_t {
    Bool = 0,
    U32 = 1,
    I32 = 2,
    F32 = 3,
    F64 = 4,
    Utf8 = 5,
    Blob = 6
};

enum class Tag : uint16_t {
    SchemaVersion = 0x0001,
    ProcessingVersion = 0x0002,
    X3fMode = 0x0003,
    InputPath = 0x0004,
    RasterInput = 0x0005,
    OutputPath = 0x0006,
    OutputFormat = 0x0007,
    JpegQuality = 0x0008,
    OutputLongEdge = 0x0009,
    OutputSharpening = 0x000A,
    RawDetail = 0x000B,
    TiffCompression = 0x000C,
    ExportColorSpace = 0x000D,
    InputProfileSource = 0x000E,
    InputProfilePath = 0x000F,
    InputProfileSha256 = 0x0010,
    InputProfileName = 0x0011,
    InputProfileCameraModel = 0x0012,
    InputProfileDngIndex = 0x0013,
    InputProfileFlags = 0x0014,
    CaptureSharpeningFlags = 0x0015,
    CaptureSharpeningRadius = 0x0016,
    CaptureSharpeningThreshold = 0x0017,
    CaptureSharpeningIterations = 0x0018,
    CaptureSharpeningCornerBoost = 0x0019,

    LookPath = 0x0100,
    LookStrength = 0x0101,
    MasterRecipeActive = 0x0102,
    MasterRecipeStrength = 0x0103,
    MasterRecipeCustomWb = 0x0104,
    MasterRecipeTempKelvin = 0x0105,
    MasterRecipeTint = 0x0106,
    MasterRecipeWbPolicy = 0x0107,
    MasterRecipeStacksBase = 0x0108,
    MasterRecipeExposureDeltaEv = 0x0109,
    MasterRecipeHighlightsDelta = 0x010A,
    MasterRecipeShadowsDelta = 0x010B,
    MasterRecipeTintDelta = 0x010C,

    ExposureEv = 0x0200,
    ExposureMode = 0x0201,
    Brightness = 0x0202,
    Contrast = 0x0203,
    Highlights = 0x0204,
    Shadows = 0x0205,
    SCurve = 0x0206,
    ToneCurveMaster = 0x0207,
    ToneCurveRed = 0x0208,
    ToneCurveGreen = 0x0209,
    ToneCurveBlue = 0x020A,
    CurveApplyToLuminosity = 0x020B,
    ParametricCurve = 0x020C,
    ToneBlackPoint = 0x020D,
    ToneWhitePoint = 0x020E,
    ColorVibrance = 0x020F,
    CurveAlgorithm = 0x0210,
    CurveRefineSaturation = 0x0211,

    WbMode = 0x0300,
    WbTempKelvin = 0x0301,
    WbTint = 0x0302,
    Saturation = 0x0303,
    GradingShadows = 0x0304,
    GradingMidtones = 0x0305,
    GradingHighlights = 0x0306,
    GradingGlobal = 0x0307,
    GradingBlending = 0x0308,
    GradingBalance = 0x0309,

    HslHueRed = 0x0310,
    HslHueOrange = 0x0311,
    HslHueYellow = 0x0312,
    HslHueGreen = 0x0313,
    HslHueAqua = 0x0314,
    HslHueBlue = 0x0315,
    HslHuePurple = 0x0316,
    HslHueMagenta = 0x0317,

    HslSatRed = 0x0318,
    HslSatOrange = 0x0319,
    HslSatYellow = 0x031A,
    HslSatGreen = 0x031B,
    HslSatAqua = 0x031C,
    HslSatBlue = 0x031D,
    HslSatPurple = 0x031E,
    HslSatMagenta = 0x031F,

    HslLumRed = 0x0320,
    HslLumOrange = 0x0321,
    HslLumYellow = 0x0322,
    HslLumGreen = 0x0323,
    HslLumAqua = 0x0324,
    HslLumBlue = 0x0325,
    HslLumPurple = 0x0326,
    HslLumMagenta = 0x0327,

    HslAll = 0x0328,

    CalShadowTint = 0x0330,
    CalRedHue = 0x0331,
    CalRedSat = 0x0332,
    CalGreenHue = 0x0333,
    CalGreenSat = 0x0334,
    CalBlueHue = 0x0335,
    CalBlueSat = 0x0336,

    PointColor = 0x0338,
    SelectiveColor = 0x0339,
    BwEnabled = 0x033A,
    BwMixer = 0x033B,

    VignetteAmount = 0x0400,
    VignetteMidpoint = 0x0401,
    VignetteRoundness = 0x0402,
    VignetteFeather = 0x0403,
    VignetteHighlights = 0x0404,
    GrainAmount = 0x0405,
    GrainSize = 0x0406,
    GrainRoughness = 0x0407,
    GrainToneCurve = 0x0408,
    GrainFormatPreset = 0x0409,
    AtmosphereClarity = 0x040A,
    AtmosphereDehaze = 0x040B,
    AtmosphereTexture = 0x040C,

    HalationAmount = 0x0410,
    HalationThreshold = 0x0411,
    HalationRadius = 0x0412,
    HalationHue = 0x0413,
    BloomAmount = 0x0414,
    BloomThreshold = 0x0415,
    BloomRadius = 0x0416,

    Sharpening = 0x0500,
    SharpenV2Luminance = 0x0501,
    SharpenV2Radius = 0x0502,
    SharpenV2Detail = 0x0503,
    SharpenV2Masking = 0x0504,
    RawNoiseReduction = 0x0505,
    ChromaDenoise = 0x0506,
    WaveletDenoise = 0x0507,
    AiDenoiseBlend = 0x0508,
    AiDenoiseMode = 0x0509,

    CropX = 0x0600,
    CropY = 0x0601,
    CropWidth = 0x0602,
    CropHeight = 0x0603,
    QuarterTurns = 0x0604,
    FlipHorizontal = 0x0605,
    FlipVertical = 0x0606,
    StraightenDegrees = 0x0607,
    PerspectiveHorizontal = 0x0608,
    PerspectiveVertical = 0x0609,

    LensDistortion = 0x0610,
    LensTca = 0x0611,
    LensVignetting = 0x0612,
    LensAutoCrop = 0x0613,
    LensProfileId = 0x0614,
    DefringePurpleAmount = 0x0615,
    DefringePurpleHue = 0x0616,
    DefringeGreenAmount = 0x0617,
    DefringeGreenHue = 0x0618,

    HdrProcessingVersion = 0x0700,
    HdrInputType = 0x0701,
    HdrRelativeTemp = 0x0702,
    HdrRelativeTint = 0x0703,
    HdrPeakLimitEv = 0x0704,
    HdrSdrExposureEv = 0x0705,
    HdrSdrContrast = 0x0706,
    HdrSdrSaturation = 0x0707,
    HdrSharpening = 0x0708,
    HdrClarity = 0x0709,
    HdrDehaze = 0x070A,
    HdrDenoise = 0x070B,
    HdrLookSha256 = 0x070C,
    HdrOutputEnabled = 0x070D,
    HdrBaseColor = 0x070E,

    HdrCamDevPresent = 0x0800,
    HdrCamDevWbMode = 0x0801,
    HdrCamDevTemperature = 0x0802,
    HdrCamDevTint = 0x0803,
    HdrCamDevExposureRef = 0x0804,
    HdrCamDevFbddLevel = 0x0805,
    HdrCamDevLensDistortion = 0x0806,
    HdrCamDevLensTca = 0x0807,
    HdrCamDevLensVignetting = 0x0808,
    HdrCamDevLensAutoCrop = 0x0809,
    HdrCamDevLensProfileId = 0x080A,
    HdrCamDevCameraProfilePath = 0x080B,
    HdrCamDevCameraProfileSha256 = 0x080C,
    HdrCamDevUseAi = 0x080D,
    HdrCamDevProcessingVersion = 0x080E,
    HdrCamDevRawDetail = 0x080F,
    HdrCamDevCaptureSharpeningFlags = 0x0810,
    HdrCamDevCaptureSharpeningRadius = 0x0811,
    HdrCamDevCaptureSharpeningThreshold = 0x0812,
    HdrCamDevCaptureSharpeningIterations = 0x0813,
    HdrCamDevCaptureSharpeningCornerBoost = 0x0814,


    LocalMasks = 0x0A00,
    SpotHeal = 0x0A01
};

class FrameBuilder {
public:
    FrameBuilder(FrameOp op, FrameMode mode);

    void addBool(Tag tag, bool value);
    void addU32(Tag tag, uint32_t value);
    void addI32(Tag tag, int32_t value);
    void addF32(Tag tag, float value);
    void addF64(Tag tag, double value);
    void addUtf8(Tag tag, std::string_view value);
    void addBlob(Tag tag, const void* data, size_t size);
    void addNull(Tag tag, ValueType valueType);

    void addToneCurve(Tag tag, const ToneCurveConfig& curve);
    void addParametricCurve(const ToneCurveParametricConfig& parametric);
    void addGradingWheel(Tag tag, const ColorGradingWheel& wheel);
    void addHslAll(const HslOptions& hsl);
    void addPointColor(const PointColorOptions& pointColor);
    void addSelectiveColor(const SelectiveColorOptions& selectiveColor);
    void addBwMixer(const BwMixerOptions& bw);
    void addLocalMasks(const LocalMaskStackOptions& localMasks);
    void addSpotHeal(const SpotHealOptions& spotHeal);
    void addWavelet(const WaveletDenoiseOptions& wavelet);

    void addRawRecord(uint16_t tag, uint8_t valueType, uint8_t flags, const void* data, uint32_t len);
    std::vector<uint8_t> build() const;

private:
    FrameOp op_;
    FrameMode mode_;
    uint32_t recordCount_ = 0;
    std::vector<uint8_t> payload_;
};

std::vector<uint8_t> encodeFullSnapshot(const CanonicalEditState& state);

bool decodeEditStateBinaryFrame(
    const void* frameBytes,
    size_t byteSize,
    bool hasCommittedState,
    const CanonicalEditState& committedState,
    CanonicalEditState& outState,
    FrameOp& outOp,
    std::string* error = nullptr
);

}

namespace sony2fuji {
inline void appendCaptureSharpeningTlv(
    tlv::FrameBuilder& fb,
    bool rawDetail,
    const CaptureSharpeningConfig& cfg,
    bool hdrCamDev
) {
    const CaptureSharpeningConfig effective = resolveEffectiveCaptureSharpening(rawDetail, cfg);
    if (effective.isLegacyV4Default()) return;
    if (effective.isLegacyV4SimpleOff()) {
        fb.addU32(hdrCamDev ? tlv::Tag::HdrCamDevRawDetail : tlv::Tag::RawDetail, 0u);
        return;
    }
    const auto normZero = [](float v) noexcept { return v == 0.0f ? 0.0f : v; };
    if (hdrCamDev) {
        fb.addU32(tlv::Tag::HdrCamDevCaptureSharpeningFlags, encodeCaptureSharpeningFlags(effective));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningRadius, normZero(effective.radius));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningThreshold, normZero(effective.threshold));
        fb.addU32(tlv::Tag::HdrCamDevCaptureSharpeningIterations, static_cast<uint32_t>(effective.iterations));
        fb.addF32(tlv::Tag::HdrCamDevCaptureSharpeningCornerBoost, normZero(effective.cornerBoost));
    } else {
        fb.addU32(tlv::Tag::CaptureSharpeningFlags, encodeCaptureSharpeningFlags(effective));
        fb.addF32(tlv::Tag::CaptureSharpeningRadius, normZero(effective.radius));
        fb.addF32(tlv::Tag::CaptureSharpeningThreshold, normZero(effective.threshold));
        fb.addU32(tlv::Tag::CaptureSharpeningIterations, static_cast<uint32_t>(effective.iterations));
        fb.addF32(tlv::Tag::CaptureSharpeningCornerBoost, normZero(effective.cornerBoost));
    }
}
}
