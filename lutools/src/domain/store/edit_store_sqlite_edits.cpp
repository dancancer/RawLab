#include "domain/store/edit_store_sqlite_internal.h"
#include "domain/store/edit_store_identity_sql.h"

#include "domain/effects/photo_local_masks.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

namespace {

const Json* arrayAt(const Json& node, const char* key) {
    if (!node.is_object()) return nullptr;
    const auto it = node.find(key);
    return it != node.end() && it->is_array() ? &*it : nullptr;
}

Json* objectAt(Json* node, const char* key, const char* otherKey) {
    if (!node || !node->is_object()) return nullptr;
    auto it = node->find(key);
    if (it == node->end()) it = node->find(otherKey);
    return it != node->end() && it->is_object() ? &*it : nullptr;
}

std::string labelAt(const Json& node, const char* key) {
    if (!node.is_object()) return {};
    const auto it = node.find(key);
    return it != node.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool isRasterWithoutData(const Json& component) {
    if (!component.is_object()) return false;
    const auto raster = component.find("raster");
    const bool hasNoKind = !component.contains("kind") || component.at("kind").is_null();
    if (raster == component.end()) return labelAt(component, "kind") == "raster";
    return raster->is_object() && !raster->contains("data") && (hasNoKind || labelAt(component, "kind") == "raster");
}

std::vector<const Json*> rastersInLayer(const Json* layers, const std::string& layerId) {
    std::vector<const Json*> rasters;
    if (!layers) return rasters;
    for (const Json& layer : *layers) {
        const Json* components = labelAt(layer, "id") == layerId ? arrayAt(layer, "components") : nullptr;
        if (!components) continue;
        for (const Json& component : *components) {
            if (labelAt(component, "kind") == "raster" && component.contains("raster")) rasters.push_back(&component);
        }
    }
    return rasters;
}

// 没有 id 的图层和组件，代理以后没法指明改哪一个，这里补成 "<prefix><marker><位置>"。位置号被占用时从列表末尾往后找，
// 超过长度上限时截短 prefix。两项同 id 时分不清代理指的是哪一个，按 id 删除还会一起删掉，所以整次拒绝。
void giveFreeIds(Json& items, const std::string& prefix, const std::string& marker) {
    std::set<std::string> taken;
    for (const Json& item : items) {
        const std::string id = labelAt(item, "id");
        if (id.empty() || taken.insert(id).second) continue;
        throw StoreError(2, "invalid_argument", "Two mask layers or components have the id \"" + id + "\". Give each one its own id");
    }
    size_t position = 0;
    for (Json& item : items) {
        size_t number = ++position;
        if (!item.is_object() || (item.contains("id") && !item.at("id").is_null() && item.at("id") != "")) continue;
        std::string id;
        do {
            const std::string suffix = marker + std::to_string(number);
            size_t length = std::min(prefix.size(), kLocalMaskMaxIdBytes - suffix.size());
            while (length < prefix.size() && (static_cast<unsigned char>(prefix[length]) & 0xC0u) == 0x80u) --length;
            id = prefix.substr(0, length) + suffix;
            number = std::max(number, items.size()) + 1;
        } while (!taken.insert(id).second);
        item["id"] = id;
    }
}

}

bool mentionsRaster(const Json& node) {
    if (node.is_object() && (node.contains("raster") || labelAt(node, "kind") == "raster")) return true;
    return node.is_structured() && std::any_of(node.begin(), node.end(), mentionsRaster);
}

Json* settingsInEdit(Json& edit) {
    if (Json* windows = objectAt(&edit, "Settings", "Settings")) return windows;
    Json* state = objectAt(&edit, "state", "state");
    return objectAt(state ? state : &edit, "settings", "Settings");
}

Json* localMasksInEdit(Json& edit) {
    return objectAt(settingsInEdit(edit), "localMasks", "LocalMasks");
}

bool lacksRasterData(const Json& localMasks) {
    const Json* layers = arrayAt(localMasks, "layers");
    return layers && std::any_of(layers->begin(), layers->end(), [](const Json& layer) {
        const Json* components = arrayAt(layer, "components");
        return components && std::any_of(components->begin(), components->end(), isRasterWithoutData);
    });
}

bool fillRasterMaskData(Json& localMasks, const std::string& storedEdit) {
    Json edit = Json::parse(storedEdit, nullptr, false);
    const Json* stored = localMasksInEdit(edit);
    if (!mentionsRaster(localMasks) && !(stored && mentionsRaster(*stored))) return false;
    if (!arrayAt(localMasks, "layers")) return true;
    const Json* storedLayers = stored ? arrayAt(*stored, "layers") : nullptr;
    Json& layers = localMasks["layers"];
    for (Json& layer : layers) {
        const std::string layerId = labelAt(layer, "id");
        const auto reject = [&](const std::string& componentId) {
            throw StoreError(2, "invalid_argument", "Image mask not found: layer \"" + layerId + "\", component \"" +
                componentId + "\". Send it back as listed, with the same ids, size and source");
        };
        const std::vector<const Json*> rasters = rastersInLayer(storedLayers, layerId);
        if (!arrayAt(layer, "components")) {
            if (!rasters.empty()) reject(labelAt(*rasters.front(), "id"));
            continue;
        }
        for (Json& component : layer["components"]) {
            const std::string id = labelAt(component, "id");
            if (!isRasterWithoutData(component)) continue;
            const Json given = component.value("raster", Json::object());
            const Json* match = nullptr;
            for (const Json* candidate : rasters) {
                const Json& raster = candidate->at("raster");
                bool same = labelAt(*candidate, "id") == id && raster.is_object();
                for (const auto& field : given.items()) {
                    // 羽化是可以改的参数，不用来认蒙版。
                    if (field.key() != "feather") same = same && raster.value(field.key(), Json()) == field.value();
                }
                if (!same) continue;
                if (match && *match != raster) reject(id);
                match = &raster;
            }
            if (!match) reject(id);
            component["kind"] = "raster";
            component["raster"] = *match;
            if (given.contains("feather")) component["raster"]["feather"] = given.at("feather");
        }
    }
    giveFreeIds(layers, "mask", "-");
    for (Json& layer : layers) {
        if (arrayAt(layer, "components")) giveFreeIds(layer["components"], labelAt(layer, "id"), "-c");
    }
    return true;
}

void EditStoreSqlite::upsertEdit(const std::string& photoKey, const std::string& recordJson) {
    requireValidPhotoKey(photoKey);
    Json input = parseStrictJsonObject(recordJson, 2, "invalid_argument");
    normalizeNegativeZeroJson(input);

    Json identityJson = Json::object();
    Json canonicalState = Json::object();
    Json unknownSlices = Json::object();
    std::string platKind = "canonical";
    int64_t updatedAtMs = platform::currentUnixMillis();

    if (input.contains("identity") && input.at("identity").is_object()) {
        identityJson = input.at("identity");
    } else if (input.contains("Identity") && input.at("Identity").is_object()) {
        identityJson = input.at("Identity");
    }
    if (input.contains("unknown_slices") && input.at("unknown_slices").is_object()) {
        unknownSlices = input.at("unknown_slices");
    }
    if (input.contains("updated_at_ms") && input.at("updated_at_ms").is_number_integer()) {
        updatedAtMs = input.at("updated_at_ms").get<int64_t>();
    }

    auto stripEnvelopeKeysFromUnknownRecord = [](Json& unk) {
        if (unk.contains("record") && unk.at("record").is_object()) {
            Json& recUnk = unk.at("record");
            for (const char* k : {"identity", "Identity", "unknown_slices", "updated_at_ms",
                                  "source_kind", "source_note", "source_timestamp_ms", "provenance"}) {
                recUnk.erase(k);
            }
            if (recUnk.empty()) {
                unk.erase("record");
            }
        }
    };

    if (input.contains("Settings") && input.at("Settings").is_object()) {
        auto [canon, unk] = canonicalizeWindowsRecord(input);
        stripEnvelopeKeysFromUnknownRecord(unk);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, true);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = "windows";
    } else if (input.contains("state") && input.at("state").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input.at("state"), platform_ == StorePlatform::IOS);
        canonicalState = std::move(canon);
        for (const auto& kv : input.items()) {
            if (kv.key() != "identity" && kv.key() != "state" &&
                kv.key() != "unknown_slices" && kv.key() != "updated_at_ms" &&
                kv.key() != "source_kind" && kv.key() != "source_note" &&
                kv.key() != "source_timestamp_ms" && kv.key() != "provenance") {
                unk["record_" + kv.key()] = kv.value();
            }
        }
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        platKind = (platform_ == StorePlatform::IOS) ? "ios" : "macos";
        if (auto u = parseUpdatedAtMs(input.at("state")); u.has_value()) updatedAtMs = *u;
    } else if (input.contains("settings") && input.at("settings").is_object()) {
        auto [canon, unk] = canonicalizeAppleState(input, platform_ == StorePlatform::IOS);
        stripEnvelopeKeysFromUnknownRecord(unk);
        canonicalState = std::move(canon);
        stripKnownWave2UnknownSettings(unknownSlices, false);
        mergeUnknownSlices(unknownSlices, unk);
        if (auto u = parseUpdatedAtMs(input); u.has_value()) updatedAtMs = *u;
    } else {
        canonicalState = input;
        for (const char* k : {"identity", "Identity", "unknown_slices", "updated_at_ms",
                              "source_kind", "source_note", "source_timestamp_ms", "provenance"}) {
            canonicalState.erase(k);
        }
        stripKnownWave2UnknownSettings(unknownSlices, platform_ == StorePlatform::Windows);
    }

    const EditProvenance prov = parseAndValidateEditProvenance(
        input, EditProvenance{"user", "", updatedAtMs});
    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    const std::string idStr = dumpCompactJson(identityJson);
    const std::string stateStr = dumpCompactJson(canonicalState);
    const std::string unkStr = dumpCompactJson(unknownSlices);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        int64_t savedUpdatedAtMs = updatedAtMs;
        std::string resolvedFp;
        if (isDesktopIdentityPlatform(platform_)) {
            // 保存时不读照片内容：沿用大小时间未变的已有指纹或内存缓存，若原位置换了异物则先归档旧记录与旧快照。
            resolvedFp = syncSingleRowFingerprintForSaveInTxLocked(
                effectiveKey, lookupKey, idStr, savedUpdatedAtMs);
        }
        SqliteStmt st(editsDb_,
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
            "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
            "deleted_tombstone, updated_at_ms, source_kind, source_note, source_timestamp_ms) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, NULL, 0, 0, ?7, ?8, ?9, ?10) "
            "ON CONFLICT(photo_key) DO UPDATE SET "
            "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
            "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
            "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=NULL, "
            "is_unusable=0, deleted_tombstone=0, updated_at_ms=excluded.updated_at_ms, "
            "source_kind=excluded.source_kind, source_note=excluded.source_note, "
            "source_timestamp_ms=excluded.source_timestamp_ms;");
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, platKind);
        st.bindText(4, idStr);
        st.bindText(5, stateStr);
        st.bindText(6, unkStr);
        st.bindInt64(7, savedUpdatedAtMs);
        st.bindText(8, prov.sourceKind);
        st.bindText(9, prov.sourceNote);
        st.bindInt64(10, prov.sourceTimestampMs);
        st.stepDone(editsDb_);
        if (isDesktopIdentityPlatform(platform_)) {
            const ParsedIdentityInfo parsedId = parseIdentityJsonString(idStr, effectiveKey);
            upsertFingerprintRowInTxLocked(
                editsDb_,
                platform_ == StorePlatform::Windows,
                FingerprintRow{
                    effectiveKey,
                    lookupKey,
                    parsedId.fileName,
                    parsedId.fileSize,
                    parsedId.mtimeNs,
                    resolvedFp,
                    idStr,
                    savedUpdatedAtMs,
                });
        }
        seq = bumpNotifySeqInTxLocked(editsDb_);
        lastSyncedFingerprintNotifySeq_ = seq;
        tx.commit();
    });
    clearBackfillSkipKey(photoKey);
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getEdit(const std::string& photoKey, bool includeTombstone, EditRecordEntry& outEntry) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        const char* sql = winMode
            ? "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
            : "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
              "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
              "source_kind, source_note, source_timestamp_ms "
              "FROM edit_records WHERE photo_key = ?1 LIMIT 1;";
        SqliteStmt st(editsDb_, sql);
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        const bool tombstone = st.colInt(7) != 0;
        if (tombstone && !includeTombstone) {
            found = false;
            return;
        }
        outEntry.photoKey = st.colText(0);
        outEntry.platformKind = st.colText(1);
        outEntry.identityJson = st.colText(2);
        outEntry.canonicalStateJson = st.colText(3);
        outEntry.unknownSlicesJson = st.colText(4);
        outEntry.rawUnusableBlob = st.colIsNull(5) ? "" : st.colText(5);
        outEntry.isUnusable = st.colInt(6) != 0;
        outEntry.deletedTombstone = tombstone;
        outEntry.updatedAtMs = st.colInt64(8);
        outEntry.sourceKind = st.colIsNull(9) ? "user" : st.colText(9);
        outEntry.sourceNote = st.colIsNull(10) ? "" : st.colText(10);
        outEntry.sourceTimestampMs = st.colIsNull(11) ? 0 : st.colInt64(11);
        found = true;
    });
    return found;
}

