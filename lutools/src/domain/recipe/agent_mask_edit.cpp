#include "domain/recipe/agent_mask_edit_internal.h"

#include "domain/tone/photo_tone_curve.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sony2fuji {
namespace agent_mask_detail {

std::string MergeContext::joinedNotes() const {
    std::string out;
    for (size_t i = 0; i < notes.size(); ++i) {
        if (i > 0) out += "; ";
        out += notes[i];
    }
    return out;
}

bool checkJsonDepth(const char* text, size_t maxDepth) noexcept {
    if (!text) return true;
    size_t depth = 0;
    bool inString = false;
    bool escaped = false;
    for (const char* p = text; *p != '\0'; ++p) {
        const char ch = *p;
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                inString = false;
            }
            continue;
        }
        if (ch == '"') {
            inString = true;
        } else if (ch == '[' || ch == '{') {
            if (++depth > maxDepth) return false;
        } else if (ch == ']' || ch == '}') {
            if (depth > 0) --depth;
        }
    }
    return true;
}

bool isFiniteNumber(const Json& v) noexcept {
    if (v.is_boolean() || !v.is_number()) return false;
    return std::isfinite(v.get<double>());
}

double normalizeZero(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

bool jsonSemanticallyEqual(const Json& a, const Json& b) noexcept {
    if (a.is_number() && !a.is_boolean() && b.is_number() && !b.is_boolean()) {
        // Linux 端按单精度存数，123.4 写出来是 123.4000015；差在单精度误差内就算没变。
        const double x = a.get<double>();
        const double y = b.get<double>();
        return std::fabs(x - y) <= std::max(1e-6, 1.2e-7 * std::max(std::fabs(x), std::fabs(y)));
    }
    if (a.type() != b.type()) return false;
    if (a.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!jsonSemanticallyEqual(a[i], b[i])) return false;
        }
        return true;
    }
    if (a.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            auto it = b.find(k);
            if (it == b.end() || !jsonSemanticallyEqual(v, *it)) return false;
        }
        return true;
    }
    return a == b;
}

bool validateLabelString(const Json& v, size_t maxBytes, const char* label, MergeError& err) {
    if (!v.is_string()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(label) + " must be a string"};
        return false;
    }
    const std::string s = v.get<std::string>();
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(label) + " contains control characters"};
            return false;
        }
    }
    if (s.size() > maxBytes) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, std::string(label) + " exceeds maximum length"};
        return false;
    }
    return true;
}

std::string truncateUtf8(const std::string& text, size_t maxBytes) {
    if (text.size() <= maxBytes) return text;
    size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(text[pos]) & 0xC0u) == 0x80u) --pos;
    return text.substr(0, pos);
}

std::string allocateFreeId(std::unordered_set<std::string>& taken, const std::string& prefix, const std::string& marker) {
    for (size_t n = 1;; ++n) {
        const std::string suffix = marker + std::to_string(n);
        const size_t headMax = kLocalMaskMaxIdBytes > suffix.size() ? kLocalMaskMaxIdBytes - suffix.size() : 0u;
        const std::string candidate = truncateUtf8(prefix, headMax) + suffix;
        if (taken.insert(candidate).second) return candidate;
    }
}

void fillMissingIds(Json& items, const std::string& prefix, const std::string& marker) {
    if (!items.is_array()) return;
    const auto lacksId = [](const Json& item) {
        const auto it = item.find("id");
        return it == item.end() || it->is_null() || (it->is_string() && it->get_ref<const std::string&>().empty());
    };
    std::unordered_set<std::string> taken;
    for (const Json& item : items) {
        if (item.is_object() && !lacksId(item) && item.at("id").is_string()) taken.insert(item.at("id").get<std::string>());
    }
    for (Json& item : items) {
        if (item.is_object() && lacksId(item)) item["id"] = allocateFreeId(taken, prefix, marker);
    }
}

bool isRemoval(const Json& entry) {
    return entry.contains("remove") && entry.at("remove").is_boolean() && entry.at("remove").get<bool>();
}

