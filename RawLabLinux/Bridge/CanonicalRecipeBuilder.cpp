#include "CatalogModels.h"
#include "Recipes/MasterRecipeHelpers.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

double clampFinite(double v, double lo, double hi, double fallback) {
    if (!std::isfinite(v)) return fallback;
    return std::clamp(v, lo, hi);
}

QString readStr(const QJsonObject& obj, const QString& key, const QString& def) {
    const QJsonValue v = obj.value(key);
    return v.isString() ? v.toString() : def;
}

QJsonValue scaleViaCoreRefinement(const char* fieldId, const QJsonValue& value, double strength) {
    if (std::abs(strength - 1.0) <= 1e-9) {
        return value;
    }
    QByteArray serialized;
    if (value.isObject()) {
        serialized = QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact);
    } else if (value.isArray()) {
        serialized = QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact);
    } else {
        return value;
    }

    sony2fuji_blob outBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_refinement_scale_json(
        fieldId,
        serialized.constData(),
        strength,
        &outBlob,
        &errBlob
    );
    sony2fuji_release_blob(&errBlob);
    if (st != SONY2FUJI_STATUS_OK || outBlob.data == nullptr || outBlob.size_bytes == 0u) {
        sony2fuji_release_blob(&outBlob);
        return value;
    }
    const QByteArray bytes(static_cast<const char*>(outBlob.data), static_cast<qsizetype>(outBlob.size_bytes));
    sony2fuji_release_blob(&outBlob);
    const QJsonDocument parsed = QJsonDocument::fromJson(bytes);
    if (parsed.isObject()) return parsed.object();
    if (parsed.isArray()) return parsed.array();
    return value;
}

QJsonObject buildWheelPayload(const QJsonObject& src, const char* fieldId, double scale) {
    QJsonObject wheel;
    wheel.insert(QStringLiteral("hue"), src.value(QStringLiteral("hue")).toDouble(0.0));
    wheel.insert(QStringLiteral("saturation"), src.value(QStringLiteral("saturation")).toDouble(0.0));
    wheel.insert(QStringLiteral("luminance"), src.value(QStringLiteral("luminance")).toDouble(0.0));
    const QJsonValue scaledVal = scaleViaCoreRefinement(fieldId, wheel, scale);
    QJsonObject out = scaledVal.isObject() ? scaledVal.toObject() : wheel;
    if (std::abs(out.value(QStringLiteral("luminance")).toDouble(0.0)) <= 1e-9) {
        out.remove(QStringLiteral("luminance"));
    }
    return out;
}

QJsonObject buildSelectiveColorPayload(const QJsonObject& src, double scale) {
    static const QStringList kBands = {
        QStringLiteral("reds"), QStringLiteral("yellows"), QStringLiteral("greens"),
        QStringLiteral("cyans"), QStringLiteral("blues"), QStringLiteral("magentas"),
        QStringLiteral("whites"), QStringLiteral("neutrals"), QStringLiteral("blacks")
    };
    QJsonObject fullBands;
    const QJsonObject srcBands = src.value(QStringLiteral("bands")).toObject();
    for (const QString& bandName : kBands) {
        const QJsonObject sb = srcBands.value(bandName).toObject();
        QJsonObject b;
        b.insert(QStringLiteral("cyan"), sb.value(QStringLiteral("cyan")).toDouble(0.0));
        b.insert(QStringLiteral("magenta"), sb.value(QStringLiteral("magenta")).toDouble(0.0));
        b.insert(QStringLiteral("yellow"), sb.value(QStringLiteral("yellow")).toDouble(0.0));
        b.insert(QStringLiteral("black"), sb.value(QStringLiteral("black")).toDouble(0.0));
        fullBands.insert(bandName, b);
    }
    QJsonObject sc;
    sc.insert(QStringLiteral("method"), readStr(src, QStringLiteral("method"), QStringLiteral("relative")));
    sc.insert(QStringLiteral("bands"), fullBands);
    const QJsonValue scaled = scaleViaCoreRefinement("color.selective_color", sc, scale);
    return scaled.isObject() ? scaled.toObject() : sc;
}

