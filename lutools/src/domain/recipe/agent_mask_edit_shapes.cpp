#include "domain/recipe/agent_mask_edit_internal.h"

#include "domain/effects/raster_mask_codec.h"
#include "domain/recipe/local_masks_recipe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <unordered_set>

namespace sony2fuji {
namespace agent_mask_detail {
namespace {

// 与严格读取用同样的双精度下限；单精度常量转回双精度会比 0.0005 略大，把滑块的最小值也拒掉。
constexpr double kMinStrokeRadius = 0.0005;
constexpr double kMinRadialRadius = 0.0001;

bool readStrictPoint(const Json& node, double minCoord, double maxCoord, const char* path, Json& outPoint, MergeError& err) {
    if (!node.is_object()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(path) + " must be an object with x and y"};
        return false;
    }
    for (const auto& [k, _] : node.items()) {
        if (k != "x" && k != "y") {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(path) + "." + k + " is unsupported"};
            return false;
        }
    }
    if (!node.contains("x") || !node.contains("y") || !isFiniteNumber(node.at("x")) || !isFiniteNumber(node.at("y"))) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(path) + " requires finite numeric x and y"};
        return false;
    }
    const double x = normalizeZero(node.at("x").get<double>());
    const double y = normalizeZero(node.at("y").get<double>());
    if (x < minCoord || x > maxCoord || y < minCoord || y > maxCoord) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, std::string(path) + " is out of range"};
        return false;
    }
    outPoint = Json{{"x", x}, {"y", y}};
    return true;
}

bool readNumberInRange(const Json& v, double lo, double hi, const char* name, double& out, MergeError& err) {
    if (!isFiniteNumber(v)) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(name) + " must be a finite number"};
        return false;
    }
    const double num = normalizeZero(v.get<double>());
    if (num < lo || num > hi) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, std::string(name) + " is out of range"};
        return false;
    }
    out = num;
    return true;
}

bool readDualSpellingNumber(
    const Json& obj,
    const char* primary,
    const char* alt,
    bool& present,
    double& outVal,
    MergeError& err
) {
    present = false;
    const bool hasPrimary = obj.contains(primary) && !obj.at(primary).is_null();
    const bool hasAlt = alt && obj.contains(alt) && !obj.at(alt).is_null();
    if (!hasPrimary && !hasAlt) return true;
    double v1 = 0.0;
    double v2 = 0.0;
    if (hasPrimary) {
        if (!isFiniteNumber(obj.at(primary))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(primary) + " must be a finite number"};
            return false;
        }
        v1 = normalizeZero(obj.at(primary).get<double>());
    }
    if (hasAlt) {
        if (!isFiniteNumber(obj.at(alt))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(alt) + " must be a finite number"};
            return false;
        }
        v2 = normalizeZero(obj.at(alt).get<double>());
    }
    if (hasPrimary && hasAlt && std::fabs(v1 - v2) > 1e-6) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string("Conflicting values for ") + primary + " and " + alt};
        return false;
    }
    present = true;
    outVal = hasPrimary ? v1 : v2;
    return true;
}

const Json* shapeSourceObject(const Json& entry, const char* variantKey, bool& isNested, MergeError& err) {
    isNested = false;
    if (entry.contains(variantKey) && !entry.at(variantKey).is_null()) {
        if (!entry.at(variantKey).is_object()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(variantKey) + " must be an object"};
            return nullptr;
        }
        isNested = true;
        return &entry.at(variantKey);
    }
    return &entry;
}

Json defaultPayloadForKind(const std::string& kind) {
    if (kind == "linear_gradient") {
        return Json{{"start", {{"x", 0.5}, {"y", 0.0}}}, {"end", {{"x", 0.5}, {"y", 1.0}}}, {"feather", 100.0}};
    }
    if (kind == "radial_gradient") {
        return Json{{"center", {{"x", 0.5}, {"y", 0.5}}}, {"radius_x", 0.25}, {"radius_y", 0.25},
                    {"rotation_deg", 0.0}, {"feather", 50.0}, {"midpoint", 50.0}};
    }
    if (kind == "luminance_range") {
        return Json{{"low", 0.0}, {"high", 1.0}, {"low_feather", 0.1}, {"high_feather", 0.1}};
    }
    if (kind == "color_range") {
        return Json{{"src_hue", 0.0}, {"src_saturation", 0.5}, {"src_luminance", 0.5},
                    {"range", 50.0}, {"hue_range", 50.0}, {"sat_range", 50.0}, {"lum_range", 50.0}};
    }
    if (kind == "low_sat_protect") {
        return Json{{"threshold", 0.35}, {"feather", 0.25}, {"strength", 100.0}};
    }
    return Json::object();
}

