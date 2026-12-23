#include "backends/gpu/gles/gles_photo_internal.h"
#if defined(__linux__) && !defined(__ANDROID__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sony2fuji {
namespace gles_photo_detail {

#ifdef SONY2FUJI_GLES_HAS_SURFACE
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
layout(location = 1) uniform uint uSwapRb;
void main() {
    uint x = gl_GlobalInvocationID.x;
    uint y = gl_GlobalInvocationID.y;
    if (x >= uSize.x || y >= uSize.y) return;
    uint word = words[y * uSize.x + x];
    vec4 c = unpackUnorm4x8(word);
    if (uSwapRb != 0u) c = c.bgra;
    imageStore(uOutTex, ivec2(int(x), int(y)), c);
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
    const bool hasKhrImage = hasExtToken(eglExts, "EGL_KHR_image_base") || hasExtToken(eglExts, "EGL_KHR_image");
    const bool hasGlOesEglImage = hasGlExtToken("GL_OES_EGL_image");
    ext.createImage = reinterpret_cast<FnEglCreateImageKhr>(eglGetProcAddress("eglCreateImageKHR"));
    ext.destroyImage = reinterpret_cast<FnEglDestroyImageKhr>(eglGetProcAddress("eglDestroyImageKHR"));
    ext.imageTargetTexture2D = reinterpret_cast<FnGlEglImageTargetTexture2DOes>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));
#ifdef __ANDROID__
    const bool hasNativeClientBuf = hasExtToken(eglExts, "EGL_ANDROID_get_native_client_buffer");
    const bool hasImageNativeBuf = hasExtToken(eglExts, "EGL_ANDROID_image_native_buffer");
    if (!hasNativeClientBuf || !hasImageNativeBuf || !hasKhrImage || !hasGlOesEglImage) {
        return ext;
    }
    ext.getNativeClientBuffer = reinterpret_cast<FnEglGetNativeClientBufferAndroid>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    if (!ext.getNativeClientBuffer || !ext.createImage || !ext.destroyImage || !ext.imageTargetTexture2D) {
        return ext;
    }
    ext.supported = true;
#else
    if (hasKhrImage && hasGlOesEglImage && ext.createImage && ext.destroyImage && ext.imageTargetTexture2D &&
        hasExtToken(eglExts, "EGL_EXT_image_dma_buf_import")) {
        ext.hasDmaBufImport = true;
        ext.hasDmaBufImportModifiers = hasExtToken(eglExts, "EGL_EXT_image_dma_buf_import_modifiers");
    }
    if (hasKhrImage && ext.createImage && ext.destroyImage &&
        hasExtToken(eglExts, "EGL_MESA_image_dma_buf_export") &&
        hasExtToken(eglExts, "EGL_KHR_gl_texture_2D_image")) {
        ext.exportDmaBufQuery = reinterpret_cast<FnEglExportDmaBufImageQueryMesa>(
            eglGetProcAddress("eglExportDMABUFImageQueryMESA"));
        ext.exportDmaBuf = reinterpret_cast<FnEglExportDmaBufImageMesa>(
            eglGetProcAddress("eglExportDMABUFImageMESA"));
        ext.hasDmaBufExport = (ext.exportDmaBufQuery != nullptr && ext.exportDmaBuf != nullptr);
    }
    ext.supported = ext.hasDmaBufImport || ext.hasDmaBufExport;
    if (!ext.supported) return ext;
#endif
    if (const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER))) {
        ext.isSoftwareRenderer = (std::strstr(renderer, "llvmpipe") != nullptr ||
                                  std::strstr(renderer, "softpipe") != nullptr ||
                                  std::strstr(renderer, "swrast") != nullptr ||
                                  std::strstr(renderer, "lavapipe") != nullptr);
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
    return ext;
}

