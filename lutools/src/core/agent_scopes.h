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

} // namespace sony2fuji
