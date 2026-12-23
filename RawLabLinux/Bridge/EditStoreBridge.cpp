#include "EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits.h>
#include <sys/stat.h>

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

namespace {

inline constexpr int64_t kAppleReferenceEpochOffset = 978307200LL;
inline constexpr int kJsonMirrorMaxRecords = 128;

struct PosixFileIdentity {
    QString path;
    qint64 size = 0;
    double modifiedCf = 0.0;
    quint64 fileNumber = 0u;
    bool valid = false;
};

PosixFileIdentity readPosixFileIdentity(const QString& rawPath) {
    PosixFileIdentity out;
    const QByteArray utf8 = rawPath.toUtf8();
    char resolved[PATH_MAX];
    if (::realpath(utf8.constData(), resolved) == nullptr) return out;
    struct stat st {};
    if (::stat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) return out;
    out.path = QString::fromUtf8(resolved);
    out.size = static_cast<qint64>(st.st_size);
    out.modifiedCf = static_cast<double>(static_cast<int64_t>(st.st_mtim.tv_sec) - kAppleReferenceEpochOffset) +
                     (static_cast<double>(st.st_mtim.tv_nsec) / 1e9);
    out.fileNumber = static_cast<quint64>(st.st_ino);
    out.valid = true;
    return out;
}

QJsonObject identityToJson(const PosixFileIdentity& id) {
    QJsonObject obj;
    obj.insert(QStringLiteral("fileNumber"), static_cast<qint64>(id.fileNumber));
    obj.insert(QStringLiteral("modified"), id.modifiedCf);
    obj.insert(QStringLiteral("path"), id.path);
    obj.insert(QStringLiteral("size"), id.size);
    return obj;
}

bool sameFileIdentity(const QJsonObject& stored, const PosixFileIdentity& current) {
    if (!current.valid || stored.isEmpty()) return true;
    if (stored.contains(QStringLiteral("size")) &&
        stored.value(QStringLiteral("size")).toVariant().toLongLong() != current.size) return false;
    if (stored.contains(QStringLiteral("fileNumber")) &&
        stored.value(QStringLiteral("fileNumber")).toVariant().toULongLong() != current.fileNumber) return false;
    if (stored.contains(QStringLiteral("modified")) &&
        std::abs(stored.value(QStringLiteral("modified")).toDouble(current.modifiedCf) - current.modifiedCf) > 1.0) return false;
    return true;
}

QString exposureModeToCn(uint32_t mode) {
    switch (static_cast<sony2fuji_raw_exposure_mode>(mode)) {
        case SONY2FUJI_EXPOSURE_SCENE: return QStringLiteral("标准显影");
        case SONY2FUJI_EXPOSURE_SENSOR: return QStringLiteral("传感器基准");
        case SONY2FUJI_EXPOSURE_PREVIEW:
        default: return QStringLiteral("匹配内嵌预览");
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
        return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
    }
    if (v.isDouble()) {
        const int iv = v.toInt(1);
        if (iv == 0) return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SCENE);
        if (iv == 2) return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_SENSOR);
    }
    return static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW);
}

QByteArray sha256OfFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
}

