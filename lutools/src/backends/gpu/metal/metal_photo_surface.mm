#if defined(__APPLE__)

#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/common/metal_texture_limits.h"
#include "domain/effects/photo_film_optics.h"

#if __has_include(<IOSurface/IOSurface.h>)
#import <IOSurface/IOSurface.h>
#elif __has_include(<IOSurface/IOSurfaceRef.h>)
#import <IOSurface/IOSurfaceRef.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace sony2fuji::metal_photo {
namespace {

constexpr size_t kMaxCachedLUTs = 8;

struct LUTCacheState {
    std::mutex mutex;
    std::vector<CachedLUT> entries;
    uint64_t clock = 0;
};

LUTCacheState& lutCacheState() {
    // Process-lifetime GPU texture cache: skip __cxa_atexit teardown racing background queues.
    static auto* const state = new LUTCacheState();
    return *state;
}

struct DcpCacheState {
    std::mutex mutex;
    CachedDcp entry;
};

DcpCacheState& dcpCacheState() {
    // Process-lifetime GPU buffer cache: skip __cxa_atexit teardown racing background queues.
    static auto* const state = new DcpCacheState();
    return *state;
}

id<MTLTexture> makeLUTTexture(id<MTLDevice> device, const LUT3D& lut) {
    const int size = lut.getSize();
    if (size < 2 || size > 256) return nil;
    const size_t voxelCount = static_cast<size_t>(size) * size * size;
    std::vector<float> values(voxelCount * 4);
    size_t offset = 0;
    for (int b = 0; b < size; ++b) {
        for (int g = 0; g < size; ++g) {
            for (int r = 0; r < size; ++r) {
                const RGB value = lut.getValue(r, g, b);
                values[offset++] = value.r;
                values[offset++] = value.g;
                values[offset++] = value.b;
                values[offset++] = 1.0f;
            }
        }
    }

    MTLTextureDescriptor* descriptor = [[MTLTextureDescriptor alloc] init];
    descriptor.textureType = MTLTextureType3D;
    descriptor.pixelFormat = MTLPixelFormatRGBA32Float;
    descriptor.width = size;
    descriptor.height = size;
    descriptor.depth = size;
    descriptor.mipmapLevelCount = 1;
    descriptor.usage = MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModeShared;
    id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor];
    if (!texture) return nil;
    MTLRegion region = MTLRegionMake3D(0, 0, 0, size, size, size);
    const NSUInteger bytesPerRow = static_cast<NSUInteger>(size) * 4 * sizeof(float);
    const NSUInteger bytesPerImage = bytesPerRow * static_cast<NSUInteger>(size);
    [texture replaceRegion:region
              mipmapLevel:0
                    slice:0
                withBytes:values.data()
              bytesPerRow:bytesPerRow
            bytesPerImage:bytesPerImage];
    return texture;
}

