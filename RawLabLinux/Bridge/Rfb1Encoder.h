#pragma once

#include "CurveColorTypes.h"
#include "DetailEffectsTypes.h"
#include "GeometryOpticsTypes.h"
#include "LocalTools/LocalMaskTypes.h"
#include "LocalTools/SpotHealTypes.h"
#include "sony2fuji_c.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rawlab {

inline constexpr uint8_t kRfb1Magic[4] = {'R', 'F', 'B', '1'};
inline constexpr uint16_t kRfb1WireVersion = 1u;
inline constexpr size_t kRfb1FrameHeaderBytes = 16u;
inline constexpr size_t kRfb1RecordHeaderBytes = 8u;
inline constexpr size_t kRfb1MaxFrameBytes = 1024u * 1024u;
inline constexpr uint8_t kRfb1FlagIsNull = 0x01u;

enum class Rfb1FrameOp : uint16_t {
    FullSnapshot = 0u,
    IncrementalPatch = 1u
};

enum class Rfb1ValueType : uint8_t {
    Bool = 0u,
    U32 = 1u,
    I32 = 2u,
    F32 = 3u,
    F64 = 4u,
    Utf8 = 5u,
    Blob = 6u
};

enum class Rfb1Tag : uint16_t {
    SchemaVersion = 0x0001u,
    ProcessingVersion = 0x0002u,
    X3fMode = 0x0003u,
    InputPath = 0x0004u,
    RasterInput = 0x0005u,
    OutputLongEdge = 0x0009u,
    OutputSharpening = 0x000Au,
    RawDetail = 0x000Bu,
    TiffCompression = 0x000Cu,
    ExportColorSpace = 0x000Du,
    CaptureSharpeningFlags = 0x0015u,
    CaptureSharpeningRadius = 0x0016u,
    CaptureSharpeningThreshold = 0x0017u,
    CaptureSharpeningIterations = 0x0018u,
    CaptureSharpeningCornerBoost = 0x0019u,

    LookPath = 0x0100u,
    LookStrength = 0x0101u,

    ExposureEv = 0x0200u,
    ExposureMode = 0x0201u,
    Brightness = 0x0202u,
    Contrast = 0x0203u,
    Highlights = 0x0204u,
    Shadows = 0x0205u,
    SCurve = 0x0206u,
    ToneCurveMaster = 0x0207u,
    ToneCurveRed = 0x0208u,
    ToneCurveGreen = 0x0209u,
    ToneCurveBlue = 0x020Au,
    CurveApplyToLuminosity = 0x020Bu,
    ParametricCurve = 0x020Cu,
    ToneBlackPoint = 0x020Du,
    ToneWhitePoint = 0x020Eu,
    ColorVibrance = 0x020Fu,

    WbMode = 0x0300u,
    WbTempKelvin = 0x0301u,
    WbTint = 0x0302u,
    Saturation = 0x0303u,
    GradingShadows = 0x0304u,
    GradingMidtones = 0x0305u,
    GradingHighlights = 0x0306u,
    GradingGlobal = 0x0307u,
    GradingBlending = 0x0308u,
    GradingBalance = 0x0309u,
    HslAll = 0x0328u,

    VignetteAmount = 0x0400u,
    VignetteMidpoint = 0x0401u,
    VignetteRoundness = 0x0402u,
    VignetteFeather = 0x0403u,
    VignetteHighlights = 0x0404u,
    GrainAmount = 0x0405u,
    GrainSize = 0x0406u,
    GrainRoughness = 0x0407u,
    GrainToneCurve = 0x0408u,
    GrainFormatPreset = 0x0409u,
    AtmosphereClarity = 0x040Au,
    AtmosphereDehaze = 0x040Bu,
    AtmosphereTexture = 0x040Cu,
    HalationAmount = 0x0410u,
    HalationThreshold = 0x0411u,
    HalationRadius = 0x0412u,
    HalationHue = 0x0413u,
    BloomAmount = 0x0414u,
    BloomThreshold = 0x0415u,
    BloomRadius = 0x0416u,

    Sharpening = 0x0500u,
    SharpenV2Luminance = 0x0501u,
    SharpenV2Radius = 0x0502u,
    SharpenV2Detail = 0x0503u,
    SharpenV2Masking = 0x0504u,
    RawNoiseReduction = 0x0505u,
    ChromaDenoise = 0x0506u,
    WaveletDenoise = 0x0507u,
    AiDenoiseBlend = 0x0508u,
    AiDenoiseMode = 0x0509u,

