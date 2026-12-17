#include "analog_engine.h"
#include "export_gate.h"

#if defined(__APPLE__) && defined(RAWLAB_ANALOG_ENABLE_METAL)

#include "gpu/metal_analog_shaders.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <TargetConditionals.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace rawlab::analog {
namespace {

inline float smoothstepHost(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct ScatterParams {
    uint32_t width;
    uint32_t height;
    uint32_t recoveryEnabled;
    int32_t recoveryRing;
    float recoverySat;
    float clipStart;
    float boostStops;
    float boostGain;
};

struct DownsampleParams {
    int32_t srcWidth;
    int32_t srcHeight;
    int32_t dstWidth;
    int32_t dstHeight;
    uint32_t edgeMode;
};

struct BlurParams {
    int32_t width;
    int32_t height;
    int32_t radius;
    uint32_t edgeMode;
    float mirrorGain;
    float weights[65];
};

struct DiffCompositeParams {
    uint32_t width;
    uint32_t height;
    uint32_t scaleCount;
    uint32_t sameSizeMask;
    float directR;
    float directG;
    float directB;
    float w0R; float w0G; float w0B;
    float w1R; float w1G; float w1B;
    float w2R; float w2G; float w2B;
    float w3R; float w3G; float w3B;
};

struct alignas(16) Float4 {
    float x;
    float y;
    float z;
    float w;
};

struct FilmPrepParams {
    uint32_t width;
    uint32_t height;
    uint32_t hasUvTable;
    uint32_t uvGridN;
    float userExpScale;
    float rawWbGainR;
    float rawWbGainG;
    float rawWbGainB;
};

struct FilmPierceCanvasParams {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t dstWidth;
    uint32_t dstHeight;
    uint32_t canvasDiv;
    uint32_t pad0;
    float halThreshold;
    float halKnee;
};

struct MtfBlurParams {
    uint32_t width;
    uint32_t height;
    int32_t radius;
    uint32_t pad0;
    float mtfStrength;
    float pad1;
    float pad2;
    float pad3;
    Float4 weights[17];
};

struct HalationCompositeParams {
    uint32_t width;
    uint32_t height;
    float amount;
    float blueLeak;
    float wR0; float wR1; float wR2; float pad2;
    float wG0; float wG1; float wG2; float pad3;
    Float4 uvR[3];
    Float4 uvG[3];
};

struct FilmStockGrainParams {
    uint32_t width;
    uint32_t height;
    uint32_t useC2C;
    uint32_t runGrain;
    uint32_t isReversal;
    uint32_t isMono;
    uint32_t grainSeed;
    uint32_t clumpSeed;
    uint32_t hasExtGrainCurves;
    uint32_t pad0;
    uint32_t pad1;
    uint32_t pad2;
    float stockExpScale;
    float normScaleX;
    float normScaleY;
    float grainsPerShort;
    float fineNyquist;
    float clumpNyquist;
    float subPixelClumpBoost;
    float ampBase;
    float baseClump;
    float baseChroma;
    float exposureCoupling;
    float chMulR;
    float chMulG;
    float chMulB;
    // Full-frame grain coordinates (ViewFrame): u = (roiOriginX + (x + 0.5) * roiStepX) / roiDenomX, same for v.
    float roiOriginX;
    float roiStepX;
    float roiDenomX;
    float roiOriginY;
    float roiStepY;
    float roiDenomY;
    float grainCurves[48];
};

struct DirStepParams {
    uint32_t width;
    uint32_t height;
    uint32_t pad0;
    uint32_t pad1;
    float dirStrength;
    float w0;
    float wCross;
    float blendOrig;
};

struct AcutanceDiffParams {
    uint32_t width;
    uint32_t height;
    float amount;
    float ringing;
};

struct ScanAutoWbParams {
    uint32_t width;
    uint32_t height;
    uint32_t isV4;
    uint32_t isMono;
    Float4 scanRow0;
    Float4 scanRow1;
    Float4 scanRow2;
    Float4 invGammaHi_pad;
    Float4 invGammaSh_pad;
    Float4 blackFloor_pad;
    Float4 scanGain_pad;
    Float4 labParams;
};

struct FilmFinishParams {
    uint32_t width;
    uint32_t height;
    uint32_t hasVib;
    uint32_t hasDen;
    uint32_t hasSep;
    uint32_t hasPrint;
    uint32_t displayInput;
    uint32_t outputMode;
    uint32_t useAutoWb;
    uint32_t isMonochrome;
    uint32_t pad0;
    uint32_t pad1;
    float absVib;
    float absDen;
    float absSep;
    float strength;
    Float4 scanRow0;
    Float4 scanRow1;
    Float4 scanRow2;
    Float4 invGammaHi_pad;
    Float4 invGammaSh_pad;
    Float4 blackFloor_pad;
    Float4 scanGain_pad;
};

struct MetalAnalogState {
    std::mutex mutex;
    uint64_t deviceRegistryId = 0;
    id<MTLDevice> device = nil;
    id<MTLComputePipelineState> scatterPipe = nil;
    id<MTLComputePipelineState> downsampleHPipe = nil;
    id<MTLComputePipelineState> downsampleVPipe = nil;
    id<MTLComputePipelineState> blurHPipe = nil;
    id<MTLComputePipelineState> blurVPipe = nil;
    id<MTLComputePipelineState> diffCompPipe = nil;
    id<MTLComputePipelineState> filmPrepPipe = nil;
    id<MTLComputePipelineState> mtfBlurHPipe = nil;
    id<MTLComputePipelineState> mtfBlurVPipe = nil;
    id<MTLComputePipelineState> pierceCanvasPipe = nil;
    id<MTLComputePipelineState> halCompPipe = nil;
    id<MTLComputePipelineState> stockGrainPipe = nil;
    id<MTLComputePipelineState> dirStepPipe = nil;
    id<MTLComputePipelineState> acutanceSubPipe = nil;
    id<MTLComputePipelineState> acutanceApplyPipe = nil;
    id<MTLComputePipelineState> scanAutoWbPipe = nil;
    id<MTLComputePipelineState> filmFinishPipe = nil;
    id<MTLBuffer> autoGainBuf = nil;
    id<MTLTexture> dummyTex2D = nil;
    id<MTLTexture> dummyTex3D = nil;
    std::unordered_map<const Lut3DData*, id<MTLTexture>> lutCache;
    std::unordered_map<const UvExposureTable*, id<MTLTexture>> uvCache;

    void clearCachesLocked() {
        lutCache.clear();
        uvCache.clear();
    }

    void resetAllLocked() {
        clearCachesLocked();
        device = nil;
        deviceRegistryId = 0;
        scatterPipe = nil;
        downsampleHPipe = nil;
        downsampleVPipe = nil;
        blurHPipe = nil;
        blurVPipe = nil;
        diffCompPipe = nil;
        filmPrepPipe = nil;
        mtfBlurHPipe = nil;
        mtfBlurVPipe = nil;
        pierceCanvasPipe = nil;
        halCompPipe = nil;
        stockGrainPipe = nil;
        dirStepPipe = nil;
        acutanceSubPipe = nil;
        acutanceApplyPipe = nil;
        scanAutoWbPipe = nil;
        filmFinishPipe = nil;
        autoGainBuf = nil;
        dummyTex2D = nil;
        dummyTex3D = nil;
    }

    bool ensureReadyLocked(id<MTLDevice> dev) {
        if (!dev) return false;
        const uint64_t regId = dev.registryID;
        if (device == dev && deviceRegistryId == regId && filmFinishPipe != nil) {
            return true;
        }
        resetAllLocked();

        NSError* error = nil;
        NSString* src = [NSString stringWithUTF8String:kMetalAnalogShaderSource];
        MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:opts error:&error];
        if (!lib) {
            return false;
        }
        auto makePipe = [&](NSString* name) -> id<MTLComputePipelineState> {
            id<MTLFunction> fn = [lib newFunctionWithName:name];
            if (!fn) return nil;
            NSError* pipeErr = nil;
            return [dev newComputePipelineStateWithFunction:fn error:&pipeErr];
        };

        scatterPipe = makePipe(@"analogDiffusionScatterSource");
        downsampleHPipe = makePipe(@"analogDownsampleH");
        downsampleVPipe = makePipe(@"analogDownsampleV");
        blurHPipe = makePipe(@"analogBlurH");
        blurVPipe = makePipe(@"analogBlurV");
        diffCompPipe = makePipe(@"analogDiffusionComposite");
        filmPrepPipe = makePipe(@"analogFilmPrepLinear");
        mtfBlurHPipe = makePipe(@"analogFilmMtfBlurH");
        mtfBlurVPipe = makePipe(@"analogFilmMtfBlurV");
        pierceCanvasPipe = makePipe(@"analogFilmPierceToCanvas");
        halCompPipe = makePipe(@"analogFilmHalationComposite");
        stockGrainPipe = makePipe(@"analogFilmStockAndGrain");
        dirStepPipe = makePipe(@"analogFilmDirInhibitStep");
        acutanceSubPipe = makePipe(@"analogAcutanceSubtract");
        acutanceApplyPipe = makePipe(@"analogAcutanceApply");
        scanAutoWbPipe = makePipe(@"analogScanAutoWb");
        filmFinishPipe = makePipe(@"analogFilmLabPrintFinish");

        if (!scatterPipe || !downsampleHPipe || !downsampleVPipe || !blurHPipe || !blurVPipe ||
            !diffCompPipe || !filmPrepPipe || !mtfBlurHPipe || !mtfBlurVPipe || !pierceCanvasPipe ||
            !halCompPipe || !stockGrainPipe || !dirStepPipe ||
            !acutanceSubPipe || !acutanceApplyPipe || !scanAutoWbPipe || !filmFinishPipe) {
            resetAllLocked();
            return false;
        }

        const float initGain[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        autoGainBuf = [dev newBufferWithBytes:initGain length:sizeof(initGain) options:MTLResourceStorageModeShared];
        if (!autoGainBuf) {
            resetAllLocked();
            return false;
        }

        MTLTextureDescriptor* d2 = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                      width:1 height:1 mipmapped:NO];
        d2.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        d2.storageMode = MTLStorageModePrivate;
        dummyTex2D = [dev newTextureWithDescriptor:d2];

        MTLTextureDescriptor* d3 = [[MTLTextureDescriptor alloc] init];
        d3.textureType = MTLTextureType3D;
        d3.pixelFormat = MTLPixelFormatRGBA16Float;
        d3.width = 1;
        d3.height = 1;
        d3.depth = 1;
        d3.usage = MTLTextureUsageShaderRead;
        d3.storageMode = MTLStorageModeShared;
        dummyTex3D = [dev newTextureWithDescriptor:d3];
        if (!dummyTex2D || !dummyTex3D) {
            resetAllLocked();
            return false;
        }
        const uint16_t zeroHalf4[4] = {0, 0, 0, 0x3C00};
        [dummyTex3D replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1)
                      mipmapLevel:0 slice:0 withBytes:zeroHalf4 bytesPerRow:8 bytesPerImage:8];

        device = dev;
        deviceRegistryId = regId;
        return true;
    }

