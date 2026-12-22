#include "backends/gpu/metal/metal_denoise.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/filter_buffer_pool.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/metal/metal_denoise_shader.h"
#include "backends/gpu/common/metal_library_loader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <stdexcept>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

namespace sony2fuji::metal_detail {
struct CaptureSharpeningPipelines {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> loadLuma = nil;
    id<MTLComputePipelineState> blurH = nil;
    id<MTLComputePipelineState> blurV = nil;
    id<MTLComputePipelineState> maskGrad = nil;
    id<MTLComputePipelineState> maskApplyGuard = nil;
    id<MTLComputePipelineState> dualRatioSplit = nil;
    id<MTLComputePipelineState> mul = nil;
    id<MTLComputePipelineState> applyGain = nil;
    id<MTLComputePipelineState> sumMaskRows = nil;
    id<MTLBuffer> (*unwrapBuffer)(FilterBuffer&) = nullptr;
};

bool runMetalCaptureSharpeningBands(
    const CaptureSharpeningPipelines& pipes,
    FilterDevice& allocator,
    const CaptureSharpeningGpuRequest& request,
    CaptureSharpeningGpuResult* result);
}

namespace {

enum Kernel {
    SwtRows, SwtColumns, EnergyRows, Threshold, IswtColumns, IswtRows,
    Products, MeanRows, MeanColumns, Coefficients, Reconstruct,
    CsLoadLuma, CsBlurH, CsBlurV, CsMaskGrad, CsMaskApplyGuard,
    CsDualRatioSplit, CsMul, CsApplyGain, CsSumMaskRows, KernelCount
};

struct PipelineSet {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> defaultQueue = nil;
    std::array<id<MTLComputePipelineState>, KernelCount> pipelines{};
    bool ready = false;
};

PipelineSet buildPipelines(id<MTLDevice> device, id<MTLCommandQueue> queue) {
    PipelineSet set;
    if (!device || !queue) return set;
    set.device = device;
    set.defaultQueue = queue;
    MTLCompileOptions* options = sony2fuji::createSafeMetalCompileOptions(true);
    NSString* source = [NSString stringWithUTF8String:kDenoiseShaderSource];
    NSError* error = nil;
    auto loaded = sony2fuji::loadMetalLibraryForName(device, "denoise", source, options, &error);
    if (!loaded.library) {
        NSLog(@"RawLab denoise Metal compilation failed: %@", error);
        return set;
    }
    const char* names[] = {
        "swtRows", "swtColumns", "waveletEnergyRows", "waveletThreshold",
        "iswtColumns", "iswtRows", "guideProducts", "guideMeanRows", "guideMeanColumns",
        "guideCoefficients", "guideReconstruct",
        "csLoadLuma", "csBlurH", "csBlurV", "csMaskGrad", "csMaskApplyGuard",
        "csDualRatioSplit", "csMul", "csApplyGain", "csSumMaskRows"
    };
    for (int i = 0; i < KernelCount; ++i) {
        set.pipelines[i] = sony2fuji::makeMetalComputePipeline(
            device, loaded, [NSString stringWithUTF8String:names[i]], &error);
        if (!set.pipelines[i]) return set;
    }
    sony2fuji::commitMetalBinaryArchive(loaded);
    set.ready = true;
    return set;
}

PipelineSet& sharedPipelines() {
    static auto* const valuePtr = new PipelineSet();
    PipelineSet& value = *valuePtr;
    static std::once_flag once;
    std::call_once(once, [&] {
        @autoreleasepool {
            id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
            id<MTLCommandQueue> q = dev ? [dev newCommandQueue] : nil;
            value = buildPipelines(dev, q);
        }
    });
    return value;
}

struct MtlFilterBuffer final : public sony2fuji::FilterBuffer {
    id<MTLBuffer> mtlBuffer = nil;
    size_t capacity = 0;
};

struct BufferBinding {
    id<MTLBuffer> value;
    size_t offset = 0;
};

struct WaveletParams {
    uint32_t width, height, step, depth, level, window;
    float sigma, strength;
    uint32_t firmThreshold;
};
struct GuidedParams {
    uint32_t width, height, channels, radius;
    float epsilon;
};
static_assert(sizeof(WaveletParams) == 36 && offsetof(WaveletParams, firmThreshold) == 32 &&
              sizeof(GuidedParams) == 20, "Metal denoise parameter layout");

template<class Parameters>
bool encodeKernel(const PipelineSet& pipes, id<MTLComputeCommandEncoder> encoder, Kernel kernel,
                  const Parameters& params, size_t count, std::initializer_list<BufferBinding> buffers) {
    const auto pipeline = pipes.pipelines[kernel];
    if (!encoder || !pipeline) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    NSUInteger index = 1;
    for (const auto& buffer : buffers) {
        if (!buffer.value) return false;
        [encoder setBuffer:buffer.value offset:buffer.offset atIndex:index++];
    }
    [encoder dispatchThreads:MTLSizeMake(count, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(std::min<NSUInteger>(256, pipeline.maxTotalThreadsPerThreadgroup), 1, 1)];
    return true;
}

id<MTLBuffer> unwrapMtlBuffer(sony2fuji::FilterBuffer& buffer) {
    return static_cast<MtlFilterBuffer&>(buffer.underlying()).mtlBuffer;
}

bool finishCommand(id<MTLCommandBuffer> command, id<MTLBuffer> result, size_t count, float* output) {
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted) {
        sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::FilterError, "Metal denoise command buffer execution failed"};
        return false;
    }
    const auto* values = static_cast<const float*>(result.contents);
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(values[i])) {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::FilterError, "Metal denoise produced non-finite output"};
            return false;
        }
    }
    std::memcpy(output, values, count * sizeof(float));
    return true;
}

