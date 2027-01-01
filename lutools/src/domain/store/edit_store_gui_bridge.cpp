#include "domain/store/edit_store_internal.h"
#include "domain/store/edit_store_sqlite_raii.h"
#include "domain/store/edit_store_identity_sql.h"
#include "base/sha256.h"

#include <algorithm>
#include <map>
#include <optional>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

namespace {

// 记录 edits.json 与库最近一次一致的时刻（取当前时间与库内最大 updated_at_ms 中的较大者）。
void recordBridgeJsonSyncedAtMs(sqlite3* editsDb) {
    int64_t maxUpdatedAt = 0;
    SqliteStmt maxSt(editsDb,
        "SELECT MAX((SELECT COALESCE(MAX(updated_at_ms), 0) FROM edit_records), "
        "(SELECT COALESCE(MAX(updated_at_ms), 0) FROM edit_fingerprints));");
    if (maxSt.stepRow(editsDb)) {
        maxUpdatedAt = maxSt.colInt64(0);
    }
    const int64_t syncedAtMs = std::max<int64_t>(platform::currentUnixMillis(), maxUpdatedAt);
    setMetaValue(editsDb, "bridge_json_synced_at_ms", std::to_string(syncedAtMs));
}

// 在 edits.json 写盘成功之后再用小事务记下指纹与同步时刻，避免写盘失败时误把旧文件当外部改动。
void recordEditsBridgeMirrorMetaAfterWrite(
    sqlite3* editsDb,
    const std::filesystem::path& editsJsonPath,
    const std::string& encodedJson) {
    SqliteTx metaTx(editsDb);
    setMetaValue(editsDb, "bridge_json_sha256", hash::sha256Bytes(encodedJson.data(), encodedJson.size()));
    recordBridgeJsonSyncedAtMs(editsDb);
    if (encodedJson.size() > kAlwaysHashBridgeThresholdBytes) {
        uint64_t writtenSize = 0;
        const std::string statSig = readFileStatSignature(editsJsonPath, writtenSize);
        if (!statSig.empty()) {
            setMetaValue(editsDb, "bridge_json_stat", statSig);
        }
    }
    metaTx.commit();
}

void recordPresetsBridgeShaAfterWrite(sqlite3* presetsDb, const std::string& encodedJson) {
    SqliteTx metaTx(presetsDb);
    setMetaValue(presetsDb, "bridge_json_sha256", hash::sha256Bytes(encodedJson.data(), encodedJson.size()));
    metaTx.commit();
}

}  // namespace

void EditStoreSqlite::reconcileExternalPresetsJsonLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(presetsJsonPath_, ec)) {
        return;
    }
    const std::string rawBytes = platform::readFileBytes(presetsJsonPath_, 6, "output_io_error");
    const std::string sha = hash::sha256Bytes(rawBytes.data(), rawBytes.size());
    if (getMetaValue(presetsDb_, "bridge_json_sha256") == sha) {
        return;
    }

    // 外部改过 presets.json 时按规则合并，不清空库里已有预设和已退役记录。
    SqliteTx tx(presetsDb_);
    migrateLegacyPresetsInTxLocked();
    tx.commit();
}

