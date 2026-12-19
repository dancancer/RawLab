#include "gpu/photo_gpu.h"
#include "gpu/photo_bands.h"
#include "gpu/prelook_bands.h"
#include "base/gpu_memory_budget.h"
#include "base/simulated_vram.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/gpu_plan/chroma_guided_strips.h"
#include "gpu/denoise.h"
#include "base/image_stats.h"
#include "gpu/metal_stats.h"
#include "gpu/metal_library_loader.h"
#include "gpu/metal_texture_limits.h"
#include "gpu/photo_metal_shaders.h"
#include "gpu/metal_dcp_shader.h"
#include "gpu/metal_effects_shader.h"
#include "gpu/photo_film_optics_shader.h"
#include "gpu/photo_spot_heal_shader.h"
#include "domain/effects/photo_spot_heal.h"
#include "gpu/photo_local_masks_shader.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/recipe/analog_internal.h"
#include "gpu/photo_spatial_shader.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_defringe.h"
#include "domain/color/photo_lut.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/chroma_denoise.h"
#include "base/processing_cancellation.h"
#include "platform/host_page_size.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#if defined(__APPLE__)

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#if __has_include(<IOSurface/IOSurface.h>)
#import <IOSurface/IOSurface.h>
#elif __has_include(<IOSurface/IOSurfaceRef.h>)
#import <IOSurface/IOSurfaceRef.h>
#endif

namespace {

using sony2fuji::ColorConverter;
using sony2fuji::ColorSpace;
using sony2fuji::ImageData;
using sony2fuji::LUT3D;
using sony2fuji::RGB;
using sony2fuji::DcpLook;

static_assert(sizeof(RGB) == sizeof(float) * 3, "RGB must remain packed for Metal buffers");

// All values are scalar or scalar arrays so the Objective-C++ and Metal layouts
// are identical without relying on float3's 16-byte constant-buffer alignment.
struct PhotoParams {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t dstWidth;
    uint32_t dstHeight;
    uint32_t lutSize;
    uint32_t useLut;
    uint32_t toneEnabled;
    float matrix[9];
    float lutMatrix[9];
    float exposureScale;
    float wbR;
    float wbG;
    float wbB;
    float lutStrength;
    float contrast;
    float saturation;
    float highlights;
    float shadows;
    float toneCurve;
    float noiseReduction;
    float sharpening;
    float domainMin[3];
    float domainMax[3];
    uint32_t inputIsFLog;
    uint32_t outputIsLog;
    uint32_t outputIsFLog;
    uint32_t inputIsSRGB;
    uint32_t hslEnabled;
    float hslHue[8], hslSaturation[8], hslLightness[8];
    uint32_t srcRowOffset, dstRowOffset, srcRows, dstRows;
    float blackPoint, whitePoint, vibrance;
    float colorGrading[12];
    float colorGradingLuminance[4];
    float colorGradingBlending;
    float colorGradingBalance;
    uint32_t customCurveCount;
    float curveRanges[32][4], curveTangents[32][2];
    uint32_t channelCurveCount[3];
    float channelCurveRanges[3][32][4], channelCurveTangents[3][32][2];
    uint32_t curveApplyToLuminosity;
    uint32_t parametricActive;
    float parametricAmps[4];
    float parametricSplits[4];
    uint32_t basicV3;
    uint32_t basicToneActive;
    uint32_t basicFieldWidth;
    uint32_t basicFieldHeight;
    uint32_t fullWorkHeight;
    float basicHighlights;
    float basicShadows;
    uint32_t displayInput;
    float roiOffsetX;
    float roiOffsetY;
    float roiScaleX;
    float roiScaleY;
    uint32_t sceneGamutCompress;
    uint32_t targetGamut;
    uint32_t convertSrgbDisplayToTarget;
};
static_assert(sizeof(PhotoParams) == 3576, "Photo Metal parameter layout");
static_assert(offsetof(PhotoParams, hslHue) == 192, "HSL Metal options offset");
static_assert(offsetof(PhotoParams, colorGrading) == 316, "Grading Metal options offset");
static_assert(offsetof(PhotoParams, customCurveCount) == 388, "Curve Metal options offset");
static_assert(offsetof(PhotoParams, channelCurveCount) == 1160, "Channel curve Metal options offset");
static_assert(offsetof(PhotoParams, curveApplyToLuminosity) == 3476, "Luminosity curve Metal options offset");
static_assert(offsetof(PhotoParams, parametricAmps) == 3484, "Parametric curve Metal options offset");

struct PhotoEffectsParams {
    uint32_t width, height;
    sony2fuji::PhotoEffectsOptions effects;
    uint32_t rowOffset, rows;
    uint32_t fullWidth, fullHeight;
    float roiOffsetX, roiOffsetY, roiScaleX, roiScaleY;
};
static_assert(sizeof(PhotoEffectsParams) == 80, "Photo effects Metal parameter layout");
static_assert(offsetof(PhotoEffectsParams, effects) == 8, "Photo effects Metal options offset");

struct BasicFieldGenGpuParams {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t fieldWidth;
    uint32_t fieldHeight;
    uint32_t radius;
    float log2Exposure;
    float matrix[9];
    float wbR;
    float wbG;
    float wbB;
};

struct GeometryGpuParams {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t outWidth;
    uint32_t outHeight;
    int32_t canvasLeft;
    int32_t canvasTop;
    int32_t canvasWidth;
    int32_t canvasHeight;
    int32_t rotatedWidth;
    int32_t rotatedHeight;
    uint32_t quarterTurns;
    uint32_t flipH;
    uint32_t flipV;
    uint32_t linearExact;
    float cosHi;
    float cosLo;
    float sinHi;
    float sinLo;
    float perspH;
    float perspV;
};

struct OutputPostGpuParams {
    uint32_t width;
    uint32_t height;
    float strength;
    uint32_t channels;
};

struct AtmoFieldGpuParams {
    uint32_t srcWidth;
    uint32_t srcHeight;
    uint32_t aw;
    uint32_t ah;
    uint32_t radius;
    uint32_t basicV3;
    float epsilon;
    float minTransmission;
    uint32_t topCount;
    uint32_t totalPixels;
    uint32_t numGroups;
    uint32_t pad0;
};

struct ChromaGpuParams {
    uint32_t width;
    uint32_t height;
    uint32_t coarse;
    uint32_t patchCols;
    uint32_t patchRows;
    uint32_t patchCount;
    uint32_t radius;
    float epsilon;
    uint32_t tileOffsetY;
    uint32_t tileRows;
    uint32_t bufWidth;
    uint32_t bufHeight;
    uint32_t srcOffsetY;
    uint32_t channels;
    uint32_t targetGamut;
    uint32_t allowUnbounded;
    float weights[25];
};

struct ChromaTileNoiseGpu {
    float sigma0;
    float sigma1;
    float sigma2;
    float lightness;
    float powerSigma;
    uint32_t valid;
};

struct ChromaNoiseProfileGpu {
    uint32_t tiles;
    float confidence;
    float sigma;
    uint32_t levelCount;
    float levelLights[8];
    float levelSigmas[8];
};

struct MetalContext {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    id<MTLComputePipelineState> resizePipeline = nil;
    id<MTLComputePipelineState> matrixExposurePipeline = nil;
    id<MTLComputePipelineState> baseLutPipeline = nil;
    id<MTLComputePipelineState> baseDcpPipeline = nil;
    id<MTLComputePipelineState> convertDisplayTargetPipeline = nil;
    id<MTLComputePipelineState> tonePipeline = nil;
    id<MTLComputePipelineState> noisePipeline = nil;
    id<MTLComputePipelineState> sharpenPipeline = nil;
    id<MTLComputePipelineState> effectsPipeline = nil;
    id<MTLComputePipelineState> filmOpticsDownsamplePipeline = nil;
    id<MTLComputePipelineState> filmOpticsBlurHPipeline = nil;
    id<MTLComputePipelineState> filmOpticsBlurVPipeline = nil;
    id<MTLComputePipelineState> filmOpticsCompositePipeline = nil;
    id<MTLBuffer> filmOpticsDummyBuffer = nil;
    id<MTLComputePipelineState> defringePipeline = nil;
    id<MTLComputePipelineState> dehazePipeline = nil;
    id<MTLComputePipelineState> clarityPipeline = nil;
    id<MTLComputePipelineState> textureBlurHPipeline = nil;
    id<MTLComputePipelineState> textureApplyVPipeline = nil;
    id<MTLComputePipelineState> sharpenPrepHPipeline = nil;
    id<MTLComputePipelineState> sharpenPrepVPipeline = nil;
    id<MTLComputePipelineState> sharpenMaskHPipeline = nil;
    id<MTLComputePipelineState> sharpenApplyPipeline = nil;
    id<MTLComputePipelineState> localMasksExecutePipeline = nil;
    id<MTLComputePipelineState> localMasksSampleAnchorsPipeline = nil;

    // Wave 3A GPU pipelines (Core + Spatial)
    id<MTLComputePipelineState> basicFieldGuidePipeline = nil;
    id<MTLComputePipelineState> boxMean2HPipeline = nil;
    id<MTLComputePipelineState> boxMean2VToSlopeInterceptPipeline = nil;
    id<MTLComputePipelineState> boxMean2VOutPipeline = nil;
    id<MTLComputePipelineState> basicFieldDeriveExposurePipeline = nil;
    id<MTLComputePipelineState> geometryTransformPipeline = nil;
    id<MTLComputePipelineState> outputSharpen3x3Pipeline = nil;
    id<MTLComputePipelineState> quantizeTpdfUint8Pipeline = nil;
    id<MTLComputePipelineState> quantizeTpdfTexturePipeline = nil;

    id<MTLComputePipelineState> atmoAnalysisImagePipeline = nil;
    id<MTLComputePipelineState> atmoMinHPipeline = nil;
    id<MTLComputePipelineState> atmoMinVPipeline = nil;
    id<MTLComputePipelineState> atmoDarkHistogramPipeline = nil;
    id<MTLComputePipelineState> atmoFindAirlightThresholdPipeline = nil;
    id<MTLComputePipelineState> atmoSumAirlightPartialsPipeline = nil;
    id<MTLComputePipelineState> atmoFinalizeAirlightPipeline = nil;
    id<MTLComputePipelineState> atmoDehazeNormDarkPipeline = nil;
    id<MTLComputePipelineState> atmoDehazeTransmissionPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4HPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4VCoeffPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4HVecPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4VPackDehazePipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean1HPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean1VPipeline = nil;
    id<MTLComputePipelineState> atmoSelfGuidedCoeffPipeline = nil;
    id<MTLComputePipelineState> atmoSelfGuidedVCoeffPipeline = nil;
    id<MTLComputePipelineState> atmoPackClarityFieldPipeline = nil;

    id<MTLComputePipelineState> chromaRgbToLabPipeline = nil;
    id<MTLComputePipelineState> chromaLabToRgbPipeline = nil;
    id<MTLComputePipelineState> chromaEstimatePatchPipeline = nil;
    id<MTLComputePipelineState> chromaBuildProfilePipeline = nil;
    id<MTLComputePipelineState> chromaExtractAndBlurGuideHPipeline = nil;
    id<MTLComputePipelineState> chromaBlurGuideHPipeline = nil;
    id<MTLComputePipelineState> chromaBlurGuideVPipeline = nil;
    id<MTLComputePipelineState> chromaGuideProductsPipeline = nil;
    id<MTLComputePipelineState> chromaGuideMeanRowsPipeline = nil;
    id<MTLComputePipelineState> chromaGuideMeanColsPipeline = nil;
    id<MTLComputePipelineState> chromaGuideCoefficientsPipeline = nil;
    id<MTLComputePipelineState> chromaGuideReconstructDeltaPipeline = nil;
    id<MTLComputePipelineState> chromaGaussBlur2HPipeline = nil;
    id<MTLComputePipelineState> chromaGaussBlur2VSubPipeline = nil;
    id<MTLComputePipelineState> chromaHighPassPowerAndSmoothLHPipeline = nil;
    id<MTLComputePipelineState> chromaApplyFineUpdatePipeline = nil;
    id<MTLComputePipelineState> chromaCoarseDownsampleAreaPipeline = nil;
    id<MTLComputePipelineState> chromaCoarseUpsampleAddPipeline = nil;
    id<MTLComputePipelineState> chromaCoarseFinalizePipeline = nil;
    id<MTLComputePipelineState> spotHealCopyPipeline = nil;
    id<MTLComputePipelineState> spotHealApplyPipeline = nil;

    std::once_flag spatialOnce;
    std::once_flag effectsOnce;
    std::once_flag dcpOnce;
    std::once_flag filmOpticsOnce;
    std::atomic<uint32_t> loadedLibraries{0};
    std::atomic<bool> spatialAttempted{false};
    std::atomic<bool> spatialReady{false};
    std::atomic<bool> effectsAttempted{false};
    std::atomic<bool> dcpAttempted{false};
    std::atomic<bool> filmOpticsAttempted{false};
    std::atomic<bool> filmOpticsReady{false};

    bool usedPrecompiledLibrary = false;
    bool ready = false;
};

struct CachedLUT {
    const LUT3D* key = nullptr;
    std::shared_ptr<LUT3D> owner;
    id<MTLTexture> texture = nil;
    uint64_t lastUsed = 0;
    int size = 0;
    RGB domainMin;
    RGB domainMax;
};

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

struct DcpParams {
    float input[9], output[9], exposure;
    uint32_t calibration[4], look[4], lookOffset, toneOffset;
};
static_assert(sizeof(DcpParams) == 116, "DCP Metal parameter layout");
struct CachedDcp {
    std::shared_ptr<const DcpLook> owner;
    id<MTLBuffer> params = nil, data = nil;
};
struct DcpCacheState {
    std::mutex mutex;
    CachedDcp entry;
};
DcpCacheState& dcpCacheState() {
    // Process-lifetime GPU buffer cache: skip __cxa_atexit teardown racing background queues.
    static auto* const state = new DcpCacheState();
    return *state;
}

static const std::string& kShaderSource = sony2fuji::photoCoreMetalShaderSource();
static const std::string& kSpatialShaderSource = sony2fuji::photoSpatialMetalShaderSource();

MetalContext& metalContext() {
    // Process-lifetime GPU singleton: skip __cxa_atexit teardown so exit() cannot
    // release ARC Metal objects while background render queues are still running.
    static auto* const contextPtr = new MetalContext();
    MetalContext& context = *contextPtr;
    static std::once_flag once;
    std::call_once(once, [&] {
        @autoreleasepool {
            context.device = MTLCreateSystemDefaultDevice();
            if (!context.device) {
                return;
            }
            context.queue = [context.device newCommandQueue];
            if (!context.queue) {
                return;
            }
            NSString* source = [NSString stringWithUTF8String:kShaderSource.c_str()];
            NSError* error = nil;
            MTLCompileOptions* coreOptions = sony2fuji::createSafeMetalCompileOptions(true);
            auto coreLoaded = sony2fuji::loadMetalLibraryForName(
                context.device, "photo_core", source, coreOptions, &error);
            if (!coreLoaded.library) {
                NSLog(@"RawLab core Metal compilation failed: %@", error);
                return;
            }
            context.resizePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"resizeBilinear");
            context.matrixExposurePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"matrixExposure");
            context.baseLutPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"baseAndLUT");
            context.convertDisplayTargetPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"convertDisplaySrgbToTargetKernel");
            context.tonePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"toneAdjustments");
            context.noisePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"noiseReduction");
            context.sharpenPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"sharpen");
            context.basicFieldGuidePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"basicFieldGuide");
            context.boxMean2HPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2H");
            context.boxMean2VToSlopeInterceptPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2VToSlopeIntercept");
            context.boxMean2VOutPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"boxMean2VOut");
            context.basicFieldDeriveExposurePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"basicFieldDeriveExposure");
            context.geometryTransformPipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"geometryTransform");
            context.outputSharpen3x3Pipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"outputSharpen3x3");
            context.quantizeTpdfUint8Pipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"quantizeTpdfUint8");
            context.quantizeTpdfTexturePipeline = sony2fuji::makeMetalComputePipeline(context.device, coreLoaded, @"quantizeTpdfTexture");
            sony2fuji::commitMetalBinaryArchive(coreLoaded);
            context.ready = context.resizePipeline && context.matrixExposurePipeline &&
                context.baseLutPipeline && context.convertDisplayTargetPipeline && context.tonePipeline && context.noisePipeline &&
                context.sharpenPipeline &&
                context.geometryTransformPipeline && context.outputSharpen3x3Pipeline &&
                context.quantizeTpdfUint8Pipeline && context.quantizeTpdfTexturePipeline &&
                context.basicFieldGuidePipeline && context.boxMean2HPipeline &&
                context.boxMean2VToSlopeInterceptPipeline && context.boxMean2VOutPipeline &&
                context.basicFieldDeriveExposurePipeline;
            context.usedPrecompiledLibrary = coreLoaded.usedPrecompiled;
            context.loadedLibraries.fetch_or(sony2fuji::kMetalLibCore, std::memory_order_release);
        }
    });
    return context;
}

bool ensureMetalSpatialPipelines(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.spatialOnce, [&] {
        @autoreleasepool {
            NSString* spatialSource = [NSString stringWithUTF8String:kSpatialShaderSource.c_str()];
            MTLCompileOptions* spatialOptions = sony2fuji::createSafeMetalCompileOptions(true);
            NSError* spatialError = nil;
            auto spatialLoaded = sony2fuji::loadMetalLibraryForName(
                context.device, "photo_spatial", spatialSource, spatialOptions, &spatialError);
            if (spatialLoaded.library) {
                context.defringePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialDefringe");
                context.dehazePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialDehaze");
                context.clarityPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialClarity");
                context.textureBlurHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialTextureBlurH");
                context.textureApplyVPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialTextureApplyV");
                context.sharpenPrepHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenPrepH");
                context.sharpenPrepVPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenPrepV");
                context.sharpenMaskHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenMaskH");
                context.sharpenApplyPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spatialSharpenApply");

                context.atmoAnalysisImagePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoAnalysisImage");
                context.atmoMinHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoMinH");
                context.atmoMinVPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoMinV");
                context.atmoDarkHistogramPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDarkHistogram");
                context.atmoFindAirlightThresholdPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoFindAirlightThreshold");
                context.atmoSumAirlightPartialsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSumAirlightPartials");
                context.atmoFinalizeAirlightPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoFinalizeAirlight");
                context.atmoDehazeNormDarkPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDehazeNormDark");
                context.atmoDehazeTransmissionPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoDehazeTransmission");
                context.atmoBoxMean4HPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4H");
                context.atmoBoxMean4VCoeffPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4VCoeff");
                context.atmoBoxMean4HVecPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4HVec");
                context.atmoBoxMean4VPackDehazePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean4VPackDehaze");
                context.atmoBoxMean1HPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean1H");
                context.atmoBoxMean1VPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoBoxMean1V");
                context.atmoSelfGuidedCoeffPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSelfGuidedCoeff");
                context.atmoSelfGuidedVCoeffPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoSelfGuidedVCoeff");
                context.atmoPackClarityFieldPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"atmoPackClarityField");

                context.chromaRgbToLabPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaRgbToLab");
                context.chromaLabToRgbPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaLabToRgb");
                context.chromaEstimatePatchPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaEstimatePatch");
                context.chromaBuildProfilePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBuildProfile");
                context.chromaExtractAndBlurGuideHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaExtractAndBlurGuideH");
                context.chromaBlurGuideHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBlurGuideH");
                context.chromaBlurGuideVPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaBlurGuideV");
                context.chromaGuideProductsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideProducts");
                context.chromaGuideMeanRowsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideMeanRows");
                context.chromaGuideMeanColsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideMeanCols");
                context.chromaGuideCoefficientsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideCoefficients");
                context.chromaGuideReconstructDeltaPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGuideReconstructDelta");
                context.chromaGaussBlur2HPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGaussBlur2H");
                context.chromaGaussBlur2VSubPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaGaussBlur2VSub");
                context.chromaHighPassPowerAndSmoothLHPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaHighPassPowerAndSmoothLH");
                context.chromaApplyFineUpdatePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaApplyFineUpdate");
                context.chromaCoarseDownsampleAreaPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseDownsampleArea");
                context.chromaCoarseUpsampleAddPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseUpsampleAdd");
                context.chromaCoarseFinalizePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"chromaCoarseFinalize");
                context.spotHealCopyPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spotHealCopy");
                context.spotHealApplyPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"spotHealApply");
                context.localMasksExecutePipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"localMasksExecute");
                context.localMasksSampleAnchorsPipeline = sony2fuji::makeMetalComputePipeline(context.device, spatialLoaded, @"localMasksSampleAnchors");
                sony2fuji::commitMetalBinaryArchive(spatialLoaded);
                const bool ok = context.defringePipeline && context.dehazePipeline &&
                    context.clarityPipeline && context.textureBlurHPipeline &&
                    context.textureApplyVPipeline && context.sharpenPrepHPipeline &&
                    context.sharpenPrepVPipeline && context.sharpenMaskHPipeline &&
                    context.sharpenApplyPipeline &&
                    context.spotHealCopyPipeline && context.spotHealApplyPipeline;
                context.spatialReady.store(ok, std::memory_order_release);
                if (ok) {
                    context.loadedLibraries.fetch_or(sony2fuji::kMetalLibSpatial, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab spatial Metal compilation failed: %@", spatialError);
            }
            context.spatialAttempted.store(true, std::memory_order_release);
        }
    });
    return context.spatialReady.load(std::memory_order_acquire);
}

bool ensureMetalEffectsPipeline(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.effectsOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* options = sony2fuji::createSafeMetalCompileOptions(true);
            const std::string effectsStdSource = metalEffectsCombinedShaderSource();
            NSString* effectsSource = [NSString stringWithUTF8String:effectsStdSource.c_str()];
            NSError* error = nil;
            auto effectsLoaded = sony2fuji::loadMetalLibraryForName(
                context.device, "photo_effects", effectsSource, options, &error);
            if (effectsLoaded.library) {
                context.effectsPipeline = sony2fuji::makeMetalComputePipeline(context.device, effectsLoaded, @"photoEffects");
                sony2fuji::commitMetalBinaryArchive(effectsLoaded);
                if (context.effectsPipeline) {
                    context.loadedLibraries.fetch_or(sony2fuji::kMetalLibEffects, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab effects Metal compilation failed: %@", error);
            }
            context.effectsAttempted.store(true, std::memory_order_release);
        }
    });
    return context.effectsPipeline != nil;
}

bool ensureMetalDcpPipeline(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.dcpOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* options = sony2fuji::createSafeMetalCompileOptions(true);
            NSString* source = [NSString stringWithUTF8String:kShaderSource.c_str()];
            NSString* dcpSource = [source stringByAppendingString:[NSString stringWithUTF8String:sony2fuji::metalDcpShaderSource().c_str()]];
            NSError* error = nil;
            auto dcpLoaded = sony2fuji::loadMetalLibraryForName(
                context.device, "photo_dcp", dcpSource, options, &error);
            if (dcpLoaded.library) {
                context.baseDcpPipeline = sony2fuji::makeMetalComputePipeline(context.device, dcpLoaded, @"baseAndDcp");
                sony2fuji::commitMetalBinaryArchive(dcpLoaded);
                if (context.baseDcpPipeline) {
                    context.loadedLibraries.fetch_or(sony2fuji::kMetalLibDcp, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab DCP Metal compilation failed: %@", error);
            }
            context.dcpAttempted.store(true, std::memory_order_release);
        }
    });
    return context.baseDcpPipeline != nil;
}

bool ensureMetalFilmOpticsPipelines(MetalContext& context) {
    if (!context.device || !context.ready) return false;
    std::call_once(context.filmOpticsOnce, [&] {
        @autoreleasepool {
            MTLCompileOptions* foOptions = sony2fuji::createSafeMetalCompileOptions(true);
            const std::string foStdSource = std::string(sony2fuji::kMetalFilmOpticsKernelSource) +
                sony2fuji::kFilmOpticsSharedShaderBody + sony2fuji::kMetalFilmOpticsKernelsTail;
            NSString* foSource = [NSString stringWithUTF8String:foStdSource.c_str()];
            NSError* error = nil;
            auto foLoaded = sony2fuji::loadMetalLibraryForName(
                context.device, "photo_film_optics", foSource, foOptions, &error);
            if (foLoaded.library) {
                context.filmOpticsDownsamplePipeline = sony2fuji::makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsDownsample");
                context.filmOpticsBlurHPipeline = sony2fuji::makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsBlurH");
                context.filmOpticsBlurVPipeline = sony2fuji::makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsBlurV");
                context.filmOpticsCompositePipeline = sony2fuji::makeMetalComputePipeline(context.device, foLoaded, @"filmOpticsComposite");
                sony2fuji::commitMetalBinaryArchive(foLoaded);
                context.filmOpticsDummyBuffer = [context.device newBufferWithLength:sizeof(float) * 4u
                                                                           options:MTLResourceStorageModeShared];
                const bool ok = context.filmOpticsDownsamplePipeline && context.filmOpticsBlurHPipeline &&
                    context.filmOpticsBlurVPipeline && context.filmOpticsCompositePipeline &&
                    context.filmOpticsDummyBuffer;
                context.filmOpticsReady.store(ok, std::memory_order_release);
                if (ok) {
                    context.loadedLibraries.fetch_or(sony2fuji::kMetalLibFilmOptics, std::memory_order_release);
                }
            } else {
                NSLog(@"RawLab film optics Metal compilation failed: %@", error);
            }
            context.filmOpticsAttempted.store(true, std::memory_order_release);
        }
    });
    return context.filmOpticsReady.load(std::memory_order_acquire);
}

bool checkedCount(uint32_t width, uint32_t height, size_t* count) {
    if (!count || width == 0 || height == 0) {
        return false;
    }
    const uint64_t value = static_cast<uint64_t>(width) * height;
    if (value > std::numeric_limits<size_t>::max() || value > UINT32_MAX) {
        return false;
    }
    *count = static_cast<size_t>(value);
    return true;
}

id<MTLBuffer> makeBuffer(id<MTLDevice> device, size_t length) {
    if (length == 0 || length > std::numeric_limits<NSUInteger>::max()) {
        return nil;
    }
    return [device newBufferWithLength:length options:MTLResourceStorageModeShared];
}

