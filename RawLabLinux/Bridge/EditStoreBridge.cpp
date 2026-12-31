#include "EditStoreBridge.h"
#include "LocalizedText.h"
#include "../Workspace/PhotoFileIdentity.h"
#include "sony2fuji_c.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>

#include <cstdlib>

namespace rawlab {

namespace edit_store_detail {
bool hasOrthogonalSettings(const QJsonObject& settings);
void parseRecordIntoDarkroomState(
    const QJsonObject& record,
    const CatalogRepository& catalog,
    DarkroomState& outState
);
QJsonObject buildMergedMacRecord(
    const PosixFileIdentity& identity,
    const DarkroomState& state,
    bool isRaster
);
}  // namespace edit_store_detail

namespace {

inline constexpr int kJsonMirrorMaxRecords = 128;

QByteArray sha256OfFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256);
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

    // edits.json 只在数据库打不开时才用得上；带图像蒙版后它会很大，不必每次打开照片都读一遍。
    QJsonObject diskRecord;
    bool foundOnDisk = false;
    if (!dbOpened) {
        const QByteArray diskSha = sha256OfFile(editsJsonPath());
        if (!diskSha.isEmpty() && diskSha != lastWrittenJsonSha256_) {
            (void)readRecordFromDiskJson(id.path, diskRecord, foundOnDisk, errorOut);
        }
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
    } else if (foundOnDisk) {
        chosenRecord = diskRecord;
    } else {
        return false;
    }

    const QJsonObject storedId = chosenRecord.value(QStringLiteral("identity")).toObject();
    if (!sameFileIdentity(storedId, id)) {
        return false;
    }

    edit_store_detail::parseRecordIntoDarkroomState(chosenRecord, catalog, outState);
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
        if (errorOut) *errorOut = localizedText(QStringLiteral("无法识别原始照片，调整尚未保存。"));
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
        supportsRawFrontEndV4(state.params.processingVersion))
            ? CaptureSharpeningSettings::resolveEffective(state.params.rawDetail, state.params.captureSharpening)
            : CaptureSharpeningSettings::v4LegacyDefault();
    const CaptureSharpeningSettings expectedBaseline = (!isRaster && !isX3f &&
        supportsRawFrontEndV4(state.params.processingVersion))
            ? baselineCs.normalized()
            : CaptureSharpeningSettings::v4LegacyDefault();
    const bool hasCustomProcessing =
        state.params.processingVersion != kDefaultProcessingVersion ||
        (effCs != expectedBaseline) ||
        (!isRaster && state.params.x3fMode != static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)) ||
        (!isRaster && state.params.exposureMode != static_cast<uint32_t>(SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY));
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
    neutralEvalState.params.x3fInput = isX3f;
    const bool keepForOrthogonal =
        !state.preservedWrapper.isEmpty() ||
        !state.preservedState.isEmpty() ||
        hasUnpackedUnknownSlice ||
        hasPreservedRasterLens ||
        edit_store_detail::hasOrthogonalSettings(state.preservedSettings);
    const bool shouldDelete = neutralEvalState.isNeutral(expectedBaseline) && !hasCustomProcessing && !keepForOrthogonal;

    QJsonObject mergedRecord;
    if (!shouldDelete) {
        mergedRecord = edit_store_detail::buildMergedMacRecord(id, state, isRaster);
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
    outRecord = edit_store_detail::buildMergedMacRecord(id, state, isRaster);
    return true;
}

void EditStoreBridge::parseRecordJsonIntoState(const QJsonObject& record, const CatalogRepository& catalog, DarkroomState& outState) {
    edit_store_detail::parseRecordIntoDarkroomState(record, catalog, outState);
}

}  // namespace rawlab
