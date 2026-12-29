#pragma once

#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/photo_spatial_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "backends/gpu/metal/metal_stats.h"
#include "base/gpu_memory_budget.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/recipe/analog_internal.h"

#if defined(__APPLE__)

#include <TargetConditionals.h>
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <vector>

namespace sony2fuji::metal_photo {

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
    uint32_t basicV5;
    float contrastV5Exponent;
    float contrastV5PivotScale;
    float basicToneV5[7];
    float vibranceV5A[4];
    float vibranceV5B[4];
    uint32_t displayV5ExpActive;
    float displayV5Mat[9];
};
static_assert(sizeof(PhotoParams) == 3688, "Photo Metal parameter layout");
static_assert(offsetof(PhotoParams, hslHue) == 192, "HSL Metal options offset");
static_assert(offsetof(PhotoParams, colorGrading) == 316, "Grading Metal options offset");
static_assert(offsetof(PhotoParams, customCurveCount) == 388, "Curve Metal options offset");
static_assert(offsetof(PhotoParams, channelCurveCount) == 1160, "Channel curve Metal options offset");
static_assert(offsetof(PhotoParams, curveApplyToLuminosity) == 3476, "Luminosity curve Metal options offset");
static_assert(offsetof(PhotoParams, parametricAmps) == 3484, "Parametric curve Metal options offset");

struct PhotoEffectsParams {
    uint32_t width, height;
    PhotoEffectsOptions effects;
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
    float varianceEps;
    uint32_t unrollLuma;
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
    id<MTLComputePipelineState> defringePipeline = nil, dehazePipeline = nil, clarityPipeline = nil;
    id<MTLComputePipelineState> textureBlurHPipeline = nil, textureApplyVPipeline = nil, textureV5ApplyPipeline = nil;
    id<MTLComputePipelineState> sharpenPrepHPipeline = nil, sharpenPrepVPipeline = nil, sharpenMaskHPipeline = nil, sharpenApplyPipeline = nil;
    id<MTLComputePipelineState> localMasksExecutePipeline = nil, localMasksSampleAnchorsPipeline = nil, localMasksBuildBrushPrefixPipeline = nil;

    id<MTLComputePipelineState> basicFieldGuidePipeline = nil;
    id<MTLComputePipelineState> boxMean2HPipeline = nil;
    id<MTLComputePipelineState> boxMean2VToSlopeInterceptPipeline = nil;
    id<MTLComputePipelineState> boxMean2VOutPipeline = nil;
    id<MTLComputePipelineState> basicFieldDeriveExposurePipeline = nil;
    id<MTLComputePipelineState> geometryTransformPipeline = nil;
    id<MTLComputePipelineState> outputSharpen3x3Pipeline = nil;
    id<MTLComputePipelineState> quantizeTpdfUint8Pipeline = nil;
    id<MTLComputePipelineState> quantizeTpdfTexturePipeline = nil;

    id<MTLComputePipelineState> atmoAnalysisImagePipeline = nil, atmoMinHPipeline = nil, atmoMinVPipeline = nil;
    id<MTLComputePipelineState> atmoDarkHistogramPipeline = nil, atmoFindAirlightThresholdPipeline = nil;
    id<MTLComputePipelineState> atmoSumAirlightPartialsPipeline = nil, atmoFinalizeAirlightPipeline = nil;
    id<MTLComputePipelineState> atmoDehazeNormDarkPipeline = nil, atmoDehazeTransmissionPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4HPipeline = nil, atmoBoxMean4VCoeffPipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean4HVecPipeline = nil, atmoBoxMean4VPackDehazePipeline = nil;
    id<MTLComputePipelineState> atmoBoxMean1HPipeline = nil, atmoBoxMean1VPipeline = nil;
    id<MTLComputePipelineState> atmoSelfGuidedCoeffPipeline = nil, atmoSelfGuidedVCoeffPipeline = nil, atmoPackClarityFieldPipeline = nil;
    id<MTLComputePipelineState> atmoTexV5DownsamplePipeline = nil, atmoTexV5BoxHPipeline = nil, atmoTexV5VarPrepVPipeline = nil;
    id<MTLComputePipelineState> atmoTexV5FinalHPipeline = nil, atmoTexV5FinalVPipeline = nil;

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

struct DcpParams {
    float input[9], output[9], exposure;
    uint32_t calibration[4], look[4], lookOffset, toneOffset;
};
static_assert(sizeof(DcpParams) == 116, "DCP Metal parameter layout");

struct CachedDcp {
    std::shared_ptr<const DcpLook> owner;
    id<MTLBuffer> params = nil, data = nil;
};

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
    uint64_t basicQuantilesKey = 0;
    BasicToneGuideQuantiles basicQuantiles{};
    std::weak_ptr<const BasicToneV3Field> basicFieldOwner;
    id<MTLBuffer> dehazeFieldBuf = nil;
    uint64_t dehazeGpuKey = 0;
    SpatialGpuParams dehazeParamsCache{};
    id<MTLBuffer> clarityFieldBuf = nil, maskClarityFieldBuf = nil;
    uint64_t clarityGpuKey = 0, maskClarityGpuKey = 0;
    SpatialGpuParams clarityParamsCache{}, maskClarityParamsCache{};
    id<MTLBuffer> texV5FieldBuf = nil;
    uint64_t texV5GpuKey = 0;
    uint64_t texV5FieldBuilds = 0;
    uint32_t texV5GridW = 0, texV5GridH = 0;
    int32_t texV5Gx0 = 0, texV5Gy0 = 0;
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
    id<MTLBuffer> localMaskBuildDescBuf = nil;
    id<MTLBuffer> localMaskPrefixBuf = nil;
    id<MTLBuffer> localMaskWork0Buf = nil;
    id<MTLBuffer> localMaskWork1Buf = nil;
    id<MTLBuffer> localMaskAuxBuf = nil;
    id<MTLBuffer> localMaskWeightBuf = nil;
    uint64_t localMaskDescHash = 0;
    bool localMaskDescNeedsSample = false;
    GpuBrushPrefixPool localMaskBrushPool{};