bool runFilmOpticsProxyBandDownsample(
    PhotoRenderState& state,
    const ImageData& displaySrgb,
    uint32_t outW,
    uint32_t outH,
    uint32_t ch,
    float thresh,
    size_t maxSrcRows,
    id<MTLBuffer> excess
) {
    MetalContext& context = *state.context;
    const uint32_t srcW = static_cast<uint32_t>(displaySrgb.width);
    const uint32_t srcH = static_cast<uint32_t>(displaySrgb.height);
    const size_t srcRowBytes = static_cast<size_t>(srcW) * sizeof(RGB);
    auto rowSpanForProxy = [&](uint32_t py) -> std::pair<uint32_t, uint32_t> {
        const uint32_t iy0 = static_cast<uint32_t>((uint64_t(py) * srcH) / outH);
        const uint32_t iy1 = std::min<uint32_t>(
            srcH,
            std::max<uint32_t>(iy0 + 1u, static_cast<uint32_t>((uint64_t(py + 1u) * srcH + outH - 1u) / outH)));
        return {iy0, iy1};
    };
    id<MTLBuffer> bandSrc = nil;
    size_t bandSrcCapacity = 0;
    for (uint32_t pyStart = 0; pyStart < outH;) {
        const auto firstSpan = rowSpanForProxy(pyStart);
        const uint32_t batchSrcY0 = firstSpan.first;
        uint32_t batchSrcY1 = firstSpan.second;
        if (batchSrcY1 - batchSrcY0 > maxSrcRows) {
            return state.failWith(GpuFailureKind::Unsupported,
                GpuBackendFault::UnsupportedCapability,
                "Film optics proxy row span exceeds Metal band budget");
        }
        uint32_t pyEnd = pyStart + 1u;
        while (pyEnd < outH) {
            const auto nextSpan = rowSpanForProxy(pyEnd);
            if (nextSpan.second - batchSrcY0 > maxSrcRows) break;
            batchSrcY1 = nextSpan.second;
            ++pyEnd;
        }
        const uint32_t batchRows = pyEnd - pyStart;
        const size_t srcSpanBytes = static_cast<size_t>(batchSrcY1 - batchSrcY0) * srcRowBytes;
        if (!bandSrc || srcSpanBytes > bandSrcCapacity) {
            bandSrc = makeBuffer(context.device, srcSpanBytes);
            bandSrcCapacity = srcSpanBytes;
            if (!bandSrc) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to allocate Metal film optics downsample band buffer");
            }
        }
        std::memcpy(bandSrc.contents,
            displaySrgb.pixels.data() + static_cast<size_t>(batchSrcY0) * srcW,
            srcSpanBytes);
        FilmOpticsGpuParams dp{};
        dp.width = srcW; dp.height = srcH;
        dp.proxyWidth = outW; dp.proxyHeight = outH;
        dp.rows = batchRows;
        dp.channelCount = ch;
        dp.srcRowOffset = batchSrcY0;
        dp.dstProxyRowOffset = pyStart;
        dp.halationThresholdNorm = thresh;
        dp.bloomThresholdNorm = thresh;
        id<MTLCommandBuffer> cmd = [context.queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = cmd ? [cmd computeCommandEncoder] : nil;
        if (!enc || !dispatchFilmOpticsKernel(enc, context.filmOpticsDownsamplePipeline, dp,
            bandSrc, 0, excess, 0, nil, 0, static_cast<size_t>(outW) * batchRows)) {
            if (enc) [enc endEncoding];
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal film optics downsample pass");
        }
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        if (state.session) ++state.session->commandBuffers;
        if (cmd.status != MTLCommandBufferStatusCompleted) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Metal film optics downsample command failed");
        }
        pyStart = pyEnd;
    }
    return true;
}

