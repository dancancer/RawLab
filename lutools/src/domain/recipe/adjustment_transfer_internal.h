#pragma once

#include "domain/recipe/adjustment_transfer.h"

#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/recipe/adjustment_field_spec.generated.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/store/edit_store_sqlite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sony2fuji::transfer::detail {

inline double clamp01(double v) noexcept { return std::min(1.0, std::max(0.0, v)); }
inline double clampRange(double v, double lo, double hi) noexcept { return std::min(hi, std::max(lo, v)); }

inline Json curveShapeToTransferJson(const sony2fuji_tone_curve_config& curve) {
    Json pts = Json::array();
    if (curve.mode == SONY2FUJI_CURVE_CUSTOM) {
        for (uint32_t i = 0; i < curve.count && i < SONY2FUJI_TONE_CURVE_MAX_POINTS; ++i) {
            pts.push_back({curve.points[i].x, curve.points[i].y});
        }
    }
    return {
        {"mode", curve.mode == SONY2FUJI_CURVE_CUSTOM ? "custom" : "legacy"},
        {"points", std::move(pts)},
    };
}

inline Json gradingWheelToTransferJson(float hue, float sat, float lum, bool includeLuminance) {
    Json w = {
        {"hue", hue},
        {"saturation", sat},
    };
    if (includeLuminance && lum != 0.0f) {
        w["luminance"] = lum;
    }
    return w;
}

inline bool hasNonFiniteNumberJson(const Json& j) {
    if (j.is_number_float()) {
        return !std::isfinite(j.get<double>());
    }
    if (j.is_object()) {
        for (const auto& [_, v] : j.items()) {
            if (hasNonFiniteNumberJson(v)) return true;
        }
    } else if (j.is_array()) {
        for (const auto& item : j) {
            if (hasNonFiniteNumberJson(item)) return true;
        }
    }
    return false;
}

inline bool jsonNumbersEqual(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) {
        return std::abs(a.get<double>() - b.get<double>()) <= 1e-12;
    }
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            if (!b.contains(k) || !jsonNumbersEqual(v, b.at(k))) return false;
        }
        return true;
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!jsonNumbersEqual(a[i], b[i])) return false;
        }
        return true;
    }
    return a == b;
}

inline bool isHdrCommonField(const std::string& id) {
    static const std::unordered_set<std::string> kSet = {
        "light.exposure", "light.contrast", "light.highlights", "light.shadows",
        "color.saturation", "hdr.relative_temperature", "hdr.relative_tint"
    };
    return kSet.count(id) > 0;
}

inline bool isHdrGeometryField(const std::string& id) {
    static const std::unordered_set<std::string> kSet = {
        "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
        "geometry.quarter_turns", "geometry.flip_horizontal", "geometry.flip_vertical",
        "geometry.straighten_degrees", "geometry.perspective.horizontal", "geometry.perspective.vertical"
    };
    return kSet.count(id) > 0;
}

inline bool isHdrToneField(const std::string& id) {
    return id == "tone.black_point" || id == "tone.white_point" || id == "light.s_curve" ||
           id == "light.curve" || id == "light.curve.apply_to_luminosity" || id == "light.curve.parametric";
}

inline bool isHdrColorField(const std::string& id) {
    if (id == "color.vibrance" || id == "color.grading.shadows" ||
        id == "color.grading.midtones" || id == "color.grading.highlights" ||
        id == "color.grading.global" || id == "color.grading.blending" ||
        id == "color.grading.balance") {
        return true;
    }
    return id.rfind("color.hsl.", 0) == 0;
}

inline bool isHdrRenditionField(const std::string& id) {
    return id == "hdr.peak_limit_ev" || id == "hdr.sdr_exposure_ev" ||
           id == "hdr.sdr_contrast" || id == "hdr.sdr_saturation";
}

inline bool isHdrEffectsField(const std::string& id) {
    return id == "effects.vignette.amount" || id == "effects.vignette.midpoint" ||
           id == "effects.vignette.roundness" || id == "effects.vignette.feather" ||
           id == "effects.vignette.highlights" || id == "effects.grain.amount" ||
           id == "effects.grain.size" || id == "effects.grain.roughness";
}