class MetalFilterDevice final : public sony2fuji::FilterDevice {
public:
    MetalFilterDevice(void* nativeDevice, void* nativeQueue) {
        @autoreleasepool {
            const auto& shared = sharedPipelines();
            id<MTLDevice> requestedDev = (__bridge id<MTLDevice>)nativeDevice;
            id<MTLCommandQueue> requestedQ = (__bridge id<MTLCommandQueue>)nativeQueue;
            if (requestedDev && shared.device && requestedDev.registryID == shared.device.registryID) {
                pipes_ = shared;
                if (requestedQ) queue_ = requestedQ;
                else queue_ = shared.defaultQueue;
            } else if (requestedDev) {
                queue_ = requestedQ ? requestedQ : [requestedDev newCommandQueue];
                pipes_ = buildPipelines(requestedDev, queue_);
            } else {
                pipes_ = shared;
                queue_ = shared.defaultQueue;
            }
        }
    }

    bool ready() const noexcept { return pipes_.ready && pipes_.device && queue_; }

    std::unique_ptr<sony2fuji::FilterContext> activate() override {
        return std::make_unique<sony2fuji::FilterContext>();
    }

    sony2fuji::FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        if (count == 0) count = 1;
        return pool_.acquire(count, input,
            [&](size_t floats, const float* src) -> sony2fuji::FilterBufferPtr {
                const size_t bytes = floats * sizeof(float);
                if (!pipes_.device || bytes > pipes_.device.maxBufferLength) {
                    throw sony2fuji::GpuCapabilityLimitError("Buffer exceeds Metal maxBufferLength");
                }
                auto buf = std::make_unique<MtlFilterBuffer>();
                buf->capacity = floats;
                buf->mtlBuffer = src
                    ? [pipes_.device newBufferWithBytes:src length:bytes options:MTLResourceStorageModeShared]
                    : [pipes_.device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
                if (!buf->mtlBuffer) {
                    throw std::runtime_error("Failed to allocate Metal filter buffer");
                }
                return buf;
            },
            [&](sony2fuji::FilterBuffer& buffer, size_t floats, const float* src) {
                auto& mb = static_cast<MtlFilterBuffer&>(buffer);
                if (src && floats > 0 && mb.mtlBuffer) {
                    std::memcpy(mb.mtlBuffer.contents, src, floats * sizeof(float));
                }
            });
    }

    void write(sony2fuji::FilterBuffer& buffer, size_t count, const float* input) override {
        if (!input || count == 0) return;
        id<MTLBuffer> mtl = unwrapMtlBuffer(buffer);
        if (mtl) std::memcpy(mtl.contents, input, count * sizeof(float));
    }

    void dispatch(sony2fuji::FilterParams, sony2fuji::FilterBuffer&, sony2fuji::FilterBuffer*,
                  sony2fuji::FilterBuffer&, sony2fuji::FilterBuffer*) override {
        throw std::runtime_error("Direct FilterStage dispatch not supported on MetalFilterDevice");
    }

    void read(sony2fuji::FilterBuffer& buffer, size_t count, float* output) override {
        if (!output || count == 0) return;
        id<MTLBuffer> mtl = unwrapMtlBuffer(buffer);
        if (mtl) std::memcpy(output, mtl.contents, count * sizeof(float));
    }