std::vector<const Json*> removalsFirst(const Json& editList) {
    std::vector<const Json*> ordered;
    ordered.reserve(editList.size());
    for (const bool removals : {true, false}) {
        for (const Json& entry : editList) {
            if (isRemoval(entry) == removals) ordered.push_back(&entry);
        }
    }
    return ordered;
}

std::string formatDoubleCompact(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", normalizeZero(v));
    return std::string(buf);
}

double clampSlider(double v, double lo, double hi, const char* name, MergeContext& ctx) {
    const double raw = normalizeZero(v);
    const double clamped = normalizeZero(std::clamp(raw, lo, hi));
    if (clamped != raw) {
        ctx.addNote(std::string(name) + " " + formatDoubleCompact(raw) + " -> " + formatDoubleCompact(clamped));
    }
    return clamped;
}

std::string canonicalKindName(const std::string& raw) {
    if (raw == "linear" || raw == "linear_gradient") return "linear_gradient";
    if (raw == "radial" || raw == "radial_gradient") return "radial_gradient";
    if (raw == "brush" || raw == "luminance_range" || raw == "color_range" ||
        raw == "low_sat_protect" || raw == "raster") {
        return raw;
    }
    return "";
}

bool hasInlineShapeFields(const Json& obj) noexcept {
    static const char* const kKeys[] = {
        "kind", "linear", "radial", "brush", "luminance_range", "color_range", "low_sat_protect", "raster"
    };
    for (const char* k : kKeys) {
        if (obj.contains(k) && !obj.at(k).is_null()) return true;
    }
    return false;
}

const std::unordered_set<std::string>& layerFieldKeys() {
    static const std::unordered_set<std::string> kKeys = {
        "id", "name", "enabled", "inverted", "amount", "components", "adjustments", "remove"
    };
    return kKeys;
}

namespace {

bool parseToneCurveJson(const Json& node, Json& outCanonical, bool& isLegacy, MergeError& err) {
    if (!node.is_object()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve must be an object"};
        return false;
    }
    for (const auto& kv : node.items()) {
        if (kv.key() == "algorithm" || kv.key() == "refine_saturation") {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED,
                   "local mask tone_curve does not support " + kv.key()};
            return false;
        }
        if (kv.key() != "mode" && kv.key() != "points") {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED,
                   "tone_curve has unsupported key: " + kv.key()};
            return false;
        }
    }
    if (!node.contains("mode") || !node.at("mode").is_string()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve.mode must be a string"};
        return false;
    }
    const std::string mode = node.at("mode").get<std::string>();
    if (mode == "legacy") {
        // legacy 表示没有曲线；带着真实控制点多半是写错了 mode，照收会把已存的曲线删掉。
        const auto points = node.find("points");
        const bool straight = points == node.end() || points->is_null() || (points->is_array() &&
            (points->empty() || *points == Json::array({Json::array({0, 0}), Json::array({1, 1})})));
        if (!straight) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve with mode legacy takes no points"};
            return false;
        }
        isLegacy = true;
        return true;
    }
    if (mode != "custom" || !node.contains("points") || !node.at("points").is_array()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve requires mode legacy or custom with points array"};
        return false;
    }
    const Json& ptsIn = node.at("points");
    if (ptsIn.size() < 2u || ptsIn.size() > SONY2FUJI_TONE_CURVE_MAX_POINTS) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve.points must have 2.." + std::to_string(SONY2FUJI_TONE_CURVE_MAX_POINTS) + " points"};
        return false;
    }
    ToneCurveConfig cfg{};
    cfg.mode = ToneCurveMode::Custom;
    cfg.count = static_cast<uint32_t>(ptsIn.size());
    Json ptsOut = Json::array();
    for (size_t i = 0; i < ptsIn.size(); ++i) {
        const Json& pt = ptsIn[i];
        if (!pt.is_array() || pt.size() != 2u || !isFiniteNumber(pt[0]) || !isFiniteNumber(pt[1])) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve points must be [x, y] finite number pairs"};
            return false;
        }
        const double x = normalizeZero(pt[0].get<double>());
        const double y = normalizeZero(pt[1].get<double>());
        cfg.points[i] = {x, y};
        ptsOut.push_back(Json::array({x, y}));
    }
    if (!validToneCurve(cfg, ToneCurveEndpoints::Free)) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "tone_curve points are out of range or not strictly increasing"};
        return false;
    }
    isLegacy = false;
    outCanonical = Json{{"mode", "custom"}, {"points", std::move(ptsOut)}};
    return true;
}

