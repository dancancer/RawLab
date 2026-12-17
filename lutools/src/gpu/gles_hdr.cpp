#if defined(SONY2FUJI_ENABLE_GLES)

#include "gpu/hdr_gpu.h"
#include "gpu/hdr_gpu_bands.h"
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

bool hasExtToken(const char* extList, const char* token) noexcept {
    if (!extList || !token || !*token) return false;
    const size_t len = std::strlen(token);
    const char* cur = extList;
    while (*cur) {
        while (*cur == ' ') ++cur;
        if (!*cur) break;
        const char* end = cur;
        while (*end && *end != ' ') ++end;
        if (static_cast<size_t>(end - cur) == len && std::memcmp(cur, token, len) == 0) return true;
        cur = end;
    }
    return false;
}

bool hasGlExtToken(const char* token) noexcept {
    GLint numExt = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &numExt);
    if (glGetError() == GL_NO_ERROR && numExt > 0) {
        for (GLint i = 0; i < numExt; ++i) {
            const char* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
            if (ext && std::strcmp(ext, token) == 0) return true;
        }
        return false;
    }
    while (glGetError() != GL_NO_ERROR) {}
    const char* raw = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    while (glGetError() != GL_NO_ERROR) {}
    return hasExtToken(raw, token);
}

GlesHdrHwExt probeHdrHwExt(EGLDisplay display) noexcept {
    GlesHdrHwExt ext;
    if (display == EGL_NO_DISPLAY) return ext;
    const char* eglExts = eglQueryString(display, EGL_EXTENSIONS);
    if (!hasExtToken(eglExts, "EGL_ANDROID_get_native_client_buffer") ||
        !hasExtToken(eglExts, "EGL_ANDROID_image_native_buffer") ||
        !(hasExtToken(eglExts, "EGL_KHR_image_base") || hasExtToken(eglExts, "EGL_KHR_image")) ||
        !hasGlExtToken("GL_OES_EGL_image")) {
        return ext;
    }
    ext.getNativeClientBuffer = reinterpret_cast<FnEglGetNativeClientBufferAndroid>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    ext.createImage = reinterpret_cast<FnEglCreateImageKhr>(eglGetProcAddress("eglCreateImageKHR"));
    ext.destroyImage = reinterpret_cast<FnEglDestroyImageKhr>(eglGetProcAddress("eglDestroyImageKHR"));
    ext.imageTargetTexture2D = reinterpret_cast<FnGlEglImageTargetTexture2DOes>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (!ext.getNativeClientBuffer || !ext.createImage || !ext.destroyImage || !ext.imageTargetTexture2D) {
        return ext;
    }
    ext.hasImageStorage = hasGlExtToken("GL_EXT_EGL_image_storage");
    if (ext.hasImageStorage) {
        ext.imageTargetTexStorage = reinterpret_cast<FnGlEglImageTargetTexStorageExt>(
            eglGetProcAddress("glEGLImageTargetTexStorageEXT"));
        if (!ext.imageTargetTexStorage) ext.hasImageStorage = false;
    }
    ext.hasFenceSync = hasExtToken(eglExts, "EGL_KHR_fence_sync");
    if (ext.hasFenceSync) {
        ext.createSync = reinterpret_cast<FnEglCreateSyncKhr>(eglGetProcAddress("eglCreateSyncKHR"));
        ext.clientWaitSync = reinterpret_cast<FnEglClientWaitSyncKhr>(eglGetProcAddress("eglClientWaitSyncKHR"));
        ext.destroySync = reinterpret_cast<FnEglDestroySyncKhr>(eglGetProcAddress("eglDestroySyncKHR"));
        if (!ext.createSync || !ext.clientWaitSync || !ext.destroySync) ext.hasFenceSync = false;
    }
    ext.hasColorBufferFloat16 = hasGlExtToken("GL_EXT_color_buffer_float") ||
                                hasGlExtToken("GL_EXT_color_buffer_half_float");
    ext.supported = true;
    return ext;
}

const char* kHdrSurfaceStore8Shader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 16, local_size_y = 16) in;
layout(std430, binding = 0) readonly buffer OutWords { uint words[]; };
layout(rgba8, binding = 0) writeonly uniform highp image2D uOutTex;
layout(location = 0) uniform uvec3 uSizeAndSwap;
void main() {
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    if (x >= uSizeAndSwap.x || y >= uSizeAndSwap.y) return;
    vec4 v = unpackUnorm4x8(words[y * uSizeAndSwap.x + x]);
    if (uSizeAndSwap.z != 0u) v = v.bgra;
    imageStore(uOutTex, ivec2(int(x), int(y)), v);
}
)glsl";

const char* kHdrSurfaceStore16fShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 16, local_size_y = 16) in;
layout(std430, binding = 0) readonly buffer OutWords { uint words[]; };
layout(rgba16f, binding = 0) writeonly uniform highp image2D uOutTex;
layout(location = 0) uniform uvec2 uSize;
void main() {
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    if (x >= uSize.x || y >= uSize.y) return;
    uint off = (y * uSize.x + x) * 2u;
    vec2 rg = unpackHalf2x16(words[off]);
    vec2 ba = unpackHalf2x16(words[off + 1u]);
    imageStore(uOutTex, ivec2(int(x), int(y)), vec4(rg, ba));
}
)glsl";