bool mergeLinear(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "linear", isNested, err);
    if (!src) return false;
    if (src->contains("start") && !src->at("start").is_null()) {
        Json pt;
        if (!readStrictPoint(src->at("start"), kLocalMaskMinCoord, kLocalMaskMaxCoord, "linear.start", pt, err)) return false;
        setIfChanged(target, "start", pt);
    }
    if (src->contains("end") && !src->at("end").is_null()) {
        Json pt;
        if (!readStrictPoint(src->at("end"), kLocalMaskMinCoord, kLocalMaskMaxCoord, "linear.end", pt, err)) return false;
        setIfChanged(target, "end", pt);
    }
    if (src->contains("feather") && !src->at("feather").is_null()) {
        if (!isFiniteNumber(src->at("feather"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "linear.feather must be a finite number"};
            return false;
        }
        setIfChanged(target, "feather", clampSlider(src->at("feather").get<double>(), 0.0, 100.0, "linear.feather", ctx));
    }
    if (isNested) noteUnknownFields(*src, {"start", "end", "feather"}, "linear", ctx);
    return true;
}

bool mergeRadial(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "radial", isNested, err);
    if (!src) return false;
    if (src->contains("center") && !src->at("center").is_null()) {
        Json pt;
        if (!readStrictPoint(src->at("center"), kLocalMaskMinCoord, kLocalMaskMaxCoord, "radial.center", pt, err)) return false;
        setIfChanged(target, "center", pt);
    }
    if (src->contains("radius_x") && !src->at("radius_x").is_null()) {
        double rx = 0.0;
        if (!readNumberInRange(src->at("radius_x"), kMinRadialRadius, kLocalMaskMaxRadialRadius, "radial.radius_x", rx, err)) return false;
        setIfChanged(target, "radius_x", rx);
    }
    if (src->contains("radius_y") && !src->at("radius_y").is_null()) {
        double ry = 0.0;
        if (!readNumberInRange(src->at("radius_y"), kMinRadialRadius, kLocalMaskMaxRadialRadius, "radial.radius_y", ry, err)) return false;
        setIfChanged(target, "radius_y", ry);
    }
    if (src->contains("rotation_deg") && !src->at("rotation_deg").is_null()) {
        double rot = 0.0;
        if (!readNumberInRange(src->at("rotation_deg"), -180.0, 180.0, "radial.rotation_deg", rot, err)) return false;
        setIfChanged(target, "rotation_deg", rot);
    }
    if (src->contains("feather") && !src->at("feather").is_null()) {
        if (!isFiniteNumber(src->at("feather"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "radial.feather must be a finite number"};
            return false;
        }
        setIfChanged(target, "feather", clampSlider(src->at("feather").get<double>(), 0.0, 100.0, "radial.feather", ctx));
    }
    if (src->contains("midpoint") && !src->at("midpoint").is_null()) {
        if (!isFiniteNumber(src->at("midpoint"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "radial.midpoint must be a finite number"};
            return false;
        }
        setIfChanged(target, "midpoint", clampSlider(src->at("midpoint").get<double>(), 0.0, 100.0, "radial.midpoint", ctx));
    }
    if (isNested) noteUnknownFields(*src, {"center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint"}, "radial", ctx);
    return true;
}

bool parseBrushStrokes(const Json& strokesNode, Json& outStrokes, MergeContext& ctx, MergeError& err) {
    if (!strokesNode.is_array()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "brush.strokes must be an array"};
        return false;
    }
    if (strokesNode.empty()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA, "brush.strokes must not be empty"};
        return false;
    }
    if (strokesNode.size() > kLocalMaskMaxStrokesPerBrush) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "brush.strokes exceeds 128"};
        return false;
    }
    outStrokes = Json::array();
    size_t totalPts = 0;
    for (const Json& s : strokesNode) {
        if (!s.is_object()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "each brush stroke must be an object"};
            return false;
        }
        if (!s.contains("points") || !s.at("points").is_array()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "brush stroke points must be an array"};
            return false;
        }
        const Json& ptsIn = s.at("points");
        if (ptsIn.empty()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "brush stroke points must not be empty"};
            return false;
        }
        if (ptsIn.size() > kLocalMaskMaxPointsPerStroke) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "brush stroke exceeds 512 points"};
            return false;
        }
        if (ptsIn.size() > kLocalMaskMaxTotalBrushPoints - totalPts) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "total brush points exceed 32768"};
            return false;
        }
        totalPts += ptsIn.size();

        double radius = 0.05;
        if (s.contains("radius") && !s.at("radius").is_null()) {
            if (!readNumberInRange(s.at("radius"), kMinStrokeRadius, kLocalMaskMaxBrushRadius, "stroke.radius", radius, err)) {
                return false;
            }
        }
        auto readClampedSlider = [&](const char* key, double defVal, const char* label, double& outVal) -> bool {
            outVal = defVal;
            if (!s.contains(key) || s.at(key).is_null()) return true;
            if (!isFiniteNumber(s.at(key))) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(label) + " must be a finite number"};
                return false;
            }
            outVal = clampSlider(s.at(key).get<double>(), 0.0, 100.0, label, ctx);
            return true;
        };
        double feather = 50.0, flow = 100.0, density = 100.0;
        if (!readClampedSlider("feather", 50.0, "stroke.feather", feather) ||
            !readClampedSlider("flow", 100.0, "stroke.flow", flow) ||
            !readClampedSlider("density", 100.0, "stroke.density", density)) {
            return false;
        }
        auto readOptBool = [&](const char* key, const char* label, bool& outBool) -> bool {
            outBool = false;
            if (!s.contains(key) || s.at(key).is_null()) return true;
            if (!s.at(key).is_boolean()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string(label) + " must be boolean"};
                return false;
            }
            outBool = s.at(key).get<bool>();
            return true;
        };
        bool autoMask = false, erase = false;
        if (!readOptBool("auto_mask", "stroke.auto_mask", autoMask) ||
            !readOptBool("erase", "stroke.erase", erase)) {
            return false;
        }
        Json ptsOut = Json::array();
        for (const Json& p : ptsIn) {
            Json ptOut;
            if (!readStrictPoint(p, kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord, "stroke.points[]", ptOut, err)) return false;
            ptsOut.push_back(std::move(ptOut));
        }
        noteUnknownFields(s, {"radius", "feather", "flow", "density", "auto_mask", "erase", "points"}, "stroke", ctx);
        outStrokes.push_back(Json{
            {"radius", radius}, {"feather", feather}, {"flow", flow}, {"density", density},
            {"auto_mask", autoMask}, {"erase", erase}, {"points", std::move(ptsOut)},
        });
    }
    return true;
}

