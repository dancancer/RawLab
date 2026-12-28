#include "agent_commands.h"
#include "agent_commands_internal.h"
#include "sony2fuji/worker_session.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace sony2fuji {
namespace cli_detail {

const char* statusCode(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_OK: return "ok";
        case SONY2FUJI_STATUS_INVALID_ARGUMENT: return "invalid_argument";
        case SONY2FUJI_STATUS_UNSUPPORTED: return "unsupported";
        case SONY2FUJI_STATUS_IO_ERROR: return "io_error";
        case SONY2FUJI_STATUS_PROCESSING_ERROR: return "processing_error";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "out_of_memory";
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR: return "output_io_error";
        case SONY2FUJI_STATUS_CANCELLED: return "cancelled";
        case SONY2FUJI_STATUS_AI_NOT_READY: return "ai_not_ready";
        case SONY2FUJI_STATUS_LICENSE_REQUIRED: return "license_required";
    }
    return "processing_error";
}

const char* formatName(sony2fuji_output_format format) {
    switch (format) {
        case SONY2FUJI_OUTPUT_PNG: return "png";
        case SONY2FUJI_OUTPUT_DNG: return "dng";
        case SONY2FUJI_OUTPUT_TIFF: return "tiff";
        default: return "jpeg";
    }
}

Json envelope(const std::string& command, const Json& result, const Json& error) {
    return {{"protocol_version", 1}, {"command", command}, {"ok", error.is_null()},
            {"result", result}, {"error", error}};
}

std::string machineJson(const Json& value) {
    return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

int failCommand(
    const AgentCommandOptions& opts,
    const std::string& code,
    const std::string& message,
    const Json& status
) {
    if (opts.jsonOutput || opts.capabilities || opts.info)
        std::cout << machineJson(envelope(opts.command, nullptr, {{"code", code}, {"message", message}, {"status", status}})) << '\n';
    else std::cerr << message << '\n';
    if (opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand || opts.isImportXmp) {
        if (status.is_number_integer()) {
            const int codeVal = status.get<int>();
            if (codeVal >= 1 && codeVal <= 9) return codeVal;
        }
        if (code == "invalid_argument") return 2;
        if (code == "io_error") return 3;
        if (code == "unsupported") return 4;
        if (code == "out_of_memory") return 5;
        if (code == "output_io_error") return 6;
        if (code == "cancelled") return 7;
        if (code == "ai_not_ready") return 8;
        if (code == "license_required") return 9;
    }
    return 1;
}

bool parseStrictJsonObjectCli(const std::string& rawBytes, Json& outJson, std::string& outError) {
    if (rawBytes.find('\0') != std::string::npos) {
        outError = "Snapshot request must not contain NUL bytes";
        return false;
    }
    struct StrictJsonSax final : public Json::json_sax_t {
        struct Frame {
            bool isObject = false;
            std::unordered_set<std::string> keys;
        };
        std::vector<Frame> stack;
        std::string errorMessage;

        bool null() override { return true; }
        bool boolean(bool) override { return true; }
        bool number_integer(number_integer_t) override { return true; }
        bool number_unsigned(number_unsigned_t) override { return true; }
        bool number_float(number_float_t val, const string_t&) override {
            if (!std::isfinite(val)) {
                errorMessage = "Snapshot request contains non-finite numbers";
                return false;
            }
            return true;
        }
        bool string(string_t&) override { return true; }
        bool binary(binary_t&) override { return true; }
        bool start_object(std::size_t) override {
            stack.push_back(Frame{true, {}});
            return true;
        }
        bool key(string_t& val) override {
            if (stack.empty() || !stack.back().isObject) {
                errorMessage = "Malformed JSON object key";
                return false;
            }
            if (!stack.back().keys.insert(val).second) {
                errorMessage = "Duplicate JSON keys are forbidden";
                return false;
            }
            return true;
        }
        bool end_object() override {
            if (!stack.empty()) stack.pop_back();
            return true;
        }
        bool start_array(std::size_t) override {
            stack.push_back(Frame{false, {}});
            return true;
        }
        bool end_array() override {
            if (!stack.empty()) stack.pop_back();
            return true;
        }
        bool parse_error(std::size_t, const std::string&, const Json::exception& ex) override {
            if (errorMessage.empty()) {
                errorMessage = ex.what();
            }
            return false;
        }
    };

    StrictJsonSax sax;
    if (!Json::sax_parse(rawBytes, &sax)) {
        outError = sax.errorMessage.empty() ? "Snapshot request must be valid JSON" : sax.errorMessage;
        return false;
    }
    Json parsed = Json::parse(rawBytes, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        outError = "Snapshot request must be a JSON object";
        return false;
    }
    outJson = std::move(parsed);
    return true;
}

bool rasterPath(const std::string& path) {
    auto extension = std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    return extension == ".jpg" || extension == ".jpeg" || extension == ".png" || extension == ".tif" ||
        extension == ".tiff" || extension == ".heif" || extension == ".heic" || extension == ".hif";
}

bool rawPath(const std::string& path) {
    auto extension = std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    static const char* extensions[] = {".arw", ".arq", ".dng", ".nef", ".nrw", ".cr2", ".cr3", ".crw", ".raf",
        ".rw2", ".rwl", ".orf", ".pef", ".srw", ".raw", ".3fr", ".fff", ".iiq", ".mos", ".srf", ".sr2",
        ".mrw", ".kdc", ".dcr", ".erf", ".x3f"};
    for (const auto* candidate : extensions)
        if (extension == candidate) return true;
    return false;
}

bool hdrAvailable() {
#if defined(__APPLE__)
    if (__builtin_available(macOS 15.0, iOS 18.0, *)) return true;
#else
    return true;
#endif
    return false;
}

bool hdrCandidatePath(const std::string& path) {
    auto extension = std::filesystem::u8path(path).extension().u8string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });
    return extension == ".jpg" || extension == ".jpeg" || extension == ".heif" || extension == ".heic" || extension == ".hif";
}

