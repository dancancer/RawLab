#pragma once

#include "nlohmann/json.hpp"
#include "platform/file_lock.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

struct sqlite3;

namespace sony2fuji {
namespace store {

using Json = nlohmann::json;

enum class StorePlatform {
    Canonical = 0,
    MacOS = 1,
    IOS = 2,
    Windows = 3,
    Android = 4,
};

enum class StoreDomain {
    Edits = 0,
    Presets = 1,
};

struct JsonNode {
    enum class Kind { Object, Array, String, Number, Boolean, Null };
    Kind kind = Kind::Null;
    size_t start = 0;
    size_t end = 0;
    bool ownDuplicateKey = false;
    bool nestedDuplicateKey = false;
    std::string stringVal;
    std::string numberLiteral;
    bool boolVal = false;
    std::vector<std::pair<std::string, JsonNode>> members;
    std::vector<JsonNode> items;
};

class StrictJsonScanner {
public:
    explicit StrictJsonScanner(const std::string& bytes);
    JsonNode scanRoot();

private:
    const std::string& data_;
    size_t idx_ = 0;

    void skipWs();
    uint32_t parseHex4();
    std::string parseString();
    JsonNode parseValue(int depth);
};

bool isIntegerLiteral(const std::string& lit);
bool isVersionOneLiteral(const JsonNode* node);
bool timestampsAreIntegers(const JsonNode& node);
Json parseStrictJsonObject(const std::string& rawBytes, int errorStatus, const std::string& errorCode);
bool isCanonicalUuidLower(const std::string& s);
bool hasControlChars(const std::string& s);
bool isFiniteNumberJson(const Json& j);
bool isStrictIntJson(const Json& j, int64_t& out);
double roundDigits(double value, int digits);
std::string asciiLower(const std::string& s);
std::string dumpCompactJson(const Json& j);
void normalizeNegativeZeroJson(Json& j);
std::string encodeRawMapSorted(const std::map<std::string, std::string>& slices);

// Shared validation helpers used by both gui_store and EditStoreSqlite.
std::unordered_set<std::string> hdrSupportedFields(int version);
Json validateToneCurveShape(const Json& obj, const std::string& fieldName);
void requireHdrCurveEndpoints(const Json& curve, const std::string& fieldName, int hdrProcessingVersion);
Json validateParametricCurve(const Json& pIn, const std::string& fieldName);
struct GradingWheelVal {
    double hue = 0.0;
    double saturation = 0.0;
    double luminance = 0.0;
};
GradingWheelVal validateGradingWheel(const Json& val, const std::string& fieldName);
void validateOpticalDiffusionObject(const Json& val, const std::string& prefix);
void validateFilmEmulsionObject(const Json& val, const std::string& prefix);
void validateRecipeContext(const Json& rc);
void validateTransferValues(
    const Json& values,
    bool isHdr,
    std::optional<int> hdrProcessingVersion,
    std::optional<bool> isRaw,
    const Json* recipeContext);
bool isCanonicalPresetEntry(const Json& entry);

struct StoreMigrationSummary {
    bool editsMigrated = false;
    bool presetsMigrated = false;
    std::string editsSourceKind;
    std::string quarantinedEditsPath;
    std::string quarantinedPresetsPath;
    int migratedEditCount = 0;
    int migratedTombstoneCount = 0;
    int migratedMigrationCount = 0;
    int migratedPresetCount = 0;
    int migratedRetiredPresetCount = 0;
};

struct EditProvenance {
    std::string sourceKind = "user"; // "user" | "agent_mcp" | "agent_cli" | "agent_assistant"
    std::string sourceNote;          // UTF-8 <= 512 codepoints, no NUL
    int64_t sourceTimestampMs = 0;   // >= 0
};

struct AutoSnapshotOptions {
    bool enabled = false;
    std::string sessionId;      // nonempty -> 1 baseline snapshot per (sessionId, rendition, lookupKey)
    std::string snapshotName;   // optional override; default "Before agent edit"
    std::string rendition;      // optional "sdr"|"hdr"; empty -> infer from pre-edit state or "sdr"
    bool isIos = false;
    int64_t createdAtMs = 0;
    std::string* outSnapshotId = nullptr;
};

bool isValidEditSourceKind(const std::string& sourceKind);
size_t countUtf8Codepoints(const std::string& s);
EditProvenance parseAndValidateEditProvenance(
    const Json& obj,
    const EditProvenance& defaults = {});

struct EditRecordEntry {
    std::string photoKey;
    std::string platformKind;
    std::string identityJson;
    std::string canonicalStateJson;
    std::string unknownSlicesJson;
    std::string rawUnusableBlob;
    bool isUnusable = false;
    bool deletedTombstone = false;
    int64_t updatedAtMs = 0;
    std::string sourceKind = "user";
    std::string sourceNote;
    int64_t sourceTimestampMs = 0;
};

struct PresetCallbacks {
    std::function<int64_t()> clockMillis;
    std::function<std::string()> generateUuid;
};

struct EditSnapshotCreateRequest {
    std::string photoKey;
    std::string rendition;      // "sdr" | "hdr"
    std::string name;
    int64_t schemaVersion = 0;
    std::string payloadJson;
    std::optional<std::string> snapshotId; // optional UUIDv4; generated if omitted
    std::optional<int64_t> createdAtMs;    // optional; currentUnixMillis() if omitted
};

class EditStoreSqlite {
public:
    static std::unique_ptr<EditStoreSqlite> open(
        const std::filesystem::path& dataDir,
        StorePlatform platform = StorePlatform::Canonical);
    static std::unique_ptr<EditStoreSqlite> openEditsOnly(
        const std::filesystem::path& dataDir,
        StorePlatform platform = StorePlatform::Canonical);
    static std::unique_ptr<EditStoreSqlite> openPresetsOnly(
        const std::filesystem::path& dataDir,
        StorePlatform platform = StorePlatform::Canonical);

