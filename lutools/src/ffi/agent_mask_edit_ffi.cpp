#include "sony2fuji/ffi/sony2fuji_agent_mask_edit.h"

#include "domain/recipe/agent_mask_edit.h"

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

namespace {

bool assignBlobUtf8(const std::string& text, sony2fuji_blob* outBlob) noexcept {
    if (!outBlob) return true;
    outBlob->data = nullptr;
    outBlob->size_bytes = 0;
    if (text.empty()) return true;
    void* mem = std::malloc(text.size() + 1u);
    if (!mem) return false;
    std::memcpy(mem, text.data(), text.size());
    static_cast<char*>(mem)[text.size()] = '\0';
    outBlob->data = mem;
    outBlob->size_bytes = text.size();
    return true;
}

}  // namespace

extern "C" {

sony2fuji_status sony2fuji_apply_agent_mask_edit(
    const char* stored_masks_json,
    const char* known_masks_json,
    const char* edit_json,
    sony2fuji_agent_mask_edit_result_v1* out_result
) {
    if (!out_result ||
        out_result->version != SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION ||
        out_result->struct_size < sizeof(sony2fuji_agent_mask_edit_result_v1)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    out_result->reason = SONY2FUJI_AGENT_MASK_EDIT_OK;
    out_result->added_layers = 0u;
    out_result->changed_layers = 0u;
    out_result->removed_layers = 0u;
    out_result->canonical_masks_json.data = nullptr;
    out_result->canonical_masks_json.size_bytes = 0u;
    out_result->detail_utf8.data = nullptr;
    out_result->detail_utf8.size_bytes = 0u;

    try {
        const sony2fuji::AgentMaskEditOutcome outcome =
            sony2fuji::applyAgentMaskEdit(stored_masks_json, known_masks_json, edit_json);
        out_result->reason = outcome.reason;
        out_result->added_layers = outcome.addedLayers;
        out_result->changed_layers = outcome.changedLayers;
        out_result->removed_layers = outcome.removedLayers;

        if (!assignBlobUtf8(outcome.canonicalMasksJson, &out_result->canonical_masks_json) ||
            !assignBlobUtf8(outcome.detailUtf8, &out_result->detail_utf8)) {
            sony2fuji_release_blob(&out_result->canonical_masks_json);
            sony2fuji_release_blob(&out_result->detail_utf8);
            return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        }
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        sony2fuji_release_blob(&out_result->canonical_masks_json);
        sony2fuji_release_blob(&out_result->detail_utf8);
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        sony2fuji_release_blob(&out_result->canonical_masks_json);
        sony2fuji_release_blob(&out_result->detail_utf8);
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

}  // extern "C"
