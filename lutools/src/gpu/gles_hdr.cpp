#if defined(SONY2FUJI_ENABLE_GLES)

#include "gpu/hdr_gpu.h"
#include "gpu/gles_hdr_shader.h"
#include "gpu/gles_program_cache.h"
#include "gpu/gles_recovery.h"
#include "gpu/device_retry.h"
#include "core/hdr_look.h"
#include "core/photo_geometry.h"
#include "core/processing_cancellation.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <android/log.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji::hdr::detail {
namespace {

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

GlesHdrPassUbo makeGeomUbo(const HdrGeomGpuParams& g) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, g.dims, 16);
    std::memcpy(u.p1, g.xform, 16);
    std::memcpy(u.f0, g.crop, 16);
    std::memcpy(u.f1, g.coeffs, 16);
    std::memcpy(u.f2, g.canvas, 16);
    return u;
}

GlesHdrPassUbo makeResampleUbo(const HdrResampleGpuParams& r) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, r.dims, 16);
    return u;
}

GlesHdrPassUbo makeDetailUbo(const HdrDetailGpuParams& d) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, d.dims, 16);
    std::memcpy(u.f0, d.scalars, 16);
    std::memcpy(u.f1, d.extra, 16);
    return u;
}

GlesHdrPassUbo makeEffectsUbo(const HdrEffectsGpuParams& e) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, e.dims, 16);
    std::memcpy(u.p1, e.flags, 16);
    std::memcpy(u.f0, e.vignette, 16);
    std::memcpy(u.f1, e.vignetteEx, 16);
    std::memcpy(u.f2, e.grain, 16);
    std::memcpy(u.f3, e.grainEx, 16);
    std::memcpy(u.f4, e.extra, 16);
    return u;
}

GlesHdrPassUbo makeDisplayUbo(const HdrDisplayGpuParams& d) {
    GlesHdrPassUbo u{};
    std::memcpy(u.p0, d.dims, 16);
    std::memcpy(u.p1, d.strides, 16);
    std::memcpy(u.f0, d.headroom, 16);
    return u;
}

EGLDisplay sharedDisplay() {
    static EGLDisplay display = EGL_NO_DISPLAY;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (display == EGL_NO_DISPLAY) {
        auto candidate = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (candidate != EGL_NO_DISPLAY && eglInitialize(candidate, nullptr, nullptr)) {
            display = candidate;
        }
    }
    return display;
}

struct Binding {
    EGLDisplay previousDisplay = eglGetCurrentDisplay();
    EGLContext previousContext = eglGetCurrentContext();
    EGLSurface previousRead = eglGetCurrentSurface(EGL_READ);
    EGLSurface previousDraw = eglGetCurrentSurface(EGL_DRAW);
    EGLenum previousApi = eglQueryAPI();
    EGLDisplay display;
    bool bound;
    EGLint error = EGL_SUCCESS;
    Binding(EGLDisplay d, EGLSurface s, EGLContext c) : display(d) {
        bound = eglBindAPI(EGL_OPENGL_ES_API) && eglMakeCurrent(d, s, s, c);
        if (!bound) error = eglGetError();
    }
    ~Binding() {
        if (bound) {
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (previousApi != EGL_NONE) {
            eglBindAPI(previousApi);
        }
        if (bound && previousContext != EGL_NO_CONTEXT) {
            eglMakeCurrent(previousDisplay, previousDraw, previousRead, previousContext);
        }
    }
};

void checkGL() {
    const GLenum err = glGetError();
    if (err != GL_NO_ERROR) throw GlesFailure(err);
}

GLuint compileProgram(const char* label, const std::string& src) {
    std::string errLog;
    const GLuint prog = gles_detail::compileAndLinkComputeProgramCached(
        label, src.c_str(), nullptr, &errLog);
    if (!prog) {
        throw std::runtime_error(errLog.empty() ? "GLES HDR compute shader compile/link failed" : errLog);
    }
    return prog;
}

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

    GlesBuffer uboEdit;
    GlesBuffer uboCurve;
    GlesBuffer uboPass;

    bool initialized = false;
    std::string initError;

