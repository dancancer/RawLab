#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {
namespace {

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

bool anyBufferLive(const GLuint* bufs, const size_t* caps, int start, int count) noexcept {
    for (int i = start; i < count; ++i) {
        if (bufs[i] && caps[i] > 0u) return true;
    }
    return false;
}

void shrinkBufferGroup(GLuint* bufs, size_t* caps, int start, int count) noexcept {
    for (int i = start; i < count; ++i) {
        if (bufs[i] && caps[i] > 0u) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, bufs[i]);
            glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
            caps[i] = 0u;
        }
    }
}

void deleteProgramIfSet(GLuint& prog) noexcept {
    if (prog) {
        glDeleteProgram(prog);
        prog = 0;
    }
}

void deleteBufferIfSet(GLuint& buf) noexcept {
    if (buf) {
        glDeleteBuffers(1, &buf);
        buf = 0;
    }
}

}

namespace gles_photo_detail {

EGLDisplay sharedDisplay(bool* outRejectedUnsupported) {
    // Android's display is shared with HWUI. Keep one process-level initialization;
    // session teardown must not terminate other clients' contexts on that display.
    static EGLDisplay display = EGL_NO_DISPLAY;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (outRejectedUnsupported) *outRejectedUnsupported = false;
    if (display == EGL_NO_DISPLAY) {
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
        display = sony2fuji::openGlesOffscreenDisplay(outRejectedUnsupported);
#else
        auto candidate = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (candidate != EGL_NO_DISPLAY && eglInitialize(candidate, nullptr, nullptr)) display = candidate;
#endif
    }
    return display;
}

void checkGL() {
    const auto error = glGetError();
    if (error != GL_NO_ERROR) throw GlesFailure(error);
}

GLuint makeProgram(const char* label, const std::string& sourceText,
    gles_detail::GlesProgramCacheStats* stats) {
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

EglContextBinding::EglContextBinding(EGLDisplay d, EGLSurface s, EGLContext c)
    : previousDisplay(eglGetCurrentDisplay()),
      previousContext(eglGetCurrentContext()),
      previousRead(eglGetCurrentSurface(EGL_READ)),
      previousDraw(eglGetCurrentSurface(EGL_DRAW)),
      previousApi(eglQueryAPI()),
      display(d) {
    bound = eglBindAPI(EGL_OPENGL_ES_API) && eglMakeCurrent(d, s, s, c);
    if (!bound) error = eglGetError();
}

EglContextBinding::~EglContextBinding() {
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

ScopedSsboReadMap::ScopedSsboReadMap(GLuint buf, size_t offsetBytes, size_t bytes) : buffer(buf) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    ptr = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(offsetBytes),
                           static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT);
    if (!ptr) {
        checkGL();
        throw std::runtime_error("GPU readback failed");
    }
}

void ScopedSsboReadMap::finish() {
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

ScopedSsboReadMap::~ScopedSsboReadMap() {
    if (ptr) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    }
}

bool mapAnalogGpuError(RenderStatus st, const char* stageName, GpuRenderOutcome& outcome) {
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
}

bool failGpuFilter(const char* fallbackMessage, GpuRenderOutcome& outcome, ErrorCode err) {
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
}

}

using namespace gles_photo_detail;

