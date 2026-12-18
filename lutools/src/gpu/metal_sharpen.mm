#include "metal_sharpen.h"
#include "denoise.h"
#include "filter_buffer_pool.h"
#include "metal_library_loader.h"
#include "metal_sharpen_shader.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#ifdef SONY2FUJI_TEST_P3_READBACK
namespace sony2fuji { void testNoiseAwareSharpenReadback(float* values, size_t count); }
#endif

namespace {
enum Kernel { Gradients, MeanRows, MeanColumns, Initial, Relax, Project, Output, KernelCount };

struct Context {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    std::array<id<MTLComputePipelineState>, KernelCount> pipelines{};
    std::mutex poolMutex;
    sony2fuji::FilterBufferPool pool{16 * 1024 * 1024};
    bool ready = false;
};

struct SharpenBuffer final : public sony2fuji::FilterBuffer {
    id<MTLBuffer> mtlBuffer = nil;
};

// context() 第一次调用会创建 Metal 设备并编译着色器；空闲回收只处理已经用过的上下文。
std::atomic<bool> contextUsed{false};

Context& context() {
    contextUsed.store(true, std::memory_order_release);
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const valuePtr = new Context();
    Context& value = *valuePtr;
    static std::once_flag once;
    std::call_once(once, [&] {
        @autoreleasepool {
            value.device = MTLCreateSystemDefaultDevice();
            value.queue = [value.device newCommandQueue];
            if (!value.device || !value.queue) return;
            MTLCompileOptions* options = sony2fuji::createSafeMetalCompileOptions(true);
            NSString* source = [NSString stringWithUTF8String:kNoiseAwareSharpenShader];
            NSError* error = nil;
            auto loaded = sony2fuji::loadMetalLibraryForName(value.device, "sharpen", source, options, &error);
            if (!loaded.library) {
                NSLog(@"RawLab P3 Metal compilation failed: %@", error);
                return;
            }
            const char* names[] = {
                "sharpenGradients", "sharpenMeanRows", "sharpenMeanColumns",
                "sharpenInitial", "sharpenRelax", "sharpenProject", "sharpenOutput"
            };
            for (int i = 0; i < KernelCount; ++i) {
                value.pipelines[i] = sony2fuji::makeMetalComputePipeline(
                    value.device, loaded, [NSString stringWithUTF8String:names[i]], &error);
                if (!value.pipelines[i]) return;
            }
            sony2fuji::commitMetalBinaryArchive(loaded);
            value.ready = true;
        }
    });
    return value;
}

struct Params { uint32_t width, height; float amount; };
static_assert(sizeof(Params) == 12, "P3 Metal parameter layout");

sony2fuji::FilterBufferPtr acquireBuffer(Context& ctx, size_t floats, const void* source = nullptr) {
    if (floats == 0 || floats > SIZE_MAX / sizeof(float) || floats * sizeof(float) > ctx.device.maxBufferLength) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(ctx.poolMutex);
    return ctx.pool.acquire(
        floats, static_cast<const float*>(source),
        [&](size_t capFloats, const float* src) -> sony2fuji::FilterBufferPtr {
            const size_t bytes = capFloats * sizeof(float);
            id<MTLBuffer> mtl = src
                ? [ctx.device newBufferWithBytes:src length:bytes options:MTLResourceStorageModeShared]
                : [ctx.device newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            if (!mtl) return nullptr;
            auto b = std::make_unique<SharpenBuffer>();
            b->mtlBuffer = mtl;
            return b;
        },
        [&](sony2fuji::FilterBuffer& buffer, size_t countFloats, const float* src) {
            auto& sb = static_cast<SharpenBuffer&>(buffer);
            if (src && countFloats > 0 && sb.mtlBuffer) {
                std::memcpy(sb.mtlBuffer.contents, src, countFloats * sizeof(float));
            }
        });
}

id<MTLBuffer> unwrapSharpenBuffer(const sony2fuji::FilterBufferPtr& ptr) {
    return ptr ? static_cast<SharpenBuffer&>(ptr->underlying()).mtlBuffer : nil;
}

bool encode(Context& ctx, id<MTLCommandBuffer> command, Kernel kernel, const Params& params,
            std::initializer_list<id<MTLBuffer>> buffers) {
    auto encoder = [command computeCommandEncoder];
    const auto pipeline = ctx.pipelines[kernel];
    if (!encoder || !pipeline) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    NSUInteger index = 1;
    for (auto buffer : buffers) {
        if (!buffer) { [encoder endEncoding]; return false; }
        [encoder setBuffer:buffer offset:0 atIndex:index++];
    }
    [encoder dispatchThreads:MTLSizeMake(size_t(params.width) * params.height, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(std::min<NSUInteger>(256, pipeline.maxTotalThreadsPerThreadgroup), 1, 1)];
    [encoder endEncoding];
    return true;
}

bool filter(const float* rgb, const float* luma, const float* residual, const float* noise,
            int width, int height, float amount, float* output) {
    if (!rgb || !luma || !residual || !noise || !output || width < 1 || height < 1 ||
        !std::isfinite(amount) || amount <= 0 || amount > 2 || uint64_t(width) * height > UINT32_MAX / 4) {
        sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability, "Sharpen tile dimensions exceed Metal limit"};
        return false;
    }
    auto& ctx = context();
    if (!ctx.ready) {
        if (!ctx.device) {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::NoAdapter, "No Metal GPU device available"};
        } else {
            sony2fuji::lastGpuFilterOutcome() = {sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::FilterError, "Metal sharpen pipeline initialization failed"};
        }
        return false;
    }
    const size_t count = size_t(width) * height, bytes = count * sizeof(float);
    auto source = acquireBuffer(ctx, 3 * count, rgb);
    auto y = acquireBuffer(ctx, count, luma);
    auto high = acquireBuffer(ctx, count, residual);
    auto variance = acquireBuffer(ctx, count, noise);
    auto stats = acquireBuffer(ctx, 4 * count);
    auto rows = acquireBuffer(ctx, 8 * count);
    auto means = acquireBuffer(ctx, 4 * count);
    auto initial = acquireBuffer(ctx, 4 * count);
    auto flags = acquireBuffer(ctx, count);
    auto a = acquireBuffer(ctx, 4 * count);
    auto b = acquireBuffer(ctx, 4 * count);
    auto result = acquireBuffer(ctx, 3 * count);
    if (!unwrapSharpenBuffer(source) || !unwrapSharpenBuffer(y) || !unwrapSharpenBuffer(high) ||
        !unwrapSharpenBuffer(variance) || !unwrapSharpenBuffer(stats) || !unwrapSharpenBuffer(rows) ||
        !unwrapSharpenBuffer(means) || !unwrapSharpenBuffer(initial) || !unwrapSharpenBuffer(flags) ||
        !unwrapSharpenBuffer(a) || !unwrapSharpenBuffer(b) || !unwrapSharpenBuffer(result)) {
        return false;
    }
    auto command = [ctx.queue commandBuffer];
    if (!command) return false;
    const Params p{uint32_t(width), uint32_t(height), amount};
    id<MTLBuffer> srcBuf = unwrapSharpenBuffer(source);
    id<MTLBuffer> yBuf = unwrapSharpenBuffer(y);
    id<MTLBuffer> highBuf = unwrapSharpenBuffer(high);
    id<MTLBuffer> varBuf = unwrapSharpenBuffer(variance);
    id<MTLBuffer> statsBuf = unwrapSharpenBuffer(stats);
    id<MTLBuffer> rowsBuf = unwrapSharpenBuffer(rows);
    id<MTLBuffer> meansBuf = unwrapSharpenBuffer(means);
    id<MTLBuffer> initBuf = unwrapSharpenBuffer(initial);
    id<MTLBuffer> flagsBuf = unwrapSharpenBuffer(flags);
    id<MTLBuffer> aBuf = unwrapSharpenBuffer(a);
    id<MTLBuffer> bBuf = unwrapSharpenBuffer(b);
    id<MTLBuffer> resBuf = unwrapSharpenBuffer(result);
    if (!encode(ctx, command, Gradients, p, {yBuf, highBuf, statsBuf}) ||
        !encode(ctx, command, MeanRows, p, {statsBuf, rowsBuf}) ||
        !encode(ctx, command, MeanColumns, p, {rowsBuf, meansBuf}) ||
        !encode(ctx, command, Initial, p, {srcBuf, yBuf, highBuf, varBuf, statsBuf, meansBuf, initBuf, flagsBuf}) ||
        !encode(ctx, command, Relax, p, {srcBuf, initBuf, flagsBuf, aBuf}) ||
        !encode(ctx, command, Project, p, {aBuf, flagsBuf, bBuf}) ||
        !encode(ctx, command, Project, p, {bBuf, flagsBuf, aBuf}) ||
        !encode(ctx, command, Output, p, {srcBuf, aBuf, resBuf})) return false;
    [command commit];
    [command waitUntilCompleted];
    if (command.status != MTLCommandBufferStatusCompleted) return false;
    const auto* values = static_cast<const float*>(resBuf.contents);
#ifdef SONY2FUJI_TEST_P3_READBACK
    sony2fuji::testNoiseAwareSharpenReadback(static_cast<float*>(resBuf.contents), 3 * count);
#endif
    for (size_t i = 0; i < 3 * count; ++i) {
        if (!std::isfinite(values[i])) return false;
    }
    std::memcpy(output, values, 3 * bytes);
    source.reset();
    y.reset();
    high.reset();
    variance.reset();
    stats.reset();
    rows.reset();
    means.reset();
    initial.reset();
    flags.reset();
    a.reset();
    b.reset();
    result.reset();
    {
        std::lock_guard<std::mutex> lock(ctx.poolMutex);
        ctx.pool.trimIdleToBudget();
    }
    return true;
}
} // namespace

namespace sony2fuji {
bool metalNoiseAwareSharpen(const float* rgb, const float* luma, const float* residual,
    const float* noise, int width, int height, float amount, float* output) {
    @try { @autoreleasepool { return filter(rgb, luma, residual, noise, width, height, amount, output); } }
    @catch (NSException*) { return false; }
}

void metalReleaseIdleSharpenBuffers() noexcept {
    if (!contextUsed.load(std::memory_order_acquire)) return;
    try {
        @autoreleasepool {
            auto& ctx = context();
            std::lock_guard<std::mutex> lock(ctx.poolMutex);
            ctx.pool.releaseIdle();
        }
    } catch (...) {
    }
}
}