bool getCachedDcp(MetalContext& context, const std::shared_ptr<const DcpLook>& look, CachedDcp& result) {
    auto& dcpState = dcpCacheState();
    std::lock_guard<std::mutex> lock(dcpState.mutex);
    if (dcpState.entry.owner == look && dcpState.entry.params && dcpState.entry.data) { result = dcpState.entry; return true; }
    const auto& stages = look->stages();
    DcpParams params{};
    for (size_t i = 0; i < 9; ++i) { params.input[i] = stages.input[i]; params.output[i] = stages.output[i]; }
    params.exposure = stages.exposure;
    std::vector<float> data;
    data.reserve((stages.calibration.entries.size() + stages.look.entries.size()) * 3 + stages.tone.size());
    auto append = [&](const sony2fuji::DcpTable& table, uint32_t* dimensions) {
        dimensions[0] = table.hues; dimensions[1] = table.saturations;
        dimensions[2] = table.values; dimensions[3] = table.encoding;
        for (const auto& entry : table.entries) { data.push_back(entry.r); data.push_back(entry.g); data.push_back(entry.b); }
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

id<MTLTexture> makeLUTTexture(id<MTLDevice> device, const LUT3D& lut) {
    const int size = lut.getSize();
    if (size < 2 || size > 256) {
        return nil;
    }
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
    if (!texture) {
        return nil;
    }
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

bool getCachedLUT(
    MetalContext& context,
    const std::shared_ptr<LUT3D>& lut,
    CachedLUT* result
) {
    if (!lut || !lut->isValid() || !result) {
        return false;
    }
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
    if (!texture) {
        return false;
    }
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

PhotoParams makeParams(
    uint32_t srcWidth,
    uint32_t srcHeight,
    uint32_t dstWidth,
    uint32_t dstHeight,
    ColorConverter::Matrix3x3 matrix,
    ColorConverter::Matrix3x3 lutMatrix,
    const sony2fuji::RenderParams& renderParams,
    const CachedLUT* cachedLUT,
    float lutStrength,
    bool includeOptionalCurves = true
) {
    PhotoParams params{};
    params.srcWidth = srcWidth;
    params.srcHeight = srcHeight;
    params.dstWidth = dstWidth;
    params.dstHeight = dstHeight;
    params.srcRows = srcHeight; params.dstRows = dstHeight;
    params.lutSize = cachedLUT ? static_cast<uint32_t>(cachedLUT->size) : 0;
    params.useLut = cachedLUT ? 1u : 0u;
    params.toneEnabled = renderParams.needsToneAdjustments();
    size_t matrixOffset = 0;
    for (const auto& row : matrix) {
        for (float value : row) {
            params.matrix[matrixOffset++] = value;
        }
    }
    matrixOffset = 0;
    for (const auto& row : lutMatrix) {
        for (float value : row) {
            params.lutMatrix[matrixOffset++] = value;
        }
    }
    params.exposureScale = std::exp2(renderParams.exposureEV) * renderParams.brightness;
    params.wbR = renderParams.relativeWB.r;
    params.wbG = renderParams.relativeWB.g;
    params.wbB = renderParams.relativeWB.b;
    params.lutStrength = lutStrength;
    params.contrast = renderParams.contrast;
    params.saturation = renderParams.saturation;
    params.highlights = renderParams.highlights;
    params.shadows = renderParams.shadows;
    params.toneCurve = renderParams.toneCurve;
    if (includeOptionalCurves) {
        const auto custom = sony2fuji::toneCurveGpuParameters(renderParams.customCurve);
        params.customCurveCount = custom.count;
        if (custom.count) {
            std::memcpy(params.curveRanges, custom.ranges, sizeof(custom.ranges));
            for (uint32_t i = 0; i < custom.count; ++i) {
                params.curveTangents[i][0] = custom.tangents[i][0];
                params.curveTangents[i][1] = custom.tangents[i][1];
            }
        }
        for (size_t ch = 0; ch < 3; ++ch) {
            const auto chParams = sony2fuji::toneCurveGpuParameters(renderParams.channelCurves[ch]);
            params.channelCurveCount[ch] = chParams.count;
            if (chParams.count) {
                std::memcpy(params.channelCurveRanges[ch], chParams.ranges, sizeof(chParams.ranges));
                for (uint32_t i = 0; i < chParams.count; ++i) {
                    params.channelCurveTangents[ch][i][0] = chParams.tangents[i][0];
                    params.channelCurveTangents[ch][i][1] = chParams.tangents[i][1];
                }
            }
        }
        params.curveApplyToLuminosity = renderParams.curveApplyToLuminosity ? 1u : 0u;
        const auto parametric = sony2fuji::toneCurveParametricGpuParameters(renderParams.parametricCurve);
        params.parametricActive = parametric.active;
        std::memcpy(params.parametricAmps, parametric.amps, sizeof(parametric.amps));
        std::memcpy(params.parametricSplits, parametric.splits, sizeof(parametric.splits));
        params.hslEnabled = renderParams.hsl.active();
        params.blackPoint = renderParams.toneControls.blackPoint;
        params.whitePoint = renderParams.toneControls.whitePoint;
        params.vibrance = renderParams.toneControls.vibrance;
        const auto grading = sony2fuji::colorGradingParameters(renderParams.colorGrading);
        for (size_t zone = 0; zone < 4; ++zone) {
            params.colorGrading[zone * 3] = grading.coefficients[zone].r;
            params.colorGrading[zone * 3 + 1] = grading.coefficients[zone].g;
            params.colorGrading[zone * 3 + 2] = grading.coefficients[zone].b;
            params.colorGradingLuminance[zone] = grading.luminance[zone];
        }
        params.colorGradingBlending = grading.blending;
        params.colorGradingBalance = grading.balance;
        std::copy(renderParams.hsl.hue.begin(), renderParams.hsl.hue.end(), params.hslHue);
        std::copy(renderParams.hsl.saturation.begin(), renderParams.hsl.saturation.end(), params.hslSaturation);
        std::copy(renderParams.hsl.lightness.begin(), renderParams.hsl.lightness.end(), params.hslLightness);
        params.basicV3 = renderParams.basicV3 ? 1u : 0u;
        const bool hasCpuField = renderParams.basicToneField && !renderParams.basicToneField->empty();
        const bool bt = renderParams.basicV3 && renderParams.basicTone.active() &&
            (hasCpuField || renderParams.computeBasicToneFieldOnGpu);
        params.basicToneActive = bt ? 1u : 0u;
        if (bt && hasCpuField) {
            params.basicFieldWidth = static_cast<uint32_t>(renderParams.basicToneField->width);
            params.basicFieldHeight = static_cast<uint32_t>(renderParams.basicToneField->height);
        } else if (bt) {
            const int diagW = renderParams.atmosphereSourceWidth > 0
                ? renderParams.atmosphereSourceWidth : static_cast<int>(srcWidth);
            const int diagH = renderParams.atmosphereSourceHeight > 0
                ? renderParams.atmosphereSourceHeight : static_cast<int>(srcHeight);
            const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
            params.basicFieldWidth = static_cast<uint32_t>(
                std::max(1, std::min(static_cast<int>(srcWidth), static_cast<int>(std::lround(diagW * scale)))));
            params.basicFieldHeight = static_cast<uint32_t>(
                std::max(1, std::min(static_cast<int>(srcHeight), static_cast<int>(std::lround(diagH * scale)))));
        } else {
            params.basicFieldWidth = 1u;
            params.basicFieldHeight = 1u;
        }
        params.fullWorkHeight = srcHeight;
        params.basicHighlights = bt ? std::clamp(renderParams.basicTone.highlights, -1.0f, 1.0f) : 0.0f;
        params.basicShadows = bt ? std::clamp(renderParams.basicTone.shadows, -1.0f, 1.0f) : 0.0f;
    } else {
        const auto grading = sony2fuji::colorGradingParameters(sony2fuji::ColorGradingOptions{});
        for (size_t zone = 0; zone < 4; ++zone) {
            params.colorGrading[zone * 3] = grading.coefficients[zone].r;
            params.colorGrading[zone * 3 + 1] = grading.coefficients[zone].g;
            params.colorGrading[zone * 3 + 2] = grading.coefficients[zone].b;
            params.colorGradingLuminance[zone] = grading.luminance[zone];
        }
        params.colorGradingBlending = grading.blending;
        params.colorGradingBalance = grading.balance;
    }
    params.displayInput = renderParams.displayInput ? 1u : 0u;
    params.sceneGamutCompress = sony2fuji::usesSceneGamutCompression(renderParams.processingVersion) ? 1u : 0u;
    params.targetGamut = static_cast<uint32_t>(sony2fuji::targetGamutFromExportColorSpace(renderParams.exportColorSpace));
    params.convertSrgbDisplayToTarget = 0u;
    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, roiRect);
    params.roiOffsetX = roiRect[0];
    params.roiOffsetY = roiRect[1];
    params.roiScaleX = roiRect[2];
    params.roiScaleY = roiRect[3];
    params.noiseReduction = renderParams.noiseReduction;
    params.sharpening = renderParams.sharpening;
    if (cachedLUT) {
        params.inputIsSRGB = cachedLUT->owner->inputTransfer() == sony2fuji::LUTTransfer::SRGB;
        params.inputIsFLog = cachedLUT->owner->inputTransfer() == sony2fuji::LUTTransfer::FLog;
        params.outputIsLog = cachedLUT->owner->outputTransfer() != sony2fuji::LUTTransfer::Display;
        params.outputIsFLog = cachedLUT->owner->outputTransfer() == sony2fuji::LUTTransfer::FLog;
        params.domainMin[0] = cachedLUT->domainMin.r;
        params.domainMin[1] = cachedLUT->domainMin.g;
        params.domainMin[2] = cachedLUT->domainMin.b;
        params.domainMax[0] = cachedLUT->domainMax.r;
        params.domainMax[1] = cachedLUT->domainMax.g;
        params.domainMax[2] = cachedLUT->domainMax.b;
    }
    return params;
}

#if TARGET_OS_IPHONE
sony2fuji::GpuMemoryBudget currentIosMetalMemoryBudget(id<MTLDevice> device) {
    sony2fuji::IosMetalMemoryInput input;
    input.procAvailableBytes = sony2fuji::iosProcessAvailableMemoryBytes();
    input.physicalMemoryBytes = static_cast<uint64_t>(NSProcessInfo.processInfo.physicalMemory);
    input.isSimulator = (TARGET_OS_SIMULATOR != 0);
    if (device && [device respondsToSelector:@selector(recommendedMaxWorkingSetSize)]) {
        input.recommendedMaxWorkingSetBytes = static_cast<uint64_t>(device.recommendedMaxWorkingSetSize);
    }
    input.maxBufferLength = device ? static_cast<uint64_t>(device.maxBufferLength) : 0u;
    input.simulatedVramBytes = sony2fuji::simulatedVramBytes();
    input.defaultBandBytes = 16u * 1024u * 1024u;
    return sony2fuji::iosMetalMemoryBudget(input);
}
#else
size_t metalBandBudget(id<MTLDevice> device) {
    const size_t maxLen = static_cast<size_t>(device.maxBufferLength);
    size_t target = 1024u * 1024u * 1024u;
    constexpr uint64_t kRecDivisor = 12u;
    // SONY2FUJI_SIMULATED_VRAM_BYTES（#909 发布门槛开关，仅测试用）同样约束 Metal 工作集，
    // 让大内存机器复现小显存设备的 T0/T2 选择（#933 G4）。
    const uint64_t rec = sony2fuji::capVramBytes(
        static_cast<uint64_t>(device.recommendedMaxWorkingSetSize), sony2fuji::simulatedVramBytes());
    if (rec > 0) {
        const size_t recShare = static_cast<size_t>(std::min<uint64_t>(rec / kRecDivisor, target));
        target = std::max<size_t>(16u * 1024u * 1024u, recShare);
    }
    return std::min<size_t>(target, maxLen);
}
#endif

id<MTLBuffer> acquireMetalBuffer(id<MTLDevice> device, __strong id<MTLBuffer>& slot, size_t bytes, size_t budget) {
    if (bytes == 0 || bytes > budget) {
        return nil;
    }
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

bool dispatchPhotoKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const PhotoParams& params,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    id<MTLTexture> lut,
    size_t count,
    const CachedDcp* dcp = nullptr,
    id<MTLBuffer> invalid = nil,
    id<MTLBuffer> extraBuffer = nil,
    const void* extraBytes = nullptr,
    size_t extraBytesLen = 0
) {
    static_assert(sizeof(PhotoParams) <= 4096, "PhotoParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) {
        return false;
    }
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) {
        return false;
    }
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    [encoder setTexture:lut atIndex:0];
    if (dcp) {
        [encoder setBuffer:dcp->params offset:0 atIndex:3];
        [encoder setBuffer:dcp->data offset:0 atIndex:4];
        [encoder setBuffer:invalid offset:0 atIndex:5];
    } else if (extraBuffer != nil) {
        [encoder setBuffer:extraBuffer offset:0 atIndex:3];
        if (extraBytes != nullptr && extraBytesLen > 0) {
            [encoder setBytes:extraBytes length:extraBytesLen atIndex:4];
        }
    } else if (extraBytes != nullptr && extraBytesLen > 0) {
        [encoder setBytes:extraBytes length:extraBytesLen atIndex:3];
    }
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool dispatchSpatialKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const sony2fuji::SpatialGpuParams& sp,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    id<MTLBuffer> auxBuffer,
    id<MTLBuffer> fieldBuffer
) {
    static_assert(sizeof(sony2fuji::SpatialGpuParams) <= 4096, "SpatialGpuParams must fit in Metal setBytes limit");
    const size_t count = size_t(sp.width) * size_t(sp.rows);
    if (!encoder || !pipeline || !source || !destination || !auxBuffer || !fieldBuffer || count == 0) {
        return false;
    }
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) {
        return false;
    }
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&sp length:sizeof(sp) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    [encoder setBuffer:auxBuffer offset:0 atIndex:3];
    [encoder setBuffer:fieldBuffer offset:0 atIndex:4];
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool dispatchEffectsKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const PhotoEffectsParams& values,
    id<MTLBuffer> source,
    id<MTLBuffer> destination,
    size_t count
) {
    static_assert(sizeof(PhotoEffectsParams) <= 4096, "PhotoEffectsParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) {
        return false;
    }
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) {
        return false;
    }
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&values length:sizeof(values) atIndex:0];
    [encoder setBuffer:source offset:0 atIndex:1];
    [encoder setBuffer:destination offset:0 atIndex:2];
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

bool dispatchFilmOpticsKernel(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const sony2fuji::FilmOpticsGpuParams& fp,
    id<MTLBuffer> source,
    size_t sourceOffset,
    id<MTLBuffer> destination,
    size_t destinationOffset,
    id<MTLBuffer> auxBuffer,
    size_t auxOffset,
    size_t count
) {
    static_assert(sizeof(sony2fuji::FilmOpticsGpuParams) <= 4096, "FilmOpticsGpuParams must fit in Metal setBytes limit");
    if (!encoder || !pipeline || !source || !destination || count == 0) {
        return false;
    }
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) {
        return false;
    }
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&fp length:sizeof(fp) atIndex:0];
    [encoder setBuffer:source offset:sourceOffset atIndex:1];
    [encoder setBuffer:destination offset:destinationOffset atIndex:2];
    if (auxBuffer != nil) {
        [encoder setBuffer:auxBuffer offset:auxOffset atIndex:3];
    }
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

template<typename P>
bool dispatch1D(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const P& params,
    std::initializer_list<id<MTLBuffer>> buffers,
    size_t threadCount
) {
    static_assert(sizeof(P) <= 4096, "Kernel params must fit in Metal setBytes limit");
    if (!encoder || !pipeline || threadCount == 0) return false;
    const NSUInteger maxThreads = pipeline.maxTotalThreadsPerThreadgroup;
    if (maxThreads == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    NSUInteger index = 1;
    for (id<MTLBuffer> buf : buffers) {
        if (!buf) return false;
        [encoder setBuffer:buf offset:0 atIndex:index++];
    }
    const NSUInteger threadgroup = std::min<NSUInteger>(256, maxThreads);
    [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(threadCount), 1, 1)
        threadsPerThreadgroup:MTLSizeMake(threadgroup, 1, 1)];
    return true;
}

template<typename P>
bool dispatchGroups(
    id<MTLComputeCommandEncoder> encoder,
    id<MTLComputePipelineState> pipeline,
    const P& params,
    std::initializer_list<id<MTLBuffer>> buffers,
    NSUInteger groupCount,
    NSUInteger threadsPerGroup
) {
    static_assert(sizeof(P) <= 4096, "Kernel params must fit in Metal setBytes limit");
    if (!encoder || !pipeline || groupCount == 0 || threadsPerGroup == 0) return false;
    [encoder setComputePipelineState:pipeline];
    [encoder setBytes:&params length:sizeof(params) atIndex:0];
    NSUInteger index = 1;
    for (id<MTLBuffer> buf : buffers) {
        if (!buf) return false;
        [encoder setBuffer:buf offset:0 atIndex:index++];
    }
    [encoder dispatchThreadgroups:MTLSizeMake(groupCount, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(threadsPerGroup, 1, 1)];
    return true;
}

inline uint64_t fnvHashAppend(uint64_t h, const void* data, size_t len) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= bytes[i];
        h *= 1099511628211ull;
    }
    return h;
}

template<typename T>
inline uint64_t fnvHashVal(uint64_t h, const T& value) noexcept {
    return fnvHashAppend(h, &value, sizeof(T));
}

struct MetalPhotoSession {
    id<MTLBuffer> sourceBuffer = nil;
    uint64_t sourceRevision = 0;
    uint32_t sourceWidth = 0;
    uint32_t sourceHeight = 0;
    const RGB* sourceHostPtr = nullptr;

    id<MTLBuffer> workA = nil;
    id<MTLBuffer> workB = nil;
    id<MTLBuffer> aux1 = nil;
    id<MTLBuffer> aux2 = nil;
    id<MTLBuffer> resizeOut = nil;
    id<MTLBuffer> geomOut = nil;
    id<MTLBuffer> uint8Out = nil;
    id<MTLBuffer> basicFieldBuf = nil;
    id<MTLBuffer> basicBaseFieldBuf = nil;
    id<MTLBuffer> basicTmpBuf = nil;
    id<MTLBuffer> basicScratchBuf = nil;
    uint64_t basicFieldGpuKey = 0;
    std::weak_ptr<const sony2fuji::BasicToneV3Field> basicFieldOwner;
    id<MTLBuffer> dehazeFieldBuf = nil;
    uint64_t dehazeGpuKey = 0;
    sony2fuji::SpatialGpuParams dehazeParamsCache{};
    id<MTLBuffer> clarityFieldBuf = nil;
    uint64_t clarityGpuKey = 0;
    sony2fuji::SpatialGpuParams clarityParamsCache{};
    id<MTLBuffer> atmoAnalysisBuf = nil;
    id<MTLBuffer> atmoDarkBuf = nil;
    id<MTLBuffer> atmoLumaBuf = nil;
    id<MTLBuffer> atmoTmp1Buf = nil;
    id<MTLBuffer> atmoTmp4ABuf = nil;
    id<MTLBuffer> atmoTmp4BBuf = nil;
    id<MTLBuffer> atmoHistBuf = nil;
    id<MTLBuffer> atmoStateBuf = nil;
    id<MTLBuffer> atmoPartialsBuf = nil;
    id<MTLBuffer> chromaLabBuf = nil;
    id<MTLBuffer> chromaAbBuf = nil;
    id<MTLBuffer> chromaDeltaBuf = nil;
    id<MTLBuffer> chromaCandBuf = nil;
    id<MTLBuffer> chromaTmp2Buf = nil;
    id<MTLBuffer> chromaTmp3Buf = nil;
    id<MTLBuffer> chromaScalarABuf = nil;
    id<MTLBuffer> chromaScalarBBuf = nil;
    id<MTLBuffer> chromaGuidedABuf = nil;
    id<MTLBuffer> chromaGuidedBBuf = nil;
    id<MTLBuffer> chromaPatchWorkBuf = nil;
    id<MTLBuffer> chromaTileNoiseBuf = nil;
    id<MTLBuffer> chromaProfileBuf = nil;
    id<MTLBuffer> dummyFieldBuf = nil;
    id<MTLBuffer> dcpInvalidBuf = nil;
    id<MTLBuffer> foGlowBuf = nil;
    id<MTLBuffer> foExcessBuf = nil;
    id<MTLBuffer> foTmpBuf = nil;
    id<MTLBuffer> foCoreBuf = nil;
    id<MTLBuffer> spotHealDescBuf = nil;
    id<MTLBuffer> spotHealAuxBuf = nil;
    uint64_t spotHealGpuKey = 0;
    id<MTLBuffer> localMaskDescBuf = nil;
    id<MTLBuffer> localMaskWork0Buf = nil;
    id<MTLBuffer> localMaskWork1Buf = nil;
    id<MTLBuffer> localMaskAuxBuf = nil;
    uint64_t localMaskDescHash = 0;
    bool localMaskDescNeedsSample = false;

    uint64_t sourceUploads = 0;
    uint64_t commandBuffers = 0;
    bool lastResident = false;
    bool lastSourceZeroCopy = false;
    bool sourceBufferIsZeroCopy = false;

    void releaseSourceCache() noexcept {
        sourceBuffer = nil;
        sourceRevision = 0;
        sourceWidth = 0;
        sourceHeight = 0;
        sourceHostPtr = nullptr;
        lastSourceZeroCopy = false;
        sourceBufferIsZeroCopy = false;
    }

    void releasePreLookResidentOverlap() noexcept {
        workA = nil;
        workB = nil;
        aux1 = nil;
        aux2 = nil;
        resizeOut = nil;
        geomOut = nil;
        uint8Out = nil;
        spotHealDescBuf = nil;
        spotHealAuxBuf = nil;
        spotHealGpuKey = 0;
        localMaskDescBuf = nil;
        localMaskWork0Buf = nil;
        localMaskWork1Buf = nil;
        localMaskAuxBuf = nil;
        localMaskDescHash = 0;
        localMaskDescNeedsSample = false;
    }

    void releaseWorkspace() noexcept {
        workA = nil;
        workB = nil;
        aux1 = nil;
        aux2 = nil;
        resizeOut = nil;
        geomOut = nil;
        uint8Out = nil;
        basicFieldBuf = nil;
        basicBaseFieldBuf = nil;
        basicTmpBuf = nil;
        basicScratchBuf = nil;
        basicFieldGpuKey = 0;
        basicFieldOwner.reset();
        dehazeFieldBuf = nil;
        dehazeGpuKey = 0;
        clarityFieldBuf = nil;
        clarityGpuKey = 0;
        atmoAnalysisBuf = nil;
        atmoDarkBuf = nil;
        atmoLumaBuf = nil;
        atmoTmp1Buf = nil;
        atmoTmp4ABuf = nil;
        atmoTmp4BBuf = nil;
        atmoHistBuf = nil;
        atmoStateBuf = nil;
        atmoPartialsBuf = nil;
        chromaLabBuf = nil;
        chromaAbBuf = nil;
        chromaDeltaBuf = nil;
        chromaCandBuf = nil;
        chromaTmp2Buf = nil;
        chromaTmp3Buf = nil;
        chromaScalarABuf = nil;
        chromaScalarBBuf = nil;
        chromaGuidedABuf = nil;
        chromaGuidedBBuf = nil;
        chromaPatchWorkBuf = nil;
        chromaTileNoiseBuf = nil;
        chromaProfileBuf = nil;
        foGlowBuf = nil;
        foExcessBuf = nil;
        foTmpBuf = nil;
        foCoreBuf = nil;
        spotHealDescBuf = nil;
        spotHealAuxBuf = nil;
        spotHealGpuKey = 0;
        localMaskDescBuf = nil;
        localMaskWork0Buf = nil;
        localMaskWork1Buf = nil;
        localMaskAuxBuf = nil;
        localMaskDescHash = 0;
        localMaskDescNeedsSample = false;
    }

    size_t sourceCacheBytes() const noexcept {
        return sourceBuffer != nil ? static_cast<size_t>(sourceBuffer.length) : 0u;
    }

    size_t workspaceBytes() const noexcept {
        auto len = [](id<MTLBuffer> b) noexcept -> size_t {
            return b != nil ? static_cast<size_t>(b.length) : 0u;
        };
        return len(workA) + len(workB) + len(aux1) + len(aux2) + len(resizeOut) + len(geomOut) + len(uint8Out) +
            len(basicFieldBuf) + len(basicBaseFieldBuf) + len(basicTmpBuf) + len(basicScratchBuf) +
            len(dehazeFieldBuf) + len(clarityFieldBuf) +
            len(atmoAnalysisBuf) + len(atmoDarkBuf) + len(atmoLumaBuf) + len(atmoTmp1Buf) +
            len(atmoTmp4ABuf) + len(atmoTmp4BBuf) + len(atmoHistBuf) + len(atmoStateBuf) + len(atmoPartialsBuf) +
            len(chromaLabBuf) + len(chromaAbBuf) + len(chromaDeltaBuf) + len(chromaCandBuf) +
            len(chromaTmp2Buf) + len(chromaTmp3Buf) + len(chromaScalarABuf) + len(chromaScalarBBuf) +
            len(chromaGuidedABuf) + len(chromaGuidedBBuf) + len(chromaPatchWorkBuf) +
            len(chromaTileNoiseBuf) + len(chromaProfileBuf) +
            len(foGlowBuf) + len(foExcessBuf) + len(foTmpBuf) + len(foCoreBuf) +
            len(spotHealDescBuf) + len(spotHealAuxBuf) +
            len(localMaskDescBuf) + len(localMaskWork0Buf) + len(localMaskWork1Buf) + len(localMaskAuxBuf);
    }
};

struct MetalGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    GeometryGpuParams params{};
};

MetalGeomCanvas buildMetalGeomCanvas(uint32_t srcW, uint32_t srcH, const sony2fuji::GeometryOptions& opt) noexcept {
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    const int rotW = (opt.quarter_turns % 2) ? static_cast<int>(srcH) : static_cast<int>(srcW);
    const int rotH = (opt.quarter_turns % 2) ? static_cast<int>(srcW) : static_cast<int>(srcH);
    const double cosine = std::cos(static_cast<double>(opt.straighten_degrees) * kRad);
    const double sine = std::sin(static_cast<double>(opt.straighten_degrees) * kRad);
    const double absSin = std::abs(sine);
    const double perspScale = 1.0 / (1.0 + 0.25 * std::abs(opt.perspective_horizontal) +
        0.25 * std::abs(opt.perspective_vertical));
    const double w = std::max(1, static_cast<int>(std::floor(rotW * perspScale)));
    const double h = std::max(1, static_cast<int>(std::floor(rotH * perspScale)));
    const double scale = std::min(w / (w * cosine + h * absSin), h / (w * absSin + h * cosine));
    const int cw = std::max(1, static_cast<int>(std::floor(w * scale)));
    const int ch = std::max(1, static_cast<int>(std::floor(h * scale)));
    const int left = static_cast<int>(std::floor(static_cast<double>(opt.crop_x) * cw));
    const int top = static_cast<int>(std::floor(static_cast<double>(opt.crop_y) * ch));
    const int right = std::min(cw, std::max(left + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_x) + opt.crop_width) * cw))));
    const int bottom = std::min(ch, std::max(top + 1,
        static_cast<int>(std::ceil(std::min(1.0, static_cast<double>(opt.crop_y) + opt.crop_height) * ch))));

    MetalGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.srcWidth = srcW;
    res.params.srcHeight = srcH;
    res.params.outWidth = res.outWidth;
    res.params.outHeight = res.outHeight;
    res.params.canvasLeft = left;
    res.params.canvasTop = top;
    res.params.canvasWidth = cw;
    res.params.canvasHeight = ch;
    res.params.rotatedWidth = rotW;
    res.params.rotatedHeight = rotH;
    res.params.quarterTurns = static_cast<uint32_t>(opt.quarter_turns);
    res.params.flipH = opt.flip_horizontal ? 1u : 0u;
    res.params.flipV = opt.flip_vertical ? 1u : 0u;
    res.params.linearExact = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.cosHi = static_cast<float>(cosine);
    res.params.cosLo = static_cast<float>(cosine - static_cast<double>(res.params.cosHi));
    res.params.sinHi = static_cast<float>(sine);
    res.params.sinLo = static_cast<float>(sine - static_cast<double>(res.params.sinHi));
    res.params.perspH = opt.perspective_horizontal;
    res.params.perspV = opt.perspective_vertical;
    return res;
}

inline void fillChromaGaussianHalfWeights(float sigma, int radius, float* outWeights) noexcept {
    double sum = 1.0;
    outWeights[0] = 1.0f;
    const double invTwoVar = 0.5 / (static_cast<double>(sigma) * static_cast<double>(sigma));
    for (int k = 1; k <= radius; ++k) {
        const float w = static_cast<float>(std::exp(-static_cast<double>(k * k) * invTwoVar));
        outWeights[k] = w;
        sum += 2.0 * static_cast<double>(w);
    }
    const float invSum = static_cast<float>(1.0 / sum);
    for (int k = 0; k <= radius; ++k) {
        outWeights[k] *= invSum;
    }
}

// 按既有局部蒙版着色器顺序编码 [layerBegin, layerEnd) 层（T0 整幅与 #933 G4 T2 分带共用）。
// current/next 乒乓交换后 current 指向结果；返回 nullptr 表示成功，否则返回失败阶段描述。
const char* encodeMetalLocalMaskLayers(
    id<MTLComputeCommandEncoder> encoder,
    const MetalContext& context,
    const sony2fuji::LocalMaskGpuPackResult& pack,
    uint32_t layerBegin,
    uint32_t layerEnd,
    uint32_t width,
    uint32_t height,
    id<MTLBuffer> descBuf,
    __strong id<MTLBuffer>& current,
    __strong id<MTLBuffer>& next,
    id<MTLBuffer> work0,
    id<MTLBuffer> work1,
    id<MTLBuffer> aux
) {
    const size_t count = static_cast<size_t>(width) * height;
    id<MTLComputePipelineState> pl = context.localMasksExecutePipeline;
    auto dispatchLm = [&](const sony2fuji::LocalMaskDispatchParams& lp,
                          id<MTLBuffer> sBuf, id<MTLBuffer> dBuf, id<MTLBuffer> aBuf) -> bool {
        if (!pl || !sBuf || !dBuf || !descBuf || count == 0) return false;
        const NSUInteger maxT = pl.maxTotalThreadsPerThreadgroup;
        if (maxT == 0) return false;
        [encoder setComputePipelineState:pl];
        [encoder setBytes:&lp length:sizeof(lp) atIndex:0];
        [encoder setBuffer:sBuf offset:0 atIndex:1];
        [encoder setBuffer:dBuf offset:0 atIndex:2];
        [encoder setBuffer:(aBuf ? aBuf : sBuf) offset:0 atIndex:3];
        [encoder setBuffer:descBuf offset:0 atIndex:4];
        const NSUInteger tg = std::min<NSUInteger>(256, maxT);
        [encoder dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(count), 1, 1)
            threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
        return true;
    };
    auto makeLm = [&](uint32_t layerIdx, sony2fuji::LocalMaskGpuPassMode mode,
                      uint32_t bKind = 0u, uint32_t bRad = 0u, float bSigma = 1.0f) {
        sony2fuji::LocalMaskDispatchParams lp{};
        lp.width = width;
        lp.height = height;
        lp.rows = height;
        lp.layerIndex = layerIdx;
        lp.passMode = static_cast<uint32_t>(mode);
        lp.blurKind = bKind;
        lp.blurRadius = bRad;
        lp.blurSigma = bSigma;
        lp.auxRows = height;
        lp.srcRows = height;
        lp.dstWidth = width;
        lp.dstHeight = height;
        lp.totalPoints = pack.totalPoints;
        return lp;
    };
    using Mode = sony2fuji::LocalMaskGpuPassMode;
    using Blur = sony2fuji::LocalMaskGpuBlurKind;
    for (uint32_t li = layerBegin; li < layerEnd; ++li) {
        const auto& meta = pack.layers[li];
        if (!meta.hasSpatialOps) {
            if (!dispatchLm(makeLm(li, Mode::NonSpatial), current, next, current)) {
                return "Failed to encode Metal local masks non-spatial pass";
            }
            std::swap(current, next);
            continue;
        }
        if (!dispatchLm(makeLm(li, Mode::PrepSrgb), current, work0, current)) {
            return "Failed to encode Metal local masks prep sRGB pass";
        }
        id<MTLBuffer> curW = work0;
        id<MTLBuffer> altW = work1;
        auto blurPair = [&](Blur kind, uint32_t rad, float sigma) -> bool {
            const auto lpH = makeLm(li, Mode::BlurH, static_cast<uint32_t>(kind), rad, sigma);
            const auto lpV = makeLm(li, Mode::BlurVApply, static_cast<uint32_t>(kind), rad, sigma);
            if (!dispatchLm(lpH, curW, aux, curW) || !dispatchLm(lpV, curW, altW, aux)) return false;
            std::swap(curW, altW);
            return true;
        };
        if (meta.hasDehaze && !blurPair(Blur::DehazeMin, meta.dehazeRadius, 1.0f)) {
            return "Failed to encode Metal local masks dehaze pass";
        }
        if (meta.hasDenoise) {
            if (!dispatchLm(makeLm(li, Mode::Denoise5x5), curW, altW, curW)) {
                return "Failed to encode Metal local masks denoise pass";
            }
            std::swap(curW, altW);
        }
        if (meta.hasClarity && !blurPair(Blur::ClarityGaussian, meta.clarityRadius, meta.claritySigma)) {
            return "Failed to encode Metal local masks clarity pass";
        }
        if (meta.hasTexture && !blurPair(Blur::TextureGaussian, meta.textureRadius, meta.textureSigma)) {
            return "Failed to encode Metal local masks texture pass";
        }
        if (meta.hasSharpening && !blurPair(Blur::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma)) {
            return "Failed to encode Metal local masks sharpening pass";
        }
        if (!dispatchLm(makeLm(li, Mode::SpatialBlend), current, next, curW)) {
            return "Failed to encode Metal local masks blend pass";
        }
        std::swap(current, next);
    }
    return nullptr;
}