bool mergeBrush(Json& target, const Json& entry, bool requireStrokes, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "brush", isNested, err);
    if (!src) return false;
    if (isNested) noteUnknownFields(*src, {"strokes"}, "brush", ctx);
    const bool hasStrokes = src->contains("strokes") && !src->at("strokes").is_null();
    if (!hasStrokes) {
        if (requireStrokes) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MISSING_DATA, "brush component requires non-empty strokes"};
            return false;
        }
        return true;
    }
    Json parsedStrokes;
    if (!parseBrushStrokes(src->at("strokes"), parsedStrokes, ctx, err)) return false;
    setIfChanged(target, "strokes", parsedStrokes);
    return true;
}

bool mergeLuminanceRange(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "luminance_range", isNested, err);
    if (!src) return false;
    double low = target.value("low", 0.0);
    double high = target.value("high", 1.0);
    const bool touchedLow = src->contains("low") && !src->at("low").is_null();
    const bool touchedHigh = src->contains("high") && !src->at("high").is_null();
    // 选区的边界和取样颜色不是滑块：越界多半是单位弄错，夹到边上会得到一块错的选区。
    if (touchedLow && !readNumberInRange(src->at("low"), 0.0, 1.0, "luminance_range.low", low, err)) return false;
    if (touchedHigh && !readNumberInRange(src->at("high"), 0.0, 1.0, "luminance_range.high", high, err)) return false;
    if (low > high) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "luminance_range.low must not exceed high"};
        return false;
    }
    if (touchedLow) setIfChanged(target, "low", low);
    if (touchedHigh) setIfChanged(target, "high", high);
    for (const char* fk : {"low_feather", "high_feather"}) {
        if (src->contains(fk) && !src->at(fk).is_null()) {
            if (!isFiniteNumber(src->at(fk))) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string("luminance_range.") + fk + " must be a finite number"};
                return false;
            }
            const std::string label = std::string("luminance_range.") + fk;
            setIfChanged(target, fk, clampSlider(src->at(fk).get<double>(), 0.0, 1.0, label.c_str(), ctx));
        }
    }
    if (isNested) noteUnknownFields(*src, {"low", "high", "low_feather", "high_feather"}, "luminance_range", ctx);
    return true;
}

