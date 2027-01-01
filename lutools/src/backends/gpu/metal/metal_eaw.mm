#include "backends/gpu/common/eaw_gpu.h"
#include "backends/gpu/common/filter_buffer_pool.h"
#include "backends/gpu/metal/metal_eaw_shader.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "base/cpu_executor.h"

#include <algorithm>
#include <array>
#include <atomic>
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

struct MtlEawBuffer final : public sony2fuji::FilterBuffer {
    id<MTLBuffer> mtlBuffer = nil;
    size_t capacity = 0;
};

id<MTLBuffer> unwrapEawBuffer(sony2fuji::FilterBuffer& buffer) {
    return static_cast<MtlEawBuffer&>(buffer.underlying()).mtlBuffer;
}

// -[MTLBuffer contents] 会把缓冲挂进自动回收池；命令行批量导出时外层没有回收池，
// 整图大小的缓冲会一张张堆积到内存不足，所以访问内容必须自带回收池。
template <class Access>
void withEawContents(id<MTLBuffer> __unsafe_unretained buffer, Access access) {
    @autoreleasepool {
        access(static_cast<float*>(buffer.contents));
    }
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

    size_t maxSingleUploadBytes() const override {
        return 512ULL * 1024 * 1024;
    }

    bool checkFiniteBuffer(sony2fuji::FilterBuffer& buffer, size_t count, bool& outFinite) override {
        id<MTLBuffer> mtl = unwrapEawBuffer(buffer);
        if (!mtl) { outFinite = false; return false; }
        const float* data = nullptr;
        withEawContents(mtl, [&](const float* contents) { data = contents; });
        std::atomic<bool> ok{true};
        auto checkRange = [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                if (!std::isfinite(data[i])) {
                    ok.store(false, std::memory_order_relaxed);
                    return;
                }
            }
        };
        if (count >= 262144u && sony2fuji::CpuExecutor::effectiveThreads(16) > 1 && !sony2fuji::CpuExecutor::inWorker()) {
            sony2fuji::CpuExecutor::parallelForRangesWithCap(count, 65536u, 16,
                [&](size_t first, size_t last) { checkRange(first, last); });
        } else {
            checkRange(0, count);
        }
        outFinite = ok.load(std::memory_order_relaxed);
        return true;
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
                auto buf = std::make_unique<MtlEawBuffer>();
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
                auto& mb = static_cast<MtlEawBuffer&>(buffer);
                if (src && floats > 0 && mb.mtlBuffer) {
                    withEawContents(mb.mtlBuffer, [&](float* data) { std::memcpy(data, src, floats * sizeof(float)); });
                }
            });
    }

    void write(sony2fuji::FilterBuffer& buffer, size_t count, const float* input) override {
        if (!input || count == 0) return;
        id<MTLBuffer> mtl = unwrapEawBuffer(buffer);
        if (mtl) withEawContents(mtl, [&](float* data) { std::memcpy(data, input, count * sizeof(float)); });
    }

    void read(sony2fuji::FilterBuffer& buffer, size_t count, float* output) override {
        if (!output || count == 0) return;
        id<MTLBuffer> mtl = unwrapEawBuffer(buffer);
        if (mtl) withEawContents(mtl, [&](const float* data) { std::memcpy(output, data, count * sizeof(float)); });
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
        encodeThreads(EawNormalizeOpponent, p, count, {unwrapEawBuffer(srcRgb), unwrapEawBuffer(coarse)});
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
            unwrapEawBuffer(coarse),
            unwrapEawBuffer(next),
            detail ? unwrapEawBuffer(*detail) : dummyBuf_,
            filtered ? unwrapEawBuffer(*filtered) : dummyBuf_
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
        encodeGroups(EawEnergyReduce1, p1, numWg, {unwrapEawBuffer(detail), unwrapEawBuffer(partial)});

        sony2fuji::EawShaderParams p2{};
        p2.count = numWg;
        p2.extra = static_cast<uint32_t>(outFloatOffset);
        encodeGroups(EawEnergyReduce2, p2, 1u, {unwrapEawBuffer(partial), unwrapEawBuffer(tileEnergyOut)});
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
        encodeThreads(EawExtractPatch, p, count, {unwrapEawBuffer(detail), unwrapEawBuffer(patchOut)});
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
            unwrapEawBuffer(filtered), unwrapEawBuffer(srcRgb),
            unwrapEawBuffer(normOut), unwrapEawBuffer(diffOut)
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
        encodeThreads(EawGaussianBlurH, p, count, {unwrapEawBuffer(diffIn), unwrapEawBuffer(tmpOut)});
    }

    void dispatchGaussianBlurV(
        sony2fuji::FilterBuffer& tmpIn, sony2fuji::FilterBuffer& varOut,
        int width, int height) override
    {
        sony2fuji::EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        const size_t count = size_t(width) * size_t(height);
        encodeThreads(EawGaussianBlurV, p, count, {unwrapEawBuffer(tmpIn), unwrapEawBuffer(varOut)});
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
            unwrapEawBuffer(normIn), unwrapEawBuffer(varIn), unwrapEawBuffer(centerOut)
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

}

namespace sony2fuji {

std::unique_ptr<EawDevice> createMetalEawDevice(void* nativeDevice, void* nativeQueue) {
    return std::make_unique<MetalEawDevice>(nativeDevice, nativeQueue);
}

}
