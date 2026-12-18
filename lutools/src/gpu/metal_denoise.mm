#include "metal_denoise.h"
#include "compute_denoise.h"
#include "denoise.h"
#include "eaw_gpu.h"
#include "filter_buffer_pool.h"
#include "metal_denoise_shader.h"
#include "metal_eaw_shader.h"
#include "metal_library_loader.h"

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

namespace {

enum Kernel {
    SwtRows, SwtColumns, EnergyRows, Threshold, IswtColumns, IswtRows,
    Products, MeanRows, MeanColumns, Coefficients, Reconstruct, KernelCount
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
        "guideCoefficients", "guideReconstruct"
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
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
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
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const state = new StandaloneMetalFilterState();
    return *state;
}

MetalFilterDevice& ensureScopedDevice(sony2fuji::FilterExecutionContext& ctx) {
    if (!ctx.device) {
        ctx.device = sony2fuji::createMetalFilterDevice(ctx.nativeDevice, ctx.nativeQueue);
    }
    return static_cast<MetalFilterDevice&>(*ctx.device);
}

enum EawKernel {
    EawNormalizeOpponent,
    EawFilterScale,
    EawEnergyReduce1,
    EawEnergyReduce2,
    EawExtractPatch,
    EawInvOpponentAndDiff,
    EawGaussianBlurH,
    EawGaussianBlurV,
    EawRestoreCenter,
    EawKernelCount
};

struct EawPipelineSet {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> defaultQueue = nil;
    std::array<id<MTLComputePipelineState>, EawKernelCount> pipelines{};
    bool ready = false;
};

EawPipelineSet buildEawPipelines(id<MTLDevice> device, id<MTLCommandQueue> queue) {
    EawPipelineSet set;
    if (!device || !queue) return set;
    set.device = device;
    set.defaultQueue = queue;
    MTLCompileOptions* options = sony2fuji::createSafeMetalCompileOptions(true);
    NSString* source = [NSString stringWithUTF8String:kMetalEawShaderSource];
    NSError* error = nil;
    auto loaded = sony2fuji::loadMetalLibraryForName(device, "eaw_denoise", source, options, &error);
    if (!loaded.library) {
        NSLog(@"RawLab EAW Metal compilation failed: %@", error);
        return set;
    }
    const char* names[] = {
        "eawNormalizeOpponent",
        "eawFilterScale",
        "eawEnergyReduce1",
        "eawEnergyReduce2",
        "eawExtractPatch",
        "eawInvOpponentAndDiff",
        "eawGaussianBlurH",
        "eawGaussianBlurV",
        "eawRestoreCenter"
    };
    for (int i = 0; i < EawKernelCount; ++i) {
        set.pipelines[i] = sony2fuji::makeMetalComputePipeline(
            device, loaded, [NSString stringWithUTF8String:names[i]], &error);
        if (!set.pipelines[i]) return set;
    }
    sony2fuji::commitMetalBinaryArchive(loaded);
    set.ready = true;
    return set;
}

EawPipelineSet& sharedEawPipelines() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const valuePtr = new EawPipelineSet();
    EawPipelineSet& value = *valuePtr;
    static std::once_flag once;
    std::call_once(once, [&] {
        @autoreleasepool {
            id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
            id<MTLCommandQueue> q = dev ? [dev newCommandQueue] : nil;
            value = buildEawPipelines(dev, q);
        }
    });
    return value;
}

class MetalEawDevice final : public sony2fuji::EawDevice {
public:
    MetalEawDevice(void* nativeDevice, void* nativeQueue) {
        @autoreleasepool {
            const auto& shared = sharedEawPipelines();
            id<MTLDevice> requestedDev = (__bridge id<MTLDevice>)nativeDevice;
            id<MTLCommandQueue> requestedQ = (__bridge id<MTLCommandQueue>)nativeQueue;
            if (requestedDev && shared.device && requestedDev.registryID == shared.device.registryID) {
                pipes_ = shared;
                queue_ = requestedQ ? requestedQ : shared.defaultQueue;
            } else if (requestedDev) {
                queue_ = requestedQ ? requestedQ : [requestedDev newCommandQueue];
                pipes_ = buildEawPipelines(requestedDev, queue_);
            } else {
                pipes_ = shared;
                queue_ = shared.defaultQueue;
            }
            if (!pipes_.device) {
                throw sony2fuji::GpuUnavailableError("No Metal GPU device available for C5 EAW");
            }
            if (!pipes_.ready || !queue_) {
                throw std::runtime_error("Metal C5 EAW pipeline initialization failed");
            }
            dummyBuf_ = [pipes_.device newBufferWithLength:sizeof(float) options:MTLResourceStorageModeShared];
            if (!dummyBuf_) {
                throw std::runtime_error("Failed to allocate Metal C5 EAW dummy buffer");
            }
        }
    }