    ~GlesHdrContext() {
        destroyAll();
    }

    void destroyPrograms() {
        auto delProg = [](GLuint& p) {
            if (p != 0) { glDeleteProgram(p); p = 0; }
        };
        delProg(editProg);
        delProg(geomProg);
        delProg(resampleHProg);
        delProg(resampleVProg);
        delProg(detailStopsProg);
        delProg(detailVeilProg);
        delProg(detailApplyProg);
        delProg(effectsProg);
        delProg(outSharpenProg);
        delProg(analyzeProg);
        delProg(displayProg);
        uboEdit.reset();
        uboCurve.reset();
        uboPass.reset();
    }

    void destroyAll() {
        if (display != EGL_NO_DISPLAY && context != EGL_NO_CONTEXT) {
            Binding bind(display, surface, context);
            if (bind.bound) {
                destroyPrograms();
            }
            eglDestroyContext(display, context);
        }
        if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE) {
            eglDestroySurface(display, surface);
        }
        context = EGL_NO_CONTEXT;
        surface = EGL_NO_SURFACE;
        initialized = false;
    }

    bool ensureReady(std::string* outErr = nullptr) {
        std::lock_guard<std::mutex> lock(mutex);
        if (initialized && context != EGL_NO_CONTEXT) return true;
        const auto now = DeviceRetry::Clock::now();
        if (!retry.ready(now)) {
            if (outErr) *outErr = initError.empty() ? "GLES HDR retry cooldown active" : initError;
            return false;
        }

        display = sharedDisplay();
        if (display == EGL_NO_DISPLAY || !eglBindAPI(EGL_OPENGL_ES_API)) {
            initError = "EGL display unavailable for GLES 3.1";
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }

        const EGLint configAttrs[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (!eglChooseConfig(display, configAttrs, &config, 1, &count) || count == 0) {
            initError = "No GLES3 EGLConfig available";
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }
        const EGLint pbufferAttrs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surface = eglCreatePbufferSurface(display, config, pbufferAttrs);
        const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctxAttrs);
        if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) {
            destroyAll();
            initError = "Failed to create EGL GLES3 context";
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }

        Binding bind(display, surface, context);
        if (!bind.bound) {
            destroyAll();
            initError = "eglMakeCurrent failed";
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }

        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (major < 3 || (major == 3 && minor < 1)) {
            destroyAll();
            initError = "GLES 3.1 compute shaders unavailable";
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }

        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &maxSsboBytes);
        GLint maxWgX = 65535;
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &maxWgX);
        maxWorkGroupX = static_cast<GLuint>(std::max<GLint>(1, std::min<GLint>(maxWgX, 32768)));

        try {
            editProg = compileProgram("hdr_edit", glesHdrEditShaderSource());
            geomProg = compileProgram("hdr_geometry", glesHdrGeometryShaderSource());
            resampleHProg = compileProgram("hdr_resample_h", glesHdrResampleHShaderSource());
            resampleVProg = compileProgram("hdr_resample_v", glesHdrResampleVShaderSource());
            detailStopsProg = compileProgram("hdr_detail_stops", glesHdrDetailStopsShaderSource());
            detailVeilProg = compileProgram("hdr_detail_veil", glesHdrDetailVeilShaderSource());
            detailApplyProg = compileProgram("hdr_detail_apply", glesHdrDetailApplyShaderSource());
            effectsProg = compileProgram("hdr_effects", glesHdrEffectsShaderSource());
            outSharpenProg = compileProgram("hdr_output_sharpen", glesHdrOutputSharpenShaderSource());
            analyzeProg = compileProgram("hdr_analyze_luminance", glesHdrAnalyzeLuminanceShaderSource());
            displayProg = compileProgram("hdr_map_display", glesHdrMapDisplayShaderSource());
            checkGL();
        } catch (const std::exception& e) {
            initError = e.what();
            destroyAll();
            retry.failed(now);
            if (outErr) *outErr = initError;
            return false;
        }

        retry.succeeded();
        initialized = true;
        return true;
    }
};