void sniffImageSignature(const std::string& absolute, bool& rasterCandidate, bool& hdrCandidate) {
    std::ifstream file(std::filesystem::u8path(absolute), std::ios::binary);
    char signature[12]{};
    file.read(signature, sizeof(signature));
    const auto length = file.gcount();
    const bool jpeg = length >= 2 && static_cast<unsigned char>(signature[0]) == 0xff && static_cast<unsigned char>(signature[1]) == 0xd8;
    const bool heif = length >= 12 && std::string(signature + 4, 4) == "ftyp" &&
        (std::string(signature + 8, 4) == "heic" || std::string(signature + 8, 4) == "heix" ||
         std::string(signature + 8, 4) == "hevc" || std::string(signature + 8, 4) == "hevx" ||
         std::string(signature + 8, 4) == "mif1" || std::string(signature + 8, 4) == "msf1" ||
         std::string(signature + 8, 4) == "heif");
    const bool png = length >= 8 && std::string(signature, 8) == std::string("\x89PNG\r\n\x1a\n", 8);
    const bool tiff = length >= 4 &&
        ((signature[0] == 'I' && signature[1] == 'I' && (signature[2] == 42 || signature[2] == 43) && signature[3] == 0) ||
         (signature[0] == 'M' && signature[1] == 'M' && signature[2] == 0 && (signature[3] == 42 || signature[3] == 43)));
    hdrCandidate = jpeg || heif;
    rasterCandidate = hdrCandidate || png || tiff;
}

void WorkerSessionState::reset() noexcept {
    if (session) {
        sony2fuji_session_destroy(session);
        session = nullptr;
    }
    hasLensDatabase = false;
    lensDatabase.clear();
    hasGpuOverride = false;
    gpuMode = SONY2FUJI_GPU_AUTO;
    aiDenoiseActive = false;
}

sony2fuji_status WorkerSessionState::disableAiIfNeeded() {
    if (!session || !aiDenoiseActive) return SONY2FUJI_STATUS_OK;
    sony2fuji_ai_denoise_config cfg{};
    cfg.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.enabled = 0;
    cfg.backend = SONY2FUJI_AI_AUTO;
    cfg.model_directory = "";
    cfg.cache_directory = "";
    const auto status = sony2fuji_session_set_ai_denoise(session, &cfg);
    if (status == SONY2FUJI_STATUS_OK) aiDenoiseActive = false;
    return status;
}

