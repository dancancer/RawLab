#pragma once

#include "backends/gpu/d3d11/d3d11_photo.h"
#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/dcp_look_shader.h"
#include "backends/gpu/common/photo_bands.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "base/image_stats.h"
#include "base/processing_cancellation.h"
#include "domain/color/photo_lut.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/tone/photo_basic_controls_v3.h"

#include "backends/gpu/d3d11/d3d11_recovery.h"
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#ifdef RGB
#undef RGB
#endif

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace sony2fuji::d3d11_detail {

using Microsoft::WRL::ComPtr;

inline void checked(HRESULT result) {
    if (FAILED(result)) throw D3D11Failure(result);
}

inline bool checkedPixelCount(uint32_t w, uint32_t h, size_t* outCount) noexcept {
    if (w == 0 || h == 0) return false;
    const uint64_t p = uint64_t(w) * uint64_t(h);
    if (p > uint64_t(std::numeric_limits<uint32_t>::max())) return false;
    if (outCount) *outCount = static_cast<size_t>(p);
    return true;
}

inline uint64_t fnvHashAppend(uint64_t h, const void* data, size_t bytes) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

template <typename T>
inline uint64_t fnvHashVal(uint64_t h, const T& value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    return fnvHashAppend(h, &value, sizeof(T));
}

void fillChromaGaussianHalfWeights(float sigma, int radius, float weights[7][4]) noexcept;

struct D3DGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    D3DGeometryGpuParams params{};
};

D3DGeomCanvas buildD3DGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept;

struct alignas(16) Parameters {
    uint32_t dimensions[4], control[4];
    float toSrgb[3][4], toFilm[3][4];
    float exposureStrength[4], tone[4], detail[4], domainLow[4], domainHigh[4];
    uint32_t logTransfer[4];
    float hslHue[2][4], hslSaturation[2][4], hslLightness[2][4];
    float toneControls[4];
    float colorGrading[3][4];
    float curveRanges[128][4], curveTangents[128][4];
    uint32_t curveCounts[4];
    uint32_t curveFlags[4];
    float parametricAmps[4];
    float parametricSplits[4];
    float colorGradingGlobal[4];
    float colorGradingMix[4];
    uint32_t band[4];
    uint32_t basicV3[4];
    float basicTone[4];
    float contrastV5[4];
    float basicToneV5A[4];
    float basicToneV5B[4];
    float vibranceV5A[4];
    float vibranceV5B[4];
    float displayV5Mat[3][4];
};
static_assert(sizeof(Parameters) == 4752);
static_assert(offsetof(Parameters, hslHue) == 224);
static_assert(offsetof(Parameters, colorGrading) == 336);
static_assert(offsetof(Parameters, curveRanges) == 384);
static_assert(offsetof(Parameters, curveTangents) == 2432);
static_assert(offsetof(Parameters, curveCounts) == 4480);
static_assert(offsetof(Parameters, curveFlags) == 4496);
static_assert(offsetof(Parameters, parametricAmps) == 4512);
static_assert(offsetof(Parameters, parametricSplits) == 4528);
static_assert(offsetof(Parameters, colorGradingGlobal) == 4544);
static_assert(offsetof(Parameters, colorGradingMix) == 4560);
static_assert(offsetof(Parameters, band) == 4576);
static_assert(offsetof(Parameters, basicV3) == 4592);
static_assert(offsetof(Parameters, basicTone) == 4608);
static_assert(offsetof(Parameters, contrastV5) == 4624);
static_assert(offsetof(Parameters, basicToneV5A) == 4640);
static_assert(offsetof(Parameters, basicToneV5B) == 4656);
static_assert(offsetof(Parameters, vibranceV5A) == 4672);
static_assert(offsetof(Parameters, vibranceV5B) == 4688);
static_assert(offsetof(Parameters, displayV5Mat) == 4704);
static_assert(sizeof(RGB) == 12);

struct Buffer {
    ComPtr<ID3D11Buffer> data;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    size_t bytes = 0;
    size_t stride = 0;
};

struct alignas(16) D3DSurfaceParams {
    uint32_t width;
    uint32_t height;
    uint32_t includeClipping;
    uint32_t dispatchGroupsX;
};
static_assert(sizeof(D3DSurfaceParams) == 16);