#if !defined(__ANDROID__)
bool validateLinuxDmabufImportFd(
    int32_t fd,
    uint32_t w,
    uint32_t h,
    uint32_t strideBytes,
    uint64_t offsetBytes,
    bool softwareRenderer
) noexcept {
    if (fd < 0 || w == 0u || h == 0u) return false;
    const uint64_t minStride = static_cast<uint64_t>(w) * 4ull;
    if (static_cast<uint64_t>(strideBytes) < minStride ||
        strideBytes > static_cast<uint32_t>(std::numeric_limits<EGLint>::max()) ||
        offsetBytes > static_cast<uint64_t>(std::numeric_limits<EGLint>::max())) {
        return false;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0 || st.st_size < 0) {
        return false;
    }
    const uint64_t reqRows = (softwareRenderer && S_ISREG(st.st_mode))
        ? ((static_cast<uint64_t>(h) + 3ull) & ~3ull)
        : static_cast<uint64_t>(h);
    const uint64_t stride64 = static_cast<uint64_t>(strideBytes);
    if (reqRows > std::numeric_limits<uint64_t>::max() / stride64) {
        return false;
    }
    const uint64_t planeBytes = stride64 * reqRows;
    if (offsetBytes > std::numeric_limits<uint64_t>::max() - planeBytes) {
        return false;
    }
    const uint64_t needed = offsetBytes + planeBytes;
    if ((S_ISREG(st.st_mode) || st.st_size > 0) && static_cast<uint64_t>(st.st_size) < needed) {
        return false;
    }
    return true;
}
#endif
#endif

}

using namespace gles_photo_detail;

#ifdef SONY2FUJI_GLES_HAS_SURFACE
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

bool GlesPhotoContext::tryWriteSurfaceDirect(uint32_t w, uint32_t h, bool swapRb, GlesEglImage eglImg, GLuint& eglTex) {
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
            glUniform1ui(1, swapRb ? 1u : 0u);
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

void GlesPhotoContext::writeSurfaceBlitFallback(uint32_t w, uint32_t h, bool swapRb, GlesEglImage eglImg, GLuint& eglTex) {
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
            surfaceStagingW = 0;
            surfaceStagingH = 0;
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
    glUniform1ui(1, swapRb ? 1u : 0u);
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
        throw GpuCapabilityLimitError("GLES GPU surface FBO attachment incomplete");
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
            constexpr EGLint kEglConditionSatisfiedKhr = 0x30F6;
            constexpr EGLint kEglAlreadySignaledKhr = 0x30F8;
            const EGLint waitRes = hwExt.clientWaitSync(display, sync, kEglSyncFlushCommandsBitKhr, kEglForeverKhr);
            hwExt.destroySync(display, sync);
            if (waitRes != kEglConditionSatisfiedKhr && waitRes != kEglAlreadySignaledKhr) {
                glFinish();
            }
        } else {
            glFinish();
        }
    } else {
        glFinish();
    }
    checkGL();
}

