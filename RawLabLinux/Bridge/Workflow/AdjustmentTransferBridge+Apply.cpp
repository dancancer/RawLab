#include "AdjustmentTransferBridge.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

QJsonArray buildAvailableLooksArray(const CatalogRepository& catalog) {
    QJsonArray arr;
    for (const auto& look : catalog.bundledLooks()) {
        if (!look.available) continue;
        if (!look.fileName.isEmpty()) {
            arr.append(look.fileName);
            arr.append(QStringLiteral("builtin:") + look.fileName);
        }
        if (!look.id.isEmpty()) {
            arr.append(look.id);
        }
    }
    for (const auto& recipe : catalog.masterRecipes()) {
        arr.append(recipe.id);
        arr.append(QStringLiteral("recipe:") + recipe.id);
        if (!recipe.lutFileName.isEmpty()) {
            arr.append(recipe.lutFileName);
            arr.append(QStringLiteral("builtin:") + recipe.lutFileName);
        }
    }
    return arr;
}

bool hasUnsupportedStandaloneV20Fields(const QJsonObject& payloadObj) {
    const QJsonObject vals = payloadObj.value(QStringLiteral("values")).toObject();
    if (vals.value(QStringLiteral("color.bw.enabled")).toBool(false)) {
        return true;
    }
    if (vals.value(QStringLiteral("color.point_color")).isObject()) {
        const QJsonArray sw = vals.value(QStringLiteral("color.point_color")).toObject()
                                  .value(QStringLiteral("swatches")).toArray();
        if (!sw.isEmpty()) return true;
    }
    const bool hasRecipeCtx = payloadObj.value(QStringLiteral("source")).toObject()
                                  .value(QStringLiteral("recipe")).isObject();
    if (!hasRecipeCtx) {
        static constexpr const char* kCalKeys[7] = {
            "color.calibration.shadow_tint", "color.calibration.red_hue", "color.calibration.red_saturation",
            "color.calibration.green_hue", "color.calibration.green_saturation",
            "color.calibration.blue_hue", "color.calibration.blue_saturation"
        };
        for (const char* k : kCalKeys) {
            const QJsonValue v = vals.value(QString::fromLatin1(k));
            if (v.isDouble() && std::abs(v.toDouble()) > 1e-6) return true;
        }
        if (vals.value(QStringLiteral("color.selective_color")).isObject()) {
            const QJsonObject bands = vals.value(QStringLiteral("color.selective_color")).toObject()
                                          .value(QStringLiteral("bands")).toObject();
            for (auto it = bands.constBegin(); it != bands.constEnd(); ++it) {
                const QJsonObject b = it.value().toObject();
                for (const char* ch : {"cyan", "magenta", "yellow", "black"}) {
                    if (std::abs(b.value(QString::fromLatin1(ch)).toDouble(0.0)) > 1e-6) return true;
                }
            }
        }
    }
    return false;
}

void parseToneCurveFromTransferValue(const QJsonObject& obj, ToneCurveState& outCurve) {
    auto parsePts = [](const QJsonArray& arr) {
        std::vector<ToneCurvePoint> pts;
        for (const QJsonValue& v : arr) {
            if (v.isArray() && v.toArray().size() >= 2) {
                const QJsonArray pair = v.toArray();
                pts.push_back({pair.at(0).toDouble(), pair.at(1).toDouble()});
            } else if (v.isObject()) {
                const QJsonObject po = v.toObject();
                pts.push_back({po.value(QStringLiteral("x")).toDouble(), po.value(QStringLiteral("y")).toDouble()});
            }
        }
        return pts;
    };
    const QString mode = obj.value(QStringLiteral("mode")).toString();
    if (mode == QStringLiteral("custom")) {
        outCurve.master.mode = ToneCurveMode::Custom;
        outCurve.master.points = parsePts(obj.value(QStringLiteral("points")).toArray());
        if (outCurve.master.points.size() < 2u) {
            outCurve.master = ToneCurveShape::identityCustom();
        }
    } else {
        outCurve.master = ToneCurveShape::legacy();
    }
    const QJsonObject chObj = obj.value(QStringLiteral("channels")).toObject();
    auto parseCh = [&](const char* key, ToneCurveShape& dst) {
        if (chObj.value(QString::fromLatin1(key)).isObject()) {
            const QJsonObject co = chObj.value(QString::fromLatin1(key)).toObject();
            if (co.value(QStringLiteral("mode")).toString() == QStringLiteral("custom")) {
                dst.mode = ToneCurveMode::Custom;
                dst.points = parsePts(co.value(QStringLiteral("points")).toArray());
                if (dst.points.size() < 2u) dst = ToneCurveShape::identityCustom();
                return;
            }
        }
        dst = ToneCurveShape::legacy();
    };
    parseCh("red", outCurve.red);
    parseCh("green", outCurve.green);
    parseCh("blue", outCurve.blue);
    outCurve = outCurve.normalized();
}

