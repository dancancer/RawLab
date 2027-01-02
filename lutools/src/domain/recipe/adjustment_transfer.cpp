#include "domain/recipe/adjustment_transfer_internal.h"

#include <array>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace sony2fuji::transfer {
namespace {

Json formatSummaryField(const std::string& fid, const Json& val) {
    std::string text;
    std::string unit;
    bool isSigned = false;
    if (fid == "looks.reference") {
        const std::string kind = val.at("kind").get<std::string>();
        text = kind == "neutral" ? "neutral" : kind + ":" + val.at("id").get<std::string>();
    } else if (fid == "hdr.look") {
        if (val.is_null()) text = "neutral";
        else text = val.at("name").get<std::string>() + " · " + formatHalfUp(val.at("strength").get<double>() * 100.0) + "%";
    } else if (fid == "looks.strength") {
        unit = "%";
        text = formatHalfUp(val.get<double>() * 100.0) + "%";
    } else if (fid == "light.exposure" || fid == "hdr.sdr_exposure_ev") {
        unit = "EV";
        isSigned = true;
        text = formatHalfUp(val.get<double>(), 2, 2, true) + " EV";
    } else if (fid == "hdr.peak_limit_ev") {
        unit = "EV";
        isSigned = true;
        text = val.get<double>() == 0.0 ? "unlimited" : (formatHalfUp(val.get<double>(), 0, 2, true) + " EV");
    } else if (fid == "light.contrast" || fid == "color.saturation") {
        unit = "%";
        isSigned = true;
        text = formatHalfUp((val.get<double>() - 1.0) * 100.0, 0, 2, true) + "%";
    } else if (fid == "light.highlights") {
        unit = "%";
        isSigned = true;
        text = formatHalfUp(-val.get<double>() * 100.0, 0, 2, true) + "%";
    } else if (fid == "light.shadows" || fid == "light.s_curve") {
        unit = "%";
        isSigned = true;
        text = formatHalfUp(val.get<double>() * 100.0, 0, 2, true) + "%";
    } else if (fid == "tone.black_point" || fid == "tone.white_point" || fid == "color.vibrance" ||
               fid == "effects.clarity" || fid == "effects.dehaze" || fid == "effects.texture" ||
               fid == "hdr.sdr_contrast" || fid == "hdr.sdr_saturation") {
        unit = "%";
        isSigned = true;
        text = formatHalfUp(val.get<double>(), 0, 2, true) + "%";
    } else if (fid == "detail.sharpening") {
        unit = "%";
        text = formatHalfUp(val.get<double>() * 100.0) + "%";
    } else if (fid == "geometry.crop.x" || fid == "geometry.crop.y" ||
               fid == "geometry.crop.width" || fid == "geometry.crop.height") {
        unit = "%";
        text = formatHalfUp(val.get<double>() * 100.0) + "%";
    } else if (fid == "geometry.quarter_turns") {
        unit = "deg";
        text = formatHalfUp(val.get<double>() * 90.0) + "°";
    } else if (fid == "geometry.straighten_degrees") {
        unit = "deg";
        isSigned = true;
        text = formatHalfUp(val.get<double>(), 0, 2, true) + "°";
    } else if (fid == "geometry.perspective.horizontal" || fid == "geometry.perspective.vertical") {
        isSigned = true;
        text = formatHalfUp(val.get<double>() * 100.0, 0, 2, true);
    } else if (fid == "color.white_balance.temperature_kelvin" || fid == "hdr.relative_temperature") {
        unit = "K";
        text = val.is_null() ? "" : (formatHalfUp(val.get<double>()) + " K");
    } else if (fid == "color.white_balance.tint" || fid == "hdr.relative_tint") {
        isSigned = true;
        text = val.is_null() ? "" : formatHalfUp(val.get<double>(), 0, 2, true);
    } else if (fid == "detail.sharpening.radius") {
        unit = "px";
        text = formatHalfUp(val.get<double>()) + " px";
    } else if (val.is_boolean()) {
        text = val.get<bool>() ? "on" : "off";
    } else if (val.is_string()) {
        text = val.get<std::string>();
    } else if (val.is_number()) {
        text = formatHalfUp(val.get<double>());
    } else if (val.is_null()) {
        text = "null";
    } else {
        text = store::dumpCompactJson(val);
    }
    return {
        {"field_id", fid},
        {"text", std::move(text)},
        {"unit", std::move(unit)},
        {"signed", isSigned},
    };
}

}

