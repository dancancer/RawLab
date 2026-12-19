#if defined(__APPLE__)

#include "backends/gpu/metal/metal_hdr_internal.h"
#include "base/gpu_memory_budget.h"
#include "base/simulated_vram.h"
#include "backends/gpu/metal/metal_hdr_shader.h"
#include "backends/gpu/common/metal_library_loader.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace sony2fuji::hdr::detail {

bool MetalHdrContext::ensureReady(std::string* outError) {
    std::lock_guard<std::mutex> lock(mutex);
    if (initialized) return true;
    const auto now = DeviceRetry::Clock::now();
    if (!retry.ready(now)) {
        if (outError) *outError = initError.empty() ? "Metal HDR retry cooldown active" : initError;
        return false;
    }
    @autoreleasepool {
        if (!device) device = MTLCreateSystemDefaultDevice();
        if (!device) {
            initError = "MTLCreateSystemDefaultDevice returned nil";
            retry.failed(now);
            if (outError) *outError = initError;
            return false;
        }
        if (!queue) queue = [device newCommandQueue];
        if (!queue) {
            initError = "Failed to create Metal command queue";
            retry.failed(now);
            if (outError) *outError = initError;
            return false;
        }
        NSError* error = nil;
        NSString* src = [NSString stringWithUTF8String:metalHdrShaderSource().c_str()];
        MTLCompileOptions* opts = sony2fuji::createSafeMetalCompileOptions(true);
        auto loaded = sony2fuji::loadMetalLibraryForName(device, "hdr_pipeline", src, opts, &error);
        if (!loaded.library) {
            initError = error ? error.localizedDescription.UTF8String : "Failed to load Metal HDR shader library";
            retry.failed(now);
            if (outError) *outError = initError;
            return false;
        }
        auto makePipe = [&](NSString* fnName, id<MTLComputePipelineState> __strong& outPipe) -> bool {
            NSError* pErr = nil;
            outPipe = sony2fuji::makeMetalComputePipeline(device, loaded, fnName, &pErr);
            if (!outPipe) {
                initError = pErr ? pErr.localizedDescription.UTF8String
                                 : std::string("Missing Metal kernel: ") + fnName.UTF8String;
                return false;
            }
            return true;
        };
        const bool ok =
            makePipe(@"hdr_edit_kernel", editPipe) &&
            makePipe(@"hdr_geometry_kernel", geomPipe) &&
            makePipe(@"hdr_resample_h_kernel", resampleHPipe) &&
            makePipe(@"hdr_resample_v_kernel", resampleVPipe) &&
            makePipe(@"hdr_detail_stops_kernel", detailStopsPipe) &&
            makePipe(@"hdr_detail_veil_sample_kernel", detailVeilPipe) &&
            makePipe(@"hdr_detail_apply_kernel", detailApplyPipe) &&
            makePipe(@"hdr_effects_kernel", effectsPipe) &&
            makePipe(@"hdr_output_sharpen_kernel", outSharpenPipe) &&
            makePipe(@"hdr_analyze_luminance_kernel", analyzePipe) &&
            makePipe(@"hdr_map_display_kernel", displayPipe) &&
            makePipe(@"hdr_map_display_texture_kernel", displayTexturePipe);
        if (!ok) {
            retry.failed(now);
            if (outError) *outError = initError;
            return false;
        }
        sony2fuji::commitMetalBinaryArchive(loaded);
        const size_t maxBuf = static_cast<size_t>([device maxBufferLength]);
        size_t rec = 0u;
        if ([device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
            rec = static_cast<size_t>([device recommendedMaxWorkingSetSize]);
        }
#if TARGET_OS_IPHONE
        const size_t defaultBudget = rec > 0u
            ? std::clamp<size_t>(rec / 16u, size_t(16u) << 20, size_t(48u) << 20)
            : (size_t(32u) << 20);
#else
        const size_t defaultBudget = rec > 0u
            ? std::clamp<size_t>(rec / 16u, size_t(16u) << 20, size_t(256u) << 20)
            : (size_t(128u) << 20);
#endif
        residentBudget = maxBuf > 0u ? std::min<size_t>(maxBuf, defaultBudget) : defaultBudget;
        retry.succeeded();
        initialized = true;
        return true;
    }
}

MetalHdrContext& sharedMetalContext() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown racing background queues.
    static auto* const ctx = new MetalHdrContext();
    return *ctx;
}

