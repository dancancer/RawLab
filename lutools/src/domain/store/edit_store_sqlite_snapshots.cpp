#include "domain/store/edit_store_sqlite_internal.h"

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

namespace {

std::string inferRenditionFromRecordJson(const std::optional<std::string>& recordJson) {
    if (!recordJson.has_value() || recordJson->empty()) return "sdr";
    try {
        const Json doc = Json::parse(*recordJson);
        if (!doc.is_object()) return "sdr";
        auto isHdrObj = [](const Json& obj, const char* k, const char* mk) {
            return obj.contains(k) && obj.at(k).is_object() &&
                   obj.at(k).contains(mk) && obj.at(k).at(mk).is_string() &&
                   obj.at(k).at(mk).get<std::string>() == "hdr";
        };
        if (doc.contains("Settings") && doc.at("Settings").is_object()) {
            const Json& ws = doc.at("Settings");
            if (isHdrObj(ws, "Hdr", "Mode") || isHdrObj(ws, "hdr", "mode")) return "hdr";
        }
        const Json* settingsPtr = (doc.contains("state") && doc.at("state").is_object() &&
            doc.at("state").contains("settings") && doc.at("state").at("settings").is_object())
            ? &doc.at("state").at("settings")
            : ((doc.contains("settings") && doc.at("settings").is_object()) ? &doc.at("settings") : nullptr);
        if (settingsPtr && isHdrObj(*settingsPtr, "hdr", "mode")) return "hdr";
    } catch (...) {}
    return "sdr";
}

struct ParsedSnapshotCreateReq {
    std::string photoKey;
    std::string rendition;
    std::string normalizedName;
    Json canonicalPayload;
    int64_t schemaVersion = 25;
    std::optional<std::string> requestedId;
    int64_t createdAt = 0;
    int64_t updatedAt = 0;
};

ParsedSnapshotCreateReq parseSnapshotCreateRequest(
    const std::string& requestJson,
    StorePlatform platform,
    const PresetCallbacks& callbacks) {
    const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");

    if (!req.contains("photo_key") || !req.at("photo_key").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires nonempty string 'photo_key'");
    }
    ParsedSnapshotCreateReq out;
    out.photoKey = req.at("photo_key").get<std::string>();
    requireValidPhotoKey(out.photoKey);

    if (!req.contains("rendition") || !req.at("rendition").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'rendition' ('sdr' or 'hdr')");
    }
    out.rendition = req.at("rendition").get<std::string>();
    if (out.rendition != "sdr" && out.rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }

    if (!req.contains("name") || !req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires string 'name'");
    }
    out.normalizedName = platform::normalizePresetNameUtf8(req.at("name").get<std::string>());
    if (out.normalizedName.empty() || hasControlChars(out.normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    Json rawPayload;
    const bool hasPayloadObj = req.contains("payload");
    const bool hasPayloadStr = req.contains("payload_json");
    if (hasPayloadObj == hasPayloadStr) {
        throw StoreError(2, "invalid_argument", "Snapshot create requires exactly one of 'payload' object or 'payload_json' string");
    }
    if (hasPayloadObj) {
        if (!req.at("payload").is_object()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload' must be a JSON object");
        }
        rawPayload = req.at("payload");
    } else {
        if (!req.at("payload_json").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot 'payload_json' must be a JSON string");
        }
        rawPayload = parseStrictJsonObject(req.at("payload_json").get<std::string>(), 2, "invalid_argument");
    }

    out.canonicalPayload = canonicalizeAndValidateSnapshotPayload(rawPayload, out.rendition, platform == StorePlatform::IOS);

    if (req.contains("schema_version") && !req.at("schema_version").is_null()) {
        if (!isStrictIntJson(req.at("schema_version"), out.schemaVersion) || out.schemaVersion < 1 || out.schemaVersion > 29) {
            throw StoreError(2, "invalid_argument", "Snapshot schema_version must be an integer in 1..29");
        }
    } else if (out.canonicalPayload.at("settings").contains("schemaVersion")) {
        out.schemaVersion = out.canonicalPayload.at("settings").at("schemaVersion").get<int64_t>();
    } else {
        out.schemaVersion = 25;
    }

    if (req.contains("snapshot_id") && !req.at("snapshot_id").is_null()) {
        if (!req.at("snapshot_id").is_string() || !isCanonicalUuidLower(req.at("snapshot_id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
        }
        out.requestedId = req.at("snapshot_id").get<std::string>();
    }

    const int64_t defaultNowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
    out.createdAt = defaultNowMs;
    if (req.contains("created_at") && !req.at("created_at").is_null()) {
        if (!isStrictIntJson(req.at("created_at"), out.createdAt) || out.createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
        }
    } else if (req.contains("created_at_ms") && !req.at("created_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("created_at_ms"), out.createdAt) || out.createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at_ms must be a non-negative integer");
        }
    }
    out.updatedAt = out.createdAt;
    if (req.contains("updated_at") && !req.at("updated_at").is_null()) {
        if (!isStrictIntJson(req.at("updated_at"), out.updatedAt) || out.updatedAt < out.createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
        }
    } else if (req.contains("updated_at_ms") && !req.at("updated_at_ms").is_null()) {
        if (!isStrictIntJson(req.at("updated_at_ms"), out.updatedAt) || out.updatedAt < out.createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at_ms must be >= created_at");
        }
    }
    if (out.createdAt < 0) {
        throw StoreError(2, "invalid_argument", "created_at must be non-negative");
    }
    return out;
}

std::string buildCorruptSnapshotFallbackBlob(
    const std::string& reason,
    const std::string& sid,
    const std::string& pKey,
    const std::string& lKey,
    const std::string& name,
    int64_t schemaVer,
    int64_t createdAt,
    int64_t updatedAt,
    const std::string& payloadRaw) {
    if (reason == "corrupt_payload_json") {
        return payloadRaw;
    }
    return dumpSafeJson(Json{
        {"reason", reason},
        {"snapshot_id", sanitizeUtf8StringField(sid)},
        {"photo_key", sanitizeUtf8StringField(pKey)},
        {"lookup_key", sanitizeUtf8StringField(lKey)},
        {"name", sanitizeUtf8StringField(name)},
        {"schema_version", schemaVer},
        {"created_at", createdAt},
        {"updated_at", updatedAt},
        {"payload_json", safeRawUnusableBlobForJson(payloadRaw)},
    });
}

void quarantineSingleSnapshotRow(sqlite3* editsDb, int64_t rowid, const std::string& fallbackBlob) {
    SqliteStmt upSt(editsDb,
        "UPDATE edit_snapshots SET is_unusable = 1, raw_unusable_blob = COALESCE(raw_unusable_blob, ?2) WHERE rowid = ?1;");
    upSt.bindInt64(1, rowid);
    upSt.bindText(2, fallbackBlob);
    upSt.stepDone(editsDb);
}

void clearSnapshotQuarantineRow(sqlite3* editsDb, int64_t rowid) {
    SqliteStmt upSt(editsDb, "UPDATE edit_snapshots SET is_unusable = 0, raw_unusable_blob = NULL WHERE rowid = ?1;");
    upSt.bindInt64(1, rowid);
    upSt.stepDone(editsDb);
}

struct SnapshotRow {
    int64_t rowid = 0;
    std::string sid;
    std::string pKey;
    std::string lKey;
    std::string rend;
    std::string name;
    int64_t schemaVer = 0;
    std::string payloadRaw;
    int64_t createdAt = 0;
    int64_t updatedAt = 0;
    bool isUnusable = false;
};

SnapshotRow readSnapshotRowCommon(const SqliteStmt& st) {
    SnapshotRow row;
    row.rowid = st.colInt64(0);
    row.sid = st.colText(1);
    row.pKey = st.colText(2);
    row.lKey = st.colText(3);
    row.rend = st.colText(4);
    row.name = st.colText(5);
    row.schemaVer = st.colInt64(6);
    row.payloadRaw = st.colText(7);
    row.createdAt = st.colInt64(8);
    row.updatedAt = st.colInt64(9);
    row.isUnusable = st.colInt(10) != 0;
    return row;
}

bool selectSnapshotRowByIdLocked(sqlite3* editsDb, const std::string& snapshotId, SnapshotRow& outRow) {
    SqliteStmt st(editsDb,
        "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
        "created_at, updated_at, is_unusable FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
    st.bindText(1, snapshotId);
    if (!st.stepRow(editsDb)) return false;
    outRow = readSnapshotRowCommon(st);
    return true;
}

bool hasActiveSnapshotNameConflictLocked(sqlite3* editsDb, const SnapshotRow& row) {
    SqliteStmt dupSt(editsDb,
        "SELECT 1 FROM edit_snapshots WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 "
        "AND is_unusable = 0 AND rowid != ?4 LIMIT 1;");
    dupSt.bindText(1, row.lKey);
    dupSt.bindText(2, row.rend);
    dupSt.bindText(3, row.name);
    dupSt.bindInt64(4, row.rowid);
    return dupSt.stepRow(editsDb);
}

enum class SnapshotRowDecision { Healthy, Recover, Quarantine };

struct EvaluatedSnapshotRow {
    SnapshotRowDecision decision = SnapshotRowDecision::Quarantine;
    Json parsedPayload;
    std::string reason;
};

EvaluatedSnapshotRow evaluateSnapshotRowLocked(
    sqlite3* editsDb,
    const SnapshotRow& row,
    const std::string& expectedLookup,
    std::unordered_set<std::string>* claimedActiveKeys = nullptr) {
    EvaluatedSnapshotRow eval;
    if (!validateSnapshotRow(row.sid, row.pKey, row.lKey, expectedLookup, row.rend, row.name, row.schemaVer,
                             row.payloadRaw, row.createdAt, row.updatedAt, eval.parsedPayload, eval.reason)) {
        return eval;
    }
    if (!row.isUnusable) {
        eval.decision = SnapshotRowDecision::Healthy;
        return eval;
    }
    const std::string nameKey = row.lKey + '\0' + row.rend + '\0' + row.name;
    const bool dupInBatch = claimedActiveKeys && !claimedActiveKeys->insert(nameKey).second;
    if (dupInBatch || hasActiveSnapshotNameConflictLocked(editsDb, row)) {
        eval.reason = "quarantined";
        return eval;
    }
    eval.decision = SnapshotRowDecision::Recover;
    return eval;
}

}

std::string EditStoreSqlite::createEditSnapshotJson(const std::string& requestJson, const PresetCallbacks& callbacks) {
    const ParsedSnapshotCreateReq parsed = parseSnapshotCreateRequest(requestJson, platform_, callbacks);
    const std::string lookupKey = makeLookupKey(parsed.photoKey, platform_);
    const std::string payloadStr = dumpCompactJson(parsed.canonicalPayload);

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 LIMIT 1;");
            dupSt.bindText(1, lookupKey);
            dupSt.bindText(2, parsed.rendition);
            dupSt.bindText(3, parsed.normalizedName);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + parsed.normalizedName + "' already exists for this photo and rendition");
            }
        }

        auto idExists = [&](const std::string& cand) -> bool {
            SqliteStmt idSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            idSt.bindText(1, cand);
            return idSt.stepRow(editsDb_);
        };

        std::string sid;
        if (parsed.requestedId.has_value()) {
            if (idExists(*parsed.requestedId)) {
                throw StoreError(2, "invalid_argument", "Snapshot id already exists: " + *parsed.requestedId);
            }
            sid = *parsed.requestedId;
        } else {
            sid = allocateUniqueStoreUuid(callbacks, idExists, "Failed to allocate unique snapshot UUID");
        }

        {
            SqliteTx tx(editsDb_);
            SqliteStmt insSt(editsDb_,
                "INSERT INTO edit_snapshots("
                "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
                "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
                ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");
            insSt.bindText(1, sid);
            insSt.bindText(2, parsed.photoKey);
            insSt.bindText(3, lookupKey);
            insSt.bindText(4, parsed.rendition);
            insSt.bindText(5, parsed.normalizedName);
            insSt.bindInt64(6, parsed.schemaVersion);
            insSt.bindText(7, payloadStr);
            insSt.bindInt64(8, parsed.createdAt);
            insSt.bindInt64(9, parsed.updatedAt);
            insSt.stepDone(editsDb_);
            recordSnapshotFingerprintRowInTxLocked(parsed.photoKey, lookupKey, parsed.updatedAt);
            seq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        outJson = dumpCompactJson(snapshotEntryToJson(
            sid, parsed.photoKey, parsed.rendition, parsed.normalizedName,
            parsed.schemaVersion, parsed.canonicalPayload, parsed.createdAt, parsed.updatedAt));
    });

    writeNotifyFileLocked(editsNotifyPath_, seq);
    return outJson;
}

std::string EditStoreSqlite::ensureAutoSnapshotInTxLocked(
    const std::string& photoKey,
    const std::string& lookupKey,
    const std::optional<std::string>& preEditRecordJson,
    const AutoSnapshotOptions& options,
    bool& outCreated,
    const PresetCallbacks& callbacks) {
    outCreated = false;
    if (!options.enabled) {
        return "";
    }

    std::string rendition = options.rendition.empty()
        ? inferRenditionFromRecordJson(preEditRecordJson)
        : options.rendition;
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }

