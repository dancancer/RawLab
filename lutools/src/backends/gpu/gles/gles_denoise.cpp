#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/eaw_gpu.h"
#include "backends/gpu/gles/gles_eaw_shader.h"
#include "backends/gpu/gles/gles_program_cache.h"
#include "backends/gpu/gles/gles_recovery.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/common/filter_buffer_pool.h"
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
    GLuint program = 0, captureProgram = 0, constants = 0;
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
                if (captureProgram) {
                    glDeleteProgram(captureProgram);
                    captureProgram = 0;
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
        const bool reuseCaller =
            nativeDisplay != EGL_NO_DISPLAY && nativeContext != EGL_NO_CONTEXT &&
            (nativeSurface != EGL_NO_SURFACE
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
             || sony2fuji::glesHasExtensionToken(eglQueryString(nativeDisplay, EGL_EXTENSIONS), "EGL_KHR_surfaceless_context")
#endif
            );
        if (reuseCaller) {
            display = nativeDisplay;
            context = nativeContext;
            surface = nativeSurface;
            ownsContext = false;
            ownsSurface = false;
        } else {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
            bool rejectedUnsupported = false;
            display = nativeDisplay != EGL_NO_DISPLAY
                ? nativeDisplay : sony2fuji::openGlesOffscreenDisplay(&rejectedUnsupported);
            if (display == EGL_NO_DISPLAY) {
                throw GpuUnavailableError(rejectedUnsupported ? kNouveauGlesUnsupportedMessage : "EGL filter display unavailable");
            }
            if (glesDisplayUsesUnsupportedDriver(display)) {
                throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
            }
            EGLConfig config{};
            if (!sony2fuji::createGlesOffscreenSurface(display, false, config, surface)) {
                throw GpuUnavailableError("EGL filter config unavailable");
            }
            ownsSurface = (surface != EGL_NO_SURFACE);
#else
            display = nativeDisplay != EGL_NO_DISPLAY ? nativeDisplay : eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY || (nativeDisplay == EGL_NO_DISPLAY && !eglInitialize(display, nullptr, nullptr))) {
                throw GpuUnavailableError("EGL filter display unavailable");
            }
            if (glesDisplayUsesUnsupportedDriver(display)) {
                throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
            }
            const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
            EGLConfig config{}; EGLint count = 0;
            if (!eglChooseConfig(display, attributes, &config, 1, &count) || count == 0) {
                throw GpuUnavailableError("EGL filter config unavailable");
            }
            const EGLint surfaceAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            ownsSurface = true;
#endif
            const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
            const auto previousApi = eglQueryAPI();
            if (eglBindAPI(EGL_OPENGL_ES_API)) {
                context = eglCreateContext(display, config, nativeContext, contextAttributes);
            }
            if (previousApi != EGL_NONE) eglBindAPI(previousApi);
            ownsContext = true;
        }
        auto scope = activate();
        if (glesCurrentContextUsesUnsupportedDriver(display)) {
            throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
        }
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
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
        if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) throw std::runtime_error("GLES filter initialization failed");
#else
        if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) throw std::runtime_error("GLES filter initialization failed");
#endif
        return std::make_unique<Binding>(
            display, surface, context,
            [](void* ctx) { static_cast<FilterBufferPool*>(ctx)->trimIdleToBudget(); },
            &pool);
    }
    void releaseIdleBuffers() override { pool.releaseIdle(); }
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
        GLuint activeProgram = program;
        if (params.stage >= static_cast<uint32_t>(FilterStage::CaptureGaussH)) {
            if (!captureProgram) {
                const std::string csSource = std::string(prefix) + captureSharpeningShaderBody() +
                    "\nvoid main() { captureSharpeningPixel(baseIndex + gl_GlobalInvocationID.x); }\n";
                std::string shaderError;
                captureProgram = gles_detail::compileAndLinkComputeProgramCached("capture_sharpening", csSource.c_str(), nullptr, &shaderError);
                if (!captureProgram) {
                    throw std::runtime_error(shaderError.empty() ? "GLES capture sharpening shader compile/link failed"
                        : std::string("GLES capture sharpening shader: ") + shaderError);
                }
            }
            activeProgram = captureProgram;
        }
        glUseProgram(activeProgram);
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