GlesHdrContext& sharedGlesContext() {
    // Intentional process-lifetime singleton: avoids EGL/driver/VM teardown-order
    // crashes when static destructors run after GLES/EGL state has been torn down.
    static auto* ctx = new GlesHdrContext();
    return *ctx;
}

GlesBuffer allocBuffer(GlesHdrContext& c, GLenum target, size_t bytes, const void* initial = nullptr) {
    GlesBuffer b;
    const size_t safeBytes = std::max<size_t>(bytes, 16u);
    if (target == GL_SHADER_STORAGE_BUFFER) {
        GLint64 liveMaxSsbo = c.maxSsboBytes;
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &liveMaxSsbo);
        if (liveMaxSsbo > 0 && safeBytes > static_cast<size_t>(liveMaxSsbo)) {
            throw GpuCapabilityLimitError("GLES HDR buffer exceeds GL_MAX_SHADER_STORAGE_BLOCK_SIZE");
        }
    }
    glGenBuffers(1, &b.id);
    b.target = target;
    b.bytes = safeBytes;
    glBindBuffer(target, b.id);
    if (initial && bytes >= safeBytes) {
        glBufferData(target, static_cast<GLsizeiptr>(safeBytes), initial, GL_DYNAMIC_COPY);
    } else {
        glBufferData(target, static_cast<GLsizeiptr>(safeBytes), nullptr, GL_DYNAMIC_COPY);
        if (initial && bytes > 0u) {
            glBufferSubData(target, 0, static_cast<GLsizeiptr>(bytes), initial);
        }
    }
    glBindBuffer(target, 0);
    checkGL();
    return b;
}

void uploadUbo(GlesHdrContext& c, GlesBuffer& ubo, GLuint binding, const void* data, size_t bytes) {
    if (ubo.id == 0 || ubo.bytes < bytes) {
        ubo = allocBuffer(c, GL_UNIFORM_BUFFER, bytes, data);
    } else {
        glBindBuffer(GL_UNIFORM_BUFFER, ubo.id);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data);
        glBindBuffer(GL_UNIFORM_BUFFER, 0);
        checkGL();
    }
    glBindBufferBase(GL_UNIFORM_BUFFER, binding, ubo.id);
}

void readBuffer(GLuint bufId, size_t bytes, void* dst) {
    if (bytes == 0u) return;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufId);
    void* mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT);
    if (!mapped) {
        const GLenum err = glGetError();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        throw GlesFailure(err != GL_NO_ERROR ? err : GL_OUT_OF_MEMORY);
    }
    std::memcpy(dst, mapped, bytes);
    const GLboolean unmapped = glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (!unmapped) {
        throw GlesFailure(GL_OUT_OF_MEMORY);
    }
    checkGL();
}

void dispatch1D(GlesHdrContext& c, GLuint prog, uint64_t items) {
    if (items == 0u) return;
    const uint64_t groups = (items + 127u) / 128u;
    const GLuint gx = static_cast<GLuint>(std::min<uint64_t>(groups, c.maxWorkGroupX));
    const GLuint gy = static_cast<GLuint>((groups + gx - 1u) / gx);
    glUseProgram(prog);
    const GLint loc = glGetUniformLocation(prog, "dispatchGridX");
    if (loc >= 0) {
        glUniform1ui(loc, gx);
    }
    glDispatchCompute(gx, gy, 1u);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

double computeVeilFromFloats(const float* data, size_t count) {
    if (!data || count == 0u) return 0.0;
    std::vector<double> samples(data, data + count);
    const size_t idx = (samples.size() - 1u) / 10u;
    std::nth_element(samples.begin(), samples.begin() + idx, samples.end());
    return samples[idx];
}

void runGlesDetailPasses(
    GlesHdrContext& ctx,
    GlesBuffer*& bufA,
    GlesBuffer*& bufB,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit) {
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count == 0u) return;

    GlesBuffer stopsBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(count) * sizeof(float));

    float veil = precomputedVeil ? *precomputedVeil : 0.0f;
    HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);

    if (!precomputedVeil && detail.dehaze != 0.0f) {
        const uint32_t step = std::max<uint32_t>(1u, (std::max(uint32_t(width), uint32_t(height)) + 127u) / 128u);
        const uint32_t sw = std::max<uint32_t>(1u, (uint32_t(width) + step - 1u) / step);
        const uint32_t sh = std::max<uint32_t>(1u, (uint32_t(height) + step - 1u) / step);
        const size_t gridCount = static_cast<size_t>(sw) * sh;
        GlesBuffer veilBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, gridCount * sizeof(float));
        const auto passUbo = makeDetailUbo(dp);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, veilBuf.id);
        dispatch1D(ctx, ctx.detailVeilProg, gridCount);
        std::vector<float> hostVeil(gridCount);
        readBuffer(veilBuf.id, gridCount * sizeof(float), hostVeil.data());
        veil = static_cast<float>(computeVeilFromFloats(hostVeil.data(), gridCount));
        dp.extra[0] = veil;
    }

    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, stopsBuf.id);
    dispatch1D(ctx, ctx.detailStopsProg, count);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufA->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bufB->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3u, stopsBuf.id);
    dispatch1D(ctx, ctx.detailApplyProg, count);
    std::swap(bufA, bufB);
}