bool runFilmOpticsProxyBuild(
    PhotoRenderState& state,
    const ImageData& displaySrgb,
    bool isBloom,
    float thresh,
    float radiusParam,
    size_t maxSrcRows,
    uint32_t& outW,
    uint32_t& outH,
    __strong id<MTLBuffer>& outProxy
) {
    MetalContext& context = *state.context;
    const auto geom = computeFilmOpticsProxyGeometry(
        displaySrgb.width, displaySrgb.height, radiusParam, isBloom, 1024);
    outW = static_cast<uint32_t>(geom.proxyWidth);
    outH = static_cast<uint32_t>(geom.proxyHeight);
    const uint32_t ch = isBloom ? 3u : 1u;
    const size_t totalPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    const size_t totalBytes = totalPx * ch * sizeof(float);
    if (totalBytes > state.budget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Film optics proxy buffer exceeds Metal buffer limit");
    }
    id<MTLBuffer> excess = makeBuffer(context.device, totalBytes);
    id<MTLBuffer> tmp = makeBuffer(context.device, totalBytes);
    id<MTLBuffer> core = makeBuffer(context.device, totalBytes);
    id<MTLBuffer> tail = makeBuffer(context.device, totalBytes);
    if (!excess || !tmp || !core || !tail) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal film optics proxy buffers");
    }
    if (!runFilmOpticsProxyBandDownsample(state, displaySrgb, outW, outH, ch, thresh, maxSrcRows, excess)) {
        return false;
    }
    FilmOpticsGpuParams p1{};
    p1.proxyWidth = outW; p1.proxyHeight = outH;
    p1.blurRadiusPx = static_cast<uint32_t>(geom.coreRadiusPx);
    p1.channelCount = ch; p1.passFlags = 0u;
    p1.proxySigma = geom.coreSigma; p1.coreWeight = 0.40f; p1.tailWeight = 0.60f;
    FilmOpticsGpuParams p2{};
    p2.proxyWidth = outW; p2.proxyHeight = outH;
    p2.blurRadiusPx = static_cast<uint32_t>(geom.tailRadiusPx);
    p2.channelCount = ch; p2.passFlags = 1u;
    p2.proxySigma = geom.tailSigma; p2.coreWeight = 0.40f; p2.tailWeight = 0.60f;
    id<MTLCommandBuffer> cmd = [context.queue commandBuffer];
    id<MTLComputeCommandEncoder> enc = cmd ? [cmd computeCommandEncoder] : nil;
    if (!enc ||
        !dispatchFilmOpticsKernel(enc, context.filmOpticsBlurHPipeline, p1, excess, 0, tmp, 0, nil, 0, totalPx) ||
        !dispatchFilmOpticsKernel(enc, context.filmOpticsBlurVPipeline, p1, tmp, 0, core, 0, context.filmOpticsDummyBuffer, 0, totalPx) ||
        !dispatchFilmOpticsKernel(enc, context.filmOpticsBlurHPipeline, p2, core, 0, tmp, 0, nil, 0, totalPx) ||
        !dispatchFilmOpticsKernel(enc, context.filmOpticsBlurVPipeline, p2, tmp, 0, tail, 0, core, 0, totalPx)) {
        if (enc) [enc endEncoding];
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to encode Metal film optics blur passes");
    }
    [enc endEncoding];
    [cmd commit];
    [cmd waitUntilCompleted];
    if (state.session) ++state.session->commandBuffers;
    if (cmd.status != MTLCommandBufferStatusCompleted) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Metal film optics blur command failed");
    }
    outProxy = tail;
    return true;
}

} // namespace

id<MTLBuffer> makeBuffer(id<MTLDevice> device, size_t length) {
    if (length == 0 || length > std::numeric_limits<NSUInteger>::max()) return nil;
    return [device newBufferWithLength:length options:MTLResourceStorageModeShared];
}

id<MTLBuffer> acquireMetalBuffer(id<MTLDevice> device, __strong id<MTLBuffer>& slot, size_t bytes, size_t budget) {
    if (bytes == 0 || bytes > budget) return nil;
    if (slot != nil) {
        const size_t cap = static_cast<size_t>(slot.length);
        if (cap >= bytes && cap <= budget && (cap <= 32u * 1024u * 1024u || cap <= bytes * 2u)) {
            return slot;
        }
        slot = nil;
    }
    slot = makeBuffer(device, bytes);
    return slot;
}

id<MTLBuffer> acquireFloatBuffer(id<MTLDevice> device, __strong id<MTLBuffer>* slot,
                                 const std::vector<float>& data, size_t maxBytes) {
    const size_t bytes = std::max<size_t>(sizeof(float), data.size() * sizeof(float));
    if (bytes > maxBytes) return nil;
    id<MTLBuffer> buf = slot ? acquireMetalBuffer(device, *slot, bytes, maxBytes) : makeBuffer(device, bytes);
    if (buf && !data.empty()) {
        std::memcpy(buf.contents, data.data(), data.size() * sizeof(float));
    } else if (buf) {
        std::memset(buf.contents, 0, bytes);
    }
    return buf;
}