    uint64_t sourceUploads = 0;
    uint64_t commandBuffers = 0;
    bool lastResident = false;
    bool lastSourceZeroCopy = false;
    bool sourceBufferIsZeroCopy = false;

    void releaseSourceCache() noexcept;
    void releasePreLookResidentOverlap() noexcept;
    void releaseWorkspace() noexcept;
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
};

struct MetalGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    GeometryGpuParams params{};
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
    kStageMaskClarity = 1u << 11,
    kStageTexture = 1u << 5,
    kStageFilmOptics = 1u << 6,
    kStagePostOptics = 1u << 7,
    kStagePostClarity = kStageTexture | kStageFilmOptics | kStagePostOptics,
};

struct MatrixStageOverride {
    bool identityMatrix = false;
    bool basicTone = false;
    ColorScienceGpuParams cs{};
};

struct PhotoRenderState {
    const GpuSourceSpan& inputSpan;
    ColorSpace inputSpace;
    const RenderParams& renderParams;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    GpuRenderOutcome& outcome;
    MetalPhotoSession* session = nullptr;
    uint64_t sourceRevision = 0;
    GpuExecutionReport localReport{};
    GpuExecutionTier executedTier = GpuExecutionTier::Unsupported;

    MetalContext* context = nullptr;
    size_t inputCount = 0;
    size_t targetCount = 0;
    size_t budget = 0;
    size_t smallBufferBudget = 0;
#if TARGET_OS_IPHONE
    GpuMemoryBudget iosBudget{};
#endif

    bool suppressBaseLook = false;
    float lutStrength = 0.0f;
    bool useLUT = false;
    bool useDcp = false;
    CachedDcp cachedDcp{};
    id<MTLBuffer> invalid = nil;
    CachedLUT cachedLUT{};

    ColorConverter::Matrix3x3 toSRGB{};
    ColorConverter::Matrix3x3 toFGamut{};
    id<MTLBuffer> basicFieldBuffer = nil;
    bool buildBasicFieldOnGpu = false;
    uint32_t gpuBasicFieldW = 1u;
    uint32_t gpuBasicFieldH = 1u;
    BasicToneGuideQuantiles resolvedBasicQuantiles{};
    ColorScienceGpuParams csValues{};

    bool analogActive = false;
    uint32_t analogPurpose = 0;
    bool spotHealActive = false;
    bool hasPreLookLinearStages = false;
    bool defringeActive = false;
    bool dehazeActive = false;
    bool maskDehazeV5Active = false, maskContrastV5Active = false, maskClarityV5Active = false, maskTextureV5Active = false;
    bool postLookMaskReadsColor = false;
    bool clarityActive = false;
    bool textureActive = false;
    bool sharpenV2Active = false;
    bool filmOpticsActive = false;

    uint32_t inputWidth = 0;
    uint32_t inputHeight = 0;
    bool earlyResize = false;
    uint32_t processingWidth = 0;
    uint32_t processingHeight = 0;
    size_t processingCount = 0;

