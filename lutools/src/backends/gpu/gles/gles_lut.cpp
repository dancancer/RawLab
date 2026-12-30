#include "sony2fuji/gpu/lut_gpu.h"

#include "backends/gpu/common/lut_gpu_internal.h"
#include "backends/gpu/gles/gles_program_cache.h"
#include "backends/gpu/gles/gles_recovery.h"

#include <EGL/egl.h>
#include <GLES3/gl31.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

constexpr size_t kTileBytes = 16 * 1024 * 1024;
constexpr GLuint kWorkgroup = 256;
static_assert(sizeof(sony2fuji::RGB) == 3 * sizeof(float));

struct GlesContext {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    GLuint program = 0;
    GLint pixel_count_loc = -1;
    GLint lut_size_loc = -1;
    GLint lut_loc = -1;
    size_t tile_pixels = 0;
    GLint texture_limit = 0;
    bool ready = false;
};

// Thread-local GLES contexts eliminate cross-thread gles_mutex contention
// while honoring EGL's one-thread-per-current-context constraint.

const char* kComputeShaderSource =
    "#version 310 es\n"
    "layout(local_size_x = 256) in;\n"
    "layout(std430, binding = 0) buffer Pixels { float data[]; };\n"
    "layout(binding = 1) uniform highp sampler3D lut;\n"
    "uniform int pixel_count;\n"
    "uniform int lut_size;\n"
    "void main() {\n"
    "    uint idx = gl_GlobalInvocationID.x;\n"
    "    if (idx >= uint(pixel_count)) return;\n"
    "    uint base = idx * 3u;\n"
    "    vec3 color = vec3(data[base], data[base + 1u], data[base + 2u]);\n"
    "    color = clamp(color, 0.0, 1.0);\n"
    "    float max_index = float(lut_size - 1);\n"
    "    vec3 scaled = color * max_index;\n"
    "    ivec3 i0 = ivec3(floor(scaled));\n"
    "    ivec3 i1 = min(i0 + ivec3(1), ivec3(lut_size - 1));\n"
    "    vec3 f = scaled - vec3(i0);\n"
    "    vec3 c000 = texelFetch(lut, i0, 0).rgb;\n"
    "    vec3 c001 = texelFetch(lut, ivec3(i0.x, i0.y, i1.z), 0).rgb;\n"
    "    vec3 c010 = texelFetch(lut, ivec3(i0.x, i1.y, i0.z), 0).rgb;\n"
    "    vec3 c011 = texelFetch(lut, ivec3(i0.x, i1.y, i1.z), 0).rgb;\n"
    "    vec3 c100 = texelFetch(lut, ivec3(i1.x, i0.y, i0.z), 0).rgb;\n"
    "    vec3 c101 = texelFetch(lut, ivec3(i1.x, i0.y, i1.z), 0).rgb;\n"
    "    vec3 c110 = texelFetch(lut, ivec3(i1.x, i1.y, i0.z), 0).rgb;\n"
    "    vec3 c111 = texelFetch(lut, i1, 0).rgb;\n"
    "    vec3 c00 = mix(c000, c001, f.z);\n"
    "    vec3 c01 = mix(c010, c011, f.z);\n"
    "    vec3 c10 = mix(c100, c101, f.z);\n"
    "    vec3 c11 = mix(c110, c111, f.z);\n"
    "    vec3 c0 = mix(c00, c01, f.y);\n"
    "    vec3 c1 = mix(c10, c11, f.y);\n"
    "    vec3 outc = mix(c0, c1, f.x);\n"
    "    data[base] = outc.r;\n"
    "    data[base + 1u] = outc.g;\n"
    "    data[base + 2u] = outc.b;\n"
    "}\n";

GLuint createProgram() {
    return sony2fuji::gles_detail::compileAndLinkComputeProgramCached("lut3d", kComputeShaderSource);
}

struct Binding {
    EGLDisplay previousDisplay = eglGetCurrentDisplay();
    EGLContext previousContext = eglGetCurrentContext();
    EGLSurface previousRead = eglGetCurrentSurface(EGL_READ);
    EGLSurface previousDraw = eglGetCurrentSurface(EGL_DRAW);
    EGLenum previousApi = eglQueryAPI();
    EGLDisplay display = EGL_NO_DISPLAY;
    bool bound = false;

    explicit Binding(const GlesContext& context) : display(context.display) {
        bound = eglBindAPI(EGL_OPENGL_ES_API) == EGL_TRUE &&
            eglMakeCurrent(context.display, context.surface, context.surface, context.context) == EGL_TRUE;
    }

