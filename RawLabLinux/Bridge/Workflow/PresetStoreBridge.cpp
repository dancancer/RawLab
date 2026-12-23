#include "PresetStoreBridge.h"
#include "AdjustmentTransferBridge.h"
#include "../EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>

namespace rawlab {
namespace {

QString consumeBlob(sony2fuji_blob& blob) {
    QString out;
    if (blob.data != nullptr && blob.size_bytes > 0u) {
        out = QString::fromUtf8(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes));
    }
    sony2fuji_release_blob(&blob);
    return out;
}

bool isCanonicalUuidLower(const QString& id) {
    static const QRegularExpression kUuidRe(
        QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
    );
    return kUuidRe.match(id).hasMatch();
}

void removeDbFilesIfPresent(const QString& dbPath) {
    for (const QString& p : {dbPath, dbPath + QStringLiteral("-wal"), dbPath + QStringLiteral("-shm")}) {
        if (QFileInfo::exists(p) && !QFileInfo(p).isSymLink()) {
            (void)QFile::remove(p);
        }
    }
}

QJsonObject makeIndependentPresetPayload(const QJsonObject& payload, const QString& uuid) {
    QJsonObject out = payload;
    QJsonObject src = out.value(QStringLiteral("source")).toObject();
    src.insert(QStringLiteral("identifier"), QStringLiteral("preset:") + uuid);
    out.insert(QStringLiteral("source"), src);
    return out;
}

}  // namespace

PresetStoreBridge::PresetStoreBridge()
    : dataDir_(EditStoreBridge::defaultXdgDataDir()) {}

QString PresetStoreBridge::dataDir() const {
    std::lock_guard<std::mutex> lock(ioMutex_);
    return dataDir_;
}

void PresetStoreBridge::setDataDir(const QString& dirPath) {
    std::lock_guard<std::mutex> lock(ioMutex_);
    const QString trimmed = dirPath.trimmed();
    dataDir_ = trimmed.isEmpty() ? EditStoreBridge::defaultXdgDataDir() : QDir(trimmed).absolutePath();
    migratedOnce_ = false;
    lastWrittenJsonSha256_.clear();
}

QString PresetStoreBridge::normalizePresetName(const QString& raw) {
    return raw.trimmed().normalized(QString::NormalizationForm_C);
}

QString PresetStoreBridge::presetsDirPath() const {
    return QDir(dataDir_).filePath(QStringLiteral("Presets"));
}

QString PresetStoreBridge::presetsJsonPath() const {
    return QDir(presetsDirPath()).filePath(QStringLiteral("presets.json"));
}

QString PresetStoreBridge::presetsNotifyPath() const {
    return QDir(presetsDirPath()).filePath(QStringLiteral(".presets.notify"));
}

bool PresetStoreBridge::readNativeSnapshot(
    void* storePtr,
    QVector<UserPresetEntry>& outEntries,
    QStringList& outRetiredIds,
    QString* errorOut
) {
    outEntries.clear();
    outRetiredIds.clear();
    auto* store = static_cast<sony2fuji_store*>(storePtr);
    sony2fuji_blob blob{};
    const sony2fuji_status st = sony2fuji_presets_list(store, &blob);
    const QString jsonStr = consumeBlob(blob);
    if (st != SONY2FUJI_STATUS_OK || jsonStr.isEmpty()) {
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8());
    if (!doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid presets registry JSON");
        return false;
    }
    const QJsonObject root = doc.object();
    const QJsonArray presets = root.value(QStringLiteral("presets")).toArray();
    for (const QJsonValue& v : presets) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        UserPresetEntry e{};
        e.id = o.value(QStringLiteral("id")).toString();
        e.name = o.value(QStringLiteral("name")).toString();
        e.createdAt = o.value(QStringLiteral("created_at")).toInteger(0);
        e.updatedAt = o.value(QStringLiteral("updated_at")).toInteger(e.createdAt);
        e.payload = o.value(QStringLiteral("payload")).toObject();
        e.isCorrupt = false;
        outEntries.push_back(std::move(e));
    }
    const QJsonArray unusable = root.value(QStringLiteral("unusable_raw")).toArray();
    for (const QJsonValue& v : unusable) {
        const QString rawStr = v.isString()
            ? v.toString()
            : QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        UserPresetEntry bad{};
        bad.isCorrupt = true;
        bad.rawUnusableJson = rawStr;
        const QJsonDocument badDoc = QJsonDocument::fromJson(rawStr.toUtf8());
        if (badDoc.isObject()) {
            bad.id = badDoc.object().value(QStringLiteral("id")).toString();
            bad.name = badDoc.object().value(QStringLiteral("name")).toString();
        }
        outEntries.push_back(std::move(bad));
    }
    const QJsonArray retired = root.value(QStringLiteral("retired_ids")).toArray();
    for (const QJsonValue& v : retired) {
        if (v.isString() && !v.toString().isEmpty()) {
            outRetiredIds.push_back(v.toString());
        }
    }
    return true;
}