    std::string sessionMetaKey;
    if (!options.sessionId.empty()) {
        if (options.sessionId.size() > 256 ||
            options.sessionId.find('\0') != std::string::npos ||
            !isValidUtf8Strict(options.sessionId) ||
            hasControlChars(options.sessionId)) {
            throw StoreError(2, "invalid_argument", "snapshot_session_id must be valid UTF-8 <= 256 bytes without control characters");
        }
        sessionMetaKey = "auto_snap_session:" + options.sessionId + ":" + rendition + ":" + lookupKey;
        const std::string existingSid = getMetaValue(editsDb_, sessionMetaKey.c_str());
        if (!existingSid.empty()) {
            SqliteStmt chkSt(editsDb_,
                "SELECT 1 FROM edit_snapshots "
                "WHERE snapshot_id = ?1 AND lookup_key = ?2 AND rendition = ?3 AND is_unusable = 0 LIMIT 1;");
            chkSt.bindText(1, existingSid);
            chkSt.bindText(2, lookupKey);
            chkSt.bindText(3, rendition);
            if (chkSt.stepRow(editsDb_)) {
                if (options.outSnapshotId) {
                    *options.outSnapshotId = existingSid;
                }
                return existingSid;
            }
        }
    }

    Json rawPayload;
    if (preEditRecordJson.has_value() && !preEditRecordJson->empty()) {
        rawPayload = Json::parse(*preEditRecordJson);
    } else if (rendition == "hdr") {
        rawPayload = Json{{"settings", Json{{"schemaVersion", 25}, {"hdr", Json{{"mode", "hdr"}, {"hdr_processing_version", 1}}}}}};
    } else if (!options.newPhotoRecordJson.empty()) {
        rawPayload = Json::parse(options.newPhotoRecordJson);
    } else {
        rawPayload = Json{{"settings", Json{{"schemaVersion", 25}}}};
    }

