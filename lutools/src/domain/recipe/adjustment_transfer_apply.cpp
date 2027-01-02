#include "domain/recipe/adjustment_transfer_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace sony2fuji::transfer {
namespace {

struct SdrPrepareState {
    bool targetIsRaw = false;
    bool aiDenoiseEnabled = false;
    bool lensValid = true;
    bool hasAvailableLooks = false;
    std::unordered_set<std::string> availableLooks;
    std::optional<double> asShotTemp;
    std::optional<double> asShotTint;
    int targetProcVer = 3;
    std::optional<RecipeContext> targetRecipe;
    Json state;
    Json initialState;
    std::vector<std::string> notices;
    bool fullRecipe = false;
    std::optional<RecipeContext> resultRecipe;
    bool contextChanged = false;
    double targetScale = 1.0;
    int targetRecipeSettingsVer = 4;
    double targetRefinementScale = 1.0;
    double prevRefinementScale = 1.0;
    double targetV5Scale = 1.0;
    double prevV5Scale = 1.0;
    bool curveBlockTouched = false;
    bool curveBlockReplaced = false;
    ToneCurveAlgorithm resolvedCurveAlgo = ToneCurveAlgorithm::PerChannel;
};

void addUniqueNotice(std::vector<std::string>& notices, TransferNotice n) {
    const std::string id = noticeFixtureId(n);
    if (std::find(notices.begin(), notices.end(), id) == notices.end()) {
        notices.push_back(id);
    }
}

TargetCapabilities resolveTargetCapabilities(const Json& targetDoc, TargetPlatform platform) {
    TargetCapabilities caps = TargetCapabilities::forPlatform(platform);
    if (targetDoc.contains("supports_raw_denoise") && targetDoc.at("supports_raw_denoise").is_boolean()) {
        caps.supportsRawDenoise = targetDoc.at("supports_raw_denoise").get<bool>();
        if (platform == TargetPlatform::IOS || platform == TargetPlatform::Android || platform == TargetPlatform::Windows) {
            caps.supportsRawDenoise = false;
        }
    }
    if (targetDoc.contains("supports_ai_denoise") && targetDoc.at("supports_ai_denoise").is_boolean()) {
        caps.supportsAiDenoise = targetDoc.at("supports_ai_denoise").get<bool>();
    }
    return caps;
}

std::map<std::string, double> computeSdrEffectiveScalars(const Json& st, const std::optional<RecipeContext>& rc) {
    std::map<std::string, double> eff;
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        const std::string fid = f.id;
        if (detail::isPrimaryRecipeScaledScalar(fid) || detail::isRefinementScalar(fid) ||
            detail::isV5RefinementScalar(fid) || detail::isHslField(fid) || fid == "detail.sharpening") {
            if (st.contains(fid) && st.at(fid).is_number()) {
                eff[fid] = detail::sourceEffectiveScalar(st.at(fid).get<double>(), fid, rc);
            }
        }
    }
    return eff;
}

SdrPrepareState initSdrPrepareState(
    const Json& targetDoc,
    const TransferPayload& parsed,
    const TargetCapabilities& caps,
    bool targetIsRaw) {
    SdrPrepareState ctx;
    ctx.targetIsRaw = targetIsRaw;
    ctx.aiDenoiseEnabled = targetDoc.value("ai_denoise_enabled", false);
    ctx.lensValid = targetDoc.value("lens_valid", true);

    if (targetDoc.contains("available_looks") && targetDoc.at("available_looks").is_array()) {
        ctx.hasAvailableLooks = true;
        for (const auto& item : targetDoc.at("available_looks")) {
            if (item.is_string()) ctx.availableLooks.insert(item.get<std::string>());
        }
    }

    if (targetDoc.contains("as_shot_wb") && targetDoc.at("as_shot_wb").is_array() &&
        targetDoc.at("as_shot_wb").size() == 2 &&
        store::isFiniteNumberJson(targetDoc.at("as_shot_wb")[0]) &&
        store::isFiniteNumberJson(targetDoc.at("as_shot_wb")[1])) {
        ctx.asShotTemp = targetDoc.at("as_shot_wb")[0].get<double>();
        ctx.asShotTint = targetDoc.at("as_shot_wb")[1].get<double>();
    }

    ctx.state = detail::defaultSdrNeutralValues(targetIsRaw);
    ctx.targetProcVer = targetDoc.value("processing_version", 3);
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        ctx.targetProcVer = seed.source.processingVersion;
        ctx.targetRecipe = seed.source.recipe;
        for (const auto& [k, v] : seed.values.items()) {
            if (k == "detail.denoise.post_rgb") {
                ctx.state[k] = 0.0;
            } else if (k == "detail.denoise.raw_level" && (!targetIsRaw || !caps.supportsRawDenoise)) {
                ctx.state[k] = 0;
            } else {
                ctx.state[k] = v;
            }
        }
    }
    if (targetDoc.contains("values") && targetDoc.at("values").is_object()) {
        for (const auto& [k, v] : targetDoc.at("values").items()) {
            ctx.state[k] = v;
        }
    }
    ctx.initialState = ctx.state;

    if (parsed.source.processingVersion != ctx.targetProcVer) {
        addUniqueNotice(ctx.notices, TransferNotice::RetainedTargetProcessingVersion);
    }
    bool emitCurveReplaceNotice = false;
    detail::resolveSdrCurveAlgorithmPrepass(
        ctx.initialState, parsed.values, ctx.state,
        ctx.curveBlockTouched, ctx.curveBlockReplaced, emitCurveReplaceNotice, ctx.resolvedCurveAlgo);
    if (emitCurveReplaceNotice) {
        addUniqueNotice(ctx.notices, TransferNotice::ReplacedTargetCurveAlgorithm);
    }
    return ctx;
}