bool mergeAdjustments(Json& targetAdj, const Json& editAdj, MergeContext& ctx, MergeError& err) {
    if (!editAdj.is_object()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "adjustments must be an object"};
        return false;
    }
    if (!targetAdj.is_object()) targetAdj = Json::object();

    struct SliderSpec {
        const char* canonical;
        const char* dotted;
        const char* alias;
        double lo;
        double hi;
        double dottedDivisor;
    };
    static const SliderSpec kSliders[] = {
        {"exposure_ev", "light.exposure", "exposure", -4.0, 4.0, 1.0},
        {"contrast", "light.contrast", nullptr, -1.0, 1.0, 100.0},
        {"highlights", "light.highlights", nullptr, -1.0, 1.0, -100.0},
        {"shadows", "light.shadows", nullptr, -1.0, 1.0, 100.0},
        {"black_point", "tone.black_point", nullptr, -1.0, 1.0, 100.0},
        {"white_point", "tone.white_point", nullptr, -1.0, 1.0, 100.0},
        {"temperature", nullptr, nullptr, -100.0, 100.0, 1.0},
        {"tint", nullptr, nullptr, -100.0, 100.0, 1.0},
        {"saturation", "color.saturation", nullptr, -1.0, 1.0, 100.0},
        {"hue_shift", nullptr, nullptr, -180.0, 180.0, 1.0},
        {"texture", "effects.texture", nullptr, -1.0, 1.0, 100.0},
        {"clarity", "effects.clarity", nullptr, -1.0, 1.0, 100.0},
        {"dehaze", "effects.dehaze", nullptr, -1.0, 1.0, 100.0},
        {"sharpening", "detail.sharpening", nullptr, -1.0, 1.0, 100.0},
        {"denoise", nullptr, nullptr, 0.0, 1.0, 1.0},
    };

    std::unordered_set<std::string> knownKeys = {"tone_curve", "toneCurve"};
    for (const auto& sp : kSliders) {
        knownKeys.insert(sp.canonical);
        if (sp.dotted) knownKeys.insert(sp.dotted);
        if (sp.alias) knownKeys.insert(sp.alias);
    }

    for (const auto& sp : kSliders) {
        std::vector<std::pair<const char*, double>> values;
        auto checkKey = [&](const char* k, double divisor) -> bool {
            if (!k || !editAdj.contains(k) || editAdj.at(k).is_null()) return true;
            if (!isFiniteNumber(editAdj.at(k))) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string("adjustments.") + k + " must be a finite number"};
                return false;
            }
            const double raw = editAdj.at(k).get<double>();
            const double scaled = (divisor == 1.0) ? raw : (raw / divisor);
            values.emplace_back(k, normalizeZero(scaled));
            return true;
        };
        if (!checkKey(sp.canonical, 1.0) || !checkKey(sp.dotted, sp.dottedDivisor) || !checkKey(sp.alias, 1.0)) {
            return false;
        }
        if (values.empty()) continue;
        for (size_t i = 1; i < values.size(); ++i) {
            if (std::fabs(values[i].second - values[0].second) > 1e-5) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED,
                       std::string("Conflicting values for ") + values[0].first + " and " + values[i].first};
                return false;
            }
        }
        const double clamped = clampSlider(values[0].second, sp.lo, sp.hi, sp.canonical, ctx);
        const auto existing = targetAdj.find(sp.canonical);
        const double current = (existing != targetAdj.end() && isFiniteNumber(*existing))
            ? existing->get<double>() : 0.0;
        if (std::fabs(clamped - current) > 1e-6) {
            if (clamped == 0.0) targetAdj.erase(sp.canonical);
            else targetAdj[sp.canonical] = clamped;
        }
    }

    const bool hasSnakeCurve = editAdj.contains("tone_curve") && !editAdj.at("tone_curve").is_null();
    const bool hasCamelCurve = editAdj.contains("toneCurve") && !editAdj.at("toneCurve").is_null();
    if (hasSnakeCurve || hasCamelCurve) {
        Json c1, c2;
        bool leg1 = false, leg2 = false;
        if (hasSnakeCurve && !parseToneCurveJson(editAdj.at("tone_curve"), c1, leg1, err)) return false;
        if (hasCamelCurve && !parseToneCurveJson(editAdj.at("toneCurve"), c2, leg2, err)) return false;
        if (hasSnakeCurve && hasCamelCurve && (leg1 != leg2 || (!leg1 && !jsonSemanticallyEqual(c1, c2)))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "Conflicting values for tone_curve and toneCurve"};
            return false;
        }
        const bool isLegacy = hasSnakeCurve ? leg1 : leg2;
        const Json& curve = hasSnakeCurve ? c1 : c2;
        if (isLegacy) {
            if (targetAdj.contains("tone_curve")) {
                Json existingCurve;
                bool existingLegacy = false;
                MergeError ignoreErr;
                if (!parseToneCurveJson(targetAdj.at("tone_curve"), existingCurve, existingLegacy, ignoreErr) || !existingLegacy) {
                    targetAdj.erase("tone_curve");
                }
            }
        } else if (!targetAdj.contains("tone_curve") || !jsonSemanticallyEqual(targetAdj.at("tone_curve"), curve)) {
            targetAdj["tone_curve"] = curve;
        }
    }

    for (const auto& [k, _] : editAdj.items()) {
        if (knownKeys.find(k) == knownKeys.end()) {
            ctx.addNote("ignored unknown adjustment \"" + k + "\"");
        }
    }
    return true;
}

