#pragma once

#include "backends/gpu/gles/gles_photo.h"
#include "backends/gpu/gles/gles_photo_shader.h"
#include "backends/gpu/gles/gles_pixel_contract.h"
#include "backends/gpu/gles/gles_program_cache.h"
#include "backends/gpu/gles/gles_recovery.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/lut_gpu_internal.h"
#include "backends/gpu/common/photo_bands.h"
#include "backends/gpu/common/photo_color_science_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "backends/gpu/common/prelook_bands.h"
#include "base/gpu_memory_budget.h"
#include "base/image_stats.h"
#include "base/processing_cancellation.h"
#include "base/quantize_dither.h"
#include "domain/color/photo_lut.h"
#include "domain/effects/chroma_denoise.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/recipe/analog_internal.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji {

namespace gles_photo_detail {

constexpr size_t kCacheBytes = 64 * 1024 * 1024;
constexpr GLuint kWorkgroup = GlesPhotoPixelContract::kWorkgroupSize;
constexpr GLuint kFilterGroupSize = 128;
static_assert(sizeof(RGB) == GlesPhotoPixelContract::kSsboPixelBytes);

struct alignas(16) CurveUbo {
    uint32_t curveCounts[4]{};
    uint32_t curveFlags[4]{};
    float parametricAmps[4]{};
    float parametricSplits[4]{};
    float curveRanges[128][4]{};
    float curveTangents[128][4]{};
};
static_assert(sizeof(CurveUbo) == 4160, "GLES CurveUbo std140 layout");

struct alignas(16) BasicFieldUbo {
    uint32_t dims[4];
    uint32_t flags[4];
    float row0[4];
    float row1[4];
    float row2[4];
    float wb[4];
};

struct alignas(16) AtmoUbo {
    uint32_t dims[4];
    uint32_t cfg[4];
    uint32_t extra[4];
    float scalars[4];
};

struct alignas(16) ChromaUbo {
    uint32_t dims[4];
    uint32_t tile[4];
    uint32_t band[4];
    uint32_t misc[4];
    float cfg[4];
    uint32_t extra[4];
};

struct alignas(16) GeometryUbo {
    uint32_t dims[4];
    int32_t canvas[4];
    int32_t rotFlags[4];
    uint32_t mode[4];
    float dfTrig[4];
    float persp[4];
};

struct alignas(16) OutputPostUbo {
    uint32_t dims[4];
    float cfg[4];
};

struct alignas(16) GlesLocalMaskUbo {
    uint32_t dims[4]{};
    uint32_t dispatch[4]{};
    float blurCfg[4]{};
};

struct GlesGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    GeometryUbo params{};
};

