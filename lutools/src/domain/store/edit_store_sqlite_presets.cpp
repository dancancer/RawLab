#include "domain/store/edit_store_sqlite_internal.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace sony2fuji {
namespace store {

using platform::ScopedFileLock;
using platform::StoreError;

namespace {

struct ParsedPresetUpsertReq {
    Json req;
    std::string normalizedName;
    bool overwrite = false;
    std::optional<std::string> requestedId;
};

ParsedPresetUpsertReq parsePresetUpsertRequest(const std::string& presetJson) {
    ParsedPresetUpsertReq parsed;
    parsed.req = parseStrictJsonObject(presetJson, 2, "invalid_argument");
    if (!parsed.req.contains("name") || !parsed.req.at("name").is_string()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires string 'name'");
    }
    if (!parsed.req.contains("payload") || !parsed.req.at("payload").is_object()) {
        throw StoreError(2, "invalid_argument", "Preset upsert requires object 'payload'");
    }
    parsed.normalizedName = platform::normalizePresetNameUtf8(parsed.req.at("name").get<std::string>());
    if (parsed.normalizedName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
    }
    parsed.overwrite = parsed.req.value("overwrite", false);
    if (parsed.req.contains("id") && !parsed.req.at("id").is_null()) {
        if (!parsed.req.at("id").is_string() || !isCanonicalUuidLower(parsed.req.at("id").get<std::string>())) {
            throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
        }
        parsed.requestedId = parsed.req.at("id").get<std::string>();
    }
    return parsed;
}

struct ResolvedPresetMeta {
    std::string pid;
    std::string action;
    int64_t createdAt = 0;
    int64_t updatedAt = 0;
};

ResolvedPresetMeta resolvePresetIdAndTimestampsLocked(
    sqlite3* presetsDb,
    const ParsedPresetUpsertReq& parsed,
    const PresetCallbacks& callbacks) {
    {
        SqliteStmt st(presetsDb, "SELECT 1 FROM presets WHERE is_unusable = 1 AND name = ?1 LIMIT 1;");
        st.bindText(1, parsed.normalizedName);
        if (st.stepRow(presetsDb)) {
            throw StoreError(2, "invalid_argument",
                "Preset name conflicts with an unreadable future entry: " + parsed.normalizedName);
        }
    }

    std::optional<std::string> existingId;
    int64_t existingCreatedAt = 0;
    int64_t existingUpdatedAt = 0;
    {
        SqliteStmt st(presetsDb,
            "SELECT id, created_at, updated_at FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;");
        st.bindText(1, parsed.normalizedName);
        if (st.stepRow(presetsDb)) {
            existingId = st.colText(0);
            existingCreatedAt = st.colInt64(1);
            existingUpdatedAt = st.colInt64(2);
        }
    }

    const int64_t nowMs = callbacks.clockMillis ? callbacks.clockMillis() : platform::currentUnixMillis();
    ResolvedPresetMeta meta;
    meta.createdAt = nowMs;
    meta.updatedAt = nowMs;

    if (existingId.has_value()) {
        if (!parsed.overwrite) {
            throw StoreError(2, "invalid_argument",
                "Preset '" + parsed.normalizedName + "' already exists; pass overwrite=true to update");
        }
        meta.pid = *existingId;
        meta.createdAt = existingCreatedAt;
        meta.updatedAt = std::max<int64_t>(nowMs, existingUpdatedAt + 1);
        meta.action = "updated";
        return meta;
    }

    auto isIdForbidden = [&](const std::string& cand) -> bool {
        {
            SqliteStmt rSt(presetsDb, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
            rSt.bindText(1, cand);
            if (rSt.stepRow(presetsDb)) return true;
        }
        {
            SqliteStmt pSt(presetsDb, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
            pSt.bindText(1, cand);
            if (pSt.stepRow(presetsDb)) return true;
        }
        return false;
    };
    if (parsed.requestedId.has_value()) {
        if (isIdForbidden(*parsed.requestedId)) {
            throw StoreError(2, "invalid_argument", "Preset id is retired or already in use");
        }
        meta.pid = *parsed.requestedId;
    } else {
        meta.pid = allocateUniqueStoreUuid(callbacks, isIdForbidden, "Failed to allocate unique preset UUID");
    }
    if (parsed.req.contains("created_at")) {
        if (!isStrictIntJson(parsed.req.at("created_at"), meta.createdAt) || meta.createdAt < 0) {
            throw StoreError(2, "invalid_argument", "created_at must be a non-negative integer");
        }
    }
    if (parsed.req.contains("updated_at")) {
        if (!isStrictIntJson(parsed.req.at("updated_at"), meta.updatedAt) || meta.updatedAt < meta.createdAt) {
            throw StoreError(2, "invalid_argument", "updated_at must be >= created_at");
        }
    }
    meta.action = "created";
    return meta;
}

} // namespace

std::string EditStoreSqlite::upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks) {
    const ParsedPresetUpsertReq parsed = parsePresetUpsertRequest(presetJson);

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    std::string outJson;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        const ResolvedPresetMeta meta = resolvePresetIdAndTimestampsLocked(presetsDb_, parsed, callbacks);

        Json fullEntry = {
            {"id", meta.pid},
            {"name", parsed.normalizedName},
            {"created_at", meta.createdAt},
            {"updated_at", meta.updatedAt},
            {"payload", parsed.req.at("payload")},
        };
        normalizeNegativeZeroJson(fullEntry);
        if (!isCanonicalPresetEntry(fullEntry)) {
            throw StoreError(2, "invalid_argument", "Preset payload failed canonical validation");
        }

        {
            SqliteTx tx(presetsDb_);
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
                "ON CONFLICT(id) DO UPDATE SET "
                "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
                "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
            st.bindText(1, meta.pid);
            st.bindText(2, parsed.normalizedName);
            st.bindInt64(3, meta.createdAt);
            st.bindInt64(4, meta.updatedAt);
            st.bindText(5, dumpCompactJson(fullEntry.at("payload")));
            st.stepDone(presetsDb_);
            seq = bumpNotifySeqInTxLocked(presetsDb_);
            tx.commit();
        }

        outJson = dumpCompactJson(Json{
            {"action", meta.action},
            {"id", meta.pid},
            {"name", parsed.normalizedName},
            {"created_at", meta.createdAt},
            {"updated_at", meta.updatedAt},
        });
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
    return outJson;
}

bool EditStoreSqlite::getPresetJson(const std::string& idOrName, bool byName, std::string& outPresetJson) {
    if (idOrName.empty()) {
        throw StoreError(2, "invalid_argument", "Preset lookup key cannot be empty");
    }
    const std::string key = byName ? platform::normalizePresetNameUtf8(idOrName) : idOrName;
    if (!byName) {
        requireValidUtf8(key, "id");
    }

    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool found = false;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteStmt st(presetsDb_,
            byName
                ? "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND name = ?1 LIMIT 1;"
                : "SELECT id, name, created_at, updated_at, payload_json FROM presets WHERE is_unusable = 0 AND id = ?1 LIMIT 1;");
        st.bindText(1, key);
        if (!st.stepRow(presetsDb_)) {
            found = false;
            return;
        }

        Json entry = {
            {"id", st.colText(0)},
            {"name", st.colText(1)},
            {"created_at", st.colInt64(2)},
            {"updated_at", st.colInt64(3)},
            {"payload", Json::parse(st.colText(4))},
        };
        outPresetJson = dumpCompactJson(entry);
        found = true;
    });
    return found;
}

