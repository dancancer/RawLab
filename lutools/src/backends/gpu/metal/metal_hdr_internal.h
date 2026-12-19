#pragma once

#if defined(__APPLE__)

#include "backends/gpu/common/hdr_gpu.h"
#include "backends/gpu/common/hdr_gpu_bands.h"
#include "backends/gpu/common/device_retry.h"

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

namespace sony2fuji::hdr::detail {

struct MetalHdrContext {
    std::mutex mutex;
    DeviceRetry retry;
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> editPipe = nil;
    id<MTLComputePipelineState> geomPipe = nil;
    id<MTLComputePipelineState> resampleHPipe = nil;
    id<MTLComputePipelineState> resampleVPipe = nil;
    id<MTLComputePipelineState> detailStopsPipe = nil;
    id<MTLComputePipelineState> detailVeilPipe = nil;
    id<MTLComputePipelineState> detailApplyPipe = nil;
    id<MTLComputePipelineState> effectsPipe = nil;
    id<MTLComputePipelineState> outSharpenPipe = nil;
    id<MTLComputePipelineState> analyzePipe = nil;
    id<MTLComputePipelineState> displayPipe = nil;
    id<MTLComputePipelineState> displayTexturePipe = nil;
    bool initialized = false;
    std::string initError;
    size_t residentBudget = size_t(128u) << 20;
    std::atomic<uint64_t> bandedDispatches{0};

    bool ensureReady(std::string* outError = nullptr);
};

struct MetalBandParams {
    uint32_t dstRowOffset = 0u;
    uint32_t srcPixelOffset = 0u;
    uint32_t bandRows = 0u;
    uint32_t pad = 0u;
};

MetalHdrContext& sharedMetalContext();
id<MTLBuffer> allocShared(id<MTLDevice> dev, size_t bytes, const void* initial = nullptr);
bool ensureMetalShared(id<MTLDevice> dev, id<MTLBuffer> __strong& buf, size_t bytes);
void dispatch1D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pipe, uint64_t count,
                NSUInteger threadsPerGroup = 256u);
bool waitCommandBuffer(id<MTLCommandBuffer> cmd, std::string& outErr);
HdrBandBudget effectiveMetalHdrBudget(const MetalHdrContext& ctx, bool* outExhausted = nullptr) noexcept;

bool runMetalDetailBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported);

bool runMetalOutputSharpenBanded(
    MetalHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    const HdrBandBudget& budget,
    std::string& outErr,
    bool& outUnsupported);

bool runMetalDetailPasses(
    MetalHdrContext& ctx,
    id<MTLBuffer> __strong& bufA,
    id<MTLBuffer> __strong& bufB,
    id<MTLBuffer> __strong& stopsBuf,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    std::string& outErr);

bool runMetalPlanePipeline(
    MetalHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    id<MTLBuffer> lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane,
    std::string& outErr,
    int& outFailureKind,
    bool& outUnsupported);

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