    float texSigma = 1.0f;
    uint32_t texRadius = 0;
    TextureV5GridParams texV5Grid{};
    float sharpSigma = 1.0f;
    uint32_t sharpRadius = 0;
    uint32_t sharpMaskRadius = 0;

    id<MTLBuffer> dummyFieldBuffer = nil;
    id<MTLBuffer> dehazeFieldBuffer = nil;
    SpatialGpuParams dehazeParamsTemplate{};
    id<MTLBuffer> clarityFieldBuffer = nil, maskClarityFieldBuffer = nil;
    SpatialGpuParams clarityParamsTemplate{}, maskClarityParamsTemplate{};

    int diagSrcW = 0;
    int diagSrcH = 0;
    bool hasPreDehaze = false, hasPreClarity = false, hasPreMaskClarity = false, hasPreFilmOptics = false;
    bool needDehazeAnalysis = false, needClarityAnalysis = false, needMaskClarityAnalysis = false, needFilmOpticsBuild = false;
    id<MTLBuffer> preFilmOpticsGlow = nil;
    FilmOpticsGpuParams preFilmOpticsComp{};

    size_t inputBytes = 0;
    bool doGeom = false;
    uint32_t geomW = 0;
    uint32_t geomH = 0;
    GeometryGpuParams geomParams{};
    size_t geomCount = 0;
    size_t workBytes = 0;
    size_t savedMaskWeightBytes = 0;
    size_t geomBytes = 0;
    size_t dstBytes = 0;
    uint32_t directChannels = 3u;
    size_t directUint8Bytes = 0;
    id<MTLTexture> surfaceTexture = nil;
    bool fullResident = false;

    id<MTLBuffer> srcBuf = nil;
    id<MTLBuffer> workA = nil;
    id<MTLBuffer> workB = nil;
    id<MTLBuffer> aux1 = nil;
    id<MTLBuffer> aux2 = nil;
    id<MTLBuffer> current = nil;
    id<MTLBuffer> next = nil;
    id<MTLBuffer> postLookMaskWeightBuf = nil;
    LocalMaskSavedWeights savedMaskWeights{};
    id<MTLCommandBuffer> activeCmd = nil;
    id<MTLComputeCommandEncoder> activeEnc = nil;
    uint64_t sourceFingerprint = 0;
    PhotoParams workParams{};
    uint64_t dehazeKey = 0;
    bool builtGpuDehaze = false;
    uint32_t builtDehazeAw = 0;
    uint32_t builtDehazeAh = 0;
    uint64_t builtDehazeKey = 0;
    uint64_t clarityKey = 0;
    bool builtGpuClarity = false;
    uint32_t builtClarityAw = 0;
    uint32_t builtClarityAh = 0;
    uint64_t builtClarityKey = 0;

    uint32_t fallbackBasicFieldW = 0;
    uint32_t fallbackBasicFieldH = 0;
    const MatrixStageOverride* matrixStageOverride = nullptr;

    bool failWith(GpuFailureKind failure, GpuBackendFault fault, const char* message) {
        outcome = {failure, fault, message};
        return false;
    }
};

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

MetalContext& metalContext();
bool ensureMetalSpatialPipelines(MetalContext& context);
bool ensureMetalEffectsPipeline(MetalContext& context);
bool ensureMetalDcpPipeline(MetalContext& context);
bool ensureMetalFilmOpticsPipelines(MetalContext& context);
bool checkedCount(uint32_t width, uint32_t height, size_t* count);
#if TARGET_OS_IPHONE
GpuMemoryBudget currentIosMetalMemoryBudget(id<MTLDevice> device);
#else
size_t metalBandBudget(id<MTLDevice> device);
#endif
MetalGeomCanvas buildMetalGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept;
PhotoParams makeParams(
    uint32_t srcWidth, uint32_t srcHeight, uint32_t dstWidth, uint32_t dstHeight,
    ColorConverter::Matrix3x3 matrix, ColorConverter::Matrix3x3 lutMatrix,
    const RenderParams& renderParams, const CachedLUT* cachedLUT, float lutStrength,
    bool includeOptionalCurves = true, const BasicToneGuideQuantiles* basicQuantiles = nullptr);
bool validateAndInitPipelines(PhotoRenderState& state);
bool setupBudgetAndLookBuffers(PhotoRenderState& state);
bool setupColorMatricesAndBasicField(PhotoRenderState& state);
bool preparePhotoRenderState(PhotoRenderState& state);

