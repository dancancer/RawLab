#pragma once

#include "domain/effects/photo_local_masks.h"
#include "domain/recipe/agent_mask_edit.h"

#include <nlohmann/json.hpp>

#include <string>
#include <unordered_set>
#include <vector>

namespace sony2fuji {
namespace agent_mask_detail {

using Json = nlohmann::json;

struct MergeError {
    sony2fuji_agent_mask_edit_reason reason = SONY2FUJI_AGENT_MASK_EDIT_MALFORMED;
    std::string detail;
};

struct MergeContext {
    std::vector<std::string> notes;
    RasterMaskBudget newRasters;  // 本次编辑带来的图像蒙版：先扣额度再解压

    void addNote(std::string note) {
        if (!note.empty()) notes.push_back(std::move(note));
    }

    std::string joinedNotes() const;
};

inline constexpr size_t kMaxJsonNestingDepth = 64;

bool checkJsonDepth(const char* text, size_t maxDepth) noexcept;
bool isFiniteNumber(const Json& v) noexcept;
double normalizeZero(double v) noexcept;
bool jsonSemanticallyEqual(const Json& a, const Json& b) noexcept;
bool validateLabelString(const Json& v, size_t maxBytes, const char* label, MergeError& err);
std::string truncateUtf8(const std::string& text, size_t maxBytes);
std::string allocateFreeId(std::unordered_set<std::string>& taken, const std::string& prefix, const std::string& marker);
// 给没有编号的条目补第一个空闲编号；同样的输入总是得到同样的编号。
void fillMissingIds(Json& items, const std::string& prefix, const std::string& marker);
bool isRemoval(const Json& entry);
// 列表先后没有含义：删除排在最前，满 16 项时也能在同一次编辑里换掉一项。
std::vector<const Json*> removalsFirst(const Json& editList);
std::string formatDoubleCompact(double v);
double clampSlider(double v, double lo, double hi, const char* name, MergeContext& ctx);
std::string canonicalKindName(const std::string& raw);
bool hasInlineShapeFields(const Json& obj) noexcept;
// 图层自己的字段，不含内联形状。
const std::unordered_set<std::string>& layerFieldKeys();
bool setIfChanged(Json& obj, const char* key, const Json& value);
const char* variantKeyForKind(const std::string& kind);
// 换类型会丢掉原来的形状，所以要给全决定新形状的字段，不能拿默认值顶替。
bool hasShapePayloadForKind(const Json& entry, const std::string& kind);
void noteUnknownFields(const Json& obj, const std::unordered_set<std::string>& allowed, const char* context, MergeContext& ctx);

// 形状与栅格载荷合并（实现在 agent_mask_edit_shapes.cpp）
bool mergePayloadByKind(
    Json& targetComp,
    const std::string& kind,
    const Json& entry,
    bool isNewOrKindChange,
    MergeContext& ctx,
    MergeError& err
);

// 组件级合并与新建入口（实现在 agent_mask_edit_components.cpp）
bool patchExistingComponent(
    Json& targetComp,
    const Json& entry,
    bool fromInlineLayer,
    MergeContext& ctx,
    MergeError& err
);

bool buildNewComponent(
    const Json& entry,
    const std::string& layerId,
    std::unordered_set<std::string>& usedCompIds,
    bool fromInlineLayer,
    Json& outComp,
    MergeContext& ctx,
    MergeError& err
);

bool mergeLayerComponents(
    Json& targetLayer,
    const Json& editComponents,
    MergeContext& ctx,
    MergeError& err
);

bool validateFinalStack(
    const Json& layers,
    MergeError& err
);

}  // namespace agent_mask_detail
}  // namespace sony2fuji