inline bool isHdrDetailField(const std::string& id) {
    return id == "detail.sharpening" || id == "effects.clarity" ||
           id == "effects.dehaze" || id == "detail.denoise.post_rgb";
}

inline bool isHslField(const std::string& id) {
    return id.rfind("color.hsl.", 0) == 0;
}

inline bool isLensField(const std::string& id) {
    return id == "geometry.lens.distortion" || id == "geometry.lens.tca" ||
           id == "geometry.lens.vignetting" || id == "geometry.lens.auto_crop" ||
           id == "geometry.lens.profile_id";
}

inline bool isRefinementScalar(const std::string& id) {
    return id == "light.s_curve" || id == "tone.black_point" || id == "tone.white_point" ||
           id == "color.vibrance" || id == "effects.clarity" || id == "effects.dehaze";
}

inline bool isV5SignedRefinementScalar(const std::string& id) {
    return id == "effects.texture" ||
           id == "color.calibration.shadow_tint" ||
           id == "color.calibration.red_hue" || id == "color.calibration.red_saturation" ||
           id == "color.calibration.green_hue" || id == "color.calibration.green_saturation" ||
           id == "color.calibration.blue_hue" || id == "color.calibration.blue_saturation";
}

inline bool isV5UnsignedRefinementScalar(const std::string& id) {
    return id == "effects.halation.amount" || id == "effects.bloom.amount" || id == "effects.grain.amount";
}

inline bool isV5RefinementScalar(const std::string& id) {
    return isV5SignedRefinementScalar(id) || isV5UnsignedRefinementScalar(id);
}

inline bool isV5RecipeConfigField(const std::string& id) {
    return id == "light.curve.apply_to_luminosity" ||
           id == "color.grading.blending" || id == "color.grading.balance" ||
           id == "effects.halation.threshold" || id == "effects.halation.radius" || id == "effects.halation.hue" ||
           id == "effects.bloom.threshold" || id == "effects.bloom.radius" ||
           id == "effects.grain.size" || id == "effects.grain.roughness" ||
           id == "effects.grain.tone_curve" || id == "effects.grain.format_preset";
}

inline bool isRefinementObject(const std::string& id) {
    return id == "light.curve" || id == "color.grading.shadows" ||
           id == "color.grading.midtones" || id == "color.grading.highlights";
}

inline bool isBaseOverlayScalar(const std::string& id) {
    return id == "light.exposure" || id == "light.highlights" || id == "light.shadows";
}

inline bool isPrimaryRecipeScaledScalar(const std::string& id) {
    return id == "light.exposure" || id == "light.contrast" ||
           id == "light.highlights" || id == "light.shadows" ||
           id == "color.saturation";
}

inline bool isRecipeScaledScalar(const std::string& id, int recipeSettingsVersion) {
    if (recipeSettingsVersion >= 6 && isBaseOverlayScalar(id)) return false;
    return isPrimaryRecipeScaledScalar(id) ||
           (recipeSettingsVersion >= 4 && isRefinementScalar(id)) ||
           (recipeSettingsVersion >= 5 && isV5RefinementScalar(id));
}

inline RecipeContext parseRecipeContextFromJson(const Json& rcJson) {
    RecipeContext rc;
    rc.id = rcJson.at("id").get<std::string>();
    rc.strength = rcJson.at("strength").get<double>();
    rc.settingsVersion = static_cast<int>(rcJson.at("settings_version").get<int64_t>());
    if (rcJson.contains("recipe_overlay") && !rcJson.at("recipe_overlay").is_null()) {
        rc.overlay = parseRecipeOverlayStoreJson(rcJson.at("recipe_overlay"), "recipe.recipe_overlay", false);
    }
    return rc;
}

inline Json serializeRecipeContextToJson(const RecipeContext& rc) {
    Json out = {
        {"id", rc.id},
        {"strength", rc.strength},
        {"settings_version", rc.settingsVersion},
    };
    if (rc.overlay.has_value()) {
        out["recipe_overlay"] = recipeOverlayToCanonicalJson(*rc.overlay);
    }
    return out;
}

