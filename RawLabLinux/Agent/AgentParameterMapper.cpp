#include "AgentParameterMapper.h"
#include "AgentMaskMapper.h"
#include "Bridge/LocalizedText.h"
#include "Bridge/Recipes/MasterRecipeHelpers.h"
#include "Generated/AdjustmentFieldSpec.g.h"

#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace rawlab {

namespace {

constexpr const char* kHslChannelNames[8] = {
    "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
};

double round3(double value) noexcept {
    if (!std::isfinite(value)) return 0.0;
    const double r = std::round(value * 1000.0) / 1000.0;
    return r == 0.0 ? 0.0 : r;
}

bool isWaveletDenoiseField(const QString& key) {
    return key == QStringLiteral("detail.denoise.enabled") ||
           key == QStringLiteral("detail.denoise.luma") ||
           key == QStringLiteral("detail.denoise.chroma") ||
           key == QStringLiteral("detail.denoise.coarse");
}

bool canAdjustWaveletDenoise(
    const DarkroomState& state,
    bool isRaster,
    std::optional<bool> waveletAvailable,
    bool aiDenoisePreparing
) noexcept {
    const bool aiBlocking = (!isRaster && state.params.aiDenoiseEnabled) || aiDenoisePreparing;
    return !aiBlocking && waveletAvailable.value_or(WaveletDenoiseState::waveletAvailable());
}

int hslChannelIndex(const QString& name) {
    for (int i = 0; i < 8; ++i) {
        if (name == QLatin1String(kHslChannelNames[i])) return i;
    }
    return -1;
}

double requireFiniteNumber(const QJsonValue& val, const QString& field, QStringList& clamped) {
    if (!val.isDouble()) {
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("Field '%1' requires a numeric value").arg(field)
        );
    }
    const double d = val.toDouble();
    if (!std::isfinite(d)) {
        clamped.append(field);
        return 0.0;
    }
    return d;
}

double clampTrack(double value, double lo, double hi, const QString& field, QStringList& clamped) {
    if (!std::isfinite(value)) {
        clamped.append(field);
        return std::clamp(0.0, lo, hi);
    }
    const double c = std::clamp(value, lo, hi);
    if (std::abs(c - value) > 1e-9) {
        clamped.append(field);
    }
    return c;
}

void applyWaveletDenoiseBatch(
    const QJsonObject& rawChanges,
    DarkroomState& candidate,
    bool diff,
    bool isRaster,
    std::optional<bool> waveletAvailable,
    bool aiDenoisePreparing,
    QStringList& applied,
    QStringList& clamped
) {
    std::optional<QJsonValue> enabledVal;
    std::optional<QJsonValue> lumaVal;
    std::optional<QJsonValue> chromaVal;
    std::optional<QJsonValue> coarseVal;
    QStringList present;
    for (auto it = rawChanges.constBegin(); it != rawChanges.constEnd(); ++it) {
        const QString key = AgentParameterMapper::normalizeFieldAlias(it.key());
        if (!isWaveletDenoiseField(key)) continue;
        present.append(key);
        if (key == QStringLiteral("detail.denoise.enabled")) enabledVal = it.value();
        else if (key == QStringLiteral("detail.denoise.luma")) lumaVal = it.value();
        else if (key == QStringLiteral("detail.denoise.chroma")) chromaVal = it.value();
        else if (key == QStringLiteral("detail.denoise.coarse")) coarseVal = it.value();
    }
    if (present.isEmpty()) return;
    if (!canAdjustWaveletDenoise(candidate, isRaster, waveletAvailable, aiDenoisePreparing)) {
        for (const QString& key : present) clamped.append(key);
        return;
    }

    bool touchedNumeric = false;
    auto applyNumeric = [&](const std::optional<QJsonValue>& rawVal, const QString& key, float& targetField) {
        if (!rawVal.has_value()) return;
        const double num = requireFiniteNumber(*rawVal, key, clamped);
        const double next = clampTrack(diff ? (static_cast<double>(targetField) + num) : num, 0.0, 100.0, key, clamped);
        targetField = static_cast<float>(next);
        touchedNumeric = true;
        applied.append(key);
    };
    applyNumeric(lumaVal, QStringLiteral("detail.denoise.luma"), candidate.params.waveletDenoise.luma);
    applyNumeric(chromaVal, QStringLiteral("detail.denoise.chroma"), candidate.params.waveletDenoise.chroma);
    applyNumeric(coarseVal, QStringLiteral("detail.denoise.coarse"), candidate.params.waveletDenoise.coarse);

    // 显式开关优先于数值顺带开启，保证结果不依赖字段先后顺序。
    if (enabledVal.has_value()) {
        if (!enabledVal->isBool()) {
            throw AgentRpcException(
                AgentRpcErrorCode::InvalidParams,
                QStringLiteral("Field 'detail.denoise.enabled' requires a boolean value")
            );
        }
        candidate.params.waveletDenoise.enabled = enabledVal->toBool();
        applied.append(QStringLiteral("detail.denoise.enabled"));
    } else if (touchedNumeric) {
        candidate.params.waveletDenoise.enabled = true;
    }
    candidate.params.waveletDenoise = candidate.params.waveletDenoise.normalized();
}

bool isDiffMode(const QString& mode) {
    const QString m = mode.trimmed().toLower();
    if (m.isEmpty() || m == QStringLiteral("diff")) return true;
    if (m == QStringLiteral("absolute") || m == QStringLiteral("replace")) return false;
    throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unsupported apply_edits mode: %1").arg(mode));
}