sony2fuji_status WorkerSessionState::ensureSession(
    const std::string& requestedLensDb,
    bool requestedHasGpu,
    sony2fuji_gpu_mode requestedGpuMode
) {
    if (session && ((hasLensDatabase && requestedLensDb.empty()) || (hasGpuOverride && !requestedHasGpu))) {
        reset();
    }
    if (!session) {
        const auto status = sony2fuji_session_create(&session);
        if (status != SONY2FUJI_STATUS_OK) {
            session = nullptr;
            return status;
        }
        workerSessionRetainCachesAcrossExactRender(session, true);
    }
    if (requestedHasGpu && (!hasGpuOverride || gpuMode != requestedGpuMode)) {
        sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cfg), requestedGpuMode};
        const auto status = sony2fuji_session_set_gpu_config(session, &cfg);
        if (status != SONY2FUJI_STATUS_OK) return status;
        hasGpuOverride = true;
        gpuMode = requestedGpuMode;
    }
    if (!requestedLensDb.empty() && (!hasLensDatabase || lensDatabase != requestedLensDb)) {
        const auto status = sony2fuji_session_set_lens_database(session, requestedLensDb.c_str());
        if (status != SONY2FUJI_STATUS_OK) return status;
        hasLensDatabase = true;
        lensDatabase = requestedLensDb;
    }
    return SONY2FUJI_STATUS_OK;
}

sony2fuji_status acquireCliSession(
    WorkerSessionState* workerSession,
    const std::string& requiredLensDb,
    bool hasGpuOverride,
    sony2fuji_gpu_mode gpuMode,
    std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)>& ownedSession,
    sony2fuji_session*& sessionPtr
) {
    if (workerSession) {
        const auto st = workerSession->ensureSession(requiredLensDb, hasGpuOverride, gpuMode);
        sessionPtr = workerSession->session;
        return st;
    }
    sony2fuji_session* pointer = nullptr;
    sony2fuji_status st = sony2fuji_session_create(&pointer);
    ownedSession.reset(pointer);
    sessionPtr = ownedSession.get();
    if (st == SONY2FUJI_STATUS_OK && hasGpuOverride) {
        sony2fuji_gpu_config cfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cfg), gpuMode};
        st = sony2fuji_session_set_gpu_config(sessionPtr, &cfg);
    }
    if (st == SONY2FUJI_STATUS_OK && !requiredLensDb.empty()) {
        st = sony2fuji_session_set_lens_database(sessionPtr, requiredLensDb.c_str());
    }
    return st;
}