inline Json scaleAnalogObject(const std::string& fieldId, const Json& val, double strength) {
    if (!val.is_object() || !val.value("enabled", false) || strength == 1.0) return val;
    Json out = val;
    if (strength == 0.0) {
        out["enabled"] = false;
        if (fieldId == "looks.optical_diffusion" && out.contains("intensity")) out["intensity"] = 0.0;
        if (fieldId == "looks.film_emulsion") {
            if (out.contains("strength")) out["strength"] = 0.0;
            if (out.contains("exposure_ev")) out["exposure_ev"] = 0.0;
        }
        return out;
    }
    if (fieldId == "looks.optical_diffusion" && out.contains("intensity") && out.at("intensity").is_number()) {
        out["intensity"] = clampRange(out.at("intensity").get<double>() * strength, 0.0, 3.0);
    } else if (fieldId == "looks.film_emulsion") {
        if (out.contains("strength") && out.at("strength").is_number()) {
            out["strength"] = clampRange(out.at("strength").get<double>() * strength, 0.0, 1.0);
        }
        if (out.contains("exposure_ev") && out.at("exposure_ev").is_number()) {
            out["exposure_ev"] = clampRange(out.at("exposure_ev").get<double>() * strength, -4.0, 4.0);
        }
        if (out.contains("halation") && out.at("halation").is_object() &&
            out.at("halation").contains("amount") && out.at("halation").at("amount").is_number()) {
            out["halation"]["amount"] = clampRange(out.at("halation").at("amount").get<double>() * strength, 0.0, 2.5);
        }
        if (out.contains("grain") && out.at("grain").is_object() &&
            out.at("grain").contains("amount") && out.at("grain").at("amount").is_number()) {
            out["grain"]["amount"] = clampRange(out.at("grain").at("amount").get<double>() * strength, 0.0, 2.5);
        }
    }
    return out;
}

inline void resetLegacyWbOnV6Switch(Json& state, bool targetIsRaw) {
    if (targetIsRaw && state.value("color.white_balance.mode", "") == "temperature") {
        state["color.white_balance.tint"] = 0.0;
    } else {
        state["color.white_balance.mode"] = targetIsRaw ? "camera" : "none";
        state["color.white_balance.temperature_kelvin"] = nullptr;
        state["color.white_balance.tint"] = nullptr;
    }
}

inline double fieldIdentity(const std::string& id) {
    return (id == "light.contrast" || id == "color.saturation") ? 1.0 : 0.0;
}

inline bool isDefaultWavelet(const Json& w) {
    if (w.is_null()) return true;
    if (!w.is_object()) return false;
    return w.value("enabled", false) == false &&
           w.value("luma", 0.0) == 0.0 &&
           w.value("chroma", 46.0) == 46.0 &&
           w.value("coarse", 50.0) == 50.0 &&
           w.value("preset", std::string("detail")) == "detail";
}

inline bool isValidWaveletJson(const Json& val) {
    if (val.is_null()) return true;
    if (!val.is_object() || val.size() != 5 ||
        !val.contains("enabled") || !val.contains("preset") ||
        !val.contains("luma") || !val.contains("chroma") || !val.contains("coarse")) {
        return false;
    }
    if (!val.at("enabled").is_boolean() || !val.at("preset").is_string()) return false;
    const std::string preset = val.at("preset").get<std::string>();
    if (preset != "detail" && preset != "clean" && preset != "custom") return false;
    for (const char* k : {"luma", "chroma", "coarse"}) {
        if (!store::isFiniteNumberJson(val.at(k))) return false;
        const double v = val.at(k).get<double>();
        if (v < 0.0 || v > 100.0) return false;
    }
    return true;
}

inline bool isValidGeometryCrop(const Json& values) {
    const double x = values.value("geometry.crop.x", 0.0);
    const double y = values.value("geometry.crop.y", 0.0);
    const double w = values.value("geometry.crop.width", 1.0);
    const double h = values.value("geometry.crop.height", 1.0);
    if (w <= 0.0 || h <= 0.0 || x < 0.0 || y < 0.0) return false;
    if (x + w > 1.0 + 1e-9 || y + h > 1.0 + 1e-9) return false;
    return true;
}