    const Json canonicalPayload = canonicalizeAndValidateSnapshotPayload(
        rawPayload, rendition, options.isIos || (platform_ == StorePlatform::IOS));

    int64_t schemaVersion = 25;
    if (canonicalPayload.at("settings").contains("schemaVersion")) {
        schemaVersion = canonicalPayload.at("settings").at("schemaVersion").get<int64_t>();
    }

    auto nameExists = [&](const std::string& candName) -> bool {
        SqliteStmt dupSt(editsDb_,
            "SELECT 1 FROM edit_snapshots "
            "WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 AND is_unusable = 0 LIMIT 1;");
        dupSt.bindText(1, lookupKey);
        dupSt.bindText(2, rendition);
        dupSt.bindText(3, candName);
        return dupSt.stepRow(editsDb_);
    };

    std::string chosenName;
    if (!options.snapshotName.empty()) {
        chosenName = platform::normalizePresetNameUtf8(options.snapshotName);
        if (chosenName.empty() || hasControlChars(chosenName)) {
            throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
        }
        if (nameExists(chosenName)) {
            throw StoreError(2, "invalid_argument",
                "Snapshot '" + chosenName + "' already exists for this photo and rendition");
        }
    } else {
        const std::string baseName = "Before agent edit";
        chosenName = baseName;
        int suffix = 2;
        while (nameExists(chosenName)) {
            chosenName = baseName + " (" + std::to_string(suffix++) + ")";
        }
    }