bool isProtocolUnits(const QString& units) {
    const QString u = units.trimmed().toLower();
    if (u.isEmpty() || u == QStringLiteral("ui")) return false;
    if (u == QStringLiteral("protocol")) return true;
    throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unsupported apply_edits units: %1").arg(units));
}

double toUiPercent(double raw, bool protocolUnits, bool isMult, bool invertProtoSign, bool diffMode) {
    if (!protocolUnits) return raw;
    if (isMult && !diffMode) return (raw - 1.0) * 100.0;
    return (invertProtoSign ? -raw : raw) * 100.0;
}

void applyGradingWheelObj(
    ColorGradingWheelState& wheel,
    const QJsonObject& obj,
    bool diff,
    const QString& key,
    QStringList& clamped
) {
    if (obj.contains(QStringLiteral("hue")) && obj.value(QStringLiteral("hue")).isDouble()) {
        const double h = obj.value(QStringLiteral("hue")).toDouble();
        if (!std::isfinite(h)) {
            clamped.append(key);
        } else {
            double next = diff ? (wheel.hue + h) : h;
            if (next < 0.0 || next >= 360.0) clamped.append(key);
            next = std::fmod(next, 360.0);
            if (next < 0.0) next += 360.0;
            wheel.hue = static_cast<float>(next);
        }
    }
    if (obj.contains(QStringLiteral("saturation")) && obj.value(QStringLiteral("saturation")).isDouble()) {
        const double s = obj.value(QStringLiteral("saturation")).toDouble();
        const double target = std::isfinite(s) ? (diff ? (wheel.saturation + s) : s) : 0.0;
        wheel.saturation = static_cast<float>(clampTrack(target, 0.0, 100.0, key, clamped));
    }
    if (obj.contains(QStringLiteral("luminance")) && obj.value(QStringLiteral("luminance")).isDouble()) {
        const double l = obj.value(QStringLiteral("luminance")).toDouble();
        const double target = std::isfinite(l) ? (diff ? (wheel.luminance + l) : l) : 0.0;
        wheel.luminance = static_cast<float>(clampTrack(target, -100.0, 100.0, key, clamped));
    }
    wheel = wheel.normalized();
}

void applyLookReference(
    const QJsonValue& val,
    DarkroomState& state,
    const CatalogRepository& catalog,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb
) {
    if (val.isNull()) {
        clearMasterRecipeFromState(state, isRaster, asShotWb);
        state.lookKind = QStringLiteral("neutral");
        state.lookId.clear();
        state.params.lookPath.clear();
        state.params.lookStrength = 1.0f;
        return;
    }
    QString kind;
    QString id;
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        kind = obj.value(QStringLiteral("kind")).toString(QStringLiteral("neutral")).toLower();
        id = obj.value(QStringLiteral("id")).toString();
    } else if (val.isString()) {
        id = val.toString();
        kind = id.isEmpty() ? QStringLiteral("neutral") : QStringLiteral("builtin");
    } else {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("looks.reference must be an object or string"));
    }

    if (kind == QStringLiteral("neutral") || id.isEmpty()) {
        clearMasterRecipeFromState(state, isRaster, asShotWb);
        state.lookKind = QStringLiteral("neutral");
        state.lookId.clear();
        state.params.lookPath.clear();
        state.params.lookStrength = 1.0f;
        return;
    }
    if (kind == QStringLiteral("recipe")) {
        const MasterRecipeInfo* mr = catalog.findMasterRecipe(id);
        if (!mr) throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unknown master recipe: %1").arg(id));
        if (mr->retired) {
            throw AgentRpcException(
                AgentRpcErrorCode::InvalidParams,
                QStringLiteral("Master recipe '%1' is retired and cannot be newly applied").arg(id)
            );
        }
        if (state.lookKind == QStringLiteral("recipe") && state.lookId == mr->id && state.hasActiveRecipeOverlay()) {
            return;
        }
        applyMasterRecipeToState(state, *mr, isRaster, asShotWb);
        return;
    }
    const BundledLookInfo* look = catalog.findBundledLook(id);
    if (!look || !look->available) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unknown or unavailable look: %1").arg(id));
    }
    clearMasterRecipeFromState(state, isRaster, asShotWb);
    state.lookKind = QStringLiteral("builtin");
    state.lookId = look->id;
    state.params.lookPath = look->lutPath.toStdString();
}