HDRCommandResult renderHDR(
    const EditRecipe& recipe,
    bool preview,
    bool analyze,
    const std::string& lensDatabase,
    WorkerSessionState* workerSession,
    bool hasGpuOverride,
    sony2fuji_gpu_mode gpuMode
) {
    HDRCommandResult result;
    HDRPair source, edited;
    const auto& settings = *recipe.hdr;
    std::unique_ptr<sony2fuji_session, decltype(&sony2fuji_session_destroy)> ownedSession(nullptr, sony2fuji_session_destroy);
    sony2fuji_session* sessionPtr = nullptr;
    const std::string requiredLensDb = (settings.inputType == "raw") ? lensDatabase : std::string();
    result.status = acquireCliSession(workerSession, requiredLensDb, hasGpuOverride, gpuMode, ownedSession, sessionPtr);
    if (result.status == SONY2FUJI_STATUS_OK && workerSession) {
        result.status = workerSession->disableAiIfNeeded();
    }
    if (result.status != SONY2FUJI_STATUS_OK) return result;
    EditRecipe stateSource = recipe;
    if (stateSource.outputPath.empty()) stateSource.outputPath = "unused-analyze.png";
    if (stateSource.schemaVersion < 14) stateSource.hdr->hdrOutput = true;
    std::string editState;
    try {
        editState = serializeEditRecipe(stateSource);
    } catch (const std::invalid_argument& error) {
        result.status = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        result.error = error.what();
        return result;
    }
    auto execOptions = hdrInitial<sony2fuji_hdr_render_options_v1>();
    execOptions.intent = SONY2FUJI_INTENT_FINAL;
    execOptions.long_edge = recipe.outputLongEdge;
    if (settings.inputType == "proraw" && settings.hdrOutput && !preview && !analyze) {
        exportProRawHdr(sessionPtr, recipe, execOptions, editState, result);
        return result;
    }
    const bool directExport = !preview && !analyze;
    const bool cameraRAW = settings.inputType == "raw";
    const bool rasterDirectHdr = directExport && settings.hdrOutput && !cameraRAW && settings.inputType != "proraw";
    if (!decodeHdrSource(sessionPtr, recipe, execOptions, editState, directExport, cameraRAW, rasterDirectHdr, source, result)) {
        return result;
    }
    uint8_t sourceSha256[32]{};
    std::copy_n(source.value.source_sha256, 32, sourceSha256);
    if (directExport) {
        exportHdrDirect(sessionPtr, recipe, execOptions, editState, cameraRAW, rasterDirectHdr, sourceSha256, source, result);
        return result;
    }
    result.status = sony2fuji_hdr_render_json(
        sessionPtr, &source.value, &execOptions, editState.c_str(), &edited.value, &result.diagnostic);
    if (result.status != SONY2FUJI_STATUS_OK) {
        result.error = hdrMemoryErrorDetail(result.diagnostic);
        return result;
    }
    sony2fuji_hdr_release_pair(&source.value);
    result.sourceHeadroom = edited.value.source_headroom;
    result.editedHeadroom = edited.value.hdr.content_headroom;
    if (analyze) {
        result.status = sony2fuji_hdr_encode_rgba16(&edited.value.sdr, &result.sdrRgba16.value);
        if (result.status != SONY2FUJI_STATUS_OK) return result;
    }
    if (analyze && !preview) return result;
    exportRenderedHdrPair(recipe, preview, cameraRAW, sourceSha256, edited, result);
    return result;
}

namespace {

void prescanAgentCommandOptions(int argc, char* argv[], AgentCommandOptions& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        opts.jsonOutput |= arg == "--json";
        opts.capabilities |= arg == "--capabilities";
        opts.printRecipe |= arg == "--print-recipe";
        opts.printTransfer |= arg == "--print-transfer";
        opts.info |= arg == "--info";
        opts.preview |= arg == "--preview";
        opts.analyze |= arg == "--analyze";
        opts.autoAdjust |= arg == "--auto-adjust";
        opts.savePreset |= arg == "--save-preset";
        opts.syncPhotoEdit |= arg == "--sync-photo-edit";
        opts.takeover |= arg == "--takeover";
        opts.snapshotsList |= arg == "--snapshots-list";
        opts.snapshotsCreate |= arg == "--snapshots-create";
        opts.snapshotsGet |= arg == "--snapshots-get";
        opts.snapshotsRename |= arg == "--snapshots-rename";
        opts.snapshotsDelete |= arg == "--snapshots-delete";
        opts.xmpOverwrite |= arg == "--overwrite";
        if (arg == "--import-xmp" && opts.importXmpFile.empty() && i + 1 < argc) opts.importXmpFile = argv[++i];
        if (arg == "--probe-input-profile" && opts.probeInputProfileFile.empty() && i + 1 < argc) opts.probeInputProfileFile = argv[++i];
        if (arg == "--list-dng-profiles" && opts.listDngProfilesFile.empty() && i + 1 < argc) opts.listDngProfilesFile = argv[++i];
    }
    auto hasFlag = [&](std::string_view flag) {
        for (int i = 1; i < argc; ++i) if (std::string_view(argv[i]) == flag) return true;
        return false;
    };
    opts.isImportXmp = !opts.importXmpFile.empty() || hasFlag("--import-xmp");
    opts.isProbeInputProfile = !opts.probeInputProfileFile.empty() || hasFlag("--probe-input-profile");
    opts.isListDngProfiles = !opts.listDngProfilesFile.empty() || hasFlag("--list-dng-profiles");
    opts.importXmpFile.clear();
    opts.probeInputProfileFile.clear();
    opts.listDngProfilesFile.clear();
    opts.isSnapshotCommand = opts.snapshotsList || opts.snapshotsCreate ||
        opts.snapshotsGet || opts.snapshotsRename || opts.snapshotsDelete;
    opts.command = opts.capabilities ? "capabilities"
        : opts.isImportXmp ? "import_xmp"
        : opts.isProbeInputProfile ? "probe_input_profile"
        : opts.isListDngProfiles ? "list_dng_profiles"
        : opts.takeover ? "takeover"
        : opts.info ? "info"
        : opts.printRecipe ? "validate_recipe"
        : opts.printTransfer ? "print_transfer"
        : opts.savePreset ? "save_preset"
        : opts.syncPhotoEdit ? "sync_photo_edit"
        : opts.snapshotsList ? "snapshots_list"
        : opts.snapshotsCreate ? "snapshots_create"
        : opts.snapshotsGet ? "snapshots_get"
        : opts.snapshotsRename ? "snapshots_rename"
        : opts.snapshotsDelete ? "snapshots_delete"
        : opts.autoAdjust ? "auto_adjust"
        : opts.preview ? "preview"
        : opts.analyze ? "analyze"
        : "export";
}

