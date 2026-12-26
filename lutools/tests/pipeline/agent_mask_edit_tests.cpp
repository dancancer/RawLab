#include "sony2fuji/ffi/sony2fuji_agent_mask_edit.h"

#include "domain/effects/raster_mask_codec.h"
#include "tests/test_harness.h"

#define CHECK RAWLAB_CHECK
#define REQUIRE RAWLAB_REQUIRE

#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

using Json = nlohmann::json;

const char* reasonToString(sony2fuji_agent_mask_edit_reason r) {
    switch (r) {
        case SONY2FUJI_AGENT_MASK_EDIT_OK: return "ok";
        case SONY2FUJI_AGENT_MASK_EDIT_HDR_UNSUPPORTED: return "hdr_unsupported";
        case SONY2FUJI_AGENT_MASK_EDIT_MULTIPLE_LISTS: return "multiple_lists";
        case SONY2FUJI_AGENT_MASK_EDIT_MALFORMED: return "malformed";
        case SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID: return "duplicate_id";
        case SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED: return "limit_exceeded";
        case SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND: return "unknown_kind";
        case SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA: return "missing_data";
        case SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH: return "raster_mismatch";
        case SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ: return "changed_since_read";
    }
    return "unknown";
}

struct CallResult {
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    sony2fuji_agent_mask_edit_reason reason = SONY2FUJI_AGENT_MASK_EDIT_OK;
    uint32_t added = 0;
    uint32_t changed = 0;
    uint32_t removed = 0;
    std::string masksJson;
    std::string detail;
};

CallResult callMaskEditSince(const char* stored, const char* known, const char* edit) {
    sony2fuji_agent_mask_edit_result_v1 res{};
    res.version = SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION;
    res.struct_size = sizeof(res);
    CallResult out;
    out.status = sony2fuji_apply_agent_mask_edit(stored, known, edit, &res);
    out.reason = res.reason;
    out.added = res.added_layers;
    out.changed = res.changed_layers;
    out.removed = res.removed_layers;
    if (res.canonical_masks_json.data && res.canonical_masks_json.size_bytes > 0) {
        out.masksJson.assign(static_cast<const char*>(res.canonical_masks_json.data), res.canonical_masks_json.size_bytes);
    }
    if (res.detail_utf8.data && res.detail_utf8.size_bytes > 0) {
        out.detail.assign(static_cast<const char*>(res.detail_utf8.data), res.detail_utf8.size_bytes);
    }
    sony2fuji_release_blob(&res.canonical_masks_json);
    sony2fuji_release_blob(&res.detail_utf8);
    return out;
}

// 代理看到的就是现在存着的蒙版。
CallResult callMaskEdit(const char* stored, const char* edit) {
    return callMaskEditSince(stored, stored, edit);
}

bool jsonApproxEqual(const Json& a, const Json& b) {
    if (a.is_number() && !a.is_boolean() && b.is_number() && !b.is_boolean()) {
        return std::fabs(a.get<double>() - b.get<double>()) <= 1e-5;
    }
    if (a.type() != b.type()) return false;
    if (a.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!jsonApproxEqual(a[i], b[i])) return false;
        }
        return true;
    }
    if (a.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            auto it = b.find(k);
            if (it == b.end() || !jsonApproxEqual(v, *it)) return false;
        }
        return true;
    }
    return a == b;
}

Json stripRasterData(Json stack) {
    if (!stack.is_object() || !stack.contains("layers") || !stack.at("layers").is_array()) return stack;
    for (Json& l : stack["layers"]) {
        if (!l.is_object() || !l.contains("components") || !l.at("components").is_array()) continue;
        for (Json& c : l["components"]) {
            if (c.is_object() && c.contains("raster") && c.at("raster").is_object()) {
                c["raster"].erase("data");
            }
        }
    }
    return stack;
}