    id<MTLTexture> getOrUploadLut3DLocked(const Lut3DData* lut) {
        if (!lut || lut->size <= 0) return dummyTex3D;
        auto it = lutCache.find(lut);
        if (it != lutCache.end()) return it->second;

        const int n = lut->size;
        MTLTextureDescriptor* desc = [[MTLTextureDescriptor alloc] init];
        desc.textureType = MTLTextureType3D;
        desc.pixelFormat = MTLPixelFormatRGBA16Float;
        desc.width = static_cast<NSUInteger>(n);
        desc.height = static_cast<NSUInteger>(n);
        desc.depth = static_cast<NSUInteger>(n);
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [device newTextureWithDescriptor:desc];
        if (!tex) return nil;

        const size_t voxCount = static_cast<size_t>(n) * n * n;
        std::vector<uint16_t> rgba16(voxCount * 4u);
        for (size_t i = 0; i < voxCount; ++i) {
            rgba16[i * 4 + 0] = floatToHalf(lut->rgb[i * 3 + 0]);
            rgba16[i * 4 + 1] = floatToHalf(lut->rgb[i * 3 + 1]);
            rgba16[i * 4 + 2] = floatToHalf(lut->rgb[i * 3 + 2]);
            rgba16[i * 4 + 3] = 0x3C00u; // 1.0 in fp16
        }
        const NSUInteger bytesPerRow = static_cast<NSUInteger>(n) * 4u * sizeof(uint16_t);
        const NSUInteger bytesPerImage = bytesPerRow * static_cast<NSUInteger>(n);
        [tex replaceRegion:MTLRegionMake3D(0, 0, 0, n, n, n)
               mipmapLevel:0 slice:0 withBytes:rgba16.data()
               bytesPerRow:bytesPerRow bytesPerImage:bytesPerImage];
        lutCache[lut] = tex;
        return tex;
    }

    id<MTLTexture> getOrUploadUvTableLocked(const UvExposureTable* table) {
        if (!table || table->gridN < 8) return dummyTex2D;
        auto it = uvCache.find(table);
        if (it != uvCache.end()) return it->second;

        const int n = table->gridN;
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                        width:static_cast<NSUInteger>(n)
                                                                                       height:static_cast<NSUInteger>(n)
                                                                                    mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead;
        desc.storageMode = MTLStorageModeShared;
        id<MTLTexture> tex = [device newTextureWithDescriptor:desc];
        if (!tex) return nil;

        const size_t pxCount = static_cast<size_t>(n) * static_cast<size_t>(n);
        std::vector<float> rgba32(pxCount * 4u);
        for (size_t i = 0; i < pxCount; ++i) {
            rgba32[i * 4 + 0] = table->rgb[i * 3 + 0];
            rgba32[i * 4 + 1] = table->rgb[i * 3 + 1];
            rgba32[i * 4 + 2] = table->rgb[i * 3 + 2];
            rgba32[i * 4 + 3] = 1.0f;
        }
        const NSUInteger bytesPerRow = static_cast<NSUInteger>(n) * 4u * sizeof(float);
        [tex replaceRegion:MTLRegionMake2D(0, 0, n, n) mipmapLevel:0 withBytes:rgba32.data() bytesPerRow:bytesPerRow];
        uvCache[table] = tex;
        return tex;
    }
};

MetalAnalogState& metalState() {
    static auto* s = new MetalAnalogState();
    return *s;
}

int maxMetalTex2DDim(id<MTLDevice> dev) noexcept {
#if TARGET_OS_OSX
    (void)dev;
    return 16384;
#else
    if (!dev) return 16384;
    if (@available(iOS 13.0, *)) {
        return [dev supportsFamily:MTLGPUFamilyApple3] ? 16384 : 8192;
    }
    return 16384;
#endif
}

id<MTLTexture> makePrivateTex2D(id<MTLDevice> dev, int w, int h) {
    const int maxDim = maxMetalTex2DDim(dev);
    if (!dev || w <= 0 || h <= 0 || w > maxDim || h > maxDim) return nil;
    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                    width:static_cast<NSUInteger>(w)
                                                                                   height:static_cast<NSUInteger>(h)
                                                                                mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    desc.storageMode = MTLStorageModePrivate;
    return [dev newTextureWithDescriptor:desc];
}

