#include "../EditStoreBridge.h"
#include "../../Workspace/PhotoFileIdentity.h"
#include "sony2fuji_c.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace rawlab {

namespace detail_store {
void parseDetailEffectsFromSettings(const QJsonObject& settings, bool isCanonicalV2, SdrDevelopParams& outParams);
void writeDetailEffectsToSettings(const SdrDevelopParams& params, bool isRaster, bool isX3f, QJsonObject& settings);
}  // namespace detail_store

namespace curve_color_store {
void parseCurveColorFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams);
void writeCurveColorToSettings(const DarkroomState& state, QJsonObject& settings);
}  // namespace curve_color_store

namespace geometry_optics_store {
void parseGeometryOpticsFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams);
void writeGeometryOpticsToSettings(const DarkroomState& state, bool isRaster, QJsonObject& settings);
}  // namespace geometry_optics_store

namespace local_tools_store {
void parseLocalToolsFromSettings(const QJsonObject& settings, SdrDevelopParams& outParams);
void writeLocalToolsToSettings(const DarkroomState& state, QJsonObject& settings);
}  // namespace local_tools_store

namespace edit_store_detail {
namespace {

QString exposureModeToCn(uint32_t mode) {
    switch (static_cast<sony2fuji_raw_exposure_mode>(mode)) {
        case SONY2FUJI_EXPOSURE_SCENE: return QStringLiteral("标准显影");
        case SONY2FUJI_EXPOSURE_SENSOR: return QStringLiteral("传感器基准");
        case SONY2FUJI_EXPOSURE_PREVIEW: return QStringLiteral("匹配内嵌预览");
        case SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY:
        default: return QStringLiteral("preview_display");
    }
}

uint32_t exposureModeFromJson(const QJsonValue& v) {
    if (v.isString()) {
        const QString s = v.toString();
        if (s == QStringLiteral("标准显影") || s == QStringLiteral("scene")) {
            return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE);
        }
        if (s == QStringLiteral("传感器基准") || s == QStringLiteral("sensor")) {
            return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
        }
        if (s == QStringLiteral("preview_display")) {
            return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
        }
        return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    }
    if (v.isDouble()) {
        const int iv = v.toInt(1);
        if (iv == 0) return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE);
        if (iv == 2) return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
        if (iv == 3) return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY);
    }
    return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
}

void unwrapPreservedUnknownSlices(
    DarkroomState& outState,
    const QSet<QString>& wrapperKnown,
    const QSet<QString>& stateKnown
) {
    if (outState.preservedUnknownSlices.isEmpty()) {
        return;
    }
    if (outState.preservedUnknownSlices.value(QStringLiteral("settings")).isObject()) {
        const QJsonObject unkSet = outState.preservedUnknownSlices.value(QStringLiteral("settings")).toObject();
        for (auto it = unkSet.constBegin(); it != unkSet.constEnd(); ++it) {
            if (!outState.preservedSettings.contains(it.key())) {
                outState.preservedSettings.insert(it.key(), it.value());
            }
        }
        outState.preservedUnknownSlices.remove(QStringLiteral("settings"));
    }
    if (outState.preservedUnknownSlices.value(QStringLiteral("record")).isObject()) {
        const QJsonObject unkState = outState.preservedUnknownSlices.value(QStringLiteral("record")).toObject();
        for (auto it = unkState.constBegin(); it != unkState.constEnd(); ++it) {
            if (!stateKnown.contains(it.key()) && !outState.preservedState.contains(it.key())) {
                outState.preservedState.insert(it.key(), it.value());
            }
        }
        outState.preservedUnknownSlices.remove(QStringLiteral("record"));
    }
    const QStringList keys = outState.preservedUnknownSlices.keys();
    for (const QString& key : keys) {
        QString unwrapped;
        if (key.startsWith(QStringLiteral("record_"))) {
            unwrapped = key.mid(7);
        } else if (key.startsWith(QStringLiteral("wrapper_"))) {
            unwrapped = key.mid(8);
        }
        if (!unwrapped.isEmpty() && !wrapperKnown.contains(unwrapped)) {
            if (!outState.preservedWrapper.contains(unwrapped)) {
                outState.preservedWrapper.insert(unwrapped, outState.preservedUnknownSlices.value(key));
            }
            outState.preservedUnknownSlices.remove(key);
        }
    }
}

}  // namespace