EditStoreSqlite::PresetSaveOutcome EditStoreSqlite::savePresetWithJsonBridge(
    const std::string& normalizedName,
    bool overwrite,
    bool isHdr,
    std::optional<int> hdrProcVer,
    bool effectiveIsRaw,
    int procVer,
    const Json& recipeCtx,
    const Json& values,
    const PresetCallbacks& callbacks) {
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string encodedJson;
    PresetSaveOutcome outcome;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        reconcileExternalPresetsJsonLocked();

        if (!normalizedName.empty()) {
            SqliteStmt st(presetsDb_, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Preset name conflicts with an unreadable future entry: " + normalizedName);
            }
        }

        std::optional<std::string> existingId;
        int64_t existingCreatedAt = 0;
        int64_t existingUpdatedAt = 0;
        {
            SqliteStmt st(presetsDb_,
                "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
            st.bindText(1, normalizedName);
            if (st.stepRow(presetsDb_)) {
                existingId = st.colText(0);
                existingCreatedAt = st.colInt64(1);
                existingUpdatedAt = st.colInt64(2);
            }
        }

        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        std::string pid;
        std::string action;
        int64_t createdAt = nowMs;
        int64_t updatedAt = nowMs;

        if (existingId.has_value()) {
            if (!overwrite) {
                throw StoreError(2, "invalid_argument",
                    "Preset '" + normalizedName + "' already exists; pass overwrite=true to update");
            }
            pid = *existingId;
            createdAt = existingCreatedAt;
            updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
            action = "updated";
        } else {
            auto isIdForbidden = [&](const std::string& cand) -> bool {
                {
                    SqliteStmt rSt(presetsDb_, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
                    rSt.bindText(1, cand);
                    if (rSt.stepRow(presetsDb_)) return true;
                }
                {
                    SqliteStmt pSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
                    pSt.bindText(1, cand);
                    if (pSt.stepRow(presetsDb_)) return true;
                }
                return false;
            };
            for (int attempt = 0; attempt < 16; ++attempt) {
                const std::string cand = callbacks.generateUuid ? callbacks.generateUuid() : platform::generateUuidV4Lowercase();
                if (isCanonicalUuidLower(cand) && !isIdForbidden(cand)) {
                    pid = cand;
                    break;
                }
            }
            if (pid.empty()) {
                throw StoreError(6, "output_io_error", "Failed to allocate unique preset UUID");
            }
            action = "created";
        }

        Json source = {
            {"identifier", "preset:" + pid},
            {"is_raw", effectiveIsRaw},
            {"processing_version", procVer},
            {"recipe", recipeCtx},
        };
        if (hdrProcVer.has_value()) {
            source["hdr_processing_version"] = *hdrProcVer;
        }
        const int payloadVer = isHdr ? 2 : 1;
        Json payload = {
            {"payload_version", payloadVer},
            {"scope_version", payloadVer},
            {"source", std::move(source)},
            {"values", values},
        };
        normalizeNegativeZeroJson(payload);

        {
            SqliteTx tx(presetsDb_);
            SqliteStmt upSt(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
                "ON CONFLICT(id) DO UPDATE SET "
                "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
                "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
            upSt.bindText(1, pid);
            upSt.bindText(2, normalizedName);
            upSt.bindInt64(3, createdAt);
            upSt.bindInt64(4, updatedAt);
            upSt.bindText(5, dumpCompactJson(payload));
            upSt.stepDone(presetsDb_);

            std::vector<std::string> readableSlices;
            std::vector<std::string> unusableSlices;
            {
                SqliteStmt rdSt(presetsDb_,
                    "SELECT id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json "
                    "FROM presets ORDER BY rowid ASC;");
                while (rdSt.stepRow(presetsDb_)) {
                    if (rdSt.colInt(5) != 0) {
                        unusableSlices.push_back(rdSt.colText(6));
                    } else {
                        Json entry = {
                            {"id", rdSt.colText(0)},
                            {"name", rdSt.colText(1)},
                            {"created_at", rdSt.colInt64(2)},
                            {"updated_at", rdSt.colInt64(3)},
                            {"payload", Json::parse(rdSt.colText(4))},
                        };
                        readableSlices.push_back(dumpCompactJson(entry));
                    }
                }
            }
            std::vector<std::string> retiredIds;
            {
                SqliteStmt retSt(presetsDb_, "SELECT id FROM retired_preset_ids ORDER BY rowid ASC;");
                while (retSt.stepRow(presetsDb_)) retiredIds.push_back(retSt.colText(0));
            }

            encodedJson = "{\"presets\":[";
            bool first = true;
            for (const auto& s : readableSlices) {
                if (!first) encodedJson.push_back(',');
                first = false;
                encodedJson += s;
            }
            for (const auto& s : unusableSlices) {
                if (!first) encodedJson.push_back(',');
                first = false;
                encodedJson += s;
            }
            encodedJson += "],\"registry_version\":1,\"retired_ids\":";
            encodedJson += dumpCompactJson(Json(retiredIds));
            encodedJson.push_back('}');

            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }
        outcome = PresetSaveOutcome{action, pid, normalizedName, presetsJsonPath_};
    });

    platform::atomicWriteBytes(presetsJsonPath_, encodedJson);
    recordPresetsBridgeShaAfterWrite(presetsDb_, encodedJson);
    writeNotifyFileLocked(presetsNotifyPath_, seq);

    return outcome;
}

void EditStoreSqlite::reconcileExternalEditsJsonLocked(bool isWindows, bool forceFileWins) {
    std::error_code ec;
    if (!std::filesystem::exists(editsJsonPath_, ec)) {
        return;
    }
    uint64_t fileSize = 0;
    const std::string statSig = readFileStatSignature(editsJsonPath_, fileSize);
    if (fileSize > kAlwaysHashBridgeThresholdBytes && !statSig.empty() &&
        getMetaValue(editsDb_, "bridge_json_stat") == statSig) {
        return;
    }
    const std::string rawBytes = platform::readFileBytes(editsJsonPath_, 6, "output_io_error");
    const std::string sha = hash::sha256Bytes(rawBytes.data(), rawBytes.size());
    if (getMetaValue(editsDb_, "bridge_json_sha256") == sha) {
        if (fileSize > kAlwaysHashBridgeThresholdBytes && !statSig.empty() &&
            getMetaValue(editsDb_, "bridge_json_stat") != statSig) {
            setMetaValue(editsDb_, "bridge_json_stat", statSig);
        }
        return;
    }

    {
        StrictJsonScanner scanner(rawBytes);
        const JsonNode rootNode = scanner.scanRoot();
        if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Unsupported or corrupt edits.json");
        }
        if (isWindows) {
            const JsonNode* verNode = nullptr;
            const JsonNode* recordsNode = nullptr;
            for (const auto& [k, child] : rootNode.members) {
                if (k == "Version") verNode = &child;
                else if (k == "Records") recordsNode = &child;
            }
            if (!isVersionOneLiteral(verNode) || recordsNode == nullptr ||
                recordsNode->kind != JsonNode::Kind::Object || recordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt Windows edits.json");
            }
        } else {
            const JsonNode* verNode = nullptr;
            const JsonNode* recordsNode = nullptr;
            for (const auto& [k, child] : rootNode.members) {
                if (k == "version") verNode = &child;
                else if (k == "records") recordsNode = &child;
            }
            if (!isVersionOneLiteral(verNode) || recordsNode == nullptr ||
                recordsNode->kind != JsonNode::Kind::Object || recordsNode->ownDuplicateKey) {
                throw StoreError(6, "output_io_error", "Unsupported or corrupt macOS edits.json");
            }
        }
    }

    // 外部改过 edits.json（最多只镜像 128 条）时，按既有规则合并文件里的记录与回执，保留库中其余记录不清空。
    SqliteTx tx(editsDb_);
    if (forceFileWins) {
        // 备份恢复且 edits.json 比备份新时，这一次以文件为准，同时记录基准时刻保护恢复后的新保存。
        recordBridgeJsonSyncedAtMs(editsDb_);
    }
    migrateLegacyEditsInTxLocked();
    tx.commit();
}

