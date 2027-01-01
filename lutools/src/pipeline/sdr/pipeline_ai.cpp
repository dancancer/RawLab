#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"

#include "base/hdr_types.h"
#include "codecs/hdr/hdr_image.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "backends/ai/ai_session.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/common/hdr_gpu.h"
#endif

#include <cstring>
#include <filesystem>

namespace sony2fuji {

bool Pipeline::aiAvailable() {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    return true;
#else
    return false;
#endif
}

bool Pipeline::aiHardwareAvailable() {
#if defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(_WIN32)
    try {
        ai::findDirectMLAdapter();
        return true;
    } catch (...) {
        return false;
    }
#elif defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(__APPLE__)
    try {
        return ai::CoreMLGraph::available();
    } catch (...) {
        return false;
    }
#elif defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(__linux__) && !defined(__ANDROID__)
    try {
        return ai::linuxAiHardwareAvailable();
    } catch (...) {
        return false;
    }
#else
    return false;
#endif
}

std::string Pipeline::aiDevicesJson() {
#if defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(_WIN32)
    try {
        return ai::directMLDevicesJSON();
    } catch (...) {
        return "{\"version\":1,\"devices\":[],\"recommended_id\":\"\",\"error\":\"Device enumeration failed\"}";
    }
#elif defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(__linux__) && !defined(__ANDROID__)
    try {
        return ai::linuxAiDevicesJSON();
    } catch (...) {
        return "{\"version\":1,\"devices\":[],\"recommended_id\":\"\",\"error\":\"Device enumeration failed\"}";
    }
#else
    return "{\"version\":1,\"devices\":[],\"recommended_id\":\"\",\"error\":\"DirectML is unavailable in this build\"}";
#endif
}

bool Pipeline::hdrCameraAiAvailable() {
#if defined(SONY2FUJI_ENABLE_AI_DENOISE) && defined(__APPLE__)
    try {
        return ai::CoreMLGraph::gpuPlanAvailable();
    } catch (...) {
        return false;
    }
#elif defined(SONY2FUJI_ENABLE_AI_DENOISE) && (defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__)))
    return aiHardwareAvailable();
#else
    return false;
#endif
}

bool Pipeline::aiEnabled() const noexcept {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    return runtime_ && runtime_->ai && runtime_->ai->enabled;
#else
    return false;
#endif
}

bool Pipeline::captureSharpeningActive(bool allowAI) const noexcept {
    return state_ && usesCaptureSharpening(state_->processingVersion) &&
        state_->rawDetail && state_->captureSharpening.enabled && !(allowAI && aiEnabled());
}

RenderStatus Pipeline::recordAiError(RenderStatus status, const char* message) noexcept {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (aiEnabled()) {
        try {
            runtime_->ai->lastError = ai::nativeErrorText(message);
            runtime_->ai->recordFailure(static_cast<int>(status), runtime_->ai->lastError);
        } catch (...) {
        }
    }
#else
    (void)message;
#endif
    return status;
}

void Pipeline::beginAiOperation(const char* name) {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (aiEnabled()) {
        runtime_->ai->beginOperation(name);
    }
#else
    (void)name;
#endif
}

RenderStatus Pipeline::setAiDevice(const char* deviceId) {
    const auto* id = deviceId ? deviceId : "";
    if (std::strlen(id) > 256) return RenderStatus::InvalidArgument;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#if !defined(_WIN32) && !(defined(__linux__) && !defined(__ANDROID__))
    if (*id) return RenderStatus::Unsupported;
#endif
    try {
        if (!runtime_->ai) runtime_->ai = std::make_unique<ai::AISession>();
        runtime_->ai->setDevice(id);
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::InvalidArgument;
    }
#else
    return *id ? RenderStatus::Unsupported : RenderStatus::Ok;
#endif
}

std::string Pipeline::aiDiagnosticsJson() const {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (runtime_ && runtime_->ai) {
        try {
            return runtime_->ai->diagnosticsJSON();
        } catch (...) {
            return "{\"version\":1,\"error\":\"Diagnostic snapshot unavailable\"}";
        }
    }
#endif
    return "{\"version\":1,\"logs\":[]}";
}

RenderStatus Pipeline::setAiDenoise(const AiDenoiseConfig& config) {
    if (config.enabled && (config.modelDirectory.empty() || config.cacheDirectory.empty())) {
        return RenderStatus::InvalidArgument;
    }
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (config.enabled && config.backend == AiBackendPreference::Cpu) {
        return RenderStatus::Unsupported;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (config.enabled &&
        (config.backend == AiBackendPreference::CoreML || config.backend == AiBackendPreference::DirectML)) {
        return RenderStatus::Unsupported;
    }
#endif
    const bool hadAI = runtime_->ai != nullptr;
    const bool previousEnabled = hadAI ? runtime_->ai->enabled : false;
    auto rollback = [&]() noexcept {
        if (!hadAI) {
            runtime_->ai.reset();
        } else if (runtime_->ai) {
            runtime_->ai->enabled = previousEnabled;
        }
    };
    try {
        if (!runtime_->ai) runtime_->ai = std::make_unique<ai::AISession>();
        const auto backend =
            config.backend == AiBackendPreference::Cpu ? ai::Backend::Cpu :
            config.backend == AiBackendPreference::CoreML ? ai::Backend::CoreML :
            config.backend == AiBackendPreference::DirectML ? ai::Backend::DirectML :
            ai::Backend::Auto;
        runtime_->ai->enabled = config.enabled;
        runtime_->ai->configure(config.modelDirectory, config.cacheDirectory, backend);
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        rollback();
        return RenderStatus::OutOfMemory;
    } catch (const std::exception&) {
        rollback();
        return RenderStatus::InvalidArgument;
    } catch (...) {
        rollback();
        return RenderStatus::ProcessingError;
    }
#else
    return config.enabled ? RenderStatus::Unsupported : RenderStatus::Ok;
#endif
}

std::string Pipeline::aiError() const {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (runtime_ && runtime_->ai) return runtime_->ai->lastError;
#endif
    return {};
}

std::string Pipeline::aiBackend() const {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (runtime_ && runtime_->ai) return runtime_->ai->lastBackend;
#endif
    return {};
}

RenderStatus Pipeline::prepareAi(const RenderParams& params, const AiProgressCallback& progress) {
    if (params.inputType != RenderInputType::Raw ||
        params.wbMode < RenderWhiteBalanceMode::Camera ||
        params.wbMode > RenderWhiteBalanceMode::Temperature) {
        return RenderStatus::InvalidArgument;
    }
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (!runtime_ || !runtime_->ai) return RenderStatus::InvalidArgument;
    ProcessingCancellationScope cancellation(fieldCaches_ ? fieldCaches_->cancellation : ProcessingCancellation{});
    auto local = params;
    local.outputTarget = RenderOutputTarget::Buffer;
    local.outputFormat = RenderOutputFormat::RGB8;
    const auto valid = validateRenderParams(local, true);
    if (valid != RenderStatus::Ok) return valid;
    auto failure = [&](RenderStatus status, const std::string& message) {
        runtime_->ai->lastError = ai::nativeErrorText(message);
        runtime_->ai->recordFailure(static_cast<int>(status), runtime_->ai->lastError);
        return status;
    };
    try {
        processingCancellation.check();
        if (state_ && state_->lensCorrection.active()) ensureLensDatabase();
        runtime_->ai->setMode(state_ && state_->aiDenoiseMode == 1 ? ai::Mode::Quality : ai::Mode::Fast);
        runtime_->releaseGpuSourceCaches();
        runtime_->releaseGpuWorkspaces();
#if defined(SONY2FUJI_ENABLE_D3D11)
        hdr::detail::d3d11HdrTrimMemory();
#endif
        runtime_->ai->prepare(local.inputPath.c_str(), rawWhiteBalanceOptions(local),
            [&](ai::Phase phase, size_t done, size_t total) {
                return !processingCancellation.cancelled() &&
                    (!progress || progress(static_cast<int32_t>(phase), done, total));
            });
        return RenderStatus::Ok;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const ai::Cancelled& error) {
        runtime_->ai->lastError = error.what();
        return RenderStatus::Cancelled;
    } catch (const ai::DecodeError& error) {
        return failure(mapErrorCode(error.code), error.what());
    } catch (const std::bad_alloc&) {
        return failure(RenderStatus::OutOfMemory, "AI denoising ran out of memory");
    } catch (const std::invalid_argument& error) {
        return failure(RenderStatus::Unsupported, error.what());
    } catch (const std::filesystem::filesystem_error& error) {
        return failure(RenderStatus::IoError, error.what());
    } catch (const std::exception& error) {
        return failure(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        return failure(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
#else
    (void)params;
    (void)progress;
    return RenderStatus::Unsupported;
#endif
}

namespace {

[[noreturn]] void unavailableHdrCameraAi() {
    throw hdr::Error(RenderStatus::Unsupported, kHdrReasonCameraAi,
        kHdrFieldSession, "HDR camera AI requires a configured hardware GPU session");
}

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
template <class Job>
decltype(auto) withHdrCameraAi(PipelineRuntimeState* runtime, Job job) {
    if (!runtime || !runtime->ai || !runtime->ai->enabled || !Pipeline::hdrCameraAiAvailable()) {
        unavailableHdrCameraAi();
    }
    auto& state = *runtime->ai;
    auto fail = [&](RenderStatus status, const char* message) -> void {
        state.lastBackend.clear();
        state.lastError = ai::nativeErrorText(message);
        state.recordFailure(static_cast<int>(status), state.lastError);
        throw hdr::Error(status, kHdrReasonCameraAi, kHdrFieldCameraDevelopment, message);
    };
    try {
        state.lastError.clear();
        return job(state);
    } catch (const ai::Cancelled&) {
        throw ProcessingCancelled();
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const hdr::Error&) {
        throw;
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const ai::NotReady& error) {
        fail(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        fail(RenderStatus::Unsupported, error.what());
    } catch (const ai::DecodeError& error) {
        fail(mapErrorCode(error.code), error.what());
    } catch (const std::filesystem::filesystem_error& error) {
        fail(RenderStatus::IoError, error.what());
    } catch (const std::exception& error) {
        fail(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        fail(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
    std::terminate();
}
#endif

}

void Pipeline::prepareHdrCameraAi(const char* path, uint64_t fileBytes, const AiProgressCallback& progress) {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    withHdrCameraAi(runtime_.get(), [&](ai::AISession& state) {
        const ai::JobProgress report = [&](ai::Phase phase, size_t done, size_t total) {
            return !processingCancellation.cancelled() &&
                (!progress || progress(static_cast<int32_t>(phase), done, total));
        };
        if (!report(ai::Phase::Loading, 0, 1)) throw ProcessingCancelled();
        const auto identity = ai::sourceIdentityKey(path, checkProcessingCancellation);
        const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(
            state_ ? state_->processingVersion : ProcessingVersion::Legacy);
        RAWBayerSource source;
        {
            RAWProcessor processor(legacySonyCrop);
            int width = 0, height = 0;
            uint64_t sensorPixels = 0;
            auto status = processor.inspectCameraHDR(path, width, height, sensorPixels);
            if (status == ErrorCode::InvalidFormat) throw ai::Unsupported("Unsupported Bayer RAW for HDR AI");
            if (status != ErrorCode::Success) throw ai::DecodeError(status, "Cannot open Bayer RAW for HDR AI");
            hdr::admitMemory(fileBytes + sensorPixels * 24 + (256ull << 20));
            status = processor.unpackInspectedCameraHDR();
            if (status == ErrorCode::Success) status = processor.readBayerSource(RAWProcessOptions{}, source);
            if (status != ErrorCode::Success) throw ai::DecodeError(status, "Cannot unpack Bayer RAW for HDR AI");
        }
        if (!report(ai::Phase::Loading, 1, 1)) throw ProcessingCancelled();
        state.setMode(state_ && state_->aiDenoiseMode == 1 ? ai::Mode::Quality : ai::Mode::Fast);
        if (runtime_) {
            runtime_->releaseGpuSourceCaches();
            runtime_->releaseGpuWorkspaces();
        }
#if defined(SONY2FUJI_ENABLE_D3D11)
        hdr::detail::d3d11HdrTrimMemory();
#endif
        state.prepareHDRBayer(path, identity, source, legacySonyCrop, report);
    });
#else
    (void)path;
    (void)fileBytes;
    (void)progress;
    unavailableHdrCameraAi();
#endif
}

std::string Pipeline::hdrCameraAiKey(const char* path) {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    return withHdrCameraAi(runtime_.get(), [&](ai::AISession& ai) {
        ai.setMode(state_ && state_->aiDenoiseMode == 1 ? ai::Mode::Quality : ai::Mode::Fast);
        return ai.hdrBayerKey(path, sony2fuji::usesLegacySonyCrop(
            state_ ? state_->processingVersion : ProcessingVersion::Legacy));
    });
#else
    (void)path;
    unavailableHdrCameraAi();
#endif
}

RAWBayerOverride Pipeline::loadHdrCameraAi(const std::string& key, const RAWBayerSource& metadata) {
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    return withHdrCameraAi(runtime_.get(), [&](ai::AISession& ai) {
        return ai.loadHDRBayer(key, metadata);
    });
#else
    (void)key;
    (void)metadata;
    unavailableHdrCameraAi();
#endif
}

}
