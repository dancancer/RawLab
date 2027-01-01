#include "agent_commands_internal.h"
#include "sony2fuji/processing_version.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace sony2fuji {
namespace cli_detail {
namespace {

std::string readEnvUtf8(const char* name, const wchar_t* wideName) {
#if defined(_WIN32)
    (void)name;
    const wchar_t* wide = _wgetenv(wideName);
    if (!wide || !*wide) return {};
    const int size = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, nullptr, 0, nullptr, nullptr);
    if (size <= 1) return {};
    std::string out(static_cast<size_t>(size - 1), '\0');
    if (::WideCharToMultiByte(
            CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out.data(), size, nullptr, nullptr) <= 1) {
        return {};
    }
    return out;
#else
    (void)wideName;
    const char* value = std::getenv(name);
    return (value && *value) ? std::string(value) : std::string();
#endif
}

std::string normalizeCliDirectory(const std::string& rawPath) {
    if (rawPath.empty()) return {};
    return std::filesystem::absolute(std::filesystem::u8path(rawPath)).lexically_normal().u8string();
}

std::string defaultCliAiCacheDir() {
    return (std::filesystem::temp_directory_path() / "rawlab-cli-ai-cache").lexically_normal().u8string();
}

std::string aiErrorDetail(const sony2fuji_session* sessionPtr, sony2fuji_status status) {
    const char* nativeErr = sessionPtr ? sony2fuji_session_get_ai_error(sessionPtr) : nullptr;
    if (nativeErr && *nativeErr) return std::string(nativeErr);
    return std::string(sony2fuji_status_message(status));
}

const char* aiPhaseName(int32_t phase) {
    switch (phase) {
        case 1: return "loading";
        case 2: return "raw_denoise";
        case 3: return "rgb_denoise";
        case 4: return "saving";
        default: return "preparing";
    }
}

struct CliAiProgressState {
    int32_t lastPhase = -1;
    uint64_t lastCompleted = 0;
    uint64_t lastTotal = 0;
};

int32_t cliAiProgressCallback(void* context, int32_t phase, uint64_t completed, uint64_t total) {
    auto* state = static_cast<CliAiProgressState*>(context);
    if (state && state->lastPhase == phase && state->lastCompleted == completed && state->lastTotal == total) {
        return 1;
    }
    if (state) {
        state->lastPhase = phase;
        state->lastCompleted = completed;
        state->lastTotal = total;
    }
    std::cerr << "[ai-denoise] " << aiPhaseName(phase) << " " << completed << "/" << total << '\n';
    std::cerr.flush();
    return 1;
}

}  // namespace