bool mergeColorRange(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "color_range", isNested, err);
    if (!src) return false;
    bool present = false;
    double val = 0.0;
    if (!readDualSpellingNumber(*src, "src_hue", "srcHue", present, val, err)) return false;
    if (present) {
        // 核心按单精度存色相，359.99999 会变成 360。
        if (val < 0.0 || val >= 360.0 || static_cast<float>(val) >= 360.0f) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "color_range.src_hue must be at least 0 and below 360"};
            return false;
        }
        setIfChanged(target, "src_hue", val);
    }
    for (const auto& [snake, camel] : {std::pair{"src_saturation", "srcSaturation"}, std::pair{"src_luminance", "srcLuminance"}}) {
        if (!readDualSpellingNumber(*src, snake, camel, present, val, err)) return false;
        if (!present) continue;
        if (!readNumberInRange(Json(val), 0.0, 1.0, (std::string("color_range.") + snake).c_str(), val, err)) return false;
        setIfChanged(target, snake, val);
    }
    struct Spec { const char* snake; const char* camel; double hi; };
    const Spec specs[] = {
        {"range", nullptr, 100.0}, {"hue_range", "hueRange", 100.0},
        {"sat_range", "satRange", 100.0}, {"lum_range", "lumRange", 100.0},
    };
    for (const auto& sp : specs) {
        if (!readDualSpellingNumber(*src, sp.snake, sp.camel, present, val, err)) return false;
        if (present) {
            const std::string fieldName = std::string("color_range.") + sp.snake;
            setIfChanged(target, sp.snake, clampSlider(val, 0.0, sp.hi, fieldName.c_str(), ctx));
        }
    }
    if (isNested) {
        noteUnknownFields(*src, {"src_hue", "srcHue", "src_saturation", "srcSaturation", "src_luminance", "srcLuminance",
                                 "range", "hue_range", "hueRange", "sat_range", "satRange", "lum_range", "lumRange"},
                          "color_range", ctx);
    }
    return true;
}

bool mergeLowSatProtect(Json& target, const Json& entry, MergeContext& ctx, MergeError& err) {
    bool isNested = false;
    const Json* src = shapeSourceObject(entry, "low_sat_protect", isNested, err);
    if (!src) return false;
    struct Spec { const char* key; double hi; };
    for (const Spec sp : {Spec{"threshold", 1.0}, Spec{"feather", 1.0}, Spec{"strength", 100.0}}) {
        if (src->contains(sp.key) && !src->at(sp.key).is_null()) {
            if (!isFiniteNumber(src->at(sp.key))) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, std::string("low_sat_protect.") + sp.key + " must be a finite number"};
                return false;
            }
            const std::string label = std::string("low_sat_protect.") + sp.key;
            setIfChanged(target, sp.key, clampSlider(src->at(sp.key).get<double>(), 0.0, sp.hi, label.c_str(), ctx));
        }
    }
    if (isNested) noteUnknownFields(*src, {"threshold", "feather", "strength"}, "low_sat_protect", ctx);
    return true;
}