void testFixtureTable() {
    const std::string path = std::string(SHARED_FIXTURE_DIR) + "/agent-mask-edits-v1.json";
    std::ifstream ifs(path);
    REQUIRE(ifs.good(), "open Shared/fixtures/agent-mask-edits-v1.json");
    Json doc;
    ifs >> doc;
    REQUIRE(doc.is_object() && doc.contains("stored_presets") && doc.contains("cases"), "valid fixture schema");
    const Json& presets = doc.at("stored_presets");
    const Json& cases = doc.at("cases");
    REQUIRE(cases.size() >= 80u, "fixture contains at least 80 cases");

    for (const Json& tc : cases) {
        const std::string id = tc.at("id").get<std::string>();
        const Json& storedObj = presets.at(tc.at("stored").get<std::string>());
        const std::string expectedReason = tc.at("expected_reason").get<std::string>();

        if (tc.contains("steps")) {
            std::string currentJson = storedObj.dump();
            for (const Json& step : tc.at("steps")) {
                const CallResult r = callMaskEdit(currentJson.c_str(), step.dump().c_str());
                CHECK(r.status == SONY2FUJI_STATUS_OK, id + ": step status OK");
                CHECK(std::string(reasonToString(r.reason)) == "ok", id + ": step reason ok (got " + reasonToString(r.reason) + " detail=" + r.detail + ")");
                currentJson = r.masksJson;
            }
            const Json actual = Json::parse(currentJson);
            CHECK(jsonApproxEqual(actual, tc.at("expected_masks")), id + ": final multi-step masks match");
            continue;
        }

        const std::string storedStr = storedObj.dump();
        const std::string editStr = tc.at("edit").dump();
        const Json known = tc.contains("known")
            ? (tc.at("known").is_null() ? Json() : presets.at(tc.at("known").get<std::string>())) : storedObj;
        // 换一种排版，逼核心真去比较，而不是因为两份文本相同就跳过。
        const std::string knownStr = known.is_null() ? std::string() : known.dump(1);
        const CallResult r = callMaskEditSince(storedStr.c_str(), knownStr.c_str(), editStr.c_str());
        CHECK(r.status == SONY2FUJI_STATUS_OK, id + ": FFI status OK");
        CHECK(std::string(reasonToString(r.reason)) == expectedReason,
              id + ": reason expected=" + expectedReason + " actual=" + reasonToString(r.reason) + " detail=" + r.detail);

        if (tc.contains("expected_detail_contains")) {
            const std::string needle = tc.at("expected_detail_contains").get<std::string>();
            CHECK(r.detail.find(needle) != std::string::npos,
                  id + ": detail should contain '" + needle + "' got '" + r.detail + "'");
        }

        if (expectedReason == "ok") {
            const Json expectedMasks = tc.value("expected_unchanged", false) ? storedObj : tc.at("expected_masks");
            const Json actual = Json::parse(r.masksJson, nullptr, false);
            CHECK(!actual.is_discarded(), id + ": output JSON parses");
            CHECK(jsonApproxEqual(actual, expectedMasks),
                  id + ": output masks mismatch\n  actual=" + r.masksJson + "\n  expect=" + expectedMasks.dump());
            if (tc.contains("expected_counts")) {
                const Json& cnt = tc.at("expected_counts");
                CHECK(r.added == cnt.at("added").get<uint32_t>(), id + ": added_layers");
                CHECK(r.changed == cnt.at("changed").get<uint32_t>(), id + ": changed_layers");
                CHECK(r.removed == cnt.at("removed").get<uint32_t>(), id + ": removed_layers");
            }
        } else {
            CHECK(r.masksJson.empty(), id + ": refused call returns empty canonical_masks_json");
            CHECK(r.added == 0 && r.changed == 0 && r.removed == 0, id + ": refused call counts are zero");
            CHECK(!r.detail.empty(), id + ": refused call provides diagnostic detail");
        }
    }
}