template <typename T>
inline uint64_t fnvHashVal(uint64_t h, const T& val) noexcept {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&val);
    for (size_t i = 0; i < sizeof(T); ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

struct ScopedGlTexture {
    GLuint id = 0;
    ScopedGlTexture() = default;
    explicit ScopedGlTexture(GLuint tex) : id(tex) {}
    ScopedGlTexture(const ScopedGlTexture&) = delete;
    ScopedGlTexture& operator=(const ScopedGlTexture&) = delete;
    ~ScopedGlTexture() { reset(); }
    void reset() {
        if (id) {
            glDeleteTextures(1, &id);
            id = 0;
        }
    }
};

struct ScopedSsboReadMap {
    GLuint buffer = 0;
    const void* ptr = nullptr;
    ScopedSsboReadMap(GLuint buf, size_t offsetBytes, size_t bytes);
    ScopedSsboReadMap(GLuint buf, size_t bytes) : ScopedSsboReadMap(buf, 0u, bytes) {}
    void finish();
    ~ScopedSsboReadMap();
    ScopedSsboReadMap(const ScopedSsboReadMap&) = delete;
    ScopedSsboReadMap& operator=(const ScopedSsboReadMap&) = delete;
};

struct EglContextBinding {
    EGLDisplay previousDisplay = EGL_NO_DISPLAY;
    EGLContext previousContext = EGL_NO_CONTEXT;
    EGLSurface previousRead = EGL_NO_SURFACE;
    EGLSurface previousDraw = EGL_NO_SURFACE;
    EGLenum previousApi = EGL_NONE;
    EGLDisplay display = EGL_NO_DISPLAY;
    bool bound = false;
    EGLint error = EGL_SUCCESS;
    EglContextBinding(EGLDisplay d, EGLSurface s, EGLContext c);
    ~EglContextBinding();
    EglContextBinding(const EglContextBinding&) = delete;
    EglContextBinding& operator=(const EglContextBinding&) = delete;
};

#if defined(__ANDROID__) || (defined(__linux__) && !defined(SONY2FUJI_FAKE_EGL_GLES))
#define SONY2FUJI_GLES_HAS_SURFACE 1
using GlesEglImage = void*;
using GlesEglSync = void*;
using GlesEglTime = uint64_t;
using GlesGlEglImage = void*;
constexpr EGLenum kEglNativeBufferAndroid = 0x3140;
constexpr EGLenum kEglGlTexture2DKhr = 0x30B1;
constexpr EGLenum kEglLinuxDmaBufExt = 0x3270;
constexpr EGLint kEglLinuxDrmFourccExt = 0x3271;
constexpr EGLint kEglDmaBufPlane0FdExt = 0x3272;
constexpr EGLint kEglDmaBufPlane0OffsetExt = 0x3273;
constexpr EGLint kEglDmaBufPlane0PitchExt = 0x3274;
constexpr EGLint kEglDmaBufPlane0ModLoExt = 0x3443;
constexpr EGLint kEglDmaBufPlane0ModHiExt = 0x3444;
constexpr EGLint kEglImagePreservedKhr = 0x30D2;
constexpr EGLenum kEglSyncFenceKhr = 0x30F9;
constexpr EGLint kEglSyncFlushCommandsBitKhr = 0x0001;
constexpr GlesEglTime kEglForeverKhr = 0xFFFFFFFFFFFFFFFFULL;
constexpr uint32_t kDrmFormatAbgr8888 = 0x34324241u;
constexpr uint32_t kDrmFormatArgb8888 = 0x34325241u;
constexpr uint32_t kLinuxDmabufFlagModifier = 1u;
constexpr uint32_t kLinuxDmabufFlagExport = 2u;

struct LinuxDmabufExportSlot {
    int32_t fd = -1;
    uint32_t drmFourcc = 0u;
    uint32_t strideBytes = 0u;
    uint32_t offsetBytes = 0u;
    uint64_t drmModifier = 0x00ffffffffffffffULL;
    uint32_t planeCount = 0u;
    uint32_t reserved = 0u;
};
static_assert(sizeof(LinuxDmabufExportSlot) == 32u, "LinuxDmabufExportSlot ABI size");

using FnEglGetNativeClientBufferAndroid = EGLClientBuffer (*)(const struct AHardwareBuffer*);
using FnEglCreateImageKhr = GlesEglImage (*)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint*);
using FnEglDestroyImageKhr = EGLBoolean (*)(EGLDisplay, GlesEglImage);
using FnGlEglImageTargetTexture2DOes = void (*)(GLenum, GlesGlEglImage);
using FnGlEglImageTargetTexStorageExt = void (*)(GLenum, GlesGlEglImage, const GLint*);
using FnEglCreateSyncKhr = GlesEglSync (*)(EGLDisplay, EGLenum, const EGLint*);
using FnEglClientWaitSyncKhr = EGLint (*)(EGLDisplay, GlesEglSync, EGLint, GlesEglTime);
using FnEglDestroySyncKhr = EGLBoolean (*)(EGLDisplay, GlesEglSync);
using FnEglExportDmaBufImageQueryMesa = EGLBoolean (*)(EGLDisplay, GlesEglImage, int*, int*, uint64_t*);
using FnEglExportDmaBufImageMesa = EGLBoolean (*)(EGLDisplay, GlesEglImage, int*, EGLint*, EGLint*);