bool renderPhotoMetalImpl(
    const sony2fuji::GpuSourceSpan& inputSpan,
    ColorSpace inputSpace,
    const sony2fuji::RenderParams& renderParams,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output,
    sony2fuji::GpuRenderOutcome& outcome,
    MetalPhotoSession* session = nullptr,
    uint64_t sourceRevision = 0,
    sony2fuji::GpuExecutionReport* reportOut = nullptr
) {
    outcome = {};
    if (reportOut) *reportOut = {};
    sony2fuji::GpuExecutionReport localReport{};
    sony2fuji::GpuExecutionTier executedTier = sony2fuji::GpuExecutionTier::Unsupported;
    struct MetalReportGuard {
        sony2fuji::GpuExecutionReport* out;
        sony2fuji::GpuExecutionReport& report;
        sony2fuji::GpuExecutionTier& actualTier;
        ~MetalReportGuard() {
            if (!out) return;
            report.tier = actualTier;
            if (actualTier != sony2fuji::GpuExecutionTier::PartialResident &&
                actualTier != sony2fuji::GpuExecutionTier::Banded) {
                report.bandRows = 0;
                report.haloRows = 0;
            }
            *out = report;
        }
    } reportGuard{reportOut, localReport, executedTier};
    if (session) {
        session->lastResident = false;
        session->lastSourceZeroCopy = false;
    }
    auto failWith = [&](sony2fuji::GpuFailureKind failure, sony2fuji::GpuBackendFault fault, const char* message) {
        outcome = {failure, fault, message};
        return false;
    };
    if (!inputSpan.valid() || targetWidth == 0 || targetHeight == 0 ||
        !renderParams.validForGpu()) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters invalid for Metal");
    }
    size_t inputCount = 0;
    size_t targetCount = 0;
    if (!checkedCount(static_cast<uint32_t>(inputSpan.width), static_cast<uint32_t>(inputSpan.height), &inputCount) ||
        !checkedCount(targetWidth, targetHeight, &targetCount)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Image pixel count exceeds Metal 32-bit limit");
    }

    MetalContext& context = metalContext();
    if (!context.device) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::NoAdapter,
            "No Metal GPU device available");
    }
    if (!context.ready) {
        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::DeviceError,
            "Metal shader or pipeline initialization failed");
    }
    if (renderParams.effects.active() && !ensureMetalEffectsPipeline(context)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Metal photo effects pipeline unavailable");
    }
    if (renderParams.filmOptics.active() && !ensureMetalFilmOpticsPipelines(context)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Metal film optics pipeline unavailable");
    }
    const bool needsSpatial = renderParams.spotHeal.active() ||
        renderParams.localMasks.active() ||
        renderParams.defringe.active() ||
        renderParams.atmosphere.active() ||
        (renderParams.sharpening > 0.0f && renderParams.sharpenV2.luminanceV2) ||
        renderParams.chromaDenoise != 0;
    if (needsSpatial && !ensureMetalSpatialPipelines(context)) {
        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::DeviceError,
            "Metal spatial shader or pipeline initialization failed");
    }

    const bool analogActive = renderParams.analog.active();
    if (analogActive && !sony2fuji::analogSupportsMetalGpu()) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "RawLab Analog Metal GPU backend is unavailable");
    }
    const bool suppressBaseLook = renderParams.analog.filmEnabled;
    const float lutStrength = std::max(0.0f, std::min(2.0f, renderParams.lutStrength));
    const bool useLUT = !suppressBaseLook && renderParams.lut && lutStrength > 0.0f;
    if (useLUT && renderParams.lut->requiresCPU()) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "LUT requires CPU evaluation");
    }
    const bool useDcp = !suppressBaseLook && renderParams.dcp && lutStrength > 0.0f;
    if (useDcp && useLUT) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in Metal pass");
    }
    if (useDcp && !ensureMetalDcpPipeline(context)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Metal DCP look pipeline unavailable");
    }
#if TARGET_OS_IPHONE
    const sony2fuji::GpuMemoryBudget iosBudget = currentIosMetalMemoryBudget(context.device);
    const size_t budget = static_cast<size_t>(std::min<uint64_t>(iosBudget.legacyResidentBufferBytes, SIZE_MAX));
    const size_t smallBufferBudget = static_cast<size_t>(std::min<uint64_t>(iosBudget.maxBufferBytes, SIZE_MAX));
    const uint32_t preInputW = static_cast<uint32_t>(inputSpan.width);
    const uint32_t preInputH = static_cast<uint32_t>(inputSpan.height);
    const bool preEarlyResize = renderParams.intent == sony2fuji::RenderIntent::Preview &&
        renderParams.sharpening <= 0.0f && renderParams.noiseReduction <= 0.0f &&
        !renderParams.effects.active() && renderParams.chromaDenoise == 0 &&
        !renderParams.atmosphere.active() && !renderParams.defringe.active() &&
        !renderParams.filmOptics.active() && !renderParams.preserveSourceResolution &&
        !renderParams.roiMap.active() && !renderParams.applyGeometryOnGpu &&
        (targetWidth != preInputW || targetHeight != preInputH);
    const uint32_t preWorkW = preEarlyResize ? targetWidth : preInputW;
    const uint32_t preWorkH = preEarlyResize ? targetHeight : preInputH;
    uint32_t preGeomW = preWorkW;
    uint32_t preGeomH = preWorkH;
    if (renderParams.applyGeometryOnGpu && renderParams.geometry.active()) {
        const MetalGeomCanvas preMc = buildMetalGeomCanvas(preWorkW, preWorkH, renderParams.geometry);
        preGeomW = preMc.outWidth;
        preGeomH = preMc.outHeight;
    }
    const sony2fuji::GpuStageSet iosStages = sony2fuji::photoGpuStages(
        renderParams, preGeomW != targetWidth || preGeomH != targetHeight);
    const sony2fuji::GpuPlanSize iosPlanSize{
        preInputW, preInputH,
        preWorkW, preWorkH,
        preGeomW, preGeomH,
        targetWidth, targetHeight,
        static_cast<uint32_t>(renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : 0),
        static_cast<uint32_t>(renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : 0)
    };
    const sony2fuji::GpuExecutionPlan iosPlan = sony2fuji::planGpuExecution(iosStages, iosPlanSize, iosBudget);
    localReport.planned = true;
    localReport.plannedTier = iosPlan.tier;
    localReport.retries = 0;
    localReport.workWidth = iosPlan.workWidth;
    localReport.workHeight = iosPlan.workHeight;
    localReport.plannedPeakBytes = iosPlan.plannedPeakBytes;
    localReport.budgetBytes = iosBudget.residentBudgetBytes;
    // 在任何 Metal 缓冲/纹理/DCP/LUT 分配之前先行准入，避免 os_proc_available_memory()==0 时误报 DeviceError。
    if (iosBudget.residentBudgetBytes == 0u || iosBudget.bandBudgetBytes == 0u ||
        iosPlan.tier == sony2fuji::GpuExecutionTier::Unsupported) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Image exceeds iOS Metal memory budget");
    }
#else
    const size_t budget = metalBandBudget(context.device);
    const size_t smallBufferBudget = budget;
#endif
    CachedDcp cachedDcp;
    id<MTLBuffer> invalid = nil;
    if (useDcp) {
        if (!getCachedDcp(context, renderParams.dcp, cachedDcp)) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to upload DCP look buffers to Metal");
        }
        invalid = session ? acquireMetalBuffer(context.device, session->dcpInvalidBuf, sizeof(uint32_t), smallBufferBudget)
                          : makeBuffer(context.device, sizeof(uint32_t));
        if (!invalid) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to allocate Metal DCP validation buffer");
        }
        *static_cast<uint32_t*>(invalid.contents) = 0;
    }
    CachedLUT cachedLUT;
    if (useLUT && !getCachedLUT(context, renderParams.lut, &cachedLUT)) {
        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::DeviceError,
            "Failed to upload 3D LUT texture to Metal");
    }

    ColorConverter::Matrix3x3 toSRGB;
    ColorConverter::Matrix3x3 toFGamut;
    try {
        if (renderParams.hasCustomToSrgb) {
            toSRGB = renderParams.customToSrgb;
        } else if (inputSpace == ColorSpace::sRGB) {
            toSRGB = ColorConverter::Matrix3x3{{
                {1.0f, 0.0f, 0.0f},
                {0.0f, 1.0f, 0.0f},
                {0.0f, 0.0f, 1.0f}
            }};
        } else {
            toSRGB = ColorConverter::getConversionMatrix(inputSpace, ColorSpace::sRGB);
        }
        if (useLUT && renderParams.lut->inputTransfer() == sony2fuji::LUTTransfer::SRGB) {
            toFGamut = ColorConverter::Matrix3x3{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        } else {
            toFGamut = sony2fuji::photoLUTInputMatrix(useLUT ? renderParams.lut->inputTransfer() : sony2fuji::LUTTransfer::FLog2);
        }
    } catch (const std::exception& error) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            error.what());
    }

    id<MTLBuffer> basicFieldBuffer = nil;
    bool buildBasicFieldOnGpu = false;
    uint32_t gpuBasicFieldW = 1u;
    uint32_t gpuBasicFieldH = 1u;
    if (renderParams.basicV3 && renderParams.basicTone.active()) {
        if (!renderParams.computeBasicToneFieldOnGpu && renderParams.basicToneField && !renderParams.basicToneField->empty()) {
            const size_t fieldCount = renderParams.basicToneField->slope.size();
            const size_t fieldBytes = fieldCount * 2 * sizeof(float);
            if (session && session->basicFieldBuf != nil &&
                session->basicFieldBuf.length >= fieldBytes &&
                session->basicFieldOwner.lock() == renderParams.basicToneField) {
                basicFieldBuffer = session->basicFieldBuf;
            } else {
                basicFieldBuffer = session
                    ? acquireMetalBuffer(context.device, session->basicFieldBuf, fieldBytes, smallBufferBudget)
                    : makeBuffer(context.device, fieldBytes);
                if (!basicFieldBuffer) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal BasicToneV3 field buffer");
                }
                auto* dstField = static_cast<float*>(basicFieldBuffer.contents);
                for (size_t i = 0; i < fieldCount; ++i) {
                    dstField[i * 2] = renderParams.basicToneField->slope[i];
                    dstField[i * 2 + 1] = renderParams.basicToneField->intercept[i];
                }
                if (session) session->basicFieldOwner = renderParams.basicToneField;
            }
        } else {
            buildBasicFieldOnGpu = true;
            const int diagW = renderParams.atmosphereSourceWidth > 0
                ? renderParams.atmosphereSourceWidth : inputSpan.width;
            const int diagH = renderParams.atmosphereSourceHeight > 0
                ? renderParams.atmosphereSourceHeight : inputSpan.height;
            const double scale = std::min(1.0, 768.0 / std::max(1, std::max(diagW, diagH)));
            gpuBasicFieldW = static_cast<uint32_t>(
                std::max(1, std::min(inputSpan.width, static_cast<int>(std::lround(diagW * scale)))));
            gpuBasicFieldH = static_cast<uint32_t>(
                std::max(1, std::min(inputSpan.height, static_cast<int>(std::lround(diagH * scale)))));
        }
    } else {
        basicFieldBuffer = session
            ? acquireMetalBuffer(context.device, session->basicFieldBuf, 2 * sizeof(float), smallBufferBudget)
            : makeBuffer(context.device, 2 * sizeof(float));
        if (!basicFieldBuffer) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to allocate Metal BasicToneV3 dummy field buffer");
        }
        if (session) session->basicFieldOwner.reset();
        std::memset(basicFieldBuffer.contents, 0, 2 * sizeof(float));
    }

    static_assert(sizeof(sony2fuji::ColorScienceGpuParams) <= 4096,
                  "ColorScienceGpuParams must fit in Metal setBytes limit");
    const sony2fuji::ColorScienceGpuParams csValues = sony2fuji::colorScienceGpuParameters(renderParams);

    const bool spotHealActive = renderParams.spotHeal.active();
    const bool hasPreLookLinearStages = renderParams.hasPreLookLinearStages();
    const bool defringeActive = renderParams.defringe.active();
    const bool dehazeActive = renderParams.atmosphere.dehaze != 0.0f;
    const bool clarityActive = renderParams.atmosphere.clarity != 0.0f;
    const bool textureActive = renderParams.atmosphere.texture != 0.0f;
    const bool sharpenV2Active = renderParams.sharpening > 0.0f && renderParams.sharpenV2.luminanceV2;
    const bool filmOpticsActive = renderParams.filmOptics.active();

    const uint32_t inputWidth = static_cast<uint32_t>(inputSpan.width);
    const uint32_t inputHeight = static_cast<uint32_t>(inputSpan.height);
    const bool earlyResize = renderParams.intent == sony2fuji::RenderIntent::Preview &&
        renderParams.sharpening <= 0.0f && renderParams.noiseReduction <= 0.0f &&
        !renderParams.effects.active() && renderParams.chromaDenoise == 0 &&
        !renderParams.atmosphere.active() && !defringeActive && !filmOpticsActive &&
        !renderParams.preserveSourceResolution && !renderParams.roiMap.active() &&
        !renderParams.applyGeometryOnGpu &&
        (targetWidth != inputWidth || targetHeight != inputHeight);
    const uint32_t processingWidth = earlyResize ? targetWidth : inputWidth;
    const uint32_t processingHeight = earlyResize ? targetHeight : inputHeight;
    size_t processingCount = 0;
    if (!checkedCount(processingWidth, processingHeight, &processingCount)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Processing pixel count exceeds Metal 32-bit limit");
    }

    const auto [texDiagW, texDiagH] = sony2fuji::resolveTextureSourceSize(
        static_cast<int>(processingWidth), static_cast<int>(processingHeight), renderParams.roiMap);
    const float texSigma = textureActive
        ? sony2fuji::textureBlurSigma(texDiagW, texDiagH)
        : 1.0f;
    const uint32_t texRadius = textureActive
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * texSigma)), 2, 12))
        : 0u;
    const float sharpSigma = std::clamp(renderParams.sharpenV2.radius, 0.5f, 3.0f);
    const uint32_t sharpRadius = sharpenV2Active
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * sharpSigma)), 1, 9))
        : 0u;
    const uint32_t sharpMaskRadius = (sharpenV2Active && renderParams.sharpenV2.masking > 0.0f)
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * sharpSigma)), 1, 5))
        : 0u;

    id<MTLBuffer> dummyFieldBuffer = acquireFloatBuffer(
        context.device, session ? &session->dummyFieldBuf : nullptr, std::vector<float>{0.0f}, smallBufferBudget);
    if (!dummyFieldBuffer) {
        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::DeviceError,
            "Failed to allocate Metal spatial dummy buffer");
    }
    id<MTLBuffer> dehazeFieldBuffer = dummyFieldBuffer;
    sony2fuji::SpatialGpuParams dehazeParamsTemplate{};
    id<MTLBuffer> clarityFieldBuffer = dummyFieldBuffer;
    sony2fuji::SpatialGpuParams clarityParamsTemplate{};

    const int diagSrcW = renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : static_cast<int>(processingWidth);
    const int diagSrcH = renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : static_cast<int>(processingHeight);
    const bool hasPreDehaze = dehazeActive && renderParams.precomputedDehaze && !renderParams.precomputedDehaze->slope.empty();
    const bool hasPreClarity = clarityActive && renderParams.precomputedClarity && !renderParams.precomputedClarity->empty();
    const bool hasPreFilmOptics = filmOpticsActive && renderParams.precomputedFilmOptics && !renderParams.precomputedFilmOptics->empty();
    const bool needDehazeAnalysis = dehazeActive && !hasPreDehaze;
    const bool needClarityAnalysis = clarityActive && !hasPreClarity;
    const bool needFilmOpticsBuild = filmOpticsActive && !hasPreFilmOptics;

    auto uploadPrecomputedFilmOpticsGlow = [&](const sony2fuji::FilmOpticsField& field,
                                               const sony2fuji::FilmOpticsOptions& opt,
                                               __strong id<MTLBuffer>& outGlow,
                                               sony2fuji::FilmOpticsGpuParams& outComp) -> bool {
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
        if (totalBytes > smallBufferBudget) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Precomputed Metal film optics glow buffer exceeds limit");
        }
        outGlow = session ? acquireMetalBuffer(context.device, session->foGlowBuf, totalBytes, smallBufferBudget)
                          : makeBuffer(context.device, totalBytes);
        if (!outGlow) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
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
        outComp.halationAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.halationAmount);
        outComp.halationHueNorm = sony2fuji::filmOpticsHueNorm(opt.halationHue);
        outComp.bloomAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.bloomAmount);
        return true;
    };

    if (hasPreDehaze) {
        std::vector<float> dehazeData;
        sony2fuji::packDehazeAnalysisBuffer(*renderParams.precomputedDehaze, dehazeData, dehazeParamsTemplate);
        dehazeFieldBuffer = acquireFloatBuffer(
            context.device, session ? &session->dehazeFieldBuf : nullptr, dehazeData, smallBufferBudget);
        if (!dehazeFieldBuffer) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to upload Metal precomputed dehaze field buffer");
        }
    }
    if (hasPreClarity) {
        std::vector<float> clarityData;
        sony2fuji::packClarityFieldBuffer(*renderParams.precomputedClarity, clarityData, clarityParamsTemplate);
        clarityFieldBuffer = acquireFloatBuffer(
            context.device, session ? &session->clarityFieldBuf : nullptr, clarityData, smallBufferBudget);
        if (!clarityFieldBuffer) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to upload Metal precomputed clarity field buffer");
        }
    }
    id<MTLBuffer> preFilmOpticsGlow = nil;
    sony2fuji::FilmOpticsGpuParams preFilmOpticsComp{};
    if (hasPreFilmOptics) {
        if (!uploadPrecomputedFilmOpticsGlow(*renderParams.precomputedFilmOptics, renderParams.filmOptics,
                preFilmOpticsGlow, preFilmOpticsComp)) {
            return false;
        }
    }

    const size_t inputBytes = inputCount * sizeof(RGB);
    const bool doGeom = renderParams.applyGeometryOnGpu && renderParams.geometry.active();
    uint32_t geomW = processingWidth;
    uint32_t geomH = processingHeight;
    GeometryGpuParams geomParams{};
    if (doGeom) {
        const MetalGeomCanvas mc = buildMetalGeomCanvas(processingWidth, processingHeight, renderParams.geometry);
        geomW = mc.outWidth;
        geomH = mc.outHeight;
        geomParams = mc.params;
    }
    size_t geomCount = 0;
    if (!checkedCount(geomW, geomH, &geomCount)) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Geometry pixel count exceeds Metal 32-bit limit");
    }
    const size_t workBytes = processingCount * sizeof(RGB);
    const size_t geomBytes = geomCount * sizeof(RGB);
    const size_t dstBytes = targetCount * sizeof(RGB);
    const uint32_t directChannels = (renderParams.outputFormat == sony2fuji::RenderOutputFormat::RGBA8) ? 4u : 3u;
    const size_t directUint8Bytes = renderParams.directOutBuffer != nullptr
        ? targetCount * static_cast<size_t>(directChannels) : 0u;
    id<MTLTexture> surfaceTexture = nil;
    if (renderParams.gpuSurface != nullptr) {
        const auto* gs = renderParams.gpuSurface;
        if (gs->kind != sony2fuji::GpuSurfaceKind::MetalIOSurface || !gs->nativeHandle) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Target GPU surface kind is not supported by Metal");
        }
        if (gs->width != targetWidth || gs->height != targetHeight) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Target GPU surface dimensions do not match render target size");
        }
        MTLPixelFormat mtlFormat = MTLPixelFormatInvalid;
        if (gs->pixelFormat == 3u) {
            mtlFormat = MTLPixelFormatBGRA8Unorm;
        } else if (gs->pixelFormat == 1u) {
            mtlFormat = MTLPixelFormatRGBA8Unorm;
        } else {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Target GPU surface pixel format is not supported by Metal");
        }
        IOSurfaceRef ioSurface = static_cast<IOSurfaceRef>(gs->nativeHandle);
        const size_t surfW = IOSurfaceGetWidth(ioSurface);
        const size_t surfH = IOSurfaceGetHeight(ioSurface);
        const size_t surfBpe = IOSurfaceGetBytesPerElement(ioSurface);
        const size_t surfRow = IOSurfaceGetBytesPerRow(ioSurface);
        if (surfW < targetWidth || surfH < targetHeight || surfBpe != 4u ||
            surfRow < static_cast<size_t>(targetWidth) * 4u) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "IOSurface dimensions or stride are incompatible with render target");
        }
        // 超限描述符会让 Metal 断言终止进程；报告不支持后调用方改走 CPU 缓冲区路径。
        if (!sony2fuji::gpu::metalTex2DFits(context.device, targetWidth, targetHeight)) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Target GPU surface exceeds the Metal 2D texture size limit");
        }
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:mtlFormat
                                                                                      width:targetWidth
                                                                                     height:targetHeight
                                                                                  mipmapped:NO];
        desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        surfaceTexture = [context.device newTextureWithDescriptor:desc iosurface:ioSurface plane:0];
        if (!surfaceTexture) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to bind Metal texture to IOSurface");
        }
    }
    auto mapAnalogGpuError = [&](sony2fuji::RenderStatus st, const char* stageName) -> bool {
        if (st == sony2fuji::RenderStatus::Ok) return true;
        if (st == sony2fuji::RenderStatus::Cancelled) {
            return failWith(sony2fuji::GpuFailureKind::Cancelled,
                sony2fuji::GpuBackendFault::None, "Cancelled");
        }
        if (st == sony2fuji::RenderStatus::LicenseRequired) {
            return failWith(sony2fuji::GpuFailureKind::LicenseRequired,
                sony2fuji::GpuBackendFault::None, "RawLab Analog license required");
        }
        if (st == sony2fuji::RenderStatus::OutOfMemory) {
            return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                sony2fuji::GpuBackendFault::DeviceError, stageName);
        }
        if (st == sony2fuji::RenderStatus::Unsupported) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability, stageName);
        }
        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
            sony2fuji::GpuBackendFault::FilterError, stageName);
    };
#if TARGET_OS_IPHONE
    const size_t analogCap = 192u * 1024 * 1024;
    const size_t analogBudget = std::min<size_t>({
        analogCap,
        static_cast<size_t>(context.device.maxBufferLength),
        static_cast<size_t>(std::min<uint64_t>(iosBudget.residentBudgetBytes / 3u, SIZE_MAX))
    });
#else
    const size_t analogCap = 512u * 1024 * 1024;
    const size_t analogBudget = std::min<size_t>(analogCap, context.device.maxBufferLength);