void EditStoreSqlite::syncEditWithJsonBridge(
    bool isWindows,
    const std::string& photoKey,
    const std::function<EditSyncBridgeUpdate(const EditSyncBridgeContext&)>& mutator,
    const AutoSnapshotOptions& autoSnapshot) {
    requireValidPhotoKey(photoKey);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    uint64_t seq = 0;
    std::string encodedJson;
    bool wroteJsonMirror = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        wroteJsonMirror = false;
        encodedJson.clear();
        reconcileExternalEditsJsonLocked(isWindows);

        EditSyncBridgeContext ctx;
        const std::string unkRootStr = getMetaValue(editsDb_, "root_unknown_json");
        if (!unkRootStr.empty()) {
            StrictJsonScanner sc(unkRootStr);
            const JsonNode rn = sc.scanRoot();
            if (rn.kind == JsonNode::Kind::Object) {
                for (const auto& [k, child] : rn.members) {
                    ctx.unknownRootSlices[k] = unkRootStr.substr(child.start, child.end - child.start);
                }
            }
        }

        const std::string lookupKey = makeLookupKey(photoKey, isWindows ? StorePlatform::Windows : StorePlatform::MacOS, isWindows);
        std::string effectivePhotoKey = photoKey;
        {
            SqliteStmt st(editsDb_,
                isWindows
                    ? "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone, "
                      "source_kind, source_note, source_timestamp_ms "
                      "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone, "
                      "source_kind, source_note, source_timestamp_ms "
                      "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            st.bindText(1, lookupKey);
            if (st.stepRow(editsDb_)) {
                effectivePhotoKey = st.colText(0);
                const bool isTombstone = (st.colInt(5) != 0);
                if (!isTombstone) {
                    if (st.colInt(4) != 0) {
                        throw StoreError(6, "output_io_error", "Corrupt or unsupported record for " + photoKey + " in edits store");
                    }
                    ctx.existingSourceKind = st.colIsNull(6) ? "user" : st.colText(6);
                    ctx.existingSourceNote = st.colIsNull(7) ? "" : st.colText(7);
                    ctx.existingSourceTimestampMs = st.colIsNull(8) ? 0 : st.colInt64(8);
                    const std::string unkStr = st.colText(1);
                    std::string rawSlice;
                    try {
                        const Json unkJson = Json::parse(unkStr);
                        if (unkJson.is_object() && unkJson.contains("raw_bridge_slice") &&
                            unkJson.at("raw_bridge_slice").is_string()) {
                            rawSlice = unkJson.at("raw_bridge_slice").get<std::string>();
                        }
                    } catch (...) {
                    }
                    if (!rawSlice.empty()) {
                        ctx.existingRecordJson = std::move(rawSlice);
                    } else {
                        const Json idJ = Json::parse(st.colText(3));
                        const Json stJ = Json::parse(st.colText(2));
                        if (isWindows) {
                            ctx.existingRecordJson = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                        } else {
                            ctx.existingRecordJson = dumpCompactJson(Json{{"identity", idJ}, {"state", stJ}});
                        }
                    }
                }
            }
        }
        {
            SqliteStmt stAllMig(editsDb_, "SELECT count(*) FROM processing_migrations;");
            if (stAllMig.stepRow(editsDb_) && stAllMig.colInt(0) > 0) {
                ctx.hasMigrationMap = true;
            }
        }
        std::string effectiveMigPhotoKey = effectivePhotoKey;
        {
            SqliteStmt stMig(editsDb_,
                isWindows
                    ? "SELECT photo_key, migration_json FROM processing_migrations WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, migration_json FROM processing_migrations WHERE photo_key = ?1 LIMIT 1;");
            stMig.bindText(1, lookupKey);
            if (stMig.stepRow(editsDb_)) {
                effectiveMigPhotoKey = stMig.colText(0);
                ctx.existingMigrationJson = stMig.colText(1);
            }
        }

        const EditSyncBridgeUpdate update = mutator(ctx);

        EditProvenance nextProv;
        if (update.provenance.has_value()) {
            nextProv = *update.provenance;
            if (!isValidEditSourceKind(nextProv.sourceKind)) {
                throw StoreError(2, "invalid_argument",
                    "source_kind must be one of 'user', 'agent_mcp', 'agent_cli', 'agent_assistant'");
            }
            if (nextProv.sourceNote.find('\0') != std::string::npos || !isValidUtf8Strict(nextProv.sourceNote) ||
                countUtf8Codepoints(nextProv.sourceNote) > 512) {
                throw StoreError(2, "invalid_argument", "source_note must be valid UTF-8 <= 512 characters");
            }
            if (nextProv.sourceTimestampMs < 0) {
                throw StoreError(2, "invalid_argument", "source_timestamp_ms must be non-negative");
            }
        } else if (ctx.existingRecordJson.has_value()) {
            nextProv.sourceKind = isValidEditSourceKind(ctx.existingSourceKind) ? ctx.existingSourceKind : "user";
            nextProv.sourceNote = ctx.existingSourceNote;
            nextProv.sourceTimestampMs = ctx.existingSourceTimestampMs;
        } else {
            nextProv.sourceKind = "user";
            nextProv.sourceTimestampMs = update.updatedAtMs;
        }

        Json unkStored = Json::object();
        if (!update.unknownSlicesJson.empty()) {
            try { unkStored = Json::parse(update.unknownSlicesJson); } catch (...) {}
        }
        unkStored["raw_bridge_slice"] = update.rawRecordSlice;

        {
            SqliteTx tx(editsDb_);
            if (autoSnapshot.enabled) {
                bool snapCreated = false;
                (void)ensureAutoSnapshotInTxLocked(
                    effectivePhotoKey,
                    lookupKey,
                    ctx.existingRecordJson,
                    autoSnapshot,
                    snapCreated);
            }
            int64_t savedBridgeTs = update.updatedAtMs;
            const std::string bridgeIdStr = update.identityJson.empty() ? "{}" : update.identityJson;
            const std::string bridgeFp = syncSingleRowFingerprintForSaveInTxLocked(
                effectivePhotoKey, lookupKey, bridgeIdStr, savedBridgeTs, false);
            {
                SqliteStmt upSt(editsDb_,
                    "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, canonical_state_json, "
                    "unknown_slices_json, raw_unusable_blob, is_unusable, deleted_tombstone, updated_at_ms, source_kind, "
                    "source_note, source_timestamp_ms) VALUES(?1,?2,?3,?4,?5,?6,NULL,0,0,?7,?8,?9,?10) "
                    "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
                    "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
                    "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=NULL, is_unusable=0, deleted_tombstone=0, "
                    "updated_at_ms=excluded.updated_at_ms, source_kind=excluded.source_kind, source_note=excluded.source_note, "
                    "source_timestamp_ms=excluded.source_timestamp_ms;");
                upSt.bindText(1, effectivePhotoKey);
                upSt.bindText(2, lookupKey);
                upSt.bindText(3, isWindows ? "windows" : "macos");
                upSt.bindText(4, bridgeIdStr);
                upSt.bindText(5, update.canonicalStateJson.empty() ? "{}" : update.canonicalStateJson);
                upSt.bindText(6, dumpCompactJson(unkStored));
                upSt.bindInt64(7, savedBridgeTs);
                upSt.bindText(8, nextProv.sourceKind);
                upSt.bindText(9, nextProv.sourceNote);
                upSt.bindInt64(10, nextProv.sourceTimestampMs);
                upSt.stepDone(editsDb_);
                commitSavedRowFingerprintInTxLocked(isWindows, effectivePhotoKey, lookupKey, bridgeIdStr, bridgeFp, savedBridgeTs);
            }
            if (update.clearMigration) {
                SqliteStmt delMig(editsDb_,
                    isWindows
                        ? "DELETE FROM processing_migrations WHERE lookup_key = ?1;"
                        : "DELETE FROM processing_migrations WHERE photo_key = ?1;");
                delMig.bindText(1, lookupKey);
                delMig.stepDone(editsDb_);
            } else if (update.updatedMigrationJson.has_value()) {
                SqliteStmt upMig(editsDb_,
                    "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) VALUES(?1, ?2, ?3) "
                    "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;");
                upMig.bindText(1, effectiveMigPhotoKey);
                upMig.bindText(2, lookupKey);
                upMig.bindText(3, *update.updatedMigrationJson);
                upMig.stepDone(editsDb_);
            }

            bool projectJsonMirror = false;
            {
                SqliteStmt cntSt(editsDb_,
                    "SELECT count(*) FROM (SELECT 1 FROM edit_records WHERE deleted_tombstone = 0 LIMIT 129);");
                if (cntSt.stepRow(editsDb_)) {
                    projectJsonMirror = (cntSt.colInt(0) <= kJsonBridgeMirrorMaxRecords);
                }
            }
            if (projectJsonMirror) {
                std::map<std::string, std::string> recordSlices;
                {
                    SqliteStmt rdSt(editsDb_,
                        "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, raw_unusable_blob "
                        "FROM edit_records WHERE deleted_tombstone = 0;");
                    while (rdSt.stepRow(editsDb_)) {
                        const std::string pk = rdSt.colText(0);
                        if (rdSt.colInt(4) != 0) {
                            if (!rdSt.colIsNull(5)) {
                                recordSlices[pk] = rdSt.colText(5);
                            }
                            continue;
                        }
                        std::string slice;
                        try {
                            const Json u = Json::parse(rdSt.colText(1));
                            if (u.is_object() && u.contains("raw_bridge_slice") && u.at("raw_bridge_slice").is_string()) {
                                slice = u.at("raw_bridge_slice").get<std::string>();
                            }
                        } catch (...) {}
                        if (slice.empty()) {
                            const Json idJ = Json::parse(rdSt.colText(3));
                            const Json stJ = Json::parse(rdSt.colText(2));
                            if (isWindows) {
                                slice = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                            } else {
                                slice = dumpCompactJson(Json{{"identity", idJ}, {"state", stJ}});
                            }
                        }
                        recordSlices[pk] = std::move(slice);
                    }
                }
                std::map<std::string, std::string> migSlices;
                {
                    SqliteStmt mgSt(editsDb_, "SELECT photo_key, migration_json FROM processing_migrations;");
                    while (mgSt.stepRow(editsDb_)) {
                        migSlices[mgSt.colText(0)] = mgSt.colText(1);
                    }
                }

                std::map<std::string, std::string> rootSlices = ctx.unknownRootSlices;
                if (isWindows) {
                    if (!migSlices.empty()) {
                        rootSlices["MigrationReceipts"] = encodeRawMapSorted(migSlices);
                    }
                    rootSlices["Records"] = encodeRawMapSorted(recordSlices);
                    rootSlices["Version"] = "1";
                } else {
                    rootSlices["records"] = encodeRawMapSorted(recordSlices);
                    if (!migSlices.empty()) {
                        rootSlices["processingMigrations"] = encodeRawMapSorted(migSlices);
                    }
                    rootSlices["version"] = "1";
                }
                encodedJson = encodeRawMapSorted(rootSlices);
                wroteJsonMirror = true;
            }
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
    });

    if (wroteJsonMirror) {
        platform::atomicWriteBytes(editsJsonPath_, encodedJson);
        recordEditsBridgeMirrorMetaAfterWrite(editsDb_, editsJsonPath_, encodedJson);
    }
    writeNotifyFileLocked(editsNotifyPath_, seq);
}


}
}