bool hasOrthogonalSettings(const QJsonObject& settings) {
    static const QSet<QString> kManagedKeys = {
        QStringLiteral("processing"), QStringLiteral("rawDetail"), QStringLiteral("captureSharpening"),
        QStringLiteral("x3fMode"), QStringLiteral("exposureMode"), QStringLiteral("exposure"),
        QStringLiteral("temperature"), QStringLiteral("tint"), QStringLiteral("whiteBalanceMode"),
        QStringLiteral("strength"), QStringLiteral("contrast"), QStringLiteral("highlights"),
        QStringLiteral("shadows"), QStringLiteral("toneCurve"), QStringLiteral("saturation"),
        QStringLiteral("toneControls"), QStringLiteral("opticalDiffusion"), QStringLiteral("filmEmulsion"),
        QStringLiteral("masterRecipeID"), QStringLiteral("masterRecipeSettingsVersion"),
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
        const int pv = settings.value(QStringLiteral("processing")).toObject().value(QStringLiteral("version")).toInt(4);
        outState.params.processingVersion = static_cast<uint32_t>(std::clamp(pv, 1, 4));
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
    settings.insert(QStringLiteral("masterRecipeSettingsVersion"), state.masterRecipeSettingsVersion);
    settings.remove(QStringLiteral("settingsVersion"));
    settings.remove(QStringLiteral("lutID"));
    settings.remove(QStringLiteral("lutStrength"));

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

}  // namespace

EditStoreBridge::EditStoreBridge() : dataDir_(defaultXdgDataDir()) {}

EditStoreBridge::~EditStoreBridge() {
    {
        std::lock_guard<std::mutex> lock(saveQueueMutex_);
        saveThreadShuttingDown_ = true;
    }
    saveQueueCv_.notify_all();
    if (saveThread_.joinable()) {
        saveThread_.join();
    }
}

QString EditStoreBridge::defaultXdgDataDir() {
    if (const char* envDir = std::getenv("RAWLAB_DATA_DIR"); envDir != nullptr && *envDir != '\0') {
        return QDir::cleanPath(QString::fromUtf8(envDir));
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg != nullptr && *xdg != '\0') {
        return QDir::cleanPath(QDir(QString::fromUtf8(xdg)).filePath(QStringLiteral("RawLab")));
    }
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (!base.isEmpty()) {
        return QDir::cleanPath(QDir(base).filePath(QStringLiteral("RawLab")));
    }
    return QDir::cleanPath(QDir::home().filePath(QStringLiteral(".local/share/RawLab")));
}

void EditStoreBridge::setDataDir(const QString& dirPath) {
    (void)drainPendingSaves(5000);
    std::lock_guard<std::mutex> ioLock(ioMutex_);
    const QString trimmed = dirPath.trimmed();
    const QString cleaned = trimmed.isEmpty() ? defaultXdgDataDir() : QDir(trimmed).absolutePath();
    if (cleaned != dataDir_) {
        dataDir_ = cleaned;
        migratedOnce_ = false;
        lastWrittenJsonSha256_.clear();
    }
}

QString EditStoreBridge::editsJsonPath() const {
    return QDir(dataDir_).filePath(QStringLiteral("Edits/edits.json"));
}

QString EditStoreBridge::clientJsonLockPath() const {
    return QDir(dataDir_).filePath(QStringLiteral("Edits/.rawlab-client-json.lock"));
}

bool EditStoreBridge::ensureNativeMigrated(QString* errorOut) {
    if (migratedOnce_) {
        return true;
    }
    QDir().mkpath(QDir(dataDir_).filePath(QStringLiteral("Edits")));
    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    const sony2fuji_status openSt = sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store);
    if (openSt != SONY2FUJI_STATUS_OK || store == nullptr) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open edit store");
        return false;
    }
    sony2fuji_blob migBlob{};
    (void)sony2fuji_store_migrate_legacy(store, &migBlob);
    sony2fuji_release_blob(&migBlob);
    sony2fuji_store_close(store);
    migratedOnce_ = true;
    return true;
}

bool EditStoreBridge::readRecordFromDiskJson(
    const QString& canonicalPath,
    QJsonObject& outRecord,
    bool& outFound,
    QString* errorOut
) {
    outFound = false;
    const QString jsonPath = editsJsonPath();
    if (!QFileInfo::exists(jsonPath)) {
        return true;
    }
    QFile f(jsonPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to read edits.json");
        return false;
    }
    QJsonParseError parseErr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return true;
    }
    const QJsonObject records = doc.object().value(QStringLiteral("records")).toObject();
    if (records.contains(canonicalPath) && records.value(canonicalPath).isObject()) {
        outRecord = records.value(canonicalPath).toObject();
        outFound = true;
    }
    return true;
}

bool EditStoreBridge::mergeRecordIntoDiskJson(
    const QString& canonicalPath,
    const QJsonObject* updatedRecordOrNull,
    QString* errorOut
) {
    const QString jsonPath = editsJsonPath();
    QDir().mkpath(QFileInfo(jsonPath).absolutePath());

    QLockFile lock(clientJsonLockPath());
    lock.setStaleLockTime(10000);
    if (!lock.lock()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to lock edits.json for update");
        return false;
    }

    const QFileInfo jsonInfo(jsonPath);
    if (jsonInfo.isSymLink()) {
        if (errorOut) *errorOut = QStringLiteral("Refusing to write edits.json through symlink");
        return false;
    }
    const bool existed = jsonInfo.exists();

    QJsonObject root;
    if (existed) {
        QFile f(jsonPath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to open existing edits.json for read-modify-merge");
            return false;
        }
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) {
            if (errorOut) *errorOut = QStringLiteral("Refusing to overwrite malformed edits.json");
            return false;
        }
        root = doc.object();
        if (root.contains(QStringLiteral("records")) && !root.value(QStringLiteral("records")).isObject()) {
            if (errorOut) *errorOut = QStringLiteral("Refusing to overwrite edits.json with non-object records");
            return false;
        }
    }
    if (!root.contains(QStringLiteral("version"))) {
        root.insert(QStringLiteral("version"), 1);
    }
    QJsonObject records = root.value(QStringLiteral("records")).toObject();
    if (!existed && updatedRecordOrNull == nullptr) {
        return true;
    }
    if (updatedRecordOrNull != nullptr &&
        records.size() >= kJsonMirrorMaxRecords &&
        !records.contains(canonicalPath)) {
        return true;
    }

    if (updatedRecordOrNull != nullptr) {
        QJsonObject diskRec = *updatedRecordOrNull;
        diskRec.remove(QStringLiteral("unknown_slices"));
        records.insert(canonicalPath, diskRec);
    } else {
        records.remove(canonicalPath);
    }
    root.insert(QStringLiteral("records"), records);

    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile save(jsonPath);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate) || save.write(bytes) != bytes.size() || !save.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to atomically write edits.json");
        return false;
    }
    lastWrittenJsonSha256_ = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    return true;
}