GlesPhotoContext::~GlesPhotoContext() {
    if (context != EGL_NO_CONTEXT) {
        {
            Binding binding(display, surface, context);
            if (binding.bound) {
                analogReleaseGpuDevice(RAWLAB_ANALOG_GPU_GLES, context);
                glDeleteBuffers(7, buffers);
                if (filterBuffers[0]) glDeleteBuffers(6, filterBuffers);
                if (workBuffers[0]) glDeleteBuffers(10, workBuffers);
                if (lmBuffers[0]) glDeleteBuffers(5, lmBuffers);
                if (lmBuildDescBuf) glDeleteBuffers(1, &lmBuildDescBuf);
                if (chromaBuffers[0]) glDeleteBuffers(8, chromaBuffers);
                if (chromaCoarseBufs[0]) glDeleteBuffers(4, chromaCoarseBufs);
                if (spotHealBuffers[0]) glDeleteBuffers(2, spotHealBuffers);
                deleteBufferIfSet(texV5FieldBuf);
                deleteBufferIfSet(maskClarityFieldBuf);
                deleteBufferIfSet(filterUbo);
                deleteBufferIfSet(basicFieldUbo);
                deleteBufferIfSet(atmoUbo);
                deleteBufferIfSet(chromaUbo);
                deleteBufferIfSet(geometryUbo);
                deleteBufferIfSet(outputPostUbo);
                deleteBufferIfSet(lmUbo);
                deleteProgramIfSet(filterProgram);
                deleteProgramIfSet(spotHealProgram);
                deleteProgramIfSet(basicFieldProgram);
                deleteProgramIfSet(atmoProgram);
                for (GLuint& chromaProgram : chromaPrograms) {
                    deleteProgramIfSet(chromaProgram);
                }
                deleteProgramIfSet(geometryProgram);
                deleteProgramIfSet(outputPostProgram);
                deleteProgramIfSet(lmMasksProgram);
                deleteProgramIfSet(lmBlurProgram);
#ifdef SONY2FUJI_GLES_HAS_SURFACE
                deleteProgramIfSet(surfaceStoreProgram);
                deleteProgramIfSet(surfaceStatsProgram);
                deleteProgramIfSet(surfaceBlitProgram);
                if (surfaceStagingTex) glDeleteTextures(1, &surfaceStagingTex);
                if (surfaceFbo) glDeleteFramebuffers(1, &surfaceFbo);
                if (surfaceVao) glDeleteVertexArrays(1, &surfaceVao);
                deleteBufferIfSet(statsHistBuf);
                deleteBufferIfSet(statsClipBuf);
#endif
                deleteBufferIfSet(curveUbo);
                deleteBufferIfSet(dcpUbo);
                deleteBufferIfSet(colorScienceUbo);
                deleteBufferIfSet(spatialUbo);
                if (texture) glDeleteTextures(1, &texture);
                deleteProgramIfSet(program);
                deleteProgramIfSet(spatialProgram);
                deleteProgramIfSet(analogUploadProgram);
                deleteProgramIfSet(analogReadbackProgram);
            }
        }
        eglDestroyContext(display, context);
    }
    if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
}

void GlesPhotoContext::initialize() {
    bool rejectedUnsupported = false;
    display = sharedDisplay(&rejectedUnsupported);
    if (display == EGL_NO_DISPLAY) {
        throw GpuUnavailableError(rejectedUnsupported ? kNouveauGlesUnsupportedMessage : "EGL display unavailable");
    }
    if (glesDisplayUsesUnsupportedDriver(display)) {
        throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
    }
    EGLConfig config{};
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
    if (!sony2fuji::createGlesOffscreenSurface(display, false, config, surface))
        throw GpuUnavailableError("EGL compute config unavailable");
    const bool surfaceOk = true;
#else
    const EGLint configAttributes[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
    EGLint count = 0;
    if (!eglChooseConfig(display, configAttributes, &config, 1, &count) || count == 0)
        throw GpuUnavailableError("EGL compute config unavailable");
    const EGLint surfaceAttributes[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    surface = eglCreatePbufferSurface(display, config, surfaceAttributes);
    const bool surfaceOk = (surface != EGL_NO_SURFACE);
#endif
    const EGLint contextAttributes[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    const auto previousApi = eglQueryAPI();
    if (eglBindAPI(EGL_OPENGL_ES_API)) {
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
    }
    if (previousApi != EGL_NONE) eglBindAPI(previousApi);
    if (!surfaceOk || context == EGL_NO_CONTEXT) throw std::runtime_error("EGL context creation failed");
    Binding binding(display, surface, context);
    if (!binding.bound) throw std::runtime_error("EGL binding failed");
    if (glesCurrentContextUsesUnsupportedDriver(display)) throw GpuUnavailableError(kNouveauGlesUnsupportedMessage);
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
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    tex2DLimit = maxTexture2D;
#endif
    glGetIntegerv(GL_MAX_COMPUTE_SHARED_MEMORY_SIZE, &maxSharedMem);
    glGetIntegerv(GL_MAX_COMPUTE_SHADER_STORAGE_BLOCKS, &maxSsboBlocks);
    if (invocations < int(kWorkgroup) || groupSize < int(kWorkgroup) || groups < 1 || block <= 0 || maxSsboBlocks < 4)
        throw GpuUnavailableError("Insufficient compute limits");
#ifdef SONY2FUJI_GLES_HAS_SURFACE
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
    glesLogInfo("%s; %s; SSBO=%lld; groups=%d; texture3D=%d",
        glGetString(GL_RENDERER), glGetString(GL_VERSION), static_cast<long long>(block), groups, textureLimit);
}

void GlesPhotoContext::sizeUniform(const char* name, uint32_t width, uint32_t height) {
    glUniform2ui(uniform(name), width, height);
}

void GlesPhotoContext::matrixUniform(const char* name, const ColorConverter::Matrix3x3& matrix) {
    float values[9];
    for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) values[col * 3 + row] = matrix[row][col];
    glUniformMatrix3fv(uniform(name), 1, GL_FALSE, values);
}

void GlesPhotoContext::allocate(int index, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("SSBO size exceeds device limit");
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[index]);
    if (capacities[index] != bytes) {
        capacities[index] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL(); capacities[index] = bytes;
    }
}

void GlesPhotoContext::upload(const RGB* data, size_t bytes) {
    checkProcessingCancellation();
    allocate(0, bytes);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes), data);
    checkGL();
}