void applyPreparedColorAndWb(
    const QJsonObject& st,
    bool targetIsRaster,
    const std::optional<std::pair<double, double>>& asShotWb,
    DarkroomState& outState
) {
    auto num = [&](const char* k, double def) {
        const QJsonValue v = st.value(QString::fromLatin1(k));
        return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : def;
    };
    const QString wbMode = st.value(QStringLiteral("color.white_balance.mode")).toString();
    const QJsonValue tempVal = st.value(QStringLiteral("color.white_balance.temperature_kelvin"));
    const QJsonValue tintVal = st.value(QStringLiteral("color.white_balance.tint"));
    if (wbMode == QStringLiteral("temperature")) {
        outState.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
        outState.params.wbTempKelvin = static_cast<float>(std::clamp(tempVal.isDouble() ? tempVal.toDouble() : 6500.0, 2000.0, 50000.0));
        outState.params.wbTint = static_cast<float>(std::clamp(tintVal.isDouble() ? tintVal.toDouble() : 0.0, -150.0, 150.0));
    } else if (wbMode == QStringLiteral("relative")) {
        outState.params.wbMode = 4u;
        outState.params.wbTempKelvin = static_cast<float>(std::clamp(tempVal.isDouble() ? tempVal.toDouble() : 6500.0, 2000.0, 50000.0));
        outState.params.wbTint = static_cast<float>(std::clamp(tintVal.isDouble() ? tintVal.toDouble() : 0.0, -150.0, 150.0));
    } else {
        outState.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_CAMERA);
        if (targetIsRaster) {
            outState.params.wbTempKelvin = 6500.0f;
            outState.params.wbTint = static_cast<float>(std::clamp(tintVal.isDouble() ? tintVal.toDouble() : 0.0, -150.0, 150.0));
        } else {
            if (tempVal.isDouble()) {
                outState.params.wbTempKelvin = static_cast<float>(std::clamp(tempVal.toDouble(), 2000.0, 50000.0));
            } else if (asShotWb.has_value()) {
                outState.params.wbTempKelvin = static_cast<float>(std::clamp(asShotWb->first, 2000.0, 50000.0));
            } else {
                outState.params.wbTempKelvin = 6500.0f;
            }
            if (tintVal.isDouble()) {
                outState.params.wbTint = static_cast<float>(std::clamp(tintVal.toDouble(), -150.0, 150.0));
            } else if (outState.lookKind == QStringLiteral("recipe") && !outState.hasActiveRecipeOverlay()) {
                outState.params.wbTint = 0.0f;
            } else {
                outState.params.wbTint = asShotWb.has_value()
                    ? static_cast<float>(std::clamp(asShotWb->second, -150.0, 150.0))
                    : 0.0f;
            }
        }
    }
    outState.params.vibrance = static_cast<float>(std::clamp(num("color.vibrance", 0.0) / 100.0, -1.0, 1.0));
    outState.params.saturation = static_cast<float>(std::clamp(num("color.saturation", 1.0) - 1.0, -1.0, 1.0));

    static constexpr const char* kHslNames[8] = {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"};
    for (int i = 0; i < 8; ++i) {
        const QString ch = QString::fromLatin1(kHslNames[i]);
        outState.params.hsl.hue[i] = static_cast<float>(std::clamp(st.value(QStringLiteral("color.hsl.hue.") + ch).toDouble(0.0), -100.0, 100.0));
        outState.params.hsl.saturation[i] = static_cast<float>(std::clamp(st.value(QStringLiteral("color.hsl.saturation.") + ch).toDouble(0.0), -100.0, 100.0));
        outState.params.hsl.lightness[i] = static_cast<float>(std::clamp(st.value(QStringLiteral("color.hsl.lightness.") + ch).toDouble(0.0), -100.0, 100.0));
    }
    auto parseWheel = [&](const char* key, ColorGradingWheelState& w) {
        if (st.value(QString::fromLatin1(key)).isObject()) {
            const QJsonObject o = st.value(QString::fromLatin1(key)).toObject();
            w.hue = static_cast<float>(o.value(QStringLiteral("hue")).toDouble(0.0));
            w.saturation = static_cast<float>(o.value(QStringLiteral("saturation")).toDouble(0.0));
            w.luminance = static_cast<float>(o.value(QStringLiteral("luminance")).toDouble(0.0));
            w = w.normalized();
        }
    };
    parseWheel("color.grading.shadows", outState.params.colorGrading.shadows);
    parseWheel("color.grading.midtones", outState.params.colorGrading.midtones);
    parseWheel("color.grading.highlights", outState.params.colorGrading.highlights);
    parseWheel("color.grading.global", outState.params.colorGrading.global);
    outState.params.colorGrading.blending = static_cast<float>(std::clamp(num("color.grading.blending", 50.0), 0.0, 100.0));
    outState.params.colorGrading.balance = static_cast<float>(std::clamp(num("color.grading.balance", 0.0), -100.0, 100.0));
}

