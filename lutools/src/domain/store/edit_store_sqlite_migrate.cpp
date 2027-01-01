#include "domain/store/edit_store_sqlite_internal.h"
#include "base/sha256.h"

#include <cstring>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace sony2fuji {
namespace store {

using platform::StoreError;

namespace {

void mergeUnknownRootSlicesMeta(
    sqlite3* editsDb,
    const std::map<std::string, std::string>& incoming) {
    if (incoming.empty()) {
        return;
    }
    std::map<std::string, std::string> merged;
    const std::string existingRaw = getMetaValue(editsDb, "root_unknown_json");
    if (!existingRaw.empty()) {
        try {
            StrictJsonScanner sc(existingRaw);
            const JsonNode rn = sc.scanRoot();
            if (rn.kind == JsonNode::Kind::Object) {
                for (const auto& [k, child] : rn.members) {
                    merged[k] = existingRaw.substr(child.start, child.end - child.start);
                }
            }
        } catch (...) {
        }
    }
    for (const auto& [k, slice] : incoming) {
        merged[k] = slice;
    }
    setMetaValue(editsDb, "root_unknown_json", encodeRawMapSorted(merged));
}

int64_t readBridgeJsonSyncedAtMs(sqlite3* db) {
    const std::string raw = getMetaValue(db, "bridge_json_synced_at_ms");
    if (raw.empty()) return 0;
    try {
        return std::stoll(raw);
    } catch (...) {
        return 0;
    }
}

class LegacyEditInserter {
public:
    explicit LegacyEditInserter(sqlite3* db)
        : db_(db)
        , syncedAtMs_(readBridgeJsonSyncedAtMs(db))
        , checkNewerEditStmt_(db,
            "SELECT updated_at_ms FROM edit_records WHERE lookup_key = ?1 "
            "UNION ALL SELECT f.updated_at_ms FROM edit_fingerprints f "
            "WHERE f.lookup_key = ?1 AND f.identity_json != '{}' "
            "AND NOT EXISTS (SELECT 1 FROM edit_records r WHERE r.lookup_key = ?1) "
            "ORDER BY 1 DESC LIMIT 1;")
        , delCaseDiffEditStmt_(db,
            "DELETE FROM edit_records WHERE lookup_key = ?1 AND photo_key != ?2;")
        , insertEditStmt_(db,
            "INSERT INTO edit_records(photo_key, lookup_key, platform_kind, identity_json, "
            "canonical_state_json, unknown_slices_json, raw_unusable_blob, is_unusable, "
            "deleted_tombstone, updated_at_ms) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
            "ON CONFLICT(photo_key) DO UPDATE SET "
            "lookup_key=excluded.lookup_key, platform_kind=excluded.platform_kind, "
            "identity_json=excluded.identity_json, canonical_state_json=excluded.canonical_state_json, "
            "unknown_slices_json=excluded.unknown_slices_json, raw_unusable_blob=excluded.raw_unusable_blob, "
            "is_unusable=excluded.is_unusable, deleted_tombstone=excluded.deleted_tombstone, "
            "updated_at_ms=excluded.updated_at_ms;")
        , delCaseDiffMigStmt_(db,
            "DELETE FROM processing_migrations WHERE lookup_key = ?1 AND photo_key != ?2;")
        , insertMigStmt_(db,
            "INSERT INTO processing_migrations(photo_key, lookup_key, migration_json) "
            "VALUES(?1, ?2, ?3) "
            "ON CONFLICT(photo_key) DO UPDATE SET lookup_key=excluded.lookup_key, migration_json=excluded.migration_json;") {}