void buildStateMaps(const DarkroomState& state, bool isRaster, QJsonObject& ui, QJsonObject& proto) {
    const auto& p = state.params;
    QJsonObject lookRef;
    lookRef.insert(QStringLiteral("kind"), state.lookKind);
    lookRef.insert(QStringLiteral("id"), state.lookId.isEmpty() ? QJsonValue::Null : QJsonValue(state.lookId));
    ui.insert(QStringLiteral("looks.reference"), lookRef);
    proto.insert(QStringLiteral("looks.reference"), lookRef);
    ui.insert(QStringLiteral("looks.strength"), static_cast<double>(p.lookStrength) * 100.0);
    proto.insert(QStringLiteral("looks.strength"), static_cast<double>(p.lookStrength));

    ui.insert(QStringLiteral("light.exposure"), static_cast<double>(p.exposureEv));
    proto.insert(QStringLiteral("light.exposure"), static_cast<double>(p.exposureEv));
    const QString expMode = (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE)) ? QStringLiteral("scene")
        : (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR) ? QStringLiteral("sensor")
           : (p.exposureMode == static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW) ? QStringLiteral("preview")
              : QStringLiteral("preview_display")));
    ui.insert(QStringLiteral("light.exposure_mode"), expMode);
    proto.insert(QStringLiteral("light.exposure_mode"), expMode);

    ui.insert(QStringLiteral("light.contrast"), static_cast<double>(p.contrast) * 100.0);
    proto.insert(QStringLiteral("light.contrast"), 1.0 + static_cast<double>(p.contrast));
    ui.insert(QStringLiteral("light.highlights"), static_cast<double>(p.highlights) * 100.0);
    proto.insert(QStringLiteral("light.highlights"), -static_cast<double>(p.highlights));
    ui.insert(QStringLiteral("light.shadows"), static_cast<double>(p.shadows) * 100.0);
    proto.insert(QStringLiteral("light.shadows"), static_cast<double>(p.shadows));
    ui.insert(QStringLiteral("light.s_curve"), static_cast<double>(p.sCurve) * 100.0);
    proto.insert(QStringLiteral("light.s_curve"), static_cast<double>(p.sCurve));
    ui.insert(QStringLiteral("tone.black_point"), static_cast<double>(p.blackPoint) * 100.0);
    proto.insert(QStringLiteral("tone.black_point"), static_cast<double>(p.blackPoint) * 100.0);
    ui.insert(QStringLiteral("tone.white_point"), static_cast<double>(p.whitePoint) * 100.0);
    proto.insert(QStringLiteral("tone.white_point"), static_cast<double>(p.whitePoint) * 100.0);
    ui.insert(QStringLiteral("light.curve.apply_to_luminosity"), p.toneCurve.applyToLuminosity);
    proto.insert(QStringLiteral("light.curve.apply_to_luminosity"), p.toneCurve.applyToLuminosity);
    ui.insert(QStringLiteral("light.curve.parametric"), p.toneCurve.parametric.toJson());
    proto.insert(QStringLiteral("light.curve.parametric"), p.toneCurve.parametric.toJson());

    const bool isLegacyRecipe = (state.lookKind == QStringLiteral("recipe") &&
                                 !state.lookId.isEmpty() && !state.hasActiveRecipeOverlay());
    const bool rasterRelativeWb = isRaster && !isLegacyRecipe &&
        (std::abs(p.wbTempKelvin - 6500.0f) > 1e-3f || std::abs(p.wbTint) > 1e-3f);
    const QString wbMode = isRaster
        ? (rasterRelativeWb ? QStringLiteral("relative") : QStringLiteral("none"))
        : ((p.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE))
            ? QStringLiteral("temperature")
            : QStringLiteral("camera"));
    ui.insert(QStringLiteral("color.white_balance.mode"), wbMode);
    proto.insert(QStringLiteral("color.white_balance.mode"), wbMode);
    ui.insert(QStringLiteral("color.white_balance.temperature_kelvin"), static_cast<double>(p.wbTempKelvin));
    proto.insert(QStringLiteral("color.white_balance.temperature_kelvin"), static_cast<double>(p.wbTempKelvin));
    ui.insert(QStringLiteral("color.white_balance.tint"), static_cast<double>(p.wbTint));
    proto.insert(QStringLiteral("color.white_balance.tint"), static_cast<double>(p.wbTint));
    ui.insert(QStringLiteral("color.saturation"), static_cast<double>(p.saturation) * 100.0);
    proto.insert(QStringLiteral("color.saturation"), 1.0 + static_cast<double>(p.saturation));
    ui.insert(QStringLiteral("color.vibrance"), static_cast<double>(p.vibrance) * 100.0);
    proto.insert(QStringLiteral("color.vibrance"), static_cast<double>(p.vibrance) * 100.0);

    ui.insert(QStringLiteral("color.grading.shadows"), p.colorGrading.shadows.toJson());
    ui.insert(QStringLiteral("color.grading.midtones"), p.colorGrading.midtones.toJson());
    ui.insert(QStringLiteral("color.grading.highlights"), p.colorGrading.highlights.toJson());
    ui.insert(QStringLiteral("color.grading.global"), p.colorGrading.global.toJson());
    ui.insert(QStringLiteral("color.grading.blending"), static_cast<double>(p.colorGrading.blending));
    ui.insert(QStringLiteral("color.grading.balance"), static_cast<double>(p.colorGrading.balance));
    proto.insert(QStringLiteral("color.grading.shadows"), p.colorGrading.shadows.toJson());
    proto.insert(QStringLiteral("color.grading.midtones"), p.colorGrading.midtones.toJson());
    proto.insert(QStringLiteral("color.grading.highlights"), p.colorGrading.highlights.toJson());
    proto.insert(QStringLiteral("color.grading.global"), p.colorGrading.global.toJson());
    proto.insert(QStringLiteral("color.grading.blending"), static_cast<double>(p.colorGrading.blending));
    proto.insert(QStringLiteral("color.grading.balance"), static_cast<double>(p.colorGrading.balance));

    for (int i = 0; i < 8; ++i) {
        const QString ch = QLatin1String(kHslChannelNames[i]);
        ui.insert(QStringLiteral("color.hsl.hue.%1").arg(ch), static_cast<double>(p.hsl.hue[i]));
        ui.insert(QStringLiteral("color.hsl.saturation.%1").arg(ch), static_cast<double>(p.hsl.saturation[i]));
        ui.insert(QStringLiteral("color.hsl.lightness.%1").arg(ch), static_cast<double>(p.hsl.lightness[i]));
        proto.insert(QStringLiteral("color.hsl.hue.%1").arg(ch), static_cast<double>(p.hsl.hue[i]));
        proto.insert(QStringLiteral("color.hsl.saturation.%1").arg(ch), static_cast<double>(p.hsl.saturation[i]));
        proto.insert(QStringLiteral("color.hsl.lightness.%1").arg(ch), static_cast<double>(p.hsl.lightness[i]));
    }

    ui.insert(QStringLiteral("detail.sharpening"), static_cast<double>(p.sharpening) * 100.0);
    proto.insert(QStringLiteral("detail.sharpening"), static_cast<double>(p.sharpening));
    ui.insert(QStringLiteral("detail.sharpening.luminance_v2"), p.sharpenV2.luminanceV2);
    ui.insert(QStringLiteral("detail.sharpening.radius"), static_cast<double>(p.sharpenV2.radius));
    ui.insert(QStringLiteral("detail.sharpening.detail"), static_cast<double>(p.sharpenV2.detail));
    ui.insert(QStringLiteral("detail.sharpening.masking"), static_cast<double>(p.sharpenV2.masking));
    ui.insert(QStringLiteral("detail.denoise.raw_level"), p.rawNoiseReduction);
    ui.insert(QStringLiteral("detail.denoise.chroma_mode"), p.chromaDenoise);
    const WaveletDenoiseState wav = p.waveletDenoise.normalized();
    ui.insert(QStringLiteral("detail.denoise.enabled"), wav.enabled);
    ui.insert(QStringLiteral("detail.denoise.luma"), round3(static_cast<double>(wav.luma)));
    ui.insert(QStringLiteral("detail.denoise.chroma"), round3(static_cast<double>(wav.chroma)));
    ui.insert(QStringLiteral("detail.denoise.coarse"), round3(static_cast<double>(wav.coarse)));
    proto.insert(QStringLiteral("detail.denoise.enabled"), wav.enabled);
    proto.insert(QStringLiteral("detail.denoise.luma"), round3(static_cast<double>(wav.luma)));
    proto.insert(QStringLiteral("detail.denoise.chroma"), round3(static_cast<double>(wav.chroma)));
    proto.insert(QStringLiteral("detail.denoise.coarse"), round3(static_cast<double>(wav.coarse)));

    ui.insert(QStringLiteral("effects.clarity"), static_cast<double>(p.effects.clarity));
    ui.insert(QStringLiteral("effects.dehaze"), static_cast<double>(p.effects.dehaze));
    ui.insert(QStringLiteral("effects.texture"), static_cast<double>(p.effects.texture));
    proto.insert(QStringLiteral("effects.clarity"), static_cast<double>(p.effects.clarity));
    proto.insert(QStringLiteral("effects.dehaze"), static_cast<double>(p.effects.dehaze));
    proto.insert(QStringLiteral("effects.texture"), static_cast<double>(p.effects.texture));
    ui.insert(QStringLiteral("effects.vignette.amount"), static_cast<double>(p.effects.vignetteAmount));
    ui.insert(QStringLiteral("effects.grain.amount"), static_cast<double>(p.effects.grainAmount));
    ui.insert(QStringLiteral("effects.halation.amount"), static_cast<double>(p.effects.halationAmount));
    ui.insert(QStringLiteral("effects.bloom.amount"), static_cast<double>(p.effects.bloomAmount));

    ui.insert(QStringLiteral("geometry.crop.x"), p.geometry.cropX);
    ui.insert(QStringLiteral("geometry.crop.y"), p.geometry.cropY);
    ui.insert(QStringLiteral("geometry.crop.width"), p.geometry.cropWidth);
    ui.insert(QStringLiteral("geometry.crop.height"), p.geometry.cropHeight);
    ui.insert(QStringLiteral("geometry.quarter_turns"), p.geometry.quarterTurns);
    ui.insert(QStringLiteral("geometry.flip_horizontal"), p.geometry.flipHorizontal);
    ui.insert(QStringLiteral("geometry.flip_vertical"), p.geometry.flipVertical);
    ui.insert(QStringLiteral("geometry.straighten_degrees"), p.geometry.straightenDegrees);
    ui.insert(QStringLiteral("geometry.perspective.horizontal"), p.geometry.perspectiveHorizontal * 100.0);
    ui.insert(QStringLiteral("geometry.perspective.vertical"), p.geometry.perspectiveVertical * 100.0);
    ui.insert(QStringLiteral("geometry.lens.distortion"), p.lensCorrection.distortion);
    ui.insert(QStringLiteral("geometry.lens.tca"), p.lensCorrection.tca);
    ui.insert(QStringLiteral("geometry.lens.vignetting"), p.lensCorrection.vignetting);
    ui.insert(QStringLiteral("geometry.lens.auto_crop"), p.lensCorrection.autoCrop);
    ui.insert(QStringLiteral("local.masks"), layersWithoutRasterData(p.localMasks));
}