bool patchExistingLayer(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    if (entry.contains("name") && !entry.at("name").is_null()) {
        if (!validateLabelString(entry.at("name"), kLocalMaskMaxNameBytes, "layer.name", err)) return false;
        const bool bothEmpty = !target.contains("name") && entry.at("name").get_ref<const std::string&>().empty();
        if (!bothEmpty && (!target.contains("name") || target.at("name") != entry.at("name"))) target["name"] = entry.at("name");
    }
    if (entry.contains("enabled") && !entry.at("enabled").is_null()) {
        if (!entry.at("enabled").is_boolean()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.enabled must be boolean"};
            return false;
        }
        if (!target.contains("enabled") || target.at("enabled") != entry.at("enabled")) target["enabled"] = entry.at("enabled");
    }
    if (entry.contains("inverted") && !entry.at("inverted").is_null()) {
        if (!entry.at("inverted").is_boolean()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.inverted must be boolean"};
            return false;
        }
        if (!target.contains("inverted") || target.at("inverted") != entry.at("inverted")) target["inverted"] = entry.at("inverted");
    }
    if (entry.contains("amount") && !entry.at("amount").is_null()) {
        if (!isFiniteNumber(entry.at("amount"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.amount must be a finite number"};
            return false;
        }
        const double amt = clampSlider(entry.at("amount").get<double>(), 0.0, 100.0, "amount", ctx);
        if (!target.contains("amount") || !jsonSemanticallyEqual(target.at("amount"), Json(amt))) target["amount"] = amt;
    }
    if (entry.contains("adjustments") && !entry.at("adjustments").is_null()) {
        if (!target.contains("adjustments") || !target.at("adjustments").is_object()) target["adjustments"] = Json::object();
        if (!mergeAdjustments(target["adjustments"], entry.at("adjustments"), ctx, err)) return false;
    }
    const bool hasComps = entry.contains("components") && !entry.at("components").is_null();
    if (hasComps) {
        if (!mergeLayerComponents(target, entry.at("components"), ctx, err)) return false;
        noteUnknownFields(entry, layerFieldKeys(), "layer", ctx);
    } else if (hasInlineShapeFields(entry)) {
        if (!target.contains("components") || !target.at("components").is_array() || target.at("components").size() != 1u) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "Inline shape fields require a single-component layer; use components array"};
            return false;
        }
        if (!patchExistingComponent(target["components"][0], entry, true, ctx, err)) return false;
    } else {
        noteUnknownFields(entry, layerFieldKeys(), "layer", ctx);
    }
    return true;
}