    void insertEdit(
        const std::string& photoKey,
        const std::string& lookupKey,
        const std::string& platformKind,
        const std::string& identityJson,
        const std::string& canonicalStateJson,
        const std::string& unknownSlicesJson,
        const std::optional<std::string>& rawUnusableBlob,
        bool isUnusable,
        bool deletedTombstone,
        int64_t updatedAtMs) {
        // 库里在上次写出 edits.json 之后又改过的记录以库为准，跳过文件中的旧条目（要在删大小写不同旧行之前判断）。
        // 之后被重置的照片在 edit_records 里没有行，只在 edit_fingerprints 里留着重置时刻，同样以库为准。
        checkNewerEditStmt_.reset();
        checkNewerEditStmt_.bindText(1, lookupKey);
        if (checkNewerEditStmt_.stepRow(db_) && checkNewerEditStmt_.colInt64(0) > syncedAtMs_) {
            return;
        }
        if (platformKind == "windows") {
            // Windows 路径忽略大小写：合并外部 edits.json 时，若原库存在仅大小写不同的同路径行，先移除旧键避免重复。
            delCaseDiffEditStmt_.reset();
            delCaseDiffEditStmt_.bindText(1, lookupKey);
            delCaseDiffEditStmt_.bindText(2, photoKey);
            delCaseDiffEditStmt_.stepDone(db_);
        }
        insertEditStmt_.reset();
        insertEditStmt_.bindText(1, photoKey);
        insertEditStmt_.bindText(2, lookupKey);
        insertEditStmt_.bindText(3, platformKind);
        insertEditStmt_.bindText(4, identityJson);
        insertEditStmt_.bindText(5, canonicalStateJson);
        insertEditStmt_.bindText(6, unknownSlicesJson);
        if (rawUnusableBlob.has_value()) insertEditStmt_.bindText(7, *rawUnusableBlob);
        else insertEditStmt_.bindNull(7);
        insertEditStmt_.bindInt(8, isUnusable ? 1 : 0);
        insertEditStmt_.bindInt(9, deletedTombstone ? 1 : 0);
        insertEditStmt_.bindInt64(10, updatedAtMs);
        insertEditStmt_.stepDone(db_);
    }