void applySingleAgentField(
    const QString& key,
    const QJsonValue& val,
    DarkroomState& candidate,
    const CatalogRepository& catalog,
    bool diff,
    bool proto,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb,
    const QString& windowId,
    QStringList& clamped
) {
    if (key.startsWith(QStringLiteral("hdr.")) || key == QStringLiteral("local.hdr_camera_ai_enabled")) {
        QJsonObject data;
        data.insert(QStringLiteral("reason"), QStringLiteral("unsupported"));
        data.insert(QStringLiteral("window_id"), windowId);
        throw AgentRpcException(
            AgentRpcErrorCode::Unsupported,
            QStringLiteral("HDR field '%1' is unsupported on SDR Linux session").arg(key),
            data
        );
    }

    auto applyUnit100 = [&](float& field, bool isMult = false, bool invertProto = false) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double uiVal = toUiPercent(num, proto, isMult, invertProto, diff);
        const double curUi = static_cast<double>(field) * 100.0;
        const double nextUi = clampTrack(diff ? (curUi + uiVal) : uiVal, -100.0, 100.0, key, clamped);
        field = static_cast<float>(nextUi / 100.0);
    };

    auto applyPercent100Both = [&](float& field) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double curUi = static_cast<double>(field) * 100.0;
        const double nextUi = clampTrack(diff ? (curUi + num) : num, -100.0, 100.0, key, clamped);
        field = static_cast<float>(nextUi / 100.0);
    };

    auto applyDirectRange = [&](float& field, double lo, double hi, double protoScale = 1.0) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double targetVal = proto ? (num * protoScale) : num;
        const double next = clampTrack(diff ? (static_cast<double>(field) + targetVal) : targetVal, lo, hi, key, clamped);
        field = static_cast<float>(next);
    };

    if (key == QStringLiteral("light.exposure")) applyDirectRange(candidate.params.exposureEv, -5.0, 5.0);
    else if (key == QStringLiteral("light.exposure_mode")) {
        const QString s = val.toString().toLower();
        if (s == QStringLiteral("scene")) candidate.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE);
        else if (s == QStringLiteral("sensor")) candidate.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
        else if (s == QStringLiteral("preview")) candidate.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
        else if (s == QStringLiteral("preview_display")) candidate.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
        else throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Invalid light.exposure_mode"));
    } else if (key == QStringLiteral("light.contrast")) applyUnit100(candidate.params.contrast, true, false);
    else if (key == QStringLiteral("light.highlights")) applyUnit100(candidate.params.highlights, false, true);
    else if (key == QStringLiteral("light.shadows")) applyUnit100(candidate.params.shadows, false, false);
    else if (key == QStringLiteral("light.s_curve")) applyUnit100(candidate.params.sCurve, false, false);
    else if (key == QStringLiteral("tone.black_point")) applyPercent100Both(candidate.params.blackPoint);
    else if (key == QStringLiteral("tone.white_point")) applyPercent100Both(candidate.params.whitePoint);
    else if (key == QStringLiteral("color.saturation")) applyUnit100(candidate.params.saturation, true, false);
    else if (key == QStringLiteral("color.vibrance")) applyPercent100Both(candidate.params.vibrance);
    else if (key == QStringLiteral("color.white_balance.mode")) {
        const QString m = val.toString().toLower();
        if (isRaster) {
            candidate.params.wbMode = 0u;
            if (m == QStringLiteral("camera") || m == QStringLiteral("none")) {
                candidate.params.wbTempKelvin = 6500.0f;
                candidate.params.wbTint = 0.0f;
            }
        } else {
            candidate.params.wbMode = (m == QStringLiteral("temperature") || m == QStringLiteral("relative"))
                ? static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE) : 0u;
        }
    } else if (key == QStringLiteral("color.white_balance.temperature_kelvin")) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double cur = static_cast<double>(candidate.params.wbTempKelvin);
        const double rawNext = (diff && !(cur >= 2000.0 && num >= 2000.0 && num <= 50000.0)) ? (cur + num) : num;
        candidate.params.wbTempKelvin = static_cast<float>(clampTrack(rawNext, 2000.0, 50000.0, key, clamped));
        if (!isRaster) candidate.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
    } else if (key == QStringLiteral("color.white_balance.tint")) {
        applyDirectRange(candidate.params.wbTint, -150.0, 150.0);
        if (!isRaster) candidate.params.wbMode = static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
    } else if (key == QStringLiteral("looks.reference")) applyLookReference(val, candidate, catalog, isRaster, asShotWb);
    else if (key == QStringLiteral("looks.strength")) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double uiVal = proto ? (num * 100.0) : num;
        const double nextUi = clampTrack(diff ? (static_cast<double>(candidate.params.lookStrength) * 100.0 + uiVal) : uiVal, 0.0, 200.0, key, clamped);
        candidate.params.lookStrength = static_cast<float>(nextUi / 100.0);
    } else if (key == QStringLiteral("effects.clarity")) applyDirectRange(candidate.params.effects.clarity, -100.0, 100.0, 1.0);
    else if (key == QStringLiteral("effects.dehaze")) applyDirectRange(candidate.params.effects.dehaze, -100.0, 100.0, 1.0);
    else if (key == QStringLiteral("effects.texture")) applyDirectRange(candidate.params.effects.texture, -100.0, 100.0, 1.0);
    else if (key == QStringLiteral("effects.vignette.amount")) applyDirectRange(candidate.params.effects.vignetteAmount, -100.0, 100.0);
    else if (key == QStringLiteral("effects.grain.amount")) applyDirectRange(candidate.params.effects.grainAmount, 0.0, 100.0);
    else if (key == QStringLiteral("effects.halation.amount")) applyDirectRange(candidate.params.effects.halationAmount, 0.0, 100.0);
    else if (key == QStringLiteral("effects.bloom.amount")) applyDirectRange(candidate.params.effects.bloomAmount, 0.0, 100.0);
    else if (key == QStringLiteral("detail.sharpening")) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double uiVal = proto ? (num * 100.0) : num;
        const double nextUi = clampTrack(diff ? (static_cast<double>(candidate.params.sharpening) * 100.0 + uiVal) : uiVal, 0.0, 200.0, key, clamped);
        candidate.params.sharpening = static_cast<float>(nextUi / 100.0);
    } else if (key == QStringLiteral("detail.sharpening.radius")) applyDirectRange(candidate.params.sharpenV2.radius, 0.5, 3.0);
    else if (key == QStringLiteral("detail.sharpening.detail")) applyDirectRange(candidate.params.sharpenV2.detail, 0.0, 100.0);
    else if (key == QStringLiteral("detail.sharpening.masking")) applyDirectRange(candidate.params.sharpenV2.masking, 0.0, 100.0);
    else if (key == QStringLiteral("detail.sharpening.luminance_v2")) candidate.params.sharpenV2.luminanceV2 = val.toBool(false);
    else if (key == QStringLiteral("color.grading.shadows") && val.isObject()) applyGradingWheelObj(candidate.params.colorGrading.shadows, val.toObject(), diff, key, clamped);
    else if (key == QStringLiteral("color.grading.midtones") && val.isObject()) applyGradingWheelObj(candidate.params.colorGrading.midtones, val.toObject(), diff, key, clamped);
    else if (key == QStringLiteral("color.grading.highlights") && val.isObject()) applyGradingWheelObj(candidate.params.colorGrading.highlights, val.toObject(), diff, key, clamped);
    else if (key == QStringLiteral("color.grading.global") && val.isObject()) applyGradingWheelObj(candidate.params.colorGrading.global, val.toObject(), diff, key, clamped);
    else if (key == QStringLiteral("color.grading.blending")) applyDirectRange(candidate.params.colorGrading.blending, 0.0, 100.0);
    else if (key == QStringLiteral("color.grading.balance")) applyDirectRange(candidate.params.colorGrading.balance, -100.0, 100.0);
    else if (key.startsWith(QStringLiteral("color.hsl."))) {
        const QStringList parts = key.split(QLatin1Char('.'));
        if (parts.size() != 4) throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Invalid HSL key: %1").arg(key));
        const int idx = hslChannelIndex(parts[3]);
        if (idx < 0) throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unknown HSL channel: %1").arg(parts[3]));
        if (parts[2] == QStringLiteral("hue")) applyDirectRange(candidate.params.hsl.hue[idx], -100.0, 100.0);
        else if (parts[2] == QStringLiteral("saturation")) applyDirectRange(candidate.params.hsl.saturation[idx], -100.0, 100.0);
        else if (parts[2] == QStringLiteral("lightness")) applyDirectRange(candidate.params.hsl.lightness[idx], -100.0, 100.0);
        else throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unknown HSL axis: %1").arg(parts[2]));
    } else if (key == QStringLiteral("geometry.straighten_degrees")) {
        const double num = requireFiniteNumber(val, key, clamped);
        candidate.params.geometry.straightenDegrees = clampTrack(diff ? (candidate.params.geometry.straightenDegrees + num) : num, -45.0, 45.0, key, clamped);
    } else if (key == QStringLiteral("geometry.quarter_turns")) {
        const double num = requireFiniteNumber(val, key, clamped);
        const double rem = std::fmod(std::round(num), 4.0);
        const int q = std::isfinite(rem) ? static_cast<int>(rem) : 0;
        candidate.params.geometry.quarterTurns = ((diff ? (candidate.params.geometry.quarterTurns + q) : q) % 4 + 4) % 4;
    } else if (key == QStringLiteral("geometry.flip_horizontal")) candidate.params.geometry.flipHorizontal = val.toBool(false);
    else if (key == QStringLiteral("geometry.flip_vertical")) candidate.params.geometry.flipVertical = val.toBool(false);
    else {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("Unsupported or unknown adjustment field: %1").arg(key));
    }
}

}  // namespace