void testCAbiAndAbuseInputs() {
    sony2fuji_agent_mask_edit_result_v1 badVer{};
    badVer.version = 99u;
    badVer.struct_size = sizeof(badVer);
    CHECK(sony2fuji_apply_agent_mask_edit(nullptr, nullptr, "[]", nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "null out_result rejected");
    CHECK(sony2fuji_apply_agent_mask_edit(nullptr, nullptr, "[]", &badVer) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "wrong version rejected");
    badVer.version = SONY2FUJI_AGENT_MASK_EDIT_RESULT_VERSION;
    badVer.struct_size = 4u;
    CHECK(sony2fuji_apply_agent_mask_edit(nullptr, nullptr, "[]", &badVer) == SONY2FUJI_STATUS_INVALID_ARGUMENT, "small struct_size rejected");

    const CallResult nullStored = callMaskEdit(nullptr, "null");
    CHECK(nullStored.status == SONY2FUJI_STATUS_OK && nullStored.reason == SONY2FUJI_AGENT_MASK_EDIT_OK, "null stored + null edit ok");
    CHECK(nullStored.masksJson == "{\"layers\":[]}", "null stored yields empty layers");

    const CallResult nullEdit = callMaskEdit("{\"layers\":[]}", nullptr);
    CHECK(nullEdit.status == SONY2FUJI_STATUS_OK && nullEdit.reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "null edit_json malformed");

    for (const char* unreadable : {"nonsense", "{}", "[]", "{\"layers\":null}"}) {
        const CallResult r = callMaskEdit(unreadable, "[{\"kind\":\"linear\"}]");
        CHECK(r.status == SONY2FUJI_STATUS_OK && r.reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED && r.masksJson.empty(),
              std::string("unreadable stored masks are a refusal: ") + unreadable);
    }

    // 100000 层嵌套 JSON 必须在递归解析前被拦截，不崩溃。
    const std::string deep100k = std::string(100000, '[') + std::string(100000, ']');
    const CallResult deepRes = callMaskEdit("{\"layers\":[]}", deep100k.c_str());
    CHECK(deepRes.status == SONY2FUJI_STATUS_OK && deepRes.reason == SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "100k nesting refused cleanly");

    // 400 层嵌套对象
    const std::string deep400 = std::string(400, '[') + std::string(400, ']');
    CHECK(callMaskEdit("{\"layers\":[]}", deep400.c_str()).reason == SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "400 nesting refused");

    // 200000 重复图层
    std::string hugeDup = "[";
    for (int i = 0; i < 200000; ++i) {
        if (i > 0) hugeDup += ",";
        hugeDup += "{\"id\":\"brush\"}";
    }
    hugeDup += "]";
    CHECK(callMaskEdit("{\"layers\":[]}", hugeDup.c_str()).reason == SONY2FUJI_AGENT_MASK_EDIT_DUPLICATE_ID, "200k dup layers refused");

    // 1e999 / lone surrogate / NUL in id / 40-digit amount / -0.0
    CHECK(callMaskEdit("{\"layers\":[]}", "[{\"id\":\"a\",\"adjustments\":{\"light.contrast\":1e999}}]").reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "1e999 malformed");
    CHECK(callMaskEdit("{\"layers\":[]}", "[{\"id\":\"a\",\"name\":\"\\ud800x\"}]").reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "lone surrogate malformed");
    CHECK(callMaskEdit("{\"layers\":[]}", "[{\"id\":\"a\\u0000b\",\"kind\":\"radial\"}]").reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "NUL in id malformed");

    const std::string storedOne = "{\"layers\":[{\"id\":\"a\",\"name\":\"A\",\"enabled\":true,\"inverted\":false,\"amount\":50.0,"
        "\"components\":[{\"id\":\"a-c1\",\"kind\":\"linear_gradient\",\"op\":\"add\",\"enabled\":true,\"inverted\":false,\"opacity\":100.0,"
        "\"linear\":{\"start\":{\"x\":0.5,\"y\":0.0},\"end\":{\"x\":0.5,\"y\":1.0},\"feather\":100.0}}],\"adjustments\":{\"contrast\":0.2}}]}";
    const CallResult negZero = callMaskEdit(storedOne.c_str(), "[{\"id\":\"a\",\"adjustments\":{\"light.contrast\":-0.0}}]");
    CHECK(negZero.reason == SONY2FUJI_AGENT_MASK_EDIT_OK && negZero.changed == 1u, "-0.0 sets contrast to 0 cleanly");
    const CallResult hugeAmt = callMaskEdit(storedOne.c_str(), ("[{\"id\":\"a\",\"amount\":" + std::string(40, '9') + "}]").c_str());
    CHECK(hugeAmt.reason == SONY2FUJI_AGENT_MASK_EDIT_OK && hugeAmt.detail.find("amount") != std::string::npos, "40-digit amount clamps to 100");
}

// 整层比较：图像数据和这个版本不认识的字段也算；没点名的图层怎么变都不影响。
void testNamedLayersMustBeAsLastRead() {
    std::ifstream ifs(std::string(SHARED_FIXTURE_DIR) + "/agent-mask-edits-v1.json");
    Json doc;
    ifs >> doc;
    const Json known = doc.at("stored_presets").at("three");
    const std::string knownStr = known.dump();
    const std::vector<std::pair<std::string, std::string>> touches = {
        {"/name", "\"Renamed\""}, {"/enabled", "false"}, {"/amount", "12.5"}, {"/adjustments/exposure_ev", "0.01"},
        {"/adjustments/tone_curve", R"({"mode":"custom","points":[[0,0],[0.5,0.51],[1,1]]})"},
        {"/components/0/opacity", "99"}, {"/components/0/op", "\"subtract\""}, {"/future_field", "[1]"},
    };
    for (size_t li = 0; li < known.at("layers").size(); ++li) {
        const std::string id = known.at("layers")[li].at("id").get<std::string>();
        const std::string other = known.at("layers")[(li + 1) % known.at("layers").size()].at("id").get<std::string>();
        for (const auto& [pointer, value] : touches) {
            Json stored = known;
            stored["layers"][li][Json::json_pointer(pointer)] = Json::parse(value);
            const std::string storedStr = stored.dump();
            const auto edit = [](const std::string& name) { return Json::array({Json{{"id", name}, {"inverted", true}}}).dump(); };
            const CallResult named = callMaskEditSince(storedStr.c_str(), knownStr.c_str(), edit(id).c_str());
            CHECK(named.reason == SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ && named.masksJson.empty(), id + pointer + " counts as a change");
            const CallResult unnamed = callMaskEditSince(storedStr.c_str(), knownStr.c_str(), edit(other).c_str());
            CHECK(unnamed.reason == SONY2FUJI_AGENT_MASK_EDIT_OK && unnamed.changed == 1u &&
                      Json::parse(unnamed.masksJson).at("layers")[li] == stored.at("layers")[li],
                  id + pointer + " stays when another layer is edited: " + unnamed.detail);
        }
    }

    Json otherPixels = known;
    std::string pixelLayer;
    for (Json& layer : otherPixels["layers"]) {
        for (Json& component : layer["components"]) {
            if (!component.contains("raster")) continue;
            pixelLayer = layer.at("id").get<std::string>();
            component["raster"]["data"] = component.at("raster").at("data").get<std::string>() + "=";
        }
    }
    REQUIRE(!pixelLayer.empty(), "preset three has an image mask");
    const std::string pixelEdit = Json::array({Json{{"id", pixelLayer}, {"amount", 40}}}).dump();
    CHECK(callMaskEditSince(otherPixels.dump().c_str(), knownStr.c_str(), pixelEdit.c_str()).reason ==
              SONY2FUJI_AGENT_MASK_EDIT_CHANGED_SINCE_READ, "other image data counts as a change");

    for (const char* unreadable : {"nonsense", "{}", "{\"layers\":null}"}) {
        const CallResult r = callMaskEditSince(knownStr.c_str(), unreadable, pixelEdit.c_str());
        CHECK(r.status == SONY2FUJI_STATUS_OK && r.reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED && r.masksJson.empty(),
              std::string("unreadable known masks are a refusal: ") + unreadable);
    }
    const std::string deep = std::string(100000, '[') + std::string(100000, ']');
    CHECK(callMaskEditSince(knownStr.c_str(), deep.c_str(), pixelEdit.c_str()).reason == SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED,
          "deeply nested known masks refused");
}

Json maskLayer(const std::string& id, const std::string& kind, const char* shapeKey, Json shape) {
    return Json{{"id", id}, {"name", id}, {"enabled", true}, {"inverted", false}, {"amount", 100.0},
                {"components", Json::array({Json{{"id", id + "-c1"}, {"kind", kind}, {"op", "add"}, {"enabled", true},
                                                 {"inverted", false}, {"opacity", 100.0}, {shapeKey, std::move(shape)}}})},
                {"adjustments", Json::object()}};
}

// 画笔点数和图像像素的上限是整张照片合计的；单个图层都没超，加起来超了也要拒绝。
void testLimitsCountAllLayers() {
    const auto brushLayer = [](const std::string& id, size_t strokes) {
        const Json stroke{{"radius", 0.05}, {"feather", 50.0}, {"flow", 100.0}, {"density", 100.0}, {"auto_mask", false},
                          {"erase", false}, {"points", Json(512, Json{{"x", 0.5}, {"y", 0.5}})}};
        return maskLayer(id, "brush", "brush", Json{{"strokes", Json(strokes, stroke)}});
    };
    const std::string halfPainted = Json{{"layers", Json::array({brushLayer("a", 32)})}}.dump();
    const CallResult full = callMaskEdit(halfPainted.c_str(), Json::array({brushLayer("b", 32)}).dump().c_str());
    CHECK(full.reason == SONY2FUJI_AGENT_MASK_EDIT_OK && full.added == 1u, "32768 points in two layers accepted: " + full.detail);
    const char* onePoint = R"([{"id":"c","brush":{"strokes":[{"points":[{"x":0.5,"y":0.5}]}]}}])";
    CHECK(callMaskEdit(full.masksJson.c_str(), onePoint).reason == SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "one more point refused");

    const std::vector<uint8_t> pixels(2048u * 2048u, 255u);
    std::string data;
    REQUIRE(sony2fuji::encodeRasterMask(pixels.data(), 2048u, 2048u, 2048u, data) == sony2fuji::RasterMaskEncodeStatus::Ok, "encode image");
    const auto imageLayer = [&](const std::string& id) {
        return maskLayer(id, "raster", "raster", Json{{"width", 2048}, {"height", 2048}, {"encoding", "zlib-r8"}, {"data", data}});
    };
    const std::string oneImage = Json{{"layers", Json::array({imageLayer("a")})}}.dump();
    const CallResult twoImages = callMaskEdit(oneImage.c_str(), Json::array({imageLayer("b")}).dump().c_str());
    CHECK(twoImages.reason == SONY2FUJI_AGENT_MASK_EDIT_OK && twoImages.added == 1u, "two largest images accepted: " + twoImages.detail);
    CHECK(callMaskEdit(twoImages.masksJson.c_str(), Json::array({imageLayer("c")}).dump().c_str()).reason ==
              SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "a third one refused");
}

void testRandomSeriesInvariants() {
    const std::string path = std::string(SHARED_FIXTURE_DIR) + "/agent-mask-edits-v1.json";
    std::ifstream ifs(path);
    Json doc;
    ifs >> doc;
    Json state = doc.at("stored_presets").at("all");
    // 注入未来版本未知字段，验证未点名图层和组件按原样 JSON 值透传。
    state["future_stack_meta"] = "keep-me-too";
    state["layers"][0]["future_layer_meta"] = Json{{"tag", "keep-me"}, {"rev", 42}};
    state["layers"][1]["components"][0]["future_comp_meta"] = Json::array({1, "opaque", true});

    std::mt19937_64 rng(0x5EED1414ULL);
    const std::vector<std::string> sliderKeys = {
        "exposure_ev", "contrast", "highlights", "shadows", "black_point", "white_point",
        "temperature", "tint", "saturation", "hue_shift", "texture", "clarity", "dehaze", "sharpening", "denoise"
    };

    for (int step = 0; step < 120; ++step) {
        // 不变量 1：原样发回 get_state（去掉 raster.data）必须零变化且 JSON 值完全相同。
        const Json listedLayers = stripRasterData(state).at("layers");
        const CallResult roundtrip = callMaskEdit(state.dump().c_str(), listedLayers.dump().c_str());
        REQUIRE(roundtrip.status == SONY2FUJI_STATUS_OK && roundtrip.reason == SONY2FUJI_AGENT_MASK_EDIT_OK, "random roundtrip ok");
        CHECK(roundtrip.added == 0 && roundtrip.changed == 0 && roundtrip.removed == 0, "random roundtrip zero counts");
        CHECK(roundtrip.masksJson == state.dump(), "random roundtrip preserves exact JSON");

        const Json& layers = state.at("layers");
        if (layers.empty()) break;

        // 构造随机单字段修改：随机挑 1 个已有图层，只改 1 个随机点名字段。
        const size_t targetIdx = rng() % layers.size();
        const std::string targetId = layers[targetIdx].at("id").get<std::string>();
        const int kind = static_cast<int>(rng() % 5);

        Json editEntry = Json{{"id", targetId}};
        std::string touchedField;
        std::string touchedSlider;
        std::string touchedCompId;
        if (kind == 0) {
            editEntry["enabled"] = !layers[targetIdx].at("enabled").get<bool>();
            touchedField = "enabled";
        } else if (kind == 1) {
            editEntry["amount"] = static_cast<double>(rng() % 101);
            touchedField = "amount";
        } else if (kind == 2) {
            const std::string& sk = sliderKeys[rng() % sliderKeys.size()];
            double v = (sk == "denoise") ? (static_cast<double>(rng() % 100) / 100.0)
                     : (sk == "exposure_ev") ? (static_cast<double>(static_cast<int>(rng() % 80) - 40) / 10.0)
                     : (sk == "temperature" || sk == "tint" || sk == "hue_shift") ? static_cast<double>(static_cast<int>(rng() % 100) - 50)
                     : (static_cast<double>(static_cast<int>(rng() % 200) - 100) / 100.0);
            editEntry["adjustments"] = Json{{sk, v}};
            touchedField = "adjustments";
            touchedSlider = sk;
        } else if (kind == 3) {
            const Json& comps = layers[targetIdx].at("components");
            const size_t ci = rng() % comps.size();
            touchedCompId = comps[ci].at("id").get<std::string>();
            editEntry["components"] = Json::array({Json{{"id", touchedCompId}, {"opacity", static_cast<double>(rng() % 101)}}});
            touchedField = "components";
        } else {
            editEntry["name"] = "Layer_" + std::to_string(step);
            touchedField = "name";
        }

        const CallResult res = callMaskEdit(state.dump().c_str(), Json::array({editEntry}).dump().c_str());
        REQUIRE(res.status == SONY2FUJI_STATUS_OK && res.reason == SONY2FUJI_AGENT_MASK_EDIT_OK, "random single-field edit ok");
        const Json next = Json::parse(res.masksJson);
        REQUIRE(next.at("layers").size() == layers.size(), "random edit preserves layer count");

        // 不变量 2：未点名的图层逐字节完全相同（含未知字段）。
        for (size_t i = 0; i < layers.size(); ++i) {
            if (i != targetIdx) {
                CHECK(next.at("layers")[i].dump() == layers[i].dump(), "untouched layer verbatim JSON preserved");
                continue;
            }
            // 点名图层上，除 touchedField 外的全部顶层字段逐字节完全相同。
            const Json& beforeL = layers[i];
            const Json& afterL = next.at("layers")[i];
            for (const auto& [k, v] : beforeL.items()) {
                if (k != touchedField) {
                    CHECK(afterL.contains(k) && afterL.at(k).dump() == v.dump(), "untouched field '" + k + "' on named layer preserved");
                }
            }
            if (touchedField == "adjustments") {
                for (const auto& [sk, sv] : beforeL.at("adjustments").items()) {
                    if (sk != touchedSlider) {
                        CHECK(afterL.at("adjustments").contains(sk) && afterL.at("adjustments").at(sk).dump() == sv.dump(),
                              "untouched slider '" + sk + "' preserved");
                    }
                }
            } else if (touchedField == "components") {
                const Json& beforeComps = beforeL.at("components");
                const Json& afterComps = afterL.at("components");
                REQUIRE(beforeComps.size() == afterComps.size(), "component count preserved");
                for (size_t ci = 0; ci < beforeComps.size(); ++ci) {
                    if (beforeComps[ci].at("id").get<std::string>() != touchedCompId) {
                        CHECK(afterComps[ci].dump() == beforeComps[ci].dump(), "untouched component verbatim JSON preserved");
                    } else {
                        for (const auto& [ck, cv] : beforeComps[ci].items()) {
                            if (ck != "opacity") {
                                CHECK(afterComps[ci].contains(ck) && afterComps[ci].at(ck).dump() == cv.dump(),
                                      "untouched field '" + ck + "' on named component preserved");
                            }
                        }
                    }
                }
            }
        }
        state = next;
    }

    // 回归：Windows 等客户端序列化完整 legacy tone_curve 时原样发回必须零变化，且点号百分制用精确 /100.0（如 29 -> 0.29）。
    {
        const Json winStored = Json::parse(R"({
            "layers": [{
                "id": "m1", "name": "Face", "enabled": true, "inverted": false, "amount": 100.0,
                "components": [{"id": "c1", "kind": "radial_gradient", "op": "add", "enabled": true, "inverted": false, "opacity": 100.0,
                    "radial": {"center": {"x": 0.42, "y": 0.36}, "radius_x": 0.16, "radius_y": 0.21, "rotation_deg": 0.0, "feather": 55.0, "midpoint": 50.0}}],
                "adjustments": {"exposure_ev": 0.25, "shadows": 0.0, "tone_curve": {"mode": "legacy", "points": [[0.0, 0.0], [1.0, 1.0]]}}
            }]
        })");
        const auto echoRes = callMaskEdit(winStored.dump().c_str(), winStored["layers"].dump().c_str());
        CHECK(echoRes.reason == SONY2FUJI_AGENT_MASK_EDIT_OK, "echo with explicit legacy tone_curve accepted");
        CHECK(echoRes.added == 0 && echoRes.changed == 0 && echoRes.removed == 0,
              "echo with explicit legacy tone_curve has zero change count");
        for (const char* points : {"\"x\"", "[[0,0],\"x\"]", "[[0,0],[1,0.5]]"}) {
            const std::string edit = std::string(R"([{"id":"m1","adjustments":{"tone_curve":{"mode":"legacy","points":)") + points + "}}}]";
            CHECK(callMaskEdit(winStored.dump().c_str(), edit.c_str()).reason == SONY2FUJI_AGENT_MASK_EDIT_MALFORMED,
                  std::string("legacy tone_curve with points ") + points + " refused");
        }

        const auto pctRes = callMaskEdit(winStored.dump().c_str(), R"([{"id":"m1","adjustments":{"light.shadows":29}}])");
        CHECK(pctRes.reason == SONY2FUJI_AGENT_MASK_EDIT_OK, "dotted light.shadows=29 accepted");
        const Json pctOut = Json::parse(pctRes.masksJson);
        CHECK(pctOut["layers"][0]["adjustments"]["shadows"].get<double>() == 29.0 / 100.0,
              "dotted light.shadows=29 divides by 100.0 without double rounding");
    }
}

}  // namespace

int main() {
    try {
        testFixtureTable();
        testCAbiAndAbuseInputs();
        testNamedLayersMustBeAsLastRead();
        testLimitsCountAllLayers();
        testRandomSeriesInvariants();
    } catch (const std::exception& e) {
        std::cerr << "agent_mask_edit_tests aborted: " << e.what() << '\n';
        return 1;
    }
    std::cout << "agent_mask_edit_tests: " << rawlab::test::checkCount()
              << " checks, " << rawlab::test::failureCount() << " failures\n";
    return rawlab::test::exitCode();
}