const char* kHdrBlitVertShader = R"glsl(#version 310 es
precision highp float;
void main() {
    vec2 pos = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

const char* kHdrBlitFragShader = R"glsl(#version 310 es
precision highp float;
uniform highp sampler2D uSrcTex;
layout(location = 0) out vec4 fragColor;
void main() {
    fragColor = texelFetch(uSrcTex, ivec2(gl_FragCoord.xy), 0);
}
)glsl";

GLuint compileHdrGraphicsProgram(const char* vertSrc, const char* fragSrc) {
    auto compileStage = [](GLenum type, const char* src) -> GLuint {
        GLuint s = glCreateShader(type);
        if (!s) throw std::runtime_error("glCreateShader failed");
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            GLint len = 0;
            glGetShaderiv(s, GL_INFO_LOG_LENGTH, &len);
            std::string log(len > 0 ? static_cast<size_t>(len) : 1u, '\0');
            if (len > 0) glGetShaderInfoLog(s, len, nullptr, log.data());
            glDeleteShader(s);
            throw std::runtime_error(std::string("HDR graphics shader compile failed: ") + log);
        }
        return s;
    };
    GLuint vs = compileStage(GL_VERTEX_SHADER, vertSrc);
    GLuint fs = 0;
    GLuint prog = 0;
    try {
        fs = compileStage(GL_FRAGMENT_SHADER, fragSrc);
        prog = glCreateProgram();
        if (!prog) throw std::runtime_error("glCreateProgram failed");
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        GLint ok = 0;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            GLint len = 0;
            glGetProgramiv(prog, GL_INFO_LOG_LENGTH, &len);
            std::string log(len > 0 ? static_cast<size_t>(len) : 1u, '\0');
            if (len > 0) glGetProgramInfoLog(prog, len, nullptr, log.data());
            glDeleteProgram(prog);
            prog = 0;
            throw std::runtime_error(std::string("HDR graphics program link failed: ") + log);
        }
    } catch (...) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        throw;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    return prog;
}
#endif // __ANDROID__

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

size_t liveMaxSsboBytes(const GlesHdrContext& c) noexcept {
    GLint64 live = c.maxSsboBytes;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &live);
    if (live > 0) return static_cast<size_t>(live);
    return size_t(64u) << 20;
}

size_t effectiveGlesHdrBudget(const GlesHdrContext& c, size_t& outMaxSsbo) noexcept {
    outMaxSsbo = liveMaxSsboBytes(c);
    const size_t defaultBudget = std::min<size_t>(size_t(64u) << 20, outMaxSsbo);
    const size_t safeMax = std::max<size_t>(size_t(4096u), outMaxSsbo);
    const size_t parsed = parseHdrBudgetEnv("SONY2FUJI_GLES_HDR_BUDGET_BYTES", defaultBudget, safeMax);
    return std::min<size_t>(parsed, outMaxSsbo);
}

void ensureGlesSsbo(GlesHdrContext& c, GlesBuffer& buf, size_t bytes, const void* uploadData = nullptr) {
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
    uint32_t dstRowOffset = 0u, uint32_t srcPixelOffset = 0u, uint32_t bandRows = 0u) {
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

void runGlesDetailBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HDRDetailOptions& detail,
    const float* precomputedVeil,
    float peakLimit,
    size_t bandBytes) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const float veil = precomputedVeil
        ? *precomputedVeil
        : (detail.dehaze != 0.0f ? computeVeilHost(input, width, height) : 0.0f);
    const HdrDetailGpuParams dp = buildHdrDetailGpuParams(width, height, detail, veil, peakLimit);
    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const uint32_t halo = static_cast<uint32_t>(std::max(1, detail.halo(width, height)));
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);
    GlesBuffer bandSrc, bandStops, bandDst;

    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, h - y0);
        uint32_t srcFirst = y0 > halo ? (y0 - halo) : 0u;
        uint32_t srcLast = std::min(h - 1u, y0 + rows - 1u + halo);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * w * sizeof(RGB) > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            srcFirst = y0 > halo ? (y0 - halo) : 0u;
            srcLast = std::min(h - 1u, y0 + rows - 1u + halo);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * w;
        const size_t dstPixels = static_cast<size_t>(rows) * w;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * w;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            throw GpuCapabilityLimitError("GLES HDR detail band offset overflow");
        }
        ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), input + static_cast<size_t>(srcFirst) * w);
        ensureGlesSsbo(ctx, bandStops, srcPixels * sizeof(float));
        ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, bandStops.id);
        dispatch1D(ctx, ctx.detailStopsProg, srcPixels, 0u, 0u, srcRows);

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3u, bandStops.id);
        dispatch1D(ctx, ctx.detailApplyProg, dstPixels, y0, static_cast<uint32_t>(srcPixelOffset64), rows);

        readBuffer(bandDst.id, dstPixels * sizeof(RGB), output + static_cast<size_t>(y0) * w);
        y0 += rows;
    }
}

void runGlesOutputSharpenBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    int width,
    int height,
    const HdrDetailGpuParams& dp,
    size_t bandBytes) {
    if (width <= 0 || height <= 0) return;
    const uint32_t w = static_cast<uint32_t>(width);
    const uint32_t h = static_cast<uint32_t>(height);
    const auto passUbo = makeDetailUbo(dp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);
    GlesBuffer bandSrc, bandDst;

    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, h - y0);
        uint32_t srcFirst = y0 > 0u ? (y0 - 1u) : 0u;
        uint32_t srcLast = std::min(h - 1u, y0 + rows);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * w * sizeof(RGB) > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            srcFirst = y0 > 0u ? (y0 - 1u) : 0u;
            srcLast = std::min(h - 1u, y0 + rows);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * w;
        const size_t dstPixels = static_cast<size_t>(rows) * w;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * w;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            throw GpuCapabilityLimitError("GLES HDR output sharpen band offset overflow");
        }
        ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), input + static_cast<size_t>(srcFirst) * w);
        ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        dispatch1D(ctx, ctx.outSharpenProg, dstPixels, y0, static_cast<uint32_t>(srcPixelOffset64), rows);

        readBuffer(bandDst.id, dstPixels * sizeof(RGB), output + static_cast<size_t>(y0) * w);
        y0 += rows;
    }
}