QString AgentParameterMapper::normalizeFieldAlias(const QString& rawKey) {
    static const std::unordered_map<std::string, const char*> kAliases = {
        {"exposure", "light.exposure"},
        {"exposure_ev", "light.exposure"},
        {"contrast", "light.contrast"},
        {"highlights", "light.highlights"},
        {"shadows", "light.shadows"},
        {"s_curve", "light.s_curve"},
        {"black_point", "tone.black_point"},
        {"blacks", "tone.black_point"},
        {"white_point", "tone.white_point"},
        {"whites", "tone.white_point"},
        {"saturation", "color.saturation"},
        {"vibrance", "color.vibrance"},
        {"temperature", "color.white_balance.temperature_kelvin"},
        {"temperature_kelvin", "color.white_balance.temperature_kelvin"},
        {"wb.temperature_kelvin", "color.white_balance.temperature_kelvin"},
        {"wb.mode", "color.white_balance.mode"},
        {"wb.tint", "color.white_balance.tint"},
        {"tint", "color.white_balance.tint"},
        {"clarity", "effects.clarity"},
        {"dehaze", "effects.dehaze"},
        {"texture", "effects.texture"},
        {"sharpening", "detail.sharpening"},
        {"vignette", "effects.vignette.amount"},
        {"grain", "effects.grain.amount"},
        {"look", "looks.reference"},
        {"look_strength", "looks.strength"},
        {"mask_stack", "local.masks"},
        {"local_masks", "local.masks"},
        {"masks", "local.masks"},
    };
    const std::string key = rawKey.trimmed().toStdString();
    auto it = kAliases.find(key);
    return it == kAliases.end() ? rawKey.trimmed() : QString::fromLatin1(it->second);
}

