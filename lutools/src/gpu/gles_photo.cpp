#include "gpu/gles_photo.h"
#include "gpu/gles_pixel_contract.h"
#include "gpu/gles_recovery.h"
#include "base/gpu_memory_budget.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/recipe/analog_internal.h"
#include "base/image_stats.h"
#include "base/processing_cancellation.h"
#include "gpu/gles_photo_shader.h"
#include "gpu/gles_program_cache.h"
#include "domain/geometry/photo_geometry.h"
#include "base/quantize_dither.h"
#include "gpu/photo_color_science_shader.h"
#include "gpu/lut_gpu_internal.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_defringe.h"
#include "domain/color/photo_lut.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/chroma_denoise.h"
#include "gpu/compute_denoise.h"
#include "gpu/compute_denoise_shader.h"
#include "gpu/denoise.h"
#include "gpu/photo_bands.h"
#include "gpu/prelook_bands.h"
#include "gpu/photo_film_optics_shader.h"
#include "gpu/photo_spot_heal_shader.h"
#include "domain/effects/photo_spot_heal.h"
#include "gpu/photo_local_masks_shader.h"
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <android/log.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <stdexcept>

namespace sony2fuji {
namespace {
constexpr size_t kCacheBytes = 64 * 1024 * 1024;
constexpr GLuint kWorkgroup = GlesPhotoPixelContract::kWorkgroupSize;
static_assert(sizeof(RGB) == GlesPhotoPixelContract::kSsboPixelBytes);

struct alignas(16) CurveUbo {
    uint32_t curveCounts[4]{};     // master, R, G, B
    uint32_t curveFlags[4]{};      // applyToLuminosity, parametricActive, displayInput, sceneGamutCompress
    float parametricAmps[4]{};     // shadows, darks, lights, highlights
    float parametricSplits[4]{};   // splitShadow, splitMidtone, splitHighlight, 0
    float curveRanges[128][4]{};   // 0..31 master, 32..63 R, 64..95 G, 96..127 B
    float curveTangents[128][4]{}; // 0..31 master, 32..63 R, 64..95 G, 96..127 B
};
static_assert(sizeof(CurveUbo) == 4160, "GLES CurveUbo std140 layout");

EGLDisplay sharedDisplay() {
    // Android's display is shared with HWUI. Keep one process-level initialization;
    // session teardown must not terminate other clients' contexts on that display.
    static EGLDisplay display = EGL_NO_DISPLAY;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (display == EGL_NO_DISPLAY) {
        auto candidate = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (candidate != EGL_NO_DISPLAY && eglInitialize(candidate, nullptr, nullptr)) display = candidate;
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
        // EGL_NO_CONTEXT 按当前 API 解绑：先释放 ES，再恢复调用方 API 和非空 context。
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
    const auto error = glGetError();
    if (error != GL_NO_ERROR) throw GlesFailure(error);
}

GLuint makeProgram(const char* label, const std::string& sourceText,
    gles_detail::GlesProgramCacheStats* stats = nullptr) {
    std::string errorLog;
    const GLuint program = gles_detail::compileAndLinkComputeProgramCached(
        label, sourceText.c_str(), stats, &errorLog);
    if (!program) {
        throw std::runtime_error(errorLog.empty() ? std::string("Compute shader compile/link failed")
            : std::string("Compute shader: ") + errorLog);
    }
    checkGL();
    return program;
}

const char* kAnalogUploadShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer UploadSrc { float srcRgb[]; };
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uint width;
uniform uint rowOffset;
uniform uint pixelCount;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= pixelCount) return;
    ivec2 xy = ivec2(int(i % width), int(rowOffset + i / width));
    uint base = i * 3u;
    imageStore(dstImg, xy, vec4(srcRgb[base], srcRgb[base + 1u], srcRgb[base + 2u], 1.0));
}
)glsl";

const char* kAnalogReadbackShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) writeonly buffer ReadDst { float dstRgb[]; };
layout(rgba32f, binding = 0) readonly uniform highp image2D srcImg;
uniform uint width;
uniform uint rowOffset;
uniform uint pixelCount;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= pixelCount) return;
    ivec2 xy = ivec2(int(i % width), int(rowOffset + i / width));
    vec3 c = imageLoad(srcImg, xy).rgb;
    uint base = i * 3u;
    dstRgb[base] = c.r;
    dstRgb[base + 1u] = c.g;
    dstRgb[base + 2u] = c.b;
}
)glsl";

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

struct GlesHwBufferExt {
    bool probed = false;
    bool supported = false;
    bool hasImageStorage = false;
    bool hasFenceSync = false;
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
        if (static_cast<size_t>(end - cur) == len && std::memcmp(cur, token, len) == 0) {
            return true;
        }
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

GlesHwBufferExt probeGlesHwBufferExt(EGLDisplay display) noexcept {
    GlesHwBufferExt ext;
    ext.probed = true;
    if (display == EGL_NO_DISPLAY) return ext;
    const char* eglExts = eglQueryString(display, EGL_EXTENSIONS);
    const bool hasNativeClientBuf = hasExtToken(eglExts, "EGL_ANDROID_get_native_client_buffer");
    const bool hasImageNativeBuf = hasExtToken(eglExts, "EGL_ANDROID_image_native_buffer");
    const bool hasKhrImage = hasExtToken(eglExts, "EGL_KHR_image_base") || hasExtToken(eglExts, "EGL_KHR_image");
    const bool hasGlOesEglImage = hasGlExtToken("GL_OES_EGL_image");
    if (!hasNativeClientBuf || !hasImageNativeBuf || !hasKhrImage || !hasGlOesEglImage) {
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
    ext.supported = true;
    return ext;
}

const char* kSdrSurfaceStoreShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 16, local_size_y = 16) in;
layout(std430, binding = 0) readonly buffer PackedRgba { uint words[]; };
layout(rgba8, binding = 0) writeonly uniform highp image2D uOutTex;
layout(location = 0) uniform uvec2 uSize;
void main() {
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    if (x >= uSize.x || y >= uSize.y) return;
    uint packed = words[y * uSize.x + x];
    imageStore(uOutTex, ivec2(int(x), int(y)), unpackUnorm4x8(packed));
}
)glsl";

const char* kSdrSurfaceStatsShader = R"glsl(#version 310 es
precision highp float;
precision highp int;
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer PackedRgba { uint words[]; };
layout(std430, binding = 1) buffer HistBuf { uint hist[770]; };
layout(std430, binding = 2) writeonly buffer ClipMask { uint clipWords[]; };
layout(location = 0) uniform uvec2 uCountAndClip;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i >= uCountAndClip.x) return;
    uint w = words[i];
    uint r = w & 0xffu;
    uint g = (w >> 8u) & 0xffu;
    uint b = (w >> 16u) & 0xffu;
    atomicAdd(hist[r], 1u);
    atomicAdd(hist[256u + g], 1u);
    atomicAdd(hist[512u + b], 1u);
    uint maskWord = 0u;
    if (r == 255u || g == 255u || b == 255u) {
        atomicAdd(hist[768u], 1u);
        maskWord = 255u | (160u << 24u);
    } else if (r == 0u && g == 0u && b == 0u) {
        atomicAdd(hist[769u], 1u);
        maskWord = (130u << 8u) | (255u << 16u) | (160u << 24u);
    }
    if (uCountAndClip.y != 0u) {
        clipWords[i] = maskWord;
    }
}
)glsl";

const char* kSdrBlitVertShader = R"glsl(#version 310 es
precision highp float;
void main() {
    vec2 pos = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));
    gl_Position = vec4(pos, 0.0, 1.0);
}
)glsl";

const char* kSdrBlitFragShader = R"glsl(#version 310 es
precision highp float;
uniform highp sampler2D uSrcTex;
layout(location = 0) out vec4 fragColor;
void main() {
    fragColor = texelFetch(uSrcTex, ivec2(gl_FragCoord.xy), 0);
}
)glsl";

GLuint makeGraphicsProgram(const char* vertSrc, const char* fragSrc) {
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
            throw std::runtime_error(std::string("Graphics shader compile failed: ") + log);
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
            throw std::runtime_error(std::string("Graphics program link failed: ") + log);
        }
    } catch (...) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        throw;
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    checkGL();
    return prog;
}
#endif // __ANDROID__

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
    uint32_t dims[4]{};     // width, height, layerIndex, passMode
    uint32_t dispatch[4]{}; // blurKind, blurRadius, totalPoints, baseIndex
    float blurCfg[4]{};     // blurSigma, 0, 0, 0
};

struct GlesGeomCanvas {
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    GeometryUbo params{};
};

GlesGeomCanvas buildGlesGeomCanvas(uint32_t srcW, uint32_t srcH, const GeometryOptions& opt) noexcept {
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

    GlesGeomCanvas res;
    res.outWidth = static_cast<uint32_t>(right - left);
    res.outHeight = static_cast<uint32_t>(bottom - top);
    res.params.dims[0] = srcW;
    res.params.dims[1] = srcH;
    res.params.dims[2] = res.outWidth;
    res.params.dims[3] = res.outHeight;
    res.params.canvas[0] = left;
    res.params.canvas[1] = top;
    res.params.canvas[2] = cw;
    res.params.canvas[3] = ch;
    res.params.rotFlags[0] = rotW;
    res.params.rotFlags[1] = rotH;
    res.params.rotFlags[2] = opt.quarter_turns;
    res.params.rotFlags[3] = (opt.flip_horizontal ? 1 : 0) | (opt.flip_vertical ? 2 : 0);
    res.params.mode[0] = (opt.straighten_degrees == 0.0f &&
        opt.perspective_horizontal == 0.0f && opt.perspective_vertical == 0.0f) ? 1u : 0u;
    res.params.dfTrig[0] = static_cast<float>(cosine);
    res.params.dfTrig[1] = static_cast<float>(cosine - static_cast<double>(res.params.dfTrig[0]));
    res.params.dfTrig[2] = static_cast<float>(sine);
    res.params.dfTrig[3] = static_cast<float>(sine - static_cast<double>(res.params.dfTrig[2]));
    res.params.persp[0] = opt.perspective_horizontal;
    res.params.persp[1] = opt.perspective_vertical;
    return res;
}

template <typename T>
uint64_t fnvHashVal(uint64_t h, const T& val) noexcept {
    const auto* bytes = reinterpret_cast<const uint8_t*>(&val);
    for (size_t i = 0; i < sizeof(T); ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

constexpr GLuint kFilterGroupSize = 128;
const char* kGlesFilterPrefix = R"glsl(#version 310 es
precision highp float;
precision highp int;
#define V3 vec3
layout(local_size_x = 128) in;
layout(std430, binding = 0) readonly buffer SourceA { float sourceA[]; };
layout(std430, binding = 1) readonly buffer SourceB { float sourceB[]; };
layout(std430, binding = 2) writeonly buffer OutputA { float outputA[]; };
layout(std430, binding = 3) writeonly buffer OutputB { float outputB[]; };
layout(std140, binding = 0) uniform Parameters {
    uint width, height, step, level;
    uint channels, radius, stage, count;
    float sigma, strength, epsilon;
    uint direction;
    uint sourceRow, outputRow, baseIndex, firmThreshold;
    vec4 vignette, grain;
    vec4 roiRect;
    uvec4 roiFullSize;
};
float readA(uint i) { return sourceA[i]; }
float readB(uint i) { return sourceB[i]; }
void writeA(uint i, float value) { outputA[i] = value; }
void writeB(uint i, float value) { outputB[i] = value; }
)glsl";

struct ScopedSsboReadMap {
    GLuint buffer = 0;
    const void* ptr = nullptr;
    ScopedSsboReadMap(GLuint buf, size_t offsetBytes, size_t bytes) : buffer(buf) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        ptr = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(offsetBytes),
                               static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT);
        if (!ptr) {
            checkGL();
            throw std::runtime_error("GPU readback failed");
        }
    }
    ScopedSsboReadMap(GLuint buf, size_t bytes) : ScopedSsboReadMap(buf, 0u, bytes) {}
    void finish() {
        if (!ptr) return;
        ptr = nullptr;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        const GLboolean ok = glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        if (!ok) {
            checkGL();
            throw std::runtime_error("GPU buffer contents lost");
        }
        checkGL();
    }
    ~ScopedSsboReadMap() {
        if (ptr) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
            glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        }
    }
    ScopedSsboReadMap(const ScopedSsboReadMap&) = delete;
    ScopedSsboReadMap& operator=(const ScopedSsboReadMap&) = delete;
};
}

struct GlesPhotoRenderer::Impl {
    enum class CacheMode { None, PreviewResized, RawSource };
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLuint program = 0, spatialProgram = 0, filterProgram = 0, spotHealProgram = 0;
    GLuint analogUploadProgram = 0, analogReadbackProgram = 0;
    GLuint basicFieldProgram = 0, atmoProgram = 0, geometryProgram = 0, outputPostProgram = 0;
    GLuint chromaPrograms[kPhotoChromaStageCount]{};
    GLuint lmMasksProgram = 0, lmBlurProgram = 0;
#ifdef __ANDROID__
    GLuint surfaceStoreProgram = 0, surfaceStatsProgram = 0, surfaceBlitProgram = 0;
#endif
    GLuint buffers[7]{}; // 0:src/ping, 1:cache, 2:dst/pong, 3:auxField, 4:dcpInvalid, 5:spAux1, 6:spAux2
    GLuint filterBuffers[6]{}; // 0:dummy, 1:proxyA, 2:proxyTmp, 3:proxyCore, 4:proxyTail, 5:glowCombined
    GLuint workBuffers[10]{}; // 0:bfA, 1:bfB, 2:bfCache, 3:atmoAnal, 4:atmoTmp, 5:dehazeFld, 6:clarityFld, 7:atmoScrB, 8:postTmp, 9:u8Out
    GLuint lmBuffers[4]{}; // 0:desc, 1:work0, 2:work1, 3:aux
    GLuint chromaBuffers[8]{}; // 0:LabL, 1:LabAB, 2:OutAB, 3:TileNoise, 4:PatchWork, 5:BandA, 6:BandB, 7:BandC
    GLuint chromaCoarseBufs[4]{}; // 0:CoarseGuide, 1:CoarseSrc, 2:Corr4, 3:Corr16
    GLuint spotHealBuffers[2]{}; // 0:descWords, 1:auxPixels
    GLuint curveUbo = 0, dcpUbo = 0, colorScienceUbo = 0, spatialUbo = 0, filterUbo = 0, texture = 0;
    GLuint basicFieldUbo = 0, atmoUbo = 0, chromaUbo = 0, geometryUbo = 0, outputPostUbo = 0, lmUbo = 0;
#ifdef __ANDROID__
    GLuint surfaceFbo = 0, surfaceVao = 0, surfaceStagingTex = 0;
    uint32_t surfaceStagingW = 0, surfaceStagingH = 0;
    GLuint statsHistBuf = 0, statsClipBuf = 0;
    size_t statsClipCapacity = 0;
#endif
    size_t capacities[7]{}, filterCapacities[6]{}, workCapacities[10]{}, lmCapacities[4]{}, chromaCapacities[8]{}, chromaCoarseCapacities[4]{}, spotHealCapacities[2]{};
    uint64_t lmDescHash = 0;
    bool lmDescNeedsSample = false;
    size_t blockLimit = 0, dispatchLimit = 0;
    size_t activeResidentLimit = kCacheBytes;
    size_t activeBandLimit = kPhotoTileBytes;
    size_t activeMaxBufferLimit = kCacheBytes;
    uint32_t filterDispatchLimit = 0;
    GLint textureLimit = 0, maxTexture2D = 0, maxSharedMem = 0, maxSsboBlocks = 0;
#ifdef __ANDROID__
    GLint tex2DLimit = 0;
    GlesHwBufferExt hwExt{};
#endif
    CacheMode cachedMode = CacheMode::None;
    uint64_t cachedRevision = 0;
    uint32_t cachedWidth = 0, cachedHeight = 0;
    uint64_t basicFieldCacheKey = 0;
    uint32_t basicFieldCacheW = 0, basicFieldCacheH = 0;
    uint64_t dehazeCacheKey = 0;
    uint32_t dehazeCacheAw = 0, dehazeCacheAh = 0;
    float dehazeCacheMinTrans = 0.2f;
    uint64_t clarityCacheKey = 0;
    uint32_t clarityCacheAw = 0, clarityCacheAh = 0;
    uint64_t spotHealCacheKey = 0;
    uint64_t sourceUploads = 0, readbacks = 0;
    bool lastResident = false;
    gles_detail::GlesProgramCacheStats programCacheStats{};
    std::shared_ptr<LUT3D> cachedLut;

    ~Impl() {
        if (context != EGL_NO_CONTEXT) {
            {
                Binding binding(display, surface, context);
                if (binding.bound) {
                    // 只释放引擎里绑在本会话上下文上的对象；进程级 trim 会清掉其他会话的缓存。
                    analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_GLES, context);
                    glDeleteBuffers(7, buffers);
                    if (filterBuffers[0]) glDeleteBuffers(6, filterBuffers);
                    if (workBuffers[0]) glDeleteBuffers(10, workBuffers);
                    if (lmBuffers[0]) glDeleteBuffers(4, lmBuffers);
                    if (chromaBuffers[0]) glDeleteBuffers(8, chromaBuffers);
                    if (chromaCoarseBufs[0]) glDeleteBuffers(4, chromaCoarseBufs);
                    if (spotHealBuffers[0]) glDeleteBuffers(2, spotHealBuffers);
                    if (filterUbo) glDeleteBuffers(1, &filterUbo);
                    if (basicFieldUbo) glDeleteBuffers(1, &basicFieldUbo);
                    if (atmoUbo) glDeleteBuffers(1, &atmoUbo);
                    if (chromaUbo) glDeleteBuffers(1, &chromaUbo);
                    if (geometryUbo) glDeleteBuffers(1, &geometryUbo);
                    if (outputPostUbo) glDeleteBuffers(1, &outputPostUbo);
                    if (lmUbo) glDeleteBuffers(1, &lmUbo);
                    if (filterProgram) glDeleteProgram(filterProgram);
                    if (spotHealProgram) glDeleteProgram(spotHealProgram);
                    if (basicFieldProgram) glDeleteProgram(basicFieldProgram);
                    if (atmoProgram) glDeleteProgram(atmoProgram);
                    for (GLuint chromaProgram : chromaPrograms) {
                        if (chromaProgram) glDeleteProgram(chromaProgram);
                    }
                    if (geometryProgram) glDeleteProgram(geometryProgram);
                    if (outputPostProgram) glDeleteProgram(outputPostProgram);
                    if (lmMasksProgram) glDeleteProgram(lmMasksProgram);
                    if (lmBlurProgram) glDeleteProgram(lmBlurProgram);
#ifdef __ANDROID__
                    if (surfaceStoreProgram) glDeleteProgram(surfaceStoreProgram);
                    if (surfaceStatsProgram) glDeleteProgram(surfaceStatsProgram);
                    if (surfaceBlitProgram) glDeleteProgram(surfaceBlitProgram);
                    if (surfaceStagingTex) glDeleteTextures(1, &surfaceStagingTex);
                    if (surfaceFbo) glDeleteFramebuffers(1, &surfaceFbo);
                    if (surfaceVao) glDeleteVertexArrays(1, &surfaceVao);
                    if (statsHistBuf) glDeleteBuffers(1, &statsHistBuf);
                    if (statsClipBuf) glDeleteBuffers(1, &statsClipBuf);
#endif
                    if (curveUbo) glDeleteBuffers(1, &curveUbo);
                    if (dcpUbo) glDeleteBuffers(1, &dcpUbo);
                    if (colorScienceUbo) glDeleteBuffers(1, &colorScienceUbo);
                    if (spatialUbo) glDeleteBuffers(1, &spatialUbo);
                    if (texture) glDeleteTextures(1, &texture);
                    if (program) glDeleteProgram(program);
                    if (spatialProgram) glDeleteProgram(spatialProgram);
                    if (analogUploadProgram) glDeleteProgram(analogUploadProgram);
                    if (analogReadbackProgram) glDeleteProgram(analogReadbackProgram);
                }
            }
            eglDestroyContext(display, context);
        }
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
    }

    void initialize() {
        display = sharedDisplay();
        if (display == EGL_NO_DISPLAY) throw GpuUnavailableError("EGL display unavailable");
        const EGLint configAttributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
        EGLConfig config{}; EGLint count = 0;
        if (!eglChooseConfig(display, configAttributes, &config, 1, &count) || count == 0)
            throw GpuUnavailableError("EGL compute config unavailable");
        const EGLint surfaceAttributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
        const EGLint contextAttributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        const auto previousApi = eglQueryAPI();
        if (eglBindAPI(EGL_OPENGL_ES_API)) {
            context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
        }
        if (previousApi != EGL_NONE) eglBindAPI(previousApi);
        if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) throw std::runtime_error("EGL context creation failed");
        Binding binding(display, surface, context);
        if (!binding.bound) throw std::runtime_error("EGL binding failed");
        GLint major = 0, minor = 0, invocations = 0, groupSize = 0, groups = 0;
        GLint64 block = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (major < 3 || (major == 3 && minor < 1)) throw GpuUnavailableError("OpenGL ES 3.1 required");
        glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 0, &groupSize);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &groups);
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &block);
        glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &textureLimit);
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexture2D);
#ifdef __ANDROID__
        tex2DLimit = maxTexture2D;
#endif
        glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &maxSharedMem);
        glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &maxSsboBlocks);
        if (invocations < int(kWorkgroup) || groupSize < int(kWorkgroup) || groups < 1 || block <= 0 || maxSsboBlocks < 4)
            throw GpuUnavailableError("Insufficient compute limits");
#ifdef __ANDROID__
        hwExt = probeGlesHwBufferExt(display);