void runGlesEditBanded(
    GlesHdrContext& ctx,
    const ImageData& srcPlane,
    const HdrGpuRenderPlan& plan,
    const GlesBuffer& lutBuf,
    RGB* dstPixels,
    float* outPeak,
    size_t bandBytes) {
    const uint32_t editW = static_cast<uint32_t>(plan.editWidth);
    const uint32_t editH = static_cast<uint32_t>(plan.editHeight);
    if (editW == 0u || editH == 0u) return;
    const bool hasIntGeom = plan.editParams.meta[2] != 0u;
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(editW) * sizeof(RGB), bandBytes, editH);

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
    GlesBuffer bandSrc, bandDst, peakBuf;
    std::vector<RGB> gatherBuf;
    float maxPeak = 1.0f;

    uploadUbo(ctx, ctx.uboCurve, 1u, &plan.curveParams, sizeof(plan.curveParams));

    for (uint32_t y0 = 0u; y0 < editH; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, editH - y0);
        const size_t bandPixels = static_cast<size_t>(rows) * editW;
        const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 127u) / 128u);

        const RGB* srcPtr = nullptr;
        if (hasIntGeom) {
            hdrGatherIntGeomBand(srcPlane, plan.editParams, y0, rows, gatherBuf);
            srcPtr = gatherBuf.data();
        } else {
            srcPtr = srcPlane.pixels.data() + static_cast<size_t>(y0) * editW;
        }
        ensureGlesSsbo(ctx, bandSrc, bandPixels * sizeof(RGB), srcPtr);
        ensureGlesSsbo(ctx, bandDst, bandPixels * sizeof(RGB));
        ensureGlesSsbo(ctx, peakBuf, bandGroups * sizeof(float));

        HdrEditGpuParams ep = plan.editParams;
        ep.dims[0] = editW;
        ep.dims[1] = rows;
        ep.dims[2] = editW;
        ep.dims[3] = rows;
        ep.meta[2] = 0u;
        uploadUbo(ctx, ctx.uboEdit, 0u, &ep, sizeof(ep));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, lutBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
        dispatch1D(ctx, ctx.editProg, bandPixels, y0, 0u, rows);

        uint32_t hostFlags[4]{};
        readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
        if (hostFlags[0] != 0u) throw std::invalid_argument("Nonfinite HDR input");
        if (hostFlags[1] != 0u) throw std::overflow_error("HDR processing produced nonfinite output");

        readBuffer(bandDst.id, bandPixels * sizeof(RGB), dstPixels + static_cast<size_t>(y0) * editW);
        if (outPeak) {
            std::vector<float> hostPeaks(bandGroups);
            readBuffer(peakBuf.id, bandGroups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) {
                if (std::isfinite(v)) maxPeak = std::max(maxPeak, v);
            }
        }
        y0 += rows;
    }
    if (outPeak) *outPeak = maxPeak;
}

void runGlesGeomBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrGeomGpuParams& gp,
    size_t bandBytes) {
    const uint32_t srcW = gp.dims[0], srcH = gp.dims[1], dstW = gp.dims[2], dstH = gp.dims[3];
    if (srcW == 0u || srcH == 0u || dstW == 0u || dstH == 0u) return;
    const auto passUbo = makeGeomUbo(gp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const size_t srcRowBytes = static_cast<size_t>(srcW) * sizeof(RGB);
    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(dstW) * sizeof(RGB), bandBytes, dstH);
    GlesBuffer bandSrc, bandDst;

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, dstH - y0);
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * srcRowBytes > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            hdrGeomBandSourceRange(gp, y0, rows, srcFirst, srcLast);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * srcW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * srcW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            throw GpuCapabilityLimitError("GLES HDR geometry band offset overflow");
        }
        ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), input + static_cast<size_t>(srcFirst) * srcW);
        ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        dispatch1D(ctx, ctx.geomProg, dstPixels, y0, static_cast<uint32_t>(srcPixelOffset64), rows);

        readBuffer(bandDst.id, dstPixels * sizeof(RGB), output + static_cast<size_t>(y0) * dstW);
        y0 += rows;
    }
}

void runGlesResampleHBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    size_t bandBytes) {
    const uint32_t srcW = rp.dims[0], srcH = rp.dims[1], dstW = rp.dims[2];
    if (srcW == 0u || srcH == 0u || dstW == 0u) return;
    const auto passUbo = makeResampleUbo(rp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(std::max(srcW, dstW)) * sizeof(RGB), bandBytes, srcH);
    GlesBuffer bandSrc, bandDst;

    for (uint32_t y0 = 0u; y0 < srcH; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, srcH - y0);
        const size_t srcPixels = static_cast<size_t>(rows) * srcW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), input + static_cast<size_t>(y0) * srcW);
        ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        dispatch1D(ctx, ctx.resampleHProg, dstPixels, 0u, 0u, rows);

        readBuffer(bandDst.id, dstPixels * sizeof(RGB), output + static_cast<size_t>(y0) * dstW);
        y0 += rows;
    }
}

void runGlesResampleVBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrResampleGpuParams& rp,
    size_t bandBytes) {
    const uint32_t dstW = rp.dims[2], srcH = rp.dims[1], dstH = rp.dims[3];
    if (dstW == 0u || srcH == 0u || dstH == 0u) return;
    const auto passUbo = makeResampleUbo(rp);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const size_t rowBytes = static_cast<size_t>(dstW) * sizeof(RGB);
    const uint32_t maxBandRows = bandRowsForBudget(rowBytes, bandBytes, dstH);
    GlesBuffer bandSrc, bandDst;

    for (uint32_t y0 = 0u; y0 < dstH; ) {
        checkProcessingCancellation();
        uint32_t rows = std::min(maxBandRows, dstH - y0);
        uint32_t srcFirst = 0u, srcLast = srcH - 1u;
        hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
        while (rows > 1u && static_cast<size_t>(srcLast - srcFirst + 1u) * rowBytes > bandBytes) {
            rows = std::max<uint32_t>(1u, rows / 2u);
            hdrResampleVBandSourceRange(srcH, dstH, y0, rows, srcFirst, srcLast);
        }
        const uint32_t srcRows = srcLast - srcFirst + 1u;
        const size_t srcPixels = static_cast<size_t>(srcRows) * dstW;
        const size_t dstPixels = static_cast<size_t>(rows) * dstW;
        const uint64_t srcPixelOffset64 = static_cast<uint64_t>(srcFirst) * dstW;
        if (srcPixelOffset64 > std::numeric_limits<uint32_t>::max()) {
            throw GpuCapabilityLimitError("GLES HDR resampleV band offset overflow");
        }
        ensureGlesSsbo(ctx, bandSrc, srcPixels * sizeof(RGB), input + static_cast<size_t>(srcFirst) * dstW);
        ensureGlesSsbo(ctx, bandDst, dstPixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        dispatch1D(ctx, ctx.resampleVProg, dstPixels, y0, static_cast<uint32_t>(srcPixelOffset64), rows);

        readBuffer(bandDst.id, dstPixels * sizeof(RGB), output + static_cast<size_t>(y0) * dstW);
        y0 += rows;
    }
}

void runGlesEffectsBanded(
    GlesHdrContext& ctx,
    const RGB* input,
    RGB* output,
    const HdrEffectsGpuParams& fx,
    size_t bandBytes) {
    const uint32_t w = fx.dims[0], h = fx.dims[1];
    if (w == 0u || h == 0u) return;
    const auto passUbo = makeEffectsUbo(fx);
    uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

    const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(w) * sizeof(RGB), bandBytes, h);
    GlesBuffer bandSrc, bandDst;

    for (uint32_t y0 = 0u; y0 < h; ) {
        checkProcessingCancellation();
        const uint32_t rows = std::min(maxBandRows, h - y0);
        const size_t pixels = static_cast<size_t>(rows) * w;
        ensureGlesSsbo(ctx, bandSrc, pixels * sizeof(RGB), input + static_cast<size_t>(y0) * w);
        ensureGlesSsbo(ctx, bandDst, pixels * sizeof(RGB));

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bandDst.id);
        dispatch1D(ctx, ctx.effectsProg, pixels, y0, 0u, rows);

        readBuffer(bandDst.id, pixels * sizeof(RGB), output + static_cast<size_t>(y0) * w);
        y0 += rows;
    }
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
    const size_t editGroups = std::max<size_t>(1u, static_cast<size_t>((editCount + 127u) / 128u));
    const bool needsLaterStages = plan.hasNonIntegerGeometry || plan.needsResize || plan.hasDetail ||
        plan.hasEffects || plan.hasOutputSharpening;
    size_t maxSsbo = 0u;
    const size_t budget = effectiveGlesHdrBudget(ctx, maxSsbo);
    const size_t workBytes = maxPixels * sizeof(RGB);
    const size_t estBytes = static_cast<size_t>(srcCount) * sizeof(RGB) +
        workBytes * (needsLaterStages ? 2u : 1u) +
        (plan.hasDetail ? static_cast<size_t>(outCount) * sizeof(float) : 0u);
    const bool needBanded = estBytes > budget || workBytes > maxSsbo ||
        static_cast<size_t>(srcCount) * sizeof(RGB) > maxSsbo ||
        (plan.hasDetail && static_cast<size_t>(outCount) * sizeof(float) > maxSsbo) ||
        editGroups * sizeof(float) > maxSsbo;

    if (needBanded) {
        const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
        const bool canReuseDst = reusableDstPlane && reusableDstPlane->pixels.size() == outCount;
        const bool editOnly = !needsLaterStages;

        ImageData curHost;
        float editPeak = 1.0f;
        if (editOnly && canReuseDst && plan.editParams.meta[2] == 0u) {
            reusableDstPlane->width = plan.editWidth;
            reusableDstPlane->height = plan.editHeight;
            runGlesEditBanded(ctx, srcPlane, plan, lutBuf, reusableDstPlane->pixels.data(),
                outEditedHeadroom ? &editPeak : nullptr, bandBytes);
            outPlane = std::move(*reusableDstPlane);
        } else {
            curHost = ImageData(plan.editWidth, plan.editHeight);
            runGlesEditBanded(ctx, srcPlane, plan, lutBuf, curHost.pixels.data(),
                (outEditedHeadroom && editOnly) ? &editPeak : nullptr, bandBytes);
            if (editOnly) {
                if (canReuseDst) {
                    reusableDstPlane->width = plan.outWidth;
                    reusableDstPlane->height = plan.outHeight;
                    std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(), static_cast<size_t>(outCount) * sizeof(RGB));
                    outPlane = std::move(*reusableDstPlane);
                } else {
                    outPlane = std::move(curHost);
                }
            }
        }

        if (!editOnly) {
            if (plan.hasNonIntegerGeometry) {
                ImageData nextHost(plan.geomWidth, plan.geomHeight);
                runGlesGeomBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(), plan.geomParams, bandBytes);
                curHost = std::move(nextHost);
            }
            if (plan.needsResize) {
                if (plan.outWidth != plan.geomWidth) {
                    ImageData nextHost(plan.outWidth, plan.geomHeight);
                    runGlesResampleHBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(), plan.resampleParams, bandBytes);
                    curHost = std::move(nextHost);
                }
                if (plan.outHeight != plan.geomHeight) {
                    ImageData nextHost(plan.outWidth, plan.outHeight);
                    runGlesResampleVBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(), plan.resampleParams, bandBytes);
                    curHost = std::move(nextHost);
                }
            }
            if (plan.hasDetail) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                runGlesDetailBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                    plan.outWidth, plan.outHeight, options.detail, nullptr, plan.peakLimit, bandBytes);
                curHost = std::move(nextHost);
            }
            if (plan.hasEffects) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                runGlesEffectsBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(), plan.effectsParams, bandBytes);
                curHost = std::move(nextHost);
            }
            if (plan.hasOutputSharpening) {
                ImageData nextHost(plan.outWidth, plan.outHeight);
                runGlesOutputSharpenBanded(ctx, curHost.pixels.data(), nextHost.pixels.data(),
                    plan.outWidth, plan.outHeight, plan.outputSharpenParams, bandBytes);
                curHost = std::move(nextHost);
            }
            if (canReuseDst) {
                reusableDstPlane->width = plan.outWidth;
                reusableDstPlane->height = plan.outHeight;
                std::memcpy(reusableDstPlane->pixels.data(), curHost.pixels.data(), static_cast<size_t>(outCount) * sizeof(RGB));
                outPlane = std::move(*reusableDstPlane);
            } else {
                outPlane = std::move(curHost);
            }
        }

        if (outEditedHeadroom) {
            float peak = 1.0f;
            if (editOnly) {
                peak = editPeak;
            } else {
                for (const auto& p : outPlane.pixels) {
                    const float lum = 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
                    if (!std::isfinite(lum)) throw std::overflow_error("HDR processing produced nonfinite output");
                    peak = std::max(peak, lum);
                }
            }
            *outEditedHeadroom = peak;
        }
        return;
    }

    GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, static_cast<size_t>(srcCount) * sizeof(RGB), srcPlane.pixels.data());
    GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB));
    GlesBuffer bufB = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, maxPixels * sizeof(RGB));
    GlesBuffer* cur = &bufA;
    GlesBuffer* nxt = &bufB;

    const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
    GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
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