QJsonObject AgentParameterMapper::buildCapabilitiesPayload(const QString& windowId) {
    QJsonObject groupsObj;
    std::unordered_map<std::string, int> counts;
    for (const auto& f : rawlab::generated::kAllFields) {
        counts[std::string(f.group)] += 1;
    }
    QJsonArray groupNames;
    for (const auto& kv : counts) {
        groupsObj.insert(QString::fromStdString(kv.first), kv.second);
        groupNames.append(QString::fromStdString(kv.first));
    }

    QJsonObject guardrails;
    guardrails.insert(QStringLiteral("clamp_non_finite"), true);
    guardrails.insert(QStringLiteral("jump_confirm_exposure_ev"), kMaxLargeJumpExposureEv);
    guardrails.insert(QStringLiteral("jump_confirm_shadows"), kMaxLargeJumpShadowsUi);

    QJsonObject out;
    out.insert(QStringLiteral("recipe_schema_version"), rawlab::generated::kV25RecipeSchemaVersion);
    out.insert(QStringLiteral("ipc_protocol_version"), rawlab::generated::kIpcProtocolVersion);
    out.insert(QStringLiteral("total_parameters"), static_cast<int>(rawlab::generated::kAllFields.size()));
    out.insert(QStringLiteral("transferable_parameters"), static_cast<int>(rawlab::generated::kTransferFieldIds.size()));
    out.insert(QStringLiteral("local_only_parameters"), static_cast<int>(rawlab::generated::kLocalOnlyFieldIds.size()));
    out.insert(QStringLiteral("groups"), groupNames);
    out.insert(QStringLiteral("group_counts"), groupsObj);
    out.insert(QStringLiteral("supported_modes"), QJsonArray{QStringLiteral("batch"), QStringLiteral("window_takeover")});
    out.insert(
        QStringLiteral("provenance_sources"),
        QJsonArray{
            QStringLiteral("user"),
            QStringLiteral("agent_mcp"),
            QStringLiteral("agent_cli"),
            QStringLiteral("agent_assistant")
        }
    );
    out.insert(QStringLiteral("supports_local_masks"), true);
    out.insert(QStringLiteral("supports_hdr"), false);
    out.insert(QStringLiteral("guardrails"), guardrails);
    out.insert(QStringLiteral("window_id"), windowId);
    return out;
}