void GlesPhotoContext::readBufferRange(int index, size_t offsetPixels, RGB* destination, size_t count) {
    if (count == 0u) return;
    checkProcessingCancellation();
    const size_t bytes = count * sizeof(RGB);
    ScopedSsboReadMap map(buffers[index], offsetPixels * sizeof(RGB), bytes);
    std::memcpy(destination, map.ptr, bytes);
    map.finish();
    ++readbacks;
    checkProcessingCancellation();
}

void GlesPhotoContext::readBuffer(int index, RGB* destination, size_t bytes) {
    checkProcessingCancellation();
    ScopedSsboReadMap map(buffers[index], bytes);
    std::memcpy(destination, map.ptr, bytes);
    map.finish();
    ++readbacks;
    checkProcessingCancellation();
}

void GlesPhotoContext::shrinkSsbo(GLuint buf, size_t& cap) noexcept {
    if (buf && cap > 0u) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
        glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
        cap = 0u;
    }
}

void GlesPhotoContext::ensureFilterProgram() {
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

void GlesPhotoContext::allocateFilter(int idx, size_t bytes) {
    if (bytes == 0 || bytes > blockLimit) throw GpuCapabilityLimitError("GLES filter SSBO exceeds device limit");
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, filterBuffers[idx]);
    if (filterCapacities[idx] != bytes) {
        filterCapacities[idx] = 0;
        glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(bytes), nullptr, GL_DYNAMIC_COPY);
        checkGL();
        filterCapacities[idx] = bytes;
    }
}

void GlesPhotoContext::dispatchFilter(FilterParams params, GLuint srcA, GLuint srcB, GLuint outA, GLuint outB) {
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

void GlesPhotoContext::releaseSourceCache() {
    cachedMode = CacheMode::None;
    cachedRevision = 0;
    cachedWidth = 0;
    cachedHeight = 0;
    cachedAreaResize = false;
    basicFieldCacheKey = 0;
    basicFieldCacheW = 0;
    basicFieldCacheH = 0;
    basicQuantilesKey = 0;
    basicQuantiles = {};
    dehazeCacheKey = 0;
    clarityCacheKey = 0;
    maskClarityCacheKey = 0;
    texV5CacheKey = 0;
    lmBrushPool.clear();
    if (context != EGL_NO_CONTEXT && ((buffers[1] && capacities[1] > 0) || (lmBuffers[4] && lmCapacities[4] > 0))) {
        Binding binding(display, surface, context);
        if (binding.bound) {
            if (buffers[1] && capacities[1] > 0) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
                glBufferData(GL_SHADER_STORAGE_BUFFER, 0, nullptr, GL_DYNAMIC_COPY);
                capacities[1] = 0;
            }
            if (lmBuffers[4] && lmCapacities[4] > 0) {
                shrinkSsbo(lmBuffers[4], lmCapacities[4]);
            }
            while (glGetError() != GL_NO_ERROR) {}
        }
    }
}

