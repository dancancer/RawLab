#include "backends/gpu/common/eaw_gpu.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/denoise.h"

#include <exception>
#include <mutex>
#include <new>
#include <string>

#if defined(SONY2FUJI_ENABLE_GLES)
#include <android/log.h>
#include "backends/gpu/gles/gles_recovery.h"
#elif defined(SONY2FUJI_ENABLE_D3D11)
#include <windows.h>
#include "backends/gpu/d3d11/d3d11_recovery.h"
#endif

namespace sony2fuji {
namespace {

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)

void logEawError(const char* message) {
#if defined(SONY2FUJI_ENABLE_GLES)
    __android_log_print(ANDROID_LOG_WARN, "RawLabGPU", "%s", message);
#elif defined(SONY2FUJI_ENABLE_D3D11)
    OutputDebugStringA(message);
#else
    (void)message;
#endif
}

std::shared_ptr<EawDevice> createBackendEawDevice(void* nativeDevice = nullptr, void* nativeQueue = nullptr,
                                                  void* nativeSurface = nullptr) {
#if defined(SONY2FUJI_ENABLE_METAL)
    (void)nativeSurface;
    return createMetalEawDevice(nativeDevice, nativeQueue);
#elif defined(SONY2FUJI_ENABLE_GLES)
    return createGlesEawDevice(nativeDevice, nativeQueue, nativeSurface);
#else
    (void)nativeSurface;
    return createD3D11EawDevice(nativeDevice, nativeQueue);
#endif
}

struct EawStandaloneContext {
    std::mutex mutex;
    std::shared_ptr<EawDevice> device;
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    DeviceRetry retry;
#endif
    bool initUnavailable = false;
    std::string lastInitError;
};

EawStandaloneContext& standaloneEawContext() {
    static EawStandaloneContext ctx;
    return ctx;
}

#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
inline DeviceRetry::Clock::time_point eawRetryNow() {
#if defined(SONY2FUJI_ENABLE_GLES)
    return glesRetryNow();
#else
    return d3d11RetryNow();
#endif
}
#endif

template <class Operation>
bool runWithEawDevice(EawDevice& device, Operation operation) {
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
            "GPU C5 wavelet filter failed"
        };
    }
    return ok;
}

template <class Operation>
bool executeEawScoped(FilterExecutionContext& scoped, Operation operation) {
    std::shared_ptr<EawDevice>& device = scoped.eawDevice;
    bool initializing = !device;
    try {
        if (!device) {
            device = createBackendEawDevice(scoped.nativeDevice, scoped.nativeQueue, scoped.nativeSurface);
        }
        initializing = false;
        return runWithEawDevice(*device, operation);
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
        logEawError(error.what());
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what()
        };
        logEawError(error.what());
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
            logEawError(error.what());
            return false;
        }
#elif defined(SONY2FUJI_ENABLE_GLES)
        const bool lost = initializing || glesLostDevice(error);
#else
        const bool lost = initializing || (device && device->deviceLost());
#endif
        if (lost) device.reset();
        else if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            error.what()
        };
        logEawError(error.what());
        return false;
    }
}

template <class Operation>
bool executeEawStandalone(Operation operation) {
    auto& context = standaloneEawContext();
    std::lock_guard<std::mutex> lock(context.mutex);
    auto& device = context.device;
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    if (!device && !context.retry.ready(eawRetryNow())) {
        lastGpuFilterOutcome() = {
            context.initUnavailable ? GpuFailureKind::Unsupported : GpuFailureKind::ProcessingError,
            GpuBackendFault::Cooldown,
            context.lastInitError.empty() ? "GPU C5 device recovery cooldown" : context.lastInitError
        };
        return false;
    }
#endif
    bool initializing = !device;
    try {
        if (!device) {
            device = createBackendEawDevice();
        }
        initializing = false;
        const bool ok = runWithEawDevice(*device, operation);
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
        if (ok) {
            context.retry.succeeded();
            context.initUnavailable = false;
            context.lastInitError.clear();
        }
#endif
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
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
        context.retry.failed(eawRetryNow());
#endif
        device.reset();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::NoAdapter,
            error.what()
        };
        logEawError(error.what());
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what()
        };
        logEawError(error.what());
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
            logEawError(error.what());
            return false;
        }