    std::unique_ptr<sony2fuji::FilterContext> activate() override {
        return std::make_unique<sony2fuji::FilterContext>();
    }

    size_t maxBufferFloats() const override {
        if (!pipes_.device) return 0;
        const uint64_t cap = std::min<uint64_t>(pipes_.device.maxBufferLength / sizeof(float), UINT32_MAX / 4u);
        return static_cast<size_t>(cap);
    }

    void releaseIdleBuffers() override {
        pool_.releaseIdle();
    }

    void trimPool() override {
        pool_.trimIdleToBudget();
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
                    throw std::runtime_error("Failed to allocate Metal C5 EAW buffer");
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

    void read(sony2fuji::FilterBuffer& buffer, size_t count, float* output) override {
        if (!output || count == 0) return;
        id<MTLBuffer> mtl = unwrapMtlBuffer(buffer);
        if (mtl) std::memcpy(output, mtl.contents, count * sizeof(float));
    }

    void beginBatch() override {
        @autoreleasepool {
            batchFailed_ = false;
            batchCmd_ = [queue_ commandBuffer];
            batchEnc_ = batchCmd_ ? [batchCmd_ computeCommandEncoder] : nil;
            if (!batchCmd_ || !batchEnc_) {
                batchFailed_ = true;
            }
        }
    }

    bool endBatch() override {
        @autoreleasepool {
            if (batchEnc_) {
                [batchEnc_ endEncoding];
                batchEnc_ = nil;
            }
            if (!batchCmd_ || batchFailed_) {
                batchCmd_ = nil;
                sony2fuji::lastGpuFilterOutcome() = {
                    sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::FilterError,
                    "Metal C5 EAW command encoding failed"
                };
                return false;
            }
            [batchCmd_ commit];
            [batchCmd_ waitUntilCompleted];
            const bool ok = batchCmd_.status == MTLCommandBufferStatusCompleted;
            batchCmd_ = nil;
            if (!ok) {
                sony2fuji::lastGpuFilterOutcome() = {
                    sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::FilterError,
                    "Metal C5 EAW command buffer execution failed"
                };
            }
            return ok;
        }
    }

    void dispatchNormalizeOpponent(
        sony2fuji::FilterBuffer& srcRgb, sony2fuji::FilterBuffer& coarse,
        int srcWidth, int regionX, int regionY, int regionW, int regionH,
        const sony2fuji::EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.outWidth = uint32_t(regionW);
        p.outHeight = uint32_t(regionH);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        const size_t count = size_t(regionW) * size_t(regionH);
        encodeThreads(EawNormalizeOpponent, p, count, {unwrapMtlBuffer(srcRgb), unwrapMtlBuffer(coarse)});
    }

    void dispatchFilterScale(
        sony2fuji::FilterBuffer& coarse, sony2fuji::FilterBuffer& next,
        sony2fuji::FilterBuffer* detail, sony2fuji::FilterBuffer* filtered,
        int inW, int inH, int outW, int outH,
        int offsetX, int offsetY, int step, const float invVar[3],
        int restoredOffsetX, int restoredOffsetY, int restoredW, int restoredH,
        const float thresholds[3], uint32_t flags) override
    {
        sony2fuji::EawShaderParams p{};
        p.inWidth = uint32_t(inW);
        p.inHeight = uint32_t(inH);
        p.outWidth = uint32_t(outW);
        p.outHeight = uint32_t(outH);
        p.offsetX = offsetX;
        p.offsetY = offsetY;
        p.step = uint32_t(step);
        p.restoredOffsetX = restoredOffsetX;
        p.restoredOffsetY = restoredOffsetY;
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        p.flags = flags;
        for (int c = 0; c < 3; ++c) {
            p.invVar[c] = invVar[c];
            p.thresholds[c] = thresholds[c];
        }
        const size_t count = size_t(outW) * size_t(outH);
        encodeThreads(EawFilterScale, p, count, {
            unwrapMtlBuffer(coarse),
            unwrapMtlBuffer(next),
            detail ? unwrapMtlBuffer(*detail) : dummyBuf_,
            filtered ? unwrapMtlBuffer(*filtered) : dummyBuf_
        });
    }

    void dispatchEnergyReduce(
        sony2fuji::FilterBuffer& detail, sony2fuji::FilterBuffer& partial, sony2fuji::FilterBuffer& tileEnergyOut,
        int detailW, int detailH, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        size_t outFloatOffset) override
    {
        (void)detailH;
        const uint32_t count = uint32_t(centerW) * uint32_t(centerH);
        const uint32_t numWg = (count + 127u) / 128u;
        sony2fuji::EawShaderParams p1{};
        p1.inWidth = uint32_t(detailW);
        p1.outWidth = uint32_t(centerW);
        p1.offsetX = centerOffsetX;
        p1.offsetY = centerOffsetY;
        p1.count = count;
        encodeGroups(EawEnergyReduce1, p1, numWg, {unwrapMtlBuffer(detail), unwrapMtlBuffer(partial)});

        sony2fuji::EawShaderParams p2{};
        p2.count = numWg;
        p2.extra = static_cast<uint32_t>(outFloatOffset);
        encodeGroups(EawEnergyReduce2, p2, 1u, {unwrapMtlBuffer(partial), unwrapMtlBuffer(tileEnergyOut)});
    }

    void dispatchExtractPatch(
        sony2fuji::FilterBuffer& detail, sony2fuji::FilterBuffer& patchOut,
        int detailW, int srcOffsetX, int srcOffsetY,
        int dstOffsetX, int dstOffsetY, int copyW, int copyH,
        size_t patchBaseFloats) override
    {
        sony2fuji::EawShaderParams p{};
        p.inWidth = uint32_t(detailW);
        p.outWidth = uint32_t(copyW);
        p.outHeight = uint32_t(copyH);
        p.offsetX = srcOffsetX;
        p.offsetY = srcOffsetY;
        p.outBaseX = uint32_t(dstOffsetX);
        p.outBaseY = uint32_t(dstOffsetY);
        p.extra = static_cast<uint32_t>(patchBaseFloats);
        const size_t count = size_t(copyW) * size_t(copyH);
        encodeThreads(EawExtractPatch, p, count, {unwrapMtlBuffer(detail), unwrapMtlBuffer(patchOut)});
    }

    void dispatchInvOpponentAndDiff(
        sony2fuji::FilterBuffer& filtered, sony2fuji::FilterBuffer& srcRgb,
        sony2fuji::FilterBuffer& normOut, sony2fuji::FilterBuffer& diffOut,
        int srcWidth, int regionX, int regionY, int restoredW, int restoredH,
        const sony2fuji::EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        const size_t count = size_t(restoredW) * size_t(restoredH);
        encodeThreads(EawInvOpponentAndDiff, p, count, {
            unwrapMtlBuffer(filtered), unwrapMtlBuffer(srcRgb),
            unwrapMtlBuffer(normOut), unwrapMtlBuffer(diffOut)
        });
    }

    void dispatchGaussianBlurH(
        sony2fuji::FilterBuffer& diffIn, sony2fuji::FilterBuffer& tmpOut,
        int width, int height) override
    {
        sony2fuji::EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        const size_t count = size_t(width) * size_t(height);
        encodeThreads(EawGaussianBlurH, p, count, {unwrapMtlBuffer(diffIn), unwrapMtlBuffer(tmpOut)});
    }

    void dispatchGaussianBlurV(
        sony2fuji::FilterBuffer& tmpIn, sony2fuji::FilterBuffer& varOut,
        int width, int height) override
    {
        sony2fuji::EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        const size_t count = size_t(width) * size_t(height);
        encodeThreads(EawGaussianBlurV, p, count, {unwrapMtlBuffer(tmpIn), unwrapMtlBuffer(varOut)});
    }

    void dispatchRestoreCenter(
        sony2fuji::FilterBuffer& normIn, sony2fuji::FilterBuffer& varIn, sony2fuji::FilterBuffer& centerOut,
        int restoredW, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        const sony2fuji::EawGpuModel& model, int outWidth, int outX, int outY) override
    {
        const float zeroOpp[3]{};
        auto p = makeBaseParams(model, zeroOpp);
        p.restoredWidth = uint32_t(restoredW);
        p.outWidth = uint32_t(centerW);
        p.outHeight = uint32_t(centerH);
        p.offsetX = centerOffsetX;
        p.offsetY = centerOffsetY;
        p.outStrideWidth = uint32_t(outWidth);
        p.outBaseX = uint32_t(outX);
        p.outBaseY = uint32_t(outY);
        const size_t count = size_t(centerW) * size_t(centerH);
        encodeThreads(EawRestoreCenter, p, count, {
            unwrapMtlBuffer(normIn), unwrapMtlBuffer(varIn), unwrapMtlBuffer(centerOut)
        });
    }

private:
    static sony2fuji::EawShaderParams makeBaseParams(const sony2fuji::EawGpuModel& model, const float opp3[3]) {
        sony2fuji::EawShaderParams p{};
        for (int c = 0; c < 3; ++c) {
            p.normA[c] = model.a[c];
            p.normB[c] = model.b[c];
            p.normR[c] = model.r[c];
            p.sqrtB[c] = model.sqrtB[c];
            p.opp[c] = opp3[c];
        }
        return p;
    }

    void encodeThreads(EawKernel kernel, const sony2fuji::EawShaderParams& params, size_t count,
                       std::initializer_list<id<MTLBuffer>> buffers) {
        if (count == 0 || batchFailed_ || !batchEnc_) return;
        const auto pipeline = pipes_.pipelines[kernel];
        if (!pipeline) { batchFailed_ = true; return; }
        [batchEnc_ setComputePipelineState:pipeline];
        [batchEnc_ setBytes:&params length:sizeof(params) atIndex:0];
        NSUInteger idx = 1;
        for (id<MTLBuffer> buf : buffers) {
            if (!buf) { batchFailed_ = true; return; }
            [batchEnc_ setBuffer:buf offset:0 atIndex:idx++];
        }
        [batchEnc_ dispatchThreads:MTLSizeMake(count, 1, 1)
             threadsPerThreadgroup:MTLSizeMake(std::min<NSUInteger>(128, pipeline.maxTotalThreadsPerThreadgroup), 1, 1)];
    }

    void encodeGroups(EawKernel kernel, const sony2fuji::EawShaderParams& params, uint32_t numGroups,
                      std::initializer_list<id<MTLBuffer>> buffers) {
        if (numGroups == 0 || batchFailed_ || !batchEnc_) return;
        const auto pipeline = pipes_.pipelines[kernel];
        if (!pipeline) { batchFailed_ = true; return; }
        [batchEnc_ setComputePipelineState:pipeline];
        [batchEnc_ setBytes:&params length:sizeof(params) atIndex:0];
        NSUInteger idx = 1;
        for (id<MTLBuffer> buf : buffers) {
            if (!buf) { batchFailed_ = true; return; }
            [batchEnc_ setBuffer:buf offset:0 atIndex:idx++];
        }
        [batchEnc_ dispatchThreadgroups:MTLSizeMake(numGroups, 1, 1)
                  threadsPerThreadgroup:MTLSizeMake(128, 1, 1)];
    }

    EawPipelineSet pipes_;
    id<MTLCommandQueue> queue_ = nil;
    id<MTLBuffer> dummyBuf_ = nil;
    id<MTLCommandBuffer> batchCmd_ = nil;
    id<MTLComputeCommandEncoder> batchEnc_ = nil;
    bool batchFailed_ = false;
    sony2fuji::FilterBufferPool pool_;
};

} // namespace

namespace sony2fuji {

std::unique_ptr<FilterDevice> createMetalFilterDevice(void* nativeDevice, void* nativeQueue) {
    return std::make_unique<MetalFilterDevice>(nativeDevice, nativeQueue);
}

std::unique_ptr<EawDevice> createMetalEawDevice(void* nativeDevice, void* nativeQueue) {
    return std::make_unique<MetalEawDevice>(nativeDevice, nativeQueue);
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

} // namespace sony2fuji