struct PhotoPreparedSetup {
    Parameters p{};
    ColorScienceGpuParams csParams{};
    ColorConverter::Matrix3x3 toSrgb{};
    ColorConverter::Matrix3x3 toFilm{};
    D3DGeomCanvas geomCanvas{};
    float exposure = 1.0f;
    uint32_t customCurveCount = 0;
    uint32_t targetGamut = 0;
    uint32_t directChannels = 3;
    uint32_t inputW = 0;
    uint32_t inputH = 0;
    uint32_t pw = 0;
    uint32_t ph = 0;
    uint32_t geomW = 0;
    uint32_t geomH = 0;
    size_t inputCount = 0;
    size_t targetCount = 0;
    size_t processingCount = 0;
    bool analogActive = false;
    bool suppressBaseLook = false;
    bool useDcp = false;
    bool useLut = false;
    bool defringeActive = false;
    bool dehazeActive = false;
    bool maskDehazeV5Active = false;
    bool maskContrastV5Active = false;
    bool maskClarityV5Active = false;
    bool maskTextureV5Active = false;
    bool postLookMaskReadsColor = false;
    bool clarityActive = false;
    bool textureActive = false;
    bool sharpenV2Active = false;
    bool otherNativeFilters = false;
    bool nativeFilters = false;
    bool earlyResizeAnalog = false;
    bool earlyResize = false;
    bool doGeom = false;
    bool buildBasicFieldOnGpu = false;
    uint32_t gpuBasicFieldW = 1u;
    uint32_t gpuBasicFieldH = 1u;
    BasicToneGuideQuantiles resolvedBasicQuantiles{};
};

}