std::string TransferError::reasonId() const {
    switch (reason) {
        case TransferErrorReason::InvalidPayload: return "invalid_payload";
        case TransferErrorReason::UnsupportedVersion: return "unsupported_version";
        case TransferErrorReason::EmptyScope: return "empty_scope";
        case TransferErrorReason::DraftRequiresPreflight: return "draft_requires_preflight";
        case TransferErrorReason::Incompatible: return "incompatible";
        case TransferErrorReason::MissingLook: return "missing_look";
        case TransferErrorReason::Unrepresentable: return "unrepresentable";
    }
    return "invalid_payload";
}

std::string noticeFixtureId(TransferNotice notice) {
    switch (notice) {
        case TransferNotice::IgnoredRawDenoise: return "ignored_raw_denoise";
        case TransferNotice::IgnoredPostRgbDenoise: return "ignored_post_rgb_denoise";
        case TransferNotice::IgnoredTargetDenoise: return "ignored_target_denoise";
        case TransferNotice::IgnoredRelativeWhiteBalance: return "ignored_relative_white_balance";
        case TransferNotice::RetainedTargetProcessingVersion: return "retained_target_processing_version";
        case TransferNotice::ReplacedTargetCurveAlgorithm: return "replaced_target_curve_algorithm";
    }
    return "";
}

std::string noticePromptKey(TransferNotice notice) {
    switch (notice) {
        case TransferNotice::IgnoredRawDenoise: return "已忽略旧版 RAW 降噪（FBDD）";
        case TransferNotice::IgnoredPostRgbDenoise: return "已忽略渲染后 RGB 降噪";
        case TransferNotice::IgnoredTargetDenoise: return "已忽略目标不支持的普通降噪设置";
        case TransferNotice::IgnoredRelativeWhiteBalance: return "已忽略非 RAW 相对白平衡";
        case TransferNotice::RetainedTargetProcessingVersion: return "处理版本与来源不同，已沿用当前照片的处理版本";
        case TransferNotice::ReplacedTargetCurveAlgorithm: return "两边曲线的算法不同，已整块换成来源的曲线。";
    }
    return "";
}

TargetCapabilities TargetCapabilities::forPlatform(TargetPlatform platform) {
    TargetCapabilities c;
    c.platform = platform;
    switch (platform) {
        case TargetPlatform::MacOS:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = true;
            c.rejectsNonNeutralLensOnRaster = true;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::Canonical:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = true;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::IOS:
            c.storesLookOnSettings = true;
            c.supportsAiDenoise = false;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = false;
            break;
        case TargetPlatform::Android:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = false;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::Windows:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = true;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
    }
    return c;
}

TransferPayload TransferPayload::parseAndValidateJson(const std::string& jsonText) {
    Json doc;
    try {
        doc = Json::parse(jsonText);
    } catch (const std::exception& e) {
        throw TransferError(TransferErrorReason::InvalidPayload, std::string("Invalid JSON: ") + e.what());
    }
    return parseAndValidate(doc);
}