#elif defined(SONY2FUJI_ENABLE_GLES)
        const bool lost = initializing || glesLostDevice(error);
#else
        const bool lost = initializing || (device && device->deviceLost());
#endif
        if (lost) {
            context.initUnavailable = false;
            context.lastInitError = error.what();
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
            context.retry.failed(eawRetryNow());
#endif
            device.reset();
        } else if (device) {
            device->clearErrors();
        }
        lastGpuFilterOutcome() = {
            GpuFailureKind::ProcessingError,
            GpuBackendFault::FilterError,
            error.what()
        };
        logEawError(error.what());
        return false;
    }
}

template <class Operation>
bool executeEawOnGpu(Operation operation) {
    lastGpuFilterOutcome() = {};
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (GetEnvironmentVariableW(L"RAWLAB_DISABLE_D3D11", nullptr, 0) > 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::GpuDisabled,
            "Direct3D 11 C5 wavelet disabled by RAWLAB_DISABLE_D3D11"
        };
        return false;
    }
#endif

    if (auto* scoped = ScopedFilterContext::current()) {
        return executeEawScoped(*scoped, operation);
    }
    return executeEawStandalone(operation);
}

#endif // SONY2FUJI_ENABLE_METAL || SONY2FUJI_ENABLE_GLES || SONY2FUJI_ENABLE_D3D11

} // namespace

void releaseIdleStandaloneEawBuffers() noexcept {
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    try {
        auto& context = standaloneEawContext();
        std::lock_guard<std::mutex> lock(context.mutex);
        if (context.device) {
            auto scope = context.device->activate();
            context.device->releaseIdleBuffers();
        }
    } catch (...) {
    }
#endif
}

void releaseIdleEawBuffersAfterStage() noexcept {
    if (auto* context = ScopedFilterContext::current()) releaseIdleFilterBuffers(*context);
    if (!otherFilterRendersActive()) releaseIdleStandaloneEawBuffers();
}

bool eawGpuAvailable() {
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    return executeEawOnGpu([](EawDevice& dev) {
        return dev.maxBufferFloats() > 0;
    });
#else
    return false;
#endif
}

bool gpuEawAnalyze(
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const EawGpuPatch* patches, int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis)
{
    lastGpuFilterOutcome() = {};
    if (!rgb || width <= 0 || height <= 0 || !patches || patchCount <= 0 || !guideSigma || !patchSigmaFn) {
        return false;
    }
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    return executeEawOnGpu([&](EawDevice& dev) {
        return detail::runEawAnalyzeDevice(dev, rgb, width, height, model, patches, patchCount,
                                           guideSigma, patchSigmaFn, analysis);
    });
#else
    (void)model;
    (void)analysis;
    lastGpuFilterOutcome() = {
        GpuFailureKind::Unsupported,
        GpuBackendFault::GpuDisabled,
        "GPU C5 wavelet backend is not enabled"
    };
    return false;
#endif
}

bool gpuEawFilter(
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const float guideSigma[3],
    const float thresholds[6][3],
    float* outputRgb)
{
    lastGpuFilterOutcome() = {};
    if (!rgb || !outputRgb || width <= 0 || height <= 0 || !guideSigma || !thresholds) {
        return false;
    }
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    return executeEawOnGpu([&](EawDevice& dev) {
        return detail::runEawFilterDevice(dev, rgb, width, height, model, guideSigma, thresholds, outputRgb);
    });
#else
    (void)model;
    lastGpuFilterOutcome() = {
        GpuFailureKind::Unsupported,
        GpuBackendFault::GpuDisabled,
        "GPU C5 wavelet backend is not enabled"
    };
    return false;
#endif
}

} // namespace sony2fuji