    void insertMigration(const std::string& photoKey, const std::string& lookupKey, const std::string& migJson, bool ignoreCase = false) {
        if (ignoreCase || photoKey != lookupKey) {
            delCaseDiffMigStmt_.reset();
            delCaseDiffMigStmt_.bindText(1, lookupKey);
            delCaseDiffMigStmt_.bindText(2, photoKey);
            delCaseDiffMigStmt_.stepDone(db_);
        }
        insertMigStmt_.reset();
        insertMigStmt_.bindText(1, photoKey);
        insertMigStmt_.bindText(2, lookupKey);
        insertMigStmt_.bindText(3, migJson);
        insertMigStmt_.stepDone(db_);
    }

private:
    sqlite3* db_;
    int64_t syncedAtMs_ = 0;
    SqliteStmt checkNewerEditStmt_;
    SqliteStmt delCaseDiffEditStmt_;
    SqliteStmt insertEditStmt_;
    SqliteStmt delCaseDiffMigStmt_;
    SqliteStmt insertMigStmt_;
};

void migrateWindowsEditsJsonLocked(
    sqlite3* editsDb,
    const std::string& rawBytes,
    const JsonNode* winVerNode,
    const JsonNode* winRecordsNode,
    const JsonNode* winReceiptsNode,
    const std::map<std::string, std::string>& unknownRootSlices,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    if (!isVersionOneLiteral(winVerNode) || winRecordsNode == nullptr ||
        winRecordsNode->kind != JsonNode::Kind::Object || winRecordsNode->ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt Windows edits.json");
    }
    mergeUnknownRootSlicesMeta(editsDb, unknownRootSlices);
    std::unordered_set<std::string> seenLower;
    for (const auto& [k, child] : winRecordsNode->members) {
        const std::string lk = asciiLower(k);
        if (!seenLower.insert(lk).second) {
            throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in Windows edits.json Records");
        }
        const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
        bool usable = false;
        Json identityJson = Json::object();
        Json canonicalState = Json::object();
        Json unknownSlices = Json::object();
        if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
            try {
                Json recObj = Json::parse(rawSlice);
                if (recObj.is_object() &&
                    (!recObj.contains("Settings") || isSupportedWindowsSettings(recObj.at("Settings")))) {
                    if (recObj.contains("Identity") && recObj.at("Identity").is_object()) {
                        identityJson = recObj.at("Identity");
                        normalizeNegativeZeroJson(identityJson);
                    }
                    auto [canon, unk] = canonicalizeWindowsRecord(recObj);
                    canonicalState = std::move(canon);
                    unknownSlices = std::move(unk);
                    unknownSlices["raw_bridge_slice"] = rawSlice;
                    usable = true;
                }
            } catch (const std::exception&) {
                usable = false;
            }
        }
        if (usable) {
            inserter.insertEdit(k, lk, "windows", dumpCompactJson(identityJson),
                                dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                std::nullopt, false, false, 0);
        } else {
            inserter.insertEdit(k, lk, "windows", "{}", "{}", "{}", rawSlice, true, false, 0);
        }
        ++summary.migratedEditCount;
    }
    if (winReceiptsNode != nullptr && winReceiptsNode->kind != JsonNode::Kind::Null) {
        if (winReceiptsNode->kind != JsonNode::Kind::Object || winReceiptsNode->ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Corrupt Windows MigrationReceipts");
        }
        std::unordered_set<std::string> migSeenLower;
        for (const auto& [k, child] : winReceiptsNode->members) {
            const std::string lk = asciiLower(k);
            if (!migSeenLower.insert(lk).second) {
                throw StoreError(6, "output_io_error", "Duplicate case-insensitive key in MigrationReceipts");
            }
            const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
            std::string normalizedMig = rawSlice;
            try {
                Json mj = Json::parse(rawSlice);
                if (mj.is_object()) {
                    if (!mj.contains("policyVersion")) mj["policyVersion"] = 1;
                    if (!mj.contains("targetVersion")) mj["targetVersion"] = 3;
                    normalizedMig = dumpCompactJson(mj);
                }
            } catch (...) {
            }
            inserter.insertMigration(k, lk, normalizedMig, true);
            ++summary.migratedMigrationCount;
        }
    }
    summary.editsSourceKind = "windows_json";
}

void migrateAppleEditRecord(
    const std::string& key,
    const JsonNode& child,
    const std::string& rawBytes,
    bool isIos,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    const std::string rawSlice = rawBytes.substr(child.start, child.end - child.start);
    bool usable = false;
    Json identityJson = Json::object();
    Json canonicalState = Json::object();
    Json unknownSlices = Json::object();
    int64_t updatedAtMs = 0;

    if (child.kind == JsonNode::Kind::Object && !child.nestedDuplicateKey) {
        try {
            Json recObj = Json::parse(rawSlice);
            if (!isIos) {
                if (recObj.contains("state") && recObj.at("state").is_object()) {
                    const Json& st = recObj.at("state");
                    if (!st.contains("settings") || isSupportedMacOrIosSettings(st.at("settings"))) {
                        if (recObj.contains("identity") && recObj.at("identity").is_object()) {
                            identityJson = recObj.at("identity");
                            normalizeNegativeZeroJson(identityJson);
                        }
                        auto [canon, unk] = canonicalizeAppleState(st, false);
                        canonicalState = std::move(canon);
                        unknownSlices = std::move(unk);
                        for (const auto& rkv : recObj.items()) {
                            if (rkv.key() != "identity" && rkv.key() != "state") {
                                Json wVal = rkv.value();
                                normalizeNegativeZeroJson(wVal);
                                unknownSlices["wrapper_" + rkv.key()] = std::move(wVal);
                            }
                        }
                        unknownSlices["raw_bridge_slice"] = rawSlice;
                        updatedAtMs = parseUpdatedAtMs(st).value_or(0);
                        usable = true;
                    }
                }
            } else {
                if (!recObj.contains("settings") || isSupportedMacOrIosSettings(recObj.at("settings"))) {
                    auto [canon, unk] = canonicalizeAppleState(recObj, true);
                    canonicalState = std::move(canon);
                    unknownSlices = std::move(unk);
                    unknownSlices["raw_bridge_slice"] = rawSlice;
                    updatedAtMs = parseUpdatedAtMs(recObj).value_or(0);
                    usable = true;
                }
            }
        } catch (const std::exception&) {
            usable = false;
        }
    }

    if (usable) {
        inserter.insertEdit(key, key, isIos ? "ios" : "macos", dumpCompactJson(identityJson),
                            dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                            std::nullopt, false, false, updatedAtMs);
    } else {
        inserter.insertEdit(key, key, isIos ? "ios" : "macos", "{}", "{}", "{}", rawSlice, true, false, 0);
    }
    ++summary.migratedEditCount;
}

void migrateIosDeletedAndRevisions(
    const JsonNode* iosDeletedNode,
    const JsonNode* iosRevisionsNode,
    const std::unordered_set<std::string>& presentKeys,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    std::unordered_set<std::string> tombstones;
    if (iosDeletedNode != nullptr && iosDeletedNode->kind != JsonNode::Kind::Null) {
        if (iosDeletedNode->kind != JsonNode::Kind::Array) {
            throw StoreError(6, "output_io_error", "Corrupt iOS deleted array");
        }
        for (const auto& item : iosDeletedNode->items) {
            if (item.kind != JsonNode::Kind::String || item.stringVal.empty()) {
                throw StoreError(6, "output_io_error", "Corrupt iOS deleted tombstone entry");
            }
            tombstones.insert(item.stringVal);
        }
    }
    if (iosRevisionsNode != nullptr && iosRevisionsNode->kind != JsonNode::Kind::Null) {
        if (iosRevisionsNode->kind != JsonNode::Kind::Object || iosRevisionsNode->ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Corrupt iOS revisions object");
        }
        for (const auto& [rk, rv] : iosRevisionsNode->members) {
            if (rv.kind != JsonNode::Kind::String || rv.stringVal.empty()) {
                throw StoreError(6, "output_io_error", "Corrupt iOS revision entry");
            }
            if (!presentKeys.count(rk)) {
                tombstones.insert(rk);
            }
        }
    }
    for (const auto& tk : tombstones) {
        if (!presentKeys.count(tk)) {
            inserter.insertEdit(tk, tk, "ios", "{}", "{}", "{}", std::nullopt, false, true, 0);
            ++summary.migratedTombstoneCount;
        }
    }
}

void migrateAppleEditsJsonLocked(
    sqlite3* editsDb,
    StorePlatform platform,
    const std::string& rawBytes,
    const JsonNode* appleVerNode,
    const JsonNode* appleRecordsNode,
    const JsonNode* appleMigNode,
    const JsonNode* iosDeletedNode,
    const JsonNode* iosRevisionsNode,
    const std::map<std::string, std::string>& unknownRootSlices,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    bool isIos = (iosDeletedNode != nullptr || iosRevisionsNode != nullptr || platform == StorePlatform::IOS);
    if (appleRecordsNode == nullptr || appleRecordsNode->kind != JsonNode::Kind::Object || appleRecordsNode->ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt Apple edits.json");
    }
    for (const auto& [k, child] : appleRecordsNode->members) {
        (void)k;
        if (child.kind == JsonNode::Kind::Object) {
            bool hasState = false;
            bool hasIdentity = false;
            bool hasSettings = false;
            for (const auto& [mk, mv] : child.members) {
                (void)mv;
                if (mk == "state") hasState = true;
                else if (mk == "identity") hasIdentity = true;
                else if (mk == "settings") hasSettings = true;
            }
            if (hasState && hasIdentity) { isIos = false; break; }
            if (hasSettings && !hasState) { isIos = true; break; }
        }
    }
    if (!isIos && !isVersionOneLiteral(appleVerNode)) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt macOS edits.json version");
    }
    if (isIos && appleVerNode != nullptr && appleVerNode->kind != JsonNode::Kind::Null &&
        !isVersionOneLiteral(appleVerNode)) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt iOS edits.json version");
    }

    mergeUnknownRootSlicesMeta(editsDb, unknownRootSlices);

    std::unordered_set<std::string> presentKeys;
    for (const auto& [k, child] : appleRecordsNode->members) {
        presentKeys.insert(k);
        migrateAppleEditRecord(k, child, rawBytes, isIos, inserter, summary);
    }

    if (isIos) {
        migrateIosDeletedAndRevisions(iosDeletedNode, iosRevisionsNode, presentKeys, inserter, summary);
    }

    if (appleMigNode != nullptr && appleMigNode->kind != JsonNode::Kind::Null) {
        if (appleMigNode->kind != JsonNode::Kind::Object || appleMigNode->ownDuplicateKey) {
            throw StoreError(6, "output_io_error", "Corrupt Apple processingMigrations");
        }
        for (const auto& [k, child] : appleMigNode->members) {
            inserter.insertMigration(k, k, rawBytes.substr(child.start, child.end - child.start));
            ++summary.migratedMigrationCount;
        }
    }
    summary.editsSourceKind = isIos ? "ios_json" : "macos_json";
}

