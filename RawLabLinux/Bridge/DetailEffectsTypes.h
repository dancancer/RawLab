#pragma once

#include "sony2fuji_c.h"

#include <QJsonObject>
#include <QString>
#include <QVariantMap>

#include <cstdint>
#include <optional>

namespace rawlab {

enum class CaptureSharpeningRadiusMode : uint32_t {
    V4Legacy = 0u,
    Auto = 1u,
    Manual = 2u
};

enum class CaptureSharpeningThresholdMode : uint32_t {
    Auto = 0u,
    Manual = 1u
};

struct CaptureSharpeningSettings {
    static constexpr double kRadiusMin = 0.40;
    static constexpr double kRadiusMax = 1.50;
    static constexpr double kDefaultRadius = 0.80;
    static constexpr double kThresholdMin = 0.0;
    static constexpr double kThresholdMax = 100.0;
    static constexpr double kDefaultThreshold = 50.0;
    static constexpr int kIterationsMin = 1;
    static constexpr int kIterationsMax = 10;
    static constexpr int kDefaultIterations = 3;
    static constexpr double kCornerBoostMin = 0.0;
    static constexpr double kCornerBoostMax = 0.50;
    static constexpr double kDefaultCornerBoost = 0.0;

    static constexpr uint32_t kFlagPresent = 1u << 0;
    static constexpr uint32_t kFlagEnabled = 1u << 1;
    static constexpr uint32_t kFlagRadiusAuto = 1u << 2;
    static constexpr uint32_t kFlagRadiusManual = 1u << 3;
    static constexpr uint32_t kFlagThresholdManual = 1u << 4;
    static constexpr uint32_t kFlagAntiRinging = 1u << 5;

    bool enabled = true;
    CaptureSharpeningRadiusMode radiusMode = CaptureSharpeningRadiusMode::V4Legacy;
    double radius = kDefaultRadius;
    CaptureSharpeningThresholdMode thresholdMode = CaptureSharpeningThresholdMode::Auto;
    double threshold = kDefaultThreshold;
    int iterations = kDefaultIterations;
    bool antiRinging = true;
    double cornerBoost = kDefaultCornerBoost;

    static CaptureSharpeningSettings v4LegacyDefault() noexcept { return {}; }
    static CaptureSharpeningSettings v4LegacyOff() noexcept {
        CaptureSharpeningSettings s{};
        s.enabled = false;
        return s;
    }
    static CaptureSharpeningSettings autoDefault() noexcept {
        CaptureSharpeningSettings s{};
        s.enabled = true;
        s.radiusMode = CaptureSharpeningRadiusMode::Auto;
        return s;
    }
    static CaptureSharpeningSettings resolveEffective(
        bool rawDetail,
        const CaptureSharpeningSettings& configured
    ) noexcept;

    CaptureSharpeningSettings normalized() const noexcept;
    bool isValid() const noexcept;
    bool isLegacyV4Default() const noexcept;
    bool isLegacyV4SimpleOff() const noexcept;
    bool requiresSchemaV27() const noexcept { return !isLegacyV4Default() && !isLegacyV4SimpleOff(); }
    bool hasFineAdjustmentsModified() const noexcept;
    uint32_t encodeFlags() const noexcept;

    QString radiusModeWireValue() const;
    QString thresholdModeWireValue() const;
    QJsonObject toCanonicalJson() const;
    QJsonObject toStoredJson() const;
    static CaptureSharpeningSettings fromJson(const QJsonObject& obj);

    bool operator==(const CaptureSharpeningSettings& other) const noexcept;
    bool operator!=(const CaptureSharpeningSettings& other) const noexcept { return !(*this == other); }
};

struct CaptureSharpeningReportInfo {
    bool valid = false;
    bool requested = false;
    bool eligible = false;
    bool applied = false;
    uint32_t autoSource = 0u;
    int32_t noiseTiles = 0;
    int32_t iterations = 0;
    uint64_t clippedPixels = 0u;
    float appliedSigma = 0.0f;
    float estimatedAutoSigma = 0.0f;
    float diffractionSigma = 0.0f;
    float imageSigma = 0.0f;
    float pixelPitchUm = 0.0f;
    float aperture = 0.0f;
    float cornerBoost = 0.0f;
    float meanMask = 0.0f;

    static CaptureSharpeningReportInfo fromNative(const sony2fuji_capture_sharpening_report_v1& raw) noexcept;
    QVariantMap toVariantMap() const;
};

struct CaptureSharpeningDefaults {
    static constexpr const char* kEnabledKey = "rawlab.defaultCaptureSharpeningEnabled";
    static constexpr const char* kRadiusModeKey = "rawlab.defaultCaptureSharpeningRadiusMode";
    static constexpr const char* kRadiusPxKey = "rawlab.defaultCaptureSharpeningRadiusPx";

    bool enabled = true;
    QString radiusMode = QStringLiteral("auto");  // "auto" | "fixed"
    double radiusPx = CaptureSharpeningSettings::kDefaultRadius;

