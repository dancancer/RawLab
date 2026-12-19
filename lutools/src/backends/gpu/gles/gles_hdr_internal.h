#pragma once

#if defined(SONY2FUJI_ENABLE_GLES)

#include "backends/gpu/common/device_retry.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "backends/gpu/common/hdr_gpu_bands.h"
#include "backends/gpu/gles/gles_hdr_shader.h"
#include "backends/gpu/gles/gles_program_cache.h"
#include "backends/gpu/gles/gles_recovery.h"
#include "base/gpu_memory_budget.h"
#include "base/processing_cancellation.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/hdr/hdr_look.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::hdr::detail {

struct GpuCapabilityLimitError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct alignas(16) GlesHdrPassUbo {
    uint32_t p0[4]{};
    uint32_t p1[4]{};
    float f0[4]{};
    float f1[4]{};
    float f2[4]{};
    float f3[4]{};
    float f4[4]{};
};
static_assert(sizeof(GlesHdrPassUbo) == 112, "GlesHdrPassUbo must be 112 bytes");

#ifdef __ANDROID__
using GlesEglImage = void*;
using GlesEglSync = void*;
using GlesEglTime = uint64_t;
using GlesGlEglImage = void*;
constexpr EGLenum kEglNativeBufferAndroid = 0x3140;
constexpr EGLint kEglImagePreservedKhr = 0x30D2;
constexpr EGLenum kEglSyncFenceKhr = 0x30F9;
constexpr EGLint kEglSyncFlushCommandsBitKhr = 0x0001;
constexpr GlesEglTime kEglForeverKhr = 0xFFFFFFFFFFFFFFFFULL;
using FnEglGetNativeClientBufferAndroid = EGLClientBuffer (*)(const struct AHardwareBuffer*);
using FnEglCreateImageKhr = GlesEglImage (*)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint*);
using FnEglDestroyImageKhr = EGLBoolean (*)(EGLDisplay, GlesEglImage);
using FnGlEglImageTargetTexture2DOes = void (*)(GLenum, GlesGlEglImage);
using FnGlEglImageTargetTexStorageExt = void (*)(GLenum, GlesGlEglImage, const GLint*);
using FnEglCreateSyncKhr = GlesEglSync (*)(EGLDisplay, EGLenum, const EGLint*);
using FnEglClientWaitSyncKhr = EGLint (*)(EGLDisplay, GlesEglSync, EGLint, GlesEglTime);
using FnEglDestroySyncKhr = EGLBoolean (*)(EGLDisplay, GlesEglSync);

struct GlesHdrHwExt {
    bool supported = false;
    bool hasImageStorage = false;
    bool hasFenceSync = false;
    bool hasColorBufferFloat16 = false;
    FnEglGetNativeClientBufferAndroid getNativeClientBuffer = nullptr;
    FnEglCreateImageKhr createImage = nullptr;
    FnEglDestroyImageKhr destroyImage = nullptr;
    FnGlEglImageTargetTexture2DOes imageTargetTexture2D = nullptr;
    FnGlEglImageTargetTexStorageExt imageTargetTexStorage = nullptr;
    FnEglCreateSyncKhr createSync = nullptr;
    FnEglClientWaitSyncKhr clientWaitSync = nullptr;
    FnEglDestroySyncKhr destroySync = nullptr;
};

GlesHdrHwExt probeHdrHwExt(EGLDisplay display) noexcept;
#endif // __ANDROID__

struct Binding {
    EGLDisplay previousDisplay = EGL_NO_DISPLAY;
    EGLContext previousContext = EGL_NO_CONTEXT;
    EGLSurface previousRead = EGL_NO_SURFACE;
    EGLSurface previousDraw = EGL_NO_SURFACE;
    EGLenum previousApi = EGL_NONE;
    EGLDisplay display = EGL_NO_DISPLAY;
    bool bound = false;
    EGLint error = EGL_SUCCESS;
    Binding(EGLDisplay d, EGLSurface s, EGLContext c);
    ~Binding();
    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;
};

struct GlesBuffer {
    GLuint id = 0;
    size_t bytes = 0;
    GLenum target = GL_SHADER_STORAGE_BUFFER;

