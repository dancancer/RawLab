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
};

struct ClarityField {
    ProcessingVersion version = ProcessingVersion::Legacy;
    uint64_t fingerprint = 0;
    uint64_t builds = 0;
    int sourceWidth = 0, sourceHeight = 0;
    int workingWidth = 0, workingHeight = 0;
    int width = 0, height = 0;
    std::vector<float> medium, residual;
    bool empty() const { return width <= 0 || height <= 0 || residual.empty(); }
};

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
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch);
const ClarityField& resolveClarityField(const ImageData& image, ClarityField* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, ClarityField& scratch);
ClarityField buildClarityField(const RGB* pixels, int width, int height, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy);
ClarityField buildClarityField(const ImageData& image, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy);
void applyClarityWithField(ImageData& image, float amount, const ClarityField& field,
    const SubRectMap& roiMap = {});
void applyClarityRowWithField(const RGB* srcRow, RGB* dstRow, int width, int y, int imageHeight,
    float amount, const ClarityField& field, const SubRectMap& roiMap = {}) noexcept;

void applyDehaze(ImageData& image, float amount, DehazeAnalysis* cache = nullptr,
    int sourceWidth = 0, int sourceHeight = 0, ProcessingVersion version = ProcessingVersion::Legacy,
    TargetGamut targetGamut = TargetGamut::sRGB);
void applyClarity(ImageData& image, float amount, int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::Legacy);

float textureBlurSigma(int width, int height);
void applyTexture(ImageData& image, float amount, int sourceWidth = 0, int sourceHeight = 0);

}