inline TargetPlatform parsePlatform(const std::string& name) {
    if (name == "macos") return TargetPlatform::MacOS;
    if (name == "ios") return TargetPlatform::IOS;
    if (name == "windows") return TargetPlatform::Windows;
    if (name == "android") return TargetPlatform::Android;
    return TargetPlatform::Canonical;
}

inline TargetKind parseTargetKind(const std::string& name) {
    if (name == "sdr_raw") return TargetKind::SdrRaw;
    if (name == "sdr_raster") return TargetKind::SdrRaster;
    if (name == "hdr") return TargetKind::Hdr;
    throw TransferError(TransferErrorReason::InvalidPayload, "Unknown target kind: " + name);
}

inline std::string resolveLookLookupKey(const std::string& kind, const std::string& id) {
    if (kind == "recipe_lut") return "recipe:" + id;
    if (kind == "managed") return id;
    return kind + ":" + id;
}

inline std::optional<double> masterRecipeTintDelta(const std::string& recipeId, int settingsVersion = 4) noexcept {
    static constexpr std::array<std::pair<const char*, double>, 14> kCatalogV4 = {{
        {"hamada_daylight_v2", 5.0},
        {"takashi_yasui_zen", 2.0},
        {"takahiro_sakai_blue", 4.0},
        {"withluke_epic", -2.0},
        {"daniel_casson_autumn", -3.0},
        {"billy_dinh_cinema", 2.0},
        {"rkrkrk_cyberpunk", 5.0},
        {"samalive_vintage", 4.0},
        {"iwona_fairy_tale", 3.0},
        {"cinestill_800t", -5.0},
        {"wilson_lee_golden", 3.0},
        {"luizclas_portrait", 4.0},
        {"ivan_ivanchenko_twilight", 2.0},
        {"jungraphy_neon", 2.0},
    }};
    static constexpr std::array<std::pair<const char*, double>, 14> kCatalogV5 = {{
        {"hamada_daylight_v2", 4.0},
        {"takashi_yasui_zen", 1.0},
        {"takahiro_sakai_blue", 3.0},
        {"withluke_epic", -2.0},
        {"daniel_casson_autumn", -2.0},
        {"billy_dinh_cinema", 2.0},
        {"rkrkrk_cyberpunk", 3.0},
        {"samalive_vintage", 4.0},
        {"iwona_fairy_tale", 3.0},
        {"cinestill_800t", -4.0},
        {"wilson_lee_golden", 3.0},
        {"luizclas_portrait", 4.0},
        {"ivan_ivanchenko_twilight", 3.0},
        {"jungraphy_neon", 6.0},
    }};
    static constexpr std::array<std::pair<const char*, double>, 14> kCatalogV6 = {{
        {"hamada_daylight_v2", 3.0},
        {"takashi_yasui_zen", 0.0},
        {"takahiro_sakai_blue", 1.0},
        {"withluke_epic", 0.0},
        {"daniel_casson_autumn", 0.0},
        {"billy_dinh_cinema", 0.0},
        {"rkrkrk_cyberpunk", -1.0},
        {"samalive_vintage", 2.0},
        {"iwona_fairy_tale", 2.0},
        {"cinestill_800t", 0.0},
        {"wilson_lee_golden", 1.0},
        {"luizclas_portrait", 2.0},
        {"ivan_ivanchenko_twilight", 1.0},
        {"jungraphy_neon", -1.0},
    }};
    const auto& table = (settingsVersion >= 6) ? kCatalogV6
        : ((settingsVersion >= 5) ? kCatalogV5 : kCatalogV4);
    for (const auto& entry : table) {
        if (recipeId == entry.first) return entry.second;
    }
    return std::nullopt;
}

