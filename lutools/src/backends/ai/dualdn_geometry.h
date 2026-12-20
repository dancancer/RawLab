#pragma once
#include "backends/ai/ai_errors.h"

#include <array>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::ai {

struct Tensor {
    int width = 0, height = 0, channels = 0;
    std::vector<float> values;
};

struct BayerFrame {
    int width = 0, height = 0;
    std::vector<uint16_t> pixels;
    std::array<int, 4> pattern{};
    std::array<float, 4> black{};
    float white = 0;
};

struct PackedBayer {
    Tensor tensor;
    int sourceWidth = 0, sourceHeight = 0;
    int offsetX = 0, offsetY = 0;
    std::array<int, 4> identities{};
};

struct TileGeometry { int size = 640, halo = 128; };
class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("AI denoise cancelled") {}
};
using Progress = std::function<bool(size_t completed, size_t total)>;
using PredictTile = std::function<Tensor(const Tensor&)>;

void validateTensor(const Tensor& tensor);
int reflectIndex(int position, int length);
void extractReflectedTilePlane(const float* srcPlane, int srcWidth, int srcHeight,
                               int top, int left, int side, int halo, float* dst);
PackedBayer packBayer(const BayerFrame& frame);
Tensor unpackBayer(const Tensor& predicted, const PackedBayer& geometry);
Tensor pairBayerMosaics(const PackedBayer& source, const std::vector<float>& denoisedMosaic);
Tensor runTiles(const Tensor& input, TileGeometry geometry, int outputChannels,
                const PredictTile& predict, const Progress& progress = {});


}
