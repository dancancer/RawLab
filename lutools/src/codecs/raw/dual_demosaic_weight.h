#pragma once

#include "sony2fuji/common.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace sony2fuji::dual_demosaic {

inline constexpr float kPreSigma = 1.f;
inline constexpr float kWindowSigma = 2.f;
inline constexpr float kPostSigma = 1.f;
inline constexpr float kEnergyCap = 16.f;
inline constexpr float kRampLow = 1.5f;
inline constexpr float kRampHigh = 3.f;
inline constexpr float kVarianceFloor = 1e-10f;
inline constexpr float kCalibrationFloor = 1e-12f;

constexpr int gaussianRadius(float sigma) { return (int(sigma * 8 + 1.5f) | 1) / 2; }
inline constexpr int kReach =
    gaussianRadius(kPostSigma) + gaussianRadius(kWindowSigma) + 1 + gaussianRadius(kPreSigma);
static_assert(kReach == 17, "C4 reach");
inline constexpr int kDefaultBandRows = 256;

struct NoiseParams {
    float a = 0, b = 0;
    float kPixel = 0, kWindow = 0;
    int flatTiles = 0;
    int calibrationTiles = 0;
    bool constantFallback = false;
    bool available = false;
};

bool usable(const NoiseParams& params);

struct CameraView {
    const uint16_t (*pixels)[4] = nullptr;
    int width = 0, height = 0;
    float toRgb[3][3]{};
};

void lumaRow(const CameraView& view, int y, int x0, int x1, float* out);

using LumaSource = std::function<void(int y, int x0, int x1, float* out)>;

NoiseParams estimateNoiseParams(const CameraView& vng);

void weightRows(const LumaSource& luma, int width, int height, const NoiseParams& params, int first, int last,
                std::vector<float>& out);

struct BlendStats {
    size_t pixels = 0;
    double meanWeight = 0;
    size_t aahdPixels = 0;
    size_t vngPixels = 0;
    int bands = 0;
};

using BandHook = std::function<void(int band, int bands)>;
using WeightRowSink = std::function<void(int y, const float* weights)>;

using QuadPixel = uint16_t[4];

void blend(const CameraView& vng, QuadPixel* image, const NoiseParams& params, int bandRows,
           const BandHook& beforeBand = {}, BlendStats* stats = nullptr, const WeightRowSink& sink = {});

void blendIntoVng(QuadPixel* vngInOut, const QuadPixel* aahd, const CameraView& vngMeta,
                  const NoiseParams& params, int bandRows, const BandHook& beforeBand = {},
                  BlendStats* stats = nullptr, const WeightRowSink& sink = {});

}