void applySdrLookReference(SdrPrepareState& ctx, const TransferPayload& parsed) {
    ctx.resultRecipe = ctx.targetRecipe;
    if (parsed.values.contains("looks.reference")) {
        Json look = parsed.values.at("looks.reference");
        const std::string kind = look.at("kind").get<std::string>();
        if (kind != "neutral") {
            const std::string id = look.at("id").get<std::string>();
            const std::string lookup = detail::resolveLookLookupKey(kind, id);
            if (ctx.hasAvailableLooks && ctx.availableLooks.count(lookup) == 0 && ctx.availableLooks.count(id) == 0) {
                throw TransferError(TransferErrorReason::MissingLook, lookup);
            }
            if (kind == "recipe") {
                const int ver = parsed.source.recipe ? parsed.source.recipe->settingsVersion : 3;
                ctx.fullRecipe = detail::hasFullRecipeDependencies(parsed, ver);
                if (ctx.fullRecipe) {
                    ctx.resultRecipe = parsed.source.recipe;
                } else {
                    ctx.resultRecipe = std::nullopt;
                    if (ver >= 5) {
                        look = {{"kind", "neutral"}, {"id", nullptr}};
                    } else {
                        look["kind"] = "recipe_lut";
                    }
                }
            } else {
                ctx.resultRecipe = std::nullopt;
            }
        } else {
            ctx.resultRecipe = std::nullopt;
        }
        ctx.state["looks.reference"] = look;
    }
    if (parsed.values.contains("looks.strength")) {
        ctx.state["looks.strength"] = parsed.values.at("looks.strength");
        if (ctx.resultRecipe.has_value()) {
            ctx.resultRecipe->strength = ctx.state.at("looks.strength").get<double>();
        }
    }

    ctx.contextChanged = !(ctx.resultRecipe == ctx.targetRecipe);
    ctx.targetScale = ctx.resultRecipe ? ctx.resultRecipe->strength : 1.0;
    ctx.targetRecipeSettingsVer = ctx.resultRecipe ? ctx.resultRecipe->settingsVersion : 4;
    ctx.targetRefinementScale = ctx.resultRecipe ? ctx.resultRecipe->refinementScale() : 1.0;
    ctx.prevRefinementScale = ctx.targetRecipe ? ctx.targetRecipe->refinementScale() : 1.0;
    ctx.targetV5Scale = ctx.resultRecipe ? ctx.resultRecipe->v5RefinementScale() : 1.0;
    ctx.prevV5Scale = ctx.targetRecipe ? ctx.targetRecipe->v5RefinementScale() : 1.0;
}

void applySdrScaledScalars(
    SdrPrepareState& ctx,
    const TransferPayload& parsed,
    const std::map<std::string, double>& beforeEff) {
    const bool legacyToV6 = ctx.targetRecipe.has_value() && !ctx.targetRecipe->stacksBase() &&
                            ctx.resultRecipe.has_value() && ctx.resultRecipe->stacksBase();
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        const std::string fid = f.id;
        if (!(detail::isPrimaryRecipeScaledScalar(fid) || detail::isRefinementScalar(fid) ||
              detail::isV5RefinementScalar(fid) || detail::isHslField(fid) || fid == "detail.sharpening")) {
            continue;
        }
        if (parsed.values.contains(fid) && parsed.values.at(fid).is_number()) {
            const double val = parsed.values.at(fid).get<double>();
            if (ctx.fullRecipe) {
                ctx.state[fid] = val;
            } else {
                const double eff = detail::sourceEffectiveScalar(val, fid, parsed.source.recipe);
                ctx.state[fid] = detail::assignEffectiveScalar(eff, fid, ctx.targetScale, ctx.targetRecipeSettingsVer);
            }
        } else if (legacyToV6 && detail::isBaseOverlayScalar(fid)) {
            ctx.state[fid] = 0.0;
        } else if (ctx.contextChanged) {
            auto it = beforeEff.find(fid);
            if (it != beforeEff.end()) {
                ctx.state[fid] = detail::assignEffectiveScalar(
                    it->second, fid, ctx.targetScale, ctx.targetRecipeSettingsVer);
            }
        }
    }
}