QJsonObject buildCurvePayloadFromState(const ToneCurveState& rawCurve, double scale, bool& outHasCustomCurve) {
    const ToneCurveState tc = rawCurve.normalized();
    outHasCustomCurve = (tc.master.mode == ToneCurveMode::Custom);

    QJsonObject input = tc.master.toJson();
    if (!tc.areChannelsDefault()) {
        QJsonObject channels;
        channels.insert(QStringLiteral("red"), tc.red.toJson());
        channels.insert(QStringLiteral("green"), tc.green.toJson());
        channels.insert(QStringLiteral("blue"), tc.blue.toJson());
        input.insert(QStringLiteral("channels"), channels);
    }

    QJsonObject curveObj = input;
    if (outHasCustomCurve || !tc.areChannelsDefault()) {
        const QJsonValue scaledVal = scaleViaCoreRefinement("light.curve", input, scale);
        if (scaledVal.isObject()) {
            curveObj = scaledVal.toObject();
        }
    }
    if (tc.applyToLuminosity) {
        curveObj.insert(QStringLiteral("apply_to_luminosity"), true);
    }
    if (!tc.parametric.isDefault()) {
        const QJsonValue scaledParam = scaleViaCoreRefinement(
            "light.curve.parametric",
            tc.parametric.toJson(),
            scale
        );
        curveObj.insert(
            QStringLiteral("parametric"),
            scaledParam.isObject() ? scaledParam.toObject() : tc.parametric.toJson()
        );
    }
    return curveObj;
}

QJsonObject buildGradingPayloadFromState(const ColorGradingState& rawGrading, double scale) {
    const ColorGradingState g = rawGrading.normalized();
    QJsonObject grading;
    grading.insert(QStringLiteral("shadows"), buildWheelPayload(g.shadows.toJson(true), "color.grading.shadows", scale));
    grading.insert(QStringLiteral("midtones"), buildWheelPayload(g.midtones.toJson(true), "color.grading.midtones", scale));
    grading.insert(QStringLiteral("highlights"), buildWheelPayload(g.highlights.toJson(true), "color.grading.highlights", scale));
    if (!g.global.isDefault()) {
        grading.insert(QStringLiteral("global"), buildWheelPayload(g.global.toJson(true), "color.grading.global", scale));
    }
    if (std::abs(g.blending - ColorGradingState::kDefaultBlending) > 1e-5f) {
        grading.insert(QStringLiteral("blending"), static_cast<double>(g.blending));
    }
    if (std::abs(g.balance - ColorGradingState::kDefaultBalance) > 1e-5f) {
        grading.insert(QStringLiteral("balance"), static_cast<double>(g.balance));
    }
    return grading;
}

QJsonObject buildHslPayloadFromState(const HslState& rawHsl, double scale) {
    const HslState h = rawHsl.normalized();
    auto scaleArr = [scale](const std::array<float, 8>& src) {
        QJsonArray out;
        for (float v : src) {
            out.append(clampFinite(static_cast<double>(v) * scale, -100.0, 100.0, 0.0));
        }
        return out;
    };
    QJsonObject hsl;
    hsl.insert(QStringLiteral("hue"), scaleArr(h.hue));
    hsl.insert(QStringLiteral("saturation"), scaleArr(h.saturation));
    hsl.insert(QStringLiteral("lightness"), scaleArr(h.lightness));
    return hsl;
}