#endif
    if (analogActive && workBytes > analogBudget) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "Image exceeds Metal RawLab Analog buffer budget");
    }
    const uint32_t analogPurpose = (renderParams.intent == sony2fuji::RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

#if TARGET_OS_IPHONE
    const bool fullResident = iosPlan.tier == sony2fuji::GpuExecutionTier::Resident &&
        inputBytes <= budget && workBytes <= budget &&
        geomBytes <= budget && dstBytes <= budget && directUint8Bytes <= budget;
    if (!fullResident) {
        localReport.bandRows = iosPlan.bandRows;
        localReport.haloRows = iosPlan.haloRows;
    }
#else
    const bool fullResident = inputBytes <= budget && workBytes <= budget &&
        geomBytes <= budget && dstBytes <= budget && directUint8Bytes <= budget;
    localReport.planned = true;
    localReport.plannedTier = fullResident
        ? sony2fuji::GpuExecutionTier::Resident
        : sony2fuji::GpuExecutionTier::Banded;
    localReport.retries = 0;
    localReport.workWidth = processingWidth;
    localReport.workHeight = processingHeight;
    localReport.plannedPeakBytes = fullResident
        ? static_cast<uint64_t>(workBytes) * 2u
        : static_cast<uint64_t>(budget);
    localReport.budgetBytes = static_cast<uint64_t>(budget);
#endif
    // 非常驻时前段线性阶段（污点修复、局部蒙版）走 T2 主机分带（#933 G4，见 runPreLookBanded）。
    if (!fullResident && surfaceTexture != nil) {
        return failWith(sony2fuji::GpuFailureKind::Unsupported,
            sony2fuji::GpuBackendFault::UnsupportedCapability,
            "GPU surface output exceeds Metal single-buffer budget");
    }

    if (fullResident) {
        sony2fuji::checkProcessingCancellation();
        id<MTLBuffer> srcBuf = nil;
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
        // MTLSimDevice proxies newBufferWithBytesNoCopy: via _xpc_shmem_create_with_prot,
        // which traps (_xpc_api_misuse) on posix_memalign/malloc-backed pages on iOS Simulator.
        const bool canZeroCopy = false;
#else
        const uintptr_t srcAddr = reinterpret_cast<uintptr_t>(inputSpan.pixels);
        const size_t ps = inputSpan.pageSize > 0 ? inputSpan.pageSize : sony2fuji::hostPageSizeBytes();
        const bool canZeroCopy = inputSpan.owner != nullptr && ps > 0 && (srcAddr % ps) == 0 &&
            inputSpan.alignedBytes >= inputBytes && (inputSpan.alignedBytes % ps) == 0 &&
            inputSpan.alignedBytes <= budget;
#endif
        if (session && sourceRevision != 0 && session->sourceBuffer != nil &&
            session->sourceRevision == sourceRevision &&
            session->sourceWidth == inputWidth && session->sourceHeight == inputHeight &&
            session->sourceBuffer.length >= inputBytes &&
            (!canZeroCopy || session->sourceHostPtr == inputSpan.pixels)) {
            srcBuf = session->sourceBuffer;
        } else {
            bool usedZeroCopy = false;
            if (canZeroCopy) {
                auto* ownerCopy = new std::shared_ptr<const void>(inputSpan.owner);
                srcBuf = [context.device newBufferWithBytesNoCopy:const_cast<RGB*>(inputSpan.pixels)
                                                          length:inputSpan.alignedBytes
                                                         options:MTLResourceStorageModeShared
                                                     deallocator:^(void*, NSUInteger) { delete ownerCopy; }];
                if (srcBuf) {
                    usedZeroCopy = true;
                } else {
                    delete ownerCopy;
                }
            }
            if (!srcBuf) {
                if (session) {
                    session->sourceRevision = 0;
                    if (session->sourceBufferIsZeroCopy) {
                        session->sourceBuffer = nil;
                        session->sourceHostPtr = nullptr;
                        session->sourceBufferIsZeroCopy = false;
                    }
                    srcBuf = acquireMetalBuffer(context.device, session->sourceBuffer, inputBytes, budget);
                } else {
                    srcBuf = makeBuffer(context.device, inputBytes);
                }
                if (!srcBuf) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal resident source buffer");
                }
                std::memcpy(srcBuf.contents, inputSpan.pixels, inputBytes);
            }
            if (session) {
                session->sourceBuffer = srcBuf;
                session->lastSourceZeroCopy = usedZeroCopy;
                session->sourceBufferIsZeroCopy = usedZeroCopy;
                session->sourceHostPtr = usedZeroCopy ? inputSpan.pixels : nullptr;
                ++session->sourceUploads;
                if (sourceRevision != 0) {
                    session->sourceRevision = sourceRevision;
                    session->sourceWidth = inputWidth;
                    session->sourceHeight = inputHeight;
                } else {
                    session->sourceRevision = 0;
                    session->sourceWidth = 0;
                    session->sourceHeight = 0;
                }
            }
        }

        const bool needAux1 = textureActive || sharpenV2Active;
        const bool needAux2 = sharpenV2Active;
        id<MTLBuffer> workA = session ? acquireMetalBuffer(context.device, session->workA, workBytes, budget)
                                      : makeBuffer(context.device, workBytes);
        id<MTLBuffer> workB = session ? acquireMetalBuffer(context.device, session->workB, workBytes, budget)
                                      : makeBuffer(context.device, workBytes);
        id<MTLBuffer> aux1 = needAux1
            ? (session ? acquireMetalBuffer(context.device, session->aux1, workBytes, budget)
                       : makeBuffer(context.device, workBytes))
            : nil;
        id<MTLBuffer> aux2 = needAux2
            ? (session ? acquireMetalBuffer(context.device, session->aux2, workBytes, budget)
                       : makeBuffer(context.device, workBytes))
            : nil;
        if (!workA || !workB || (needAux1 && !aux1) || (needAux2 && !aux2)) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to allocate Metal resident working buffers");
        }

        id<MTLCommandBuffer> activeCmd = nil;
        id<MTLComputeCommandEncoder> activeEnc = nil;
        auto abortEncoder = [&]() {
            if (activeEnc) {
                [activeEnc endEncoding];
                activeEnc = nil;
            }
            activeCmd = nil;
        };
        struct EncoderGuard {
            decltype(abortEncoder)& fn;
            ~EncoderGuard() { fn(); }
        } encoderGuard{abortEncoder};

        auto ensureEncoder = [&]() -> bool {
            if (activeEnc) return true;
            sony2fuji::checkProcessingCancellation();
            activeCmd = [context.queue commandBuffer];
            if (!activeCmd) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to create Metal command buffer");
            }
            activeEnc = [activeCmd computeCommandEncoder];
            if (!activeEnc) {
                activeCmd = nil;
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to create Metal compute encoder");
            }
            return true;
        };
        auto flushCommand = [&](bool checkDcp) -> bool {
            if (!activeCmd) return true;
            if (activeEnc) {
                [activeEnc endEncoding];
                activeEnc = nil;
            }
            id<MTLCommandBuffer> cmd = activeCmd;
            activeCmd = nil;
            [cmd commit];
            [cmd waitUntilCompleted];
            if (session) ++session->commandBuffers;
            if (cmd.status != MTLCommandBufferStatusCompleted ||
                (checkDcp && useDcp && *static_cast<const uint32_t*>(invalid.contents) != 0)) {
                const char* detail = cmd.error ? cmd.error.localizedDescription.UTF8String : nullptr;
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    detail && *detail ? detail : "Metal command buffer execution failed");
            }
            return true;
        };

        if (!ensureEncoder()) return false;
        uint64_t sourceFingerprint = sourceRevision;
        if (sourceFingerprint == 0 && (buildBasicFieldOnGpu || dehazeActive || clarityActive)) {
            sourceFingerprint = 14695981039346656037ull;
            sourceFingerprint = fnvHashVal(sourceFingerprint, inputWidth);
            sourceFingerprint = fnvHashVal(sourceFingerprint, inputHeight);
            const size_t step = inputCount <= 65536u ? 1u : std::max<size_t>(1u, inputCount / 4096u);
            for (size_t i = 0; i < inputCount; i += step) {
                sourceFingerprint = fnvHashVal(sourceFingerprint, inputSpan.pixels[i]);
            }
            if (inputCount > 0) {
                sourceFingerprint = fnvHashVal(sourceFingerprint, inputSpan.pixels[inputCount - 1u]);
            }
            if (sourceFingerprint == 0) sourceFingerprint = 1u;
        }
        auto runGpuBuildBasicField = [&](id<MTLBuffer> fieldSrcBuf,
                                         uint32_t fieldSrcW,
                                         uint32_t fieldSrcH,
                                         const ColorConverter::Matrix3x3& mat,
                                         const RGB& unitWbArg,
                                         float scalarExpArg,
                                         bool allowCache) -> bool {
            const uint32_t fieldW = std::min(fieldSrcW, gpuBasicFieldW);
            const uint32_t fieldH = std::min(fieldSrcH, gpuBasicFieldH);
            const size_t bfCount = static_cast<size_t>(fieldW) * static_cast<size_t>(fieldH);
            const size_t bfBytes = bfCount * 2u * sizeof(float);
            id<MTLBuffer> baseFieldBuf = session
                ? acquireMetalBuffer(context.device, session->basicBaseFieldBuf, bfBytes, budget)
                : makeBuffer(context.device, bfBytes);
            basicFieldBuffer = session
                ? acquireMetalBuffer(context.device, session->basicFieldBuf, bfBytes, budget)
                : makeBuffer(context.device, bfBytes);
            if (!baseFieldBuf || !basicFieldBuffer) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal GPU BasicToneV3 buffers");
            }
            uint64_t bfKey = 0;
            if (allowCache && session && sourceFingerprint != 0 && !spotHealActive && !renderParams.basicToneGpuAfterCalibration) {
                bfKey = 14695981039346656037ull;
                bfKey = fnvHashVal(bfKey, sourceFingerprint);
                bfKey = fnvHashVal(bfKey, fieldSrcW);
                bfKey = fnvHashVal(bfKey, fieldSrcH);
                bfKey = fnvHashVal(bfKey, fieldW);
                bfKey = fnvHashVal(bfKey, fieldH);
                bfKey = fnvHashVal(bfKey, mat);
                bfKey = fnvHashVal(bfKey, unitWbArg);
                bfKey = fnvHashVal(bfKey, sony2fuji::fnvHashSpotHeal(renderParams.spotHeal));
            }
            const bool bfCacheHit = allowCache && session && bfKey != 0 &&
                session->basicFieldGpuKey == bfKey && session->basicBaseFieldBuf != nil &&
                session->basicBaseFieldBuf.length >= bfBytes;
            const uint32_t bfRadius = static_cast<uint32_t>(
                std::max(1, static_cast<int>(std::lround(std::max(fieldW, fieldH) * 0.025))));
            BasicFieldGenGpuParams bfp{};
            bfp.srcWidth = fieldSrcW;
            bfp.srcHeight = fieldSrcH;
            bfp.fieldWidth = fieldW;
            bfp.fieldHeight = fieldH;
            bfp.radius = bfRadius;
            bfp.log2Exposure = std::log2(std::max(scalarExpArg, 1e-7f));
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    bfp.matrix[r * 3 + c] = mat[r][c];
                }
            }
            bfp.wbR = unitWbArg.r;
            bfp.wbG = unitWbArg.g;
            bfp.wbB = unitWbArg.b;
            if (!bfCacheHit) {
                id<MTLBuffer> tmpBuf = session
                    ? acquireMetalBuffer(context.device, session->basicTmpBuf, bfBytes, budget)
                    : makeBuffer(context.device, bfBytes);
                id<MTLBuffer> scratchBuf = session
                    ? acquireMetalBuffer(context.device, session->basicScratchBuf, bfBytes, budget)
                    : makeBuffer(context.device, bfBytes);
                if (!tmpBuf || !scratchBuf) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal BasicToneV3 scratch buffers");
                }
                if (!dispatch1D(activeEnc, context.basicFieldGuidePipeline, bfp, {fieldSrcBuf, tmpBuf}, bfCount) ||
                    !dispatch1D(activeEnc, context.boxMean2HPipeline, bfp, {tmpBuf, scratchBuf}, bfCount) ||
                    !dispatch1D(activeEnc, context.boxMean2VToSlopeInterceptPipeline, bfp, {scratchBuf, tmpBuf}, bfCount) ||
                    !dispatch1D(activeEnc, context.boxMean2HPipeline, bfp, {tmpBuf, scratchBuf}, bfCount) ||
                    !dispatch1D(activeEnc, context.boxMean2VOutPipeline, bfp, {scratchBuf, baseFieldBuf}, bfCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal GPU BasicToneV3 field synthesis");
                }
                if (session) {
                    session->basicFieldGpuKey = allowCache ? bfKey : 0u;
                    session->basicFieldOwner.reset();
                }
                if (renderParams.basicToneFieldBuildCounter) {
                    ++(*renderParams.basicToneFieldBuildCounter);
                }
            }
            if (std::abs(bfp.log2Exposure) > 1e-7f) {
                if (!dispatch1D(activeEnc, context.basicFieldDeriveExposurePipeline, bfp,
                        {baseFieldBuf, basicFieldBuffer}, bfCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal BasicToneV3 exposure derivation");
                }
            } else {
                basicFieldBuffer = baseFieldBuf;
            }
            return true;
        };
        if (buildBasicFieldOnGpu && !hasPreLookLinearStages) {
            const RGB unitWb = renderParams.computeBasicToneFieldOnGpu
                ? renderParams.basicToneGpuUnitWB : RGB(1.0f, 1.0f, 1.0f);
            const float scalarExp = renderParams.computeBasicToneFieldOnGpu
                ? renderParams.basicToneGpuScalarExposure : 1.0f;
            if (!runGpuBuildBasicField(srcBuf, inputWidth, inputHeight, toSRGB, unitWb, scalarExp, true)) {
                return false;
            }
        }
        id<MTLBuffer> current = srcBuf;
        id<MTLBuffer> next = workA;
        if (earlyResize) {
            auto rParams = makeParams(inputWidth, inputHeight, processingWidth, processingHeight,
                toSRGB, toFGamut, renderParams, nullptr, lutStrength, false);
            rParams.srcRowOffset = 0; rParams.dstRowOffset = 0;
            rParams.srcRows = inputHeight; rParams.dstRows = processingHeight;
            if (!dispatchPhotoKernel(activeEnc, context.resizePipeline, rParams, current, workA, nil, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal resize pass");
            }
            current = workA;
            next = workB;
        }

        auto workParams = makeParams(processingWidth, processingHeight, targetWidth, targetHeight,
            toSRGB, toFGamut, renderParams, useLUT ? &cachedLUT : nullptr, lutStrength, true);
        if (buildBasicFieldOnGpu) {
            workParams.basicFieldWidth = std::min(processingWidth, gpuBasicFieldW);
            workParams.basicFieldHeight = std::min(processingHeight, gpuBasicFieldH);
            workParams.basicToneActive = 1u;
        }
        workParams.srcRowOffset = 0;
        workParams.fullWorkHeight = processingHeight;

        auto makeBaseSp = [&]() {
            sony2fuji::SpatialGpuParams sp{};
            sp.width = processingWidth;
            sp.height = processingHeight;
            sp.rowOffset = 0;
            sp.rows = processingHeight;
            sp.srcRowOffset = 0;
            sp.auxRowOffset = 0;
            sp.bandDims[0] = processingHeight;
            sp.bandDims[1] = processingHeight;
            return sp;
        };

        auto runPhotoStage = [&](id<MTLComputePipelineState> pipeline, id<MTLTexture> texture,
                                 const CachedDcp* stagesDcp = nullptr, id<MTLBuffer> extraBuffer = nil,
                                 const void* extraBytes = nullptr, size_t extraBytesLen = 0,
                                 const PhotoParams* overrideParams = nullptr) -> bool {
            const PhotoParams& stageParams = overrideParams ? *overrideParams : workParams;
            if (!dispatchPhotoKernel(activeEnc, pipeline, stageParams, current, next, texture,
                processingCount, stagesDcp, stagesDcp ? invalid : nil, extraBuffer, extraBytes, extraBytesLen)) {
                return false;
            }
            // Keep cached srcBuf strictly read-only after first stage writes to workA.
            if (current == srcBuf) {
                current = workA;
                next = workB;
            } else {
                std::swap(current, next);
            }
            return true;
        };

        if (!hasPreLookLinearStages) {
            if (!runPhotoStage(context.matrixExposurePipeline, nil, nullptr, basicFieldBuffer, &csValues, sizeof(csValues))) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal matrix/exposure pass");
            }
        } else {
            // [2] Linear working sRGB + exposure/WB only (Calibration & BasicToneV3 wait until after SpotHeal [3]).
            PhotoParams stage2Params = workParams;
            stage2Params.basicToneActive = 0u;
            const sony2fuji::ColorScienceGpuParams zeroCs{};
            if (!runPhotoStage(context.matrixExposurePipeline, nil, nullptr,
                    basicFieldBuffer ? basicFieldBuffer : dummyFieldBuffer, &zeroCs, sizeof(zeroCs), &stage2Params)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal stage-2 matrix/exposure pass");
            }

            if (spotHealActive) {
                std::vector<sony2fuji::ResolvedSpotHealItem> localResolved;
                const std::vector<sony2fuji::ResolvedSpotHealItem>* resolvedPtr = renderParams.resolvedSpotHeal.get();
                if (!resolvedPtr || resolvedPtr->size() != renderParams.spotHeal.items.size()) {
                    bool needGuide = false;
                    for (const auto& item : renderParams.spotHeal.items) {
                        if (item.active() && item.sourceMode == sony2fuji::SpotHealSourceMode::Auto) {
                            needGuide = true;
                            break;
                        }
                    }
                    ImageData linearGuide;
                    if (needGuide && inputSpan.pixels != nullptr && inputWidth > 0 && inputHeight > 0) {
                        const int longest = static_cast<int>(std::max(inputWidth, inputHeight));
                        const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
                        const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(inputWidth * gs)));
                        const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(inputHeight * gs)));
                        linearGuide = sony2fuji::downsampleSpotHealGuide(inputSpan.pixels, static_cast<int>(inputWidth),
                            static_cast<int>(inputHeight), gw, gh);
                        const RGB expWB(workParams.exposureScale * workParams.wbR,
                            workParams.exposureScale * workParams.wbG,
                            workParams.exposureScale * workParams.wbB);
                        for (auto& px : linearGuide.pixels) {
                            RGB p = ColorConverter::applyMatrix(px, toSRGB);
                            px = RGB(p.r * expWB.r, p.g * expWB.g, p.b * expWB.b);
                        }
                    }
                    sony2fuji::resolveSpotHealSources(linearGuide, renderParams.spotHeal, renderParams.roiMap, localResolved);
                    resolvedPtr = &localResolved;
                }

                const auto packedSpot = sony2fuji::packSpotHealGpuDescriptor(
                    processingWidth, processingHeight, renderParams.roiMap, renderParams.spotHeal,
                    *resolvedPtr, renderParams.spotHealAuxPatches.get(),
                    sony2fuji::usesSceneGamutCompression(renderParams.processingVersion));
                if (packedSpot.valid && !packedSpot.items.empty()) {
                    const size_t descBytes = packedSpot.descWords.size() * sizeof(uint32_t);
                    id<MTLBuffer> descBuf = nil;
                    if (session && session->spotHealGpuKey == packedSpot.hash &&
                        session->spotHealDescBuf != nil && session->spotHealDescBuf.length >= descBytes) {
                        descBuf = session->spotHealDescBuf;
                    } else {
                        descBuf = session
                            ? acquireMetalBuffer(context.device, session->spotHealDescBuf, descBytes, budget)
                            : makeBuffer(context.device, descBytes);
                        if (!descBuf) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to allocate Metal Spot Heal descriptor buffer");
                        }
                        std::memcpy(descBuf.contents, packedSpot.descWords.data(), descBytes);
                    }
                    const bool hasAux = !packedSpot.auxPixels.empty();
                    id<MTLBuffer> auxPatchBuf = dummyFieldBuffer;
                    if (hasAux) {
                        const size_t auxBytes = packedSpot.auxPixels.size() * sizeof(float);
                        if (session && session->spotHealGpuKey == packedSpot.hash &&
                            session->spotHealAuxBuf != nil && session->spotHealAuxBuf.length >= auxBytes) {
                            auxPatchBuf = session->spotHealAuxBuf;
                        } else {
                            auxPatchBuf = session
                                ? acquireMetalBuffer(context.device, session->spotHealAuxBuf, auxBytes, budget)
                                : makeBuffer(context.device, auxBytes);
                            if (!auxPatchBuf) {
                                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                    sony2fuji::GpuBackendFault::DeviceError,
                                    "Failed to allocate Metal Spot Heal aux patch buffer");
                            }
                            std::memcpy(auxPatchBuf.contents, packedSpot.auxPixels.data(), auxBytes);
                        }
                    }
                    if (session) session->spotHealGpuKey = packedSpot.hash;

                    auto dispatchShApply = [&](uint32_t passKind, uint32_t itemIdx, const sony2fuji::SpotHealGpuItem& gi, size_t count) -> bool {
                        if (count == 0) return true;
                        sony2fuji::SpatialGpuParams sp{};
                        sp.width = processingWidth;
                        sp.height = processingHeight;
                        sp.stage = itemIdx;
                        sp.flags[0] = passKind;
                        sp.flags[1] = hasAux ? 1u : 0u;
                        sp.bandDims[0] = gi.bboxX0;
                        sp.bandDims[1] = gi.bboxY0;
                        sp.bandDims[2] = gi.bboxX1;
                        sp.bandDims[3] = gi.bboxY1;
                        const NSUInteger maxT = context.spotHealApplyPipeline
                            ? context.spotHealApplyPipeline.maxTotalThreadsPerThreadgroup : 0u;
                        const NSUInteger tg = std::min<NSUInteger>(256u, maxT);
                        if (tg == 0u) return false;
                        const NSUInteger groups = (static_cast<NSUInteger>(count) + tg - 1u) / tg;
                        return dispatchGroups(activeEnc, context.spotHealApplyPipeline, sp,
                            {current, next, descBuf, auxPatchBuf}, groups, tg);
                    };

                    // Run full-buffer ping-pong passes with uniform threadgroups so every
                    // Metal GPU (including x86_64 paravirtual drivers) writes a clean output
                    // buffer per item without partial-write aliasing or non-uniform tail groups.
                    for (size_t k = 0; k < packedSpot.items.size(); ++k) {
                        if (!dispatchShApply(3u, static_cast<uint32_t>(k), packedSpot.items[k], processingCount)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal Spot Heal pass");
                        }
                        std::swap(current, next);
                    }
                }
            }

            // [4a] Calibration & deferred BasicToneV3 after SpotHeal [3].
            static const ColorConverter::Matrix3x3 identityMatrix{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
            PhotoParams idParams = workParams;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    idParams.matrix[r * 3 + c] = (r == c) ? 1.0f : 0.0f;
                }
            }
            idParams.exposureScale = 1.0f;
            idParams.wbR = 1.0f;
            idParams.wbG = 1.0f;
            idParams.wbB = 1.0f;

            if (renderParams.basicToneGpuAfterCalibration) {
                if ((csValues.csFlags[0] & 1u) != 0u) {
                    PhotoParams calOnly = idParams;
                    calOnly.basicToneActive = 0u;
                    if (!runPhotoStage(context.matrixExposurePipeline, nil, nullptr,
                            basicFieldBuffer ? basicFieldBuffer : dummyFieldBuffer, &csValues, sizeof(csValues), &calOnly)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal post-SpotHeal calibration pass");
                    }
                }
                if (buildBasicFieldOnGpu) {
                    if (!runGpuBuildBasicField(current, processingWidth, processingHeight, identityMatrix, RGB(1.0f, 1.0f, 1.0f), 1.0f, false)) {
                        return false;
                    }
                }
                if (idParams.basicToneActive != 0u) {
                    sony2fuji::ColorScienceGpuParams postCalCs = csValues;
                    postCalCs.csFlags[0] = 0u;
                    if (!runPhotoStage(context.matrixExposurePipeline, nil, nullptr,
                            basicFieldBuffer ? basicFieldBuffer : dummyFieldBuffer, &postCalCs, sizeof(postCalCs), &idParams)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal post-SpotHeal BasicToneV3 pass");
                    }
                }
            } else {
                if (buildBasicFieldOnGpu) {
                    if (!runGpuBuildBasicField(current, processingWidth, processingHeight, identityMatrix, RGB(1.0f, 1.0f, 1.0f), 1.0f, false)) {
                        return false;
                    }
                }
                if ((csValues.csFlags[0] & 1u) != 0u || idParams.basicToneActive != 0u) {
                    if (!runPhotoStage(context.matrixExposurePipeline, nil, nullptr,
                            basicFieldBuffer ? basicFieldBuffer : dummyFieldBuffer, &csValues, sizeof(csValues), &idParams)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal post-SpotHeal calibration/BasicToneV3 pass");
                    }
                }
            }
        }
        if (analogActive && renderParams.analog.diffusionEnabled) {
            if (!flushCommand(false)) return false;
            const auto st = sony2fuji::runAnalogDiffusionMetal(
                (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)current,
                static_cast<int>(processingWidth), static_cast<int>(processingHeight), diagSrcW, diagSrcH, renderParams.roiMap,
                renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, analogPurpose);
            if (!mapAnalogGpuError(st, "Metal RawLab Analog diffusion failed")) return false;
            if (!ensureEncoder()) return false;
        }
        if (defringeActive) {
            auto sp = makeBaseSp();
            sony2fuji::fillSpatialDefringeParams(renderParams.defringe, sp);
            if (!dispatchSpatialKernel(activeEnc, context.defringePipeline, sp, current, next, current, dummyFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal defringe pass");
            }
            std::swap(current, next);
        }
        if (renderParams.localMasks.active()) {
            if (!context.localMasksExecutePipeline || !context.localMasksSampleAnchorsPipeline) {
                return failWith(sony2fuji::GpuFailureKind::Unsupported,
                    sony2fuji::GpuBackendFault::UnsupportedCapability,
                    "Metal local masks pipeline unavailable");
            }
            float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
            sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, lmRoiRect);
            sony2fuji::LocalMaskGpuPackResult lmPack;
            if (!sony2fuji::packLocalMasksGpuDescriptor(
                    renderParams.localMasks, renderParams.precomputedLocalMaskAnchors,
                    static_cast<int>(processingWidth), static_cast<int>(processingHeight), lmRoiRect, lmPack,
                    sony2fuji::usesSceneGamutCompression(renderParams.processingVersion))) {
                return failWith(sony2fuji::GpuFailureKind::Unsupported,
                    sony2fuji::GpuBackendFault::UnsupportedCapability,
                    "Local masks descriptor packing failed for Metal");
            }
            const size_t descBytes = lmPack.words.size() * sizeof(uint32_t);
            const bool needAnchorSample = lmPack.anyAutoMask && (renderParams.precomputedLocalMaskAnchors == nullptr);
            id<MTLBuffer> lmDescBuf = session
                ? acquireMetalBuffer(context.device, session->localMaskDescBuf, descBytes, budget)
                : makeBuffer(context.device, descBytes);
            if (!lmDescBuf) {
                return failWith(sony2fuji::GpuFailureKind::Unsupported,
                    sony2fuji::GpuBackendFault::UnsupportedCapability,
                    "Failed to allocate Metal local masks descriptor buffer");
            }
            const bool canReuseCachedDesc = session && !needAnchorSample &&
                !session->localMaskDescNeedsSample && session->localMaskDescHash == lmPack.descriptorHash &&
                lmDescBuf.length >= descBytes;
            if (!canReuseCachedDesc) {
                std::memcpy(lmDescBuf.contents, lmPack.words.data(), descBytes);
                if (session) {
                    session->localMaskDescHash = lmPack.descriptorHash;
                    session->localMaskDescNeedsSample = needAnchorSample;
                }
            }
            auto dispatchLm = [&](id<MTLComputePipelineState> pl, const sony2fuji::LocalMaskDispatchParams& lp,
                                  id<MTLBuffer> sBuf, id<MTLBuffer> dBuf, id<MTLBuffer> aBuf, size_t threads) -> bool {
                if (!pl || !sBuf || !dBuf || threads == 0) return false;
                const NSUInteger maxT = pl.maxTotalThreadsPerThreadgroup;
                if (maxT == 0) return false;
                [activeEnc setComputePipelineState:pl];
                [activeEnc setBytes:&lp length:sizeof(lp) atIndex:0];
                [activeEnc setBuffer:sBuf offset:0 atIndex:1];
                [activeEnc setBuffer:dBuf offset:0 atIndex:2];
                if (pl == context.localMasksExecutePipeline) {
                    [activeEnc setBuffer:(aBuf ? aBuf : sBuf) offset:0 atIndex:3];
                    [activeEnc setBuffer:lmDescBuf offset:0 atIndex:4];
                }
                const NSUInteger tg = std::min<NSUInteger>(256, maxT);
                [activeEnc dispatchThreads:MTLSizeMake(static_cast<NSUInteger>(threads), 1, 1)
                    threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
                return true;
            };
            auto makeLmDispatch = [&](uint32_t layerIdx, sony2fuji::LocalMaskGpuPassMode mode,
                                      uint32_t bKind = 0u, uint32_t bRad = 0u, float bSigma = 1.0f) {
                sony2fuji::LocalMaskDispatchParams lp{};
                lp.width = processingWidth;
                lp.height = processingHeight;
                lp.rows = processingHeight;
                lp.layerIndex = layerIdx;
                lp.passMode = static_cast<uint32_t>(mode);
                lp.blurKind = bKind;
                lp.blurRadius = bRad;
                lp.blurSigma = bSigma;
                lp.auxRows = processingHeight;
                lp.srcRows = processingHeight;
                lp.dstWidth = processingWidth;
                lp.dstHeight = processingHeight;
                lp.totalPoints = lmPack.totalPoints;
                return lp;
            };
            if (needAnchorSample && lmPack.totalPoints > 0u) {
                const auto spAnchor = makeLmDispatch(0u, sony2fuji::LocalMaskGpuPassMode::SampleAnchors);
                if (!dispatchLm(context.localMasksSampleAnchorsPipeline, spAnchor, current, lmDescBuf, nil, lmPack.totalPoints)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal local masks anchor sampling pass");
                }
            }
            id<MTLBuffer> lmWork0 = nil;
            id<MTLBuffer> lmWork1 = nil;
            id<MTLBuffer> lmAux = nil;
            if (lmPack.anySpatialOps) {
                lmWork0 = session ? acquireMetalBuffer(context.device, session->localMaskWork0Buf, workBytes, budget)
                                  : makeBuffer(context.device, workBytes);
                lmWork1 = session ? acquireMetalBuffer(context.device, session->localMaskWork1Buf, workBytes, budget)
                                  : makeBuffer(context.device, workBytes);
                lmAux = session ? acquireMetalBuffer(context.device, session->localMaskAuxBuf, workBytes, budget)
                                : makeBuffer(context.device, workBytes);
                if (!lmWork0 || !lmWork1 || !lmAux) {
                    return failWith(sony2fuji::GpuFailureKind::Unsupported,
                        sony2fuji::GpuBackendFault::UnsupportedCapability,
                        "Failed to allocate Metal local masks spatial scratch buffers");
                }
            }
            if (const char* lmError = encodeMetalLocalMaskLayers(activeEnc, context, lmPack, 0u,
                    static_cast<uint32_t>(lmPack.layers.size()), processingWidth, processingHeight, lmDescBuf,
                    current, next, lmWork0, lmWork1, lmAux)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError, lmError);
            }
        }
        if (analogActive && renderParams.analog.filmEnabled) {
            if (!flushCommand(false)) return false;
            const auto st = sony2fuji::runAnalogFilmMetal(
                (__bridge void*)context.device, (__bridge void*)context.queue,
                (__bridge void*)current, (__bridge void*)next,
                static_cast<int>(processingWidth), static_cast<int>(processingHeight), diagSrcW, diagSrcH, renderParams.roiMap,
                renderParams.analog, renderParams.displayInput, analogPurpose, /*seed=*/0u);
            if (!mapAnalogGpuError(st, "Metal RawLab Analog film emulation failed")) return false;
            std::swap(current, next);
            if (!ensureEncoder()) return false;
            if (workParams.targetGamut != 0u) {
                if (!runPhotoStage(context.convertDisplayTargetPipeline, nil)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal display-to-target gamut conversion pass");
                }
            }
        } else {
            if (useDcp) *static_cast<uint32_t*>(invalid.contents) = 0;
            if (!runPhotoStage(useDcp ? context.baseDcpPipeline : context.baseLutPipeline,
                               useLUT ? cachedLUT.texture : nil, useDcp ? &cachedDcp : nullptr)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal look pass");
            }
        }

        uint64_t dehazeKey = 0;
        if ((session || renderParams.dehazeCache || renderParams.clarityCache) && sourceFingerprint != 0) {
            dehazeKey = 14695981039346656037ull;
            dehazeKey = fnvHashVal(dehazeKey, sourceFingerprint);
            dehazeKey = fnvHashVal(dehazeKey, processingWidth);
            dehazeKey = fnvHashVal(dehazeKey, processingHeight);
            dehazeKey = fnvHashVal(dehazeKey, diagSrcW);
            dehazeKey = fnvHashVal(dehazeKey, diagSrcH);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.processingVersion);
            dehazeKey = fnvHashVal(dehazeKey, toSRGB);
            dehazeKey = fnvHashVal(dehazeKey, toFGamut);
            dehazeKey = fnvHashVal(dehazeKey, workParams.exposureScale);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.relativeWB);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.displayInput);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.calibration);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.basicV3);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.basicTone);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.defringe);
            dehazeKey = fnvHashVal(dehazeKey, sony2fuji::hashLocalMaskStack(renderParams.localMasks));
            dehazeKey = fnvHashVal(dehazeKey, sony2fuji::fnvHashSpotHeal(renderParams.spotHeal));
            dehazeKey = fnvHashVal(dehazeKey, renderParams.roiMap);
            const void* lutPtr = renderParams.lut.get();
            const void* dcpPtr = renderParams.dcp.get();
            dehazeKey = fnvHashVal(dehazeKey, lutPtr);
            dehazeKey = fnvHashVal(dehazeKey, dcpPtr);
            dehazeKey = fnvHashVal(dehazeKey, lutStrength);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.analog.diffusionEnabled);
            dehazeKey = fnvHashVal(dehazeKey, renderParams.analog.filmEnabled);
            dehazeKey = fnvHashVal(dehazeKey, workParams.targetGamut);
            if (analogActive) {
                dehazeKey = fnvHashVal(dehazeKey, renderParams.exifFocal35mm);
                for (unsigned char ch : renderParams.analog.diffusionJson) dehazeKey = fnvHashVal(dehazeKey, ch);
                for (unsigned char ch : renderParams.analog.filmJson) dehazeKey = fnvHashVal(dehazeKey, ch);
            }
        }

        bool builtGpuDehaze = false;
        uint32_t builtDehazeAw = 0, builtDehazeAh = 0;
        uint64_t builtDehazeKey = 0;
        const bool dcpChecked = false;
        if (dehazeActive) {
            if (!hasPreDehaze) {
                const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
                const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
                const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
                const size_t atmoCount = static_cast<size_t>(aw) * static_cast<size_t>(ah);
                const size_t dehazeFloats = atmoCount * 3u + 3u;
                const size_t dehazeBytes = dehazeFloats * sizeof(float);
                const bool basicV3Atmo = sony2fuji::usesBasicV3Controls(renderParams.processingVersion);
                const bool dehazeHit = session && dehazeKey != 0 &&
                    session->dehazeGpuKey == dehazeKey && session->dehazeFieldBuf != nil &&
                    session->dehazeFieldBuf.length >= dehazeBytes;
                const bool cpuDehazeCacheHit = !dehazeHit && renderParams.dehazeCache && dehazeKey != 0 &&
                    renderParams.dehazeCache->fingerprint == dehazeKey &&
                    renderParams.dehazeCache->width == static_cast<int>(aw) &&
                    renderParams.dehazeCache->height == static_cast<int>(ah) &&
                    renderParams.dehazeCache->slope.size() == atmoCount &&
                    renderParams.dehazeCache->intercept.size() == atmoCount &&
                    renderParams.dehazeCache->variance.size() == atmoCount;
                if (dehazeHit) {
                    dehazeFieldBuffer = session->dehazeFieldBuf;
                    dehazeParamsTemplate = session->dehazeParamsCache;
                } else if (cpuDehazeCacheHit) {
                    std::vector<float> dehazeData;
                    sony2fuji::packDehazeAnalysisBuffer(*renderParams.dehazeCache, dehazeData, dehazeParamsTemplate);
                    dehazeFieldBuffer = acquireFloatBuffer(
                        context.device, session ? &session->dehazeFieldBuf : nullptr, dehazeData, budget);
                    if (!dehazeFieldBuffer) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to upload cached Metal dehaze field buffer");
                    }
                    if (session) {
                        session->dehazeGpuKey = dehazeKey;
                        session->dehazeParamsCache = dehazeParamsTemplate;
                    }
                } else {
                    const uint32_t dRadius = static_cast<uint32_t>(
                        std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.0075))));
                    constexpr uint32_t kNumAirGroups = 64u;
                    id<MTLBuffer> analysisBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoAnalysisBuf, atmoCount * sizeof(RGB), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(RGB));
                    id<MTLBuffer> darkBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoDarkBuf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> lumaBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoLumaBuf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> tmp1Buf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp1Buf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> tmp4ABuf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp4ABuf, atmoCount * sizeof(float) * 4u, budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float) * 4u);
                    id<MTLBuffer> tmp4BBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp4BBuf, atmoCount * sizeof(float) * 4u, budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float) * 4u);
                    id<MTLBuffer> histBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoHistBuf, 4096u * sizeof(uint32_t), budget)
                        : makeBuffer(context.device, 4096u * sizeof(uint32_t));
                    id<MTLBuffer> stateBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoStateBuf, 4u * sizeof(uint32_t), budget)
                        : makeBuffer(context.device, 4u * sizeof(uint32_t));
                    id<MTLBuffer> partialsBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoPartialsBuf, kNumAirGroups * 2u * sizeof(float) * 4u, budget)
                        : makeBuffer(context.device, kNumAirGroups * 2u * sizeof(float) * 4u);
                    dehazeFieldBuffer = session
                        ? acquireMetalBuffer(context.device, session->dehazeFieldBuf, dehazeBytes, budget)
                        : makeBuffer(context.device, dehazeBytes);
                    if (!analysisBuf || !darkBuf || !lumaBuf || !tmp1Buf || !tmp4ABuf || !tmp4BBuf ||
                        !histBuf || !stateBuf || !partialsBuf || !dehazeFieldBuffer) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to allocate Metal GPU dehaze analysis buffers");
                    }
                    std::memset(histBuf.contents, 0, 4096u * sizeof(uint32_t));

                    AtmoFieldGpuParams ap{};
                    ap.srcWidth = processingWidth;
                    ap.srcHeight = processingHeight;
                    ap.aw = aw;
                    ap.ah = ah;
                    ap.radius = dRadius;
                    ap.basicV3 = 0u;
                    ap.epsilon = 0.001f;
                    ap.minTransmission = basicV3Atmo ? 0.2f : 0.5f;
                    ap.topCount = static_cast<uint32_t>(std::max<size_t>(1, atmoCount / 500u));
                    ap.totalPixels = static_cast<uint32_t>(atmoCount);
                    ap.numGroups = kNumAirGroups;

                    const NSUInteger histTg = std::min<NSUInteger>(
                        256u, context.atmoDarkHistogramPipeline.maxTotalThreadsPerThreadgroup);
                    const NSUInteger histGroups = histTg > 0
                        ? (static_cast<NSUInteger>(atmoCount) + histTg - 1u) / histTg
                        : 0u;
                    const NSUInteger airTg = sony2fuji::clampMetalPow2Threads(context.atmoSumAirlightPartialsPipeline, 256u);
                    if (!dispatch1D(activeEnc, context.atmoAnalysisImagePipeline, ap,
                            {current, analysisBuf, darkBuf, lumaBuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount) ||
                        !dispatchGroups(activeEnc, context.atmoDarkHistogramPipeline, ap,
                            {darkBuf, histBuf}, histGroups, histTg) ||
                        !dispatchGroups(activeEnc, context.atmoFindAirlightThresholdPipeline, ap, {histBuf, stateBuf}, 1u, 1u) ||
                        !dispatchGroups(activeEnc, context.atmoSumAirlightPartialsPipeline, ap,
                            {analysisBuf, darkBuf, stateBuf, partialsBuf}, kNumAirGroups, airTg) ||
                        !dispatchGroups(activeEnc, context.atmoFinalizeAirlightPipeline, ap,
                            {stateBuf, partialsBuf, dehazeFieldBuffer}, 1u, 1u) ||
                        !dispatch1D(activeEnc, context.atmoDehazeNormDarkPipeline, ap,
                            {analysisBuf, dehazeFieldBuffer, darkBuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoMinHPipeline, ap, {darkBuf, tmp1Buf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoMinVPipeline, ap, {tmp1Buf, darkBuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoDehazeTransmissionPipeline, ap, {darkBuf, tmp1Buf}, atmoCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal GPU dehaze airlight/transmission passes");
                    }
                    ap.radius = 2u * dRadius;
                    if (!dispatch1D(activeEnc, context.atmoBoxMean4HPipeline, ap, {lumaBuf, tmp1Buf, tmp4ABuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoBoxMean4VCoeffPipeline, ap, {tmp4ABuf, tmp4BBuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoBoxMean4HVecPipeline, ap, {tmp4BBuf, tmp4ABuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoBoxMean4VPackDehazePipeline, ap,
                            {tmp4ABuf, tmp4BBuf, dehazeFieldBuffer}, atmoCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal GPU dehaze guided passes");
                    }

                    dehazeParamsTemplate = {};
                    dehazeParamsTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
                    dehazeParamsTemplate.flags[1] = aw;
                    dehazeParamsTemplate.flags[2] = ah;
                    dehazeParamsTemplate.flags[3] = 0u;
                    dehazeParamsTemplate.airlight[0] = 0.0f;
                    dehazeParamsTemplate.airlight[1] = 0.0f;
                    dehazeParamsTemplate.airlight[2] = 0.0f;
                    dehazeParamsTemplate.airlight[3] = -(ap.minTransmission);
                    if (session) {
                        session->dehazeGpuKey = dehazeKey;
                        session->dehazeParamsCache = dehazeParamsTemplate;
                    }
                    if (renderParams.dehazeCache) {
                        ++renderParams.dehazeCache->builds;
                        builtGpuDehaze = true;
                        builtDehazeAw = aw;
                        builtDehazeAh = ah;
                        builtDehazeKey = dehazeKey;
                    }
                }
            }
            auto sp = dehazeParamsTemplate;
            sp.width = processingWidth;
            sp.height = processingHeight;
            sp.rowOffset = 0;
            sp.rows = processingHeight;
            sp.srcRowOffset = 0;
            sp.auxRowOffset = 0;
            sp.bandDims[0] = processingHeight;
            sp.bandDims[1] = processingHeight;
            sp.strength = renderParams.atmosphere.dehaze;
            sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
            if (!dispatchSpatialKernel(activeEnc, context.dehazePipeline, sp, current, next, current, dehazeFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal dehaze pass");
            }
            std::swap(current, next);
        }

        if (!runPhotoStage(context.tonePipeline, nil, nullptr, nil, &csValues, sizeof(csValues))) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to encode Metal tone pass");
        }

        if (renderParams.chromaDenoise != 0) {
            const uint32_t cw = processingWidth;
            const uint32_t ch = processingHeight;
            const size_t abBytes = processingCount * sizeof(float) * 2u;
            const size_t scBytes = processingCount * sizeof(float);
            const uint32_t pCols = std::min<uint32_t>(12u, std::max<uint32_t>(1u, cw / 64u));
            const uint32_t pRows = std::min<uint32_t>(12u, std::max<uint32_t>(1u, ch / 64u));
            const uint32_t pCount = pCols * pRows;
            const size_t patchWorkBytes = static_cast<size_t>(pCount) * 4096u * 9u * sizeof(float);
            const size_t tileNoiseBytes = static_cast<size_t>(pCount) * sizeof(ChromaTileNoiseGpu);
            const size_t profileBytes = sizeof(ChromaNoiseProfileGpu);
            const size_t guidedBufBytes = sony2fuji::chroma_gpu::guidedScratchBytes(
                cw, ch, renderParams.chromaDenoise == 2, budget);

            id<MTLBuffer> labBuf = session
                ? acquireMetalBuffer(context.device, session->chromaLabBuf, workBytes, budget)
                : makeBuffer(context.device, workBytes);
            id<MTLBuffer> abBuf = session
                ? acquireMetalBuffer(context.device, session->chromaAbBuf, abBytes, budget)
                : makeBuffer(context.device, abBytes);
            id<MTLBuffer> deltaBuf = session
                ? acquireMetalBuffer(context.device, session->chromaDeltaBuf, abBytes, budget)
                : makeBuffer(context.device, abBytes);
            id<MTLBuffer> candBuf = (renderParams.chromaDenoise == 2)
                ? (session ? acquireMetalBuffer(context.device, session->chromaCandBuf, abBytes, budget)
                           : makeBuffer(context.device, abBytes))
                : nil;
            id<MTLBuffer> tmp2Buf = session
                ? acquireMetalBuffer(context.device, session->chromaTmp2Buf, abBytes, budget)
                : makeBuffer(context.device, abBytes);
            id<MTLBuffer> tmp3Buf = session
                ? acquireMetalBuffer(context.device, session->chromaTmp3Buf, workBytes, budget)
                : makeBuffer(context.device, workBytes);
            id<MTLBuffer> scABuf = session
                ? acquireMetalBuffer(context.device, session->chromaScalarABuf, scBytes, budget)
                : makeBuffer(context.device, scBytes);
            id<MTLBuffer> scBBuf = session
                ? acquireMetalBuffer(context.device, session->chromaScalarBBuf, scBytes, budget)
                : makeBuffer(context.device, scBytes);
            id<MTLBuffer> guidedABuf = session
                ? acquireMetalBuffer(context.device, session->chromaGuidedABuf, guidedBufBytes, budget)
                : makeBuffer(context.device, guidedBufBytes);
            id<MTLBuffer> guidedBBuf = session
                ? acquireMetalBuffer(context.device, session->chromaGuidedBBuf, guidedBufBytes, budget)
                : makeBuffer(context.device, guidedBufBytes);
            id<MTLBuffer> patchWorkBuf = session
                ? acquireMetalBuffer(context.device, session->chromaPatchWorkBuf, patchWorkBytes, budget)
                : makeBuffer(context.device, patchWorkBytes);
            id<MTLBuffer> tileNoiseBuf = session
                ? acquireMetalBuffer(context.device, session->chromaTileNoiseBuf, tileNoiseBytes, budget)
                : makeBuffer(context.device, tileNoiseBytes);
            id<MTLBuffer> profileBuf = session
                ? acquireMetalBuffer(context.device, session->chromaProfileBuf, profileBytes, budget)
                : makeBuffer(context.device, profileBytes);

            if (!labBuf || !abBuf || !deltaBuf || !tmp2Buf || !tmp3Buf || !scABuf || !scBBuf ||
                !guidedABuf || !guidedBBuf || !patchWorkBuf || !tileNoiseBuf || !profileBuf ||
                (renderParams.chromaDenoise == 2 && !candBuf)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal GPU chroma denoise buffers");
            }

            ChromaGpuParams cp{};
            cp.width = cw;
            cp.height = ch;
            cp.coarse = 0u;
            cp.patchCols = pCols;
            cp.patchRows = pRows;
            cp.patchCount = pCount;
            cp.radius = 3u;
            cp.targetGamut = workParams.targetGamut;
            cp.allowUnbounded = (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion) ||
                workParams.targetGamut != 0u) ? 1u : 0u;
            fillChromaGaussianHalfWeights(0.7f, 3, cp.weights);

            const NSUInteger chromaPatchTg = sony2fuji::clampMetalPow2Threads(context.chromaEstimatePatchPipeline, 256u);
            if (!dispatch1D(activeEnc, context.chromaRgbToLabPipeline, cp, {current, labBuf}, processingCount) ||
                !dispatchGroups(activeEnc, context.chromaEstimatePatchPipeline, cp,
                    {labBuf, patchWorkBuf, tileNoiseBuf}, pCount, chromaPatchTg) ||
                !dispatchGroups(activeEnc, context.chromaBuildProfilePipeline, cp,
                    {tileNoiseBuf, profileBuf}, 1u, 1u) ||
                !dispatch1D(activeEnc, context.chromaExtractAndBlurGuideHPipeline, cp,
                    {labBuf, profileBuf, tmp3Buf, abBuf}, processingCount) ||
                !dispatch1D(activeEnc, context.chromaBlurGuideVPipeline, cp,
                    {tmp3Buf, profileBuf, next}, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU chroma denoise noise estimate passes");
            }
            id<MTLBuffer> guideBuf = next;

            // 分条必须装进 guided 暂存：宽图上 16 MiB 不足一条带 halo 的分条时，原来会越过缓冲末尾读写 (#936)。
            auto encodeChromaGuidedStrips = [&](id<MTLBuffer> gBuf, id<MTLBuffer> inAb, id<MTLBuffer> outDelta,
                                                uint32_t gW, uint32_t gH, uint32_t radius, uint32_t isCoarse) -> bool {
                return sony2fuji::chroma_gpu::forEachGuidedStrip(guidedBufBytes, gW, gH, radius,
                    [&](const sony2fuji::chroma_gpu::GuidedStrip& strip) -> bool {
                    const uint32_t tRows = strip.outRows;
                    const uint32_t bH = strip.srcRows;
                    ChromaGpuParams gp = cp;
                    gp.width = gW;
                    gp.height = gH;
                    gp.bufWidth = gW;
                    gp.bufHeight = bH;
                    gp.tileOffsetY = strip.outY0;
                    gp.tileRows = tRows;
                    gp.srcOffsetY = strip.srcY0;
                    gp.radius = radius;
                    gp.coarse = isCoarse;
                    const size_t bufPx = static_cast<size_t>(gW) * static_cast<size_t>(bH);
                    if (!dispatch1D(activeEnc, context.chromaGuideProductsPipeline, gp,
                            {gBuf, inAb, profileBuf, guidedABuf}, bufPx)) return false;
                    gp.channels = 17u;
                    if (!dispatch1D(activeEnc, context.chromaGuideMeanRowsPipeline, gp,
                            {guidedABuf, profileBuf, guidedBBuf}, bufPx * 17u) ||
                        !dispatch1D(activeEnc, context.chromaGuideMeanColsPipeline, gp,
                            {guidedBBuf, profileBuf, guidedABuf}, bufPx * 17u) ||
                        !dispatch1D(activeEnc, context.chromaGuideCoefficientsPipeline, gp,
                            {guidedABuf, profileBuf, guidedBBuf}, bufPx)) return false;
                    gp.channels = 8u;
                    if (!dispatch1D(activeEnc, context.chromaGuideMeanRowsPipeline, gp,
                            {guidedBBuf, profileBuf, guidedABuf}, bufPx * 8u) ||
                        !dispatch1D(activeEnc, context.chromaGuideMeanColsPipeline, gp,
                            {guidedABuf, profileBuf, guidedBBuf}, bufPx * 8u) ||
                        !dispatch1D(activeEnc, context.chromaGuideReconstructDeltaPipeline, gp,
                            {gBuf, inAb, guidedBBuf, profileBuf, outDelta}, static_cast<size_t>(gW) * tRows)) return false;
                    return true;
                });
            };

            if (!encodeChromaGuidedStrips(guideBuf, abBuf, deltaBuf, cw, ch, sony2fuji::chroma_gpu::kFineRadius, 0u)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU chroma fine guided filter");
            }
            cp.radius = 24u;
            fillChromaGaussianHalfWeights(6.0f, 24, cp.weights);
            if (!dispatch1D(activeEnc, context.chromaGaussBlur2HPipeline, cp,
                    {deltaBuf, profileBuf, tmp2Buf}, processingCount) ||
                !dispatch1D(activeEnc, context.chromaGaussBlur2VSubPipeline, cp,
                    {tmp2Buf, profileBuf, deltaBuf}, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU chroma high-pass delta blur");
            }
            cp.radius = 12u;
            fillChromaGaussianHalfWeights(3.0f, 12, cp.weights);
            if (!dispatch1D(activeEnc, context.chromaHighPassPowerAndSmoothLHPipeline, cp,
                    {labBuf, abBuf, profileBuf, scABuf, scBBuf}, processingCount) ||
                !dispatch1D(activeEnc, context.chromaApplyFineUpdatePipeline, cp,
                    {scABuf, scBBuf, deltaBuf, profileBuf, abBuf}, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU chroma fine variance update");
            }

            if (renderParams.chromaDenoise == 2) {
                id<MTLComputePipelineState> copyCand = context.chromaCoarseUpsampleAddPipeline;
                (void)copyCand;
                // Initialize candBuf = abBuf via upsampleAdd at scale 1? Even simpler: downsample first scale directly from abBuf,
                // then copy abBuf -> candBuf or accumulate correction on candBuf!
                // Note: scale 4 uses candBuf = abBuf (copied via zero-corr blit? Use chromaCoarseFinalize? No, downsample reading abBuf for scale 4, then downsample candBuf for scale 16 -> actually blit abBuf -> candBuf with Blit? Avoid switching encoders!).
                // Instead: run scale 4 reading abBuf -> tmp2Buf correction, upsampleAdd(tmp2Buf -> candBuf? candBuf starts uninitialized!).
                // Even cleaner: run a 1:1 downsample (cw x ch) OR initialize candBuf by copying via coarseUpsample? Notice chromaCoarseFinalize only writes ab!
                // Wait: resizePipeline copies packed_float3 cleanly — for float2, we can use chromaCoarseUpsampleAdd ONLY if candBuf starts at abBuf! Wait: how to copy abBuf -> candBuf inside activeEnc cleanly?
                // chromaGaussBlur2H with radius=0 (weights[0]=1.0f) copies any float2 buffer cleanly in 1 dispatch!!
                ChromaGpuParams copyP = cp;
                copyP.radius = 0u;
                copyP.weights[0] = 1.0f;
                if (!dispatch1D(activeEnc, context.chromaGaussBlur2HPipeline, copyP,
                        {abBuf, profileBuf, candBuf}, processingCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to initialize Metal chroma coarse candidate buffer");
                }
                for (uint32_t scaleDiv : sony2fuji::chroma_gpu::kCoarseScales) {
                    const uint32_t dw = sony2fuji::chroma_gpu::coarseExtent(cw, scaleDiv);
                    const uint32_t dh = sony2fuji::chroma_gpu::coarseExtent(ch, scaleDiv);
                    const size_t dCount = static_cast<size_t>(dw) * static_cast<size_t>(dh);
                    ChromaGpuParams dp = cp;
                    dp.width = cw;
                    dp.height = ch;
                    dp.bufWidth = dw;
                    dp.bufHeight = dh;
                    if (!dispatch1D(activeEnc, context.chromaCoarseDownsampleAreaPipeline, dp,
                            {labBuf, candBuf, profileBuf, tmp3Buf, tmp2Buf}, dCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal chroma coarse downsample");
                    }
                    ChromaGpuParams bp = dp;
                    bp.width = dw;
                    bp.height = dh;
                    bp.radius = 3u;
                    fillChromaGaussianHalfWeights(0.7f, 3, bp.weights);
                    if (!dispatch1D(activeEnc, context.chromaBlurGuideHPipeline, bp,
                            {tmp3Buf, profileBuf, next}, dCount) ||
                        !dispatch1D(activeEnc, context.chromaBlurGuideVPipeline, bp,
                            {next, profileBuf, tmp3Buf}, dCount) ||
                        !encodeChromaGuidedStrips(tmp3Buf, tmp2Buf, deltaBuf, dw, dh,
                            sony2fuji::chroma_gpu::kCoarseRadius, 1u) ||
                        !dispatch1D(activeEnc, context.chromaCoarseUpsampleAddPipeline, dp,
                            {deltaBuf, profileBuf, candBuf}, processingCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal chroma coarse guided pass");
                    }
                }
                if (!dispatch1D(activeEnc, context.chromaCoarseFinalizePipeline, cp,
                        {candBuf, profileBuf, abBuf}, processingCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal chroma coarse finalize");
                }
            }

            if (!dispatch1D(activeEnc, context.chromaLabToRgbPipeline, cp,
                    {labBuf, abBuf, profileBuf, current}, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal chroma Lab->RGB pass");
            }
        }

        if (renderParams.noiseReduction > 0.0f) {
            if (!runPhotoStage(context.noisePipeline, nil)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal noise reduction pass");
            }
        }

        uint64_t clarityKey = 0;
        if ((session || renderParams.clarityCache) && dehazeKey != 0) {
            clarityKey = dehazeKey;
            clarityKey = fnvHashVal(clarityKey, renderParams.atmosphere.dehaze);
            clarityKey = fnvHashVal(clarityKey, renderParams.highlights);
            clarityKey = fnvHashVal(clarityKey, renderParams.shadows);
            clarityKey = fnvHashVal(clarityKey, renderParams.contrast);
            clarityKey = fnvHashVal(clarityKey, renderParams.saturation);
            clarityKey = fnvHashVal(clarityKey, renderParams.toneCurve);
            clarityKey = fnvHashVal(clarityKey, renderParams.curveApplyToLuminosity);
            clarityKey = fnvHashVal(clarityKey, renderParams.toneControls);
            clarityKey = fnvHashVal(clarityKey, renderParams.hsl);
            clarityKey = fnvHashVal(clarityKey, renderParams.colorGrading);
            clarityKey = fnvHashVal(clarityKey, renderParams.bw);
            clarityKey = fnvHashVal(clarityKey, renderParams.pointColor);
            clarityKey = fnvHashVal(clarityKey, renderParams.selectiveColor);
            clarityKey = fnvHashVal(clarityKey, renderParams.parametricCurve);
            clarityKey = fnvHashVal(clarityKey, renderParams.chromaDenoise);
            clarityKey = fnvHashVal(clarityKey, renderParams.noiseReduction);
            const auto custom = sony2fuji::toneCurveGpuParameters(renderParams.customCurve);
            clarityKey = fnvHashVal(clarityKey, custom);
            for (const auto& cc : renderParams.channelCurves) {
                const auto ccP = sony2fuji::toneCurveGpuParameters(cc);
                clarityKey = fnvHashVal(clarityKey, ccP);
            }
        }

        bool builtGpuClarity = false;
        uint32_t builtClarityAw = 0, builtClarityAh = 0;
        uint64_t builtClarityKey = 0;
        if (clarityActive) {
            if (!hasPreClarity) {
                const double scale = std::min(1.0, 1024.0 / std::max(1, std::max(diagSrcW, diagSrcH)));
                const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcW * scale))));
                const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(diagSrcH * scale))));
                const size_t atmoCount = static_cast<size_t>(aw) * static_cast<size_t>(ah);
                const size_t clarityBytes = atmoCount * 2u * sizeof(float);
                const bool basicV3Atmo = sony2fuji::usesBasicV3Controls(renderParams.processingVersion);
                const bool clarityHit = session && clarityKey != 0 &&
                    session->clarityGpuKey == clarityKey && session->clarityFieldBuf != nil &&
                    session->clarityFieldBuf.length >= clarityBytes;
                const bool cpuClarityCacheHit = !clarityHit && renderParams.clarityCache && clarityKey != 0 &&
                    renderParams.clarityCache->fingerprint == clarityKey &&
                    renderParams.clarityCache->width == static_cast<int>(aw) &&
                    renderParams.clarityCache->height == static_cast<int>(ah) &&
                    renderParams.clarityCache->medium.size() == atmoCount &&
                    renderParams.clarityCache->residual.size() == atmoCount;
                if (clarityHit) {
                    clarityFieldBuffer = session->clarityFieldBuf;
                    clarityParamsTemplate = session->clarityParamsCache;
                } else if (cpuClarityCacheHit) {
                    std::vector<float> clarityData;
                    sony2fuji::packClarityFieldBuffer(*renderParams.clarityCache, clarityData, clarityParamsTemplate);
                    clarityFieldBuffer = acquireFloatBuffer(
                        context.device, session ? &session->clarityFieldBuf : nullptr, clarityData, budget);
                    if (!clarityFieldBuffer) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to upload cached Metal clarity field buffer");
                    }
                    if (session) {
                        session->clarityGpuKey = clarityKey;
                        session->clarityParamsCache = clarityParamsTemplate;
                    }
                } else {
                    const uint32_t cRadius = static_cast<uint32_t>(
                        std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
                    const uint32_t medRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(cRadius / 8u)));
                    id<MTLBuffer> analysisBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoAnalysisBuf, atmoCount * sizeof(RGB), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(RGB));
                    id<MTLBuffer> darkBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoDarkBuf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> lumaBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoLumaBuf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> tmp1Buf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp1Buf, atmoCount * sizeof(float), budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float));
                    id<MTLBuffer> tmp4ABuf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp4ABuf, atmoCount * sizeof(float) * 4u, budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float) * 4u);
                    id<MTLBuffer> tmp4BBuf = session
                        ? acquireMetalBuffer(context.device, session->atmoTmp4BBuf, atmoCount * sizeof(float) * 4u, budget)
                        : makeBuffer(context.device, atmoCount * sizeof(float) * 4u);
                    clarityFieldBuffer = session
                        ? acquireMetalBuffer(context.device, session->clarityFieldBuf, clarityBytes, budget)
                        : makeBuffer(context.device, clarityBytes);
                    if (!analysisBuf || !darkBuf || !lumaBuf || !tmp1Buf || !tmp4ABuf || !tmp4BBuf || !clarityFieldBuffer) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to allocate Metal GPU clarity buffers");
                    }

                    AtmoFieldGpuParams ap{};
                    ap.srcWidth = processingWidth;
                    ap.srcHeight = processingHeight;
                    ap.aw = aw;
                    ap.ah = ah;
                    ap.radius = medRadius;
                    ap.basicV3 = basicV3Atmo ? 1u : 0u;
                    ap.epsilon = basicV3Atmo ? 0.02f : 0.001f;
                    ap.totalPixels = static_cast<uint32_t>(atmoCount);

                    if (!dispatch1D(activeEnc, context.atmoAnalysisImagePipeline, ap,
                            {current, analysisBuf, darkBuf, lumaBuf}, atmoCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal GPU clarity analysis pass");
                    }
                    id<MTLBuffer> mediumBuf = lumaBuf;
                    if (!basicV3Atmo) {
                        if (!dispatch1D(activeEnc, context.atmoBoxMean1HPipeline, ap, {lumaBuf, tmp1Buf}, atmoCount) ||
                            !dispatch1D(activeEnc, context.atmoBoxMean1VPipeline, ap, {tmp1Buf, darkBuf}, atmoCount)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal GPU clarity medium pass");
                        }
                        mediumBuf = darkBuf;
                    }
                    ap.radius = cRadius;
                    if (!dispatch1D(activeEnc, context.atmoSelfGuidedCoeffPipeline, ap, {mediumBuf, tmp4ABuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoSelfGuidedVCoeffPipeline, ap, {tmp4ABuf, tmp4BBuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoBoxMean4HVecPipeline, ap, {tmp4BBuf, tmp4ABuf}, atmoCount) ||
                        !dispatch1D(activeEnc, context.atmoPackClarityFieldPipeline, ap,
                            {mediumBuf, tmp4ABuf, tmp4BBuf, clarityFieldBuffer}, atmoCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal GPU clarity guided passes");
                    }

                    clarityParamsTemplate = {};
                    clarityParamsTemplate.flags[0] = basicV3Atmo ? 1u : 0u;
                    clarityParamsTemplate.flags[1] = aw;
                    clarityParamsTemplate.flags[2] = ah;
                    clarityParamsTemplate.flags[3] = 0u;
                    if (session) {
                        session->clarityGpuKey = clarityKey;
                        session->clarityParamsCache = clarityParamsTemplate;
                    }
                    if (renderParams.clarityCache) {
                        ++renderParams.clarityCache->builds;
                        builtGpuClarity = true;
                        builtClarityAw = aw;
                        builtClarityAh = ah;
                        builtClarityKey = clarityKey;
                    }
                }
            }
            auto sp = clarityParamsTemplate;
            sp.width = processingWidth;
            sp.height = processingHeight;
            sp.rowOffset = 0;
            sp.rows = processingHeight;
            sp.srcRowOffset = 0;
            sp.auxRowOffset = 0;
            sp.bandDims[0] = processingHeight;
            sp.bandDims[1] = processingHeight;
            sp.strength = renderParams.atmosphere.clarity;
            sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
            if (!dispatchSpatialKernel(activeEnc, context.clarityPipeline, sp, current, next, current, clarityFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal clarity pass");
            }
            std::swap(current, next);
        }

        if (textureActive) {
            auto sp = makeBaseSp();
            sp.strength = renderParams.atmosphere.texture;
            sony2fuji::fillSpatialGaussianWeights(texSigma, 12, sp);
            if (!dispatchSpatialKernel(activeEnc, context.textureBlurHPipeline, sp, current, aux1, current, dummyFieldBuffer) ||
                !dispatchSpatialKernel(activeEnc, context.textureApplyVPipeline, sp, current, next, aux1, dummyFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal texture pass");
            }
            std::swap(current, next);
        }

        if (filmOpticsActive) {
            if (hasPreFilmOptics) {
                if (preFilmOpticsGlow != nil &&
                    (preFilmOpticsComp.halProxyWidth > 0u || preFilmOpticsComp.bloomProxyWidth > 0u)) {
                    auto comp = preFilmOpticsComp;
                    comp.width = processingWidth;
                    comp.height = processingHeight;
                    comp.rowOffset = 0u;
                    comp.rows = processingHeight;
                    if (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion)) {
                        comp.passFlags |= 2u;
                    }
                    sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
                    if (!dispatchFilmOpticsKernel(activeEnc, context.filmOpticsCompositePipeline, comp,
                        current, 0, next, 0, preFilmOpticsGlow, 0, processingCount)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal precomputed film optics composite pass");
                    }
                    std::swap(current, next);
                }
            } else {
                const auto& opt = renderParams.filmOptics;
                const bool hasHal = opt.halationAmount > 0.0f;
                const bool hasBloom = opt.bloomAmount > 0.0f;
                const auto halGeom = hasHal
                    ? sony2fuji::computeFilmOpticsProxyGeometry(static_cast<int>(processingWidth), static_cast<int>(processingHeight), opt.halationRadius, false, 1024)
                    : sony2fuji::FilmOpticsProxyGeometry{};
                const auto bloomGeom = hasBloom
                    ? sony2fuji::computeFilmOpticsProxyGeometry(static_cast<int>(processingWidth), static_cast<int>(processingHeight), opt.bloomRadius, true, 1024)
                    : sony2fuji::FilmOpticsProxyGeometry{};
                const size_t halPx = hasHal ? size_t(halGeom.proxyWidth) * size_t(halGeom.proxyHeight) : 0u;
                const size_t bloomPx = hasBloom ? size_t(bloomGeom.proxyWidth) * size_t(bloomGeom.proxyHeight) : 0u;
                const size_t halBytes = halPx * sizeof(float);
                const size_t bloomBytes = bloomPx * 3u * sizeof(float);
                // 256-byte offset alignment keeps setBuffer:offset: valid across both Apple Silicon and Intel/AMD Metal GPUs.
                const size_t bloomOffsetBytes = (hasHal && hasBloom) ? ((halBytes + 255u) & ~size_t(255u)) : 0u;
                const size_t glowBytes = hasBloom ? (bloomOffsetBytes + bloomBytes) : halBytes;
                const size_t scratchBytes = std::max(halBytes, bloomBytes);
                if (glowBytes > budget || scratchBytes > budget) {
                    return failWith(sony2fuji::GpuFailureKind::Unsupported,
                        sony2fuji::GpuBackendFault::UnsupportedCapability,
                        "Film optics proxy buffer exceeds Metal buffer limit");
                }
                id<MTLBuffer> glowBuf = session ? acquireMetalBuffer(context.device, session->foGlowBuf, glowBytes, budget)
                                                : makeBuffer(context.device, glowBytes);
                id<MTLBuffer> excessBuf = session ? acquireMetalBuffer(context.device, session->foExcessBuf, scratchBytes, budget)
                                                  : makeBuffer(context.device, scratchBytes);
                id<MTLBuffer> tmpBuf = session ? acquireMetalBuffer(context.device, session->foTmpBuf, scratchBytes, budget)
                                               : makeBuffer(context.device, scratchBytes);
                id<MTLBuffer> coreBuf = session ? acquireMetalBuffer(context.device, session->foCoreBuf, scratchBytes, budget)
                                                : makeBuffer(context.device, scratchBytes);
                if (!glowBuf || !excessBuf || !tmpBuf || !coreBuf) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal film optics proxy buffers");
                }
                auto encodeResidentProxy = [&](bool isBloom, float thresh, const sony2fuji::FilmOpticsProxyGeometry& geom,
                                               size_t dstGlowOffset) -> bool {
                    const uint32_t outW = static_cast<uint32_t>(geom.proxyWidth);
                    const uint32_t outH = static_cast<uint32_t>(geom.proxyHeight);
                    const uint32_t ch = isBloom ? 3u : 1u;
                    const size_t totalPx = size_t(outW) * size_t(outH);
                    sony2fuji::FilmOpticsGpuParams dp{};
                    dp.width = processingWidth; dp.height = processingHeight;
                    dp.proxyWidth = outW; dp.proxyHeight = outH;
                    dp.rows = outH;
                    dp.channelCount = ch;
                    dp.srcRowOffset = 0u;
                    dp.dstProxyRowOffset = 0u;
                    dp.halationThresholdNorm = thresh;
                    dp.bloomThresholdNorm = thresh;
                    if (!dispatchFilmOpticsKernel(activeEnc, context.filmOpticsDownsamplePipeline, dp,
                        current, 0, excessBuf, 0, nil, 0, totalPx)) {
                        return false;
                    }
                    sony2fuji::FilmOpticsGpuParams p1{};
                    p1.proxyWidth = outW; p1.proxyHeight = outH;
                    p1.blurRadiusPx = static_cast<uint32_t>(geom.coreRadiusPx);
                    p1.channelCount = ch; p1.passFlags = 0u;
                    p1.proxySigma = geom.coreSigma; p1.coreWeight = 0.40f; p1.tailWeight = 0.60f;
                    sony2fuji::FilmOpticsGpuParams p2{};
                    p2.proxyWidth = outW; p2.proxyHeight = outH;
                    p2.blurRadiusPx = static_cast<uint32_t>(geom.tailRadiusPx);
                    p2.channelCount = ch; p2.passFlags = 1u;
                    p2.proxySigma = geom.tailSigma; p2.coreWeight = 0.40f; p2.tailWeight = 0.60f;
                    return dispatchFilmOpticsKernel(activeEnc, context.filmOpticsBlurHPipeline, p1,
                               excessBuf, 0, tmpBuf, 0, nil, 0, totalPx) &&
                           dispatchFilmOpticsKernel(activeEnc, context.filmOpticsBlurVPipeline, p1,
                               tmpBuf, 0, coreBuf, 0, context.filmOpticsDummyBuffer, 0, totalPx) &&
                           dispatchFilmOpticsKernel(activeEnc, context.filmOpticsBlurHPipeline, p2,
                               coreBuf, 0, tmpBuf, 0, nil, 0, totalPx) &&
                           dispatchFilmOpticsKernel(activeEnc, context.filmOpticsBlurVPipeline, p2,
                               tmpBuf, 0, glowBuf, dstGlowOffset, coreBuf, 0, totalPx);
                };
                if ((hasHal && !encodeResidentProxy(false, sony2fuji::filmOpticsThresholdNorm(opt.halationThreshold), halGeom, 0u)) ||
                    (hasBloom && !encodeResidentProxy(true, sony2fuji::filmOpticsThresholdNorm(opt.bloomThreshold), bloomGeom, bloomOffsetBytes))) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal resident film optics proxy passes");
                }
                sony2fuji::FilmOpticsGpuParams comp{};
                comp.width = processingWidth;
                comp.height = processingHeight;
                comp.rowOffset = 0u;
                comp.rows = processingHeight;
                comp.halProxyWidth = static_cast<uint32_t>(halGeom.proxyWidth);
                comp.halProxyHeight = static_cast<uint32_t>(halGeom.proxyHeight);
                comp.bloomProxyWidth = static_cast<uint32_t>(bloomGeom.proxyWidth);
                comp.bloomProxyHeight = static_cast<uint32_t>(bloomGeom.proxyHeight);
                comp.bloomOffsetFloats = static_cast<uint32_t>(bloomOffsetBytes / sizeof(float));
                comp.halationAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.halationAmount);
                comp.halationHueNorm = sony2fuji::filmOpticsHueNorm(opt.halationHue);
                comp.bloomAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.bloomAmount);
                comp.passFlags = sony2fuji::usesSceneGamutCompression(renderParams.processingVersion) ? 2u : 0u;
                sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
                if (!dispatchFilmOpticsKernel(activeEnc, context.filmOpticsCompositePipeline, comp,
                    current, 0, next, 0, glowBuf, 0, processingCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal film optics composite pass");
                }
                std::swap(current, next);
            }
        }

        if (sharpenV2Active) {
            auto spSharp = makeBaseSp();
            sony2fuji::fillSpatialSharpenV2Params(renderParams.sharpening, renderParams.sharpenV2, spSharp,
                sony2fuji::usesSceneGamutCompression(renderParams.processingVersion));
            sony2fuji::fillSpatialGaussianWeights(sharpSigma, 9, spSharp);
            if (!dispatchSpatialKernel(activeEnc, context.sharpenPrepHPipeline, spSharp, current, aux1, current, dummyFieldBuffer) ||
                !dispatchSpatialKernel(activeEnc, context.sharpenPrepVPipeline, spSharp, aux1, aux2, aux1, dummyFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal sharpen v2 prep pass");
            }
            id<MTLBuffer> sharpenAux = aux2;
            auto spApply = spSharp;
            if (sharpMaskRadius > 0u) {
                auto spMask = spSharp;
                sony2fuji::fillSpatialGaussianWeights(0.5f * sharpSigma, 5, spMask);
                if (!dispatchSpatialKernel(activeEnc, context.sharpenMaskHPipeline, spMask, aux2, aux1, aux2, dummyFieldBuffer)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal sharpen v2 mask pass");
                }
                sharpenAux = aux1;
                spApply = spMask;
            }
            if (!dispatchSpatialKernel(activeEnc, context.sharpenApplyPipeline, spApply, current, next, sharpenAux, dummyFieldBuffer)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal sharpen v2 apply pass");
            }
            std::swap(current, next);
        } else if (renderParams.sharpening > 0.0f) {
            if (!runPhotoStage(context.sharpenPipeline, nil)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal sharpen pass");
            }
        }

        if (renderParams.effects.active()) {
            float effRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
            sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, effRoiRect);
            const uint32_t effFullW = renderParams.roiMap.active()
                ? static_cast<uint32_t>(renderParams.roiMap.fullWidth) : 0u;
            const uint32_t effFullH = renderParams.roiMap.active()
                ? static_cast<uint32_t>(renderParams.roiMap.fullHeight) : 0u;
            auto fxOpts = renderParams.effects;
            if (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion)) {
                fxOpts.grainFormatPreset = static_cast<sony2fuji::GrainFormatPreset>(
                    static_cast<uint32_t>(fxOpts.grainFormatPreset) | 0x80000000u);
            }
            const PhotoEffectsParams values{
                processingWidth, processingHeight, fxOpts, 0u, processingHeight,
                effFullW, effFullH, effRoiRect[0], effRoiRect[1], effRoiRect[2], effRoiRect[3]
            };
            if (!dispatchEffectsKernel(activeEnc, context.effectsPipeline, values, current, next, processingCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal photo effects pass");
            }
            std::swap(current, next);
        }

        auto pickDstBuffer = [&](id<MTLBuffer> avoidBuf, size_t needBytes) -> id<MTLBuffer> {
            if (workA && workA != avoidBuf && workA.length >= needBytes) return workA;
            if (workB && workB != avoidBuf && workB.length >= needBytes) return workB;
            if (session && session->resizeOut != avoidBuf) {
                return acquireMetalBuffer(context.device, session->resizeOut, needBytes, budget);
            }
            if (session && session->geomOut != avoidBuf) {
                return acquireMetalBuffer(context.device, session->geomOut, needBytes, budget);
            }
            return makeBuffer(context.device, needBytes);
        };

        id<MTLBuffer> finalBuf = current;
        uint32_t curW = processingWidth;
        uint32_t curH = processingHeight;
        if (doGeom) {
            id<MTLBuffer> gDst = (finalBuf != workB && workB && workB.length >= geomBytes)
                ? workB
                : (session ? acquireMetalBuffer(context.device, session->geomOut, geomBytes, budget)
                           : makeBuffer(context.device, geomBytes));
            if (!gDst) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal geometry output buffer");
            }
            if (!dispatch1D(activeEnc, context.geometryTransformPipeline, geomParams,
                    {finalBuf, gDst}, geomCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU geometry pass");
            }
            finalBuf = gDst;
            curW = geomW;
            curH = geomH;
            outcome.appliedGeometry = true;
        } else if (renderParams.applyGeometryOnGpu) {
            outcome.appliedGeometry = true;
        }

        if (curW != targetWidth || curH != targetHeight) {
            id<MTLBuffer> rDst = pickDstBuffer(finalBuf, dstBytes);
            if (!rDst) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal output resize buffer");
            }
            auto resize = makeParams(curW, curH, targetWidth, targetHeight,
                toSRGB, toFGamut, renderParams, nullptr, lutStrength, false);
            resize.srcRowOffset = 0u; resize.dstRowOffset = 0u;
            resize.srcRows = curH; resize.dstRows = targetHeight;
            if (!dispatchPhotoKernel(activeEnc, context.resizePipeline, resize, finalBuf, rDst, nil, targetCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal output resize pass");
            }
            finalBuf = rDst;
        }

        if (renderParams.applyOutputSharpeningOnGpu) {
            float osStrength = 0.0f;
            switch (renderParams.outputSharpening) {
                case sony2fuji::OutputSharpening::Low: osStrength = 0.20f; break;
                case sony2fuji::OutputSharpening::Standard: osStrength = 0.40f; break;
                case sony2fuji::OutputSharpening::High: osStrength = 0.70f; break;
                case sony2fuji::OutputSharpening::Off: osStrength = 0.0f; break;
            }
            if (osStrength > 0.0f && targetWidth > 1u && targetHeight > 1u) {
                id<MTLBuffer> sDst = pickDstBuffer(finalBuf, dstBytes);
                if (!sDst) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal output sharpening buffer");
                }
                const uint32_t tgBits = (workParams.targetGamut & 0x3u) << 28;
                const uint32_t osFlags = 3u | (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion) ? 0x80000000u : 0u) | tgBits;
                const OutputPostGpuParams osp{targetWidth, targetHeight, osStrength, osFlags};
                if (!dispatch1D(activeEnc, context.outputSharpen3x3Pipeline, osp, {finalBuf, sDst}, targetCount)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal GPU output sharpening pass");
                }
                finalBuf = sDst;
            }
            outcome.appliedOutputSharpening = true;
        }

        id<MTLBuffer> u8Buf = nil;
        sony2fuji::MetalImageStatsJob statsJob;
        if (surfaceTexture != nil) {
            if (!ensureEncoder()) return false;
            const OutputPostGpuParams qp{targetWidth, targetHeight, 0.0f, 4u};
            [activeEnc setComputePipelineState:context.quantizeTpdfTexturePipeline];
            [activeEnc setBytes:&qp length:sizeof(qp) atIndex:0];
            [activeEnc setBuffer:finalBuf offset:0 atIndex:1];
            [activeEnc setTexture:surfaceTexture atIndex:0];
            const NSUInteger maxT = std::max<NSUInteger>(
                1, context.quantizeTpdfTexturePipeline.maxTotalThreadsPerThreadgroup);
            const NSUInteger tx = std::min<NSUInteger>(16, maxT);
            const NSUInteger ty = std::max<NSUInteger>(1, std::min<NSUInteger>(16, maxT / tx));
            [activeEnc dispatchThreadgroups:MTLSizeMake((targetWidth + tx - 1) / tx, (targetHeight + ty - 1) / ty, 1)
                      threadsPerThreadgroup:MTLSizeMake(tx, ty, 1)];
            if (renderParams.gpuStats != nullptr && renderParams.gpuStats->output != nullptr &&
                (renderParams.gpuStats->computeHistogram || renderParams.gpuStats->computeClipping)) {
                [activeEnc endEncoding];
                activeEnc = nil;
                if (!sony2fuji::encodeImageStatsMetalTexture(
                        (__bridge void*)context.device,
                        (__bridge void*)activeCmd,
                        (__bridge void*)surfaceTexture,
                        targetWidth,
                        targetHeight,
                        renderParams.gpuStats->computeClipping,
                        statsJob)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal GPU surface stats pass");
                }
            }
        } else if (renderParams.directOutBuffer != nullptr) {
            u8Buf = session
                ? acquireMetalBuffer(context.device, session->uint8Out, directUint8Bytes, budget)
                : makeBuffer(context.device, directUint8Bytes);
            if (!u8Buf) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal GPU uint8 output buffer");
            }
            const uint32_t tgBits = (workParams.targetGamut & 0x3u) << 28;
            const OutputPostGpuParams qp{targetWidth, targetHeight, 0.0f, directChannels | tgBits};
            if (!dispatch1D(activeEnc, context.quantizeTpdfUint8Pipeline, qp, {finalBuf, u8Buf}, targetCount)) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal GPU TPDF uint8 quantization pass");
            }
        }

        if (!flushCommand(!dcpChecked)) return false;
        sony2fuji::checkProcessingCancellation();
        if (renderParams.intent != sony2fuji::RenderIntent::Preview) {
            if (builtGpuDehaze && renderParams.dehazeCache && builtDehazeKey != 0 && dehazeFieldBuffer != nil) {
                const size_t atmoCount = static_cast<size_t>(builtDehazeAw) * static_cast<size_t>(builtDehazeAh);
                const auto* ptr = static_cast<const float*>(dehazeFieldBuffer.contents);
                auto& dc = *renderParams.dehazeCache;
                dc.processingVersion = renderParams.processingVersion;
                dc.fingerprint = builtDehazeKey;
                dc.sourceWidth = diagSrcW;
                dc.sourceHeight = diagSrcH;
                dc.workingWidth = static_cast<int>(processingWidth);
                dc.workingHeight = static_cast<int>(processingHeight);
                dc.width = static_cast<int>(builtDehazeAw);
                dc.height = static_cast<int>(builtDehazeAh);
                dc.slope.assign(ptr, ptr + atmoCount);
                dc.intercept.assign(ptr + atmoCount, ptr + 2u * atmoCount);
                dc.variance.assign(ptr + 2u * atmoCount, ptr + 3u * atmoCount);
                dc.airlight = RGB(ptr[3u * atmoCount], ptr[3u * atmoCount + 1u], ptr[3u * atmoCount + 2u]);
            }
            if (builtGpuClarity && renderParams.clarityCache && builtClarityKey != 0 && clarityFieldBuffer != nil) {
                const size_t atmoCount = static_cast<size_t>(builtClarityAw) * static_cast<size_t>(builtClarityAh);
                const auto* ptr = static_cast<const float*>(clarityFieldBuffer.contents);
                auto& cc = *renderParams.clarityCache;
                cc.version = renderParams.processingVersion;
                cc.fingerprint = builtClarityKey;
                cc.sourceWidth = diagSrcW;
                cc.sourceHeight = diagSrcH;
                cc.workingWidth = static_cast<int>(processingWidth);
                cc.workingHeight = static_cast<int>(processingHeight);
                cc.width = static_cast<int>(builtClarityAw);
                cc.height = static_cast<int>(builtClarityAh);
                cc.medium.assign(ptr, ptr + atmoCount);
                cc.residual.assign(ptr + atmoCount, ptr + 2u * atmoCount);
            }
        }
        if (surfaceTexture != nil) {
            if (statsJob.impl) {
                sony2fuji::ImageStats statsResult;
                if (!sony2fuji::readImageStatsMetalJob(statsJob, statsResult)) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to read Metal GPU surface stats result");
                }
                *renderParams.gpuStats->output = std::move(statsResult);
                renderParams.gpuStats->computed = true;
                renderParams.gpuStats->clippingComputed = renderParams.gpuStats->computeClipping;
            }
            outcome.appliedGeometry = true;
            outcome.appliedOutputSharpening = true;
            outcome.wroteDirectBuffer = true;
        } else if (u8Buf && renderParams.directOutBuffer != nullptr) {
            std::unique_ptr<void, decltype(&std::free)> hostBytes(std::malloc(directUint8Bytes), std::free);
            if (!hostBytes) {
                return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Out of host memory allocating GPU direct output buffer");
            }
            std::memcpy(hostBytes.get(), u8Buf.contents, directUint8Bytes);
            auto* ob = renderParams.directOutBuffer;
            ob->data = hostBytes.release();
            ob->sizeBytes = directUint8Bytes;
            ob->width = targetWidth;
            ob->height = targetHeight;
            ob->strideBytes = static_cast<uint32_t>(static_cast<size_t>(targetWidth) * directChannels);
            ob->format = (directChannels == 4u)
                ? sony2fuji::PixelBufferFormat::RGBA8
                : sony2fuji::PixelBufferFormat::RGB8;
            outcome.appliedGeometry = true;
            outcome.appliedOutputSharpening = true;
            outcome.wroteDirectBuffer = true;
        } else {
            ImageData result(static_cast<int>(targetWidth), static_cast<int>(targetHeight));
            std::memcpy(result.pixels.data(), finalBuf.contents, dstBytes);
            output = std::move(result);
        }
        if (session) session->lastResident = true;
        executedTier = sony2fuji::GpuExecutionTier::Resident;
        return true;
    }

    // 超出单缓冲区预算（如高像素全图或低内存/受限测试设备）时，回退至有界分带路径。
    // 仍复用单 encoder 与 setBytes:，并在同尺寸时跳过冗余的 identity resize pass。
    auto buildMetalFilmOpticsGlow = [&](const ImageData& displaySrgb,
                                        const sony2fuji::FilmOpticsOptions& opt,
                                        __strong id<MTLBuffer>& outGlow,
                                        sony2fuji::FilmOpticsGpuParams& outComp) -> bool {
        outGlow = nil;
        outComp = {};
        if (!opt.active()) return true;
        const uint32_t srcW = static_cast<uint32_t>(displaySrgb.width);
        const uint32_t srcH = static_cast<uint32_t>(displaySrgb.height);
        const size_t srcRowBytes = static_cast<size_t>(srcW) * sizeof(RGB);
        const size_t maxSrcRows = budget / srcRowBytes;
        if (maxSrcRows == 0) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Image row exceeds Metal buffer limit");
        }
        auto runProxy = [&](bool isBloom, float thresh, float radiusParam,
                            uint32_t& outW, uint32_t& outH, __strong id<MTLBuffer>& outProxy) -> bool {
            const auto geom = sony2fuji::computeFilmOpticsProxyGeometry(
                displaySrgb.width, displaySrgb.height, radiusParam, isBloom, 1024);
            outW = static_cast<uint32_t>(geom.proxyWidth);
            outH = static_cast<uint32_t>(geom.proxyHeight);
            const uint32_t ch = isBloom ? 3u : 1u;
            const size_t totalPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
            const size_t totalBytes = totalPx * ch * sizeof(float);
            if (totalBytes > budget) {
                return failWith(sony2fuji::GpuFailureKind::Unsupported,
                    sony2fuji::GpuBackendFault::UnsupportedCapability,
                    "Film optics proxy buffer exceeds Metal buffer limit");
            }
            id<MTLBuffer> excess = makeBuffer(context.device, totalBytes);
            id<MTLBuffer> tmp = makeBuffer(context.device, totalBytes);
            id<MTLBuffer> core = makeBuffer(context.device, totalBytes);
            id<MTLBuffer> tail = makeBuffer(context.device, totalBytes);
            if (!excess || !tmp || !core || !tail) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal film optics proxy buffers");
            }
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
                    return failWith(sony2fuji::GpuFailureKind::Unsupported,
                        sony2fuji::GpuBackendFault::UnsupportedCapability,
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
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to allocate Metal film optics downsample band buffer");
                    }
                }
                std::memcpy(bandSrc.contents,
                    displaySrgb.pixels.data() + static_cast<size_t>(batchSrcY0) * srcW,
                    srcSpanBytes);
                sony2fuji::FilmOpticsGpuParams dp{};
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
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to encode Metal film optics downsample pass");
                }
                [enc endEncoding];
                [cmd commit];
                [cmd waitUntilCompleted];
                if (session) ++session->commandBuffers;
                if (cmd.status != MTLCommandBufferStatusCompleted) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Metal film optics downsample command failed");
                }
                pyStart = pyEnd;
            }
            sony2fuji::FilmOpticsGpuParams p1{};
            p1.proxyWidth = outW; p1.proxyHeight = outH;
            p1.blurRadiusPx = static_cast<uint32_t>(geom.coreRadiusPx);
            p1.channelCount = ch; p1.passFlags = 0u;
            p1.proxySigma = geom.coreSigma; p1.coreWeight = 0.40f; p1.tailWeight = 0.60f;
            sony2fuji::FilmOpticsGpuParams p2{};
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
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to encode Metal film optics blur passes");
            }
            [enc endEncoding];
            [cmd commit];
            [cmd waitUntilCompleted];
            if (session) ++session->commandBuffers;
            if (cmd.status != MTLCommandBufferStatusCompleted) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Metal film optics blur command failed");
            }
            outProxy = tail;
            return true;
        };

        const bool hasHal = opt.halationAmount > 0.0f;
        const bool hasBloom = opt.bloomAmount > 0.0f;
        uint32_t halW = 0, halH = 0, bloomW = 0, bloomH = 0;
        id<MTLBuffer> halBuf = nil, bloomBuf = nil;
        if (hasHal && !runProxy(false, sony2fuji::filmOpticsThresholdNorm(opt.halationThreshold), opt.halationRadius, halW, halH, halBuf)) return false;
        if (hasBloom && !runProxy(true, sony2fuji::filmOpticsThresholdNorm(opt.bloomThreshold), opt.bloomRadius, bloomW, bloomH, bloomBuf)) return false;

        if (hasHal && hasBloom) {
            const size_t halBytes = halBuf.length;
            const size_t bloomBytes = bloomBuf.length;
            if (halBytes + bloomBytes > budget) {
                return failWith(sony2fuji::GpuFailureKind::Unsupported,
                    sony2fuji::GpuBackendFault::UnsupportedCapability,
                    "Combined Metal film optics glow buffer exceeds limit");
            }
            outGlow = makeBuffer(context.device, halBytes + bloomBytes);
            if (!outGlow) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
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
        outComp.halationAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.halationAmount);
        outComp.halationHueNorm = sony2fuji::filmOpticsHueNorm(opt.halationHue);
        outComp.bloomAmountNorm = sony2fuji::filmOpticsAmountNorm(opt.bloomAmount);
        return true;
    };

    enum MetalStageMask : uint32_t {
        kStageMatrixBasic = 1u << 0,
        kStageDefringe = 1u << 8,
        kStageBaseLook = 1u << 9,
        kStageConvertDisplayTarget = 1u << 10,
        kStagePreLook = kStageMatrixBasic | kStageDefringe | kStageBaseLook,
        kStageDehaze = 1u << 1,
        kStageTone = 1u << 2,
        kStageNoise = 1u << 3,
        kStageClarity = 1u << 4,
        kStageTexture = 1u << 5,
        kStageFilmOptics = 1u << 6,
        kStagePostOptics = 1u << 7,
        kStagePostClarity = kStageTexture | kStageFilmOptics | kStagePostOptics,
    };

    uint32_t fallbackBasicFieldW = 0;
    uint32_t fallbackBasicFieldH = 0;
    // CPU 建场并上传到 basicFieldBuffer。非前段分带在源图上建场；#933 G4 前段分带（污点修复/局部蒙版）
    // 与 T0 同序，在污点修复（及 DisplayBuffer 校准）之后用单位矩阵在工作图上建场。
    auto uploadCpuBasicField = [&](const RGB* fieldPixels, int fieldW, int fieldH,
                                   const ColorConverter::Matrix3x3& fieldMatrix, const RGB& exposureWb,
                                   bool calibrateBeforeField) -> bool {
        const int srcW = renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : fieldW;
        const int srcH = renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : fieldH;
        const sony2fuji::PreparedCameraCalibration prepCal = sony2fuji::prepareCameraCalibration(renderParams.calibration);
        const sony2fuji::BasicToneV3Field cpuFallbackField = calibrateBeforeField
            ? sony2fuji::buildBasicToneV3Field(fieldPixels, fieldW, fieldH, fieldMatrix, exposureWb,
                +[](const RGB& linear, const void* ctx) -> RGB {
                    return sony2fuji::applyCameraCalibrationPixel(
                        linear, *static_cast<const sony2fuji::PreparedCameraCalibration*>(ctx));
                }, &prepCal, srcW, srcH)
            : sony2fuji::buildBasicToneV3Field(fieldPixels, fieldW, fieldH,
                fieldMatrix, exposureWb, srcW, srcH);
        fallbackBasicFieldW = static_cast<uint32_t>(cpuFallbackField.width);
        fallbackBasicFieldH = static_cast<uint32_t>(cpuFallbackField.height);
        const size_t fieldCount = cpuFallbackField.slope.size();
        const size_t fieldBytes = fieldCount * 2 * sizeof(float);
        basicFieldBuffer = session
            ? acquireMetalBuffer(context.device, session->basicFieldBuf, fieldBytes, budget)
            : makeBuffer(context.device, fieldBytes);
        if (!basicFieldBuffer) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to allocate Metal BasicToneV3 fallback field buffer");
        }
        auto* dstField = static_cast<float*>(basicFieldBuffer.contents);
        for (size_t i = 0; i < fieldCount; ++i) {
            dstField[i * 2] = cpuFallbackField.slope[i];
            dstField[i * 2 + 1] = cpuFallbackField.intercept[i];
        }
        if (renderParams.basicToneFieldBuildCounter) {
            ++(*renderParams.basicToneFieldBuildCounter);
        }
        if (session) {
            session->basicFieldOwner.reset();
            session->basicFieldGpuKey = 0u;
        }
        return true;
    };
    if (buildBasicFieldOnGpu && !hasPreLookLinearStages) {
        const RGB unitWb = renderParams.basicToneGpuUnitWB;
        const float scalarExp = renderParams.basicToneGpuScalarExposure;
        if (!uploadCpuBasicField(inputSpan.pixels, inputSpan.width, inputSpan.height, toSRGB,
                RGB(scalarExp * unitWb.r, scalarExp * unitWb.g, scalarExp * unitWb.b),
                renderParams.basicToneGpuAfterCalibration)) {
            return false;
        }
    }

    // #933 G4 前段分带的矩阵阶段覆盖：[2] 只做矩阵*曝光/白平衡；[4a] 用单位矩阵补校准与 BasicToneV3。
    struct MatrixStageOverride {
        bool identityMatrix = false;
        bool basicTone = false;
        sony2fuji::ColorScienceGpuParams cs{};
    };
    const MatrixStageOverride* matrixStageOverride = nullptr;

    auto runBands = [&](const sony2fuji::GpuSourceSpan& source, ImageData& destination, bool resizeFirst,
                        uint32_t stages, uint32_t resultWidth = 0, uint32_t resultHeight = 0,
                        id<MTLBuffer> filmOpticsGlow = nil, const sony2fuji::FilmOpticsGpuParams* filmOpticsComp = nullptr) -> bool {
        const uint32_t srcWidth = static_cast<uint32_t>(source.width);
        const uint32_t srcHeight = static_cast<uint32_t>(source.height);
        const uint32_t dstWidth = resultWidth ? resultWidth : static_cast<uint32_t>(destination.width);
        const uint32_t dstHeight = resultHeight ? resultHeight : static_cast<uint32_t>(destination.height);
        const uint32_t workWidth = resizeFirst ? dstWidth : srcWidth;
        const uint32_t workHeight = resizeFirst ? dstHeight : srcHeight;
        const bool needsOutputResize = workWidth != dstWidth || workHeight != dstHeight;
        uint32_t halo = 0;
        if ((stages & kStageDefringe) && defringeActive) halo += 3u;
        if ((stages & kStageNoise) && renderParams.noiseReduction > 0.0f) halo += 1u;
        if ((stages & kStageTexture) && textureActive) halo += texRadius;
        if (stages & kStagePostOptics) {
            if (sharpenV2Active) halo += sharpMaskRadius + std::max(sharpRadius, 1u) + 1u;
            else if (renderParams.sharpening > 0.0f) halo += 1u;
        }
        const size_t srcRowBytes = size_t(srcWidth) * sizeof(RGB);
        const size_t workRowBytes = size_t(workWidth) * sizeof(RGB);
        const size_t dstRowBytes = size_t(dstWidth) * sizeof(RGB);
#if TARGET_OS_IPHONE
        const size_t rowCap = std::max(
            budget, static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX)));
