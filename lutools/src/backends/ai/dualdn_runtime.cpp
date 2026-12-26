#include "backends/ai/dualdn_runtime.h"
#include "backends/ai/dualdn_bridge.h"
#include "base/cpu_executor.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace sony2fuji::ai {
namespace {
using Clock = std::chrono::steady_clock;
enum class RawSlotStage { Free, Extracted, GpuReady };
struct RawSlot {
    RawSlotStage stage = RawSlotStage::Free;
    size_t tileIndex = 0;
    int top = 0;
    int left = 0;
    const float* resultPtr = nullptr;
};

enum class RgbSlotStage { Free, Filling, IspReady, GpuReady, Consuming };
struct RgbSlot {
    RgbSlotStage stage = RgbSlotStage::Free;
    size_t tileIndex = 0;
    int top = 0;
    int left = 0;
    std::vector<float> clean;
    std::vector<float> noisy;
    std::vector<float> noiseMap;
    float* skipPtr = nullptr;
    float* noisePtr = nullptr;
    const float* resultPtr = nullptr;
};
void validateNoise(const NoiseParameters& noise) {
    if (!std::isfinite(noise.k) || noise.k <= 0 || !std::isfinite(noise.b) || noise.b < 0)
        throw std::invalid_argument("invalid DualDn noise parameters");
}

// 网络在另一个线程上等显卡时，只有这个线程能问调用方要不要取消。不排队的显卡照旧一直等。
template <typename Ready>
std::unique_lock<std::mutex> lockWhenReady(std::mutex& mutex, std::condition_variable& changed, const NetworkGraph& graph,
                                           const AIExecution& execution, const Ready& ready) {
    std::unique_lock<std::mutex> lock(mutex);
    if (!execution.stopWaiting || !WebGpuTurn::needed(graph.backend())) {
        changed.wait(lock, ready);
        return lock;
    }
    while (!changed.wait_for(lock, std::chrono::milliseconds(50), ready)) {
        lock.unlock();
        if (execution.stopWaiting()) throw Cancelled();
        lock.lock();
    }
    return lock;
}

PackedBayer packedSource(const RAWBayerSource& source) {
    return packBayer({source.width, source.height, source.pixels, source.pattern, source.black, source.white});
}

void scatterPackedRawCore(const float* tileValues, int side, int halo,
                          int top, int left, int packedWidth, int packedHeight,
                          int offsetX, int offsetY,
                          float* mosaicOut, int sourceWidth, int sourceHeight) noexcept {
    const int core = side - 2 * halo;
    const size_t tilePlane = size_t(side) * side;
    const int yLimit = std::min(core, packedHeight - top);
    const int xLimit = std::min(core, packedWidth - left);
    for (int pyRel = 0; pyRel < yLimit; ++pyRel) {
        const int py = top + pyRel;
        const int sy0 = 2 * py - offsetY;
        const int sy1 = sy0 + 1;
        const bool validY0 = sy0 >= 0 && sy0 < sourceHeight;
        const bool validY1 = sy1 >= 0 && sy1 < sourceHeight;
        const size_t srcOffset = size_t(halo + pyRel) * side + halo;
        const float* c0 = tileValues + srcOffset;
        const float* c1 = tileValues + tilePlane + srcOffset;
        const float* c2 = tileValues + 2 * tilePlane + srcOffset;
        const float* c3 = tileValues + 3 * tilePlane + srcOffset;
        float* dstRow0 = validY0 ? (mosaicOut + size_t(sy0) * sourceWidth) : nullptr;
        float* dstRow1 = validY1 ? (mosaicOut + size_t(sy1) * sourceWidth) : nullptr;
        for (int pxRel = 0; pxRel < xLimit; ++pxRel) {
            const int px = left + pxRel;
            const int sx0 = 2 * px - offsetX;
            const int sx1 = sx0 + 1;
            const bool validX0 = sx0 >= 0 && sx0 < sourceWidth;
            const bool validX1 = sx1 >= 0 && sx1 < sourceWidth;
            if (dstRow0) {
                if (validX0) dstRow0[sx0] = c0[pxRel];
                if (validX1) dstRow0[sx1] = c1[pxRel];
            }
            if (dstRow1) {
                if (validX0) dstRow1[sx0] = c2[pxRel];
                if (validX1) dstRow1[sx1] = c3[pxRel];
            }
        }
    }
}

void scatterOfficialLinearCore(const float* resultValues, int side, int halo,
                               int canonicalTop, int canonicalLeft,
                               int offsetX, int offsetY,
                               float* outPlanes, int outWidth, int outHeight) noexcept {
    const int core = side - 2 * halo;
    const int yStart = std::max(0, offsetY - canonicalTop);
    const int yEnd = std::min(core, offsetY + outHeight - canonicalTop);
    const int xStart = std::max(0, offsetX - canonicalLeft);
    const int xEnd = std::min(core, offsetX + outWidth - canonicalLeft);
    if (yStart >= yEnd || xStart >= xEnd) return;
    const size_t tilePlane = size_t(side) * side;
    const size_t outPlane = size_t(outWidth) * outHeight;
    for (int c = 0; c < 3; ++c) {
        const float* srcBase = resultValues + size_t(c) * tilePlane;
        float* dstBase = outPlanes + size_t(c) * outPlane;
        for (int cy = yStart; cy < yEnd; ++cy) {
            const float* srcRow = srcBase + size_t(halo + cy) * side + halo;
            float* dstRow = dstBase + size_t(canonicalTop + cy - offsetY) * outWidth + (canonicalLeft - offsetX);
            for (int cx = xStart; cx < xEnd; ++cx) {
                dstRow[cx] = inverseRec709(srcRow[cx]);
            }
        }
    }
}
}