TransferPayload TransferPayload::parseAndValidate(const Json& doc) {
    if (!doc.is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "Payload root must be an object");
    }
    for (const auto& kv : doc.items()) {
        if (kv.key() != "payload_version" && kv.key() != "scope_version" &&
            kv.key() != "source" && kv.key() != "values" &&
            kv.key() != "local_masks" && kv.key() != "spot_heal") {
            throw TransferError(TransferErrorReason::InvalidPayload, "Unknown field in payload: " + kv.key());
        }
    }
    if (!doc.contains("payload_version") || !doc.contains("scope_version") ||
        !doc.contains("source") || !doc.contains("values")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "Missing required payload keys");
    }
    int64_t pv = 0;
    int64_t sv = 0;
    if (!store::isStrictIntJson(doc.at("payload_version"), pv) ||
        !store::isStrictIntJson(doc.at("scope_version"), sv)) {
        throw TransferError(TransferErrorReason::InvalidPayload, "payload_version and scope_version must be integers");
    }
    const Json& src = doc.at("source");
    if (!src.is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source must be an object");
    }
    for (const auto& kv : src.items()) {
        if (kv.key() != "identifier" && kv.key() != "is_raw" &&
            kv.key() != "processing_version" && kv.key() != "recipe" &&
            kv.key() != "hdr_processing_version") {
            throw TransferError(TransferErrorReason::InvalidPayload, "Unknown field in source: " + kv.key());
        }
    }
    if (!src.contains("identifier") || !src.at("identifier").is_string() ||
        !src.contains("is_raw") || !src.at("is_raw").is_boolean() ||
        !src.contains("processing_version")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source missing required fields");
    }
    int64_t procVer = 0;
    if (!store::isStrictIntJson(src.at("processing_version"), procVer)) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source.processing_version must be an integer");
    }

    TransferPayload out;
    out.payloadVersion = static_cast<int>(pv);
    out.scopeVersion = static_cast<int>(sv);
    out.source.identifier = src.at("identifier").get<std::string>();
    out.source.isRaw = src.at("is_raw").get<bool>();
    out.source.processingVersion = static_cast<int>(procVer);

    if (src.contains("hdr_processing_version") && !src.at("hdr_processing_version").is_null()) {
        int64_t hv = 0;
        if (!store::isStrictIntJson(src.at("hdr_processing_version"), hv)) {
            throw TransferError(TransferErrorReason::InvalidPayload, "hdr_processing_version must be an integer");
        }
        out.source.hdrProcessingVersion = static_cast<int>(hv);
    }

    if (src.contains("recipe") && !src.at("recipe").is_null()) {
        try {
            store::validateRecipeContext(src.at("recipe"));
            out.source.recipe = detail::parseRecipeContextFromJson(src.at("recipe"));
        } catch (const platform::StoreError& err) {
            throw TransferError(TransferErrorReason::InvalidPayload, err.what());
        }
    }

    if (!doc.at("values").is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "values must be an object");
    }
    out.values = doc.at("values");
    if (doc.contains("local_masks")) {
        out.localMasks = detail::validateAndCanonicalizeV22Section(doc.at("local_masks"), true);
    }
    if (doc.contains("spot_heal")) {
        out.spotHeal = detail::validateAndCanonicalizeV22Section(doc.at("spot_heal"), false);
    }
    out.validate();
    return out;
}

void TransferPayload::validate() const {
    const bool hdrContext = source.isHdr();
    const bool validVersion =
        (payloadVersion == 1 && scopeVersion == 1 && !hdrContext) ||
        (payloadVersion == 2 && scopeVersion == 2 && hdrContext);
    if (!validVersion) {
        throw TransferError(TransferErrorReason::UnsupportedVersion, "Unsupported payload or scope version");
    }
    if (hdrContext) {
        const int hv = *source.hdrProcessingVersion;
        if (hv < 1 || hv > 10) {
            throw TransferError(TransferErrorReason::UnsupportedVersion, "Unsupported hdr_processing_version");
        }
        if (source.isRaw || source.recipe.has_value()) {
            throw TransferError(TransferErrorReason::InvalidPayload, "hdr context");
        }
        if (localMasks.has_value() || spotHeal.has_value()) {
            throw TransferError(TransferErrorReason::Incompatible,
                localMasks.has_value() ? "local_masks" : "spot_heal");
        }
    }
    if (localMasks.has_value()) {
        (void)detail::validateAndCanonicalizeV22Section(*localMasks, true);
    }
    if (spotHeal.has_value()) {
        (void)detail::validateAndCanonicalizeV22Section(*spotHeal, false);
    }
    if (!values.is_object() || (values.empty() && !localMasks.has_value() && !spotHeal.has_value())) {
        throw TransferError(TransferErrorReason::EmptyScope, "Transfer payload values cannot be empty");
    }
    if (source.identifier.empty() || !validProcessingVersion(source.processingVersion)) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source");
    }

    if (!values.empty()) {
        Json recipeJson;
        const Json* recipePtr = nullptr;
        if (source.recipe.has_value()) {
            recipeJson = detail::serializeRecipeContextToJson(*source.recipe);
            recipePtr = &recipeJson;
        }

        try {
            store::validateTransferValues(values, hdrContext, source.hdrProcessingVersion, source.isRaw, recipePtr);
        } catch (const platform::StoreError& err) {
            throw TransferError(TransferErrorReason::InvalidPayload, err.what());
        }
    }

    if (!hdrContext && values.contains("color.white_balance.mode") &&
        values.at("color.white_balance.mode").is_string()) {
        const std::string wbMode = values.at("color.white_balance.mode").get<std::string>();
        if (source.isRaw && (wbMode == "relative" || wbMode == "none")) {
            throw TransferError(TransferErrorReason::InvalidPayload,
                "RAW source cannot use raster white balance mode: " + wbMode);
        }
        if (!source.isRaw && (wbMode == "camera" || wbMode == "temperature")) {
            throw TransferError(TransferErrorReason::InvalidPayload,
                "Raster source cannot use RAW white balance mode: " + wbMode);
        }
    }

    if (values.contains("detail.denoise.wavelet") && !detail::isValidWaveletJson(values.at("detail.denoise.wavelet"))) {
        throw TransferError(TransferErrorReason::InvalidPayload, "detail.denoise.wavelet");
    }
}