struct SeenBoolFlags {
    bool json = false, capabilities = false, print = false, printTransfer = false;
    bool analyze = false, savePreset = false, syncPhotoEdit = false, takeover = false;
    bool snapshotsList = false, snapshotsCreate = false, snapshotsGet = false;
    bool snapshotsRename = false, snapshotsDelete = false, overwrite = false;
};

bool tryConsumeBoolFlag(const std::string& arg, AgentCommandOptions& opts, SeenBoolFlags& seen) {
    auto take = [&](const char* flag, bool& slot) {
        if (arg != flag || slot) return false;
        slot = true;
        return true;
    };
    if (take("--json", seen.json) || take("--capabilities", seen.capabilities) ||
        take("--print-recipe", seen.print) || take("--print-transfer", seen.printTransfer) ||
        take("--analyze", seen.analyze) || take("--agent-scopes", opts.agentScopes) || take("--save-preset", seen.savePreset) ||
        take("--sync-photo-edit", seen.syncPhotoEdit) || take("--takeover", seen.takeover) ||
        take("--snapshots-list", seen.snapshotsList) || take("--snapshots-create", seen.snapshotsCreate) ||
        take("--snapshots-get", seen.snapshotsGet) || take("--snapshots-rename", seen.snapshotsRename) ||
        take("--snapshots-delete", seen.snapshotsDelete) || take("--overwrite", seen.overwrite)) {
        return true;
    }
    if (arg == "--auto-snapshot" && !opts.seenAutoSnap) { opts.seenAutoSnap = true; opts.cliAutoSnapshot = true; return true; }
    if (arg == "--no-auto-snapshot" && !opts.seenAutoSnap) { opts.seenAutoSnap = true; opts.cliAutoSnapshot = false; return true; }
    return false;
}