bool getCachedDcp(MetalContext& context, const std::shared_ptr<const DcpLook>& look, CachedDcp& result) {
    auto& dcpState = dcpCacheState();
    std::lock_guard<std::mutex> lock(dcpState.mutex);
    if (dcpState.entry.owner == look && dcpState.entry.params && dcpState.entry.data) {
        result = dcpState.entry;
        return true;
    }
    const auto& stages = look->stages();
    DcpParams params{};
    for (size_t i = 0; i < 9; ++i) {
        params.input[i] = stages.input[i];
        params.output[i] = stages.output[i];
    }
    params.exposure = stages.exposure;
    std::vector<float> data;
    data.reserve((stages.calibration.entries.size() + stages.look.entries.size()) * 3 + stages.tone.size());
    auto append = [&](const DcpTable& table, uint32_t* dimensions) {
        dimensions[0] = table.hues; dimensions[1] = table.saturations;
        dimensions[2] = table.values; dimensions[3] = table.encoding;
        for (const auto& entry : table.entries) {
            data.push_back(entry.r); data.push_back(entry.g); data.push_back(entry.b);
        }
    };
    append(stages.calibration, params.calibration);
    params.lookOffset = static_cast<uint32_t>(data.size());
    append(stages.look, params.look);
    params.toneOffset = static_cast<uint32_t>(data.size());
    for (double value : stages.tone) data.push_back(static_cast<float>(value));
    CachedDcp cached;
    cached.owner = look;
    cached.params = makeBuffer(context.device, sizeof(params));
    cached.data = makeBuffer(context.device, data.size() * sizeof(float));
    if (!cached.params || !cached.data) return false;
    std::memcpy(cached.params.contents, &params, sizeof(params));
    std::memcpy(cached.data.contents, data.data(), data.size() * sizeof(float));
    dcpState.entry = cached;
    result = cached;
    return true;
}

bool getCachedLUT(MetalContext& context, const std::shared_ptr<LUT3D>& lut, CachedLUT* result) {
    if (!lut || !lut->isValid() || !result) return false;
    auto& lutState = lutCacheState();
    {
        std::lock_guard<std::mutex> lock(lutState.mutex);
        for (auto& cached : lutState.entries) {
            if (cached.key == lut.get()) {
                cached.lastUsed = ++lutState.clock;
                *result = cached;
                return true;
            }
        }
    }

    id<MTLTexture> texture = makeLUTTexture(context.device, *lut);
    if (!texture) return false;
    CachedLUT created;
    created.key = lut.get();
    created.owner = lut;
    created.texture = texture;
    created.lastUsed = 0;
    created.size = lut->getSize();
    created.domainMin = lut->domainMin();
    created.domainMax = lut->domainMax();

    std::lock_guard<std::mutex> lock(lutState.mutex);
    for (auto& cached : lutState.entries) {
        if (cached.key == lut.get()) {
            cached.lastUsed = ++lutState.clock;
            *result = cached;
            return true;
        }
    }
    created.lastUsed = ++lutState.clock;
    if (lutState.entries.size() >= kMaxCachedLUTs) {
        const auto oldest = std::min_element(
            lutState.entries.begin(), lutState.entries.end(),
            [](const CachedLUT& a, const CachedLUT& b) { return a.lastUsed < b.lastUsed; }
        );
        lutState.entries.erase(oldest);
    }
    lutState.entries.push_back(created);
    *result = created;
    return true;
}