    auto idExists = [&](const std::string& cand) -> bool {
        SqliteStmt idSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
        idSt.bindText(1, cand);
        return idSt.stepRow(editsDb_);
    };
    const std::string sid = allocateUniqueStoreUuid(callbacks, idExists, "Failed to allocate unique snapshot UUID");

    const int64_t createdAt = (options.createdAtMs > 0)
        ? options.createdAtMs
        : (callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis());
    const std::string payloadStr = dumpCompactJson(canonicalPayload);

    SqliteStmt insSt(editsDb_,
        "INSERT INTO edit_snapshots("
        "  snapshot_id, photo_key, lookup_key, rendition, name, schema_version, "
        "  payload_json, created_at, updated_at, is_unusable, raw_unusable_blob"
        ") VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, 0, NULL);");
    insSt.bindText(1, sid);
    insSt.bindText(2, photoKey);
    insSt.bindText(3, lookupKey);
    insSt.bindText(4, rendition);
    insSt.bindText(5, chosenName);
    insSt.bindInt64(6, schemaVersion);
    insSt.bindText(7, payloadStr);
    insSt.bindInt64(8, createdAt);
    insSt.bindInt64(9, createdAt);
    insSt.stepDone(editsDb_);
    recordSnapshotFingerprintRowInTxLocked(photoKey, lookupKey, createdAt);
    if (!sessionMetaKey.empty()) {
        setMetaValue(editsDb_, sessionMetaKey.c_str(), sid);
    }
    outCreated = true;
    if (options.outSnapshotId) {
        *options.outSnapshotId = sid;
    }
    return sid;
}

