#pragma once
#include <array>
#include <cstdint>

#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include <optional>
#include <string>

namespace sony2fuji {

struct CameraCalibrationConfig {
    float shadowTint = 0.0f;
    float redHue = 0.0f;
    float redSaturation = 0.0f;
    float greenHue = 0.0f;
    float greenSaturation = 0.0f;
    float blueHue = 0.0f;
    float blueSaturation = 0.0f;
};

struct PointColorSwatchConfig {
    float srcHue = 0.0f;
    float srcSaturation = 0.0f;
    float srcLuminance = 0.0f;
    float hueShift = 0.0f;
    float saturationShift = 0.0f;
    float luminanceShift = 0.0f;
    float variance = 0.0f;
    float range = 50.0f;
    float hueRange = 50.0f;
    float satRange = 50.0f;
    float lumRange = 50.0f;
    bool enabled = true;
};

struct PointColorConfig {
    std::array<PointColorSwatchConfig, 8> swatches{};
    uint32_t swatchCount = 0;
};

struct SelectiveColorBandConfig {
    float cyan = 0.0f;
    float magenta = 0.0f;
    float yellow = 0.0f;
    float black = 0.0f;
};

struct SelectiveColorConfig {
    bool absolute = false;
    // Order: reds, yellows, greens, cyans, blues, magentas, whites, neutrals, blacks.
    std::array<SelectiveColorBandConfig, 9> bands{};
};

struct BwMixerConfig {
    bool enabled = false;
    // Order: red, orange, yellow, green, aqua, blue, purple, magenta.
    std::array<float, 8> weights{};
};

struct SharpenV2Config {
    bool luminanceV2 = false;
    float radius = 1.0f;
    float detail = 25.0f;
    float masking = 0.0f;
};

struct DefringeConfig {
    float purpleAmount = 0.0f;
    float purpleHue = 50.0f;
    float greenAmount = 0.0f;
    float greenHue = 50.0f;
};

struct FilmOpticsConfig {
    float halationAmount = 0.0f;
    float halationThreshold = 75.0f;
    float halationRadius = 35.0f;
    float halationHue = 0.0f;
    float bloomAmount = 0.0f;
    float bloomThreshold = 70.0f;
    float bloomRadius = 40.0f;
};

struct AnalogConfig {
    bool diffusionPresent = false;
    bool diffusionEnabled = false;
    std::string diffusionJson;
    bool filmPresent = false;
    bool filmEnabled = false;
    std::string filmJson;
};

enum class EditGrainToneCurve : uint32_t {
    Legacy = 0,
    NegativeAsymmetric = 1
};

enum class EditGrainFormatPreset : uint32_t {
    Custom = 0,
    Film135 = 1,
    Film120 = 2
};

struct HDRRecipeSettings {
    std::string inputType = "hdr_raster";
    bool hdrOutput = true;
    sony2fuji_hdr_camera_development_v1 cameraDevelopment{1,
        sizeof(sony2fuji_hdr_camera_development_v1), 0, 0, 0, 0, 0, 0, nullptr};
    std::string lensProfile;
    std::string cameraProfilePath;
    std::string cameraProfileSHA256;
    bool lensAutoCrop = true;
    uint32_t processingVersion = SONY2FUJI_HDR_PROCESSING_VERSION;
    float relativeTemperature = 6500;
    float relativeTint = 0;
    uint32_t baseColor = SONY2FUJI_HDR_COLOR_SRGB;
    float peakLimitEV = 0;
    float sdrExposureEV = 0;
    float sdrContrast = 0;
    float sdrSaturation = 0;
    float sharpening = 0;
    float clarity = 0;
    float dehaze = 0;
    float denoise = 0;
    std::string lookSHA256;
};

// JSON recipe versions are independent of the existing binary request v2.
// Paths are UTF-8; callers resolve relative paths against the recipe directory.
struct EditRecipe {
    uint32_t schemaVersion = 1;
    sony2fuji_processing_version processingVersion = SONY2FUJI_PROCESSING_LEGACY;
    sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
    std::string inputPath;
    bool rasterInput = false;
    // HDR 配方使用独立的相对白平衡和处理版本。
    std::optional<HDRRecipeSettings> hdr;
    std::string outputPath;
    std::string lookPath;
    // Required in JSON: never inherit a CLI, UI or session exposure default.
    sony2fuji_raw_exposure_mode exposureMode = SONY2FUJI_EXPOSURE_PREVIEW;
    float exposureEv = 0;
    float brightness = 1;
    sony2fuji_wb_mode whiteBalanceMode = SONY2FUJI_WB_CAMERA;
    bool rasterRelativeWb = false;
    float temperatureKelvin = 6500;
    float tint = 0;
    float lookStrength = 1;
    // v4 stores resolved core values, not UI percentages or preset deltas.
    float contrast = 1;
    float saturation = 1;
    float highlights = 0;
    float shadows = 0;
    float sCurve = 0;
    sony2fuji_tone_curve_config toneCurve{SONY2FUJI_TONE_CURVE_CONFIG_VERSION,
        sizeof(sony2fuji_tone_curve_config), SONY2FUJI_CURVE_LEGACY, 0, {}};
    std::array<sony2fuji_tone_curve_config, 3> channelCurves{{toneCurve, toneCurve, toneCurve}};
    bool curveApplyToLuminosity = false;
    sony2fuji_tone_curve_parametric_config parametricCurve{
        SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION,
        sizeof(sony2fuji_tone_curve_parametric_config),
        0, 0, 0, 0, 0.25f, 0.50f, 0.75f, 0
    };
    sony2fuji_tone_controls_config toneControls{SONY2FUJI_TONE_CONTROLS_CONFIG_VERSION,
        sizeof(sony2fuji_tone_controls_config), 0, 0, 0};
    sony2fuji_atmosphere_config atmosphere{SONY2FUJI_ATMOSPHERE_CONFIG_VERSION,
        sizeof(sony2fuji_atmosphere_config), 0, 0};
    sony2fuji_color_grading_config colorGrading{SONY2FUJI_COLOR_GRADING_CONFIG_VERSION,
        sizeof(sony2fuji_color_grading_config), 0, 0, 0, 0, 0, 0};
    sony2fuji_color_grading_v2_config colorGradingV2{
        SONY2FUJI_COLOR_GRADING_V2_CONFIG_VERSION,
        sizeof(sony2fuji_color_grading_v2_config),
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 50.0f, 0
    };
    float sharpening = 0;
    int32_t rawNoiseReduction = 0;
    int32_t chromaDenoise = 0;
    sony2fuji_wavelet_denoise_config wavelet{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION,
        sizeof(sony2fuji_wavelet_denoise_config), 0, 0, 46, 50};
    sony2fuji_hsl_config hsl{SONY2FUJI_HSL_CONFIG_VERSION, sizeof(sony2fuji_hsl_config), {}, {}, {}};
    sony2fuji_photo_effects_config effects{SONY2FUJI_PHOTO_EFFECTS_CONFIG_VERSION,
        sizeof(sony2fuji_photo_effects_config), 0, 50, 0, 50, 0, 0, 25, 50};
    bool lensDistortion = false;
    bool lensTca = false;
    bool lensVignetting = false;
    bool lensAutoCrop = true;
    std::string lensProfileId;
    sony2fuji_output_format outputFormat = SONY2FUJI_OUTPUT_JPEG;
    uint32_t jpegQuality = 95;
    // Zero preserves source dimensions; otherwise a no-upscale pixel ceiling.
    uint32_t outputLongEdge = 0;
    sony2fuji_output_sharpening outputSharpening = SONY2FUJI_OUTPUT_SHARPENING_OFF;
    // v2: normalized crop after clockwise turns, flips and straightening.
    sony2fuji_geometry_config geometry{SONY2FUJI_GEOMETRY_CONFIG_VERSION,
        sizeof(sony2fuji_geometry_config), 0, 0, 1, 1, 0, 0, 0, 0};
    // v3: unitless centered projective coefficients, each -1..1.
    sony2fuji_perspective_config perspective{SONY2FUJI_PERSPECTIVE_CONFIG_VERSION,
        sizeof(sony2fuji_perspective_config), 0, 0};
    // v20: v0.14.0 SDR color science, spatial detail, defringe & film optics.
    CameraCalibrationConfig calibration{};
    PointColorConfig pointColor{};
    SelectiveColorConfig selectiveColor{};
    BwMixerConfig bw{};
    float texture = 0.0f;
    SharpenV2Config sharpenV2{};
    DefringeConfig defringe{};
    FilmOpticsConfig filmOptics{};
    AnalogConfig analog{};
    EditGrainToneCurve grainToneCurve = EditGrainToneCurve::Legacy;
    EditGrainFormatPreset grainFormatPreset = EditGrainFormatPreset::Custom;

    // String pointers borrow this recipe; keep it alive and unchanged while used.
    sony2fuji_request toRequest() const;
    sony2fuji_hdr_request_v1 toHDRRequest() const;
    sony2fuji_hdr_request_v8 toHDRRenderRequest() const;
    sony2fuji_hdr_request_v9 toHDRRenderRequestV9() const;
};

// Invalid documents leave the destination unchanged. Error includes the field.
bool parseEditRecipe(const std::string& document, EditRecipe& recipe, std::string& error);
// Emits every default, including exposure mode. Intended for validated recipes.
std::string serializeEditRecipe(const EditRecipe& recipe);

} // namespace sony2fuji