#endif
        blockLimit = static_cast<size_t>(block);
        dispatchLimit = std::min<size_t>(static_cast<size_t>(groups) * kWorkgroup, UINT32_MAX);
        filterDispatchLimit = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(groups) * kFilterGroupSize, UINT32_MAX));
        program = makeProgram("photo_compute", kPhotoComputeShader, &programCacheStats);
        spatialProgram = makeProgram("photo_spatial", kPhotoSpatialShader, &programCacheStats);
        glGenBuffers(7, buffers);
        glGenBuffers(1, &curveUbo);
        glBindBuffer(GL_UNIFORM_BUFFER, curveUbo);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(CurveUbo), nullptr, GL_DYNAMIC_DRAW);
        glGenBuffers(1, &colorScienceUbo);
        glBindBuffer(GL_UNIFORM_BUFFER, colorScienceUbo);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(ColorScienceGpuParams), nullptr, GL_DYNAMIC_DRAW);
        glGenBuffers(1, &dcpUbo);
        glBindBuffer(GL_UNIFORM_BUFFER, dcpUbo);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(DcpGpuUniforms), nullptr, GL_DYNAMIC_DRAW);
        glGenBuffers(1, &spatialUbo);
        glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(SpatialGpuParams), nullptr, GL_DYNAMIC_DRAW);
        checkGL();
        __android_log_print(ANDROID_LOG_INFO, "RawLabGPU", "%s; %s; SSBO=%lld; groups=%d; texture3D=%d",
            glGetString(GL_RENDERER), glGetString(GL_VERSION), static_cast<long long>(block), groups, textureLimit);
    }

    GLint uniform(const char* name) const { return glGetUniformLocation(program, name); }
    void sizeUniform(const char* name, uint32_t width, uint32_t height) {
        glUniform2ui(uniform(name), width, height);
    }
    void matrixUniform(const char* name, const ColorConverter::Matrix3x3& matrix) {
        float values[9];
        for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) values[col * 3 + row] = matrix[row][col];
        glUniformMatrix3fv(uniform(name), 1, GL_FALSE, values);
    }
    void allocate(int index, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("SSBO size exceeds device limit");
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[index]);
        if (capacities[index] != bytes) {
            capacities[index] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL(); capacities[index] = bytes;
        }
    }
    void upload(const RGB* data, size_t bytes) {
        checkProcessingCancellation();
        allocate(0, bytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data);
        checkGL();
    }
    void setAuxAndDcp(const RenderParams& params, bool useDcp) {
        checkProcessingCancellation();
        std::vector<float> packed;
        if (params.basicV3 && params.basicTone.active() && params.basicToneField && !params.basicToneField->empty()) {
            const auto& f = *params.basicToneField;
            const size_t n = f.slope.size();
            packed.resize(n * 2u);
            for (size_t i = 0; i < n; ++i) {
                packed[i * 2u] = f.slope[i];
                packed[i * 2u + 1u] = f.intercept[i];
            }
        } else {
            packed = {0.0f, 0.0f};
        }
        DcpGpuUniforms dcpUniforms{};
        if (useDcp && params.dcp) {
            std::vector<float> dcpData;
            if (!packDcpLookGpuData(*params.dcp, dcpUniforms, dcpData)) {
                throw std::runtime_error("Invalid DCP look data");
            }
            dcpUniforms.offsets[2] = static_cast<uint32_t>(packed.size());
            packed.insert(packed.end(), dcpData.begin(), dcpData.end());
        }
        const size_t bytes = packed.size() * sizeof(float);
        allocate(3, bytes);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), packed.data());
        glBindBuffer(GL_UNIFORM_BUFFER, dcpUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(DcpGpuUniforms), &dcpUniforms);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);

        const uint32_t zero = 0u;
        allocate(4, sizeof(uint32_t));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &zero);
        checkGL();
    }
    bool hasDcpInvalid() {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[4]);
        auto mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), GL_MAP_READ_BIT);
        if (!mapped) {
            checkGL();
            throw std::runtime_error("GPU DCP status readback failed");
        }
        uint32_t flag = 0u;
        std::memcpy(&flag, mapped, sizeof(uint32_t));
        if (!glUnmapBuffer(GL_SHADER_STORAGE_BUFFER)) {
            checkGL();
            throw std::runtime_error("GPU DCP status buffer lost");
        }
        checkGL();
        return flag != 0u;
    }
    void uploadField(const std::vector<float>* data) {
        if (data && !data->empty()) {
            const size_t bytes = data->size() * sizeof(float);
            allocate(3, bytes);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data->data());
        } else {
            const float dummy[1]{0.0f};
            allocate(3, sizeof(dummy));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(dummy), dummy);
        }
        checkGL();
    }
    void ensureDummyAux() {
        if (capacities[5] == 0) {
            const float dummy[3]{0.0f, 0.0f, 0.0f};
            allocate(5, sizeof(dummy));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(dummy), dummy);
            checkGL();
        }
    }
    void dispatchSpatial(const SpatialGpuParams& sp, int srcIndex, int dstIndex, int auxIndex) {
        checkProcessingCancellation();
        const size_t count = static_cast<size_t>(sp.width) * static_cast<size_t>(sp.rows);
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
        glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(SpatialGpuParams), &sp);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, spatialUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIndex]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIndex]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[auxIndex]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[3]);
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void dispatch(int source, int destination, size_t count, uint32_t inputRow, uint32_t outputRow, uint32_t offset, int stage, int evalPhase = 0) {
        checkProcessingCancellation();
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[source]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[destination]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[3]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[4]);
        glUniform1ui(uniform("sourceStartRow"), inputRow);
        glUniform1ui(uniform("destinationStartRow"), outputRow);
        glUniform1ui(uniform("pixelCount"), static_cast<GLuint>(count));
        glUniform1ui(uniform("outputOffset"), offset);
        glUniform1i(uniform("stage"), stage);
        glUniform1i(uniform("evalPhase"), evalPhase);
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void readBufferRange(int index, size_t offsetPixels, RGB* destination, size_t count) {
        if (count == 0u) return;
        checkProcessingCancellation();
        const size_t bytes = count * sizeof(RGB);
        ScopedSsboReadMap map(buffers[index], offsetPixels * sizeof(RGB), bytes);
        std::memcpy(destination, map.ptr, bytes);
        map.finish();
        ++readbacks;
        checkProcessingCancellation();
    }
    void readBuffer(int index, RGB* destination, size_t bytes) {
        checkProcessingCancellation();
        ScopedSsboReadMap map(buffers[index], bytes);
        std::memcpy(destination, map.ptr, bytes);
        map.finish();
        ++readbacks;
        checkProcessingCancellation();
    }
    void shrinkSsbo(GLuint buf, size_t& cap) noexcept {
        if (buf && cap > 0u) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
            glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
            cap = 0u;
        }
    }
    void read(RGB* destination, size_t bytes) {
        readBuffer(2, destination, bytes);
    }
    void ensureFilterProgram() {
        if (filterProgram) return;
        const std::string source = std::string(kGlesFilterPrefix) + kFilmOpticsSharedShaderBody + filterShaderBody() +
            "\nvoid main() { filterPixel(baseIndex + gl_GlobalInvocationID.x); }\n";
        const GLuint compiled = makeProgram("photo_filter", source, &programCacheStats);
        try {
            if (!filterUbo) {
                glGenBuffers(1, &filterUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, filterUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(FilterParams), nullptr, GL_DYNAMIC_DRAW);
            }
            if (!filterBuffers[0]) {
                glGenBuffers(6, filterBuffers);
            }
            const float dummy = 0.0f;
            allocateFilter(0, sizeof(dummy));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(dummy), &dummy);
            checkGL();
            filterProgram = compiled;
        } catch (...) {
            glDeleteProgram(compiled);
            throw;
        }
    }
    void allocateFilter(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES filter SSBO exceeds device limit");
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, filterBuffers[idx]);
        if (filterCapacities[idx] != bytes) {
            filterCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            filterCapacities[idx] = bytes;
        }
    }
    void dispatchFilter(FilterParams params, GLuint srcA, GLuint srcB, GLuint outA, GLuint outB = 0) {
        glUseProgram(filterProgram);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, srcA);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, srcB ? srcB : filterBuffers[0]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, outA);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, outB ? outB : filterBuffers[0]);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, filterUbo);
        for (uint32_t offset = 0; offset < params.count;) {
            checkProcessingCancellation();
            const uint32_t chunk = std::min(filterDispatchLimit, params.count - offset);
            params.baseIndex = offset;
            glBindBuffer(GL_UNIFORM_BUFFER, filterUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(params), &params);
            glDispatchCompute((chunk + kFilterGroupSize - 1u) / kFilterGroupSize, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            offset += chunk;
        }
        for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
    }
    void runPhotoResident(int srcIdx, int dstIdx, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh,
                          int stage, int evalPhase) {
        glUseProgram(program);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, curveUbo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 2, colorScienceUbo);
        const size_t dstCount = static_cast<size_t>(dw) * dh;
        allocate(dstIdx, dstCount * sizeof(RGB));
        sizeUniform("sourceSize", sw, sh);
        sizeUniform("destinationSize", dw, dh);
        dispatch(srcIdx, dstIdx, dstCount, 0u, 0u, 0u, stage, evalPhase);
    }
    void runSpatialResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, SpatialGpuParams sp,
                            const std::vector<float>* fieldData) {
        glUseProgram(spatialProgram);
        uploadField(fieldData);
        ensureDummyAux();
        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        dispatchSpatial(sp, srcIdx, dstIdx, 5);
    }
    void runTextureResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, float sigma, float strength) {
        glUseProgram(spatialProgram);
        uploadField(nullptr);
        const size_t bytes = static_cast<size_t>(w) * h * sizeof(RGB);
        allocate(5, bytes);
        allocate(dstIdx, bytes);
        SpatialGpuParams sp{};
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        sp.strength = strength;
        fillSpatialGaussianWeights(sigma, 12, sp);
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
        dispatchSpatial(sp, srcIdx, 5, srcIdx);
        sp.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
        dispatchSpatial(sp, srcIdx, dstIdx, 5);
    }
    void runSharpenV2Resident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, float amount,
                              const SharpenV2Options& opts, bool unbounded = false) {
        glUseProgram(spatialProgram);
        uploadField(nullptr);
        const size_t bytes = static_cast<size_t>(w) * h * sizeof(RGB);
        allocate(5, bytes);
        allocate(6, bytes);
        allocate(dstIdx, bytes);
        const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
        SpatialGpuParams sp{};
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        fillSpatialSharpenV2Params(amount, opts, sp, unbounded);
        fillSpatialGaussianWeights(radius, 9, sp);
        const uint32_t rMask = opts.masking > 0.0f
            ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
            : 0u;
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
        dispatchSpatial(sp, srcIdx, 5, srcIdx);
        sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
        dispatchSpatial(sp, 5, 6, 5);
        int auxSlot = 6;
        auto spApply = sp;
        if (rMask > 0u) {
            auto spMask = sp;
            fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
            spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
            dispatchSpatial(spMask, 6, 5, 6);
            auxSlot = 5;
            spApply = spMask;
        }
        spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
        dispatchSpatial(spApply, srcIdx, dstIdx, auxSlot);
    }
    void ensureLocalMaskPrograms() {
        if (!lmMasksProgram) {
            lmMasksProgram = makeProgram("photo_local_masks", kPhotoLocalMasksShader, &programCacheStats);
        }
        if (!lmBlurProgram) {
            lmBlurProgram = makeProgram("photo_local_blur", kPhotoLocalBlurShader, &programCacheStats);
        }
        if (!lmUbo) {
            glGenBuffers(1, &lmUbo);
            glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
            glBufferData(GL_UNIFORM_BUFFER, sizeof(GlesLocalMaskUbo), nullptr, GL_DYNAMIC_DRAW);
        }
        if (!lmBuffers[0]) {
            glGenBuffers(4, lmBuffers);
        }
        checkGL();
    }
    void allocateLmBuffer(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) {
            throw GpuCapabilityLimitError("GLES local mask SSBO exceeds device limit");
        }
        ensureLocalMaskPrograms();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[idx]);
        if (lmCapacities[idx] != bytes) {
            lmCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            lmCapacities[idx] = bytes;
        }
    }
    void dispatchLocalMask(GLuint prog, GlesLocalMaskUbo ubo, GLuint srcBuf, GLuint dstBuf,
                           GLuint descBuf, GLuint auxBuf, size_t totalCount) {
        if (totalCount == 0u) return;
        glUseProgram(prog);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, srcBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, dstBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, descBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, auxBuf);
        const size_t kChunk = dispatchLimit * static_cast<size_t>(kWorkgroup);
        for (size_t off = 0u; off < totalCount; off += kChunk) {
            checkProcessingCancellation();
            const size_t chunk = std::min(kChunk, totalCount - off);
            ubo.dispatch[3] = static_cast<uint32_t>(off);
            glBindBuffer(GL_UNIFORM_BUFFER, lmUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GlesLocalMaskUbo), &ubo);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, lmUbo);
            glDispatchCompute(static_cast<GLuint>((chunk + kWorkgroup - 1u) / kWorkgroup), 1u, 1u);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        }
        checkGL();
    }
    template <typename NextSlotFn>
    void executeLocalMaskLayer(uint32_t li, const LocalMaskGpuLayerDispatchMeta& meta,
                               uint32_t w, uint32_t h, uint32_t totalPoints,
                               int& curIdx, NextSlotFn&& nextSlotFn) {
        const size_t totalPixels = static_cast<size_t>(w) * h;
        const size_t workBytes = totalPixels * sizeof(RGB);
        GlesLocalMaskUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = li;
        ubo.dispatch[2] = totalPoints;
        if (!meta.hasSpatialOps) {
            const int dstIdx = nextSlotFn();
            allocate(dstIdx, workBytes);
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::NonSpatial);
            dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], buffers[curIdx], totalPixels);
            curIdx = dstIdx;
            return;
        }
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::PrepSrgb);
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], lmBuffers[1], lmBuffers[0], buffers[curIdx], totalPixels);
        GLuint curW = lmBuffers[1];
        GLuint altW = lmBuffers[2];
        if (meta.hasDehaze) {
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
            ubo.dispatch[0] = static_cast<uint32_t>(LocalMaskGpuBlurKind::DehazeMin);
            ubo.dispatch[1] = meta.dehazeRadius;
            ubo.blurCfg[0] = 1.0f;
            dispatchLocalMask(lmBlurProgram, ubo, curW, lmBuffers[3], lmBuffers[0], curW, totalPixels);
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
            dispatchLocalMask(lmBlurProgram, ubo, curW, altW, lmBuffers[0], lmBuffers[3], totalPixels);
            std::swap(curW, altW);
        }
        if (meta.hasDenoise) {
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::Denoise5x5);
            dispatchLocalMask(lmMasksProgram, ubo, curW, altW, lmBuffers[0], curW, totalPixels);
            std::swap(curW, altW);
        }
        auto runGauss = [&](LocalMaskGpuBlurKind kind, uint32_t rad, float sigma) {
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurH);
            ubo.dispatch[0] = static_cast<uint32_t>(kind);
            ubo.dispatch[1] = rad;
            ubo.blurCfg[0] = sigma;
            dispatchLocalMask(lmBlurProgram, ubo, curW, lmBuffers[3], lmBuffers[0], curW, totalPixels);
            ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::BlurVApply);
            dispatchLocalMask(lmBlurProgram, ubo, curW, altW, lmBuffers[0], lmBuffers[3], totalPixels);
            std::swap(curW, altW);
        };
        if (meta.hasClarity) runGauss(LocalMaskGpuBlurKind::ClarityGaussian, meta.clarityRadius, meta.claritySigma);
        if (meta.hasTexture) runGauss(LocalMaskGpuBlurKind::TextureGaussian, meta.textureRadius, meta.textureSigma);
        if (meta.hasSharpening) runGauss(LocalMaskGpuBlurKind::SharpenGaussian, meta.sharpenRadius, meta.sharpenSigma);

        const int dstIdx = nextSlotFn();
        allocate(dstIdx, workBytes);
        ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SpatialBlend);
        dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], buffers[dstIdx], lmBuffers[0], curW, totalPixels);
        curIdx = dstIdx;
    }
    template <typename NextSlotFn>
    void runLocalMasksResident(int& curIdx, NextSlotFn&& nextSlotFn, uint32_t w, uint32_t h,
                               const RenderParams& params) {
        ensureLocalMaskPrograms();
        float lmRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, lmRoiRect);
        LocalMaskGpuPackResult pack;
        if (!packLocalMasksGpuDescriptor(
                params.localMasks, params.precomputedLocalMaskAnchors,
                static_cast<int>(w), static_cast<int>(h), lmRoiRect, pack,
                usesSceneGamutCompression(params.processingVersion))) {
            throw GpuCapabilityLimitError("Local masks descriptor packing failed for GLES");
        }
        const size_t totalPixels = static_cast<size_t>(w) * h;
        const size_t workBytes = totalPixels * sizeof(RGB);
        if (workBytes > activeResidentLimit) {
            throw GpuCapabilityLimitError("Local masks workspace exceeds GLES resident budget");
        }
        const size_t descBytes = pack.words.size() * sizeof(uint32_t);
        const bool needAnchorSample = pack.anyAutoMask && (params.precomputedLocalMaskAnchors == nullptr);
        const bool reuseDesc = !needAnchorSample && !lmDescNeedsSample &&
            lmDescHash == pack.descriptorHash && lmCapacities[0] >= descBytes;
        allocateLmBuffer(0, descBytes);
        if (!reuseDesc) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), pack.words.data());
            checkGL();
            lmDescHash = pack.descriptorHash;
            lmDescNeedsSample = needAnchorSample;
        }
        if (needAnchorSample && pack.totalPoints > 0u) {
            allocateLmBuffer(3, sizeof(float) * 4u);
            GlesLocalMaskUbo ubo{};
            ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[3] = static_cast<uint32_t>(LocalMaskGpuPassMode::SampleAnchors);
            ubo.dispatch[2] = pack.totalPoints;
            dispatchLocalMask(lmMasksProgram, ubo, buffers[curIdx], lmBuffers[3], lmBuffers[0], buffers[curIdx], pack.totalPoints);
        }
        if (pack.anySpatialOps) {
            allocateLmBuffer(1, workBytes);
            allocateLmBuffer(2, workBytes);
            allocateLmBuffer(3, workBytes);
        }
        for (uint32_t li = 0u; li < static_cast<uint32_t>(pack.layers.size()); ++li) {
            executeLocalMaskLayer(li, pack.layers[li], w, h, pack.totalPoints, curIdx, nextSlotFn);
        }
    }
    // #933 G4（GLES T2 分带局部蒙版）：复用既有着色器与 prelook_bands 编排，退出作用域释放带 SSBO。
    void runLocalMasksBanded(ImageData& host, const RenderParams& params) {
        ensureLocalMaskPrograms();
        struct BandGuard {
            Impl& impl;
            ~BandGuard() noexcept {
                impl.shrinkSsbo(impl.buffers[0], impl.capacities[0]);
                impl.shrinkSsbo(impl.buffers[2], impl.capacities[2]);
                for (int idx = 0; idx < 4; ++idx) impl.shrinkSsbo(impl.lmBuffers[idx], impl.lmCapacities[idx]);
                impl.lmDescHash = 0u;
                impl.lmDescNeedsSample = false;
                while (glGetError() != GL_NO_ERROR) {}
            }
        } guard{*this};
        prelook_bands::BandLimits limits{
            std::min(activeBandLimit, blockLimit), std::min(activeMaxBufferLimit, blockLimit), dispatchLimit, "GLES"};
        prelook_bands::runLocalMasksBanded(host, params, limits, [&](const prelook_bands::LocalMaskBandJob& job) {
            const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
            const size_t bandBytes = bandPixels * sizeof(RGB);
            upload(job.source, bandBytes);
            allocate(2, bandBytes);
            if (job.spatial) {
                allocateLmBuffer(1, bandBytes);
                allocateLmBuffer(2, bandBytes);
                allocateLmBuffer(3, bandBytes);
            } else {
                for (int idx = 1; idx < 4; ++idx) shrinkSsbo(lmBuffers[idx], lmCapacities[idx]);
            }
            const size_t descBytes = job.pack->words.size() * sizeof(uint32_t);
            allocateLmBuffer(0, descBytes);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[0]);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes), job.pack->words.data());
            checkGL();
            lmDescHash = 0u;
            lmDescNeedsSample = false;
            int curIdx = 0;
            auto nextSlot = [&]() { return curIdx == 0 ? 2 : 0; };
            for (uint32_t gi = job.layerBegin; gi < job.layerEnd; ++gi) {
                executeLocalMaskLayer(gi, job.pack->layers[gi], job.width, job.bandRows,
                                      job.pack->totalPoints, curIdx, nextSlot);
            }
            readBufferRange(curIdx, static_cast<size_t>(job.outRowOffset) * job.width,
                            job.out, static_cast<size_t>(job.outRows) * job.width);
        });
    }
    void runDetailResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, uint32_t direction, float amount,
                           bool unbounded = false) {
        ensureFilterProgram();
        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        FilterParams fp{};
        fp.width = w; fp.height = h;
        fp.stage = static_cast<uint32_t>(FilterStage::Detail);
        fp.direction = direction;
        fp.strength = direction == 0u ? std::clamp(amount, 0.f, 1.f) : std::clamp(amount, 0.f, 2.f);
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        fp.roiFullSize[2] = unbounded ? 1u : 0u;
        dispatchFilter(fp, buffers[srcIdx], 0u, buffers[dstIdx]);
    }
    void runPhotoEffectsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h,
                                 const PhotoEffectsOptions& settings, const SubRectMap& roiMap = {},
                                 bool unbounded = false) {
        ensureFilterProgram();
        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        FilterParams fp{};
        fp.width = w; fp.height = h;
        fp.stage = static_cast<uint32_t>(FilterStage::PhotoEffects);
        fp.direction = static_cast<uint32_t>(settings.grainToneCurve);
        fp.firmThreshold = static_cast<uint32_t>(settings.grainFormatPreset);
        fp.vignette[0] = settings.vignetteAmount; fp.vignette[1] = settings.vignetteMidpoint;
        fp.vignette[2] = settings.vignetteRoundness; fp.vignette[3] = settings.vignetteFeather;
        fp.grain[0] = settings.vignetteHighlights; fp.grain[1] = settings.grainAmount;
        fp.grain[2] = settings.grainSize; fp.grain[3] = settings.grainRoughness;
        fillRoiNormalizedRect(roiMap, fp.roiRect);
        if (roiMap.active()) {
            fp.roiFullSize[0] = static_cast<uint32_t>(roiMap.fullWidth);
            fp.roiFullSize[1] = static_cast<uint32_t>(roiMap.fullHeight);
        }
        fp.roiFullSize[2] = unbounded ? 1u : 0u;
        fp.sourceRow = 0u; fp.outputRow = 0u;
        fp.count = w * h;
        dispatchFilter(fp, buffers[srcIdx], 0u, buffers[dstIdx]);
    }
    bool runFilmOpticsResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, const FilmOpticsOptions& options,
                               const FilmOpticsField* precomputedField = nullptr,
                               const SubRectMap& roiMap = {}, bool unbounded = false) {
        ensureFilterProgram();
        const bool usePrecomputed = precomputedField && !precomputedField->empty();
        const bool hasHal = options.halationAmount > 0.0f &&
            (!usePrecomputed || (precomputedField->halWidth > 0 && precomputedField->halHeight > 0 &&
                                 !precomputedField->halGlow.empty()));
        const bool hasBloom = options.bloomAmount > 0.0f &&
            (!usePrecomputed || (precomputedField->bloomWidth > 0 && precomputedField->bloomHeight > 0 &&
                                 !precomputedField->bloomGlow.empty()));
        if (!hasHal && !hasBloom) {
            return false;
        }
        auto buildProxy = [&](bool isBloom, float thresh, float radiusParam,
                              uint32_t& outW, uint32_t& outH, size_t& outFloats) {
            const auto geom = computeFilmOpticsProxyGeometry(
                static_cast<int>(w), static_cast<int>(h), radiusParam, isBloom, 1024);
            outW = static_cast<uint32_t>(geom.proxyWidth);
            outH = static_cast<uint32_t>(geom.proxyHeight);
            const uint32_t ch = isBloom ? 3u : 1u;
            const size_t totalPixels = static_cast<size_t>(outW) * outH;
            outFloats = totalPixels * ch;
            const size_t bytes = outFloats * sizeof(float);
            allocateFilter(1, bytes);
            allocateFilter(2, bytes);
            allocateFilter(3, bytes);
            allocateFilter(4, bytes);

            FilterParams ds{};
            ds.width = w; ds.height = h;
            ds.step = outW; ds.level = outH;
            ds.channels = isBloom ? 1u : 0u;
            ds.radius = h;
            ds.sourceRow = 0u; ds.outputRow = 0u;
            ds.count = static_cast<uint32_t>(totalPixels);
            ds.epsilon = thresh;
            ds.stage = static_cast<uint32_t>(FilterStage::FilmOpticsDownsample);
            dispatchFilter(ds, buffers[srcIdx], 0u, filterBuffers[1]);

            FilterParams blur{};
            blur.width = outW; blur.height = outH;
            blur.channels = ch;
            blur.count = static_cast<uint32_t>(totalPixels);
            blur.radius = static_cast<uint32_t>(geom.coreRadiusPx);
            blur.sigma = geom.coreSigma;
            blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
            dispatchFilter(blur, filterBuffers[1], 0u, filterBuffers[2]);
            blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
            dispatchFilter(blur, filterBuffers[2], 0u, filterBuffers[3]);

            blur.radius = static_cast<uint32_t>(geom.tailRadiusPx);
            blur.sigma = geom.tailSigma;
            blur.direction = 1u;
            blur.strength = 0.40f;
            blur.epsilon = 0.60f;
            blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurH);
            dispatchFilter(blur, filterBuffers[3], 0u, filterBuffers[2]);
            blur.stage = static_cast<uint32_t>(FilterStage::FilmOpticsBlurV);
            dispatchFilter(blur, filterBuffers[2], filterBuffers[3], filterBuffers[4]);
        };

        uint32_t halW = 0, halH = 0, bloomW = 0, bloomH = 0;
        size_t halFloats = 0, bloomFloats = 0;
        GLuint glowBuf = filterBuffers[4];
        uint32_t bloomOffsetFloats = 0u;
        if (usePrecomputed) {
            std::vector<float> packedGlow;
            const size_t hCount = hasHal ? precomputedField->halGlow.size() : 0u;
            const size_t bCount = hasBloom ? precomputedField->bloomGlow.size() : 0u;
            packedGlow.reserve(hCount + bCount);
            if (hasHal) {
                halW = static_cast<uint32_t>(precomputedField->halWidth);
                halH = static_cast<uint32_t>(precomputedField->halHeight);
                packedGlow.insert(packedGlow.end(), precomputedField->halGlow.begin(), precomputedField->halGlow.end());
            }
            bloomOffsetFloats = static_cast<uint32_t>(packedGlow.size());
            if (hasBloom) {
                bloomW = static_cast<uint32_t>(precomputedField->bloomWidth);
                bloomH = static_cast<uint32_t>(precomputedField->bloomHeight);
                packedGlow.insert(packedGlow.end(), precomputedField->bloomGlow.begin(), precomputedField->bloomGlow.end());
            }
            if (packedGlow.empty()) {
                return false;
            }
            const size_t glowBytes = packedGlow.size() * sizeof(float);
            allocateFilter(5, glowBytes);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(glowBytes), packedGlow.data());
            checkGL();
            glowBuf = filterBuffers[5];
        } else if (hasHal && hasBloom) {
            const auto bloomGeomPre = computeFilmOpticsProxyGeometry(
                static_cast<int>(w), static_cast<int>(h), options.bloomRadius, true, 1024);
            const size_t expectedBloomFloats =
                static_cast<size_t>(bloomGeomPre.proxyWidth) * static_cast<size_t>(bloomGeomPre.proxyHeight) * 3u;
            buildProxy(false, filmOpticsThresholdNorm(options.halationThreshold), options.halationRadius,
                       halW, halH, halFloats);
            allocateFilter(5, (halFloats + expectedBloomFloats) * sizeof(float));
            glBindBuffer(GL_COPY_READ_BUFFER, filterBuffers[4]);
            glBindBuffer(GL_COPY_WRITE_BUFFER, filterBuffers[5]);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0,
                                static_cast<GLsizeiptr>(halFloats * sizeof(float)));
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            buildProxy(true, filmOpticsThresholdNorm(options.bloomThreshold), options.bloomRadius,
                       bloomW, bloomH, bloomFloats);
            glBindBuffer(GL_COPY_READ_BUFFER, filterBuffers[4]);
            glBindBuffer(GL_COPY_WRITE_BUFFER, filterBuffers[5]);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0,
                                static_cast<GLintptr>(halFloats * sizeof(float)),
                                static_cast<GLsizeiptr>(bloomFloats * sizeof(float)));
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
            glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            glowBuf = filterBuffers[5];
            bloomOffsetFloats = static_cast<uint32_t>(halFloats);
        } else if (hasHal) {
            buildProxy(false, filmOpticsThresholdNorm(options.halationThreshold), options.halationRadius,
                       halW, halH, halFloats);
        } else {
            buildProxy(true, filmOpticsThresholdNorm(options.bloomThreshold), options.bloomRadius,
                       bloomW, bloomH, bloomFloats);
        }

        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        FilterParams comp{};
        comp.width = w; comp.height = h;
        comp.step = halW; comp.level = halH;
        comp.channels = bloomOffsetFloats;
        comp.direction = bloomW; comp.firmThreshold = bloomH;
        comp.strength = filmOpticsAmountNorm(options.halationAmount);
        comp.epsilon = filmOpticsHueNorm(options.halationHue);
        comp.vignette[0] = filmOpticsAmountNorm(options.bloomAmount);
        comp.vignette[1] = hasHal ? 1.0f : 0.0f;
        comp.vignette[2] = hasBloom ? 1.0f : 0.0f;
        fillRoiNormalizedRect(roiMap, comp.roiRect);
        comp.roiFullSize[2] = unbounded ? 1u : 0u;
        comp.sourceRow = 0u; comp.outputRow = 0u;
        comp.count = w * h;
        comp.stage = static_cast<uint32_t>(FilterStage::FilmOpticsComposite);
        dispatchFilter(comp, buffers[srcIdx], glowBuf, buffers[dstIdx]);
        return true;
    }
    void releaseSourceCache() {
        cachedMode = CacheMode::None;
        cachedRevision = 0;
        cachedWidth = 0;
        cachedHeight = 0;
        basicFieldCacheKey = 0;
        basicFieldCacheW = 0;
        basicFieldCacheH = 0;
        dehazeCacheKey = 0;
        clarityCacheKey = 0;
        if (context != EGL_NO_CONTEXT && buffers[1] && capacities[1] > 0) {
            Binding binding(display, surface, context);
            if (binding.bound) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
                glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                capacities[1] = 0;
                while (glGetError() != GL_NO_ERROR) {}
            }
        }
    }
    void releaseWorkspace() {
        basicFieldCacheKey = 0;
        basicFieldCacheW = 0;
        basicFieldCacheH = 0;
        dehazeCacheKey = 0;
        clarityCacheKey = 0;
        spotHealCacheKey = 0;
        if (context == EGL_NO_CONTEXT) return;
        bool anyLive = false;
        for (int idx : {0, 2, 3, 4, 5, 6}) {
            if (buffers[idx] && capacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 1; !anyLive && idx < 6; ++idx) {
            if (filterBuffers[idx] && filterCapacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 0; !anyLive && idx < 10; ++idx) {
            if (workBuffers[idx] && workCapacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 0; !anyLive && idx < 4; ++idx) {
            if (lmBuffers[idx] && lmCapacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 0; !anyLive && idx < 8; ++idx) {
            if (chromaBuffers[idx] && chromaCapacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 0; !anyLive && idx < 4; ++idx) {
            if (chromaCoarseBufs[idx] && chromaCoarseCapacities[idx] > 0) { anyLive = true; break; }
        }
        for (int idx = 0; !anyLive && idx < 2; ++idx) {
            if (spotHealBuffers[idx] && spotHealCapacities[idx] > 0) { anyLive = true; break; }
        }
#ifdef __ANDROID__
        if (surfaceStagingTex != 0 || (statsClipBuf != 0 && statsClipCapacity > 0)) {
            anyLive = true;
        }
#endif
        if (!anyLive) return;
        Binding binding(display, surface, context);
        if (binding.bound) {
            for (int idx : {0, 2, 3, 4, 5, 6}) {
                if (buffers[idx] && capacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    capacities[idx] = 0;
                }
            }
            for (int idx = 1; idx < 6; ++idx) {
                if (filterBuffers[idx] && filterCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, filterBuffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    filterCapacities[idx] = 0;
                }
            }
            for (int idx = 0; idx < 10; ++idx) {
                if (workBuffers[idx] && workCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, workBuffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    workCapacities[idx] = 0;
                }
            }
            for (int idx = 0; idx < 4; ++idx) {
                if (lmBuffers[idx] && lmCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, lmBuffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    lmCapacities[idx] = 0;
                }
            }
            lmDescHash = 0;
            lmDescNeedsSample = false;
            for (int idx = 0; idx < 8; ++idx) {
                if (chromaBuffers[idx] && chromaCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaBuffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    chromaCapacities[idx] = 0;
                }
            }
            for (int idx = 0; idx < 4; ++idx) {
                if (chromaCoarseBufs[idx] && chromaCoarseCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaCoarseBufs[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    chromaCoarseCapacities[idx] = 0;
                }
            }
            for (int idx = 0; idx < 2; ++idx) {
                if (spotHealBuffers[idx] && spotHealCapacities[idx] > 0) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, spotHealBuffers[idx]);
                    glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                    spotHealCapacities[idx] = 0;
                }
            }
#ifdef __ANDROID__
            if (surfaceStagingTex) {
                glDeleteTextures(1, &surfaceStagingTex);
                surfaceStagingTex = 0;
                surfaceStagingW = 0;
                surfaceStagingH = 0;
            }
            if (statsClipBuf && statsClipCapacity > 0) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsClipBuf);
                glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                statsClipCapacity = 0;
            }
#endif
            while (glGetError() != GL_NO_ERROR) {}
        }
    }
    size_t sourceCacheBytes() const noexcept {
        return capacities[1];
    }
    size_t workspaceBytes() const noexcept {
        size_t total = 0u;
        for (int idx : {0, 2, 3, 4, 5, 6}) total += capacities[idx];
        for (size_t cap : filterCapacities) total += cap;
        for (size_t cap : workCapacities) total += cap;
        for (size_t cap : lmCapacities) total += cap;
        for (size_t cap : chromaCapacities) total += cap;
        for (size_t cap : chromaCoarseCapacities) total += cap;
        for (size_t cap : spotHealCapacities) total += cap;
        return total;
    }
    void ensureWorkBuffers() {
        if (!workBuffers[0]) {
            glGenBuffers(10, workBuffers);
            checkGL();
        }
    }
    void allocateWork(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES work SSBO exceeds device limit");
        ensureWorkBuffers();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, workBuffers[idx]);
        if (workCapacities[idx] != bytes) {
            workCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            workCapacities[idx] = bytes;
        }
    }
    void ensureChromaBuffers() {
        if (!chromaBuffers[0]) glGenBuffers(8, chromaBuffers);
        if (!chromaCoarseBufs[0]) glGenBuffers(4, chromaCoarseBufs);
        checkGL();
    }
    void allocateChroma(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES chroma SSBO exceeds device limit");
        ensureChromaBuffers();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaBuffers[idx]);
        if (chromaCapacities[idx] != bytes) {
            chromaCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            chromaCapacities[idx] = bytes;
        }
    }
    void allocateChromaCoarse(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES chroma coarse SSBO exceeds device limit");
        ensureChromaBuffers();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, chromaCoarseBufs[idx]);
        if (chromaCoarseCapacities[idx] != bytes) {
            chromaCoarseCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            chromaCoarseCapacities[idx] = bytes;
        }
    }
    void ensureBasicFieldProgram() {
        if (basicFieldProgram) return;
        const GLuint compiled = makeProgram("photo_basic_field", kPhotoBasicFieldShader, &programCacheStats);
        try {
            if (!basicFieldUbo) {
                glGenBuffers(1, &basicFieldUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, basicFieldUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(BasicFieldUbo), nullptr, GL_DYNAMIC_DRAW);
            }
            checkGL();
            basicFieldProgram = compiled;
        } catch (...) {
            glDeleteProgram(compiled);
            throw;
        }
    }
    void ensureAtmoProgram() {
        if (atmoProgram) return;
        if (maxSharedMem < 12288) {
            throw GpuCapabilityLimitError("GLES compute shared memory insufficient for atmosphere analysis");
        }
        const GLuint compiled = makeProgram("photo_atmo", kPhotoAtmoShader, &programCacheStats);
        try {
            if (!atmoUbo) {
                glGenBuffers(1, &atmoUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(AtmoUbo), nullptr, GL_DYNAMIC_DRAW);
            }
            checkGL();
            atmoProgram = compiled;
        } catch (...) {
            glDeleteProgram(compiled);
            throw;
        }
    }
    void ensureChromaPrograms() {
        if (chromaPrograms[0]) return;
        if (maxSharedMem < 2048) {
            throw GpuCapabilityLimitError("GLES compute shared memory insufficient for chroma denoise");
        }
        // 全部阶段编译成功才保存，避免半套 program 在降噪中途才失败。
        GLuint compiled[kPhotoChromaStageCount]{};
        try {
            for (uint32_t stage = 0; stage < kPhotoChromaStageCount; ++stage) {
                compiled[stage] = makeProgram(kPhotoChromaStageNames[stage], photoChromaStageShader(stage),
                                              &programCacheStats);
            }
            if (!chromaUbo) {
                glGenBuffers(1, &chromaUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(ChromaUbo), nullptr, GL_DYNAMIC_DRAW);
            }
            checkGL();
        } catch (...) {
            for (GLuint stageProgram : compiled) {
                if (stageProgram) glDeleteProgram(stageProgram);
            }
            throw;
        }
        std::copy(std::begin(compiled), std::end(compiled), std::begin(chromaPrograms));
    }
    void ensureGeometryProgram() {
        if (geometryProgram) return;
        const GLuint compiled = makeProgram("photo_geometry", kPhotoGeometryShader, &programCacheStats);
        try {
            if (!geometryUbo) {
                glGenBuffers(1, &geometryUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, geometryUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(GeometryUbo), nullptr, GL_DYNAMIC_DRAW);
            }
            checkGL();
            geometryProgram = compiled;
        } catch (...) {
            glDeleteProgram(compiled);
            throw;
        }
    }
    void ensureOutputPostProgram() {
        if (outputPostProgram) return;
        const GLuint compiled = makeProgram("photo_output_post", kPhotoOutputPostShader, &programCacheStats);
        try {
            if (!outputPostUbo) {
                glGenBuffers(1, &outputPostUbo);
                glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
                glBufferData(GL_UNIFORM_BUFFER, sizeof(OutputPostUbo), nullptr, GL_DYNAMIC_DRAW);
            }
            checkGL();
            outputPostProgram = compiled;
        } catch (...) {
            glDeleteProgram(compiled);
            throw;
        }
    }
    void ensureSpotHealProgram() {
        if (spotHealProgram) return;
        spotHealProgram = makeProgram("photo_spot_heal", kPhotoSpotHealShader, &programCacheStats);
        if (!spotHealBuffers[0]) {
            glGenBuffers(2, spotHealBuffers);
            checkGL();
        }
    }
    void allocateSpotHealBuf(int idx, size_t bytes) {
        if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES Spot Heal SSBO exceeds device limit");
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, spotHealBuffers[idx]);
        if (spotHealCapacities[idx] != bytes) {
            spotHealCapacities[idx] = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
            checkGL();
            spotHealCapacities[idx] = bytes;
        }
    }
    void dispatchSpotHeal(uint32_t passKind, uint32_t itemIdx, uint32_t w, uint32_t h,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                          int srcIdx, int dstIdx, size_t dispatchElems) {
        if (dispatchElems == 0) return;
        if (dispatchElems > dispatchLimit) throw GpuCapabilityLimitError("Spot Heal dispatch exceeds device limit");
        checkProcessingCancellation();
        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        glUseProgram(spotHealProgram);
        glUniform1ui(glGetUniformLocation(spotHealProgram, "shPassKind"), passKind);
        glUniform1ui(glGetUniformLocation(spotHealProgram, "shActiveItemIdx"), itemIdx);
        glUniform2ui(glGetUniformLocation(spotHealProgram, "shSize"), w, h);
        glUniform2ui(glGetUniformLocation(spotHealProgram, "shBboxMin"), x0, y0);
        glUniform2ui(glGetUniformLocation(spotHealProgram, "shBboxMax"), x1, y1);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, spotHealBuffers[0]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, spotHealBuffers[1]);
        glDispatchCompute(static_cast<GLuint>((dispatchElems + kWorkgroup - 1u) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    // #933 G4（GLES T2 分带污点修复）：复用既有污点修复着色器与 prelook_bands 编排，退出作用域释放带 SSBO。
    void runSpotHealBanded(ImageData& host, const GpuSourceSpan& input,
                           const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWb,
                           const RenderParams& params) {
        if (host.width <= 0 || host.height <= 0 || !params.spotHeal.active()) return;
        std::vector<ResolvedSpotHealItem> localResolved;
        const auto* resolvedPtr = prelook_bands::resolveSpotHealItems(
            input, toSrgb, exposureWb, params, localResolved);
        if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) return;
        ensureSpotHealProgram();
        struct BandGuard {
            Impl& impl;
            ~BandGuard() noexcept {
                impl.shrinkSsbo(impl.buffers[0], impl.capacities[0]);
                impl.shrinkSsbo(impl.buffers[2], impl.capacities[2]);
                impl.shrinkSsbo(impl.spotHealBuffers[0], impl.spotHealCapacities[0]);
                impl.shrinkSsbo(impl.spotHealBuffers[1], impl.spotHealCapacities[1]);
                impl.spotHealCacheKey = 0u;
                while (glGetError() != GL_NO_ERROR) {}
            }
        } guard{*this};
        prelook_bands::BandLimits limits{
            std::min(activeBandLimit, blockLimit), std::min(activeMaxBufferLimit, blockLimit), dispatchLimit, "GLES"};
        prelook_bands::runSpotHealBanded(host, *resolvedPtr, params, limits,
            [&](const prelook_bands::SpotHealBandJob& job) {
                const size_t bandPixels = static_cast<size_t>(job.width) * job.bandRows;
                upload(job.source, bandPixels * sizeof(RGB));
                const auto& packed = *job.packed;
                const size_t descBytes = packed.descWords.size() * sizeof(uint32_t);
                const size_t auxBytes = std::max<size_t>(sizeof(float), packed.auxPixels.size() * sizeof(float));
                allocateSpotHealBuf(0, descBytes);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes),
                                packed.descWords.data());
                allocateSpotHealBuf(1, auxBytes);
                if (!packed.auxPixels.empty()) {
                    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                                    static_cast<GLsizeiptr>(packed.auxPixels.size() * sizeof(float)),
                                    packed.auxPixels.data());
                } else {
                    const float dummyZero = 0.0f;
                    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float), &dummyZero);
                }
                checkGL();
                spotHealCacheKey = 0u;
                dispatchSpotHeal(3u, 0u, job.width, job.bandRows,
                                 job.item->bboxX0, job.item->bboxY0, job.item->bboxX1, job.item->bboxY1,
                                 0, 2, bandPixels);
                readBufferRange(2, static_cast<size_t>(job.outRowOffset) * job.width,
                                job.out, static_cast<size_t>(job.outRows) * job.width);
            });
    }
    void computeBasicToneFieldGpu(const RenderParams& params, int srcIdx, uint32_t srcW, uint32_t srcH,
                                  const ColorConverter::Matrix3x3& toSrgb, uint64_t revision,
                                  uint32_t& outGw, uint32_t& outGh,
                                  bool applyMatrixAndExp = true) {
        ensureBasicFieldProgram();
        const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(srcW);
        const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(srcH);
        const double scale = std::min(1.0, 768.0 / std::max(diagW, diagH));
        outGw = static_cast<uint32_t>(std::max(1, std::min(static_cast<int>(srcW), static_cast<int>(std::lround(diagW * scale)))));
        outGh = static_cast<uint32_t>(std::max(1, std::min(static_cast<int>(srcH), static_cast<int>(std::lround(diagH * scale)))));
        const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(outGw, outGh) * 0.025))));
        const size_t fieldElems = static_cast<size_t>(outGw) * outGh;
        const size_t fieldBytes = fieldElems * 2u * sizeof(float);
        const bool hasMatrix = applyMatrixAndExp && !params.basicToneGpuAfterCalibration;
        allocateWork(0, fieldBytes);
        allocateWork(1, fieldBytes);

        uint64_t key = 0u;
        if (revision != 0u && hasMatrix && !params.spotHeal.active() && !params.basicToneGpuAfterCalibration) {
            key = 14695981039346656037ull;
            key = fnvHashVal(key, revision);
            key = fnvHashVal(key, srcW);
            key = fnvHashVal(key, srcH);
            key = fnvHashVal(key, outGw);
            key = fnvHashVal(key, outGh);
            key = fnvHashVal(key, toSrgb);
            key = fnvHashVal(key, params.basicToneGpuUnitWB);
            key = fnvHashVal(key, sony2fuji::fnvHashSpotHeal(params.spotHeal));
        }
        const bool cacheHit = hasMatrix && key != 0u && basicFieldCacheKey == key &&
            basicFieldCacheW == outGw && basicFieldCacheH == outGh && workCapacities[2] >= fieldBytes;

        BasicFieldUbo ubo{};
        ubo.dims[0] = srcW; ubo.dims[1] = srcH; ubo.dims[2] = outGw; ubo.dims[3] = outGh;
        ubo.flags[0] = radius; ubo.flags[2] = hasMatrix ? 1u : 0u;
        ubo.row0[0] = toSrgb[0][0]; ubo.row0[1] = toSrgb[0][1]; ubo.row0[2] = toSrgb[0][2];
        ubo.row1[0] = toSrgb[1][0]; ubo.row1[1] = toSrgb[1][1]; ubo.row1[2] = toSrgb[1][2];
        ubo.row2[0] = toSrgb[2][0]; ubo.row2[1] = toSrgb[2][1]; ubo.row2[2] = toSrgb[2][2];
        ubo.wb[0] = params.basicToneGpuUnitWB.r;
        ubo.wb[1] = params.basicToneGpuUnitWB.g;
        ubo.wb[2] = params.basicToneGpuUnitWB.b;
        ubo.wb[3] = hasMatrix ? std::log2(std::max(params.basicToneGpuScalarExposure, 1e-7f)) : 0.0f;

        glUseProgram(basicFieldProgram);
        const GLuint groups = static_cast<GLuint>((fieldElems + kWorkgroup - 1u) / kWorkgroup);
        auto runStage = [&](uint32_t stage, GLuint b0, GLuint b1, GLuint b2) {
            checkProcessingCancellation();
            ubo.flags[1] = stage;
            glBindBuffer(GL_UNIFORM_BUFFER, basicFieldUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(BasicFieldUbo), &ubo);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, basicFieldUbo);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
            glDispatchCompute(groups, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
        };

        if (!cacheHit) {
            for (uint32_t s = 0u; s <= 4u; ++s) {
                runStage(s, buffers[srcIdx], workBuffers[0], workBuffers[1]);
            }
            if (params.basicToneFieldBuildCounter) {
                ++(*params.basicToneFieldBuildCounter);
            }
            if (hasMatrix && key != 0u) {
                allocateWork(2, fieldBytes);
                glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[0]);
                glBindBuffer(GL_COPY_WRITE_BUFFER, workBuffers[2]);
                glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(fieldBytes));
                glBindBuffer(GL_COPY_READ_BUFFER, 0);
                glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
                checkGL();
                basicFieldCacheKey = key;
                basicFieldCacheW = outGw;
                basicFieldCacheH = outGh;
            }
        }
        ubo.flags[3] = (hasMatrix && cacheHit) ? 0u : 1u;
        runStage(5u, buffers[srcIdx], workBuffers[0], (hasMatrix && cacheHit) ? workBuffers[2] : workBuffers[1]);
    }
    void setAuxFromGpuBasicField(const RenderParams& params, bool useDcp, uint32_t gw, uint32_t gh) {
        checkProcessingCancellation();
        const size_t fieldFloats = static_cast<size_t>(gw) * gh * 2u;
        const size_t fieldBytes = fieldFloats * sizeof(float);
        DcpGpuUniforms dcpUniforms{};
        std::vector<float> dcpData;
        if (useDcp && params.dcp) {
            if (!packDcpLookGpuData(*params.dcp, dcpUniforms, dcpData)) {
                throw std::runtime_error("Invalid DCP look data");
            }
            dcpUniforms.offsets[2] = static_cast<uint32_t>(fieldFloats);
        }
        const size_t dcpBytes = dcpData.size() * sizeof(float);
        allocate(3, fieldBytes + dcpBytes);
        glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[0]);
        glBindBuffer(GL_COPY_WRITE_BUFFER, buffers[3]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(fieldBytes));
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        if (!dcpData.empty()) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[3]);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(fieldBytes),
                static_cast<GLsizeiptr>(dcpBytes), dcpData.data());
        }
        glBindBuffer(GL_UNIFORM_BUFFER, dcpUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(DcpGpuUniforms), &dcpUniforms);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
        const uint32_t zero = 0u;
        allocate(4, sizeof(uint32_t));
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(uint32_t), &zero);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void runSpatialResidentWithBuffer(int srcIdx, int dstIdx, uint32_t w, uint32_t h, SpatialGpuParams sp,
                                      GLuint fieldBuf) {
        glUseProgram(spatialProgram);
        ensureDummyAux();
        allocate(dstIdx, static_cast<size_t>(w) * h * sizeof(RGB));
        sp.width = w; sp.height = h;
        sp.rowOffset = 0u; sp.rows = h;
        sp.srcRowOffset = 0u; sp.auxRowOffset = 0u;
        sp.bandDims[0] = h; sp.bandDims[1] = h;
        const size_t count = static_cast<size_t>(sp.width) * static_cast<size_t>(sp.rows);
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
        glBindBuffer(GL_UNIFORM_BUFFER, spatialUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(SpatialGpuParams), &sp);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, spatialUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[5]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, fieldBuf);
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void runDehazeGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                      ProcessingVersion version, uint64_t cacheKey,
                      DehazeAnalysis* cachePtr, bool syncCache,
                      SpatialGpuParams& spDehaze, GLuint& outFieldBuf) {
        ensureAtmoProgram();
        const int sw = diagSrcW > 0 ? diagSrcW : static_cast<int>(w);
        const int sh = diagSrcH > 0 ? diagSrcH : static_cast<int>(h);
        const double scale = std::min(1.0, 1024.0 / std::max(sw, sh));
        const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sw * scale))));
        const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sh * scale))));
        const size_t plane = static_cast<size_t>(aw) * ah;
        const size_t outBytes = (plane * 3u + 4u) * sizeof(float);
        const float minTrans = usesBasicV3Controls(version) ? 0.2f : 0.5f;

        if (cacheKey != 0u && dehazeCacheKey == cacheKey && dehazeCacheAw == aw && dehazeCacheAh == ah &&
            workCapacities[5] >= outBytes) {
            spDehaze.flags[0] = usesBasicV3Controls(version) ? 1u : 0u;
            spDehaze.flags[1] = aw;
            spDehaze.flags[2] = ah;
            spDehaze.flags[3] = 0u;
            spDehaze.airlight[3] = -minTrans;
            outFieldBuf = workBuffers[5];
            return;
        }
        if (cachePtr && cacheKey != 0u && cachePtr->fingerprint == cacheKey &&
            cachePtr->processingVersion == version &&
            cachePtr->width == static_cast<int>(aw) && cachePtr->height == static_cast<int>(ah) &&
            cachePtr->slope.size() == plane && cachePtr->intercept.size() == plane && cachePtr->variance.size() == plane) {
            std::vector<float> dehazeData;
            packDehazeAnalysisBuffer(*cachePtr, dehazeData, spDehaze);
            allocateWork(5, dehazeData.size() * sizeof(float));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(dehazeData.size() * sizeof(float)), dehazeData.data());
            checkGL();
            dehazeCacheKey = cacheKey; dehazeCacheAw = aw; dehazeCacheAh = ah;
            outFieldBuf = workBuffers[5];
            return;
        }

        const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.0075))));
        const uint32_t topCount = static_cast<uint32_t>(std::max<size_t>(1u, plane / 500u));
        const uint32_t airOffset = static_cast<uint32_t>(std::max<size_t>(plane * 4u, 2048u));
        allocateWork(3, plane * 4u * sizeof(float));
        allocateWork(4, plane * 4u * sizeof(float));
        allocateWork(5, outBytes);
        allocateWork(7, (static_cast<size_t>(airOffset) + 4u) * sizeof(uint32_t));

        AtmoUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = aw; ubo.dims[3] = ah;
        ubo.cfg[2] = usesBasicV3Controls(version) ? 1u : 0u;
        ubo.cfg[3] = topCount;
        ubo.extra[0] = airOffset;
        ubo.extra[1] = 2056u;
        ubo.scalars[0] = 0.001f;
        ubo.scalars[1] = minTrans;

        glUseProgram(atmoProgram);
        const GLuint planeGroups = static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup);
        auto runStage = [&](uint32_t stage, uint32_t r, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
            checkProcessingCancellation();
            ubo.cfg[0] = r;
            ubo.cfg[1] = stage;
            glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(AtmoUbo), &ubo);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, atmoUbo);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
            glDispatchCompute(groups, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
        };
        runStage(0u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(1u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(2u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(15u, radius, (2056u + kWorkgroup - 1u) / kWorkgroup, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(3u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(4u, radius, 1u, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(5u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(1u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(2u, radius, planeGroups, buffers[curIdx], workBuffers[3], workBuffers[5], workBuffers[7]);
        const uint32_t gRadius = radius * 2u;
        runStage(6u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(7u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(8u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);
        runStage(9u, gRadius, planeGroups, workBuffers[4], workBuffers[3], workBuffers[5], workBuffers[7]);

        dehazeCacheKey = cacheKey;
        dehazeCacheAw = aw;
        dehazeCacheAh = ah;
        dehazeCacheMinTrans = minTrans;
        spDehaze.flags[0] = usesBasicV3Controls(version) ? 1u : 0u;
        spDehaze.flags[1] = aw;
        spDehaze.flags[2] = ah;
        spDehaze.flags[3] = 0u;
        spDehaze.airlight[3] = -minTrans;
        outFieldBuf = workBuffers[5];

        if (cachePtr) {
            ++cachePtr->builds;
            if (syncCache) {
                ScopedSsboReadMap map(workBuffers[5], (plane * 3u + 3u) * sizeof(float));
                const auto* ptr = static_cast<const float*>(map.ptr);
                cachePtr->processingVersion = version;
                cachePtr->fingerprint = cacheKey;
                cachePtr->sourceWidth = sw;
                cachePtr->sourceHeight = sh;
                cachePtr->workingWidth = static_cast<int>(w);
                cachePtr->workingHeight = static_cast<int>(h);
                cachePtr->width = static_cast<int>(aw);
                cachePtr->height = static_cast<int>(ah);
                cachePtr->slope.assign(ptr, ptr + plane);
                cachePtr->intercept.assign(ptr + plane, ptr + plane * 2u);
                cachePtr->variance.assign(ptr + plane * 2u, ptr + plane * 3u);
                cachePtr->airlight = RGB(ptr[plane * 3u], ptr[plane * 3u + 1u], ptr[plane * 3u + 2u]);
                map.finish();
                ++readbacks;
            }
        }
    }
    void runClarityGpu(int curIdx, uint32_t w, uint32_t h, int diagSrcW, int diagSrcH,
                       ProcessingVersion version, uint64_t cacheKey,
                       ClarityField* cachePtr, bool syncCache,
                       SpatialGpuParams& spClarity, GLuint& outFieldBuf) {
        ensureAtmoProgram();
        const int sw = diagSrcW > 0 ? diagSrcW : static_cast<int>(w);
        const int sh = diagSrcH > 0 ? diagSrcH : static_cast<int>(h);
        const double scale = std::min(1.0, 1024.0 / std::max(sw, sh));
        const uint32_t aw = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sw * scale))));
        const uint32_t ah = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(sh * scale))));
        const size_t plane = static_cast<size_t>(aw) * ah;
        const size_t outBytes = plane * 2u * sizeof(float);

        if (cacheKey != 0u && clarityCacheKey == cacheKey && clarityCacheAw == aw && clarityCacheAh == ah &&
            workCapacities[6] >= outBytes) {
            spClarity.flags[0] = usesBasicV3Controls(version) ? 1u : 0u;
            spClarity.flags[1] = aw;
            spClarity.flags[2] = ah;
            spClarity.flags[3] = 0u;
            outFieldBuf = workBuffers[6];
            return;
        }
        if (cachePtr && cacheKey != 0u && cachePtr->fingerprint == cacheKey &&
            cachePtr->version == version &&
            cachePtr->width == static_cast<int>(aw) && cachePtr->height == static_cast<int>(ah) &&
            cachePtr->medium.size() == plane && cachePtr->residual.size() == plane) {
            std::vector<float> clarityData;
            packClarityFieldBuffer(*cachePtr, clarityData, spClarity);
            allocateWork(6, clarityData.size() * sizeof(float));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(clarityData.size() * sizeof(float)), clarityData.data());
            checkGL();
            clarityCacheKey = cacheKey; clarityCacheAw = aw; clarityCacheAh = ah;
            outFieldBuf = workBuffers[6];
            return;
        }

        const bool basicV3 = usesBasicV3Controls(version);
        const uint32_t radius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::lround(std::max(aw, ah) * 0.01))));
        allocateWork(3, plane * 4u * sizeof(float));
        allocateWork(4, plane * 4u * sizeof(float));
        allocateWork(6, plane * 4u * sizeof(float));
        allocateWork(7, std::max<size_t>(plane * 4u, 2060u) * sizeof(uint32_t));

        AtmoUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = aw; ubo.dims[3] = ah;
        ubo.cfg[2] = basicV3 ? 1u : 0u;
        ubo.scalars[0] = basicV3 ? 0.02f : 0.001f;

        glUseProgram(atmoProgram);
        const GLuint planeGroups = static_cast<GLuint>((plane + kWorkgroup - 1u) / kWorkgroup);
        auto runStage = [&](uint32_t stage, uint32_t r, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
            checkProcessingCancellation();
            ubo.cfg[0] = r;
            ubo.cfg[1] = stage;
            glBindBuffer(GL_UNIFORM_BUFFER, atmoUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(AtmoUbo), &ubo);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, atmoUbo);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
            glDispatchCompute(planeGroups, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
        };
        // Note: runStage(0) writes analysis to workBuffers[3] and minRGB to buf2 (use workBuffers[7] or dummy [6])
        runStage(0u, radius, buffers[curIdx], workBuffers[3], workBuffers[6], workBuffers[7]);
        runStage(10u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        if (!basicV3) {
            const uint32_t medRadius = std::max(1u, radius / 8u);
            runStage(11u, medRadius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
            runStage(12u, medRadius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        }
        runStage(13u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        runStage(7u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        runStage(8u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        // Stage 14 reads buf2 = workBuffers[6] (medium) and writes planar [medium, residual] -> buf3 = workBuffers[7],
        // so copy workBuffers[7] -> workBuffers[6] for persistent clarity cache.
        runStage(14u, radius, workBuffers[4], workBuffers[3], workBuffers[6], workBuffers[7]);
        glBindBuffer(GL_COPY_READ_BUFFER, workBuffers[7]);
        glBindBuffer(GL_COPY_WRITE_BUFFER, workBuffers[6]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(outBytes));
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();

        clarityCacheKey = cacheKey;
        clarityCacheAw = aw;
        clarityCacheAh = ah;
        spClarity.flags[0] = basicV3 ? 1u : 0u;
        spClarity.flags[1] = aw;
        spClarity.flags[2] = ah;
        spClarity.flags[3] = 0u;
        outFieldBuf = workBuffers[6];

        if (cachePtr) {
            ++cachePtr->builds;
            if (syncCache) {
                ScopedSsboReadMap map(workBuffers[6], outBytes);
                const auto* ptr = static_cast<const float*>(map.ptr);
                cachePtr->version = version;
                cachePtr->fingerprint = cacheKey;
                cachePtr->sourceWidth = sw;
                cachePtr->sourceHeight = sh;
                cachePtr->workingWidth = static_cast<int>(w);
                cachePtr->workingHeight = static_cast<int>(h);
                cachePtr->width = static_cast<int>(aw);
                cachePtr->height = static_cast<int>(ah);
                cachePtr->medium.assign(ptr, ptr + plane);
                cachePtr->residual.assign(ptr + plane, ptr + plane * 2u);
                map.finish();
                ++readbacks;
            }
        }
    }
    void runChromaDenoiseGpu(int srcIdx, int dstIdx, uint32_t w, uint32_t h, int mode, uint32_t targetGamut = 0u, bool allowUnbounded = false) {
        ensureChromaPrograms();
        const size_t totalPx = static_cast<size_t>(w) * h;
        const size_t maxResBytes = activeResidentLimit;
        allocate(dstIdx, totalPx * sizeof(RGB));
        glBindBuffer(GL_COPY_READ_BUFFER, buffers[srcIdx]);
        glBindBuffer(GL_COPY_WRITE_BUFFER, buffers[dstIdx]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, static_cast<GLsizeiptr>(totalPx * sizeof(RGB)));
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();

        allocateChroma(0, (totalPx + 4u) * sizeof(float));       // LabL
        allocateChroma(1, totalPx * 2u * sizeof(float));         // LabAB
        allocateChroma(2, totalPx * 2u * sizeof(float));         // OutAB
        allocateChroma(3, 1280u * sizeof(float));                // TileNoise + Profile

        const uint32_t pCols = static_cast<uint32_t>(std::min(12, std::max(1, static_cast<int>(w) / 64)));
        const uint32_t pRows = static_cast<uint32_t>(std::min(12, std::max(1, static_cast<int>(h) / 64)));
        const uint32_t pCount = pCols * pRows;
        constexpr size_t kPatchFloats = 4096u * 9u;
        const size_t patchBudget = std::min<size_t>(maxResBytes, 1800000u);
        const uint32_t batchCap = static_cast<uint32_t>(std::max<size_t>(
            1u, std::min<size_t>(pCount, patchBudget / (kPatchFloats * sizeof(float)))));
        allocateChroma(4, static_cast<size_t>(batchCap) * kPatchFloats * sizeof(float));

        ChromaUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = pCols; ubo.dims[3] = pRows;
        ubo.extra[3] = (targetGamut & 0xFFu) | ((allowUnbounded || targetGamut != 0u) ? 0x100u : 0u);
        auto runChromaStage = [&](uint32_t stage, GLuint groups, GLuint b0, GLuint b1, GLuint b2, GLuint b3) {
            checkProcessingCancellation();
            glUseProgram(chromaPrograms[stage]);
            ubo.misc[0] = stage;
            glBindBuffer(GL_UNIFORM_BUFFER, chromaUbo);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ChromaUbo), &ubo);
            glBindBufferBase(GL_UNIFORM_BUFFER, 0, chromaUbo);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b0);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b1);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, b2);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, b3);
            glDispatchCompute(groups, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
        };

        const GLuint fullGroups = static_cast<GLuint>((totalPx + kWorkgroup - 1u) / kWorkgroup);
        runChromaStage(0u, fullGroups, buffers[srcIdx], chromaBuffers[0], chromaBuffers[1], chromaBuffers[2]);
        for (uint32_t bo = 0u; bo < pCount; bo += batchCap) {
            const uint32_t bc = std::min(batchCap, pCount - bo);
            ubo.misc[1] = bo;
            ubo.misc[2] = bc;
            runChromaStage(1u, bc, chromaBuffers[0], chromaBuffers[1], chromaBuffers[4], chromaBuffers[3]);
        }
        runChromaStage(2u, 1u, chromaBuffers[0], chromaBuffers[1], chromaBuffers[4], chromaBuffers[3]);

        // Choose 2D tile size so band StatsTmp stays well within maxResBytes (and <= 1.8 MB when width <= 128).
        constexpr uint32_t kHalo = 48u;
        uint32_t tileW = std::min<uint32_t>(w, 128u);
        uint32_t tileH = std::min<uint32_t>(h, 96u);
        while (true) {
            const size_t bwMax = std::min<size_t>(w, static_cast<size_t>(tileW) + 2u * kHalo);
            const size_t bhMax = std::min<size_t>(h, static_cast<size_t>(tileH) + 2u * kHalo);
            const size_t need = (bwMax * bhMax * 17u + 4u) * sizeof(float);
            if (need <= maxResBytes) break;
            if (tileW > 32u && tileW >= tileH) tileW /= 2u;
            else if (tileH > 32u) tileH /= 2u;
            else throw GpuCapabilityLimitError("GLES SSBO limit too small for chroma guided filter tile");
        }
        const size_t maxBandPx = std::min<size_t>(w, static_cast<size_t>(tileW) + 2u * kHalo) *
            std::min<size_t>(h, static_cast<size_t>(tileH) + 2u * kHalo);
        const uint32_t w4 = static_cast<uint32_t>(std::max<uint32_t>(4u, w / 4u));
        const uint32_t h4 = static_cast<uint32_t>(std::max<uint32_t>(4u, h / 4u));
        const size_t coarseMaxPx = (mode == 2) ? static_cast<size_t>(w4) * h4 : 0u;
        const size_t statsMaxPx = std::max(maxBandPx, coarseMaxPx);
        // 去噪优先的粗尺度 guided（阶段 6/7）也把每像素 8 个系数写进 BandA，网格可能大于一个分块 (#936)。
        allocateChroma(5, std::max(statsMaxPx * 8u, size_t(1u)) * sizeof(float));      // BandA
        allocateChroma(6, std::max(maxBandPx * 4u, size_t(1u)) * sizeof(float));       // BandB
        allocateChroma(7, (statsMaxPx * 17u + 4u) * sizeof(float));                    // BandC (StatsTmp)

        for (uint32_t ty0 = 0u; ty0 < h; ty0 += tileH) {
            const uint32_t th = std::min(tileH, h - ty0);
            const uint32_t by0 = ty0 > kHalo ? (ty0 - kHalo) : 0u;
            const uint32_t by1 = std::min(h, ty0 + th + kHalo);
            const uint32_t bh = by1 - by0;
            for (uint32_t tx0 = 0u; tx0 < w; tx0 += tileW) {
                const uint32_t tw = std::min(tileW, w - tx0);
                const uint32_t bx0 = tx0 > kHalo ? (tx0 - kHalo) : 0u;
                const uint32_t bx1 = std::min(w, tx0 + tw + kHalo);
                const uint32_t bw = bx1 - bx0;
                const size_t bandPx = static_cast<size_t>(bw) * bh;
                const GLuint bandGroups = static_cast<GLuint>((bandPx + kWorkgroup - 1u) / kWorkgroup);
                const GLuint tileGroups = static_cast<GLuint>((static_cast<size_t>(tw) * th + kWorkgroup - 1u) / kWorkgroup);
                ubo.tile[0] = tx0; ubo.tile[1] = ty0; ubo.tile[2] = tw; ubo.tile[3] = th;
                ubo.band[0] = bx0; ubo.band[1] = by0; ubo.band[2] = bw; ubo.band[3] = bh;
                ubo.cfg[0] = 16.0f; ubo.cfg[1] = 8.0f;
                ubo.extra[2] = 0u;

                runChromaStage(3u, bandGroups, chromaBuffers[0], chromaBuffers[1], chromaBuffers[5], chromaBuffers[3]);
                runChromaStage(4u, bandGroups, chromaBuffers[0], chromaBuffers[1], chromaBuffers[5], chromaBuffers[6]);
                runChromaStage(5u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[3]);
                runChromaStage(6u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
                runChromaStage(7u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
                runChromaStage(8u, bandGroups, chromaBuffers[6], chromaBuffers[1], chromaBuffers[7], chromaBuffers[5]);
                runChromaStage(9u, bandGroups, chromaBuffers[5], chromaBuffers[0], chromaBuffers[7], chromaBuffers[1]);
                runChromaStage(10u, tileGroups, chromaBuffers[5], chromaBuffers[7], chromaBuffers[2], chromaBuffers[3]);
            }
        }

        if (mode == 2) {
            const uint32_t w16 = static_cast<uint32_t>(std::max<uint32_t>(4u, w / 16u));
            const uint32_t h16 = static_cast<uint32_t>(std::max<uint32_t>(4u, h / 16u));
            allocateChromaCoarse(0, static_cast<size_t>(w4) * h4 * 4u * sizeof(float));
            allocateChromaCoarse(1, static_cast<size_t>(w4) * h4 * 2u * sizeof(float));
            allocateChromaCoarse(2, static_cast<size_t>(w4) * h4 * 2u * sizeof(float));
            allocateChromaCoarse(3, static_cast<size_t>(w16) * h16 * 2u * sizeof(float));

            auto runCoarseScale = [&](uint32_t cw, uint32_t ch, bool hasPrior, uint32_t pw, uint32_t ph,
                                      GLuint priorBuf, GLuint outCorrBuf) {
                const size_t cPx = static_cast<size_t>(cw) * ch;
                const GLuint cGroups = static_cast<GLuint>((cPx + kWorkgroup - 1u) / kWorkgroup);
                ubo.extra[0] = cw; ubo.extra[1] = ch; ubo.extra[2] = hasPrior ? 1u : 0u;
                ubo.tile[0] = pw; ubo.tile[1] = ph;
                runChromaStage(11u, cGroups, chromaBuffers[0], chromaBuffers[1], chromaCoarseBufs[0], chromaBuffers[3]);
                runChromaStage(12u, cGroups, chromaBuffers[2], priorBuf, chromaCoarseBufs[1], chromaBuffers[3]);
                ubo.band[0] = 0u; ubo.band[1] = 0u; ubo.band[2] = cw; ubo.band[3] = ch;
                ubo.extra[2] = 1u;
                ubo.cfg[0] = 4.0f; ubo.cfg[1] = 4.0f;
                runChromaStage(5u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[3]);
                runChromaStage(6u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[5]);
                runChromaStage(7u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], chromaBuffers[5]);
                runChromaStage(8u, cGroups, chromaCoarseBufs[0], chromaCoarseBufs[1], chromaBuffers[7], outCorrBuf);
            };
            runCoarseScale(w4, h4, false, 1u, 1u, chromaBuffers[2], chromaCoarseBufs[2]);
            runCoarseScale(w16, h16, true, w4, h4, chromaCoarseBufs[2], chromaCoarseBufs[3]);
            ubo.tile[0] = w4; ubo.tile[1] = h4;
            ubo.band[0] = w16; ubo.band[1] = h16;
            runChromaStage(13u, fullGroups, chromaBuffers[2], chromaCoarseBufs[2], chromaCoarseBufs[3], chromaBuffers[3]);
        }
        runChromaStage(14u, fullGroups, chromaBuffers[0], chromaBuffers[2], buffers[dstIdx], chromaBuffers[3]);
    }
    void runGeometryResident(int srcIdx, int dstIdx, uint32_t srcW, uint32_t srcH,
                             const GeometryOptions& opt, uint32_t& outW, uint32_t& outH) {
        ensureGeometryProgram();
        const GlesGeomCanvas canvas = buildGlesGeomCanvas(srcW, srcH, opt);
        outW = canvas.outWidth;
        outH = canvas.outHeight;
        const size_t outCount = static_cast<size_t>(outW) * outH;
        if (outCount > dispatchLimit) throw GpuCapabilityLimitError("Geometry dispatch exceeds device limit");
        allocate(dstIdx, outCount * sizeof(RGB));
        glUseProgram(geometryProgram);
        glBindBuffer(GL_UNIFORM_BUFFER, geometryUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(GeometryUbo), &canvas.params);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, geometryUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
        glDispatchCompute(static_cast<GLuint>((outCount + kWorkgroup - 1u) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void runOutputSharpenResident(int srcIdx, int dstIdx, uint32_t w, uint32_t h, OutputSharpening level,
                                  bool unbounded = false, uint32_t targetGamut = 0u) {
        ensureOutputPostProgram();
        float strength = 0.0f;
        switch (level) {
            case OutputSharpening::Low: strength = 0.20f; break;
            case OutputSharpening::Standard: strength = 0.40f; break;
            case OutputSharpening::High: strength = 0.70f; break;
            case OutputSharpening::Off: strength = 0.0f; break;
        }
        const size_t count = static_cast<size_t>(w) * h;
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Output sharpen dispatch exceeds device limit");
        allocate(dstIdx, count * sizeof(RGB));
        OutputPostUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = 3u | ((targetGamut & 3u) << 28u); ubo.dims[3] = 0u;
        ubo.cfg[0] = strength;
        ubo.cfg[1] = unbounded ? 1.0f : 0.0f;
        glUseProgram(outputPostProgram);
        glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OutputPostUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, outputPostUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[dstIdx]);
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1u) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void runQuantizeTpdfToWork9(int srcIdx, uint32_t w, uint32_t h, uint32_t channels, uint32_t targetGamut = 0u) {
        ensureOutputPostProgram();
        const size_t totalBytes = static_cast<size_t>(w) * h * channels;
        const size_t wordCount = (totalBytes + 3u) >> 2u;
        if (wordCount > dispatchLimit) throw GpuCapabilityLimitError("Quantize dispatch exceeds device limit");
        const size_t allocBytes = wordCount * sizeof(uint32_t);
        allocateWork(9, allocBytes);
        OutputPostUbo ubo{};
        ubo.dims[0] = w; ubo.dims[1] = h; ubo.dims[2] = channels | ((targetGamut & 3u) << 28u); ubo.dims[3] = 1u;
        glUseProgram(outputPostProgram);
        glBindBuffer(GL_UNIFORM_BUFFER, outputPostUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(OutputPostUbo), &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, outputPostUbo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcIdx]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, workBuffers[9]);
        glDispatchCompute(static_cast<GLuint>((wordCount + kWorkgroup - 1u) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }
    void runQuantizeTpdfResident(int srcIdx, uint32_t w, uint32_t h, uint32_t channels, OwnedPixelBuffer& outBuffer,
                                 uint32_t targetGamut = 0u) {
        runQuantizeTpdfToWork9(srcIdx, w, h, channels, targetGamut);
        const size_t totalBytes = static_cast<size_t>(w) * h * channels;
        checkProcessingCancellation();
        ScopedSsboReadMap map(workBuffers[9], totalBytes);
        std::unique_ptr<void, decltype(&std::free)> hostBytes(std::malloc(totalBytes), std::free);
        if (!hostBytes) throw std::bad_alloc();
        std::memcpy(hostBytes.get(), map.ptr, totalBytes);
        map.finish();
        ++readbacks;
        checkProcessingCancellation();
        outBuffer.reset();
        outBuffer.data = hostBytes.release();
        outBuffer.sizeBytes = totalBytes;
        outBuffer.width = w;
        outBuffer.height = h;
        outBuffer.strideBytes = static_cast<uint32_t>(static_cast<size_t>(w) * channels);
        outBuffer.format = (channels == 4u) ? PixelBufferFormat::RGBA8 : PixelBufferFormat::RGB8;
    }
#ifdef __ANDROID__
    void ensureSurfaceStoreProgram() {
        if (!surfaceStoreProgram) {
            surfaceStoreProgram = makeProgram("photo_surface_store", kSdrSurfaceStoreShader, &programCacheStats);
        }
    }
    void ensureSurfaceBlitPipeline() {
        if (!surfaceBlitProgram) {
            surfaceBlitProgram = makeGraphicsProgram(kSdrBlitVertShader, kSdrBlitFragShader);
        }
        if (!surfaceFbo) {
            glGenFramebuffers(1, &surfaceFbo);
        }
        if (!surfaceVao) {
            glGenVertexArrays(1, &surfaceVao);
        }
        checkGL();
    }
    void ensureSurfaceStatsProgram() {
        if (!surfaceStatsProgram) {
            surfaceStatsProgram = makeProgram("photo_surface_stats", kSdrSurfaceStatsShader, &programCacheStats);
        }
        if (!statsHistBuf) {
            glGenBuffers(1, &statsHistBuf);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsHistBuf);
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(770u * sizeof(uint32_t)),
                         nullptr, GL_DYNAMIC_READ);
        }
        if (!statsClipBuf) {
            glGenBuffers(1, &statsClipBuf);
        }
        checkGL();
    }
    void computeSurfaceStatsFromWork9(uint32_t w, uint32_t h, GpuRenderStatsRequest* stats) {
        if (!stats || !stats->output || (!stats->computeHistogram && !stats->computeClipping)) {
            return;
        }
        const size_t count = static_cast<size_t>(w) * h;
        if (count == 0 || count > dispatchLimit) {
            throw GpuCapabilityLimitError("Surface stats pixel count exceeds GLES dispatch limit");
        }
        const size_t clipBytes = stats->computeClipping ? count * sizeof(uint32_t) : sizeof(uint32_t);
        if (clipBytes > blockLimit) {
            throw GpuCapabilityLimitError("Surface stats clipping mask exceeds GLES SSBO limit");
        }
        ensureSurfaceStatsProgram();
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsHistBuf);
        const std::array<uint32_t, 770> zeros{};
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(zeros.size() * sizeof(uint32_t)), zeros.data());
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, statsClipBuf);
        if (statsClipCapacity != clipBytes) {
            statsClipCapacity = 0;
            glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(clipBytes), nullptr, GL_DYNAMIC_READ);
            checkGL();
            statsClipCapacity = clipBytes;
        }
        glUseProgram(surfaceStatsProgram);
        glUniform2ui(0, static_cast<GLuint>(count), stats->computeClipping ? 1u : 0u);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, workBuffers[9]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, statsHistBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, statsClipBuf);
        glDispatchCompute(static_cast<GLuint>((count + kFilterGroupSize - 1u) / kFilterGroupSize), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
        checkProcessingCancellation();
        {
            ScopedSsboReadMap histMap(statsHistBuf, 770u * sizeof(uint32_t));
            const auto* words = static_cast<const uint32_t*>(histMap.ptr);
            std::memcpy(stats->output->histogram.data(), words, 768u * sizeof(uint32_t));
            stats->output->highlights = words[768];
            stats->output->shadows = words[769];
            histMap.finish();
        }
        if (stats->computeClipping) {
            stats->output->clipping.resize(clipBytes);
            ScopedSsboReadMap clipMap(statsClipBuf, clipBytes);
            std::memcpy(stats->output->clipping.data(), clipMap.ptr, clipBytes);
            clipMap.finish();
        } else {
            stats->output->clipping.clear();
        }
        stats->computed = true;
        stats->clippingComputed = stats->computeClipping;
    }
    void writeSurfaceRgba8FromSsbo(int srcIdx, uint32_t w, uint32_t h, const GpuSurfaceDesc& desc,
                                   GpuRenderStatsRequest* stats) {
        if (!hwExt.supported) {
            throw GpuCapabilityLimitError("GLES AHardwareBuffer EGLImage extensions unavailable");
        }
        if (desc.kind != GpuSurfaceKind::AndroidHardwareBuffer || !desc.nativeHandle ||
            desc.width != w || desc.height != h || desc.pixelFormat != 1u) {
            throw GpuCapabilityLimitError("Target GPU surface descriptor unsupported by GLES");
        }
        if (tex2DLimit <= 0 || static_cast<GLint>(w) > tex2DLimit || static_cast<GLint>(h) > tex2DLimit) {
            throw GpuCapabilityLimitError("GPU surface dimensions exceed GLES max texture size");
        }
        runQuantizeTpdfToWork9(srcIdx, w, h, 4u);
        if (stats) {
            computeSurfaceStatsFromWork9(w, h, stats);
        }
        checkProcessingCancellation();
        EGLClientBuffer clientBuf = hwExt.getNativeClientBuffer(
            static_cast<const struct AHardwareBuffer*>(desc.nativeHandle));
        if (!clientBuf) {
            throw GpuCapabilityLimitError("eglGetNativeClientBufferANDROID returned null");
        }
        const EGLint imgAttribs[] = {kEglImagePreservedKhr, EGL_TRUE, EGL_NONE};
        GlesEglImage eglImg = hwExt.createImage(display, EGL_NO_CONTEXT, kEglNativeBufferAndroid, clientBuf, imgAttribs);
        if (!eglImg) {
            throw GpuCapabilityLimitError("eglCreateImageKHR failed for AHardwareBuffer");
        }
        struct ImageGuard {
            EGLDisplay dpy;
            FnEglDestroyImageKhr destroyFn;
            GlesEglImage img;
            ~ImageGuard() {
                if (img && destroyFn) destroyFn(dpy, img);
            }
        } imgGuard{display, hwExt.destroyImage, eglImg};

        GLuint eglTex = 0;
        struct TexGuard {
            GLuint tex = 0;
            ~TexGuard() {
                if (tex) glDeleteTextures(1, &tex);
            }
        } texGuard;

        ensureSurfaceStoreProgram();
        bool wroteDirect = false;
        if (hwExt.hasImageStorage && hwExt.imageTargetTexStorage) {
            while (glGetError() != GL_NO_ERROR) {}
            glGenTextures(1, &eglTex);
            texGuard.tex = eglTex;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, eglTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            hwExt.imageTargetTexStorage(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg), nullptr);
            if (glGetError() == GL_NO_ERROR) {
                glBindImageTexture(0, eglTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
                if (glGetError() == GL_NO_ERROR) {
                    glUseProgram(surfaceStoreProgram);
                    glUniform2ui(0, w, h);
                    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, workBuffers[9]);
                    glDispatchCompute((w + 15u) / 16u, (h + 15u) / 16u, 1u);
                    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
                    if (glGetError() == GL_NO_ERROR) {
                        wroteDirect = true;
                    }
                }
            }
            if (!wroteDirect) {
                while (glGetError() != GL_NO_ERROR) {}
                glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
                glBindTexture(GL_TEXTURE_2D, 0);
                glDeleteTextures(1, &texGuard.tex);
                texGuard.tex = 0;
                eglTex = 0;
                while (glGetError() != GL_NO_ERROR) {}
            }
        }
        if (!wroteDirect) {
            ensureSurfaceBlitPipeline();
            GLint vpDims[2]{};
            glGetIntegerv(GL_MAX_VIEWPORT_DIMS, vpDims);
            if (vpDims[0] < static_cast<GLint>(w) || vpDims[1] < static_cast<GLint>(h)) {
                throw GpuCapabilityLimitError("GPU surface exceeds GLES viewport dimensions");
            }
            glActiveTexture(GL_TEXTURE0);
            if (!surfaceStagingTex || surfaceStagingW != w || surfaceStagingH != h) {
                if (surfaceStagingTex) {
                    glDeleteTextures(1, &surfaceStagingTex);
                    surfaceStagingTex = 0;
                }
                glGenTextures(1, &surfaceStagingTex);
                glBindTexture(GL_TEXTURE_2D, surfaceStagingTex);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
                checkGL();
                surfaceStagingW = w;
                surfaceStagingH = h;
            }
            glBindImageTexture(0, surfaceStagingTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
            glUseProgram(surfaceStoreProgram);
            glUniform2ui(0, w, h);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, workBuffers[9]);
            glDispatchCompute((w + 15u) / 16u, (h + 15u) / 16u, 1u);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            checkGL();
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);

            glGenTextures(1, &eglTex);
            texGuard.tex = eglTex;
            glBindTexture(GL_TEXTURE_2D, eglTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            hwExt.imageTargetTexture2D(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg));
            checkGL();
            glBindTexture(GL_TEXTURE_2D, 0);

            glBindFramebuffer(GL_FRAMEBUFFER, surfaceFbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, eglTex, 0);
            const GLenum fbStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            if (fbStatus != GL_FRAMEBUFFER_COMPLETE) {
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                while (glGetError() != GL_NO_ERROR) {}
                throw GpuCapabilityLimitError("GLES AHardwareBuffer FBO attachment incomplete");
            }
            glViewport(0, 0, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            glDisable(GL_BLEND);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_CULL_FACE);
            glUseProgram(surfaceBlitProgram);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, surfaceStagingTex);
            const GLint srcLoc = glGetUniformLocation(surfaceBlitProgram, "uSrcTex");
            if (srcLoc >= 0) glUniform1i(srcLoc, 0);
            glBindVertexArray(surfaceVao);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindVertexArray(0);
            glBindTexture(GL_TEXTURE_2D, 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            checkGL();
        } else {
            glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
            glBindTexture(GL_TEXTURE_2D, 0);
        }

        glFlush();
        if (hwExt.hasFenceSync) {
            GlesEglSync sync = hwExt.createSync(display, kEglSyncFenceKhr, nullptr);
            if (sync) {
                hwExt.clientWaitSync(display, sync, kEglSyncFlushCommandsBitKhr, kEglForeverKhr);
                hwExt.destroySync(display, sync);
            } else {
                glFinish();
            }
        } else {
            glFinish();
        }
        checkGL();
    }