void applyWbRawToRaster(SdrPrepareState& ctx, const TransferPayload& parsed) {
    const std::string mode = parsed.values.value("color.white_balance.mode", "");
    const bool okMode = mode.empty() || mode == "camera";
    const bool okTemp = !parsed.values.contains("color.white_balance.temperature_kelvin") ||
                        parsed.values.at("color.white_balance.temperature_kelvin").is_null();
    const Json& tintV = parsed.values.contains("color.white_balance.tint")
        ? parsed.values.at("color.white_balance.tint") : Json(nullptr);
    const std::optional<double> recipeTint = parsed.source.recipe
        ? detail::masterRecipeTintDelta(parsed.source.recipe->id, parsed.source.recipe->settingsVersion)
        : std::nullopt;
    const bool defaultRecipeTint = ctx.fullRecipe && recipeTint.has_value() &&
        tintV.is_number() && std::abs(tintV.get<double>() - *recipeTint) <= 1e-12;
    const bool okTint = tintV.is_null() || defaultRecipeTint ||
        (parsed.source.recipe.has_value() && tintV.is_number() && tintV.get<double>() == 0.0);
    if (!okMode || !okTemp || !okTint) {
        throw TransferError(TransferErrorReason::Incompatible, "color.white_balance");
    }
    if (ctx.fullRecipe) {
        ctx.state["color.white_balance.mode"] = "none";
        ctx.state["color.white_balance.temperature_kelvin"] = nullptr;
        const bool legacyDst = ctx.resultRecipe.has_value() && !ctx.resultRecipe->stacksBase();
        ctx.state["color.white_balance.tint"] = legacyDst ? (tintV.is_number() ? tintV : Json(0.0)) : Json(nullptr);
    }
}

void applyWbRasterToRaster(SdrPrepareState& ctx, const TransferPayload& parsed) {
    if (parsed.values.contains("color.white_balance.mode")) {
        const std::string mode = parsed.values.at("color.white_balance.mode").get<std::string>();
        ctx.state["color.white_balance.mode"] = mode;
        if (mode == "relative") {
            if (parsed.values.contains("color.white_balance.temperature_kelvin")) {
                ctx.state["color.white_balance.temperature_kelvin"] = parsed.values.at("color.white_balance.temperature_kelvin");
            }
            if (parsed.values.contains("color.white_balance.tint")) {
                ctx.state["color.white_balance.tint"] = parsed.values.at("color.white_balance.tint");
            }
        } else {
            ctx.state["color.white_balance.temperature_kelvin"] = nullptr;
            const bool legacyDst = ctx.resultRecipe.has_value() && !ctx.resultRecipe->stacksBase();
            ctx.state["color.white_balance.tint"] = legacyDst ? Json(0.0) : Json(nullptr);
        }
    } else {
        if (parsed.values.contains("color.white_balance.temperature_kelvin") &&
            parsed.values.at("color.white_balance.temperature_kelvin").is_number()) {
            ctx.state["color.white_balance.temperature_kelvin"] = parsed.values.at("color.white_balance.temperature_kelvin");
            ctx.state["color.white_balance.mode"] = "relative";
        }
        if (parsed.values.contains("color.white_balance.tint") &&
            parsed.values.at("color.white_balance.tint").is_number()) {
            ctx.state["color.white_balance.tint"] = parsed.values.at("color.white_balance.tint");
            ctx.state["color.white_balance.mode"] = "relative";
        }
    }
}

