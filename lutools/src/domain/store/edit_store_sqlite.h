#pragma once

#include "domain/store/edit_store_backup.h"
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
#include <tuple>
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
    std::string sourceKind = "user";
    std::string sourceNote;
    int64_t sourceTimestampMs = 0;
};

struct AutoSnapshotOptions {
    bool enabled = false;
    std::string sessionId;
    std::string snapshotName;
    std::string rendition;
    bool isIos = false;
    int64_t createdAtMs = 0;
    std::string newPhotoRecordJson;  // 照片还没有记录时，把它当作编辑前的状态存进快照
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
    std::string rendition;
    std::string name;
    int64_t schemaVersion = 0;
    std::string payloadJson;
    std::optional<std::string> snapshotId;
    std::optional<int64_t> createdAtMs;
};

struct ParsedIdentityInfo;

// 测试用：SqliteStmt::colText 累计取出的文本字节数（断言打开照片时没有为落选的候选读编辑正文）。
uint64_t sqliteTextBytesReadForTesting() noexcept;
void resetSqliteTextBytesReadForTesting() noexcept;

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
    StoreBackupResult backupIfDue(const std::string& dateOverride = "") const noexcept;
    StoreRecoveryNotice takeRecoveryNotice();

    void upsertEdit(const std::string& photoKey, const std::string& recordJson);
    bool getEdit(const std::string& photoKey, bool includeTombstone, EditRecordEntry& outEntry);
    bool deleteEdit(const std::string& photoKey, bool writeTombstone, bool clearMigration);
    std::string listEditsJson();
    std::string exportEditsSnapshotJson();

    std::string resolveEditJson(
        const std::string& photoKey,
        const std::string& currentIdentityJson = "",
        bool allowCloudDownload = true,
        const PresetCallbacks& callbacks = {});
    std::string resolveEditDecisionJson(
        const std::string& photoKey,
        const std::string& currentIdentityJson,
        const std::string& currentFingerprintHex,
        bool adoptPrevious);
    std::string listEditsIndexJson();
    std::string backfillFingerprintsStepJson(
        uint32_t maxItems = 16,
        const std::function<bool()>& isCancelled = {});
    void setLinuxLegacyTimeToleranceForTesting(bool enabled) noexcept {
        linuxLegacyTimeCompat_ = enabled;
    }

    void upsertProcessingMigration(const std::string& photoKey, const std::string& migrationJson);
    bool getProcessingMigration(const std::string& photoKey, std::string& outMigrationJson);

    std::string createEditSnapshotJson(const std::string& requestJson, const PresetCallbacks& callbacks = {});
    std::string listEditSnapshotsJson(const std::string& photoKey, const std::string& rendition);
    bool getEditSnapshotJson(const std::string& snapshotId, std::string& outSnapshotJson);
    std::string renameEditSnapshotJson(const std::string& snapshotId, const std::string& newName, const PresetCallbacks& callbacks = {});
    bool deleteEditSnapshot(const std::string& snapshotId);
    std::string ensurePreAgentAutoSnapshot(
        const std::string& photoKey,
        const AutoSnapshotOptions& options,
        const PresetCallbacks& callbacks = {});

    std::string upsertPresetJson(const std::string& presetJson, const PresetCallbacks& callbacks = {});
    bool getPresetJson(const std::string& idOrName, bool byName, std::string& outPresetJson);
    std::string listPresetsJson();
    bool deletePreset(const std::string& id, bool retireId);
    void retirePresetId(const std::string& id);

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
        std::string rawRecordSlice;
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
    uint64_t editsDbDev_ = 0;
    uint64_t editsDbIno_ = 0;
    bool editsDbIdValid_ = false;
    uint64_t presetsDbDev_ = 0;
    uint64_t presetsDbIno_ = 0;
    bool presetsDbIdValid_ = false;
    bool noCkptOnClose_ = false;
    StoreMigrationSummary lastSummary_{};
    uint64_t lastSyncedFingerprintNotifySeq_ = UINT64_MAX;
    bool linuxLegacyTimeCompat_ = false;
    std::mutex backfillSkipMutex_;
    std::unordered_set<std::string> sessionSkippedBackfillKeys_;
    std::unordered_set<std::string> sessionMissingDirPrefixes_;

    void ensureFingerprintTableSyncedLocked();
    void noteOwnNotifySeqBumpLocked(uint64_t newSeq);
    void recordSnapshotFingerprintRowInTxLocked(
        const std::string& photoKey,
        const std::string& lookupKey,
        int64_t updatedAtMs);
    void clearBackfillSkipKey(const std::string& photoKey);
    std::string syncSingleRowFingerprintForSaveInTxLocked(
        const std::string& effectiveKey,
        const std::string& lookupKey,
        const std::string& identityJsonStr,
        int64_t& inOutUpdatedAtMs,
        bool moveSnapshotsOnDisplace = true);
    void commitSavedRowFingerprintInTxLocked(
        bool isWindows,
        const std::string& effectiveKey,
        const std::string& lookupKey,
        const std::string& identityJsonStr,
        const std::string& resolvedFp,
        int64_t savedUpdatedAtMs);
    std::string resolveFastPathOrCollectCandidates(
        const std::string& photoKey,
        const std::string& lookupKey,
        const Json& curIdObj,
        const std::string& curIdStr,
        const ParsedIdentityInfo& curInfo,
        std::string& outLocationStamp,
        std::optional<std::string>& outMovedBackPhotoKey,
        std::string& outMovedBackLookupKey,
        std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>>& outUnfingerprintedPeers);
    std::optional<std::string> finishMovedBackResolve(
        const std::string& photoKey,
        const std::string& lookupKey,
        const std::string& newerPhotoKey,
        const std::string& newerLookupKey,
        const Json& curIdObj,
        const std::string& curIdStr,
        const ParsedIdentityInfo& curInfo,
        const std::string& locationStamp,
        const PresetCallbacks& callbacks);
    std::optional<std::string> finishCandidateMatchResolve(
        const std::string& photoKey,
        const std::string& lookupKey,
        const Json& curIdObj,
        const std::string& curIdStr,
        const ParsedIdentityInfo& curInfo,
        const std::string& fpCur,
        const std::unordered_set<std::string>& confirmedMissingOriginKeys,
        const std::string& locationStamp,
        const PresetCallbacks& callbacks);
    std::optional<std::string> readContentAndFinishResolve(
        const std::string& photoKey,
        const std::string& lookupKey,
        Json& curIdObj,
        std::string& curIdStr,
        ParsedIdentityInfo& curInfo,
        bool allowCloudDownload,
        const std::vector<std::tuple<std::string, std::string, uint64_t, int64_t>>& unfingerprintedPeers,
        const std::string& locationStamp,
        const PresetCallbacks& callbacks);

    struct CorruptRecoveryOutcome {
        bool restoredFromBackup = false;
        std::string backupDate;
        std::string quarantinedFile;
        std::filesystem::path backupPath;
    };

    void ensureEditsOpenLocked(bool allowMigrate = true, const CorruptRecoveryOutcome* externalRecovery = nullptr);
    void ensurePresetsOpenLocked(bool allowMigrate = true, const CorruptRecoveryOutcome* externalRecovery = nullptr);
    void executeWithEditsCorruptRecoveryLocked(const std::function<void()>& fn);
    void executeWithPresetsCorruptRecoveryLocked(const std::function<void()>& fn);
    void validateEditsControlledPathsLocked() const;
    void validatePresetsControlledPathsLocked() const;
    void quarantineDbFilesLocked(
        const std::filesystem::path& dbPath,
        sqlite3*& dbHandle,
        std::string& outQuarantinedName);
    std::optional<CorruptRecoveryOutcome> recoverCorruptDbLocked(
        const std::filesystem::path& dbPath,
        const std::filesystem::path& notifyPath,
        sqlite3*& dbHandle,
        StoreDomain domain,
        std::string& outQuarantinedName,
        bool missingFileOnly = false);
    void reconcileExternalJsonAfterBackupRestoreLocked(
        StoreDomain domain,
        const std::filesystem::path& backupPath);

    void migrateLegacyEditsInTxLocked();
    void migrateLegacyPresetsInTxLocked();
    void reconcileExternalEditsJsonLocked(bool isWindows, bool forceFileWins = false);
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

}
}
