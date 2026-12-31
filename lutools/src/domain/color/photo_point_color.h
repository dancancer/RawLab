#pragma once

#include "sony2fuji/common.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace sony2fuji {

constexpr size_t kPointColorMaxSwatches = 8;

struct PointColorSwatch {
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

    bool valid() const;
    bool active() const {
        return enabled && (hueShift != 0.0f || saturationShift != 0.0f ||
                           luminanceShift != 0.0f || variance != 0.0f);
    }

    bool operator==(const PointColorSwatch& other) const {
        return srcHue == other.srcHue && srcSaturation == other.srcSaturation &&
               srcLuminance == other.srcLuminance && hueShift == other.hueShift &&
               saturationShift == other.saturationShift && luminanceShift == other.luminanceShift &&
               variance == other.variance && range == other.range &&
               hueRange == other.hueRange && satRange == other.satRange &&
               lumRange == other.lumRange && enabled == other.enabled;
    }
};

struct PointColorOptions {
    std::array<PointColorSwatch, kPointColorMaxSwatches> swatches{};
    uint32_t swatchCount = 0;

    bool valid() const;
    bool active() const;
    bool isDefault() const { return swatchCount == 0; }

    bool operator==(const PointColorOptions& other) const {
        if (swatchCount != other.swatchCount) return false;
        for (uint32_t i = 0; i < swatchCount; ++i) {
            if (!(swatches[i] == other.swatches[i])) return false;
        }
        return true;
    }

    uint64_t hash() const noexcept {
        uint64_t h = (14695981039346656037ull ^ swatchCount) * 1099511628211ull;
        auto mixF = [&](float f) noexcept {
            uint32_t b = 0; std::memcpy(&b, &f, sizeof(b));
            h = (h ^ b) * 1099511628211ull;
        };
        const uint32_t n = swatchCount < kPointColorMaxSwatches ? swatchCount : static_cast<uint32_t>(kPointColorMaxSwatches);
        for (uint32_t i = 0; i < n; ++i) {
            const auto& s = swatches[i];
            mixF(s.srcHue); mixF(s.srcSaturation); mixF(s.srcLuminance);
            mixF(s.hueShift); mixF(s.saturationShift); mixF(s.luminanceShift);
            mixF(s.variance); mixF(s.range); mixF(s.hueRange); mixF(s.satRange); mixF(s.lumRange);
            h = (h ^ (s.enabled ? 1u : 0u)) * 1099511628211ull;
        }
        return h;
    }
};

void pointColorHsbToRgb(float hueDeg, float saturation, float brightness, float outRgb[3]);
void pointColorRgbToHsb(float r, float g, float b, float& outHueDeg, float& outSat, float& outBright);
bool pointColorPreviewSwatch(
    float srcHue,
    float srcSaturation,
    float srcLuminance,
    float hueShift,
    float saturationShift,
    float luminanceShift,
    float outSrcRgb[3],
    float outShiftedRgb[3]
);
RGB applyPointColorPixel(const RGB& pixel, const PointColorOptions& options, bool unbounded = false);
void applyPointColor(ImageData& image, const PointColorOptions& options, bool unbounded = false);

}