QJsonObject buildEffectsPayload(
    const EffectsState& userFxRaw,
    const MasterRecipeInfo* recipe,
    int effectiveRecipeVer,
    double scale
) {
    const EffectsState u = userFxRaw.normalized();
    const bool hasRecipe = (recipe != nullptr && !recipe->rawRecipe.isEmpty());
    const double refScale = (hasRecipe && effectiveRecipeVer >= 4) ? scale : 1.0;
    const double v5Scale = (hasRecipe && effectiveRecipeVer >= 5) ? scale : 1.0;

    const double clarityPct = static_cast<double>(u.clarity);
    const double dehazePct = static_cast<double>(u.dehaze);
    const double texturePct = static_cast<double>(u.texture);
    const double grainAmt = static_cast<double>(u.grainAmount);
    const double grainSize = static_cast<double>(u.grainSize);
    const double grainRough = static_cast<double>(u.grainRoughness);
    const QString gtc = EffectsState::grainToneCurveWireValue(u.grainToneCurve);
    const QString gfp = EffectsState::grainFormatPresetWireValue(u.grainFormatPreset);
    const double halAmt = static_cast<double>(u.halationAmount) * v5Scale;
    const double halThresh = static_cast<double>(u.halationThreshold);
    const double halRadius = static_cast<double>(u.halationRadius);
    const double halHue = static_cast<double>(u.halationHue);
    const double bloomAmt = static_cast<double>(u.bloomAmount) * v5Scale;
    const double bloomThresh = static_cast<double>(u.bloomThreshold);
    const double bloomRadius = static_cast<double>(u.bloomRadius);

    QJsonObject fx;
    fx.insert(QStringLiteral("vignette_amount"), static_cast<double>(u.vignetteAmount));
    fx.insert(QStringLiteral("vignette_midpoint"), static_cast<double>(u.vignetteMidpoint));
    fx.insert(QStringLiteral("vignette_roundness"), static_cast<double>(u.vignetteRoundness));
    fx.insert(QStringLiteral("vignette_feather"), static_cast<double>(u.vignetteFeather));
    fx.insert(QStringLiteral("vignette_highlights"), static_cast<double>(u.vignetteHighlights));
    fx.insert(QStringLiteral("grain_amount"), clampFinite(grainAmt * v5Scale, 0.0, 100.0, 0.0));
    fx.insert(QStringLiteral("grain_size"), clampFinite(grainSize, 0.0, 100.0, 25.0));
    fx.insert(QStringLiteral("grain_roughness"), clampFinite(grainRough, 0.0, 100.0, 50.0));
    fx.insert(QStringLiteral("clarity"), clampFinite(clarityPct * refScale / 100.0, -1.0, 1.0, 0.0));
    fx.insert(QStringLiteral("dehaze"), clampFinite(dehazePct * refScale / 100.0, -1.0, 1.0, 0.0));
    const double textureWire = clampFinite(texturePct * v5Scale / 100.0, -1.0, 1.0, 0.0);
    if (std::abs(textureWire) > 1e-9) fx.insert(QStringLiteral("texture"), textureWire);
    if (gtc != QStringLiteral("legacy")) fx.insert(QStringLiteral("grain_tone_curve"), gtc);
    if (gfp != QStringLiteral("custom")) fx.insert(QStringLiteral("grain_format_preset"), gfp);

    const bool hasHalation = !u.isHalationDefault();
    if (hasHalation) {
        QJsonObject hal;
        hal.insert(QStringLiteral("amount"), clampFinite(halAmt, 0.0, 100.0, 0.0));
        hal.insert(QStringLiteral("threshold"), clampFinite(halThresh, 0.0, 100.0, 75.0));
        hal.insert(QStringLiteral("radius"), clampFinite(halRadius, 0.0, 100.0, 35.0));
        hal.insert(QStringLiteral("hue"), clampFinite(halHue, -100.0, 100.0, 0.0));
        fx.insert(QStringLiteral("halation"), hal);
    }
    const bool hasBloom = !u.isBloomDefault();
    if (hasBloom) {
        QJsonObject bl;
        bl.insert(QStringLiteral("amount"), clampFinite(bloomAmt, 0.0, 100.0, 0.0));
        bl.insert(QStringLiteral("threshold"), clampFinite(bloomThresh, 0.0, 100.0, 70.0));
        bl.insert(QStringLiteral("radius"), clampFinite(bloomRadius, 0.0, 100.0, 40.0));
        fx.insert(QStringLiteral("bloom"), bl);
    }
    return fx;
}

QJsonObject buildExportOutputPayload(const ExportOptions& exportOpts) {
    QJsonObject output;
    if (!exportOpts.outputPath.isEmpty()) {
        output.insert(QStringLiteral("path"), exportOpts.outputPath);
    }
    output.insert(
        QStringLiteral("format"),
        exportOpts.format == ExportOptions::Format::Tiff16 ? QStringLiteral("tiff") : QStringLiteral("jpeg")
    );
    switch (static_cast<sony2fuji_output_sharpening>(exportOpts.outputSharpening)) {
        case SONY2FUJI_OUTPUT_SHARPENING_LOW:
            output.insert(QStringLiteral("output_sharpening"), QStringLiteral("low"));
            break;
        case SONY2FUJI_OUTPUT_SHARPENING_STANDARD:
            output.insert(QStringLiteral("output_sharpening"), QStringLiteral("standard"));
            break;
        case SONY2FUJI_OUTPUT_SHARPENING_HIGH:
            output.insert(QStringLiteral("output_sharpening"), QStringLiteral("high"));
            break;
        default:
            break;
    }
    if (exportOpts.format == ExportOptions::Format::Tiff16) {
        output.insert(
            QStringLiteral("tiff_compression"),
            static_cast<sony2fuji_tiff_compression>(exportOpts.tiffCompression) == SONY2FUJI_TIFF_COMPRESSION_LZW
                ? QStringLiteral("lzw")
                : QStringLiteral("deflate")
        );
    } else {
        output.insert(QStringLiteral("jpeg_quality"), static_cast<int>(std::clamp(exportOpts.jpegQuality, 1u, 100u)));
    }
    if (exportOpts.longEdge > 0u) {
        QJsonObject sizeObj;
        sizeObj.insert(QStringLiteral("mode"), QStringLiteral("limit_long_edge"));
        sizeObj.insert(QStringLiteral("long_edge"), static_cast<int>(std::clamp(exportOpts.longEdge, 1u, 65500u)));
        output.insert(QStringLiteral("size"), sizeObj);
    }
    switch (static_cast<sony2fuji_export_color_space>(exportOpts.colorSpace)) {
        case SONY2FUJI_EXPORT_COLOR_DISPLAY_P3:
            output.insert(QStringLiteral("color_space"), QStringLiteral("display_p3"));
            break;
        case SONY2FUJI_EXPORT_COLOR_ADOBE_RGB:
            output.insert(QStringLiteral("color_space"), QStringLiteral("adobe_rgb"));
            break;
        case SONY2FUJI_EXPORT_COLOR_PROPHOTO_RGB:
            output.insert(QStringLiteral("color_space"), QStringLiteral("prophoto_rgb"));
            break;
        default:
            break;
    }
    return output;
}