std::string EditStoreSqlite::ensurePreAgentAutoSnapshot(
    const std::string& photoKey,
    const AutoSnapshotOptions& options,
    const PresetCallbacks& callbacks) {
    requireValidPhotoKey(photoKey);
    if (!options.enabled) {
        return "";
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::string sid;
    uint64_t seq = 0;
    bool created = false;
    executeWithEditsCorruptRecoveryLocked([&]() {
        created = false;
        seq = 0;
        std::string effectivePhotoKey = photoKey;
        std::optional<std::string> preEditRecordJson;
        {
            SqliteStmt rdSt(editsDb_,
                platform_ == StorePlatform::Windows
                    ? "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE lookup_key = ?1 LIMIT 1;"
                    : "SELECT photo_key, unknown_slices_json, canonical_state_json, identity_json, is_unusable, deleted_tombstone "
                      "FROM edit_records WHERE photo_key = ?1 LIMIT 1;");
            rdSt.bindText(1, lookupKey);
            if (rdSt.stepRow(editsDb_)) {
                effectivePhotoKey = rdSt.colText(0);
                const bool tombstone = rdSt.colInt(5) != 0;
                if (!tombstone) {
                    if (rdSt.colInt(4) != 0) {
                        throw StoreError(6, "output_io_error", "Corrupt or unsupported record for " + photoKey + " in edits store");
                    }
                    std::string rawSlice;
                    try {
                        const Json unk = Json::parse(rdSt.colText(1));
                        if (unk.is_object() && unk.contains("raw_bridge_slice") && unk.at("raw_bridge_slice").is_string()) {
                            rawSlice = unk.at("raw_bridge_slice").get<std::string>();
                        }
                    } catch (...) {
                    }
                    if (!rawSlice.empty()) {
                        preEditRecordJson = std::move(rawSlice);
                    } else {
                        const Json stJ = Json::parse(rdSt.colText(2));
                        if (platform_ == StorePlatform::Windows) {
                            const Json idJ = Json::parse(rdSt.colText(3));
                            preEditRecordJson = dumpCompactJson(buildWindowsFallbackRecordFromCanonical(idJ, stJ));
                        } else {
                            preEditRecordJson = dumpCompactJson(Json{{"state", stJ}});
                        }
                    }
                }
            }
        }

        SqliteTx tx(editsDb_);
        sid = ensureAutoSnapshotInTxLocked(effectivePhotoKey, lookupKey, preEditRecordJson, options, created, callbacks);
        if (created) {
            seq = bumpNotifySeqInTxLocked(editsDb_);
        }
        tx.commit();
    });
    if (created && seq > 0) {
        writeNotifyFileLocked(editsNotifyPath_, seq);
    }
    return sid;
}

std::string EditStoreSqlite::listEditSnapshotsJson(const std::string& photoKey, const std::string& rendition) {
    requireValidPhotoKey(photoKey);
    if (!rendition.empty() && rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition filter must be 'sdr', 'hdr', or empty");
    }

    const std::string lookupKey = makeLookupKey(photoKey, platform_);
    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    std::string outJson;
    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        Json healthy = Json::array();
        Json quarantined = Json::array();

        struct PendingQuarantine {
            int64_t rowid = 0;
            std::string rawBlob;
        };
        std::vector<int64_t> toRecover;
        std::vector<PendingQuarantine> toQuarantine;
        std::unordered_set<std::string> claimedActiveKeys;

        const char* sql = rendition.empty()
            ? "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 ORDER BY created_at ASC, snapshot_id ASC;"
            : "SELECT rowid, snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, "
              "created_at, updated_at, is_unusable, raw_unusable_blob "
              "FROM edit_snapshots WHERE lookup_key = ?1 AND rendition = ?2 ORDER BY created_at ASC, snapshot_id ASC;";

        {
            SqliteStmt st(editsDb_, sql);
            st.bindText(1, lookupKey);
            if (!rendition.empty()) {
                st.bindText(2, rendition);
            }
            while (st.stepRow(editsDb_)) {
                const SnapshotRow row = readSnapshotRowCommon(st);
                const bool hasRawBlob = !st.colIsNull(11);
                const std::string existingRawBlob = hasRawBlob ? st.colText(11) : "";
                const std::string expectedLookup = row.pKey.empty() ? std::string() : makeLookupKey(row.pKey, platform_);
                const EvaluatedSnapshotRow eval = evaluateSnapshotRowLocked(editsDb_, row, expectedLookup, &claimedActiveKeys);
                if (eval.decision != SnapshotRowDecision::Quarantine) {
                    if (eval.decision == SnapshotRowDecision::Recover) {
                        toRecover.push_back(row.rowid);
                    }
                    healthy.push_back(snapshotEntryToJson(
                        row.sid, row.pKey, row.rend, row.name, row.schemaVer, eval.parsedPayload, row.createdAt, row.updatedAt));
                } else {
                    const std::string fallbackBlob = buildCorruptSnapshotFallbackBlob(
                        eval.reason, row.sid, row.pKey, row.lKey, row.name, row.schemaVer, row.createdAt, row.updatedAt, row.payloadRaw);
                    const std::string effectiveRawBlob = hasRawBlob ? existingRawBlob : fallbackBlob;
                    if (!row.isUnusable) {
                        toQuarantine.push_back(PendingQuarantine{row.rowid, fallbackBlob});
                    }
                    quarantined.push_back(Json{
                        {"snapshot_id", sanitizeUtf8StringField(row.sid)},
                        {"photo_key", sanitizeUtf8StringField(row.pKey)},
                        {"rendition", sanitizeUtf8StringField(row.rend)},
                        {"name", sanitizeUtf8StringField(row.name)},
                        {"reason", eval.reason},
                        {"raw_unusable_blob", safeRawUnusableBlobForJson(effectiveRawBlob)},
                    });
                }
            }
        }

        if (!toRecover.empty() || !toQuarantine.empty()) {
            SqliteTx tx(editsDb_);
            for (const int64_t rid : toRecover) clearSnapshotQuarantineRow(editsDb_, rid);
            for (const auto& item : toQuarantine) quarantineSingleSnapshotRow(editsDb_, item.rowid, item.rawBlob);
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        outJson = dumpSafeJson(Json{
            {"schema_version", 2},
            {"photo_key", photoKey},
            {"rendition", rendition.empty() ? Json(nullptr) : Json(rendition)},
            {"snapshots", std::move(healthy)},
            {"quarantined", std::move(quarantined)},
        });
    });

    if (quarantineSeq.has_value()) {
        writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    }
    return outJson;
}
bool EditStoreSqlite::getEditSnapshotJson(const std::string& snapshotId, std::string& outSnapshotJson) {
    if (snapshotId.empty()) throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool foundHealthy = false;
    bool foundCorrupt = false;
    std::optional<uint64_t> quarantineSeq;

    executeWithEditsCorruptRecoveryLocked([&]() {
        foundHealthy = false;
        foundCorrupt = false;
        quarantineSeq.reset();

        SnapshotRow row;
        if (!selectSnapshotRowByIdLocked(editsDb_, snapshotId, row)) {
            if (!isCanonicalUuidLower(snapshotId)) throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            return;
        }
        const std::string expectedLookup = row.pKey.empty() ? std::string() : makeLookupKey(row.pKey, platform_);
        const EvaluatedSnapshotRow eval = evaluateSnapshotRowLocked(editsDb_, row, expectedLookup);
        if (eval.decision != SnapshotRowDecision::Quarantine) {
            if (eval.decision == SnapshotRowDecision::Recover) {
                SqliteTx tx(editsDb_);
                clearSnapshotQuarantineRow(editsDb_, row.rowid);
                quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
            }
            outSnapshotJson = dumpCompactJson(snapshotEntryToJson(
                row.sid, row.pKey, row.rend, row.name, row.schemaVer, eval.parsedPayload, row.createdAt, row.updatedAt));
            foundHealthy = true;
            return;
        }
        if (!row.isUnusable) {
            const std::string fallbackBlob = buildCorruptSnapshotFallbackBlob(
                eval.reason, row.sid, row.pKey, row.lKey, row.name, row.schemaVer, row.createdAt, row.updatedAt, row.payloadRaw);
            SqliteTx tx(editsDb_);
            quarantineSingleSnapshotRow(editsDb_, row.rowid, fallbackBlob);
            quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        foundCorrupt = true;
    });

    if (quarantineSeq.has_value()) writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    if (foundCorrupt) throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    return foundHealthy;
}

std::string EditStoreSqlite::renameEditSnapshotJson(
    const std::string& snapshotId,
    const std::string& newName,
    const PresetCallbacks& callbacks) {
    if (snapshotId.empty()) throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    requireValidUtf8(snapshotId, "snapshot_id");
    const std::string normalizedName = platform::normalizePresetNameUtf8(newName);
    if (normalizedName.empty() || hasControlChars(normalizedName)) {
        throw StoreError(2, "invalid_argument", "Snapshot name cannot be empty or contain control characters");
    }

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    std::optional<uint64_t> quarantineSeq;
    bool foundCorrupt = false;
    uint64_t writeSeq = 0;
    std::string outJson;

    executeWithEditsCorruptRecoveryLocked([&]() {
        quarantineSeq.reset();
        foundCorrupt = false;
        writeSeq = 0;

        SnapshotRow row;
        if (!selectSnapshotRowByIdLocked(editsDb_, snapshotId, row)) {
            if (!isCanonicalUuidLower(snapshotId)) throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            throw StoreError(2, "invalid_argument", "Snapshot not found: " + snapshotId);
        }
        const std::string expectedLookup = row.pKey.empty() ? std::string() : makeLookupKey(row.pKey, platform_);
        const EvaluatedSnapshotRow eval = evaluateSnapshotRowLocked(editsDb_, row, expectedLookup);
        if (eval.decision == SnapshotRowDecision::Quarantine) {
            if (!row.isUnusable) {
                const std::string fallbackBlob = buildCorruptSnapshotFallbackBlob(
                    eval.reason, row.sid, row.pKey, row.lKey, row.name, row.schemaVer, row.createdAt, row.updatedAt, row.payloadRaw);
                SqliteTx tx(editsDb_);
                quarantineSingleSnapshotRow(editsDb_, row.rowid, fallbackBlob);
                quarantineSeq = bumpNotifySeqInTxLocked(editsDb_);
                tx.commit();
            }
            foundCorrupt = true;
            return;
        }
        {
            SqliteStmt dupSt(editsDb_,
                "SELECT 1 FROM edit_snapshots WHERE lookup_key = ?1 AND rendition = ?2 AND name = ?3 "
                "AND is_unusable = 0 AND snapshot_id != ?4 LIMIT 1;");
            dupSt.bindText(1, row.lKey);
            dupSt.bindText(2, row.rend);
            dupSt.bindText(3, normalizedName);
            dupSt.bindText(4, row.sid);
            if (dupSt.stepRow(editsDb_)) {
                throw StoreError(2, "invalid_argument",
                    "Snapshot '" + normalizedName + "' already exists for this photo and rendition");
            }
        }
        const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
        const int64_t newUpdatedAt = std::max<int64_t>(nowMs, row.updatedAt + 1);
        {
            SqliteTx tx(editsDb_);
            SqliteStmt updSt(editsDb_,
                "UPDATE edit_snapshots SET name = ?1, updated_at = ?2, is_unusable = 0, raw_unusable_blob = NULL WHERE snapshot_id = ?3;");
            updSt.bindText(1, normalizedName);
            updSt.bindInt64(2, newUpdatedAt);
            updSt.bindText(3, row.sid);
            updSt.stepDone(editsDb_);
            writeSeq = bumpNotifySeqInTxLocked(editsDb_);
            tx.commit();
        }
        outJson = dumpCompactJson(snapshotEntryToJson(
            row.sid, row.pKey, row.rend, normalizedName, row.schemaVer, eval.parsedPayload, row.createdAt, newUpdatedAt));
    });

    if (quarantineSeq.has_value()) writeNotifyFileLocked(editsNotifyPath_, *quarantineSeq);
    if (foundCorrupt) throw StoreError(3, "io_error", "Snapshot is corrupt and quarantined");
    if (writeSeq > 0) writeNotifyFileLocked(editsNotifyPath_, writeSeq);
    return outJson;
}

bool EditStoreSqlite::deleteEditSnapshot(const std::string& snapshotId) {
    if (snapshotId.empty()) throw StoreError(2, "invalid_argument", "snapshot_id cannot be empty");
    requireValidUtf8(snapshotId, "snapshot_id");

    std::lock_guard<std::mutex> lk(editsMutex_);
    ScopedFileLock fileLock(editsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithEditsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        {
            SqliteStmt findSt(editsDb_, "SELECT 1 FROM edit_snapshots WHERE snapshot_id = ?1 LIMIT 1;");
            findSt.bindText(1, snapshotId);
            deleted = findSt.stepRow(editsDb_);
        }
        if (!deleted) {
            if (!isCanonicalUuidLower(snapshotId)) throw StoreError(2, "invalid_argument", "snapshot_id must be a lowercase UUIDv4");
            return;
        }
        SqliteTx tx(editsDb_);
        SqliteStmt delSt(editsDb_, "DELETE FROM edit_snapshots WHERE snapshot_id = ?1;");
        delSt.bindText(1, snapshotId);
        delSt.stepDone(editsDb_);
        seq = bumpNotifySeqInTxLocked(editsDb_);
        tx.commit();
    });
    if (seq > 0) writeNotifyFileLocked(editsNotifyPath_, seq);
    return deleted;
}

}
}
