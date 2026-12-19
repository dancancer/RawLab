#include "domain/effects/chroma_denoise.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/color/photo_gamut.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline.h"
#include "base/processing_cancellation.h"
#include "domain/effects/photo_spot_heal.h"
#include "base/quantize_dither.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/metal/metal_denoise.h"
#include "backends/gpu/common/metal_library_loader.h"
#include "backends/gpu/common/photo_gpu.h"
#include "metal_validation_support.h"
#include "native_gpu_test_support.h"
#include "test_harness.h"

#include <Metal/Metal.h>
#include <objc/runtime.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>

using namespace sony2fuji;

// 在测试侧注入归档失败：代理把消息转给真实的 Metal 对象，只让指定的一步失败，
// 管线仍由真实设备创建，所以能验证"归档失败时管线照样可用"。生产代码里没有钩子。
static NSString* const kInjectedArchiveFaultDomain = @"RawLabInjectedArchiveFault";

static NSError* injectedArchiveFault(NSInteger code, NSString* what) {
    return [NSError errorWithDomain:kInjectedArchiveFaultDomain
                               code:code
                           userInfo:@{NSLocalizedDescriptionKey: [@"injected failure: " stringByAppendingString:what]}];
}

@interface RawLabFaultyBinaryArchive : NSProxy
- (instancetype)initWithArchive:(id<MTLBinaryArchive>)archive
                        failAdd:(BOOL)failAdd
                  failSerialize:(BOOL)failSerialize
             forwardedSelectors:(NSMutableArray<NSString*>*)forwardedSelectors;
- (id<MTLBinaryArchive>)rawLabUnderlyingArchive;
@end

static MTLComputePipelineDescriptor* unwrapProxyBinaryArchives(MTLComputePipelineDescriptor* descriptor) {
    if (!descriptor || descriptor.binaryArchives.count == 0) return descriptor;
    bool hasProxy = false;
    for (id item in descriptor.binaryArchives) {
        if (object_getClass(item) == [RawLabFaultyBinaryArchive class]) {
            hasProxy = true;
            break;
        }
    }
    if (!hasProxy) return descriptor;
    MTLComputePipelineDescriptor* copy = [descriptor copy];
    NSMutableArray<id<MTLBinaryArchive>>* unwrapped =
        [NSMutableArray arrayWithCapacity:descriptor.binaryArchives.count];
    for (id item in descriptor.binaryArchives) {
        if (object_getClass(item) == [RawLabFaultyBinaryArchive class]) {
            [unwrapped addObject:[(RawLabFaultyBinaryArchive*)item rawLabUnderlyingArchive]];
        } else {
            [unwrapped addObject:item];
        }
    }
    copy.binaryArchives = unwrapped;
    return copy;
}

@implementation RawLabFaultyBinaryArchive {
    id<MTLBinaryArchive> _archive;
    BOOL _failAdd;
    BOOL _failSerialize;
    NSMutableArray<NSString*>* _forwardedSelectors;
}
- (instancetype)initWithArchive:(id<MTLBinaryArchive>)archive
                        failAdd:(BOOL)failAdd
                  failSerialize:(BOOL)failSerialize
             forwardedSelectors:(NSMutableArray<NSString*>*)forwardedSelectors {
    _archive = archive;
    _failAdd = failAdd;
    _failSerialize = failSerialize;
    _forwardedSelectors = forwardedSelectors;
    return self;
}
- (id<MTLBinaryArchive>)rawLabUnderlyingArchive { return _archive; }
- (id)forwardingTargetForSelector:(SEL)selector {
    [_forwardedSelectors addObject:NSStringFromSelector(selector)];
    return _archive;
}
- (NSMethodSignature*)methodSignatureForSelector:(SEL)selector {
    return [(NSObject*)_archive methodSignatureForSelector:selector];
}
- (void)forwardInvocation:(NSInvocation*)invocation {
    [_forwardedSelectors addObject:NSStringFromSelector(invocation.selector)];
    [invocation invokeWithTarget:_archive];
}
- (BOOL)respondsToSelector:(SEL)selector { return [(NSObject*)_archive respondsToSelector:selector]; }
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor*)descriptor error:(NSError**)error {
    if (_failAdd) {
        if (error) *error = injectedArchiveFault(3, @"addComputePipelineFunctionsWithDescriptor");
        return NO;
    }
    return [_archive addComputePipelineFunctionsWithDescriptor:unwrapProxyBinaryArchives(descriptor) error:error];
}
- (BOOL)serializeToURL:(NSURL*)url error:(NSError**)error {
    if (_failSerialize) {
        if (error) *error = injectedArchiveFault(4, @"serializeToURL");
        return NO;
    }
    return [_archive serializeToURL:url error:error];
}
@end

@interface RawLabFaultyArchiveDevice : NSProxy
- (instancetype)initWithDevice:(id<MTLDevice>)device
                    failCreate:(BOOL)failCreate
                       failAdd:(BOOL)failAdd
                 failSerialize:(BOOL)failSerialize;
- (NSArray<NSString*>*)rawLabForwardedArchiveSelectors;
@end

@implementation RawLabFaultyArchiveDevice {
    id<MTLDevice> _device;
    BOOL _failCreate;
    BOOL _failAdd;
    BOOL _failSerialize;
    NSMutableArray<NSString*>* _forwardedArchiveSelectors;
}
- (instancetype)initWithDevice:(id<MTLDevice>)device
                    failCreate:(BOOL)failCreate
                       failAdd:(BOOL)failAdd
                 failSerialize:(BOOL)failSerialize {
    _device = device;
    _failCreate = failCreate;
    _failAdd = failAdd;
    _failSerialize = failSerialize;
    _forwardedArchiveSelectors = [NSMutableArray new];
    return self;
}
- (NSArray<NSString*>*)rawLabForwardedArchiveSelectors {
    return [_forwardedArchiveSelectors copy];
}
- (id)forwardingTargetForSelector:(SEL)selector { return _device; }
- (NSMethodSignature*)methodSignatureForSelector:(SEL)selector {
    return [(NSObject*)_device methodSignatureForSelector:selector];
}
- (void)forwardInvocation:(NSInvocation*)invocation { [invocation invokeWithTarget:_device]; }
- (BOOL)respondsToSelector:(SEL)selector { return [(NSObject*)_device respondsToSelector:selector]; }
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor*)descriptor error:(NSError**)error {
    if (_failCreate) {
        if (error) *error = injectedArchiveFault(1, @"newBinaryArchiveWithDescriptor");
        return nil;
    }
    id<MTLBinaryArchive> archive = [_device newBinaryArchiveWithDescriptor:descriptor error:error];
    if (!archive || (!_failAdd && !_failSerialize)) return archive;
    return (id<MTLBinaryArchive>)[[RawLabFaultyBinaryArchive alloc] initWithArchive:archive
                                                                            failAdd:_failAdd
                                                                      failSerialize:_failSerialize
                                                                 forwardedSelectors:_forwardedArchiveSelectors];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor*)descriptor
                                                             options:(MTLPipelineOption)options
                                                          reflection:(MTLAutoreleasedComputePipelineReflection*)reflection
                                                               error:(NSError**)error {
    return [_device newComputePipelineStateWithDescriptor:unwrapProxyBinaryArchives(descriptor)
                                                  options:options
                                               reflection:reflection
                                                    error:error];
}
@end

// Minimal mock Metal objects for GPU-independent archive key origin-wiring and pruning tests.
@interface RawLabOriginMockArch : NSObject
@property (nonatomic, copy) NSString* name;
@end
@implementation RawLabOriginMockArch
@end

@interface RawLabOriginMockBinaryArchive : NSObject
@property (nonatomic, assign) BOOL failSerialize;
@end
@implementation RawLabOriginMockBinaryArchive
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor*)descriptor error:(NSError**)error {
    (void)descriptor;
    (void)error;
    return YES;
}
- (BOOL)serializeToURL:(NSURL*)url error:(NSError**)error {
    if (self.failSerialize) {
        if (error) *error = injectedArchiveFault(4, @"mock serializeToURL");
        return NO;
    }
    return [@"MOCK_ARCHIVE" writeToURL:url atomically:YES encoding:NSUTF8StringEncoding error:error];
}
@end

@interface RawLabOriginMockDevice : NSObject
@property (nonatomic, copy) NSString* name;
@property (nonatomic, assign) BOOL failPrecompiled;
@property (nonatomic, assign) BOOL failSerialize;
- (id)architecture;
- (id)targetDeviceArchitecture;
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError**)error;
- (id<MTLLibrary>)newLibraryWithSource:(NSString*)source options:(MTLCompileOptions*)options error:(NSError**)error;
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor*)descriptor error:(NSError**)error;
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor*)descriptor
                                                             options:(MTLPipelineOption)options
                                                          reflection:(MTLAutoreleasedComputePipelineReflection*)reflection
                                                               error:(NSError**)error;
@end
@implementation RawLabOriginMockDevice {
    RawLabOriginMockArch* _arch;
}
- (instancetype)init {
    self = [super init];
    if (self) {
        _name = @"RawLabOriginMockGPU";
        _arch = [RawLabOriginMockArch new];
        _arch.name = @"applegpu_g15s";
    }
    return self;
}
- (id)architecture { return _arch; }
- (id)targetDeviceArchitecture { return _arch; }
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError**)error {
    (void)data;
    if (self.failPrecompiled) {
        if (error) *error = injectedArchiveFault(10, @"newLibraryWithData");
        return nil;
    }
    return (id<MTLLibrary>)[NSObject new];
}
- (id<MTLLibrary>)newLibraryWithSource:(NSString*)source options:(MTLCompileOptions*)options error:(NSError**)error {
    (void)source;
    (void)options;
    (void)error;
    return (id<MTLLibrary>)[NSObject new];
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor*)descriptor error:(NSError**)error {
    (void)descriptor;
    (void)error;
    RawLabOriginMockBinaryArchive* archive = [RawLabOriginMockBinaryArchive new];
    archive.failSerialize = self.failSerialize;
    return (id<MTLBinaryArchive>)archive;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor*)descriptor
                                                             options:(MTLPipelineOption)options
                                                          reflection:(MTLAutoreleasedComputePipelineReflection*)reflection
                                                               error:(NSError**)error {
    (void)descriptor;
    (void)options;
    (void)reflection;
    (void)error;
    return (id<MTLComputePipelineState>)[NSObject new];
}
@end

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