    GlesBuffer() = default;
    ~GlesBuffer() { reset(); }
    GlesBuffer(const GlesBuffer&) = delete;
    GlesBuffer& operator=(const GlesBuffer&) = delete;
    GlesBuffer(GlesBuffer&& o) noexcept : id(o.id), bytes(o.bytes), target(o.target) {
        o.id = 0;
        o.bytes = 0;
    }
    GlesBuffer& operator=(GlesBuffer&& o) noexcept {
        if (this != &o) {
            reset();
            id = o.id;
            bytes = o.bytes;
            target = o.target;
            o.id = 0;
            o.bytes = 0;
        }
        return *this;
    }
    void reset() {
        if (id != 0) {
            glDeleteBuffers(1, &id);
            id = 0;
            bytes = 0;
        }
    }
};

struct GlesHdrContext {
    std::mutex mutex;
    DeviceRetry retry;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLint64 maxSsboBytes = 0;
    GLuint maxWorkGroupX = 65535u;
#ifdef __ANDROID__
    GLint maxTex2DSize = 0;
    GlesHdrHwExt hwExt{};
#endif

    GLuint editProg = 0;
    GLuint geomProg = 0;
    GLuint resampleHProg = 0;
    GLuint resampleVProg = 0;
    GLuint detailStopsProg = 0;
    GLuint detailVeilProg = 0;
    GLuint detailApplyProg = 0;
    GLuint effectsProg = 0;
    GLuint outSharpenProg = 0;
    GLuint analyzeProg = 0;
    GLuint displayProg = 0;
#ifdef __ANDROID__
    GLuint surfaceStore8Prog = 0;
    GLuint surfaceStore16fProg = 0;
    GLuint surfaceBlitProg = 0;
    GLuint surfaceFbo = 0;
    GLuint surfaceVao = 0;
#endif

    GlesBuffer uboEdit;
    GlesBuffer uboCurve;
    GlesBuffer uboPass;
    GlesBuffer uboDispatch;
    std::atomic<uint64_t> bandedDispatches{0};

    bool initialized = false;
    std::string initError;

    ~GlesHdrContext();
    void destroyPrograms();
    void destroyAll();
    bool ensureReady(std::string* outErr = nullptr);
};

EGLDisplay sharedDisplay();
void checkGL();
GLuint compileProgram(const char* label, const std::string& src);
GlesHdrContext& sharedGlesContext();

GlesBuffer allocBuffer(GlesHdrContext& c, GLenum target, size_t bytes, const void* initial = nullptr);
void uploadUbo(GlesHdrContext& c, GlesBuffer& ubo, GLuint binding, const void* data, size_t bytes);
void readBuffer(GLuint bufId, size_t bytes, void* dst);
size_t liveMaxSsboBytes(const GlesHdrContext& c) noexcept;
HdrBandBudget effectiveGlesHdrBudget(const GlesHdrContext& c);
[[noreturn]] void throwGlesBandLimit(const char* msg);
void ensureGlesSsbo(GlesHdrContext& c, GlesBuffer& buf, size_t bytes, const void* uploadData = nullptr);
void dispatch1D(GlesHdrContext& c, GLuint prog, uint64_t items,
                uint32_t dstRowOffset = 0u, uint32_t srcPixelOffset = 0u, uint32_t bandRows = 0u);

GlesHdrPassUbo makeGeomUbo(const HdrGeomGpuParams& g);
GlesHdrPassUbo makeResampleUbo(const HdrResampleGpuParams& r);
GlesHdrPassUbo makeDetailUbo(const HdrDetailGpuParams& d);
GlesHdrPassUbo makeEffectsUbo(const HdrEffectsGpuParams& e);
GlesHdrPassUbo makeDisplayUbo(const HdrDisplayGpuParams& d);

bool checkHdrDisplayFlags(
    const uint32_t hostFlags[4], const RGB* packedHdr, const RGB* packedSdr,
    uint32_t width, uint32_t height, uint8_t* dst, size_t dstStride,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome);

void runGlesDetailBanded(
    GlesHdrContext& ctx, const RGB* input, RGB* output, int width, int height,
    const HDRDetailOptions& detail, const float* precomputedVeil, float peakLimit,
    const HdrBandBudget& budget);
void runGlesOutputSharpenBanded(
    GlesHdrContext& ctx, const RGB* input, RGB* output, int width, int height,
    const HdrDetailGpuParams& dp, const HdrBandBudget& budget);
void runGlesDetailPasses(
    GlesHdrContext& ctx, GlesBuffer*& bufA, GlesBuffer*& bufB, int width, int height,
    const HDRDetailOptions& detail, const float* precomputedVeil, float peakLimit);
void runGlesPlanePipeline(
    GlesHdrContext& ctx, const ImageData& srcPlane, ImageData* reusableDstPlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan, const GlesBuffer& lutBuf,
    float* outEditedHeadroom, ImageData& outPlane);

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_GLES