#else
    void writeSurfaceRgba8FromSsbo(int, uint32_t, uint32_t, const GpuSurfaceDesc&, GpuRenderStatsRequest*) {
        throw GpuCapabilityLimitError("GLES AHardwareBuffer surface output is only supported on Android");
    }
#endif // __ANDROID__
    void clearStickyErrors() {
        Binding binding(display, surface, context);
        if (binding.bound) {
            while (glGetError() != GL_NO_ERROR) {}
        }
    }
    void setLut(const std::shared_ptr<LUT3D>& lut) {
        glActiveTexture(GL_TEXTURE0);
        if (lut && cachedLut != lut) {
            cachedLut.reset();
            if (lut->getSize() > textureLimit) throw GpuCapabilityLimitError("LUT exceeds device texture limit");
            if (!texture) glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_3D, texture);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
            const auto data = buildLutTextureDataRGBA(*lut);
            const int size = lut->getSize();
            if (!validGlesLut3DContract(*lut, textureLimit, data.size())) {
                throw std::runtime_error("LUT texture contract invalid");
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, GlesPhotoPixelContract::kLutUnpackAlignment);
            glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA32F, size, size, size, 0, GL_RGBA, GL_FLOAT, data.data());
            checkGL(); cachedLut = lut;
        }
        glBindTexture(GL_TEXTURE_3D, texture);
        glUniform1i(uniform("useLut"), lut ? 1 : 0);
        if (lut) {
            glUniform1i(uniform("inputIsSRGB"), lut->inputTransfer() == LUTTransfer::SRGB);
            glUniform1i(uniform("inputIsFLog"), lut->inputTransfer() == LUTTransfer::FLog);
            glUniform1i(uniform("outputIsLog"), lut->outputTransfer() != LUTTransfer::Display);
            glUniform1i(uniform("outputIsFLog"), lut->outputTransfer() == LUTTransfer::FLog);
            glUniform1i(uniform("lutSize"), lut->getSize());
            auto low = lut->domainMin(), high = lut->domainMax();
            glUniform3f(uniform("domainMin"), low.r, low.g, low.b);
            glUniform3f(uniform("domainMax"), high.r, high.g, high.b);
        }
    }

    void bands(const GpuSourceSpan& input, uint32_t width, uint32_t height, int stage, ImageData* output, int evalPhase = 0) {
        glUseProgram(program);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, curveUbo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 1, dcpUbo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 2, colorScienceUbo);
        const PhotoBands plan(input.width, input.height, width, height, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t sourceRowBytes = static_cast<size_t>(input.width) * sizeof(RGB);
        const size_t outputRowBytes = static_cast<size_t>(width) * sizeof(RGB);
        sizeUniform("sourceSize", input.width, input.height);
        sizeUniform("destinationSize", width, height);
        for (uint32_t row = 0; row < height;) {
            const auto band = plan.at(row);
            const auto rows = band.rows, first = band.first, last = band.last;
            upload(input.pixels + size_t(first) * input.width, size_t(last - first + 1) * sourceRowBytes);
            const auto bytes = size_t(rows) * outputRowBytes;
            if (output) allocate(2, bytes);
            dispatch(0, output ? 2 : 1, size_t(rows) * width, first, row, output ? 0 : row * width, stage, evalPhase);
            if (output) read(output->pixels.data() + size_t(row) * width, bytes);
            row += rows;
        }
    }
    void bands(const ImageData& input, uint32_t width, uint32_t height, int stage, ImageData* output, int evalPhase = 0) {
        bands(GpuSourceSpan::fromImageData(input), width, height, stage, output, evalPhase);
    }

    void spatialBands(const ImageData& input, ImageData& output, SpatialGpuParams spTemplate, uint32_t halo,
                      const std::vector<float>* fieldData) {
        glUseProgram(spatialProgram);
        uploadField(fieldData);
        ensureDummyAux();
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            const uint32_t bandRows = band.last - band.first + 1u;
            upload(input.pixels.data() + size_t(band.first) * w, size_t(bandRows) * rowBytes);
            const size_t dstBytes = size_t(band.rows) * rowBytes;
            allocate(2, dstBytes);
            auto sp = spTemplate;
            sp.width = w; sp.height = h;
            sp.rowOffset = row; sp.rows = band.rows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;
            dispatchSpatial(sp, 0, 2, 5);
            read(output.pixels.data() + size_t(row) * w, dstBytes);
            row += band.rows;
        }
    }

    void spatialTextureBands(const ImageData& input, ImageData& output, float sigma, float strength) {
        glUseProgram(spatialProgram);
        uploadField(nullptr);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        SpatialGpuParams spBase{};
        spBase.strength = strength;
        fillSpatialGaussianWeights(sigma, 12, spBase);
        const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, spBase.radius);
            const uint32_t bandRows = band.last - band.first + 1u;
            const size_t bandBytes = size_t(bandRows) * rowBytes;
            upload(input.pixels.data() + size_t(band.first) * w, bandBytes);
            allocate(5, bandBytes);
            auto spH = spBase;
            spH.width = w; spH.height = h;
            spH.rowOffset = band.first; spH.rows = bandRows;
            spH.srcRowOffset = band.first; spH.auxRowOffset = band.first;
            spH.bandDims[0] = bandRows; spH.bandDims[1] = bandRows;
            spH.stage = static_cast<uint32_t>(SpatialKernel::TextureBlurH);
            dispatchSpatial(spH, 0, 5, 0);

            const size_t dstBytes = size_t(band.rows) * rowBytes;
            allocate(2, dstBytes);
            auto spV = spH;
            spV.rowOffset = row; spV.rows = band.rows;
            spV.stage = static_cast<uint32_t>(SpatialKernel::TextureApplyV);
            dispatchSpatial(spV, 0, 2, 5);
            read(output.pixels.data() + size_t(row) * w, dstBytes);
            row += band.rows;
        }
    }

    void spatialSharpenV2Bands(const ImageData& input, ImageData& output, float amount,
                               const SharpenV2Options& opts, bool unbounded = false) {
        glUseProgram(spatialProgram);
        uploadField(nullptr);
        const uint32_t w = static_cast<uint32_t>(input.width);
        const uint32_t h = static_cast<uint32_t>(input.height);
        const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
        SpatialGpuParams spSharp{};
        fillSpatialSharpenV2Params(amount, opts, spSharp, unbounded);
        fillSpatialGaussianWeights(radius, 9, spSharp);
        const uint32_t rMask = opts.masking > 0.0f
            ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * radius)), 1, 5))
            : 0u;
        const uint32_t halo = rMask + std::max(spSharp.radius, 1u) + 1u;
        const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
        for (uint32_t row = 0; row < h;) {
            const auto band = plan.at(row, halo);
            const uint32_t bandRows = band.last - band.first + 1u;
            const size_t bandBytes = size_t(bandRows) * rowBytes;
            upload(input.pixels.data() + size_t(band.first) * w, bandBytes);
            allocate(5, bandBytes);
            allocate(6, bandBytes);
            auto sp = spSharp;
            sp.width = w; sp.height = h;
            sp.rowOffset = band.first; sp.rows = bandRows;
            sp.srcRowOffset = band.first; sp.auxRowOffset = band.first;
            sp.bandDims[0] = bandRows; sp.bandDims[1] = bandRows;

            sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepH);
            dispatchSpatial(sp, 0, 5, 0);
            sp.stage = static_cast<uint32_t>(SpatialKernel::SharpenPrepV);
            dispatchSpatial(sp, 5, 6, 5);
            int auxSlot = 6;
            auto spApply = sp;
            if (rMask > 0u) {
                auto spMask = sp;
                fillSpatialGaussianWeights(0.5f * radius, 5, spMask);
                spMask.stage = static_cast<uint32_t>(SpatialKernel::SharpenMaskH);
                dispatchSpatial(spMask, 6, 5, 6);
                auxSlot = 5;
                spApply = spMask;
            }
            const size_t dstBytes = size_t(band.rows) * rowBytes;
            allocate(2, dstBytes);
            spApply.rowOffset = row; spApply.rows = band.rows;
            spApply.stage = static_cast<uint32_t>(SpatialKernel::SharpenApply);
            dispatchSpatial(spApply, 0, 2, auxSlot);
            read(output.pixels.data() + size_t(row) * w, dstBytes);
            row += band.rows;
        }
    }

    void ensureAnalogTransferPrograms() {
        if (!analogUploadProgram) analogUploadProgram = makeProgram("analog_upload", kAnalogUploadShader, &programCacheStats);
        if (!analogReadbackProgram) analogReadbackProgram = makeProgram("analog_readback", kAnalogReadbackShader, &programCacheStats);
    }

    void copySsboToAnalogTexture(int srcSlot, GLuint tex, uint32_t w, uint32_t h) {
        ensureAnalogTransferPrograms();
        const size_t count = static_cast<size_t>(w) * h;
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
        glUseProgram(analogUploadProgram);
        glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[srcSlot]);
        glUniform1ui(glGetUniformLocation(analogUploadProgram, "width"), w);
        glUniform1ui(glGetUniformLocation(analogUploadProgram, "rowOffset"), 0u);
        glUniform1ui(glGetUniformLocation(analogUploadProgram, "pixelCount"), static_cast<GLuint>(count));
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
        checkGL();
    }

    void copyAnalogTextureToSsbo(GLuint tex, int dstSlot, uint32_t w, uint32_t h) {
        ensureAnalogTransferPrograms();
        const size_t count = static_cast<size_t>(w) * h;
        if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
        allocate(dstSlot, count * sizeof(RGB));
        glUseProgram(analogReadbackProgram);
        glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[dstSlot]);
        glUniform1ui(glGetUniformLocation(analogReadbackProgram, "width"), w);
        glUniform1ui(glGetUniformLocation(analogReadbackProgram, "rowOffset"), 0u);
        glUniform1ui(glGetUniformLocation(analogReadbackProgram, "pixelCount"), static_cast<GLuint>(count));
        glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checkGL();
    }

    GLuint createAnalogTexture(int w, int h) {
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
        const GLenum err = glGetError();
        glBindTexture(GL_TEXTURE_2D, 0);
        if (err != GL_NO_ERROR) {
            glDeleteTextures(1, &tex);
            if (err == GL_OUT_OF_MEMORY) throw std::bad_alloc();
            throw GlesFailure(err);
        }
        return tex;
    }

    void uploadAnalogTexture(GLuint tex, const ImageData& src) {
        ensureAnalogTransferPrograms();
        const uint32_t w = static_cast<uint32_t>(src.width);
        const uint32_t h = static_cast<uint32_t>(src.height);
        const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
        glUseProgram(analogUploadProgram);
        glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
        glUniform1ui(glGetUniformLocation(analogUploadProgram, "width"), w);
        for (uint32_t row = 0; row < h;) {
            checkProcessingCancellation();
            const auto band = plan.at(row);
            const size_t count = static_cast<size_t>(band.rows) * w;
            if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
            upload(src.pixels.data() + static_cast<size_t>(row) * w, static_cast<size_t>(band.rows) * rowBytes);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[0]);
            glUniform1ui(glGetUniformLocation(analogUploadProgram, "rowOffset"), row);
            glUniform1ui(glGetUniformLocation(analogUploadProgram, "pixelCount"), static_cast<GLuint>(count));
            glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
            glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
            checkGL();
            row += band.rows;
        }
    }

    void readAnalogTexture(GLuint tex, ImageData& dst) {
        ensureAnalogTransferPrograms();
        const uint32_t w = static_cast<uint32_t>(dst.width);
        const uint32_t h = static_cast<uint32_t>(dst.height);
        const PhotoBands plan(w, h, w, h, std::min(activeBandLimit, blockLimit), dispatchLimit);
        const size_t rowBytes = static_cast<size_t>(w) * sizeof(RGB);
        glUseProgram(analogReadbackProgram);
        glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
        glUniform1ui(glGetUniformLocation(analogReadbackProgram, "width"), w);
        for (uint32_t row = 0; row < h;) {
            checkProcessingCancellation();
            const auto band = plan.at(row);
            const size_t count = static_cast<size_t>(band.rows) * w;
            if (count > dispatchLimit) throw GpuCapabilityLimitError("Dispatch exceeds device limit");
            const size_t bytes = static_cast<size_t>(band.rows) * rowBytes;
            allocate(2, bytes);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[2]);
            glUniform1ui(glGetUniformLocation(analogReadbackProgram, "rowOffset"), row);
            glUniform1ui(glGetUniformLocation(analogReadbackProgram, "pixelCount"), static_cast<GLuint>(count));
            glDispatchCompute(static_cast<GLuint>((count + kWorkgroup - 1) / kWorkgroup), 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checkGL();
            read(dst.pixels.data() + static_cast<size_t>(row) * w, bytes);
            row += band.rows;
        }
    }
};