    CropX = 0x0600u,
    CropY = 0x0601u,
    CropWidth = 0x0602u,
    CropHeight = 0x0603u,
    QuarterTurns = 0x0604u,
    FlipHorizontal = 0x0605u,
    FlipVertical = 0x0606u,
    StraightenDegrees = 0x0607u,
    PerspectiveHorizontal = 0x0608u,
    PerspectiveVertical = 0x0609u,

    LensDistortion = 0x0610u,
    LensTca = 0x0611u,
    LensVignetting = 0x0612u,
    LensAutoCrop = 0x0613u,
    LensProfileId = 0x0614u,
    DefringePurpleAmount = 0x0615u,
    DefringePurpleHue = 0x0616u,
    DefringeGreenAmount = 0x0617u,
    DefringeGreenHue = 0x0618u,

    LocalMasks = 0x0A00u,
    SpotHeal = 0x0A01u
};

// 没有编辑记录的照片使用的处理版本。
inline constexpr uint32_t kDefaultProcessingVersion = static_cast<uint32_t>(SONY2FUJI_PROCESSING_BASIC_V5);
// 已有编辑记录却没写版本号时的固定取值；不能跟着新照片默认值变，否则老照片会变样。
inline constexpr uint32_t kUnversionedRecordProcessingVersion = static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4);
inline constexpr uint32_t kMaxProcessingVersion = static_cast<uint32_t>(SONY2FUJI_PROCESSING_BASIC_V5);

inline constexpr bool isSupportedProcessingVersion(uint32_t version) noexcept {
    return version >= static_cast<uint32_t>(SONY2FUJI_PROCESSING_LEGACY) &&
           version <= kMaxProcessingVersion;
}

inline constexpr bool supportsRawFrontEndV4(uint32_t version) noexcept {
    return version >= static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4) &&
           version <= kMaxProcessingVersion;
}

struct SdrDevelopParams {
    uint32_t schemaVersion = 7u;
    uint32_t processingVersion = kDefaultProcessingVersion;
    uint32_t x3fMode = static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY);
    uint32_t exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
    bool rawDetail = true;
    CaptureSharpeningSettings captureSharpening{};
    bool rasterInput = false;
    bool x3fInput = false;
    uint32_t exportColorSpace = 0u;  // 0 = sRGB for Phase 1 unmanaged viewport
    uint32_t tiffCompression = static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE);
    uint32_t outputSharpening = static_cast<uint32_t>(SONY2FUJI_OUTPUT_SHARPENING_OFF);
    uint32_t outputLongEdge = 0u;

    std::string lookPath;
    float lookStrength = 1.0f;  // [0, 2]

    float exposureEv = 0.0f;
    float contrast = 0.0f;    // UI delta [-1, +1]; wire Contrast is clamp(1 + contrast, 0, 2)
    float highlights = 0.0f;  // UI delta [-1, +1] (negative recovers/darkens, positive brightens); wire Tag::Highlights is sign-inverted (-highlights)
    float shadows = 0.0f;     // [-1, +1]
    float sCurve = 0.0f;      // [-1, +1]
    ToneCurveState toneCurve{};
    float blackPoint = 0.0f;  // [-1, +1]
    float whitePoint = 0.0f;  // [-1, +1]
    float vibrance = 0.0f;    // [-1, +1]
    float saturation = 0.0f;  // UI delta [-1, +1]; wire Saturation is clamp(1 + saturation, 0, 2)
    ColorGradingState colorGrading{};
    HslState hsl{};

    uint32_t wbMode = 0u;  // 0 = AsShot (Camera) or Raster None; 3 = RAW Temperature; 4 = Raster Relative
    float wbTempKelvin = 6500.0f;
    float wbTint = 0.0f;

    float sharpening = 0.0f;           // [0.0, 2.0] (UI 0..200%)
    SharpenV2State sharpenV2{};
    int32_t rawNoiseReduction = 0;     // 0 | 1 | 2 (FBDD)
    int32_t chromaDenoise = 0;         // 0 | 1 | 2
    WaveletDenoiseState waveletDenoise{};
    // 开关不进显影参数帧：核心把它当会话配置，由 AiSessionConfig 随任务下发；强度和模式才是配方字段。
    bool aiDenoiseEnabled = false;
    float aiDenoiseStrength = 100.0f;  // [0, 100]，与 Mac 持久化刻度一致
    bool aiDenoiseQuality = false;     // false = 极速，true = 极致细节
    EffectsState effects{};
    GeometryState geometry{};
    LensCorrectionState lensCorrection{};
    LocalMaskStackState localMasks{};
    SpotHealStackState spotHeal{};

    CaptureSharpeningSettings effectiveCaptureSharpening() const noexcept;
    // 普通图片没有 RAW 阶段，保存过的 AI 开关对它不生效。
    bool aiDenoiseActive() const noexcept { return aiDenoiseEnabled && !rasterInput; }
    // 普通 X3F 显影不支持 AI，旧记录里却可能同时存在；读取后关掉，与 Mac 的 repairLegacyNormalX3f 一致。
    void dropAiForNormalX3f() noexcept {
        if (x3fInput && x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL)) aiDenoiseEnabled = false;
    }
    float aiDenoiseBlend() const noexcept { return aiDenoiseActive() ? aiDenoiseStrength / 100.0f : 1.0f; }
    bool hasNeutralAdjustments(const CaptureSharpeningSettings& baselineCs = CaptureSharpeningSettings::v4LegacyDefault()) const noexcept;
    bool operator==(const SdrDevelopParams& other) const noexcept;
    bool operator!=(const SdrDevelopParams& other) const noexcept { return !(*this == other); }
};

