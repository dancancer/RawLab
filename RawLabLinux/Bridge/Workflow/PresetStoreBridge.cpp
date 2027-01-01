#include "PresetStoreBridge.h"
#include "AdjustmentTransferBridge.h"
#include "../EditStoreBridge.h"
#include "sony2fuji_c.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace rawlab {
namespace {

constexpr qint64 kMaxMigrationScanBytes = 16 * 1024 * 1024;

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

bool isPresetTrimChar(QChar ch) {
    return ch.isSpace() || ch.unicode() == 0x200B || ch.unicode() == 0xFEFF;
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

struct ScopedPosixFlock {
    int fd = -1;
    explicit ScopedPosixFlock(const QString& lockPath) {
        const QByteArray utf8 = lockPath.toUtf8();
        fd = ::open(utf8.constData(), O_CREAT | O_RDWR, 0600);
        if (fd >= 0 && ::flock(fd, LOCK_EX) != 0) {
            ::close(fd);
            fd = -1;
        }
    }
    ~ScopedPosixFlock() {
        if (fd >= 0) {
            (void)::flock(fd, LOCK_UN);
            ::close(fd);
        }
    }
    bool locked() const noexcept { return fd >= 0; }
};

// Extracts top-level JSON element slices inside the root "presets" array of a migrated presets.json
// to deterministically reconstruct lutools's __unusable__:N primary keys without touching SQLite directly.
QStringList extractPresetsArrayRawSlices(const QByteArray& raw) {
    QStringList slices;
    const int n = raw.size();
    auto skipWs = [&](int i) {
        while (i < n && (raw[i] == ' ' || raw[i] == '\t' || raw[i] == '\r' || raw[i] == '\n')) ++i;
        return i;
    };
    auto skipJsonValue = [&](int i) -> int {
        i = skipWs(i);
        if (i >= n) return n;
        if (raw[i] == '"') {
            ++i;
            while (i < n) {
                if (raw[i] == '\\') { i += 2; continue; }
                if (raw[i] == '"') return i + 1;
                ++i;
            }
            return n;
        }
        if (raw[i] == '{' || raw[i] == '[') {
            int depth = 0;
            bool inStr = false;
            while (i < n) {
                const char c = raw[i];
                if (inStr) {
                    if (c == '\\') { i += 2; continue; }
                    if (c == '"') inStr = false;
                } else {
                    if (c == '"') inStr = true;
                    else if (c == '{' || c == '[') ++depth;
                    else if (c == '}' || c == ']') {
                        --depth;
                        if (depth == 0) return i + 1;
                    }
                }
                ++i;
            }
            return n;
        }
        while (i < n && raw[i] != ',' && raw[i] != '}' && raw[i] != ']' &&
               raw[i] != ' ' && raw[i] != '\t' && raw[i] != '\r' && raw[i] != '\n') {
            ++i;
        }
        return i;
    };

    int pos = skipWs(0);
    if (pos >= n || raw[pos] != '{') return slices;
    ++pos;
    while (pos < n) {
        pos = skipWs(pos);
        if (pos >= n || raw[pos] == '}') break;
        if (raw[pos] != '"') break;
        const int keyStart = pos + 1;
        const int keyEnd = skipJsonValue(pos) - 1;
        const QByteArray key = raw.mid(keyStart, std::max(0, keyEnd - keyStart));
        pos = skipWs(keyEnd + 1);
        if (pos >= n || raw[pos] != ':') break;
        pos = skipWs(pos + 1);
        if (key == "presets" && pos < n && raw[pos] == '[') {
            ++pos;
            while (pos < n) {
                pos = skipWs(pos);
                if (pos >= n || raw[pos] == ']') break;
                const int elStart = pos;
                const int elEnd = skipJsonValue(pos);
                slices.push_back(QString::fromUtf8(raw.mid(elStart, elEnd - elStart)));
                pos = skipWs(elEnd);
                if (pos < n && raw[pos] == ',') ++pos;
            }
            break;
        }
        pos = skipWs(skipJsonValue(pos));
        if (pos < n && raw[pos] == ',') ++pos;
    }
    return slices;
}

QHash<QString, QStringList> reconstructMigratedUnusableRowIds(
    const QString& presetsDirPath,
    const QSet<QString>& validIds
) {
    QHash<QString, QStringList> out;
    const QString migPath = QDir(presetsDirPath).filePath(QStringLiteral("presets.json.migrated"));
    const QString jsonPath = QDir(presetsDirPath).filePath(QStringLiteral("presets.json"));
    const QString srcPath = QFileInfo::exists(migPath) ? migPath : jsonPath;
    const QFileInfo fi(srcPath);
    if (!fi.exists() || fi.isSymLink() || !fi.isFile() || fi.size() > kMaxMigrationScanBytes) {
        return out;
    }
    QFile f(srcPath);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QStringList slices = extractPresetsArrayRawSlices(f.readAll());
    QSet<QString> seenIds;
    int unusableSeq = 0;
    for (const QString& slice : slices) {
        const QJsonDocument doc = QJsonDocument::fromJson(slice.toUtf8());
        QString candId;
        if (doc.isObject() && doc.object().value(QStringLiteral("id")).isString()) {
            candId = doc.object().value(QStringLiteral("id")).toString();
        }
        if (!candId.isEmpty() && validIds.contains(candId) && !seenIds.contains(candId)) {
            seenIds.insert(candId);
            continue;
        }
        const QString rowId = (!candId.isEmpty() && !validIds.contains(candId) && !seenIds.contains(candId))
            ? candId
            : QStringLiteral("__unusable__:%1").arg(unusableSeq++);
        seenIds.insert(rowId);
        out[slice].push_back(rowId);
    }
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
}

QString PresetStoreBridge::normalizePresetName(const QString& raw) {
    int start = 0;
    int end = raw.size();
    while (start < end && isPresetTrimChar(raw.at(start))) ++start;
    while (end > start && isPresetTrimChar(raw.at(end - 1))) --end;
    return raw.mid(start, end - start).normalized(QString::NormalizationForm_C);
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

QString PresetStoreBridge::presetsLockPath() const {
    return QDir(presetsDirPath()).filePath(QStringLiteral(".presets.lock"));
}

QByteArray PresetStoreBridge::readCurrentPresetsJsonSha256() const {
    const QFileInfo fi(presetsJsonPath());
    if (!fi.exists() || fi.isSymLink() || !fi.isFile() || fi.size() > kMaxMigrationScanBytes) {
        return {};
    }
    QFile f(presetsJsonPath());
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&f);
    return hash.result();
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
    QSet<QString> validIds;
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
        if (!e.id.isEmpty()) validIds.insert(e.id);
        outEntries.push_back(std::move(e));
    }

    const QJsonArray unusable = root.value(QStringLiteral("unusable_raw")).toArray();
    QHash<QString, QStringList> migratedMap;
    if (!unusable.isEmpty()) {
        migratedMap = reconstructMigratedUnusableRowIds(presetsDirPath(), validIds);
    }
    QSet<QString> claimedBadIds = validIds;
    int fallbackUnusableSeq = 0;
    for (const QJsonValue& v : unusable) {
        const QString rawStr = v.isString()
            ? v.toString()
            : QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        UserPresetEntry bad{};
        bad.isCorrupt = true;
        bad.rawUnusableJson = rawStr;
        const QJsonDocument badDoc = QJsonDocument::fromJson(rawStr.toUtf8());
        QString candId;
        if (badDoc.isObject()) {
            const QJsonObject bo = badDoc.object();
            if (bo.value(QStringLiteral("id")).isString()) {
                candId = bo.value(QStringLiteral("id")).toString();
            }
            if (bo.value(QStringLiteral("name")).isString()) {
                bad.name = normalizePresetName(bo.value(QStringLiteral("name")).toString());
            }
        }
        auto it = migratedMap.find(rawStr);
        if (it != migratedMap.end() && !it->isEmpty()) {
            const QString mappedId = it->takeFirst();
            if (!validIds.contains(mappedId)) {
                bad.id = mappedId;
                claimedBadIds.insert(mappedId);
            }
        }
        if (bad.id.isEmpty()) {
            if (!candId.isEmpty() && !claimedBadIds.contains(candId)) {
                bad.id = candId;
                claimedBadIds.insert(candId);
            } else {
                bad.id = QStringLiteral("__unusable__:%1").arg(fallbackUnusableSeq++);
                claimedBadIds.insert(bad.id);
            }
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
            {
                ScopedPosixFlock fileLock(presetsLockPath());
                if (fileLock.locked() && QFileInfo::exists(jsonPath) && !QFileInfo::exists(migratedPath)) {
                    removeDbFilesIfPresent(QDir(presetsDirPath()).filePath(QStringLiteral("presets.db")));
                }
            }
            if (!openAndMig(store)) {
                return false;
            }
        }
    }
    migratedOnce_ = true;
    *outStorePtr = store;
    return true;
}

bool PresetStoreBridge::listPresets(QVector<UserPresetEntry>& outEntries, QString* errorOut) {
    std::lock_guard<std::mutex> lock(ioMutex_);
    const QString dbPath = QDir(presetsDirPath()).filePath(QStringLiteral("presets.db"));
    const QString backupsPath = QDir(presetsDirPath()).filePath(QStringLiteral("Backups"));
    if (!QFileInfo::exists(dbPath) && !QFileInfo::exists(presetsJsonPath()) && !QFileInfo::exists(backupsPath)) {
        outEntries.clear();
        return true;
    }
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

    if (outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = readCurrentPresetsJsonSha256();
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
            if (errorOut) {
                *errorOut = existing[i].isCorrupt
                    ? QStringLiteral("名称与损坏的预设冲突")
                    : QStringLiteral("同名预设已存在");
            }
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
    if (deleted == 0) {
        // Externally deleted between snapshot and delete; never resurrect or suppress watcher.
        if (errorOut) *errorOut = QStringLiteral("未找到该预设");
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
        const QString savedErr = QString::fromUtf8(sony2fuji_store_last_error(store));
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
        if (errorOut) {
            *errorOut = savedErr.isEmpty() ? QStringLiteral("重命名预设失败") : savedErr;
        }
        return false;
    }

    if (outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = readCurrentPresetsJsonSha256();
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
    bool isCorruptTarget,
    PresetWriteStamp* outStamp,
    QString* errorOut
) {
    if (outStamp) *outStamp = PresetWriteStamp{};
    if (id.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("未找到该预设");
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

    int syntheticCorruptCount = 0;
    int idOccurrences = 0;
    for (const auto& e : existing) {
        if (e.id == id) {
            ++idOccurrences;
            if (isCorruptTarget && !e.isCorrupt) {
                if (errorOut) *errorOut = QStringLiteral("删除预设失败");
                return false;
            }
        }
        if (e.isCorrupt && e.id.startsWith(QStringLiteral("__unusable__:"))) {
            ++syntheticCorruptCount;
        }
    }

    const bool canRetire = isCanonicalUuidLower(id) &&
        (!isCorruptTarget || (idOccurrences <= 1 && !retired.contains(id)));
    int32_t deleted = 0;
    const sony2fuji_status st = sony2fuji_presets_delete(store, id.toUtf8().constData(), canRetire ? 1 : 0, &deleted);
    if (st != SONY2FUJI_STATUS_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sony2fuji_store_last_error(store));
        return false;
    }
    if (deleted == 0 && isCorruptTarget && id.startsWith(QStringLiteral("__unusable__:")) &&
        syntheticCorruptCount == 1) {
        for (int k = 0; k < 64 && deleted == 0; ++k) {
            const QString cand = QStringLiteral("__unusable__:%1").arg(k);
            if (cand == id) continue;
            if (sony2fuji_presets_delete(store, cand.toUtf8().constData(), 0, &deleted) != SONY2FUJI_STATUS_OK) {
                break;
            }
        }
    }

    if (deleted != 0 && outStamp) {
        outStamp->presetsNotifySeq = EditStoreBridge::readNotifyFileSequence(presetsNotifyPath());
        outStamp->presetsJsonSha256 = readCurrentPresetsJsonSha256();
        outStamp->valid = true;
    }
    return deleted != 0;
}

}  // namespace rawlab