bool tryConsumeStringOption(int argc, char* argv[], int& i, const std::string& arg, AgentCommandOptions& opts) {
    auto takeStr = [&](const char* flag, std::string& dst) {
        if (arg == flag && dst.empty() && i + 1 < argc && argv[i + 1][0] != '-') {
            dst = argv[++i];
            return true;
        }
        return false;
    };
    if (takeStr("--window-id", opts.takeoverWindowId) || takeStr("--method", opts.takeoverMethod) ||
        takeStr("--ipc-dir", opts.takeoverIpcDir) || takeStr("--source-kind", opts.cliSourceKind) ||
        takeStr("--snapshot-session-id", opts.cliSnapshotSessionId) || takeStr("--snapshot-name", opts.cliSnapshotName) ||
        takeStr("--import-xmp", opts.importXmpFile) || takeStr("--probe-input-profile", opts.probeInputProfileFile) ||
        takeStr("--list-dng-profiles", opts.listDngProfilesFile) || takeStr("--output-look", opts.outputLookFile) ||
        takeStr("--name", opts.xmpName) || takeStr("--data-dir", opts.xmpDataDir) ||
        takeStr("--request", opts.requestFile) || takeStr("--recipe", opts.recipeFile) ||
        takeStr("--input", opts.inputFile) || takeStr("--info", opts.infoFile) ||
        takeStr("--auto-adjust", opts.autoAdjustFile) || takeStr("--scene", opts.autoAdjustScene) ||
        takeStr("--preview", opts.previewFile) || takeStr("--lens-database", opts.lensDatabase)) {
        return true;
    }
    if (arg == "--source-note" && !opts.seenSourceNote && i + 1 < argc && argv[i + 1][0] != '-') {
        opts.seenSourceNote = true;
        opts.cliSourceNote = argv[++i];
        return true;
    }
    if (arg == "--sample" && i + 1 < argc) {
        opts.rawSamples.emplace_back(argv[++i]);
        return true;
    }
    return false;
}

int parseAgentArgs(int argc, char* argv[], AgentCommandOptions& opts) {
    SeenBoolFlags seen;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (tryConsumeBoolFlag(arg, opts, seen) || tryConsumeStringOption(argc, argv, i, arg, opts)) continue;
        if (arg == "--source-timestamp-ms" && !opts.seenSourceTs && i + 1 < argc) {
            const std::string val = argv[++i];
            int64_t parsedTs = 0;
            const auto res = std::from_chars(val.data(), val.data() + val.size(), parsedTs);
            if (res.ec != std::errc() || res.ptr != val.data() + val.size() || parsedTs < 0)
                return failCommand(opts, "invalid_argument", "--source-timestamp-ms must be a non-negative integer", 2);
            opts.seenSourceTs = true;
            opts.cliSourceTimestampMs = parsedTs;
        } else if (arg == "--gpu" && !opts.seenGpu && i + 1 < argc) {
            const std::string mode = argv[++i];
            if (mode == "off") opts.gpuMode = SONY2FUJI_GPU_OFF;
            else if (mode == "auto") opts.gpuMode = SONY2FUJI_GPU_AUTO;
            else if (mode == "force") opts.gpuMode = SONY2FUJI_GPU_FORCE;
            else return failCommand(opts, "invalid_argument", "--gpu must be one of: off, auto, force", 2);
            opts.seenGpu = true;
            opts.hasGpuOverride = true;
        } else if (arg == "--ai-denoise" && !opts.seenAiDenoise && i + 1 < argc) {
            const std::string mode = argv[++i];
            if (mode != "quality" && mode != "fast") {
                return failCommand(opts, "invalid_argument", "--ai-denoise must be one of: quality, fast", 2);
            }
            opts.seenAiDenoise = true;
            opts.aiDenoiseEnabled = true;
            opts.aiDenoiseMode = mode;
        } else if (arg == "--ai-strength" && !opts.seenAiStrength && i + 1 < argc) {
            const std::string val = argv[++i];
            char* endPtr = nullptr;
            const double parsed = std::strtod(val.c_str(), &endPtr);
            if (val.empty() || !endPtr || endPtr != val.c_str() + val.size() ||
                !std::isfinite(parsed) || parsed < 0.0 || parsed > 1.0) {
                return failCommand(opts, "invalid_argument", "--ai-strength must be a finite number in [0, 1]", 2);
            }
            opts.seenAiStrength = true;
            opts.aiStrength = parsed;
        } else if ((arg == "--ai-model-dir" || arg == "--ai-cache-dir") && i + 1 < argc) {
            std::string& dst = (arg == "--ai-model-dir") ? opts.aiModelDir : opts.aiCacheDir;
            const std::string val = argv[++i];
            if (!dst.empty()) {
                return failCommand(opts, "invalid_argument", "Duplicate argument: " + arg, 2);
            }
            if (val.empty() || val[0] == '-') {
                return failCommand(opts, "invalid_argument", arg + " value must not be empty", 2);
            }
            dst = val;
        } else if (arg == "--long-edge" && !opts.seenEdge && i + 1 < argc) {
            const std::string value = argv[++i];
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), opts.previewEdge);
            if (parsed.ec != std::errc() || parsed.ptr != value.data() + value.size() || opts.previewEdge == 0)
                return failCommand(opts, "invalid_argument", "--long-edge must be a positive uint32 integer", 2);
            opts.seenEdge = true;
        } else {
            return failCommand(opts, "invalid_argument", "Unexpected, duplicate or incomplete argument: " + arg, 2);
        }
    }
    if (!opts.takeover && (!opts.takeoverWindowId.empty() || !opts.takeoverMethod.empty() || !opts.takeoverIpcDir.empty())) {
        return failCommand(opts, "invalid_argument", "--window-id, --method, and --ipc-dir require --takeover", 2);
    }
    if (!opts.syncPhotoEdit && !opts.takeover &&
        (!opts.cliSourceKind.empty() || opts.seenSourceNote || opts.seenSourceTs || opts.seenAutoSnap ||
         !opts.cliSnapshotSessionId.empty() || !opts.cliSnapshotName.empty())) {
        return failCommand(opts, "invalid_argument", "Provenance and auto-snapshot flags require --sync-photo-edit or --takeover", 2);
    }
    if (!opts.aiDenoiseEnabled && (opts.seenAiStrength || !opts.aiModelDir.empty() || !opts.aiCacheDir.empty())) {
        return failCommand(opts, "invalid_argument",
            "--ai-strength, --ai-model-dir, and --ai-cache-dir require --ai-denoise", 2);
    }
    return 0;
}

