#include "domain/recipe/agent_mask_edit_internal.h"

#include "domain/effects/raster_mask.h"

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace sony2fuji {
namespace agent_mask_detail {
namespace {

bool applyCommonComponentFields(Json& targetComp, const Json& entry, bool fromInlineLayer, MergeContext& ctx, MergeError& err) {
    if (entry.contains("op") && !entry.at("op").is_null()) {
        if (!entry.at("op").is_string()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.op must be a string"};
            return false;
        }
        const std::string op = entry.at("op").get<std::string>();
        if (op != "add" && op != "subtract" && op != "intersect") {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.op must be add, subtract, or intersect"};
            return false;
        }
        setIfChanged(targetComp, "op", op);
    }
    if (!fromInlineLayer) {
        if (entry.contains("enabled") && !entry.at("enabled").is_null()) {
            if (!entry.at("enabled").is_boolean()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.enabled must be boolean"};
                return false;
            }
            setIfChanged(targetComp, "enabled", entry.at("enabled").get<bool>());
        }
        if (entry.contains("inverted") && !entry.at("inverted").is_null()) {
            if (!entry.at("inverted").is_boolean()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.inverted must be boolean"};
                return false;
            }
            setIfChanged(targetComp, "inverted", entry.at("inverted").get<bool>());
        }
    }
    if (entry.contains("opacity") && !entry.at("opacity").is_null()) {
        if (!isFiniteNumber(entry.at("opacity"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.opacity must be a finite number"};
            return false;
        }
        setIfChanged(targetComp, "opacity", clampSlider(entry.at("opacity").get<double>(), 0.0, 100.0, "opacity", ctx));
    }
    return true;
}

bool inferExplicitKind(const Json& entry, std::string& outKind, bool& hasKind, MergeError& err) {
    hasKind = false;
    if (entry.contains("kind") && !entry.at("kind").is_null()) {
        if (!entry.at("kind").is_string()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND, "kind must be a string"};
            return false;
        }
        outKind = canonicalKindName(entry.at("kind").get<std::string>());
        if (outKind.empty()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND, "Unknown mask kind \"" + entry.at("kind").get<std::string>() + "\""};
            return false;
        }
        hasKind = true;
        return true;
    }
    const std::pair<const char*, const char*> keys[] = {
        {"linear", "linear_gradient"}, {"radial", "radial_gradient"}, {"brush", "brush"},
        {"luminance_range", "luminance_range"}, {"color_range", "color_range"},
        {"low_sat_protect", "low_sat_protect"}, {"raster", "raster"},
    };
    for (const auto& [k, kind] : keys) {
        if (entry.contains(k) && !entry.at(k).is_null()) {
            if (hasKind) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "Component specifies multiple shape keys"};
                return false;
            }
            outKind = kind;
            hasKind = true;
        }
    }
    return true;
}

// 条目里真正会被读取的键；写了嵌套形状时，旁边平铺的同类参数不起作用。
std::unordered_set<std::string> usedEntryKeys(const Json& entry, const std::string& kind, bool fromInlineLayer) {
    std::unordered_set<std::string> s = {"id", "kind", "op", "enabled", "inverted", "opacity", "remove"};
    if (fromInlineLayer) s.insert(layerFieldKeys().begin(), layerFieldKeys().end());
    if (const char* vk = variantKeyForKind(kind)) {
        s.insert(vk);
        if (entry.contains(vk) && !entry.at(vk).is_null()) return s;
    }
    if (kind == "linear_gradient") s.insert({"start", "end", "feather"});
    else if (kind == "radial_gradient") s.insert({"center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint"});
    else if (kind == "brush") s.insert({"strokes"});
    else if (kind == "luminance_range") s.insert({"low", "high", "low_feather", "high_feather"});
    else if (kind == "color_range") {
        s.insert({"src_hue", "srcHue", "src_saturation", "srcSaturation", "src_luminance", "srcLuminance",
                  "range", "hue_range", "hueRange", "sat_range", "satRange", "lum_range", "lumRange"});
    } else if (kind == "low_sat_protect") s.insert({"threshold", "feather", "strength"});
    return s;
}

bool precheckComponentEdits(const Json& editComponents, MergeError& err) {
    std::unordered_set<std::string> seenEditIds;
    size_t nonRemoveCount = 0;
    for (const Json& ce : editComponents) {
        if (!ce.is_object()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "each component entry must be an object"};
            return false;
        }
        std::string cid;
        if (ce.contains("id") && !ce.at("id").is_null()) {
            if (!validateLabelString(ce.at("id"), kLocalMaskMaxIdBytes, "component.id", err)) return false;
            cid = ce.at("id").get<std::string>();
            if (!cid.empty() && !seenEditIds.insert(cid).second) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID, "Duplicate component id \"" + cid + "\""};
                return false;
            }
        }
        bool isRemove = false;
        if (ce.contains("remove") && !ce.at("remove").is_null()) {
            if (!ce.at("remove").is_boolean()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component.remove must be boolean"};
                return false;
            }
            isRemove = ce.at("remove").get<bool>();
            if (isRemove && cid.empty()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "component remove requires a non-empty id"};
                return false;
            }
        }
        if (!isRemove && ++nonRemoveCount > kLocalMaskMaxComponentsPerLayer * 2u) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "components exceeds 16"};
            return false;
        }
    }
    return true;
}

}  // namespace