bool EditStoreBridge::loadPhotoEdit(
    const QString& photoPath,
    const CatalogRepository& catalog,
    DarkroomState& outState,
    QString* errorOut,
    bool preferNativeDb
) {
    std::lock_guard<std::mutex> ioLock(ioMutex_);
    outState = DarkroomState{};
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        return false;
    }
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    const QString jsonPath = editsJsonPath();
    const QByteArray diskSha = sha256OfFile(jsonPath);
    const bool externalDiskJson = !diskSha.isEmpty() && diskSha != lastWrittenJsonSha256_;

    QJsonObject diskRecord;
    bool foundOnDisk = false;
    if (externalDiskJson) {
        (void)readRecordFromDiskJson(id.path, diskRecord, foundOnDisk, errorOut);
    }

    QJsonObject nativeRecord;
    bool foundNative = false;
    bool dbOpened = false;
    bool nativeTombstone = false;
    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store) == SONY2FUJI_STATUS_OK &&
        store != nullptr) {
        dbOpened = true;
        int32_t found = 0;
        sony2fuji_blob blob{};
        const QByteArray keyUtf8 = id.path.toUtf8();
        const sony2fuji_status st = sony2fuji_edits_get(store, keyUtf8.constData(), 1, &found, &blob);
        if (st == SONY2FUJI_STATUS_OK && found != 0 && blob.data != nullptr && blob.size_bytes > 0u) {
            const QJsonDocument doc = QJsonDocument::fromJson(
                QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
            );
            if (doc.isObject()) {
                if (doc.object().value(QStringLiteral("deleted_tombstone")).toBool(false)) {
                    nativeTombstone = true;
                } else if (!doc.object().value(QStringLiteral("is_unusable")).toBool(false)) {
                    nativeRecord = doc.object();
                    foundNative = true;
                }
            }
        }
        sony2fuji_release_blob(&blob);
        sony2fuji_store_close(store);
    }

    if (nativeTombstone) {
        return false;
    }

    QJsonObject chosenRecord;
    if (foundNative) {
        const QJsonObject unk = nativeRecord.value(QStringLiteral("unknown_slices")).toObject();
        const QString rawSlice = unk.value(QStringLiteral("raw_bridge_slice")).toString();
        if (!rawSlice.isEmpty() && !preferNativeDb) {
            const QJsonDocument sliceDoc = QJsonDocument::fromJson(rawSlice.toUtf8());
            if (sliceDoc.isObject()) {
                chosenRecord = sliceDoc.object();
            }
        }
        if (chosenRecord.isEmpty()) {
            chosenRecord = nativeRecord;
        }
    } else if (foundOnDisk && !dbOpened) {
        chosenRecord = diskRecord;
    } else {
        return false;
    }

    const QJsonObject storedId = chosenRecord.value(QStringLiteral("identity")).toObject();
    if (!sameFileIdentity(storedId, id)) {
        return false;
    }

    parseRecordIntoDarkroomState(chosenRecord, catalog, outState);
    return true;
}

