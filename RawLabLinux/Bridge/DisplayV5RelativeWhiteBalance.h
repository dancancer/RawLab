#pragma once

#include <algorithm>
#include <cmath>
#include <string>

#include "../Generated/AdjustmentFieldSpec.g.h"

namespace rawlab::display_v5_wb {

inline constexpr double kZeroKelvin = rawlab::generated::SubFields::DisplayV5RelativeWb::kZeroKelvin;
inline constexpr double kMiredPerUnit = rawlab::generated::SubFields::DisplayV5RelativeWb::kMiredPerUnit;
inline constexpr double kSliderMin = rawlab::generated::SubFields::DisplayV5RelativeWb::kSliderMin;
inline constexpr double kSliderMax = rawlab::generated::SubFields::DisplayV5RelativeWb::kSliderMax;
inline constexpr int kMinProcessingVersion = 5;

inline constexpr bool usesRelativeSlider(bool isRaw, bool isHdrEditing, int processingVersion) noexcept {
    return !isRaw && !isHdrEditing && processingVersion >= kMinProcessingVersion;
}

inline double sliderFromKelvin(double kelvin) noexcept {
    if (!std::isfinite(kelvin) || kelvin <= 0.0 || kelvin == kZeroKelvin) return 0.0;
    const double u = (1e6 / kZeroKelvin - 1e6 / kelvin) / kMiredPerUnit;
    const double clamped = std::clamp(u, kSliderMin, kSliderMax);
    return std::abs(clamped) < 1e-9 ? 0.0 : clamped;
}

inline double kelvinFromSlider(double slider) noexcept {
    if (!std::isfinite(slider) || slider == 0.0) return kZeroKelvin;
    const double u = std::clamp(slider, kSliderMin, kSliderMax);
    if (u == 0.0) return kZeroKelvin;
    return 1e6 / (1e6 / kZeroKelvin - kMiredPerUnit * u);
}

inline double clampedTint(double tint) noexcept {
    if (!std::isfinite(tint)) return 0.0;
    const double clamped = std::clamp(tint, kSliderMin, kSliderMax);
    return std::abs(clamped) < 1e-9 ? 0.0 : clamped;
}

inline std::string formattedSlider(double slider) {
    const double clamped = std::isfinite(slider) ? std::clamp(slider, kSliderMin, kSliderMax) : 0.0;
    const long rounded = std::lround(clamped);
    if (rounded > 0) return "+" + std::to_string(rounded);
    if (rounded < 0) return std::to_string(rounded);
    return "0";
}

}  // namespace rawlab::display_v5_wb