class Rfb1FrameBuilder {
public:
    explicit Rfb1FrameBuilder(Rfb1FrameOp op) noexcept;

    void addBool(Rfb1Tag tag, bool value);
    void addU32(Rfb1Tag tag, uint32_t value);
    void addI32(Rfb1Tag tag, int32_t value);
    void addF32(Rfb1Tag tag, float value);
    void addF64(Rfb1Tag tag, double value);
    void addUtf8(Rfb1Tag tag, std::string_view value);
    void addBlob(Rfb1Tag tag, const void* data, uint32_t len);
    void addToneCurve(Rfb1Tag tag, const ToneCurveShape& curve);
    void addParametricCurve(const ToneCurveParametricState& parametric);
    void addGradingWheel(Rfb1Tag tag, const ColorGradingWheelState& wheel);
    void addHslAll(const HslState& hsl);
    void addWavelet(const WaveletDenoiseState& wavelet);
    void addLocalMasks(const LocalMaskStackState& localMasks);
    void addSpotHeal(const SpotHealStackState& spotHeal);
    void addNull(Rfb1Tag tag, Rfb1ValueType valueType);
    void addRawRecord(uint16_t tag, uint8_t valueType, uint8_t flags, const void* data, uint32_t len);

    uint32_t recordCount() const noexcept { return recordCount_; }
    std::vector<uint8_t> build() const;

private:
    Rfb1FrameOp op_;
    uint32_t recordCount_ = 0u;
    std::vector<uint8_t> payload_;
};

void appendFullCurveAndColor(Rfb1FrameBuilder& fb, const SdrDevelopParams& p);
void appendCurveAndColorPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b);
void appendFullGeometryAndOptics(Rfb1FrameBuilder& fb, const SdrDevelopParams& p);
void appendGeometryAndOpticsPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b);
void appendFullLocalTools(Rfb1FrameBuilder& fb, const SdrDevelopParams& p);
void appendLocalToolsPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b);

std::vector<uint8_t> encodeFullSnapshot(const SdrDevelopParams& params);

std::vector<uint8_t> encodeIncrementalPatch(
    const SdrDevelopParams& prev,
    const SdrDevelopParams& next,
    uint32_t* outRecordCount = nullptr
);

class SessionCommitTracker {
public:
    sony2fuji_status commit(sony2fuji_session* session, const SdrDevelopParams& desired);
    void invalidate() noexcept;

    bool hasCommitted() const noexcept { return hasCommitted_; }
    const SdrDevelopParams& committedParams() const noexcept { return committed_; }
    uint64_t fullSnapshotCount() const noexcept { return fullSnapshotCount_; }
    uint64_t incrementalPatchCount() const noexcept { return incrementalPatchCount_; }
    uint64_t skippedCommitCount() const noexcept { return skippedCommitCount_; }

private:
    bool hasCommitted_ = false;
    SdrDevelopParams committed_{};
    uint64_t fullSnapshotCount_ = 0u;
    uint64_t incrementalPatchCount_ = 0u;
    uint64_t skippedCommitCount_ = 0u;
};

}  // namespace rawlab