bool readRectArray(const Json& node, std::array<float, 4>& outRect, MergeError& err, std::array<double, 4>* outDouble = nullptr) {
    if (!node.is_array() || node.size() != 4u) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.rect must be four numbers"};
        return false;
    }
    for (size_t i = 0; i < 4u; ++i) {
        if (!isFiniteNumber(node[i])) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.rect elements must be finite numbers"};
            return false;
        }
        const double v = normalizeZero(node[i].get<double>());
        if (v < 0.0 || v > 1.0) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster.rect must be within 0..1"};
            return false;
        }
        outRect[i] = static_cast<float>(v);
        if (outDouble) (*outDouble)[i] = v;
    }
    if (outRect[2] - outRect[0] < kRasterMaskMinRectSide || outRect[3] - outRect[1] < kRasterMaskMinRectSide) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster.rect is empty"};
        return false;
    }
    return true;
}

bool validateAndBuildNewRaster(const Json& src, Json& outRaster, MergeContext& ctx, MergeError& err) {
    if (!src.is_object()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster must be an object"};
        return false;
    }
    for (const auto& [k, _] : src.items()) {
        if (k != "width" && k != "height" && k != "encoding" && k != "data" && k != "source" && k != "feather" && k != "rect") {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster." + k + " is unsupported"};
            return false;
        }
    }
    if (!src.contains("data") || src.at("data").is_null()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "new raster mask requires data"};
        return false;
    }
    if (!src.at("data").is_string()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.data must be a string"};
        return false;
    }
    if (!src.contains("width") || !src.contains("height") || !src.at("width").is_number_integer() || !src.at("height").is_number_integer()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.width and height must be integers"};
        return false;
    }
    const int64_t w64 = src.at("width").get<int64_t>();
    const int64_t h64 = src.at("height").get<int64_t>();
    if (w64 < 1 || w64 > static_cast<int64_t>(kRasterMaskMaxDimension) ||
        h64 < 1 || h64 > static_cast<int64_t>(kRasterMaskMaxDimension)) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster dimensions out of range"};
        return false;
    }
    if (!src.contains("encoding") || !src.at("encoding").is_string() || src.at("encoding").get<std::string>() != kRasterMaskEncoding) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster.encoding must be zlib-r8"};
        return false;
    }
    std::string source;
    if (src.contains("source") && !src.at("source").is_null()) {
        if (!src.at("source").is_string()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.source must be a string"};
            return false;
        }
        source = src.at("source").get<std::string>();
        if (!RasterMask::validSource(source)) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster.source is invalid or exceeds 64 bytes"};
            return false;
        }
    }
    double feather = 0.0;
    if (src.contains("feather") && !src.at("feather").is_null()) {
        if (!isFiniteNumber(src.at("feather"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.feather must be a finite number"};
            return false;
        }
        feather = clampSlider(src.at("feather").get<double>(), 0.0, 100.0, "raster.feather", ctx);
    }
    std::array<float, 4> rect = kRasterMaskWholePhoto;
    std::array<double, 4> rectDouble = {0.0, 0.0, 1.0, 1.0};
    if (src.contains("rect") && !src.at("rect").is_null()) {
        if (!readRectArray(src.at("rect"), rect, err, &rectDouble)) return false;
    }
    const std::string data = src.at("data").get<std::string>();
    if (data.size() > kRasterMaskMaxDataChars) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster.data exceeds size limit"};
        return false;
    }
    if (!ctx.newRasters.admit(static_cast<uint32_t>(w64), static_cast<uint32_t>(h64), data.size())) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_LIMIT_EXCEEDED, "raster mask budget exceeded"};
        return false;
    }
    const char* decodeErr = nullptr;
    auto img = decodeRasterMask(static_cast<uint32_t>(w64), static_cast<uint32_t>(h64), data, &decodeErr, static_cast<float>(feather), rect);
    if (!img) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, decodeErr ? decodeErr : "raster data failed to decode"};
        return false;
    }
    outRaster = Json{
        {"width", static_cast<uint32_t>(w64)},
        {"height", static_cast<uint32_t>(h64)},
        {"encoding", kRasterMaskEncoding},
        {"data", data},
    };
    if (!source.empty()) outRaster["source"] = source;
    if (feather != 0.0) outRaster["feather"] = feather;
    if (rect != kRasterMaskWholePhoto) outRaster["rect"] = rectDouble;
    return true;
}