ImageData makeTestFloatImage(int width, int height) {
    ImageData img(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, width - 1));
            const float v = static_cast<float>(y) / static_cast<float>(std::max(1, height - 1));
            const float noise = static_cast<float>(((x * 73 + y * 139 + x * y * 17) % 29) - 14) * 0.008f;
            const float r = std::clamp(0.15f + 0.65f * u + noise, 0.01f, 0.99f);
            const float g = std::clamp(0.18f + 0.55f * v - 0.5f * noise, 0.01f, 0.99f);
            const float b = std::clamp(0.20f + 0.50f * (1.0f - u) + 0.7f * noise, 0.01f, 0.99f);
            img.at(x, y) = {r, g, b};
        }
    }
    return img;
}
void testLazyOptionalMetalLibraryLoading() {
    // Must run before any spatial/effects/dcp/filmOptics GPU pass in this process so cold startup
    // behavior on default RAW open is verified: only photo_core should compile on a neutral render.
    const PhotoGpuCapabilities baseCaps = queryMetalPhotoCapabilities(64u, 64u);
    require(baseCaps.compiled && baseCaps.ready, "Core Metal photo capabilities must be ready");
    require(MetalPhotoRenderer::loadedLibraryMask() == kMetalLibCore,
        "Cold queryMetalPhotoCapabilities must only load photo_core (deferring spatial/effects/dcp/film_optics)");

    ImageData input = makeTestFloatImage(64, 48);
    RenderParams basic{};
    basic.intent = RenderIntent::Preview;
    basic.exposureEV = 0.25f;
    ImageData outBasic;
    MetalPhotoRenderer renderer;
    const auto basicOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, basic, 64, 48, 1u, outBasic);
    require(basicOutcome.succeeded(), "Basic Metal photo render succeeds with only core library loaded");
    require(MetalPhotoRenderer::loadedLibraryMask() == kMetalLibCore,
        "Default photo render must not eagerly compile photo_spatial, photo_effects, photo_dcp, or photo_film_optics");

    RenderParams fx = basic;
    fx.effects.vignetteAmount = -25.0f;
    ImageData outFx;
    const auto fxOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, fx, 64, 48, 1u, outFx);
    require(fxOutcome.succeeded(), "Effects Metal render lazily compiles photo_effects and succeeds");
    require(MetalPhotoRenderer::loadedLibraryMask() == (kMetalLibCore | kMetalLibEffects),
        "Effects render must only add photo_effects without compiling spatial, dcp, or film_optics");

    RenderParams fo = basic;
    fo.filmOptics.halationAmount = 0.35f;
    ImageData outFo;
    const auto foOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, fo, 64, 48, 1u, outFo);
    require(foOutcome.succeeded(), "FilmOptics Metal render lazily compiles photo_film_optics and succeeds");
    require(MetalPhotoRenderer::loadedLibraryMask() == (kMetalLibCore | kMetalLibEffects | kMetalLibFilmOptics),
        "FilmOptics render must only add photo_film_optics without compiling spatial or dcp");
}

int maxBufferDiff(const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
    require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes &&
        a.data != nullptr && b.data != nullptr, "OwnedPixelBuffer dimensions/bytes match");
    const auto* pa = static_cast<const uint8_t*>(a.data);
    const auto* pb = static_cast<const uint8_t*>(b.data);
    int maxDiff = 0;
    for (size_t i = 0; i < a.sizeBytes; ++i) {
        maxDiff = std::max(maxDiff, std::abs(int(pa[i]) - int(pb[i])));
    }
    return maxDiff;
}

float maxImageFloatDiff(const ImageData& a, const ImageData& b) {
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(),
        "ImageData dimensions match");
    float maxDiff = 0.0f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        maxDiff = std::max({maxDiff,
            std::abs(a.pixels[i].r - b.pixels[i].r),
            std::abs(a.pixels[i].g - b.pixels[i].g),
            std::abs(a.pixels[i].b - b.pixels[i].b)});
    }
    return maxDiff;
}

struct EnvVarGuard {
    std::string name;
    std::string prev;
    bool hadPrev = false;
    EnvVarGuard(const char* n, const std::string& val) : name(n) {
        if (const char* old = std::getenv(n)) {
            hadPrev = true;
            prev = old;
        }
        setenv(n, val.c_str(), 1);
    }
    ~EnvVarGuard() {
        if (hadPrev) setenv(name.c_str(), prev.c_str(), 1);
        else unsetenv(name.c_str());
    }
};

struct TempArchiveDirGuard {
    std::filesystem::path dir;
    explicit TempArchiveDirGuard(const std::string& tag) {
        // 带进程号：同一台机器上多个工作树同时跑本测试时不会共用目录。
        dir = std::filesystem::temp_directory_path() /
            ("rawlab_wave3a_metal_arch_" + std::to_string(getpid()) + "_" + tag);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempArchiveDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void testZeroCopyRawCacheAndGpuFields(const std::string& rawPath) {
    Pipeline gpuPipe;
    gpuPipe.setGpuConfig(GpuMode::Force);
    require(gpuPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "BasicV3");
    gpuPipe.setInteractivePreview(true);
    gpuPipe.setViewportPreview(false);

    Pipeline cpuPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    require(cpuPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "CPU BasicV3");
    cpuPipe.setInteractivePreview(true);
    cpuPipe.setViewportPreview(false);

    RenderParams rp;
    rp.inputType = RenderInputType::Raw;
    rp.inputPath = rawPath;
    rp.highlights = -0.45f;
    rp.shadows = 0.55f;
    rp.contrast = 1.0f;
    rp.saturation = 1.0f;
    rp.intent = RenderIntent::Preview;
    rp.sizeMode = RenderSizeMode::LimitLongEdge;
    rp.longEdge = 256;
    rp.outputTarget = RenderOutputTarget::Buffer;
    rp.outputFormat = RenderOutputFormat::RGB8;

    OwnedPixelBuffer gpuOut1, cpuOut1;
    const uint64_t cmdBefore1 = gpuPipe.metalCommandBuffers();
    require(gpuPipe.process(rp, &gpuOut1) == RenderStatus::Ok, "GPU BasicV3 preview render 1");
    require(cpuPipe.process(rp, &cpuOut1) == RenderStatus::Ok, "CPU BasicV3 preview render 1");
    require(gpuPipe.lastBackend() == RenderBackend::Metal, "Executed on Metal");
    require(gpuPipe.metalLastSourceZeroCopy(), "rawCache_ bound via newBufferWithBytesNoCopy zero-copy");
    require(gpuPipe.metalCommandBuffers() == cmdBefore1 + 1,
        "GPU BasicV3 preview uses single MTLCommandBuffer");
    require(gpuPipe.basicToneFieldBuildCount() == 1, "GPU BasicToneV3Field built once");
    const int btDiff1 = maxBufferDiff(gpuOut1, cpuOut1);
    std::cout << "Wave3A BasicToneV3Field zero-copy GPU parity maxDiff=" << btDiff1 << " DN\n";
    require(btDiff1 <= 2, "BasicToneV3Field GPU/CPU parity <= 2 DN");

    // Drag exposureEV: BasicToneV3Field base stays cached on GPU (buildCount remains 1).
    rp.exposureEV = -0.85f;
    OwnedPixelBuffer gpuOut2, cpuOut2;
    require(gpuPipe.process(rp, &gpuOut2) == RenderStatus::Ok, "GPU BasicV3 exposure drag");
    require(cpuPipe.process(rp, &cpuOut2) == RenderStatus::Ok, "CPU BasicV3 exposure drag");
    require(gpuPipe.basicToneFieldBuildCount() == 1,
        "GPU BasicToneV3Field reused across exposure drag (builds=" +
        std::to_string(gpuPipe.basicToneFieldBuildCount()) + ")");
    require(maxBufferDiff(gpuOut2, cpuOut2) <= 2, "Exposure-derived BasicToneV3Field <= 2 DN");

    // GPU Dehaze + Clarity in one command buffer without mid-pipeline readbacks/flushes.
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.65f, 0.55f, 0.0f}) == RenderStatus::Ok, "setAtmo");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.65f, 0.55f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo");
    const uint64_t cmdBeforeAtmo = gpuPipe.metalCommandBuffers();
    OwnedPixelBuffer gpuAtmo1, cpuAtmo1;
    require(gpuPipe.process(rp, &gpuAtmo1) == RenderStatus::Ok, "GPU Dehaze+Clarity 1");
    require(cpuPipe.process(rp, &cpuAtmo1) == RenderStatus::Ok, "CPU Dehaze+Clarity 1");
    require(gpuPipe.metalCommandBuffers() == cmdBeforeAtmo + 1,
        "Dehaze+Clarity executes inside 1 MTLCommandBuffer (no mid-pipeline flush)");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 1,
        "Dehaze & Clarity fields built once");
    const int atmoDiff1 = maxBufferDiff(gpuAtmo1, cpuAtmo1);
    std::cout << "Wave3A Dehaze+Clarity resident Metal parity maxDiff=" << atmoDiff1 << " DN\n";
    require(atmoDiff1 <= 2, "Dehaze+Clarity GPU/CPU parity <= 2 DN");

    // Clarity-only drag reuses BOTH DehazeAnalysis & ClarityField on GPU.
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.55f, 0.0f}) == RenderStatus::Ok, "setAtmo 2");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.55f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo 2");
    OwnedPixelBuffer gpuAtmo2, cpuAtmo2;
    require(gpuPipe.process(rp, &gpuAtmo2) == RenderStatus::Ok, "GPU Dehaze+Clarity 2");
    require(cpuPipe.process(rp, &cpuAtmo2) == RenderStatus::Ok, "CPU Dehaze+Clarity 2");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 1,
        "Clarity-only slider drag reuses both Dehaze & Clarity GPU caches");
    require(maxBufferDiff(gpuAtmo2, cpuAtmo2) <= 2, "Reused Dehaze+Clarity <= 2 DN");

    // Dehaze drag reuses DehazeAnalysis (1) and invalidates ClarityField (2, since dehaze precedes clarity).
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.80f, 0.0f}) == RenderStatus::Ok, "setAtmo 3");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.80f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo 3");
    OwnedPixelBuffer gpuAtmo3, cpuAtmo3;
    require(gpuPipe.process(rp, &gpuAtmo3) == RenderStatus::Ok, "GPU Dehaze+Clarity 3");
    require(cpuPipe.process(rp, &cpuAtmo3) == RenderStatus::Ok, "CPU Dehaze+Clarity 3");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 2,
        "Dehaze drag reuses DehazeAnalysis (1) and rebuilds ClarityField (2)");
    require(maxBufferDiff(gpuAtmo3, cpuAtmo3) <= 2, "Dehaze drag Clarity rebuild <= 2 DN");

    // Unaligned ImageData span falls back cleanly without zero-copy and produces identical result.
    ImageData src = makeTestFloatImage(64, 48);
    MetalPhotoRenderer renderer;
    RenderParams rpBuf;
    rpBuf.inputType = RenderInputType::Buffer;
    rpBuf.intent = RenderIntent::Final;
    rpBuf.sizeMode = RenderSizeMode::Native;
    ImageData expectedSrgb = src;
    CpuStagePass cpuPass{};
    cpuPass.lookConfig.mode = GpuMode::Off;
    require(runCpuStageChain(expectedSrgb, rpBuf, cpuPass) == RenderStatus::Ok, "CPU bypass reference");

    ImageData outUnaligned;
    const auto outcome = renderer.renderWithOutcome(src, ColorSpace::sRGB, rpBuf, 64, 48, 0, outUnaligned);
    require(outcome.succeeded(), "Unaligned MetalPhotoRenderer render succeeds");
    require(!renderer.lastSourceZeroCopy(), "std::vector unaligned source falls back from zero-copy");
    const float unalignedBypassDiff = maxImageFloatDiff(outUnaligned, expectedSrgb);
    std::cout << "Wave3A unaligned bypass float maxDiff=" << unalignedBypassDiff << '\n';
    require(unalignedBypassDiff <= 1e-5f, "Bypass render matches CPU reference <= 1e-5");
}

