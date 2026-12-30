#if defined(SONY2FUJI_ENABLE_GLES)

#include "backends/gpu/gles/gles_hdr_internal.h"

namespace sony2fuji::hdr::detail {

EGLDisplay sharedDisplay(bool* outRejectedUnsupported) {
    static EGLDisplay display = EGL_NO_DISPLAY;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (outRejectedUnsupported) *outRejectedUnsupported = false;
    if (display == EGL_NO_DISPLAY) {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
        display = sony2fuji::openGlesOffscreenDisplay(outRejectedUnsupported);
#else
        auto candidate = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (candidate != EGL_NO_DISPLAY && eglInitialize(candidate, nullptr, nullptr)) {
            display = candidate;
        }
#endif
    }
    return display;
}

Binding::Binding(EGLDisplay d, EGLSurface s, EGLContext c)
    : previousDisplay(eglGetCurrentDisplay()),
      previousContext(eglGetCurrentContext()),
      previousRead(eglGetCurrentSurface(EGL_READ)),
      previousDraw(eglGetCurrentSurface(EGL_DRAW)),
      previousApi(eglQueryAPI()),
      display(d) {
    bound = eglBindAPI(EGL_OPENGL_ES_API) && eglMakeCurrent(d, s, s, c);
    if (!bound) error = eglGetError();
}

Binding::~Binding() {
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

GlesHdrContext::~GlesHdrContext() {
    destroyAll();
}

void GlesHdrContext::destroyPrograms() {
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
#ifdef __ANDROID__
    delProg(surfaceStore8Prog);
    delProg(surfaceStore16fProg);
    delProg(surfaceBlitProg);
    if (surfaceFbo != 0) { glDeleteFramebuffers(1, &surfaceFbo); surfaceFbo = 0; }
    if (surfaceVao != 0) { glDeleteVertexArrays(1, &surfaceVao); surfaceVao = 0; }
#endif
    uboEdit.reset();
    uboCurve.reset();
    uboPass.reset();
    uboDispatch.reset();
}

void GlesHdrContext::destroyAll() {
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

bool GlesHdrContext::ensureReady(std::string* outErr) {
    std::lock_guard<std::mutex> lock(mutex);
    if (initialized && context != EGL_NO_CONTEXT) return true;
    const auto now = DeviceRetry::Clock::now();
    if (!retry.ready(now)) {
        if (outErr) *outErr = initError.empty() ? "GLES HDR retry cooldown active" : initError;
        return false;
    }

    bool rejectedUnsupported = false;
    display = sharedDisplay(&rejectedUnsupported);
    if (display == EGL_NO_DISPLAY) {
        initError = rejectedUnsupported ? sony2fuji::kNouveauGlesUnsupportedMessage
                                        : "EGL display unavailable for GLES 3.1";
        retry.failed(now);
        if (outErr) *outErr = initError;
        return false;
    }
    if (sony2fuji::glesDisplayUsesUnsupportedDriver(display)) {
        initError = sony2fuji::kNouveauGlesUnsupportedMessage;
        retry.failed(now);
        if (outErr) *outErr = initError;
        return false;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        initError = "EGL display unavailable for GLES 3.1";
        retry.failed(now);
        if (outErr) *outErr = initError;
        return false;
    }

    EGLConfig config = nullptr;
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
    if (!sony2fuji::createGlesOffscreenSurface(display, true, config, surface)) {
        initError = "No GLES3 EGLConfig available";
        retry.failed(now);
        if (outErr) *outErr = initError;
        return false;
    }
    const bool surfaceOk = true;
#else
    const EGLint configAttrs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLint count = 0;
    if (!eglChooseConfig(display, configAttrs, &config, 1, &count) || count == 0) {
        initError = "No GLES3 EGLConfig available";
        retry.failed(now);
        if (outErr) *outErr = initError;
        return false;
    }
    const EGLint pbufferAttrs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    surface = eglCreatePbufferSurface(display, config, pbufferAttrs);
    const bool surfaceOk = (surface != EGL_NO_SURFACE);
#endif
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctxAttrs);
    if (!surfaceOk || context == EGL_NO_CONTEXT) {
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
    if (sony2fuji::glesCurrentContextUsesUnsupportedDriver(display)) {
        destroyAll();
        initError = sony2fuji::kNouveauGlesUnsupportedMessage;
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
#ifdef __ANDROID__
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex2DSize);
#endif
    GLint maxWgX = 65535;
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &maxWgX);
    maxWorkGroupX = static_cast<GLuint>(std::max<GLint>(1, std::min<GLint>(maxWgX, 32768)));
#ifdef __ANDROID__
    hwExt = probeHdrHwExt(display);
#endif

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

GlesHdrContext& sharedGlesContext() {
    // Intentional process-lifetime singleton: avoids EGL/driver/VM teardown-order
    // crashes when static destructors run after GLES/EGL state has been torn down.
    static auto* ctx = new GlesHdrContext();
    return *ctx;
}

GlesBuffer allocBuffer(GlesHdrContext& c, GLenum target, size_t bytes, const void* initial) {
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

size_t liveMaxSsboBytes(const GlesHdrContext& c) noexcept {
    GLint64 live = c.maxSsboBytes;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &live);
    if (live > 0) return static_cast<size_t>(live);
    return size_t(64u) << 20;
}

HdrBandBudget effectiveGlesHdrBudget(const GlesHdrContext& c) {
    const size_t maxSsbo = liveMaxSsboBytes(c);
    const GpuMemoryBudget mobileBudget = resolveAndroidGlesMemoryBudget(maxSsbo, kHdrBandBytes);
    const char* envOverride = std::getenv("SONY2FUJI_GLES_HDR_BUDGET_BYTES");
    const bool hasEnvOverride = envOverride && *envOverride;
    if (!hasEnvOverride && isMobileBudgetSource(mobileBudget.source) &&
        (mobileBudget.residentBudgetBytes == 0u || mobileBudget.bandBudgetBytes == 0u ||
         mobileBudget.legacyResidentBufferBytes == 0u)) {
        throw GpuCapabilityLimitError("GLES HDR GPU memory budget exhausted");
    }
    const size_t liveMaxBuf = (!hasEnvOverride && isMobileBudgetSource(mobileBudget.source))
        ? static_cast<size_t>(std::min<uint64_t>(mobileBudget.maxBufferBytes, maxSsbo))
        : maxSsbo;
    const size_t baseDefault = std::min<size_t>(size_t(64u) << 20, liveMaxBuf);
    const size_t defaultBudget = isMobileBudgetSource(mobileBudget.source)
        ? std::min<size_t>(
            baseDefault,
            static_cast<size_t>(std::min<uint64_t>(mobileBudget.legacyResidentBufferBytes, SIZE_MAX)))
        : baseDefault;
    const size_t safeMax = std::max<size_t>(size_t(4096u), liveMaxBuf);
    const size_t parsed = parseHdrBudgetEnv("SONY2FUJI_GLES_HDR_BUDGET_BYTES", defaultBudget, safeMax);
    HdrBandBudget budget = makeHdrBandBudget(std::min<size_t>(parsed, liveMaxBuf), liveMaxBuf);
    if (!hasEnvOverride && isMobileBudgetSource(mobileBudget.source) && mobileBudget.bandBudgetBytes > 0u) {
        budget.bandBytes = std::min<size_t>(
            budget.bandBytes,
            static_cast<size_t>(std::min<uint64_t>(mobileBudget.bandBudgetBytes, SIZE_MAX)));
    }
    return budget;
}

[[noreturn]] void throwGlesBandLimit(const char* msg) {
    throw GpuCapabilityLimitError(std::string("GLES ") + msg);
}

void ensureGlesSsbo(GlesHdrContext& c, GlesBuffer& buf, size_t bytes, const void* uploadData) {
    const size_t safeBytes = std::max<size_t>(bytes, 16u);
    const size_t maxSsbo = liveMaxSsboBytes(c);
    if (safeBytes > maxSsbo) {
        throw GpuCapabilityLimitError("GLES HDR buffer exceeds GL_MAX_SHADER_STORAGE_BLOCK_SIZE");
    }
    if (buf.id == 0 || buf.bytes < safeBytes) {
        buf = allocBuffer(c, GL_SHADER_STORAGE_BUFFER, safeBytes, uploadData);
        return;
    }
    if (uploadData && bytes > 0u) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf.id);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), uploadData);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        checkGL();
    }
}

void dispatch1D(
    GlesHdrContext& c, GLuint prog, uint64_t items,
    uint32_t dstRowOffset, uint32_t srcPixelOffset, uint32_t bandRows) {
    if (items == 0u) return;
    if (bandRows != 0u) {
        c.bandedDispatches.fetch_add(1u, std::memory_order_relaxed);
    }
    const uint64_t groups = (items + 127u) / 128u;
    const GLuint gx = static_cast<GLuint>(std::min<uint64_t>(groups, c.maxWorkGroupX));
    const GLuint gy = static_cast<GLuint>((groups + gx - 1u) / gx);
    const uint32_t dispatchInfo[4]{gx, dstRowOffset, srcPixelOffset, bandRows};
    uploadUbo(c, c.uboDispatch, 3u, dispatchInfo, sizeof(dispatchInfo));
    glUseProgram(prog);
    glDispatchCompute(gx, gy, 1u);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    checkGL();
}

}

#endif
