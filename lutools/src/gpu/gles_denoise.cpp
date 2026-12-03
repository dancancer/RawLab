#include "compute_denoise.h"
#include "gles_program_cache.h"
#include "gles_recovery.h"
#include "compute_denoise_shader.h"
#include "photo_film_optics_shader.h"
#include "filter_buffer_pool.h"
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

namespace sony2fuji {
namespace {
constexpr GLuint groupSize = 128;
void checked() {
    const auto error = glGetError();
    if (error != GL_NO_ERROR) throw GlesFailure(error);
}
struct Binding final : FilterContext {
    EGLDisplay previousDisplay = eglGetCurrentDisplay();
    EGLContext previousContext = eglGetCurrentContext();
    EGLSurface previousRead = eglGetCurrentSurface(EGL_READ), previousDraw = eglGetCurrentSurface(EGL_DRAW);
    EGLenum previousApi = eglQueryAPI();
    EGLDisplay display;
    void (*onUnbind)(void*) = nullptr;
    void* unbindArg = nullptr;
    Binding(EGLDisplay d, EGLSurface surface, EGLContext context,
            void (*trim)(void*) = nullptr, void* arg = nullptr)
        : display(d), onUnbind(trim), unbindArg(arg) {
        if (!eglBindAPI(EGL_OPENGL_ES_API) || !eglMakeCurrent(d, surface, surface, context)) {
            const EGLint error = eglGetError();
            if (previousApi != EGL_NONE) eglBindAPI(previousApi);
            throw sony2fuji::EglFailure(error);
        }
    }
    ~Binding() override {
        // 先在 GLES 上下文仍绑定时裁剪超额空闲缓冲，再解绑并恢复调用方上下文。
        if (onUnbind) onUnbind(unbindArg);
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (previousApi != EGL_NONE) eglBindAPI(previousApi);
        if (previousContext != EGL_NO_CONTEXT) eglMakeCurrent(previousDisplay, previousDraw, previousRead, previousContext);
    }
};
struct Buffer final : FilterBuffer {
    GLuint name = 0;
    ~Buffer() override {
        if (name && eglGetCurrentContext() != EGL_NO_CONTEXT) glDeleteBuffers(1, &name);
    }
};

const char* prefix = R"glsl(#version 310 es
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

class Device final : public FilterDevice {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    bool ownsContext = true;
    bool ownsSurface = true;
    GLuint program = 0, constants = 0;
    FilterBufferPtr dummy;
    FilterBufferPool pool;
    size_t blockLimit = 0;
    uint32_t dispatchLimit = 0;
    FilterBufferPtr createBuffer(size_t count, const float* input) {
        if (!count || count > blockLimit / sizeof(float)) throw GpuCapabilityLimitError("GLES filter buffer exceeds device limit");
        auto buffer = std::make_unique<Buffer>();
        glGenBuffers(1, &buffer->name); glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer->name);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(count * sizeof(float)), input, GL_DYNAMIC_COPY);
        checked();
        return buffer;
    }
public:
    ~Device() override {
        if (context != EGL_NO_CONTEXT) {
            try {
                auto scope = activate();
                pool.clear();
                dummy.reset();
                if (constants) {
                    glDeleteBuffers(1, &constants);
                    constants = 0;
                }
                if (program) {
                    glDeleteProgram(program);
                    program = 0;
                }
            } catch (...) { }
            if (ownsContext) {
                eglDestroyContext(display, context);
            }
            context = EGL_NO_CONTEXT;
        }
        if (surface != EGL_NO_SURFACE) {
            if (ownsSurface) {
                eglDestroySurface(display, surface);
            }
            surface = EGL_NO_SURFACE;
        }
        // Never terminate Android's process-wide display, shared with HWUI.
    }
    void initialize(EGLDisplay nativeDisplay = EGL_NO_DISPLAY, EGLContext nativeContext = EGL_NO_CONTEXT,
                    EGLSurface nativeSurface = EGL_NO_SURFACE) {
        if (nativeDisplay != EGL_NO_DISPLAY && nativeContext != EGL_NO_CONTEXT && nativeSurface != EGL_NO_SURFACE) {
            display = nativeDisplay;
            context = nativeContext;
            surface = nativeSurface;
            ownsContext = false;
            ownsSurface = false;
        } else {
            display = nativeDisplay != EGL_NO_DISPLAY ? nativeDisplay : eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY || (nativeDisplay == EGL_NO_DISPLAY && !eglInitialize(display, nullptr, nullptr))) {
                throw GpuUnavailableError("EGL filter display unavailable");
            }
            const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
            EGLConfig config{}; EGLint count = 0;
            if (!eglChooseConfig(display, attributes, &config, 1, &count) || count == 0) {
                throw GpuUnavailableError("EGL filter config unavailable");
            }
            const EGLint surfaceAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            ownsSurface = true;
            const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
            const auto previousApi = eglQueryAPI();
            if (eglBindAPI(EGL_OPENGL_ES_API)) {
                context = eglCreateContext(display, config, nativeContext, contextAttributes);
            }
            if (previousApi != EGL_NONE) eglBindAPI(previousApi);
            ownsContext = true;
        }
        auto scope = activate();
        GLint major = 0, minor = 0, invocations = 0, size = 0, groups = 0, blocks = 0;
        GLint64 bytes = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major); glGetIntegerv(GL_MINOR_VERSION, &minor);
        glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 0, &size);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &groups);
        glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &blocks);
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &bytes);
        if (major < 3 || (major == 3 && minor < 1) || invocations < int(groupSize) || size < int(groupSize) ||
            groups <= 0 || blocks < 4 || bytes <= 0) throw GpuUnavailableError("GLES 3.1 filter limits unavailable");
        blockLimit = static_cast<size_t>(bytes);
        dispatchLimit = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(groups) * groupSize, UINT32_MAX));
        const std::string source = std::string(prefix) + kFilmOpticsSharedShaderBody + filterShaderBody() +
            "\nvoid main() { filterPixel(baseIndex + gl_GlobalInvocationID.x); }\n";
        std::string shaderError;
        program = gles_detail::compileAndLinkComputeProgramCached("denoise", source.c_str(), nullptr, &shaderError);
        if (!program) {
            throw std::runtime_error(shaderError.empty() ? "GLES filter shader compile/link failed"
                : std::string("GLES filter shader: ") + shaderError);
        }
        glGenBuffers(1, &constants); glBindBuffer(GL_UNIFORM_BUFFER, constants);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(FilterParams), nullptr, GL_DYNAMIC_DRAW);
        dummy = createBuffer(1, nullptr);
        checked();
    }
    std::unique_ptr<FilterContext> activate() override {
        if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) throw std::runtime_error("GLES filter initialization failed");
        return std::make_unique<Binding>(
            display, surface, context,
            [](void* ctx) { static_cast<FilterBufferPool*>(ctx)->trimIdleToBudget(); },
            &pool);
    }
    void trimPool() override { pool.trimIdleToBudget(); }
    FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        if (!count || count > blockLimit / sizeof(float)) throw GpuCapabilityLimitError("GLES filter buffer exceeds device limit");
        return pool.acquire(count, input,
            [this](size_t n, const float* data) { return createBuffer(n, data); },
            [this](FilterBuffer& buf, size_t n, const float* data) { write(buf, n, data); });
    }
    void write(FilterBuffer& buffer, size_t count, const float* input) override {
        if (!count || count > blockLimit / sizeof(float)) throw GpuCapabilityLimitError("GLES filter buffer exceeds device limit");
        if (!input) return;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<Buffer&>(buffer.underlying()).name);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(float)), input);
        checked();
    }
    void dispatch(FilterParams params, FilterBuffer& source, FilterBuffer* other,
                  FilterBuffer& output, FilterBuffer* second = nullptr) override {
        glUseProgram(program);
        FilterBuffer* buffers[] = {&source, other ? other : dummy.get(), &output, second ? second : dummy.get()};
        for (GLuint i = 0; i < 4; ++i)
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, static_cast<Buffer&>(buffers[i]->underlying()).name);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, constants);
        for (uint32_t offset = 0; offset < params.count;) {
            const uint32_t chunk = std::min(dispatchLimit, params.count - offset);
            params.baseIndex = offset;
            glBindBuffer(GL_UNIFORM_BUFFER, constants);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(params), &params);
            glDispatchCompute((chunk + groupSize - 1) / groupSize, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checked(); offset += chunk;
        }
        for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
    }
    void read(FilterBuffer& buffer, size_t count, float* output) override {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<Buffer&>(buffer.underlying()).name);
        const auto bytes = static_cast<GLsizeiptr>(count * sizeof(float));
        const auto mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, bytes, GL_MAP_READ_BIT);
        if (!mapped) {
            checked();
            throw std::runtime_error("GLES filter readback failed");
        }
        std::memcpy(output, mapped, static_cast<size_t>(bytes));
        if (!glUnmapBuffer(GL_SHADER_STORAGE_BUFFER)) {
            checked();
            throw std::runtime_error("GLES filter buffer contents lost");
        }
        checked();
    }
    void clearErrors() override {
        try {
            auto scope = activate();
            while (glGetError() != GL_NO_ERROR) {}
        } catch (...) {}
    }
};
} // namespace
std::unique_ptr<FilterDevice> createGlesFilterDevice(
    void* nativeDisplay, void* nativeContext, void* nativeSurface) {
    auto device = std::make_unique<Device>();
    device->initialize(
        nativeDisplay ? static_cast<EGLDisplay>(nativeDisplay) : EGL_NO_DISPLAY,
        nativeContext ? static_cast<EGLContext>(nativeContext) : EGL_NO_CONTEXT,
        nativeSurface ? static_cast<EGLSurface>(nativeSurface) : EGL_NO_SURFACE);
    return device;
}
} // namespace sony2fuji