int runAgentCommand(int argc, char* argv[], WorkerSessionState* workerSession) {
    AgentCommandOptions opts;
    prescanAgentCommandOptions(argc, argv, opts);
    try {
        if (const int rc = parseAgentArgs(argc, argv, opts); rc != 0) return rc;
        if (opts.agentScopes && (!opts.analyze || opts.preview || opts.autoAdjust))
            return failCommand(opts, "invalid_argument", "--agent-scopes requires --analyze without --preview");
        const bool otherCommand = opts.capabilities || opts.info || opts.isProbeInputProfile || opts.isListDngProfiles ||
            opts.isImportXmp || opts.takeover || opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand;
        if (otherCommand && opts.hasAnyAiFlag())
            return failCommand(opts, "invalid_argument", "--ai-denoise cannot be combined with this command", 2);
        if (otherCommand && (opts.autoAdjust || !opts.autoAdjustScene.empty()))
            return failCommand(opts, "invalid_argument", "--auto-adjust and --scene cannot be combined with another command");
        if (opts.capabilities) return handleCapabilitiesCommand(opts);
        if (opts.isProbeInputProfile) return handleProbeInputProfileCommand(opts);
        if (opts.isListDngProfiles) return handleListDngProfilesCommand(opts);
        if (opts.isImportXmp) return handleImportXmpCommand(opts);
        if (opts.takeover) return handleTakeoverCommand(opts);
        if (opts.savePreset || opts.syncPhotoEdit || opts.isSnapshotCommand) return handleStoreCommand(opts);
        if (!opts.requestFile.empty())
            return failCommand(opts, "invalid_argument", "--request requires --save-preset, --sync-photo-edit, or a --snapshots-* command");
        if (opts.info) return handleInfoCommand(opts);
        if (opts.autoAdjust) return handleAutoAdjustCommand(opts, workerSession);
        if (!opts.autoAdjustScene.empty())
            return failCommand(opts, "invalid_argument", "--scene requires --auto-adjust <image>");
        return handleRenderOrRecipeCommand(opts, workerSession);
    } catch (const std::bad_alloc&) {
        return failCommand(opts, "out_of_memory", "Not enough memory; try a smaller output size", SONY2FUJI_STATUS_OUT_OF_MEMORY);
    } catch (const std::filesystem::filesystem_error& exception) {
        return failCommand(opts, "io_error", exception.what(), SONY2FUJI_STATUS_IO_ERROR);
    } catch (const std::exception& exception) {
        return failCommand(opts, "processing_error", exception.what(), SONY2FUJI_STATUS_PROCESSING_ERROR);
    }
}