id<MTLTexture> makePrivateFloat4Tex2D(id<MTLDevice> dev, int w, int h, int& counter) {
    const int maxDim = maxMetalTex2DDim(dev);
    if (!dev || w <= 0 || h <= 0 || w > maxDim || h > maxDim) return nil;
    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                                                    width:static_cast<NSUInteger>(w)
                                                                                   height:static_cast<NSUInteger>(h)
                                                                                mipmapped:NO];
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    desc.storageMode = MTLStorageModePrivate;
    id<MTLTexture> tex = [dev newTextureWithDescriptor:desc];
    if (tex) ++counter;
    return tex;
}

MtfBlurParams makeMtfBlurParams(int w, int h, const float sigmaPx[3], float strength) {
    MtfBlurParams mp{};
    mp.width = static_cast<uint32_t>(w);
    mp.height = static_cast<uint32_t>(h);
    mp.mtfStrength = strength;
    const float maxSig = std::max({sigmaPx[0], sigmaPx[1], sigmaPx[2]});
    const int rad = std::clamp(static_cast<int>(std::ceil(3.5f * maxSig)), 1, 16);
    mp.radius = rad;
    for (int c = 0; c < 3; ++c) {
        const float sig = std::max(0.05f, sigmaPx[c]);
        double sum = 1.0;
        float wArr[17]{};
        wArr[0] = 1.0f;
        for (int d = 1; d <= rad; ++d) {
            const float wk = (sigmaPx[c] <= 0.05f) ? 0.0f : std::exp(-static_cast<float>(d) / sig);
            wArr[d] = wk;
            sum += 2.0 * wk;
        }
        const float inv = 1.0f / static_cast<float>(std::max(sum, 1e-8));
        for (int d = 0; d <= rad; ++d) {
            if (c == 0) mp.weights[d].x = wArr[d] * inv;
            else if (c == 1) mp.weights[d].y = wArr[d] * inv;
            else mp.weights[d].z = wArr[d] * inv;
        }
    }
    return mp;
}

void dispatch2D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pipe, int w, int h);
BlurParams makeBlurParams(int w, int h, float sigma, EdgeMode edge, float edgeGain);

bool encodeDownsampleOnce(
    id<MTLCommandBuffer> cmd,
    id<MTLDevice> dev,
    MetalAnalogState& st,
    id<MTLTexture> srcTex,
    id<MTLTexture> dstTex,
    EdgeMode edge
) {
    const int sw = static_cast<int>(srcTex.width);
    const int sh = static_cast<int>(srcTex.height);
    const int dw = static_cast<int>(dstTex.width);
    const int dh = static_cast<int>(dstTex.height);
    id<MTLTexture> tmp = makePrivateTex2D(dev, dw, sh);
    if (!tmp) return false;
    DownsampleParams dp{sw, sh, dw, dh, static_cast<uint32_t>(edge)};
    id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
    if (!enc) return false;
    [enc setComputePipelineState:st.downsampleHPipe];
    [enc setBytes:&dp length:sizeof(dp) atIndex:0];
    [enc setTexture:srcTex atIndex:0];
    [enc setTexture:tmp atIndex:1];
    dispatch2D(enc, st.downsampleHPipe, dw, sh);

    [enc setComputePipelineState:st.downsampleVPipe];
    [enc setBytes:&dp length:sizeof(dp) atIndex:0];
    [enc setTexture:tmp atIndex:0];
    [enc setTexture:dstTex atIndex:1];
    dispatch2D(enc, st.downsampleVPipe, dw, dh);
    [enc endEncoding];
    return true;
}

id<MTLTexture> encodeSeparableBlurWithScratch(
    id<MTLCommandBuffer> cmd,
    id<MTLDevice> /*dev*/,
    MetalAnalogState& st,
    id<MTLTexture> srcTex,
    id<MTLTexture> tmpTex,
    id<MTLTexture> dstTex,
    float sigma,
    EdgeMode edge,
    float edgeGain = 1.0f
) {
    const int w = static_cast<int>(srcTex.width);
    const int h = static_cast<int>(srcTex.height);
    BlurParams bp = makeBlurParams(w, h, sigma, edge, edgeGain);
    id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
    if (!enc) return nil;
    [enc setComputePipelineState:st.blurHPipe];
    [enc setBytes:&bp length:sizeof(bp) atIndex:0];
    [enc setTexture:srcTex atIndex:0];
    [enc setTexture:tmpTex atIndex:1];
    dispatch2D(enc, st.blurHPipe, w, h);

    [enc setComputePipelineState:st.blurVPipe];
    [enc setBytes:&bp length:sizeof(bp) atIndex:0];
    [enc setTexture:tmpTex atIndex:0];
    [enc setTexture:dstTex atIndex:1];
    dispatch2D(enc, st.blurVPipe, w, h);
    [enc endEncoding];
    return dstTex;
}

void dispatch2D(id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pipe, int w, int h) {
    const NSUInteger tw = std::min<NSUInteger>(16u, pipe.threadExecutionWidth);
    const NSUInteger th = std::max<NSUInteger>(1u, std::min<NSUInteger>(16u, pipe.maxTotalThreadsPerThreadgroup / tw));
    const MTLSize tg = MTLSizeMake(tw, th, 1);
    const MTLSize grid = MTLSizeMake((static_cast<NSUInteger>(w) + tw - 1u) / tw,
                                     (static_cast<NSUInteger>(h) + th - 1u) / th, 1);
    [enc dispatchThreadgroups:grid threadsPerThreadgroup:tg];
}

BlurParams makeBlurParams(int w, int h, float sigma, EdgeMode edge, float edgeGain) {
    BlurParams bp{};
    bp.width = w;
    bp.height = h;
    bp.edgeMode = static_cast<uint32_t>(edge);
    bp.mirrorGain = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;
    if (sigma < 0.2f) {
        bp.radius = 0;
        bp.weights[0] = 1.0f;
        return bp;
    }
    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    bp.radius = rad;
    const float inv2s2 = 0.5f / (sigma * sigma);
    double sum = 1.0;
    bp.weights[0] = 1.0f;
    for (int d = 1; d <= rad; ++d) {
        const float k = std::exp(-static_cast<float>(d * d) * inv2s2);
        bp.weights[d] = k;
        sum += 2.0 * k;
    }
    const float invSum = 1.0f / static_cast<float>(std::max(sum, 1e-8));
    for (int d = 0; d <= rad; ++d) bp.weights[d] *= invSum;
    return bp;
}

bool encodeDownsampleMipChain(
    id<MTLCommandBuffer> cmd,
    id<MTLDevice> dev,
    MetalAnalogState& st,
    id<MTLTexture> baseTex,
    int maxLevels,
    EdgeMode edge,
    std::vector<id<MTLTexture>>& outMips
) {
    outMips.clear();
    outMips.push_back(baseTex);
    for (int level = 1; level < maxLevels; ++level) {
        id<MTLTexture> prev = outMips.back();
        const int sw = static_cast<int>(prev.width);
        const int sh = static_cast<int>(prev.height);
        if (sw <= 2 && sh <= 2) break;
        const int dw = std::max(1, (sw + 1) / 2);
        const int dh = std::max(1, (sh + 1) / 2);

        id<MTLTexture> tmp = makePrivateTex2D(dev, dw, sh);
        id<MTLTexture> dst = makePrivateTex2D(dev, dw, dh);
        if (!tmp || !dst) return false;

        DownsampleParams dp{sw, sh, dw, dh, static_cast<uint32_t>(edge)};
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        if (!enc) return false;
        [enc setComputePipelineState:st.downsampleHPipe];
        [enc setBytes:&dp length:sizeof(dp) atIndex:0];
        [enc setTexture:prev atIndex:0];
        [enc setTexture:tmp atIndex:1];
        dispatch2D(enc, st.downsampleHPipe, dw, sh);

        [enc setComputePipelineState:st.downsampleVPipe];
        [enc setBytes:&dp length:sizeof(dp) atIndex:0];
        [enc setTexture:tmp atIndex:0];
        [enc setTexture:dst atIndex:1];
        dispatch2D(enc, st.downsampleVPipe, dw, dh);
        [enc endEncoding];

        outMips.push_back(dst);
    }
    return true;
}

