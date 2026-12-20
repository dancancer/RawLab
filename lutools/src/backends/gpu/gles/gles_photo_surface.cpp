#include "backends/gpu/gles/gles_photo_internal.h"

namespace sony2fuji {
namespace gles_photo_detail {

#ifdef __ANDROID__
namespace {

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
#endif

}

using namespace gles_photo_detail;

#ifdef __ANDROID__
void GlesPhotoContext::ensureSurfaceStoreProgram() {
    if (!surfaceStoreProgram) {
        surfaceStoreProgram = makeProgram("photo_surface_store", kSdrSurfaceStoreShader, &programCacheStats);
    }
}

void GlesPhotoContext::ensureSurfaceBlitPipeline() {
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

void GlesPhotoContext::ensureSurfaceStatsProgram() {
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

void GlesPhotoContext::computeSurfaceStatsFromWork9(uint32_t w, uint32_t h, GpuRenderStatsRequest* stats) {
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

bool GlesPhotoContext::tryWriteSurfaceDirect(uint32_t w, uint32_t h, GlesEglImage eglImg, GLuint& eglTex) {
    if (!hwExt.hasImageStorage || !hwExt.imageTargetTexStorage) return false;
    bool wroteDirect = false;
    while (glGetError() != GL_NO_ERROR) {}
    glGenTextures(1, &eglTex);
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
        glDeleteTextures(1, &eglTex);
        eglTex = 0;
        while (glGetError() != GL_NO_ERROR) {}
    } else {
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    return wroteDirect;
}

void GlesPhotoContext::writeSurfaceBlitFallback(uint32_t w, uint32_t h, GlesEglImage eglImg, GLuint& eglTex) {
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
}

void GlesPhotoContext::waitSurfaceFence() {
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

void GlesPhotoContext::writeSurfaceRgba8FromSsbo(int srcIdx, uint32_t w, uint32_t h,
                                                       const GpuSurfaceDesc& desc,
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

    struct TexGuard {
        GLuint tex = 0;
        ~TexGuard() {
            if (tex) glDeleteTextures(1, &tex);
        }
    } texGuard;

    ensureSurfaceStoreProgram();
    if (!tryWriteSurfaceDirect(w, h, eglImg, texGuard.tex)) {
        writeSurfaceBlitFallback(w, h, eglImg, texGuard.tex);
    }
    waitSurfaceFence();
}
#else
void GlesPhotoContext::writeSurfaceRgba8FromSsbo(int, uint32_t, uint32_t, const GpuSurfaceDesc&,
                                                       GpuRenderStatsRequest*) {
    throw GpuCapabilityLimitError("GLES AHardwareBuffer surface output is only supported on Android");
}
#endif

bool glesSupportsHardwareBufferSurface() noexcept {
#ifdef __ANDROID__
    enum class HwBufferProbeState : uint8_t { Unprobed, Unsupported, Supported };
    static std::mutex probeMutex;
    static std::atomic<HwBufferProbeState> cached{HwBufferProbeState::Unprobed};
    auto state = cached.load(std::memory_order_acquire);
    if (state != HwBufferProbeState::Unprobed) return state == HwBufferProbeState::Supported;
    std::lock_guard<std::mutex> lock(probeMutex);
    state = cached.load(std::memory_order_relaxed);
    if (state != HwBufferProbeState::Unprobed) return state == HwBufferProbeState::Supported;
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
                    EglContextBinding binding(dpy, surf, ctx);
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
    cached.store(supported ? HwBufferProbeState::Supported : HwBufferProbeState::Unsupported,
                 std::memory_order_release);
    return supported;
#else
    return false;
#endif
}

}