void migrateLegacyEditsJsonLocked(
    sqlite3* editsDb,
    const std::filesystem::path& editsJsonPath,
    StorePlatform platform,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    const std::string rawBytes = platform::readFileBytes(editsJsonPath, 6, "output_io_error");
    StrictJsonScanner scanner(rawBytes);
    const JsonNode rootNode = scanner.scanRoot();
    if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt edits.json");
    }

    const JsonNode* winVerNode = nullptr;
    const JsonNode* winRecordsNode = nullptr;
    const JsonNode* winReceiptsNode = nullptr;
    const JsonNode* appleVerNode = nullptr;
    const JsonNode* appleRecordsNode = nullptr;
    const JsonNode* appleMigNode = nullptr;
    const JsonNode* iosDeletedNode = nullptr;
    const JsonNode* iosRevisionsNode = nullptr;
    std::map<std::string, std::string> unknownRootSlices;

    for (const auto& [k, child] : rootNode.members) {
        if (k == "Version") winVerNode = &child;
        else if (k == "Records") winRecordsNode = &child;
        else if (k == "MigrationReceipts") winReceiptsNode = &child;
        else if (k == "version") appleVerNode = &child;
        else if (k == "records") appleRecordsNode = &child;
        else if (k == "processingMigrations") appleMigNode = &child;
        else if (k == "deleted") iosDeletedNode = &child;
        else if (k == "revisions") iosRevisionsNode = &child;
        else {
            std::string slice = rawBytes.substr(child.start, child.end - child.start);
            if (!child.nestedDuplicateKey) {
                try {
                    Json sj = Json::parse(slice);
                    normalizeNegativeZeroJson(sj);
                    slice = dumpCompactJson(sj);
                } catch (...) {
                }
            }
            unknownRootSlices[k] = std::move(slice);
        }
    }

    const bool isWindowsSchema = (winVerNode != nullptr || winRecordsNode != nullptr || winReceiptsNode != nullptr);
    if (isWindowsSchema) {
        migrateWindowsEditsJsonLocked(
            editsDb, rawBytes, winVerNode, winRecordsNode, winReceiptsNode, unknownRootSlices, inserter, summary);
    } else {
        migrateAppleEditsJsonLocked(
            editsDb, platform, rawBytes, appleVerNode, appleRecordsNode, appleMigNode,
            iosDeletedNode, iosRevisionsNode, unknownRootSlices, inserter, summary);
    }

    setMetaValue(editsDb, "legacy_source_kind", summary.editsSourceKind);
    setMetaValue(editsDb, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
    uint64_t migratedJsonSize = 0;
    const std::string migratedStat = readFileStatSignature(editsJsonPath, migratedJsonSize);
    if (!migratedStat.empty()) {
        setMetaValue(editsDb, "bridge_json_stat", migratedStat);
    }
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath) + ".bak"));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsJsonPath) + ".migrated"));
    summary.editsMigrated = true;
}

