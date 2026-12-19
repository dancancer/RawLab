#include "sony2fuji/gpu/lut_gpu.h"
#include <cstring>

#include "backends/gpu/common/lut_gpu_internal.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/metal/metal_lut_shader.h"

#import <Metal/Metal.h>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <mutex>
#include <vector>

namespace {

struct MetalContext {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> pipeline = nil;
    bool ready = false;
};

bool initContext(MetalContext& context) {
    @autoreleasepool {
        context.device = MTLCreateSystemDefaultDevice();
        if (!context.device) {
            return false;
        }
        context.queue = [context.device newCommandQueue];
        if (!context.queue) {
            return false;
        }
        NSString* source = [NSString stringWithUTF8String:sony2fuji::kMetalLutShaderSource];
        MTLCompileOptions* opts = sony2fuji::createSafeMetalCompileOptions(true);
        auto loaded = sony2fuji::loadMetalLibraryForName(context.device, "lut", source, opts, nullptr);
        if (!loaded.library) {
            return false;
        }
        context.pipeline = sony2fuji::makeMetalComputePipeline(context.device, loaded, @"apply_lut", nullptr);
        sony2fuji::commitMetalBinaryArchive(loaded);
        context.ready = context.pipeline != nil;
    }
    return context.ready;
}

MetalContext* getMetalContext() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const contextPtr = new MetalContext();
    static auto* const mutexPtr = new std::mutex();
    MetalContext& context = *contextPtr;
    std::lock_guard<std::mutex> lock(*mutexPtr);
    // 失败不缓存比 TTL 少一套计时状态；只发布完整上下文，失败的 ARC 资源随候选对象释放。
    if (!context.ready) {
        MetalContext candidate;
        if (!initContext(candidate)) {
            return nullptr;
        }
        context = candidate;
    }
    return &context;
}

id<MTLTexture> createLutTexture(MetalContext& context, const sony2fuji::LUT3D& lut) {
    const int size = lut.getSize();
    if (size <= 1) {
        return nil;
    }
    std::vector<float> data = sony2fuji::buildLutTextureDataRGBA(lut);
    MTLTextureDescriptor* descriptor = [[MTLTextureDescriptor alloc] init];
    descriptor.textureType = MTLTextureType3D;
    descriptor.pixelFormat = MTLPixelFormatRGBA32Float;
    descriptor.width = size;
    descriptor.height = size;
    descriptor.depth = size;
    descriptor.mipmapLevelCount = 1;
    descriptor.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> texture = [context.device newTextureWithDescriptor:descriptor];
    if (!texture) {
        return nil;
    }
    MTLRegion region = MTLRegionMake3D(0, 0, 0, size, size, size);
    NSUInteger bytes_per_row = static_cast<NSUInteger>(size) * 4 * sizeof(float);
    NSUInteger bytes_per_image = bytes_per_row * static_cast<NSUInteger>(size);
    [texture replaceRegion:region
               mipmapLevel:0
                     slice:0
                 withBytes:data.data()
               bytesPerRow:bytes_per_row
             bytesPerImage:bytes_per_image];
    return texture;
}

// 与 GLES 路径一致的瓦片大小：GPU 暂存缓冲上限固定，不随整幅尺寸膨胀。
constexpr size_t kLutTileBytes = 16ull * 1024 * 1024;

id<MTLBuffer> createParamsBuffer(MetalContext& context, uint32_t pixel_count, uint32_t lut_size) {
    struct Params {
        uint32_t pixel_count;
        uint32_t lut_size;
    };
    Params params{pixel_count, lut_size};
    return [context.device newBufferWithBytes:&params
                                       length:sizeof(params)
                                      options:MTLResourceStorageModeShared];
}