id<MTLTexture> encodeSeparableBlur(
    id<MTLCommandBuffer> cmd,
    id<MTLDevice> dev,
    MetalAnalogState& st,
    id<MTLTexture> srcTex,
    float sigma,
    EdgeMode edge,
    float edgeGain = 1.0f
) {
    const int w = static_cast<int>(srcTex.width);
    const int h = static_cast<int>(srcTex.height);
    if (sigma < 0.2f) return srcTex;
    id<MTLTexture> tmp = makePrivateTex2D(dev, w, h);
    id<MTLTexture> dst = makePrivateTex2D(dev, w, h);
    if (!tmp || !dst) return nil;

    BlurParams bp = makeBlurParams(w, h, sigma, edge, edgeGain);
    id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
    if (!enc) return nil;
    [enc setComputePipelineState:st.blurHPipe];
    [enc setBytes:&bp length:sizeof(bp) atIndex:0];
    [enc setTexture:srcTex atIndex:0];
    [enc setTexture:tmp atIndex:1];
    dispatch2D(enc, st.blurHPipe, w, h);

    [enc setComputePipelineState:st.blurVPipe];
    [enc setBytes:&bp length:sizeof(bp) atIndex:0];
    [enc setTexture:tmp atIndex:0];
    [enc setTexture:dst atIndex:1];
    dispatch2D(enc, st.blurVPipe, w, h);
    [enc endEncoding];
    return dst;
}

} // namespace

int32_t runDiffusionMetalImpl(
    const rawlab_analog_metal_view_v1* view,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_metal_view_v1) ||
        !view->mtl_device || !view->mtl_command_queue || !view->linear_in_buffer ||
        view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size != sizeof(rawlab_analog_diffusion_exec_v1) || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    {
        id<MTLDevice> devCheck = (__bridge id<MTLDevice>)view->mtl_device;
        id<MTLBuffer> linCheck = (__bridge id<MTLBuffer>)view->linear_in_buffer;
        const int maxDim = maxMetalTex2DDim(devCheck);
        if (view->width > maxDim || view->height > maxDim) {
            return RAWLAB_ANALOG_UNAVAILABLE;
        }
        const uint64_t requiredBytes =
            static_cast<uint64_t>(view->width) * static_cast<uint64_t>(view->height) * 3ull * sizeof(float);
        if (static_cast<uint64_t>(linCheck.length) < requiredBytes) {
            return RAWLAB_ANALOG_INVALID_ARGUMENT;
        }
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedDiffusionParams p{};
    if (!parseDiffusionParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.intensity <= 1e-5f) return RAWLAB_ANALOG_OK;

    const DiffusionRecord* rec = store->findDiffusion(p.family, p.preset);
    if (!rec) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkDiffusionExport(exec->purpose, *rec);
    if (gate != RAWLAB_ANALOG_OK) return gate;

    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)view->mtl_device;
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)view->mtl_command_queue;
        id<MTLBuffer> linBuf = (__bridge id<MTLBuffer>)view->linear_in_buffer;

        auto& st = metalState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;

        const int w = view->width;
        const int h = view->height;
        // A viewport render scales the PSF from the full frame, not from the (padded) viewport.
        const ViewFrame frame = viewFrame(*view);
        const float sigmaFactor = diffusionSigmaFactor(std::max(frame.frameWidth, frame.frameHeight), p.focalMm);

        struct ScalePlan {
            int level = 0;
            float effSigma = 0.0f;
            std::array<float, 3> weight{};
        };
        std::vector<ScalePlan> plan;
        std::array<float, 3> totalWeight{0.0f, 0.0f, 0.0f};
        int maxLevelNeeded = 0;

        // Compute mip chain sizes ahead of time so we only build up to maxLevelNeeded.
        std::vector<std::pair<int, int>> mipDims;
        mipDims.emplace_back(w, h);
        for (int lv = 1; lv < 7; ++lv) {
            if (mipDims.back().first <= 2 && mipDims.back().second <= 2) break;
            mipDims.emplace_back(std::max(1, (mipDims.back().first + 1) / 2),
                                 std::max(1, (mipDims.back().second + 1) / 2));
        }

        for (uint32_t k = 0; k < rec->scaleCount && k < 4u; ++k) {
            const float sigmaPx = rec->sigma[k] * sigmaFactor;
            const float wMax = std::max({rec->weight[k][0], rec->weight[k][1], rec->weight[k][2]});
            if (sigmaPx <= 0.05f || wMax <= 1e-6f) continue;

            int level = 0;
            while (level + 1 < static_cast<int>(mipDims.size()) &&
                   (sigmaPx / static_cast<float>(1 << level)) > 4.0f) {
                ++level;
            }
            const float mipScale = static_cast<float>(mipDims[level].first) / static_cast<float>(w);
            const float levelSigma = sigmaPx * mipScale;
            const float preVar = level > 0 ? (0.42f * static_cast<float>(level)) : 0.0f;
            const float effSigma = std::sqrt(std::max(0.04f, levelSigma * levelSigma - preVar));

            ScalePlan sp{};
            sp.level = level;
            sp.effSigma = effSigma;
            for (int c = 0; c < 3; ++c) {
                sp.weight[c] = rec->weight[k][c] * p.intensity;
                totalWeight[c] += sp.weight[c];
            }
            maxLevelNeeded = std::max(maxLevelNeeded, level);
            plan.push_back(sp);
        }
        if (plan.empty()) return RAWLAB_ANALOG_OK;

        std::array<float, 3> normScale{1.0f, 1.0f, 1.0f};
        for (int c = 0; c < 3; ++c) {
            if (totalWeight[c] > 0.90f) {
                normScale[c] = 0.90f / totalWeight[c];
                totalWeight[c] = 0.90f;
            }
        }
        for (auto& sp : plan) {
            for (int c = 0; c < 3; ++c) sp.weight[c] *= normScale[c];
        }

        id<MTLTexture> scatterBase = makePrivateTex2D(dev, w, h);
        if (!scatterBase) return RAWLAB_ANALOG_OUT_OF_MEMORY;

        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        if (!cmd) return RAWLAB_ANALOG_PROCESSING_ERROR;

        // Pass 1: build highlight scatter source
        ScatterParams sc{};
        sc.width = static_cast<uint32_t>(w);
        sc.height = static_cast<uint32_t>(h);
        sc.recoveryEnabled = p.recoveryEnabled ? 1u : 0u;
        sc.recoveryRing = std::clamp(static_cast<int>(std::lround(p.recoveryRadius)), 2, 24);
        sc.recoverySat = std::clamp(p.recoverySaturation, 0.0f, 3.0f);
        sc.clipStart = p.clipStart;
        sc.boostStops = p.boostStops;
        sc.boostGain = std::exp2(std::clamp(p.boostStops, 0.0f, 4.0f));
        {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.scatterPipe];
            [enc setBytes:&sc length:sizeof(sc) atIndex:0];
            [enc setBuffer:linBuf offset:0 atIndex:1];
            [enc setTexture:scatterBase atIndex:0];
            dispatch2D(enc, st.scatterPipe, w, h);
            [enc endEncoding];
        }

        // Pass 2: mip pyramid
        std::vector<id<MTLTexture>> mips;
        if (!encodeDownsampleMipChain(cmd, dev, st, scatterBase, maxLevelNeeded + 1, p.edgeMode, mips)) {
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }

        // Pass 3: per-scale separable Gaussian blur
        std::array<id<MTLTexture>, 4> scaleTex{st.dummyTex2D, st.dummyTex2D, st.dummyTex2D, st.dummyTex2D};
        uint32_t sameSizeMask = 0u;
        for (size_t k = 0; k < plan.size(); ++k) {
            id<MTLTexture> srcMip = mips[static_cast<size_t>(plan[k].level)];
            id<MTLTexture> blurred = encodeSeparableBlur(cmd, dev, st, srcMip, plan[k].effSigma, p.edgeMode, p.edgeGain);
            if (!blurred) return RAWLAB_ANALOG_OUT_OF_MEMORY;
            scaleTex[k] = blurred;
            if (static_cast<int>(blurred.width) == w && static_cast<int>(blurred.height) == h) {
                sameSizeMask |= (1u << k);
            }
        }

        // Pass 4: energy-conserving composite into linBuf
        DiffCompositeParams cp{};
        cp.width = static_cast<uint32_t>(w);
        cp.height = static_cast<uint32_t>(h);
        cp.scaleCount = static_cast<uint32_t>(plan.size());
        cp.sameSizeMask = sameSizeMask;
        cp.directR = 1.0f - totalWeight[0];
        cp.directG = 1.0f - totalWeight[1];
        cp.directB = 1.0f - totalWeight[2];
        if (plan.size() > 0) { cp.w0R = plan[0].weight[0]; cp.w0G = plan[0].weight[1]; cp.w0B = plan[0].weight[2]; }
        if (plan.size() > 1) { cp.w1R = plan[1].weight[0]; cp.w1G = plan[1].weight[1]; cp.w1B = plan[1].weight[2]; }
        if (plan.size() > 2) { cp.w2R = plan[2].weight[0]; cp.w2G = plan[2].weight[1]; cp.w2B = plan[2].weight[2]; }
        if (plan.size() > 3) { cp.w3R = plan[3].weight[0]; cp.w3G = plan[3].weight[1]; cp.w3B = plan[3].weight[2]; }
        {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.diffCompPipe];
            [enc setBytes:&cp length:sizeof(cp) atIndex:0];
            [enc setBuffer:linBuf offset:0 atIndex:1];
            [enc setTexture:scaleTex[0] atIndex:0];
            [enc setTexture:scaleTex[1] atIndex:1];
            [enc setTexture:scaleTex[2] atIndex:2];
            [enc setTexture:scaleTex[3] atIndex:3];
            dispatch2D(enc, st.diffCompPipe, w, h);
            [enc endEncoding];
        }

        [cmd commit];
        [cmd waitUntilCompleted];
        return (cmd.status == MTLCommandBufferStatusCompleted) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
    }
}