bool mergeExistingRaster(Json& targetRaster, const Json& entry, MergeContext& ctx, MergeError& err) {
    if (entry.contains("feather") && !entry.at("feather").is_null()) {
        ctx.addNote("ignored field \"feather\" beside raster");
    }
    if (!entry.contains("raster") || entry.at("raster").is_null()) return true;
    if (!entry.at("raster").is_object()) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster must be an object"};
        return false;
    }
    const Json& given = entry.at("raster");
    if (given.contains("data") && !given.at("data").is_null()) {
        // 换图时没点名的宽高、来源、羽化和范围沿用已存的。
        Json merged = given;
        for (const char* k : {"width", "height", "encoding", "source", "feather", "rect"}) {
            if ((!merged.contains(k) || merged.at(k).is_null()) && targetRaster.contains(k)) merged[k] = targetRaster.at(k);
        }
        Json rebuilt;
        if (!validateAndBuildNewRaster(merged, rebuilt, ctx, err)) return false;
        if (!jsonSemanticallyEqual(targetRaster, rebuilt)) targetRaster = std::move(rebuilt);
        return true;
    }
    for (const auto& [k, v] : given.items()) {
        if (k == "feather" || v.is_null()) continue;
        if (k == "width" || k == "height") {
            if (!v.is_number_integer()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster." + k + " must be an integer"};
                return false;
            }
            if (!targetRaster.contains(k) || targetRaster.at(k).get<int64_t>() != v.get<int64_t>()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster." + k + " does not match stored mask"};
                return false;
            }
        } else if (k == "encoding") {
            if (!v.is_string() || v.get<std::string>() != kRasterMaskEncoding) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster.encoding does not match stored mask"};
                return false;
            }
        } else if (k == "source") {
            const std::string storedSource = targetRaster.contains("source") && targetRaster.at("source").is_string()
                ? targetRaster.at("source").get<std::string>() : std::string();
            if (!v.is_string() || v.get<std::string>() != storedSource) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster.source does not match stored mask"};
                return false;
            }
        } else if (k == "rect") {
            std::array<float, 4> givenRect{};
            if (!readRectArray(v, givenRect, err)) return false;
            std::array<float, 4> storedRect = kRasterMaskWholePhoto;
            if (targetRaster.contains("rect") && targetRaster.at("rect").is_array() && targetRaster.at("rect").size() == 4u) {
                for (size_t i = 0; i < 4u; ++i) storedRect[i] = targetRaster.at("rect")[i].get<float>();
            }
            for (size_t i = 0; i < 4u; ++i) {
                if (std::fabs(givenRect[i] - storedRect[i]) > 1e-5f) {
                    err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster.rect does not match stored mask"};
                    return false;
                }
            }
        } else {
            err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster." + k + " does not match stored mask"};
            return false;
        }
    }
    if (given.contains("feather") && !given.at("feather").is_null()) {
        if (!isFiniteNumber(given.at("feather"))) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_MALFORMED, "raster.feather must be a finite number"};
            return false;
        }
        const double f = clampSlider(given.at("feather").get<double>(), 0.0, 100.0, "raster.feather", ctx);
        const double curF = targetRaster.contains("feather") && isFiniteNumber(targetRaster.at("feather"))
            ? targetRaster.at("feather").get<double>() : 0.0;
        if (std::fabs(f - curF) > 1e-6) {
            if (f == 0.0) targetRaster.erase("feather");
            else targetRaster["feather"] = f;
        }
    }
    return true;
}

}  // namespace