void testFusedMetalChromaDenoise() {
    ImageData input = makeTestFloatImage(128, 96);
    MetalPhotoRenderer renderer;
    for (int mode : {1, 2}) {
        RenderParams rp;
        rp.inputType = RenderInputType::Buffer;
        rp.intent = RenderIntent::Final;
        rp.chromaDenoise = mode;
        rp.preserveSourceResolution = true;

        const uint64_t cmdsBefore = renderer.commandBufferCount();
        ImageData gpuOut;
        const auto outcome = renderer.renderWithOutcome(
            input, ColorSpace::sRGB, rp, 128, 96, 0, gpuOut);
        require(outcome.succeeded(), "Fused Metal chroma denoise succeeded for mode=" + std::to_string(mode));
        require(renderer.commandBufferCount() == cmdsBefore + 1,
            "Fused Metal chroma denoise used exactly 1 MTLCommandBuffer (mode=" + std::to_string(mode) + ")");

        // Obtain exact GPU pre-chroma display-sRGB input by rendering bypass on the same MetalPhotoRenderer,
        // then run CPU applyChromaDenoiseWorking on that exact image so the parity test isolates chromaDenoise!
        RenderParams rpBypass;
        rpBypass.inputType = RenderInputType::Buffer;
        rpBypass.intent = RenderIntent::Final;
        rpBypass.preserveSourceResolution = true;
        ImageData srgbBase;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rpBypass, 128, 96, 0, srgbBase).succeeded(),
            "Chroma base sRGB render succeeded");

        ImageData cpuOut = srgbBase;
        require(applyChromaDenoiseWorking(cpuOut, mode, nullptr, GpuMode::Off) == ErrorCode::Success,
            "CPU chroma denoise reference succeeded");
        const float maxChromaDiff = maxImageFloatDiff(gpuOut, cpuOut);
        std::cout << "Wave3A Fused Metal ChromaDenoise mode=" << mode
                  << " float maxDiff=" << maxChromaDiff << '\n';
        require(maxChromaDiff <= 2e-4f,
            "Fused Metal chroma denoise float parity <= 2e-4 (got " + std::to_string(maxChromaDiff) + ")");
    }
}

// #936：宽于约 7476 px 的图，guided 暂存按 16 MiB 只放得下不足 2×halo 行，分条却按带 halo 的行数读写，
// 越过缓冲末尾后同一输入每次结果都不同。用高噪声宽图确认两次结果逐字节一致且与 CPU 一致。
// 底色不能是中性灰：越界读回 0 时（如开启 shader validation）色度被清零，在灰底上恰好像“降噪干净”。
void testFusedMetalChromaDenoiseWideImageIsDeterministic() {
    constexpr int kWidth = 8192;
    constexpr int kHeight = 160;
    ImageData input(kWidth, kHeight);
    std::mt19937 rng(936);
    std::normal_distribution<float> noise(0.0f, 0.025f);
    for (auto& p : input.pixels) p = {0.55f + noise(rng), 0.45f + noise(rng), 0.35f + noise(rng)};

    MetalPhotoRenderer renderer;
    RenderParams bypass;
    bypass.inputType = RenderInputType::Buffer;
    bypass.intent = RenderIntent::Final;
    bypass.preserveSourceResolution = true;
    ImageData srgbBase;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, bypass, kWidth, kHeight, 0, srgbBase).succeeded(),
        "Wide chroma base sRGB render succeeded");

    for (int mode : {1, 2}) {
        RenderParams rp = bypass;
        rp.chromaDenoise = mode;
        ImageData first, second;
        const auto firstOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, kWidth, kHeight, 0, first);
        require(firstOutcome.succeeded(), "Wide fused Metal chroma render succeeded (mode=" + std::to_string(mode) +
            "): " + firstOutcome.message);
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, kWidth, kHeight, 0, second).succeeded(),
            "Second wide fused Metal chroma render succeeded (mode=" + std::to_string(mode) + ")");
        require(first.pixels.size() == second.pixels.size() &&
            std::memcmp(first.pixels.data(), second.pixels.data(), first.pixels.size() * sizeof(RGB)) == 0,
            "Wide fused Metal chroma denoise repeats byte for byte (mode=" + std::to_string(mode) + ")");

        ImageData cpuOut = srgbBase;
        ChromaDenoiseDiagnostics diagnostics;
        require(applyChromaDenoiseWorking(cpuOut, mode, &diagnostics, GpuMode::Off) == ErrorCode::Success &&
            diagnostics.applied, "CPU chroma denoise reference applied on the wide noisy image");
        require(maxImageFloatDiff(cpuOut, srgbBase) > 1e-2f, "Wide noisy image is strong enough to be denoised");
        const float maxDiff = maxImageFloatDiff(first, cpuOut);
        std::cout << "Wave3A Fused Metal ChromaDenoise wide " << kWidth << "x" << kHeight << " mode=" << mode
                  << " float maxDiff=" << maxDiff << '\n';
        // 滤波真正生效时 GPU 与 OpenCV guided 的浮点差约 3e-3（窄图同样如此，与本缺陷无关），沿用 GLES 色度对照的 5e-3。
        require(maxDiff <= 5e-3f, "Wide fused Metal chroma denoise float parity <= 5e-3 (got " +
            std::to_string(maxDiff) + ")");
    }
}

void testMetalGeometrySharpenAndDirectReadback() {
    ImageData input = makeTestFloatImage(120, 90);
    MetalPhotoRenderer renderer;

    // 1. Identity geometry bypass parity <= 1e-5
    RenderParams bypassRp;
    bypassRp.inputType = RenderInputType::Buffer;
    bypassRp.intent = RenderIntent::Final;
    bypassRp.applyGeometryOnGpu = true;
    ImageData expectedSrgb = input;
    CpuStagePass cpuPass{};
    cpuPass.lookConfig.mode = GpuMode::Off;
    require(runCpuStageChain(expectedSrgb, bypassRp, cpuPass) == RenderStatus::Ok, "CPU stage reference");

    ImageData bypassOut;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, bypassRp, 120, 90, 0, bypassOut).succeeded(),
        "Bypass geometry succeeds");
    const float geomBypassDiff = maxImageFloatDiff(bypassOut, expectedSrgb);
    std::cout << "Wave3A Metal Geometry bypass maxDiff=" << geomBypassDiff << '\n';
    require(geomBypassDiff <= 1e-5f, "Bypass matches <= 1e-5");

    // 2. Non-trivial geometry (rotate + flip + crop + straighten + perspective) float parity <= 4e-5
    GeometryOptions geom;
    geom.crop_x = 0.1f;
    geom.crop_y = 0.125f;
    geom.crop_width = 0.75f;
    geom.crop_height = 0.7f;
    geom.quarter_turns = 1;
    geom.flip_horizontal = true;
    geom.straighten_degrees = 11.5f;
    geom.perspective_horizontal = 0.25f;
    geom.perspective_vertical = -0.2f;
    require(geom.valid() && geom.active(), "Geometry valid");

    const auto outSz = geometryOutputSize(input.width, input.height, geom);
    RenderParams geomRp;
    geomRp.inputType = RenderInputType::Buffer;
    geomRp.intent = RenderIntent::Final;
    geomRp.geometry = geom;
    geomRp.applyGeometryOnGpu = true;
    ImageData gpuGeomOut;
    const auto gOutcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, geomRp, static_cast<uint32_t>(outSz.first), static_cast<uint32_t>(outSz.second),
        0, gpuGeomOut);
    require(gOutcome.succeeded() && gOutcome.appliedGeometry, "Metal geometry transform ran");

    ImageData cpuGeomOut = expectedSrgb;
    require(applyGeometry(cpuGeomOut, geom) == ErrorCode::Success, "CPU geometry reference");
    const float geomFloatDiff = maxImageFloatDiff(gpuGeomOut, cpuGeomOut);
    std::cout << "Wave3A Metal Geometry float maxDiff=" << geomFloatDiff << '\n';
    require(geomFloatDiff <= 4e-5f,
        "Metal geometry float parity <= 4e-5 (got " + std::to_string(geomFloatDiff) + ")");

    // 3. Full Pipeline Force with Geometry + OutputSharpening::Standard + TPDF RGB8/RGBA8 direct readback
    std::vector<uint8_t> srcBytes(static_cast<size_t>(input.width) * input.height * 3u);
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        srcBytes[i * 3 + 0] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].r, 0.0f, 1.0f) * 255.0f));
        srcBytes[i * 3 + 1] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].g, 0.0f, 1.0f) * 255.0f));
        srcBytes[i * 3 + 2] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].b, 0.0f, 1.0f) * 255.0f));
    }

    for (RenderOutputFormat fmt : {RenderOutputFormat::RGB8, RenderOutputFormat::RGBA8}) {
        Pipeline gpuPipe, cpuPipe;
        gpuPipe.setGpuConfig(GpuMode::Force);
        cpuPipe.setGpuConfig(GpuMode::Off);
        require(gpuPipe.setGeometry(geom) == RenderStatus::Ok, "setGeometry gpu");
        require(cpuPipe.setGeometry(geom) == RenderStatus::Ok, "setGeometry cpu");
        require(gpuPipe.setPerspective(geom.perspective_horizontal, geom.perspective_vertical) == RenderStatus::Ok, "setPersp gpu");
        require(cpuPipe.setPerspective(geom.perspective_horizontal, geom.perspective_vertical) == RenderStatus::Ok, "setPersp cpu");

        RenderParams req;
        req.inputType = RenderInputType::Buffer;
        req.inputPixels = srcBytes.data();
        req.inputWidth = static_cast<uint32_t>(input.width);
        req.inputHeight = static_cast<uint32_t>(input.height);
        req.inputPixelFormat = PixelBufferFormat::RGB8;
        req.inputColorSpace = ColorSpace::sRGB;
        req.inputIsLinear = true;
        req.outputTarget = RenderOutputTarget::Buffer;
        req.outputFormat = fmt;
        req.outputSharpening = OutputSharpening::Standard;
        req.sizeMode = RenderSizeMode::Native;
        req.intent = RenderIntent::Final;

        OwnedPixelBuffer gpuBuf, cpuBuf;
        require(gpuPipe.process(req, &gpuBuf) == RenderStatus::Ok, "Metal Force Geometry+Sharpen+TPDF");
        require(gpuPipe.lastBackend() == RenderBackend::Metal &&
                gpuPipe.gpuFallbackReason() == GpuFallbackReason::None,
            "Metal Force admitted geometry with zero fallback");
        require(cpuPipe.process(req, &cpuBuf) == RenderStatus::Ok, "CPU Geometry+Sharpen+TPDF");
        const int endDiff = maxBufferDiff(gpuBuf, cpuBuf);
        std::cout << "Wave3A Metal Geometry+OutputSharpen+TPDF ("
                  << (fmt == RenderOutputFormat::RGBA8 ? "RGBA8" : "RGB8")
                  << ") maxDiff=" << endDiff << " DN\n";
        require(endDiff <= 2, "Metal Geometry+OutputSharpen+TPDF <= 2 DN");
    }
}