uint64_t glesHdrBandedDispatchCount() noexcept {
    return sharedGlesContext().bandedDispatches.load(std::memory_order_relaxed);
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
        size_t maxSsbo = 0u;
        const size_t budget = effectiveGlesHdrBudget(ctx, maxSsbo);
        const size_t rgbBytes = count * sizeof(RGB);
        const size_t f1Bytes = count * sizeof(float);
        const float veil = static_cast<float>(plan.veil);
        if (rgbBytes * 2u + f1Bytes > budget || rgbBytes > maxSsbo || f1Bytes > maxSsbo) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            runGlesDetailBanded(ctx, input, output, plan.width, plan.height,
                plan.settings, &veil, static_cast<float>(plan.peak), bandBytes);
        } else {
            GlesBuffer bufA = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, input);
            GlesBuffer bufB = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes);
            GlesBuffer* cur = &bufA;
            GlesBuffer* nxt = &bufB;
            runGlesDetailPasses(ctx, cur, nxt, plan.width, plan.height, plan.settings, &veil, static_cast<float>(plan.peak));
            readBuffer(cur->id, rgbBytes, output);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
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
        size_t maxSsbo = 0u;
        const size_t budget = effectiveGlesHdrBudget(ctx, maxSsbo);
        const size_t rgbBytes = count * sizeof(RGB);
        const auto dp = buildHdrOutputSharpenGpuParams(width, height, level, static_cast<float>(peak));
        if (rgbBytes * 2u > budget || rgbBytes > maxSsbo) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            runGlesOutputSharpenBanded(ctx, input, output, width, height, dp, bandBytes);
        } else {
            GlesBuffer bufSrc = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, input);
            GlesBuffer bufDst = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes);
            const auto passUbo = makeDetailUbo(dp);
            uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bufSrc.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1u, bufDst.id);
            dispatch1D(ctx, ctx.outSharpenProg, count);
            readBuffer(bufDst.id, rgbBytes, output);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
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
        size_t maxSsbo = 0u;
        const size_t budget = effectiveGlesHdrBudget(ctx, maxSsbo);
        const size_t rgbBytes = count * sizeof(RGB);
        std::vector<uint32_t> zeroBins(258u, 0u);
        GlesBuffer binsBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, 258u * sizeof(uint32_t), zeroBins.data());
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height), 1.0f, 1.0f, 0u, 0u));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

        float peak = 1.0f;
        if (rgbBytes > budget || rgbBytes > maxSsbo || groups * sizeof(float) > maxSsbo) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            const uint32_t maxBandRows = bandRowsForBudget(static_cast<size_t>(width) * sizeof(RGB), bandBytes, height);
            GlesBuffer bandSrc, peakBuf;
            for (uint32_t y0 = 0u; y0 < height; ) {
                checkProcessingCancellation();
                const uint32_t rows = std::min(maxBandRows, height - y0);
                const size_t bandPixels = static_cast<size_t>(rows) * width;
                const size_t bandGroups = std::max<size_t>(1u, (bandPixels + 127u) / 128u);
                ensureGlesSsbo(ctx, bandSrc, bandPixels * sizeof(RGB), packedRgb + static_cast<size_t>(y0) * width * 3u);
                ensureGlesSsbo(ctx, peakBuf, bandGroups * sizeof(float));
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandSrc.id);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, binsBuf.id);
                dispatch1D(ctx, ctx.analyzeProg, bandPixels, y0, 0u, rows);
                std::vector<float> hostPeaks(bandGroups);
                readBuffer(peakBuf.id, bandGroups * sizeof(float), hostPeaks.data());
                for (float v : hostPeaks) peak = std::max(peak, v);
                y0 += rows;
            }
        } else {
            GlesBuffer srcBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedRgb);
            GlesBuffer peakBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, groups * sizeof(float));
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, srcBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4u, peakBuf.id);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, binsBuf.id);
            dispatch1D(ctx, ctx.analyzeProg, count);
            std::vector<float> hostPeaks(groups);
            readBuffer(peakBuf.id, groups * sizeof(float), hostPeaks.data());
            for (float v : hostPeaks) peak = std::max(peak, v);
        }

        std::vector<uint32_t> hostBins(258u);
        readBuffer(binsBuf.id, 258u * sizeof(uint32_t), hostBins.data());
        if (hostBins[257] != 0u) {
            outcome = {true, true, HdrGpuBackend::Gles, "Nonfinite HDR pixel"};
            return false;
        }
        LuminanceStatistics result;
        for (size_t i = 0; i < kLuminanceBins; ++i) result.bins[i] = hostBins[i];
        result.aboveWhite = hostBins[256];
        result.peak = peak;
        outStats = result;
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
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
        const size_t rgbBytes = count * sizeof(RGB);
        size_t maxSsbo = 0u;
        const size_t budget = effectiveGlesHdrBudget(ctx, maxSsbo);
        const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
        GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(dstStride)));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));

        auto checkDisplayFlags = [&](const uint32_t hostFlags[4]) -> bool {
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
            return false;
        };

        if (rgbBytes * 2u + outputBytes > budget || rgbBytes > maxSsbo || outputBytes > maxSsbo) {
            const size_t bandBytes = std::min<size_t>(kHdrBandBytes, budget);
            const size_t rowCost = std::max(static_cast<size_t>(width) * sizeof(RGB), dstStride);
            const uint32_t maxBandRows = bandRowsForBudget(rowCost, bandBytes, height);
            GlesBuffer bandHdr, bandSdr, bandOut;
            std::vector<uint8_t> hostOut;
            for (uint32_t y0 = 0u; y0 < height; ) {
                checkProcessingCancellation();
                const uint32_t rows = std::min(maxBandRows, height - y0);
                const size_t bandPixels = static_cast<size_t>(rows) * width;
                const size_t bandOutBytes = static_cast<size_t>(rows - 1u) * dstStride + pixelRowBytes;
                ensureGlesSsbo(ctx, bandHdr, bandPixels * sizeof(RGB), packedHdr + static_cast<size_t>(y0) * width);
                ensureGlesSsbo(ctx, bandSdr, bandPixels * sizeof(RGB), packedSdr + static_cast<size_t>(y0) * width);
                ensureGlesSsbo(ctx, bandOut, bandOutBytes);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, bandHdr.id);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, bandSdr.id);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, bandOut.id);
                dispatch1D(ctx, ctx.displayProg, bandPixels, y0, 0u, rows);

                uint32_t hostFlags[4]{};
                readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
                if (hostFlags[0] != 0u || hostFlags[1] != 0u) {
                    checkDisplayFlags(hostFlags);
                    return true;
                }
                hostOut.resize(bandOutBytes);
                readBuffer(bandOut.id, bandOutBytes, hostOut.data());
                for (uint32_t ly = 0u; ly < rows; ++ly) {
                    std::memcpy(dst + static_cast<size_t>(y0 + ly) * dstStride,
                                hostOut.data() + static_cast<size_t>(ly) * dstStride,
                                pixelRowBytes);
                }
                y0 += rows;
            }
            outcome = {true, true, HdrGpuBackend::Gles, {}};
            return true;
        }

        GlesBuffer hdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedHdr);
        GlesBuffer sdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, rgbBytes, packedSdr);
        GlesBuffer outBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, outputBytes);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, hdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, sdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, outBuf.id);
        dispatch1D(ctx, ctx.displayProg, count);

        uint32_t hostFlags[4]{};
        readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
        if (checkDisplayFlags(hostFlags)) return true;
        std::vector<uint8_t> hostOut(outputBytes);
        readBuffer(outBuf.id, outputBytes, hostOut.data());
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dstStride,
                        hostOut.data() + static_cast<size_t>(y) * dstStride,
                        pixelRowBytes);
        }
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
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

