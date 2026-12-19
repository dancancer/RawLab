#pragma once

#include "core/pixel_buffer.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <cstdint>

namespace sony2fuji {

// 暗房助手（#784）get_scopes 指标的唯一推导入口，Mac / Windows 只透传结果。
// rgbBins 可为空；非空时按 sony2fuji_analyze_image 的 768 项通道直方图布局读取。
RenderStatus deriveAgentScopes(
    const sony2fuji_bsh_diagnosis& diagnosis,
    const sony2fuji_agent_anchor_sample* anchors,
    uint32_t anchorCount,
    const uint32_t* rgbBins,
    sony2fuji_agent_scopes& out
);

// 暗房助手探针的唯一采样入口：固定使用 kAgentProbeRadiusNorm 并返回核心计算的 Rec.709 luma。
RenderStatus sampleAgentProbe(
    const PixelBufferView& view,
    float normX,
    float normY,
    int32_t isSkin,
    sony2fuji_agent_probe_result& out
);

} // namespace sony2fuji