struct GlesHwBufferExt {
    bool probed = false;
    bool supported = false;
    bool hasDmaBufImport = false;
    bool hasDmaBufImportModifiers = false;
    bool hasDmaBufExport = false;
    bool hasImageStorage = false;
    bool hasFenceSync = false;
    bool isSoftwareRenderer = false;
    FnEglGetNativeClientBufferAndroid getNativeClientBuffer = nullptr;
    FnEglCreateImageKhr createImage = nullptr;
    FnEglDestroyImageKhr destroyImage = nullptr;
    FnGlEglImageTargetTexture2DOes imageTargetTexture2D = nullptr;
    FnGlEglImageTargetTexStorageExt imageTargetTexStorage = nullptr;
    FnEglCreateSyncKhr createSync = nullptr;
    FnEglClientWaitSyncKhr clientWaitSync = nullptr;
    FnEglDestroySyncKhr destroySync = nullptr;
    FnEglExportDmaBufImageQueryMesa exportDmaBufQuery = nullptr;
    FnEglExportDmaBufImageMesa exportDmaBuf = nullptr;
};

GlesHwBufferExt probeGlesHwBufferExt(EGLDisplay display) noexcept;
#if !defined(__ANDROID__)
bool validateLinuxDmabufImportFd(
    int32_t fd,
    uint32_t w,
    uint32_t h,
    uint32_t strideBytes,
    uint64_t offsetBytes,
    bool softwareRenderer
) noexcept;
#endif
#endif

EGLDisplay sharedDisplay(bool* outRejectedUnsupported = nullptr);
void checkGL();
GLuint makeProgram(const char* label, const std::string& sourceText,
    gles_detail::GlesProgramCacheStats* stats = nullptr);
GlesGeomCanvas buildGlesGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept;

inline int nextPingPongSlot(int curIdx) noexcept {
    return curIdx == 0 ? 2 : 0;
}

struct GlesPhotoContext {
    enum class CacheMode { None, PreviewResized, RawSource };
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLuint program = 0, spatialProgram = 0, filterProgram = 0, spotHealProgram = 0;
    GLuint analogUploadProgram = 0, analogReadbackProgram = 0;
    GLuint basicFieldProgram = 0, atmoProgram = 0, geometryProgram = 0, outputPostProgram = 0;
    GLuint chromaPrograms[kPhotoChromaStageCount]{};
    GLuint lmMasksProgram = 0, lmBlurProgram = 0;
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    GLuint surfaceStoreProgram = 0, surfaceStatsProgram = 0, surfaceBlitProgram = 0;
#endif
    GLuint buffers[7]{};
    GLuint filterBuffers[6]{};
    GLuint workBuffers[10]{};
    GLuint lmBuffers[5]{};
    GLuint lmBuildDescBuf = 0;
    size_t lmBuildDescCap = 0;
    GpuBrushPrefixPool lmBrushPool{};
    GLuint chromaBuffers[8]{};
    GLuint chromaCoarseBufs[4]{};
    GLuint spotHealBuffers[2]{};
    GLuint texV5FieldBuf = 0;
    size_t texV5FieldCap = 0;
    GLuint maskClarityFieldBuf = 0;
    size_t maskClarityFieldCap = 0;
    GLuint curveUbo = 0, dcpUbo = 0, colorScienceUbo = 0, spatialUbo = 0, filterUbo = 0, texture = 0;
    GLuint basicFieldUbo = 0, atmoUbo = 0, chromaUbo = 0, geometryUbo = 0, outputPostUbo = 0, lmUbo = 0;
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    GLuint surfaceFbo = 0, surfaceVao = 0, surfaceStagingTex = 0;
    uint32_t surfaceStagingW = 0, surfaceStagingH = 0;
    GLuint statsHistBuf = 0, statsClipBuf = 0;
    size_t statsClipCapacity = 0;
#endif
    size_t capacities[7]{}, filterCapacities[6]{}, workCapacities[10]{}, lmCapacities[5]{},
           chromaCapacities[8]{}, chromaCoarseCapacities[4]{}, spotHealCapacities[2]{};
    uint64_t lmDescHash = 0;
    bool lmDescNeedsSample = false;
    size_t blockLimit = 0, dispatchLimit = 0;
    size_t activeResidentLimit = gles_photo_detail::kCacheBytes;
    size_t activeBandLimit = kPhotoTileBytes;
    size_t activeMaxBufferLimit = gles_photo_detail::kCacheBytes;
    uint32_t filterDispatchLimit = 0;
    GLint textureLimit = 0, maxTexture2D = 0, maxSharedMem = 0, maxSsboBlocks = 0;
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    GLint tex2DLimit = 0;
    gles_photo_detail::GlesHwBufferExt hwExt{};
#endif
    CacheMode cachedMode = CacheMode::None;
    uint64_t cachedRevision = 0;
    uint32_t cachedWidth = 0, cachedHeight = 0;
    bool cachedAreaResize = false;
    uint64_t basicFieldCacheKey = 0;
    uint32_t basicFieldCacheW = 0, basicFieldCacheH = 0;
    uint64_t basicQuantilesKey = 0;
    BasicToneGuideQuantiles basicQuantiles{};
    uint64_t dehazeCacheKey = 0;
    uint32_t dehazeCacheAw = 0, dehazeCacheAh = 0;
    float dehazeCacheMinTrans = 0.2f;
    uint64_t clarityCacheKey = 0;
    uint32_t clarityCacheAw = 0, clarityCacheAh = 0, clarityCacheGamut = 0;
    ProcessingVersion clarityCacheVersion = ProcessingVersion::Legacy;
    uint64_t maskClarityCacheKey = 0;
    uint32_t maskClarityCacheAw = 0, maskClarityCacheAh = 0, maskClarityCacheGamut = 0;
    uint64_t texV5CacheKey = 0;
    uint64_t texV5FieldBuilds = 0;
    uint32_t texV5GridW = 0, texV5GridH = 0;
    int32_t texV5Gx0 = 0, texV5Gy0 = 0;
    uint64_t spotHealCacheKey = 0;
    uint64_t sourceUploads = 0, readbacks = 0;
    bool lastResident = false;
    gles_detail::GlesProgramCacheStats programCacheStats{};
    std::shared_ptr<LUT3D> cachedLut;