struct ParsedAndroidEditsProps {
    std::map<std::string, std::unordered_map<std::string, std::string>> recordsByPhoto;
    std::unordered_set<std::string> unusablePhotoKeys;
    std::map<std::string, std::string> migrationsByPhoto;
};

ParsedAndroidEditsProps parseAndroidPropertiesEdits(const std::string& rawBytes) {
    const auto parsedProps = parseJavaPropertiesLatin1(rawBytes);

    if (auto it = parsedProps.entries.find("format.version"); it != parsedProps.entries.end()) {
        if (it->second != "1") {
            throw StoreError(6, "output_io_error", "Unsupported Android edits.properties format.version");
        }
    }

    ParsedAndroidEditsProps out;
    for (const auto& [k, v] : parsedProps.entries) {
        if (k == "format.version") {
            continue;
        }
        if (k.rfind("revision.", 0) == 0) {
            if (k.size() <= std::strlen("revision.")) {
                throw StoreError(6, "output_io_error", "Invalid revision key in edits.properties");
            }
            continue;
        }
        if (k.rfind("migration.", 0) == 0) {
            const std::string encodedId = k.substr(std::strlen("migration."));
            if (encodedId.empty() || encodedId.find('.') != std::string::npos) {
                throw StoreError(6, "output_io_error", "Invalid migration key in edits.properties");
            }
            std::string photoKey;
            if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                throw StoreError(6, "output_io_error", "Invalid base64url identity in migration key");
            }
            out.migrationsByPhoto[photoKey] = v;
            continue;
        }
        if (k.rfind("record.", 0) == 0) {
            const std::string rest = k.substr(std::strlen("record."));
            const size_t dot = rest.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 >= rest.size()) {
                throw StoreError(6, "output_io_error", "Invalid record key in edits.properties");
            }
            const std::string encodedId = rest.substr(0, dot);
            const std::string suffix = rest.substr(dot + 1);
            std::string photoKey;
            if (!decodeBase64UrlNoPad(encodedId, photoKey) || !isValidUtf8Strict(photoKey) ||
                photoKey.empty() || encodeBase64UrlNoPad(photoKey) != encodedId) {
                throw StoreError(6, "output_io_error", "Invalid base64url identity in record key");
            }
            out.recordsByPhoto[photoKey][suffix] = v;
        }
    }

    for (const auto& [k, v] : parsedProps.malformedEntries) {
        if (k.rfind("record.", 0) == 0) {
            const std::string rest = k.substr(std::strlen("record."));
            const size_t dot = rest.find('.');
            if (dot != std::string::npos && dot > 0 && dot + 1 < rest.size()) {
                const std::string encodedId = rest.substr(0, dot);
                const std::string suffix = rest.substr(dot + 1);
                std::string photoKey;
                if (decodeBase64UrlNoPad(encodedId, photoKey) && isValidUtf8Strict(photoKey) &&
                    !photoKey.empty() && encodeBase64UrlNoPad(photoKey) == encodedId) {
                    out.unusablePhotoKeys.insert(photoKey);
                    out.recordsByPhoto[photoKey][suffix] = v;
                }
            }
        }
    }
    return out;
}