bool uploadPrecomputedFilmOpticsGlow(
    PhotoRenderState& state,
    const FilmOpticsField& field,
    const FilmOpticsOptions& opt,
    __strong id<MTLBuffer>& outGlow,
    FilmOpticsGpuParams& outComp
) {
    MetalContext& context = *state.context;
    outGlow = nil;
    outComp = {};
    if (!opt.active() || field.empty()) return true;
    const bool hasHal = opt.halationAmount > 0.0f && field.halWidth > 0 && field.halHeight > 0 && !field.halGlow.empty();
    const bool hasBloom = opt.bloomAmount > 0.0f && field.bloomWidth > 0 && field.bloomHeight > 0 && !field.bloomGlow.empty();
    if (!hasHal && !hasBloom) {
        outGlow = context.filmOpticsDummyBuffer;
        return true;
    }
    const size_t halFloats = hasHal ? field.halGlow.size() : 0u;
    const size_t bloomFloats = hasBloom ? field.bloomGlow.size() : 0u;
    const size_t totalBytes = (halFloats + bloomFloats) * sizeof(float);
    if (totalBytes > state.smallBufferBudget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Precomputed Metal film optics glow buffer exceeds limit");
    }
    outGlow = state.session
        ? acquireMetalBuffer(context.device, state.session->foGlowBuf, totalBytes, state.smallBufferBudget)
        : makeBuffer(context.device, totalBytes);
    if (!outGlow) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal precomputed film optics glow buffer");
    }
    if (hasHal) {
        std::memcpy(outGlow.contents, field.halGlow.data(), halFloats * sizeof(float));
    }
    if (hasBloom) {
        std::memcpy(static_cast<float*>(outGlow.contents) + halFloats,
            field.bloomGlow.data(), bloomFloats * sizeof(float));
    }
    outComp.bloomOffsetFloats = static_cast<uint32_t>(halFloats);
    outComp.halProxyWidth = hasHal ? static_cast<uint32_t>(field.halWidth) : 0u;
    outComp.halProxyHeight = hasHal ? static_cast<uint32_t>(field.halHeight) : 0u;
    outComp.bloomProxyWidth = hasBloom ? static_cast<uint32_t>(field.bloomWidth) : 0u;
    outComp.bloomProxyHeight = hasBloom ? static_cast<uint32_t>(field.bloomHeight) : 0u;
    outComp.halationAmountNorm = filmOpticsAmountNorm(opt.halationAmount);
    outComp.halationHueNorm = filmOpticsHueNorm(opt.halationHue);
    outComp.bloomAmountNorm = filmOpticsAmountNorm(opt.bloomAmount);
    return true;
}

bool buildMetalFilmOpticsGlow(
    PhotoRenderState& state,
    const ImageData& displaySrgb,
    const FilmOpticsOptions& opt,
    __strong id<MTLBuffer>& outGlow,
    FilmOpticsGpuParams& outComp
) {
    outGlow = nil;
    outComp = {};
    if (!opt.active()) return true;
    const uint32_t srcW = static_cast<uint32_t>(displaySrgb.width);
    const size_t srcRowBytes = static_cast<size_t>(srcW) * sizeof(RGB);
    const size_t maxSrcRows = state.budget / srcRowBytes;
    if (maxSrcRows == 0) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Image row exceeds Metal buffer limit");
    }

    const bool hasHal = opt.halationAmount > 0.0f;
    const bool hasBloom = opt.bloomAmount > 0.0f;
    uint32_t halW = 0, halH = 0, bloomW = 0, bloomH = 0;
    id<MTLBuffer> halBuf = nil, bloomBuf = nil;
    if (hasHal && !runFilmOpticsProxyBuild(state, displaySrgb, false,
            filmOpticsThresholdNorm(opt.halationThreshold), opt.halationRadius, maxSrcRows, halW, halH, halBuf)) {
        return false;
    }
    if (hasBloom && !runFilmOpticsProxyBuild(state, displaySrgb, true,
            filmOpticsThresholdNorm(opt.bloomThreshold), opt.bloomRadius, maxSrcRows, bloomW, bloomH, bloomBuf)) {
        return false;
    }

    if (hasHal && hasBloom) {
        const size_t halBytes = halBuf.length;
        const size_t bloomBytes = bloomBuf.length;
        if (halBytes + bloomBytes > state.budget) {
            return state.failWith(GpuFailureKind::Unsupported,
                GpuBackendFault::UnsupportedCapability,
                "Combined Metal film optics glow buffer exceeds limit");
        }
        outGlow = makeBuffer(state.context->device, halBytes + bloomBytes);
        if (!outGlow) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal combined film optics glow buffer");
        }
        std::memcpy(outGlow.contents, halBuf.contents, halBytes);
        std::memcpy(static_cast<uint8_t*>(outGlow.contents) + halBytes, bloomBuf.contents, bloomBytes);
        outComp.bloomOffsetFloats = static_cast<uint32_t>(halBytes / sizeof(float));
    } else if (hasHal) {
        outGlow = halBuf;
        outComp.bloomOffsetFloats = 0u;
    } else if (hasBloom) {
        outGlow = bloomBuf;
        outComp.bloomOffsetFloats = 0u;
    }
    outComp.halProxyWidth = halW;
    outComp.halProxyHeight = halH;
    outComp.bloomProxyWidth = bloomW;
    outComp.bloomProxyHeight = bloomH;
    outComp.halationAmountNorm = filmOpticsAmountNorm(opt.halationAmount);
    outComp.halationHueNorm = filmOpticsHueNorm(opt.halationHue);
    outComp.bloomAmountNorm = filmOpticsAmountNorm(opt.bloomAmount);
    return true;
}

