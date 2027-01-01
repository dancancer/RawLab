#pragma once

#include "bsh_cli_report.h"
#include "sony2fuji/edit_recipe.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include "nlohmann/json.hpp"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <streambuf>
#include <string>
#include <vector>

namespace sony2fuji {
namespace cli_detail {

using Json = nlohmann::json;

template <class T>
T hdrInitial() {
    T value{};
    value.version = 1;
    value.struct_size = sizeof(value);
    return value;
}

struct HDRPair {
    sony2fuji_hdr_image_pair_v1 value = hdrInitial<sony2fuji_hdr_image_pair_v1>();
    ~HDRPair() { sony2fuji_hdr_release_pair(&value); }
};

struct OwnedFfiBuffer {
    sony2fuji_buffer value{};
    OwnedFfiBuffer() = default;
    OwnedFfiBuffer(const OwnedFfiBuffer&) = delete;
    OwnedFfiBuffer& operator=(const OwnedFfiBuffer&) = delete;
    OwnedFfiBuffer(OwnedFfiBuffer&& other) noexcept : value(other.value) {
        other.value = {};
    }
    OwnedFfiBuffer& operator=(OwnedFfiBuffer&& other) noexcept {
        if (this != &other) {
            sony2fuji_release_buffer(&value);
            value = other.value;
            other.value = {};
        }
        return *this;
    }
    ~OwnedFfiBuffer() { sony2fuji_release_buffer(&value); }
};

struct HDRCommandResult {
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    sony2fuji_hdr_diagnostic_v1 diagnostic = hdrInitial<sony2fuji_hdr_diagnostic_v1>();
    float sourceHeadroom = 0.0f;
    float editedHeadroom = 0.0f;
    OwnedFfiBuffer sdrRgba16{};
    std::string error;
};

struct WorkerSessionState {
    sony2fuji_session* session = nullptr;
    bool hasLensDatabase = false;
    std::string lensDatabase;
    bool hasGpuOverride = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    bool aiDenoiseActive = false;

    WorkerSessionState() = default;
    WorkerSessionState(const WorkerSessionState&) = delete;
    WorkerSessionState& operator=(const WorkerSessionState&) = delete;
    ~WorkerSessionState() { reset(); }

    void reset() noexcept;
    sony2fuji_status disableAiIfNeeded();
    sony2fuji_status ensureSession(
        const std::string& requestedLensDb,
        bool requestedHasGpu,
        sony2fuji_gpu_mode requestedGpuMode
    );
};

class DiagnosticsToStderr {
public:
    DiagnosticsToStderr() : previous_(std::cout.rdbuf(std::cerr.rdbuf())) {}
    ~DiagnosticsToStderr() { std::cout.rdbuf(previous_); }
private:
    std::streambuf* previous_;
};

struct AgentCommandOptions {
    bool jsonOutput = false;
    bool capabilities = false;
    bool printRecipe = false;
    bool printTransfer = false;
    bool info = false;
    bool preview = false;
    bool analyze = false;
    bool autoAdjust = false;
    bool savePreset = false;
    bool syncPhotoEdit = false;
    bool takeover = false;
    bool snapshotsList = false;
    bool snapshotsCreate = false;
    bool snapshotsGet = false;
    bool snapshotsRename = false;
    bool snapshotsDelete = false;
    bool xmpOverwrite = false;

    bool isImportXmp = false;
    bool isProbeInputProfile = false;
    bool isListDngProfiles = false;
    bool isSnapshotCommand = false;

    bool seenEdge = false;
    bool seenGpu = false;
    bool seenSourceNote = false;
    bool seenSourceTs = false;
    bool seenAutoSnap = false;
    bool seenAiDenoise = false;
    bool seenAiStrength = false;
    bool aiDenoiseEnabled = false;
    std::string aiDenoiseMode;
    double aiStrength = 1.0;
    std::string aiModelDir;
    std::string aiCacheDir;

    bool hasAnyAiFlag() const noexcept {
        return seenAiDenoise || seenAiStrength || !aiModelDir.empty() || !aiCacheDir.empty();
    }

    std::string recipeFile;
    std::string inputFile;
    std::string infoFile;
    std::string autoAdjustFile;
    std::string autoAdjustScene;
    std::string previewFile;
    std::string lensDatabase;
    std::string requestFile;
    std::string importXmpFile;
    std::string outputLookFile;
    std::string xmpName;
    std::string xmpDataDir;
    std::string probeInputProfileFile;
    std::string listDngProfilesFile;
    std::string takeoverWindowId;
    std::string takeoverMethod;
    std::string takeoverIpcDir;
    std::string cliSourceKind;
    std::string cliSourceNote;
    std::string cliSnapshotSessionId;
    std::string cliSnapshotName;
    std::optional<int64_t> cliSourceTimestampMs;
    std::optional<bool> cliAutoSnapshot;
    std::vector<std::string> rawSamples;
    bool agentScopes = false;
    uint32_t previewEdge = 1280;
    bool hasGpuOverride = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;