void migrateLegacyEditsPropsLocked(
    sqlite3* editsDb,
    const std::filesystem::path& editsPropsPath,
    LegacyEditInserter& inserter,
    StoreMigrationSummary& summary) {
    const std::string rawBytes = platform::readFileBytes(editsPropsPath, 6, "output_io_error");
    const ParsedAndroidEditsProps parsed = parseAndroidPropertiesEdits(rawBytes);

    static const std::unordered_set<std::string> kAllowedSuffixes = {
        "values", "film", "recipe", "lens", "geometry", "processing"
    };
    for (const auto& [photoKey, fields] : parsed.recordsByPhoto) {
        bool usable = (parsed.unusablePhotoKeys.count(photoKey) == 0);
        Json canonicalState;
        Json unknownSlices;
        if (usable) {
            try {
                for (const auto& kv : fields) {
                    if (kAllowedSuffixes.find(kv.first) == kAllowedSuffixes.end()) {
                        throw StoreError(6, "output_io_error", "Unknown record suffix: " + kv.first);
                    }
                }
                auto [canon, unk] = canonicalizeAndroidPropertiesRecord(fields);
                canonicalState = std::move(canon);
                unknownSlices = std::move(unk);
            } catch (const std::exception&) {
                usable = false;
            }
        }

        if (usable) {
            inserter.insertEdit(photoKey, photoKey, "android", "{}",
                                dumpCompactJson(canonicalState), dumpCompactJson(unknownSlices),
                                std::nullopt, false, false, 0);
        } else {
            Json rawProps = Json::object();
            for (const auto& kv : fields) rawProps[kv.first] = kv.second;
            inserter.insertEdit(photoKey, photoKey, "android", "{}", "{}", "{}",
                                dumpCompactJson(rawProps), true, false, 0);
        }
        ++summary.migratedEditCount;
    }

    for (const auto& [photoKey, migJson] : parsed.migrationsByPhoto) {
        inserter.insertMigration(photoKey, photoKey, migJson);
        ++summary.migratedMigrationCount;
    }

    summary.editsSourceKind = "android_properties";
    setMetaValue(editsDb, "legacy_source_kind", summary.editsSourceKind);
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath) + ".bak"));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(editsPropsPath) + ".migrated"));
    summary.editsMigrated = true;
}

bool presetIdExistsInDb(sqlite3* db, const std::string& id) {
    SqliteStmt st(db, "SELECT 1 FROM presets WHERE id = ?1 LIMIT 1;");
    st.bindText(1, id);
    return st.stepRow(db);
}