NSString* const kArchiveProbeSource =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
    @"kernel void wave3aProbe(device float* a [[buffer(0)]], uint gid [[thread_position_in_grid]]) { a[gid] += 1.0f; }\n";

std::string describeArchiveState(const MetalLibraryLoadResult& loaded) {
    std::string text = std::string("step=") + metalArchiveStepName(loaded.archiveFailedStep);
    if (loaded.archiveError) {
        text += " error=" + std::string(loaded.archiveError.domain.UTF8String) + "/" +
            std::to_string(static_cast<long>(loaded.archiveError.code)) + " \"" +
            loaded.archiveError.localizedDescription.UTF8String + "\"";
    } else {
        text += " error=nil";
    }
    text += std::string(" archive=") + (loaded.binaryArchive ? "yes" : "no") +
        " url=" + (loaded.archiveURL ? "yes" : "no") + " dirty=" + (loaded.archiveDirty ? "yes" : "no") +
        " fromDisk=" + (loaded.archiveLoadedFromDisk ? "yes" : "no");
    return text;
}

// 归档失败时管线必须照样能算：探针核函数把每个元素加 1。
void requireProbeComputes(id<MTLDevice> device, id<MTLComputePipelineState> pipeline, const std::string& label) {
    constexpr NSUInteger count = 64;
    id<MTLBuffer> buffer = [device newBufferWithLength:count * sizeof(float) options:MTLResourceStorageModeShared];
    require(buffer != nil, label + ": probe buffer allocated");
    auto* values = static_cast<float*>(buffer.contents);
    for (NSUInteger i = 0; i < count; ++i) values[i] = static_cast<float>(i);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [commands computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    [encoder setBuffer:buffer offset:0 atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    require(commands.status == MTLCommandBufferStatusCompleted, label + ": probe kernel completed");
    for (NSUInteger i = 0; i < count; ++i) {
        require(values[i] == static_cast<float>(i) + 1.0f, label + ": probe kernel output is correct");
    }
}

std::vector<std::filesystem::path> archiveFilesIn(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return files;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".metallibarchive") files.push_back(entry.path());
    }
    return files;
}

enum class ArchiveFault { None, Create, ResolveUrl, AddFunctions, Serialize, DirectoryIsFile };
enum class ArchivePolicy { RequireRoundTrip, AllowCleanDegradation };

struct ArchiveRoundTripReport {
    MetalArchiveStep failedStep = MetalArchiveStep::None;
    std::string state;
};

// 真实 Apple GPU：创建 → 加入管线 → 写盘 → 再从磁盘加载，每一步都必须成功。
// 虚拟化显卡：任何一步都可以失败，但降级必须干净——失败步骤有记录、管线照样能算、
// 归档路径上不留文件、commitMetalBinaryArchive 只返回 false。
ArchiveRoundTripReport runArchiveRoundTrip(id<MTLDevice> realDevice, ArchivePolicy policy, ArchiveFault fault,
    const std::string& tag) {
    TempArchiveDirGuard tempDir(tag);
    std::filesystem::path archiveDir = tempDir.dir;
    if (fault == ArchiveFault::DirectoryIsFile) {
        archiveDir = tempDir.dir / "not-a-directory";
        std::ofstream(archiveDir) << "x";
    }
    EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", archiveDir.string());
    id<MTLDevice> device = realDevice;
    RawLabFaultyArchiveDevice* faultyDevice = nil;
    if (fault == ArchiveFault::Create || fault == ArchiveFault::AddFunctions || fault == ArchiveFault::Serialize) {
        faultyDevice = [[RawLabFaultyArchiveDevice alloc] initWithDevice:realDevice
                                                              failCreate:fault == ArchiveFault::Create
                                                                 failAdd:fault == ArchiveFault::AddFunctions
                                                           failSerialize:fault == ArchiveFault::Serialize];
        device = (id<MTLDevice>)faultyDevice;
    }
    const char* libraryName = fault == ArchiveFault::ResolveUrl ? nullptr : "wave3a_probe";
    const std::string where = "[" + tag + "] ";

    NSError* err = nil;
    auto first = loadMetalLibraryWithFallback(device, libraryName, nullptr, 0, kArchiveProbeSource,
        createSafeMetalCompileOptions(true), &err);
    require(first.library != nil, where + "Source fallback compiled probe Metal library");
    require(!first.usedPrecompiled, where + "Empty embedded bytes used source fallback");
    id<MTLComputePipelineState> p1 = makeMetalComputePipeline(device, first, @"wave3aProbe", &err);
    require(p1 != nil, where + "First pipeline built (" + describeArchiveState(first) + ")");
    requireProbeComputes(realDevice, p1, where + "First pipeline");
    const bool committed = commitMetalBinaryArchive(first);
    if (faultyDevice) {
        NSArray<NSString*>* forwarded = [faultyDevice rawLabForwardedArchiveSelectors];
        // Unwrapping RawLabFaultyBinaryArchive before passing descriptors to Metal ensures Metal
        // never dispatches private archive selectors onto the NSProxy.
        std::string unexpected;
        for (NSString* selName in forwarded) {
            if ([selName isEqualToString:@"conformsToProtocol:"]) continue;
            if (!unexpected.empty()) unexpected += ", ";
            unexpected += selName.UTF8String;
        }
        require(unexpected.empty(),
            where + "Metal messaged NSProxy archive directly (selectors: " + unexpected + ")");
    }
    const std::string firstState = describeArchiveState(first);
    if (policy == ArchivePolicy::RequireRoundTrip) {
        require(committed && first.archiveFailedStep == MetalArchiveStep::None,
            where + "Serialized persistent MTLBinaryArchive to disk (" + firstState + ")");
    } else if (!committed) {
        require(first.archiveFailedStep != MetalArchiveStep::None,
            where + "Archive commit failed without recording the failing step (" + firstState + ")");
        require(!first.archiveURL || ![[NSFileManager defaultManager] fileExistsAtPath:first.archiveURL.path],
            where + "Failed archive commit left a file at the archive path (" + firstState + ")");
        require(archiveFilesIn(archiveDir).empty(),
            where + "Failed archive commit left a .metallibarchive file behind (" + firstState + ")");
        return {first.archiveFailedStep, firstState};
    }

    const auto archives = archiveFilesIn(archiveDir);
    std::error_code ec;
    require(archives.size() == 1 && std::filesystem::file_size(archives.front(), ec) > 0,
        where + "Created 1 non-empty .metallibarchive on disk");
    auto second = loadMetalLibraryWithFallback(device, libraryName, nullptr, 0, kArchiveProbeSource,
        createSafeMetalCompileOptions(true), &err);
    require(second.library != nil, where + "Second load succeeded");
    id<MTLComputePipelineState> p2 = makeMetalComputePipeline(device, second, @"wave3aProbe", &err);
    require(p2 != nil, where + "Warm archive pipeline built (" + describeArchiveState(second) + ")");
    requireProbeComputes(realDevice, p2, where + "Warm archive pipeline");
    const std::string secondState = describeArchiveState(second);
    if (policy == ArchivePolicy::RequireRoundTrip) {
        require(second.archiveLoadedFromDisk && second.archiveFailedStep == MetalArchiveStep::None,
            where + "Second load reloaded warm MTLBinaryArchive from disk (" + secondState + ")");
    } else if (!second.archiveLoadedFromDisk) {
        require(second.archiveFailedStep != MetalArchiveStep::None,
            where + "Warm archive reload fell back without recording the failing step (" + secondState + ")");
        return {second.archiveFailedStep, secondState};
    }
    return {MetalArchiveStep::None, secondState};
}

// 能力判断本身的单元测试：已知设备名和虚拟机信号的组合。
void testVirtualizedMetalDeviceClassification() {
    using rawlabtest::isVirtualizedMetalDevice;
    require(isVirtualizedMetalDevice("Apple Paravirtual device", true),
        "Hosted arm64 runner GPU (#695) is classified as virtualized");
    require(isVirtualizedMetalDevice("Apple Paravirtualized Graphics Device", true),
        "Hosted x86_64 runner GPU (#695) is classified as virtualized");
    require(isVirtualizedMetalDevice("Apple Paravirtual device", false),
        "Paravirtual device name alone marks the device as virtualized");
    require(isVirtualizedMetalDevice("Renamed Virtual GPU", true),
        "Hypervisor presence alone marks the device as virtualized");
    for (const char* name : {"Apple M3 Max", "Apple M1", "AMD Radeon Pro 5500M", "Intel(R) UHD Graphics 630", ""}) {
        require(!isVirtualizedMetalDevice(name, false),
            std::string("Real GPU \"") + name + "\" on bare metal is not classified as virtualized");
    }
}