bool patchExistingComponent(Json& targetComp, const Json& entry, bool fromInlineLayer, MergeContext& ctx, MergeError& err) {
    const std::string oldKind = targetComp.contains("kind") && targetComp.at("kind").is_string()
        ? canonicalKindName(targetComp.at("kind").get<std::string>()) : std::string();
    std::string reqKind;
    bool hasReqKind = false;
    if (!inferExplicitKind(entry, reqKind, hasReqKind, err)) return false;
    const std::string newKind = hasReqKind ? reqKind : oldKind;
    if (newKind.empty()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND, "Component has unknown kind"};
        return false;
    }

    if (!applyCommonComponentFields(targetComp, entry, fromInlineLayer, ctx, err)) return false;

    const bool kindChanged = newKind != oldKind;
    if (kindChanged) {
        if (!hasShapePayloadForKind(entry, newKind)) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA,
                   "Changing component kind to \"" + newKind + "\" requires data for the new kind"};
            return false;
        }
        if (const char* oldKey = variantKeyForKind(oldKind)) targetComp.erase(oldKey);
        targetComp["kind"] = newKind;
    }

    if (!mergePayloadByKind(targetComp, newKind, entry, kindChanged, ctx, err)) return false;
    auto used = usedEntryKeys(entry, newKind, fromInlineLayer);
    if (newKind == "raster") used.insert("feather");
    noteUnknownFields(entry, used, fromInlineLayer ? "layer" : "component", ctx);
    return true;
}

bool buildNewComponent(
    const Json& entry,
    const std::string& layerId,
    std::unordered_set<std::string>& usedCompIds,
    bool fromInlineLayer,
    Json& outComp,
    MergeContext& ctx,
    MergeError& err
) {
    std::string compId;
    if (!fromInlineLayer && entry.contains("id") && !entry.at("id").is_null()) {
        if (!validateLabelString(entry.at("id"), kLocalMaskMaxIdBytes, "component.id", err)) return false;
        compId = entry.at("id").get<std::string>();
    }
    if (compId.empty()) compId = allocateFreeId(usedCompIds, layerId, "-c");
    else usedCompIds.insert(compId);

    std::string kind;
    bool hasKind = false;
    if (!inferExplicitKind(entry, kind, hasKind, err)) return false;
    if (!hasKind) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA, "New mask component requires a kind or shape payload"};
        return false;
    }

    outComp = Json{
        {"id", compId}, {"kind", kind}, {"op", "add"},
        {"enabled", true}, {"inverted", false}, {"opacity", 100.0},
    };
    if (!applyCommonComponentFields(outComp, entry, fromInlineLayer, ctx, err)) return false;
    if (!mergePayloadByKind(outComp, kind, entry, true, ctx, err)) return false;
    noteUnknownFields(entry, usedEntryKeys(entry, kind, fromInlineLayer), fromInlineLayer ? "layer" : "component", ctx);
    return true;
}