    ~EditStoreSqlite();
    EditStoreSqlite(const EditStoreSqlite&) = delete;
    EditStoreSqlite& operator=(const EditStoreSqlite&) = delete;

    const std::filesystem::path& dataDir() const noexcept { return dataDir_; }
    StorePlatform platform() const noexcept { return platform_; }

    StoreMigrationSummary migrateLegacy();
    uint64_t notifySequence(StoreDomain domain);

    // O(1) Edits API (direct SQLite WAL)
    void upsertEdit(const std::string& photoKey, const std::string& recordJson);
    bool getEdit(const std::string& photoKey, bool includeTombstone, EditRecordEntry& outEntry);
    bool deleteEdit(const std::string& photoKey, bool writeTombstone, bool clearMigration);
    std::string listEditsJson();
    std::string exportEditsSnapshotJson();

    void upsertProcessingMigration(const std::string& photoKey, const std::string& migrationJson);
    bool getProcessingMigration(const std::string& photoKey, std::string& outMigrationJson);

    // O(1) Named Edit Snapshots API (direct SQLite WAL, schema v2+)
    std::string createEditSnapshotJson(const std::string& requestJson, const PresetCallbacks& callbacks = {});
    std::string listEditSnapshotsJson(const std::string& photoKey, const std::string& rendition);
    bool getEditSnapshotJson(const std::string& snapshotId, std::string& outSnapshotJson);
    std::string renameEditSnapshotJson(const std::string& snapshotId, const std::string& newName, const PresetCallbacks& callbacks = {});
    bool deleteEditSnapshot(const std::string& snapshotId);
    std::string ensurePreAgentAutoSnapshot(
        const std::string& photoKey,
        const AutoSnapshotOptions& options,
        const PresetCallbacks& callbacks = {});

    // O(1) Presets API (direct SQLite WAL)
    std::string upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks = {});
    bool getPresetJson(const std::string& idOrName, bool byName, std::string& outPresetJson);
    std::string listPresetsJson();
    bool deletePreset(const std::string& id, bool retireId);
    void retirePresetId(const std::string& id);