id<MTLBuffer> makeBuffer(id<MTLDevice> device, size_t length);
id<MTLBuffer> acquireMetalBuffer(id<MTLDevice> device, __strong id<MTLBuffer>& slot, size_t bytes, size_t budget);
id<MTLBuffer> acquireFloatBuffer(id<MTLDevice> device, __strong id<MTLBuffer>* slot,
                                 const std::vector<float>& data, size_t maxBytes);
bool getCachedDcp(MetalContext& context, const std::shared_ptr<const DcpLook>& look, CachedDcp& result);
bool getCachedLUT(MetalContext& context, const std::shared_ptr<LUT3D>& lut, CachedLUT* result);
bool uploadPrecomputedFilmOpticsGlow(PhotoRenderState& state, const FilmOpticsField& field,
                                     const FilmOpticsOptions& opt, __strong id<MTLBuffer>& outGlow,
                                     FilmOpticsGpuParams& outComp);
bool buildMetalFilmOpticsGlow(PhotoRenderState& state, const ImageData& displaySrgb,
                              const FilmOpticsOptions& opt, __strong id<MTLBuffer>& outGlow,
                              FilmOpticsGpuParams& outComp);
bool bindMetalTargetSurface(PhotoRenderState& state);
bool encodeResidentOutputAndQuantize(PhotoRenderState& state, id<MTLBuffer> finalBuf,
                                     __strong id<MTLBuffer>& u8Buf, MetalImageStatsJob& statsJob);
void copyBackResidentAtmoCaches(PhotoRenderState& state);
bool finalizeResidentOutput(PhotoRenderState& state, id<MTLBuffer> finalBuf, id<MTLBuffer> u8Buf,
                            MetalImageStatsJob& statsJob, ImageData& output);

bool ensureResidentEncoder(PhotoRenderState& state);
void abortResidentEncoder(PhotoRenderState& state);
bool flushResidentCommand(PhotoRenderState& state, bool checkDcp);
bool runGpuBuildBasicField(PhotoRenderState& state, id<MTLBuffer> fieldSrcBuf,
                           uint32_t fieldSrcW, uint32_t fieldSrcH,
                           const ColorConverter::Matrix3x3& mat,
                           const RGB& unitWbArg, float scalarExpArg, bool allowCache);
bool runResidentPhotoStage(PhotoRenderState& state, id<MTLComputePipelineState> pipeline, id<MTLTexture> texture,
                           const CachedDcp* stagesDcp = nullptr, id<MTLBuffer> extraBuffer = nil,
                           const void* extraBytes = nullptr, size_t extraBytesLen = 0,
                           const PhotoParams* overrideParams = nullptr);
bool encodeResidentClarityV5(PhotoRenderState& state);
bool executeResidentRender(PhotoRenderState& state, ImageData& output);

inline bool metalCanEarlyResize(const RenderParams& renderParams,
    uint32_t inputWidth, uint32_t inputHeight, uint32_t targetWidth, uint32_t targetHeight) noexcept {
    return renderParams.intent == RenderIntent::Preview &&
        renderParams.sharpening <= 0.0f && renderParams.noiseReduction <= 0.0f &&
        !renderParams.effects.active() && renderParams.chromaDenoise == 0 &&
        !renderParams.atmosphere.active() &&
        !localMasksNeedBasicV5PostLook(renderParams.processingVersion, renderParams.localMasks) &&
        !renderParams.defringe.active() && !renderParams.filmOptics.active() &&
        !renderParams.preserveSourceResolution && !renderParams.roiMap.active() &&
        !renderParams.applyGeometryOnGpu &&
        (targetWidth != inputWidth || targetHeight != inputHeight);
}

const char* encodeMetalLocalMaskLayers(
    id<MTLComputeCommandEncoder> encoder, const MetalContext& context,
    const LocalMaskGpuPackResult& pack, uint32_t layerBegin, uint32_t layerEnd,
    uint32_t width, uint32_t height, id<MTLBuffer> descBuf, id<MTLBuffer> prefixBuf,
    id<MTLBuffer> basicFieldBuf,
    __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next,
    id<MTLBuffer> work0, id<MTLBuffer> work1, id<MTLBuffer> aux,
    id<MTLBuffer> weightBuf = nil, bool bandedWeightSlot0 = false,
    bool displayV5ExpWbOnly = false, bool saveWeightOnly = false, bool skipSaveWeight = false);