inline Json scaleCurveShape(const Json& shapeObj, double strength) {
    const std::string mode = shapeObj.value("mode", "legacy");
    if (mode != "custom" || strength == 1.0) return shapeObj;
    if (strength == 0.0) {
        return {{"mode", "custom"}, {"points", Json::array({Json::array({0.0, 0.0}), Json::array({1.0, 1.0})})}};
    }
    const auto& pts = shapeObj.at("points");
    if (pts.size() < 2) return shapeObj;
    std::vector<std::pair<double, double>> out;
    out.reserve(pts.size());
    for (const auto& p : pts) out.emplace_back(p[0].get<double>(), p[1].get<double>());
    const size_t last = out.size() - 1;
    if (out.size() == 2) {
        const double rawX0 = clamp01(out[0].first * strength);
        const double rawX1 = clamp01(1.0 + (out[1].first - 1.0) * strength);
        if (rawX0 < rawX1) {
            out[0].first = rawX0;
            out[1].first = rawX1;
        } else if (rawX1 <= 0.0) {
            out[0].first = 0.0;
            out[1].first = std::nextafter(0.0, 1.0);
        } else if (rawX0 >= 1.0) {
            out[0].first = std::nextafter(1.0, 0.0);
            out[1].first = 1.0;
        } else {
            const double denom = out[0].first + (1.0 - out[1].first);
            const double mid = denom > 0.0 ? out[0].first / denom : 0.5;
            out[0].first = std::nextafter(mid, 0.0);
            out[1].first = std::nextafter(mid, 1.0);
        }
    } else {
        out[0].first = std::min(std::nextafter(out[1].first, 0.0), std::max(0.0, out[0].first * strength));
        out[last].first = std::max(std::nextafter(out[last - 1].first, 1.0),
                                   std::min(1.0, 1.0 + (out[last].first - 1.0) * strength));
    }
    double prevY = 0.0;
    for (size_t i = 0; i < out.size(); ++i) {
        const double x = pts[i][0].get<double>();
        const double y = pts[i][1].get<double>();
        double rawY = 0.0;
        if (i == 0) rawY = y * strength;
        else if (i == last) rawY = 1.0 + (y - 1.0) * strength;
        else rawY = x + (y - x) * strength;
        const double cy = std::min(1.0, std::max(prevY, rawY));
        out[i].second = cy;
        prevY = cy;
    }
    Json arr = Json::array();
    for (const auto& p : out) arr.push_back(Json::array({p.first, p.second}));
    return {{"mode", "custom"}, {"points", std::move(arr)}};
}

inline bool curveShapesEquivalent(const Json& a, const Json& b) {
    const std::string ma = a.value("mode", "legacy");
    const std::string mb = b.value("mode", "legacy");
    if (ma != mb) return false;
    if (ma == "legacy") return true;
    const auto& pa = a.at("points");
    const auto& pb = b.at("points");
    auto isId = [](const Json& pts) {
        if (pts.size() < 2) return false;
        if (pts[0][0].get<double>() != 0.0 || pts[0][1].get<double>() != 0.0) return false;
        if (pts.back()[0].get<double>() != 1.0 || pts.back()[1].get<double>() != 1.0) return false;
        for (const auto& p : pts) {
            if (p[0].get<double>() != p[1].get<double>()) return false;
        }
        return true;
    };
    if (isId(pa) && isId(pb)) return true;
    if (pa.size() != pb.size()) return false;
    for (size_t i = 0; i < pa.size(); ++i) {
        if (std::abs(pa[i][0].get<double>() - pb[i][0].get<double>()) > 1e-12 ||
            std::abs(pa[i][1].get<double>() - pb[i][1].get<double>()) > 1e-12) {
            return false;
        }
    }
    return true;
}

inline bool curveIsDefaultOrIdentity(const Json& curveObj) {
    if (curveObj.value("mode", "legacy") == "legacy") {
        if (!curveObj.contains("channels")) return true;
        for (const auto& kv : curveObj.at("channels").items()) {
            if (kv.value().value("mode", "legacy") != "legacy") return false;
        }
        return true;
    }
    auto shapeId = [](const Json& s) {
        if (s.value("mode", "legacy") == "legacy") return true;
        const auto& pts = s.at("points");
        for (const auto& p : pts) {
            if (p[0].get<double>() != p[1].get<double>()) return false;
        }
        return !pts.empty() && pts[0][0].get<double>() == 0.0 && pts.back()[0].get<double>() == 1.0;
    };
    if (!shapeId(curveObj)) return false;
    if (curveObj.contains("channels")) {
        for (const auto& kv : curveObj.at("channels").items()) {
            if (!shapeId(kv.value())) return false;
        }
    }
    return true;
}