void applyWbToRawTarget(SdrPrepareState& ctx, const TransferPayload& parsed) {
    const std::string selectedMode = parsed.values.contains("color.white_balance.mode")
        ? parsed.values.at("color.white_balance.mode").get<std::string>()
        : ctx.state.value("color.white_balance.mode", std::string("camera"));
    const bool cameraMode = (selectedMode != "temperature");
    const bool hasTemp = parsed.values.contains("color.white_balance.temperature_kelvin");
    const bool hasTint = parsed.values.contains("color.white_balance.tint");
    const Json tempV = hasTemp ? parsed.values.at("color.white_balance.temperature_kelvin") : Json(nullptr);
    const Json tintV = hasTint ? parsed.values.at("color.white_balance.tint") : Json(nullptr);

    const bool srcLegacyRecipe = parsed.source.recipe.has_value() && !parsed.source.recipe->stacksBase();
    const bool dstLegacyRecipe = ctx.resultRecipe.has_value() && !ctx.resultRecipe->stacksBase();
    if (hasTemp && (cameraMode ? !tempV.is_null() : !tempV.is_number())) {
        throw TransferError(TransferErrorReason::Incompatible, "select white balance mode with temperature");
    }
    if (hasTint && (cameraMode ? (tintV.is_number() && !srcLegacyRecipe) : !tintV.is_number())) {
        throw TransferError(TransferErrorReason::Incompatible, "select white balance mode with tint");
    }
    if (cameraMode) {
        const double offset = (hasTint && srcLegacyRecipe)
            ? (tintV.is_number() ? tintV.get<double>() : 0.0) * parsed.source.recipe->strength : 0.0;
        if (offset != 0.0 && !ctx.asShotTint.has_value()) {
            throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
        }
        if (offset != 0.0) {
            const double resolvedTint = *ctx.asShotTint + offset;
            if (resolvedTint < -150.0 || resolvedTint > 150.0) {
                throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
            }
            ctx.state["color.white_balance.mode"] = dstLegacyRecipe ? "camera" : "temperature";
            if (ctx.state["color.white_balance.mode"] == "temperature") {
                ctx.state["color.white_balance.temperature_kelvin"] = ctx.asShotTemp.value_or(6500.0);
                ctx.state["color.white_balance.tint"] = resolvedTint;
            } else {
                ctx.state["color.white_balance.temperature_kelvin"] = nullptr;
                ctx.state["color.white_balance.tint"] = offset / std::max(1e-9, ctx.targetScale);
            }
        } else {
            ctx.state["color.white_balance.mode"] = "camera";
            ctx.state["color.white_balance.temperature_kelvin"] = nullptr;
            ctx.state["color.white_balance.tint"] = (dstLegacyRecipe && tintV.is_number())
                ? Json(0.0) : Json(nullptr);
        }
    } else {
        const double t = hasTemp ? tempV.get<double>() : ctx.state.value("color.white_balance.temperature_kelvin", ctx.asShotTemp.value_or(6500.0));
        double n = hasTint ? tintV.get<double>() : ctx.state.value("color.white_balance.tint", ctx.asShotTint.value_or(0.0));
        if (hasTint && srcLegacyRecipe) {
            if (!ctx.asShotTint.has_value()) {
                throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
            }
            n = *ctx.asShotTint + n * parsed.source.recipe->strength;
        }
        if (n < -150.0 || n > 150.0) {
            throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
        }
        ctx.state["color.white_balance.mode"] = "temperature";
        ctx.state["color.white_balance.temperature_kelvin"] = t;
        ctx.state["color.white_balance.tint"] = n;
    }
}

void adjustRawWbForContextChange(SdrPrepareState& ctx) {
    const double prevScale = ctx.targetRecipe ? ctx.targetRecipe->strength : 1.0;
    const double effTint = ctx.state.at("color.white_balance.tint").get<double>() * prevScale;
    const std::string curMode = ctx.state.value("color.white_balance.mode", std::string("camera"));
    if (curMode == "camera" && !ctx.resultRecipe.has_value()) {
        if (effTint == 0.0) {
            ctx.state["color.white_balance.temperature_kelvin"] = nullptr;
            ctx.state["color.white_balance.tint"] = nullptr;
        } else {
            if (!ctx.asShotTemp.has_value() || !ctx.asShotTint.has_value()) {
                throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
            }
            const double resolvedTint = *ctx.asShotTint + effTint;
            if (resolvedTint < -150.0 || resolvedTint > 150.0) {
                throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
            }
            ctx.state["color.white_balance.mode"] = "temperature";
            ctx.state["color.white_balance.temperature_kelvin"] = *ctx.asShotTemp;
            ctx.state["color.white_balance.tint"] = resolvedTint;
        }
    } else if (ctx.targetScale == 0.0) {
        if (effTint != 0.0) {
            throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
        }
        ctx.state["color.white_balance.tint"] = 0.0;
    } else {
        const double newTint = effTint / ctx.targetScale;
        if (newTint < -150.0 || newTint > 150.0) {
            throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
        }
        ctx.state["color.white_balance.tint"] = newTint;
    }
}

void applySdrWhiteBalance(SdrPrepareState& ctx, const TransferPayload& parsed) {
    std::set<std::string> wbSelected;
    for (const char* k : {"color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint"}) {
        if (parsed.values.contains(k)) wbSelected.insert(k);
    }
    if (!parsed.source.isRaw && ctx.targetIsRaw) {
        const std::string wbMode = parsed.values.contains("color.white_balance.mode") &&
                                   parsed.values.at("color.white_balance.mode").is_string()
            ? parsed.values.at("color.white_balance.mode").get<std::string>()
            : std::string();
        const bool hasNumTemp = parsed.values.contains("color.white_balance.temperature_kelvin") &&
                                parsed.values.at("color.white_balance.temperature_kelvin").is_number();
        const bool hasNumTint = parsed.values.contains("color.white_balance.tint") &&
                                parsed.values.at("color.white_balance.tint").is_number();
        if (wbMode == "relative" || hasNumTemp) {
            const double relTemp = hasNumTemp ? parsed.values.at("color.white_balance.temperature_kelvin").get<double>() : 6500.0;
            const double relTint = hasNumTint ? parsed.values.at("color.white_balance.tint").get<double>() : 0.0;
            if (std::abs(relTemp - 6500.0) > 1e-6 || std::abs(relTint) > 1e-6) {
                addUniqueNotice(ctx.notices, TransferNotice::IgnoredRelativeWhiteBalance);
            }
            wbSelected.clear();
        } else if (!parsed.source.recipe.has_value() || wbSelected.count("color.white_balance.tint") == 0) {
            wbSelected.clear();
        }
    }
    if (!wbSelected.empty()) {
        if (!ctx.targetIsRaw && parsed.source.isRaw) {
            applyWbRawToRaster(ctx, parsed);
        } else if (!ctx.targetIsRaw && !parsed.source.isRaw) {
            applyWbRasterToRaster(ctx, parsed);
        } else {
            applyWbToRawTarget(ctx, parsed);
        }
    } else if (ctx.contextChanged) {
        const bool targetWasLegacy = ctx.targetRecipe.has_value() && !ctx.targetRecipe->stacksBase();
        if (targetWasLegacy && ctx.resultRecipe.has_value() && ctx.resultRecipe->stacksBase()) {
            detail::resetLegacyWbOnV6Switch(ctx.state, ctx.targetIsRaw);
        } else if (targetWasLegacy && ctx.targetIsRaw &&
                   ctx.state.contains("color.white_balance.tint") && ctx.state.at("color.white_balance.tint").is_number()) {
            adjustRawWbForContextChange(ctx);
        }
    }
}