Progress cancellableWhileWaiting(const Progress& callback, AIExecution& execution) {
    if (!callback) return {};
    struct Last {
        const std::thread::id job = std::this_thread::get_id();
        size_t done = 0, total = 0;
        std::atomic<bool> cancelled{false};
    };
    const auto last = std::make_shared<Last>();
    const Progress progress = [callback, last](size_t done, size_t total) {
        last->done = done;
        last->total = total;
        if (!callback(done, total)) last->cancelled = true;
        return !last->cancelled;
    };
    execution.stopWaiting = [progress, last] {
        if (std::this_thread::get_id() == last->job) (void)progress(last->done, last->total);
        return last->cancelled.load();
    };
    return progress;
}

RAWBayerOverride denoiseRaw(const RAWBayerSource& source, const ModelPackage& package,
                            const NoiseParameters& noise, Backend backend, RuntimeReport& report,
                            const Progress& callback, AIExecution execution) {
    const Progress progress = cancellableWhileWaiting(callback, execution);
    validateNoise(noise);
    report = {};
    const auto start = Clock::now();
    auto packed = packedSource(source);
    NetworkGraph graph(package, GraphKind::Raw, backend, execution);
    report.backend = graph.backend(); report.fallbackReason = graph.fallbackReason();

    const int side = package.rawTileSize > 0 ? package.rawTileSize : package.tileSize;
    const int halo = package.rawHalo > 0 ? package.rawHalo : 128;
    const int core = side - 2 * halo;
    const int packedW = packed.tensor.width, packedH = packed.tensor.height;
    const int cols = (packedW + core - 1) / core;
    const int rows = (packedH + core - 1) / core;
    const size_t total = size_t(cols) * rows;
    const size_t packedPlane = size_t(packedW) * packedH;
    const size_t tilePlane = size_t(side) * side;

    if (progress && !progress(0, total)) throw Cancelled();

    std::vector<float> mosaic(size_t(source.width) * source.height);
    const bool usePipeline = total > 1 && CpuExecutor::budget() >= 2;
    if (!usePipeline) {
        for (size_t t = 0; t < total; ++t) {
            const int top = int(t / cols) * core;
            const int left = int(t % cols) * core;
            float* dst = graph.inputSlotData(0, 0);
            for (int c = 0; c < 4; ++c) {
                extractReflectedTilePlane(packed.tensor.values.data() + size_t(c) * packedPlane,
                                          packedW, packedH, top, left, side, halo, dst + size_t(c) * tilePlane);
            }
            *graph.inputSlotData(0, 1) = noise.k;
            *graph.inputSlotData(0, 2) = noise.b;
            const float* out = graph.runSlot(0);
            scatterPackedRawCore(out, side, halo, top, left, packedW, packedH,
                                 packed.offsetX, packed.offsetY,
                                 mosaic.data(), source.width, source.height);
            if (progress && !progress(t + 1, total)) throw Cancelled();
        }
        packed = {};
        report.seconds = std::chrono::duration<double>(Clock::now() - start).count();
        return {source.width, source.height, std::move(mosaic), {}};
    }

    constexpr int kSlots = 3;
    std::array<RawSlot, kSlots> slots;
    for (int s = 0; s < kSlots; ++s) {
        graph.inputSlotData(s, 0);
        *graph.inputSlotData(s, 1) = noise.k;
        *graph.inputSlotData(s, 2) = noise.b;
    }

    std::mutex mtx;
    std::condition_variable cvExtract, cvGpu, cvScatter;
    bool aborted = false;
    std::exception_ptr firstError;
    size_t nextTile = 0;

    auto failWith = [&](std::exception_ptr err) {
        std::lock_guard<std::mutex> lock(mtx);
        if (!firstError) firstError = err;
        aborted = true;
        cvExtract.notify_all();
        cvGpu.notify_all();
        cvScatter.notify_all();
    };

    std::thread extractThread([&] {
        try {
            for (;;) {
                size_t t = 0;
                int s = 0, top = 0, left = 0;
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    cvExtract.wait(lock, [&] {
                        return aborted || nextTile >= total || slots[nextTile % kSlots].stage == RawSlotStage::Free;
                    });
                    if (aborted || nextTile >= total) return;
                    t = nextTile++;
                    s = int(t % kSlots);
                    top = int(t / cols) * core;
                    left = int(t % cols) * core;
                    slots[s].tileIndex = t;
                    slots[s].top = top;
                    slots[s].left = left;
                }
                float* dst = graph.inputSlotData(s, 0);
                for (int c = 0; c < 4; ++c) {
                    extractReflectedTilePlane(packed.tensor.values.data() + size_t(c) * packedPlane,
                                              packedW, packedH, top, left, side, halo, dst + size_t(c) * tilePlane);
                }
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    slots[s].stage = RawSlotStage::Extracted;
                }
                cvGpu.notify_one();
            }
        } catch (...) {
            failWith(std::current_exception());
        }
    });

    std::thread gpuThread([&] {
        try {
            for (size_t t = 0; t < total; ++t) {
                const int s = int(t % kSlots);
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    cvGpu.wait(lock, [&] {
                        return aborted || (slots[s].stage == RawSlotStage::Extracted && slots[s].tileIndex == t);
                    });
                    if (aborted) return;
                }
                const float* resultPtr = graph.runSlot(s);
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    slots[s].resultPtr = resultPtr;
                    slots[s].stage = RawSlotStage::GpuReady;
                }
                cvScatter.notify_one();
            }
        } catch (...) {
            failWith(std::current_exception());
        }
    });

    struct JoinGuard {
        std::thread& a;
        std::thread& b;
        ~JoinGuard() {
            if (a.joinable()) a.join();
            if (b.joinable()) b.join();
        }
    } guard{extractThread, gpuThread};

    try {
        for (size_t t = 0; t < total; ++t) {
            const int s = int(t % kSlots);
            int top = 0, left = 0;
            const float* resultPtr = nullptr;
            {
                const auto lock = lockWhenReady(mtx, cvScatter, graph, execution, [&] {
                    return aborted || (slots[s].stage == RawSlotStage::GpuReady && slots[s].tileIndex == t);
                });
                if (aborted) break;
                top = slots[s].top;
                left = slots[s].left;
                resultPtr = slots[s].resultPtr;
            }
            scatterPackedRawCore(resultPtr, side, halo, top, left, packedW, packedH,
                                 packed.offsetX, packed.offsetY,
                                 mosaic.data(), source.width, source.height);
            {
                std::lock_guard<std::mutex> lock(mtx);
                slots[s].stage = RawSlotStage::Free;
            }
            cvExtract.notify_one();
            if (progress && !progress(t + 1, total)) throw Cancelled();
        }
    } catch (...) {
        failWith(std::current_exception());
    }
    if (extractThread.joinable()) extractThread.join();
    packed = {};
    if (gpuThread.joinable()) gpuThread.join();
    if (firstError) std::rethrow_exception(firstError);

    report.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    return {source.width, source.height, std::move(mosaic), {}};
}