// 在本机真实设备上注入每一步失败：真实 GPU 的判定必须变红，虚拟设备的判定必须报告干净降级。
void testInjectedArchiveFaultsDegradeCleanly(id<MTLDevice> device, bool virtualDevice) {
    struct FaultCase {
        ArchiveFault fault;
        MetalArchiveStep step;
        const char* tag;
        NSString* errorDomain;  // nil：该步骤没有 NSError
    };
    const FaultCase cases[] = {
        {ArchiveFault::Create, MetalArchiveStep::Create, "fault-create", kInjectedArchiveFaultDomain},
        {ArchiveFault::ResolveUrl, MetalArchiveStep::ResolveUrl, "fault-url", nil},
        {ArchiveFault::AddFunctions, MetalArchiveStep::AddFunctions, "fault-add", kInjectedArchiveFaultDomain},
        {ArchiveFault::Serialize, MetalArchiveStep::Serialize, "fault-serialize", kInjectedArchiveFaultDomain},
        // 真实失败而非注入：归档目录被同名普通文件占住。
        {ArchiveFault::DirectoryIsFile, MetalArchiveStep::Serialize, "fault-dir-is-file", NSPOSIXErrorDomain},
    };
    for (const auto& c : cases) {
        const std::string stepText = std::string("step=") + metalArchiveStepName(c.step);
        std::string strictFailure;
        try {
            runArchiveRoundTrip(device, ArchivePolicy::RequireRoundTrip, c.fault, std::string(c.tag) + "-strict");
        } catch (const std::runtime_error& e) {
            strictFailure = e.what();
        }
        require(!strictFailure.empty(),
            std::string(c.tag) + ": injected archive failure must fail the real-GPU round trip");
        // 虚拟化显卡上更早的真实步骤可能先失败，那时只要求失败被报告出来。
        require(virtualDevice || strictFailure.find(stepText) != std::string::npos,
            std::string(c.tag) + ": real-GPU failure names the failing step: " + strictFailure);

        const auto report = runArchiveRoundTrip(
            device, ArchivePolicy::AllowCleanDegradation, c.fault, std::string(c.tag) + "-lenient");
        require(report.failedStep == c.step || (virtualDevice && report.failedStep != MetalArchiveStep::None),
            std::string(c.tag) + ": virtual-device policy reports clean degradation at " + stepText +
            " (got " + report.state + ")");
        if (report.failedStep == c.step) {
            const std::string domainText = c.errorDomain
                ? std::string(" error=") + c.errorDomain.UTF8String + "/"
                : std::string(" error=nil");
            require(report.state.find(domainText) != std::string::npos,
                std::string(c.tag) + ": failing step records its NSError (" + report.state + ")");
        }
        std::cout << "Wave3A archive fault " << c.tag << ": real-GPU policy failed as expected; "
                  << "virtual policy degraded cleanly (" << report.state << ")\n";
    }
}

// 托管 CI 的测试输出只在失败时显示，所以虚拟设备上的实际归档结果同时写进 job summary。
void noteVirtualArchiveOutcome(const std::string& deviceName, const ArchiveRoundTripReport& report) {
    const std::string outcome = report.failedStep == MetalArchiveStep::None
        ? "MTLBinaryArchive round trip succeeded"
        : "MTLBinaryArchive degraded cleanly (" + report.state + ")";
    std::cout << "NOTE: virtualized Metal device \"" << deviceName << "\": " << outcome << '\n';
    if (const char* summary = std::getenv("GITHUB_STEP_SUMMARY")) {
        if (FILE* file = std::fopen(summary, "a")) {
            std::fprintf(file, "- `metal_wave3a_gpu` on \"%s\": %s (#914)\n", deviceName.c_str(), outcome.c_str());
            std::fclose(file);
        }
    }
}

void testStrictCompileOptionsMatchPrecompiledLibraries() {
    // generate_metal_libraries.py builds the strict libraries with -fno-fast-math, which selects the
    // precise fp32 functions. The source fallback must ask for the same, or exports differ by a few DN.
    if (@available(macOS 15.0, iOS 18.0, *)) {
        MTLCompileOptions* strict = createSafeMetalCompileOptions(true);
        require(strict.mathMode == MTLMathModeSafe, "Strict source fallback uses MTLMathModeSafe");
        require(strict.mathFloatingPointFunctions == MTLMathFloatingPointFunctionsPrecise,
            "Strict source fallback uses precise fp32 functions like the -fno-fast-math libraries");
        MTLCompileOptions* relaxed = createSafeMetalCompileOptions(false);
        require(relaxed.mathFloatingPointFunctions == MTLMathFloatingPointFunctionsFast,
            "Non-strict source fallback keeps the default fast functions of its offline build");
    }
}

void testArchiveKeyTracksLibraryOriginAndCompileOptions() {
    // Archives loaded from disk are never added to, so a key that ignores where the library came
    // from would keep reusing a 0.17.x runtime-compiled archive that misses on every launch.
    const char* src = "kernel void probe() {}";
    const uint8_t blobA[] = {1, 2, 3, 4};
    const uint8_t blobB[] = {1, 2, 3, 5};
    MTLCompileOptions* strict = createSafeMetalCompileOptions(true);
    const std::string sourceKey = computeMetalArchiveKey("probe", src, nil, nullptr, 0, strict);
    const std::string blobKey = computeMetalArchiveKey("probe", src, nil, blobA, sizeof(blobA), strict);
    require(sourceKey == computeMetalArchiveKey("probe", src, nil, nullptr, 0, createSafeMetalCompileOptions(true)),
        "Archive key is stable for the same library and options");
    require(sourceKey != blobKey, "Precompiled and source-compiled libraries get different archive keys");
    require(blobKey != computeMetalArchiveKey("probe", src, nil, blobB, sizeof(blobB), strict),
        "Different precompiled bytes get different archive keys");
    require(sourceKey != computeMetalArchiveKey("probe", src, nil, nullptr, 0, nil),
        "Source libraries compiled with other options get different archive keys");
    if (@available(macOS 15.0, iOS 18.0, *)) {
        MTLCompileOptions* fastFunctions = createSafeMetalCompileOptions(true);
        fastFunctions.mathFloatingPointFunctions = MTLMathFloatingPointFunctionsFast;
        require(sourceKey != computeMetalArchiveKey("probe", src, nil, nullptr, 0, fastFunctions),
            "The 0.17.x fast fp32 options get a different archive key");
    }
}

void testArchiveKeyOriginWiringAndMockPruning() {
    // Verify loadMetalLibraryWithFallback() actually wires embeddedBytes/embeddedSize into
    // computeMetalArchiveKey() iff usedPrecompiled is true (catches regressions where the call
    // site always passes nullptr/0 or always passes embeddedBytes even after source fallback).
    TempArchiveDirGuard tempDir("origin-wiring");
    EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", tempDir.dir.string());
    EnvVarGuard valGuard("MTL_SHADER_VALIDATION", "0");

    RawLabOriginMockDevice* mockDev = [RawLabOriginMockDevice new];
    id<MTLDevice> dev = (id<MTLDevice>)mockDev;
    NSString* src = @"kernel void probe() {}";
    const char* srcUtf8 = src.UTF8String;
    MTLCompileOptions* opts = createSafeMetalCompileOptions(true);
    const uint8_t blobA[] = {0x4d, 0x54, 0x4c, 0x42, 0x01};
    const uint8_t blobB[] = {0x4d, 0x54, 0x4c, 0x42, 0x02};

    const std::string expectedSourceKey = computeMetalArchiveKey("origin_probe", srcUtf8, dev, nullptr, 0, opts);
    const std::string expectedBlobAKey = computeMetalArchiveKey("origin_probe", srcUtf8, dev, blobA, sizeof(blobA), opts);
    const std::string expectedBlobBKey = computeMetalArchiveKey("origin_probe", srcUtf8, dev, blobB, sizeof(blobB), opts);
    NSURL* expectedSourceURL = resolveMetalArchiveURL("origin_probe", expectedSourceKey);
    NSURL* expectedBlobAURL = resolveMetalArchiveURL("origin_probe", expectedBlobAKey);
    NSURL* expectedBlobBURL = resolveMetalArchiveURL("origin_probe", expectedBlobBKey);

    mockDev.failPrecompiled = NO;
    auto loadedA = loadMetalLibraryWithFallback(dev, "origin_probe", blobA, sizeof(blobA), src, opts);
    require(loadedA.usedPrecompiled && loadedA.archiveURL != nil,
        "Origin wiring: precompiled load A succeeded and produced an archive URL");
    require([loadedA.archiveURL.lastPathComponent isEqualToString:expectedBlobAURL.lastPathComponent] &&
            ![loadedA.archiveURL.lastPathComponent isEqualToString:expectedSourceURL.lastPathComponent],
        "Origin wiring: precompiled load passes embedded bytes into computeMetalArchiveKey");

    auto loadedB = loadMetalLibraryWithFallback(dev, "origin_probe", blobB, sizeof(blobB), src, opts);
    require(loadedB.usedPrecompiled && loadedB.archiveURL != nil &&
            [loadedB.archiveURL.lastPathComponent isEqualToString:expectedBlobBURL.lastPathComponent] &&
            ![loadedB.archiveURL.lastPathComponent isEqualToString:loadedA.archiveURL.lastPathComponent],
        "Origin wiring: distinct precompiled bytes yield distinct archive URLs");

    mockDev.failPrecompiled = YES;
    auto loadedFallback = loadMetalLibraryWithFallback(dev, "origin_probe", blobA, sizeof(blobA), src, opts);
    require(!loadedFallback.usedPrecompiled && loadedFallback.archiveURL != nil &&
            [loadedFallback.archiveURL.lastPathComponent isEqualToString:expectedSourceURL.lastPathComponent] &&
            ![loadedFallback.archiveURL.lastPathComponent isEqualToString:expectedBlobAURL.lastPathComponent],
        "Origin wiring: failed precompiled load falls back to source-origin archive key");

    mockDev.failPrecompiled = NO;
    auto loadedSource = loadMetalLibraryWithFallback(dev, "origin_probe", nullptr, 0, src, opts);
    require(!loadedSource.usedPrecompiled && loadedSource.archiveURL != nil &&
            [loadedSource.archiveURL.lastPathComponent isEqualToString:expectedSourceURL.lastPathComponent],
        "Origin wiring: empty embedded bytes use source-origin archive key");

    // Verify commitMetalBinaryArchive() prunes stale same-library *.metallibarchive files only after
    // a successful save, leaving other libraries (including prefix collisions), non-archives,
    // directories, and the newly written archive untouched.
    TempArchiveDirGuard pruneDir("mock-prune");
    EnvVarGuard pruneEnv("RAWLAB_METAL_ARCHIVE_DIR", pruneDir.dir.string());
    const auto stale1 = pruneDir.dir / "origin_probe_00000000000000000000000000000001.metallibarchive";
    const auto staleLegacy = pruneDir.dir / "origin_probe_deadbeefcafebabe.metallibarchive";
    const auto prefixCollision = pruneDir.dir / "origin_probe_extra_00000000000000000000000000000002.metallibarchive";
    const auto otherLib = pruneDir.dir / "other_lib_00000000000000000000000000000003.metallibarchive";
    const auto nonArchive = pruneDir.dir / "origin_probe_notes.txt";
    const auto matchingDir = pruneDir.dir / "origin_probe_00000000000000000000000000000004.metallibarchive";
    const auto symlinkTarget = pruneDir.dir / "symlink_target.dat";
    const auto matchingSymlink = pruneDir.dir / "origin_probe_00000000000000000000000000000005.metallibarchive";
    const auto matchingDanglingSymlink = pruneDir.dir / "origin_probe_00000000000000000000000000000006.metallibarchive";
    std::ofstream(stale1) << "old1";
    std::ofstream(staleLegacy) << "old2";
    std::ofstream(prefixCollision) << "other_prefix";
    std::ofstream(otherLib) << "other_lib";
    std::ofstream(nonArchive) << "notes";
    std::filesystem::create_directories(matchingDir);
    std::ofstream(symlinkTarget) << "keep-target";
    std::filesystem::create_symlink(symlinkTarget, matchingSymlink);
    std::filesystem::create_symlink(pruneDir.dir / "nonexistent_target", matchingDanglingSymlink);

    mockDev.failSerialize = YES;
    auto failSave = loadMetalLibraryWithFallback(dev, "origin_probe", blobA, sizeof(blobA), src, opts);
    failSave.archiveDirty = true;
    require(!commitMetalBinaryArchive(failSave), "Mock pruning: failed serialize returns false");
    require(std::filesystem::exists(stale1) && std::filesystem::exists(staleLegacy),
        "Mock pruning: failed serialize does not delete stale archives");

    mockDev.failSerialize = NO;
    auto okSave = loadMetalLibraryWithFallback(dev, "origin_probe", blobA, sizeof(blobA), src, opts);
    okSave.archiveDirty = true;
    require(commitMetalBinaryArchive(okSave), "Mock pruning: successful serialize returns true");
    const std::filesystem::path writtenA(okSave.archiveURL.path.UTF8String);
    require(std::filesystem::is_regular_file(writtenA), "Mock pruning: newly written archive exists");
    require(!std::filesystem::exists(stale1) && !std::filesystem::exists(staleLegacy),
        "Mock pruning: stale same-library archives were removed");
    require(std::filesystem::exists(prefixCollision) && std::filesystem::exists(otherLib) &&
            std::filesystem::exists(nonArchive) && std::filesystem::is_directory(matchingDir),
        "Mock pruning: other libraries, prefix collisions, non-archives, and directories survived");
    require(std::filesystem::is_symlink(matchingSymlink) && std::filesystem::exists(symlinkTarget) &&
            std::filesystem::is_symlink(matchingDanglingSymlink),
        "Mock pruning: symlinks matching the archive filename pattern survived");

    // Upgrade to blobB: previous real archive writtenA must be pruned while writtenB survives.
    auto okSaveB = loadMetalLibraryWithFallback(dev, "origin_probe", blobB, sizeof(blobB), src, opts);
    okSaveB.archiveDirty = true;
    require(commitMetalBinaryArchive(okSaveB), "Mock pruning: second version serialize returns true");
    const std::filesystem::path writtenB(okSaveB.archiveURL.path.UTF8String);
    require(writtenA != writtenB && std::filesystem::is_regular_file(writtenB) && !std::filesystem::exists(writtenA),
        "Mock pruning: newer save replaces older same-library archive");
    require(std::filesystem::exists(prefixCollision) && std::filesystem::exists(otherLib),
        "Mock pruning: sibling libraries stay intact across upgrades");
}

