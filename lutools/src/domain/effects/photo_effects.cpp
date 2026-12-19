#include "domain/effects/photo_effects.h"
#include "domain/geometry/photo_geometry.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace sony2fuji {

bool PhotoEffectsOptions::valid() const {
    for (float value : {vignetteAmount, vignetteRoundness})
        if (!std::isfinite(value) || value < -100 || value > 100) return false;
    for (float value : {vignetteMidpoint, vignetteFeather, vignetteHighlights,
                       grainAmount, grainSize, grainRoughness})
        if (!std::isfinite(value) || value < 0 || value > 100) return false;
    if (grainToneCurve != GrainToneCurve::Legacy &&
        grainToneCurve != GrainToneCurve::NegativeAsymmetric) return false;
    if (grainFormatPreset != GrainFormatPreset::Custom &&
        grainFormatPreset != GrainFormatPreset::Film135 &&
        grainFormatPreset != GrainFormatPreset::Film120) return false;
    return true;
}

namespace {

float smooth(float value) {
    value = std::clamp(value, 0.f, 1.f);
    return value * value * (3 - 2 * value);
}

uint32_t hash(uint32_t value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

// Fixed spatial noise: no mutable RNG, frame time, thread order or output-size seed.
float normal(int x, int y, uint32_t seed) {
    const uint32_t a = hash(uint32_t(x) ^ hash(uint32_t(y) + seed));
    const uint32_t b = hash(a ^ 0x9e3779b9u);
    return (float((a & 65535u) + (a >> 16) + (b & 65535u) + (b >> 16)) /
        65535.f - 2.f) * 1.7320508f;
}

float correlatedNoise(float x, float y, uint32_t seed) {
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    const float fx = smooth(x - ix), fy = smooth(y - iy);
    const float top = normal(ix, iy, seed) * (1 - fx) + normal(ix + 1, iy, seed) * fx;
    const float bottom = normal(ix, iy + 1, seed) * (1 - fx) + normal(ix + 1, iy + 1, seed) * fx;
    // Normalize interpolation variance so cell boundaries do not form a texture grid.
    const float variance = ((1 - fx) * (1 - fx) + fx * fx) * ((1 - fy) * (1 - fy) + fy * fy);
    return (top * (1 - fy) + bottom * fy) / std::sqrt(variance);
}

float sdrLuminance(const RGB& pixel) {
    return std::clamp(0.2126f * pixel.r + 0.7152f * pixel.g + 0.0722f * pixel.b, 0.f, 1.f);
}

double linearLuminance(const RGB& pixel) {
    return .2126 * pixel.r + .7152 * pixel.g + .0722 * pixel.b;
}

struct GrainRowAxis {
    uint32_t hy0 = 0;
    uint32_t hy1 = 0;
    float fy = 0.0f;
    float oneMinusFy = 1.0f;
    float varY = 1.0f;
    int cachedIx = 0;
    bool hasCache = false;
    float n00 = 0.0f;
    float n10 = 0.0f;
    float n01 = 0.0f;
    float n11 = 0.0f;

    static GrainRowAxis init(float v, uint32_t seed) noexcept {
        GrainRowAxis axis;
        const int iy = static_cast<int>(std::floor(v));
        axis.fy = smooth(v - static_cast<float>(iy));
        axis.oneMinusFy = 1.0f - axis.fy;
        axis.varY = axis.oneMinusFy * axis.oneMinusFy + axis.fy * axis.fy;
        axis.hy0 = hash(static_cast<uint32_t>(iy) + seed);
        axis.hy1 = hash(static_cast<uint32_t>(iy + 1) + seed);
        return axis;
    }

    static inline float normalPreHashed(int ix, uint32_t hy) noexcept {
        const uint32_t a = hash(static_cast<uint32_t>(ix) ^ hy);
        const uint32_t b = hash(a ^ 0x9e3779b9u);
        return (float((a & 65535u) + (a >> 16) + (b & 65535u) + (b >> 16)) /
            65535.f - 2.f) * 1.7320508f;
    }

    inline float sample(float u) noexcept {
        const int ix = static_cast<int>(std::floor(u));
        if (!hasCache || ix != cachedIx) {
            if (hasCache && ix == cachedIx + 1) {
                n00 = n10;
                n01 = n11;
                n10 = normalPreHashed(ix + 1, hy0);
                n11 = normalPreHashed(ix + 1, hy1);
            } else {
                n00 = normalPreHashed(ix, hy0);
                n10 = normalPreHashed(ix + 1, hy0);
                n01 = normalPreHashed(ix, hy1);
                n11 = normalPreHashed(ix + 1, hy1);
            }
            cachedIx = ix;
            hasCache = true;
        }
        const float fx = smooth(u - static_cast<float>(ix));
        const float oneMinusFx = 1.0f - fx;
        const float top = n00 * oneMinusFx + n10 * fx;
        const float bottom = n01 * oneMinusFx + n11 * fx;
        const float variance = (oneMinusFx * oneMinusFx + fx * fx) * varY;
        return (top * oneMinusFy + bottom * fy) / std::sqrt(variance);
    }
};

} // namespace

PhotoEffectSampler::PhotoEffectSampler(const PhotoEffectsOptions& options, int width, int height, bool unbounded)
    : options_(options), centerX_(width * .5f), centerY_(height * .5f), unbounded_(unbounded) {
    const float circle = std::max(0.f, options.vignetteRoundness / 100);
    const float shortSide = float(std::min(width, height));
    axisX_ = (width * (1 - circle) + shortSide * circle) * .5f;
    axisY_ = (height * (1 - circle) + shortSide * circle) * .5f;
    power_ = 2 + std::max(0.f, -options.vignetteRoundness / 100) * 6;
    const float radius = 0.35f + options.vignetteMidpoint * 0.01f;
    const float feather = options.vignetteFeather / 100;
    inner_ = radius * (1 - feather * 0.8f);
    const float outer = radius + feather * 0.4f;
    transition_ = std::max(outer - inner_, 2.f / shortSide);
    const float effectiveSize = resolveGrainSize(options.grainSize, options.grainFormatPreset);
    const float effectiveRoughness = resolveGrainRoughness(options.grainRoughness, options.grainFormatPreset);
    grainScale_ = 0.7f + effectiveSize * 0.055f;
    rough_ = effectiveRoughness * 0.007f;
    grainNormalization_ = 1 / std::sqrt((1 - rough_) * (1 - rough_) + rough_ * rough_);
}

float PhotoEffectSampler::vignetteGain(int x, int y, float luminance) const {
    const float nx = std::abs((x + .5f - centerX_) / axisX_);
    const float ny = std::abs((y + .5f - centerY_) / axisY_);
    const float distance = power_ == 2 ? std::sqrt(nx * nx + ny * ny) :
        std::pow(std::pow(nx, power_) + std::pow(ny, power_), 1 / power_);
    float mask = smooth((distance - inner_) / transition_);
    if (options_.vignetteAmount < 0)
        mask *= 1 - options_.vignetteHighlights / 100 * smooth((luminance - .5f) * 2);
    return std::exp2(-std::abs(options_.vignetteAmount) * .03f * mask);
}

float PhotoEffectSampler::grainNoise(int x, int y) const {
    const float u = (x + .5f) / grainScale_, v = (y + .5f) / grainScale_;
    const float fine = correlatedNoise(u, v, 0x243f6a88u);
    const float coarse = correlatedNoise(u * .47f + 17.3f, v * .47f + 31.7f, 0x85a308d3u);
    return ((1 - rough_) * fine + rough_ * coarse) * grainNormalization_;
}

RGB PhotoEffectSampler::applySRGB(RGB pixel, int x, int y) const {
    if (options_.vignetteAmount != 0) {
        const float gain = vignetteGain(x, y, sdrLuminance(pixel));
        const auto shade = [&](float value) {
            return options_.vignetteAmount < 0 ? value * gain : 1 - (1 - value) * gain;
        };
        pixel = {shade(pixel.r), shade(pixel.g), shade(pixel.b)};
    }
    if (options_.grainAmount > 0) {
        const float luma = sdrLuminance(pixel);
        const float weight = grainToneWeight(luma, options_.grainToneCurve);
        const float delta = grainNoise(x, y) * options_.grainAmount * .0012f * weight;
        if (unbounded_) {
            pixel = {pixel.r + delta, pixel.g + delta, pixel.b + delta};
        } else {
            pixel = {std::clamp(pixel.r + delta, 0.f, 1.f),
                std::clamp(pixel.g + delta, 0.f, 1.f), std::clamp(pixel.b + delta, 0.f, 1.f)};
        }
    }
    return pixel;
}

RGB PhotoEffectSampler::applyExtendedLinear(RGB pixel, int x, int y, double peak) const {
    if (options_.vignetteAmount != 0) {
        const double luma = linearLuminance(pixel);
        const float gain = vignetteGain(x, y, float(std::clamp(luma, 0., 1.)));
        if (options_.vignetteAmount < 0) pixel = {pixel.r * gain, pixel.g * gain, pixel.b * gain};
        else if (luma < 1) {
            const float mix = (1 - gain) * (1 - smooth(float((luma - .5) * 2)));
            pixel = {pixel.r * (1 - mix) + mix, pixel.g * (1 - mix) + mix, pixel.b * (1 - mix) + mix};
        }
    }
    if (options_.grainAmount > 0) {
        const double luma = linearLuminance(pixel);
        if (luma > 0) {
            const double envelope = 2 * std::sqrt(luma) / (1 + luma);
            const float gain = float(std::exp2(grainNoise(x, y) * options_.grainAmount * .002 * envelope));
            pixel = {pixel.r * gain, pixel.g * gain, pixel.b * gain};
        }
    }
    if (peak > 0) {
        const double luma = linearLuminance(pixel);
        if (luma > peak) {
            const double gain = peak / luma;
            pixel = {float(pixel.r * gain), float(pixel.g * gain), float(pixel.b * gain)};
        }
    }
    return pixel;
}

void PhotoEffectSampler::applySRGBRow(RGB* row, int width, int y) const noexcept {
    const bool hasVignette = options_.vignetteAmount != 0.0f;
    const bool hasGrain = options_.grainAmount > 0.0f;
    if (!hasVignette && !hasGrain) return;

    const bool darken = options_.vignetteAmount < 0.0f;
    const bool isEllipse = (power_ == 2.0f);
    const float invPower = isEllipse ? 0.5f : (1.0f / power_);
    const float ny = hasVignette ? std::abs((static_cast<float>(y) + 0.5f - centerY_) / axisY_) : 0.0f;
    const float nyTerm = hasVignette ? (isEllipse ? (ny * ny) : std::pow(ny, power_)) : 0.0f;
    const float vigScale = -std::abs(options_.vignetteAmount) * 0.03f;
    const float hlProtect = darken ? (options_.vignetteHighlights / 100.0f) : 0.0f;

    GrainRowAxis fineAxis;
    GrainRowAxis coarseAxis;
    const float oneMinusRough = 1.0f - rough_;
    const float grainAmount = options_.grainAmount;
    if (hasGrain) {
        const float v = (static_cast<float>(y) + 0.5f) / grainScale_;
        fineAxis = GrainRowAxis::init(v, 0x243f6a88u);
        coarseAxis = GrainRowAxis::init(v * 0.47f + 31.7f, 0x85a308d3u);
    }

    for (int x = 0; x < width; ++x) {
        RGB pixel = row[x];
        if (hasVignette) {
            const float nx = std::abs((static_cast<float>(x) + 0.5f - centerX_) / axisX_);
            const float distance = isEllipse
                ? std::sqrt(nx * nx + nyTerm)
                : std::pow(std::pow(nx, power_) + nyTerm, invPower);
            float mask = smooth((distance - inner_) / transition_);
            if (mask > 0.0f) {
                if (hlProtect != 0.0f) {
                    mask *= 1.0f - hlProtect * smooth((sdrLuminance(pixel) - 0.5f) * 2.0f);
                }
                const float gain = std::exp2(vigScale * mask);
                if (darken) {
                    pixel = {pixel.r * gain, pixel.g * gain, pixel.b * gain};
                } else {
                    pixel = {1.0f - (1.0f - pixel.r) * gain,
                             1.0f - (1.0f - pixel.g) * gain,
                             1.0f - (1.0f - pixel.b) * gain};
                }
            }
        }
        if (hasGrain) {
            const float luma = sdrLuminance(pixel);
            const float weight = grainToneWeight(luma, options_.grainToneCurve);
            const float u = (static_cast<float>(x) + 0.5f) / grainScale_;
            const float fine = fineAxis.sample(u);
            const float coarse = coarseAxis.sample(u * 0.47f + 17.3f);
            const float noise = (oneMinusRough * fine + rough_ * coarse) * grainNormalization_;
            const float delta = noise * grainAmount * 0.0012f * weight;
            if (unbounded_) {
                pixel = {pixel.r + delta, pixel.g + delta, pixel.b + delta};
            } else {
                pixel = {std::clamp(pixel.r + delta, 0.f, 1.f),
                         std::clamp(pixel.g + delta, 0.f, 1.f),
                         std::clamp(pixel.b + delta, 0.f, 1.f)};
            }
        }
        row[x] = pixel;
    }
}

void PhotoEffectSampler::applySRGBRowROI(RGB* row, int width, int gy, const SubRectMap& roiMap) const noexcept {
    const bool hasVignette = options_.vignetteAmount != 0.0f;
    const bool hasGrain = options_.grainAmount > 0.0f;
    if (!hasVignette && !hasGrain) return;

    const bool darken = options_.vignetteAmount < 0.0f;
    const bool isEllipse = (power_ == 2.0f);
    const float invPower = isEllipse ? 0.5f : (1.0f / power_);
    const float ny = hasVignette ? std::abs((static_cast<float>(gy) + 0.5f - centerY_) / axisY_) : 0.0f;
    const float nyTerm = hasVignette ? (isEllipse ? (ny * ny) : std::pow(ny, power_)) : 0.0f;
    const float vigScale = -std::abs(options_.vignetteAmount) * 0.03f;
    const float hlProtect = darken ? (options_.vignetteHighlights / 100.0f) : 0.0f;

    GrainRowAxis fineAxis;
    GrainRowAxis coarseAxis;
    const float oneMinusRough = 1.0f - rough_;
    const float grainAmount = options_.grainAmount;
    if (hasGrain) {
        const float v = (static_cast<float>(gy) + 0.5f) / grainScale_;
        fineAxis = GrainRowAxis::init(v, 0x243f6a88u);
        coarseAxis = GrainRowAxis::init(v * 0.47f + 31.7f, 0x85a308d3u);
    }

    const int maxGx = roiMap.fullWidth - 1;
    const double stepX = roiMap.sourceSpanX / static_cast<double>(width);
    for (int x = 0; x < width; ++x) {
        const int gx = std::clamp(
            static_cast<int>(std::lround(roiMap.sourceX0 + (static_cast<double>(x) + 0.5) * stepX - 0.5)),
            0, maxGx);
        RGB pixel = row[x];
        if (hasVignette) {
            const float nx = std::abs((static_cast<float>(gx) + 0.5f - centerX_) / axisX_);
            const float distance = isEllipse
                ? std::sqrt(nx * nx + nyTerm)
                : std::pow(std::pow(nx, power_) + nyTerm, invPower);
            float mask = smooth((distance - inner_) / transition_);
            if (mask > 0.0f) {
                if (hlProtect != 0.0f) {
                    mask *= 1.0f - hlProtect * smooth((sdrLuminance(pixel) - 0.5f) * 2.0f);
                }
                const float gain = std::exp2(vigScale * mask);
                if (darken) {
                    pixel = {pixel.r * gain, pixel.g * gain, pixel.b * gain};
                } else {
                    pixel = {1.0f - (1.0f - pixel.r) * gain,
                             1.0f - (1.0f - pixel.g) * gain,
                             1.0f - (1.0f - pixel.b) * gain};
                }
            }
        }
        if (hasGrain) {
            const float luma = sdrLuminance(pixel);
            const float weight = grainToneWeight(luma, options_.grainToneCurve);
            const float u = (static_cast<float>(gx) + 0.5f) / grainScale_;
            const float fine = fineAxis.sample(u);
            const float coarse = coarseAxis.sample(u * 0.47f + 17.3f);
            const float noise = (oneMinusRough * fine + rough_ * coarse) * grainNormalization_;
            const float delta = noise * grainAmount * 0.0012f * weight;
            if (unbounded_) {
                pixel = {pixel.r + delta, pixel.g + delta, pixel.b + delta};
            } else {
                pixel = {std::clamp(pixel.r + delta, 0.f, 1.f),
                         std::clamp(pixel.g + delta, 0.f, 1.f),
                         std::clamp(pixel.b + delta, 0.f, 1.f)};
            }
        }
        row[x] = pixel;
    }
}

void applyPhotoEffects(ImageData& image, const PhotoEffectsOptions& options, bool unbounded) {
    if (!options.active() || image.width <= 0 || image.height <= 0) return;
    const size_t count = static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
    if (image.pixels.size() != count) return;
    const PhotoEffectSampler sampler(options, image.width, image.height, unbounded);
    const int width = image.width;
    parallelRowRanges(image.height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            sampler.applySRGBRow(row, width, y);
        }
    });
}

void applyPhotoEffectsROI(ImageData& image, const PhotoEffectsOptions& options, const SubRectMap& roiMap, bool unbounded) {
    if (!options.active() || image.width <= 0 || image.height <= 0) return;
    if (!roiMap.active()) {
        applyPhotoEffects(image, options, unbounded);
        return;
    }
    const size_t count = static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
    if (image.pixels.size() != count) return;
    const PhotoEffectSampler sampler(options, roiMap.fullWidth, roiMap.fullHeight, unbounded);
    const int width = image.width;
    const int height = image.height;
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const int gy = std::clamp(
                int(std::lround(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / height - 0.5)),
                0, roiMap.fullHeight - 1);
            RGB* row = image.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
            sampler.applySRGBRowROI(row, width, gy, roiMap);
        }
    });
}

} // namespace sony2fuji