#else
        const size_t rowCap = budget;
#endif
        if (srcRowBytes > rowCap || workRowBytes > rowCap || dstRowBytes > rowCap) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Image row exceeds Metal buffer limit");
        }
        const bool inplace = (source.pixels == destination.pixels.data());
        if (inplace && (resizeFirst || srcWidth < dstWidth || srcHeight < dstHeight)) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Invalid inplace Metal band configuration");
        }
        std::vector<RGB> previousRows;
        uint32_t previousFirst = 0, previousEnd = 0;
        const auto range = [](uint32_t row, uint32_t rows, uint32_t src, uint32_t dst, uint32_t padding) {
            // 双线性 kernel 即使权重为零也会读取下一行，同尺寸也必须包含它。
            if (src == dst) return std::pair<uint32_t, uint32_t>{row > padding ? row - padding : 0,
                std::min(src, row + rows + padding + 1)};
            const float scale = dst == 1 ? 0.f : float(src - 1) / float(dst - 1);
            const uint32_t first = uint32_t(float(row) * scale);
            const uint32_t last = uint32_t(float(row + rows - 1) * scale);
            // 多留一行覆盖 CPU 与 GPU 的坐标舍入边界，卷积另加自己的 halo。
            return std::pair<uint32_t, uint32_t>{first > padding + 1 ? first - padding - 1 : 0,
                std::min(src, last + padding + 3)};
        };
        const bool needAux1 = ((stages & kStageTexture) && textureActive) ||
            ((stages & kStagePostOptics) && sharpenV2Active);
        const bool needAux2 = (stages & kStagePostOptics) && sharpenV2Active;