void applySdrRefinementObjects(SdrPrepareState& ctx, const TransferPayload& parsed) {
    static const std::array<const char*, 6> kRefFields = {
        "light.curve", "light.curve.parametric",
        "color.grading.shadows", "color.grading.midtones", "color.grading.highlights", "color.grading.global"
    };
    const double srcRefScale = parsed.source.recipe ? parsed.source.recipe->refinementScale() : 1.0;
    for (const char* fid : kRefFields) {
        const Json orig = ctx.state.at(fid);
        const Json expected = parsed.values.contains(fid)
            ? Refinement::scaleValue(fid, parsed.values.at(fid), srcRefScale)
            : Refinement::scaleValue(fid, orig, ctx.prevRefinementScale);
        const Json preferred = (ctx.fullRecipe && parsed.values.contains(fid)) ? parsed.values.at(fid) : orig;
        if (std::string(fid) == "light.curve") {
            ctx.state[fid] = Refinement::invertCurve(expected, ctx.targetRefinementScale, preferred);
        } else if (std::string(fid) == "light.curve.parametric") {
            ctx.state[fid] = Refinement::invertParametric(expected, ctx.targetRefinementScale, preferred);
        } else {
            try {
                ctx.state[fid] = Refinement::invertGradingWheel(expected, ctx.targetRefinementScale, preferred);
            } catch (const TransferError& err) {
                if (err.reason == TransferErrorReason::Unrepresentable) {
                    throw TransferError(TransferErrorReason::Unrepresentable, fid);
                }
                throw;
            }
        }
    }
    const double srcV5Scale = parsed.source.recipe ? parsed.source.recipe->v5RefinementScale() : 1.0;
    const Json orig = ctx.state.at("color.selective_color");
    const Json expected = parsed.values.contains("color.selective_color")
        ? Refinement::scaleSelectiveColor(parsed.values.at("color.selective_color"), srcV5Scale)
        : Refinement::scaleSelectiveColor(orig, ctx.prevV5Scale);
    const Json preferred = (ctx.fullRecipe && parsed.values.contains("color.selective_color"))
        ? parsed.values.at("color.selective_color")
        : orig;
    ctx.state["color.selective_color"] = Refinement::invertSelectiveColor(expected, ctx.targetV5Scale, preferred);
}

