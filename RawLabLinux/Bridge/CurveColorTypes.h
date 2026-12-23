#pragma once

#include "sony2fuji_c.h"

#include <QJsonObject>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <cstdint>
#include <vector>

namespace rawlab {

enum class ToneCurveMode : uint32_t {
    Legacy = 0u,
    Custom = 1u
};

enum class ToneCurveChannel : int {
    Rgb = 0,
    Red = 1,
    Green = 2,
    Blue = 3
};

struct ToneCurvePoint {
    double x = 0.0;
    double y = 0.0;

    bool operator==(const ToneCurvePoint& other) const noexcept;
    bool operator!=(const ToneCurvePoint& other) const noexcept { return !(*this == other); }
};

struct ToneCurveShape {
    static constexpr size_t kMinCustomPoints = 2u;
    static constexpr size_t kMaxCustomPoints = SONY2FUJI_TONE_CURVE_MAX_POINTS;

    ToneCurveMode mode = ToneCurveMode::Legacy;
    std::vector<ToneCurvePoint> points;

    static ToneCurveShape legacy() { return {}; }
    static ToneCurveShape identityCustom();

    bool isDefault() const noexcept { return mode == ToneCurveMode::Legacy; }
    bool isIdentity() const noexcept;
    bool isValid() const noexcept;
    bool hasUnpinnedEndpoints() const noexcept;
    bool hasFreeEndpointX() const noexcept;
    bool isInterior(int index) const noexcept;

    ToneCurveShape normalized() const;
    ToneCurveShape inserting(double x, double y, int* outIndex = nullptr) const;
    ToneCurveShape moving(int index, double x, double y) const;
    ToneCurveShape removing(int index) const;

    sony2fuji_tone_curve_config toNativeConfig() const noexcept;
    QJsonObject toJson() const;
    QVariantList toVariantPoints() const;
    static ToneCurveShape fromJson(const QJsonObject& obj, bool* ok = nullptr);

    bool operator==(const ToneCurveShape& other) const noexcept;
    bool operator!=(const ToneCurveShape& other) const noexcept { return !(*this == other); }
};

struct ToneCurveParametricState {
    static constexpr float kBandMin = -100.0f;
    static constexpr float kBandMax = 100.0f;
    static constexpr float kSplitShadowMin = 0.05f;
    static constexpr float kSplitShadowMax = 0.45f;
    static constexpr float kSplitShadowDefault = 0.25f;
    static constexpr float kSplitMidtoneMin = 0.25f;
    static constexpr float kSplitMidtoneMax = 0.75f;
    static constexpr float kSplitMidtoneDefault = 0.50f;
    static constexpr float kSplitHighlightMin = 0.55f;
    static constexpr float kSplitHighlightMax = 0.95f;
    static constexpr float kSplitHighlightDefault = 0.75f;
    static constexpr float kSplitMinGap = 0.02f;

    float highlights = 0.0f;
    float lights = 0.0f;
    float darks = 0.0f;
    float shadows = 0.0f;
    float splitShadow = kSplitShadowDefault;
    float splitMidtone = kSplitMidtoneDefault;
    float splitHighlight = kSplitHighlightDefault;

    bool isDefault() const noexcept;
    bool isIdentity() const noexcept;
    bool isValid() const noexcept;
    ToneCurveParametricState normalized() const noexcept;

    sony2fuji_tone_curve_parametric_config toNativeConfig() const noexcept;
    QJsonObject toJson() const;
    static ToneCurveParametricState fromJson(const QJsonObject& obj);

    bool operator==(const ToneCurveParametricState& other) const noexcept;
    bool operator!=(const ToneCurveParametricState& other) const noexcept { return !(*this == other); }
};

struct ToneCurveState {
    ToneCurveShape master{};
    ToneCurveShape red{};
    ToneCurveShape green{};
    ToneCurveShape blue{};
    bool applyToLuminosity = false;
    ToneCurveParametricState parametric{};

    bool isDefault() const noexcept;
    bool areChannelsDefault() const noexcept;
    bool hasV2Extensions() const noexcept;
    bool hasFreeEndpointX() const noexcept;

    const ToneCurveShape& shape(ToneCurveChannel ch) const noexcept;
    ToneCurveShape& shapeMut(ToneCurveChannel ch) noexcept;
    ToneCurveState normalized() const;

    QJsonObject toStoreJson() const;
    static ToneCurveState fromStoreJson(const QJsonObject& obj);

    bool operator==(const ToneCurveState& other) const noexcept;
    bool operator!=(const ToneCurveState& other) const noexcept { return !(*this == other); }
};

std::vector<ToneCurvePoint> sampleToneCurvePolyline(
    const ToneCurveState& state,
    ToneCurveChannel channel,
    int sampleCount = 257
);

enum class HslAxis : int {
    Hue = 0,
    Saturation = 1,
    Lightness = 2
};

struct HslState {
    static constexpr int kChannelCount = 8;

    std::array<float, 8> hue{};
    std::array<float, 8> saturation{};
    std::array<float, 8> lightness{};

    bool isDefault() const noexcept;
    bool isAxisDefault(HslAxis axis) const noexcept;
    bool isChannelDefault(int channel) const noexcept;
    float value(HslAxis axis, int channel) const noexcept;
    void setValue(HslAxis axis, int channel, float v) noexcept;
    void resetAxis(HslAxis axis) noexcept;
    void resetChannel(int channel) noexcept;
    HslState normalized() const noexcept;

    QJsonObject toStoreJson() const;
    static HslState fromStoreJson(const QJsonObject& obj);

    bool operator==(const HslState& other) const noexcept;
    bool operator!=(const HslState& other) const noexcept { return !(*this == other); }
};

enum class ColorGradingZone : int {
    Shadows = 0,
    Midtones = 1,
    Highlights = 2,
    Global = 3
};

struct ColorGradingWheelState {
    float hue = 0.0f;         // [0, 360)
    float saturation = 0.0f;  // [0, 100]
    float luminance = 0.0f;   // [-100, 100]

    bool isDefault() const noexcept;
    bool isIdentity() const noexcept;
    ColorGradingWheelState normalized() const noexcept;

    QJsonObject toJson(bool includeZeroLuminance = true) const;
    QVariantMap toVariantMap() const;
    static ColorGradingWheelState fromJson(const QJsonObject& obj);

    bool operator==(const ColorGradingWheelState& other) const noexcept;
    bool operator!=(const ColorGradingWheelState& other) const noexcept { return !(*this == other); }
};

struct ColorGradingState {
    static constexpr float kDefaultBlending = 50.0f;
    static constexpr float kDefaultBalance = 0.0f;

    ColorGradingWheelState shadows{};
    ColorGradingWheelState midtones{};
    ColorGradingWheelState highlights{};
    ColorGradingWheelState global{};
    float blending = kDefaultBlending;  // [0, 100]
    float balance = kDefaultBalance;    // [-100, 100]

    bool isDefault() const noexcept;
    bool hasV2Extensions() const noexcept;
    const ColorGradingWheelState& wheel(ColorGradingZone zone) const noexcept;
    ColorGradingWheelState& wheelMut(ColorGradingZone zone) noexcept;
    ColorGradingState normalized() const noexcept;

    QJsonObject toStoreJson() const;
    static ColorGradingState fromStoreJson(const QJsonObject& obj);

    bool operator==(const ColorGradingState& other) const noexcept;
    bool operator!=(const ColorGradingState& other) const noexcept { return !(*this == other); }
};

}  // namespace rawlab