GlesPhotoRenderer::GlesPhotoRenderer() = default;
GlesPhotoRenderer::~GlesPhotoRenderer() = default;

GpuRenderOutcome GlesPhotoRenderer::renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    try {
        (void)renderImpl(input, inputSpace, params, width, height, revision, output, outcome);
    } catch (const std::bad_alloc& error) {
        outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
    }
    return outcome;
}

GpuRenderOutcome GlesPhotoRenderer::renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, const GpuSurfaceDesc& surface, GpuRenderStatsRequest* stats,
    uint64_t decodeRevision) {
    lastReport_ = {};
    if (surface.kind != GpuSurfaceKind::AndroidHardwareBuffer || !surface.nativeHandle ||
        surface.width == 0u || surface.height == 0u || surface.pixelFormat != 1u) {
        return {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "Target GPU surface is unsupported by GLES"};
    }
    RenderParams effective = params;
    effective.gpuSurface = &surface;
    effective.gpuStats = stats;
    effective.directOutBuffer = nullptr;
    effective.outputTarget = RenderOutputTarget::GpuSurface;
    effective.outputFormat = RenderOutputFormat::RGBA8;
    ImageData unused;
    return renderWithOutcome(input, inputSpace, effective, surface.width, surface.height, decodeRevision, unused);
}

