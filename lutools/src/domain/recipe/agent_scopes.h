#pragma once

#include "base/pixel_buffer.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdint>

namespace sony2fuji {

RenderStatus deriveAgentScopes(
    const sony2fuji_bsh_diagnosis& diagnosis,
    const sony2fuji_agent_anchor_sample* anchors,
    uint32_t anchorCount,
    const uint32_t* rgbBins,
    sony2fuji_agent_scopes& out
);

RenderStatus sampleAgentProbe(
    const PixelBufferView& view,
    float normX,
    float normY,
    int32_t isSkin,
    sony2fuji_agent_probe_result& out
);

}