    // Wave 4.2 gui_store bridge operations: single ScopedFileLock acquisition, reconciles
    // external edits.json / presets.json changes if SHA-256 differs, updates SQLite WAL +
    // notify_seq + .notify stamp, and projects compatible JSON snapshot.
    struct PresetSaveOutcome {
        std::string action;
        std::string id;
        std::string name;
        std::filesystem::path presetsJsonPath;
    };
    PresetSaveOutcome savePresetWithJsonBridge(
        const std::string& normalizedName,
        bool overwrite,
        bool isHdr,
        std::optional<int> hdrProcVer,
        bool effectiveIsRaw,
        int procVer,
        const Json& recipeCtx,
        const Json& values,
        const PresetCallbacks& callbacks);

    struct EditSyncBridgeContext {
        std::map<std::string, std::string> unknownRootSlices;
        std::optional<std::string> existingRecordJson;
        std::optional<std::string> existingMigrationJson;
        bool hasMigrationMap = false;
        std::string existingSourceKind = "user";
        std::string existingSourceNote;
        int64_t existingSourceTimestampMs = 0;
    };
    struct EditSyncBridgeUpdate {
        std::string canonicalStateJson;
        std::string identityJson;
        std::string unknownSlicesJson;
        std::string rawRecordSlice; // compatible legacy/platform JSON slice for Wave 4.2 bridge projection
        bool clearMigration = false;
        std::optional<std::string> updatedMigrationJson;
        int64_t updatedAtMs = 0;
        std::optional<EditProvenance> provenance;
    };
    void syncEditWithJsonBridge(
        bool isWindows,
        const std::string& photoKey,
        const std::function<EditSyncBridgeUpdate(const EditSyncBridgeContext&)>& mutator,
        const AutoSnapshotOptions& autoSnapshot = {});

private:
    EditStoreSqlite(std::filesystem::path dataDir, StorePlatform platform);

    std::filesystem::path dataDir_;
    StorePlatform platform_;
    std::filesystem::path editsDbPath_;
    std::filesystem::path editsLockPath_;
    std::filesystem::path editsNotifyPath_;
    std::filesystem::path editsJsonPath_;
    std::filesystem::path editsPropsPath_;
    std::filesystem::path presetsDbPath_;
    std::filesystem::path presetsLockPath_;
    std::filesystem::path presetsNotifyPath_;
    std::filesystem::path presetsJsonPath_;

    std::mutex editsMutex_;
    std::mutex presetsMutex_;
    sqlite3* editsDb_ = nullptr;
    sqlite3* presetsDb_ = nullptr;
    bool noCkptOnClose_ = false;
    StoreMigrationSummary lastSummary_{};

    void ensureEditsOpenLocked(bool allowMigrate = true);
    void ensurePresetsOpenLocked(bool allowMigrate = true);
    void executeWithEditsCorruptRecoveryLocked(const std::function<void()>& fn);
    void executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn);
    void validateEditsControlledPathsLocked() const;
    void validatePresetsControlledPathsLocked() const;
    void quarantineDbFilesLocked(
        const std::filesystem::path& dbPath,
        sqlite3*& dbHandle,
        std::string& outQuarantinedName);

    void migrateLegacyEditsInTxLocked();
    void migrateLegacyPresetsInTxLocked();
    void reconcileExternalEditsJsonLocked(bool isWindows);
    void reconcileExternalPresetsJsonLocked();
    uint64_t bumpNotifySeqInTxLocked(sqlite3* db);
    void writeNotifyFileLocked(const std::filesystem::path& notifyPath, uint64_t seq);

    std::string ensureAutoSnapshotInTxLocked(
        const std::string& photoKey,
        const std::string& lookupKey,
        const std::optional<std::string>& preEditRecordJson,
        const AutoSnapshotOptions& options,
        bool& outCreated,
        const PresetCallbacks& callbacks = {});

    static std::string makeLookupKey(const std::string& photoKey, StorePlatform platform, bool forceIgnoreCase = false);
};

} // namespace store
} // namespace sony2fuji
