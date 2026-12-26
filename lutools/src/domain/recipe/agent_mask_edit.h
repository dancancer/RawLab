#pragma once

#include "sony2fuji/ffi/sony2fuji_agent_mask_edit.h"

#include <cstdint>
#include <string>

namespace sony2fuji {

struct AgentMaskEditOutcome {
    sony2fuji_agent_mask_edit_reason reason = SONY2FUJI_AGENT_MASK_EDIT_OK;
    uint32_t addedLayers = 0;
    uint32_t changedLayers = 0;
    uint32_t removedLayers = 0;
    std::string canonicalMasksJson;
    std::string detailUtf8;
};

AgentMaskEditOutcome applyAgentMaskEdit(const char* storedMasksJson, const char* knownMasksJson, const char* editJson);

}  // namespace sony2fuji