    void releaseIdleBuffers() override {
        pool_.releaseIdle();
    }

    void trimPool() override {
        pool_.trimIdleToBudget();
    }

    bool runWavelet(const float* input, int width, int height,
                    const sony2fuji::WaveletFilterSettings& settings, float* output) {
        if (!input || !output || width <= 0 || height <= 0 || (settings.depth != 4 && settings.depth != 6) ||
            width % (1 << settings.depth) || height % (1 << settings.depth)) return false;
        for (int i = 0; i < settings.depth; ++i) {
            if (!std::isfinite(settings.thresholdScale[i]) || settings.thresholdScale[i] < 0) return false;
            for (int d = 0; d < 3; ++d) {
                if (!std::isfinite(settings.sigma[i * 3 + d]) || settings.sigma[i * 3 + d] <= 0) return false;
            }
        }
        if (!ready()) return recordInitFailure();
        const size_t count = size_t(width) * height, bytes = count * sizeof(float);
        if (count > UINT32_MAX / 19 || bytes * (1 + 3 * settings.depth) > pipes_.device.maxBufferLength) {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability, "Wavelet tile exceeds Metal device limit"};
            return false;
        }
        auto source = allocate(count, input);
        auto low = allocate(count);
        auto high = allocate(count);
        auto energy = allocate(count);
        auto bands = allocate(count * (1 + 3 * settings.depth));
        id<MTLBuffer> sourceBuf = unwrapMtlBuffer(*source);
        id<MTLBuffer> lowBuf = unwrapMtlBuffer(*low);
        id<MTLBuffer> highBuf = unwrapMtlBuffer(*high);
        id<MTLBuffer> energyBuf = unwrapMtlBuffer(*energy);
        id<MTLBuffer> bandsBuf = unwrapMtlBuffer(*bands);

