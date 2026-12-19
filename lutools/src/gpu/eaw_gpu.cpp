#include "gpu/eaw_gpu.h"
#include "base/processing_cancellation.h"
#include "gpu/denoise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#if defined(SONY2FUJI_ENABLE_GLES)
#include <android/log.h>
#include "gpu/gles_recovery.h"
#elif defined(SONY2FUJI_ENABLE_D3D11)
#include <windows.h>
#include "gpu/d3d11_recovery.h"
#endif

namespace sony2fuji {
namespace {

constexpr int kEawDepth = 6;
constexpr int kEawSupport = 126;
constexpr int kEawRestoreBorder = 12;
constexpr int kEawDefaultTileSize = 512;
constexpr size_t kMaxSingleUploadBytes = 64ULL * 1024 * 1024;
constexpr uint32_t kWorkgroupSize = 128;

struct RectI {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool empty() const noexcept { return width <= 0 || height <= 0; }
};

RectI expandRect(RectI rect, int border, int maxW, int maxH) noexcept {
    const int x0 = std::max(0, rect.x - border);
    const int y0 = std::max(0, rect.y - border);
    const int x1 = std::min(maxW, rect.x + rect.width + border);
    const int y1 = std::min(maxH, rect.y + rect.height + border);
    return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

RectI intersectRect(RectI a, RectI b) noexcept {
    const int x0 = std::max(a.x, b.x);
    const int y0 = std::max(a.y, b.y);
    const int x1 = std::min(a.x + a.width, b.x + b.width);
    const int y1 = std::min(a.y + a.height, b.y + b.height);
    if (x1 <= x0 || y1 <= y0) return {};
    return {x0, y0, x1 - x0, y1 - y0};
}

std::vector<RectI> makeTiles(int width, int height, int tileSize) {
    std::vector<RectI> result;
    for (int y = 0; y < height; y += tileSize) {
        for (int x = 0; x < width; x += tileSize) {
            result.push_back({x, y, std::min(tileSize, width - x), std::min(tileSize, height - y)});
        }
    }
    return result;
}

int chooseTileSize(size_t maxFloats) {
    for (int ts : {kEawDefaultTileSize, 256, 128, 64}) {
        const uint64_t dim = static_cast<uint64_t>(ts) + 2ULL * (kEawSupport + kEawRestoreBorder);
        const uint64_t needed = dim * dim * 3ULL;
        if (needed <= maxFloats) {
            return ts;
        }
    }
    return 0;
}

void packRegion(const float* srcRgb, int srcWidth, RectI region, std::vector<float>& dst) {
    const size_t rowFloats = static_cast<size_t>(region.width) * 3u;
    dst.resize(rowFloats * static_cast<size_t>(region.height));
    for (int y = 0; y < region.height; ++y) {
        const float* row = srcRgb + (static_cast<size_t>(region.y + y) * srcWidth + region.x) * 3u;
        std::memcpy(dst.data() + static_cast<size_t>(y) * rowFloats, row, rowFloats * sizeof(float));
    }
}

void computeInverseVariances(const float guideSigma[3], float outInvVar[kEawDepth][3]) noexcept {
    const float decay = std::sqrt(70.0f) / 16.0f;
    for (int scale = 0; scale < kEawDepth; ++scale) {
        const float scalePow = std::pow(decay, static_cast<float>(scale));
        for (int c = 0; c < 3; ++c) {
            const float sigma = guideSigma[c] * scalePow;
            outInvVar[scale][c] = 1.0f / (sigma * sigma);
        }
    }
}

void computeOpponentCoeffs(float opp3[3]) noexcept {
    opp3[0] = 1.0f / std::sqrt(3.0f);
    opp3[1] = 1.0f / std::sqrt(2.0f);
    opp3[2] = 1.0f / std::sqrt(6.0f);
}

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)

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
bool executeEawOnGpu(Operation operation) {
    lastGpuFilterOutcome() = {};
    auto logError = [](const char* message) {
#if defined(SONY2FUJI_ENABLE_GLES)
        __android_log_print(ANDROID_LOG_WARN, "RawLabGPU", "%s", message);
#elif defined(SONY2FUJI_ENABLE_D3D11)
        OutputDebugStringA(message);
#else
        (void)message;
#endif
    };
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
        std::shared_ptr<EawDevice>& device = scoped->eawDevice;
        bool initializing = !device;
        try {
            if (!device) {
                device = createBackendEawDevice(scoped->nativeDevice, scoped->nativeQueue, scoped->nativeSurface);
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
            logError(error.what());
            return false;
        } catch (const GpuCapabilityLimitError& error) {
            if (device) device->clearErrors();
            lastGpuFilterOutcome() = {
                GpuFailureKind::Unsupported,
                GpuBackendFault::UnsupportedCapability,
                error.what()
            };
            logError(error.what());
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
                logError(error.what());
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
            logError(error.what());
            return false;
        }
    }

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
        logError(error.what());
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        if (device) device->clearErrors();
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            error.what()
        };
        logError(error.what());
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
            logError(error.what());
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
        logError(error.what());
        return false;
    }
}