    ~GlesPhotoContext();
    void initialize();
    GLint uniform(const char* name) const { return glGetUniformLocation(program, name); }
    void sizeUniform(const char* name, uint32_t width, uint32_t height);
    void matrixUniform(const char* name, const ColorConverter::Matrix3x3& matrix);
    void allocate(int index, size_t bytes);
    void upload(const RGB* data, size_t bytes);
    void setAuxAndDcp(const RenderParams& params, bool useDcp);
    bool hasDcpInvalid();
    void uploadField(const std::vector<float>* data);
    void ensureDummyAux();
    void dispatchSpatial(const SpatialGpuParams& sp, int srcIndex, int dstIndex, int auxIndex);
    void dispatch(int source, int destination, size_t count, uint32_t inputRow, uint32_t outputRow,
                  uint32_t offset, int stage, int evalPhase = 0);
    void readBufferRange(int index, size_t offsetPixels, RGB* destination, size_t count);
    void readBuffer(int index, RGB* destination, size_t bytes);
    void shrinkSsbo(GLuint buf, size_t& cap) noexcept;
    void read(RGB* destination, size_t bytes) { readBuffer(2, destination, bytes); }
    void ensureFilterProgram();
    void allocateFilter(int idx, size_t bytes);
    void dispatchFilter(FilterParams params, GLuint srcA, GLuint srcB, GLuint outA, GLuint outB = 0);
    void runPhotoResident(int srcIdx, int dstIdx, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                          int stage, int evalPhase);
    void runSpatialResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, SpatialGpuParams sp,
                            const std::vector<float>* fieldData);
    void runTextureResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, float sigma, float strength);
    void buildTextureV5FieldGpu(GLuint srcBuf, uint32_t srcW, uint32_t srcH,
                                const TextureV5GridParams& grid, int32_t originX, int32_t originY,
                                uint32_t targetGamut, bool allowCache, uint64_t cacheKey,
                                uint32_t& outGw, uint32_t& outGh, int32_t& outGx0, int32_t& outGy0,
                                TextureV5Field* cachePtr = nullptr);
    void runTextureV5Resident(int& curIdx, uint32_t w, uint32_t h, const RenderParams& params,
                              uint32_t targetGamut, uint64_t cacheKey, bool maskTexActive, GLuint preLookWeightBuf);
    void spatialTextureV5Bands(const ImageData& input, ImageData& output, const RenderParams& params,
                               uint32_t targetGamut, bool maskTexActive,
                               const LocalMaskSavedWeights* savedWeightsIn);
    void runSharpenV2Resident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, float amount,
                              const SharpenV2Options& opts, bool unbounded = false);
    void ensureLocalMaskPrograms();
    void allocateLmBuffer(int idx, size_t bytes);
    bool ensureLmPrefixBuffer(size_t bytes);
    void dispatchLocalMask(GLuint prog, gles_photo_detail::GlesLocalMaskUbo ubo, GLuint srcBuf, GLuint dstBuf,
                           GLuint descBuf, GLuint auxBuf, size_t totalCount,
                           GLuint prefixBuf = 0u, size_t maxChunkElems = 0u, bool flushPerChunk = false,
                           GLuint basicFieldBuf = 0u);
    void executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
                               uint32_t w, uint32_t h, uint32_t totalPoints, int& curIdx, GLuint prefixBuf = 0u,
                               GLuint basicFieldBuf = 0u,
                               LocalMaskGpuPassMode postLookMode = LocalMaskGpuPassMode::NonSpatial,
                               GLuint weightBuf = 0u, bool bandedWeightSlot0 = false, bool preSavedWeights = false);
    void runLocalMasksResident(int& curIdx, uint32_t w, uint32_t h, const RenderParams& params,
                               const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr, GLuint basicFieldBuf = 0u,
                               const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr,
                               GLuint* savedWeightBufOut = nullptr, GLuint savedWeightBufIn = 0u);
    void runLocalMasksBanded(ImageData& host, const RenderParams& params,
                             const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr, GLuint basicFieldBuf = 0u,
                             const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr,
                             LocalMaskSavedWeights* savedWeightsOut = nullptr,
                             const LocalMaskSavedWeights* savedWeightsIn = nullptr);
    void runDetailResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, uint32_t direction, float amount,
                           bool unbounded = false);
    void runPhotoEffectsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                 const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {},
                                 bool unbounded = false);
    bool runFilmOpticsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, const FilmOpticsOptions& options,
                               const FilmOpticsField* precomputedField = nullptr,
                               const SubRectMap& roiMap = {}, bool unbounded = false);
    void releaseSourceCache();
    void releaseWorkspace();
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
    void ensureWorkBuffers();
    void allocateWork(int idx, size_t bytes);
    void allocateMaskClarityField(size_t bytes);
    void ensureChromaBuffers();
    void allocateChroma(int idx, size_t bytes);
    void allocateChromaCoarse(int idx, size_t bytes);
    void ensureBasicFieldProgram();
    void ensureAtmoProgram();
    void ensureChromaPrograms();
    void ensureGeometryProgram();
    void ensureOutputPostProgram();
    void ensureSpotHealProgram();
    void allocateSpotHealBuf(int idx, size_t bytes);
    void dispatchSpotHeal(uint32_t passKind, uint32_t itemIdx, uint32_t w, uint32_t h,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                          int srcIdx, int dstIdx, size_t dispatchElems);
    void runSpotHealBanded(ImageData& host, const GpuSourceSpan& input,
                           const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWb,
                           const RenderParams& params);
    void computeBasicToneFieldGpu(const RenderParams& params, int srcIdx, uint32_t srcW, uint32_t srcH,
                                  const ColorConverter::Matrix3x3& toSrgb, uint64_t revision,
                                  uint32_t& outGw, uint32_t& outGh, bool applyMatrixAndExp = true);
    void setAuxFromGpuBasicField(const RenderParams& params, bool useDcp, uint32_t gw, uint32_t gh);
    void runSpatialResidentWithBuffer(int srcIdx, int dstIdx, uint32_t w, uint32_t h, SpatialGpuParams sp,
                                      GLuint fieldBuf);
    void runDehazeGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                      ProcessingVersion version, uint32_t targetGamut, uint64_t cacheKey,
                      DehazeAnalysis* cachePtr, bool syncCache,
                      SpatialGpuParams& spDehaze, GLuint& outFieldBuf);
    void runClarityV5Gpu(int curIdx, uint32_t w, uint32_t h, int sw, int sh,
                         uint32_t targetGamut, uint64_t cacheKey, ClarityField* cachePtr,
                         bool isMaskSlot, SpatialGpuParams& spClarity, GLuint& outFieldBuf);
    void runClarityGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                       ProcessingVersion version, uint32_t targetGamut, uint64_t cacheKey,
                       ClarityField* cachePtr, bool syncCache,
                       SpatialGpuParams& spClarity, GLuint& outFieldBuf);
    void runClarityV5Resident(int& curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                              const RenderParams& params, uint32_t targetGamut, uint64_t clarityKey,
                              bool maskClarityV5Active, bool syncCache, GLuint weightBuf);
    void runChromaDenoiseGpu(int srcIdx, int dstIdx, uint32_t w, uint32_t h, int mode,
                             uint32_t targetGamut = 0u, bool allowUnbounded = false);
    void runGeometryResident(int srcIdx, int dstIdx, uint32_t srcW, uint32_t srcH,
                             const GeometryOptions& opt, uint32_t& outW, uint32_t& outH);
    void runOutputSharpenResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, OutputSharpening level,
                                  bool unbounded = false, uint32_t targetGamut = 0u);
    void runQuantizeTpdfToWork9(int srcIdx, uint32_t w, uint32_t h, uint32_t channels, uint32_t targetGamut = 0u);
    void runQuantizeTpdfResident(int srcIdx, uint32_t w, uint32_t h, uint32_t channels, OwnedPixelBuffer& outBuffer,
                                 uint32_t targetGamut = 0u);
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    void ensureSurfaceStoreProgram();
    void ensureSurfaceBlitPipeline();
    void ensureSurfaceStatsProgram();
    void computeSurfaceStatsFromWork9(uint32_t w, uint32_t h, GpuRenderStatsRequest* stats);
    void writeSurfaceRgba8FromSsbo(int srcIdx, uint32_t w, uint32_t h, const GpuSurfaceDesc& desc,
                                   GpuRenderStatsRequest* stats, uint32_t targetGamut = 0u);
