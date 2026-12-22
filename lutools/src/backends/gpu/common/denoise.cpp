#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/compute_denoise.h"
#include "base/processing_cancellation.h"
#if defined(SONY2FUJI_ENABLE_METAL)
#include "backends/gpu/metal/metal_denoise.h"
#include "backends/gpu/metal/metal_sharpen.h"
#endif
#include <atomic>
#include <mutex>
#include <exception>
#include <new>
#include <string>
#if defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_recovery.h"
#elif defined(SONY2FUJI_ENABLE_D3D11)
#include <windows.h>
#include "backends/gpu/d3d11/d3d11_recovery.h"
#endif

namespace sony2fuji {
namespace {

#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
inline DeviceRetry::Clock::time_point filterRetryNow() {
#if defined(SONY2FUJI_ENABLE_GLES)
    return glesRetryNow();
#else
    return d3d11RetryNow();
#endif
}
struct ComputeContext {
    std::mutex mutex;
    std::unique_ptr<FilterDevice> device;
    DeviceRetry retry;
    bool initUnavailable = false;
    std::string lastInitError;
    ComputeContext() {
        // Register our destructor after EGL's lazily initialized driver state.
#if defined(SONY2FUJI_ENABLE_GLES)
        try {
            device = createGlesFilterDevice();
        } catch (const GpuUnavailableError& error) {
            initUnavailable = true;
            lastInitError = error.what();
            retry.failed(glesRetryNow());
        } catch (const std::exception& error) {
            initUnavailable = false;
            lastInitError = error.what();
            retry.failed(glesRetryNow());
        }
#endif
    }
};
std::atomic<bool> computeContextUsed{false};
ComputeContext& computeContext() {
    static ComputeContext context;
    computeContextUsed.store(true, std::memory_order_release);
    return context;
}
#endif

template<class Operation>
bool runWithDevice(FilterDevice& device, Operation operation) {
    lastGpuFilterOutcome() = {};
    auto scope = device.activate();
    const bool ok = operation(device);
    device.trimPool();
    if (ok) {
        lastGpuFilterOutcome() = {};
    } else if (lastGpuFilterOutcome().failure == GpuFailureKind::None) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            "GPU filter rejected input or produced invalid output"
        };
    }
    return ok;
}

#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
void logFilterError(const char* message) {
#if defined(SONY2FUJI_ENABLE_GLES)
    glesLogWarn("%s", message);
#else
    OutputDebugStringA(message);
#endif
}

template<class Operation>
bool computeScopedFilter(FilterExecutionContext& scoped, Operation operation) {
    std::unique_ptr<FilterDevice>& device = scoped.device;
    bool initializing = !device;
    try {
#if defined(SONY2FUJI_ENABLE_GLES)
        if (!device) device = createGlesFilterDevice(scoped.nativeDevice, scoped.nativeQueue, scoped.nativeSurface);
#else
        if (!device) device = createD3D11FilterDevice(scoped.nativeDevice, scoped.nativeQueue);
#endif
        initializing = false;
        return runWithDevice(*device, operation);
    } catch (const ProcessingCancelled&) {
        if (device) device->clearErrors();
        throw;
    } catch (const std::bad_alloc&) {
        if (device) device->clearErrors();
        throw;
    } catch (const GpuUnavailableError& error) {
        device.reset();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::NoAdapter,
            error.what()
        };
        logFilterError(error.what());
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what()
        };
        logFilterError(error.what());
        return false;
    } catch (const std::exception& error) {
#if defined(SONY2FUJI_ENABLE_D3D11)
        const bool lost = initializing || d3d11LostDevice(error) || (device && device->deviceLost());
        if (!lost && d3d11OutOfMemory(error)) {
            if (device) device->clearErrors();
            lastGpuFilterOutcome() = {
                GpuFailureKind::OutOfMemory,
                GpuBackendFault::VramBudget,
                error.what()
            };
            logFilterError(error.what());
            return false;
        }
#else
        const bool lost = initializing || glesLostDevice(error);
#endif
        if (lost) device.reset();
        else if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            error.what()
        };
        logFilterError(error.what());
        return false;
    }
}