bool bindMetalTargetSurface(PhotoRenderState& state) {
    if (state.renderParams.gpuSurface == nullptr) return true;
    const auto* gs = state.renderParams.gpuSurface;
    if (gs->kind != GpuSurfaceKind::MetalIOSurface || !gs->nativeHandle) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Target GPU surface kind is not supported by Metal");
    }
    if (gs->width != state.targetWidth || gs->height != state.targetHeight) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Target GPU surface dimensions do not match render target size");
    }
    MTLPixelFormat mtlFormat = MTLPixelFormatInvalid;
    if (gs->pixelFormat == 3u) {
        mtlFormat = MTLPixelFormatBGRA8Unorm;
    } else if (gs->pixelFormat == 1u) {
        mtlFormat = MTLPixelFormatRGBA8Unorm;
    } else {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Target GPU surface pixel format is not supported by Metal");
    }
    IOSurfaceRef ioSurface = static_cast<IOSurfaceRef>(gs->nativeHandle);
    const size_t surfW = IOSurfaceGetWidth(ioSurface);
    const size_t surfH = IOSurfaceGetHeight(ioSurface);
    const size_t surfBpe = IOSurfaceGetBytesPerElement(ioSurface);
    const size_t surfRow = IOSurfaceGetBytesPerRow(ioSurface);
    if (surfW < state.targetWidth || surfH < state.targetHeight || surfBpe != 4u ||
        surfRow < static_cast<size_t>(state.targetWidth) * 4u) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "IOSurface dimensions or stride are incompatible with render target");
    }
    // 超限描述符会让 Metal 断言终止进程；报告不支持后调用方改走 CPU 缓冲区路径。
    if (!gpu::metalTex2DFits(state.context->device, state.targetWidth, state.targetHeight)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Target GPU surface exceeds the Metal 2D texture size limit");
    }
    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtlFormat
                                                                                  width:state.targetWidth
                                                                                 height:state.targetHeight
                                                                              mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    state.surfaceTexture = [state.context->device newTextureWithDescriptor:desc iosurface:ioSurface plane:0];
    if (!state.surfaceTexture) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to bind Metal texture to IOSurface");
    }
    return true;
}