void mergeParsedPresetIntoDb(sqlite3* db, const Json& parsedEntry) {
    const std::string idStr = parsedEntry.at("id").get<std::string>();
    const std::string nameStr = parsedEntry.at("name").get<std::string>();
    const int64_t createdAt = parsedEntry.at("created_at").get<int64_t>();
    const int64_t updatedAt = parsedEntry.at("updated_at").get<int64_t>();

    // 库里已经退役的 id 不再导入。
    {
        SqliteStmt retSt(db, "SELECT 1 FROM retired_preset_ids WHERE id = ?1 LIMIT 1;");
        retSt.bindText(1, idStr);
        if (retSt.stepRow(db)) return;
    }
    // 同一个 id：文件里的 updated_at 比库里旧则跳过。
    {
        SqliteStmt curSt(db, "SELECT updated_at FROM presets WHERE id = ?1 AND is_unusable = 0 LIMIT 1;");
        curSt.bindText(1, idStr);
        if (curSt.stepRow(db) && updatedAt < curSt.colInt64(0)) return;
    }
    // 名字与库里另一个 id 冲突时，保留库里的，跳过文件里的。
    {
        SqliteStmt nameSt(db, "SELECT 1 FROM presets WHERE is_unusable = 0 AND name = ?1 AND id != ?2 LIMIT 1;");
        nameSt.bindText(1, nameStr);
        nameSt.bindText(2, idStr);
        if (nameSt.stepRow(db)) return;
    }

    SqliteStmt st(db,
        "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
        "VALUES(?1, ?2, ?3, ?4, ?5, 0, NULL) "
        "ON CONFLICT(id) DO UPDATE SET "
        "name=excluded.name, created_at=excluded.created_at, updated_at=excluded.updated_at, "
        "payload_json=excluded.payload_json, is_unusable=0, raw_unusable_json=NULL;");
    st.bindText(1, idStr);
    st.bindText(2, nameStr);
    st.bindInt64(3, createdAt);
    st.bindInt64(4, updatedAt);
    st.bindText(5, dumpCompactJson(parsedEntry.at("payload")));
    st.stepDone(db);
}

}

void EditStoreSqlite::migrateLegacyEditsInTxLocked() {
    std::error_code ec;
    const bool hasJson = std::filesystem::exists(editsJsonPath_, ec);
    const bool hasProps = !hasJson && std::filesystem::exists(editsPropsPath_, ec);
    if (!hasJson && !hasProps) {
        setMetaValue(editsDb_, "legacy_migrated", "1");
        return;
    }

    LegacyEditInserter inserter(editsDb_);
    if (hasJson) {
        migrateLegacyEditsJsonLocked(editsDb_, editsJsonPath_, platform_, inserter, lastSummary_);
    } else if (hasProps) {
        migrateLegacyEditsPropsLocked(editsDb_, editsPropsPath_, inserter, lastSummary_);
    }

    setMetaValue(editsDb_, "legacy_migrated", "1");
}