    Binding(const Binding&) = delete;
    Binding& operator=(const Binding&) = delete;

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

sony2fuji::ErrorCode initContext(GlesContext& context) {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
    context.display = sony2fuji::openGlesOffscreenDisplay();
    if (context.display == EGL_NO_DISPLAY || sony2fuji::glesDisplayUsesUnsupportedDriver(context.display)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    EGLConfig config = nullptr;
    if (!sony2fuji::createGlesOffscreenSurface(context.display, true, config, context.surface)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
#else
    context.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (context.display == EGL_NO_DISPLAY) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    if (!eglInitialize(context.display, nullptr, nullptr)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    if (sony2fuji::glesDisplayUsesUnsupportedDriver(context.display)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    const EGLint config_attribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig config = nullptr;
    EGLint num_configs = 0;
    if (!eglChooseConfig(context.display, config_attribs, &config, 1, &num_configs) ||
        num_configs == 0) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    const EGLint pbuffer_attribs[] = {
        EGL_WIDTH, 1,
        EGL_HEIGHT, 1,
        EGL_NONE
    };
    context.surface = eglCreatePbufferSurface(context.display, config, pbuffer_attribs);
    if (context.surface == EGL_NO_SURFACE) {
        return sony2fuji::ErrorCode::ProcessingError;
    }
#endif
    const EGLint context_attribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE
    };
    const auto previousApi = eglQueryAPI();
    if (eglBindAPI(EGL_OPENGL_ES_API)) {
        context.context = eglCreateContext(context.display, config, EGL_NO_CONTEXT, context_attribs);
    }
    if (previousApi != EGL_NONE) eglBindAPI(previousApi);
    if (context.context == EGL_NO_CONTEXT) {
        return sony2fuji::ErrorCode::ProcessingError;
    }
    Binding binding(context);
    if (!binding.bound) {
        return sony2fuji::ErrorCode::ProcessingError;
    }
    if (sony2fuji::glesCurrentContextUsesUnsupportedDriver(context.display)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    GLint major = 0;
    GLint minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 3 || (major == 3 && minor < 1)) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    GLint invocations = 0, group_size = 0, groups = 0;
    GLint64 block_size = 0;
    glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 0, &group_size);
    glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &groups);
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &block_size);
    glGetIntegerv(GL_MAX_3D_TEXTURE_SIZE, &context.texture_limit);
    if (glGetError() != GL_NO_ERROR) {
        return sony2fuji::ErrorCode::ProcessingError;
    }
    if (invocations < GLint(kWorkgroup) ||
        group_size < GLint(kWorkgroup) || groups <= 0 || block_size < GLint64(sizeof(sony2fuji::RGB))) {
        return sony2fuji::ErrorCode::Unsupported;
    }
    const size_t tile_bytes = static_cast<size_t>(std::min<GLint64>(block_size, kTileBytes));
    context.tile_pixels = static_cast<size_t>(std::min<uint64_t>(
        tile_bytes / sizeof(sony2fuji::RGB), uint64_t(groups) * kWorkgroup));
    context.program = createProgram();
    if (context.program == 0) {
        return sony2fuji::ErrorCode::ProcessingError;
    }
    context.pixel_count_loc = glGetUniformLocation(context.program, "pixel_count");
    context.lut_size_loc = glGetUniformLocation(context.program, "lut_size");
    context.lut_loc = glGetUniformLocation(context.program, "lut");
    context.ready = context.pixel_count_loc >= 0 && context.lut_size_loc >= 0 && context.lut_loc >= 0 &&
        glGetError() == GL_NO_ERROR;
    if (!context.ready) {
        glDeleteProgram(context.program);
        context.program = 0;
        return sony2fuji::ErrorCode::ProcessingError;
    }
    return sony2fuji::ErrorCode::Success;
}

struct ThreadOwnedGlesContext {
    GlesContext value;
    ~ThreadOwnedGlesContext() {
        if (value.display == EGL_NO_DISPLAY) return;
        if (value.program != 0 && value.context != EGL_NO_CONTEXT) {
            Binding binding(value);
            if (binding.bound) {
                glDeleteProgram(value.program);
            }
            value.program = 0;
        }
        if (value.context != EGL_NO_CONTEXT) {
            eglDestroyContext(value.display, value.context);
            value.context = EGL_NO_CONTEXT;
        }
        if (value.surface != EGL_NO_SURFACE) {
            eglDestroySurface(value.display, value.surface);
            value.surface = EGL_NO_SURFACE;
        }
        value = GlesContext{};
    }
};

GlesContext* getGlesContext(sony2fuji::ErrorCode& status) {
    static thread_local ThreadOwnedGlesContext tlsContext;
    GlesContext& context = tlsContext.value;
    status = sony2fuji::ErrorCode::Success;
    if (!context.ready) {
        status = initContext(context);
        if (status != sony2fuji::ErrorCode::Success) {
            if (context.context != EGL_NO_CONTEXT) {
                eglDestroyContext(context.display, context.context);
            }
            if (context.surface != EGL_NO_SURFACE) {
                eglDestroySurface(context.display, context.surface);
            }
            context = GlesContext{};
        }
    }
    return context.ready ? &context : nullptr;
}

GLuint createLutTexture(const sony2fuji::LUT3D& lut) {
    const int size = lut.getSize();
    if (size <= 1) {
        return 0;
    }
    std::vector<float> data = sony2fuji::buildLutTextureDataRGBA(lut);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_3D, texture);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage3D(GL_TEXTURE_3D,
                 0,
                 GL_RGBA32F,
                 size,
                 size,
                 size,
                 0,
                 GL_RGBA,
                 GL_FLOAT,
                 data.data());
    GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        glDeleteTextures(1, &texture);
        return 0;
    }
    return texture;
}