void testRealGpuOriginWiringAndPruning(id<MTLDevice> device, bool virtualDevice) {
    // 1. Real GPU embedded-library origin wiring check when precompiled libraries are embedded.
    if (hasEmbeddedMetalLibraries()) {
        TempArchiveDirGuard tempDir("real-origin");
        EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", tempDir.dir.string());
        NSString* dummySrc = @"#include <metal_stdlib>\nusing namespace metal;\nkernel void dummy() {}\n";
        MTLCompileOptions* opts = createSafeMetalCompileOptions(true);
        auto precompiled = loadMetalLibraryForName(device, "lut", dummySrc, opts);
        auto fromSource = loadMetalLibraryWithFallback(device, "lut", nullptr, 0, dummySrc, opts);
        require(precompiled.usedPrecompiled && !fromSource.usedPrecompiled,
            "Real GPU origin wiring: embedded lut library uses precompiled path while empty bytes use source");
        require(precompiled.archiveURL != nil && fromSource.archiveURL != nil &&
                ![precompiled.archiveURL.lastPathComponent isEqualToString:fromSource.archiveURL.lastPathComponent],
            "Real GPU origin wiring: precompiled and source loads select distinct archive URLs");
    }

    // 2. Real GPU stale archive pruning check through commitMetalBinaryArchive().
    TempArchiveDirGuard pruneDir("real-prune");
    EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", pruneDir.dir.string());
    const auto stale1 = pruneDir.dir / "wave3a_probe_00000000000000000000000000000001.metallibarchive";
    const auto prefixCollision = pruneDir.dir / "wave3a_probe_extra_00000000000000000000000000000002.metallibarchive";
    const auto otherLib = pruneDir.dir / "photo_core_00000000000000000000000000000003.metallibarchive";
    const auto symlinkTarget = pruneDir.dir / "real_symlink_target.dat";
    const auto matchingSymlink = pruneDir.dir / "wave3a_probe_00000000000000000000000000000005.metallibarchive";
    std::ofstream(stale1) << "stale";
    std::ofstream(prefixCollision) << "prefix";
    std::ofstream(otherLib) << "other";
    std::ofstream(symlinkTarget) << "keep-target";
    std::filesystem::create_symlink(symlinkTarget, matchingSymlink);

    // Failed serialize via proxy must not prune.
    RawLabFaultyArchiveDevice* failSerDev = [[RawLabFaultyArchiveDevice alloc] initWithDevice:device
                                                                                   failCreate:NO
                                                                                      failAdd:NO
                                                                                failSerialize:YES];
    auto failedLoad = loadMetalLibraryWithFallback((id<MTLDevice>)failSerDev, "wave3a_probe", nullptr, 0,
        kArchiveProbeSource, createSafeMetalCompileOptions(true));
    require(makeMetalComputePipeline((id<MTLDevice>)failSerDev, failedLoad, @"wave3aProbe") != nil,
        "Real GPU pruning: pipeline built before injected serialize failure");
    require(!commitMetalBinaryArchive(failedLoad), "Real GPU pruning: injected serialize failure returns false");
    require(std::filesystem::exists(stale1), "Real GPU pruning: failed serialize keeps stale archive");

    // Successful save prunes stale same-library archive and keeps other libraries.
    auto loadV1 = loadMetalLibraryWithFallback(device, "wave3a_probe", nullptr, 0,
        kArchiveProbeSource, createSafeMetalCompileOptions(true));
    require(makeMetalComputePipeline(device, loadV1, @"wave3aProbe") != nil,
        "Real GPU pruning: v1 pipeline built");
    const bool committedV1 = commitMetalBinaryArchive(loadV1);
    if (!virtualDevice) {
        require(committedV1, "Real GPU pruning: v1 archive committed (" + describeArchiveState(loadV1) + ")");
    }
    if (committedV1) {
        const std::filesystem::path v1Path(loadV1.archiveURL.path.UTF8String);
        require(std::filesystem::is_regular_file(v1Path) && !std::filesystem::exists(stale1),
            "Real GPU pruning: v1 commit pruned stale wave3a_probe archive");
        require(std::filesystem::exists(prefixCollision) && std::filesystem::exists(otherLib) &&
                std::filesystem::is_symlink(matchingSymlink) && std::filesystem::exists(symlinkTarget),
            "Real GPU pruning: v1 commit kept prefix-collision, other-library, and symlink entries");

        // Second save with different compile options writes a new key and prunes v1.
        auto loadV2 = loadMetalLibraryWithFallback(device, "wave3a_probe", nullptr, 0,
            kArchiveProbeSource, createSafeMetalCompileOptions(false));
        require(makeMetalComputePipeline(device, loadV2, @"wave3aProbe") != nil,
            "Real GPU pruning: v2 pipeline built");
        const bool committedV2 = commitMetalBinaryArchive(loadV2);
        if (!virtualDevice) {
            require(committedV2, "Real GPU pruning: v2 archive committed (" + describeArchiveState(loadV2) + ")");
        }
        if (committedV2) {
            const std::filesystem::path v2Path(loadV2.archiveURL.path.UTF8String);
            require(v1Path != v2Path && std::filesystem::is_regular_file(v2Path) && !std::filesystem::exists(v1Path),
                "Real GPU pruning: v2 commit pruned v1 archive and kept v2");
            require(std::filesystem::exists(prefixCollision) && std::filesystem::exists(otherLib),
                "Real GPU pruning: v2 commit preserved other libraries");
        }
    }
}

// #933 G4：Metal T2 前段分带（局部蒙版 / 污点修复）。SONY2FUJI_SIMULATED_VRAM_BYTES 把 Metal 预算压到 16 MiB，
// 1024x1400（17.2 MB）不再整幅常驻；T2 输出须与同一进程未压预算的 T0 输出在视口容差内一致。
class ScopedSimulatedVram {
public:
    explicit ScopedSimulatedVram(const char* bytes) {
        if (const char* old = std::getenv("SONY2FUJI_SIMULATED_VRAM_BYTES")) {
            hadOld_ = true;
            old_ = old;
        }
        setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", bytes, 1);
    }
    ~ScopedSimulatedVram() {
        if (hadOld_) setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", old_.c_str(), 1);
        else unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
    }
private:
    bool hadOld_ = false;
    std::string old_;
};

struct DnStats {
    int maxDn = 0;
    double meanDn = 0.0;
};

DnStats compareDn(const ImageData& actual, const ImageData& expected, const std::string& label) {
    require(actual.width == expected.width && actual.height == expected.height, label + ": dimension mismatch");
    auto toU8 = [](float v) -> int {
        return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
    };
    DnStats stats;
    uint64_t sum = 0;
    for (size_t i = 0; i < actual.pixels.size(); ++i) {
        const RGB& a = actual.pixels[i];
        const RGB& b = expected.pixels[i];
        require(std::isfinite(a.r) && std::isfinite(a.g) && std::isfinite(a.b), label + ": non-finite pixel");
        const int dr = std::abs(toU8(a.r) - toU8(b.r));
        const int dg = std::abs(toU8(a.g) - toU8(b.g));
        const int db = std::abs(toU8(a.b) - toU8(b.b));
        stats.maxDn = std::max({stats.maxDn, dr, dg, db});
        sum += static_cast<uint64_t>(dr + dg + db);
    }
    stats.meanDn = actual.pixels.empty() ? 0.0 : double(sum) / double(actual.pixels.size() * 3u);
    std::cout << "G4 Metal " << label << " maxDn=" << stats.maxDn << " meanDn=" << stats.meanDn << '\n';
    return stats;
}