bool buildNewLayer(
    const Json& entry,
    size_t newPosition1Based,
    std::unordered_set<std::string>& usedLayerIds,
    Json& outLayer,
    MergeContext& ctx,
    MergeError& err
) {
    std::string layerId;
    if (entry.contains("id") && !entry.at("id").is_null()) {
        if (!validateLabelString(entry.at("id"), kLocalMaskMaxIdBytes, "layer.id", err)) return false;
        layerId = entry.at("id").get<std::string>();
    }
    if (layerId.empty()) layerId = allocateFreeId(usedLayerIds, "mask", "-");
    else usedLayerIds.insert(layerId);

    std::string name = "Mask " + std::to_string(newPosition1Based);
    if (entry.contains("name") && !entry.at("name").is_null()) {
        if (!validateLabelString(entry.at("name"), kLocalMaskMaxNameBytes, "layer.name", err)) return false;
        name = entry.at("name").get<std::string>();
    }
    bool enabled = true;
    if (entry.contains("enabled") && !entry.at("enabled").is_null()) {
        if (!entry.at("enabled").is_boolean()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.enabled must be boolean"};
            return false;
        }
        enabled = entry.at("enabled").get<bool>();
    }
    bool inverted = false;
    if (entry.contains("inverted") && !entry.at("inverted").is_null()) {
        if (!entry.at("inverted").is_boolean()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.inverted must be boolean"};
            return false;
        }
        inverted = entry.at("inverted").get<bool>();
    }
    double amount = 100.0;
    if (entry.contains("amount") && !entry.at("amount").is_null()) {
        if (!isFiniteNumber(entry.at("amount"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.amount must be a finite number"};
            return false;
        }
        amount = clampSlider(entry.at("amount").get<double>(), 0.0, 100.0, "amount", ctx);
    }

    outLayer = Json{
        {"id", layerId},
        {"enabled", enabled},
        {"inverted", inverted},
        {"amount", amount},
        {"components", Json::array()},
        {"adjustments", Json::object()},
    };
    if (!name.empty()) outLayer["name"] = name;

    const bool hasComps = entry.contains("components") && !entry.at("components").is_null();
    if (hasComps) {
        if (!entry.at("components").is_array()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "components must be an array"};
            return false;
        }
        if (entry.at("components").empty()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA, "New layer must have at least one component"};
            return false;
        }
        if (!mergeLayerComponents(outLayer, entry.at("components"), ctx, err)) return false;
        noteUnknownFields(entry, layerFieldKeys(), "layer", ctx);
    } else {
        std::unordered_set<std::string> usedCompIds;
        Json comp;
        if (!buildNewComponent(entry, layerId, usedCompIds, true, comp, ctx, err)) return false;
        outLayer["components"].push_back(std::move(comp));
    }

    if (entry.contains("adjustments") && !entry.at("adjustments").is_null()) {
        if (!mergeAdjustments(outLayer["adjustments"], entry.at("adjustments"), ctx, err)) return false;
    }
    return true;
}

bool precheckLayerEdits(const Json& editList, MergeError& err) {
    std::unordered_set<std::string> seenEditIds;
    size_t nonRemoveCount = 0;
    for (const Json& item : editList) {
        if (!item.is_object()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "each mask edit entry must be an object"};
            return false;
        }
        std::string id;
        if (item.contains("id") && !item.at("id").is_null()) {
            if (!validateLabelString(item.at("id"), kLocalMaskMaxIdBytes, "layer.id", err)) return false;
            id = item.at("id").get<std::string>();
            if (!id.empty() && !seenEditIds.insert(id).second) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID, "Duplicate layer id \"" + id + "\" in edit"};
                return false;
            }
        }
        bool isRemove = false;
        if (item.contains("remove") && !item.at("remove").is_null()) {
            if (!item.at("remove").is_boolean()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer.remove must be boolean"};
                return false;
            }
            isRemove = item.at("remove").get<bool>();
            if (isRemove && id.empty()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "layer remove requires a non-empty id"};
                return false;
            }
        }
        if (!isRemove && ++nonRemoveCount > kLocalMaskMaxLayers * 2u) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "mask edit exceeds maximum layer count"};
            return false;
        }
    }
    return true;
}