bool encodeResidentOutputAndQuantize(
    PhotoRenderState& state,
    id<MTLBuffer> finalBuf,
    __strong id<MTLBuffer>& u8Buf,
    MetalImageStatsJob& statsJob
) {
    MetalContext& context = *state.context;
    const RenderParams& renderParams = state.renderParams;
    if (state.surfaceTexture != nil) {
        if (!ensureResidentEncoder(state)) return false;
        const OutputPostGpuParams qp{state.targetWidth, state.targetHeight, 0.0f, 4u};
        [state.activeEnc setComputePipelineState:context.quantizeTpdfTexturePipeline];
        [state.activeEnc setBytes:&qp length:sizeof(qp) atIndex:0];
        [state.activeEnc setBuffer:finalBuf offset:0 atIndex:1];
        [state.activeEnc setTexture:state.surfaceTexture atIndex:0];
        const NSUInteger maxT = std::max<NSUInteger>(
            1, context.quantizeTpdfTexturePipeline.maxTotalThreadsPerThreadgroup);
        const NSUInteger tx = std::min<NSUInteger>(16, maxT);
        const NSUInteger ty = std::max<NSUInteger>(1, std::min<NSUInteger>(16, maxT / tx));
        [state.activeEnc dispatchThreadgroups:MTLSizeMake((state.targetWidth + tx - 1) / tx, (state.targetHeight + ty - 1) / ty, 1)
                        threadsPerThreadgroup:MTLSizeMake(tx, ty, 1)];
        if (renderParams.gpuStats != nullptr && renderParams.gpuStats->output != nullptr &&
            (renderParams.gpuStats->computeHistogram || renderParams.gpuStats->computeClipping)) {
            [state.activeEnc endEncoding];
            state.activeEnc = nil;
            if (!encodeImageStatsMetalTexture(
                    (__bridge void*)context.device,
                    (__bridge void*)state.activeCmd,
                    (__bridge void*)state.surfaceTexture,
                    state.targetWidth,
                    state.targetHeight,
                    renderParams.gpuStats->computeClipping,
                    statsJob)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU surface stats pass");
            }
        }
    } else if (renderParams.directOutBuffer != nullptr) {
        u8Buf = state.session
            ? acquireMetalBuffer(context.device, state.session->uint8Out, state.directUint8Bytes, state.budget)
            : makeBuffer(context.device, state.directUint8Bytes);
        if (!u8Buf) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to allocate Metal GPU uint8 output buffer");
        }
        const uint32_t tgBits = (state.workParams.targetGamut & 0x3u) << 28;
        const OutputPostGpuParams qp{state.targetWidth, state.targetHeight, 0.0f, state.directChannels | tgBits};
        if (!dispatch1D(state.activeEnc, context.quantizeTpdfUint8Pipeline, qp, {finalBuf, u8Buf}, state.targetCount)) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to encode Metal GPU TPDF uint8 quantization pass");
        }
    }
    return true;
}