GpuRenderOutcome GlesPhotoRenderer::renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output);
}

bool GlesPhotoRenderer::render(const ImageData& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output) {
    GpuRenderOutcome outcome;
    return renderImpl(GpuSourceSpan::fromImageData(input), inputSpace, params, width, height, revision, output, outcome);
}

bool GlesPhotoRenderer::fitsDefaultResidentBudget(uint32_t width, uint32_t height) noexcept {
    if (width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX) {
        return false;
    }
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (pixels > static_cast<uint64_t>(INT32_MAX)) {
        return false;
    }
    const GpuMemoryBudget budget = resolveAndroidGlesMemoryBudget(0u, kPhotoTileBytes);
    const uint64_t rgbBytes = pixels * sizeof(RGB);
    if (isMobileBudgetSource(budget.source)) {
        return budget.residentBudgetBytes > 0u &&
            rgbBytes <= budget.legacyResidentBufferBytes &&
            rgbBytes * 3u <= budget.residentBudgetBytes;
    }
    return rgbBytes <= kCacheBytes;
}

bool GlesPhotoRenderer::fitsResidentBudget(uint32_t width, uint32_t height) const noexcept {
    if (!fitsDefaultResidentBudget(width, height)) {
        return false;
    }
    if (!impl_) return true;
    const uint64_t pixels = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    const GpuMemoryBudget budget = resolveAndroidGlesMemoryBudget(impl_->blockLimit, kPhotoTileBytes);
    const size_t maxResBytes = static_cast<size_t>(
        std::min<uint64_t>(budget.legacyResidentBufferBytes, impl_->blockLimit));
    const uint64_t rgbBytes = pixels * sizeof(RGB);
    if (isMobileBudgetSource(budget.source) &&
        (budget.residentBudgetBytes == 0u || rgbBytes * 3u > budget.residentBudgetBytes)) {
        return false;
    }
    return pixels <= impl_->dispatchLimit && rgbBytes <= maxResBytes;
}