    std::string command = "export";
};

const char* statusCode(sony2fuji_status status);
const char* formatName(sony2fuji_output_format format);
inline std::string sessionErrorDetail(const sony2fuji_session* session) {
    if (!session) return {};
    if (const char* x3f = sony2fuji_session_x3f_error(session); x3f && *x3f) return x3f;
    if (const char* proc = sony2fuji_session_get_processing_error(session); proc && *proc) return proc;
    return {};
}
inline constexpr const char* kUnsupportedDisplayImageError =
    "Unsupported display image format (expected opaque 8-bit JPEG, PNG, TIFF, HEIF, or 16-bit RGB PNG/TIFF)";
Json envelope(const std::string& command, const Json& result, const Json& error = nullptr);
std::string machineJson(const Json& value);
int failCommand(
    const AgentCommandOptions& opts,
    const std::string& code,
    const std::string& message,
    const Json& status = nullptr
);
bool parseStrictJsonObjectCli(const std::string& rawBytes, Json& outJson, std::string& outError);
bool rasterPath(const std::string& path);
bool rawPath(const std::string& path);
bool hdrAvailable();
bool hdrCandidatePath(const std::string& path);
void sniffImageSignature(const std::string& absolute, bool& rasterCandidate, bool& hdrCandidate);
sony2fuji_status acquireCliSession(
    WorkerSessionState* workerSession,
    const std::string& requiredLensDb,
    bool hasGpuOverride,
    sony2fuji_gpu_mode gpuMode,
    std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)>& ownedSession,
    sony2fuji_session*& sessionPtr
);
HDRCommandResult renderHDR(
    const EditRecipe& recipe,
    bool preview,
    bool analyze,
    const std::string& lensDatabase,
    WorkerSessionState* workerSession,
    bool hasGpuOverride,
    sony2fuji_gpu_mode gpuMode
);

std::string hdrMemoryErrorDetail(const sony2fuji_hdr_diagnostic_v1& diagnostic);
bool exportProRawHdr(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    HDRCommandResult& result
);
void fallbackRasterStreamHdr(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    HDRPair& source,
    const uint8_t* sha256,
    HDRCommandResult& result
);
bool decodeHdrSource(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    bool directExport,
    bool cameraRAW,
    bool rasterDirectHdr,
    HDRPair& source,
    HDRCommandResult& result
);
void exportHdrDirect(
    sony2fuji_session* sessionPtr,
    const EditRecipe& recipe,
    const sony2fuji_hdr_render_options_v1& execOptions,
    const std::string& editState,
    bool cameraRAW,
    bool rasterDirectHdr,
    const uint8_t* sourceSha256,
    HDRPair& source,
    HDRCommandResult& result
);
void exportRenderedHdrPair(
    const EditRecipe& recipe,
    bool preview,
    bool cameraRAW,
    const uint8_t* sourceSha256,
    HDRPair& edited,
    HDRCommandResult& result
);

int handleCapabilitiesCommand(const AgentCommandOptions& opts);
int handleProbeInputProfileCommand(const AgentCommandOptions& opts);
int handleListDngProfilesCommand(const AgentCommandOptions& opts);
void detectRasterOrHdrCandidate(
    const std::string& absolute,
    bool& knownRaster,
    bool& rasterCandidate,
    bool& hdrCandidate
);
int handleInfoCommand(const AgentCommandOptions& opts);
Json runBshDiagnosticsOnRgba16(
    const sony2fuji_buffer& buf,
    const std::vector<BshSampleQueryItem>& sampleQueries
);
Json runAgentScopesOnRgba16(const sony2fuji_buffer& buf, const std::vector<BshSampleQueryItem>& sampleQueries);
int prepareRenderRecipe(
    const AgentCommandOptions& opts,
    EditRecipe& recipe,
    std::filesystem::path& recipeDiskPath,
    bool& outHandledEarly
);

struct AiRenderOutcome {
    std::string errorCode;
    std::string errorMessage;
    sony2fuji_status status = SONY2FUJI_STATUS_OK;
    std::string backend;
};

bool prepareCliAiDenoise(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    sony2fuji_session* sessionPtr,
    WorkerSessionState* workerSession,
    const std::string& canonicalJson,
    AiRenderOutcome& outOutcome
);
void classifyPostRenderAiError(
    const AgentCommandOptions& opts,
    sony2fuji_session* sessionPtr,
    sony2fuji_status status,
    AiRenderOutcome& outOutcome
);
Json buildCaptureSharpeningResult(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    const sony2fuji_session* sessionPtr
);

int handleImportXmpCommand(const AgentCommandOptions& opts);
int handleTakeoverCommand(const AgentCommandOptions& opts);
int handleStoreCommand(const AgentCommandOptions& opts);
int handleAutoAdjustCommand(const AgentCommandOptions& opts, WorkerSessionState* workerSession);
sony2fuji_status executeSdrRender(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    WorkerSessionState* workerSession,
    OwnedFfiBuffer& sdrDiagRgba16,
    Json& lensResult,
    Json& captureSharpeningResult,
    AiRenderOutcome& aiOutcome,
    std::string& sourceError
);
bool readPngSize(const std::string& path, uint32_t& width, uint32_t& height);
int handleRenderOrRecipeCommand(const AgentCommandOptions& opts, WorkerSessionState* workerSession);

}
}