bool EditStoreSqlite::deleteEdit(const std::string& photoKey, bool writeTombstone, bool clearMigration) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    bool existed = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        existed = false;
        seq = 0;
        std::string effectiveKey = photoKey;
        const bool winMode = (platform_ == StorePlatform::Windows);
        SqliteTx tx(editsDb_);
        EditRecordEntry prevActiveRec;
        const bool hadActiveRec = isDesktopIdentityPlatform(platform_) &&
            selectActiveEditRecordLocked(editsDb_, lookupKey, winMode, prevActiveRec);
        FingerprintRow prevFpRow;
        const bool hadFpRow = isDesktopIdentityPlatform(platform_) &&
            selectFingerprintRowLocked(editsDb_, lookupKey, winMode, prevFpRow);
        {
            SqliteStmt findSt(editsDb_,
                winMode
                    ? "SELECT photo_key FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            existed = findSt.stepRow(editsDb_);
            if (existed) {
                effectiveKey = findSt.colText(0);
            }
        }
        if (writeTombstone) {
            SqliteStmt st(editsDb_,
                "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
                "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
                "deleted_tombstone, updated_at_ms, source_kind, source_note, source_timestamp_ms) "
                "VALUES(?1, ?2, ?3, '{}', '{}', '{}', NULL, 0, 1, ?4, 'user', '', 0) "
                "ON CONFLICT(photo_key) DO UPDATE SET "
                "lookup_key=excluded.lookup_key, deleted_tombstone=1, is_unusable=0, "
                "raw_unusable_blob=NULL, updated_at_ms=excluded.updated_at_ms, "
                "source_kind='user', source_note='', source_timestamp_ms=0;");
            st.bindText(1, effectiveKey);
            st.bindText(2, lookupKey);
            st.bindText(3, platform_ == StorePlatform::IOS ? "ios" : (platform_ == StorePlatform::Windows ? "windows" : "canonical"));
            st.bindInt64(4, platform::currentUnixMillis());
            st.stepDone(editsDb_);
        } else if (existed) {
            SqliteStmt delSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM edit_records WHERE lookup_key = ?1;"
                    : "DELETE FROM edit_records WHERE photo_key = ?1;");
            delSt.bindText(1, lookupKey);
            delSt.stepDone(editsDb_);
        }
        if (clearMigration) {
            SqliteStmt migDel(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                    : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
            migDel.bindText(1, lookupKey);
            migDel.stepDone(editsDb_);
        }
        if (isDesktopIdentityPlatform(platform_) && !writeTombstone && (hadActiveRec || hadFpRow)) {
            // 桌面重置删除 edit_records 时保留或补建 edit_fingerprints 行，标记该照片最后一次状态是没有编辑，防止旧编辑复活。
            FingerprintRow resetRow;
            bool dummyWrite = false;
            if (computeSyncedFingerprintRow(
                    hadActiveRec ? &prevActiveRec : nullptr,
                    hadFpRow ? &prevFpRow : nullptr,
                    winMode,
                    linuxLegacyTimeCompat_,
                    resetRow,
                    dummyWrite)) {
                if (resetRow.contentFingerprint.empty() && resetRow.fileSize > 0u) {
                    const ParsedIdentityInfo pInfo = parseIdentityJsonString(resetRow.identityJson, resetRow.photoKey);
                    if (const auto cached = platform::lookupCachedPhotoFingerprint(
                            pInfo.path.empty() ? resetRow.photoKey : pInfo.path,
                            resetRow.fileSize,
                            resetRow.mtimeNs,
                            pInfo.hasPosixFileNumber ? pInfo.posixFileNumber : 0u,
                            pInfo.hasWinCreated ? pInfo.winCreatedTicks : 0,
                            pInfo.hasWinFileId ? pInfo.winFileId : "",
                            winMode);
                        cached.has_value()) {
                        resetRow.contentFingerprint = *cached;
                    }
                }
                const int64_t maxFpTs = maxKnownUpdatedAtForFingerprintLocked(editsDb_, resetRow.contentFingerprint);
                resetRow.updatedAtMs = std::max({platform::currentUnixMillis(), resetRow.updatedAtMs + 1, maxFpTs + 1});
                upsertFingerprintRowInTxLocked(editsDb_, winMode, resetRow);
                seq = bumpNotifySeqInTxLocked(editsDb_);
            }
        }
        if (seq == 0 && (existed || writeTombstone || clearMigration)) {
            seq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return existed;
}

std::string EditStoreSqlite::listEditsJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json keys = Json::array();
        Json deleted = Json::array();
        Json unusable = Json::array();

        SqliteStmt st(editsDb_,
            "SELECT photo_key, is_unusable, deleted_tombstone FROM edit_records ORDER BY photo_key ASC;");
        while (st.stepRow(editsDb_)) {
            const std::string pk = st.colText(0);
            if (st.colInt(2) != 0) deleted.push_back(pk);
            else if (st.colInt(1) != 0) unusable.push_back(pk);
            else keys.push_back(pk);
        }
        out = dumpCompactJson(Json{
            {"keys", std::move(keys)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
        });
    });
    return out;
}