bool GlesPhotoRenderer::isReadyForQuery() const noexcept {
    return impl_ != nullptr || (!initUnavailable_ && retry_.ready(glesRetryNow()));
}

int GlesPhotoRenderer::maxTextureDimension() const noexcept {
    return impl_ ? static_cast<int>(impl_->maxTexture2D) : 0;
}

void* GlesPhotoRenderer::glesDisplayHandle() const noexcept {
    return (impl_ && impl_->display != EGL_NO_DISPLAY) ? static_cast<void*>(impl_->display) : nullptr;
}

void* GlesPhotoRenderer::glesContextHandle() const noexcept {
    return (impl_ && impl_->context != EGL_NO_CONTEXT) ? static_cast<void*>(impl_->context) : nullptr;
}

void* GlesPhotoRenderer::glesSurfaceHandle() const noexcept {
    return (impl_ && impl_->surface != EGL_NO_SURFACE) ? static_cast<void*>(impl_->surface) : nullptr;
}

void GlesPhotoRenderer::releaseSourceCache() noexcept {
    if (impl_) {
        try {
            impl_->releaseSourceCache();
        } catch (...) {
            impl_->cachedMode = Impl::CacheMode::None;
            impl_->cachedRevision = 0;
        }
    }
}

void GlesPhotoRenderer::releaseWorkspace() noexcept {
    if (impl_) {
        try {
            impl_->releaseWorkspace();
        } catch (...) {
        }
    }
}

uint64_t GlesPhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0u;
}

uint64_t GlesPhotoRenderer::readbackCount() const noexcept {
    return impl_ ? impl_->readbacks : 0u;
}

bool GlesPhotoRenderer::lastRenderResident() const noexcept {
    return impl_ ? impl_->lastResident : false;
}

GpuExecutionReport GlesPhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

size_t GlesPhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->sourceCacheBytes() : 0u;
}

size_t GlesPhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheHits() const noexcept {
    return impl_ ? impl_->programCacheStats.hits : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheMisses() const noexcept {
    return impl_ ? impl_->programCacheStats.misses : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheWrites() const noexcept {
    return impl_ ? impl_->programCacheStats.writes : 0u;
}

uint64_t GlesPhotoRenderer::programBinaryCacheFallbacks() const noexcept {
    return impl_ ? impl_->programCacheStats.fallbacks : 0u;
}

void GlesPhotoRenderer::resetProgramBinaryCacheStats() noexcept {
    if (impl_) {
        impl_->programCacheStats = {};
    }
}

bool GlesPhotoRenderer::renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
    const RenderParams& params, uint32_t width, uint32_t height, uint64_t revision, ImageData& output,
    GpuRenderOutcome& outcome) {
    outcome = {};
    lastReport_ = {};
    const bool analogActive = params.analog.active();
    const bool suppressBaseLook = params.analog.filmEnabled;
    if (!suppressBaseLook && params.lut && params.lut->requiresCPU()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, "LUT requires CPU evaluation"};
        return false;
    }
    const bool useDcp = !suppressBaseLook && params.dcp && params.lutStrength > 0.0f;
    const bool useLut = !suppressBaseLook && params.lut && params.lutStrength > 0.0f;
    if (useDcp && useLut) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Cannot combine DCP look and 3D LUT in GLES pass"};
        return false;
    }
    if (!input.pixels || input.width <= 0 || input.height <= 0 || width == 0 || height == 0 ||
        width > INT32_MAX || height > INT32_MAX || uint64_t(width) * height > INT32_MAX ||
        input.pixelCount != size_t(input.width) * input.height ||
        !params.validForGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "Image dimensions or parameters exceed OpenGL ES limits"};
        return false;
    }
    if (analogActive && !analogSupportsGlesGpu()) {
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
            "RawLab Analog OpenGL ES 3.1 backend is unavailable"};
        return false;
    }
    if (!impl_ && !retry_.ready(glesRetryNow())) {
        if (initUnavailable_) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "OpenGL ES 3.1 unavailable (retry cooldown)" : lastInitError_};
        } else {
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::Cooldown,
                lastInitError_.empty() ? "OpenGL ES device recovery cooldown" : lastInitError_};
        }
        return false;
    }
    bool initializing = !impl_;
    try {
        if (!impl_) { impl_ = std::make_unique<Impl>(); impl_->initialize(); }
        initializing = false;
        auto& context = *impl_;
        Binding binding(context.display, context.surface, context.context);
        if (!binding.bound) throw EglFailure(binding.error);
        checkProcessingCancellation();
        const int pw = input.width;
        const int ph = input.height;
        const uint32_t upw = static_cast<uint32_t>(pw);
        const uint32_t uph = static_cast<uint32_t>(ph);
        const ColorConverter::Matrix3x3 toSrgb = params.hasCustomToSrgb
            ? params.customToSrgb
            : ColorConverter::getConversionMatrix(inputSpace, ColorSpace::sRGB);
        const float exposure = std::exp2(params.exposureEV) * params.brightness;

        const bool defringeActive = params.defringe.active();
        const bool dehazeActive = params.atmosphere.dehaze != 0.0f;
        const bool clarityActive = params.atmosphere.clarity != 0.0f;
        const bool textureActive = params.atmosphere.texture != 0.0f;
        const bool sharpenV2Active = params.sharpening > 0.0f && params.sharpenV2.luminanceV2;
        const bool doGeom = params.applyGeometryOnGpu && params.geometry.active();
        const bool doOutSharpen = params.applyOutputSharpeningOnGpu && params.outputSharpening != OutputSharpening::Off;
        const bool doSurface = params.gpuSurface != nullptr;
        const bool doDirect = !doSurface && params.directOutBuffer != nullptr;
        const uint32_t directChannels = (doSurface || params.outputFormat == RenderOutputFormat::RGBA8) ? 4u : 3u;
        if (doSurface) {
#ifdef __ANDROID__
            const auto* gs = params.gpuSurface;
            if (gs->kind != GpuSurfaceKind::AndroidHardwareBuffer || !gs->nativeHandle ||
                gs->width != width || gs->height != height || gs->pixelFormat != 1u) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Target GPU surface descriptor is unsupported by GLES"};
                return false;
            }
            if (!context.hwExt.supported) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "GLES AHardwareBuffer EGLImage extensions unavailable"};
                return false;
            }
            if (context.tex2DLimit <= 0 || static_cast<GLint>(width) > context.tex2DLimit ||
                static_cast<GLint>(height) > context.tex2DLimit) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "GPU surface dimensions exceed GLES max texture size"};
                return false;
            }
#else
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "GLES AHardwareBuffer surface output is only supported on Android"};
            return false;