#else
    void writeSurfaceRgba8FromSsbo(int srcIdx, uint32_t w, uint32_t h, const GpuSurfaceDesc& desc,
                                   GpuRenderStatsRequest* stats, uint32_t targetGamut = 0u);
#endif
    void clearStickyErrors();
    void setLut(const std::shared_ptr<LUT3D>& lut);
    void bands(const GpuSourceSpan& input, uint32_t width, uint32_t height, int stage, ImageData* output,
               int evalPhase = 0, bool areaDownscale = false);
    void bands(const ImageData& input, uint32_t width, uint32_t height, int stage, ImageData* output,
               int evalPhase = 0, bool areaDownscale = false);
    void spatialBands(const ImageData& input, ImageData& output, SpatialGpuParams spTemplate, uint32_t halo,
                      const std::vector<float>* fieldData);
    void spatialTextureBands(const ImageData& input, ImageData& output, float sigma, float strength);
    void spatialSharpenV2Bands(const ImageData& input, ImageData& output, float amount,
                               const SharpenV2Options& opts, bool unbounded = false);
    void ensureAnalogTransferPrograms();
    void copySsboToAnalogTexture(int srcSlot, GLuint tex, uint32_t w, uint32_t h);
    void copyAnalogTextureToSsbo(GLuint tex, int dstSlot, uint32_t w, uint32_t h);
    GLuint createAnalogTexture(int w, int h);
    void uploadAnalogTexture(GLuint tex, const ImageData& src);
    void readAnalogTexture(GLuint tex, ImageData& dst);

