#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"

#include <array>
#include <functional>
#include <vector>

namespace sony2fuji::noise_model {

using Vec3 = std::array<float, 3>;
constexpr int kTileSize = 64;
constexpr int kTileValues = kTileSize * kTileSize * 3;

struct FlatSample {
    int x = 0, y = 0;
    Vec3 mean{}, variance{}, gradient{};
    float lumaMean = 0, lumaVariance = 0;
};

struct ChannelNoiseFit {
    Vec3 a{}, b{};
};

struct NoiseTileRejectCounters {
    int rejectedStructure = 0;
    int rejectedLowNoise = 0;
    int rejectedPeriodic = 0;
};

struct LumaNoiseFit {
    float a = 0, b = 0;
    int candidateTiles = 0;
    int flatTiles = 0;
    bool constantFallback = false;
    bool available = false;
    std::vector<std::array<int, 2>> flatTileOrigins;
};

float quantile(std::vector<float> values, double fraction = .5);
float mad(std::vector<float> values);
std::vector<int> tilePositions(int length);

bool evaluateFlatTile(const float* patch, const float* smooth, int x, int y,
                      NoiseTileRejectCounters& counters, FlatSample& outSample,
                      const std::function<bool(const float* residual)>& periodic);
void finalizeFlatSamples(std::vector<FlatSample>& samples, NoiseTileRejectCounters& counters,
                         ProcessingVersion version, float sampleMeanMin[3] = nullptr,
                         float sampleMeanMax[3] = nullptr);
ChannelNoiseFit fitChannelNoise(const std::vector<FlatSample>& samples);

void gaussianBlurTile(const float* source, float* destination, int channels);
bool periodicResidualTile(const float* residual);

using TileLoader = std::function<bool(int x, int y, float* rgb)>;

LumaNoiseFit estimateLumaNoise(int width, int height, const TileLoader& load, ProcessingVersion version,
                               std::vector<FlatSample>* outSamples = nullptr);

}