bool dispatchCompute(
    GlesContext& context,
    GLuint ssbo,
    GLuint lut_texture,
    uint32_t pixel_count,
    int lut_size,
    sony2fuji::RGB* readback
) {
    glUseProgram(context.program);
    glUniform1i(context.pixel_count_loc, static_cast<GLint>(pixel_count));
    glUniform1i(context.lut_size_loc, lut_size);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, lut_texture);
    glUniform1i(context.lut_loc, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo);

    if (glGetError() != GL_NO_ERROR) {
        return false;
    }
    const GLuint group_count = (pixel_count + kWorkgroup - 1u) / kWorkgroup;
    glDispatchCompute(group_count, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    if (glGetError() != GL_NO_ERROR) {
        return false;
    }

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    const auto bytes = static_cast<GLsizeiptr>(pixel_count * sizeof(sony2fuji::RGB));
    void* mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER,
                                    0,
                                    bytes,
                                    GL_MAP_READ_BIT);
    const auto map_error = glGetError();
    if (!mapped || map_error != GL_NO_ERROR) {
        if (mapped) glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        return false;
    }
    std::memcpy(readback, mapped, static_cast<size_t>(bytes));
    const auto unmapped = glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    return glGetError() == GL_NO_ERROR && unmapped == GL_TRUE;
}

} 

namespace sony2fuji {

ErrorCode applyLutGlesStatus(const LUT3D& lut, ImageData& image, size_t* completedPixels) {
    if (completedPixels) {
        *completedPixels = 0;
    }
    size_t completed = 0;
    ErrorCode initStatus = ErrorCode::Success;
    GlesContext* context = getGlesContext(initStatus);
    if (!context) {
        return initStatus == ErrorCode::Success ? ErrorCode::Unsupported : initStatus;
    }
    Binding binding(*context);
    if (!binding.bound) {
        return ErrorCode::ProcessingError;
    }
    const size_t pixel_count = image.pixels.size();
    if (pixel_count == 0 || glGetError() != GL_NO_ERROR) {
        return ErrorCode::ProcessingError;
    }
    if (lut.getSize() > context->texture_limit) {
        return ErrorCode::Unsupported;
    }

    GLuint lut_texture = createLutTexture(lut);
    if (!lut_texture) {
        return ErrorCode::ProcessingError;
    }
    GLuint ssbo = 0;
    const size_t tile_pixels = std::min(pixel_count, context->tile_pixels);
    glGenBuffers(1, &ssbo);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
    glBufferData(GL_SHADER_STORAGE_BUFFER,
                 static_cast<GLsizeiptr>(tile_pixels * sizeof(sony2fuji::RGB)),
                 nullptr,
                 GL_DYNAMIC_DRAW);

    std::vector<sony2fuji::RGB> readback(tile_pixels);
    bool ok = glGetError() == GL_NO_ERROR && ssbo != 0;
    for (size_t offset = 0; ok && offset < pixel_count; offset += tile_pixels) {
        const auto count = static_cast<uint32_t>(std::min(tile_pixels, pixel_count - offset));
        auto* pixels = image.pixels.data() + offset;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0,
            static_cast<GLsizeiptr>(count * sizeof(sony2fuji::RGB)), pixels);
        ok = glGetError() == GL_NO_ERROR &&
            dispatchCompute(*context, ssbo, lut_texture, count, lut.getSize(), readback.data());
        if (ok) {
            std::memcpy(pixels, readback.data(), static_cast<size_t>(count) * sizeof(sony2fuji::RGB));
            completed = offset + count;
        }
    }

    if (completedPixels) {
        *completedPixels = ok ? pixel_count : completed;
    }
    glDeleteTextures(1, &lut_texture);
    glDeleteBuffers(1, &ssbo);
    return ok ? ErrorCode::Success : ErrorCode::ProcessingError;
}

bool applyLutGles(const LUT3D& lut, ImageData& image, size_t* completedPixels) {
    return applyLutGlesStatus(lut, image, completedPixels) == ErrorCode::Success;
}

}