#if TARGET_OS_IPHONE
        const size_t bandBudget = static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX));
        if (bandBudget == 0 || srcRowBytes > bandBudget || workRowBytes > bandBudget || dstRowBytes > bandBudget) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability,
                "Image row exceeds iOS Metal band memory budget");
        }
#else
        size_t bandBudget = sony2fuji::metalSdrBandBytes(
            budget, std::max({srcRowBytes, workRowBytes, dstRowBytes}), halo);
        if (resizeFirst && workHeight > 0 && srcHeight > workHeight) {
            const auto minWork = range(0, 1, workHeight, dstHeight, halo);
            const auto minUpload = range(minWork.first, minWork.second - minWork.first, srcHeight, workHeight, 0);
            const size_t minUploadRows = static_cast<size_t>(minUpload.second - minUpload.first);
            const size_t minUploadBytes = (srcRowBytes > 0 && minUploadRows > budget / srcRowBytes)
                ? budget : minUploadRows * srcRowBytes;
            bandBudget = std::min(budget, std::max(bandBudget, minUploadBytes));
        }
#endif
        // 复用少量固定上限缓冲区，避免桌面 100 MP+ 图片按 1 GiB/缓冲分配最多 6 GiB 驻留内存。
        id<MTLBuffer> uploaded = makeBuffer(context.device, std::min(bandBudget, size_t(srcHeight) * srcRowBytes));
        id<MTLBuffer> a = makeBuffer(context.device, std::min(bandBudget, size_t(workHeight) * workRowBytes));
        id<MTLBuffer> b = resizeFirst ? makeBuffer(context.device, std::min(bandBudget, size_t(workHeight) * workRowBytes)) : uploaded;
        id<MTLBuffer> aux1 = needAux1 ? makeBuffer(context.device, std::min(bandBudget, size_t(workHeight) * workRowBytes)) : nil;
        id<MTLBuffer> aux2 = needAux2 ? makeBuffer(context.device, std::min(bandBudget, size_t(workHeight) * workRowBytes)) : nil;
        id<MTLBuffer> final = needsOutputResize ? makeBuffer(context.device, std::min(bandBudget, size_t(dstHeight) * dstRowBytes)) : nil;
        if (!uploaded || !a || !b || (needsOutputResize && !final) || (needAux1 && !aux1) || (needAux2 && !aux2)) {
            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                sony2fuji::GpuBackendFault::DeviceError,
                "Failed to allocate Metal working buffers");
        }
        for (uint32_t row = 0; row < dstHeight;) {
            // 每带在 waitUntilCompleted 后已同步写回 destination，带顶是安全边界：取消时后续带不再写入，
            // ProcessingCancelled 由 renderPhotoMetal 外层重抛（不吞成 false），调用方丢弃整个输出。
            sony2fuji::checkProcessingCancellation();
            @autoreleasepool {
                uint32_t rows = std::min<size_t>(dstHeight - row, bandBudget / dstRowBytes);
                auto work = range(row, rows, workHeight, dstHeight, halo);
                auto upload = resizeFirst ? range(work.first, work.second - work.first, srcHeight, workHeight, 0) : work;
                while (rows > 1 && (size_t(work.second - work.first) * workRowBytes > bandBudget ||
                       size_t(upload.second - upload.first) * srcRowBytes > bandBudget)) {
                    rows = (rows + 1) / 2;
                    work = range(row, rows, workHeight, dstHeight, halo);
                    upload = resizeFirst ? range(work.first, work.second - work.first, srcHeight, workHeight, 0) : work;
                }
                const size_t uploadBytes = size_t(upload.second - upload.first) * srcRowBytes;
                const size_t workBytesLocal = size_t(work.second - work.first) * workRowBytes;
                const size_t destinationBytes = size_t(rows) * dstRowBytes;
                if (localReport.bandRows == 0u) {
                    localReport.bandRows = rows;
                    localReport.haloRows = halo;
                }
                if (uploadBytes > bandBudget || workBytesLocal > bandBudget) {
                    return failWith(sony2fuji::GpuFailureKind::Unsupported,
                        sony2fuji::GpuBackendFault::UnsupportedCapability,
                        "Image band exceeds Metal buffer limit");
                }
                std::memcpy(uploaded.contents, source.pixels + size_t(upload.first) * srcWidth, uploadBytes);
                if (inplace && upload.first < previousEnd) {
                    if (upload.first < previousFirst) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Invalid inplace Metal overlap");
                    }
                    const size_t count = size_t(previousEnd - upload.first) * srcWidth;
                    std::memcpy(uploaded.contents, previousRows.data() + size_t(upload.first - previousFirst) * srcWidth,
                        count * sizeof(RGB));
                }
                if (inplace) {
                    previousEnd = upload.second;
                    previousFirst = row + rows < dstHeight ?
                        range(row + rows, 1, srcHeight, dstHeight, halo).first : previousEnd;
                    previousFirst = std::min(previousFirst, previousEnd);
                    const auto* original = static_cast<const RGB*>(uploaded.contents);
                    previousRows.assign(original + size_t(previousFirst - upload.first) * srcWidth,
                        original + size_t(previousEnd - upload.first) * srcWidth);
                }
                id<MTLCommandBuffer> command = [context.queue commandBuffer];
                id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
                if (!encoder) {
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to create Metal command encoder");
                }
                auto closeEncoder = [&]() {
                    if (encoder) {
                        [encoder endEncoding];
                        encoder = nil;
                    }
                };
                struct BandEncoderGuard {
                    decltype(closeEncoder)& fn;
                    ~BandEncoderGuard() { fn(); }
                } bandEncoderGuard{closeEncoder};

                if (useDcp) *static_cast<uint32_t*>(invalid.contents) = 0;
                id<MTLBuffer> current = uploaded, next = a;
                if (resizeFirst) {
                    auto rParams = makeParams(srcWidth, srcHeight, workWidth, workHeight,
                        toSRGB, toFGamut, renderParams, nullptr, lutStrength, false);
                    rParams.srcRowOffset = upload.first; rParams.dstRowOffset = work.first;
                    rParams.srcRows = upload.second - upload.first; rParams.dstRows = work.second - work.first;
                    if (!dispatchPhotoKernel(encoder, context.resizePipeline, rParams, current, a, nil,
                        size_t(workWidth) * rParams.dstRows)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal resize pass");
                    }
                    current = a; next = b;
                }
                const uint32_t bandRows = work.second - work.first;
                auto params = makeParams(workWidth, bandRows, dstWidth, dstHeight,
                    toSRGB, toFGamut, renderParams, useLUT ? &cachedLUT : nullptr, lutStrength, true);
                if (buildBasicFieldOnGpu && fallbackBasicFieldW > 0 && fallbackBasicFieldH > 0) {
                    params.basicFieldWidth = fallbackBasicFieldW;
                    params.basicFieldHeight = fallbackBasicFieldH;
                    params.basicToneActive = 1u;
                }
                params.srcRowOffset = work.first;
                params.fullWorkHeight = workHeight;
                auto run = [&](id<MTLComputePipelineState> pipeline, id<MTLTexture> texture,
                               const CachedDcp* stagesDcp = nullptr, id<MTLBuffer> extraBuffer = nil,
                               const void* extraBytes = nullptr, size_t extraBytesLen = 0) {
                    if (!dispatchPhotoKernel(encoder, pipeline, params, current, next, texture,
                        size_t(workWidth) * bandRows, stagesDcp, stagesDcp ? invalid : nil, extraBuffer, extraBytes, extraBytesLen)) return false;
                    std::swap(current, next);
                    return true;
                };
                auto makeBaseSp = [&]() {
                    sony2fuji::SpatialGpuParams sp{};
                    sp.width = workWidth;
                    sp.height = workHeight;
                    sp.rowOffset = work.first;
                    sp.rows = bandRows;
                    sp.srcRowOffset = work.first;
                    sp.auxRowOffset = work.first;
                    sp.bandDims[0] = bandRows;
                    sp.bandDims[1] = bandRows;
                    return sp;
                };
                if ((stages & kStageMatrixBasic) && matrixStageOverride != nullptr) {
                    PhotoParams stageParams = params;
                    if (matrixStageOverride->identityMatrix) {
                        for (int r = 0; r < 3; ++r) {
                            for (int c = 0; c < 3; ++c) stageParams.matrix[r * 3 + c] = (r == c) ? 1.0f : 0.0f;
                        }
                        stageParams.exposureScale = 1.0f;
                        stageParams.wbR = 1.0f;
                        stageParams.wbG = 1.0f;
                        stageParams.wbB = 1.0f;
                    }
                    if (!matrixStageOverride->basicTone) stageParams.basicToneActive = 0u;
                    if (!dispatchPhotoKernel(encoder, context.matrixExposurePipeline, stageParams, current, next, nil,
                            size_t(workWidth) * bandRows, nullptr, nil,
                            basicFieldBuffer ? basicFieldBuffer : dummyFieldBuffer,
                            &matrixStageOverride->cs, sizeof(matrixStageOverride->cs))) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal pre-look matrix/exposure pass");
                    }
                    std::swap(current, next);
                } else if (stages & kStageMatrixBasic) {
                    if (!run(context.matrixExposurePipeline, nil, nullptr, basicFieldBuffer, &csValues, sizeof(csValues))) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal matrix/exposure pass");
                    }
                }
                if ((stages & kStageDefringe) && defringeActive) {
                    auto sp = makeBaseSp();
                    sony2fuji::fillSpatialDefringeParams(renderParams.defringe, sp);
                    if (!dispatchSpatialKernel(encoder, context.defringePipeline, sp,
                                               current, next, current, dummyFieldBuffer)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal defringe pass");
                    }
                    std::swap(current, next);
                }
                if (stages & kStageBaseLook) {
                    if (!run(useDcp ? context.baseDcpPipeline : context.baseLutPipeline,
                             useLUT ? cachedLUT.texture : nil, useDcp ? &cachedDcp : nullptr)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal look pass");
                    }
                }
                if ((stages & kStageConvertDisplayTarget) && params.targetGamut != 0u) {
                    if (!run(context.convertDisplayTargetPipeline, nil)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal display-to-target gamut conversion pass");
                    }
                }
                if ((stages & kStageDehaze) && dehazeActive) {
                    auto sp = dehazeParamsTemplate;
                    sp.width = workWidth;
                    sp.height = workHeight;
                    sp.rowOffset = work.first;
                    sp.rows = bandRows;
                    sp.srcRowOffset = work.first;
                    sp.auxRowOffset = work.first;
                    sp.bandDims[0] = bandRows;
                    sp.bandDims[1] = bandRows;
                    sp.strength = renderParams.atmosphere.dehaze;
                    sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
                    if (!dispatchSpatialKernel(encoder, context.dehazePipeline, sp,
                                               current, next, current, dehazeFieldBuffer)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal dehaze pass");
                    }
                    std::swap(current, next);
                }
                if (stages & kStageTone) {
                    if (!run(context.tonePipeline, nil, nullptr, nil, &csValues, sizeof(csValues))) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal tone pass");
                    }
                }
                if ((stages & kStageNoise) && renderParams.noiseReduction > 0.0f) {
                    if (!run(context.noisePipeline, nil)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal noise reduction pass");
                    }
                }
                if ((stages & kStageClarity) && clarityActive) {
                    auto sp = clarityParamsTemplate;
                    sp.width = workWidth;
                    sp.height = workHeight;
                    sp.rowOffset = work.first;
                    sp.rows = bandRows;
                    sp.srcRowOffset = work.first;
                    sp.auxRowOffset = work.first;
                    sp.bandDims[0] = bandRows;
                    sp.bandDims[1] = bandRows;
                    sp.strength = renderParams.atmosphere.clarity;
                    sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, sp.roiRect);
                    if (!dispatchSpatialKernel(encoder, context.clarityPipeline, sp,
                                               current, next, current, clarityFieldBuffer)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal clarity pass");
                    }
                    std::swap(current, next);
                }
                if ((stages & kStageTexture) && textureActive) {
                    auto sp = makeBaseSp();
                    sp.strength = renderParams.atmosphere.texture;
                    sony2fuji::fillSpatialGaussianWeights(texSigma, 12, sp);
                    if (!dispatchSpatialKernel(encoder, context.textureBlurHPipeline, sp,
                                               current, aux1, current, dummyFieldBuffer) ||
                        !dispatchSpatialKernel(encoder, context.textureApplyVPipeline, sp,
                                               current, next, aux1, dummyFieldBuffer)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal texture pass");
                    }
                    std::swap(current, next);
                }
                if ((stages & kStageFilmOptics) && renderParams.filmOptics.active() &&
                    filmOpticsGlow != nil && filmOpticsComp != nullptr) {
                    auto comp = *filmOpticsComp;
                    comp.width = workWidth;
                    comp.height = workHeight;
                    comp.rowOffset = work.first;
                    comp.rows = bandRows;
                    if (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion)) {
                        comp.passFlags |= 2u;
                    }
                    sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, comp.roiRect);
                    if (!dispatchFilmOpticsKernel(encoder, context.filmOpticsCompositePipeline, comp,
                        current, 0, next, 0, filmOpticsGlow, 0, size_t(workWidth) * bandRows)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal film optics composite pass");
                    }
                    std::swap(current, next);
                }
                if (stages & kStagePostOptics) {
                    if (sharpenV2Active) {
                        auto spSharp = makeBaseSp();
                        sony2fuji::fillSpatialSharpenV2Params(renderParams.sharpening, renderParams.sharpenV2, spSharp,
                            sony2fuji::usesSceneGamutCompression(renderParams.processingVersion));
                        sony2fuji::fillSpatialGaussianWeights(sharpSigma, 9, spSharp);
                        if (!dispatchSpatialKernel(encoder, context.sharpenPrepHPipeline, spSharp,
                                                   current, aux1, current, dummyFieldBuffer) ||
                            !dispatchSpatialKernel(encoder, context.sharpenPrepVPipeline, spSharp,
                                                   aux1, aux2, aux1, dummyFieldBuffer)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal sharpen v2 prep pass");
                        }
                        id<MTLBuffer> sharpenAux = aux2;
                        auto spApply = spSharp;
                        if (sharpMaskRadius > 0u) {
                            auto spMask = spSharp;
                            sony2fuji::fillSpatialGaussianWeights(0.5f * sharpSigma, 5, spMask);
                            if (!dispatchSpatialKernel(encoder, context.sharpenMaskHPipeline, spMask,
                                                       aux2, aux1, aux2, dummyFieldBuffer)) {
                                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                    sony2fuji::GpuBackendFault::DeviceError,
                                    "Failed to encode Metal sharpen v2 mask pass");
                            }
                            sharpenAux = aux1;
                            spApply = spMask;
                        }
                        if (!dispatchSpatialKernel(encoder, context.sharpenApplyPipeline, spApply,
                                                   current, next, sharpenAux, dummyFieldBuffer)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal sharpen v2 apply pass");
                        }
                        std::swap(current, next);
                    } else if (renderParams.sharpening > 0.0f) {
                        if (!run(context.sharpenPipeline, nil)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal sharpen pass");
                        }
                    }
                    if (renderParams.effects.active()) {
                        float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
                        sony2fuji::fillRoiNormalizedRect(renderParams.roiMap, roiRect);
                        const uint32_t effFullW = renderParams.roiMap.active()
                            ? static_cast<uint32_t>(renderParams.roiMap.fullWidth) : 0u;
                        const uint32_t effFullH = renderParams.roiMap.active()
                            ? static_cast<uint32_t>(renderParams.roiMap.fullHeight) : 0u;
                        auto fxOpts = renderParams.effects;
                        if (sony2fuji::usesSceneGamutCompression(renderParams.processingVersion)) {
                            fxOpts.grainFormatPreset = static_cast<sony2fuji::GrainFormatPreset>(
                                static_cast<uint32_t>(fxOpts.grainFormatPreset) | 0x80000000u);
                        }
                        const PhotoEffectsParams values{
                            workWidth, workHeight, fxOpts, work.first, bandRows,
                            effFullW, effFullH, roiRect[0], roiRect[1], roiRect[2], roiRect[3]
                        };
                        if (!dispatchEffectsKernel(encoder, context.effectsPipeline, values,
                            current, next, size_t(workWidth) * bandRows)) {
                            return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                                sony2fuji::GpuBackendFault::DeviceError,
                                "Failed to encode Metal photo effects pass");
                        }
                        std::swap(current, next);
                    }
                }
                if (needsOutputResize) {
                    auto resize = makeParams(workWidth, workHeight, dstWidth, dstHeight,
                        toSRGB, toFGamut, renderParams, nullptr, lutStrength, false);
                    resize.srcRowOffset = work.first; resize.dstRowOffset = row;
                    resize.srcRows = bandRows; resize.dstRows = rows;
                    if (!dispatchPhotoKernel(encoder, context.resizePipeline, resize,
                        current, final, nil, size_t(dstWidth) * rows)) {
                        return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to encode Metal output resize pass");
                    }
                }
                closeEncoder();
                [command commit];
                [command waitUntilCompleted];
                if (session) ++session->commandBuffers;
                if (command.status != MTLCommandBufferStatusCompleted ||
                    (useDcp && *static_cast<const uint32_t*>(invalid.contents) != 0)) {
                    const char* detail = command.error ? command.error.localizedDescription.UTF8String : nullptr;
                    return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                        sony2fuji::GpuBackendFault::DeviceError,
                        detail && *detail ? detail : "Metal command buffer execution failed");
                }
                if (needsOutputResize) {
                    std::memcpy(destination.pixels.data() + size_t(row) * dstWidth, final.contents, destinationBytes);
                } else {
                    const RGB* bandOut = static_cast<const RGB*>(current.contents) + size_t(row - work.first) * dstWidth;
                    std::memcpy(destination.pixels.data() + size_t(row) * dstWidth, bandOut, destinationBytes);
                }
                row += rows;
            }
        }
        destination.width = dstWidth; destination.height = dstHeight;
        destination.pixels.resize(size_t(dstWidth) * dstHeight);
        return true;
    };

    // #933 G4：T2 前段分带（污点修复与局部蒙版）。带上限与 runBands 同口径（桌面 32 MiB、iOS 整个预算），
    // 再按 halo 抬高到至少装下上下 halo + 32 输出行，且不超过单缓冲预算。