bool setIfChanged(Json& obj, const char* key, const Json& value) {
    auto it = obj.find(key);
    if (it != obj.end() && jsonSemanticallyEqual(*it, value)) return false;
    obj[key] = value;
    return true;
}

const char* variantKeyForKind(const std::string& kind) {
    if (kind == "linear_gradient") return "linear";
    if (kind == "radial_gradient") return "radial";
    if (kind == "brush") return "brush";
    if (kind == "luminance_range") return "luminance_range";
    if (kind == "color_range") return "color_range";
    if (kind == "low_sat_protect") return "low_sat_protect";
    if (kind == "raster") return "raster";
    return nullptr;
}

bool hasShapePayloadForKind(const Json& entry, const std::string& kind) {
    const char* vkey = variantKeyForKind(kind);
    if (!vkey) return false;
    const bool nested = entry.contains(vkey) && !entry.at(vkey).is_null();
    if (kind == "raster") return nested;
    if (nested && !entry.at(vkey).is_object()) return true;  // 类型不对由合并时报 malformed
    const Json& src = nested ? entry.at(vkey) : entry;
    const auto has = [&](const char* k) { return src.contains(k) && !src.at(k).is_null(); };
    if (kind == "linear_gradient") return has("start") && has("end");
    if (kind == "radial_gradient") return has("center") && has("radius_x") && has("radius_y");
    if (kind == "brush") return has("strokes");
    if (kind == "luminance_range") return has("low") && has("high");
    if (kind == "color_range") {
        return (has("src_hue") || has("srcHue")) && (has("src_saturation") || has("srcSaturation")) &&
               (has("src_luminance") || has("srcLuminance"));
    }
    return has("threshold") || has("feather") || has("strength");
}

void noteUnknownFields(const Json& obj, const std::unordered_set<std::string>& allowed, const char* context, MergeContext& ctx) {
    for (const auto& [k, _] : obj.items()) {
        if (allowed.find(k) == allowed.end()) {
            ctx.addNote(std::string("ignored field \"") + k + "\"" + (context ? std::string(" in ") + context : ""));
        }
    }
}

bool mergePayloadByKind(Json& targetComp, const std::string& kind, const Json& entry, bool isNewOrKindChange, MergeContext& ctx, MergeError& err) {
    const char* vkey = variantKeyForKind(kind);
    if (!vkey) {
        err = {SONY2FUJI_AGENT_MASK_EDIT_UNKNOWN_KIND, "Unknown mask kind"};
        return false;
    }
    if (kind == "raster") {
        if (isNewOrKindChange) {
            if (!entry.contains("raster") || entry.at("raster").is_null()) {
                err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "raster component requires raster data"};
                return false;
            }
            Json built;
            if (!validateAndBuildNewRaster(entry.at("raster"), built, ctx, err)) return false;
            targetComp["raster"] = std::move(built);
            return true;
        }
        if (!targetComp.contains("raster") || !targetComp.at("raster").is_object()) {
            err = {SONY2FUJI_AGENT_MASK_EDIT_RASTER_MISMATCH, "stored raster component is missing raster data"};
            return false;
        }
        return mergeExistingRaster(targetComp["raster"], entry, ctx, err);
    }
    if (isNewOrKindChange || !targetComp.contains(vkey) || !targetComp.at(vkey).is_object()) {
        targetComp[vkey] = defaultPayloadForKind(kind);
    }
    Json& payload = targetComp[vkey];
    if (kind == "linear_gradient") return mergeLinear(payload, entry, ctx, err);
    if (kind == "radial_gradient") return mergeRadial(payload, entry, ctx, err);
    if (kind == "brush") return mergeBrush(payload, entry, isNewOrKindChange, ctx, err);
    if (kind == "luminance_range") return mergeLuminanceRange(payload, entry, ctx, err);
    if (kind == "color_range") return mergeColorRange(payload, entry, ctx, err);
    if (kind == "low_sat_protect") return mergeLowSatProtect(payload, entry, ctx, err);
    return false;
}

}  // namespace agent_mask_detail
}  // namespace sony2fuji