namespace sony2fuji {

struct D3D11PhotoRenderer::Impl {
    template <typename T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;
    using Buffer = d3d11_detail::Buffer;
    using Parameters = d3d11_detail::Parameters;
    using D3DSurfaceParams = d3d11_detail::D3DSurfaceParams;
    using PhotoPreparedSetup = d3d11_detail::PhotoPreparedSetup;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11ComputeShader> shader, spatialShader, filterRgbShader, filterProxyShader;
    ComPtr<ID3D11ComputeShader> spotHealShader;
    ComPtr<ID3D11ComputeShader> basicFieldShader, geometryShader, outputSharpenShader, quantizeTpdfShader;
    ComPtr<ID3D11ComputeShader> atmoAnalysisShader, atmoMinHShader, atmoMinVShader, atmoDarkHistShader;
    ComPtr<ID3D11ComputeShader> atmoFindThreshShader, atmoSumPartialsShader, atmoFinalizeAirShader;
    ComPtr<ID3D11ComputeShader> atmoNormDarkShader, atmoTransShader, atmoBox4HShader, atmoBox4VShader;
    ComPtr<ID3D11ComputeShader> atmoBox4HVecShader, atmoBox4VPackShader, atmoBox1HShader, atmoBox1VShader;
    ComPtr<ID3D11ComputeShader> atmoSelfCoeffShader, atmoSelfVCoeffShader, atmoPackClarityShader;
    ComPtr<ID3D11ComputeShader> atmoTexV5DownsampleShader, atmoTexV5BoxHShader, atmoTexV5VarPrepVShader;
    ComPtr<ID3D11ComputeShader> atmoTexV5FinalHShader, atmoTexV5FinalVShader;
    ComPtr<ID3D11ComputeShader> chromaRgbToLabShader, chromaLabToRgbShader, chromaEstimatePatchShader;
    ComPtr<ID3D11ComputeShader> chromaBuildProfileShader, chromaExtractBlurHShader, chromaBlurHShader;
    ComPtr<ID3D11ComputeShader> chromaBlurVShader, chromaGuideProdShader, chromaGuideMeanRowsShader;
    ComPtr<ID3D11ComputeShader> chromaGuideMeanColsShader, chromaGuideCoeffShader, chromaGuideReconstructShader;
    ComPtr<ID3D11ComputeShader> chromaGaussHShader, chromaGaussVSubShader, chromaHighPassShader;
    ComPtr<ID3D11ComputeShader> chromaFineUpdateShader, chromaCoarseDsShader, chromaCoarseUsShader;
    ComPtr<ID3D11ComputeShader> chromaCoarseFinalizeShader;
    ComPtr<ID3D11ComputeShader> localMasksExecuteShader, localMasksSampleAnchorsShader, localMasksBuildBrushPrefixShader;
    ComPtr<ID3D11VertexShader> surfaceVs;
    ComPtr<ID3D11PixelShader> surfacePs;
    ComPtr<ID3D11ComputeShader> surfaceStatsCs;
    ComPtr<ID3D11RasterizerState> surfaceRasterizer;
    ComPtr<ID3D11Buffer> constants, dcpConstants, colorScienceConstants, spatialConstants, filterConstants;
    ComPtr<ID3D11Buffer> basicFieldConstants, atmoConstants, chromaConstants, geometryConstants, outputPostConstants;
    ComPtr<ID3D11Buffer> surfaceConstants, spotHealConstants, localMaskConstants;
    ComPtr<ID3D11Buffer> staging;
    Buffer source, tileSource, processing[2], resized, geomOut, uint8Out, film, basicField;
    Buffer basicBaseField, basicTmpField, basicScratchField;
    Buffer dcpData, dcpInvalid, spAux1, spAux2, spField;
    Buffer spotHealDesc, spotHealAux;
    uint64_t spotHealGpuKey = 0;
    Buffer localMaskDesc, localMaskBuildDesc, localMaskPrefix, localMaskWork0, localMaskWork1, localMaskAux;
    uint64_t localMaskDescHash = 0;
    bool localMaskDescNeedsSample = false;
    GpuBrushPrefixPool localMaskBrushPool{};
    Buffer filterDummy, filterProxyA, filterProxyTmp, filterProxyCore, filterProxyTail, filterGlowCombined;
    Buffer atmoAnalysis, atmoDark, atmoLuma, atmoTmp1, atmoTmp4A, atmoTmp4B;
    Buffer atmoHist, atmoState, atmoPartials, dehazeField, clarityField, maskClarityField, texV5Field;
    Buffer chromaLab, chromaAb, chromaDelta, chromaCand, chromaTmp2, chromaTmp3;
    Buffer chromaScA, chromaScB, chromaGuidedA, chromaGuidedB, chromaPatchWork, chromaTileNoise, chromaProfile;
    Buffer surfaceStatsTotals, surfaceStatsClipDummy, surfaceStatsClipOut;
    LUID adapterLuid{};
    bool hasAdapterLuid = false;
    bool isSoftwareAdapter = false;
    uint64_t revision = 0;
    int sourceWidth = 0, sourceHeight = 0;
    size_t stagingBytes = 0;
    GpuMemoryBudget budget = defaultD3D11MemoryBudget(kPhotoTileBytes);
    GpuExecutionPlan lastPlan{};
    bool lastPlanValid = false;
    bool fitsWithoutOthers = false;  // 计划放不下，但本进程别的部分让出显存就放得下
    uint32_t deviceOomTierMask = 0;
    GpuMemoryLedger* ledger = nullptr;
    ComPtr<IDXGIAdapter1> budgetAdapter;
    uint64_t sourceUploads = 0, readbacks = 0;
    bool lastResident = false;
    std::shared_ptr<LUT3D> cachedLut;
    std::shared_ptr<const DcpLook> cachedDcp;
    std::weak_ptr<const BasicToneV3Field> cachedBasicField;
    DcpGpuUniforms currentDcpUniforms{};
    uint64_t basicFieldGpuKey = 0;
    uint64_t basicQuantilesKey = 0;
    BasicToneGuideQuantiles basicQuantiles{};
    uint64_t dehazeGpuKey = 0;
    uint64_t clarityGpuKey = 0;
    uint64_t maskClarityGpuKey = 0;
    uint64_t texV5GpuKey = 0;
    uint64_t texV5FieldBuilds = 0;
    uint32_t texV5GridW = 0, texV5GridH = 0;
    int32_t texV5Gx0 = 0, texV5Gy0 = 0;
    SpatialGpuParams dehazeParamsCache{};
    SpatialGpuParams clarityParamsCache{};
    SpatialGpuParams maskClarityParamsCache{};
    FilterExecutionContext ownedFilterCtx{};

    ~Impl();
    GpuMemoryBudget currentBudget() const noexcept;