bool PresetStoreBridge::openAndMigrateStore(void** outStorePtr, QString* errorOut) {
    *outStorePtr = nullptr;
    QDir().mkpath(presetsDirPath());
    const QByteArray dirUtf8 = dataDir_.toUtf8();

    auto openAndMig = [&](sony2fuji_store*& s) -> bool {
        s = nullptr;
        if (sony2fuji_store_open(dirUtf8.constData(), SONY2FUJI_STORE_PLATFORM_MACOS, &s) != SONY2FUJI_STATUS_OK ||
            s == nullptr) {
            if (errorOut) *errorOut = QStringLiteral("Failed to open native presets store");
            return false;
        }
        sony2fuji_blob migBlob{};
        (void)sony2fuji_store_migrate_legacy(s, &migBlob);
        sony2fuji_release_blob(&migBlob);
        return true;
    };

    sony2fuji_store* store = nullptr;
    if (!openAndMig(store)) {
        return false;
    }

    const QString jsonPath = presetsJsonPath();
    const QString migratedPath = jsonPath + QStringLiteral(".migrated");
    if (!migratedOnce_ && QFileInfo::exists(jsonPath) && !QFileInfo::exists(migratedPath)) {
        QVector<UserPresetEntry> entries;
        QStringList retired;
        if (readNativeSnapshot(store, entries, retired, nullptr) && entries.isEmpty() && retired.isEmpty()) {
            sony2fuji_store_close(store);
            store = nullptr;
            removeDbFilesIfPresent(QDir(presetsDirPath()).filePath(QStringLiteral("presets.db")));
            if (!openAndMig(store)) {
                return false;
            }
        }
    }
    migratedOnce_ = true;
    *outStorePtr = store;
    return true;
}