#endif
        }
        const bool otherNativeFilters = defringeActive || params.atmosphere.active() || sharpenV2Active ||
            params.effects.active() || params.filmOptics.active() || params.chromaDenoise != 0 ||
            params.noiseReduction > 0 || params.sharpening > 0 || params.preserveSourceResolution ||
            params.roiMap.active();
        const bool nativeFilters = otherNativeFilters || analogActive;

        const GpuMemoryBudget glesBudget = resolveAndroidGlesMemoryBudget(context.blockLimit, kPhotoTileBytes);
        const bool hasMobileBudget = isMobileBudgetSource(glesBudget.source);
        const size_t maxResBytes = static_cast<size_t>(
            std::min<uint64_t>(glesBudget.legacyResidentBufferBytes, context.blockLimit));
        const size_t bandLimitBytes = static_cast<size_t>(
            std::min<uint64_t>(glesBudget.bandBudgetBytes, context.blockLimit));
        const size_t maxBufBytes = static_cast<size_t>(
            std::min<uint64_t>(glesBudget.maxBufferBytes, context.blockLimit));
        context.activeResidentLimit = maxResBytes;
        context.activeBandLimit = bandLimitBytes > 0u ? bandLimitBytes : std::min(kPhotoTileBytes, context.blockLimit);
        context.activeMaxBufferLimit = maxBufBytes > 0u ? maxBufBytes : context.blockLimit;

        if (analogActive) {
            constexpr uint64_t kAnalogGlesMaxRgbBytes = 192ull * 1024ull * 1024ull;
            const uint64_t analogBudget = hasMobileBudget
                ? std::min<uint64_t>(kAnalogGlesMaxRgbBytes, glesBudget.residentBudgetBytes / 3u)
                : kAnalogGlesMaxRgbBytes;
            const uint64_t analogBytes = static_cast<uint64_t>(upw) * static_cast<uint64_t>(uph) * sizeof(RGB);
            if ((context.maxTexture2D > 0 && (pw > context.maxTexture2D || ph > context.maxTexture2D)) ||
                analogBytes > analogBudget) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Image exceeds OpenGL ES RawLab Analog texture or memory budget"};
                return false;
            }
        }
        auto mapAnalogGpuError = [&](RenderStatus st, const char* stageName) -> bool {
            if (st == RenderStatus::Ok) return true;
            if (st == RenderStatus::Cancelled) {
                outcome = {GpuFailureKind::Cancelled, GpuBackendFault::None, "Cancelled"};
                return false;
            }
            if (st == RenderStatus::LicenseRequired) {
                outcome = {GpuFailureKind::LicenseRequired, GpuBackendFault::None, "RawLab Analog license required"};
                return false;
            }
            if (st == RenderStatus::OutOfMemory) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, stageName};
                return false;
            }
            if (st == RenderStatus::Unsupported) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, stageName};
                return false;
            }
            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError, stageName};
            return false;
        };

        const size_t srcPixels = input.pixelCount;
        const size_t srcBytes = srcPixels * sizeof(RGB);
        const size_t dstPixels = static_cast<size_t>(width) * height;
        const size_t dstBytes = dstPixels * sizeof(RGB);
        uint32_t geomOutW = upw, geomOutH = uph;
        if (doGeom) {
            const auto geomSize = geometryOutputSize(pw, ph, params.geometry);
            if (geomSize.first <= 0 || geomSize.second <= 0) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Invalid geometry output dimensions"};
                return false;
            }
            geomOutW = static_cast<uint32_t>(geomSize.first);
            geomOutH = static_cast<uint32_t>(geomSize.second);
        }
        const size_t geomPixels = static_cast<size_t>(geomOutW) * geomOutH;
        const size_t geomBytes = geomPixels * sizeof(RGB);
        const size_t directBytes = (doDirect || doSurface) ? dstPixels * directChannels : 0u;
        const size_t directWords = (directBytes + 3u) >> 2u;
        bool plannedResidentAllowed = true;
        uint32_t plannedBandRows = 0;
        uint32_t plannedHaloRows = 0;
        if (hasMobileBudget) {
            const bool needsResizeStage = (geomOutW != width || geomOutH != height);
            const GpuStageSet stages = photoGpuStages(params, needsResizeStage);
            const GpuPlanSize planSize{
                upw, uph, upw, uph, geomOutW, geomOutH, width, height,
                static_cast<uint32_t>(params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : 0),
                static_cast<uint32_t>(params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : 0)
            };
            const GpuExecutionPlan glesPlan = planGpuExecution(stages, planSize, glesBudget);
            lastReport_.planned = true;
            lastReport_.plannedTier = glesPlan.tier;
            lastReport_.retries = 0;
            lastReport_.workWidth = glesPlan.workWidth;
            lastReport_.workHeight = glesPlan.workHeight;
            lastReport_.plannedPeakBytes = glesPlan.plannedPeakBytes;
            lastReport_.budgetBytes = glesBudget.residentBudgetBytes;
            plannedBandRows = glesPlan.bandRows;
            plannedHaloRows = glesPlan.haloRows;
            if (glesPlan.tier == GpuExecutionTier::Unsupported || bandLimitBytes == 0u) {
                if (context.cachedMode != Impl::CacheMode::None) {
                    context.releaseSourceCache();
                }
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Image exceeds GLES GPU memory budget"};
                return false;
            }
            plannedResidentAllowed = (glesPlan.tier == GpuExecutionTier::Resident);
        }
        const bool fullResident = plannedResidentAllowed &&
            srcBytes <= maxResBytes && dstBytes <= maxResBytes &&
            srcPixels <= context.dispatchLimit && dstPixels <= context.dispatchLimit &&
            (!doGeom || (geomBytes <= maxResBytes && geomPixels <= context.dispatchLimit)) &&
            (!(doDirect || doSurface) || (directWords * sizeof(uint32_t) <= maxResBytes && directWords <= context.dispatchLimit));
        if (!hasMobileBudget) {
            lastReport_.planned = true;
            lastReport_.plannedTier = fullResident ? GpuExecutionTier::Resident : GpuExecutionTier::Banded;
            lastReport_.retries = 0;
            lastReport_.workWidth = upw;
            lastReport_.workHeight = uph;
            lastReport_.plannedPeakBytes = fullResident
                ? static_cast<uint64_t>(srcBytes + dstBytes)
                : static_cast<uint64_t>(context.activeBandLimit);
            lastReport_.budgetBytes = static_cast<uint64_t>(maxResBytes);
        }
        if (!fullResident && hasMobileBudget && context.cachedMode != Impl::CacheMode::None) {
            context.releaseSourceCache();
        }
        if (doSurface && !fullResident) {
            outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                "GLES GPU surface output exceeds resident SSBO capacity"};
            return false;
        }
        // 非常驻时前段线性阶段（污点修复、局部蒙版）走 T2 主机分带（#933 G4），不再拒绝。
        const bool hasPreLook = params.hasPreLookLinearStages();
        const bool useGpuBasicField = fullResident && params.computeBasicToneFieldOnGpu &&
            params.basicV3 && params.basicTone.active();
        bool cpuFallbackBasicField = !fullResident && !hasPreLook && params.computeBasicToneFieldOnGpu &&
            params.basicV3 && params.basicTone.active();
        std::shared_ptr<const BasicToneV3Field> fallbackBasicFieldPtr;
        RenderParams effectiveParams = params;
        if (cpuFallbackBasicField) {
            const RGB expWB(
                params.basicToneGpuUnitWB.r * params.basicToneGpuScalarExposure,
                params.basicToneGpuUnitWB.g * params.basicToneGpuScalarExposure,
                params.basicToneGpuUnitWB.b * params.basicToneGpuScalarExposure);
            const int diagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : pw;
            const int diagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : ph;
            const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
            fallbackBasicFieldPtr = std::make_shared<BasicToneV3Field>(
                (params.basicToneGpuAfterCalibration && prepCal.active)
                    ? buildBasicToneV3Field(input.pixels, pw, ph, toSrgb, expWB,
                        +[](const RGB& linear, const void* ctx) -> RGB {
                            return applyCameraCalibrationPixel(
                                linear, *static_cast<const PreparedCameraCalibration*>(ctx));
                        }, &prepCal, diagW, diagH)
                    : buildBasicToneV3Field(input.pixels, pw, ph, toSrgb, expWB, diagW, diagH));
            effectiveParams.basicToneField = fallbackBasicFieldPtr;
            if (params.basicToneFieldBuildCounter) ++(*params.basicToneFieldBuildCounter);
        }

        if (fullResident && (nativeFilters || doGeom || doOutSharpen || doDirect || doSurface || useGpuBasicField || hasPreLook)) {
            if (revision == 0 || context.cachedMode != Impl::CacheMode::RawSource ||
                context.cachedRevision != revision || context.cachedWidth != upw || context.cachedHeight != uph) {
                context.cachedMode = Impl::CacheMode::None;
                context.cachedRevision = 0;
                context.allocate(1, srcBytes);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(srcBytes), input.pixels);
                checkGL();
                ++context.sourceUploads;
                if (revision != 0) {
                    context.cachedMode = Impl::CacheMode::RawSource;
                    context.cachedRevision = revision;
                    context.cachedWidth = upw;
                    context.cachedHeight = uph;
                }
            }
        }

        glUseProgram(context.program);
        context.matrixUniform("toSrgb", toSrgb);
        context.matrixUniform("toFGamut", photoLUTInputMatrix(params.lut ? params.lut->inputTransfer() : LUTTransfer::FLog2));
        glUniform3f(context.uniform("exposureWB"),
            exposure * params.relativeWB.r, exposure * params.relativeWB.g, exposure * params.relativeWB.b);
        glUniform1f(context.uniform("strength"), params.lutStrength);
        glUniform4f(context.uniform("tone"), std::clamp(params.contrast, 0.f, 2.f), std::clamp(params.saturation, 0.f, 2.f),
            std::clamp(params.highlights, -1.f, 1.f), std::clamp(params.shadows, -1.f, 1.f));
        glUniform1f(context.uniform("curve"), params.toneCurve);
        CurveUbo ubo{};
        const auto custom = toneCurveGpuParameters(params.customCurve);
        ubo.curveCounts[0] = custom.count;
        if (custom.count) {
            std::memcpy(&ubo.curveRanges[0], custom.ranges, sizeof(custom.ranges));
            std::memcpy(&ubo.curveTangents[0], custom.tangents, sizeof(custom.tangents));
        }
        for (size_t ch = 0; ch < 3; ++ch) {
            const auto chParams = toneCurveGpuParameters(params.channelCurves[ch]);
            ubo.curveCounts[ch + 1] = chParams.count;
            if (chParams.count) {
                const size_t base = (ch + 1) * 32;
                std::memcpy(&ubo.curveRanges[base], chParams.ranges, sizeof(chParams.ranges));
                std::memcpy(&ubo.curveTangents[base], chParams.tangents, sizeof(chParams.tangents));
            }
        }
        ubo.curveFlags[0] = params.curveApplyToLuminosity ? 1u : 0u;
        const auto parametric = toneCurveParametricGpuParameters(params.parametricCurve);
        ubo.curveFlags[1] = parametric.active;
        ubo.curveFlags[2] = params.displayInput ? 1u : 0u;
        const uint32_t targetGamut = static_cast<uint32_t>(targetGamutFromExportColorSpace(params.exportColorSpace));
        ubo.curveFlags[3] = (usesSceneGamutCompression(params.processingVersion) ? 1u : 0u) |
                            ((targetGamut & 3u) << 1u);
        std::memcpy(ubo.parametricAmps, parametric.amps, sizeof(parametric.amps));
        std::memcpy(ubo.parametricSplits, parametric.splits, sizeof(parametric.splits));
        glBindBuffer(GL_UNIFORM_BUFFER, context.curveUbo);
        const bool anyCurve = ubo.curveCounts[0] || ubo.curveCounts[1] || ubo.curveCounts[2] || ubo.curveCounts[3];
        glBufferSubData(GL_UNIFORM_BUFFER, 0, anyCurve ? sizeof(CurveUbo) : 64, &ubo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
        const ColorScienceGpuParams csUbo = colorScienceGpuParameters(params);
        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csUbo);
        glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
        glUniform1i(context.uniform("hslActive"), params.hsl.active());
        glUniform3f(context.uniform("toneControls"),
            params.toneControls.blackPoint, params.toneControls.whitePoint, params.toneControls.vibrance);
        float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(params.roiMap, roiRect);
        const auto grading = colorGradingParameters(params.colorGrading);
        const float coefficients[16] = {
            grading.coefficients[0].r, grading.coefficients[0].g, grading.coefficients[0].b, grading.luminance[0],
            grading.coefficients[1].r, grading.coefficients[1].g, grading.coefficients[1].b, grading.luminance[1],
            grading.coefficients[2].r, grading.coefficients[2].g, grading.coefficients[2].b, grading.luminance[2],
            grading.coefficients[3].r, grading.coefficients[3].g, grading.coefficients[3].b, grading.luminance[3]
        };
        glUniform4fv(context.uniform("colorGrading[0]"), 4, coefficients);
        glUniform4f(context.uniform("colorGradingMix"), grading.blending, grading.balance, roiRect[2], roiRect[3]);
        glUniform4fv(context.uniform("hslHue[0]"), 2, params.hsl.hue.data());
        glUniform4fv(context.uniform("hslSaturation[0]"), 2, params.hsl.saturation.data());
        glUniform4fv(context.uniform("hslLightness[0]"), 2, params.hsl.lightness.data());

        uint32_t gpuFieldW = 1u, gpuFieldH = 1u;
        bool bt = false;
        if (useGpuBasicField && !hasPreLook) {
            context.computeBasicToneFieldGpu(params, 1, upw, uph, toSrgb, revision, gpuFieldW, gpuFieldH);
            glUseProgram(context.program);
            context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
            bt = true;
        } else {
            bt = effectiveParams.basicV3 && effectiveParams.basicTone.active() &&
                effectiveParams.basicToneField && !effectiveParams.basicToneField->empty();
            gpuFieldW = bt ? static_cast<uint32_t>(effectiveParams.basicToneField->width) : 1u;
            gpuFieldH = bt ? static_cast<uint32_t>(effectiveParams.basicToneField->height) : 1u;
            context.setAuxAndDcp(effectiveParams, useDcp);
        }
        glUniform1i(context.uniform("basicV3"), params.basicV3 ? 1 : 0);
        glUniform1i(context.uniform("basicToneActive"), bt ? 1 : 0);
        glUniform2ui(context.uniform("basicFieldSize"), gpuFieldW, gpuFieldH);
        glUniform4f(context.uniform("basicTone"),
            bt ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
            bt ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
            roiRect[0], roiRect[1]);
        context.setLut(useLut ? params.lut : nullptr);

        context.lastResident = false;
        if (nativeFilters || doGeom || doOutSharpen || doDirect || doSurface || hasPreLook) {
            const int diagSrcW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : pw;
            const int diagSrcH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : ph;
            auto failFilter = [&](const char* fallbackMessage, ErrorCode err = ErrorCode::ProcessingError) {
                const auto filterOutcome = lastGpuFilterOutcome();
                if (err == ErrorCode::OutOfMemory || filterOutcome.failure == GpuFailureKind::OutOfMemory) {
                    outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else if (err == ErrorCode::Unsupported || filterOutcome.failure == GpuFailureKind::Unsupported) {
                    outcome = {GpuFailureKind::Unsupported,
                        filterOutcome.fault != GpuBackendFault::None ? filterOutcome.fault : GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                } else {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                        filterOutcome.message.empty() ? fallbackMessage : filterOutcome.message};
                }
                return false;
            };
            if (fullResident) {
                int cur = 1;
                uint32_t curW = upw, curH = uph;
                auto nextSlot = [&]() { return cur == 0 ? 2 : 0; };
                const bool syncHostAtmo = (params.intent != RenderIntent::Preview);
                uint64_t dehazeKey = 0u;
                if (revision != 0u && (dehazeActive || clarityActive)) {
                    dehazeKey = 14695981039346656037ull;
                    dehazeKey = fnvHashVal(dehazeKey, revision);
                    dehazeKey = fnvHashVal(dehazeKey, upw);
                    dehazeKey = fnvHashVal(dehazeKey, uph);
                    dehazeKey = fnvHashVal(dehazeKey, diagSrcW);
                    dehazeKey = fnvHashVal(dehazeKey, diagSrcH);
                    dehazeKey = fnvHashVal(dehazeKey, params.processingVersion);
                    dehazeKey = fnvHashVal(dehazeKey, toSrgb);
                    dehazeKey = fnvHashVal(dehazeKey, exposure);
                    dehazeKey = fnvHashVal(dehazeKey, params.relativeWB);
                    dehazeKey = fnvHashVal(dehazeKey, params.displayInput);
                    dehazeKey = fnvHashVal(dehazeKey, params.calibration);
                    dehazeKey = fnvHashVal(dehazeKey, params.basicV3);
                    dehazeKey = fnvHashVal(dehazeKey, params.basicTone);
                    dehazeKey = fnvHashVal(dehazeKey, params.defringe);
                    dehazeKey = fnvHashVal(dehazeKey, hashLocalMaskStack(params.localMasks));
                    dehazeKey = fnvHashVal(dehazeKey, fnvHashSpotHeal(params.spotHeal));
                    dehazeKey = fnvHashVal(dehazeKey, params.roiMap);
                    dehazeKey = fnvHashVal(dehazeKey, csUbo);
                    dehazeKey = fnvHashVal(dehazeKey, params.lutStrength);
                    const uintptr_t lutPtr = reinterpret_cast<uintptr_t>(params.lut.get());
                    const uintptr_t dcpPtr = reinterpret_cast<uintptr_t>(params.dcp.get());
                    dehazeKey = fnvHashVal(dehazeKey, lutPtr);
                    dehazeKey = fnvHashVal(dehazeKey, dcpPtr);
                    dehazeKey = fnvHashVal(dehazeKey, params.analog.diffusionEnabled);
                    dehazeKey = fnvHashVal(dehazeKey, params.analog.filmEnabled);
                    dehazeKey = fnvHashVal(dehazeKey, targetGamut);
                    if (analogActive) {
                        dehazeKey = fnvHashVal(dehazeKey, params.exifFocal35mm);
                        for (unsigned char ch : params.analog.diffusionJson) dehazeKey = fnvHashVal(dehazeKey, ch);
                        for (unsigned char ch : params.analog.filmJson) dehazeKey = fnvHashVal(dehazeKey, ch);
                    }
                }
                auto applyDehazeResident = [&]() {
                    SpatialGpuParams spDehaze{};
                    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                    spDehaze.strength = params.atmosphere.dehaze;
                    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                    if (params.precomputedDehaze && !params.precomputedDehaze->slope.empty()) {
                        std::vector<float> dehazeData;
                        packDehazeAnalysisBuffer(*params.precomputedDehaze, dehazeData, spDehaze);
                        const int dst = nextSlot();
                        context.runSpatialResident(cur, dst, curW, curH, spDehaze, &dehazeData);
                        cur = dst;
                    } else {
                        GLuint dehazeFieldBuf = 0u;
                        context.runDehazeGpu(cur, curW, curH, diagSrcW, diagSrcH, params.processingVersion,
                            dehazeKey, params.dehazeCache, syncHostAtmo, spDehaze, dehazeFieldBuf);
                        const int dst = nextSlot();
                        context.runSpatialResidentWithBuffer(cur, dst, curW, curH, spDehaze, dehazeFieldBuf);
                        cur = dst;
                    }
                };
                const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                    ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
                auto restorePhotoProgramState = [&]() {
                    glUseProgram(context.program);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
                };
                if (hasPreLook) {
                    // [2] Matrix * exposureWB only (Calibration & BasicToneV3 deferred past SpotHeal [3]).
                    ColorScienceGpuParams csZero = csUbo;
                    csZero.csFlags[0] = 0u;
                    glUseProgram(context.program);
                    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csZero);
                    glUniform1i(context.uniform("basicToneActive"), 0);
                    const bool resizeNow = params.intent == RenderIntent::Preview &&
                        !nativeFilters && !doGeom && (upw != width || uph != height);
                    const uint32_t stage2W = resizeNow ? width : upw;
                    const uint32_t stage2H = resizeNow ? height : uph;
                    const int stage2Kind = resizeNow ? 3 : 2;
                    int dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, stage2W, stage2H, stage2Kind, 1);
                    cur = dst;
                    curW = stage2W;
                    curH = stage2H;

                    if (params.spotHeal.active()) {
                        std::vector<ResolvedSpotHealItem> localResolved;
                        const std::vector<ResolvedSpotHealItem>* resolvedPtr = params.resolvedSpotHeal.get();
                        if (!resolvedPtr || resolvedPtr->size() != params.spotHeal.items.size()) {
                            bool needGuide = false;
                            for (const auto& item : params.spotHeal.items) {
                                if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                                    needGuide = true;
                                    break;
                                }
                            }
                            ImageData linearGuide;
                            if (needGuide && input.pixels != nullptr && input.width > 0 && input.height > 0) {
                                const int longest = std::max(input.width, input.height);
                                const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
                                const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(input.width * gs)));
                                const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(input.height * gs)));
                                linearGuide = downsampleSpotHealGuide(input.pixels, input.width, input.height, gw, gh);
                                const RGB expWB(exposure * params.relativeWB.r,
                                    exposure * params.relativeWB.g, exposure * params.relativeWB.b);
                                for (auto& px : linearGuide.pixels) {
                                    RGB q = ColorConverter::applyMatrix(px, toSrgb);
                                    px = RGB(q.r * expWB.r, q.g * expWB.g, q.b * expWB.b);
                                }
                            }
                            resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
                            resolvedPtr = &localResolved;
                        }
                        const auto packedSpot = packSpotHealGpuDescriptor(
                            curW, curH, params.roiMap, params.spotHeal, *resolvedPtr, params.spotHealAuxPatches.get(),
                            usesSceneGamutCompression(params.processingVersion));
                        if (packedSpot.valid && !packedSpot.items.empty()) {
                            context.ensureSpotHealProgram();
                            const size_t descBytes = packedSpot.descWords.size() * sizeof(uint32_t);
                            const size_t auxBytes = std::max<size_t>(sizeof(float), packedSpot.auxPixels.size() * sizeof(float));
                            if (context.spotHealCacheKey != packedSpot.hash ||
                                context.spotHealCapacities[0] < descBytes ||
                                context.spotHealCapacities[1] < auxBytes) {
                                context.allocateSpotHealBuf(0, descBytes);
                                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(descBytes),
                                    packedSpot.descWords.data());
                                context.allocateSpotHealBuf(1, auxBytes);
                                if (!packedSpot.auxPixels.empty()) {
                                    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
                                        static_cast<GLsizeiptr>(packedSpot.auxPixels.size() * sizeof(float)),
                                        packedSpot.auxPixels.data());
                                } else {
                                    const float dummyZero = 0.0f;
                                    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(float), &dummyZero);
                                }
                                context.spotHealCacheKey = packedSpot.hash;
                            }
                            const size_t fullCount = static_cast<size_t>(curW) * curH;
                            if (packedSpot.items.size() == 1u) {
                                const auto& gi = packedSpot.items[0];
                                dst = nextSlot();
                                context.dispatchSpotHeal(3u, 0u, curW, curH,
                                    gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1,
                                    cur, dst, fullCount);
                                cur = dst;
                            } else {
                                dst = nextSlot();
                                context.dispatchSpotHeal(0u, 0u, curW, curH,
                                    0u, 0u, curW, curH, cur, dst, fullCount);
                                for (size_t k = 0; k < packedSpot.items.size(); ++k) {
                                    const auto& gi = packedSpot.items[k];
                                    const size_t bboxCount = static_cast<size_t>(gi.bboxX1 - gi.bboxX0) *
                                        static_cast<size_t>(gi.bboxY1 - gi.bboxY0);
                                    dst = nextSlot();
                                    context.dispatchSpotHeal(2u, static_cast<uint32_t>(k), curW, curH,
                                        gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1,
                                        cur, dst, bboxCount);
                                    cur = dst;
                                    if (k + 1u < packedSpot.items.size()) {
                                        const int syncDst = nextSlot();
                                        context.dispatchSpotHeal(1u, 0u, curW, curH,
                                            gi.bboxX0, gi.bboxY0, gi.bboxX1, gi.bboxY1,
                                            cur, syncDst, bboxCount);
                                    }
                                }
                            }
                        }
                    }

                    // [4a] Calibration & deferred BasicToneV3 after SpotHeal [3].
                    static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
                    glUseProgram(context.program);
                    context.matrixUniform("toSrgb", idMat);
                    glUniform3f(context.uniform("exposureWB"), 1.0f, 1.0f, 1.0f);

                    if (params.basicToneGpuAfterCalibration) {
                        if ((csUbo.csFlags[0] & 1u) != 0u) {
                            glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csUbo);
                            glUniform1i(context.uniform("basicToneActive"), 0);
                            dst = nextSlot();
                            context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 1);
                            cur = dst;
                        }
                        if (useGpuBasicField) {
                            context.computeBasicToneFieldGpu(params, cur, curW, curH, idMat, 0u, gpuFieldW, gpuFieldH, false);
                            glUseProgram(context.program);
                            context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
                            bt = true;
                        }
                        ColorScienceGpuParams csNoCalib = csUbo;
                        csNoCalib.csFlags[0] = 0u;
                        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
                    } else {
                        if (useGpuBasicField) {
                            context.computeBasicToneFieldGpu(params, cur, curW, curH, idMat, 0u, gpuFieldW, gpuFieldH, false);
                            glUseProgram(context.program);
                            context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
                            bt = true;
                        }
                        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csUbo);
                    }

                    glUniform1i(context.uniform("basicToneActive"), bt ? 1 : 0);
                    glUniform2ui(context.uniform("basicFieldSize"), gpuFieldW, gpuFieldH);
                    glUniform4f(context.uniform("basicTone"),
                        bt ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
                        bt ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
                        roiRect[0], roiRect[1]);

                    if (analogActive || defringeActive || params.localMasks.active()) {
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 1);
                        cur = dst;
                        if (analogActive && params.analog.diffusionEnabled) {
                            ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                            context.copySsboToAnalogTexture(cur, linearTex.id, curW, curH);
                            checkProcessingCancellation();
                            const auto st = runAnalogDiffusionGles(
                                linearTex.id, static_cast<int>(curW), static_cast<int>(curH), diagSrcW, diagSrcH, params.roiMap,
                                params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed")) return false;
                            context.copyAnalogTextureToSsbo(linearTex.id, cur, curW, curH);
                            linearTex.reset();
                            restorePhotoProgramState();
                        }
                        if (defringeActive) {
                            SpatialGpuParams spDefringe{};
                            spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                            fillSpatialDefringeParams(params.defringe, spDefringe);
                            dst = nextSlot();
                            context.runSpatialResident(cur, dst, curW, curH, spDefringe, nullptr);
                            cur = dst;
                        }
                        if (params.localMasks.active()) {
                            context.runLocalMasksResident(cur, nextSlot, curW, curH, params);
                        }
                        if (analogActive && params.analog.filmEnabled) {
                            {
                                ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                                context.copySsboToAnalogTexture(cur, linearTex.id, curW, curH);
                                ScopedGlTexture displayTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                                checkProcessingCancellation();
                                const auto st = runAnalogFilmGles(
                                    linearTex.id, displayTex.id, static_cast<int>(curW), static_cast<int>(curH), diagSrcW, diagSrcH, params.roiMap,
                                    params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                                if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed")) return false;
                                dst = nextSlot();
                                context.copyAnalogTextureToSsbo(displayTex.id, dst, curW, curH);
                                cur = dst;
                            }
                            restorePhotoProgramState();
                            if (targetGamut != 0u) {
                                dst = nextSlot();
                                context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 6);
                                cur = dst;
                            }
                            if (dehazeActive) applyDehazeResident();
                            restorePhotoProgramState();
                            context.setAuxAndDcp(effectiveParams, false);
                            dst = nextSlot();
                            context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
                            cur = dst;
                        } else {
                            restorePhotoProgramState();
                            context.setLut(useLut ? params.lut : nullptr);
                            if (useGpuBasicField) context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
                            else context.setAuxAndDcp(effectiveParams, useDcp);
                            if (dehazeActive) {
                                dst = nextSlot();
                                context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 2);
                                cur = dst;
                                if (useDcp && context.hasDcpInvalid()) {
                                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                                    return false;
                                }
                                applyDehazeResident();
                                context.setAuxAndDcp(effectiveParams, false);
                                dst = nextSlot();
                                context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
                                cur = dst;
                            } else {
                                dst = nextSlot();
                                context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 5);
                                cur = dst;
                                if (useDcp && context.hasDcpInvalid()) {
                                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                                    return false;
                                }
                            }
                        }
                    } else if (dehazeActive) {
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 4);
                        cur = dst;
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                        applyDehazeResident();
                        context.setAuxAndDcp(effectiveParams, false);
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 3);
                        cur = dst;
                    } else {
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, curW, curH, curW, curH, 2, 0);
                        cur = dst;
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                    }
                } else if (analogActive) {
                    // Scheme A physical order on OpenGL ES 3.1 (resident):
                    //   Matrix/Exposure/WB/Calibration/BasicToneV3 -> Hook 1 Diffusion -> Defringe -> Hook 2 Film (or BaseLook).
                    int dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 1);
                    cur = dst;
                    {
                        ScopedGlTexture linearTex(context.createAnalogTexture(pw, ph));
                        context.copySsboToAnalogTexture(cur, linearTex.id, upw, uph);
                        if (params.analog.diffusionEnabled) {
                            checkProcessingCancellation();
                            const auto st = runAnalogDiffusionGles(
                                linearTex.id, pw, ph, diagSrcW, diagSrcH, params.roiMap,
                                params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed")) return false;
                            if (defringeActive || !params.analog.filmEnabled) {
                                context.copyAnalogTextureToSsbo(linearTex.id, cur, upw, uph);
                            }
                        }
                        if (defringeActive) {
                            SpatialGpuParams spDefringe{};
                            spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                            fillSpatialDefringeParams(params.defringe, spDefringe);
                            dst = nextSlot();
                            context.runSpatialResident(cur, dst, upw, uph, spDefringe, nullptr);
                            cur = dst;
                            if (params.analog.filmEnabled) {
                                context.copySsboToAnalogTexture(cur, linearTex.id, upw, uph);
                            }
                        }
                        if (params.analog.filmEnabled) {
                            ScopedGlTexture displayTex(context.createAnalogTexture(pw, ph));
                            checkProcessingCancellation();
                            const auto st = runAnalogFilmGles(
                                linearTex.id, displayTex.id, pw, ph, diagSrcW, diagSrcH, params.roiMap,
                                params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                            if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed")) return false;
                            dst = nextSlot();
                            context.copyAnalogTextureToSsbo(displayTex.id, dst, upw, uph);
                            cur = dst;
                            if (targetGamut != 0u) {
                                restorePhotoProgramState();
                                dst = nextSlot();
                                context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 6);
                                cur = dst;
                            }
                        } else {
                            linearTex.reset();
                            restorePhotoProgramState();
                            context.setLut(useLut ? params.lut : nullptr);
                            if (useGpuBasicField) context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
                            else context.setAuxAndDcp(effectiveParams, useDcp);
                            dst = nextSlot();
                            context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 2);
                            cur = dst;
                            if (useDcp && context.hasDcpInvalid()) {
                                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                                return false;
                            }
                        }
                    }
                    if (dehazeActive) applyDehazeResident();
                    restorePhotoProgramState();
                    context.setAuxAndDcp(effectiveParams, false);
                    dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
                    cur = dst;
                } else if (defringeActive) {
                    int dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 1);
                    cur = dst;
                    SpatialGpuParams spDefringe{};
                    spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                    fillSpatialDefringeParams(params.defringe, spDefringe);
                    dst = nextSlot();
                    context.runSpatialResident(cur, dst, upw, uph, spDefringe, nullptr);
                    cur = dst;
                    if (useGpuBasicField) context.setAuxFromGpuBasicField(params, useDcp, gpuFieldW, gpuFieldH);
                    else context.setAuxAndDcp(effectiveParams, useDcp);
                    if (dehazeActive) {
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 2);
                        cur = dst;
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                        applyDehazeResident();
                        context.setAuxAndDcp(effectiveParams, false);
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
                        cur = dst;
                    } else {
                        dst = nextSlot();
                        context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 5);
                        cur = dst;
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                    }
                } else if (dehazeActive) {
                    int dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 4);
                    cur = dst;
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                    applyDehazeResident();
                    context.setAuxAndDcp(effectiveParams, false);
                    dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 3);
                    cur = dst;
                } else if (!nativeFilters && !doGeom && !hasPreLook) {
                    const int dst = nextSlot();
                    const int st = (params.intent == RenderIntent::Preview) ? 3 : 2;
                    context.runPhotoResident(cur, dst, upw, uph, width, height, st, 0);
                    cur = dst;
                    curW = width;
                    curH = height;
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                } else {
                    const int dst = nextSlot();
                    context.runPhotoResident(cur, dst, upw, uph, upw, uph, 2, 0);
                    cur = dst;
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                }
                if (params.chromaDenoise != 0) {
                    const int dst = nextSlot();
                    const bool allowUnboundedChroma =
                        usesSceneGamutCompression(params.processingVersion) || (targetGamut != 0u);
                    context.runChromaDenoiseGpu(cur, dst, curW, curH, params.chromaDenoise, targetGamut, allowUnboundedChroma);
                    cur = dst;
                }
                bool usedFilterProgram = false;
                if (params.noiseReduction > 0) {
                    const int dst = nextSlot();
                    context.runDetailResident(cur, dst, curW, curH, 0u, params.noiseReduction);
                    cur = dst;
                    usedFilterProgram = true;
                }
                if (clarityActive) {
                    SpatialGpuParams spClarity{};
                    spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                    spClarity.strength = params.atmosphere.clarity;
                    fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
                    if (params.precomputedClarity && !params.precomputedClarity->empty()) {
                        std::vector<float> clarityData;
                        packClarityFieldBuffer(*params.precomputedClarity, clarityData, spClarity);
                        const int dst = nextSlot();
                        context.runSpatialResident(cur, dst, curW, curH, spClarity, &clarityData);
                        cur = dst;
                    } else {
                        uint64_t clarityKey = 0u;
                        if (dehazeKey != 0u) {
                            clarityKey = fnvHashVal(dehazeKey, params.atmosphere.dehaze);
                            clarityKey = fnvHashVal(clarityKey, params.chromaDenoise);
                            clarityKey = fnvHashVal(clarityKey, params.noiseReduction);
                            clarityKey = fnvHashVal(clarityKey, params.contrast);
                            clarityKey = fnvHashVal(clarityKey, params.saturation);
                            clarityKey = fnvHashVal(clarityKey, params.highlights);
                            clarityKey = fnvHashVal(clarityKey, params.shadows);
                            clarityKey = fnvHashVal(clarityKey, params.toneCurve);
                            clarityKey = fnvHashVal(clarityKey, anyCurve);
                        }
                        GLuint clarityFieldBuf = 0u;
                        context.runClarityGpu(cur, curW, curH, diagSrcW, diagSrcH, params.processingVersion,
                            clarityKey, params.clarityCache, syncHostAtmo, spClarity, clarityFieldBuf);
                        const int dst = nextSlot();
                        context.runSpatialResidentWithBuffer(cur, dst, curW, curH, spClarity, clarityFieldBuf);
                        cur = dst;
                    }
                }
                if (textureActive) {
                    const auto [texDiagW, texDiagH] = resolveTextureSourceSize(static_cast<int>(curW), static_cast<int>(curH), params.roiMap);
                    const float texSigma = textureBlurSigma(texDiagW, texDiagH);
                    const int dst = nextSlot();
                    context.runTextureResident(cur, dst, curW, curH, texSigma, params.atmosphere.texture);
                    cur = dst;
                }
                const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
                if (params.filmOptics.active()) {
                    const int dst = nextSlot();
                    if (context.runFilmOpticsResident(cur, dst, curW, curH, params.filmOptics,
                                                      params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
                        cur = dst;
                        usedFilterProgram = true;
                    }
                }
                if (sharpenV2Active) {
                    const int dst = nextSlot();
                    context.runSharpenV2Resident(cur, dst, curW, curH, params.sharpening, params.sharpenV2, unboundedTail);
                    cur = dst;
                } else if (params.sharpening > 0) {
                    const int dst = nextSlot();
                    context.runDetailResident(cur, dst, curW, curH, 1u, params.sharpening, unboundedTail);
                    cur = dst;
                    usedFilterProgram = true;
                }
                if (params.effects.active()) {
                    const int dst = nextSlot();
                    context.runPhotoEffectsResident(cur, dst, curW, curH, params.effects, params.roiMap, unboundedTail);
                    cur = dst;
                    usedFilterProgram = true;
                }
                if (doGeom) {
                    const int dst = nextSlot();
                    uint32_t gW = 0u, gH = 0u;
                    context.runGeometryResident(cur, dst, curW, curH, params.geometry, gW, gH);
                    cur = dst;
                    curW = gW;
                    curH = gH;
                    outcome.appliedGeometry = true;
                } else if (params.applyGeometryOnGpu) {
                    outcome.appliedGeometry = true;
                }
                if (width != curW || height != curH) {
                    const int dst = nextSlot();
                    context.runPhotoResident(cur, dst, curW, curH, width, height, 4, 0);
                    cur = dst;
                }
                if (doOutSharpen) {
                    const int dst = nextSlot();
                    context.runOutputSharpenResident(cur, dst, width, height, params.outputSharpening, unboundedTail, targetGamut);
                    cur = dst;
                    outcome.appliedOutputSharpening = true;
                } else if (params.applyOutputSharpeningOnGpu) {
                    outcome.appliedOutputSharpening = true;
                }
                if (doSurface) {
                    context.writeSurfaceRgba8FromSsbo(cur, width, height, *params.gpuSurface, params.gpuStats);
                    outcome.wroteDirectBuffer = true;
                } else if (doDirect) {
                    context.runQuantizeTpdfResident(cur, width, height, directChannels, *params.directOutBuffer, targetGamut);
                    outcome.wroteDirectBuffer = true;
                } else {
                    ImageData result(static_cast<int>(width), static_cast<int>(height));
                    context.readBuffer(cur, result.pixels.data(), dstBytes);
                    if (usedFilterProgram) {
                        for (const auto& px : result.pixels) {
                            if (!std::isfinite(px.r) || !std::isfinite(px.g) || !std::isfinite(px.b)) {
                                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::FilterError,
                                    "GPU filter produced non-finite output"};
                                return false;
                            }
                        }
                    }
                    output = std::move(result);
                }
                context.lastResident = true;
                lastReport_.tier = GpuExecutionTier::Resident;
                lastReport_.bandRows = 0;
                lastReport_.haloRows = 0;
                retry_.succeeded();
                initUnavailable_ = false;
                lastInitError_.clear();
                return true;
            }
            if (doGeom) {
                outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                    "Geometry transform exceeds resident GPU SSBO capacity"};
                return false;
            }
            context.cachedMode = Impl::CacheMode::None;
            context.cachedRevision = 0;
            ImageData native(pw, ph);
            if (hasPreLook) {
                // #933 G4（GLES T2 前段分带）：先释放旧常驻源缓存，再按与 T0/CPU 一致的物理顺序分带执行：
                // [2] 矩阵*曝光/白平衡 -> [3] 污点修复 -> [4a] 校准与 BasicToneV3 -> [4b] Analog 扩散
                // -> [4c] 去紫边 -> [4d] 局部蒙版 -> [5+] Analog 胶片模拟 / 基础外观 + 去雾 + 基础影调。
                context.shrinkSsbo(context.buffers[1], context.capacities[1]);
                const bool resizeNow = params.intent == RenderIntent::Preview &&
                    !nativeFilters && !doGeom && (upw != width || uph != height);
                const uint32_t curW = resizeNow ? width : upw;
                const uint32_t curH = resizeNow ? height : uph;
                const int stage2Kind = resizeNow ? 3 : 2;
                native = ImageData(static_cast<int>(curW), static_cast<int>(curH));

                auto restorePhotoProgramState = [&]() {
                    glUseProgram(context.program);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 1, context.dcpUbo);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
                };

                ColorScienceGpuParams csZero = csUbo;
                csZero.csFlags[0] = 0u;
                glUseProgram(context.program);
                glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csZero);
                glUniform1i(context.uniform("basicToneActive"), 0);
                context.bands(input, curW, curH, stage2Kind, &native, 1);

                if (params.spotHeal.active()) {
                    const RGB expWb(exposure * params.relativeWB.r,
                                    exposure * params.relativeWB.g,
                                    exposure * params.relativeWB.b);
                    context.runSpotHealBanded(native, input, toSrgb, expWb, params);
                }

                // [4a] 校准与延迟 BasicToneV3（与 T0/CPU 同序：始终在污点修复之后建场，
                // DisplayBuffer + 校准时在校准之后建场）。
                static const ColorConverter::Matrix3x3 idMat{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
                restorePhotoProgramState();
                context.matrixUniform("toSrgb", idMat);
                glUniform3f(context.uniform("exposureWB"), 1.0f, 1.0f, 1.0f);
                const bool hasCalib = (csUbo.csFlags[0] & 1u) != 0u;
                ColorScienceGpuParams csNoCalib = csUbo;
                csNoCalib.csFlags[0] = 0u;
                auto buildDeferredBasicField = [&]() {
                    if (!(params.computeBasicToneFieldOnGpu && params.basicV3 && params.basicTone.active())) return;
                    const int fieldDiagW = params.atmosphereSourceWidth > 0 ? params.atmosphereSourceWidth : static_cast<int>(curW);
                    const int fieldDiagH = params.atmosphereSourceHeight > 0 ? params.atmosphereSourceHeight : static_cast<int>(curH);
                    fallbackBasicFieldPtr = std::make_shared<BasicToneV3Field>(
                        buildBasicToneV3Field(native.pixels.data(), static_cast<int>(curW), static_cast<int>(curH),
                            idMat, RGB{1.0f, 1.0f, 1.0f}, fieldDiagW, fieldDiagH));
                    effectiveParams.basicToneField = fallbackBasicFieldPtr;
                    if (params.basicToneFieldBuildCounter) ++(*params.basicToneFieldBuildCounter);
                    bt = !fallbackBasicFieldPtr->empty();
                    gpuFieldW = bt ? static_cast<uint32_t>(fallbackBasicFieldPtr->width) : 1u;
                    gpuFieldH = bt ? static_cast<uint32_t>(fallbackBasicFieldPtr->height) : 1u;
                    restorePhotoProgramState();
                    context.setAuxAndDcp(effectiveParams, useDcp);
                };
                auto setBasicUniforms = [&](bool active) {
                    glUseProgram(context.program);
                    glUniform1i(context.uniform("basicToneActive"), active ? 1 : 0);
                    glUniform2ui(context.uniform("basicFieldSize"), gpuFieldW, gpuFieldH);
                    glUniform4f(context.uniform("basicTone"),
                        active ? std::clamp(params.basicTone.highlights, -1.0f, 1.0f) : 0.0f,
                        active ? std::clamp(params.basicTone.shadows, -1.0f, 1.0f) : 0.0f,
                        roiRect[0], roiRect[1]);
                };
                if (params.basicToneGpuAfterCalibration) {
                    if (hasCalib) {
                        glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csUbo);
                        setBasicUniforms(false);
                        ImageData calibrated(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &calibrated, 1);
                        native = std::move(calibrated);
                    }
                    buildDeferredBasicField();
                    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
                    if (bt) {
                        setBasicUniforms(true);
                        ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &toned, 1);
                        native = std::move(toned);
                    }
                } else {
                    buildDeferredBasicField();
                    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csUbo);
                    if (hasCalib || bt) {
                        setBasicUniforms(bt);
                        ImageData preDst(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &preDst, 1);
                        native = std::move(preDst);
                    }
                    glBindBuffer(GL_UNIFORM_BUFFER, context.colorScienceUbo);
                    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(ColorScienceGpuParams), &csNoCalib);
                }
                setBasicUniforms(false);

                const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                    ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
                if (analogActive && params.analog.diffusionEnabled) {
                    ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                    context.uploadAnalogTexture(linearTex.id, native);
                    checkProcessingCancellation();
                    const auto st = runAnalogDiffusionGles(
                        linearTex.id, static_cast<int>(curW), static_cast<int>(curH), diagSrcW, diagSrcH, params.roiMap,
                        params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                    if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed")) return false;
                    context.readAnalogTexture(linearTex.id, native);
                }
                if (defringeActive) {
                    SpatialGpuParams spDefringe{};
                    spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                    fillSpatialDefringeParams(params.defringe, spDefringe);
                    ImageData defringed(static_cast<int>(curW), static_cast<int>(curH));
                    context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                    native = std::move(defringed);
                }
                if (params.localMasks.active()) {
                    context.runLocalMasksBanded(native, params);
                }
                auto applyDehazeBanded = [&]() {
                    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                    DehazeAnalysis localDehaze;
                    const DehazeAnalysis& dehazeState = hasPre
                        ? *params.precomputedDehaze
                        : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                    std::vector<float> dehazeData;
                    SpatialGpuParams spDehaze{};
                    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                    spDehaze.strength = params.atmosphere.dehaze;
                    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                    ImageData dehazed(static_cast<int>(curW), static_cast<int>(curH));
                    context.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                    native = std::move(dehazed);
                };
                if (analogActive && params.analog.filmEnabled) {
                    {
                        ScopedGlTexture linearTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                        context.uploadAnalogTexture(linearTex.id, native);
                        ScopedGlTexture displayTex(context.createAnalogTexture(static_cast<int>(curW), static_cast<int>(curH)));
                        checkProcessingCancellation();
                        const auto st = runAnalogFilmGles(
                            linearTex.id, displayTex.id, static_cast<int>(curW), static_cast<int>(curH), diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                        if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed")) return false;
                        context.readAnalogTexture(displayTex.id, native);
                    }
                    if (targetGamut != 0u) {
                        restorePhotoProgramState();
                        ImageData converted(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &converted, 6);
                        native = std::move(converted);
                    }
                    if (dehazeActive) applyDehazeBanded();
                    restorePhotoProgramState();
                    context.setAuxAndDcp(effectiveParams, false);
                    ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
                    context.bands(native, curW, curH, 2, &toned, 3);
                    native = std::move(toned);
                } else {
                    restorePhotoProgramState();
                    context.setLut(useLut ? params.lut : nullptr);
                    context.setAuxAndDcp(effectiveParams, useDcp);
                    if (dehazeActive) {
                        ImageData baseOut(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &baseOut, 2);
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                        native = std::move(baseOut);
                        applyDehazeBanded();
                        restorePhotoProgramState();
                        context.setAuxAndDcp(effectiveParams, false);
                        ImageData toned(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &toned, 3);
                        native = std::move(toned);
                    } else {
                        ImageData postLook(static_cast<int>(curW), static_cast<int>(curH));
                        context.bands(native, curW, curH, 2, &postLook, 5);
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                        native = std::move(postLook);
                    }
                }
            } else if (!nativeFilters) {
                ImageData result(static_cast<int>(width), static_cast<int>(height));
                const int st = (params.intent == RenderIntent::Preview) ? 3 : 2;
                context.bands(input, width, height, st, &result, 0);
                if (useDcp && context.hasDcpInvalid()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                    return false;
                }
                native = std::move(result);
            } else if (analogActive) {
                // Scheme A physical order on OpenGL ES 3.1 (banded fallback):
                //   Matrix/Exposure/WB/Calibration/BasicToneV3 -> Hook 1 Diffusion -> Defringe -> Hook 2 Film (or BaseLook).
                context.bands(input, pw, ph, 2, &native, 1);
                const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
                    ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;
                auto restorePhotoProgramState = [&]() {
                    glUseProgram(context.program);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 0, context.curveUbo);
                    glBindBufferBase(GL_UNIFORM_BUFFER, 2, context.colorScienceUbo);
                };
                {
                    ScopedGlTexture linearTex(context.createAnalogTexture(pw, ph));
                    context.uploadAnalogTexture(linearTex.id, native);
                    if (params.analog.diffusionEnabled) {
                        checkProcessingCancellation();
                        const auto st = runAnalogDiffusionGles(
                            linearTex.id, pw, ph, diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.exifFocal35mm, params.displayInput, analogPurpose);
                        if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog diffusion failed")) return false;
                        if (defringeActive || !params.analog.filmEnabled) {
                            context.readAnalogTexture(linearTex.id, native);
                        }
                    }
                    if (defringeActive) {
                        SpatialGpuParams spDefringe{};
                        spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                        fillSpatialDefringeParams(params.defringe, spDefringe);
                        ImageData defringed(pw, ph);
                        context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                        native = std::move(defringed);
                        if (params.analog.filmEnabled) {
                            context.uploadAnalogTexture(linearTex.id, native);
                        }
                    }
                    if (params.analog.filmEnabled) {
                        ScopedGlTexture displayTex(context.createAnalogTexture(pw, ph));
                        checkProcessingCancellation();
                        const auto st = runAnalogFilmGles(
                            linearTex.id, displayTex.id, pw, ph, diagSrcW, diagSrcH, params.roiMap,
                            params.analog, params.displayInput, analogPurpose, /*seed=*/0u);
                        if (!mapAnalogGpuError(st, "OpenGL ES RawLab Analog film emulation failed")) return false;
                        context.readAnalogTexture(displayTex.id, native);
                        displayTex.reset();
                        if (targetGamut != 0u) {
                            restorePhotoProgramState();
                            ImageData converted(pw, ph);
                            context.bands(native, pw, ph, 2, &converted, 6);
                            native = std::move(converted);
                        }
                    } else {
                        linearTex.reset();
                        restorePhotoProgramState();
                        context.setLut(useLut ? params.lut : nullptr);
                        context.setAuxAndDcp(effectiveParams, useDcp);
                        ImageData baseOut(pw, ph);
                        context.bands(native, pw, ph, 2, &baseOut, 2);
                        if (useDcp && context.hasDcpInvalid()) {
                            outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                            return false;
                        }
                        native = std::move(baseOut);
                    }
                }
                if (dehazeActive) {
                    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                    DehazeAnalysis localDehaze;
                    const DehazeAnalysis& dehazeState = hasPre
                        ? *params.precomputedDehaze
                        : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                    std::vector<float> dehazeData;
                    SpatialGpuParams spDehaze{};
                    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                    spDehaze.strength = params.atmosphere.dehaze;
                    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                    ImageData dehazed(pw, ph);
                    context.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                    native = std::move(dehazed);
                }
                restorePhotoProgramState();
                context.setAuxAndDcp(effectiveParams, false);
                ImageData toned(pw, ph);
                context.bands(native, pw, ph, 2, &toned, 3);
                native = std::move(toned);
            } else if (defringeActive) {
                    context.bands(input, pw, ph, 2, &native, 1);
                    SpatialGpuParams spDefringe{};
                    spDefringe.stage = static_cast<uint32_t>(SpatialKernel::Defringe);
                    fillSpatialDefringeParams(params.defringe, spDefringe);
                    ImageData defringed(pw, ph);
                    context.spatialBands(native, defringed, spDefringe, 3u, nullptr);
                    context.setAuxAndDcp(effectiveParams, useDcp);
                    context.bands(defringed, pw, ph, 2, &native, 2);
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                    if (dehazeActive) {
                        const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                        DehazeAnalysis localDehaze;
                        const DehazeAnalysis& dehazeState = hasPre
                            ? *params.precomputedDehaze
                            : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                        std::vector<float> dehazeData;
                        SpatialGpuParams spDehaze{};
                        spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                        spDehaze.strength = params.atmosphere.dehaze;
                        packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                        fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                        ImageData dehazed(pw, ph);
                        context.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                        native = std::move(dehazed);
                    }
                    context.setAuxAndDcp(effectiveParams, false);
                    ImageData toned(pw, ph);
                    context.bands(native, pw, ph, 2, &toned, 3);
                    native = std::move(toned);
                } else if (dehazeActive) {
                    context.bands(input, pw, ph, 2, &native, 4);
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                    const bool hasPre = params.precomputedDehaze && !params.precomputedDehaze->slope.empty();
                    DehazeAnalysis localDehaze;
                    const DehazeAnalysis& dehazeState = hasPre
                        ? *params.precomputedDehaze
                        : resolveDehazeAnalysis(native, params.dehazeCache, diagSrcW, diagSrcH, params.processingVersion, localDehaze);
                    std::vector<float> dehazeData;
                    SpatialGpuParams spDehaze{};
                    spDehaze.stage = static_cast<uint32_t>(SpatialKernel::Dehaze);
                    spDehaze.strength = params.atmosphere.dehaze;
                    packDehazeAnalysisBuffer(dehazeState, dehazeData, spDehaze);
                    fillRoiNormalizedRect(params.roiMap, spDehaze.roiRect);
                    ImageData dehazed(pw, ph);
                    context.spatialBands(native, dehazed, spDehaze, 0u, &dehazeData);
                    context.setAuxAndDcp(effectiveParams, false);
                    context.bands(dehazed, pw, ph, 2, &native, 3);
                } else {
                    context.bands(input, pw, ph, 2, &native, 0);
                    if (useDcp && context.hasDcpInvalid()) {
                        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                        return false;
                    }
                }
                if (params.chromaDenoise != 0) {
                    lastGpuFilterOutcome() = {};
                    const bool allowUnboundedChroma =
                        usesSceneGamutCompression(params.processingVersion) || (targetGamut != 0u);
                    const auto chromaErr = applyChromaDenoiseWorking(
                        native, params.chromaDenoise, nullptr, GpuMode::Force, params.exportColorSpace, allowUnboundedChroma);
                    if (chromaErr != ErrorCode::Success) {
                        return failFilter("GLES chroma denoise failed", chromaErr);
                    }
                }
                if (params.noiseReduction > 0) {
                    lastGpuFilterOutcome() = {};
                    if (!gpuDetailFilter(native, params.noiseReduction, 0.0f)) {
                        return failFilter("GLES detail filter failed");
                    }
                }
                if (clarityActive) {
                    const bool hasPre = params.precomputedClarity && !params.precomputedClarity->empty();
                    const ClarityField localClarity = hasPre ? ClarityField{}
                        : buildClarityField(native, diagSrcW, diagSrcH, params.processingVersion);
                    const ClarityField& clarityState = hasPre ? *params.precomputedClarity : localClarity;
                    std::vector<float> clarityData;
                    SpatialGpuParams spClarity{};
                    spClarity.stage = static_cast<uint32_t>(SpatialKernel::Clarity);
                    spClarity.strength = params.atmosphere.clarity;
                    packClarityFieldBuffer(clarityState, clarityData, spClarity);
                    fillRoiNormalizedRect(params.roiMap, spClarity.roiRect);
                    ImageData clarified(pw, ph);
                    context.spatialBands(native, clarified, spClarity, 0u, &clarityData);
                    native = std::move(clarified);
                }
                if (textureActive) {
                    const auto [texDiagW, texDiagH] = resolveTextureSourceSize(pw, ph, params.roiMap);
                    const float texSigma = textureBlurSigma(texDiagW, texDiagH);
                    ImageData textured(pw, ph);
                    context.spatialTextureBands(native, textured, texSigma, params.atmosphere.texture);
                    native = std::move(textured);
                }
                const bool unboundedTail = usesSceneGamutCompression(params.processingVersion);
                if (params.filmOptics.active()) {
                    lastGpuFilterOutcome() = {};
                    if (!gpuFilmOptics(native, params.filmOptics, params.precomputedFilmOptics.get(), params.roiMap, unboundedTail)) {
                        return failFilter("GLES film optics filter failed");
                    }
                }
                if (sharpenV2Active) {
                    ImageData sharpened(pw, ph);
                    context.spatialSharpenV2Bands(native, sharpened, params.sharpening, params.sharpenV2, unboundedTail);
                    native = std::move(sharpened);
                } else if (params.sharpening > 0) {
                    lastGpuFilterOutcome() = {};
                    if (!gpuDetailFilter(native, 0.0f, params.sharpening, unboundedTail)) {
                        return failFilter("GLES detail filter failed");
                    }
                }
                if (params.effects.active()) {
                    lastGpuFilterOutcome() = {};
                    if (!gpuPhotoEffects(native, params.effects, params.roiMap, unboundedTail)) {
                        return failFilter("GLES photo effects failed");
                    }
                }
                if (width != static_cast<uint32_t>(native.width) || height != static_cast<uint32_t>(native.height)) {
                    glUseProgram(context.program);
                    glUniform1i(context.uniform("evalPhase"), 0);
                    ImageData resized(static_cast<int>(width), static_cast<int>(height));
                    context.bands(native, width, height, 4, &resized, 0);
                    native = std::move(resized);
                }
            if ((doOutSharpen || doDirect) && dstBytes <= maxResBytes && dstPixels <= context.dispatchLimit &&
                (!doDirect || (directWords * sizeof(uint32_t) <= maxResBytes && directWords <= context.dispatchLimit))) {
                int cur = 0;
                context.allocate(0, dstBytes);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(dstBytes), native.pixels.data());
                checkGL();
                if (doOutSharpen) {
                    context.runOutputSharpenResident(0, 2, width, height, params.outputSharpening, unboundedTail, targetGamut);
                    cur = 2;
                    outcome.appliedOutputSharpening = true;
                } else if (params.applyOutputSharpeningOnGpu) {
                    outcome.appliedOutputSharpening = true;
                }
                if (doSurface) {
                    context.writeSurfaceRgba8FromSsbo(cur, width, height, *params.gpuSurface, params.gpuStats);
                    outcome.wroteDirectBuffer = true;
                } else if (doDirect) {
                    context.runQuantizeTpdfResident(cur, width, height, directChannels, *params.directOutBuffer, targetGamut);
                    outcome.wroteDirectBuffer = true;
                } else {
                    context.readBuffer(cur, native.pixels.data(), dstBytes);
                    output = std::move(native);
                }
            } else {
                output = std::move(native);
            }
            if (params.applyGeometryOnGpu) outcome.appliedGeometry = true;
            lastReport_.tier = GpuExecutionTier::Banded;
            lastReport_.bandRows = plannedBandRows;
            lastReport_.haloRows = plannedHaloRows;
            retry_.succeeded();
            initUnavailable_ = false;
            lastInitError_.clear();
            return true;
        }
        ImageData result(static_cast<int>(width), static_cast<int>(height));
        const size_t bytes = result.pixels.size() * sizeof(RGB);
        const bool preview = params.intent == RenderIntent::Preview;
        const bool cache = plannedResidentAllowed && preview && !useDcp && revision != 0 &&
            bytes <= maxResBytes && result.pixels.size() <= context.dispatchLimit;
        if (cache) {
            if (context.cachedMode != Impl::CacheMode::PreviewResized ||
                context.cachedRevision != revision || context.cachedWidth != width || context.cachedHeight != height) {
                context.cachedMode = Impl::CacheMode::None;
                context.cachedRevision = 0;
                context.allocate(1, bytes);
                context.bands(input, width, height, 0, nullptr, 0);
                ++context.sourceUploads;
                context.cachedMode = Impl::CacheMode::PreviewResized;
                context.cachedRevision = revision; context.cachedWidth = width; context.cachedHeight = height;
            }
            context.allocate(2, bytes);
            context.sizeUniform("sourceSize", width, height);
            context.sizeUniform("destinationSize", width, height);
            context.dispatch(1, 2, result.pixels.size(), 0, 0, 0, 1, 0);
            context.read(result.pixels.data(), bytes);
            context.lastResident = true;
        } else {
            context.bands(input, width, height, preview ? 3 : 2, &result, 0);
            if (useDcp && context.hasDcpInvalid()) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Non-finite DCP stage"};
                return false;
            }
        }
        output = std::move(result);
        lastReport_.tier = cache ? GpuExecutionTier::Resident : GpuExecutionTier::Banded;
        if (!cache) {
            lastReport_.bandRows = plannedBandRows;
            lastReport_.haloRows = plannedHaloRows;
        }
        retry_.succeeded();
        initUnavailable_ = false;
        lastInitError_.clear();
        return true;
    } catch (const ProcessingCancelled&) {
        if (impl_) impl_->clearStickyErrors();
        throw;
    } catch (const std::bad_alloc&) {
        if (impl_) impl_->clearStickyErrors();
        throw;
    } catch (const GpuUnavailableError& error) {
        __android_log_print(ANDROID_LOG_WARN, "RawLabGPU", "%s; falling back when Auto is selected", error.what());
        initUnavailable_ = true;
        lastInitError_ = error.what();
        retry_.failed(glesRetryNow());
        impl_.reset();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::NoAdapter, error.what()};
        return false;
    } catch (const GpuCapabilityLimitError& error) {
        __android_log_print(ANDROID_LOG_WARN, "RawLabGPU", "%s; falling back when Auto is selected", error.what());
        if (impl_) impl_->clearStickyErrors();
        outcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability, error.what()};
        return false;
    } catch (const std::exception& error) {
        __android_log_print(ANDROID_LOG_WARN, "RawLabGPU", "%s; falling back when Auto is selected", error.what());
        if (initializing || glesLostDevice(error)) {
            initUnavailable_ = false;
            lastInitError_ = error.what();
            retry_.failed(glesRetryNow());
            impl_.reset();
        } else if (impl_) {
            impl_->clearStickyErrors();
        }
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
        return false;
    }
}