template<class Operation>
bool computeStandaloneFilter(Operation operation) {
    auto& context = computeContext();
    auto& device = context.device;
    std::lock_guard<std::mutex> lock(context.mutex);
    if (!device && !context.retry.ready(filterRetryNow())) {
        lastGpuFilterOutcome() = {
            context.initUnavailable ? GpuFailureKind::Unsupported : GpuFailureKind::ProcessingError,
            GpuBackendFault::Cooldown,
            context.lastInitError.empty()
                ? (context.initUnavailable ? "GPU filter device unavailable (retry cooldown)" : "GPU filter device recovery cooldown")
                : context.lastInitError
        };
        return false;
    }
    bool initializing = !device;
    try {
#if defined(SONY2FUJI_ENABLE_GLES)
        if (!device) device = createGlesFilterDevice();
#else
        if (!device) device = createD3D11FilterDevice();
#endif
        initializing = false;
        const bool ok = runWithDevice(*device, operation);
        if (ok) {
            context.retry.succeeded();
            context.initUnavailable = false;
            context.lastInitError.clear();
        }
        return ok;
    } catch (const ProcessingCancelled&) {
        if (device) device->clearErrors();
        throw;
    } catch (const std::bad_alloc&) {
        if (device) device->clearErrors();
        throw;
    } catch (const GpuUnavailableError& error) {
        context.initUnavailable = true;
        context.lastInitError = error.what();
        context.retry.failed(filterRetryNow());
        device.reset();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::NoAdapter,
            error.what()
        };
        logFilterError(error.what());
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what()
        };
        logFilterError(error.what());
        return false;
    } catch (const std::exception& error) {
#if defined(SONY2FUJI_ENABLE_D3D11)
        const bool lost = initializing || d3d11LostDevice(error) || (device && device->deviceLost());
        if (!lost && d3d11OutOfMemory(error)) {
            if (device) device->clearErrors();
            lastGpuFilterOutcome() = {
                GpuFailureKind::OutOfMemory,
                GpuBackendFault::VramBudget,
                error.what()
            };
            logFilterError(error.what());
            return false;
        }
#else
        const bool lost = initializing || glesLostDevice(error);
#endif
        if (lost) {
            context.initUnavailable = false;
            context.lastInitError = error.what();
            context.retry.failed(filterRetryNow());
            device.reset();
        } else if (device) {
            device->clearErrors();
        }
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            error.what()
        };
        logFilterError(error.what());
        return false;
    }
}
#endif

template<class Operation>
bool compute(Operation operation) {
    lastGpuFilterOutcome() = {};
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::GpuDisabled,
            "Direct3D 11 filters disabled by RAWLAB_DISABLE_D3D11"
        };
        return false;
    }
#endif
    if (auto* scoped = ScopedFilterContext::current()) {
        return computeScopedFilter(*scoped, operation);
    }
    return computeStandaloneFilter(operation);
#else
    (void)operation;
    lastGpuFilterOutcome() = {
        GpuFailureKind::Unsupported,
        GpuBackendFault::GpuDisabled,
        "GPU compute filter backend is not enabled"
    };
    return false;
#endif
}
}

bool gpuWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                      const WaveletFilterSettings& settings, float* output) {
    lastGpuFilterOutcome() = {};
    if (!validProcessingVersion(settings.processingVersion)) return false;
#if defined(SONY2FUJI_ENABLE_METAL)
    return tryRunMetalWaveletFilter(device, input, width, height, settings, output);
#else
    return runWithDevice(device, [&](FilterDevice& active) {
        return computeWaveletFilter(active, input, width, height, settings, output);
    });
#endif
}
bool gpuGuidedFilter(FilterDevice& device, const float* guide, const float* input, int width, int height,
                     int radius, float epsilon, float* output) {
    lastGpuFilterOutcome() = {};
#if defined(SONY2FUJI_ENABLE_METAL)
    return tryRunMetalGuidedFilter(device, guide, input, width, height, radius, epsilon, output);
#else
    return runWithDevice(device, [&](FilterDevice& active) {
        return computeGuidedFilter(active, guide, input, width, height, radius, epsilon, output);
    });
#endif
}
bool gpuPhotoEffects(FilterDevice& device, ImageData& image, const PhotoEffectsOptions& settings,
                     const SubRectMap& roiMap, bool unbounded) {
    return runWithDevice(device, [&](FilterDevice& active) {
        return computePhotoEffects(active, image, settings, roiMap, unbounded);
    });
}
bool gpuDetailFilter(FilterDevice& device, ImageData& image, float noiseReduction, float sharpening,
                     bool unbounded) {
    return runWithDevice(device, [&](FilterDevice& active) {
        return computeDetailFilter(active, image, noiseReduction, sharpening, unbounded);
    });
}
bool gpuFilmOptics(FilterDevice& device, ImageData& image, const FilmOpticsOptions& options,
                   const FilmOpticsField* precomputedField, const SubRectMap& roiMap, bool unbounded) {
    return runWithDevice(device, [&](FilterDevice& active) {
        return computeFilmOptics(active, image, options, precomputedField, roiMap, unbounded);
    });
}
bool gpuCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                          CaptureSharpeningGpuResult* result) {
    lastGpuFilterOutcome() = {};
    if (result) {
        *result = {};
        result->errorCode = ErrorCode::Success;
    }
#if defined(SONY2FUJI_ENABLE_METAL)
    const bool ok = tryRunMetalCaptureSharpening(device, request, result);
#else
    const bool ok = runWithDevice(device, [&](FilterDevice& active) {
        return computeCaptureSharpening(active, request, result);
    });
#endif
    if (!ok && result && result->errorCode == ErrorCode::Success) {
        const auto& outcome = lastGpuFilterOutcome();
        result->errorCode = errorCodeFromGpuFilterFailure(outcome.failure, outcome.fault);
    }
    return ok;
}