void applySdrDirectAndDenoiseFields(
    SdrPrepareState& ctx,
    const TransferPayload& parsed,
    const TargetCapabilities& caps) {
    for (const auto& [k, v] : parsed.values.items()) {
        if (k == "looks.reference" || k == "looks.strength" ||
            k == "light.exposure_mode" ||
            k.rfind("color.white_balance.", 0) == 0 ||
            detail::isPrimaryRecipeScaledScalar(k) || detail::isRefinementScalar(k) ||
            detail::isV5RefinementScalar(k) || detail::isHslField(k) || k == "detail.sharpening" ||
            k == "light.curve" || k == "light.curve.parametric" ||
            k == "color.selective_color" ||
            k == "color.grading.shadows" || k == "color.grading.midtones" ||
            k == "color.grading.highlights" || k == "color.grading.global" ||
            k == "detail.denoise.raw_level" || k == "detail.denoise.post_rgb" ||
            k == "detail.denoise.chroma_mode" || k == "detail.denoise.wavelet" ||
            detail::isLensField(k)) {
            continue;
        }
        if (!ctx.fullRecipe && parsed.source.recipe.has_value() && parsed.source.recipe->stacksBase() &&
            (k == "looks.optical_diffusion" || k == "looks.film_emulsion")) {
            ctx.state[k] = detail::scaleAnalogObject(k, v, parsed.source.recipe->strength);
        } else {
            ctx.state[k] = v;
        }
    }

    if (parsed.values.contains("detail.denoise.raw_level")) {
        const int raw = static_cast<int>(parsed.values.at("detail.denoise.raw_level").get<int64_t>());
        if (!caps.supportsRawDenoise) {
            if (raw != 0) addUniqueNotice(ctx.notices, TransferNotice::IgnoredRawDenoise);
            ctx.state["detail.denoise.raw_level"] = 0;
        } else if (parsed.source.isRaw || !ctx.targetIsRaw) {
            if (raw != 0 && (ctx.aiDenoiseEnabled || !ctx.targetIsRaw)) {
                addUniqueNotice(ctx.notices, TransferNotice::IgnoredRawDenoise);
            } else if (!ctx.aiDenoiseEnabled) {
                ctx.state["detail.denoise.raw_level"] = raw;
            }
        }
    }
    if (parsed.values.contains("detail.denoise.post_rgb")) {
        const double postRgb = parsed.values.at("detail.denoise.post_rgb").get<double>();
        if (postRgb != 0.0) {
            addUniqueNotice(ctx.notices, TransferNotice::IgnoredPostRgbDenoise);
        }
        ctx.state["detail.denoise.post_rgb"] = 0.0;
    }
    if (parsed.values.contains("detail.denoise.chroma_mode")) {
        int chroma = 0;
        if (!parsed.values.at("detail.denoise.chroma_mode").is_null()) {
            chroma = static_cast<int>(parsed.values.at("detail.denoise.chroma_mode").get<int64_t>());
        }
        if (caps.supportsAiDenoise && ctx.aiDenoiseEnabled) {
            if (chroma != 0) addUniqueNotice(ctx.notices, TransferNotice::IgnoredTargetDenoise);
        } else {
            ctx.state["detail.denoise.chroma_mode"] = chroma;
        }
    }
    if (parsed.values.contains("detail.denoise.wavelet")) {
        const Json& w = parsed.values.at("detail.denoise.wavelet");
        const Json normalized = w.is_null()
            ? Json{{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}, {"preset", "detail"}}
            : w;
        if (caps.supportsAiDenoise && ctx.aiDenoiseEnabled) {
            if (!detail::isDefaultWavelet(normalized)) addUniqueNotice(ctx.notices, TransferNotice::IgnoredTargetDenoise);
        } else {
            ctx.state["detail.denoise.wavelet"] = normalized;
        }
    }
    if (!detail::isValidGeometryCrop(ctx.state)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "geometry.crop");
    }
}

void applySdrLensFields(SdrPrepareState& ctx, const TransferPayload& parsed, const TargetCapabilities& caps) {
    bool hasLens = false;
    for (const char* lk : {"geometry.lens.distortion", "geometry.lens.tca", "geometry.lens.vignetting",
                           "geometry.lens.auto_crop", "geometry.lens.profile_id"}) {
        if (parsed.values.contains(lk)) { hasLens = true; break; }
    }
    if (!hasLens) return;

    const bool isNeutralLens =
        parsed.values.value("geometry.lens.distortion", false) == false &&
        parsed.values.value("geometry.lens.tca", false) == false &&
        parsed.values.value("geometry.lens.vignetting", false) == false &&
        parsed.values.value("geometry.lens.auto_crop", true) == true &&
        (!parsed.values.contains("geometry.lens.profile_id") || parsed.values.at("geometry.lens.profile_id").is_null());

    if (caps.rejectsNonNeutralLensOnRaster && !ctx.targetIsRaw && !isNeutralLens) {
        throw TransferError(TransferErrorReason::Incompatible, "geometry.lens");
    }
    if (parsed.source.isRaw || !ctx.targetIsRaw || !isNeutralLens) {
        for (const char* lk : {"geometry.lens.distortion", "geometry.lens.tca", "geometry.lens.vignetting",
                               "geometry.lens.auto_crop", "geometry.lens.profile_id"}) {
            if (parsed.values.contains(lk)) {
                ctx.state[lk] = parsed.values.at(lk);
            }
        }
        const bool anyEnabled =
            ctx.state.value("geometry.lens.distortion", false) ||
            ctx.state.value("geometry.lens.tca", false) ||
            ctx.state.value("geometry.lens.vignetting", false);
        if (anyEnabled &&
            ctx.state.value("geometry.lens.profile_id", Json(nullptr)) == "__rawlab_manual_selection_required__") {
            throw TransferError(TransferErrorReason::Unrepresentable, "geometry.lens.profile_id");
        }
        if (anyEnabled && !ctx.lensValid) {
            throw TransferError(TransferErrorReason::Incompatible, "target lens calibration unavailable");
        }
    }
}