Json TransferPayload::toJson() const {
    Json src = {
        {"identifier", source.identifier},
        {"is_raw", source.isRaw},
        {"processing_version", source.processingVersion},
    };
    if (source.recipe.has_value()) {
        src["recipe"] = detail::serializeRecipeContextToJson(*source.recipe);
    }
    if (source.hdrProcessingVersion.has_value()) {
        src["hdr_processing_version"] = *source.hdrProcessingVersion;
    }
    Json out = {
        {"payload_version", payloadVersion},
        {"scope_version", scopeVersion},
        {"source", std::move(src)},
        {"values", values},
    };
    if (localMasks.has_value()) {
        out["local_masks"] = *localMasks;
    }
    if (spotHeal.has_value()) {
        out["spot_heal"] = *spotHeal;
    }
    return out;
}

Json Refinement::scaleCurve(const Json& curveObj, double strength) {
    const bool allowDecreasing =
        detail::transferCurveObjAlgorithm(curveObj) == ToneCurveAlgorithm::HuePreserving;
    Json out = detail::scaleCurveShape(curveObj, strength, allowDecreasing);
    if (curveObj.contains("channels") && curveObj.at("channels").is_object()) {
        Json ch = Json::object();
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* cname : detail::kCurveChannels) {
            ch[cname] = curveObj.at("channels").contains(cname)
                ? detail::scaleCurveShape(curveObj.at("channels").at(cname), strength, allowDecreasing)
                : empty;
        }
        out["channels"] = std::move(ch);
    }
    if (curveObj.contains("algorithm")) out["algorithm"] = curveObj.at("algorithm");
    if (curveObj.contains("refine_saturation")) out["refine_saturation"] = curveObj.at("refine_saturation");
    return out;
}

Json Refinement::scaleParametric(const Json& paramObj, double strength) {
    if (strength == 1.0) return paramObj;
    auto clampBand = [](double v) { return detail::clampRange(v, -100.0, 100.0); };
    Json out = {
        {"highlights", clampBand(paramObj.at("highlights").get<double>() * strength)},
        {"lights", clampBand(paramObj.at("lights").get<double>() * strength)},
        {"darks", clampBand(paramObj.at("darks").get<double>() * strength)},
        {"shadows", clampBand(paramObj.at("shadows").get<double>() * strength)},
        {"split_shadow", paramObj.at("split_shadow").get<double>()},
        {"split_midtone", paramObj.at("split_midtone").get<double>()},
        {"split_highlight", paramObj.at("split_highlight").get<double>()},
    };
    if (paramObj.contains("algorithm")) out["algorithm"] = paramObj.at("algorithm");
    return out;
}

Json Refinement::scaleGradingWheel(const Json& wheelObj, double strength) {
    const double hue = wheelObj.at("hue").get<double>();
    const double sat = detail::clampRange(wheelObj.at("saturation").get<double>() * strength, 0.0, 100.0);
    const double lum = detail::clampRange(wheelObj.value("luminance", 0.0) * strength, -100.0, 100.0);
    Json out = {{"hue", hue}, {"saturation", sat}};
    if (lum != 0.0) out["luminance"] = lum;
    return out;
}