class GlesEawDevice final : public EawDevice {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    bool ownsContext = true;
    bool ownsSurface = true;
    GLuint programs[static_cast<int>(GlesEawKernel::Count)]{};
    GLuint constants = 0;
    FilterBufferPtr dummy;
    FilterBufferPool pool;
    size_t blockLimit = 0;
    uint32_t dispatchLimit = 0;

    FilterBufferPtr createBuffer(size_t count, const float* input) {
        if (!count || count > blockLimit / sizeof(float)) {
            throw GpuCapabilityLimitError("GLES C5 EAW buffer exceeds device limit");
        }
        auto buffer = std::make_unique<Buffer>();
        glGenBuffers(1, &buffer->name);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer->name);
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(count * sizeof(float)), input, GL_DYNAMIC_COPY);
        checked();
        return buffer;
    }

    static EawShaderParams makeBaseParams(const EawGpuModel& model, const float opp3[3]) {
        EawShaderParams p{};
        for (int c = 0; c < 3; ++c) {
            p.normA[c] = model.a[c];
            p.normB[c] = model.b[c];
            p.normR[c] = model.r[c];
            p.sqrtB[c] = model.sqrtB[c];
            p.opp[c] = opp3[c];
        }
        return p;
    }

    void runProgramThreads(GlesEawKernel kernel, EawShaderParams params, size_t totalItems,
                           FilterBuffer* in0, FilterBuffer* in1, FilterBuffer* out0, FilterBuffer* out1) {
        if (totalItems == 0) return;
        glUseProgram(programs[static_cast<int>(kernel)]);
        FilterBuffer* buffers[] = {
            in0 ? in0 : dummy.get(),
            in1 ? in1 : dummy.get(),
            out0 ? out0 : dummy.get(),
            out1 ? out1 : dummy.get()
        };
        for (GLuint i = 0; i < 4; ++i) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, static_cast<Buffer&>(buffers[i]->underlying()).name);
        }
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, constants);
        const uint32_t total = static_cast<uint32_t>(totalItems);
        for (uint32_t offset = 0; offset < total;) {
            const uint32_t chunk = std::min(dispatchLimit, total - offset);
            params.extra = offset;
            glBindBuffer(GL_UNIFORM_BUFFER, constants);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(params), &params);
            glDispatchCompute((chunk + groupSize - 1u) / groupSize, 1, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            checked();
            offset += chunk;
        }
        for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
    }

    void runProgramGroups(GlesEawKernel kernel, const EawShaderParams& params, uint32_t numGroups,
                          FilterBuffer* in0, FilterBuffer* out0) {
        if (numGroups == 0) return;
        glUseProgram(programs[static_cast<int>(kernel)]);
        FilterBuffer* buffers[] = {
            in0 ? in0 : dummy.get(),
            dummy.get(),
            out0 ? out0 : dummy.get(),
            dummy.get()
        };
        for (GLuint i = 0; i < 4; ++i) {
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, static_cast<Buffer&>(buffers[i]->underlying()).name);
        }
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, constants);
        glBindBuffer(GL_UNIFORM_BUFFER, constants);
        glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(params), &params);
        glDispatchCompute(numGroups, 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
        checked();
        for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
    }