bool glesHdrMapDisplaySurface(
    const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome) {
#ifdef __ANDROID__
    outResult = DisplayResult::Ok;
    if (!packedHdr || !packedSdr || width == 0u || height == 0u ||
        surface.kind != sony2fuji::GpuSurfaceKind::AndroidHardwareBuffer ||
        !surface.nativeHandle || surface.width != width || surface.height != height) {
        outcome = {false, false, HdrGpuBackend::Gles, "Target surface is unsupported by GLES HDR"};
        return false;
    }
    const bool is8Bit = (surface.pixelFormat == 1u || surface.pixelFormat == 3u);
    const bool is16f = (surface.pixelFormat == 2u);
    const bool bgra8Flag = (flags & kDisplayBgra8Srgb) != 0u;
    if (!((is8Bit && bgra8Flag) || (is16f && !bgra8Flag))) {
        outcome = {false, false, HdrGpuBackend::Gles, "Surface pixel format does not match HDR display flags"};
        return false;
    }

    auto& ctx = sharedGlesContext();
    std::string err;
    if (!ctx.ensureReady(&err)) {
        outcome = {false, false, HdrGpuBackend::Gles, err};
        return false;
    }
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.hwExt.supported) {
        outcome = {false, false, HdrGpuBackend::Gles, "GLES AHardwareBuffer EGLImage extensions unavailable"};
        return false;
    }
    if (ctx.maxTex2DSize <= 0 || static_cast<GLint>(width) > ctx.maxTex2DSize ||
        static_cast<GLint>(height) > ctx.maxTex2DSize) {
        outcome = {false, false, HdrGpuBackend::Gles, "HDR surface dimensions exceed GLES max texture size"};
        return false;
    }

    Binding bind(ctx.display, ctx.surface, ctx.context);
    if (!bind.bound) {
        outcome = {false, true, HdrGpuBackend::Gles, "eglMakeCurrent failed"};
        return false;
    }
    try {
        const size_t count = static_cast<size_t>(width) * height;
        const size_t bytesPerPx = is8Bit ? 4u : 8u;
        const size_t packedStride = static_cast<size_t>(width) * bytesPerPx;
        const size_t outputBytes = count * bytesPerPx;
        const uint32_t zeroFlags[4]{0u, 0u, 0u, 0u};
        GlesBuffer hdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), packedHdr);
        GlesBuffer sdrBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, count * sizeof(RGB), packedSdr);
        GlesBuffer errBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, sizeof(zeroFlags), zeroFlags);
        GlesBuffer outBuf = allocBuffer(ctx, GL_SHADER_STORAGE_BUFFER, outputBytes);
        const auto passUbo = makeDisplayUbo(buildHdrDisplayGpuParams(
            static_cast<int>(width), static_cast<int>(height),
            displayHeadroom, contentHeadroom, flags, static_cast<uint32_t>(packedStride)));
        uploadUbo(ctx, ctx.uboPass, 2u, &passUbo, sizeof(passUbo));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0u, hdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2u, sdrBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6u, errBuf.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7u, outBuf.id);
        dispatch1D(ctx, ctx.displayProg, count);

        uint32_t hostFlags[4]{};
        readBuffer(errBuf.id, sizeof(hostFlags), hostFlags);
        if (hostFlags[0] != 0u && hostFlags[1] != 0u) {
            std::vector<uint8_t> scratch(outputBytes);
            const DisplayPlanes cpuPlanes{
                reinterpret_cast<const float*>(packedHdr), static_cast<size_t>(width) * 3u,
                reinterpret_cast<const float*>(packedSdr), static_cast<size_t>(width) * 3u,
                scratch.data(), packedStride, width, height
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

        EGLClientBuffer clientBuf = ctx.hwExt.getNativeClientBuffer(
            static_cast<const struct AHardwareBuffer*>(surface.nativeHandle));
        if (!clientBuf) {
            throw GpuCapabilityLimitError("eglGetNativeClientBufferANDROID returned null");
        }
        const EGLint imgAttribs[] = {kEglImagePreservedKhr, EGL_TRUE, EGL_NONE};
        GlesEglImage eglImg = ctx.hwExt.createImage(
            ctx.display, EGL_NO_CONTEXT, kEglNativeBufferAndroid, clientBuf, imgAttribs);
        if (!eglImg) {
            throw GpuCapabilityLimitError("eglCreateImageKHR failed for HDR AHardwareBuffer");
        }
        struct ImageGuard {
            EGLDisplay dpy;
            FnEglDestroyImageKhr destroyFn;
            GlesEglImage img;
            ~ImageGuard() { if (img && destroyFn) destroyFn(dpy, img); }
        } imgGuard{ctx.display, ctx.hwExt.destroyImage, eglImg};

        struct TexGuard {
            GLuint tex = 0;
            ~TexGuard() { if (tex) glDeleteTextures(1, &tex); }
        } eglTexGuard, stagingTexGuard;

        if (is8Bit && !ctx.surfaceStore8Prog) {
            ctx.surfaceStore8Prog = compileProgram("hdr_surface_store8", kHdrSurfaceStore8Shader);
        }
        if (is16f && !ctx.surfaceStore16fProg) {
            ctx.surfaceStore16fProg = compileProgram("hdr_surface_store16f", kHdrSurfaceStore16fShader);
        }

        const GLenum internalFmt = is8Bit ? GL_RGBA8 : GL_RGBA16F;
        auto dispatchStoreToTex = [&](GLuint targetTex) -> bool {
            glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
            if (glGetError() != GL_NO_ERROR) return false;
            if (is8Bit) {
                glUseProgram(ctx.surfaceStore8Prog);
                glUniform3ui(0, width, height, surface.pixelFormat == 1u ? 1u : 0u);
            } else {
                glUseProgram(ctx.surfaceStore16fProg);
                glUniform2ui(0, width, height);
            }
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, outBuf.id);
            glDispatchCompute((width + 15u) / 16u, (height + 15u) / 16u, 1u);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            return glGetError() == GL_NO_ERROR;
        };

        bool wroteDirect = false;
        if (ctx.hwExt.hasImageStorage && ctx.hwExt.imageTargetTexStorage) {
            while (glGetError() != GL_NO_ERROR) {}
            glGenTextures(1, &eglTexGuard.tex);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, eglTexGuard.tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ctx.hwExt.imageTargetTexStorage(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg), nullptr);
            if (glGetError() == GL_NO_ERROR && dispatchStoreToTex(eglTexGuard.tex)) {
                wroteDirect = true;
            } else {
                while (glGetError() != GL_NO_ERROR) {}
                glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
                glBindTexture(GL_TEXTURE_2D, 0);
                glDeleteTextures(1, &eglTexGuard.tex);
                eglTexGuard.tex = 0;
                while (glGetError() != GL_NO_ERROR) {}
            }
        }

        if (!wroteDirect) {
            if (is16f && !ctx.hwExt.hasColorBufferFloat16) {
                throw GpuCapabilityLimitError("GLES RGBA16F EGLImage rendering unsupported without EXT_color_buffer_float");
            }
            GLint vpDims[2]{};
            glGetIntegerv(GL_MAX_VIEWPORT_DIMS, vpDims);
            if (vpDims[0] < static_cast<GLint>(width) || vpDims[1] < static_cast<GLint>(height)) {
                throw GpuCapabilityLimitError("HDR GPU surface exceeds GLES viewport dimensions");
            }
            if (!ctx.surfaceBlitProg) {
                ctx.surfaceBlitProg = compileHdrGraphicsProgram(kHdrBlitVertShader, kHdrBlitFragShader);
            }
            if (!ctx.surfaceFbo) glGenFramebuffers(1, &ctx.surfaceFbo);
            if (!ctx.surfaceVao) glGenVertexArrays(1, &ctx.surfaceVao);

            glActiveTexture(GL_TEXTURE0);
            glGenTextures(1, &stagingTexGuard.tex);
            glBindTexture(GL_TEXTURE_2D, stagingTexGuard.tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexStorage2D(GL_TEXTURE_2D, 1, internalFmt, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
            checkGL();
            if (!dispatchStoreToTex(stagingTexGuard.tex)) {
                throw GlesFailure(glGetError());
            }
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);

            glGenTextures(1, &eglTexGuard.tex);
            glBindTexture(GL_TEXTURE_2D, eglTexGuard.tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            ctx.hwExt.imageTargetTexture2D(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg));
            checkGL();
            glBindTexture(GL_TEXTURE_2D, 0);

            glBindFramebuffer(GL_FRAMEBUFFER, ctx.surfaceFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, eglTexGuard.tex, 0);
            const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (fbStatus != GL_FRAMEBUFFER_COMPLETE) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                while (glGetError() != GL_NO_ERROR) {}
                throw GpuCapabilityLimitError("GLES HDR AHardwareBuffer FBO attachment incomplete");
            }
            glViewport(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_CULL_FACE);
            glUseProgram(ctx.surfaceBlitProg);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, stagingTexGuard.tex);
            const GLint srcLoc = glGetUniformLocation(ctx.surfaceBlitProg, "uSrcTex");
            if (srcLoc >= 0) glUniform1i(srcLoc, 0);
            glBindVertexArray(ctx.surfaceVao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindVertexArray(0);
            glBindTexture(GL_TEXTURE_2D, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            checkGL();
        } else {
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        glFlush();
        if (ctx.hwExt.hasFenceSync) {
            GlesEglSync sync = ctx.hwExt.createSync(ctx.display, kEglSyncFenceKhr, nullptr);
            if (sync) {
                ctx.hwExt.clientWaitSync(ctx.display, sync, kEglSyncFlushCommandsBitKhr, kEglForeverKhr);
                ctx.hwExt.destroySync(ctx.display, sync);
            } else {
                glFinish();
            }
        } else {
            glFinish();
        }
        checkGL();
        outcome = {true, true, HdrGpuBackend::Gles, {}};
        return true;
    } catch (const ProcessingCancelled&) {
        throw;
    } catch (const GpuCapabilityLimitError& e) {
        outcome = {false, false, HdrGpuBackend::Gles, e.what()};
        return false;
    } catch (const std::exception& e) {
        outcome = {false, true, HdrGpuBackend::Gles, e.what()};
        return false;
    }
#else
    (void)packedHdr;
    (void)packedSdr;
    (void)width;
    (void)height;
    (void)displayHeadroom;
    (void)contentHeadroom;
    (void)flags;
    (void)surface;
    outResult = DisplayResult::Ok;
    outcome = {false, false, HdrGpuBackend::Gles, "GLES HDR display surface requires Android"};
    return false;
#endif
}

} // namespace sony2fuji::hdr::detail

#endif // SONY2FUJI_ENABLE_GLES