bool encodeResidentSpotHeal(PhotoRenderState& state);
bool encodeResidentLocalMasks(PhotoRenderState& state);
bool encodeMetalPostLookV5Masks(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    uint32_t workWidth, uint32_t workHeight, uint32_t workRowOffset, uint32_t bandRows,
    bool allowAnchorSample, LocalMaskPostLookV5Kind kind,
    __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next,
    id<MTLBuffer> texFieldBuf = nil, const LocalMaskDehazeV5GpuContext* texCtx = nullptr
);
bool encodeMetalToneAndContrastMasks(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    const PhotoParams& params, uint32_t workWidth, uint32_t workHeight,
    uint32_t workRowOffset, uint32_t bandRows, bool allowAnchorSample,
    __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next
);
void runSpotHealBandedMetal(PhotoRenderState& state, ImageData& work,
                            const std::vector<ResolvedSpotHealItem>& resolved);
void runLocalMasksBandedMetal(PhotoRenderState& state, ImageData& work);
bool uploadCpuBasicField(PhotoRenderState& state, const RGB* fieldPixels, int fieldW, int fieldH,
                         const ColorConverter::Matrix3x3& fieldMatrix, const RGB& exposureWb,
                         bool calibrateBeforeField);
bool runPreLookBanded(PhotoRenderState& state, ImageData& work);

bool dispatchPhotoKernel(
    id<MTLComputeCommandEncoder> encoder, id<MTLComputePipelineState> pipeline,
    const PhotoParams& params, id<MTLBuffer> source, id<MTLBuffer> destination,
    id<MTLTexture> lut, size_t count, const CachedDcp* dcp = nullptr,
    id<MTLBuffer> invalid = nil, id<MTLBuffer> extraBuffer = nil,
    const void* extraBytes = nullptr, size_t extraBytesLen = 0);
bool mapAnalogGpuError(PhotoRenderState& state, RenderStatus st, const char* stageName);
bool encodeResidentPreLookAndLook(PhotoRenderState& state);
bool encodeResidentChromaDenoise(PhotoRenderState& state);
bool encodeResidentPostEffectsAndResize(PhotoRenderState& state, __strong id<MTLBuffer>& finalBuf);
bool runBandedAnalogPath(PhotoRenderState& state, ImageData& work);
bool runBandedChromaStage(PhotoRenderState& state, ImageData& work);

bool dispatchSpatialKernel(
    id<MTLComputeCommandEncoder> encoder, id<MTLComputePipelineState> pipeline,
    const SpatialGpuParams& sp, id<MTLBuffer> source, id<MTLBuffer> destination,
    id<MTLBuffer> auxBuffer, id<MTLBuffer> fieldBuffer);
bool dispatchEffectsKernel(
    id<MTLComputeCommandEncoder> encoder, id<MTLComputePipelineState> pipeline,
    const PhotoEffectsParams& values, id<MTLBuffer> source, id<MTLBuffer> destination, size_t count);
bool dispatchFilmOpticsKernel(
    id<MTLComputeCommandEncoder> encoder, id<MTLComputePipelineState> pipeline,
    const FilmOpticsGpuParams& fp, id<MTLBuffer> source, size_t sourceOffset,
    id<MTLBuffer> destination, size_t destinationOffset,
    id<MTLBuffer> auxBuffer, size_t auxOffset, size_t count);
bool encodeResidentDehaze(PhotoRenderState& state);
bool encodeResidentClarity(PhotoRenderState& state);
bool encodeResidentTexture(PhotoRenderState& state);
bool encodeMetalTextureV5Stage(
    PhotoRenderState& state, id<MTLComputeCommandEncoder> encoder,
    uint32_t workWidth, uint32_t workHeight, uint32_t workRowOffset, uint32_t bandRows,
    bool allowCache, __strong id<MTLBuffer>& current, __strong id<MTLBuffer>& next
);
bool encodeResidentFilmOptics(PhotoRenderState& state);
bool encodeResidentSharpenAndEffects(PhotoRenderState& state);

bool runBands(
    PhotoRenderState& state, const GpuSourceSpan& source, ImageData& destination,
    bool resizeFirst, uint32_t stages, uint32_t resultWidth = 0, uint32_t resultHeight = 0,
    id<MTLBuffer> filmOpticsGlow = nil, const FilmOpticsGpuParams* filmOpticsComp = nullptr);
bool renderPhotoMetalImpl(
    const GpuSourceSpan& inputSpan, ColorSpace inputSpace, const RenderParams& renderParams,
    uint32_t targetWidth, uint32_t targetHeight, ImageData& output, GpuRenderOutcome& outcome,
    MetalPhotoSession* session = nullptr, uint64_t sourceRevision = 0,
    GpuExecutionReport* reportOut = nullptr);

}

namespace sony2fuji {
struct MetalPhotoRenderer::Impl : metal_photo::MetalPhotoSession {};
}

#endif