void EditStoreSqlite::migrateLegacyPresetsInTxLocked() {
    std::error_code ec;
    if (!std::filesystem::exists(presetsJsonPath_, ec)) {
        setMetaValue(presetsDb_, "legacy_migrated", "1");
        return;
    }

    const std::string rawBytes = platform::readFileBytes(presetsJsonPath_, 6, "output_io_error");
    StrictJsonScanner scanner(rawBytes);
    const JsonNode rootNode = scanner.scanRoot();
    if (rootNode.kind != JsonNode::Kind::Object || rootNode.ownDuplicateKey) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }
    const JsonNode* rvNode = nullptr;
    const JsonNode* presetsNode = nullptr;
    const JsonNode* retiredNode = nullptr;
    for (const auto& [k, child] : rootNode.members) {
        if (k == "registry_version") rvNode = &child;
        else if (k == "presets") presetsNode = &child;
        else if (k == "retired_ids") retiredNode = &child;
        else throw StoreError(6, "output_io_error", "Corrupt presets.json root keys");
    }
    if (rvNode == nullptr || presetsNode == nullptr ||
        !isVersionOneLiteral(rvNode) || presetsNode->kind != JsonNode::Kind::Array) {
        throw StoreError(6, "output_io_error", "Unsupported or corrupt presets.json");
    }

    // 先清理旧的读不懂条目再按文件重新导入，避免重复；其余已有预设按规则合并保留。
    execSql(presetsDb_, "DELETE FROM presets WHERE is_unusable = 1;");

    std::unordered_set<std::string> retiredSet;
    if (retiredNode != nullptr) {
        if (retiredNode->kind != JsonNode::Kind::Array) {
            throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
        }
        for (const auto& item : retiredNode->items) {
            if (item.kind != JsonNode::Kind::String || !isCanonicalUuidLower(item.stringVal)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json retired_ids");
            }
            if (!retiredSet.insert(item.stringVal).second) {
                throw StoreError(6, "output_io_error", "Duplicate entries in presets.json retired_ids");
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO retired_preset_ids(id) VALUES(?1) ON CONFLICT(id) DO NOTHING;");
            st.bindText(1, item.stringVal);
            st.stepDone(presetsDb_);
            SqliteStmt delSt(presetsDb_, "DELETE FROM presets WHERE id = ?1;");
            delSt.bindText(1, item.stringVal);
            delSt.stepDone(presetsDb_);
            ++lastSummary_.migratedRetiredPresetCount;
        }
    }

    std::unordered_set<std::string> seenIds;
    std::unordered_set<std::string> seenNames;
    int unusableSeq = 0;

    for (const auto& element : presetsNode->items) {
        const std::string rawSlice = rawBytes.substr(element.start, element.end - element.start);
        std::optional<std::string> entryId;
        std::optional<std::string> entryName;
        if (element.kind == JsonNode::Kind::Object) {
            for (const auto& [mk, mv] : element.members) {
                if (mk == "id" && mv.kind == JsonNode::Kind::String && !entryId.has_value()) {
                    entryId = mv.stringVal;
                } else if (mk == "name" && mv.kind == JsonNode::Kind::String && !entryName.has_value()) {
                    entryName = mv.stringVal;
                }
            }
        }
        bool parsedOk = false;
        Json parsedEntry;
        if (element.kind == JsonNode::Kind::Object && !element.nestedDuplicateKey &&
            timestampsAreIntegers(element)) {
            try {
                parsedEntry = Json::parse(rawSlice);
                parsedOk = isCanonicalPresetEntry(parsedEntry);
            } catch (const std::exception&) {
                parsedOk = false;
            }
        }
        if (parsedOk) {
            const std::string idStr = parsedEntry.at("id").get<std::string>();
            const std::string nameStr = parsedEntry.at("name").get<std::string>();
            if (!seenIds.insert(idStr).second || !seenNames.insert(nameStr).second || retiredSet.count(idStr)) {
                throw StoreError(6, "output_io_error", "Corrupt presets.json identity collision");
            }
            mergeParsedPresetIntoDb(presetsDb_, parsedEntry);
        } else {
            const bool canUseEntryId = entryId.has_value() && !entryId->empty() &&
                !presetIdExistsInDb(presetsDb_, *entryId) && seenIds.insert(*entryId).second;
            std::string rowId = canUseEntryId
                ? *entryId
                : ("__unusable__:" + std::to_string(unusableSeq++));
            std::string normName;
            if (entryName.has_value()) {
                try {
                    normName = platform::normalizePresetNameUtf8(*entryName);
                } catch (const StoreError&) {
                    normName.clear();
                }
            }
            SqliteStmt st(presetsDb_,
                "INSERT INTO presets(id, name, created_at, updated_at, payload_json, is_unusable, raw_unusable_json) "
                "VALUES(?1, ?2, 0, 0, '{}', 1, ?3);");
            st.bindText(1, rowId);
            st.bindText(2, normName);
            st.bindText(3, rawSlice);
            st.stepDone(presetsDb_);
        }
        ++lastSummary_.migratedPresetCount;
    }

    setMetaValue(presetsDb_, "legacy_migrated", "1");
    setMetaValue(presetsDb_, "bridge_json_sha256", hash::sha256Bytes(rawBytes.data(), rawBytes.size()));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".bak"));
    writeBackupBytesOnce(rawBytes, platform::pathFromUtf8(platform::pathToUtf8(presetsJsonPath_) + ".migrated"));
    lastSummary_.presetsMigrated = true;
}

}
}