ImageData makePreLookBandInput(int width, int height) {
    ImageData input(width, height);
    for (int y = 0; y < height; ++y) {
        const float v = (y + 0.5f) / float(height);
        for (int x = 0; x < width; ++x) {
            const float u = (x + 0.5f) / float(width);
            const float checker = (((x / 5) + (y / 5)) & 1) ? 0.05f : -0.05f;
            float r = std::clamp(0.14f + 0.45f * u + checker, 0.02f, 0.88f);
            float g = std::clamp(0.16f + 0.35f * v - checker, 0.02f, 0.88f);
            float b = std::clamp(0.12f + 0.40f * (1.0f - u), 0.02f, 0.88f);
            if (u > 0.42f && u < 0.58f && v > 0.80f && v < 0.90f) { r = 0.90f; g = 0.08f; b = 0.08f; }
            if (u > 0.40f && u < 0.60f && v > 0.05f && v < 0.16f) { r = 0.10f; g = 0.72f; b = 0.25f; }
            input.at(x, y) = {r, g, b};
        }
    }
    return input;
}

LocalMaskStackOptions makePreLookBandMasks() {
    LocalMaskStackOptions masks;
    LocalMaskLayer l0;
    l0.id = "nonspatial";
    MaskComponent lin;
    lin.id = "lin";
    lin.kind = MaskComponentKind::LinearGradient;
    lin.linear = {{0.1f, 0.0f}, {0.9f, 1.0f}, 80.0f};
    l0.components = {lin};
    l0.adjustments.exposureEv = 0.35f;
    l0.adjustments.contrast = 0.2f;
    l0.adjustments.saturation = 0.15f;
    l0.adjustments.hueShift = 12.0f;
    masks.layers.push_back(l0);

    LocalMaskLayer l0b;
    l0b.id = "nonspatial-fused";
    MaskComponent rad0;
    rad0.id = "rad0";
    rad0.kind = MaskComponentKind::RadialGradient;
    rad0.radial = {{0.35f, 0.30f}, 0.25f, 0.18f, 0.0f, 55.0f, 55.0f};
    l0b.components = {rad0};
    l0b.adjustments.exposureEv = -0.25f;
    l0b.adjustments.saturation = 0.2f;
    masks.layers.push_back(l0b);

    LocalMaskLayer l1;
    l1.id = "spatial";
    MaskComponent br;
    br.id = "br";
    br.kind = MaskComponentKind::Brush;
    BrushStroke st;
    st.radius = 0.22f;
    st.feather = 45.0f;
    st.autoMask = true;
    st.points = {{0.5f, 0.40f}, {0.55f, 0.60f}};
    br.brush.strokes.push_back(st);
    l1.components = {br};
    l1.adjustments.dehaze = 0.25f;
    l1.adjustments.denoise = 0.3f;
    l1.adjustments.clarity = 0.35f;
    l1.adjustments.texture = 0.3f;
    l1.adjustments.sharpening = 0.35f;
    masks.layers.push_back(l1);

    LocalMaskLayer l2;
    l2.id = "tight";
    MaskComponent rad;
    rad.id = "rad";
    rad.kind = MaskComponentKind::RadialGradient;
    rad.radial = {{0.5f, 0.85f}, 0.15f, 0.08f, 0.0f, 50.0f, 50.0f};
    l2.components = {rad};
    l2.adjustments.exposureEv = -0.3f;
    masks.layers.push_back(l2);
    return masks;
}

SpotHealOptions makePreLookBandSpotHeal() {
    SpotHealOptions sh;
    SpotHealItem i0;
    i0.id = "far-heal";
    i0.mode = SpotHealMode::Heal;
    i0.shape = SpotHealShape::Circle;
    i0.sourceMode = SpotHealSourceMode::Manual;
    i0.radius = 0.05f;
    i0.feather = 45.0f;
    i0.opacity = 100.0f;
    i0.target = {0.50f, 0.85f};
    i0.source = {0.50f, 0.10f};
    sh.items.push_back(i0);

    SpotHealItem i1;
    i1.id = "overlap-clone";
    i1.mode = SpotHealMode::Clone;
    i1.shape = SpotHealShape::Stroke;
    i1.sourceMode = SpotHealSourceMode::Manual;
    i1.radius = 0.04f;
    i1.feather = 35.0f;
    i1.opacity = 90.0f;
    i1.target = {0.53f, 0.84f};
    i1.source = {0.50f, 0.10f};
    i1.points = {{0.49f, 0.84f}, {0.55f, 0.86f}};
    sh.items.push_back(i1);

    SpotHealItem i2;
    i2.id = "auto-heal";
    i2.mode = SpotHealMode::Heal;
    i2.shape = SpotHealShape::Circle;
    i2.sourceMode = SpotHealSourceMode::Auto;
    i2.radius = 0.04f;
    i2.feather = 50.0f;
    i2.opacity = 100.0f;
    i2.target = {0.30f, 0.45f};
    sh.items.push_back(i2);
    return sh;
}

// 渲染期间轮询 MTLDevice.currentAllocatedSize，取峰值增量（只作上界证据）。
size_t renderWithPeakAllocation(MetalPhotoRenderer& renderer, const ImageData& input, const RenderParams& params,
                                uint64_t revision, ImageData& output, GpuRenderOutcome& outcome) {
    id<MTLDevice> device = (__bridge id<MTLDevice>)renderer.metalDeviceHandle();
    const size_t base = device ? static_cast<size_t>(device.currentAllocatedSize) : 0u;
    std::atomic<bool> done{false};
    std::atomic<size_t> peak{base};
    std::thread sampler([&]() {
        while (!done.load(std::memory_order_acquire)) {
            const size_t now = device ? static_cast<size_t>(device.currentAllocatedSize) : 0u;
            size_t prev = peak.load(std::memory_order_relaxed);
            while (now > prev && !peak.compare_exchange_weak(prev, now)) {}
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    });
    outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, params,
        static_cast<uint32_t>(input.width), static_cast<uint32_t>(input.height), revision, output);
    done.store(true, std::memory_order_release);
    sampler.join();
    return peak.load() > base ? peak.load() - base : 0u;
}