void GlesPhotoContext::exportLinuxDmabufFromWork9(uint32_t w, uint32_t h, bool swapRb,
                                                   const GpuSurfaceDesc& desc) {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    auto* slot = static_cast<LinuxDmabufExportSlot*>(desc.nativeHandle);
    *slot = LinuxDmabufExportSlot{};
    if (!hwExt.hasDmaBufExport || !hwExt.exportDmaBufQuery || !hwExt.exportDmaBuf) {
        throw GpuCapabilityLimitError("EGL_MESA_image_dma_buf_export unavailable");
    }
    ScopedGlTexture exportTex;
    glGenTextures(1, &exportTex.id);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, exportTex.id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
    checkGL();
    glBindTexture(GL_TEXTURE_2D, 0);

    GlesEglImage eglImg = hwExt.createImage(
        display, context, kEglGlTexture2DKhr,
        reinterpret_cast<EGLClientBuffer>(static_cast<uintptr_t>(exportTex.id)), nullptr);
    if (!eglImg) {
        throw GpuCapabilityLimitError("eglCreateImageKHR(EGL_GL_TEXTURE_2D_KHR) failed");
    }
    struct ImageGuard {
        EGLDisplay dpy;
        FnEglDestroyImageKhr destroyFn;
        GlesEglImage img;
        ~ImageGuard() { if (img && destroyFn) destroyFn(dpy, img); }
    } imgGuard{display, hwExt.destroyImage, eglImg};

    int fourcc = 0;
    int numPlanes = 0;
    constexpr uint64_t kModInvalid = 0x00ffffffffffffffULL;
    uint64_t modifiers[4]{kModInvalid, kModInvalid, kModInvalid, kModInvalid};
    if (!hwExt.exportDmaBufQuery(display, eglImg, &fourcc, &numPlanes, modifiers) ||
        numPlanes != 1) {
        throw GpuCapabilityLimitError("eglExportDMABUFImageQueryMESA unsupported plane layout");
    }
    const uint32_t exportedFourcc = static_cast<uint32_t>(fourcc);
    if (exportedFourcc != kDrmFormatAbgr8888 && exportedFourcc != kDrmFormatArgb8888) {
        throw GpuCapabilityLimitError("eglExportDMABUFImageQueryMESA unsupported DRM fourcc");
    }
    const uint32_t targetFourcc = swapRb ? kDrmFormatArgb8888 : kDrmFormatAbgr8888;
    const bool shaderSwap = (exportedFourcc != targetFourcc);

    ensureSurfaceStoreProgram();
    glBindImageTexture(0, exportTex.id, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glUseProgram(surfaceStoreProgram);
    glUniform2ui(0, w, h);
    glUniform1ui(1, shaderSwap ? 1u : 0u);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, workBuffers[9]);
    glDispatchCompute((w + 15u) / 16u, (h + 15u) / 16u, 1u);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    checkGL();

    int fds[4]{-1, -1, -1, -1};
    EGLint strides[4]{};
    EGLint offsets[4]{};
    if (!hwExt.exportDmaBuf(display, eglImg, fds, strides, offsets)) {
        for (int fd : fds) {
            if (fd >= 0) ::close(fd);
        }
        throw GpuCapabilityLimitError("eglExportDMABUFImageMESA failed");
    }
    for (int i = 1; i < 4; ++i) {
        if (fds[i] >= 0) ::close(fds[i]);
    }
    struct ScopedFd {
        int fd = -1;
        ~ScopedFd() { if (fd >= 0) ::close(fd); }
        int release() noexcept { int out = fd; fd = -1; return out; }
    } fd0{fds[0]};
    if (fd0.fd < 0 || strides[0] < 0 ||
        static_cast<uint64_t>(strides[0]) < static_cast<uint64_t>(w) * 4ull || offsets[0] < 0) {
        throw GpuCapabilityLimitError("GLES DMA-BUF export returned invalid fd or stride");
    }
    waitSurfaceFence();
    slot->fd = static_cast<int32_t>(fd0.release());
    slot->drmFourcc = targetFourcc;
    slot->strideBytes = static_cast<uint32_t>(strides[0]);
    slot->offsetBytes = static_cast<uint32_t>(offsets[0]);
    slot->drmModifier = modifiers[0];
    slot->planeCount = 1u;
    slot->reserved = 0u;
#else
    (void)w; (void)h; (void)swapRb; (void)desc;
    throw GpuCapabilityLimitError("Linux DMA-BUF export is only supported on Linux");
#endif
}

