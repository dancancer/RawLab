#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace sony2fuji {
namespace gui_store {

enum class GuiStorePlatform {
    MacOS,
    Windows,
    Linux,
};

enum class GuiStoreStatus {
    Ok = 0,
    InvalidArgument = 2,
    IoError = 3,
    Unsupported = 4,
    OutOfMemory = 5,
    OutputIoError = 6,
    Cancelled = 7,
    AiNotReady = 8,
};

struct GuiStoreFileIdentity {
    std::string path;
    uint64_t size = 0;
    // MacOS: CFAbsoluteTime (seconds since 2001-01-01T00:00:00Z)
    double macModified = 0.0;
    uint64_t macFileNumber = 0;
    // Windows: .NET Ticks (100ns intervals since 0001-01-01T00:00:00Z)
    int64_t winModifiedTicks = 0;
    int64_t winCreatedTicks = 0;
    std::string winFileId;
};

struct GuiStoreOptions {
    std::optional<GuiStorePlatform> targetPlatform;
    std::function<int64_t()> clockMillis;
    std::function<std::string()> generateUuid;
    std::function<GuiStoreFileIdentity(const std::string&, GuiStorePlatform)> readIdentity;
};

struct GuiStoreResult {
    bool ok = false;
    GuiStoreStatus status = GuiStoreStatus::Ok;
    std::string code;
    std::string message;
    std::string resultJson;
};

std::optional<GuiStorePlatform> currentHostPlatform();

GuiStoreResult savePresetFromRequestJson(
    const std::string& requestJson,
    const GuiStoreOptions& options = {});

GuiStoreResult syncPhotoEditFromRequestJson(
    const std::string& requestJson,
    const GuiStoreOptions& options = {});

// Agents see image masks without raster.data. Completes the masks in a snapshot create request from the photo's
// current edit (sony2fuji_edits_get JSON, or empty) and returns the request to pass on. Refuses with invalid_argument
// an image mask the snapshot could not restore. Without an image mask in either, the request comes back unchanged.
GuiStoreResult completeSnapshotImageMasks(
    const std::string& requestJson,
    const std::string& currentEditJson);

// Whether an adjustment transfer field may appear in an HDR preset or photo-edit sync at the
// given hdr_processing_version: the per-version table the two functions above validate against.
// Input-type rules (fields that only apply to RAW sources) are not part of this table.
bool isHdrTransferFieldSupported(const std::string& field, int hdrProcessingVersion);

} // namespace gui_store
} // namespace sony2fuji