std::string EditStoreSqlite::exportEditsSnapshotJson() {
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string out;
    executeWithEditsCorruptRecoveryLocked([&]() {
        Json records = Json::object();
        Json deleted = Json::array();
        Json unusable = Json::object();
        Json migrations = Json::object();

        {
            SqliteStmt st(editsDb_,
                "SELECT photo_key, platform_kind, identity_json, canonical_state_json, unknown_slices_json, "
                "raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, "
                "source_kind, source_note, source_timestamp_ms "
                "FROM edit_records ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                const std::string pk = st.colText(0);
                if (st.colInt(7) != 0) {
                    deleted.push_back(pk);
                } else if (st.colInt(6) != 0) {
                    unusable[pk] = st.colText(5);
                } else {
                    records[pk] = {
                        {"platform_kind", st.colText(1)},
                        {"identity", Json::parse(st.colText(2))},
                        {"state", Json::parse(st.colText(3))},
                        {"unknown_slices", Json::parse(st.colText(4))},
                        {"updated_at_ms", st.colInt64(8)},
                        {"source_kind", st.colIsNull(9) ? "user" : st.colText(9)},
                        {"source_note", st.colIsNull(10) ? "" : st.colText(10)},
                        {"source_timestamp_ms", st.colIsNull(11) ? 0 : st.colInt64(11)},
                    };
                }
            }
        }
        {
            SqliteStmt st(editsDb_, "SELECT photo_key, migration_json FROM processing_migrations ORDER BY photo_key ASC;");
            while (st.stepRow(editsDb_)) {
                migrations[st.colText(0)] = Json::parse(st.colText(1));
            }
        }

        Json rootUnknown = Json::object();
        const std::string unkStr = getMetaValue(editsDb_, "root_unknown_json");
        if (!unkStr.empty()) {
            try {
                rootUnknown = Json::parse(unkStr);
                normalizeNegativeZeroJson(rootUnknown);
            } catch (...) {}
        }

        int64_t snapshotCount = 0;
        {
            SqliteStmt stSnap(editsDb_, "SELECT count(*) FROM edit_snapshots;");
            if (stSnap.stepRow(editsDb_)) {
                snapshotCount = stSnap.colInt64(0);
            }
        }

        out = dumpCompactJson(Json{
            {"schema_version", 1},
            {"notify_seq", std::stoull(getMetaValue(editsDb_, "notify_seq", "0"))},
            {"snapshot_count", snapshotCount},
            {"records", std::move(records)},
            {"deleted", std::move(deleted)},
            {"unusable", std::move(unusable)},
            {"processing_migrations", std::move(migrations)},
            {"root_unknown", std::move(rootUnknown)},
        });
    });
    return out;
}