std::string EditStoreSqlite::listPresetsJson() {
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    std::string out;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        Json presets = Json::array();
        Json unusable = Json::array();
        Json retired = Json::array();

        {
            SqliteStmt st(presetsDb_,
                "SELECT id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json "
                "FROM presets ORDER BY rowid ASC;");
            while (st.stepRow(presetsDb_)) {
                if (st.colInt(5) != 0) {
                    unusable.push_back(st.colText(6));
                } else {
                    presets.push_back({
                        {"id", st.colText(0)},
                        {"name", st.colText(1)},
                        {"created_at", st.colInt64(2)},
                        {"updated_at", st.colInt64(3)},
                        {"payload", Json::parse(st.colText(4))},
                    });
                }
            }
        }
        {
            SqliteStmt st(presetsDb_, "SELECT id FROM retired_preset_ids ORDER BY id ASC;");
            while (st.stepRow(presetsDb_)) retired.push_back(st.colText(0));
        }

        out = dumpCompactJson(Json{
            {"registry_version", 1},
            {"presets", std::move(presets)},
            {"unusable_raw", std::move(unusable)},
            {"retired_ids", std::move(retired)},
        });
    });
    return out;
}

bool EditStoreSqlite::deletePreset(const std::string& id, bool retireId) {
    if (id.empty()) {
        throw StoreError(2, "invalid_argument", "Preset id cannot be empty");
    }
    requireValidUtf8(id, "id");
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    bool deleted = false;
    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        deleted = false;
        seq = 0;
        SqliteTx tx(presetsDb_);
        {
            SqliteStmt findSt(presetsDb_, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
            findSt.bindText(1, id);
            deleted = findSt.stepRow(presetsDb_);
        }
        if (deleted) {
            SqliteStmt delSt(presetsDb_, "DELETE FROM presets WHERE id = ?1;");
            delSt.bindText(1, id);
            delSt.stepDone(presetsDb_);
        }
        if (retireId && isCanonicalUuidLower(id)) {
            SqliteStmt retSt(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            retSt.bindText(1, id);
            retSt.stepDone(presetsDb_);
        }
        if (deleted || retireId) {
            seq = bumpNotifySeqInTxLocked(presetsDb_);
        }
        tx.commit();
    });
    if (seq > 0) {
        writeNotifyFileLocked(presetsNotifyPath_, seq);
    }
    return deleted;
}

void EditStoreSqlite::retirePresetId(const std::string& id) {
    if (!isCanonicalUuidLower(id)) {
        throw StoreError(2, "invalid_argument", "Preset id must be lowercase UUIDv4");
    }
    std::lock_guard<std::mutex> lk(presetsMutex_);
    ScopedFileLock fileLock(presetsLockPath_);

    uint64_t seq = 0;
    executeWithPresetsCorruptRecoveryLocked([&]() {
        SqliteTx tx(presetsDb_);
        SqliteStmt st(presetsDb_,
            "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
        st.bindText(1, id);
        st.stepDone(presetsDb_);
        seq = bumpNotifySeqInTxLocked(presetsDb_);
        tx.commit();
    });
    writeNotifyFileLocked(presetsNotifyPath_, seq);
}

} // namespace store
} // namespace sony2fuji