void populateRecipeRefinements(
    const MasterRecipeInfo& recipe,
    bool hasV5Recipe,
    double scale,
    QJsonObject& color,
    QJsonObject& edits
) {
    if (hasV5Recipe && recipe.rawRecipe.value(QStringLiteral("calibration")).isObject()) {
        const QJsonObject c = recipe.rawRecipe.value(QStringLiteral("calibration")).toObject();
        QJsonObject cal;
        cal.insert(QStringLiteral("shadow_tint"), clampFinite(c.value(QStringLiteral("shadowTint")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("red_hue"), clampFinite(c.value(QStringLiteral("redHue")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("red_saturation"), clampFinite(c.value(QStringLiteral("redSaturation")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("green_hue"), clampFinite(c.value(QStringLiteral("greenHue")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("green_saturation"), clampFinite(c.value(QStringLiteral("greenSaturation")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("blue_hue"), clampFinite(c.value(QStringLiteral("blueHue")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        cal.insert(QStringLiteral("blue_saturation"), clampFinite(c.value(QStringLiteral("blueSaturation")).toDouble(0.0) * scale, -100.0, 100.0, 0.0));
        color.insert(QStringLiteral("calibration"), cal);
    }
    if (hasV5Recipe && recipe.rawRecipe.value(QStringLiteral("selectiveColor")).isObject()) {
        color.insert(
            QStringLiteral("selective_color"),
            buildSelectiveColorPayload(recipe.rawRecipe.value(QStringLiteral("selectiveColor")).toObject(), scale)
        );
    }
    (void)edits;
}

void populateWhiteBalancePayload(
    const SdrDevelopParams& p,
    const MasterRecipeInfo* recipe,
    const std::optional<RecipeOverlayState>& overlay,
    bool isRaster,
    bool rasterRelativeActive,
    double scale,
    QJsonObject& whiteBalance,
    QJsonObject& masterRecipeObj
) {
    const bool customWb = (p.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE));
    if (overlay.has_value()) {
        if (isRaster) {
            if (rasterRelativeActive) {
                whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("relative"));
                whiteBalance.insert(QStringLiteral("relative_temperature"), clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0));
                whiteBalance.insert(QStringLiteral("relative_tint"), clampFinite(p.wbTint, -150.0, 150.0, 0.0));
            } else {
                whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("none"));
            }
        } else if (customWb) {
            whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("temperature"));
            whiteBalance.insert(QStringLiteral("temperature_kelvin"), clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0));
            whiteBalance.insert(QStringLiteral("tint"), clampFinite(p.wbTint, -150.0, 150.0, 0.0));
        } else {
            whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("camera"));
        }
        masterRecipeObj.insert(QStringLiteral("active"), true);
        masterRecipeObj.insert(QStringLiteral("strength"), scale);
        masterRecipeObj.insert(QStringLiteral("custom_wb"), !isRaster && customWb);
        masterRecipeObj.insert(QStringLiteral("temperature_kelvin"),
                               (!isRaster && customWb) ? clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0) : 6500.0);
        masterRecipeObj.insert(QStringLiteral("tint"),
                               (!isRaster && customWb) ? clampFinite(p.wbTint, -150.0, 150.0, 0.0) : 0.0);
        masterRecipeObj.insert(QStringLiteral("uncalibrated_fallback"), QStringLiteral("camera"));
        masterRecipeObj.insert(QStringLiteral("stacks_base"), true);
        masterRecipeObj.insert(QStringLiteral("exposure_delta_ev"), clampFinite(overlay->exposure, -5.0, 5.0, 0.0));
        masterRecipeObj.insert(QStringLiteral("highlights_delta"), clampFinite(overlay->highlights, -1.0, 1.0, 0.0));
        masterRecipeObj.insert(QStringLiteral("shadows_delta"), clampFinite(overlay->shadows, -1.0, 1.0, 0.0));
        masterRecipeObj.insert(QStringLiteral("tint_delta"), clampFinite(overlay->tint, -150.0, 150.0, 0.0));
        return;
    }
    if (isRaster) {
        if (rasterRelativeActive) {
            whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("relative"));
            whiteBalance.insert(QStringLiteral("relative_temperature"), clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0));
            whiteBalance.insert(QStringLiteral("relative_tint"), clampFinite(p.wbTint, -150.0, 150.0, 0.0));
        } else {
            whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("none"));
        }
    } else if (recipe != nullptr) {
        whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("camera"));
        masterRecipeObj.insert(QStringLiteral("active"), true);
        masterRecipeObj.insert(QStringLiteral("strength"), scale);
        masterRecipeObj.insert(QStringLiteral("custom_wb"), customWb);
        masterRecipeObj.insert(QStringLiteral("temperature_kelvin"), customWb ? clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0) : 6500.0);
        masterRecipeObj.insert(QStringLiteral("tint"), (!customWb && (scale == 0.0 || p.wbTint == 0.0f)) ? 0.0 : clampFinite(p.wbTint, -150.0, 150.0, 0.0));
        masterRecipeObj.insert(QStringLiteral("uncalibrated_fallback"), QStringLiteral("error"));
    } else if (customWb) {
        whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("temperature"));
        whiteBalance.insert(QStringLiteral("temperature_kelvin"), clampFinite(p.wbTempKelvin, 2000.0, 50000.0, 6500.0));
        whiteBalance.insert(QStringLiteral("tint"), clampFinite(p.wbTint, -150.0, 150.0, 0.0));
    } else {
        whiteBalance.insert(QStringLiteral("mode"), QStringLiteral("camera"));
    }
}