void GlesPhotoContext::writeSurfaceRgba8FromSsbo(int srcIdx, uint32_t w, uint32_t h,
                                                 const GpuSurfaceDesc& desc,
                                                 GpuRenderStatsRequest* stats,
                                                 uint32_t targetGamut) {
    if (!hwExt.supported) {
        throw GpuCapabilityLimitError("GLES GPU surface EGLImage extensions unavailable");
    }
    if (!desc.nativeHandle || desc.width != w || desc.height != h) {
        throw GpuCapabilityLimitError("Target GPU surface descriptor unsupported by GLES");
    }
    if (tex2DLimit <= 0 || static_cast<GLint>(w) > tex2DLimit || static_cast<GLint>(h) > tex2DLimit) {
        throw GpuCapabilityLimitError("GPU surface dimensions exceed GLES max texture size");
    }
    runQuantizeTpdfToWork9(srcIdx, w, h, 4u, targetGamut);
    if (stats) {
        computeSurfaceStatsFromWork9(w, h, stats);
    }
    checkProcessingCancellation();

#ifdef __ANDROID__
    if (desc.kind != GpuSurfaceKind::AndroidHardwareBuffer || desc.pixelFormat != 1u) {
        throw GpuCapabilityLimitError("Target GPU surface descriptor unsupported by Android GLES");
    }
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
#else
    if (desc.kind != GpuSurfaceKind::LinuxDmabuf || (desc.pixelFormat != 1u && desc.pixelFormat != 3u) ||
        (desc.flags & ~(kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport)) != 0u ||
        (desc.flags & (kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport)) ==
            (kLinuxDmabufFlagModifier | kLinuxDmabufFlagExport)) {
        throw GpuCapabilityLimitError("Target GPU surface descriptor unsupported by Linux GLES");
    }
    if ((desc.flags & kLinuxDmabufFlagExport) != 0u) {
        exportLinuxDmabufFromWork9(w, h, desc.pixelFormat == 3u, desc);
        return;
    }
    if (!hwExt.hasDmaBufImport) {
        throw GpuCapabilityLimitError("EGL_EXT_image_dma_buf_import unavailable");
    }
    const int32_t fd = *static_cast<const int32_t*>(desc.nativeHandle);
    if (!validateLinuxDmabufImportFd(fd, w, h, desc.strideBytes, desc.resourceOffset, hwExt.isSoftwareRenderer)) {
        throw GpuCapabilityLimitError("Invalid Linux DMA-BUF fd, backing size, stride, or offset");
    }
    const uint32_t drmFourcc = (desc.pixelFormat == 3u) ? kDrmFormatArgb8888 : kDrmFormatAbgr8888;
    EGLint imgAttribs[20]{};
    int ai = 0;
    imgAttribs[ai++] = EGL_WIDTH;
    imgAttribs[ai++] = static_cast<EGLint>(w);
    imgAttribs[ai++] = EGL_HEIGHT;
    imgAttribs[ai++] = static_cast<EGLint>(h);
    imgAttribs[ai++] = kEglLinuxDrmFourccExt;
    imgAttribs[ai++] = static_cast<EGLint>(drmFourcc);
    imgAttribs[ai++] = kEglDmaBufPlane0FdExt;
    imgAttribs[ai++] = static_cast<EGLint>(fd);
    imgAttribs[ai++] = kEglDmaBufPlane0OffsetExt;
    imgAttribs[ai++] = static_cast<EGLint>(desc.resourceOffset);
    imgAttribs[ai++] = kEglDmaBufPlane0PitchExt;
    imgAttribs[ai++] = static_cast<EGLint>(desc.strideBytes);
    if ((desc.flags & kLinuxDmabufFlagModifier) != 0u) {
        if (!hwExt.hasDmaBufImportModifiers) {
            throw GpuCapabilityLimitError("EGL_EXT_image_dma_buf_import_modifiers unavailable");
        }
        imgAttribs[ai++] = kEglDmaBufPlane0ModLoExt;
        imgAttribs[ai++] = static_cast<EGLint>(desc.adapterLuidLow);
        imgAttribs[ai++] = kEglDmaBufPlane0ModHiExt;
        imgAttribs[ai++] = static_cast<EGLint>(static_cast<uint32_t>(desc.adapterLuidHigh));
    }
    imgAttribs[ai++] = EGL_NONE;
    GlesEglImage eglImg = hwExt.createImage(display, EGL_NO_CONTEXT, kEglLinuxDmaBufExt, nullptr, imgAttribs);
    if (!eglImg) {
        throw GpuCapabilityLimitError("eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT) failed");
    }
#endif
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
#ifdef __ANDROID__
    if (!tryWriteSurfaceDirect(w, h, false, eglImg, texGuard.tex)) {
        writeSurfaceBlitFallback(w, h, false, eglImg, texGuard.tex);
    }
#else
    // Linux EGL_LINUX_DMA_BUF_EXT requires rendering via FBO color attachment (ROP) so Mesa/DRM
    // drivers flush linear/modifier backing storage coherently across EGL contexts.
    writeSurfaceBlitFallback(w, h, false, eglImg, texGuard.tex);
#endif
    waitSurfaceFence();
}
#else
void GlesPhotoContext::writeSurfaceRgba8FromSsbo(int, uint32_t, uint32_t, const GpuSurfaceDesc&,
                                                 GpuRenderStatsRequest*, uint32_t) {
    throw GpuCapabilityLimitError("GLES GPU surface output is unsupported on this platform");
}
#endif