    CaptureSharpeningDefaults normalized() const;
    CaptureSharpeningSettings toNewRawSettings() const;
    QVariantMap toVariantMap() const;

    static QString filePathForDataDir(const QString& dataDir);
    static CaptureSharpeningDefaults load(const QString& dataDir);
    bool save(const QString& dataDir) const;

    bool operator==(const CaptureSharpeningDefaults& other) const noexcept;
    bool operator!=(const CaptureSharpeningDefaults& other) const noexcept { return !(*this == other); }
};

struct SharpenV2State {
    bool luminanceV2 = false;
    float radius = 1.0f;    // [0.5, 3.0]
    float detail = 25.0f;   // [0.0, 100.0]
    float masking = 0.0f;   // [0.0, 100.0]

    SharpenV2State normalized() const noexcept;
    bool isDefault() const noexcept;
    bool operator==(const SharpenV2State& other) const noexcept;
    bool operator!=(const SharpenV2State& other) const noexcept { return !(*this == other); }
};

struct WaveletDenoiseState {
    bool enabled = false;
    float luma = 0.0f;      // [0.0, 100.0]
    float chroma = 46.0f;   // [0.0, 100.0]
    float coarse = 50.0f;   // [0.0, 100.0]

    static bool waveletAvailable() noexcept;
    static WaveletDenoiseState legacyDefault() noexcept { return {}; }
    static WaveletDenoiseState newRawDefault(std::optional<bool> available = std::nullopt) noexcept;
    static WaveletDenoiseState initialForNewPhoto(
        bool isRaster,
        bool isX3f,
        bool isHdr = false,
        std::optional<bool> available = std::nullopt
    ) noexcept;
    static WaveletDenoiseState resolveOpenBaseline(
        bool isRaster,
        bool isX3f,
        bool isHdr,
        const WaveletDenoiseState* restored,
        std::optional<bool> available = std::nullopt
    ) noexcept;

    WaveletDenoiseState normalized() const noexcept;
    bool isDefault() const noexcept;
    QString presetName() const;
    void applyPreset(const QString& preset);
    bool operator==(const WaveletDenoiseState& other) const noexcept;
    bool operator!=(const WaveletDenoiseState& other) const noexcept { return !(*this == other); }
};

struct EffectsState {
    // Atmosphere in UI percentage [-100, 100]; wire/JSON divides by 100.
    float clarity = 0.0f;
    float dehaze = 0.0f;
    float texture = 0.0f;

    // Post-crop vignette.
    float vignetteAmount = 0.0f;      // [-100, 100]
    float vignetteMidpoint = 50.0f;   // [0, 100]
    float vignetteRoundness = 0.0f;   // [-100, 100]
    float vignetteFeather = 50.0f;    // [0, 100]
    float vignetteHighlights = 0.0f;  // [0, 100]

    // Film grain.
    float grainAmount = 0.0f;         // [0, 100]
    float grainSize = 25.0f;          // [0, 100]
    float grainRoughness = 50.0f;     // [0, 100]
    uint32_t grainToneCurve = 0u;     // 0 = legacy, 1 = negative_asymmetric
    uint32_t grainFormatPreset = 0u;  // 0 = custom, 1 = 135, 2 = 120

    // Standalone film optics (halation & bloom).
    float halationAmount = 0.0f;      // [0, 100]
    float halationThreshold = 75.0f;  // [0, 100]
    float halationRadius = 35.0f;     // [0, 100]
    float halationHue = 0.0f;         // [-100, 100]
    float bloomAmount = 0.0f;         // [0, 100]
    float bloomThreshold = 70.0f;     // [0, 100]
    float bloomRadius = 40.0f;        // [0, 100]

    EffectsState normalized() const noexcept;
    bool isAtmosphereDefault() const noexcept;
    bool isVignetteDefault() const noexcept;
    bool isGrainDefault() const noexcept;
    bool isHalationDefault() const noexcept;
    bool isBloomDefault() const noexcept;
    bool isFilmOpticsDefault() const noexcept { return isHalationDefault() && isBloomDefault(); }
    bool hasV14Extensions() const noexcept;
    bool isDefault() const noexcept;

    void resetAtmosphere() noexcept;
    void resetVignette() noexcept;
    void resetGrain() noexcept;
    void resetHalation() noexcept;
    void resetBloom() noexcept;
    void applyGrainFormatPreset(uint32_t preset) noexcept;
    void syncGrainFormatPresetAfterManualEdit() noexcept;

    static QString grainToneCurveWireValue(uint32_t v);
    static uint32_t parseGrainToneCurve(const QString& s) noexcept;
    static QString grainFormatPresetWireValue(uint32_t v);
    static uint32_t parseGrainFormatPreset(const QString& s) noexcept;

    bool operator==(const EffectsState& other) const noexcept;
    bool operator!=(const EffectsState& other) const noexcept { return !(*this == other); }
};

}  // namespace rawlab
