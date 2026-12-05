#pragma once

#include "nlohmann/json.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::ai_models {

using Json = nlohmann::json;

inline constexpr uint64_t kDefaultDiskSpaceMarginBytes = 64ULL * 1024ULL * 1024ULL;

enum class AIModelPackageErrorKind {
    InvalidCatalog,
    InsecureUrl,
    InsufficientDiskSpace,
    VerificationFailed,
    IoError,
};

struct AIModelPackageError : public std::runtime_error {
    AIModelPackageErrorKind kind;
    uint64_t requiredBytes = 0;
    uint64_t availableBytes = 0;

    AIModelPackageError(AIModelPackageErrorKind k, const std::string& msg,
                        uint64_t req = 0, uint64_t avail = 0)
        : std::runtime_error(msg), kind(k), requiredBytes(req), availableBytes(avail) {}
};

enum class AIModelEntryKind {
    File = 0,
    Directory = 1,
};

struct AIModelArchiveEntry {
    std::string path;
    AIModelEntryKind kind = AIModelEntryKind::File;
    uint64_t bytes = 0;
    std::optional<std::string> sha256;

    static AIModelArchiveEntry fromJson(const Json& j);
    Json toJson() const;
};

struct AIModelPackageDescriptor {
    int schemaVersion = 1;
    std::string platform;
    std::string url;
    std::string archiveName;
    std::string archiveSha256;
    uint64_t archiveBytes = 0;
    std::string manifestSha256;
    uint64_t unpackedBytes = 0;
    std::vector<AIModelArchiveEntry> entries;

    void validate(bool allowLoopbackHttp = false) const;
    void validateDownloadUrl(bool allowLoopbackHttp = false) const;

    static AIModelPackageDescriptor fromJson(const Json& j);
    Json toJson() const;
};

struct AIModelCatalog {
    int schemaVersion = 1;
    std::map<std::string, AIModelPackageDescriptor> platforms;

    static AIModelCatalog parseAndValidate(const Json& j, bool allowLoopbackHttp = false);
    static AIModelCatalog parseAndValidateJson(const std::string& jsonText, bool allowLoopbackHttp = false);
    const AIModelPackageDescriptor& descriptorFor(const std::string& platform, bool allowLoopbackHttp = false) const;
};

struct DiskSpaceCheckResult {
    bool sufficient = false;
    uint64_t requiredBytes = 0;
    uint64_t availableBytes = 0;
};

bool isValidSha256Hex(const std::string& value) noexcept;
bool isSafeRelativePath(const std::string& path) noexcept;
bool isLoopbackHost(const std::string& host) noexcept;

void verifyArchiveFile(
    const std::filesystem::path& archivePath,
    const AIModelPackageDescriptor& descriptor);

void verifyPackageDirectory(
    const std::filesystem::path& packageDir,
    const AIModelPackageDescriptor& descriptor,
    bool verifySha256Hashes = true);

DiskSpaceCheckResult checkDiskSpace(
    const std::filesystem::path& storageRoot,
    const AIModelPackageDescriptor& descriptor,
    uint64_t marginBytes = kDefaultDiskSpaceMarginBytes);

std::vector<std::string> cleanupStaleTempItems(const std::filesystem::path& storageRoot);

} // namespace sony2fuji::ai_models
