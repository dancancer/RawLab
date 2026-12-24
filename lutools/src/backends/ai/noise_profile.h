#pragma once
#include <optional>
#include <string>
#include <stdexcept>

namespace sony2fuji { struct RAWBayerSource; }

namespace sony2fuji::ai {
struct NoiseParameters {
    float k = 0, b = 0;
    bool interpolated = false;
    int lowerISO = 0, upperISO = 0;
    std::string calibrationID;
    int samples = 0;
    float signalSpan = 0, relativeError = 0;
};
class NoiseEstimateUnavailable : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
inline constexpr const char* noiseProtocol = "rawlab-bayer-noise-v3:haar-mad-v2:sony-ilce-7cm2-20261022-bce08d93bc36";
NoiseParameters selectNoiseProfile(const std::string& cameraModel, float iso);
NoiseParameters selectNoiseProfile(const RAWBayerSource& source);
std::optional<NoiseParameters> calibratedNoiseProfile(const RAWBayerSource& source);
NoiseParameters estimateRawNoise(const RAWBayerSource& source);
// False when the RAW is cleaner than anything DualDn saw in training. Its output is unstable there:
// smooth areas such as sky come back with whole tiles discoloured.
bool dualDnCoversNoise(const NoiseParameters& noise);
}