bool glesSupportsHardwareBufferSurface() noexcept {
#ifdef __ANDROID__
    static std::mutex probeMutex;
    static std::atomic<int> cached{-1}; // -1 unknown, 0 false, 1 true
    int val = cached.load(std::memory_order_acquire);
    if (val >= 0) return val == 1;
    std::lock_guard<std::mutex> lock(probeMutex);
    val = cached.load(std::memory_order_relaxed);
    if (val >= 0) return val == 1;
    bool supported = false;
    try {
        EGLDisplay dpy = sharedDisplay();
        if (dpy != EGL_NO_DISPLAY) {
            const EGLint configAttributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
            EGLConfig config{};
            EGLint count = 0;
            if (eglChooseConfig(dpy, configAttributes, &config, 1, &count) && count > 0) {
                const EGLint surfaceAttributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
                EGLSurface surf = eglCreatePbufferSurface(dpy, config, surfaceAttributes);
                const EGLint contextAttributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
                const auto prevApi = eglQueryAPI();
                EGLContext ctx = EGL_NO_CONTEXT;
                if (eglBindAPI(EGL_OPENGL_ES_API)) {
                    ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, contextAttributes);
                }
                if (prevApi != EGL_NONE) eglBindAPI(prevApi);
                if (surf != EGL_NO_SURFACE && ctx != EGL_NO_CONTEXT) {
                    Binding binding(dpy, surf, ctx);
                    if (binding.bound) {
                        GLint major = 0, minor = 0;
                        glGetIntegerv(GL_MAJOR_VERSION, &major);
                        glGetIntegerv(GL_MINOR_VERSION, &minor);
                        if (major > 3 || (major == 3 && minor >= 1)) {
                            supported = probeGlesHwBufferExt(dpy).supported;
                        }
                    }
                }
                if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
                if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
            }
        }
    } catch (...) {
        supported = false;
    }
    cached.store(supported ? 1 : 0, std::memory_order_release);
    return supported;
#else
    return false;
#endif
}

}