    void initialize();
    void createCbBuffer(UINT size, ComPtr<ID3D11Buffer>& outCb);
    void ensureFilterShaders();
    void ensureLocalMaskShaders();
    void ensureBasicFieldShader();
    void ensureAtmoShaders();
    void ensureSpotHealShader();
    void ensureChromaShaders();
    void ensureGeometryShader();
    void ensureOutputPostShaders();
    void ensureSurfaceShaders();
    void simulateDeviceOom() const;
    void allocateRawBytes(Buffer& buffer, size_t totalBytes);
    void allocateTyped(Buffer& buffer, size_t count, size_t stride, bool writable);
    void allocate(Buffer& buffer, size_t count, bool writable);
    void writeBytes(Buffer& buffer, const void* data, size_t bytes);
    void write(Buffer& buffer, const RGB* pixels, size_t count);
    size_t workspaceBytes() const noexcept;
    void trimDxgi() noexcept;
    void releaseSourceCache() noexcept;
    void releaseGroupsOutside(uint64_t keepGroups) noexcept;
    void releaseTransientAnalysisAndProxyBuffers() noexcept;
    void releaseBandScratch() noexcept;
    void releaseWorkspace() noexcept;

    void ensureStagingBytes(size_t bytes);
    void setBasicToneField(const RenderParams& params);
    void setLut(const std::shared_ptr<LUT3D>& lut);
    void setDcp(const std::shared_ptr<const DcpLook>& dcp);
    void clearDcpInvalid();
    bool hasDcpInvalid();
    void dispatch(Buffer& input, Buffer& output, Parameters params, uint32_t stage,
        uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
        uint32_t sourceRow = 0, uint32_t outputRow = 0, uint32_t rows = 0, uint32_t evalPhase = 0);
    template <class Fn>
    void withMappedReadRange(Buffer& buffer, size_t offsetBytes, size_t bytes, Fn&& fn) {
        checkProcessingCancellation();
        if (bytes == 0u) return;
        ensureStagingBytes(bytes);
        D3D11_BOX box{};
        box.left = static_cast<UINT>(offsetBytes);
        box.right = static_cast<UINT>(offsetBytes + bytes);
        box.bottom = box.back = 1;
        context->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, buffer.data.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        d3d11_detail::checked(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        struct Unmapper {
            ID3D11DeviceContext* ctx;
            ID3D11Buffer* buf;
            ~Unmapper() { ctx->Unmap(buf, 0); }
        } unmap{context.Get(), staging.Get()};
        fn(mapped.pData);
    }
    template <class Fn>
    void withMappedRead(Buffer& buffer, size_t bytes, Fn&& fn) {
        withMappedReadRange(buffer, 0u, bytes, std::forward<Fn>(fn));
    }
    void readRange(Buffer& buffer, size_t offsetPixels, RGB* output, size_t count);
    void read(Buffer& buffer, RGB* output, size_t count);
    void read(Buffer& buffer, ImageData& output);
    void readBanded(Buffer& buffer, ImageData& output);
    void runStage2BandedInto(const GpuSourceSpan& input, Buffer& dstFull, Parameters pStage2,
        uint32_t stageMode, uint32_t pw, uint32_t ph);
    void bands(const GpuSourceSpan& input, uint32_t width, uint32_t height, Parameters params,
        uint32_t stage, ImageData& output, uint32_t evalPhase = 0);
    void bands(const ImageData& input, uint32_t width, uint32_t height, Parameters params,
        uint32_t stage, ImageData& output, uint32_t evalPhase = 0);
    void dispatchSpotHeal(D3DSpotHealGpuParams sp, Buffer& srcBuf, Buffer& dstBuf, uint32_t gw, uint32_t gh);
    static const std::vector<ResolvedSpotHealItem>* resolveSpotHealItems(
        const GpuSourceSpan& input, const ColorConverter::Matrix3x3& toSrgb,
        const float exposureStrength[3], const RenderParams& params,
        std::vector<ResolvedSpotHealItem>& localResolved);
    void runSpotHealBanded(ImageData& host, const GpuSourceSpan& input,
        const ColorConverter::Matrix3x3& toSrgb, const float exposureStrength[3],
        uint32_t pw, uint32_t ph, const RenderParams& params);
    void runSpotHealItemBanded(ImageData& host, const SpotHealItem& item, const ResolvedSpotHealItem& res,
        const SubRectMap& outerRoi, const SpotHealAuxPatchSet* outerAuxPatches,
        uint32_t pw, uint32_t ph, bool unbounded);

    void uploadSpField(const std::vector<float>* data);
    void dispatchSpatial(const SpatialGpuParams& sp, Buffer& srcBuf, Buffer& dstBuf, Buffer& auxBuf,
        Buffer* fieldOverride = nullptr);
    void spatialBands(const ImageData& input, ImageData& output, SpatialGpuParams spTemplate, uint32_t halo,
        const std::vector<float>* fieldData);
    void spatialTextureBands(const ImageData& input, ImageData& output, float sigma, float strength);
    void spatialSharpenV2Bands(const ImageData& input, ImageData& output, float amount,
        const SharpenV2Options& opts, bool unbounded = false);
    void runSpatialResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
        SpatialGpuParams sp, const std::vector<float>* fieldData, Buffer* fieldOverride = nullptr);
    void runTextureResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float sigma, float strength);
    void runSharpenV2Resident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
        float amount, const SharpenV2Options& opts, bool unbounded = false);
    void dispatchBasicField(D3DBasicFieldGpuParams p, Buffer* srcRgb, Buffer* srcF2, Buffer& dstF2, uint32_t count);
    void buildBasicFieldGpu(Buffer& srcRgb, uint32_t srcW, uint32_t srcH, uint32_t fw, uint32_t fh,
        const ColorConverter::Matrix3x3& toSrgb, const RGB& unitWb, float scalarExp,
        uint64_t sourceRev, const RenderParams& params);
    void dispatchAtmo(ID3D11ComputeShader* sh, D3DAtmoFieldGpuParams p,
        const Buffer* srvs[6], const Buffer* uavs[5],
        uint32_t dispatchCount, uint32_t groupSize, bool explicitGroups);
    void buildDehazeAnalysisGpu(Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
        ProcessingVersion version, uint32_t targetGamut, SpatialGpuParams& outTemplate);
    void buildClarityFieldGpu(Buffer& currentRgb, uint32_t pw, uint32_t ph, uint32_t aw, uint32_t ah,
        bool basicV3Atmo, SpatialGpuParams& outTemplate);
    void runClarityV5Resident(Buffer*& cur, const std::function<Buffer&()>& nextSlot,
        uint32_t pw, uint32_t ph, int diagSrcW, int diagSrcH, const RenderParams& params,
        const PhotoPreparedSetup& setup, uint64_t clarityKey, const Buffer* weightBuf);
    void buildTextureV5FieldGpu(Buffer& srcRgb, uint32_t srcW, uint32_t srcH,
        const TextureV5GridParams& grid, int32_t originX, int32_t originY,
        uint32_t targetGamut, bool allowCache, uint64_t cacheKey,
        uint32_t& outGw, uint32_t& outGh, int32_t& outGx0, int32_t& outGy0, TextureV5Field* cachePtr = nullptr);
    void runTextureV5Resident(Buffer*& cur, const std::function<Buffer&()>& nextSlot,
        uint32_t pw, uint32_t ph, const RenderParams& params, const PhotoPreparedSetup& setup,
        uint64_t cacheKey, const Buffer* weightBuf);
    void spatialTextureV5Bands(const ImageData& input, ImageData& output, const RenderParams& params,
        const PhotoPreparedSetup& setup, const LocalMaskSavedWeights* savedWeightsIn);
    void dispatchChroma(ID3D11ComputeShader* sh, D3DChromaGpuParams p,
        const Buffer* srvs[6], const Buffer* uavs[6], uint32_t dispatchCount, bool explicitGroups);
    void dispatchChromaGuidedStrips(const D3DChromaGpuParams& cp, size_t guidedBufBytes,
        Buffer& gBuf, Buffer& inAb, Buffer& outDelta,
        uint32_t gW, uint32_t gH, uint32_t radius, uint32_t isCoarse);
    void runChromaDenoiseGpu(Buffer& currentRgb, Buffer& scratchRgb, uint32_t cw, uint32_t ch, int mode,
        uint32_t targetGamut = 0u, bool allowUnbounded = false);

    void dispatchFilterRgb(FilterParams fp, Buffer& srcRgb, Buffer* srcFloatB, Buffer& dstRgb);
    void dispatchFilterProxy(FilterParams fp, Buffer& srcRgb, Buffer* srcA, Buffer* srcB, Buffer& dstA);
    void runDetailResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, uint32_t direction, float amount,
        bool unbounded = false);
    void runPhotoEffectsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
        const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {}, bool unbounded = false);
    void buildFilmOpticsProxy(Buffer& srcBuf, uint32_t w, uint32_t h, bool isBloom,
        float thresh, float radiusParam, uint32_t& outW, uint32_t& outH, size_t& outFloats);
    bool runFilmOpticsResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h,
        const FilmOpticsOptions& options, const FilmOpticsField* precomputedField = nullptr,
        const SubRectMap& roiMap = {}, bool unbounded = false);
    void dispatchLocalMask(ID3D11ComputeShader* sh, D3DLocalMaskGpuParams p,
        const Buffer* srvs[6], const Buffer* uavs[3], uint32_t dispatchCount,
        uint32_t maxChunkElems = 65535u * 128u);
    static uint32_t localMaskLayerBandHalo(const LocalMaskGpuLayerDispatchMeta& meta) noexcept;
    void executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
        uint32_t w, uint32_t h, uint32_t totalPoints, Buffer*& curPtr,
        const std::function<Buffer&()>& nextSlotFn, const Buffer* prefixBuf = nullptr,
        const Buffer* dehazeFieldBuf = nullptr,
        LocalMaskGpuPassMode postLookPassMode = LocalMaskGpuPassMode::NonSpatial,
        const Buffer* weightBuf = nullptr, bool bandedWeightSlot0 = false, bool preSavedWeights = false);
    void runLocalMasksResident(Buffer*& curPtr, const std::function<Buffer&()>& nextSlotFn,
        uint32_t w, uint32_t h, const RenderParams& params,
        const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr,
        const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr, const Buffer* dehazeFieldBuf = nullptr,
        Buffer* savedWeightBufOut = nullptr, const Buffer* savedWeightBufIn = nullptr);
    void runLocalMasksBanded(ImageData& host, uint32_t pw, uint32_t ph, const RenderParams& params,
        const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr,
        const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr, const Buffer* dehazeFieldBuf = nullptr,
        LocalMaskSavedWeights* savedWeightsOut = nullptr, const LocalMaskSavedWeights* savedWeightsIn = nullptr);
    void runToneAndContrastMasksResident(const RenderParams& params, const PhotoPreparedSetup& setup,
        const Parameters& activeP, uint32_t stageMode, Buffer*& cur,
        const std::function<Buffer&()>& nextSlot, const Buffer* weightBuf = nullptr);
    void runToneAndContrastMasksBanded(ImageData& img, const RenderParams& params, const PhotoPreparedSetup& setup,
        const Parameters& activeP, uint32_t bpw, uint32_t bph, uint32_t stageMode,
        const LocalMaskSavedWeights* savedWeightsIn = nullptr);
    void runGeometryResident(Buffer& srcBuf, Buffer& dstBuf, D3DGeometryGpuParams gp);

    void runOutputSharpenResident(Buffer& srcBuf, Buffer& dstBuf, uint32_t w, uint32_t h, float strength,
        bool unbounded = false, uint32_t targetGamut = 0u);
    void runQuantizeTpdfResident(Buffer& srcBuf, uint32_t w, uint32_t h, uint32_t channels,
        OwnedPixelBuffer& outBuf, uint32_t targetGamut = 0u);
    void flushAndWait();
    void writeGpuSurfaceAndStats(Buffer& srcBuf, uint32_t w, uint32_t h,
        ID3D11Texture2D* sharedTex, const D3D11_TEXTURE2D_DESC& texDesc, GpuRenderStatsRequest* stats);

    void buildAndUploadBasicField(const RenderParams& params, const RGB* srcPixels, int srcW, int srcH,
        const ColorConverter::Matrix3x3& mat, const RGB& exposureWb,
        bool applyCalibBeforeField, Parameters& targetParams,
        BasicToneGuideQuantiles* outQuantiles = nullptr);
    void buildBasicFieldCpuFallback(const GpuSourceSpan& input, const RenderParams& params,
        const ColorConverter::Matrix3x3& toSrgb, Parameters& p);
    void runSpotHealAndPrepareBasicTone(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, Buffer*& cur, const std::function<Buffer&()>& nextSlot,
        Parameters& pId, bool basicFieldAlreadyBuilt = false);
    void applyDehazeResident(const RenderParams& params, const PhotoPreparedSetup& setup,
        uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot,
        bool& builtGpuDehaze, uint32_t& builtAw, uint32_t& builtAh, uint64_t& builtKey,
        const Buffer* weightBuf = nullptr);
    bool runResidentDiffusionAndDefringe(const RenderParams& params, const PhotoPreparedSetup& setup,
        int diagSrcW, int diagSrcH, Buffer*& cur, const std::function<Buffer&()>& nextSlot, GpuRenderOutcome& outcome);
    bool runResidentAnalogFilmLook(const RenderParams& params, const PhotoPreparedSetup& setup,
        const Parameters& activeP, int diagSrcW, int diagSrcH, Buffer*& cur,
        const std::function<Buffer&()>& nextSlot, GpuRenderOutcome& outcome);
    bool runResidentPreLookAndLook(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur,
        const std::function<Buffer&()>& nextSlot, bool& builtGpuDehaze, uint32_t& builtAw, uint32_t& builtAh,
        uint64_t& builtKey, Buffer& preLookWeightBuf, GpuRenderOutcome& outcome);
    void runResidentPostLookAndGeometry(const RenderParams& params, const PhotoPreparedSetup& setup,
        uint32_t width, uint32_t height, uint64_t dehazeKey, int diagSrcW, int diagSrcH, Buffer*& cur,
        const std::function<Buffer&()>& nextSlot, bool& usedFilterShader, bool& builtGpuClarity,
        uint32_t& builtClarityAw, uint32_t& builtClarityAh, uint64_t& builtClarityKey,
        Buffer& preLookWeightBuf, GpuRenderOutcome& outcome);
    bool publishResidentOutput(const RenderParams& params, uint32_t width, uint32_t height,
        const PhotoPreparedSetup& setup, ID3D11Texture2D* sharedTex, const D3D11_TEXTURE2D_DESC& sharedTexDesc,
        Buffer* cur, bool usedFilterShader, ImageData& output, GpuRenderOutcome& outcome);
    bool renderResidentPath(const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t revision, PhotoPreparedSetup& setup, ID3D11Texture2D* sharedTex,
        const D3D11_TEXTURE2D_DESC& sharedTexDesc, ImageData& output, GpuRenderOutcome& outcome);

    void applyDehazeBanded(ImageData& img, const RenderParams& params, const PhotoPreparedSetup& setup,
        uint32_t bpw, uint32_t bph, int diagSrcW, int diagSrcH, const LocalMaskSavedWeights* savedWeightsIn = nullptr);
    bool runBandedPostLookTail(ImageData& native, const RenderParams& params, const PhotoPreparedSetup& setup,
        uint32_t bpw, uint32_t bph, uint32_t bandOutW, uint32_t bandOutH,
        int diagSrcW, int diagSrcH, GpuRenderOutcome& outcome,
        const LocalMaskSavedWeights* savedWeightsIn = nullptr);
    bool runPartialResidentPreLook(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, int diagSrcW, int diagSrcH,
        ImageData& preLookLinear, GpuRenderOutcome& outcome, LocalMaskSavedWeights* savedWeightsOut = nullptr);
    bool renderPartialResidentPath(const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
        const PhotoPreparedSetup& setup, ImageData& output, GpuRenderOutcome& outcome);
    void runBandedPreLookCalibAndTone(ImageData& native, const RenderParams& params,
        const PhotoPreparedSetup& setup, Parameters& pId, BasicToneGuideQuantiles* outQuantiles = nullptr);
    bool runBandedPreLookStages(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, int diagSrcW, int diagSrcH,
        ImageData& postLook, GpuRenderOutcome& outcome,
        LocalMaskSavedWeights* savedWeightsOut = nullptr);
    bool runBandedNativeAnalogStages(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, uint32_t bpw, uint32_t bph, uint32_t stageMode,
        int diagSrcW, int diagSrcH, ImageData& native, GpuRenderOutcome& outcome);
    bool runBandedNativeStages(const GpuSourceSpan& input, const RenderParams& params,
        const PhotoPreparedSetup& setup, uint32_t bpw, uint32_t bph, uint32_t stageMode,
        int diagSrcW, int diagSrcH, ImageData& native, GpuRenderOutcome& outcome);
    bool renderBandedPath(const GpuSourceSpan& input, const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t revision, PhotoPreparedSetup& setup, ImageData& output, GpuRenderOutcome& outcome);

    void prepareShaderParams(const GpuSourceSpan& input, ColorSpace inputSpace, const RenderParams& params,
        uint32_t width, uint32_t height, uint64_t revision, PhotoPreparedSetup& setup);
    bool buildAndCheckExecutionPlan(const RenderParams& params, uint32_t width, uint32_t height,
        GpuExecutionTier tierFloor, PhotoPreparedSetup& setup, GpuRenderOutcome& outcome);
};

}