Json buildSdrTransferResult(SdrPrepareState& ctx, const TransferPayload& parsed, const Json& targetDoc) {
    const bool changed = !detail::jsonNumbersEqual(ctx.state, ctx.initialState) || !(ctx.resultRecipe == ctx.targetRecipe);
    bool masksChanged = false;
    bool healChanged = false;
    Json initialLocalMasks = {{"layers", Json::array()}};
    Json initialSpotHeal = {{"items", Json::array()}};
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        if (seed.localMasks.has_value()) initialLocalMasks = *seed.localMasks;
        if (seed.spotHeal.has_value()) initialSpotHeal = *seed.spotHeal;
    }
    if (targetDoc.contains("local_masks") && !targetDoc.at("local_masks").is_null()) {
        initialLocalMasks = detail::validateAndCanonicalizeV22Section(targetDoc.at("local_masks"), true);
    }
    if (targetDoc.contains("spot_heal") && !targetDoc.at("spot_heal").is_null()) {
        initialSpotHeal = detail::validateAndCanonicalizeV22Section(targetDoc.at("spot_heal"), false);
    }
    if (parsed.localMasks.has_value()) {
        masksChanged = !detail::jsonNumbersEqual(*parsed.localMasks, initialLocalMasks);
    }
    if (parsed.spotHeal.has_value()) {
        healChanged = !detail::jsonNumbersEqual(*parsed.spotHeal, initialSpotHeal);
    }
    const bool anyChanged = changed || masksChanged || healChanged;
    Json resultValues = Json::object();
    for (const auto& [k, _] : parsed.values.items()) {
        if (ctx.state.contains(k)) resultValues[k] = ctx.state.at(k);
    }
    if (ctx.curveBlockReplaced) {
        for (const char* ck : detail::kToneCurveTransferFields) {
            if (ctx.state.contains(ck)) resultValues[ck] = ctx.state.at(ck);
        }
    }
    Json effective = Json::object();
    const auto afterEff = computeSdrEffectiveScalars(ctx.state, ctx.resultRecipe);
    for (const auto& [k, _] : parsed.values.items()) {
        auto it = afterEff.find(k);
        if (it != afterEff.end()) effective[k] = it->second;
    }
    if (ctx.curveBlockReplaced) {
        auto it = afterEff.find("light.s_curve");
        if (it != afterEff.end()) effective["light.s_curve"] = it->second;
    }

    Json out = {
        {"status", anyChanged ? "applied" : "unchanged"},
        {"values", std::move(resultValues)},
        {"state", std::move(ctx.state)},
        {"effective", std::move(effective)},
        {"notices", std::move(ctx.notices)},
    };
    if (ctx.resultRecipe.has_value() && ctx.resultRecipe->stacksBase()) {
        out["recipe"] = detail::serializeRecipeContextToJson(*ctx.resultRecipe);
    }
    if (parsed.localMasks.has_value()) {
        out["local_masks"] = *parsed.localMasks;
    }
    if (parsed.spotHeal.has_value()) {
        out["spot_heal"] = *parsed.spotHeal;
    }
    return out;
}

}