        id<MTLCommandBuffer> command = [queue_ commandBuffer];
        id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
        if (!encoder) return false;
        WaveletParams p{uint32_t(width), uint32_t(height), 0, uint32_t(settings.depth), 0, 0, 0, 0, 0};
        for (int level = 1; level <= settings.depth; ++level) {
            p.level = level;
            p.step = 1u << (level - 1);
            if (!encodeKernel(pipes_, encoder, SwtRows, p, count, {{level == 1 ? sourceBuf : bandsBuf}, {lowBuf}, {highBuf}}) ||
                !encodeKernel(pipes_, encoder, SwtColumns, p, count, {{lowBuf}, {highBuf}, {bandsBuf}})) {
                [encoder endEncoding];
                return false;
            }
        }
        for (int scale = 0; scale < settings.depth; ++scale) {
            p.level = settings.depth - scale;
            p.window = sony2fuji::waveletEnergyWindow(p.level, settings.luminance, settings.processingVersion);
            p.firmThreshold = sony2fuji::waveletUsesFirmThreshold(p.level, settings.luminance, settings.processingVersion);
            p.strength = settings.thresholdScale[scale];
            for (int direction = 0; direction < 3; ++direction) {
                p.sigma = settings.sigma[scale * 3 + direction];
                const BufferBinding band{bandsBuf, bytes * (1 + scale * 3 + direction)};
                if (!encodeKernel(pipes_, encoder, EnergyRows, p, count, {band, {energyBuf}}) ||
                    !encodeKernel(pipes_, encoder, Threshold, p, count, {band, {energyBuf}})) {
                    [encoder endEncoding];
                    return false;
                }
            }
        }
        for (int level = settings.depth; level > 0; --level) {
            p.level = level;
            p.step = 1u << (level - 1);
            if (!encodeKernel(pipes_, encoder, IswtColumns, p, count, {{bandsBuf}, {lowBuf}, {highBuf}}) ||
                !encodeKernel(pipes_, encoder, IswtRows, p, count, {{lowBuf}, {highBuf}, {bandsBuf}})) {
                [encoder endEncoding];
                return false;
            }
        }
        [encoder endEncoding];
        const bool ok = finishCommand(command, bandsBuf, count, output);
        source.reset();
        low.reset();
        high.reset();
        energy.reset();
        bands.reset();
        trimPool();
        return ok;
    }

    bool runGuided(const float* guide, const float* input, int width, int height,
                   int radius, float epsilon, float* output) {
        if (!guide || !input || !output || width <= 0 || height <= 0 || radius < 1 || radius > 32 ||
            !std::isfinite(epsilon) || epsilon <= 0) return false;
        if (!ready()) return recordInitFailure();
        const size_t count = size_t(width) * height, bytes = count * sizeof(float);
        if (count > UINT32_MAX / 17 || bytes * 17 > pipes_.device.maxBufferLength) {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability, "Guided filter tile exceeds Metal device limit"};
            return false;
        }
        auto guidance = allocate(count * 3, guide);
        auto source = allocate(count * 2, input);
        auto a = allocate(count * 17);
        auto b = allocate(count * 17);
        auto result = allocate(count * 2);
        id<MTLBuffer> guidanceBuf = unwrapMtlBuffer(*guidance);
        id<MTLBuffer> sourceBuf = unwrapMtlBuffer(*source);
        id<MTLBuffer> aBuf = unwrapMtlBuffer(*a);
        id<MTLBuffer> bBuf = unwrapMtlBuffer(*b);
        id<MTLBuffer> resultBuf = unwrapMtlBuffer(*result);

        id<MTLCommandBuffer> command = [queue_ commandBuffer];
        id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
        if (!encoder) return false;
        GuidedParams p{uint32_t(width), uint32_t(height), 17, uint32_t(radius), epsilon};
        if (!encodeKernel(pipes_, encoder, Products, p, count, {{guidanceBuf}, {sourceBuf}, {aBuf}}) ||
            !encodeKernel(pipes_, encoder, MeanRows, p, count * 17, {{aBuf}, {bBuf}}) ||
            !encodeKernel(pipes_, encoder, MeanColumns, p, count * 17, {{bBuf}, {aBuf}}) ||
            !encodeKernel(pipes_, encoder, Coefficients, p, count, {{aBuf}, {bBuf}})) {
            [encoder endEncoding];
            return false;
        }
        p.channels = 8;
        if (!encodeKernel(pipes_, encoder, MeanRows, p, count * 8, {{bBuf}, {aBuf}}) ||
            !encodeKernel(pipes_, encoder, MeanColumns, p, count * 8, {{aBuf}, {bBuf}}) ||
            !encodeKernel(pipes_, encoder, Reconstruct, p, count, {{guidanceBuf}, {bBuf}, {resultBuf}})) {
            [encoder endEncoding];
            return false;
        }
        [encoder endEncoding];
        const bool ok = finishCommand(command, resultBuf, count * 2, output);
        guidance.reset();
        source.reset();
        a.reset();
        b.reset();
        result.reset();
        trimPool();
        return ok;
    }

    bool runCaptureSharpening(const sony2fuji::CaptureSharpeningGpuRequest& request,
                              sony2fuji::CaptureSharpeningGpuResult* result) {
        if (!ready()) return recordInitFailure();
        sony2fuji::metal_detail::CaptureSharpeningPipelines csPipes;
        csPipes.device = pipes_.device;
        csPipes.queue = queue_;
        csPipes.loadLuma = pipes_.pipelines[CsLoadLuma];
        csPipes.blurH = pipes_.pipelines[CsBlurH];
        csPipes.blurV = pipes_.pipelines[CsBlurV];
        csPipes.maskGrad = pipes_.pipelines[CsMaskGrad];
        csPipes.maskApplyGuard = pipes_.pipelines[CsMaskApplyGuard];
        csPipes.dualRatioSplit = pipes_.pipelines[CsDualRatioSplit];
        csPipes.mul = pipes_.pipelines[CsMul];
        csPipes.applyGain = pipes_.pipelines[CsApplyGain];
        csPipes.sumMaskRows = pipes_.pipelines[CsSumMaskRows];
        csPipes.unwrapBuffer = &unwrapMtlBuffer;
        const bool ok = sony2fuji::metal_detail::runMetalCaptureSharpeningBands(csPipes, *this, request, result);
        trimPool();
        return ok;
    }

private:
    bool recordInitFailure() const {
        if (!pipes_.device) {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::NoAdapter, "No Metal GPU device available"};
        } else {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::FilterError, "Metal denoise pipeline initialization failed"};
        }
        return false;
    }

    PipelineSet pipes_;
    id<MTLCommandQueue> queue_ = nil;
    sony2fuji::FilterBufferPool pool_;
};

struct StandaloneMetalFilterState {
    std::mutex mutex;
    std::unique_ptr<MetalFilterDevice> device;
};

StandaloneMetalFilterState& standaloneState() {
    static auto* const state = new StandaloneMetalFilterState();
    return *state;
}