bool PresetStoreBridge::mirrorJsonFromStore(void* storePtr, QByteArray& outSha256, QString* errorOut) {
    QVector<UserPresetEntry> entries;
    QStringList retired;
    if (!readNativeSnapshot(storePtr, entries, retired, errorOut)) {
        return false;
    }
    const QString jsonPath = presetsJsonPath();
    if (QFileInfo(jsonPath).isSymLink()) {
        if (errorOut) *errorOut = QStringLiteral("Refusing to overwrite symlinked presets.json");
        return false;
    }

    QByteArray encoded = "{\"presets\":[";
    bool first = true;
    for (const UserPresetEntry& e : entries) {
        if (!first) encoded.append(',');
        first = false;
        if (e.isCorrupt && !e.rawUnusableJson.isEmpty()) {
            encoded.append(e.rawUnusableJson.toUtf8());
        } else {
            QJsonObject obj;
            obj.insert(QStringLiteral("id"), e.id);
            obj.insert(QStringLiteral("name"), e.name);
            obj.insert(QStringLiteral("created_at"), e.createdAt);
            obj.insert(QStringLiteral("updated_at"), e.updatedAt);
            obj.insert(QStringLiteral("payload"), e.payload);
            encoded.append(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        }
    }
    QJsonArray retArr;
    for (const QString& r : retired) retArr.append(r);
    encoded.append("],\"registry_version\":1,\"retired_ids\":");
    encoded.append(QJsonDocument(retArr).toJson(QJsonDocument::Compact));
    encoded.append('}');

    QSaveFile save(jsonPath);
    if (!save.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        save.write(encoded) != encoded.size() || !save.commit()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to write presets.json mirror");
        return false;
    }
    outSha256 = QCryptographicHash::hash(encoded, QCryptographicHash::Sha256);
    lastWrittenJsonSha256_ = outSha256;
    return true;
}

bool PresetStoreBridge::listPresets(QVector<UserPresetEntry>& outEntries, QString* errorOut) {
    std::lock_guard<std::mutex> lock(ioMutex_);
    void* storePtr = nullptr;
    if (!openAndMigrateStore(&storePtr, errorOut)) {
        return false;
    }
    QStringList retired;
    const bool ok = readNativeSnapshot(storePtr, outEntries, retired, errorOut);
    sony2fuji_store_close(static_cast<sony2fuji_store*>(storePtr));
    return ok;
}

bool PresetStoreBridge::savePreset(
    const QString& rawName,
    const QJsonObject& payload,
    bool overwrite,
    UserPresetEntry* outSaved,
    PresetWriteStamp* outStamp,
    QString* errorOut
) {
    if (outStamp) *outStamp = PresetWriteStamp{};
    const QString normName = normalizePresetName(rawName);
    if (normName.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("预设名称不能为空");
        return false;
    }
    QJsonObject validatedPayload;
    if (!AdjustmentTransferBridge::validateTransferPayload(payload, &validatedPayload, errorOut)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(ioMutex_);
    void* storePtr = nullptr;
    if (!openAndMigrateStore(&storePtr, errorOut)) {
        return false;
    }
    auto* store = static_cast<sony2fuji_store*>(storePtr);
    struct StoreCloser {
        sony2fuji_store* s;
        ~StoreCloser() { if (s) sony2fuji_store_close(s); }
    } closer{store};

    QVector<UserPresetEntry> existing;
    QStringList retired;
    if (!readNativeSnapshot(storePtr, existing, retired, errorOut)) {
        return false;
    }

    QString targetId;
    qint64 createdAt = QDateTime::currentMSecsSinceEpoch();
    qint64 updatedAt = createdAt;
    for (const auto& e : existing) {
        if (e.name == normName) {
            if (e.isCorrupt) {
                if (errorOut) *errorOut = QStringLiteral("名称与损坏的预设冲突");
                return false;
            }
            if (!overwrite) {
                if (errorOut) *errorOut = QStringLiteral("同名预设已存在");
                return false;
            }
            targetId = e.id;
            createdAt = e.createdAt;
            updatedAt = std::max<qint64>(createdAt, std::max<qint64>(QDateTime::currentMSecsSinceEpoch(), e.updatedAt + 1));
            break;
        }
    }

    if (targetId.isEmpty()) {
        auto idUsed = [&](const QString& cand) {
            if (retired.contains(cand)) return true;
            for (const auto& e : existing) {
                if (e.id == cand) return true;
            }
            return false;
        };
        for (int attempt = 0; attempt < 16; ++attempt) {
            const QString cand = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
            if (isCanonicalUuidLower(cand) && !idUsed(cand)) {
                targetId = cand;
                break;
            }
        }
        if (targetId.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("Failed to allocate unique preset UUID");
            return false;
        }
    }

    const QJsonObject independent = makeIndependentPresetPayload(validatedPayload, targetId);
    QJsonObject req;
    req.insert(QStringLiteral("id"), targetId);
    req.insert(QStringLiteral("name"), normName);
    req.insert(QStringLiteral("overwrite"), overwrite);
    req.insert(QStringLiteral("created_at"), createdAt);
    req.insert(QStringLiteral("updated_at"), updatedAt);
    req.insert(QStringLiteral("payload"), independent);

    const QByteArray reqBytes = QJsonDocument(req).toJson(QJsonDocument::Compact);
    sony2fuji_blob outBlob{};
    const sony2fuji_status st = sony2fuji_presets_upsert(store, reqBytes.constData(), &outBlob);
    const QString outJson = consumeBlob(outBlob);
    if (st != SONY2FUJI_STATUS_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }

    QByteArray sha;
    (void)mirrorJsonFromStore(storePtr, sha, nullptr);
    if (outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = sha;
        outStamp->valid = true;
    }
    if (outSaved) {
        const QJsonObject resObj = QJsonDocument::fromJson(outJson.toUtf8()).object();
        outSaved->id = resObj.value(QStringLiteral("id")).toString(targetId);
        outSaved->name = resObj.value(QStringLiteral("name")).toString(normName);
        outSaved->createdAt = resObj.value(QStringLiteral("created_at")).toInteger(createdAt);
        outSaved->updatedAt = resObj.value(QStringLiteral("updated_at")).toInteger(updatedAt);
        outSaved->payload = independent;
        outSaved->isCorrupt = false;
    }
    return true;
}

bool PresetStoreBridge::renamePreset(
    const QString& id,
    const QString& rawNewName,
    UserPresetEntry* outRenamed,
    PresetWriteStamp* outStamp,
    QString* errorOut
) {
    if (outStamp) *outStamp = PresetWriteStamp{};
    const QString normName = normalizePresetName(rawNewName);
    if (id.trimmed().isEmpty() || normName.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("预设名称不能为空");
        return false;
    }

    std::lock_guard<std::mutex> lock(ioMutex_);
    void* storePtr = nullptr;
    if (!openAndMigrateStore(&storePtr, errorOut)) {
        return false;
    }
    auto* store = static_cast<sony2fuji_store*>(storePtr);
    struct StoreCloser {
        sony2fuji_store* s;
        ~StoreCloser() { if (s) sony2fuji_store_close(s); }
    } closer{store};

    QVector<UserPresetEntry> existing;
    QStringList retired;
    if (!readNativeSnapshot(storePtr, existing, retired, errorOut)) {
        return false;
    }

    int targetIdx = -1;
    for (int i = 0; i < existing.size(); ++i) {
        if (existing[i].id == id && !existing[i].isCorrupt) {
            targetIdx = i;
        } else if (existing[i].name == normName) {
            if (errorOut) *errorOut = QStringLiteral("同名预设已存在");
            return false;
        }
    }
    if (targetIdx < 0) {
        if (errorOut) *errorOut = QStringLiteral("未找到该预设");
        return false;
    }
    const UserPresetEntry prev = existing[targetIdx];
    if (prev.name == normName) {
        if (outRenamed) *outRenamed = prev;
        return true;
    }

    int32_t deleted = 0;
    if (sony2fuji_presets_delete(store, id.toUtf8().constData(), 0, &deleted) != SONY2FUJI_STATUS_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }

    const qint64 nextUpdated = std::max<qint64>(QDateTime::currentMSecsSinceEpoch(), prev.updatedAt + 1);
    QJsonObject req;
    req.insert(QStringLiteral("id"), prev.id);
    req.insert(QStringLiteral("name"), normName);
    req.insert(QStringLiteral("overwrite"), false);
    req.insert(QStringLiteral("created_at"), prev.createdAt);
    req.insert(QStringLiteral("updated_at"), nextUpdated);
    req.insert(QStringLiteral("payload"), prev.payload);

    const QByteArray reqBytes = QJsonDocument(req).toJson(QJsonDocument::Compact);
    sony2fuji_blob outBlob{};
    const sony2fuji_status upSt = sony2fuji_presets_upsert(store, reqBytes.constData(), &outBlob);
    consumeBlob(outBlob);
    if (upSt != SONY2FUJI_STATUS_OK) {
        // Roll back previous entry
        QJsonObject rb;
        rb.insert(QStringLiteral("id"), prev.id);
        rb.insert(QStringLiteral("name"), prev.name);
        rb.insert(QStringLiteral("overwrite"), false);
        rb.insert(QStringLiteral("created_at"), prev.createdAt);
        rb.insert(QStringLiteral("updated_at"), prev.updatedAt);
        rb.insert(QStringLiteral("payload"), prev.payload);
        sony2fuji_blob rbBlob{};
        (void)sony2fuji_presets_upsert(store, QJsonDocument(rb).toJson(QJsonDocument::Compact).constData(), &rbBlob);
        sony2fuji_release_blob(&rbBlob);
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }

    QByteArray sha;
    (void)mirrorJsonFromStore(storePtr, sha, nullptr);
    if (outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = sha;
        outStamp->valid = true;
    }
    if (outRenamed) {
        *outRenamed = prev;
        outRenamed->name = normName;
        outRenamed->updatedAt = nextUpdated;
    }
    return true;
}

bool PresetStoreBridge::deletePreset(
    const QString& id,
    bool retireId,
    PresetWriteStamp* outStamp,
    QString* errorOut
) {
    if (outStamp) *outStamp = PresetWriteStamp{};
    if (id.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid preset ID");
        return false;
    }

    std::lock_guard<std::mutex> lock(ioMutex_);
    void* storePtr = nullptr;
    if (!openAndMigrateStore(&storePtr, errorOut)) {
        return false;
    }
    auto* store = static_cast<sony2fuji_store*>(storePtr);
    struct StoreCloser {
        sony2fuji_store* s;
        ~StoreCloser() { if (s) sony2fuji_store_close(s); }
    } closer{store};

    int32_t deleted = 0;
    const int32_t shouldRetire = (retireId && isCanonicalUuidLower(id)) ? 1 : 0;
    const sony2fuji_status st = sony2fuji_presets_delete(store, id.toUtf8().constData(), shouldRetire, &deleted);
    if (st != SONY2FUJI_STATUS_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }

    QByteArray sha;
    (void)mirrorJsonFromStore(storePtr, sha, nullptr);
    if (outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = sha;
        outStamp->valid = true;
    }
    return deleted != 0;
}

}  // namespace rawlab