void EditStoreSqlite::upsertProcessingMigration(const std::string& photoKey, const std::string& migrationJson) {
    requireValidPhotoKey(photoKey);
    (void)parseStrictJsonObject(migrationJson, 2, "invalid_argument");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        seq = 0;
        std::string effectiveKey = photoKey;
        SqliteTx tx(editsDb_);
        if (platform_ == StorePlatform::Windows) {
            SqliteStmt findSt(editsDb_, "SELECT photo_key FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;");
            findSt.bindText(1, lookupKey);
            if (findSt.stepRow(editsDb_)) {
                effectiveKey = findSt.colText(0);
            }
        }
        SqliteStmt st(editsDb_,
            "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) VALUES(?1, ?2, ?3) "
            "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");
        st.bindText(1, effectiveKey);
        st.bindText(2, lookupKey);
        st.bindText(3, migrationJson);
        st.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(editsNotifyPath_, seq);
}

bool EditStoreSqlite::getProcessingMigration(const std::string& photoKey, std::string& outMigrationJson) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool found = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        const bool winMode = (platform_ == StorePlatform::Windows);
        SqliteStmt st(editsDb_,
            winMode
                ? "SELECT migration_json FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;"
                : "SELECT migration_json FROM processing_migrations WHERE photo_key = ?1 LIMIT 1;");
        st.bindText(1, winMode ? asciiLower(photoKey) : photoKey);
        if (!st.stepRow(editsDb_)) {
            found = false;
            return;
        }
        outMigrationJson = st.colText(0);
        found = true;
    });
    return found;
}

}
}