inline Json defaultSdrNeutralValues(bool targetIsRaw) {
    Json v = Json::object();
    v["looks.reference"] = {{"kind", "neutral"}, {"id", nullptr}};
    v["looks.strength"] = 1.0;
    v["looks.optical_diffusion"] = nullptr;
    v["looks.film_emulsion"] = nullptr;
    v["light.exposure"] = 0.0;
    v["light.exposure_mode"] = targetIsRaw ? "preview_display" : "sensor";
    v["light.contrast"] = 1.0;
    v["light.highlights"] = 0.0;
    v["light.shadows"] = 0.0;
    v["light.s_curve"] = 0.0;
    v["light.curve"] = {{"mode", "legacy"}, {"points", Json::array()}};
    v["light.curve.apply_to_luminosity"] = false;
    v["light.curve.parametric"] = {
        {"highlights", 0.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75}
    };
    v["tone.black_point"] = 0.0;
    v["tone.white_point"] = 0.0;
    v["color.vibrance"] = 0.0;
    v["color.grading.shadows"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.midtones"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.highlights"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.global"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.blending"] = 50.0;
    v["color.grading.balance"] = 0.0;
    v["color.white_balance.mode"] = targetIsRaw ? "camera" : "none";
    v["color.white_balance.temperature_kelvin"] = nullptr;
    v["color.white_balance.tint"] = nullptr;
    v["color.saturation"] = 1.0;
    for (const char* axis : {"hue", "saturation", "lightness"}) {
        for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
            v[std::string("color.hsl.") + axis + "." + ch] = 0.0;
        }
    }
    v["color.calibration.shadow_tint"] = 0.0;
    v["color.calibration.red_hue"] = 0.0;
    v["color.calibration.red_saturation"] = 0.0;
    v["color.calibration.green_hue"] = 0.0;
    v["color.calibration.green_saturation"] = 0.0;
    v["color.calibration.blue_hue"] = 0.0;
    v["color.calibration.blue_saturation"] = 0.0;
    v["color.point_color"] = {{"swatches", Json::array()}};
    Json selBands = Json::object();
    for (const char* band : {"reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"}) {
        selBands[band] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
    }
    v["color.selective_color"] = {{"method", "relative"}, {"bands", std::move(selBands)}};
    v["color.bw.enabled"] = false;
    Json bwMix = Json::object();
    for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
        bwMix[ch] = 0.0;
    }
    v["color.bw.mixer"] = std::move(bwMix);
    v["effects.vignette.amount"] = 0.0;
    v["effects.vignette.midpoint"] = 50.0;
    v["effects.vignette.roundness"] = 0.0;
    v["effects.vignette.feather"] = 50.0;
    v["effects.vignette.highlights"] = 0.0;
    v["effects.grain.amount"] = 0.0;
    v["effects.clarity"] = 0.0;
    v["effects.dehaze"] = 0.0;
    v["effects.texture"] = 0.0;
    v["effects.grain.size"] = 25.0;
    v["effects.grain.roughness"] = 50.0;
    v["effects.grain.tone_curve"] = "legacy";
    v["effects.grain.format_preset"] = "custom";
    v["effects.halation.amount"] = 0.0;
    v["effects.halation.threshold"] = 75.0;
    v["effects.halation.radius"] = 35.0;
    v["effects.halation.hue"] = 0.0;
    v["effects.bloom.amount"] = 0.0;
    v["effects.bloom.threshold"] = 70.0;
    v["effects.bloom.radius"] = 40.0;
    v["detail.sharpening"] = 0.0;
    v["detail.sharpening.luminance_v2"] = false;
    v["detail.sharpening.radius"] = 1.0;
    v["detail.sharpening.detail"] = 25.0;
    v["detail.sharpening.masking"] = 0.0;
    v["detail.denoise.raw_level"] = 0;
    v["detail.denoise.post_rgb"] = 0.0;
    v["detail.denoise.chroma_mode"] = 0;
    v["detail.denoise.wavelet"] = {
        {"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}, {"preset", "detail"}
    };
    v["geometry.crop.x"] = 0.0;
    v["geometry.crop.y"] = 0.0;
    v["geometry.crop.width"] = 1.0;
    v["geometry.crop.height"] = 1.0;
    v["geometry.quarter_turns"] = 0;
    v["geometry.flip_horizontal"] = false;
    v["geometry.flip_vertical"] = false;
    v["geometry.straighten_degrees"] = 0.0;
    v["geometry.perspective.horizontal"] = 0.0;
    v["geometry.perspective.vertical"] = 0.0;
    v["geometry.lens.distortion"] = false;
    v["geometry.lens.tca"] = false;
    v["geometry.lens.vignetting"] = false;
    v["geometry.lens.auto_crop"] = true;
    v["geometry.lens.profile_id"] = nullptr;
    v["geometry.lens.defringe_purple_amount"] = 0.0;
    v["geometry.lens.defringe_purple_hue"] = 50.0;
    v["geometry.lens.defringe_green_amount"] = 0.0;
    v["geometry.lens.defringe_green_hue"] = 50.0;
    return v;
}