bool runCompute(
    MetalContext& context,
    id<MTLBuffer> pixel_buffer,
    id<MTLTexture> lut_texture,
    size_t pixel_count,
    uint32_t lut_size
) {
    if (pixel_count == 0 ||
        static_cast<uint64_t>(pixel_count) > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    const uint32_t count32 = static_cast<uint32_t>(pixel_count);
    id<MTLBuffer> params = createParamsBuffer(context, count32, lut_size);
    if (!params) {
        return false;
    }
    id<MTLCommandBuffer> command_buffer = [context.queue commandBuffer];
    if (!command_buffer) {
        return false;
    }
    id<MTLComputeCommandEncoder> encoder = [command_buffer computeCommandEncoder];
    if (!encoder) {
        return false;
    }
    [encoder setComputePipelineState:context.pipeline];
    [encoder setBuffer:pixel_buffer offset:0 atIndex:0];
    [encoder setBuffer:params offset:0 atIndex:1];
    [encoder setTexture:lut_texture atIndex:0];

    NSUInteger max_threads = context.pipeline.maxTotalThreadsPerThreadgroup;
    NSUInteger threadgroup_size = std::min<NSUInteger>(256, max_threads);
    MTLSize threads_per_group = MTLSizeMake(threadgroup_size, 1, 1);
    MTLSize grid = MTLSizeMake(count32, 1, 1);
    [encoder dispatchThreads:grid threadsPerThreadgroup:threads_per_group];
    [encoder endEncoding];

    [command_buffer commit];
    [command_buffer waitUntilCompleted];
    return command_buffer.status == MTLCommandBufferStatusCompleted;
}

}

namespace sony2fuji {

bool applyLutMetalPixels(
    const LUT3D& lut,
    RGB* pixels,
    size_t pixel_count,
    size_t* completedPixels
) {
    if (completedPixels) {
        *completedPixels = 0;
    }
    if (!pixels || pixel_count == 0 ||
        static_cast<uint64_t>(pixel_count) > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    size_t completed = 0;
    @autoreleasepool {
        @try {
            try {
                MetalContext* context = getMetalContext();
                if (!context) {
                    return false;
                }
                id<MTLTexture> lut_texture = createLutTexture(*context, lut);
                if (!lut_texture) {
                    return false;
                }
                // 与 GLES 路径一致的瓦片大小（并受设备 maxBufferLength 约束）：上传/回写
                // 仍是两次整幅 memcpy，但 GPU 暂存峰值从整幅（可达数百 MiB）降到固定瓦片。
                // 每个瓦片只有在计算成功后才回写；completedPixels 报告已完整提交的像素数，
                // 供 Auto 回退只补未提交尾部，失败调用方也不会对未提交像素读到半截结果。
                const size_t tile_pixels = std::min({
                    pixel_count,
                    kLutTileBytes / sizeof(RGB),
                    static_cast<size_t>(context->device.maxBufferLength) / sizeof(RGB)});
                if (tile_pixels == 0) {
                    return false;
                }
                id<MTLBuffer> pixel_buffer = [context->device newBufferWithLength:tile_pixels * sizeof(RGB)
                                                                          options:MTLResourceStorageModeShared];
                if (!pixel_buffer || !pixel_buffer.contents) {
                    return false;
                }
                auto* staging = static_cast<float*>(pixel_buffer.contents);
                for (size_t offset = 0; offset < pixel_count; offset += tile_pixels) {
                    const size_t count = std::min(tile_pixels, pixel_count - offset);
                    const size_t bytes = count * sizeof(RGB);
                    std::memcpy(staging, pixels + offset, bytes);
                    if (!runCompute(*context, pixel_buffer, lut_texture, count,
                                    static_cast<uint32_t>(lut.getSize()))) {
                        if (completedPixels) {
                            *completedPixels = completed;
                        }
                        return false;
                    }
                    std::memcpy(pixels + offset, staging, bytes);
                    completed = offset + count;
                }
                if (completedPixels) {
                    *completedPixels = pixel_count;
                }
                return true;
            } catch (const std::exception&) {
                if (completedPixels) {
                    *completedPixels = completed;
                }
                return false;
            }
        } @catch (NSException*) {
            if (completedPixels) {
                *completedPixels = completed;
            }
            return false;
        }
    }
}

bool applyLutMetal(const LUT3D& lut, ImageData& image, size_t* completedPixels) {
    return applyLutMetalPixels(lut, image.pixels.data(), image.pixels.size(), completedPixels);
}

}