Tensor denoiseRgb(const RAWBayerSource& source, const RAWBayerOverride& denoised,
                   const ModelPackage& package, const NoiseParameters& noise, Backend backend,
                   RGBOutput mode, RuntimeReport& report, const Progress& callback, AIExecution execution) {
    const Progress progress = cancellableWhileWaiting(callback, execution);
    validateNoise(noise);
    report = {};
    const auto start = Clock::now();
    auto packed = packedSource(source);
    const size_t sourcePixels = size_t(source.width) * source.height;
    if (mode != RGBOutput::CameraCorrection && mode != RGBOutput::OfficialLinear && mode != RGBOutput::BothForValidation)
        throw std::invalid_argument("invalid DualDn RGB output mode");
    if (denoised.width != source.width || denoised.height != source.height || denoised.normalizedMosaic.size() != sourcePixels ||
        !std::all_of(denoised.normalizedMosaic.begin(), denoised.normalizedMosaic.end(), [](float v) { return std::isfinite(v); }))
        throw std::invalid_argument("invalid DualDn denoised Bayer geometry");
    Tensor mosaics = pairBayerMosaics(packed, denoised.normalizedMosaic);
    const size_t plane = size_t(mosaics.width) * mosaics.height;
    packed.tensor.values.clear(); packed.tensor.values.shrink_to_fit();
    const std::array<float, 4> wb{source.whiteBalance[0], source.whiteBalance[packed.identities[1]],
                                 source.whiteBalance[2], source.whiteBalance[packed.identities[2]]};
    if (!std::all_of(wb.begin(), wb.end(), [](float v) { return std::isfinite(v) && v > 0; }))
        throw std::invalid_argument("invalid DualDn white balance");
    const auto matrix = officialCameraToXYZ(source);
    std::vector<float> matrixValues;
    for (const auto& row : matrix) matrixValues.insert(matrixValues.end(), row.begin(), row.end());
    const std::vector<float> wbValues(wb.begin(), wb.end());
    NetworkGraph isp(package, GraphKind::ISP, backend, execution);
    NetworkGraph rgb(package, GraphKind::RGB, backend, execution);
    report.backend = isp.backend() == rgb.backend() ? rgb.backend() : "ISP:" + isp.backend() + "/RGB:" + rgb.backend();
    report.fallbackReason = isp.fallbackReason().empty() ? rgb.fallbackReason() : isp.fallbackReason();

    const int side = package.tileSize;
    constexpr int halo = 64;
    const int core = side - 2 * halo;
    const int cols = (mosaics.width + core - 1) / core;
    const int rows = (mosaics.height + core - 1) / core;
    const size_t total = size_t(cols) * rows;
    const size_t tilePixels = size_t(side) * side;
    const int outputChannels = mode == RGBOutput::BothForValidation ? 6 : 3;

    if (progress && !progress(0, total)) throw Cancelled();

    Tensor output{source.width, source.height, outputChannels, std::vector<float>(size_t(outputChannels) * sourcePixels)};
    const int budget = CpuExecutor::budget();
    const int ispWorkers = (total > 1 && budget >= 2) ? (budget >= 4 ? 2 : 1) : 0;

    if (ispWorkers == 0) {
        std::vector<float> clean(tilePixels), noisy(tilePixels), noiseMap(tilePixels);
        BridgeScratch scratch;
        for (size_t t = 0; t < total; ++t) {
            const int top = int(t / cols) * core;
            const int left = int(t % cols) * core;
            extractReflectedTilePlane(mosaics.values.data(), mosaics.width, mosaics.height, top, left, side, halo, clean.data());
            extractReflectedTilePlane(mosaics.values.data() + plane, mosaics.width, mosaics.height, top, left, side, halo, noisy.data());
            for (size_t i = 0; i < tilePixels; ++i) {
                noiseMap[i] = std::sqrt(std::max(noise.k * noisy[i] + noise.b, 1e-7f));
            }
            float* skipDst = rgb.inputSlotData(0, 0);
            float* noiseDst = rgb.inputSlotData(0, 1);
            isp.runInto({clean.data(), wbValues.data(), matrixValues.data()}, skipDst, 0);
            isp.runInto({noiseMap.data(), wbValues.data(), matrixValues.data()}, noiseDst, 0);
            const float* resultPtr = rgb.runSlot(0);
            if (mode == RGBOutput::CameraCorrection || mode == RGBOutput::BothForValidation) {
                rgbCameraCorrectionScatter(clean.data(), noisy.data(), skipDst, resultPtr,
                    side, halo, wb, matrix, output.values.data(), source.width, source.height,
                    top, left, packed.offsetX, packed.offsetY, scratch);
            }
            if (mode == RGBOutput::OfficialLinear || mode == RGBOutput::BothForValidation) {
                const size_t planeOffset = mode == RGBOutput::BothForValidation ? 3 * sourcePixels : 0;
                scatterOfficialLinearCore(resultPtr, side, halo, top, left,
                    packed.offsetX, packed.offsetY, output.values.data() + planeOffset, source.width, source.height);
            }
            if (progress && !progress(t + 1, total)) throw Cancelled();
        }
        report.seconds = std::chrono::duration<double>(Clock::now() - start).count();
        return output;
    }

    const int kSlots = ispWorkers > 1 ? 4 : 3;
    std::vector<RgbSlot> slots(static_cast<size_t>(kSlots));
    for (int s = 0; s < kSlots; ++s) {
        slots[s].clean.resize(tilePixels);
        slots[s].noisy.resize(tilePixels);
        slots[s].noiseMap.resize(tilePixels);
        slots[s].skipPtr = rgb.inputSlotData(s, 0);
        slots[s].noisePtr = rgb.inputSlotData(s, 1);
    }

    std::unique_ptr<NetworkGraph> extraIsp;
    if (ispWorkers > 1) {
        extraIsp = std::make_unique<NetworkGraph>(package, GraphKind::ISP, backend, AIExecution{execution.device, nullptr});
    }

    std::mutex mtx;
    std::condition_variable cvIsp, cvGpu, cvBridge;
    bool aborted = false;
    std::exception_ptr firstError;
    size_t nextTile = 0;

    auto failWith = [&](std::exception_ptr err) {
        std::lock_guard<std::mutex> lock(mtx);
        if (!firstError) firstError = err;
        aborted = true;
        cvIsp.notify_all();
        cvGpu.notify_all();
        cvBridge.notify_all();
    };

    auto runIspWorker = [&](NetworkGraph* workerIsp) {
        try {
            for (;;) {
                size_t t = 0;
                int s = 0, top = 0, left = 0;
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    cvIsp.wait(lock, [&] {
                        return aborted || nextTile >= total || slots[nextTile % kSlots].stage == RgbSlotStage::Free;
                    });
                    if (aborted || nextTile >= total) return;
                    t = nextTile++;
                    s = int(t % kSlots);
                    top = int(t / cols) * core;
                    left = int(t % cols) * core;
                    slots[s].stage = RgbSlotStage::Filling;
                    slots[s].tileIndex = t;
                    slots[s].top = top;
                    slots[s].left = left;
                }
                auto& slot = slots[s];
                extractReflectedTilePlane(mosaics.values.data(), mosaics.width, mosaics.height,
                                          top, left, side, halo, slot.clean.data());
                extractReflectedTilePlane(mosaics.values.data() + plane, mosaics.width, mosaics.height,
                                          top, left, side, halo, slot.noisy.data());
                for (size_t i = 0; i < tilePixels; ++i) {
                    slot.noiseMap[i] = std::sqrt(std::max(noise.k * slot.noisy[i] + noise.b, 1e-7f));
                }
                workerIsp->runInto({slot.clean.data(), wbValues.data(), matrixValues.data()}, slot.skipPtr, 0);
                workerIsp->runInto({slot.noiseMap.data(), wbValues.data(), matrixValues.data()}, slot.noisePtr, 0);
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    slot.stage = RgbSlotStage::IspReady;
                }
                cvGpu.notify_one();
            }
        } catch (...) {
            failWith(std::current_exception());
        }
    };

    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(ispWorkers) + 1);
    workers.emplace_back(runIspWorker, &isp);
    if (ispWorkers > 1) {
        workers.emplace_back(runIspWorker, extraIsp.get());
    }
    workers.emplace_back([&] {
        try {
            for (size_t t = 0; t < total; ++t) {
                const int s = int(t % kSlots);
                {
                    std::unique_lock<std::mutex> lock(mtx);
                    cvGpu.wait(lock, [&] {
                        return aborted || (slots[s].stage == RgbSlotStage::IspReady && slots[s].tileIndex == t);
                    });
                    if (aborted) return;
                }
                const float* resultPtr = rgb.runSlot(s);
                {
                    std::lock_guard<std::mutex> lock(mtx);
                    slots[s].resultPtr = resultPtr;
                    slots[s].stage = RgbSlotStage::GpuReady;
                }
                cvBridge.notify_one();
            }
        } catch (...) {
            failWith(std::current_exception());
        }
    });

    struct WorkersJoinGuard {
        std::vector<std::thread>& list;
        ~WorkersJoinGuard() {
            for (auto& w : list) {
                if (w.joinable()) w.join();
            }
        }
    } joinGuard{workers};

    BridgeScratch scratch;
    try {
        for (size_t t = 0; t < total; ++t) {
            const int s = int(t % kSlots);
            int top = 0, left = 0;
            const float* resultPtr = nullptr;
            {
                const auto lock = lockWhenReady(mtx, cvBridge, rgb, execution, [&] {
                    return aborted || (slots[s].stage == RgbSlotStage::GpuReady && slots[s].tileIndex == t);
                });
                if (aborted) break;
                slots[s].stage = RgbSlotStage::Consuming;
                top = slots[s].top;
                left = slots[s].left;
                resultPtr = slots[s].resultPtr;
            }
            const auto& slot = slots[s];
            if (mode == RGBOutput::CameraCorrection || mode == RGBOutput::BothForValidation) {
                rgbCameraCorrectionScatter(slot.clean.data(), slot.noisy.data(), slot.skipPtr, resultPtr,
                    side, halo, wb, matrix, output.values.data(), source.width, source.height,
                    top, left, packed.offsetX, packed.offsetY, scratch);
            }
            if (mode == RGBOutput::OfficialLinear || mode == RGBOutput::BothForValidation) {
                const size_t planeOffset = mode == RGBOutput::BothForValidation ? 3 * sourcePixels : 0;
                scatterOfficialLinearCore(resultPtr, side, halo, top, left,
                    packed.offsetX, packed.offsetY, output.values.data() + planeOffset, source.width, source.height);
            }
            {
                std::lock_guard<std::mutex> lock(mtx);
                slots[s].stage = RgbSlotStage::Free;
            }
            cvIsp.notify_all();
            if (progress && !progress(t + 1, total)) throw Cancelled();
        }
    } catch (...) {
        failWith(std::current_exception());
    }
    for (auto& w : workers) {
        if (w.joinable()) w.join();
    }
    if (firstError) std::rethrow_exception(firstError);

    report.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    return output;
}
Tensor denoiseSceneRGB(const ImageData& source, float gain, const ModelPackage& package,
                       Backend backend, RuntimeReport& report, const Progress& callback, AIExecution execution) {
    const Progress progress = cancellableWhileWaiting(callback, execution);
    report = {};
    const auto start = Clock::now();
    auto graph = std::make_unique<NetworkGraph>(package,GraphKind::BlindRGB,backend,execution);
    report.backend = graph->backend(); report.fallbackReason = graph->fallbackReason();
    const TileGeometry geometry{
        package.blindRGBTileSize > 0 ? package.blindRGBTileSize : 640,
        package.blindRGBHalo > 0 ? package.blindRGBHalo : 64
    };
    auto run = [&] {
        return sceneRGBCorrection(source,gain,[&](const Tensor& tile) {
            const float* out = graph->runSlot(0, {tile.values.data()});
            const size_t count = size_t(tile.width) * size_t(tile.height) * 3;
            return Tensor{tile.width,tile.height,3,std::vector<float>(out, out + count)};
        },progress,geometry);
    };
    const auto result = run();
    report.seconds = std::chrono::duration<double>(Clock::now()-start).count();
    return result;
}
}
