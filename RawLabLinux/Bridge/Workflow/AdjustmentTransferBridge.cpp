#include "AdjustmentTransferBridge.h"
#include "sony2fuji_c.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

QString consumeBlobString(sony2fuji_blob& blob) {
    QString out;
    if (blob.data != nullptr && blob.size_bytes > 0u) {
        out = QString::fromUtf8(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes));
    }
    sony2fuji_release_blob(&blob);
    return out;
}

QString extractTransferError(sony2fuji_blob& errBlob, sony2fuji_status st) {
    const QString raw = consumeBlobString(errBlob);
    if (!raw.isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(raw.toUtf8());
        if (doc.isObject()) {
            const QString msg = doc.object().value(QStringLiteral("message")).toString();
            const QString reason = doc.object().value(QStringLiteral("reason")).toString();
            if (msg.contains(QStringLiteral("camera white balance unavailable"), Qt::CaseInsensitive)) {
                return QStringLiteral("目标照片的拍摄白平衡不可用");
            }
            if (reason == QStringLiteral("missing_look")) {
                return QStringLiteral("缺少对应的外观 LUT 资源");
            }
            if (reason == QStringLiteral("incompatible")) {
                return QStringLiteral("部分参数与目标照片格式不兼容");
            }
            if (reason == QStringLiteral("unrepresentable")) {
                return QStringLiteral("部分参数超出目标照片可表示范围");
            }
            if (!msg.isEmpty()) return msg;
            if (!reason.isEmpty()) return reason;
        }
        return raw;
    }
    const char* msg = sony2fuji_status_message(st);
    return QString::fromUtf8(msg != nullptr ? msg : "transfer error");
}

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