bool hasOrthogonalSettings(const QJsonObject& settings) {
    static const QSet<QString> kManagedKeys = {
        QStringLiteral("processing"), QStringLiteral("rawDetail"), QStringLiteral("captureSharpening"),
        QStringLiteral("x3fMode"), QStringLiteral("exposureMode"), QStringLiteral("exposure"),
        QStringLiteral("temperature"), QStringLiteral("tint"), QStringLiteral("whiteBalanceMode"),
        QStringLiteral("strength"), QStringLiteral("contrast"), QStringLiteral("highlights"),
        QStringLiteral("shadows"), QStringLiteral("toneCurve"), QStringLiteral("saturation"),
        QStringLiteral("toneControls"), QStringLiteral("opticalDiffusion"), QStringLiteral("filmEmulsion"),
        QStringLiteral("masterRecipeID"), QStringLiteral("masterRecipeSettingsVersion"),
        QStringLiteral("recipeOverlay"),
        QStringLiteral("supportsRawNoiseReduction"), QStringLiteral("settingsVersion"),
        QStringLiteral("lutID"), QStringLiteral("lutStrength"),
        QStringLiteral("sharpening"), QStringLiteral("sharpenV2"), QStringLiteral("rawNoiseReduction"),
        QStringLiteral("chromaNoiseReduction"), QStringLiteral("displayChromaDenoise"),
        QStringLiteral("waveletNoiseReduction"), QStringLiteral("denoise"), QStringLiteral("aiDenoiseEnabled"),
        QStringLiteral("aiDenoiseBlend"), QStringLiteral("aiDenoiseMode"),
        QStringLiteral("atmosphere"), QStringLiteral("photoEffects"), QStringLiteral("filmOptics"),
        QStringLiteral("toneCurveConfig"), QStringLiteral("colorGrading"), QStringLiteral("hsl"),
        QStringLiteral("geometry"), QStringLiteral("lensCorrection"), QStringLiteral("lens_correction"),
        QStringLiteral("localMasks"), QStringLiteral("local_masks"),
        QStringLiteral("spotHeal"), QStringLiteral("spot_heal"), QStringLiteral("schemaVersion")
    };
    for (auto it = settings.constBegin(); it != settings.constEnd(); ++it) {
        if (it.key() == QStringLiteral("schemaVersion")) {
            // 28 和 27 只因图像蒙版写入；蒙版删掉后它们不代表还有内容要保留。
            const int version = it.value().toInt(0);
            if (version > 22 && version != 27 && version != 28) return true;
        } else if (!kManagedKeys.contains(it.key())) {
            return true;
        }
    }
    return false;
}