QJsonObject AgentParameterMapper::snapshotStatePayload(
    const DarkroomState& state,
    const QString& activePhotoPath,
    const QString& windowId,
    bool isRaw,
    bool takeoverLocked,
    const QString& activeSessionId
) {
    QJsonObject stateUi;
    QJsonObject stateProto;
    buildStateMaps(state, !isRaw || state.params.rasterInput, stateUi, stateProto);

    const QJsonValue photoPath = activePhotoPath.isEmpty() ? QJsonValue::Null : QJsonValue(activePhotoPath);
    QJsonObject out;
    out.insert(QStringLiteral("window_id"), windowId);
    out.insert(QStringLiteral("photo_path"), photoPath);
    out.insert(QStringLiteral("active_photo_path"), photoPath);  // 旧字段名，保持兼容
    out.insert(QStringLiteral("has_photo"), !activePhotoPath.isEmpty());
    out.insert(QStringLiteral("rendition"), QStringLiteral("sdr"));
    out.insert(QStringLiteral("is_raw"), isRaw);
    out.insert(QStringLiteral("look_kind"), state.lookKind);
    out.insert(QStringLiteral("look_id"), state.lookId.isEmpty() ? QJsonValue::Null : QJsonValue(state.lookId));
    out.insert(
        QStringLiteral("recipe_overlay"),
        state.hasActiveRecipeOverlay() ? QJsonValue(state.recipeOverlay->toJson()) : QJsonValue::Null
    );
    out.insert(QStringLiteral("takeover_locked"), takeoverLocked);
    out.insert(
        QStringLiteral("active_session_id"),
        activeSessionId.isEmpty() ? QJsonValue::Null : QJsonValue(activeSessionId)
    );
    out.insert(QStringLiteral("state_ui"), stateUi);
    out.insert(QStringLiteral("state_protocol"), stateProto);
    return out;
}

void AgentParameterMapper::addMaskStack(QJsonObject& changes, const QJsonValue& list, const LocalMaskStackState&) {
    bool hasAnyMaskKey = false;
    bool hasOtherNonNull = false;
    for (auto it = changes.constBegin(); it != changes.constEnd(); ++it) {
        if (normalizeFieldAlias(it.key()) == QStringLiteral("local.masks")) {
            hasAnyMaskKey = true;
            if (!it.value().isNull()) hasOtherNonNull = true;
        }
    }
    if (list.isNull()) {
        if (!hasAnyMaskKey) changes.insert(QStringLiteral("local.masks"), list);
        return;
    }
    if (hasOtherNonNull) {
        for (const auto& alias : {QStringLiteral("mask_stack"), QStringLiteral("local.masks"),
                                  QStringLiteral("local_masks"), QStringLiteral("masks")}) {
            if (!changes.contains(alias) || changes.value(alias).isNull()) {
                changes.insert(alias, list);
                return;
            }
        }
        return;
    }
    changes.insert(QStringLiteral("local.masks"), list);
}