void copyBackResidentAtmoCaches(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    if (renderParams.intent == RenderIntent::Preview) return;
    if (state.builtGpuDehaze && renderParams.dehazeCache && state.builtDehazeKey != 0 &&
        state.dehazeFieldBuffer != nil) {
        const size_t atmoCount = static_cast<size_t>(state.builtDehazeAw) * static_cast<size_t>(state.builtDehazeAh);
        const auto* ptr = static_cast<const float*>(state.dehazeFieldBuffer.contents);
        auto& dc = *renderParams.dehazeCache;
        dc.processingVersion = renderParams.processingVersion;
        dc.fingerprint = state.builtDehazeKey;
        dc.sourceWidth = state.diagSrcW;
        dc.sourceHeight = state.diagSrcH;
        dc.workingWidth = static_cast<int>(state.processingWidth);
        dc.workingHeight = static_cast<int>(state.processingHeight);
        dc.width = static_cast<int>(state.builtDehazeAw);
        dc.height = static_cast<int>(state.builtDehazeAh);
        dc.slope.assign(ptr, ptr + atmoCount);
        dc.intercept.assign(ptr + atmoCount, ptr + 2u * atmoCount);
        dc.variance.assign(ptr + 2u * atmoCount, ptr + 3u * atmoCount);
        dc.airlight = RGB(ptr[3u * atmoCount], ptr[3u * atmoCount + 1u], ptr[3u * atmoCount + 2u]);
    }
    if (state.builtGpuClarity && renderParams.clarityCache && state.builtClarityKey != 0 &&
        state.clarityFieldBuffer != nil) {
        const size_t atmoCount = static_cast<size_t>(state.builtClarityAw) * static_cast<size_t>(state.builtClarityAh);
        const auto* ptr = static_cast<const float*>(state.clarityFieldBuffer.contents);
        auto& cc = *renderParams.clarityCache;
        cc.version = renderParams.processingVersion;
        cc.fingerprint = state.builtClarityKey;
        cc.sourceWidth = state.diagSrcW;
        cc.sourceHeight = state.diagSrcH;
        cc.workingWidth = static_cast<int>(state.processingWidth);
        cc.workingHeight = static_cast<int>(state.processingHeight);
        cc.width = static_cast<int>(state.builtClarityAw);
        cc.height = static_cast<int>(state.builtClarityAh);
        cc.medium.assign(ptr, ptr + atmoCount);
        cc.residual.assign(ptr + atmoCount, ptr + 2u * atmoCount);
    }
}

bool finalizeResidentOutput(
    PhotoRenderState& state,
    id<MTLBuffer> finalBuf,
    id<MTLBuffer> u8Buf,
    MetalImageStatsJob& statsJob,
    ImageData& output
) {
    const RenderParams& renderParams = state.renderParams;
    if (state.surfaceTexture != nil) {
        if (statsJob.impl) {
            ImageStats statsResult;
            if (!readImageStatsMetalJob(statsJob, statsResult)) {
                return state.failWith(GpuFailureKind::ProcessingError,
                    GpuBackendFault::DeviceError,
                    "Failed to read Metal GPU surface stats result");
            }
            *renderParams.gpuStats->output = std::move(statsResult);
            renderParams.gpuStats->computed = true;
            renderParams.gpuStats->clippingComputed = renderParams.gpuStats->computeClipping;
        }
        state.outcome.appliedGeometry = true;
        state.outcome.appliedOutputSharpening = true;
        state.outcome.wroteDirectBuffer = true;
    } else if (u8Buf && renderParams.directOutBuffer != nullptr) {
        std::unique_ptr<void, decltype(&std::free)> hostBytes(std::malloc(state.directUint8Bytes), std::free);
        if (!hostBytes) {
            return state.failWith(GpuFailureKind::OutOfMemory,
                GpuBackendFault::DeviceError,
                "Out of host memory allocating GPU direct output buffer");
        }
        std::memcpy(hostBytes.get(), u8Buf.contents, state.directUint8Bytes);
        auto* ob = renderParams.directOutBuffer;
        ob->data = hostBytes.release();
        ob->sizeBytes = state.directUint8Bytes;
        ob->width = state.targetWidth;
        ob->height = state.targetHeight;
        ob->strideBytes = static_cast<uint32_t>(static_cast<size_t>(state.targetWidth) * state.directChannels);
        ob->format = (state.directChannels == 4u)
            ? PixelBufferFormat::RGBA8 : PixelBufferFormat::RGB8;
        state.outcome.appliedGeometry = true;
        state.outcome.appliedOutputSharpening = true;
        state.outcome.wroteDirectBuffer = true;
    } else {
        ImageData result(static_cast<int>(state.targetWidth), static_cast<int>(state.targetHeight));
        std::memcpy(result.pixels.data(), finalBuf.contents, state.dstBytes);
        output = std::move(result);
    }
    if (state.session) state.session->lastResident = true;
    state.executedTier = GpuExecutionTier::Resident;
    return true;
}

} // namespace sony2fuji::metal_photo

#endif // __APPLE__