public:
    ~GlesEawDevice() override {
        if (context != EGL_NO_CONTEXT) {
            try {
                auto scope = activate();
                pool.clear();
                dummy.reset();
                if (constants) {
                    glDeleteBuffers(1, &constants);
                    constants = 0;
                }
                for (GLuint& prog : programs) {
                    if (prog) {
                        glDeleteProgram(prog);
                        prog = 0;
                    }
                }
            } catch (...) {}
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
    }

    void initialize(EGLDisplay nativeDisplay = EGL_NO_DISPLAY, EGLContext nativeContext = EGL_NO_CONTEXT,
                    EGLSurface nativeSurface = EGL_NO_SURFACE) {
        const bool reuseCaller =
            nativeDisplay != EGL_NO_DISPLAY && nativeContext != EGL_NO_CONTEXT &&
            (nativeSurface != EGL_NO_SURFACE
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
             || sony2fuji::glesHasExtensionToken(eglQueryString(nativeDisplay, EGL_EXTENSIONS), "EGL_KHR_surfaceless_context")
#endif
            );
        if (reuseCaller) {
            display = nativeDisplay;
            context = nativeContext;
            surface = nativeSurface;
            ownsContext = false;
            ownsSurface = false;
        } else {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
            bool rejectedUnsupported = false;
            display = nativeDisplay != EGL_NO_DISPLAY
                ? nativeDisplay : sony2fuji::openGlesOffscreenDisplay(&rejectedUnsupported);
            if (display == EGL_NO_DISPLAY) {
                throw GpuUnavailableError(rejectedUnsupported ? kNouveauGlesUnsupportedMessage : "EGL C5 EAW display unavailable");
            }
            if (glesDisplayUsesUnsupportedDriver(display)) {
                throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
            }
            EGLConfig config{};
            if (!sony2fuji::createGlesOffscreenSurface(display, false, config, surface)) {
                throw GpuUnavailableError("EGL C5 EAW config unavailable");
            }
            ownsSurface = (surface != EGL_NO_SURFACE);
#else
            display = nativeDisplay != EGL_NO_DISPLAY ? nativeDisplay : eglGetDisplay(EGL_DEFAULT_DISPLAY);
            if (display == EGL_NO_DISPLAY || (nativeDisplay == EGL_NO_DISPLAY && !eglInitialize(display, nullptr, nullptr))) {
                throw GpuUnavailableError("EGL C5 EAW display unavailable");
            }
            if (glesDisplayUsesUnsupportedDriver(display)) {
                throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
            }
            const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
            EGLConfig config{};
            EGLint count = 0;
            if (!eglChooseConfig(display, attributes, &config, 1, &count) || count == 0) {
                throw GpuUnavailableError("EGL C5 EAW config unavailable");
            }
            const EGLint surfaceAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
            ownsSurface = true;
#endif
            const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
            const auto previousApi = eglQueryAPI();
            if (eglBindAPI(EGL_OPENGL_ES_API)) {
                context = eglCreateContext(display, config, nativeContext, contextAttributes);
            }
            if (previousApi != EGL_NONE) eglBindAPI(previousApi);
            ownsContext = true;
        }
        auto scope = activate();
        if (glesCurrentContextUsesUnsupportedDriver(display)) {
            throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
        }
        GLint major = 0, minor = 0, invocations = 0, size = 0, groups = 0, blocks = 0, shmem = 0;
        GLint64 bytes = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &invocations);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 0, &size);
        glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &groups);
        glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &blocks);
        glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &shmem);
        glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &bytes);
        if (major < 3 || (major == 3 && minor < 1) || invocations < int(groupSize) || size < int(groupSize) ||
            groups <= 0 || blocks < 4 || shmem < 3072 || bytes <= 0) {
            throw GpuUnavailableError("GLES 3.1 C5 EAW limits unavailable");
        }
        blockLimit = static_cast<size_t>(bytes);
        dispatchLimit = static_cast<uint32_t>(std::min<uint64_t>(uint64_t(groups) * groupSize, UINT32_MAX));

        static const char* kProgramNames[static_cast<int>(GlesEawKernel::Count)] = {
            "eaw_normalize",
            "eaw_filter_scale",
            "eaw_energy_reduce1",
            "eaw_energy_reduce2",
            "eaw_extract_patch",
            "eaw_inv_opp_diff",
            "eaw_gauss_h",
            "eaw_gauss_v",
            "eaw_restore_center"
        };
        for (int k = 0; k < static_cast<int>(GlesEawKernel::Count); ++k) {
            const std::string src = glesEawShaderSource(static_cast<GlesEawKernel>(k));
            std::string shaderError;
            programs[k] = gles_detail::compileAndLinkComputeProgramCached(
                kProgramNames[k], src.c_str(), nullptr, &shaderError);
            if (!programs[k]) {
                throw std::runtime_error(shaderError.empty() ? "GLES C5 EAW shader compile/link failed"
                    : std::string("GLES C5 EAW shader: ") + shaderError);
            }
        }
        glGenBuffers(1, &constants);
        glBindBuffer(GL_UNIFORM_BUFFER, constants);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(EawShaderParams), nullptr, GL_DYNAMIC_DRAW);
        dummy = createBuffer(1, nullptr);
        checked();
    }

    std::unique_ptr<FilterContext> activate() override {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
        if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT) {
            throw std::runtime_error("GLES C5 EAW initialization failed");
        }
#else
        if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT) {
            throw std::runtime_error("GLES C5 EAW initialization failed");
        }
