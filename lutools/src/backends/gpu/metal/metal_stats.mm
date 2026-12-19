#include "backends/gpu/metal/metal_stats.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/metal/metal_stats_shader.h"

#import <Metal/Metal.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

namespace {

constexpr size_t kHistogramBins = 768;
constexpr size_t kCounterCount = kHistogramBins + 2;

struct ImageLayout {
    const uint8_t* data = nullptr;
    size_t requiredBytes = 0;
    size_t pixelCount = 0;
    size_t maskBytes = 0;
    uint32_t channels = 0;
    bool formatBgra = false;
};

bool checkedMultiply(size_t left, size_t right, size_t& result) {
    if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool checkedAdd(size_t left, size_t right, size_t& result) {
    if (right > std::numeric_limits<size_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

bool validateBuffer(const sony2fuji::PixelBufferView& buffer, ImageLayout& layout) {
    if (!buffer.data || buffer.width == 0 || buffer.height == 0) {
        return false;
    }

    if (buffer.format == sony2fuji::PixelBufferFormat::RGB8) {
        layout.channels = 3;
        layout.formatBgra = false;
    } else if (buffer.format == sony2fuji::PixelBufferFormat::RGBA8) {
        layout.channels = 4;
        layout.formatBgra = false;
    } else if (buffer.format == sony2fuji::PixelBufferFormat::BGRA8) {
        layout.channels = 4;
        layout.formatBgra = true;
    } else {
        return false;
    }

    size_t rowBytes = 0;
    if (!checkedMultiply(static_cast<size_t>(buffer.width), layout.channels, rowBytes) ||
        buffer.strideBytes < rowBytes) {
        return false;
    }

    size_t lastRowOffset = 0;
    if (!checkedMultiply(static_cast<size_t>(buffer.height - 1),
                         static_cast<size_t>(buffer.strideBytes), lastRowOffset) ||
        !checkedAdd(lastRowOffset, rowBytes, layout.requiredBytes) ||
        layout.requiredBytes > buffer.sizeBytes) {
        return false;
    }

    if (!checkedMultiply(static_cast<size_t>(buffer.width),
                         static_cast<size_t>(buffer.height), layout.pixelCount) ||
        layout.pixelCount > std::numeric_limits<uint32_t>::max() ||
        !checkedMultiply(layout.pixelCount, 4, layout.maskBytes)) {
        return false;
    }

    layout.data = static_cast<const uint8_t*>(buffer.data);
    return true;
}

struct MetalContext {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> pipeline = nil;
    id<MTLComputePipelineState> texturePipeline = nil;
    id<MTLBuffer> dummyClipping = nil;
    bool ready = false;
};

MetalContext* getMetalContext() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const contextPtr = new MetalContext();
    MetalContext& context = *contextPtr;
    static std::once_flag once;
    std::call_once(once, [&]() {
        @autoreleasepool {
            context.device = MTLCreateSystemDefaultDevice();
            if (!context.device) {
                return;
            }
            context.queue = [context.device newCommandQueue];
            if (!context.queue) {
                return;
            }
            NSError* error = nil;
            NSString* source = [NSString stringWithUTF8String:sony2fuji::kMetalStatsShaderSource];
            auto loaded = sony2fuji::loadMetalLibraryForName(context.device, "stats", source, nil, &error);
            if (!loaded.library) {
                return;
            }
            context.pipeline = sony2fuji::makeMetalComputePipeline(context.device, loaded, @"image_stats", &error);
            context.texturePipeline = sony2fuji::makeMetalComputePipeline(context.device, loaded, @"image_stats_texture", &error);
            context.dummyClipping = [context.device newBufferWithLength:4 options:MTLResourceStorageModeShared];
            if (context.dummyClipping && context.dummyClipping.contents) {
                std::memset(context.dummyClipping.contents, 0, 4);
            }
            sony2fuji::commitMetalBinaryArchive(loaded);
            context.ready = context.pipeline != nil && context.texturePipeline != nil && context.dummyClipping != nil;
        }
    });
    return context.ready ? &context : nullptr;
}

struct StatsParams {
    uint32_t width;
    uint32_t height;
    uint32_t strideBytes;
    uint32_t channels;
    uint32_t pixelCount;
    uint32_t includeClipping;
    uint32_t formatBgra;
};

bool runKernel(MetalContext& context, const ImageLayout& layout,
               const sony2fuji::PixelBufferView& buffer, bool includeClipping,
               sony2fuji::ImageStats& result) {
    id<MTLBuffer> pixels = [context.device newBufferWithBytes:layout.data
                                                         length:layout.requiredBytes
                                                        options:MTLResourceStorageModeShared];
    id<MTLBuffer> totals = [context.device newBufferWithLength:kCounterCount * sizeof(uint32_t)
                                                        options:MTLResourceStorageModeShared];
    id<MTLBuffer> clipping = includeClipping
        ? [context.device newBufferWithLength:layout.maskBytes options:MTLResourceStorageModeShared]
        : context.dummyClipping;
    if (!pixels || !totals || !clipping || !totals.contents || (includeClipping && !clipping.contents)) {
        return false;
    }
    std::memset(totals.contents, 0, kCounterCount * sizeof(uint32_t));
    if (includeClipping) {
        std::memset(clipping.contents, 0, layout.maskBytes);
    }

    const StatsParams params{
        buffer.width,
        buffer.height,
        buffer.strideBytes,
        layout.channels,
        static_cast<uint32_t>(layout.pixelCount),
        includeClipping ? 1u : 0u,
        layout.formatBgra ? 1u : 0u
    };
    id<MTLBuffer> paramsBuffer = [context.device newBufferWithBytes:&params
                                                               length:sizeof(params)
                                                              options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> commandBuffer = [context.queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [commandBuffer computeCommandEncoder];
    if (!paramsBuffer || !commandBuffer || !encoder) {
        return false;
    }

    [encoder setComputePipelineState:context.pipeline];
    [encoder setBuffer:pixels offset:0 atIndex:0];
    [encoder setBuffer:totals offset:0 atIndex:1];
    [encoder setBuffer:clipping offset:0 atIndex:2];
    [encoder setBuffer:paramsBuffer offset:0 atIndex:3];

    NSUInteger threadgroupSize = std::min<NSUInteger>(256, context.pipeline.maxTotalThreadsPerThreadgroup);
    const NSUInteger executionWidth = context.pipeline.threadExecutionWidth;
    if (executionWidth > 1) {
        threadgroupSize = (threadgroupSize / executionWidth) * executionWidth;
    }
    if (threadgroupSize == 0) {
        [encoder endEncoding];
        return false;
    }
    const NSUInteger groupCount =
        (static_cast<NSUInteger>(layout.pixelCount) - 1) / threadgroupSize + 1;
    [encoder dispatchThreadgroups:MTLSizeMake(groupCount, 1, 1)
             threadsPerThreadgroup:MTLSizeMake(threadgroupSize, 1, 1)];
    [encoder endEncoding];
    [commandBuffer commit];
    [commandBuffer waitUntilCompleted];
    if (commandBuffer.status != MTLCommandBufferStatusCompleted) {
        return false;
    }

    try {
        sony2fuji::ImageStats candidate;
        const auto* values = static_cast<const uint32_t*>(totals.contents);
        std::copy_n(values, kHistogramBins, candidate.histogram.begin());
        candidate.shadows = values[kHistogramBins];
        candidate.highlights = values[kHistogramBins + 1];
        if (includeClipping) {
            candidate.clipping.resize(layout.maskBytes);
            std::memcpy(candidate.clipping.data(), clipping.contents, layout.maskBytes);
        }
        result = std::move(candidate);
        return true;
    } catch (const sony2fuji::ProcessingCancelled&) {
        // Cancellation is not a stats failure: rethrow it unchanged (the #329
        // semantics). Forward-looking defence: the only FFI caller today,
        // sony2fuji_analyze_image, is FORCE-only and installs no cancellation
        // scope, so a stray cancellation maps to PROCESSING_ERROR there; what the
        // rethrow prevents is this fallback turning a cancelled run into a plain
        // `false` and inviting an AUTO caller to redo the whole image on CPU.
        throw;
    } catch (const std::exception&) {
        return false;
    } catch (...) {
        // Restore the catch-all fallback: computeImageStatsMetal has a no-throw
        // promise, and a throw object that does not derive from std::exception
        // escaped it toward direct C++ callers and the internal-API tests (G-N5).
        // The sony2fuji_analyze_image boundary happens to map such a throw to
        // PROCESSING_ERROR anyway; the promise belongs to this function.
        return false;
    }
}

} // namespace

namespace sony2fuji {

struct MetalImageStatsJob::Impl {
    id<MTLBuffer> totals = nil;
    id<MTLBuffer> clipping = nil;
    size_t maskBytes = 0;
    bool includeClipping = false;
};

bool computeImageStatsMetal(const PixelBufferView& buffer, ImageStats& output, bool includeClipping) {
    ImageLayout layout;
    if (!validateBuffer(buffer, layout)) {
        return false;
    }
    @autoreleasepool {
        @try {
            MetalContext* context = getMetalContext();
            if (!context) {
                return false;
            }
            return runKernel(*context, layout, buffer, includeClipping, output);
        } @catch (NSException*) {
            return false;
        }
    }
}

bool encodeImageStatsMetalTexture(
    void* mtlDevice,
    void* mtlCommandBuffer,
    void* mtlTexture,
    uint32_t width,
    uint32_t height,
    bool includeClipping,
    MetalImageStatsJob& outJob
) {
    outJob.impl.reset();
    if (!mtlCommandBuffer || !mtlTexture || width == 0 || height == 0) {
        return false;
    }
    size_t pixelCount = 0;
    size_t maskBytes = 0;
    if (!checkedMultiply(static_cast<size_t>(width), static_cast<size_t>(height), pixelCount) ||
        pixelCount > std::numeric_limits<uint32_t>::max() ||
        !checkedMultiply(pixelCount, 4, maskBytes)) {
        return false;
    }
    @autoreleasepool {
        @try {
            MetalContext* context = getMetalContext();
            if (!context) {
                return false;
            }
            id<MTLCommandBuffer> commandBuffer = (__bridge id<MTLCommandBuffer>)mtlCommandBuffer;
            id<MTLTexture> texture = (__bridge id<MTLTexture>)mtlTexture;
            id<MTLDevice> device = mtlDevice ? (__bridge id<MTLDevice>)mtlDevice : commandBuffer.device;
            if (!device || ![device isEqual:context->device]) {
                // Only share compiled pipeline when device matches; Metal default device matches across process.
                if (device != context->device && (!device || device.registryID != context->device.registryID)) {
                    return false;
                }
            }
            id<MTLBuffer> totals = [context->device newBufferWithLength:kCounterCount * sizeof(uint32_t)
                                                                 options:MTLResourceStorageModeShared];
            id<MTLBuffer> clipping = includeClipping
                ? [context->device newBufferWithLength:maskBytes options:MTLResourceStorageModeShared]
                : context->dummyClipping;
            if (!totals || !clipping || !totals.contents || (includeClipping && !clipping.contents)) {
                return false;
            }
            std::memset(totals.contents, 0, kCounterCount * sizeof(uint32_t));
            if (includeClipping) {
                std::memset(clipping.contents, 0, maskBytes);
            }

            const StatsParams params{
                width,
                height,
                width * 4u,
                4u,
                static_cast<uint32_t>(pixelCount),
                includeClipping ? 1u : 0u,
                0u
            };
            id<MTLBuffer> paramsBuffer = [context->device newBufferWithBytes:&params
                                                                        length:sizeof(params)
                                                                       options:MTLResourceStorageModeShared];
            id<MTLComputeCommandEncoder> encoder = [commandBuffer computeCommandEncoder];
            if (!paramsBuffer || !encoder) {
                return false;
            }

            [encoder setComputePipelineState:context->texturePipeline];
            [encoder setTexture:texture atIndex:0];
            [encoder setBuffer:totals offset:0 atIndex:0];
            [encoder setBuffer:clipping offset:0 atIndex:1];
            [encoder setBuffer:paramsBuffer offset:0 atIndex:2];

            const NSUInteger maxThreads = std::max<NSUInteger>(1, context->texturePipeline.maxTotalThreadsPerThreadgroup);
            const NSUInteger tx = std::min<NSUInteger>(16, maxThreads);
            const NSUInteger ty = std::max<NSUInteger>(1, std::min<NSUInteger>(16, maxThreads / tx));
            const NSUInteger gx = (width + tx - 1) / tx;
            const NSUInteger gy = (height + ty - 1) / ty;
            [encoder dispatchThreadgroups:MTLSizeMake(gx, gy, 1)
                     threadsPerThreadgroup:MTLSizeMake(tx, ty, 1)];
            [encoder endEncoding];

            auto impl = std::make_shared<MetalImageStatsJob::Impl>();
            impl->totals = totals;
            impl->clipping = includeClipping ? clipping : nil;
            impl->maskBytes = includeClipping ? maskBytes : 0;
            impl->includeClipping = includeClipping;
            outJob.impl = std::move(impl);
            return true;
        } @catch (NSException*) {
            return false;
        }
    }
}

bool readImageStatsMetalJob(const MetalImageStatsJob& job, ImageStats& output) {
    if (!job.impl || !job.impl->totals || !job.impl->totals.contents) {
        return false;
    }
    try {
        sony2fuji::ImageStats candidate;
        const auto* values = static_cast<const uint32_t*>(job.impl->totals.contents);
        std::copy_n(values, kHistogramBins, candidate.histogram.begin());
        candidate.shadows = values[kHistogramBins];
        candidate.highlights = values[kHistogramBins + 1];
        if (job.impl->includeClipping) {
            if (!job.impl->clipping || !job.impl->clipping.contents) {
                return false;
            }
            candidate.clipping.resize(job.impl->maskBytes);
            std::memcpy(candidate.clipping.data(), job.impl->clipping.contents, job.impl->maskBytes);
        }
        output = std::move(candidate);
        return true;
    } catch (const sony2fuji::ProcessingCancelled&) {
        throw;
    } catch (...) {
        return false;
    }
}

bool computeImageStatsMetalResident(
    void* mtlCommandQueue,
    void* mtlTexture,
    uint32_t width,
    uint32_t height,
    bool includeClipping,
    ImageStats& output
) {
    if (!mtlTexture || width == 0 || height == 0) {
        return false;
    }
    @autoreleasepool {
        @try {
            MetalContext* context = getMetalContext();
            if (!context) {
                return false;
            }
            id<MTLCommandQueue> queue = mtlCommandQueue ? (__bridge id<MTLCommandQueue>)mtlCommandQueue : context->queue;
            id<MTLCommandBuffer> commandBuffer = [queue commandBuffer];
            if (!commandBuffer) {
                return false;
            }
            MetalImageStatsJob job;
            if (!encodeImageStatsMetalTexture(
                    (__bridge void*)commandBuffer.device,
                    (__bridge void*)commandBuffer,
                    mtlTexture,
                    width,
                    height,
                    includeClipping,
                    job)) {
                return false;
            }
            [commandBuffer commit];
            [commandBuffer waitUntilCompleted];
            if (commandBuffer.status != MTLCommandBufferStatusCompleted) {
                return false;
            }
            return readImageStatsMetalJob(job, output);
        } @catch (NSException*) {
            return false;
        }
    }
}

} // namespace sony2fuji