void GlesPhotoContext::releaseWorkspace() {
    basicFieldCacheKey = 0;
    basicFieldCacheW = 0;
    basicFieldCacheH = 0;
    basicQuantilesKey = 0;
    basicQuantiles = {};
    dehazeCacheKey = 0;
    clarityCacheKey = 0;
    maskClarityCacheKey = 0;
    texV5CacheKey = 0;
    spotHealCacheKey = 0;
    if (context == EGL_NO_CONTEXT) return;
    bool anyLive = anyBufferLive(buffers, capacities, 0, 1) ||
                   anyBufferLive(buffers, capacities, 2, 7) ||
                   anyBufferLive(filterBuffers, filterCapacities, 1, 6) ||
                   anyBufferLive(workBuffers, workCapacities, 0, 10) ||
                   anyBufferLive(lmBuffers, lmCapacities, 0, 5) ||
                   (lmBuildDescBuf != 0 && lmBuildDescCap > 0) ||
                   (texV5FieldBuf != 0 && texV5FieldCap > 0) ||
                   (maskClarityFieldBuf != 0 && maskClarityFieldCap > 0) ||
                   anyBufferLive(chromaBuffers, chromaCapacities, 0, 8) ||
                   anyBufferLive(chromaCoarseBufs, chromaCoarseCapacities, 0, 4) ||
                   anyBufferLive(spotHealBuffers, spotHealCapacities, 0, 2);
#ifdef SONY2FUJI_GLES_HAS_SURFACE
    if (surfaceStagingTex != 0 || (statsClipBuf != 0 && statsClipCapacity > 0)) {
        anyLive = true;
    }
#endif
    if (!anyLive) return;
    Binding binding(display, surface, context);
    if (binding.bound) {
        shrinkBufferGroup(buffers, capacities, 0, 1);
        shrinkBufferGroup(buffers, capacities, 2, 7);
        shrinkBufferGroup(filterBuffers, filterCapacities, 1, 6);
        shrinkBufferGroup(workBuffers, workCapacities, 0, 10);
        shrinkBufferGroup(lmBuffers, lmCapacities, 0, 5);
        if (lmBuildDescBuf && lmBuildDescCap > 0) shrinkSsbo(lmBuildDescBuf, lmBuildDescCap);
        if (texV5FieldBuf && texV5FieldCap > 0) shrinkSsbo(texV5FieldBuf, texV5FieldCap);
        if (maskClarityFieldBuf && maskClarityFieldCap > 0) shrinkSsbo(maskClarityFieldBuf, maskClarityFieldCap);
        lmBrushPool.clear();
        lmDescHash = 0;
        lmDescNeedsSample = false;
        shrinkBufferGroup(chromaBuffers, chromaCapacities, 0, 8);
        shrinkBufferGroup(chromaCoarseBufs, chromaCoarseCapacities, 0, 4);
        shrinkBufferGroup(spotHealBuffers, spotHealCapacities, 0, 2);
#ifdef SONY2FUJI_GLES_HAS_SURFACE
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

size_t GlesPhotoContext::sourceCacheBytes() const noexcept {
    return capacities[1];
}

size_t GlesPhotoContext::workspaceBytes() const noexcept {
    size_t total = 0u;
    for (int idx : {0, 2, 3, 4, 5, 6}) total += capacities[idx];
    for (size_t cap : filterCapacities) total += cap;
    for (size_t cap : workCapacities) total += cap;
    for (size_t cap : lmCapacities) total += cap;
    total += lmBuildDescCap;
    total += texV5FieldCap;
    total += maskClarityFieldCap;
    for (size_t cap : chromaCapacities) total += cap;
    for (size_t cap : chromaCoarseCapacities) total += cap;
    for (size_t cap : spotHealCapacities) total += cap;
    return total;
}

void GlesPhotoContext::clearStickyErrors() {
    Binding binding(display, surface, context);
    if (binding.bound) {
        while (glGetError() != GL_NO_ERROR) {}
    }
}

void GlesPhotoContext::ensureAnalogTransferPrograms() {
    if (!analogUploadProgram) analogUploadProgram = makeProgram("analog_upload", kAnalogUploadShader, &programCacheStats);
    if (!analogReadbackProgram) analogReadbackProgram = makeProgram("analog_readback", kAnalogReadbackShader, &programCacheStats);
}

void GlesPhotoContext::copySsboToAnalogTexture(int srcSlot, GLuint tex, uint32_t w, uint32_t h) {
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

void GlesPhotoContext::copyAnalogTextureToSsbo(GLuint tex, int dstSlot, uint32_t w, uint32_t h) {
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

GLuint GlesPhotoContext::createAnalogTexture(int w, int h) {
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

void GlesPhotoContext::uploadAnalogTexture(GLuint tex, const ImageData& src) {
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

void GlesPhotoContext::readAnalogTexture(GLuint tex, ImageData& dst) {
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

}