#endif
        return std::make_unique<Binding>(
            display, surface, context,
            [](void* ctx) { static_cast<FilterBufferPool*>(ctx)->trimIdleToBudget(); },
            &pool);
    }

    size_t maxBufferFloats() const override { return blockLimit / sizeof(float); }
    void releaseIdleBuffers() override { pool.releaseIdle(); }
    void trimPool() override { pool.trimIdleToBudget(); }

    FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        if (!count || count > blockLimit / sizeof(float)) {
            throw GpuCapabilityLimitError("GLES C5 EAW buffer exceeds device limit");
        }
        return pool.acquire(count, input,
            [this](size_t n, const float* data) { return createBuffer(n, data); },
            [this](FilterBuffer& buf, size_t n, const float* data) { write(buf, n, data); });
    }

    void write(FilterBuffer& buffer, size_t count, const float* input) override {
        if (!count || count > blockLimit / sizeof(float)) {
            throw GpuCapabilityLimitError("GLES C5 EAW buffer exceeds device limit");
        }
        if (!input) return;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<Buffer&>(buffer.underlying()).name);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(float)), input);
        checked();
    }

    void read(FilterBuffer& buffer, size_t count, float* output) override {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, static_cast<Buffer&>(buffer.underlying()).name);
        const auto bytes = static_cast<GLsizeiptr>(count * sizeof(float));
        const auto mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, bytes, GL_MAP_READ_BIT);
        if (!mapped) {
            checked();
            throw std::runtime_error("GLES C5 EAW readback failed");
        }
        std::memcpy(output, mapped, static_cast<size_t>(bytes));
        if (!glUnmapBuffer(GL_SHADER_STORAGE_BUFFER)) {
            checked();
            throw std::runtime_error("GLES C5 EAW buffer contents lost");
        }
        checked();
    }

    void clearErrors() override {
        try {
            auto scope = activate();
            while (glGetError() != GL_NO_ERROR) {}
        } catch (...) {}
    }

    void dispatchNormalizeOpponent(
        FilterBuffer& srcRgb, FilterBuffer& coarse,
        int srcWidth, int regionX, int regionY, int regionW, int regionH,
        const EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.outWidth = uint32_t(regionW);
        p.outHeight = uint32_t(regionH);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        runProgramThreads(GlesEawKernel::NormalizeOpponent, p, size_t(regionW) * size_t(regionH),
                          &srcRgb, nullptr, &coarse, nullptr);
    }

    void dispatchFilterScale(
        FilterBuffer& coarse, FilterBuffer& next,
        FilterBuffer* detail, FilterBuffer* filtered,
        int inW, int inH, int outW, int outH,
        int offsetX, int offsetY, int step, const float invVar[3],
        int restoredOffsetX, int restoredOffsetY, int restoredW, int restoredH,
        const float thresholds[3], uint32_t flags) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(inW);
        p.inHeight = uint32_t(inH);
        p.outWidth = uint32_t(outW);
        p.outHeight = uint32_t(outH);
        p.offsetX = offsetX;
        p.offsetY = offsetY;
        p.step = uint32_t(step);
        p.restoredOffsetX = restoredOffsetX;
        p.restoredOffsetY = restoredOffsetY;
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        p.flags = flags;
        for (int c = 0; c < 3; ++c) {
            p.invVar[c] = invVar[c];
            p.thresholds[c] = thresholds[c];
        }
        FilterBuffer* out1 = (flags & 1u) ? detail : filtered;
        runProgramThreads(GlesEawKernel::FilterScale, p, size_t(outW) * size_t(outH),
                          &coarse, nullptr, &next, out1);
    }

    void dispatchEnergyReduce(
        FilterBuffer& detail, FilterBuffer& partial, FilterBuffer& tileEnergyOut,
        int detailW, int detailH, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        size_t outFloatOffset) override
    {
        (void)detailH;
        const uint32_t count = uint32_t(centerW) * uint32_t(centerH);
        const uint32_t numWg = (count + 127u) / 128u;
        EawShaderParams p1{};
        p1.inWidth = uint32_t(detailW);
        p1.outWidth = uint32_t(centerW);
        p1.offsetX = centerOffsetX;
        p1.offsetY = centerOffsetY;
        p1.count = count;
        runProgramGroups(GlesEawKernel::EnergyReduce1, p1, numWg, &detail, &partial);

        EawShaderParams p2{};
        p2.count = numWg;
        p2.extra = static_cast<uint32_t>(outFloatOffset);
        runProgramGroups(GlesEawKernel::EnergyReduce2, p2, 1u, &partial, &tileEnergyOut);
    }

    void dispatchExtractPatch(
        FilterBuffer& detail, FilterBuffer& patchOut,
        int detailW, int srcOffsetX, int srcOffsetY,
        int dstOffsetX, int dstOffsetY, int copyW, int copyH,
        size_t patchBaseFloats) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(detailW);
        p.outWidth = uint32_t(copyW);
        p.outHeight = uint32_t(copyH);
        p.offsetX = srcOffsetX;
        p.offsetY = srcOffsetY;
        p.outBaseX = uint32_t(dstOffsetX);
        p.outBaseY = uint32_t(dstOffsetY);
        p.extra = static_cast<uint32_t>(patchBaseFloats);
        runProgramGroups(GlesEawKernel::ExtractPatch, p, (uint32_t(copyW) * uint32_t(copyH) + 127u) / 128u,
                         &detail, &patchOut);
    }

    void dispatchInvOpponentAndDiff(
        FilterBuffer& filtered, FilterBuffer& srcRgb,
        FilterBuffer& normOut, FilterBuffer& diffOut,
        int srcWidth, int regionX, int regionY, int restoredW, int restoredH,
        const EawGpuModel& model, const float opp3[3]) override
    {
        auto p = makeBaseParams(model, opp3);
        p.srcWidth = uint32_t(srcWidth);
        p.regionX = uint32_t(regionX);
        p.regionY = uint32_t(regionY);
        p.restoredWidth = uint32_t(restoredW);
        p.restoredHeight = uint32_t(restoredH);
        runProgramThreads(GlesEawKernel::InvOpponentAndDiff, p, size_t(restoredW) * size_t(restoredH),
                          &filtered, &srcRgb, &normOut, &diffOut);
    }

    void dispatchGaussianBlurH(
        FilterBuffer& diffIn, FilterBuffer& tmpOut,
        int width, int height) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        runProgramThreads(GlesEawKernel::GaussianBlurH, p, size_t(width) * size_t(height),
                          &diffIn, nullptr, &tmpOut, nullptr);
    }

    void dispatchGaussianBlurV(
        FilterBuffer& tmpIn, FilterBuffer& varOut,
        int width, int height) override
    {
        EawShaderParams p{};
        p.inWidth = uint32_t(width);
        p.inHeight = uint32_t(height);
        runProgramThreads(GlesEawKernel::GaussianBlurV, p, size_t(width) * size_t(height),
                          &tmpIn, nullptr, &varOut, nullptr);
    }

    void dispatchRestoreCenter(
        FilterBuffer& normIn, FilterBuffer& varIn, FilterBuffer& centerOut,
        int restoredW, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        const EawGpuModel& model, int outWidth, int outX, int outY) override
    {
        const float zeroOpp[3]{};
        auto p = makeBaseParams(model, zeroOpp);
        p.restoredWidth = uint32_t(restoredW);
        p.outWidth = uint32_t(centerW);
        p.outHeight = uint32_t(centerH);
        p.offsetX = centerOffsetX;
        p.offsetY = centerOffsetY;
        p.outStrideWidth = uint32_t(outWidth);
        p.outBaseX = uint32_t(outX);
        p.outBaseY = uint32_t(outY);
        runProgramThreads(GlesEawKernel::RestoreCenter, p, size_t(centerW) * size_t(centerH),
                          &normIn, &varIn, &centerOut, nullptr);
    }
};
}
std::unique_ptr<FilterDevice> createGlesFilterDevice(
    void* nativeDisplay, void* nativeContext, void* nativeSurface) {
    auto device = std::make_unique<Device>();
    device->initialize(
        nativeDisplay ? static_cast<EGLDisplay>(nativeDisplay) : EGL_NO_DISPLAY,
        nativeContext ? static_cast<EGLContext>(nativeContext) : EGL_NO_CONTEXT,
        nativeSurface ? static_cast<EGLSurface>(nativeSurface) : EGL_NO_SURFACE);
    return device;
}
std::unique_ptr<EawDevice> createGlesEawDevice(
    void* nativeDisplay, void* nativeContext, void* nativeSurface) {
    auto device = std::make_unique<GlesEawDevice>();
    device->initialize(
        nativeDisplay ? static_cast<EGLDisplay>(nativeDisplay) : EGL_NO_DISPLAY,
        nativeContext ? static_cast<EGLContext>(nativeContext) : EGL_NO_CONTEXT,
        nativeSurface ? static_cast<EGLSurface>(nativeSurface) : EGL_NO_SURFACE);
    return device;
}
}