void runGlesPlanePipeline(
    GlesHdrContext& ctx,
    const ImageData& srcPlane,
    ImageData* reusableDstPlane,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& plan,
    const GlesBuffer& lutBuf,
    float* outEditedHeadroom,
    ImageData& outPlane) {
    const uint64_t srcCount = static_cast<uint64_t>(srcPlane.width) * srcPlane.height;
    const uint64_t editCount = static_cast<uint64_t>(plan.editWidth) * plan.editHeight;
    const uint64_t geomCount = static_cast<uint64_t>(plan.geomWidth) * plan.geomHeight;
    const uint64_t resampHCount = static_cast<uint64_t>(plan.outWidth) * plan.geomHeight;
    const uint64_t outCount = static_cast<uint64_t>(plan.outWidth) * plan.outHeight;
    const size_t maxPixels = static_cast<size_t>(std::max({srcCount, editCount, geomCount, resampHCount, outCount, uint64_t(1)}));

    GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(srcCount) * sizeof(RGB), srcPlane.pixels.data());
    GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB));
    GlesBuffer bufB = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB));
    GlesBuffer* cur = &bufA;
    GlesBuffer* nxt = &bufB;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
    const size_t editGroups = std::max<size_t>(1u, static_cast<size_t>((editCount + 127u) / 128u));
    GlesBuffer peakBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, editGroups * sizeof(float));

    uploadUbo(ctx, ctx.uboEdit, 0u, &plan.editParams, sizeof(plan.editParams));
    uploadUbo(ctx, ctx.uboCurve, 1u, &plan.curveParams, sizeof(plan.curveParams));

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufSrc.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, cur->id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, lutBuf.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
    dispatch1D(ctx, ctx.editProg, editCount);

    uint32_t hostFlags[4]{};
    readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
    if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
    if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

    if (plan.hasNonIntegerGeometry) {
        const auto passUbo = makeGeomUbo(plan.geomParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.geomProg, geomCount);
        std::swap(cur, nxt);
    }

    if (plan.needsResize) {
        const auto passUbo = makeResampleUbo(plan.resampleParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        if (plan.outWidth != plan.geomWidth) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
            dispatch1D(ctx, ctx.resampleHProg, resampHCount);
            std::swap(cur, nxt);
        }
        if (plan.outHeight != plan.geomHeight) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
            dispatch1D(ctx, ctx.resampleVProg, outCount);
            std::swap(cur, nxt);
        }
    }

    if (plan.hasDetail) {
        runGlesDetailPasses(
            ctx, cur, nxt, plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit);
    }

    if (plan.hasEffects) {
        const auto passUbo = makeEffectsUbo(plan.effectsParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.effectsProg, outCount);
        std::swap(cur, nxt);
    }

    if (plan.hasOutputSharpening) {
        const auto passUbo = makeDetailUbo(plan.outputSharpenParams);
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, cur->id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, nxt->id);
        dispatch1D(ctx, ctx.outSharpenProg, outCount);
        std::swap(cur, nxt);
    }

    if (reusableDstPlane && reusableDstPlane->pixels.size() == outCount) {
        reusableDstPlane->width = plan.outWidth;
        reusableDstPlane->height = plan.outHeight;
        readBuffer(cur->id, static_cast<size_t>(outCount) * sizeof(RGB), reusableDstPlane->pixels.data());
        outPlane = std::move(*reusableDstPlane);
    } else {
        outPlane = ImageData(plan.outWidth, plan.outHeight);
        readBuffer(cur->id, static_cast<size_t>(outCount) * sizeof(RGB), outPlane.pixels.data());
    }

    if (outEditedHeadroom) {
        float peak = 1.0f;
        if (!plan.hasDetail && !plan.hasEffects && !plan.hasOutputSharpening &&
            !plan.hasNonIntegerGeometry && !plan.needsResize) {
            std::vector<float> hostPeaks(editGroups);
            readBuffer(peakBuf.id, editGroups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) {
                if (std::isfinite(v)) peak = std::max(peak, v);
            }
        } else {
            for (const auto& p : outPlane.pixels) {
                const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                if (!std::isfinite(lum)) throw std::overflow_error("HDR processing produced nonfinite output");
                peak = std::max(peak, lum);
            }
        }
        *outEditedHeadroom = peak;
    }
}

} // namespace