bool gpuWaveletFilter(const float* input, int width, int height, const WaveletFilterSettings& settings, float* output) {
    lastGpuFilterOutcome() = {};
    if (!validProcessingVersion(settings.processingVersion)) return false;
#if defined(SONY2FUJI_ENABLE_METAL)
    return metalWaveletFilter(input, width, height, settings, output);
#else
    return compute([&](FilterDevice& device) { return computeWaveletFilter(device, input, width, height, settings, output); });
#endif
}
bool gpuGuidedFilter(const float* guide, const float* input, int width, int height, int radius, float epsilon, float* output) {
    lastGpuFilterOutcome() = {};
#if defined(SONY2FUJI_ENABLE_METAL)
    return metalGuidedFilter(guide, input, width, height, radius, epsilon, output);
#else
    return compute([&](FilterDevice& device) { return computeGuidedFilter(device, guide, input, width, height, radius, epsilon, output); });
#endif
}
bool gpuPhotoEffects(ImageData& image, const PhotoEffectsOptions& settings, const SubRectMap& roiMap,
                     bool unbounded) {
    return compute([&](FilterDevice& device) { return computePhotoEffects(device, image, settings, roiMap, unbounded); });
}
bool gpuDetailFilter(ImageData& image, float noiseReduction, float sharpening, bool unbounded) {
    return compute([&](FilterDevice& device) { return computeDetailFilter(device, image, noiseReduction, sharpening, unbounded); });
}
bool gpuFilmOptics(ImageData& image, const FilmOpticsOptions& options,
                   const FilmOpticsField* precomputedField, const SubRectMap& roiMap, bool unbounded) {
    return compute([&](FilterDevice& device) {
        return computeFilmOptics(device, image, options, precomputedField, roiMap, unbounded);
    });
}
bool gpuCaptureSharpening(const CaptureSharpeningGpuRequest& request,
                          CaptureSharpeningGpuResult* result,
                          void* context) {
    (void)context;
    lastGpuFilterOutcome() = {};
    if (result) {
        *result = {};
        result->errorCode = ErrorCode::Success;
    }
#if defined(SONY2FUJI_ENABLE_METAL)
    const bool ok = metalCaptureSharpening(request, result);
#else
    const bool ok = compute([&](FilterDevice& device) {
        return computeCaptureSharpening(device, request, result);
    });
#endif
    if (!ok && result && result->errorCode == ErrorCode::Success) {
        const auto& outcome = lastGpuFilterOutcome();
        result->errorCode = errorCodeFromGpuFilterFailure(outcome.failure, outcome.fault);
    }
    return ok;
}
void releaseIdleStandaloneFilterBuffers() noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    metalReleaseIdleStandaloneBuffers();
    metalReleaseIdleSharpenBuffers();
#elif defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    if (computeContextUsed.load(std::memory_order_acquire)) {
        try {
            auto& context = computeContext();
            std::lock_guard<std::mutex> lock(context.mutex);
            if (context.device) {
                auto scope = context.device->activate();
                context.device->releaseIdleBuffers();
            }
        } catch (...) {
        }
    }
#endif
}
void releaseIdleFilterBuffersAfterStage() noexcept {
    if (auto* context = ScopedFilterContext::current()) releaseIdleFilterBuffers(*context);
    if (!otherFilterRendersActive()) releaseIdleStandaloneFilterBuffers();
}
}