int32_t runFilmMetalImpl(
    const rawlab_analog_metal_view_v1* view,
    const rawlab_analog_film_exec_v1* exec
) {
    if (!view || view->struct_size != sizeof(rawlab_analog_metal_view_v1) ||
        !view->mtl_device || !view->mtl_command_queue ||
        !view->linear_in_buffer || !view->output_buffer ||
        view->width <= 0 || view->height <= 0 ||
        !exec || exec->struct_size < RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    {
        id<MTLDevice> devCheck = (__bridge id<MTLDevice>)view->mtl_device;
        id<MTLBuffer> linCheck = (__bridge id<MTLBuffer>)view->linear_in_buffer;
        id<MTLBuffer> outCheck = (__bridge id<MTLBuffer>)view->output_buffer;
        const int maxDim = maxMetalTex2DDim(devCheck);
        if (view->width > maxDim || view->height > maxDim) {
            return RAWLAB_ANALOG_UNAVAILABLE;
        }
        const uint64_t requiredBytes =
            static_cast<uint64_t>(view->width) * static_cast<uint64_t>(view->height) * 3ull * sizeof(float);
        if (static_cast<uint64_t>(linCheck.length) < requiredBytes ||
            static_cast<uint64_t>(outCheck.length) < requiredBytes) {
            return RAWLAB_ANALOG_INVALID_ARGUMENT;
        }
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedFilmParams p{};
    if (!parseFilmParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled) {
        @autoreleasepool {
            id<MTLDevice> dev = (__bridge id<MTLDevice>)view->mtl_device;
            id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)view->mtl_command_queue;
            id<MTLBuffer> linInBuf = (__bridge id<MTLBuffer>)view->linear_in_buffer;
            id<MTLBuffer> outBuf = (__bridge id<MTLBuffer>)view->output_buffer;
            auto& st = metalState();
            std::lock_guard<std::mutex> lock(st.mutex);
            if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;
            id<MTLCommandBuffer> cmd = [queue commandBuffer];
            if (!cmd) return RAWLAB_ANALOG_PROCESSING_ERROR;
            FilmFinishParams fin{};
            fin.width = static_cast<uint32_t>(view->width);
            fin.height = static_cast<uint32_t>(view->height);
            fin.displayInput = exec->is_display_input ? 1u : 0u;
            fin.strength = 0.0f;
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.filmFinishPipe];
            [enc setBytes:&fin length:sizeof(fin) atIndex:0];
            [enc setBuffer:linInBuf offset:0 atIndex:1];
            [enc setBuffer:outBuf offset:0 atIndex:2];
            [enc setBuffer:st.autoGainBuf offset:0 atIndex:3];
            [enc setTexture:st.dummyTex2D atIndex:0];
            [enc setTexture:st.dummyTex3D atIndex:1];
            [enc setTexture:st.dummyTex3D atIndex:2];
            [enc setTexture:st.dummyTex3D atIndex:3];
            [enc setTexture:st.dummyTex3D atIndex:4];
            [enc setTexture:st.dummyTex3D atIndex:5];
            dispatch2D(enc, st.filmFinishPipe, view->width, view->height);
            [enc endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            return (cmd.status == MTLCommandBufferStatusCompleted) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
        }
    }

    const StockEntry* stock = store->findStock(p.stockName);
    if (!stock || stock->lutIndex >= store->stockLuts.size()) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkFilmExport(exec->purpose, *stock, p.usesProAdvanced());
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const Lut3DData& stockLut = store->stockLuts[stock->lutIndex];
    const bool useNegScan = (p.outputMode == FilmOutputMode::NegativeScan);
    const Lut3DData* printLut = nullptr;
    if (!useNegScan && p.printName != "none") {
        const std::string resolvedPrint = (p.printName == "auto" || p.printName.empty())
            ? stock->defaultPrint : p.printName;
        printLut = store->findPrint(resolvedPrint);
        if (!printLut) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const bool isV4 = store->filmPackVersion >= 4u;
    const Lut3DData* vibLut = (!isV4 && p.labVibrance != 0.0f) ? store->findLab(p.labVibrance > 0.0f ? "vibrance" : "devibrance") : nullptr;
    const Lut3DData* denLut = (!isV4 && p.labDensity != 0.0f) ? store->findLab(p.labDensity > 0.0f ? "density_add_V2" : "density_subtract") : nullptr;
    const Lut3DData* sepLut = (!isV4 && p.labSeparation != 0.0f) ? store->findLab(p.labSeparation > 0.0f ? "separation_add" : "separation_subtract") : nullptr;

    @autoreleasepool {
        id<MTLDevice> dev = (__bridge id<MTLDevice>)view->mtl_device;
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)view->mtl_command_queue;
        id<MTLBuffer> linInBuf = (__bridge id<MTLBuffer>)view->linear_in_buffer;
        id<MTLBuffer> outBuf = (__bridge id<MTLBuffer>)view->output_buffer;

        auto& st = metalState();
        std::lock_guard<std::mutex> lock(st.mutex);
        if (!st.ensureReadyLocked(dev)) return RAWLAB_ANALOG_UNAVAILABLE;

        id<MTLTexture> stockTex = st.getOrUploadLut3DLocked(&stockLut);
        id<MTLTexture> c2cTex = (!isV4 && stock->useCctToCineon) ? st.getOrUploadLut3DLocked(&store->cctToCineon) : st.dummyTex3D;
        id<MTLTexture> vibTex = vibLut ? st.getOrUploadLut3DLocked(vibLut) : st.dummyTex3D;
        id<MTLTexture> denTex = denLut ? st.getOrUploadLut3DLocked(denLut) : st.dummyTex3D;
        id<MTLTexture> sepTex = sepLut ? st.getOrUploadLut3DLocked(sepLut) : st.dummyTex3D;
        id<MTLTexture> printTex = printLut ? st.getOrUploadLut3DLocked(printLut) : st.dummyTex3D;
        id<MTLTexture> rec709Tex = (!isV4 && printLut) ? st.getOrUploadLut3DLocked(&store->colorspaceRec709) : st.dummyTex3D;
        if (!stockTex || !c2cTex || !vibTex || !denTex || !sepTex || !printTex || !rec709Tex) {
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }

        const int w = view->width;
        const int h = view->height;
        const int fullW = view->full_width > 0 ? view->full_width : w;
        const int fullH = view->full_height > 0 ? view->full_height : h;
        const ViewFrame frame = viewFrame(*view);
        const float renderShort = std::min(frame.frameWidth, frame.frameHeight);
        const float frameMaxPx = std::max(frame.frameWidth, frame.frameHeight);
        const StockExtData* stockExt = store->findStockExt(*stock);
        const FilmSpatialGrainParams sp = buildFilmSpatialGrainParams(*store, *stock, stockExt, p, renderShort);
        const UvExposureTable* uvTable = sp.hasUvTable ? &store->uvTables[sp.uvTableIndex] : nullptr;
        id<MTLTexture> uvTex = st.getOrUploadUvTableLocked(uvTable);
        if (!uvTex) return RAWLAB_ANALOG_OUT_OF_MEMORY;

        const bool runAcutance = p.acutanceEnabled && p.acutanceAmount > 1e-4f;
        const bool needThirdTex = sp.mtfActive || sp.halActive || sp.dirActive || runAcutance;

        // Strictly bounded <= 3 full-size float4 (RGBA32Float) intermediate textures.
        int fullResTexCount = 0;
        id<MTLTexture> texA = makePrivateFloat4Tex2D(dev, w, h, fullResTexCount);
        id<MTLTexture> texB = makePrivateFloat4Tex2D(dev, w, h, fullResTexCount);
        id<MTLTexture> texC = needThirdTex ? makePrivateFloat4Tex2D(dev, w, h, fullResTexCount) : nil;
        if (!texA || !texB || (needThirdTex && !texC) || fullResTexCount > 3) {
            return RAWLAB_ANALOG_OUT_OF_MEMORY;
        }
        lastFilmFullResTexCountStorage().store(fullResTexCount, std::memory_order_relaxed);

        const int halfW = std::max(1, (w + 1) / 2);
        const int halfH = std::max(1, (h + 1) / 2);
        const bool needHalfScratch = sp.dirActive || (runAcutance && p.acutanceRinging > 1e-4f);
        id<MTLTexture> half0 = needHalfScratch ? makePrivateTex2D(dev, halfW, halfH) : nil;
        id<MTLTexture> half1 = needHalfScratch ? makePrivateTex2D(dev, halfW, halfH) : nil;
        if (needHalfScratch && (!half0 || !half1)) return RAWLAB_ANALOG_OUT_OF_MEMORY;

        id<MTLCommandBuffer> cmd = [queue commandBuffer];
        if (!cmd) return RAWLAB_ANALOG_PROCESSING_ERROR;

        // Pass 1: exposure prep (192x192 u'v' spectral table + D65 neutral anchor + RAW shooting WB) -> texA
        FilmPrepParams fp{};
        fp.width = static_cast<uint32_t>(w);
        fp.height = static_cast<uint32_t>(h);
        fp.hasUvTable = sp.hasUvTable ? 1u : 0u;
        fp.uvGridN = uvTable ? static_cast<uint32_t>(uvTable->gridN) : 0u;
        fp.userExpScale = sp.expScale;
        fp.rawWbGainR = sp.rawWbGain[0];
        fp.rawWbGainG = sp.rawWbGain[1];
        fp.rawWbGainB = sp.rawWbGain[2];
        {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.filmPrepPipe];
            [enc setBytes:&fp length:sizeof(fp) atIndex:0];
            [enc setBuffer:linInBuf offset:0 atIndex:1];
            [enc setTexture:uvTex atIndex:0];
            [enc setTexture:texA atIndex:1];
            dispatch2D(enc, st.filmPrepPipe, w, h);
            [enc endEncoding];
        }

        // Pass 1B: per-layer exponential optical MTF (texA -> texC -> texB, swap texA<->texB)
        if (sp.mtfActive) {
            MtfBlurParams mp = makeMtfBlurParams(w, h, sp.mtfSigmaPx, sp.mtfStrength);
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.mtfBlurHPipe];
            [enc setBytes:&mp length:sizeof(mp) atIndex:0];
            [enc setTexture:texA atIndex:0];
            [enc setTexture:texC atIndex:1];
            dispatch2D(enc, st.mtfBlurHPipe, w, h);

            [enc setComputePipelineState:st.mtfBlurVPipe];
            [enc setBytes:&mp length:sizeof(mp) atIndex:0];
            [enc setTexture:texC atIndex:0];
            [enc setTexture:texA atIndex:1];
            [enc setTexture:texB atIndex:2];
            dispatch2D(enc, st.mtfBlurVPipe, w, h);
            [enc endEncoding];
            std::swap(texA, texB);
        }

        // Pass 2: scene-linear multi-scale halation on <=2048px unified spatial canvas (texA -> canvasTex -> texC, swap texA<->texC)
        if (sp.halActive) {
            const int div = halationCanvasDivisor(frameMaxPx, w, h);
            const int cw = (w + div - 1) / div;
            const int ch = (h + div - 1) / div;
            lastHalationCanvasMaxDimStorage().store(std::max(cw, ch), std::memory_order_relaxed);
            id<MTLTexture> canvasTex = makePrivateTex2D(dev, cw, ch);
            if (!canvasTex) return RAWLAB_ANALOG_OUT_OF_MEMORY;

            FilmPierceCanvasParams pp{};
            pp.srcWidth = static_cast<uint32_t>(w);
            pp.srcHeight = static_cast<uint32_t>(h);
            pp.dstWidth = static_cast<uint32_t>(cw);
            pp.dstHeight = static_cast<uint32_t>(ch);
            pp.canvasDiv = static_cast<uint32_t>(div);
            pp.halThreshold = 0.18f * std::exp2(p.halThresholdEv);
            pp.halKnee = 0.5f * pp.halThreshold;
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.pierceCanvasPipe];
                [enc setBytes:&pp length:sizeof(pp) atIndex:0];
                [enc setTexture:texA atIndex:0];
                [enc setTexture:canvasTex atIndex:1];
                dispatch2D(enc, st.pierceCanvasPipe, cw, ch);
                [enc endEncoding];
            }

            std::vector<id<MTLTexture>> canvasMips;
            if (!encodeDownsampleMipChain(cmd, dev, st, canvasTex, 6, EdgeMode::Repeated, canvasMips)) {
                return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
            const float boxVarFull = (div > 1) ? static_cast<float>(div * div - 1) / 12.0f : 0.0f;

            auto blurHalScale = [&](float sigmaPx, Float4& outUvSB) -> id<MTLTexture> {
                int level = 0;
                while (level + 1 < static_cast<int>(canvasMips.size()) &&
                       (sigmaPx / static_cast<float>(div << level)) > 4.0f) {
                    ++level;
                }
                const float mipScale = 1.0f / static_cast<float>(div << level);
                const float scaledSigma = sigmaPx * mipScale;
                const float effSigma = std::sqrt(std::max(0.16f, scaledSigma * scaledSigma - boxVarFull * mipScale * mipScale));
                id<MTLTexture> srcMip = canvasMips[static_cast<size_t>(level)];
                float sb[4]{};
                halationMipUvTransform(div, level, static_cast<int>(srcMip.width), static_cast<int>(srcMip.height), sb);
                outUvSB = {sb[0], sb[1], sb[2], sb[3]};
                return encodeSeparableBlur(cmd, dev, st, srcMip, effSigma, EdgeMode::Repeated);
            };

            HalationCompositeParams hc{};
            hc.width = static_cast<uint32_t>(w);
            hc.height = static_cast<uint32_t>(h);
            hc.amount = sp.halAmount;
            hc.blueLeak = sp.halBlueLeak;
            hc.wR0 = sp.halWeightsR[0]; hc.wR1 = sp.halWeightsR[1]; hc.wR2 = sp.halWeightsR[2];
            hc.wG0 = sp.halWeightsG[0]; hc.wG1 = sp.halWeightsG[1]; hc.wG2 = sp.halWeightsG[2];

            std::array<id<MTLTexture>, 3> redTex{}, greenTex{};
            for (int k = 0; k < 3; ++k) {
                redTex[k] = blurHalScale(sp.halSigmaPx[k], hc.uvR[k]);
                greenTex[k] = blurHalScale(sp.halSigmaPx[k] * sp.halSigmaGMul, hc.uvG[k]);
                if (!redTex[k] || !greenTex[k]) return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.halCompPipe];
                [enc setBytes:&hc length:sizeof(hc) atIndex:0];
                [enc setTexture:texA atIndex:0];
                [enc setTexture:redTex[0] atIndex:1];
                [enc setTexture:redTex[1] atIndex:2];
                [enc setTexture:redTex[2] atIndex:3];
                [enc setTexture:greenTex[0] atIndex:4];
                [enc setTexture:greenTex[1] atIndex:5];
                [enc setTexture:greenTex[2] atIndex:6];
                [enc setTexture:texC atIndex:7];
                dispatch2D(enc, st.halCompPipe, w, h);
                [enc endEncoding];
            }
            std::swap(texA, texC);
        }

        // Pass 3: Stock 33^3 tetrahedral LUT + cct_to_cineon + 3-way coupled PCG3D grain (texA -> texB)
        FilmStockGrainParams sg{};
        sg.width = static_cast<uint32_t>(w);
        sg.height = static_cast<uint32_t>(h);
        sg.useC2C = (stock->useCctToCineon ? 1u : 0u) | (isV4 ? 2u : 0u);
        sg.runGrain = sp.runGrain ? 1u : 0u;
        sg.isReversal = stock->isReversal ? 1u : 0u;
        sg.isMono = stock->isMonochrome ? 1u : 0u;
        sg.grainSeed = p.grainSeed;
        sg.clumpSeed = p.grainSeed ^ 0x27D4EB2Du;
        sg.hasExtGrainCurves = sp.hasExtGrainCurves ? 1u : 0u;
        sg.stockExpScale = sp.stockExpScale;
        sg.roiOriginX = frame.originX;
        sg.roiStepX = frame.stepX;
        sg.roiDenomX = frame.denomX;
        sg.roiOriginY = frame.originY;
        sg.roiStepY = frame.stepY;
        sg.roiDenomY = frame.denomY;
        if (sp.runGrain) {
            const float fullShort = static_cast<float>(std::min(fullW, fullH));
            sg.normScaleX = static_cast<float>(fullW) / std::max(1.0f, fullShort);
            sg.normScaleY = static_cast<float>(fullH) / std::max(1.0f, fullShort);
            sg.grainsPerShort = sp.grainsPerShort;
            sg.fineNyquist = sp.fineNyquist;
            sg.clumpNyquist = sp.clumpNyquist;
            sg.subPixelClumpBoost = sp.subPixelClumpBoost;
            sg.ampBase = sp.ampBase;
            sg.baseClump = sp.baseClump;
            sg.baseChroma = sp.baseChroma;
            sg.exposureCoupling = p.grainExposureCoupling;
            sg.chMulR = sp.chMul[0];
            sg.chMulG = sp.chMul[1];
            sg.chMulB = sp.chMul[2];
            if (sp.hasExtGrainCurves) {
                for (int c = 0; c < 3; ++c) {
                    for (int k = 0; k < 16; ++k) {
                        sg.grainCurves[c * 16 + k] = sp.grainCurvesRgb[c][k];
                    }
                }
            }
        }
        {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.stockGrainPipe];
            [enc setBytes:&sg length:sizeof(sg) atIndex:0];
            [enc setTexture:texA atIndex:0];
            [enc setTexture:stockTex atIndex:1];
            [enc setTexture:c2cTex atIndex:2];
            [enc setTexture:texB atIndex:3];
            dispatch2D(enc, st.stockGrainPipe, w, h);
            [enc endEncoding];
        }

        // Pass 3B: Half-resolution 2-pass DIR adjacency inhibition (texB -> half0/1 -> texC -> half0/1 -> texA, swap texB<->texA)
        if (sp.dirActive && w > 1 && h > 1) {
            const float wCross = 0.35f * (sp.dirInterlayer[1] + sp.dirInterlayer[2]);
            if (!encodeDownsampleOnce(cmd, dev, st, texB, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
            if (!encodeSeparableBlurWithScratch(cmd, dev, st, half0, half1, half0, sp.dirHalfSigmaPx, EdgeMode::Repeated)) {
                return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
            DirStepParams dp1{static_cast<uint32_t>(w), static_cast<uint32_t>(h), 0u, 0u,
                              sp.dirStrength, sp.dirInterlayer[0], wCross, 0.0f};
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.dirStepPipe];
                [enc setBytes:&dp1 length:sizeof(dp1) atIndex:0];
                [enc setTexture:texB atIndex:0];
                [enc setTexture:texB atIndex:1];
                [enc setTexture:half0 atIndex:2];
                [enc setTexture:texC atIndex:3];
                dispatch2D(enc, st.dirStepPipe, w, h);
                [enc endEncoding];
            }
            if (!encodeDownsampleOnce(cmd, dev, st, texC, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
            if (!encodeSeparableBlurWithScratch(cmd, dev, st, half0, half1, half0,
                                                std::max(0.5f, sp.dirHalfSigmaPx * 0.7f), EdgeMode::Repeated)) {
                return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
            DirStepParams dp2{static_cast<uint32_t>(w), static_cast<uint32_t>(h), 0u, 0u,
                              sp.dirStrength, sp.dirInterlayer[0], wCross, 0.5f};
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.dirStepPipe];
                [enc setBytes:&dp2 length:sizeof(dp2) atIndex:0];
                [enc setTexture:texB atIndex:0];
                [enc setTexture:texC atIndex:1];
                [enc setTexture:half0 atIndex:2];
                [enc setTexture:texA atIndex:3];
                dispatch2D(enc, st.dirStepPipe, w, h);
                [enc endEncoding];
            }
            std::swap(texB, texA);
        }

        // Pass 4: optional chemical acutance in density domain reusing texA & texC (<=3 full-res RGBA32F)
        if (runAcutance) {
            if (!encodeSeparableBlurWithScratch(cmd, dev, st, texB, texC, texA,
                                                std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated)) {
                return RAWLAB_ANALOG_OUT_OF_MEMORY;
            }
            AcutanceDiffParams ap{static_cast<uint32_t>(w), static_cast<uint32_t>(h), p.acutanceAmount, p.acutanceRinging};
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.acutanceSubPipe];
                [enc setBytes:&ap length:sizeof(ap) atIndex:0];
                [enc setTexture:texB atIndex:0];
                [enc setTexture:texA atIndex:1];
                [enc setTexture:texC atIndex:2];
                dispatch2D(enc, st.acutanceSubPipe, w, h);
                [enc endEncoding];
            }
            id<MTLTexture> hiBlur = st.dummyTex2D;
            if (p.acutanceRinging > 1e-4f) {
                if (w > 1 && h > 1) {
                    if (!encodeDownsampleOnce(cmd, dev, st, texC, half0, EdgeMode::Repeated)) return RAWLAB_ANALOG_OUT_OF_MEMORY;
                    hiBlur = encodeSeparableBlurWithScratch(cmd, dev, st, half0, half1, half0,
                                                            std::max(0.4f, p.acutanceRadius), EdgeMode::Repeated);
                    if (!hiBlur) return RAWLAB_ANALOG_OUT_OF_MEMORY;
                } else {
                    hiBlur = texC;
                }
            }
            {
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.acutanceApplyPipe];
                [enc setBytes:&ap length:sizeof(ap) atIndex:0];
                [enc setTexture:texB atIndex:0];
                [enc setTexture:texC atIndex:1];
                [enc setTexture:hiBlur atIndex:2];
                [enc setTexture:texA atIndex:3];
                dispatch2D(enc, st.acutanceApplyPipe, w, h);
                [enc endEncoding];
            }
            std::swap(texB, texA);
        }
        id<MTLTexture> finalDensityTex = texB;

        // Pass 4.5: optional Negative Scan smaller_cast Auto-WB (16x16 grid reduction, decoupled from Exp/CMY)
        NegativeScanKernelParams scanKernel{};
        if (useNegScan) {
            scanKernel = buildNegativeScanKernelParams(*stock, stockExt, &stockLut, &store->cctToCineon, p.negativeScan);
            if (scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) {
                ScanAutoWbParams awp{};
                awp.width = static_cast<uint32_t>(w);
                awp.height = static_cast<uint32_t>(h);
                awp.isV4 = isV4 ? 1u : 0u;
                awp.isMono = scanKernel.isMonochrome ? 1u : 0u;
                awp.scanRow0 = {scanKernel.scanRow0[0], scanKernel.scanRow0[1], scanKernel.scanRow0[2], scanKernel.scanRow0[3]};
                awp.scanRow1 = {scanKernel.scanRow1[0], scanKernel.scanRow1[1], scanKernel.scanRow1[2], scanKernel.scanRow1[3]};
                awp.scanRow2 = {scanKernel.scanRow2[0], scanKernel.scanRow2[1], scanKernel.scanRow2[2], scanKernel.scanRow2[3]};
                awp.invGammaHi_pad = {scanKernel.invGammaHiContrast[0], scanKernel.invGammaHiContrast[1],
                                      scanKernel.invGammaHiContrast[2], 0.0f};
                awp.invGammaSh_pad = {scanKernel.invGammaShContrast[0], scanKernel.invGammaShContrast[1],
                                      scanKernel.invGammaShContrast[2], 0.0f};
                awp.blackFloor_pad = {scanKernel.blackFloorRgb[0], scanKernel.blackFloorRgb[1],
                                      scanKernel.blackFloorRgb[2], 0.0f};
                awp.scanGain_pad = {scanKernel.autoWbScanGainRgb[0], scanKernel.autoWbScanGainRgb[1],
                                    scanKernel.autoWbScanGainRgb[2], 0.0f};
                awp.labParams = {isV4 ? p.labVibrance : 0.0f, isV4 ? p.labDensity : 0.0f,
                                 isV4 ? p.labSeparation : 0.0f, 0.0f};
                id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
                if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
                [enc setComputePipelineState:st.scanAutoWbPipe];
                [enc setBytes:&awp length:sizeof(awp) atIndex:0];
                [enc setBuffer:st.autoGainBuf offset:0 atIndex:1];
                [enc setTexture:finalDensityTex atIndex:0];
                [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
                [enc endEncoding];
            }
        }

        // Pass 5: Lab + Print/NegativeScan + Rec.709 + Neutral strength blend -> outBuf
        FilmFinishParams fin{};
        fin.width = static_cast<uint32_t>(w);
        fin.height = static_cast<uint32_t>(h);
        fin.hasVib = vibLut ? 1u : 0u;
        fin.hasDen = denLut ? 1u : 0u;
        fin.hasSep = sepLut ? 1u : 0u;
        fin.hasPrint = printLut ? 1u : 0u;
        fin.displayInput = (exec->is_display_input ? 1u : 0u) | (isV4 ? 2u : 0u) |
                           ((isV4 && (store->filmPackFlags & 1u) != 0u) ? 4u : 0u);
        fin.outputMode = useNegScan ? 1u : 0u;
        fin.useAutoWb = (useNegScan && scanKernel.autoWbSmallerCast && !scanKernel.isMonochrome) ? 1u : 0u;
        fin.isMonochrome = stock->isMonochrome ? 1u : 0u;
        fin.absVib = isV4 ? p.labVibrance : std::abs(p.labVibrance);
        fin.absDen = isV4 ? p.labDensity : std::abs(p.labDensity);
        fin.absSep = isV4 ? p.labSeparation : std::abs(p.labSeparation);
        fin.strength = p.strength;
        fin.scanRow0 = {scanKernel.scanRow0[0], scanKernel.scanRow0[1], scanKernel.scanRow0[2], scanKernel.scanRow0[3]};
        fin.scanRow1 = {scanKernel.scanRow1[0], scanKernel.scanRow1[1], scanKernel.scanRow1[2], scanKernel.scanRow1[3]};
        fin.scanRow2 = {scanKernel.scanRow2[0], scanKernel.scanRow2[1], scanKernel.scanRow2[2], scanKernel.scanRow2[3]};
        fin.invGammaHi_pad = {scanKernel.invGammaHiContrast[0], scanKernel.invGammaHiContrast[1],
                              scanKernel.invGammaHiContrast[2], 0.0f};
        fin.invGammaSh_pad = {scanKernel.invGammaShContrast[0], scanKernel.invGammaShContrast[1],
                              scanKernel.invGammaShContrast[2], 0.0f};
        fin.blackFloor_pad = {scanKernel.blackFloorRgb[0], scanKernel.blackFloorRgb[1],
                              scanKernel.blackFloorRgb[2], 0.0f};
        fin.scanGain_pad = {scanKernel.scanGainRgb[0], scanKernel.scanGainRgb[1],
                            scanKernel.scanGainRgb[2], 0.0f};
        {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            if (!enc) return RAWLAB_ANALOG_PROCESSING_ERROR;
            [enc setComputePipelineState:st.filmFinishPipe];
            [enc setBytes:&fin length:sizeof(fin) atIndex:0];
            [enc setBuffer:linInBuf offset:0 atIndex:1];
            [enc setBuffer:outBuf offset:0 atIndex:2];
            [enc setBuffer:st.autoGainBuf offset:0 atIndex:3];
            [enc setTexture:finalDensityTex atIndex:0];
            [enc setTexture:vibTex atIndex:1];
            [enc setTexture:denTex atIndex:2];
            [enc setTexture:sepTex atIndex:3];
            [enc setTexture:printTex atIndex:4];
            [enc setTexture:rec709Tex atIndex:5];
            dispatch2D(enc, st.filmFinishPipe, w, h);
            [enc endEncoding];
        }

        [cmd commit];
        [cmd waitUntilCompleted];
        return (cmd.status == MTLCommandBufferStatusCompleted) ? RAWLAB_ANALOG_OK : RAWLAB_ANALOG_PROCESSING_ERROR;
    }
}

void trimMetalAnalogMemory() noexcept {
    @autoreleasepool {
        auto& st = metalState();
        std::lock_guard<std::mutex> lock(st.mutex);
        st.clearCachesLocked();
    }
}

void releaseMetalAnalogDevice(void* mtlDevice) noexcept {
    @autoreleasepool {
        auto& st = metalState();
        std::lock_guard<std::mutex> lock(st.mutex);
        // Pipelines, dummy textures and LUTs all belong to the one cached device; drop them (and the device
        // reference) only when that is the device being released.
        if (st.device != nil && (__bridge void*)st.device == mtlDevice) st.resetAllLocked();
    }
}

void* metalAnalogCachedDevice() noexcept {
    auto& st = metalState();
    std::lock_guard<std::mutex> lock(st.mutex);
    return (__bridge void*)st.device;
}

} // namespace rawlab::analog

#endif