inline Json defaultHdrNeutralValues(int hdrVersion, bool cameraRaw) {
    Json v = Json::object();
    const auto supported = store::hdrSupportedFields(hdrVersion);
    const Json sdr = defaultSdrNeutralValues(false);
    for (const auto& fid : supported) {
        if (fid == "hdr.camera_development") {
            if (cameraRaw) {
                v[fid] = {
                    {"version", 1},
                    {"white_balance_mode", "as_shot"},
                    {"temperature", 0.0},
                    {"tint", 0.0},
                    {"exposure_reference", "metadata"},
                    {"fbdd_level", 0},
                };
            }
        } else if (fid == "hdr.relative_temperature") {
            v[fid] = 6500.0;
        } else if (fid == "hdr.relative_tint") {
            v[fid] = 0.0;
        } else if (fid == "hdr.peak_limit_ev") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_exposure_ev") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_contrast") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_saturation") {
            v[fid] = 0.0;
        } else if (fid == "hdr.look") {
            v[fid] = nullptr;
        } else if (sdr.contains(fid)) {
            v[fid] = sdr.at(fid);
        }
    }
    return v;
}

inline constexpr std::array<const char*, 9> kSelectiveColorBands = {
    "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
};

inline constexpr std::array<const char*, 3> kCurveChannels = {"red", "green", "blue"};

inline double sourceEffectiveScalar(double value, const std::string& id, const std::optional<RecipeContext>& recipe) {
    if (!recipe.has_value()) return value;
    if (recipe->stacksBase() && isBaseOverlayScalar(id)) return value;
    const double scale = recipe->strength;
    if (isHslField(id)) {
        const double hslScale = recipe->settingsVersion >= 3 ? scale : 1.0;
        return clampRange(value * hslScale, -100.0, 100.0);
    }
    if (id == "light.contrast" || id == "color.saturation") {
        return 1.0 + (value - 1.0) * scale;
    }
    if (recipe->settingsVersion >= 4 && isRefinementScalar(id)) {
        const double limit = (id == "light.s_curve") ? 1.0 : 100.0;
        return clampRange(value * scale, -limit, limit);
    }
    if (recipe->settingsVersion >= 5 && isV5RefinementScalar(id)) {
        const double lo = isV5UnsignedRefinementScalar(id) ? 0.0 : -100.0;
        return clampRange(value * scale, lo, 100.0);
    }
    if (isPrimaryRecipeScaledScalar(id)) {
        return value * scale;
    }
    return value;
}

inline std::pair<double, double> scalarBounds(const std::string& id) {
    if (id == "light.exposure") {
        return {-5.0, 5.0};
    }
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        if (id == f.id) {
            return {f.hasMin ? f.minVal : -1e9, f.hasMax ? f.maxVal : 1e9};
        }
    }
    return {-1e9, 1e9};
}