Json Refinement::scaleSelectiveColor(const Json& selectiveObj, double strength) {
    const std::string method = selectiveObj.value("method", std::string("relative"));
    const Json& inBands = selectiveObj.contains("bands") && selectiveObj.at("bands").is_object()
        ? selectiveObj.at("bands")
        : Json::object();
    Json outBands = Json::object();
    for (const char* b : detail::kSelectiveColorBands) {
        const Json bandIn = inBands.contains(b) && inBands.at(b).is_object()
            ? inBands.at(b)
            : Json{{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        outBands[b] = {
            {"cyan", detail::clampRange(bandIn.value("cyan", 0.0) * strength, -100.0, 100.0)},
            {"magenta", detail::clampRange(bandIn.value("magenta", 0.0) * strength, -100.0, 100.0)},
            {"yellow", detail::clampRange(bandIn.value("yellow", 0.0) * strength, -100.0, 100.0)},
            {"black", detail::clampRange(bandIn.value("black", 0.0) * strength, -100.0, 100.0)},
        };
    }
    return {{"method", method}, {"bands", std::move(outBands)}};
}

Json Refinement::scaleValue(const std::string& fieldId, const Json& value, double strength) {
    if (fieldId == "light.curve") return scaleCurve(value, strength);
    if (fieldId == "light.curve.parametric") return scaleParametric(value, strength);
    if (fieldId == "color.selective_color" && value.is_object()) {
        return scaleSelectiveColor(value, strength);
    }
    if (fieldId.rfind("color.grading.", 0) == 0 && value.is_object()) {
        return scaleGradingWheel(value, strength);
    }
    if (value.is_number()) {
        const double v = value.get<double>();
        if (fieldId == "light.contrast" || fieldId == "color.saturation") {
            return 1.0 + (v - 1.0) * strength;
        }
        if (detail::isRefinementScalar(fieldId)) {
            const double limit = (fieldId == "light.s_curve") ? 1.0 : 100.0;
            return detail::clampRange(v * strength, -limit, limit);
        }
        if (detail::isV5RefinementScalar(fieldId)) {
            const double lo = detail::isV5UnsignedRefinementScalar(fieldId) ? 0.0 : -100.0;
            return detail::clampRange(v * strength, lo, 100.0);
        }
        return v * strength;
    }
    return value;
}

Json Refinement::invertCurve(const Json& effectiveCurveObj, double strength, const Json& preserving) {
    if (equivalent("light.curve", scaleCurve(preserving, strength), effectiveCurveObj)) {
        return preserving;
    }
    if (detail::curveIsDefaultOrIdentity(effectiveCurveObj) &&
        (strength == 0.0 || effectiveCurveObj.value("mode", "legacy") == "legacy")) {
        return effectiveCurveObj;
    }
    if (detail::curveIsDefaultOrIdentity(effectiveCurveObj)) {
        return effectiveCurveObj;
    }
    if (strength == 0.0) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    auto invertShape = [&](const Json& shape) -> Json {
        if (shape.value("mode", "legacy") != "custom") return shape;
        const auto& pts = shape.at("points");
        const size_t last = pts.size() - 1;
        Json outPts = Json::array();
        for (size_t i = 0; i < pts.size(); ++i) {
            const double x = pts[i][0].get<double>();
            const double y = pts[i][1].get<double>();
            if (i == 0) {
                outPts.push_back(Json::array({detail::clamp01(x / strength), detail::clamp01(y / strength)}));
            } else if (i == last) {
                outPts.push_back(Json::array({detail::clamp01(1.0 + (x - 1.0) / strength),
                                              detail::clamp01(1.0 + (y - 1.0) / strength)}));
            } else {
                outPts.push_back(Json::array({x, detail::clamp01(x + (y - x) / strength)}));
            }
        }
        return {{"mode", "custom"}, {"points", std::move(outPts)}};
    };
    Json candidate = invertShape(effectiveCurveObj);
    if (effectiveCurveObj.contains("channels") && effectiveCurveObj.at("channels").is_object()) {
        Json ch = Json::object();
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* cname : detail::kCurveChannels) {
            ch[cname] = effectiveCurveObj.at("channels").contains(cname)
                ? invertShape(effectiveCurveObj.at("channels").at(cname))
                : empty;
        }
        candidate["channels"] = std::move(ch);
    }
    if (effectiveCurveObj.contains("algorithm")) {
        candidate["algorithm"] = effectiveCurveObj.at("algorithm");
    }
    if (effectiveCurveObj.contains("refine_saturation")) {
        candidate["refine_saturation"] = effectiveCurveObj.at("refine_saturation");
    }
    const ToneCurveAlgorithm algo = detail::transferCurveObjAlgorithm(effectiveCurveObj);
    try {
        (void)recipe_detail::validateToneCurveShapeJson(
            Json{{"mode", candidate.at("mode")}, {"points", candidate.at("points")}}, "light.curve", algo);
        if (candidate.contains("channels")) {
            for (const auto& kv : candidate.at("channels").items()) {
                (void)recipe_detail::validateToneCurveShapeJson(
                    kv.value(), "light.curve.channels." + kv.key(), algo);
            }
        }
    } catch (const std::invalid_argument&) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    if (!equivalent("light.curve", scaleCurve(candidate, strength), effectiveCurveObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    return candidate;
}

Json Refinement::invertParametric(const Json& effectiveParamObj, double strength, const Json& preserving) {
    if (equivalent("light.curve.parametric", scaleParametric(preserving, strength), effectiveParamObj)) {
        return preserving;
    }
    const bool isIdentity =
        effectiveParamObj.at("highlights").get<double>() == 0.0 &&
        effectiveParamObj.at("lights").get<double>() == 0.0 &&
        effectiveParamObj.at("darks").get<double>() == 0.0 &&
        effectiveParamObj.at("shadows").get<double>() == 0.0;
    if (isIdentity) return effectiveParamObj;
    if (strength == 0.0) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve.parametric");
    }
    auto clampBand = [](double v) { return detail::clampRange(v, -100.0, 100.0); };
    Json candidate = {
        {"highlights", clampBand(effectiveParamObj.at("highlights").get<double>() / strength)},
        {"lights", clampBand(effectiveParamObj.at("lights").get<double>() / strength)},
        {"darks", clampBand(effectiveParamObj.at("darks").get<double>() / strength)},
        {"shadows", clampBand(effectiveParamObj.at("shadows").get<double>() / strength)},
        {"split_shadow", effectiveParamObj.at("split_shadow").get<double>()},
        {"split_midtone", effectiveParamObj.at("split_midtone").get<double>()},
        {"split_highlight", effectiveParamObj.at("split_highlight").get<double>()},
    };
    if (effectiveParamObj.contains("algorithm")) {
        candidate["algorithm"] = effectiveParamObj.at("algorithm");
    }
    if (!equivalent("light.curve.parametric", scaleParametric(candidate, strength), effectiveParamObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve.parametric");
    }
    return candidate;
}

Json Refinement::invertGradingWheel(const Json& effectiveWheelObj, double strength, const Json& preserving) {
    if (equivalent("color.grading.shadows", scaleGradingWheel(preserving, strength), effectiveWheelObj)) {
        return preserving;
    }
    const double sat = effectiveWheelObj.at("saturation").get<double>();
    const double lum = effectiveWheelObj.value("luminance", 0.0);
    if (strength == 0.0 && (sat != 0.0 || lum != 0.0)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.grading");
    }
    const double invSat = strength == 0.0 ? 0.0 : detail::clampRange(sat / strength, 0.0, 100.0);
    const double invLum = strength == 0.0 ? 0.0 : detail::clampRange(lum / strength, -100.0, 100.0);
    Json candidate = {{"hue", effectiveWheelObj.at("hue").get<double>()}, {"saturation", invSat}};
    if (invLum != 0.0) candidate["luminance"] = invLum;
    if (!equivalent("color.grading.shadows", scaleGradingWheel(candidate, strength), effectiveWheelObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.grading");
    }
    return candidate;
}

Json Refinement::invertSelectiveColor(const Json& effectiveSelectiveObj, double strength, const Json& preserving) {
    if (equivalent("color.selective_color", scaleSelectiveColor(preserving, strength), effectiveSelectiveObj)) {
        return preserving;
    }
    const std::string method = effectiveSelectiveObj.value("method", std::string("relative"));
    const Json& inBands = effectiveSelectiveObj.contains("bands") && effectiveSelectiveObj.at("bands").is_object()
        ? effectiveSelectiveObj.at("bands")
        : Json::object();
    Json outBands = Json::object();
    for (const char* b : detail::kSelectiveColorBands) {
        const Json bandIn = inBands.contains(b) && inBands.at(b).is_object()
            ? inBands.at(b)
            : Json{{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        Json bandOut = Json::object();
        for (const char* c : {"cyan", "magenta", "yellow", "black"}) {
            const double eff = bandIn.value(c, 0.0);
            if (strength == 0.0) {
                if (eff != 0.0) throw TransferError(TransferErrorReason::Unrepresentable, "color.selective_color");
                bandOut[c] = 0.0;
            } else {
                bandOut[c] = detail::clampRange(eff / strength, -100.0, 100.0);
            }
        }
        outBands[b] = std::move(bandOut);
    }
    Json candidate = {{"method", method}, {"bands", std::move(outBands)}};
    if (!equivalent("color.selective_color", scaleSelectiveColor(candidate, strength), effectiveSelectiveObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.selective_color");
    }
    return candidate;
}

bool Refinement::equivalent(const std::string& fieldId, const Json& a, const Json& b) {
    if (fieldId == "color.selective_color") {
        if (a.value("method", std::string("relative")) != b.value("method", std::string("relative"))) {
            return false;
        }
        const Json emptyBand = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        const Json& ba = a.contains("bands") && a.at("bands").is_object() ? a.at("bands") : Json::object();
        const Json& bb = b.contains("bands") && b.at("bands").is_object() ? b.at("bands") : Json::object();
        for (const char* band : detail::kSelectiveColorBands) {
            const Json& ja = ba.contains(band) ? ba.at(band) : emptyBand;
            const Json& jb = bb.contains(band) ? bb.at(band) : emptyBand;
            for (const char* c : {"cyan", "magenta", "yellow", "black"}) {
                if (static_cast<float>(ja.value(c, 0.0)) != static_cast<float>(jb.value(c, 0.0))) {
                    return false;
                }
            }
        }
        return true;
    }
    if (fieldId == "light.curve") {
        if (detail::transferCurveObjAlgorithm(a) != detail::transferCurveObjAlgorithm(b)) return false;
        if (std::abs(a.value("refine_saturation", 100.0) - b.value("refine_saturation", 100.0)) > 1e-12) {
            return false;
        }
        if (!detail::curveShapesEquivalent(a, b)) return false;
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* ch : detail::kCurveChannels) {
            const Json ca = (a.contains("channels") && a.at("channels").contains(ch)) ? a.at("channels").at(ch) : empty;
            const Json cb = (b.contains("channels") && b.at("channels").contains(ch)) ? b.at("channels").at(ch) : empty;
            if (!detail::curveShapesEquivalent(ca, cb)) return false;
        }
        return true;
    }
    if (fieldId == "light.curve.parametric") {
        if (detail::transferCurveObjAlgorithm(a) != detail::transferCurveObjAlgorithm(b)) return false;
        if (a.at("split_shadow").get<double>() != b.at("split_shadow").get<double>() ||
            a.at("split_midtone").get<double>() != b.at("split_midtone").get<double>() ||
            a.at("split_highlight").get<double>() != b.at("split_highlight").get<double>()) {
            return false;
        }
        for (const char* k : {"highlights", "lights", "darks", "shadows"}) {
            if (std::abs(a.at(k).get<double>() - b.at(k).get<double>()) > 1e-12) return false;
        }
        return true;
    }
    return a.at("hue").get<double>() == b.at("hue").get<double>() &&
           static_cast<float>(a.at("saturation").get<double>()) == static_cast<float>(b.at("saturation").get<double>()) &&
           static_cast<float>(a.value("luminance", 0.0)) == static_cast<float>(b.value("luminance", 0.0));
}

std::string formatHalfUp(double value, int minimumFractionDigits, int maximumFractionDigits, bool signedOutput) {
    if (!std::isfinite(value)) return "0";
    const int minFrac = std::max(0, minimumFractionDigits);
    const int maxFrac = std::max(minFrac, std::min(6, maximumFractionDigits));
    const double threshold = minFrac > 0 ? std::pow(10.0, -minFrac - 1) : 1e-7;
    double normalized = std::abs(value) < threshold ? 0.0 : value;

    const double scale = std::pow(10.0, maxFrac);
    const bool neg = normalized < 0.0;
    const double absScaled = std::abs(normalized) * scale;
    const double roundedInt = std::floor(absScaled + 0.5 + 1e-12);
    if (roundedInt == 0.0) {
        normalized = 0.0;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(maxFrac) << (roundedInt / scale);
    std::string digits = oss.str();

    if (maxFrac > minFrac) {
        auto dot = digits.find('.');
        if (dot != std::string::npos) {
            size_t keep = digits.size();
            while (keep > dot + 1 + static_cast<size_t>(minFrac) && digits[keep - 1] == '0') {
                --keep;
            }
            if (keep == dot + 1 && minFrac == 0) {
                keep = dot;
            }
            digits.resize(keep);
        }
    }
    if (roundedInt == 0.0) return digits;
    if (neg) return "-" + digits;
    if (signedOutput) return "+" + digits;
    return digits;
}

std::string fieldGroup(const std::string& fieldId) {
    if (fieldId.rfind("looks.", 0) == 0 || fieldId == "hdr.look") return "looks";
    if (fieldId.rfind("light.", 0) == 0 || fieldId.rfind("tone.", 0) == 0 ||
        fieldId == "hdr.peak_limit_ev" || fieldId == "hdr.sdr_exposure_ev") {
        return "light";
    }
    if (fieldId.rfind("color.", 0) == 0 ||
        fieldId == "hdr.relative_temperature" || fieldId == "hdr.relative_tint" ||
        fieldId == "hdr.sdr_contrast" || fieldId == "hdr.sdr_saturation") {
        return "color";
    }
    if (fieldId.rfind("effects.", 0) == 0) return "effects";
    if (fieldId.rfind("detail.", 0) == 0 || fieldId == "hdr.camera_development") return "detail";
    if (fieldId.rfind("geometry.", 0) == 0) return "geometry";
    return "other";
}

bool isHdrOnlyField(const std::string& fieldId) {
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        if (fieldId == f.id) return f.hdrOnly;
    }
    return false;
}

bool isHdrRelativeField(const std::string& fieldId) {
    return fieldId == "hdr.relative_temperature" || fieldId == "hdr.relative_tint";
}

const std::vector<std::string>& allTransferFieldIds() {
    static const std::vector<std::string> ids = [] {
        std::vector<std::string> out;
        out.reserve(adjustment_field_spec::kTransferFieldCount);
        for (const auto& f : adjustment_field_spec::kTransferFields) out.emplace_back(f.id);
        return out;
    }();
    return ids;
}

Json summarizeTransferPayload(const TransferPayload& payload) {
    payload.validate();
    static constexpr std::array<const char*, 6> kGroupOrder = {
        "looks", "light", "color", "effects", "detail", "geometry"
    };

    Json groups = Json::array();
    bool includesGeometry = false;
    for (const char* g : kGroupOrder) {
        Json items = Json::array();
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            if (fieldGroup(f.id) == g && payload.values.contains(f.id)) {
                if (std::string(g) == "geometry") includesGeometry = true;
                items.push_back(formatSummaryField(f.id, payload.values.at(f.id)));
            }
        }
        if (!items.empty()) {
            groups.push_back({{"id", g}, {"fields", std::move(items)}});
        }
    }
    size_t extraCount = 0;
    if (payload.localMasks.has_value()) {
        ++extraCount;
        const size_t n = payload.localMasks->at("layers").size();
        const std::string text = (n == 0) ? "none" : (std::to_string(n) + (n == 1 ? " layer" : " layers"));
        groups.push_back({{"id", "local_masks"}, {"fields", Json::array({
            {{"field_id", "local_masks"}, {"text", text}, {"unit", ""}, {"signed", false}}
        })}});
    }
    if (payload.spotHeal.has_value()) {
        ++extraCount;
        const size_t n = payload.spotHeal->at("items").size();
        const std::string text = (n == 0) ? "none" : (std::to_string(n) + (n == 1 ? " spot" : " spots"));
        groups.push_back({{"id", "spot_heal"}, {"fields", Json::array({
            {{"field_id", "spot_heal"}, {"text", text}, {"unit", ""}, {"signed", false}}
        })}});
    }

    Json recipeNote = nullptr;
    if (payload.source.recipe.has_value()) {
        recipeNote = formatHalfUp(payload.source.recipe->strength * 100.0) + "%";
    }

    return {
        {"count", payload.values.size() + extraCount},
        {"includes_geometry", includesGeometry},
        {"recipe_strength_note", std::move(recipeNote)},
        {"groups", std::move(groups)},
    };
}

}
