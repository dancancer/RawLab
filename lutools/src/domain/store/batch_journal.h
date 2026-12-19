#pragma once

#include "codecs/raster/icc_profiles.h"
#include "codecs/raster/tiff_encoder.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::batch {

using Json = nlohmann::json;

inline constexpr uint32_t kRbj3Magic = 0x52424a33u; // "RBJ3"
inline constexpr int kMaxJsonJobVersion = 3;
inline constexpr int kMaxPropertiesJournalVersion = 4;
inline constexpr int kCurrentProcessingVersion = 4;

enum class BatchJournalErrorKind {
    InvalidArgument,
    CorruptEntry,
    UnsupportedFuture,
    IoError,
};

struct BatchJournalError : public std::runtime_error {
    BatchJournalErrorKind kind;
    BatchJournalError(BatchJournalErrorKind k, const std::string& msg)
        : std::runtime_error(msg), kind(k) {}
};

enum class BatchSettingsMode {
    UniformFrozen = 0,
    PerTargetFrozen = 1,
};

enum class BatchRowStatus {
    Pending = 0,
    Processing = 1,
    Publishing = 2,
    NeedsConfirmation = 3,
    Succeeded = 4,
    Failed = 5,
    Cancelled = 6,
};

enum class BatchOutputFormat {
    Jpeg = 0,
    Png = 1,
    RenderedDng = 2,
    Tiff = 3,
};

enum class BatchOutputSharpening {
    Off = 0,
    Low = 1,
    Standard = 2,
    High = 3,
};

struct BatchFrozenSettings {
    int version = 1;
    int settingsVersion = 1;
    int ordinal = 0;
    Json settings = Json::object();
    std::optional<std::string> inputSha256;
    std::optional<std::string> lookPath;
    std::optional<std::string> lookSha256;
    std::string lookName;
    BatchOutputFormat outputFormat = BatchOutputFormat::Jpeg;
    std::optional<int> longEdge;
    int jpegQuality = 95;
    BatchOutputSharpening outputSharpening = BatchOutputSharpening::Off;
    TiffCompression tiffCompression = TiffCompression::Deflate;
    ExportColorSpace exportColorSpace = ExportColorSpace::sRGB;
    bool includeLocation = false;
    bool includeSerialNumbers = false;

    int effectiveJpegQuality() const noexcept {
        return outputFormat == BatchOutputFormat::Jpeg
            ? std::clamp(jpegQuality, 1, 100)
            : 95;
    }

    BatchOutputSharpening effectiveOutputSharpening() const noexcept {
        return outputFormat == BatchOutputFormat::RenderedDng
            ? BatchOutputSharpening::Off
            : outputSharpening;
    }

    void validate() const;
    static BatchFrozenSettings fromJson(const Json& j);
    Json toJson() const;
};

struct BatchRow {
    std::string id;
    std::string inputPath;
    std::string displayName;
    std::string sourceKind = "raw";
    BatchRowStatus status = BatchRowStatus::Pending;
    std::optional<std::string> error;
    std::string outputName;
    std::optional<std::string> outputUri;
    bool outputReady = false;
    bool awaitingTargetSettings = false;
    std::optional<BatchFrozenSettings> frozen;

    static BatchRow fromJson(const Json& j);
    Json toJson() const;
};

struct BatchJob {
    int version = 1;
    BatchSettingsMode settingsMode = BatchSettingsMode::UniformFrozen;
    std::string id;
    std::string generation;
    Json source = Json::object();
    BatchOutputFormat outputFormat = BatchOutputFormat::Jpeg;
    std::optional<int> longEdge;
    int jpegQuality = 95;
    BatchOutputSharpening outputSharpening = BatchOutputSharpening::Off;
    TiffCompression tiffCompression = TiffCompression::Deflate;
    ExportColorSpace exportColorSpace = ExportColorSpace::sRGB;
    bool includeLocation = false;
    bool includeSerialNumbers = false;
    int aiBackend = 2;
    std::string aiDeviceId;
    std::optional<std::string> globalError;
    std::vector<BatchRow> rows;

    int effectiveJpegQuality() const noexcept {
        return outputFormat == BatchOutputFormat::Jpeg
            ? std::clamp(jpegQuality, 1, 100)
            : 95;
    }

    BatchOutputSharpening effectiveOutputSharpening() const noexcept {
        return outputFormat == BatchOutputFormat::RenderedDng
            ? BatchOutputSharpening::Off
            : outputSharpening;
    }

    void validate() const;
    static BatchJob fromJson(const Json& j);
    Json toJson() const;
};

// Self-contained IEEE 802.3 CRC-32 (polynomial 0xEDB88320, zero zlib dependency).
uint32_t crc32Ieee(const uint8_t* data, size_t size) noexcept;
uint32_t crc32Ieee(const std::string& bytes) noexcept;

// Checks whether raw snapshot bytes (JSON or .properties) describe a recognizable
// future version (> current supported) that must NOT be quarantined.
bool isUnsupportedFutureJournal(const std::string& rawBytes, int maxJobVersion = kMaxPropertiesJournalVersion);

// "RBJ3" big-endian binary row log codec.
std::vector<uint8_t> encodeRbj3Header(const std::string& generation);
std::vector<uint8_t> encodeRbj3RowFrame(int rowIndex, const BatchRow& row);
void replayRbj3RowLog(BatchJob& job, const std::string& expectedGeneration, const std::vector<uint8_t>& logBytes);

// Recovery mapping: PROCESSING -> PENDING, PUBLISHING -> NEEDS_CONFIRMATION.
BatchRowStatus recoverRowStatus(BatchRowStatus status) noexcept;
void applyRecoveryToJob(BatchJob& job) noexcept;

// Validated hex-64 SHA-256 predicate.
bool isLowerHex64(const std::string& value) noexcept;

class BatchJournal {
public:
    explicit BatchJournal(std::filesystem::path directory);

    const std::filesystem::path& directory() const noexcept { return directory_; }
    const std::vector<std::string>& lastQuarantinedPaths() const noexcept { return lastQuarantinedPaths_; }

    bool contains(const std::string& id) const;
    std::string save(const BatchJob& job);
    void recordRow(const BatchJob& job, size_t rowIndex);
    std::optional<BatchJob> load(const std::string& id);
    std::vector<std::string> pending();
    void discard(const std::string& id);
    std::vector<std::string> quarantine(const std::string& id);

private:
    std::filesystem::path directory_;
    std::vector<std::string> lastQuarantinedPaths_;

    std::filesystem::path lockPath() const;
    std::filesystem::path snapshotPath(const std::string& id) const;
    std::filesystem::path rowLogPath(const std::string& id) const;
    std::filesystem::path jobSubdirPath(const std::string& id) const;

    std::vector<std::string> quarantineLocked(const std::string& id);
    std::optional<BatchJob> loadLocked(const std::string& id);
    void saveLocked(const BatchJob& job, const std::string& generation);
};

} // namespace sony2fuji::batch