AgentApplyResult AgentParameterMapper::applyChanges(
    const QJsonObject& rawChanges,
    DarkroomState& inOutState,
    const CatalogRepository& catalog,
    const QString& mode,
    const QString& units,
    bool confirmLargeJump,
    bool isRaster,
    std::optional<std::pair<double, double>> asShotWb,
    const QString& windowId,
    const LocalMaskStackState* knownMasks,
    std::optional<bool> waveletAvailable,
    bool aiDenoisePreparing
) {
    const bool diff = isDiffMode(mode);
    const bool proto = isProtocolUnits(units);
    const bool isReplace = !diff && mode.trimmed().toLower() == QStringLiteral("replace");

    DarkroomState candidate = inOutState;
    if (isReplace) {
        // replace 只重置全局调色，不丢用户已做的蒙版、污点修复、几何、镜头校正、降噪与处理身份。
        DarkroomState source = inOutState;
        if (source.hasActiveRecipeOverlay()) {
            clearMasterRecipeFromState(source, isRaster, asShotWb);
        }
        DarkroomState neutral;
        neutral.params.processingVersion = source.params.processingVersion;
        neutral.params.exposureMode = source.params.exposureMode;
        neutral.params.x3fMode = source.params.x3fMode;
        neutral.params.rawDetail = source.params.rawDetail;
        neutral.params.rasterInput = isRaster;
        neutral.params.x3fInput = source.params.x3fInput;
        neutral.params.captureSharpening = source.params.captureSharpening;
        neutral.params.exportColorSpace = source.params.exportColorSpace;
        neutral.params.tiffCompression = source.params.tiffCompression;
        neutral.params.outputSharpening = source.params.outputSharpening;
        neutral.params.outputLongEdge = source.params.outputLongEdge;
        neutral.params.waveletDenoise = source.params.waveletDenoise;
        neutral.params.aiDenoiseEnabled = source.params.aiDenoiseEnabled;
        neutral.params.aiDenoiseStrength = source.params.aiDenoiseStrength;
        neutral.params.aiDenoiseQuality = source.params.aiDenoiseQuality;
        neutral.params.geometry = source.params.geometry;
        neutral.params.lensCorrection = source.params.lensCorrection;
        neutral.params.localMasks = source.params.localMasks;
        neutral.params.spotHeal = source.params.spotHeal;
        neutral.opticalDiffusion = source.opticalDiffusion;
        neutral.filmEmulsion = source.filmEmulsion;
        neutral.preservedWrapper = source.preservedWrapper;
        neutral.preservedState = source.preservedState;
        neutral.preservedSettings = source.preservedSettings;
        neutral.preservedUnknownSlices = source.preservedUnknownSlices;
        if (!isRaster && asShotWb.has_value()) {
            neutral.params.wbTempKelvin = static_cast<float>(asShotWb->first);
            neutral.params.wbTint = static_cast<float>(asShotWb->second);
        }
        candidate = neutral;
    }

    const double baseExposureEv = static_cast<double>(inOutState.params.exposureEv);
    const double baseShadowsUi = static_cast<double>(inOutState.params.shadows) * 100.0;

    QStringList applied;
    QStringList clamped;

    const AgentMaskEditResolution maskRes = resolveAgentMaskEdit(rawChanges, inOutState.params.localMasks, knownMasks);
    if (maskRes.isRefused()) {
        // 规则 6：蒙版部分被拒时只跳过蒙版、保留原有蒙版，其余调整字段照常应用。
        clamped.append(QStringLiteral("local.masks"));
    } else if (maskRes.hadMaskPart && maskRes.hasChanges()) {
        candidate.params.localMasks = maskRes.stack;
        applied.append(QStringLiteral("local.masks"));
    }

    QStringList orderedKeys;
    for (auto it = rawChanges.constBegin(); it != rawChanges.constEnd(); ++it) orderedKeys.append(it.key());
    std::stable_partition(orderedKeys.begin(), orderedKeys.end(), [](const QString& k) {
        return normalizeFieldAlias(k) == QStringLiteral("looks.reference");
    });
    for (const QString& rawKey : orderedKeys) {
        const QString key = normalizeFieldAlias(rawKey);
        if (key == QStringLiteral("local.masks") || isWaveletDenoiseField(key)) continue;
        if (isRaster && candidate.lookKind == QStringLiteral("recipe") &&
            !candidate.hasActiveRecipeOverlay() &&
            key.startsWith(QStringLiteral("color.white_balance."))) {
            clamped.append(key);
            continue;
        }
        applySingleAgentField(key, rawChanges.value(rawKey), candidate, catalog, diff, proto, isRaster, asShotWb, windowId, clamped);
        applied.append(key);
    }
    applyWaveletDenoiseBatch(rawChanges, candidate, diff, isRaster, waveletAvailable, aiDenoisePreparing, applied, clamped);

    const double expDelta = static_cast<double>(candidate.params.exposureEv) - baseExposureEv;
    const double shDelta = (static_cast<double>(candidate.params.shadows) * 100.0) - baseShadowsUi;
    if (!confirmLargeJump &&
        (std::abs(expDelta) > kMaxLargeJumpExposureEv || std::abs(shDelta) > kMaxLargeJumpShadowsUi)) {
        QJsonArray reasons;
        if (std::abs(expDelta) > kMaxLargeJumpExposureEv) {
            reasons.append(QStringLiteral("exposure_delta_exceeds_2.0_ev"));
        }
        if (std::abs(shDelta) > kMaxLargeJumpShadowsUi) {
            reasons.append(QStringLiteral("shadows_delta_exceeds_55_ui"));
        }
        QJsonObject data;
        data.insert(QStringLiteral("reason"), QStringLiteral("jump_confirmation_required"));
        data.insert(QStringLiteral("window_id"), windowId);
        data.insert(QStringLiteral("reasons"), reasons);
        data.insert(QStringLiteral("exposure_delta_ev"), expDelta);
        data.insert(QStringLiteral("shadows_delta_ui"), shDelta);
        throw AgentRpcException(
            AgentRpcErrorCode::JumpConfirmationRequired,
            QStringLiteral("Adjustment exceeds single-step large-jump guardrail; resend with confirm_large_jump=true"),
            data
        );
    }

    inOutState = std::move(candidate);
    applied.removeDuplicates();
    applied.sort();
    clamped.removeDuplicates();
    clamped.sort();

    AgentApplyResult res;
    res.appliedFields = std::move(applied);
    res.clampedFields = std::move(clamped);
    res.exposureDeltaEv = expDelta;
    res.shadowsDeltaUi = shDelta;
    if (maskRes.hadMaskPart) {
        res.maskEditReply = maskRes.replyObject();
        res.maskRefused = maskRes.isRefused();
        res.maskRefusalReason = maskRes.reasonWireString();
        res.maskRefusalDetail = maskRes.detail;
        res.maskRefusalUi = maskRes.uiRefusal();
    }
    return res;
}

}  // namespace rawlab