bool parseMaskStack(const char* text, const char* label, Json& stack, MergeError& err) {
    stack = Json{{"layers", Json::array()}};
    if (text && text[0] != '\0') {
        stack = Json::parse(text, nullptr, false);
        if (stack.is_discarded() || !stack.is_object() || !stack.contains("layers") || !stack.at("layers").is_array()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(label) + " must be an object with a layers array"};
            return false;
        }
    }
    // 旧版本存下的图层和组件可能没有编号。先按固定规则补齐，列给代理看和合并用的就是同一批编号，原样发回不会变成新增。
    fillMissingIds(stack["layers"], "mask", "-");
    for (Json& layer : stack["layers"]) {
        if (!layer.is_object() || !layer.contains("components") || !layer.at("id").is_string()) continue;
        fillMissingIds(layer["components"], layer.at("id").get<std::string>(), "-c");
    }
    return true;
}

const Json* findLayer(const Json& layers, const std::string& id) {
    for (const Json& layer : layers) {
        if (layer.is_object() && layer.contains("id") && layer.at("id") == id) return &layer;
    }
    return nullptr;
}

// 代理按旧样子写的改动会盖掉用户后来的修改，所以点名的图层必须还是它最后看到的样子。
bool checkNamedLayersAsLastRead(const Json& stored, const Json& known, const Json& editList, MergeError& err) {
    std::string names;
    for (const Json& entry : editList) {
        const auto id = entry.find("id");
        if (id == entry.end() || !id->is_string() || id->get_ref<const std::string&>().empty()) continue;
        const Json* now = findLayer(stored.at("layers"), id->get_ref<const std::string&>());
        const Json* before = findLayer(known.at("layers"), id->get_ref<const std::string&>());
        if (now == before || (now && before && jsonSemanticallyEqual(*now, *before))) continue;
        names += (names.empty() ? "\"" : ", \"") + id->get<std::string>() + "\"";
    }
    if (names.empty()) return true;
    err = {SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ,
           "Not as you last read them (changed, deleted or never read): " + names +
           ". No mask change was applied; call get_state and base the mask edit on the masks it returns"};
    return false;
}

}  // namespace
}  // namespace agent_mask_detail