void applyPreparedDetailEffectsGeometry(
    const QJsonObject& st,
    const QJsonObject& preparedResult,
    bool targetIsRaster,
    bool targetIsX3f,
    DarkroomState& outState
) {
    auto num = [&](const char* k, double def) {
        const QJsonValue v = st.value(QString::fromLatin1(k));
        return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : def;
    };
    auto boo = [&](const char* k, bool def) {
        const QJsonValue v = st.value(QString::fromLatin1(k));
        return v.isBool() ? v.toBool() : def;
    };

    outState.params.sharpening = static_cast<float>(std::clamp(num("detail.sharpening", 0.0), 0.0, 2.0));
    outState.params.sharpenV2.luminanceV2 = boo("detail.sharpening.luminance_v2", false);
    outState.params.sharpenV2.radius = static_cast<float>(std::clamp(num("detail.sharpening.radius", 1.0), 0.5, 3.0));
    outState.params.sharpenV2.detail = static_cast<float>(std::clamp(num("detail.sharpening.detail", 25.0), 0.0, 100.0));
    outState.params.sharpenV2.masking = static_cast<float>(std::clamp(num("detail.sharpening.masking", 0.0), 0.0, 100.0));
    outState.params.rawNoiseReduction = (targetIsRaster || targetIsX3f)
        ? 0 : static_cast<int32_t>(std::clamp(static_cast<int>(std::llround(num("detail.denoise.raw_level", 0.0))), 0, 2));
    const QJsonValue chVal = st.value(QStringLiteral("detail.denoise.chroma_mode"));
    outState.params.chromaDenoise = chVal.isDouble()
        ? static_cast<int32_t>(std::clamp(static_cast<int>(std::llround(chVal.toDouble())), 0, 2)) : 0;
    if (st.value(QStringLiteral("detail.denoise.wavelet")).isObject()) {
        const QJsonObject w = st.value(QStringLiteral("detail.denoise.wavelet")).toObject();
        outState.params.waveletDenoise.enabled = w.value(QStringLiteral("enabled")).toBool(false);
        outState.params.waveletDenoise.luma = static_cast<float>(std::clamp(w.value(QStringLiteral("luma")).toDouble(0.0), 0.0, 100.0));
        outState.params.waveletDenoise.chroma = static_cast<float>(std::clamp(w.value(QStringLiteral("chroma")).toDouble(46.0), 0.0, 100.0));
        outState.params.waveletDenoise.coarse = static_cast<float>(std::clamp(w.value(QStringLiteral("coarse")).toDouble(50.0), 0.0, 100.0));
        outState.params.waveletDenoise = outState.params.waveletDenoise.normalized();
    }

    outState.params.effects.texture = static_cast<float>(std::clamp(num("effects.texture", 0.0), -100.0, 100.0));
    outState.params.effects.clarity = static_cast<float>(std::clamp(num("effects.clarity", 0.0), -100.0, 100.0));
    outState.params.effects.dehaze = static_cast<float>(std::clamp(num("effects.dehaze", 0.0), -100.0, 100.0));
    outState.params.effects.vignetteAmount = static_cast<float>(std::clamp(num("effects.vignette.amount", 0.0), -100.0, 100.0));
    outState.params.effects.vignetteMidpoint = static_cast<float>(std::clamp(num("effects.vignette.midpoint", 50.0), 0.0, 100.0));
    outState.params.effects.vignetteRoundness = static_cast<float>(std::clamp(num("effects.vignette.roundness", 0.0), -100.0, 100.0));
    outState.params.effects.vignetteFeather = static_cast<float>(std::clamp(num("effects.vignette.feather", 50.0), 0.0, 100.0));
    outState.params.effects.vignetteHighlights = static_cast<float>(std::clamp(num("effects.vignette.highlights", 0.0), 0.0, 100.0));
    outState.params.effects.grainAmount = static_cast<float>(std::clamp(num("effects.grain.amount", 0.0), 0.0, 100.0));
    outState.params.effects.grainSize = static_cast<float>(std::clamp(num("effects.grain.size", 25.0), 0.0, 100.0));
    outState.params.effects.grainRoughness = static_cast<float>(std::clamp(num("effects.grain.roughness", 50.0), 0.0, 100.0));
    outState.params.effects.grainToneCurve = EffectsState::parseGrainToneCurve(st.value(QStringLiteral("effects.grain.tone_curve")).toString());
    outState.params.effects.grainFormatPreset = EffectsState::parseGrainFormatPreset(st.value(QStringLiteral("effects.grain.format_preset")).toString());
    outState.params.effects.halationAmount = static_cast<float>(std::clamp(num("effects.halation.amount", 0.0), 0.0, 100.0));
    outState.params.effects.halationThreshold = static_cast<float>(std::clamp(num("effects.halation.threshold", 75.0), 0.0, 100.0));
    outState.params.effects.halationRadius = static_cast<float>(std::clamp(num("effects.halation.radius", 35.0), 0.0, 100.0));
    outState.params.effects.halationHue = static_cast<float>(std::clamp(num("effects.halation.hue", 0.0), -100.0, 100.0));
    outState.params.effects.bloomAmount = static_cast<float>(std::clamp(num("effects.bloom.amount", 0.0), 0.0, 100.0));
    outState.params.effects.bloomThreshold = static_cast<float>(std::clamp(num("effects.bloom.threshold", 70.0), 0.0, 100.0));
    outState.params.effects.bloomRadius = static_cast<float>(std::clamp(num("effects.bloom.radius", 40.0), 0.0, 100.0));
    outState.params.effects = outState.params.effects.normalized();

    outState.params.geometry.cropX = num("geometry.crop.x", 0.0);
    outState.params.geometry.cropY = num("geometry.crop.y", 0.0);
    outState.params.geometry.cropWidth = num("geometry.crop.width", 1.0);
    outState.params.geometry.cropHeight = num("geometry.crop.height", 1.0);
    outState.params.geometry.quarterTurns = static_cast<int>(std::llround(num("geometry.quarter_turns", 0.0)));
    outState.params.geometry.flipHorizontal = boo("geometry.flip_horizontal", false);
    outState.params.geometry.flipVertical = boo("geometry.flip_vertical", false);
    outState.params.geometry.straightenDegrees = num("geometry.straighten_degrees", 0.0);
    outState.params.geometry.perspectiveHorizontal = num("geometry.perspective.horizontal", 0.0);
    outState.params.geometry.perspectiveVertical = num("geometry.perspective.vertical", 0.0);
    outState.params.geometry = outState.params.geometry.normalized();

    if (!targetIsRaster) {
        outState.params.lensCorrection.distortion = boo("geometry.lens.distortion", false);
        outState.params.lensCorrection.tca = boo("geometry.lens.tca", false);
        outState.params.lensCorrection.vignetting = boo("geometry.lens.vignetting", false);
        outState.params.lensCorrection.autoCrop = boo("geometry.lens.auto_crop", true);
        const QJsonValue pidVal = st.value(QStringLiteral("geometry.lens.profile_id"));
        if (pidVal.isString() && !pidVal.toString().isEmpty()) {
            const QString pid = pidVal.toString();
            outState.params.lensCorrection.manual = true;
            if (pid == QString::fromLatin1(LensCorrectionState::kManualRequiredSentinel)) {
                outState.params.lensCorrection.profileId.clear();
            } else {
                outState.params.lensCorrection.profileId = pid.toStdString();
            }
        } else {
            outState.params.lensCorrection.manual = false;
            outState.params.lensCorrection.profileId.clear();
        }
    }
    outState.params.lensCorrection.defringePurpleAmount = static_cast<float>(std::clamp(num("geometry.lens.defringe_purple_amount", 0.0), 0.0, 20.0));
    outState.params.lensCorrection.defringePurpleHue = static_cast<float>(std::clamp(num("geometry.lens.defringe_purple_hue", 50.0), 0.0, 100.0));
    outState.params.lensCorrection.defringeGreenAmount = static_cast<float>(std::clamp(num("geometry.lens.defringe_green_amount", 0.0), 0.0, 20.0));
    outState.params.lensCorrection.defringeGreenHue = static_cast<float>(std::clamp(num("geometry.lens.defringe_green_hue", 50.0), 0.0, 100.0));
    outState.params.lensCorrection = outState.params.lensCorrection.normalized(targetIsRaster);

    if (preparedResult.value(QStringLiteral("local_masks")).isObject()) {
        outState.params.localMasks = LocalMaskStackState::fromJson(
            preparedResult.value(QStringLiteral("local_masks")).toObject()
        ).normalized();
    }
    if (preparedResult.value(QStringLiteral("spot_heal")).isObject()) {
        outState.params.spotHeal = SpotHealStackState::fromJson(
            preparedResult.value(QStringLiteral("spot_heal")).toObject()
        ).normalized();
    }
    outState.params.rasterInput = targetIsRaster;
    outState.params.x3fInput = targetIsX3f;
}