bool runEawAnalyzeDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const EawGpuPatch* patches, int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis)
{
    const size_t maxFloats = dev.maxBufferFloats();
    const int tileSize = chooseTileSize(maxFloats);
    if (tileSize <= 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW tiles"
        };
        return false;
    }

    const size_t fullImageFloats = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    const bool uploadFullOnce = fullImageFloats <= maxFloats &&
        fullImageFloats * sizeof(float) <= kMaxSingleUploadBytes;

    const auto tiles = makeTiles(width, height, tileSize);
    const size_t maxTilePixels = static_cast<size_t>(tileSize) * static_cast<size_t>(tileSize);
    const size_t maxWorkgroups = (maxTilePixels + kWorkgroupSize - 1u) / kWorkgroupSize;
    const uint64_t maxRegionDim = static_cast<uint64_t>(tileSize) + 2ULL * kEawSupport;
    const size_t maxRegionFloats = static_cast<size_t>(maxRegionDim * maxRegionDim * 3ULL);
    const size_t maxRegionCap = std::min(fullImageFloats + 3u, maxRegionFloats);
    const size_t patchTotalFloats = static_cast<size_t>(kEawDepth) * static_cast<size_t>(patchCount) * 4096u * 3u;
    const size_t tileEnergyTotalFloats = tiles.size() * static_cast<size_t>(kEawDepth) * 6u;

    if (patchTotalFloats > maxFloats || tileEnergyTotalFloats > maxFloats) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW analysis buffers"
        };
        return false;
    }

    FilterBufferPtr fullSrcBuf = uploadFullOnce ? dev.allocate(fullImageFloats, rgb) : nullptr;
    FilterBufferPtr tileSrcBuf = uploadFullOnce ? nullptr : dev.allocate(maxRegionCap);
    FilterBufferPtr coarseBuf = dev.allocate(maxRegionCap);
    FilterBufferPtr nextBuf = dev.allocate(maxRegionCap);
    FilterBufferPtr detailBuf = dev.allocate(maxRegionCap);
    FilterBufferPtr partialBuf = dev.allocate(maxWorkgroups * 6u);
    FilterBufferPtr tileEnergyBuf = dev.allocate(tileEnergyTotalFloats);
    FilterBufferPtr patchBuf = dev.allocate(std::max<size_t>(1, patchTotalFloats));

    float opp3[3]{};
    computeOpponentCoeffs(opp3);
    float invVar[kEawDepth][3]{};
    computeInverseVariances(guideSigma, invVar);
    const float zeroThresh[3]{0.0f, 0.0f, 0.0f};
    std::vector<float> regionScratch;

    for (size_t tileIdx = 0; tileIdx < tiles.size(); ++tileIdx) {
        checkProcessingCancellation();
        const RectI center = tiles[tileIdx];
        RectI region = expandRect(center, kEawSupport, width, height);

        if (!uploadFullOnce) {
            packRegion(rgb, width, region, regionScratch);
            dev.write(*tileSrcBuf, regionScratch.size(), regionScratch.data());
        }

        dev.beginBatch();
        if (uploadFullOnce) {
            dev.dispatchNormalizeOpponent(
                *fullSrcBuf, *coarseBuf,
                width, region.x, region.y, region.width, region.height,
                model, opp3);
        } else {
            dev.dispatchNormalizeOpponent(
                *tileSrcBuf, *coarseBuf,
                region.width, 0, 0, region.width, region.height,
                model, opp3);
        }

        int remaining = kEawSupport;
        for (int scale = 0; scale < kEawDepth; ++scale) {
            const int step = 1 << scale;
            remaining -= 2 * step;
            const RectI nextRegion = expandRect(center, remaining, width, height);
            const int offsetX = nextRegion.x - region.x;
            const int offsetY = nextRegion.y - region.y;

            dev.dispatchFilterScale(
                *coarseBuf, *nextBuf, detailBuf.get(), nullptr,
                region.width, region.height, nextRegion.width, nextRegion.height,
                offsetX, offsetY, step, invVar[scale],
                0, 0, 0, 0, zeroThresh, 1u /* writeDetail */);

            const int centerOffX = center.x - nextRegion.x;
            const int centerOffY = center.y - nextRegion.y;
            const size_t energyOutOff = (tileIdx * static_cast<size_t>(kEawDepth) + static_cast<size_t>(scale)) * 6u;
            dev.dispatchEnergyReduce(
                *detailBuf, *partialBuf, *tileEnergyBuf,
                nextRegion.width, nextRegion.height,
                centerOffX, centerOffY, center.width, center.height,
                energyOutOff);

            for (int pi = 0; pi < patchCount; ++pi) {
                const RectI patchRect{patches[pi].x, patches[pi].y, 64, 64};
                const RectI inter = intersectRect(center, patchRect);
                if (!inter.empty()) {
                    const size_t patchBaseFloats =
                        (static_cast<size_t>(scale) * static_cast<size_t>(patchCount) + static_cast<size_t>(pi)) *
                        4096u * 3u;
                    dev.dispatchExtractPatch(
                        *detailBuf, *patchBuf,
                        nextRegion.width,
                        inter.x - nextRegion.x, inter.y - nextRegion.y,
                        inter.x - patchRect.x, inter.y - patchRect.y,
                        inter.width, inter.height,
                        patchBaseFloats);
                }
            }

            std::swap(coarseBuf, nextBuf);
            region = nextRegion;
        }
        if (!dev.endBatch()) {
            return false;
        }
    }

    std::vector<float> energyHost(tileEnergyTotalFloats);
    dev.read(*tileEnergyBuf, tileEnergyTotalFloats, energyHost.data());
    for (float v : energyHost) {
        if (!std::isfinite(v)) {
            lastGpuFilterOutcome() = {
                GpuFailureKind::ProcessingError,
                GpuBackendFault::FilterError,
                "GPU C5 analysis produced non-finite energy"
            };
            return false;
        }
    }

    std::vector<float> patchHost(std::max<size_t>(1, patchTotalFloats));
    if (patchTotalFloats > 0) {
        dev.read(*patchBuf, patchTotalFloats, patchHost.data());
        for (float v : patchHost) {
            if (!std::isfinite(v)) {
                lastGpuFilterOutcome() = {
                    GpuFailureKind::ProcessingError,
                    GpuBackendFault::FilterError,
                    "GPU C5 analysis produced non-finite patch details"
                };
                return false;
            }
        }
    }

    EawGpuAnalysis computed{};
    for (int c = 0; c < 3; ++c) computed.guideSigma[c] = guideSigma[c];
    const double totalPixels = static_cast<double>(width) * static_cast<double>(height);
    for (int scale = 0; scale < kEawDepth; ++scale) {
        double sum[3]{0.0, 0.0, 0.0};
        for (size_t tileIdx = 0; tileIdx < tiles.size(); ++tileIdx) {
            const size_t base = (tileIdx * static_cast<size_t>(kEawDepth) + static_cast<size_t>(scale)) * 6u;
            for (int c = 0; c < 3; ++c) {
                const double hi = static_cast<double>(energyHost[base + static_cast<size_t>(c) * 2u]);
                const double lo = static_cast<double>(energyHost[base + static_cast<size_t>(c) * 2u + 1u]);
                sum[c] += hi + lo;
            }
        }
        for (int c = 0; c < 3; ++c) {
            computed.energy[scale][c] = sum[c] / totalPixels;
        }
        const float* scalePatches = patchHost.data() +
            static_cast<size_t>(scale) * static_cast<size_t>(patchCount) * 4096u * 3u;
        patchSigmaFn(scalePatches, patchCount, computed.sigma[scale]);
    }

    analysis = computed;
    return true;
}