bool prepareCliAiDenoise(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    sony2fuji_session* sessionPtr,
    WorkerSessionState* workerSession,
    const std::string& canonicalJson,
    AiRenderOutcome& outOutcome
) {
    outOutcome = {};
    if (recipe.rasterInput) {
        outOutcome.errorCode = "invalid_argument";
        outOutcome.errorMessage = "AI denoise only supports RAW photos, not raster images";
        outOutcome.status = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    if (sony2fuji_is_normal_x3f(recipe.inputPath.c_str(), recipe.x3fMode) != 0) {
        outOutcome.errorCode = "invalid_argument";
        outOutcome.errorMessage = "AI denoise is not supported for normal X3F rendering";
        outOutcome.status = SONY2FUJI_STATUS_INVALID_ARGUMENT;
        return false;
    }
    if (sony2fuji_ai_available() == 0) {
        outOutcome.errorCode = "ai_unavailable";
        outOutcome.errorMessage = "AI denoise is not enabled in this build";
        outOutcome.status = SONY2FUJI_STATUS_UNSUPPORTED;
        return false;
    }
    if (sony2fuji_ai_hardware_available() == 0) {
        outOutcome.errorCode = "ai_unavailable";
        outOutcome.errorMessage = "No supported hardware GPU is available for AI denoise";
        outOutcome.status = SONY2FUJI_STATUS_UNSUPPORTED;
        return false;
    }
    const std::string rawModelDir = !opts.aiModelDir.empty()
        ? opts.aiModelDir
        : readEnvUtf8("RAWLAB_AI_MODEL_DIR", L"RAWLAB_AI_MODEL_DIR");
    if (rawModelDir.empty()) {
        outOutcome.errorCode = "ai_unavailable";
        outOutcome.errorMessage =
            "AI denoise model directory is not set; pass --ai-model-dir or set RAWLAB_AI_MODEL_DIR";
        outOutcome.status = SONY2FUJI_STATUS_UNSUPPORTED;
        return false;
    }
    const std::string modelDir = normalizeCliDirectory(rawModelDir);
    const std::string cacheDir = !opts.aiCacheDir.empty()
        ? normalizeCliDirectory(opts.aiCacheDir)
        : defaultCliAiCacheDir();

    // Inject ai_denoise_mode and ai_denoise_blend into SessionState JSON (canonical single-param channel).
    Json sessionDoc = Json::parse(canonicalJson);
    sessionDoc["ai_denoise_mode"] = opts.aiDenoiseMode;
    sessionDoc["ai_denoise_blend"] = opts.aiStrength;
    const std::string sessionJson = machineJson(sessionDoc);

    // Follow Mac order: apply mode/processing/blend -> configure AI runtime -> prepare AI -> render.
    sony2fuji_status status = sony2fuji_apply_params(sessionPtr, sessionJson.c_str());
    if (status != SONY2FUJI_STATUS_OK) {
        outOutcome.status = status;
        return false;
    }

    sony2fuji_ai_denoise_config aiConfig{};
    aiConfig.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION;
    aiConfig.struct_size = sizeof(aiConfig);
    aiConfig.enabled = 1;
    aiConfig.backend = SONY2FUJI_AI_AUTO;
    aiConfig.model_directory = modelDir.c_str();
    aiConfig.cache_directory = cacheDir.c_str();
    status = sony2fuji_session_set_ai_denoise(sessionPtr, &aiConfig);
    if (status != SONY2FUJI_STATUS_OK) {
        outOutcome.errorCode = (status == SONY2FUJI_STATUS_UNSUPPORTED) ? "ai_unavailable" : "ai_failed";
        outOutcome.errorMessage = "AI denoise configuration failed: " + aiErrorDetail(sessionPtr, status);
        outOutcome.status = status;
        return false;
    }
    if (workerSession) workerSession->aiDenoiseActive = true;

    sony2fuji_render_options_v1 prepareOpts{};
    prepareOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    prepareOpts.struct_size = sizeof(prepareOpts);
    prepareOpts.input_type = SONY2FUJI_INPUT_RAW;
    prepareOpts.input_path = recipe.inputPath.c_str();
    prepareOpts.intent = SONY2FUJI_INTENT_FINAL;
    prepareOpts.size_mode = SONY2FUJI_SIZE_NATIVE;
    prepareOpts.output_target = SONY2FUJI_TARGET_BUFFER;
    prepareOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    prepareOpts.jpeg_quality = 95;

    CliAiProgressState progressState;
    status = sony2fuji_session_prepare_ai_json(
        sessionPtr, &prepareOpts, sessionJson.c_str(), cliAiProgressCallback, &progressState);
    if (status != SONY2FUJI_STATUS_OK) {
        outOutcome.errorCode = "ai_failed";
        outOutcome.errorMessage = "AI denoise failed: " + aiErrorDetail(sessionPtr, status);
        outOutcome.status = status;
        return false;
    }
    return true;
}

void classifyPostRenderAiError(
    const AgentCommandOptions& opts,
    sony2fuji_session* sessionPtr,
    sony2fuji_status status,
    AiRenderOutcome& outOutcome
) {
    if (!opts.aiDenoiseEnabled || status == SONY2FUJI_STATUS_OK || !outOutcome.errorCode.empty()) return;
    const char* nativeErr = sessionPtr ? sony2fuji_session_get_ai_error(sessionPtr) : nullptr;
    if ((nativeErr && *nativeErr) || status == SONY2FUJI_STATUS_AI_NOT_READY) {
        outOutcome.errorCode = "ai_failed";
        outOutcome.errorMessage = "AI denoise failed: " + aiErrorDetail(sessionPtr, status);
        outOutcome.status = status;
    }
}

Json buildCaptureSharpeningResult(
    const AgentCommandOptions& opts,
    const EditRecipe& recipe,
    const sony2fuji_session* sessionPtr
) {
    if (recipe.rasterInput || recipe.hdr || !sessionPtr) return nullptr;
    if (!usesFrontEndV4(static_cast<ProcessingVersion>(recipe.processingVersion)) && !opts.aiDenoiseEnabled) {
        return nullptr;
    }
    sony2fuji_capture_sharpening_report_v1 report{};
    report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
    report.struct_size = sizeof(report);
    if (sony2fuji_session_get_capture_sharpening_report(sessionPtr, &report) != SONY2FUJI_STATUS_OK) {
        return nullptr;
    }
    return Json{{"active", report.applied != 0}};
}

}  // namespace cli_detail
}  // namespace sony2fuji