void applyPreparedStateToDarkroom(
    const QJsonObject& st,
    const QJsonObject& payloadObj,
    const QJsonObject& preparedResult,
    const CatalogRepository& catalog,
    bool targetIsRaster,
    bool targetIsX3f,
    const std::optional<std::pair<double, double>>& asShotWb,
    DarkroomState& outState
) {
    auto num = [&](const char* k, double def) {
        const QJsonValue v = st.value(QString::fromLatin1(k));
        return v.isDouble() && std::isfinite(v.toDouble()) ? v.toDouble() : def;
    };
    auto boo = [&](const char* k, bool def) {
        const QJsonValue v = st.value(QString::fromLatin1(k));
        return v.isBool() ? v.toBool() : def;
    };
    const QJsonObject payloadVals = payloadObj.value(QStringLiteral("values")).toObject();

    // Looks & Analog
    if (st.value(QStringLiteral("looks.reference")).isObject()) {
        const QJsonObject ref = st.value(QStringLiteral("looks.reference")).toObject();
        const QString kind = ref.value(QStringLiteral("kind")).toString();
        const QString id = ref.value(QStringLiteral("id")).toString();
        if (kind == QStringLiteral("recipe") && !id.isEmpty()) {
            const bool lookWasTransferred = payloadVals.contains(QStringLiteral("looks.reference"));
            outState.lookKind = QStringLiteral("recipe");
            outState.lookId = id;
            const QJsonObject srcRecipe = payloadObj.value(QStringLiteral("source")).toObject()
                                              .value(QStringLiteral("recipe")).toObject();
            if (const MasterRecipeInfo* mr = catalog.findMasterRecipe(id)) {
                if (lookWasTransferred) {
                    outState.masterRecipeSettingsVersion = srcRecipe.value(QStringLiteral("settings_version")).toInt(mr->settingsVersion);
                    if (srcRecipe.value(QStringLiteral("recipe_overlay")).isObject()) {
                        const auto ov = RecipeOverlayState::fromJson(srcRecipe.value(QStringLiteral("recipe_overlay")).toObject());
                        outState.recipeOverlay = (ov.has_value() && ov->validFor(id)) ? ov : std::nullopt;
                    } else {
                        outState.recipeOverlay.reset();
                    }
                }
                const int effVer = outState.masterRecipeSettingsVersion > 0 ? outState.masterRecipeSettingsVersion : mr->settingsVersion;
                const QString lutFile = (effVer < 5 && !mr->legacyLutFileName.isEmpty())
                    ? mr->legacyLutFileName : mr->lutFileName;
                if (const BundledLookInfo* bl = catalog.findBundledLook(lutFile)) {
                    outState.params.lookPath = bl->lutPath.toStdString();
                } else {
                    outState.params.lookPath.clear();
                }
            } else if (lookWasTransferred) {
                outState.recipeOverlay.reset();
            }
        } else if (kind == QStringLiteral("recipe_lut") && !id.isEmpty()) {
            outState.recipeOverlay.reset();
            QString lutLookup = id;
            if (const MasterRecipeInfo* mr = catalog.findMasterRecipe(id)) {
                const int srcVer = payloadObj.value(QStringLiteral("source")).toObject()
                                       .value(QStringLiteral("recipe")).toObject()
                                       .value(QStringLiteral("settings_version")).toInt(mr->settingsVersion);
                lutLookup = (srcVer < 5 && !mr->legacyLutFileName.isEmpty()) ? mr->legacyLutFileName : mr->lutFileName;
                if (lutLookup.isEmpty()) lutLookup = mr->legacyLutFileName;
            }
            if (const BundledLookInfo* bl = catalog.findBundledLook(lutLookup)) {
                outState.lookKind = QStringLiteral("builtin");
                outState.lookId = bl->id;
                outState.params.lookPath = bl->lutPath.toStdString();
            } else if (!lutLookup.isEmpty() && !catalog.assetsRoot().isEmpty()) {
                const QDir rootDir(catalog.assetsRoot());
                const QString c1 = rootDir.filePath(QStringLiteral("RawLabMac/Resources/MasterRecipes/%1").arg(lutLookup));
                const QString c2 = rootDir.filePath(QStringLiteral("Shared/BundledLooks/%1").arg(lutLookup));
                const QString found = QFileInfo::exists(c1) ? c1 : (QFileInfo::exists(c2) ? c2 : QString());
                if (!found.isEmpty()) {
                    outState.lookKind = QStringLiteral("builtin");
                    outState.lookId = QStringLiteral("recipe-lut:") + id;
                    outState.params.lookPath = QDir::cleanPath(found).toStdString();
                } else {
                    outState.lookKind = QStringLiteral("neutral");
                    outState.lookId.clear();
                    outState.params.lookPath.clear();
                }
            } else {
                outState.lookKind = QStringLiteral("neutral");
                outState.lookId.clear();
                outState.params.lookPath.clear();
            }
        } else if (kind == QStringLiteral("builtin") && !id.isEmpty()) {
            outState.recipeOverlay.reset();
            if (const BundledLookInfo* bl = catalog.findBundledLook(id)) {
                outState.lookKind = QStringLiteral("builtin");
                outState.lookId = bl->id;
                outState.params.lookPath = bl->lutPath.toStdString();
            } else {
                outState.lookKind = QStringLiteral("neutral");
                outState.lookId.clear();
                outState.params.lookPath.clear();
            }
        } else {
            outState.recipeOverlay.reset();
            outState.lookKind = QStringLiteral("neutral");
            outState.lookId.clear();
            outState.params.lookPath.clear();
        }
    }
    outState.params.lookStrength = static_cast<float>(std::clamp(num("looks.strength", 1.0), 0.0, 2.0));
    if (payloadVals.contains(QStringLiteral("looks.optical_diffusion"))) {
        const QJsonValue dv = st.value(QStringLiteral("looks.optical_diffusion"));
        outState.opticalDiffusion = dv.isObject() ? AnalogDiffusionState::fromJson(dv.toObject()) : AnalogDiffusionState{};
    }
    if (payloadVals.contains(QStringLiteral("looks.film_emulsion"))) {
        const QJsonValue fv = st.value(QStringLiteral("looks.film_emulsion"));
        outState.filmEmulsion = fv.isObject() ? AnalogFilmState::fromJson(fv.toObject()) : AnalogFilmState{};
    }

    // Light & Tone Curve
    outState.params.exposureEv = static_cast<float>(std::clamp(num("light.exposure", 0.0), -5.0, 5.0));
    const QString expMode = st.value(QStringLiteral("light.exposure_mode")).toString();
    if (targetIsRaster || expMode == QStringLiteral("sensor")) {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
    } else if (expMode == QStringLiteral("scene")) {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE);
    } else if (expMode == QStringLiteral("preview")) {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    } else {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
    }
    outState.params.contrast = static_cast<float>(std::clamp(num("light.contrast", 1.0) - 1.0, -1.0, 1.0));
    outState.params.highlights = static_cast<float>(std::clamp(-num("light.highlights", 0.0), -1.0, 1.0));
    outState.params.shadows = static_cast<float>(std::clamp(num("light.shadows", 0.0), -1.0, 1.0));
    outState.params.sCurve = static_cast<float>(std::clamp(num("light.s_curve", 0.0), -1.0, 1.0));
    outState.params.blackPoint = static_cast<float>(std::clamp(num("tone.black_point", 0.0) / 100.0, -1.0, 1.0));
    outState.params.whitePoint = static_cast<float>(std::clamp(num("tone.white_point", 0.0) / 100.0, -1.0, 1.0));
    if (st.value(QStringLiteral("light.curve")).isObject()) {
        parseToneCurveFromTransferValue(st.value(QStringLiteral("light.curve")).toObject(), outState.params.toneCurve);
    }
    outState.params.toneCurve.applyToLuminosity = boo("light.curve.apply_to_luminosity", false);
    if (st.value(QStringLiteral("light.curve.parametric")).isObject()) {
        const QJsonObject p = st.value(QStringLiteral("light.curve.parametric")).toObject();
        outState.params.toneCurve.parametric.highlights = static_cast<float>(p.value(QStringLiteral("highlights")).toDouble(0.0));
        outState.params.toneCurve.parametric.lights = static_cast<float>(p.value(QStringLiteral("lights")).toDouble(0.0));
        outState.params.toneCurve.parametric.darks = static_cast<float>(p.value(QStringLiteral("darks")).toDouble(0.0));
        outState.params.toneCurve.parametric.shadows = static_cast<float>(p.value(QStringLiteral("shadows")).toDouble(0.0));
        outState.params.toneCurve.parametric.splitShadow = static_cast<float>(p.value(QStringLiteral("split_shadow")).toDouble(0.25));
        outState.params.toneCurve.parametric.splitMidtone = static_cast<float>(p.value(QStringLiteral("split_midtone")).toDouble(0.50));
        outState.params.toneCurve.parametric.splitHighlight = static_cast<float>(p.value(QStringLiteral("split_highlight")).toDouble(0.75));
        outState.params.toneCurve.parametric = outState.params.toneCurve.parametric.normalized();
    }

    applyPreparedColorAndWb(st, targetIsRaster, asShotWb, outState);
    applyPreparedDetailEffectsGeometry(st, preparedResult, targetIsRaster, targetIsX3f, outState);
}

}  // namespace