#if TARGET_OS_IPHONE
    const size_t preLookBaseBandBytes = static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX));
    sony2fuji::prelook_bands::BandLimits preLookLimits;
    preLookLimits.baseBandBytes = preLookBaseBandBytes;
    preLookLimits.maxBufferBytes = static_cast<size_t>(std::min<uint64_t>(iosBudget.maxBufferBytes, SIZE_MAX));
#else
    const size_t preLookBaseBandBytes = std::min(budget, sony2fuji::kMetalDesktopBandBytes);
    sony2fuji::prelook_bands::BandLimits preLookLimits;
    preLookLimits.baseBandBytes = preLookBaseBandBytes;
    preLookLimits.maxBufferBytes = budget;
#endif
    preLookLimits.dispatchLimit = UINT32_MAX;
    preLookLimits.backendName = "Metal";
    auto commitBandCommand = [&](id<MTLCommandBuffer> command) {
        [command commit];
        [command waitUntilCompleted];
        if (session) ++session->commandBuffers;
        if (command.status != MTLCommandBufferStatusCompleted) {
            const char* detail = command.error ? command.error.localizedDescription.UTF8String : nullptr;
            throw std::runtime_error(detail && *detail ? detail : "Metal pre-look band command buffer failed");
        }
    };
    auto makeBandBuffer = [&](size_t bytes) -> id<MTLBuffer> {
        id<MTLBuffer> buffer = makeBuffer(context.device, bytes);
        if (!buffer) throw std::bad_alloc();
        return buffer;
    };
    auto runSpotHealBandedMetal = [&](ImageData& work, const std::vector<sony2fuji::ResolvedSpotHealItem>& resolved) {
        if (!context.spotHealApplyPipeline) {
            throw sony2fuji::GpuCapabilityLimitError("Metal spot heal pipeline unavailable");
        }
        id<MTLBuffer> bandSrc = nil;
        id<MTLBuffer> bandDst = nil;
        size_t bandCap = 0u;
        sony2fuji::prelook_bands::runSpotHealBanded(work, resolved, renderParams, preLookLimits,
            [&](const sony2fuji::prelook_bands::SpotHealBandJob& job) {
                @autoreleasepool {
                    const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
                    if (!bandSrc || bandCap < job.capacityPixels) {
                        bandSrc = nil;
                        bandDst = nil;
                        bandSrc = makeBandBuffer(job.capacityPixels * sizeof(RGB));
                        bandDst = makeBandBuffer(job.capacityPixels * sizeof(RGB));
                        bandCap = job.capacityPixels;
                    }
                    std::memcpy(bandSrc.contents, job.source, bandPixels * sizeof(RGB));
                    const auto& packed = *job.packed;
                    id<MTLBuffer> descBuf = makeBandBuffer(packed.descWords.size() * sizeof(uint32_t));
                    std::memcpy(descBuf.contents, packed.descWords.data(), packed.descWords.size() * sizeof(uint32_t));
                    const bool hasAux = !packed.auxPixels.empty();
                    id<MTLBuffer> auxBuf = dummyFieldBuffer;
                    if (hasAux) {
                        auxBuf = makeBandBuffer(packed.auxPixels.size() * sizeof(float));
                        std::memcpy(auxBuf.contents, packed.auxPixels.data(), packed.auxPixels.size() * sizeof(float));
                    }
                    sony2fuji::SpatialGpuParams sp{};
                    sp.width = job.width;
                    sp.height = job.bandRows;
                    sp.stage = 0u;
                    sp.flags[0] = 3u;
                    sp.flags[1] = hasAux ? 1u : 0u;
                    sp.bandDims[0] = job.item->bboxX0;
                    sp.bandDims[1] = job.item->bboxY0;
                    sp.bandDims[2] = job.item->bboxX1;
                    sp.bandDims[3] = job.item->bboxY1;
                    const NSUInteger tg = std::min<NSUInteger>(256u, context.spotHealApplyPipeline.maxTotalThreadsPerThreadgroup);
                    if (tg == 0u) throw std::runtime_error("Metal Spot Heal pipeline reported zero threadgroup width");
                    id<MTLCommandBuffer> command = [context.queue commandBuffer];
                    id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
                    if (!encoder) throw std::runtime_error("Failed to create Metal Spot Heal band encoder");
                    const NSUInteger groups = (static_cast<NSUInteger>(bandPixels) + tg - 1u) / tg;
                    const bool encoded = dispatchGroups(encoder, context.spotHealApplyPipeline, sp,
                        {bandSrc, bandDst, descBuf, auxBuf}, groups, tg);
                    [encoder endEncoding];
                    if (!encoded) throw std::runtime_error("Failed to encode Metal Spot Heal band pass");
                    commitBandCommand(command);
                    std::memcpy(job.out,
                        static_cast<const RGB*>(bandDst.contents) + static_cast<size_t>(job.outRowOffset) * job.width,
                        static_cast<size_t>(job.outRows) * job.width * sizeof(RGB));
                }
            });
    };
    auto runLocalMasksBandedMetal = [&](ImageData& work) {
        if (!context.localMasksExecutePipeline) {
            throw sony2fuji::GpuCapabilityLimitError("Metal local masks pipeline unavailable");
        }
        id<MTLBuffer> ping = nil, pong = nil, work0 = nil, work1 = nil, aux = nil;
        size_t cap = 0u;
        sony2fuji::prelook_bands::runLocalMasksBanded(work, renderParams, preLookLimits,
            [&](const sony2fuji::prelook_bands::LocalMaskBandJob& job) {
                @autoreleasepool {
                    const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
                    if (!ping || cap < job.capacityPixels) {
                        ping = nil; pong = nil; work0 = nil; work1 = nil; aux = nil;
                        ping = makeBandBuffer(job.capacityPixels * sizeof(RGB));
                        pong = makeBandBuffer(job.capacityPixels * sizeof(RGB));
                        cap = job.capacityPixels;
                    }
                    if (job.spatial && !work0) {
                        work0 = makeBandBuffer(cap * sizeof(RGB));
                        work1 = makeBandBuffer(cap * sizeof(RGB));
                        aux = makeBandBuffer(cap * sizeof(RGB));
                    } else if (!job.spatial && work0) {
                        work0 = nil;
                        work1 = nil;
                        aux = nil;
                    }
                    std::memcpy(ping.contents, job.source, bandPixels * sizeof(RGB));
                    const auto& words = job.pack->words;
                    id<MTLBuffer> descBuf = makeBandBuffer(words.size() * sizeof(uint32_t));
                    std::memcpy(descBuf.contents, words.data(), words.size() * sizeof(uint32_t));
                    id<MTLCommandBuffer> command = [context.queue commandBuffer];
                    id<MTLComputeCommandEncoder> encoder = command ? [command computeCommandEncoder] : nil;
                    if (!encoder) throw std::runtime_error("Failed to create Metal local masks band encoder");
                    id<MTLBuffer> current = ping;
                    id<MTLBuffer> next = pong;
                    const char* error = encodeMetalLocalMaskLayers(encoder, context, *job.pack, job.layerBegin,
                        job.layerEnd, job.width, job.bandRows, descBuf, current, next, work0, work1, aux);
                    [encoder endEncoding];
                    if (error) throw std::runtime_error(error);
                    commitBandCommand(command);
                    std::memcpy(job.out,
                        static_cast<const RGB*>(current.contents) + static_cast<size_t>(job.outRowOffset) * job.width,
                        static_cast<size_t>(job.outRows) * job.width * sizeof(RGB));
                }
            });
    };
    // [2] 矩阵*曝光/白平衡 -> [3] 污点修复 -> [4a] 校准与 BasicToneV3（与 T0 同序）-> [4b] Analog 扩散
    // -> [4c] 去紫边 -> [4d] 局部蒙版 -> 胶片模拟或基础外观。完成后 work 与 kStagePreLook 的输出同义。
    auto runPreLookBanded = [&](ImageData& work) -> bool {
        if (session) {
            session->releasePreLookResidentOverlap();
            if (sourceRevision == 0 || sourceRevision != session->sourceRevision ||
                inputWidth != session->sourceWidth || inputHeight != session->sourceHeight) {
                session->releaseSourceCache();
            }
        }
        struct OverrideReset {
            const MatrixStageOverride*& ref;
            ~OverrideReset() { ref = nullptr; }
        } overrideReset{matrixStageOverride};
        MatrixStageOverride stageOverride;
        matrixStageOverride = &stageOverride;
        if (!runBands(inputSpan, work, earlyResize, kStageMatrixBasic)) return false;
        try {
            if (spotHealActive) {
                std::vector<sony2fuji::ResolvedSpotHealItem> localResolved;
                const float expScale = std::exp2(renderParams.exposureEV) * renderParams.brightness;
                const RGB expWb(expScale * renderParams.relativeWB.r, expScale * renderParams.relativeWB.g,
                    expScale * renderParams.relativeWB.b);
                const auto* resolvedPtr = sony2fuji::prelook_bands::resolveSpotHealItems(
                    inputSpan, toSRGB, expWb, renderParams, localResolved);
                if (resolvedPtr) runSpotHealBandedMetal(work, *resolvedPtr);
            }
            static const ColorConverter::Matrix3x3 identityMatrix{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
            const bool hasCalib = (csValues.csFlags[0] & 1u) != 0u;
            const bool basicToneOn = buildBasicFieldOnGpu ||
                (renderParams.basicV3 && renderParams.basicTone.active() &&
                 renderParams.basicToneField && !renderParams.basicToneField->empty());
            sony2fuji::ColorScienceGpuParams csNoCalib = csValues;
            csNoCalib.csFlags[0] = 0u;
            auto runMatrixPass = [&](bool basicTone, const sony2fuji::ColorScienceGpuParams& cs) -> bool {
                stageOverride.identityMatrix = true;
                stageOverride.basicTone = basicTone;
                stageOverride.cs = cs;
                return runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageMatrixBasic);
            };
            if (renderParams.basicToneGpuAfterCalibration) {
                if (hasCalib && !runMatrixPass(false, csValues)) return false;
                if (buildBasicFieldOnGpu && !uploadCpuBasicField(work.pixels.data(), work.width, work.height,
                        identityMatrix, RGB(1.0f, 1.0f, 1.0f), false)) return false;
                if (basicToneOn && !runMatrixPass(true, csNoCalib)) return false;
            } else {
                if (buildBasicFieldOnGpu && !uploadCpuBasicField(work.pixels.data(), work.width, work.height,
                        identityMatrix, RGB(1.0f, 1.0f, 1.0f), false)) return false;
                if ((hasCalib || basicToneOn) && !runMatrixPass(true, csValues)) return false;
            }
            matrixStageOverride = nullptr;
            if (analogActive && renderParams.analog.diffusionEnabled) {
                id<MTLBuffer> analogLinear = makeBuffer(context.device, workBytes);
                if (!analogLinear) {
                    return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal RawLab Analog linear buffer");
                }
                std::memcpy(analogLinear.contents, work.pixels.data(), workBytes);
                const auto st = sony2fuji::runAnalogDiffusionMetal(
                    (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)analogLinear,
                    work.width, work.height, diagSrcW, diagSrcH, renderParams.roiMap,
                    renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, analogPurpose);
                if (!mapAnalogGpuError(st, "Metal RawLab Analog diffusion failed")) return false;
                std::memcpy(work.pixels.data(), analogLinear.contents, workBytes);
            }
            if (defringeActive &&
                !runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageDefringe)) return false;
            if (renderParams.localMasks.active()) runLocalMasksBandedMetal(work);
        } catch (const sony2fuji::GpuCapabilityLimitError& error) {
            return failWith(sony2fuji::GpuFailureKind::Unsupported,
                sony2fuji::GpuBackendFault::UnsupportedCapability, error.what());
        }
        if (analogActive && renderParams.analog.filmEnabled) {
            id<MTLBuffer> analogLinear = makeBuffer(context.device, workBytes);
            id<MTLBuffer> analogDisplay = makeBuffer(context.device, workBytes);
            if (!analogLinear || !analogDisplay) {
                return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to allocate Metal RawLab Analog film buffers");
            }
            std::memcpy(analogLinear.contents, work.pixels.data(), workBytes);
            const auto st = sony2fuji::runAnalogFilmMetal(
                (__bridge void*)context.device, (__bridge void*)context.queue,
                (__bridge void*)analogLinear, (__bridge void*)analogDisplay,
                work.width, work.height, diagSrcW, diagSrcH, renderParams.roiMap,
                renderParams.analog, renderParams.displayInput, analogPurpose, /*seed=*/0u);
            if (!mapAnalogGpuError(st, "Metal RawLab Analog film emulation failed")) return false;
            std::memcpy(work.pixels.data(), analogDisplay.contents, workBytes);
            if (renderParams.exportColorSpace != sony2fuji::ExportColorSpace::sRGB) {
                return runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageConvertDisplayTarget);
            }
            return true;
        }
        return runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageBaseLook);
    };

    const uint32_t bandOutW = doGeom ? inputWidth : targetWidth;
    const uint32_t bandOutH = doGeom ? inputHeight : targetHeight;
    ImageData result;
    // 前段分带（#933 G4）或 Analog 已在 work 中完成前段与外观；后续阶段从 work 继续。
    const bool preLookDone = analogActive || hasPreLookLinearStages;
    if (!needDehazeAnalysis && renderParams.chromaDenoise == 0 && !needClarityAnalysis && !needFilmOpticsBuild && !preLookDone) {
        result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        if (!runBands(inputSpan, result, earlyResize,
                kStagePreLook | kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStagePostClarity,
                0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) {
            return false;
        }
    } else {
        ImageData work(static_cast<int>(processingWidth), static_cast<int>(processingHeight));
        if (hasPreLookLinearStages) {
            if (!runPreLookBanded(work)) return false;
            if (!needDehazeAnalysis && renderParams.chromaDenoise == 0 && !needClarityAnalysis && !needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false,
                        kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStagePostClarity,
                        0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) return false;
                sony2fuji::checkProcessingCancellation();
                output = std::move(result);
                executedTier = sony2fuji::GpuExecutionTier::Banded;
                return true;
            }
        } else if (analogActive) {
            // Scheme A physical order on Metal GPU (banded fallback):
            //   Matrix/Exposure/WB/Calibration/BasicToneV3 -> Hook 1 Diffusion -> Defringe -> Hook 2 Film (or BaseLook).
            if (!runBands(inputSpan, work, earlyResize, kStageMatrixBasic)) return false;
            {
                id<MTLBuffer> analogLinear = makeBuffer(context.device, workBytes);
                if (!analogLinear) {
                    return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                        sony2fuji::GpuBackendFault::DeviceError,
                        "Failed to allocate Metal RawLab Analog linear buffer");
                }
                std::memcpy(analogLinear.contents, work.pixels.data(), workBytes);
                if (renderParams.analog.diffusionEnabled) {
                    const auto st = sony2fuji::runAnalogDiffusionMetal(
                        (__bridge void*)context.device, (__bridge void*)context.queue, (__bridge void*)analogLinear,
                        work.width, work.height, diagSrcW, diagSrcH, renderParams.roiMap,
                        renderParams.analog, renderParams.exifFocal35mm, renderParams.displayInput, analogPurpose);
                    if (!mapAnalogGpuError(st, "Metal RawLab Analog diffusion failed")) return false;
                    if (defringeActive || !renderParams.analog.filmEnabled) {
                        std::memcpy(work.pixels.data(), analogLinear.contents, workBytes);
                    }
                }
                if (defringeActive) {
                    if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageDefringe)) return false;
                    if (renderParams.analog.filmEnabled) {
                        std::memcpy(analogLinear.contents, work.pixels.data(), workBytes);
                    }
                }
                if (renderParams.analog.filmEnabled) {
                    id<MTLBuffer> analogDisplay = makeBuffer(context.device, workBytes);
                    if (!analogDisplay) {
                        return failWith(sony2fuji::GpuFailureKind::OutOfMemory,
                            sony2fuji::GpuBackendFault::DeviceError,
                            "Failed to allocate Metal RawLab Analog display buffer");
                    }
                    const auto st = sony2fuji::runAnalogFilmMetal(
                        (__bridge void*)context.device, (__bridge void*)context.queue,
                        (__bridge void*)analogLinear, (__bridge void*)analogDisplay,
                        work.width, work.height, diagSrcW, diagSrcH, renderParams.roiMap,
                        renderParams.analog, renderParams.displayInput, analogPurpose, /*seed=*/0u);
                    if (!mapAnalogGpuError(st, "Metal RawLab Analog film emulation failed")) return false;
                    std::memcpy(work.pixels.data(), analogDisplay.contents, workBytes);
                    analogDisplay = nil;
                    if (renderParams.exportColorSpace != sony2fuji::ExportColorSpace::sRGB) {
                        if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false,
                                kStageConvertDisplayTarget)) return false;
                    }
                } else {
                    analogLinear = nil;
                    if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageBaseLook)) return false;
                }
                analogLinear = nil;
            }
            if (!needDehazeAnalysis && renderParams.chromaDenoise == 0 && !needClarityAnalysis && !needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false,
                        kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStagePostClarity,
                        0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) return false;
                sony2fuji::checkProcessingCancellation();
                output = std::move(result);
                executedTier = sony2fuji::GpuExecutionTier::Banded;
                return true;
            }
        }

        if (needDehazeAnalysis) {
            if (!preLookDone) {
                if (!runBands(inputSpan, work, earlyResize, kStagePreLook)) return false;
            }
            sony2fuji::DehazeAnalysis localDehaze;
            const auto& dehazeState = sony2fuji::resolveDehazeAnalysis(
                work, renderParams.dehazeCache, diagSrcW, diagSrcH, renderParams.processingVersion, localDehaze);
            std::vector<float> dehazeData;
            sony2fuji::packDehazeAnalysisBuffer(dehazeState, dehazeData, dehazeParamsTemplate);
            dehazeFieldBuffer = acquireFloatBuffer(
                context.device, session ? &session->dehazeFieldBuf : nullptr, dehazeData, budget);
            if (!dehazeFieldBuffer) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to upload Metal dehaze field buffer");
            }
            if (renderParams.chromaDenoise == 0 && !needClarityAnalysis && !needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false,
                        kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStagePostClarity,
                        0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) return false;
                sony2fuji::checkProcessingCancellation();
                output = std::move(result);
                executedTier = sony2fuji::GpuExecutionTier::Banded;
                return true;
            }
            if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageDehaze | kStageTone)) return false;
        } else {
            const uint32_t preStage = preLookDone ? 0u : kStagePreLook;
            const uint32_t earlyStages = (renderParams.chromaDenoise == 0 && !needClarityAnalysis)
                ? (preStage | kStageDehaze | kStageTone | kStageNoise | kStageClarity | kStageTexture)
                : (preStage | kStageDehaze | kStageTone);
            if (!runBands(preLookDone ? sony2fuji::GpuSourceSpan::fromImageData(work) : inputSpan, work,
                    preLookDone ? false : earlyResize, earlyStages)) return false;
        }

        if (renderParams.chromaDenoise != 0) {
            // 全图噪声模型只估计一次，不能让分带改变颜色降噪的统计或边界。
            sony2fuji::lastGpuFilterOutcome() = {};
            const bool allowUnboundedChroma =
                sony2fuji::usesSceneGamutCompression(renderParams.processingVersion) ||
                renderParams.exportColorSpace != sony2fuji::ExportColorSpace::sRGB;
            const auto chromaErr = sony2fuji::applyChromaDenoiseWorking(
                work, renderParams.chromaDenoise, nullptr, sony2fuji::GpuMode::Force,
                renderParams.exportColorSpace, allowUnboundedChroma);
            if (chromaErr != sony2fuji::ErrorCode::Success) {
                const auto filterOutcome = sony2fuji::lastGpuFilterOutcome();
                if (chromaErr == sony2fuji::ErrorCode::OutOfMemory || filterOutcome.failure == sony2fuji::GpuFailureKind::OutOfMemory) {
                    outcome = {sony2fuji::GpuFailureKind::OutOfMemory, sony2fuji::GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? "Out of memory during Metal chroma denoise" : filterOutcome.message};
                } else if (chromaErr == sony2fuji::ErrorCode::Unsupported || filterOutcome.failure == sony2fuji::GpuFailureKind::Unsupported) {
                    outcome = {sony2fuji::GpuFailureKind::Unsupported,
                        filterOutcome.fault != sony2fuji::GpuBackendFault::None ? filterOutcome.fault : sony2fuji::GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? "Metal chroma denoise unavailable" : filterOutcome.message};
                } else {
                    outcome = {sony2fuji::GpuFailureKind::ProcessingError, sony2fuji::GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? "Metal chroma denoise failed" : filterOutcome.message};
                }
                return false;
            }
        }

        if (needClarityAnalysis) {
            if (renderParams.noiseReduction > 0.0f) {
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageNoise)) return false;
            }
            sony2fuji::ClarityField localClarity;
            const auto& clarityState = sony2fuji::resolveClarityField(
                work, renderParams.clarityCache, diagSrcW, diagSrcH, renderParams.processingVersion, localClarity);
            std::vector<float> clarityData;
            sony2fuji::packClarityFieldBuffer(clarityState, clarityData, clarityParamsTemplate);
            clarityFieldBuffer = acquireFloatBuffer(
                context.device, session ? &session->clarityFieldBuf : nullptr, clarityData, budget);
            if (!clarityFieldBuffer) {
                return failWith(sony2fuji::GpuFailureKind::ProcessingError,
                    sony2fuji::GpuBackendFault::DeviceError,
                    "Failed to upload Metal clarity field buffer");
            }
            if (!needFilmOpticsBuild) {
                result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false, kStageClarity | kStagePostClarity,
                        0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) return false;
                sony2fuji::checkProcessingCancellation();
                output = std::move(result);
                executedTier = sony2fuji::GpuExecutionTier::Banded;
                return true;
            }
            if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageClarity | kStageTexture)) return false;
        } else if (!needFilmOpticsBuild) {
            result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
            if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false, kStageNoise | kStageClarity | kStagePostClarity,
                    0, 0, preFilmOpticsGlow, hasPreFilmOptics ? &preFilmOpticsComp : nullptr)) return false;
            sony2fuji::checkProcessingCancellation();
            output = std::move(result);
            executedTier = sony2fuji::GpuExecutionTier::Banded;
            return true;
        } else if (needDehazeAnalysis || renderParams.chromaDenoise != 0) {
            if (renderParams.noiseReduction > 0.0f || clarityActive || textureActive) {
                if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), work, false, kStageNoise | kStageClarity | kStageTexture)) return false;
            }
        }

        id<MTLBuffer> filmOpticsGlow = nil;
        sony2fuji::FilmOpticsGpuParams filmOpticsComp{};
        if (!buildMetalFilmOpticsGlow(work, renderParams.filmOptics, filmOpticsGlow, filmOpticsComp)) {
            return false;
        }
        result = ImageData(static_cast<int>(bandOutW), static_cast<int>(bandOutH));
        if (!runBands(sony2fuji::GpuSourceSpan::fromImageData(work), result, false, kStageFilmOptics | kStagePostOptics, 0, 0, filmOpticsGlow, &filmOpticsComp)) {
            return false;
        }
    }
    sony2fuji::checkProcessingCancellation();
    output = std::move(result);
    executedTier = sony2fuji::GpuExecutionTier::Banded;
    return true;
}

} // namespace