AgentMaskEditOutcome applyAgentMaskEdit(const char* storedMasksJson, const char* knownMasksJson, const char* editJson) {
    using namespace agent_mask_detail;
    auto fail = [](const MergeError& e) -> AgentMaskEditOutcome {
        AgentMaskEditOutcome out;
        out.reason = e.reason;
        out.detailUtf8 = e.detail;
        return out;
    };

    if (!checkJsonDepth(storedMasksJson, kMaxJsonNestingDepth) || !checkJsonDepth(knownMasksJson, kMaxJsonNestingDepth) ||
        !checkJsonDepth(editJson, kMaxJsonNestingDepth)) {
        return fail({SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "JSON nesting depth exceeds limit"});
    }

    MergeError err;
    Json stored;
    if (!parseMaskStack(storedMasksJson, "stored_masks_json", stored, err)) return fail(err);

    if (!editJson) return fail({SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "edit_json must not be null"});
    const Json edit = Json::parse(editJson, nullptr, false);
    if (edit.is_discarded()) return fail({SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "edit_json is not valid JSON"});

    const Json* editList = nullptr;
    if (edit.is_null()) {
        AgentMaskEditOutcome ok;
        ok.canonicalMasksJson = stored.dump();
        return ok;
    }
    if (edit.is_array()) {
        editList = &edit;
    } else if (edit.is_object()) {
        if (!edit.contains("layers") || !edit.at("layers").is_array() || edit.size() != 1u) {
            return fail({SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "mask edit object must contain only a layers array"});
        }
        editList = &edit.at("layers");
    } else {
        return fail({SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "mask edit must be null, an array, or {layers:[...]}"});
    }

    if (editList->empty()) {
        AgentMaskEditOutcome ok;
        ok.canonicalMasksJson = stored.dump();
        return ok;
    }

    if (!precheckLayerEdits(*editList, err)) return fail(err);

    // 通常什么都没变，两份文本一样，不必把带图像数据的蒙版再解析一遍。
    if (!knownMasksJson || !storedMasksJson || std::strcmp(knownMasksJson, storedMasksJson) != 0) {
        Json known;
        if (!parseMaskStack(knownMasksJson, "known_masks_json", known, err) ||
            !checkNamedLayersAsLastRead(stored, known, *editList, err)) {
            return fail(err);
        }
    }

    Json resultLayers = stored.at("layers");
    std::vector<int> origIndexForSlot(resultLayers.size());
    for (size_t i = 0; i < resultLayers.size(); ++i) origIndexForSlot[i] = static_cast<int>(i);

    std::unordered_set<std::string> usedLayerIds;
    for (const Json& l : resultLayers) {
        if (l.is_object() && l.contains("id") && l.at("id").is_string() && !l.at("id").get<std::string>().empty()) {
            usedLayerIds.insert(l.at("id").get<std::string>());
        }
    }
    // 预留本次编辑中已显式指定的图层 id，避免前面未命名的新图层抢占后面显式命名的 id。
    for (const Json& e : *editList) {
        if (e.is_object() && e.contains("id") && e.at("id").is_string() && !e.at("id").get<std::string>().empty()) {
            usedLayerIds.insert(e.at("id").get<std::string>());
        }
    }

    MergeContext ctx;
    for (const Json* item : removalsFirst(*editList)) {
        const Json& entry = *item;
        const std::string id = (entry.contains("id") && entry.at("id").is_string()) ? entry.at("id").get<std::string>() : std::string();

        std::vector<size_t> matches;
        if (!id.empty()) {
            for (size_t i = 0; i < resultLayers.size(); ++i) {
                if (resultLayers[i].is_object() && resultLayers[i].contains("id") &&
                    resultLayers[i].at("id").is_string() && resultLayers[i].at("id").get<std::string>() == id) {
                    matches.push_back(i);
                }
            }
        }
        if (matches.size() > 1u) {
            return fail({SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID, "Stored masks contain duplicate layer id \"" + id + "\""});
        }
        if (isRemoval(entry)) {
            if (matches.size() == 1u) {
                resultLayers.erase(resultLayers.begin() + static_cast<std::ptrdiff_t>(matches[0]));
                origIndexForSlot.erase(origIndexForSlot.begin() + static_cast<std::ptrdiff_t>(matches[0]));
            } else {
                ctx.addNote("ignored remove for unknown layer id \"" + id + "\"");
            }
            continue;
        }
        if (matches.size() == 1u) {
            if (!patchExistingLayer(resultLayers[matches[0]], entry, ctx, err)) return fail(err);
        } else {
            if (resultLayers.size() >= kLocalMaskMaxLayers) {
                return fail({SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "layers exceeds 16"});
            }
            Json built;
            if (!buildNewLayer(entry, resultLayers.size() + 1u, usedLayerIds, built, ctx, err)) return fail(err);
            resultLayers.push_back(std::move(built));
            origIndexForSlot.push_back(-1);
        }
    }

    if (!validateFinalStack(resultLayers, err)) return fail(err);

    const Json& origLayers = stored.at("layers");
    std::vector<bool> origSurvived(origLayers.size(), false);
    AgentMaskEditOutcome ok;
    for (size_t i = 0; i < resultLayers.size(); ++i) {
        const int origIdx = origIndexForSlot[i];
        if (origIdx < 0) {
            ++ok.addedLayers;
        } else {
            origSurvived[static_cast<size_t>(origIdx)] = true;
            if (!jsonSemanticallyEqual(resultLayers[i], origLayers[static_cast<size_t>(origIdx)])) {
                ++ok.changedLayers;
            }
        }
    }
    for (bool kept : origSurvived) {
        if (!kept) ++ok.removedLayers;
    }

    Json outObj = stored;
    outObj["layers"] = std::move(resultLayers);
    ok.canonicalMasksJson = outObj.dump();
    ok.detailUtf8 = ctx.joinedNotes();
    return ok;
}

}  // namespace sony2fuji