bool glesHdrAvailable() noexcept {
    auto& ctx = sharedGlesContext();
    return ctx.ensureReady(nullptr);
}

bool glesHdrRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options,
    const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }

    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        ctx.retry.failed(DeviceRetry::Clock::now());
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }

    try {
        GlesBuffer lutBuf;
        if (options.processingVersion >= kHdrProcessingLookVersion && options.look && options.lookStrength > 0.0f) {
            const auto lutTable = extractHdrLookTable(*options.look);
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, lutTable.size() * sizeof(RGB), lutTable.data());
        } else {
            const RGB dummy{};
            lutBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(RGB), &dummy);
        }

        float editedHeadroom = 1.0f;
        float editedSdrMax = 0.0f;
        ImageData outHdr;
        ImageData outSdr;
        ImageData* reuseHdr = reusableSource ? &reusableSource->hdr : nullptr;
        ImageData* reuseSdr = reusableSource ? &reusableSource->sdr : nullptr;

        runGlesPlanePipeline(ctx, source.hdr, reuseHdr, options, hdrPlan, lutBuf, &editedHeadroom, outHdr);
        checkProcessingCancellation();
        runGlesPlanePipeline(ctx, source.sdr, reuseSdr, options, sdrPlan, lutBuf, &editedSdrMax, outSdr);

        const bool inertLater = !options.geometry.active() && !options.hasDetail() &&
            !options.hasPhotoEffects() && options.outputSharpening == OutputSharpening::Off &&
            (options.longEdge == 0 || options.longEdge >= uint32_t(std::max(source.hdr.width, source.hdr.height)));

        outPair = reusableSource ? std::move(*reusableSource) : HDRImagePair{};
        outPair.hdr = std::move(outHdr);
        outPair.sdr = std::move(outSdr);
        outPair.nativeWidth = source.nativeWidth;
        outPair.nativeHeight = source.nativeHeight;
        const auto nativeOut = geometryOutputSize(
            static_cast<int>(source.nativeWidth), static_cast<int>(source.nativeHeight), options.geometry);
        outPair.outputNativeWidth = static_cast<uint32_t>(nativeOut.first);
        outPair.outputNativeHeight = static_cast<uint32_t>(nativeOut.second);
        outPair.sourceHeadroom = source.sourceHeadroom;
        outPair.editedHeadroom = editedHeadroom;
        outPair.editedSdrHeadroom = (inertLater && sdrPlan.hasEdit) ? std::max(1.0f, editedSdrMax) : 0.0f;
        outPair.decodeRevision = source.decodeRevision;
        outPair.sourceQuality = source.sourceQuality;
        outPair.renderQuality = options.intent;
        outPair.isProxy = source.isProxy || options.intent == HDRQuality::Preview;
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const std::invalid_argument&) {
        throw;
    } catch (const std::overflow_error&) {
        throw;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(plan.width) * plan.height;
        GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), input);
        GlesBuffer bufB = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB));
        GlesBuffer* cur = &bufA;
        GlesBuffer* nxt = &bufB;
        const float veil = static_cast<float>(plan.veil);
        runGlesDetailPasses(ctx, cur, nxt, plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak));
        readBuffer(cur->id, count * sizeof(RGB), output);
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), input);
        GlesBuffer bufDst = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB));
        const auto passUbo = makeDetailUbo(buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak)));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bufDst.id);
        dispatch1D(ctx, ctx.outSharpenProg, count);
        readBuffer(bufDst.id, count * sizeof(RGB), output);
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrAnalyzeLuminance(
    const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome) {
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t groups = std::max<size_t>(1u, (count + 127u) / 128u);
        std::vector<uint32_t> zeroBins(258u, 0u);
        GlesBuffer srcBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), packedRgb);
        GlesBuffer binsBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, 258u * sizeof(uint32_t), zeroBins.data());
        GlesBuffer peakBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, groups * sizeof(float));
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, srcBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, binsBuf.id);
        dispatch1D(ctx, ctx.analyzeProg, count);

        std::vector<uint32_t> hostBins(258u);
        std::vector<float> hostPeaks(groups);
        readBuffer(binsBuf.id, 258u * sizeof(uint32_t), hostBins.data());
        if (hostBins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::Gles, "Nonfinite HDR pixel"};
            return false;
        }
        readBuffer(peakBuf.id, groups * sizeof(float), hostPeaks.data());
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = hostBins[i];
        result.aboveWhite = hostBins[256];
        float peak = 1.0f;
        for (float v : hostPeaks) peak = std::max(peak, v);
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrMapDisplay(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    if ((dstStride % 4u) != 0u) {
        outcome = {false, false, HdrGpuBackend::Gles, "Unaligned stride for GLES word store"};
        return false;
    }
    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t pixelRowBytes = static_cast<size_t>(width) * ((flags & kDisplayBgra8Srgb) ? 4u : 8u);
        const size_t outputBytes = static_cast<size_t>(height - 1u) * dstStride + pixelRowBytes;
        const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
        GlesBuffer hdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), packedHdr);
        GlesBuffer sdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), packedSdr);
        GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
        GlesBuffer outBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, outputBytes);
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride)));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, hdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, sdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, outBuf.id);
        dispatch1D(ctx, ctx.displayProg, count);

        uint32_t hostFlags[4]{};
        readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
        if (hostFlags[0] != 0u && hostFlags[1] != 0u) {
            const DisplayPlanes cpuPlanes{
                reinterpret_cast<const float*>(packedHdr), static_cast<size_t>(width) * 3u,
                reinterpret_cast<const float*>(packedSdr), static_cast<size_t>(width) * 3u,
                dst, dstStride, width, height
            };
            outResult = mapDisplay(cpuPlanes, displayHeadroom, contentHeadroom, flags, GpuMode::Off);
            outcome = {true, true, HdrGpuBackend::Gles,
                       outResult == DisplayResult::Unrepresentable ? "Half-float overflow" : "Nonfinite HDR display input"};
            return true;
        }
        if (hostFlags[0] != 0u) {
            outResult = DisplayResult::NonFinite;
            outcome = {true, true, HdrGpuBackend::Gles, "Nonfinite HDR display input"};
            return true;
        }
        if (hostFlags[1] != 0u) {
            outResult = DisplayResult::Unrepresentable;
            outcome = {true, true, HdrGpuBackend::Gles, "Half-float overflow"};
            return true;
        }
        std::vector<uint8_t> hostOut(outputBytes);
        readBuffer(outBuf.id, outputBytes, hostOut.data());
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        hostOut.data() + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
}

bool glesHdrMapDisplaySurface(
    const RGB*, const RGB*, uint32_t, uint32_t,
    float, float, uint32_t,
    const sony2fuji::GpuSurfaceDesc&, DisplayResult& outResult, HdrGpuOutcome& outcome) {
    outResult = DisplayResult::Ok;
    outcome = {false, false, HdrGpuBackend::Gles, "GLES HDR display surface not yet implemented"};
    return false;
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_GLES