inline double assignEffectiveScalar(double effectiveVal, const std::string& id, double targetScale, int targetRecipeSettingsVersion) {
    if (isHslField(id)) {
        const double hslScale = targetRecipeSettingsVersion >= 3 ? targetScale : 1.0;
        if (hslScale == 0.0) {
            if (effectiveVal != 0.0) throw TransferError(TransferErrorReason::Unrepresentable, id);
            return 0.0;
        }
        const double raw = effectiveVal / hslScale;
        const float wanted = static_cast<float>(effectiveVal);
        const auto renderHsl = [&](double logical) -> float {
            return static_cast<float>(clampRange(logical * hslScale, -100.0, 100.0));
        };
        if (!std::isfinite(raw) || raw < -100.0 || raw > 100.0) {
            const double clamped = clampRange(raw, -100.0, 100.0);
            if (renderHsl(clamped) == wanted) return clamped;
            throw TransferError(TransferErrorReason::Unrepresentable, id);
        }
        if (hslScale != 1.0 && renderHsl(raw) != wanted) {
            const double rawFloat = static_cast<double>(wanted) / hslScale;
            if (std::isfinite(rawFloat)) {
                const double fallback = clampRange(rawFloat, -100.0, 100.0);
                if (renderHsl(fallback) == wanted) return fallback;
            }
        }
        return raw;
    }
    const double identity = fieldIdentity(id);
    if (isRecipeScaledScalar(id, targetRecipeSettingsVersion)) {
        if (targetScale == 0.0) {
            if (effectiveVal != identity) throw TransferError(TransferErrorReason::Unrepresentable, id);
            return identity;
        }
        const double raw = identity + (effectiveVal - identity) / targetScale;
        const auto [lo, hi] = scalarBounds(id);
        const float wanted = static_cast<float>(effectiveVal);
        const bool clampRefinement = (targetRecipeSettingsVersion >= 4 && isRefinementScalar(id)) ||
                                     (targetRecipeSettingsVersion >= 5 && isV5RefinementScalar(id));
        const double refLo = isV5UnsignedRefinementScalar(id) ? 0.0 : ((id == "light.s_curve") ? -1.0 : -100.0);
        const double refHi = (id == "light.s_curve") ? 1.0 : 100.0;
        const auto renderScalar = [&](double logical) -> float {
            double eff = identity + (logical - identity) * targetScale;
            if (clampRefinement) eff = clampRange(eff, refLo, refHi);
            return static_cast<float>(eff);
        };
        if (!std::isfinite(raw) || raw < lo || raw > hi) {
            const double clamped = clampRange(raw, lo, hi);
            if (renderScalar(clamped) == wanted) return clamped;
            throw TransferError(TransferErrorReason::Unrepresentable, id);
        }
        if (targetScale != 1.0 && renderScalar(raw) != wanted) {
            const double rawFloat = identity + (static_cast<double>(wanted) - identity) / targetScale;
            if (std::isfinite(rawFloat)) {
                const double fallback = clampRange(rawFloat, lo, hi);
                if (renderScalar(fallback) == wanted) return fallback;
            }
        }
        return raw;
    }
    return effectiveVal;
}

inline bool hasFullRecipeDependencies(const TransferPayload& parsed, int ver) {
    if (ver >= 6) {
        if (!parsed.source.recipe.has_value() || !parsed.source.recipe->stacksBase()) return false;
        for (const char* dep : {"looks.reference", "looks.strength", "light.contrast", "color.saturation"}) {
            if (!parsed.values.contains(dep)) return false;
        }
    } else {
        static const std::unordered_set<std::string> kBaseDeps = {
            "looks.reference", "looks.strength", "light.exposure", "light.contrast",
            "light.highlights", "light.shadows", "color.saturation",
            "color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint"
        };
        for (const auto& dep : kBaseDeps) {
            if (!parsed.values.contains(dep)) return false;
        }
    }
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        if (isHslField(f.id) && !parsed.values.contains(f.id)) return false;
    }
    if (ver >= 4) {
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            if ((isRefinementScalar(f.id) || isRefinementObject(f.id)) && !parsed.values.contains(f.id)) {
                return false;
            }
        }
    }
    if (ver >= 5) {
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            const std::string fid(f.id);
            if ((isV5RefinementScalar(fid) || isV5RecipeConfigField(fid) || fid == "color.selective_color") &&
                !parsed.values.contains(fid)) {
                return false;
            }
        }
    }
    return true;
}

Json canonicalLocalMasksToJson(const EditLocalMaskStackConfig& stack);
Json canonicalSpotHealToJson(const EditSpotHealConfig& heal);
Json validateAndCanonicalizeV22Section(const Json& section, bool isLocalMasks);

}