Json legacyPayloadFromHdr(const TransferPayload& payload) {
    payload.validate();
    if (!payload.source.isHdr()) return payload.toJson();
    for (const auto& [k, _] : payload.values.items()) {
        if (isHdrRelativeField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.relative_white_balance");
        if (detail::isHdrToneField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.tone");
        if (detail::isHdrColorField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.color");
        if (detail::isHdrRenditionField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.rendition");
        if (detail::isHdrEffectsField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.effects");
        if (detail::isHdrDetailField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.detail");
        if (k == "hdr.look" || k == "hdr.camera_development") throw TransferError(TransferErrorReason::Incompatible, k);
    }
    TransferPayload legacy{1, 1, {payload.source.identifier, false, payload.source.processingVersion}, payload.values};
    legacy.validate();
    return legacy.toJson();
}

Json prepareHdrTransferJson(const Json& payloadDoc, const Json& targetDoc, bool cameraRaw) {
    const TransferPayload payload = TransferPayload::parseAndValidate(payloadDoc);
    if (payload.localMasks.has_value() || payload.spotHeal.has_value()) {
        throw TransferError(TransferErrorReason::Incompatible,
            payload.localMasks.has_value() ? "local_masks" : "spot_heal");
    }
    const int targetHdrVer = targetDoc.value("hdr_processing_version", 10);
    if (targetHdrVer < 1 || targetHdrVer > 10) {
        throw TransferError(TransferErrorReason::UnsupportedVersion, "Invalid target hdr_processing_version");
    }

    auto allowed = store::hdrSupportedFields(targetHdrVer);
    if (!cameraRaw) allowed.erase("hdr.camera_development");

    for (const auto& [k, _] : payload.values.items()) {
        if (allowed.count(k) == 0) {
            throw TransferError(TransferErrorReason::Incompatible, k);
        }
        if (!payload.source.isHdr()) {
            if (detail::isHdrToneField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.tone");
            if (detail::isHdrColorField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.color");
            if (detail::isHdrEffectsField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.effects");
            if (detail::isHdrDetailField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.detail");
        }
    }

    if (targetDoc.contains("available_looks") && targetDoc.at("available_looks").is_array() &&
        payload.values.contains("hdr.look") && payload.values.at("hdr.look").is_object()) {
        std::unordered_set<std::string> avail;
        for (const auto& item : targetDoc.at("available_looks")) {
            if (item.is_string()) avail.insert(item.get<std::string>());
        }
        const auto& hl = payload.values.at("hdr.look");
        const std::string sha = hl.value("sha256", std::string(""));
        const std::string name = hl.value("name", std::string(""));
        const bool found = (!sha.empty() && (avail.count(sha) || avail.count("custom:" + sha) || avail.count("builtin:" + sha))) ||
                           (!name.empty() && avail.count(name));
        if (!found) {
            throw TransferError(TransferErrorReason::MissingLook, sha.empty() ? name : sha);
        }
    }

    Json state = detail::defaultHdrNeutralValues(targetHdrVer, cameraRaw);
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        for (const auto& [k, v] : seed.values.items()) {
            state[k] = v;
        }
    }
    if (targetDoc.contains("values") && targetDoc.at("values").is_object()) {
        for (const auto& [k, v] : targetDoc.at("values").items()) {
            state[k] = v;
        }
    }

    const Json initialState = state;
    const double recipeScale = payload.source.recipe.has_value() ? payload.source.recipe->strength : 1.0;

    for (const auto& [k, val] : payload.values.items()) {
        if (detail::isHdrCommonField(k) && k != "hdr.relative_temperature" && k != "hdr.relative_tint") {
            double num = val.get<double>();
            if (payload.source.recipe.has_value() && recipeScale != 1.0 &&
                !(payload.source.recipe->stacksBase() && detail::isBaseOverlayScalar(k))) {
                num = (k == "light.contrast" || k == "color.saturation")
                    ? 1.0 + (num - 1.0) * recipeScale
                    : num * recipeScale;
            }
            if (!state.contains(k) || !detail::jsonNumbersEqual(state.at(k), Json(num))) {
                state[k] = num;
            }
        } else {
            state[k] = val;
        }
    }

    if (!detail::isValidGeometryCrop(state)) {
        throw TransferError(TransferErrorReason::Incompatible, "hdr.parameters");
    }

    const bool changed = !detail::jsonNumbersEqual(state, initialState);
    Json resultValues = Json::object();
    for (const auto& [k, _] : payload.values.items()) {
        if (state.contains(k)) resultValues[k] = state.at(k);
    }

    return {
        {"status", changed ? "applied" : "unchanged"},
        {"values", std::move(resultValues)},
        {"state", std::move(state)},
        {"effective", Json::object()},
        {"notices", Json::array()},
    };
}

Json prepareTransferJson(const Json& payloadDoc, const Json& targetDoc) {
    if (!targetDoc.is_object() || !targetDoc.contains("kind")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "target.kind is required");
    }
    if (targetDoc.value("has_uncommitted_draft", false)) {
        throw TransferError(TransferErrorReason::DraftRequiresPreflight, "Target has uncommitted draft");
    }

    const TransferPayload parsed = TransferPayload::parseAndValidate(payloadDoc);
    const TargetKind targetKind = detail::parseTargetKind(targetDoc.at("kind").get<std::string>());
    const TargetPlatform platform = detail::parsePlatform(targetDoc.value("platform", std::string("canonical")));
    const TargetCapabilities caps = resolveTargetCapabilities(targetDoc, platform);

    const bool cameraRaw = targetDoc.value("camera_raw", false);
    if (targetKind == TargetKind::Hdr) {
        return prepareHdrTransferJson(payloadDoc, targetDoc, cameraRaw);
    }

    if (parsed.source.isHdr()) {
        const Json legacyDoc = legacyPayloadFromHdr(parsed);
        return prepareTransferJson(legacyDoc, targetDoc);
    }

    const bool targetIsRaw = (targetKind == TargetKind::SdrRaw);
    SdrPrepareState ctx = initSdrPrepareState(targetDoc, parsed, caps, targetIsRaw);
    const auto beforeEff = computeSdrEffectiveScalars(ctx.state, ctx.targetRecipe);

    applySdrLookReference(ctx, parsed);
    applySdrScaledScalars(ctx, parsed, beforeEff);

    if (parsed.values.contains("light.exposure_mode")) {
        if (parsed.source.isRaw || !targetIsRaw) {
            const std::string mode = parsed.values.at("light.exposure_mode").get<std::string>();
            if (!targetIsRaw) {
                ctx.state["light.exposure_mode"] = std::string("sensor");
            } else if (mode == "preview" || mode == "preview_display") {
                const std::string cur = ctx.state.value("light.exposure_mode", std::string("preview_display"));
                if (cur != "preview" && cur != "preview_display") {
                    ctx.state["light.exposure_mode"] = std::string("preview_display");
                }
            } else {
                ctx.state["light.exposure_mode"] = mode;
            }
        }
    }

    applySdrWhiteBalance(ctx, parsed);
    applySdrRefinementObjects(ctx, parsed);
    applySdrDirectAndDenoiseFields(ctx, parsed, caps);
    detail::canonicalizePreparedCurveState(ctx.state, ctx.curveBlockTouched, ctx.resolvedCurveAlgo);
    applySdrLensFields(ctx, parsed, caps);

    return buildSdrTransferResult(ctx, parsed, targetDoc);
}

}