id<MTLBuffer> allocShared(id<MTLDevice> dev, size_t bytes, const void* initial) {
    const NSUInteger len = static_cast<NSUInteger>(std::max<size_t>(bytes, 16u));
    if (len > [dev maxBufferLength]) {
        return nil;
    }
    if (initial && bytes > 0u) {
        if (bytes >= 16u) {
            return [dev newBufferWithBytes:initial length:len options:MTLResourceStorageModeShared];
        }
        id<MTLBuffer> buf = [dev newBufferWithLength:len options:MTLResourceStorageModeShared];
        if (buf) std::memcpy(buf.contents, initial, bytes);
        return buf;
    }
    id<MTLBuffer> buf = [dev newBufferWithLength:len options:MTLResourceStorageModeShared];
    if (buf && bytes == 0u) {
        std::memset(buf.contents, 0, len);
    }
    return buf;
}

bool ensureMetalShared(id<MTLDevice> dev, id<MTLBuffer> __strong& buf, size_t bytes) {
    const NSUInteger need = static_cast<NSUInteger>(std::max<size_t>(bytes, 16u));
    if (buf && buf.length >= need) return true;
    buf = allocShared(dev, need);
    return buf != nil;
}

void dispatch1D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pipe, uint64_t count,
                NSUInteger threadsPerGroup) {
    if (count == 0u) return;
    const NSUInteger maxTpg = std::max<NSUInteger>(1u, pipe.maxTotalThreadsPerThreadgroup);
    const NSUInteger tpg = std::min(threadsPerGroup, maxTpg);
    const NSUInteger groups = static_cast<NSUInteger>((count + tpg - 1u) / tpg);
    [enc setComputePipelineState:pipe];
    [enc dispatchThreadgroups:MTLSizeMake(groups, 1, 1)
        threadsPerThreadgroup:MTLSizeMake(tpg, 1, 1)];
}

bool waitCommandBuffer(id<MTLCommandBuffer> cmd, std::string& outErr) {
    [cmd commit];
    [cmd waitUntilCompleted];
    if (cmd.status == MTLCommandBufferStatusError) {
        outErr = cmd.error ? cmd.error.localizedDescription.UTF8String : "Metal command buffer failed";
        return false;
    }
    return true;
}

HdrBandBudget effectiveMetalHdrBudget(const MetalHdrContext& ctx, bool* outExhausted) noexcept {
    if (outExhausted) *outExhausted = false;
    const size_t maxBuf = ctx.device ? static_cast<size_t>([ctx.device maxBufferLength]) : ctx.residentBudget;
#if TARGET_OS_IPHONE
    sony2fuji::IosMetalMemoryInput input;
    input.procAvailableBytes = sony2fuji::iosProcessAvailableMemoryBytes();
    input.physicalMemoryBytes = static_cast<uint64_t>(NSProcessInfo.processInfo.physicalMemory);
    input.isSimulator = (TARGET_OS_SIMULATOR != 0);
    if (ctx.device && [ctx.device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
        input.recommendedMaxWorkingSetBytes = static_cast<uint64_t>([ctx.device recommendedMaxWorkingSetSize]);
    }
    input.maxBufferLength = static_cast<uint64_t>(maxBuf);
    input.simulatedVramBytes = sony2fuji::simulatedVramBytes();
    input.defaultBandBytes = kHdrBandBytes;
    const sony2fuji::GpuMemoryBudget iosBudget = sony2fuji::iosMetalMemoryBudget(input);
    const char* envOverride = std::getenv("SONY2FUJI_METAL_HDR_BUDGET_BYTES");
    const bool hasEnvOverride = envOverride && *envOverride;
    if (!hasEnvOverride &&
        (iosBudget.residentBudgetBytes == 0u || iosBudget.bandBudgetBytes == 0u ||
         iosBudget.legacyResidentBufferBytes == 0u)) {
        if (outExhausted) *outExhausted = true;
        return HdrBandBudget{0u, 0u, 0u};
    }
    const size_t liveMaxBuf = hasEnvOverride
        ? maxBuf
        : static_cast<size_t>(std::min<uint64_t>(iosBudget.maxBufferBytes, SIZE_MAX));
    const size_t liveResident = std::min<size_t>(
        ctx.residentBudget,
        static_cast<size_t>(std::min<uint64_t>(iosBudget.legacyResidentBufferBytes, SIZE_MAX)));
    const size_t resident = parseHdrBudgetEnv("SONY2FUJI_METAL_HDR_BUDGET_BYTES", liveResident, liveMaxBuf);
    HdrBandBudget bandBudget = makeHdrBandBudget(resident, liveMaxBuf);
    if (!hasEnvOverride && iosBudget.bandBudgetBytes > 0u) {
        bandBudget.bandBytes = std::min<size_t>(
            bandBudget.bandBytes,
            static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX)));
    }
    return bandBudget;
#else
    const size_t resident = parseHdrBudgetEnv("SONY2FUJI_METAL_HDR_BUDGET_BYTES", ctx.residentBudget, maxBuf);
    return makeHdrBandBudget(resident, maxBuf);
#endif
}

} // namespace sony2fuji::hdr::detail

#endif // __APPLE__