bool EditStoreBridge::savePhotoEdit(
    const QString& photoPath,
    const DarkroomState& state,
    bool isRaster,
    QString* errorOut,
    EditWriteStamp* outStamp,
    const CaptureSharpeningSettings& baselineCs
) {
    if (outStamp != nullptr) {
        *outStamp = EditWriteStamp{};
    }
    std::lock_guard<std::mutex> ioLock(ioMutex_);
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) {
        return false;
    }
    if (!ensureNativeMigrated(errorOut)) {
        return false;
    }

    bool hasUnpackedUnknownSlice = false;
    for (auto it = state.preservedUnknownSlices.constBegin(); it != state.preservedUnknownSlices.constEnd(); ++it) {
        if (it.key() != QStringLiteral("raw_bridge_slice")) {
            hasUnpackedUnknownSlice = true;
            break;
        }
    }
    const bool isX3f = state.params.x3fInput || id.path.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    const CaptureSharpeningSettings effCs = (!isRaster && !isX3f &&
        state.params.processingVersion == static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4))
            ? CaptureSharpeningSettings::resolveEffective(state.params.rawDetail, state.params.captureSharpening)
            : CaptureSharpeningSettings::v4LegacyDefault();
    const CaptureSharpeningSettings expectedBaseline = (!isRaster && !isX3f &&
        state.params.processingVersion == static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4))
            ? baselineCs.normalized()
            : CaptureSharpeningSettings::v4LegacyDefault();
    const bool hasCustomProcessing =
        state.params.processingVersion != static_cast<uint32_t>(SONY2FUJI_PROCESSING_FRONTEND_V4) ||
        (effCs != expectedBaseline) ||
        (!isRaster && state.params.x3fMode != static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)) ||
        (!isRaster && state.params.exposureMode != static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW));
    const bool hasPreservedRasterLens = isRaster && [&]() {
        const QJsonObject origLens = state.preservedSettings.value(QStringLiteral("lensCorrection")).isObject()
            ? state.preservedSettings.value(QStringLiteral("lensCorrection")).toObject()
            : state.preservedSettings.value(QStringLiteral("lens_correction")).toObject();
        if (origLens.isEmpty()) return false;
        return origLens.value(QStringLiteral("distortion")).toBool(false) ||
               origLens.value(QStringLiteral("tca")).toBool(false) ||
               origLens.value(QStringLiteral("vignetting")).toBool(false) ||
               origLens.contains(QStringLiteral("focalLength")) ||
               origLens.contains(QStringLiteral("cropFactor")) ||
               origLens.value(QStringLiteral("mode")).toString() == QStringLiteral("manual");
    }();
    DarkroomState neutralEvalState = state;
    neutralEvalState.params.rasterInput = isRaster;
    const bool keepForOrthogonal =
        !state.preservedWrapper.isEmpty() ||
        !state.preservedState.isEmpty() ||
        hasUnpackedUnknownSlice ||
        hasPreservedRasterLens ||
        hasOrthogonalSettings(state.preservedSettings);
    const bool shouldDelete = neutralEvalState.isNeutral(expectedBaseline) && !hasCustomProcessing && !keepForOrthogonal;

    QJsonObject mergedRecord;
    if (!shouldDelete) {
        mergedRecord = buildMergedMacRecord(id, state, isRaster);
    }

    sony2fuji_store* store = nullptr;
    const QByteArray dirUtf8 = dataDir_.toUtf8();
    const sony2fuji_status openSt = sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &store);
    if (openSt != SONY2FUJI_STATUS_OK || store == nullptr) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open edit store for save");
        return false;
    }

    const QByteArray keyUtf8 = id.path.toUtf8();
    sony2fuji_status opSt = SONY2FUJI_STATUS_OK;
    const QByteArray payload = QJsonDocument(mergedRecord).toJson(QJsonDocument::Compact);
    if (shouldDelete) {
        opSt = sony2fuji_edits_delete(store, keyUtf8.constData(), 0, 1);
    } else {
        opSt = sony2fuji_edits_upsert(store, keyUtf8.constData(), payload.constData());
    }
    if (opSt != SONY2FUJI_STATUS_OK && errorOut != nullptr) {
        const char* msg = sony2fuji_store_last_error(store);
        *errorOut = (msg != nullptr && *msg != '\0') ? QString::fromUtf8(msg) : QStringLiteral("Native edit store write failed");
    }
    sony2fuji_store_close(store);
    if (opSt != SONY2FUJI_STATUS_OK) return false;
    const uint64_t postSeq = readNotifyFileSequence(QDir(dataDir_).filePath(QStringLiteral("Edits/.edits.notify")));
    const bool mergedOk = mergeRecordIntoDiskJson(id.path, shouldDelete ? nullptr : &mergedRecord, errorOut);
    if (mergedOk && outStamp != nullptr) {
        outStamp->editsNotifySeq = postSeq;
        outStamp->editsJsonSha256 = lastWrittenJsonSha256_;
        outStamp->valid = true;
    }
    return mergedOk;
}

bool EditStoreBridge::buildMergedRecordJson(
    const QString& photoPath, const DarkroomState& state, bool isRaster, QString& outCanonicalPath, QJsonObject& outRecord
) {
    const PosixFileIdentity id = readPosixFileIdentity(photoPath);
    if (!id.valid) return false;
    outCanonicalPath = id.path;
    outRecord = buildMergedMacRecord(id, state, isRaster);
    return true;
}

void EditStoreBridge::parseRecordJsonIntoState(const QJsonObject& record, const CatalogRepository& catalog, DarkroomState& outState) {
    parseRecordIntoDarkroomState(record, catalog, outState);
}

}  // namespace rawlab