bool AdjustmentTransferBridge::prepareAndApplyTransfer(
    const QJsonObject& payloadObj,
    const DarkroomState& targetState,
    const CatalogRepository& catalog,
    bool targetIsRaster,
    bool targetIsX3f,
    const QString& targetPath,
    std::optional<std::pair<double, double>> asShotWb,
    DarkroomState& outNextState,
    bool& outChanged,
    QString* errorOut
) {
    outNextState = targetState;
    outChanged = false;

    if (hasUnsupportedStandaloneV20Fields(payloadObj)) {
        if (errorOut) *errorOut = QStringLiteral("部分参数与目标照片格式不兼容");
        return false;
    }

    QJsonObject seedPayload;
    if (!buildFullTransferPayload(targetState, catalog, targetIsRaster, targetPath, seedPayload, errorOut)) {
        return false;
    }

    QJsonObject targetDoc;
    targetDoc.insert(QStringLiteral("kind"), targetIsRaster ? QStringLiteral("sdr_raster") : QStringLiteral("sdr_raw"));
    targetDoc.insert(QStringLiteral("platform"), QStringLiteral("macos"));
    targetDoc.insert(QStringLiteral("processing_version"),
                     static_cast<int>(std::clamp<uint32_t>(targetState.params.processingVersion, 1u, kMaxProcessingVersion)));
    targetDoc.insert(QStringLiteral("supports_raw_denoise"), !targetIsRaster && !targetIsX3f);
    // AI 接管降噪时，核心会跳过复制来的普通降噪参数，不覆盖目标照片已保留的值。
    targetDoc.insert(QStringLiteral("ai_denoise_enabled"), !targetIsRaster && targetState.params.aiDenoiseEnabled);
    targetDoc.insert(QStringLiteral("available_looks"), buildAvailableLooksArray(catalog));
    targetDoc.insert(QStringLiteral("seed_payload"), seedPayload);
    targetDoc.insert(QStringLiteral("lens_valid"), !targetIsRaster);
    if (asShotWb.has_value()) {
        targetDoc.insert(QStringLiteral("as_shot_wb"), QJsonArray{asShotWb->first, asShotWb->second});
    }

    const QByteArray payloadBytes = QJsonDocument(payloadObj).toJson(QJsonDocument::Compact);
    const QByteArray targetBytes = QJsonDocument(targetDoc).toJson(QJsonDocument::Compact);
    sony2fuji_blob resBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_prepare_json(
        payloadBytes.constData(), targetBytes.constData(), &resBlob, &errBlob
    );
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&resBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);

    const QJsonDocument resDoc = QJsonDocument::fromJson(consumeBlobString(resBlob).toUtf8());
    if (!resDoc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid transfer prepare result");
        return false;
    }
    const QJsonObject resObj = resDoc.object();
    const QJsonObject stObj = resObj.value(QStringLiteral("state")).toObject();
    outChanged = (resObj.value(QStringLiteral("status")).toString() == QStringLiteral("applied"));
    applyPreparedStateToDarkroom(stObj, payloadObj, resObj, catalog, targetIsRaster, targetIsX3f, asShotWb, outNextState);
    return true;
}

}  // namespace rawlab