namespace sony2fuji {

struct MetalPhotoRenderer::Impl : MetalPhotoSession {};

MetalPhotoRenderer::MetalPhotoRenderer() = default;

MetalPhotoRenderer::~MetalPhotoRenderer() {
    @autoreleasepool {
        impl_.reset();
    }
}

void MetalPhotoRenderer::releaseSourceCache() noexcept {
    if (!impl_) return;
    @autoreleasepool {
        impl_->releaseSourceCache();
    }
}

void MetalPhotoRenderer::releaseWorkspace() noexcept {
    if (!impl_) return;
    @autoreleasepool {
        impl_->releaseWorkspace();
    }
}

uint64_t MetalPhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0;
}

uint64_t MetalPhotoRenderer::commandBufferCount() const noexcept {
    return impl_ ? impl_->commandBuffers : 0;
}

bool MetalPhotoRenderer::lastRenderResident() const noexcept {
    return impl_ && impl_->lastResident;
}

GpuExecutionReport MetalPhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

bool MetalPhotoRenderer::lastSourceZeroCopy() const noexcept {
    return impl_ && impl_->lastSourceZeroCopy;
}

bool MetalPhotoRenderer::lastUsedPrecompiledLibrary() const noexcept {
    return metalContext().usedPrecompiledLibrary;
}

bool MetalPhotoRenderer::hasPrecompiledLibrary() const noexcept {
    return hasEmbeddedMetalLibraries();
}
uint32_t MetalPhotoRenderer::loadedLibraryMask() noexcept {
    return metalContext().loadedLibraries.load(std::memory_order_acquire);
}

size_t MetalPhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->sourceCacheBytes() : 0u;
}

size_t MetalPhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

void* MetalPhotoRenderer::metalDeviceHandle() const noexcept {
    return (__bridge void*)metalContext().device;
}

void* MetalPhotoRenderer::metalCommandQueueHandle() const noexcept {
    return (__bridge void*)metalContext().queue;
}

GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const GpuSourceSpan& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    uint64_t sourceRevision,
    ImageData& output
) {
    lastReport_ = {};
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                if (!impl_) impl_ = std::make_unique<Impl>();
                if (renderPhotoMetalImpl(input, inputSpace, params, targetWidth, targetHeight,
                                         output, outcome, impl_.get(), sourceRevision, &lastReport_)) {
                    outcome.failure = GpuFailureKind::None;
                    outcome.fault = GpuBackendFault::None;
                    outcome.message.clear();
                } else if (outcome.succeeded()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
                }
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc& error) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
            } catch (const std::exception& error) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
            } catch (...) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
            }
        }
    } @catch (NSException* exception) {
        const char* reason = exception.reason ? exception.reason.UTF8String : nullptr;
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            reason && *reason ? reason : "Metal Objective-C exception"};
    }
    return outcome;
}

GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    uint64_t sourceRevision,
    ImageData& output
) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params,
        targetWidth, targetHeight, sourceRevision, output);
}

GpuRenderOutcome MetalPhotoRenderer::renderToSurface(
    const GpuSourceSpan& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    const GpuSurfaceDesc& surface,
    GpuRenderStatsRequest* stats,
    uint64_t sourceRevision
) {
    RenderParams copy = params;
    copy.outputTarget = RenderOutputTarget::GpuSurface;
    copy.outputFormat = RenderOutputFormat::RGBA8;
    copy.directOutBuffer = nullptr;
    copy.gpuSurface = &surface;
    copy.gpuStats = stats;
    ImageData unusedOutput;
    return renderWithOutcome(input, inputSpace, copy, surface.width, surface.height, sourceRevision, unusedOutput);
}

GpuRenderOutcome renderPhotoMetalWithOutcome(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output,
    GpuExecutionReport* outReport
) {
    if (outReport) *outReport = {};
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                if (renderPhotoMetalImpl(GpuSourceSpan::fromImageData(input), inputSpace, params, targetWidth, targetHeight,
                                         output, outcome, nullptr, 0, outReport)) {
                    outcome.failure = GpuFailureKind::None;
                    outcome.fault = GpuBackendFault::None;
                    outcome.message.clear();
                } else if (outcome.succeeded()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
                }
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc& error) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
            } catch (const std::exception& error) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
            } catch (...) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
            }
        }
    } @catch (NSException* exception) {
        const char* reason = exception.reason ? exception.reason.UTF8String : nullptr;
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            reason && *reason ? reason : "Metal Objective-C exception"};
    }
    return outcome;
}

bool renderPhotoMetal(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output
) {
    bool result = false;
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                result = renderPhotoMetalImpl(
                    GpuSourceSpan::fromImageData(input), inputSpace, params, targetWidth, targetHeight, output, outcome
                );
            } catch (const ProcessingCancelled&) {
                // 取消不是渲染失败：在 catch(...) 之前原样重抛（对齐 gles_photo 的先例），
                // 否则 Auto 会把它当成 GPU 失败静默回退 CPU 重跑整张图。
                throw;
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                result = false;
            }
        }
    } @catch (NSException*) {
        result = false;
    }
    return result;
}

PhotoGpuCapabilities queryMetalPhotoCapabilities(uint32_t width, uint32_t height, uint32_t requiredLibraries) noexcept {
    PhotoGpuCapabilities caps{};
    caps.compiled = true;
    @autoreleasepool {
        MetalContext& context = metalContext();
        if (!context.device || !context.ready) {
            return caps;
        }
        caps.ready = true;
        if (requiredLibraries & kMetalLibSpatial) {
            caps.supportsSpatial = ensureMetalSpatialPipelines(context);
        } else {
            caps.supportsSpatial = context.spatialAttempted.load(std::memory_order_acquire)
                ? context.spatialReady.load(std::memory_order_acquire) : true;
        }
        if (requiredLibraries & kMetalLibEffects) {
            caps.supportsEffects = ensureMetalEffectsPipeline(context);
        } else {
            caps.supportsEffects = context.effectsAttempted.load(std::memory_order_acquire)
                ? (context.effectsPipeline != nil) : true;
        }
        if (requiredLibraries & kMetalLibDcp) {
            caps.supportsDcp = ensureMetalDcpPipeline(context);
        } else {
            caps.supportsDcp = context.dcpAttempted.load(std::memory_order_acquire)
                ? (context.baseDcpPipeline != nil) : true;
        }
        if (requiredLibraries & kMetalLibFilmOptics) {
            caps.supportsFilmOptics = ensureMetalFilmOpticsPipelines(context);
        } else {
            caps.supportsFilmOptics = context.filmOpticsAttempted.load(std::memory_order_acquire)
                ? context.filmOpticsReady.load(std::memory_order_acquire) : true;
        }
        size_t pixelCount = 0;
        if (!checkedCount(width, height, &pixelCount)) {
            caps.dimensionsSupported = false;
            return caps;
        }
#if TARGET_OS_IPHONE
        const sony2fuji::GpuMemoryBudget iosBudget = currentIosMetalMemoryBudget(context.device);
        const size_t budget = static_cast<size_t>(std::min<uint64_t>(iosBudget.legacyResidentBufferBytes, SIZE_MAX));
        const size_t bandBudget = static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX));
        const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
        caps.residentBudgetBytes = budget;
        caps.dimensionsSupported = iosBudget.residentBudgetBytes > 0 && rowBytes > 0 &&
            rowBytes <= std::max(budget, bandBudget);
        const size_t analogCap = 192u * 1024 * 1024;
        caps.analogMaxBufferBytes = std::min<size_t>({
            analogCap,
            static_cast<size_t>(context.device.maxBufferLength),
            static_cast<size_t>(std::min<uint64_t>(iosBudget.residentBudgetBytes / 3u, SIZE_MAX))
        });
        const size_t fullRgbBytes = pixelCount * sizeof(RGB);
        caps.fitsResidentFullRes = caps.ready && caps.dimensionsSupported &&
            fullRgbBytes > 0 && fullRgbBytes <= budget &&
            static_cast<uint64_t>(fullRgbBytes) * 3u <= iosBudget.residentBudgetBytes &&
            (pixelCount * 4u) <= budget;
#else
        const size_t budget = metalBandBudget(context.device);
        const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
        caps.residentBudgetBytes = budget;
        caps.dimensionsSupported = rowBytes > 0 && rowBytes <= budget;
        const size_t analogCap = 512u * 1024 * 1024;
        caps.analogMaxBufferBytes = std::min<size_t>(analogCap, context.device.maxBufferLength);
        const size_t fullRgbBytes = pixelCount * sizeof(RGB);
        caps.fitsResidentFullRes = caps.ready && caps.dimensionsSupported &&
            fullRgbBytes > 0 && fullRgbBytes <= budget &&
            (pixelCount * 4u) <= budget;
#endif
        return caps;
    }
}

} // namespace sony2fuji

#else

namespace sony2fuji {

struct MetalPhotoRenderer::Impl {};
MetalPhotoRenderer::MetalPhotoRenderer() = default;
MetalPhotoRenderer::~MetalPhotoRenderer() = default;
void MetalPhotoRenderer::releaseSourceCache() noexcept {}
void MetalPhotoRenderer::releaseWorkspace() noexcept {}
uint64_t MetalPhotoRenderer::sourceUploadCount() const noexcept { return 0; }
uint64_t MetalPhotoRenderer::commandBufferCount() const noexcept { return 0; }
bool MetalPhotoRenderer::lastRenderResident() const noexcept { return false; }
GpuExecutionReport MetalPhotoRenderer::lastExecutionReport() const noexcept { return {}; }
bool MetalPhotoRenderer::lastSourceZeroCopy() const noexcept { return false; }
bool MetalPhotoRenderer::lastUsedPrecompiledLibrary() const noexcept { return false; }
bool MetalPhotoRenderer::hasPrecompiledLibrary() const noexcept { return false; }
uint32_t MetalPhotoRenderer::loadedLibraryMask() noexcept { return 0; }
size_t MetalPhotoRenderer::sourceCacheBytes() const noexcept { return 0; }
size_t MetalPhotoRenderer::workspaceBytes() const noexcept { return 0; }
void* MetalPhotoRenderer::metalDeviceHandle() const noexcept { return nullptr; }
void* MetalPhotoRenderer::metalCommandQueueHandle() const noexcept { return nullptr; }
GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const ImageData&,
    ColorSpace,
    const RenderParams&,
    uint32_t,
    uint32_t,
    uint64_t,
    ImageData&
) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}
GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const GpuSourceSpan&,
    ColorSpace,
    const RenderParams&,
    uint32_t,
    uint32_t,
    uint64_t,
    ImageData&
) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}

GpuRenderOutcome MetalPhotoRenderer::renderToSurface(
    const GpuSourceSpan&,
    ColorSpace,
    const RenderParams&,
    const GpuSurfaceDesc&,
    GpuRenderStatsRequest*,
    uint64_t
) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}

GpuRenderOutcome renderPhotoMetalWithOutcome(
    const ImageData&,
    ColorSpace,
    const RenderParams&,
    uint32_t,
    uint32_t,
    ImageData&,
    GpuExecutionReport* outReport
) {
    if (outReport) *outReport = {};
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}

bool renderPhotoMetal(
    const ImageData&,
    ColorSpace,
    const RenderParams&,
    uint32_t,
    uint32_t,
    ImageData&
) {
    return false;
}

PhotoGpuCapabilities queryMetalPhotoCapabilities(uint32_t, uint32_t, uint32_t) noexcept {
    return {};
}

} // namespace sony2fuji

#endif