bool runEawFilterDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const float guideSigma[3],
    const float thresholds[6][3],
    float* outputRgb)
{
    const size_t maxFloats = dev.maxBufferFloats();
    const int tileSize = chooseTileSize(maxFloats);
    if (tileSize <= 0) {
        lastGpuFilterOutcome() = {
            GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Device buffer limit too small for C5 EAW filter tiles"
        };
        return false;
    }

    const size_t fullImageFloats = static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
    const bool singleFullBuffers = fullImageFloats <= maxFloats &&
        fullImageFloats * sizeof(float) <= kMaxSingleUploadBytes;

    const auto tiles = makeTiles(width, height, tileSize);
    const uint64_t maxRegionDim = static_cast<uint64_t>(tileSize) + 2ULL * (kEawSupport + kEawRestoreBorder);
    const uint64_t maxRestoredDim = static_cast<uint64_t>(tileSize) + 2ULL * kEawRestoreBorder;
    const size_t maxRegionCap = std::min(fullImageFloats + 3u, static_cast<size_t>(maxRegionDim * maxRegionDim * 3ULL));
    const size_t maxRestoredCap = std::min(fullImageFloats + 3u, static_cast<size_t>(maxRestoredDim * maxRestoredDim * 3ULL));
    const size_t maxCenterCap = std::min(fullImageFloats, static_cast<size_t>(tileSize) * static_cast<size_t>(tileSize) * 3u);

    FilterBufferPtr fullSrcBuf = singleFullBuffers ? dev.allocate(fullImageFloats, rgb) : nullptr;
    FilterBufferPtr fullOutBuf = singleFullBuffers ? dev.allocate(fullImageFloats) : nullptr;
    FilterBufferPtr tileSrcBuf = singleFullBuffers ? nullptr : dev.allocate(maxRegionCap);
    FilterBufferPtr tileOutBuf = singleFullBuffers ? nullptr : dev.allocate(maxCenterCap);

    FilterBufferPtr coarseBuf = dev.allocate(maxRegionCap);
    FilterBufferPtr nextBuf = dev.allocate(maxRegionCap);
    FilterBufferPtr filteredBuf = dev.allocate(maxRestoredCap);
    FilterBufferPtr normBuf = dev.allocate(maxRestoredCap);
    FilterBufferPtr diffBuf = dev.allocate(maxRestoredCap);
    FilterBufferPtr tmpBuf = dev.allocate(maxRestoredCap);
    FilterBufferPtr varBuf = dev.allocate(maxRestoredCap);

    float opp3[3]{};
    computeOpponentCoeffs(opp3);
    float invVar[kEawDepth][3]{};
    computeInverseVariances(guideSigma, invVar);

    std::vector<float> stagedHostOutput;
    if (!singleFullBuffers) {
        stagedHostOutput.resize(fullImageFloats);
    }
    std::vector<float> regionScratch;
    std::vector<float> tileOutScratch;

    for (size_t tileIdx = 0; tileIdx < tiles.size(); ++tileIdx) {
        checkProcessingCancellation();
        const RectI center = tiles[tileIdx];
        const RectI restoredRegion = expandRect(center, kEawRestoreBorder, width, height);
        RectI region = expandRect(restoredRegion, kEawSupport, width, height);
        const RectI initialRegion = region;

        if (!singleFullBuffers) {
            packRegion(rgb, width, region, regionScratch);
            dev.write(*tileSrcBuf, regionScratch.size(), regionScratch.data());
        }

        dev.beginBatch();
        if (singleFullBuffers) {
            dev.dispatchNormalizeOpponent(
                *fullSrcBuf, *coarseBuf,
                width, region.x, region.y, region.width, region.height,
                model, opp3);
        } else {
            dev.dispatchNormalizeOpponent(
                *tileSrcBuf, *coarseBuf,
                region.width, 0, 0, region.width, region.height,
                model, opp3);
        }

        int remaining = kEawSupport;
        for (int scale = 0; scale < kEawDepth; ++scale) {
            const int step = 1 << scale;
            remaining -= 2 * step;
            const RectI nextRegion = expandRect(restoredRegion, remaining, width, height);
            const int offsetX = nextRegion.x - region.x;
            const int offsetY = nextRegion.y - region.y;
            const int restoredOffX = restoredRegion.x - nextRegion.x;
            const int restoredOffY = restoredRegion.y - nextRegion.y;
            uint32_t flags = 2u; // accumFiltered
            if (scale == 0) flags |= 4u; // resetFiltered
            if (scale == kEawDepth - 1) flags |= 8u; // addCoarse

            dev.dispatchFilterScale(
                *coarseBuf, *nextBuf, nullptr, filteredBuf.get(),
                region.width, region.height, nextRegion.width, nextRegion.height,
                offsetX, offsetY, step, invVar[scale],
                restoredOffX, restoredOffY, restoredRegion.width, restoredRegion.height,
                thresholds[scale], flags);

            std::swap(coarseBuf, nextBuf);
            region = nextRegion;
        }

        if (singleFullBuffers) {
            dev.dispatchInvOpponentAndDiff(
                *filteredBuf, *fullSrcBuf, *normBuf, *diffBuf,
                width, restoredRegion.x, restoredRegion.y,
                restoredRegion.width, restoredRegion.height,
                model, opp3);
        } else {
            dev.dispatchInvOpponentAndDiff(
                *filteredBuf, *tileSrcBuf, *normBuf, *diffBuf,
                initialRegion.width,
                restoredRegion.x - initialRegion.x, restoredRegion.y - initialRegion.y,
                restoredRegion.width, restoredRegion.height,
                model, opp3);
        }

        dev.dispatchGaussianBlurH(*diffBuf, *tmpBuf, restoredRegion.width, restoredRegion.height);
        dev.dispatchGaussianBlurV(*tmpBuf, *varBuf, restoredRegion.width, restoredRegion.height);

        const int centerOffX = center.x - restoredRegion.x;
        const int centerOffY = center.y - restoredRegion.y;
        if (singleFullBuffers) {
            dev.dispatchRestoreCenter(
                *normBuf, *varBuf, *fullOutBuf,
                restoredRegion.width, centerOffX, centerOffY, center.width, center.height,
                model, width, center.x, center.y);
        } else {
            dev.dispatchRestoreCenter(
                *normBuf, *varBuf, *tileOutBuf,
                restoredRegion.width, centerOffX, centerOffY, center.width, center.height,
                model, center.width, 0, 0);
        }

        if (!dev.endBatch()) {
            return false;
        }

        if (!singleFullBuffers) {
            const size_t centerFloats = static_cast<size_t>(center.width) * static_cast<size_t>(center.height) * 3u;
            tileOutScratch.resize(centerFloats);
            dev.read(*tileOutBuf, centerFloats, tileOutScratch.data());
            for (float v : tileOutScratch) {
                if (!std::isfinite(v)) {
                    lastGpuFilterOutcome() = {
                        GpuFailureKind::ProcessingError,
                        GpuBackendFault::FilterError,
                        "GPU C5 wavelet produced non-finite output"
                    };
                    return false;
                }
            }
            const size_t rowFloats = static_cast<size_t>(center.width) * 3u;
            for (int y = 0; y < center.height; ++y) {
                float* dstRow = stagedHostOutput.data() + (static_cast<size_t>(center.y + y) * width + center.x) * 3u;
                std::memcpy(dstRow, tileOutScratch.data() + static_cast<size_t>(y) * rowFloats, rowFloats * sizeof(float));
            }
        }
    }

    if (singleFullBuffers) {
        std::vector<float> fullCheck(fullImageFloats);
        dev.read(*fullOutBuf, fullImageFloats, fullCheck.data());
        for (float v : fullCheck) {
            if (!std::isfinite(v)) {
                lastGpuFilterOutcome() = {
                    GpuFailureKind::ProcessingError,
                    GpuBackendFault::FilterError,
                    "GPU C5 wavelet produced non-finite output"
                };
                return false;
            }
        }
        std::memcpy(outputRgb, fullCheck.data(), fullImageFloats * sizeof(float));
    } else {
        std::memcpy(outputRgb, stagedHostOutput.data(), fullImageFloats * sizeof(float));
    }
    return true;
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
        return runEawAnalyzeDevice(dev, rgb, width, height, model, patches, patchCount,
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
        return runEawFilterDevice(dev, rgb, width, height, model, guideSigma, thresholds, outputRgb);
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
