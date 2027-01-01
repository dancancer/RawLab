#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"
#include "domain/color/photo_gamut.h"
#include "domain/geometry/photo_geometry.h"
#include <cstdint>

namespace sony2fuji {

struct AtmosphereOptions {
    float clarity = 0;
    float dehaze = 0;
    float texture = 0;
    bool valid() const;
    bool active() const { return clarity != 0 || dehaze != 0 || texture != 0; }
};

struct DehazeAnalysis {
    ProcessingVersion processingVersion = ProcessingVersion::Legacy;
    TargetGamut targetGamut = TargetGamut::sRGB;
    uint64_t fingerprint = 0;
    uint64_t builds = 0;
    int sourceWidth = 0, sourceHeight = 0;
    int workingWidth = 0, workingHeight = 0;
    int width = 0, height = 0;
    RGB airlight;
    std::vector<float> slope, intercept, variance;

    uint64_t cacheIdentityHash() const noexcept {
        if (fingerprint == 0) return 0;
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) noexcept { h ^= v; h *= 1099511628211ull; };
        mix(fingerprint);
        mix(builds);
        mix(static_cast<uint64_t>(width));
        mix(static_cast<uint64_t>(height));
        mix(static_cast<uint64_t>(sourceWidth));
        mix(static_cast<uint64_t>(sourceHeight));
        mix(static_cast<uint64_t>(workingWidth));
        mix(static_cast<uint64_t>(workingHeight));
        mix(static_cast<uint64_t>(processingVersion));
        mix(static_cast<uint64_t>(targetGamut));
        return h == 0 ? 1ull : h;
    }
};

struct ClarityField {
    ProcessingVersion version = ProcessingVersion::Legacy;
    TargetGamut targetGamut = TargetGamut::sRGB;
    uint64_t fingerprint = 0;
    uint64_t builds = 0;
    int sourceWidth = 0, sourceHeight = 0;
    int workingWidth = 0, workingHeight = 0;
    int width = 0, height = 0;
    std::vector<float> medium, residual, negBlur; // v5: medium=a, residual=b, negBlur=m
    bool empty() const {
        if (width <= 0 || height <= 0 || residual.empty()) return true;
        if (usesBasicV5Controls(version)) {
            const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
            return medium.size() != n || residual.size() != n || negBlur.size() != n;
        }
        return false;
    }

    uint64_t cacheIdentityHash() const noexcept {
        if (fingerprint == 0) return 0;
        uint64_t h = 14695981039346656037ull;
        auto mix = [&](uint64_t v) noexcept { h ^= v; h *= 1099511628211ull; };
        mix(fingerprint);
        mix(builds);
        mix(static_cast<uint64_t>(width));
        mix(static_cast<uint64_t>(height));
        mix(static_cast<uint64_t>(sourceWidth));
        mix(static_cast<uint64_t>(sourceHeight));
        mix(static_cast<uint64_t>(workingWidth));
        mix(static_cast<uint64_t>(workingHeight));
        mix(static_cast<uint64_t>(version));
        mix(static_cast<uint64_t>(targetGamut));
        return h == 0 ? 1ull : h;
    }
};

inline bool mixPrecomputedDehazeKey(uint64_t& h, const DehazeAnalysis* pre) noexcept {
    if (!pre || pre->slope.empty()) { h = (h ^ 0ull) * 1099511628211ull; return true; }
    const uint64_t id = pre->cacheIdentityHash();
    if (id == 0) { h = 0; return false; }
    h = ((h ^ 1ull) * 1099511628211ull ^ id) * 1099511628211ull;
    return true;
}

inline bool mixPrecomputedClarityKey(uint64_t& h, const ClarityField* pre) noexcept {
    if (!pre || pre->empty()) { h = (h ^ 0ull) * 1099511628211ull; return true; }
    const uint64_t id = pre->cacheIdentityHash();
    if (id == 0) { h = 0; return false; }
    h = ((h ^ 1ull) * 1099511628211ull ^ id) * 1099511628211ull;
    return true;
}

uint64_t fingerprintRgbPixels(const RGB* pixels, size_t pixelCount) noexcept;

DehazeAnalysis buildDehazeAnalysis(const ImageData& image, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy, TargetGamut targetGamut = TargetGamut::sRGB);
const DehazeAnalysis& resolveDehazeAnalysis(const RGB* pixels, int width, int height, DehazeAnalysis* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, DehazeAnalysis& scratch,
    TargetGamut targetGamut = TargetGamut::sRGB);
const DehazeAnalysis& resolveDehazeAnalysis(const ImageData& image, DehazeAnalysis* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, DehazeAnalysis& scratch,
    TargetGamut targetGamut = TargetGamut::sRGB);
void applyDehazeWithAnalysis(ImageData& image, float amount, const DehazeAnalysis& state,
    const SubRectMap& roiMap = {});
void applyDehazeRowWithAnalysis(RGB* row, int count, int xOffset, int y, int imageWidth, int imageHeight,
    float amount, const DehazeAnalysis& state, const SubRectMap& roiMap = {}) noexcept;
const ClarityField& resolveClarityField(const RGB* pixels, int width, int height, ClarityField* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch,
    TargetGamut targetGamut = TargetGamut::sRGB);
const ClarityField& resolveClarityField(const ImageData& image, ClarityField* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch,
    TargetGamut targetGamut = TargetGamut::sRGB);
ClarityField buildClarityField(const RGB* pixels, int width, int height, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy, TargetGamut targetGamut = TargetGamut::sRGB);
ClarityField buildClarityField(const ImageData& image, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy, TargetGamut targetGamut = TargetGamut::sRGB);
void applyClarityWithField(ImageData& image, float amount, const ClarityField& field,
    const SubRectMap& roiMap = {});
void applyClarityRowWithField(const RGB* srcRow, RGB* dstRow, int width, int y, int imageHeight,
    float amount, const ClarityField& field, const SubRectMap& roiMap = {}) noexcept;

void applyDehaze(ImageData& image, float amount, DehazeAnalysis* cache = nullptr,
    int sourceWidth = 0, int sourceHeight = 0, ProcessingVersion version = ProcessingVersion::Legacy,
    TargetGamut targetGamut = TargetGamut::sRGB);
void applyClarity(ImageData& image, float amount, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy, TargetGamut targetGamut = TargetGamut::sRGB);

float textureBlurSigma(int width, int height);
void applyTexture(ImageData& image, float amount, int sourceWidth = 0, int sourceHeight = 0);

}