void appendDetailDenoiseAndEffects(
    const SdrDevelopParams& p,
    const MasterRecipeInfo* recipe,
    int effectiveRecipeVer,
    double scale,
    bool isRaster,
    bool hasCsV27,
    const CaptureSharpeningSettings& effCs,
    bool forSession,
    QJsonObject& edits
) {
    const SharpenV2State sv2 = p.sharpenV2.normalized();
    QJsonObject detail;
    detail.insert(QStringLiteral("sharpening"), clampFinite(p.sharpening, 0.0, 2.0, 0.0));
    if (!sv2.isDefault()) {
        detail.insert(QStringLiteral("luminance_v2"), sv2.luminanceV2);
        detail.insert(QStringLiteral("sharpening_radius"), static_cast<double>(sv2.radius));
        detail.insert(QStringLiteral("sharpening_detail"), static_cast<double>(sv2.detail));
        detail.insert(QStringLiteral("sharpening_masking"), static_cast<double>(sv2.masking));
    }
    edits.insert(QStringLiteral("detail"), detail);

    const WaveletDenoiseState wav = p.waveletDenoise.normalized();
    QJsonObject wavObj;
    wavObj.insert(QStringLiteral("enabled"), wav.enabled);
    wavObj.insert(QStringLiteral("luma"), static_cast<double>(wav.luma));
    wavObj.insert(QStringLiteral("chroma"), static_cast<double>(wav.chroma));
    wavObj.insert(QStringLiteral("coarse"), static_cast<double>(wav.coarse));
    QJsonObject denoise;
    denoise.insert(QStringLiteral("raw_level"), isRaster ? 0 : std::clamp(p.rawNoiseReduction, 0, 2));
    denoise.insert(QStringLiteral("chroma_mode"), std::clamp(p.chromaDenoise, 0, 2));
    denoise.insert(QStringLiteral("wavelet"), wavObj);
    if (forSession) {
        // 核心对缺省的强度沿用会话里的旧值，所以没启用 AI 时也要写出 1.0。
        denoise.insert(QStringLiteral("ai_denoise_blend"), isRaster ? 1.0 : static_cast<double>(p.aiDenoiseBlend()));
        denoise.insert(QStringLiteral("ai_denoise_mode"),
                       p.aiDenoiseQuality ? QStringLiteral("quality") : QStringLiteral("fast"));
    }
    edits.insert(QStringLiteral("denoise"), denoise);

    if (!p.effects.isDefault()) {
        edits.insert(QStringLiteral("effects"), buildEffectsPayload(p.effects, recipe, effectiveRecipeVer, scale));
    }
    if (hasCsV27) {
        edits.insert(QStringLiteral("capture_sharpening"), effCs.toCanonicalJson());
    }
}