void parseRecordIntoDarkroomState(
    const QJsonObject& record,
    const CatalogRepository& catalog,
    DarkroomState& outState
) {
    static const QSet<QString> kWrapperKnown = {
        QStringLiteral("identity"), QStringLiteral("state"), QStringLiteral("unknown_slices"),
        QStringLiteral("updated_at_ms"), QStringLiteral("source_kind"), QStringLiteral("source_note"),
        QStringLiteral("source_timestamp_ms"), QStringLiteral("provenance"), QStringLiteral("photo_key"),
        QStringLiteral("platform_kind"), QStringLiteral("raw_unusable_blob"), QStringLiteral("is_unusable"),
        QStringLiteral("deleted_tombstone")
    };
    static const QSet<QString> kStateKnown = {
        QStringLiteral("filmID"), QStringLiteral("masterRecipeID"), QStringLiteral("settings")
    };

    outState = DarkroomState{};
    outState.params.processingVersion = kUnversionedRecordProcessingVersion;
    for (auto it = record.constBegin(); it != record.constEnd(); ++it) {
        if (!kWrapperKnown.contains(it.key())) {
            outState.preservedWrapper.insert(it.key(), it.value());
        }
    }
    if (record.value(QStringLiteral("unknown_slices")).isObject()) {
        outState.preservedUnknownSlices = record.value(QStringLiteral("unknown_slices")).toObject();
    }

    const QJsonObject stateObj = record.value(QStringLiteral("state")).toObject();
    for (auto it = stateObj.constBegin(); it != stateObj.constEnd(); ++it) {
        if (!kStateKnown.contains(it.key())) {
            outState.preservedState.insert(it.key(), it.value());
        }
    }

    const QJsonObject settings = stateObj.value(QStringLiteral("settings")).toObject();
    outState.preservedSettings = settings;
    unwrapPreservedUnknownSlices(outState, kWrapperKnown, kStateKnown);

    const QString filmId = stateObj.value(QStringLiteral("filmID")).toString();
    QString recipeId = stateObj.value(QStringLiteral("masterRecipeID")).toString();
    if (recipeId.isEmpty()) {
        recipeId = settings.value(QStringLiteral("masterRecipeID")).toString();
    }

    if (!recipeId.isEmpty()) {
        outState.lookKind = QStringLiteral("recipe");
        outState.lookId = recipeId;
        outState.masterRecipeSettingsVersion = settings.value(QStringLiteral("masterRecipeSettingsVersion")).toInt(5);
        if (settings.value(QStringLiteral("recipeOverlay")).isObject()) {
            const auto ov = RecipeOverlayState::fromJson(settings.value(QStringLiteral("recipeOverlay")).toObject());
            if (ov.has_value() && ov->validFor(recipeId)) {
                outState.recipeOverlay = ov;
            }
        }
    } else if (!filmId.isEmpty()) {
        outState.lookKind = QStringLiteral("builtin");
        outState.lookId = filmId;
        if (const BundledLookInfo* look = catalog.findBundledLook(filmId)) {
            outState.lookId = look->id;
            outState.params.lookPath = look->lutPath.toStdString();
        } else if (filmId.startsWith(QStringLiteral("recipe-lut:")) && !catalog.assetsRoot().isEmpty()) {
            if (const MasterRecipeInfo* mr = catalog.findMasterRecipe(filmId.mid(11))) {
                const QString lf = !mr->lutFileName.isEmpty() ? mr->lutFileName : mr->legacyLutFileName;
                const QString p = QDir(catalog.assetsRoot()).filePath(QStringLiteral("RawLabMac/Resources/MasterRecipes/%1").arg(lf));
                if (!lf.isEmpty() && QFileInfo::exists(p)) outState.params.lookPath = QDir::cleanPath(p).toStdString();
            }
        }
    }

    if (settings.value(QStringLiteral("processing")).isObject()) {
        const int pv = settings.value(QStringLiteral("processing")).toObject().value(QStringLiteral("version")).toInt(static_cast<int>(kUnversionedRecordProcessingVersion));
        outState.params.processingVersion = static_cast<uint32_t>(std::clamp(pv, 1, static_cast<int>(kMaxProcessingVersion)));
    }
    if (settings.contains(QStringLiteral("rawDetail")) && settings.value(QStringLiteral("rawDetail")).isBool()) {
        outState.params.rawDetail = settings.value(QStringLiteral("rawDetail")).toBool(true);
    }
    if (settings.value(QStringLiteral("x3fMode")).isString()) {
        const QString xm = settings.value(QStringLiteral("x3fMode")).toString();
        outState.params.x3fMode = (xm == QStringLiteral("normal-v1") || xm == QStringLiteral("normal"))
            ? static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL)
            : static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY);
    }
    if (settings.contains(QStringLiteral("exposureMode"))) {
        outState.params.exposureMode = exposureModeFromJson(settings.value(QStringLiteral("exposureMode")));
    } else {
        outState.params.exposureMode = static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    }

    const bool isCanonicalV2 = (settings.value(QStringLiteral("settingsVersion")).toInt(0) == 2);
    auto readPctDelta = [&](const QString& key, bool isMult, bool invertSign) -> float {
        if (!settings.contains(key)) return 0.0f;
        const double raw = settings.value(key).toDouble(isMult && isCanonicalV2 ? 1.0 : 0.0);
        if (isCanonicalV2) {
            const double d = isMult ? (raw - 1.0) : (invertSign ? -raw : raw);
            return static_cast<float>(std::clamp(d, -1.0, 1.0));
        }
        return static_cast<float>(std::clamp(raw / 100.0, -1.0, 1.0));
    };

    outState.params.exposureEv = static_cast<float>(std::clamp(settings.value(QStringLiteral("exposure")).toDouble(0.0), -5.0, 5.0));
    outState.params.contrast = readPctDelta(QStringLiteral("contrast"), true, false);
    outState.params.highlights = readPctDelta(QStringLiteral("highlights"), false, true);
    outState.params.shadows = readPctDelta(QStringLiteral("shadows"), false, false);
    outState.params.sCurve = readPctDelta(QStringLiteral("toneCurve"), false, false);
    outState.params.saturation = readPctDelta(QStringLiteral("saturation"), true, false);
    outState.params.lookStrength = static_cast<float>(std::clamp(settings.value(QStringLiteral("strength")).toDouble(1.0), 0.0, 2.0));

    const QString wbStr = settings.value(QStringLiteral("whiteBalanceMode")).toString();
    const bool isCustomWb = (wbStr == QStringLiteral("自定义") || wbStr == QStringLiteral("custom") ||
                             wbStr == QStringLiteral("temperature") || wbStr == QStringLiteral("relative"));
    outState.params.wbMode = isCustomWb ? static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE) : 0u;
    outState.params.wbTempKelvin = static_cast<float>(std::clamp(settings.value(QStringLiteral("temperature")).toDouble(6500.0), 2000.0, 50000.0));
    outState.params.wbTint = static_cast<float>(std::clamp(settings.value(QStringLiteral("tint")).toDouble(0.0), -150.0, 150.0));

    if (settings.value(QStringLiteral("toneControls")).isObject()) {
        const QJsonObject tc = settings.value(QStringLiteral("toneControls")).toObject();
        outState.params.blackPoint = static_cast<float>(std::clamp(tc.value(QStringLiteral("blackPoint")).toDouble(0.0) / 100.0, -1.0, 1.0));
        outState.params.whitePoint = static_cast<float>(std::clamp(tc.value(QStringLiteral("whitePoint")).toDouble(0.0) / 100.0, -1.0, 1.0));
        outState.params.vibrance = static_cast<float>(std::clamp(tc.value(QStringLiteral("vibrance")).toDouble(0.0) / 100.0, -1.0, 1.0));
    }
    if (settings.value(QStringLiteral("opticalDiffusion")).isObject()) {
        outState.opticalDiffusion = AnalogDiffusionState::fromJson(settings.value(QStringLiteral("opticalDiffusion")).toObject());
    }
    if (settings.value(QStringLiteral("filmEmulsion")).isObject()) {
        outState.filmEmulsion = AnalogFilmState::fromJson(settings.value(QStringLiteral("filmEmulsion")).toObject());
    }
    detail_store::parseDetailEffectsFromSettings(settings, isCanonicalV2, outState.params);
    curve_color_store::parseCurveColorFromSettings(settings, outState.params);
    geometry_optics_store::parseGeometryOpticsFromSettings(settings, outState.params);
    local_tools_store::parseLocalToolsFromSettings(settings, outState.params);
}