MetalFilterDevice& ensureScopedDevice(sony2fuji::FilterExecutionContext& ctx) {
    if (!ctx.device) {
        ctx.device = sony2fuji::createMetalFilterDevice(ctx.nativeDevice, ctx.nativeQueue);
    }
    return static_cast<MetalFilterDevice&>(*ctx.device);
}

}

namespace sony2fuji {

std::unique_ptr<FilterDevice> createMetalFilterDevice(void* nativeDevice, void* nativeQueue) {
    return std::make_unique<MetalFilterDevice>(nativeDevice, nativeQueue);
}

bool tryRunMetalWaveletFilter(FilterDevice& device, const float* input, int width, int height,
                              const WaveletFilterSettings& settings, float* output) {
    if (auto* metalDev = dynamic_cast<MetalFilterDevice*>(&device)) {
        return metalDev->runWavelet(input, width, height, settings, output);
    }
    return computeWaveletFilter(device, input, width, height, settings, output);
}

bool tryRunMetalGuidedFilter(FilterDevice& device, const float* guide, const float* input, int width, int height,
                             int radius, float epsilon, float* output) {
    if (auto* metalDev = dynamic_cast<MetalFilterDevice*>(&device)) {
        return metalDev->runGuided(guide, input, width, height, radius, epsilon, output);
    }
    return computeGuidedFilter(device, guide, input, width, height, radius, epsilon, output);
}

bool tryRunMetalCaptureSharpening(FilterDevice& device, const CaptureSharpeningGpuRequest& request,
                                  CaptureSharpeningGpuResult* result) {
    if (auto* metalDev = dynamic_cast<MetalFilterDevice*>(&device)) {
        return metalDev->runCaptureSharpening(request, result);
    }
    return computeCaptureSharpening(device, request, result);
}

bool metalCaptureSharpening(const CaptureSharpeningGpuRequest& request, CaptureSharpeningGpuResult* result) {
    @try {
        @autoreleasepool {
            try {
                if (auto* scoped = ScopedFilterContext::current()) {
                    return ensureScopedDevice(*scoped).runCaptureSharpening(request, result);
                }
                auto& st = standaloneState();
                std::lock_guard<std::mutex> lock(st.mutex);
                if (!st.device) st.device = std::make_unique<MetalFilterDevice>(nullptr, nullptr);
                return st.device->runCaptureSharpening(request, result);
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc&) {
                throw;
            } catch (const GpuCapabilityLimitError& error) {
                lastGpuFilterOutcome() = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
                return false;
            } catch (const std::exception& error) {
                lastGpuFilterOutcome() = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, error.what()};
                return false;
            } catch (...) {
                return false;
            }
        }
    } @catch (NSException*) {
        return false;
    }
}

bool metalWaveletFilter(const float* input, int width, int height,
                        const WaveletFilterSettings& settings, float* output) {
    @try {
        @autoreleasepool {
            try {
                if (auto* scoped = ScopedFilterContext::current()) {
                    return ensureScopedDevice(*scoped).runWavelet(input, width, height, settings, output);
                }
                auto& st = standaloneState();
                std::lock_guard<std::mutex> lock(st.mutex);
                if (!st.device) st.device = std::make_unique<MetalFilterDevice>(nullptr, nullptr);
                return st.device->runWavelet(input, width, height, settings, output);
            } catch (const std::exception& error) {
                lastGpuFilterOutcome() = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, error.what()};
                return false;
            } catch (...) {
                return false;
            }
        }
    } @catch (NSException*) {
        return false;
    }
}

bool metalGuidedFilter(const float* guide, const float* input, int width, int height,
                       int radius, float epsilon, float* output) {
    @try {
        @autoreleasepool {
            try {
                if (auto* scoped = ScopedFilterContext::current()) {
                    return ensureScopedDevice(*scoped).runGuided(guide, input, width, height, radius, epsilon, output);
                }
                auto& st = standaloneState();
                std::lock_guard<std::mutex> lock(st.mutex);
                if (!st.device) st.device = std::make_unique<MetalFilterDevice>(nullptr, nullptr);
                return st.device->runGuided(guide, input, width, height, radius, epsilon, output);
            } catch (const std::exception& error) {
                lastGpuFilterOutcome() = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, error.what()};
                return false;
            } catch (...) {
                return false;
            }
        }
    } @catch (NSException*) {
        return false;
    }
}

void metalReleaseIdleStandaloneBuffers() noexcept {
    try {
        auto& st = standaloneState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (st.device) st.device->releaseIdleBuffers();
    } catch (...) {
    }
}

}