QJsonObject buildLookReferenceJson(const DarkroomState& state, const CatalogRepository& catalog) {
    QJsonObject ref;
    if (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty()) {
        ref.insert(QStringLiteral("kind"), QStringLiteral("recipe"));
        ref.insert(QStringLiteral("id"), state.lookId);
        return ref;
    }
    if (state.lookKind == QStringLiteral("builtin") && !state.lookId.isEmpty()) {
        QString fileId = state.lookId;
        if (const BundledLookInfo* look = catalog.findBundledLook(state.lookId)) {
            if (!look->fileName.isEmpty()) {
                fileId = look->fileName;
            }
        } else if (fileId.startsWith(QStringLiteral("builtin:"))) {
            fileId = fileId.mid(8);
        }
        ref.insert(QStringLiteral("kind"), QStringLiteral("builtin"));
        ref.insert(QStringLiteral("id"), fileId);
        return ref;
    }
    ref.insert(QStringLiteral("kind"), QStringLiteral("neutral"));
    ref.insert(QStringLiteral("id"), QJsonValue::Null);
    return ref;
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

    // Detail & Effects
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
    outState.params.effects.grainToneCurve = EffectsState::parseGrainToneCurve(
        st.value(QStringLiteral("effects.grain.tone_curve")).toString()
    );
    outState.params.effects.grainFormatPreset = EffectsState::parseGrainFormatPreset(
        st.value(QStringLiteral("effects.grain.format_preset")).toString()
    );
    outState.params.effects.halationAmount = static_cast<float>(std::clamp(num("effects.halation.amount", 0.0), 0.0, 100.0));
    outState.params.effects.halationThreshold = static_cast<float>(std::clamp(num("effects.halation.threshold", 75.0), 0.0, 100.0));
    outState.params.effects.halationRadius = static_cast<float>(std::clamp(num("effects.halation.radius", 35.0), 0.0, 100.0));
    outState.params.effects.halationHue = static_cast<float>(std::clamp(num("effects.halation.hue", 0.0), -100.0, 100.0));
    outState.params.effects.bloomAmount = static_cast<float>(std::clamp(num("effects.bloom.amount", 0.0), 0.0, 100.0));
    outState.params.effects.bloomThreshold = static_cast<float>(std::clamp(num("effects.bloom.threshold", 70.0), 0.0, 100.0));
    outState.params.effects.bloomRadius = static_cast<float>(std::clamp(num("effects.bloom.radius", 40.0), 0.0, 100.0));
    outState.params.effects = outState.params.effects.normalized();

    // Geometry & Optics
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
            outState.params.lensCorrection.manual = true;
            outState.params.lensCorrection.profileId = pidVal.toString().toStdString();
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

    // Local Masks & Spot Heal (only overwritten when explicitly present in transfer result)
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
            } else if (outState.lookKind != QStringLiteral("recipe")) {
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

    // Looks & Analog
    if (st.value(QStringLiteral("looks.reference")).isObject()) {
        const QJsonObject ref = st.value(QStringLiteral("looks.reference")).toObject();
        const QString kind = ref.value(QStringLiteral("kind")).toString();
        const QString id = ref.value(QStringLiteral("id")).toString();
        if (kind == QStringLiteral("recipe") && !id.isEmpty()) {
            outState.lookKind = QStringLiteral("recipe");
            outState.lookId = id;
            const QJsonObject srcRecipe = payloadObj.value(QStringLiteral("source")).toObject()
                                              .value(QStringLiteral("recipe")).toObject();
            if (const MasterRecipeInfo* mr = catalog.findMasterRecipe(id)) {
                outState.masterRecipeSettingsVersion = srcRecipe.value(QStringLiteral("settings_version")).toInt(mr->settingsVersion);
                const QString lutFile = (outState.masterRecipeSettingsVersion < 5 && !mr->legacyLutFileName.isEmpty())
                    ? mr->legacyLutFileName : mr->lutFileName;
                if (const BundledLookInfo* bl = catalog.findBundledLook(lutFile)) {
                    outState.params.lookPath = bl->lutPath.toStdString();
                } else {
                    outState.params.lookPath.clear();
                }
            }
        } else if ((kind == QStringLiteral("builtin") || kind == QStringLiteral("recipe_lut")) && !id.isEmpty()) {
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
            outState.lookKind = QStringLiteral("neutral");
            outState.lookId.clear();
            outState.params.lookPath.clear();
        }
    }
    outState.params.lookStrength = static_cast<float>(std::clamp(num("looks.strength", 1.0), 0.0, 2.0));
    if (st.contains(QStringLiteral("looks.optical_diffusion"))) {
        const QJsonValue dv = st.value(QStringLiteral("looks.optical_diffusion"));
        outState.opticalDiffusion = dv.isObject() ? AnalogDiffusionState::fromJson(dv.toObject()) : AnalogDiffusionState{};
    }
    if (st.contains(QStringLiteral("looks.film_emulsion"))) {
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
    } else {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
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

QStringList TransferModuleScope::selectedTransferFields() const {
    QStringList f;
    if (looks) {
        f << QStringLiteral("looks.reference") << QStringLiteral("looks.strength")
          << QStringLiteral("looks.optical_diffusion") << QStringLiteral("looks.film_emulsion");
    }
    if (light) {
        f << QStringLiteral("light.exposure") << QStringLiteral("light.exposure_mode")
          << QStringLiteral("light.contrast") << QStringLiteral("light.highlights")
          << QStringLiteral("light.shadows") << QStringLiteral("light.s_curve")
          << QStringLiteral("tone.black_point") << QStringLiteral("tone.white_point");
    }
    if (curve) {
        f << QStringLiteral("light.curve") << QStringLiteral("light.curve.apply_to_luminosity")
          << QStringLiteral("light.curve.parametric");
    }
    if (wb) {
        f << QStringLiteral("color.white_balance.mode")
          << QStringLiteral("color.white_balance.temperature_kelvin")
          << QStringLiteral("color.white_balance.tint");
    }
    if (color) {
        f << QStringLiteral("color.vibrance") << QStringLiteral("color.saturation")
          << QStringLiteral("color.grading.shadows") << QStringLiteral("color.grading.midtones")
          << QStringLiteral("color.grading.highlights") << QStringLiteral("color.grading.global")
          << QStringLiteral("color.grading.blending") << QStringLiteral("color.grading.balance")
          << QStringLiteral("color.calibration.shadow_tint")
          << QStringLiteral("color.calibration.red_hue") << QStringLiteral("color.calibration.red_saturation")
          << QStringLiteral("color.calibration.green_hue") << QStringLiteral("color.calibration.green_saturation")
          << QStringLiteral("color.calibration.blue_hue") << QStringLiteral("color.calibration.blue_saturation")
          << QStringLiteral("color.point_color") << QStringLiteral("color.selective_color")
          << QStringLiteral("color.bw.enabled") << QStringLiteral("color.bw.mixer");
        static constexpr const char* kCh[8] = {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"};
        for (const char* c : kCh) {
            const QString s = QString::fromLatin1(c);
            f << (QStringLiteral("color.hsl.hue.") + s)
              << (QStringLiteral("color.hsl.saturation.") + s)
              << (QStringLiteral("color.hsl.lightness.") + s);
        }
    }
    if (detail) {
        f << QStringLiteral("detail.sharpening") << QStringLiteral("detail.sharpening.luminance_v2")
          << QStringLiteral("detail.sharpening.radius") << QStringLiteral("detail.sharpening.detail")
          << QStringLiteral("detail.sharpening.masking") << QStringLiteral("detail.denoise.raw_level")
          << QStringLiteral("detail.denoise.post_rgb")
          << QStringLiteral("detail.denoise.chroma_mode") << QStringLiteral("detail.denoise.wavelet");
    }
    if (effects) {
        f << QStringLiteral("effects.texture") << QStringLiteral("effects.clarity") << QStringLiteral("effects.dehaze")
          << QStringLiteral("effects.vignette.amount") << QStringLiteral("effects.vignette.midpoint")
          << QStringLiteral("effects.vignette.roundness") << QStringLiteral("effects.vignette.feather")
          << QStringLiteral("effects.vignette.highlights") << QStringLiteral("effects.grain.amount")
          << QStringLiteral("effects.grain.size") << QStringLiteral("effects.grain.roughness")
          << QStringLiteral("effects.grain.tone_curve") << QStringLiteral("effects.grain.format_preset")
          << QStringLiteral("effects.halation.amount") << QStringLiteral("effects.halation.threshold")
          << QStringLiteral("effects.halation.radius") << QStringLiteral("effects.halation.hue")
          << QStringLiteral("effects.bloom.amount") << QStringLiteral("effects.bloom.threshold")
          << QStringLiteral("effects.bloom.radius");
    }
    if (geometry) {
        f << QStringLiteral("geometry.crop.x") << QStringLiteral("geometry.crop.y")
          << QStringLiteral("geometry.crop.width") << QStringLiteral("geometry.crop.height")
          << QStringLiteral("geometry.quarter_turns") << QStringLiteral("geometry.flip_horizontal")
          << QStringLiteral("geometry.flip_vertical") << QStringLiteral("geometry.straighten_degrees")
          << QStringLiteral("geometry.perspective.horizontal") << QStringLiteral("geometry.perspective.vertical");
    }
    if (optics) {
        f << QStringLiteral("geometry.lens.distortion") << QStringLiteral("geometry.lens.tca")
          << QStringLiteral("geometry.lens.vignetting") << QStringLiteral("geometry.lens.auto_crop")
          << QStringLiteral("geometry.lens.profile_id") << QStringLiteral("geometry.lens.defringe_purple_amount")
          << QStringLiteral("geometry.lens.defringe_purple_hue") << QStringLiteral("geometry.lens.defringe_green_amount")
          << QStringLiteral("geometry.lens.defringe_green_hue");
    }
    return f;
}

QVariantMap TransferModuleScope::toVariantMap() const {
    return {
        {QStringLiteral("looks"), looks}, {QStringLiteral("light"), light}, {QStringLiteral("curve"), curve},
        {QStringLiteral("wb"), wb}, {QStringLiteral("color"), color}, {QStringLiteral("detail"), detail},
        {QStringLiteral("effects"), effects}, {QStringLiteral("geometry"), geometry},
        {QStringLiteral("optics"), optics}, {QStringLiteral("localMasks"), localMasks},
        {QStringLiteral("spotHeal"), spotHeal}
    };
}

TransferModuleScope TransferModuleScope::fromVariantMap(const QVariantMap& map) {
    TransferModuleScope s{};
    auto rd = [&](const char* k, bool def) {
        const QString key = QString::fromLatin1(k);
        return map.contains(key) ? map.value(key).toBool() : def;
    };
    s.looks = rd("looks", true);
    s.light = rd("light", true);
    s.curve = rd("curve", true);
    s.wb = rd("wb", true);
    s.color = rd("color", true);
    s.detail = rd("detail", true);
    s.effects = rd("effects", true);
    s.geometry = rd("geometry", false);
    s.optics = rd("optics", false);
    s.localMasks = rd("localMasks", false);
    s.spotHeal = rd("spotHeal", false);
    return s;
}

bool AdjustmentTransferBridge::buildFullTransferPayload(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& photoPath,
    QJsonObject& outPayload,
    QString* errorOut
) {
    // Use a neutral-look copy so CanonicalRecipeBuilder emits unscaled UI scalars.
    DarkroomState unscaled = state;
    unscaled.lookKind = QStringLiteral("neutral");
    unscaled.lookId.clear();
    unscaled.params.lookPath.clear();
    unscaled.params.rasterInput = isRaster;

    ExportOptions dummyOutput{};
    dummyOutput.outputPath = QStringLiteral("transfer_out.jpg");
    const std::string recipeJson = buildCanonicalEditStateJson(
        unscaled, catalog, isRaster, photoPath.isEmpty() ? QStringLiteral("photo.dng") : photoPath, &dummyOutput
    );
    sony2fuji_blob payloadBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_edit_recipe_to_transfer_payload_json(recipeJson.c_str(), &payloadBlob, &errBlob);
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&payloadBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    const QJsonDocument doc = QJsonDocument::fromJson(consumeBlobString(payloadBlob).toUtf8());
    if (!doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid transfer payload JSON");
        return false;
    }
    QJsonObject payload = doc.object();
    QJsonObject values = payload.value(QStringLiteral("values")).toObject();
    values.insert(QStringLiteral("looks.reference"), buildLookReferenceJson(state, catalog));
    values.insert(QStringLiteral("looks.strength"), static_cast<double>(state.params.lookStrength));
    if (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty() &&
        values.value(QStringLiteral("color.white_balance.tint")).isNull()) {
        values.insert(
            QStringLiteral("color.white_balance.tint"),
            static_cast<double>(std::clamp(state.params.wbTint, -150.0f, 150.0f))
        );
    }
    payload.insert(QStringLiteral("values"), values);

    QJsonObject src = payload.value(QStringLiteral("source")).toObject();
    src.insert(QStringLiteral("identifier"), photoPath.isEmpty() ? QStringLiteral("photo") : photoPath);
    src.insert(QStringLiteral("is_raw"), !isRaster);
    src.insert(QStringLiteral("processing_version"), static_cast<int>(std::clamp<uint32_t>(state.params.processingVersion, 1u, 4u)));
    if (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty()) {
        src.insert(QStringLiteral("recipe"), QJsonObject{
            {QStringLiteral("id"), state.lookId},
            {QStringLiteral("strength"), static_cast<double>(state.params.lookStrength)},
            {QStringLiteral("settings_version"), state.masterRecipeSettingsVersion}
        });
    } else {
        src.remove(QStringLiteral("recipe"));
    }
    payload.insert(QStringLiteral("source"), src);
    outPayload = payload;
    return true;
}

bool AdjustmentTransferBridge::captureTransferPayload(
    const DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    const QString& photoPath,
    const TransferModuleScope& scope,
    QJsonObject& outPayload,
    QString* errorOut
) {
    if (!scope.anySelected()) {
        if (errorOut) *errorOut = QStringLiteral("未选择任何调整模块");
        return false;
    }
    QJsonObject fullPayload;
    if (!buildFullTransferPayload(state, catalog, isRaster, photoPath, fullPayload, errorOut)) {
        return false;
    }

    QJsonArray fieldsArr;
    for (const QString& fid : scope.selectedTransferFields()) {
        fieldsArr.append(fid);
    }

    QJsonObject req;
    req.insert(QStringLiteral("is_hdr"), false);
    req.insert(QStringLiteral("is_raw"), !isRaster);
    req.insert(QStringLiteral("identifier"), photoPath.isEmpty() ? QStringLiteral("capture") : photoPath);
    req.insert(QStringLiteral("processing_version"), static_cast<int>(std::clamp<uint32_t>(state.params.processingVersion, 1u, 4u)));
    req.insert(QStringLiteral("scope"), QStringLiteral("custom"));
    req.insert(QStringLiteral("fields"), fieldsArr);
    req.insert(QStringLiteral("values"), fullPayload.value(QStringLiteral("values")).toObject());
    if (fullPayload.value(QStringLiteral("source")).toObject().contains(QStringLiteral("recipe"))) {
        req.insert(QStringLiteral("recipe"), fullPayload.value(QStringLiteral("source")).toObject().value(QStringLiteral("recipe")));
    }
    req.insert(QStringLiteral("include_masks"), scope.localMasks);
    req.insert(QStringLiteral("include_heal"), scope.spotHeal);
    if (scope.localMasks && fullPayload.contains(QStringLiteral("local_masks"))) {
        req.insert(QStringLiteral("local_masks"), fullPayload.value(QStringLiteral("local_masks")));
    }
    if (scope.spotHeal && fullPayload.contains(QStringLiteral("spot_heal"))) {
        req.insert(QStringLiteral("spot_heal"), fullPayload.value(QStringLiteral("spot_heal")));
    }

    const QByteArray reqBytes = QJsonDocument(req).toJson(QJsonDocument::Compact);
    sony2fuji_blob outBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_capture_json(reqBytes.constData(), &outBlob, &errBlob);
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&outBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    const QJsonDocument outDoc = QJsonDocument::fromJson(consumeBlobString(outBlob).toUtf8());
    if (!outDoc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid captured transfer payload");
        return false;
    }
    outPayload = outDoc.object();
    return true;
}

bool AdjustmentTransferBridge::validateTransferPayload(
    const QJsonObject& payloadObj,
    QJsonObject* outNormalized,
    QString* errorOut
) {
    const QByteArray bytes = QJsonDocument(payloadObj).toJson(QJsonDocument::Compact);
    sony2fuji_blob normBlob{};
    sony2fuji_blob errBlob{};
    const sony2fuji_status st = sony2fuji_transfer_validate_json(
        bytes.constData(), outNormalized ? &normBlob : nullptr, &errBlob
    );
    if (st != SONY2FUJI_STATUS_OK) {
        sony2fuji_release_blob(&normBlob);
        if (errorOut) *errorOut = extractTransferError(errBlob, st);
        else sony2fuji_release_blob(&errBlob);
        return false;
    }
    sony2fuji_release_blob(&errBlob);
    if (outNormalized) {
        const QJsonDocument doc = QJsonDocument::fromJson(consumeBlobString(normBlob).toUtf8());
        if (!doc.isObject()) {
            if (errorOut) *errorOut = QStringLiteral("Normalized payload is not a JSON object");
            return false;
        }
        *outNormalized = doc.object();
    }
    return true;
}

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

    QJsonObject seedPayload;
    if (!buildFullTransferPayload(targetState, catalog, targetIsRaster, targetPath, seedPayload, errorOut)) {
        return false;
    }

    QJsonObject targetDoc;
    targetDoc.insert(QStringLiteral("kind"), targetIsRaster ? QStringLiteral("sdr_raster") : QStringLiteral("sdr_raw"));
    targetDoc.insert(QStringLiteral("platform"), QStringLiteral("macos"));
    targetDoc.insert(QStringLiteral("processing_version"),
                     static_cast<int>(std::clamp<uint32_t>(targetState.params.processingVersion, 1u, 4u)));
    targetDoc.insert(QStringLiteral("supports_raw_denoise"), !targetIsRaster && !targetIsX3f);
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

QString AdjustmentTransferBridge::summarizePayloadBrief(const QJsonObject& payloadObj) {
    const QJsonObject values = payloadObj.value(QStringLiteral("values")).toObject();
    int count = values.size();
    if (payloadObj.contains(QStringLiteral("local_masks"))) ++count;
    if (payloadObj.contains(QStringLiteral("spot_heal"))) ++count;
    return QString::number(count);
}

}  // namespace rawlab
