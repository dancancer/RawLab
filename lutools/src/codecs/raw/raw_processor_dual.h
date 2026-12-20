#pragma once

#include "codecs/raw/dual_demosaic_weight.h"
#include <cstdint>
#include <functional>
#include <vector>

namespace sony2fuji::detail {

struct DualDemosaicTrace {
    enum class Phase { Vng, Aahd, Blend };
    std::function<void(Phase)> beforePhase;
    bool keepPixels = false;

    struct Decode {
        int left = 0, top = 0, width = 0, height = 0;
        bool fullFrame = true;
        bool paramsOnly = false;
        bool estimated = false;
        bool blended = false;
        dual_demosaic::NoiseParams params;
        std::vector<float> weights;
        std::vector<uint16_t> camera;
    };
    std::vector<Decode> decodes;
};

void setDualDemosaicTrace(DualDemosaicTrace* trace);

}