int runWorkerLoop(int argc, char* argv[]) {
    if (argc != 2 || std::string(argv[1]) != "--worker") {
        std::cout << machineJson(envelope("worker", nullptr, {
            {"code", "invalid_argument"},
            {"message", "--worker cannot be combined with other CLI arguments"},
            {"status", SONY2FUJI_STATUS_INVALID_ARGUMENT}
        })) << '\n' << std::flush;
        return 1;
    }
    WorkerSessionState workerSession;
    std::streambuf* const originalStdout = std::cout.rdbuf();
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (std::all_of(line.begin(), line.end(), [](unsigned char c) { return std::isspace(c) != 0; })) {
            continue;
        }
        auto emit = [&](const std::string& payload) {
            std::cout.rdbuf(originalStdout);
            std::cout << payload;
            if (payload.empty() || payload.back() != '\n') std::cout << '\n';
            std::cout.flush();
        };
        auto emitError = [&](const std::string& code, const std::string& message, int status) {
            emit(machineJson(envelope("worker", nullptr, {
                {"code", code}, {"message", message}, {"status", status}
            })));
        };
        Json request = Json::parse(line, nullptr, false);
        if (request.is_discarded() || !request.is_object()) {
            emitError("invalid_argument", "Worker request must be a JSON object", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        if (!request.contains("protocol_version") || !request["protocol_version"].is_number_integer() ||
            request["protocol_version"].get<int>() != 1) {
            emitError("invalid_argument", "Worker request protocol_version must be 1", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        if (!request.contains("args") || !request["args"].is_array() || request["args"].empty()) {
            emitError("invalid_argument", "Worker request args must be a non-empty array of strings", SONY2FUJI_STATUS_INVALID_ARGUMENT);
            continue;
        }
        std::vector<std::string> storage;
        storage.reserve(request["args"].size() + 1);
        storage.emplace_back(argv[0] ? argv[0] : "sony2fuji");
        bool validArgs = true;
        for (const auto& item : request["args"]) {
            if (!item.is_string()) {
                emitError("invalid_argument", "Worker request args entries must be strings", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                validArgs = false;
                break;
            }
            const std::string arg = item.get<std::string>();
            if (arg.find('\0') != std::string::npos || arg == "--worker") {
                emitError("invalid_argument", "Worker request args contain an invalid argument", SONY2FUJI_STATUS_INVALID_ARGUMENT);
                validArgs = false;
                break;
            }
            storage.push_back(arg);
        }
        if (!validArgs) continue;
        std::vector<char*> argvVec;
        argvVec.reserve(storage.size() + 1);
        for (auto& s : storage) argvVec.push_back(s.data());
        argvVec.push_back(nullptr);

        std::ostringstream capturedStdout;
        std::cout.rdbuf(capturedStdout.rdbuf());
        try {
            (void)runAgentCommand(static_cast<int>(storage.size()), argvVec.data(), &workerSession);
        } catch (const std::exception& error) {
            std::cout.rdbuf(originalStdout);
            emitError("processing_error", error.what(), SONY2FUJI_STATUS_PROCESSING_ERROR);
            continue;
        } catch (...) {
            std::cout.rdbuf(originalStdout);
            emitError("processing_error", "Unknown worker error", SONY2FUJI_STATUS_PROCESSING_ERROR);
            continue;
        }
        std::cout.rdbuf(originalStdout);
        const std::string output = capturedStdout.str();
        if (output.empty()) {
            emitError("processing_error", "Worker command did not emit a JSON envelope", SONY2FUJI_STATUS_PROCESSING_ERROR);
        } else {
            emit(output);
        }
    }
    return 0;
}

}
}

int runAgentCommands(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--worker") {
            return cli_detail::runWorkerLoop(argc, argv);
        }
    }
    return cli_detail::runAgentCommand(argc, argv, nullptr);
}
}