#ifdef SONY2FUJI_GLES_HAS_SURFACE
namespace {

bool probeGlesPlatformSurfaceSupport() noexcept {
    enum class SurfaceProbeState : uint8_t { Unprobed, Unsupported, Supported };
    static std::mutex probeMutex;
    static std::atomic<SurfaceProbeState> cached{SurfaceProbeState::Unprobed};
    auto state = cached.load(std::memory_order_acquire);
    if (state != SurfaceProbeState::Unprobed) return state == SurfaceProbeState::Supported;
    std::lock_guard<std::mutex> lock(probeMutex);
    state = cached.load(std::memory_order_relaxed);
    if (state != SurfaceProbeState::Unprobed) return state == SurfaceProbeState::Supported;
    bool supported = false;
    try {
        EGLDisplay dpy = sharedDisplay();
        if (dpy != EGL_NO_DISPLAY) {
            EGLConfig config{};
            EGLSurface surf = EGL_NO_SURFACE;
#if defined(RAWLAB_GLES_OFFSCREEN_EGL)
            const bool surfOk = sony2fuji::createGlesOffscreenSurface(dpy, false, config, surf);
#else
            const EGLint cfgAttrs[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
            EGLint count = 0;
            bool surfOk = false;
            if (eglChooseConfig(dpy, cfgAttrs, &config, 1, &count) && count > 0) {
                const EGLint surfAttrs[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
                surf = eglCreatePbufferSurface(dpy, config, surfAttrs);
                surfOk = (surf != EGL_NO_SURFACE);
            }
#endif
            const EGLint ctxAttrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
            const auto prevApi = eglQueryAPI();
            EGLContext ctx = EGL_NO_CONTEXT;
            if (surfOk && eglBindAPI(EGL_OPENGL_ES_API)) {
                ctx = eglCreateContext(dpy, config, EGL_NO_CONTEXT, ctxAttrs);
            }
            if (prevApi != EGL_NONE) eglBindAPI(prevApi);
            if (surfOk && ctx != EGL_NO_CONTEXT) {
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
    } catch (...) {
        supported = false;
    }
    cached.store(supported ? SurfaceProbeState::Supported : SurfaceProbeState::Unsupported,
                 std::memory_order_release);
    return supported;
}

}
#endif

bool glesSupportsLinuxDmabufSurface() noexcept {
#if defined(__linux__) && !defined(__ANDROID__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    return probeGlesPlatformSurfaceSupport();
#else
    return false;
#endif
}

bool glesSupportsHardwareBufferSurface() noexcept {
#ifdef __ANDROID__
    return probeGlesPlatformSurfaceSupport();
#else
    return false;
#endif
}

}