void testMetalPreLookBandedT2MatchesT0() {
    constexpr int W = 1024;
    constexpr int H = 1400;
    const ImageData input = makePreLookBandInput(W, H);
    const size_t frameBytes = size_t(W) * H * sizeof(RGB);
    auto baseParams = []() {
        RenderParams p{};
        p.intent = RenderIntent::Final;
        p.displayInput = true;
        p.processingVersion = ProcessingVersion::C5V2;
        return p;
    };
    RenderParams maskParams = baseParams();
    maskParams.localMasks = makePreLookBandMasks();
    RenderParams healParams = baseParams();
    healParams.spotHeal = makePreLookBandSpotHeal();
    RenderParams bothParams = baseParams();
    bothParams.localMasks = maskParams.localMasks;
    bothParams.spotHeal = healParams.spotHeal;
    bothParams.basicV3 = true;
    bothParams.basicTone.highlights = -0.35f;
    bothParams.basicTone.shadows = 0.40f;
    bothParams.computeBasicToneFieldOnGpu = true;
    bothParams.basicToneGpuAfterCalibration = true;
    bothParams.calibration.redHue = 10.0f;
    bothParams.calibration.blueSaturation = 15.0f;
    // 场景输入（RAW 链路）：basicToneGpuAfterCalibration=false + Calibration + BasicToneV3 + SpotHeal + LocalMasks + Dehaze。
    RenderParams sceneParams{};
    sceneParams.intent = RenderIntent::Final;
    sceneParams.displayInput = false;
    sceneParams.processingVersion = ProcessingVersion::C5V2;
    sceneParams.exposureEV = 0.25f;
    sceneParams.basicV3 = true;
    sceneParams.basicTone.highlights = -0.30f;
    sceneParams.basicTone.shadows = 0.35f;
    sceneParams.computeBasicToneFieldOnGpu = true;
    sceneParams.basicToneGpuAfterCalibration = false;
    sceneParams.calibration.redHue = -12.0f;
    sceneParams.calibration.blueSaturation = 18.0f;
    sceneParams.atmosphere.dehaze = 0.25f;
    sceneParams.spotHeal = healParams.spotHeal;
    sceneParams.localMasks = maskParams.localMasks;

    // 视口 ROI（与 pipeline_roi 预览块同构）：外层 SubRectMap + 预采样锚点，叠加带内 composeBandSubRectMap。
    RenderParams roiParams = maskParams;
    roiParams.roiMap = SubRectMap{2048, 2800, 512.0, 700.0, double(W), double(H)};
    const LocalMaskPreparedAnchors roiAnchors =
        prepareLocalMaskAnchors(input, roiParams.localMasks, &roiParams.roiMap);
    roiParams.precomputedLocalMaskAnchors = &roiAnchors;

    struct Case { const char* name; const RenderParams* params; };
    const Case cases[] = {
        {"local masks", &maskParams},
        {"spot heal", &healParams},
        {"spot heal + local masks (display)", &bothParams},
        {"spot heal + local masks + dehaze (scene)", &sceneParams},
        {"ROI local masks", &roiParams},
    };
    std::vector<ImageData> t0(std::size(cases));
    {
        MetalPhotoRenderer renderer;
        for (size_t i = 0; i < std::size(cases); ++i) {
            const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, *cases[i].params, W, H, 0, t0[i]);
            require(outcome.succeeded(), std::string("G4 Metal T0 ") + cases[i].name + " failed: " + outcome.message);
            require(renderer.lastRenderResident(), std::string("G4 Metal T0 ") + cases[i].name + " must stay resident");
        }
    }

    ScopedSimulatedVram simulated("201326592");  // 192 MiB -> 16 MiB Metal 单缓冲预算
    MetalPhotoRenderer renderer;
    for (size_t i = 0; i < std::size(cases); ++i) {
        ImageData t2;
        GpuRenderOutcome outcome;
        const size_t peak = renderWithPeakAllocation(renderer, input, *cases[i].params, 0, t2, outcome);
        require(outcome.succeeded(), std::string("G4 Metal T2 ") + cases[i].name + " failed: " + outcome.message);
        require(!renderer.lastRenderResident(), std::string("G4 Metal ") + cases[i].name + " must run T2 banded");
        std::cout << "G4 Metal T2 " << cases[i].name << " peakAllocDelta=" << peak << " frameBytes=" << frameBytes << '\n';
        // 空间局部蒙版分带最多 5 块带缓冲（ping/pong/work0/work1/aux），每块 <= 16 MiB（受模拟 VRAM 约束）。
        const size_t maxExpectedPeak = 5u * (16u * 1024u * 1024u) + 4u * 1024u * 1024u;
        require(peak <= maxExpectedPeak, std::string("G4 Metal T2 ") + cases[i].name + " exceeded banded memory bound");
        const DnStats stats = compareDn(t2, t0[i], std::string("T2-vs-T0 ") + cases[i].name);
        require(stats.maxDn <= 2 && stats.meanDn <= 0.35,
            std::string("G4 Metal T2 ") + cases[i].name + " differs from T0 beyond viewport tolerance");
    }

    // CPU 参考链（与 D3D11 T2 测试同一构造）：显示输入、无外观，局部蒙版 / 污点修复后按 sRGB 工作 TRC 编码。
    auto encodeDisplaySrgb = [](ImageData& img) {
        for (auto& px : img.pixels) px = {encodeSrgbWorkingTrc(px.r), encodeSrgbWorkingTrc(px.g), encodeSrgbWorkingTrc(px.b)};
    };
    ImageData maskCpu = input;
    applyLocalMasks(maskCpu, maskParams.localMasks);
    encodeDisplaySrgb(maskCpu);
    ImageData maskT2;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, maskParams, W, H, 0, maskT2).succeeded() &&
        !renderer.lastRenderResident(), "G4 Metal T2 masks (CPU parity) failed");
    const DnStats maskCpuStats = compareDn(maskT2, maskCpu, "T2-vs-CPU local masks");
    require(maskCpuStats.maxDn <= 2 && maskCpuStats.meanDn <= 0.35, "G4 Metal T2 local masks differ from CPU");

    const float guideScale = 512.0f / float(std::max(W, H));
    ImageData guide = downsampleSpotHealGuide(input.pixels.data(), W, H,
        static_cast<uint32_t>(std::lround(W * guideScale)), static_cast<uint32_t>(std::lround(H * guideScale)));
    std::vector<ResolvedSpotHealItem> resolved;
    resolveSpotHealSources(guide, healParams.spotHeal, SubRectMap{}, resolved);
    ImageData healCpu = input;
    applySpotHeal(healCpu, healParams.spotHeal, SubRectMap{}, &resolved, nullptr, false);
    encodeDisplaySrgb(healCpu);
    ImageData healT2;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, healParams, W, H, 0, healT2).succeeded() &&
        !renderer.lastRenderResident(), "G4 Metal T2 spot heal (CPU parity) failed");
    const DnStats healCpuStats = compareDn(healT2, healCpu, "T2-vs-CPU spot heal");
    require(healCpuStats.maxDn <= 2 && healCpuStats.meanDn <= 0.35, "G4 Metal T2 spot heal differs from CPU");

    // T2 -> T0 -> T2 同一会话复用一致性。
    const ImageData smallIn = makePreLookBandInput(64, 48);
    ImageData smallReused, smallFresh;
    require(renderer.renderWithOutcome(smallIn, ColorSpace::sRGB, maskParams, 64, 48, 0, smallReused).succeeded() &&
        renderer.lastRenderResident(), "G4 Metal T2 -> T0 reuse render failed");
    {
        MetalPhotoRenderer freshT0;
        require(freshT0.renderWithOutcome(smallIn, ColorSpace::sRGB, maskParams, 64, 48, 0, smallFresh).succeeded() &&
            freshT0.lastRenderResident(), "G4 Metal fresh T0 reference failed");
        const DnStats reuseStats = compareDn(smallReused, smallFresh, "T2->T0 reuse");
        require(reuseStats.maxDn <= 2 && reuseStats.meanDn <= 0.35, "G4 Metal T2->T0 reuse differs from fresh T0");
    }

    // 带间取消：抛出 ProcessingCancelled 且不发布输出；同一渲染器随后恢复。
    int polls = 0;
    ImageData cancelled;
    bool caught = false;
    try {
        ProcessingCancellationScope scope({
            [](void* ctx) -> int32_t { return (++(*static_cast<int*>(ctx)) >= 6) ? 1 : 0; },
            &polls
        });
        (void)renderer.renderWithOutcome(input, ColorSpace::sRGB, maskParams, W, H, 0, cancelled);
    } catch (const ProcessingCancelled&) {
        caught = true;
    }
    require(caught && cancelled.pixels.empty(), "G4 Metal T2 mid-band cancel must throw without output");
    ImageData recovered;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, bothParams, W, H, 0, recovered).succeeded() &&
        !renderer.lastRenderResident(), "G4 Metal T2 did not recover after cancel");
    const DnStats recoveredStats = compareDn(recovered, t0[2], "post-cancel T2-vs-T0 spot heal + local masks");
    require(recoveredStats.maxDn <= 2 && recoveredStats.meanDn <= 0.35, "G4 Metal post-cancel T2 differs from T0");
    std::cout << "PASS: G4 Metal T2 banded local masks / spot heal match T0 and CPU\n";
}

void testPersistentBinaryArchiveAndConcurrentFilters() {
    testVirtualizedMetalDeviceClassification();

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    require(device != nil, "Metal device exists");
    const std::string deviceName = device.name ? device.name.UTF8String : "";
    const bool hypervisorPresent = rawlabtest::hostHypervisorPresent();
    const bool virtualDevice = rawlabtest::isVirtualizedMetalDevice(deviceName, hypervisorPresent);
    std::cout << "Wave3A Metal archive device=\"" << deviceName << "\" hv_vmm_present=" << hypervisorPresent
              << " policy=" << (virtualDevice ? "allow-clean-degradation" : "require-round-trip") << '\n';
    if (metalDeviceAllowsPrecompiledAndArchive(device)) {
        // Run the real round trip before fault injection so CTest JUnit output (1024-byte cap)
        // preserves the hosted virtual-GPU outcome line even when the test passes.
        const auto report = runArchiveRoundTrip(device,
            virtualDevice ? ArchivePolicy::AllowCleanDegradation : ArchivePolicy::RequireRoundTrip,
            ArchiveFault::None, "unit");
        std::cout << "Wave3A MTLBinaryArchive round trip: " << report.state << '\n';
        if (virtualDevice) noteVirtualArchiveOutcome(deviceName, report);
        testInjectedArchiveFaultsDegradeCleanly(device, virtualDevice);
        testRealGpuOriginWiringAndPruning(device, virtualDevice);
    } else {
        TempArchiveDirGuard tempDir("unit");
        EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", tempDir.dir.string());
        NSError* err = nil;
        auto first = loadMetalLibraryWithFallback(device, "wave3a_probe", nullptr, 0, kArchiveProbeSource,
            createSafeMetalCompileOptions(true), &err);
        require(first.library != nil, "Source fallback compiled probe Metal library");
        id<MTLComputePipelineState> p1 = makeMetalComputePipeline(device, first, @"wave3aProbe", &err);
        require(p1 != nil, "First pipeline built");
        requireProbeComputes(device, p1, "Pipeline without archive");
        require(first.binaryArchive == nil && !commitMetalBinaryArchive(first) &&
                first.archiveFailedStep == MetalArchiveStep::None,
            "Device without Metal architecture skips persistent MTLBinaryArchive safely");
    }

    // Verify Renderer precompile metadata query matches host MetalToolchain availability safely.
    MetalPhotoRenderer renderer;
    const bool hasPre = renderer.hasPrecompiledLibrary();
    std::cout << "Wave3A Precompiled .metallib embedded=" << (hasPre ? "true" : "false")
              << ", runtime usedPrecompiled=" << (renderer.lastUsedPrecompiledLibrary() ? "true" : "false") << '\n';

    // Concurrent ScopedFilterContext execution across 2 threads (no global denoise mutex serialization).
    constexpr int w = 64, h = 64;
    std::vector<float> guide(w * h * 3, 0.5f), srcPlane(w * h * 2, 0.25f);
    for (int i = 0; i < w * h; ++i) {
        const float base = 0.2f + 0.6f * static_cast<float>(i % w) / w;
        guide[i * 3 + 0] = base;
        guide[i * 3 + 1] = base * 0.9f + 0.05f;
        guide[i * 3 + 2] = 0.85f - 0.5f * base;
        srcPlane[i * 2 + 0] = base + ((i % 3) - 1) * 0.05f;
        srcPlane[i * 2 + 1] = base * 0.7f - ((i % 5) - 2) * 0.03f;
    }
    std::vector<float> outA(w * h * 2, 0.0f), outB(w * h * 2, 0.0f);
    bool okA = false, okB = false;

    std::thread t1([&]() {
        FilterExecutionContext ctx;
        ctx.device = createMetalFilterDevice(nullptr, nullptr);
        ScopedFilterContext scope(&ctx);
        okA = ctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outA.data());
    });
    std::thread t2([&]() {
        FilterExecutionContext ctx;
        ctx.device = createMetalFilterDevice(nullptr, nullptr);
        ScopedFilterContext scope(&ctx);
        okB = ctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outB.data());
    });
    t1.join();
    t2.join();
    require(okA && okB, "Concurrent ScopedFilterContext Metal filter calls succeeded");
    for (size_t i = 0; i < outA.size(); ++i) {
        require(std::isfinite(outA[i]) && std::abs(outA[i] - outB[i]) <= 1e-6f,
            "Concurrent ScopedFilterContext outputs match");
    }
}

} // namespace

int main() {
    // Option checks need no GPU, so they also run where the GPU tests below are skipped.
    try {
        testStrictCompileOptionsMatchPrecompiledLibraries();
        testArchiveKeyTracksLibraryOriginAndCompileOptions();
        testArchiveKeyOriginWiringAndMockPruning();
    } catch (const std::exception& err) {
        std::cerr << "FAIL: " << err.what() << '\n';
        return 1;
    }
    if (!rawlabtest::nativeGpuAvailable()) {
        std::cout << "SKIP: No native Metal GPU device available\n";
        return 77;
    }
    try {
        testLazyOptionalMetalLibraryLoading();
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        testZeroCopyRawCacheAndGpuFields(rawPath);
        testFusedMetalChromaDenoise();
        testFusedMetalChromaDenoiseWideImageIsDeterministic();
        testMetalGeometrySharpenAndDirectReadback();
        testPersistentBinaryArchiveAndConcurrentFilters();
        testMetalPreLookBandedT2MatchesT0();
        std::cout << "PASS: All Wave 3A Metal GPU routing/caches/F10/F11/F12 tests passed\n";
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "FAIL: " << err.what() << '\n';
        return 1;
    }
}