QJsonObject buildMergedMacRecord(
    const PosixFileIdentity& identity,
    const DarkroomState& state,
    bool isRaster
) {
    QJsonObject settings = state.preservedSettings;
    QJsonObject proc;
    proc.insert(QStringLiteral("family"), QStringLiteral("rawlab"));
    proc.insert(QStringLiteral("quality"), QStringLiteral("standard"));
    proc.insert(QStringLiteral("version"), static_cast<int>(state.params.processingVersion));
    settings.insert(QStringLiteral("processing"), proc);

    const bool isX3f = state.params.x3fInput || identity.path.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    detail_store::writeDetailEffectsToSettings(state.params, isRaster, isX3f, settings);
    settings.insert(
        QStringLiteral("x3fMode"),
        state.params.x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL) ? QStringLiteral("normal-v1") : QStringLiteral("legacy")
    );
    settings.insert(QStringLiteral("exposureMode"), exposureModeToCn(isRaster ? 2u : state.params.exposureMode));
    settings.insert(QStringLiteral("exposure"), static_cast<double>(state.params.exposureEv));
    settings.insert(QStringLiteral("temperature"), static_cast<double>(state.params.wbTempKelvin));
    settings.insert(QStringLiteral("tint"), static_cast<double>(state.params.wbTint));
    const bool customWb = (state.params.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE)) ||
                          (isRaster && (std::abs(state.params.wbTempKelvin - 6500.0f) > 1e-3f || std::abs(state.params.wbTint) > 1e-3f));
    settings.insert(QStringLiteral("whiteBalanceMode"), customWb ? QStringLiteral("自定义") : QStringLiteral("拍摄时设置"));
    settings.insert(QStringLiteral("strength"), static_cast<double>(state.params.lookStrength));
    settings.insert(QStringLiteral("contrast"), static_cast<double>(state.params.contrast) * 100.0);
    settings.insert(QStringLiteral("highlights"), static_cast<double>(state.params.highlights) * 100.0);
    settings.insert(QStringLiteral("shadows"), static_cast<double>(state.params.shadows) * 100.0);
    settings.insert(QStringLiteral("toneCurve"), static_cast<double>(state.params.sCurve) * 100.0);
    settings.insert(QStringLiteral("saturation"), static_cast<double>(state.params.saturation) * 100.0);
    curve_color_store::writeCurveColorToSettings(state, settings);
    geometry_optics_store::writeGeometryOpticsToSettings(state, isRaster, settings);
    local_tools_store::writeLocalToolsToSettings(state, settings);
    settings.insert(QStringLiteral("supportsRawNoiseReduction"), !isRaster);
    const int storedRecipeVer =
        (state.lookKind == QStringLiteral("recipe") && !state.hasActiveRecipeOverlay() && state.masterRecipeSettingsVersion >= 6)
            ? 5
            : state.masterRecipeSettingsVersion;
    settings.insert(QStringLiteral("masterRecipeSettingsVersion"), storedRecipeVer);
    if (state.hasActiveRecipeOverlay()) {
        settings.insert(QStringLiteral("recipeOverlay"), state.recipeOverlay->toJson());
    } else {
        settings.remove(QStringLiteral("recipeOverlay"));
    }
    settings.remove(QStringLiteral("settingsVersion"));
    settings.remove(QStringLiteral("lutID"));
    settings.remove(QStringLiteral("lutStrength"));
    // 这里只编辑 SDR 底图。记录若仍标成 HDR，其他客户端会打开旧的 HDR 调整，看不到这次编辑；HDR 数值保留。
    QJsonObject hdr = settings.value(QStringLiteral("hdr")).toObject();
    if (isRaster && hdr.value(QStringLiteral("mode")).toString() == QStringLiteral("hdr")) {
        hdr.insert(QStringLiteral("mode"), QStringLiteral("sdr"));
        settings.insert(QStringLiteral("hdr"), hdr);
    }

    if (std::abs(state.params.blackPoint) > 1e-6f ||
        std::abs(state.params.whitePoint) > 1e-6f ||
        std::abs(state.params.vibrance) > 1e-6f) {
        QJsonObject tc;
        tc.insert(QStringLiteral("blackPoint"), static_cast<double>(state.params.blackPoint) * 100.0);
        tc.insert(QStringLiteral("whitePoint"), static_cast<double>(state.params.whitePoint) * 100.0);
        tc.insert(QStringLiteral("vibrance"), static_cast<double>(state.params.vibrance) * 100.0);
        settings.insert(QStringLiteral("toneControls"), tc);
    } else {
        settings.remove(QStringLiteral("toneControls"));
    }

    if (!state.opticalDiffusion.isDefault()) {
        settings.insert(QStringLiteral("opticalDiffusion"), state.opticalDiffusion.toJson());
    } else {
        settings.remove(QStringLiteral("opticalDiffusion"));
    }
    if (!state.filmEmulsion.isDefault()) {
        settings.insert(QStringLiteral("filmEmulsion"), state.filmEmulsion.toJson());
    } else {
        settings.remove(QStringLiteral("filmEmulsion"));
    }

    QJsonObject stateObj = state.preservedState;
    if (state.lookKind == QStringLiteral("recipe") && !state.lookId.isEmpty()) {
        stateObj.insert(QStringLiteral("filmID"), QString());
        stateObj.insert(QStringLiteral("masterRecipeID"), state.lookId);
        settings.insert(QStringLiteral("masterRecipeID"), state.lookId);
    } else if (state.lookKind == QStringLiteral("builtin") && !state.lookId.isEmpty()) {
        stateObj.insert(QStringLiteral("filmID"), state.lookId);
        stateObj.insert(QStringLiteral("masterRecipeID"), QJsonValue::Null);
        settings.remove(QStringLiteral("masterRecipeID"));
    } else {
        stateObj.insert(QStringLiteral("filmID"), QString());
        stateObj.insert(QStringLiteral("masterRecipeID"), QJsonValue::Null);
        settings.remove(QStringLiteral("masterRecipeID"));
    }
    stateObj.insert(QStringLiteral("settings"), settings);

    QJsonObject record = state.preservedWrapper;
    record.insert(QStringLiteral("identity"), identityToJson(identity));
    record.insert(QStringLiteral("state"), stateObj);
    if (!state.preservedUnknownSlices.isEmpty()) {
        QJsonObject unk = state.preservedUnknownSlices;
        unk.remove(QStringLiteral("raw_bridge_slice"));
        if (!unk.isEmpty()) {
            record.insert(QStringLiteral("unknown_slices"), unk);
        }
    }
    return record;
}

}  // namespace edit_store_detail
}  // namespace rawlab