bool mergeLayerComponents(Json& targetLayer, const Json& editComponents, MergeContext& ctx, MergeError& err) {
    if (!editComponents.is_array()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "components must be an array"};
        return false;
    }
    if (editComponents.empty()) return true;
    if (!precheckComponentEdits(editComponents, err)) return false;

    if (!targetLayer.contains("components") || !targetLayer.at("components").is_array()) {
        targetLayer["components"] = Json::array();
    }
    Json& comps = targetLayer["components"];
    const std::string layerId = targetLayer.contains("id") && targetLayer.at("id").is_string()
        ? targetLayer.at("id").get<std::string>() : std::string("mask");

    std::unordered_set<std::string> usedIds;
    for (const Json& c : comps) {
        if (c.is_object() && c.contains("id") && c.at("id").is_string() && !c.at("id").get<std::string>().empty()) {
            usedIds.insert(c.at("id").get<std::string>());
        }
    }
    // 预留本次编辑中已显式指定的组件 id，避免未命名新组件抢占后面显式命名的 id。
    for (const Json& ce : editComponents) {
        if (ce.is_object() && ce.contains("id") && ce.at("id").is_string() && !ce.at("id").get<std::string>().empty()) {
            usedIds.insert(ce.at("id").get<std::string>());
        }
    }

    for (const Json* item : removalsFirst(editComponents)) {
        const Json& ce = *item;
        const std::string cid = (ce.contains("id") && ce.at("id").is_string()) ? ce.at("id").get<std::string>() : std::string();
        std::vector<size_t> matches;
        if (!cid.empty()) {
            for (size_t i = 0; i < comps.size(); ++i) {
                if (comps[i].is_object() && comps[i].contains("id") && comps[i].at("id").is_string() &&
                    comps[i].at("id").get<std::string>() == cid) {
                    matches.push_back(i);
                }
            }
        }
        if (matches.size() > 1u) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID, "Stored layer contains duplicate component id \"" + cid + "\""};
            return false;
        }
        if (isRemoval(ce)) {
            if (matches.size() == 1u) comps.erase(comps.begin() + static_cast<std::ptrdiff_t>(matches[0]));
            else ctx.addNote("ignored remove for unknown component id \"" + cid + "\"");
            continue;
        }
        if (matches.size() == 1u) {
            if (!patchExistingComponent(comps[matches[0]], ce, false, ctx, err)) return false;
        } else {
            if (comps.size() >= kLocalMaskMaxComponentsPerLayer) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "components exceeds 16"};
                return false;
            }
            Json built;
            if (!buildNewComponent(ce, layerId, usedIds, false, built, ctx, err)) return false;
            comps.push_back(std::move(built));
        }
    }

    if (comps.empty()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA, "remove the layer instead"};
        return false;
    }
    if (comps.size() > kLocalMaskMaxComponentsPerLayer) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "components exceeds 16"};
        return false;
    }
    return true;
}

bool validateFinalStack(const Json& layers, MergeError& err) {
    if (!layers.is_array() || layers.size() > kLocalMaskMaxLayers) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "layers exceeds 16"};
        return false;
    }
    size_t totalBrushPoints = 0;
    RasterMaskBudget rasterBudget;
    for (const Json& layer : layers) {
        if (!layer.is_object() || !layer.contains("components") || !layer.at("components").is_array()) continue;
        const Json& comps = layer.at("components");
        if (comps.size() > kLocalMaskMaxComponentsPerLayer) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "components exceeds 16"};
            return false;
        }
        for (const Json& c : comps) {
            if (!c.is_object() || !c.contains("kind") || !c.at("kind").is_string()) continue;
            const std::string kind = c.at("kind").get<std::string>();
            if (kind == "brush" && c.contains("brush") && c.at("brush").is_object() &&
                c.at("brush").contains("strokes") && c.at("brush").at("strokes").is_array()) {
                for (const Json& s : c.at("brush").at("strokes")) {
                    if (s.is_object() && s.contains("points") && s.at("points").is_array()) {
                        const size_t n = s.at("points").size();
                        if (n > kLocalMaskMaxTotalBrushPoints - totalBrushPoints) {
                            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "total brush points exceed 32768"};
                            return false;
                        }
                        totalBrushPoints += n;
                    }
                }
            } else if (kind == "raster" && c.contains("raster") && c.at("raster").is_object()) {
                const Json& r = c.at("raster");
                if (r.contains("width") && r.contains("height") && r.contains("data") &&
                    r.at("width").is_number_integer() && r.at("height").is_number_integer() && r.at("data").is_string()) {
                    const uint32_t w = static_cast<uint32_t>(std::max<int64_t>(0, r.at("width").get<int64_t>()));
                    const uint32_t h = static_cast<uint32_t>(std::max<int64_t>(0, r.at("height").get<int64_t>()));
                    if (!rasterBudget.admit(w, h, r.at("data").get<std::string>().size())) {
                        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster mask budget exceeded"};
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

}  // namespace agent_mask_detail
}  // namespace sony2fuji