private:
    void buildFilmOpticsProxy(int srcIdx, uint32_t w, uint32_t h, bool isBloom, float thresh, float radiusParam,
                              uint32_t& outW, uint32_t& outH, size_t& outFloats);
    void runChromaTilePass(uint32_t w, uint32_t h, uint32_t w4, uint32_t h4, int mode,
                           gles_photo_detail::ChromaUbo& ubo);
    void runChromaCoarsePass(uint32_t w, uint32_t h, uint32_t w4, uint32_t h4, GLuint fullGroups,
                             gles_photo_detail::ChromaUbo& ubo);
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    bool tryWriteSurfaceDirect(uint32_t w, uint32_t h, bool swapRb, gles_photo_detail::GlesEglImage eglImg, GLuint& eglTex);
    void writeSurfaceBlitFallback(uint32_t w, uint32_t h, bool swapRb, gles_photo_detail::GlesEglImage eglImg, GLuint& eglTex);
    void exportLinuxDmabufFromWork9(uint32_t w, uint32_t h, bool swapRb, const GpuSurfaceDesc& desc);
    void waitSurfaceFence();
#endif
};

struct PhotoRenderSetup {
    const GpuSourceSpan& input;
    ColorSpace inputSpace;
    const RenderParams& params;
    uint32_t width;
    uint32_t height;
    uint64_t revision;
    uint32_t upw;
    uint32_t uph;
    int pw;
    int ph;
    int diagSrcW;
    int diagSrcH;
    ColorConverter::Matrix3x3 toSrgb;
    float exposure;
    bool analogActive;
    bool suppressBaseLook;
    bool useDcp;
    bool useLut;
    bool defringeActive;
    bool dehazeActive;
    bool maskDehazeV5Active;
    bool maskContrastV5Active;
    bool maskClarityV5Active;
    bool maskTextureV5Active;
    bool postLookMaskReadsColor;
    bool clarityActive;
    bool textureActive;
    bool sharpenV2Active;
    bool doGeom;
    bool doOutSharpen;
    bool doSurface;
    bool doDirect;
    uint32_t directChannels;
    bool nativeFilters;
    bool otherNativeFilters;
    bool hasPreLook;
    bool fullResident;
    bool plannedResidentAllowed;
    bool hasMobileBudget;
    size_t maxResBytes;
    size_t srcBytes;
    size_t dstBytes;
    size_t dstPixels;
    size_t directWords;
    uint32_t plannedBandRows;
    uint32_t plannedHaloRows;
    uint32_t targetGamut;
    bool anyCurve;
    bool bt;
    uint32_t gpuFieldW;
    uint32_t gpuFieldH;
    bool useGpuBasicField;
    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    ColorScienceGpuParams csUbo{};
    RenderParams effectiveParams;
    std::shared_ptr<const BasicToneV3Field> fallbackBasicFieldPtr;
    BasicToneGuideQuantiles resolvedBasicQuantiles{};
    uint64_t sourceFingerprint = 0;
    GLuint preLookWeightBuf = 0u;
    LocalMaskSavedWeights savedMaskWeights{};
};