void appendToneColorAndGeometry(
    const SdrDevelopParams& p,
    const MasterRecipeInfo* recipe,
    bool isRaster,
    bool hasCustomCurve,
    bool hasV5Recipe,
    bool hasOverlay,
    double scale,
    double refScale,
    double hslScale,
    const QJsonObject& curveObj,
    const LensCorrectionState& effLens,
    QJsonObject& edits
) {
    const double baseToneScale = hasOverlay ? 1.0 : scale;
    QJsonObject tone;
    tone.insert(QStringLiteral("contrast"), clampFinite(1.0 + static_cast<double>(p.contrast) * scale, 0.0, 2.0, 1.0));
    tone.insert(QStringLiteral("saturation"), clampFinite(1.0 + static_cast<double>(p.saturation) * scale, 0.0, 2.0, 1.0));
    tone.insert(QStringLiteral("highlights"), clampFinite(-static_cast<double>(p.highlights) * baseToneScale, -1.0, 1.0, 0.0));
    tone.insert(QStringLiteral("shadows"), clampFinite(static_cast<double>(p.shadows) * baseToneScale, -1.0, 1.0, 0.0));
    tone.insert(QStringLiteral("s_curve"), hasCustomCurve ? 0.0 : clampFinite(static_cast<double>(p.sCurve) * refScale, -1.0, 1.0, 0.0));
    tone.insert(QStringLiteral("black_point"), clampFinite(static_cast<double>(p.blackPoint) * refScale, -1.0, 1.0, 0.0));
    tone.insert(QStringLiteral("white_point"), clampFinite(static_cast<double>(p.whitePoint) * refScale, -1.0, 1.0, 0.0));
    tone.insert(QStringLiteral("curve"), curveObj);
    edits.insert(QStringLiteral("tone"), tone);

    if (!p.colorGrading.isDefault()) {
        edits.insert(QStringLiteral("color_grading"), buildGradingPayloadFromState(p.colorGrading, refScale));
    }
    if (!p.hsl.isDefault()) {
        edits.insert(QStringLiteral("hsl"), buildHslPayloadFromState(p.hsl, hslScale));
    }
    QJsonObject color;
    color.insert(QStringLiteral("vibrance"), clampFinite(static_cast<double>(p.vibrance) * refScale, -1.0, 1.0, 0.0));
    if (recipe != nullptr) {
        populateRecipeRefinements(*recipe, hasV5Recipe, scale, color, edits);
    }
    edits.insert(QStringLiteral("color"), color);
    if (!p.geometry.isDefault()) {
        edits.insert(QStringLiteral("geometry"), p.geometry.toCanonicalRecipeJson());
    }
    if (!effLens.isDefault()) {
        edits.insert(QStringLiteral("lens_correction"), effLens.toCanonicalRecipeJson(isRaster));
    }
    if (!p.localMasks.isDefault()) {
        edits.insert(QStringLiteral("local_masks"), p.localMasks.toJson());
    }
    if (!p.spotHeal.isDefault()) {
        edits.insert(QStringLiteral("spot_heal"), p.spotHeal.toJson());
    }
}

void appendAnalogEditsPayload(
    const DarkroomState& state,
    bool scaleRecipeAnalog,
    double scale,
    QJsonObject& edits
) {
    if (state.opticalDiffusion.enabled) {
        const AnalogDiffusionState diffWire = scaleRecipeAnalog
            ? scaleAnalogDiffusionForRecipe(state.opticalDiffusion, scale)
            : state.opticalDiffusion;
        edits.insert(QStringLiteral("optical_diffusion"), diffWire.toJson(false));
    }
    if (state.filmEmulsion.enabled) {
        const AnalogFilmState filmWire = scaleRecipeAnalog
            ? scaleAnalogFilmForRecipe(state.filmEmulsion, scale)
            : state.filmEmulsion;
        edits.insert(QStringLiteral("film_emulsion"), filmWire.toJson(false));
    }
}

void appendOutputPayload(const SdrDevelopParams& p, const ExportOptions* exportOpts, QJsonObject& root) {
    if (exportOpts != nullptr) {
        root.insert(QStringLiteral("output"), buildExportOutputPayload(*exportOpts));
    } else if (p.exportColorSpace != static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB)) {
        ExportOptions previewOut{};
        previewOut.colorSpace = p.exportColorSpace;
        QJsonObject outObj;
        const QJsonValue csVal = buildExportOutputPayload(previewOut).value(QStringLiteral("color_space"));
        if (csVal.isString()) {
            outObj.insert(QStringLiteral("color_space"), csVal);
            root.insert(QStringLiteral("output"), outObj);
        }
    }
}