inline bool glesDeferGpuBasicField(const PhotoRenderSetup& setup) noexcept {
    const auto& p = setup.params;
    const bool resize = p.intent == RenderIntent::Preview && !setup.nativeFilters && !setup.doGeom &&
        (setup.upw != setup.width || setup.uph != setup.height);
    return setup.hasPreLook && (p.spotHeal.active() || p.basicToneGpuAfterCalibration || resize);
}

bool mapAnalogGpuError(RenderStatus st, const char* stageName, GpuRenderOutcome& outcome);
bool failGpuFilter(const char* fallbackMessage, GpuRenderOutcome& outcome,
                   ErrorCode err = ErrorCode::ProcessingError);
uint64_t computeResidentAtmoKey(const PhotoRenderSetup& setup) noexcept;
void buildGlesCpuFallbackBasicField(PhotoRenderSetup& setup);

bool executeResidentPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                             ImageData& output, GpuRenderOutcome& outcome,
                             GpuExecutionReport& lastReport);
bool executeBandedPipeline(GlesPhotoContext& context, PhotoRenderSetup& setup,
                           ImageData& output, GpuRenderOutcome& outcome,
                           GpuExecutionReport& lastReport);
bool executeSimplePipeline(GlesPhotoContext& context, const PhotoRenderSetup& setup,
                           ImageData& output, GpuRenderOutcome& outcome,
                           GpuExecutionReport& lastReport);

}

struct GlesPhotoRenderer::Impl : gles_photo_detail::GlesPhotoContext {};
}