std::string buildEditStateJson(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& inputPath,
    const ExportOptions* exportOpts,
    bool forSession
) {
    const SdrDevelopParams& p = state.params;
    const uint32_t procVer = std::clamp(
        p.processingVersion,
        static_cast<uint32_t>(SONY2FUJI_PROCESSING_LEGACY),
        kMaxProcessingVersion
    );
    const bool isRecipe = (state.lookKind == QStringLiteral("recipe")) && !state.lookId.isEmpty();
    const MasterRecipeInfo* recipe = isRecipe ? catalog.findMasterRecipe(state.lookId) : nullptr;
    const bool hasOverlay = state.hasActiveRecipeOverlay();
    const std::optional<RecipeOverlayState> activeOverlay = hasOverlay ? state.recipeOverlay : std::nullopt;
    const double scale = (recipe != nullptr || hasOverlay) ? clampFinite(p.lookStrength, 0.0, 2.0, 1.0) : 1.0;

    const bool isX3f = p.x3fInput || inputPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    const CaptureSharpeningSettings effCs = (!isRaster && !isX3f && supportsRawFrontEndV4(procVer))
        ? CaptureSharpeningSettings::resolveEffective(p.rawDetail, p.captureSharpening)
        : CaptureSharpeningSettings::v4LegacyDefault();
    const bool hasCsV27 = effCs.requiresSchemaV27();
    const bool rawDetailOff = effCs.isLegacyV4SimpleOff();

    const bool hasAnalogDiffusion = state.opticalDiffusion.enabled;
    const bool hasAnalogFilm = state.filmEmulsion.enabled;
    const bool hasNegativeScan = hasAnalogFilm && state.filmEmulsion.usesNegativeScan();
    const bool hasV24Output =
        (exportOpts != nullptr &&
         (exportOpts->format == ExportOptions::Format::Tiff16 ||
          exportOpts->colorSpace != static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB))) ||
        (exportOpts == nullptr && p.exportColorSpace != static_cast<uint32_t>(SONY2FUJI_EXPORT_COLOR_SRGB));
    const bool hasExportSharpening = exportOpts != nullptr &&
        exportOpts->outputSharpening != static_cast<uint32_t>(SONY2FUJI_OUTPUT_SHARPENING_OFF);
    const bool rasterRelativeActive = isRaster && (recipe == nullptr || hasOverlay) &&
        (std::abs(p.wbTempKelvin - 6500.0f) > 1e-3f || std::abs(p.wbTint) > 1e-3f);
    const int effectiveRecipeVer = (state.masterRecipeSettingsVersion > 0)
        ? state.masterRecipeSettingsVersion
        : (recipe != nullptr ? recipe->settingsVersion : 0);
    const double refScale = ((recipe != nullptr || hasOverlay) && effectiveRecipeVer >= 4) ? scale : 1.0;
    const double hslScale = ((recipe != nullptr || hasOverlay) && effectiveRecipeVer >= 3) ? scale : 1.0;
    const bool scaleRecipeAnalog = isRecipe && (hasOverlay || effectiveRecipeVer >= 6);

    bool hasCustomCurve = false;
    const QJsonObject curveObj = buildCurvePayloadFromState(p.toneCurve, refScale, hasCustomCurve);
    const ToneCurveState scaledCurveState = ToneCurveState::fromStoreJson(curveObj);
    const bool hasCurveFreeEndpointX = p.toneCurve.hasFreeEndpointX() || scaledCurveState.hasFreeEndpointX();
    const bool hasCurveOrGradingV2 = p.toneCurve.hasV2Extensions() || scaledCurveState.hasV2Extensions() ||
                                     p.colorGrading.hasV2Extensions();

    const LensCorrectionState effLens = p.lensCorrection.normalized(isRaster);
    const bool hasV5Recipe = recipe != nullptr && effectiveRecipeVer >= 5 && !recipe->rawRecipe.isEmpty();
    const bool hasV14DetailOrEffects = !p.sharpenV2.isDefault() || p.effects.hasV14Extensions() || effLens.hasDefringeSettings();
    const bool hasV12 = rasterRelativeActive || hasExportSharpening || hasCurveOrGradingV2 ||
                        (recipe != nullptr && effectiveRecipeVer >= 4);

    const bool hasLocalTools = !p.localMasks.isDefault() || !p.spotHeal.isDefault();
    const bool isPreviewDisplay = !isRaster &&
        p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
    int schemaVersion = isRaster ? 5 : 7;
    if (isPreviewDisplay) schemaVersion = 29;
    else if (p.localMasks.hasRaster()) schemaVersion = 28;
    else if (hasCsV27) schemaVersion = 27;
    else if (hasNegativeScan) schemaVersion = 26;
    else if (hasV24Output) schemaVersion = 24;
    else if (rawDetailOff) schemaVersion = 23;
    else if (hasLocalTools) schemaVersion = 22;
    else if (hasAnalogDiffusion || hasAnalogFilm) schemaVersion = 21;
    else if (hasV5Recipe || hasV14DetailOrEffects) schemaVersion = 20;
    else if (hasCurveFreeEndpointX) schemaVersion = 18;
    else if (hasV12) schemaVersion = 17;

    QJsonObject root;
    root.insert(QStringLiteral("schema_version"), schemaVersion);
    if (!isRaster) {
        root.insert(
            QStringLiteral("x3f_mode"),
            p.x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL) ? QStringLiteral("normal-v1") : QStringLiteral("legacy")
        );
    }
    if (rawDetailOff) root.insert(QStringLiteral("raw_detail"), QStringLiteral("off"));

    QJsonObject processing;
    processing.insert(QStringLiteral("family"), QStringLiteral("rawlab"));
    processing.insert(QStringLiteral("version"), static_cast<int>(procVer));
    processing.insert(QStringLiteral("quality"), QStringLiteral("standard"));
    root.insert(QStringLiteral("processing"), processing);

    QJsonObject input;
    if (!inputPath.isEmpty()) input.insert(QStringLiteral("path"), inputPath);
    input.insert(QStringLiteral("type"), isRaster ? QStringLiteral("raster") : QStringLiteral("raw"));
    root.insert(QStringLiteral("input"), input);

    const QString expModeStr = isRaster
        ? QStringLiteral("sensor")
        : (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE)
               ? QStringLiteral("scene")
               : (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR)
                      ? QStringLiteral("sensor")
                      : (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW)
                             ? QStringLiteral("preview")
                             : QStringLiteral("preview_display"))));

    QJsonObject exposure;
    exposure.insert(QStringLiteral("mode"), expModeStr);
    exposure.insert(QStringLiteral("ev"),
                    clampFinite(static_cast<double>(p.exposureEv) * (hasOverlay ? 1.0 : scale), -20.0, 20.0, 0.0));
    exposure.insert(QStringLiteral("brightness"), 1.0);

    QJsonObject whiteBalance;
    QJsonObject masterRecipeObj;
    populateWhiteBalancePayload(p, recipe, activeOverlay, isRaster, rasterRelativeActive, scale, whiteBalance, masterRecipeObj);

    QJsonObject look;
    if (!p.lookPath.empty() && recipe == nullptr) {
        look.insert(QStringLiteral("path"), QString::fromStdString(p.lookPath));
        look.insert(QStringLiteral("strength"), clampFinite(p.lookStrength, 0.0, 2.0, 1.0));
    } else {
        look.insert(QStringLiteral("path"), QJsonValue::Null);
        look.insert(QStringLiteral("strength"), 1.0);
    }

    QJsonObject edits;
    edits.insert(QStringLiteral("exposure"), exposure);
    edits.insert(QStringLiteral("white_balance"), whiteBalance);
    edits.insert(QStringLiteral("look"), look);
    appendToneColorAndGeometry(
        p, recipe, isRaster, hasCustomCurve, hasV5Recipe, hasOverlay, scale, refScale, hslScale, curveObj, effLens, edits
    );
    appendDetailDenoiseAndEffects(p, recipe, effectiveRecipeVer, scale, isRaster, hasCsV27, effCs, forSession, edits);
    if (!masterRecipeObj.isEmpty()) edits.insert(QStringLiteral("master_recipe"), masterRecipeObj);
    appendAnalogEditsPayload(state, scaleRecipeAnalog, scale, edits);
    root.insert(QStringLiteral("edits"), edits);
    appendOutputPayload(p, exportOpts, root);
    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

}  // namespace

std::string buildCanonicalEditStateJson(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& inputPath,
    const ExportOptions* exportOpts
) {
    return buildEditStateJson(state, catalog, isRaster, inputPath, exportOpts, false);
}

std::string buildSessionEditStateJson(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& inputPath,
    const ExportOptions* exportOpts
) {
    return buildEditStateJson(state, catalog, isRaster, inputPath, exportOpts, true);
}

}  // namespace rawlab
