#if defined(SONY2FUJI_ENABLE_GLES)

#include "backends/gpu/gles/gles_hdr_internal.h"

namespace sony2fuji::hdr::detail {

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

bool dispatchHdrSurfaceStore(
    GlesHdrContext& ctx, GLuint targetTex, GLenum internalFmt, bool is8Bit,
    uint32_t pixelFormat, uint32_t width, uint32_t height, GLuint outBufId) {
    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
    if (glGetError() != GL_NO_ERROR) return false;
    if (is8Bit) {
        glUseProgram(ctx.surfaceStore8Prog);
        glUniform3ui(0, width, height, pixelFormat == 1u ? 1u : 0u);
    } else {
        glUseProgram(ctx.surfaceStore16fProg);
        glUniform2ui(0, width, height);
    }
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, outBufId);
    glDispatchCompute((width + 15u) / 16u, (height + 15u) / 16u, 1u);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT);
    return glGetError() == GL_NO_ERROR;
}

bool tryWriteHdrSurfaceDirect(
    GlesHdrContext& ctx, GlesEglImage eglImg, GLenum internalFmt, bool is8Bit,
    uint32_t pixelFormat, uint32_t width, uint32_t height, GLuint outBufId, GLuint& eglTex) {
    if (!ctx.hwExt.hasImageStorage || !ctx.hwExt.imageTargetTexStorage) return false;
    while (glGetError() != GL_NO_ERROR) {}
    glGenTextures(1, &eglTex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, eglTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    ctx.hwExt.imageTargetTexStorage(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg), nullptr);
    if (glGetError() == GL_NO_ERROR &&
        dispatchHdrSurfaceStore(ctx, eglTex, internalFmt, is8Bit, pixelFormat, width, height, outBufId)) {
        glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
        glBindTexture(GL_TEXTURE_2D, 0);
        return true;
    }
    while (glGetError() != GL_NO_ERROR) {}
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &eglTex);
    eglTex = 0;
    while (glGetError() != GL_NO_ERROR) {}
    return false;
}

void writeHdrSurfaceBlitFallback(
    GlesHdrContext& ctx, GlesEglImage eglImg, GLenum internalFmt, bool is8Bit, bool is16f,
    uint32_t pixelFormat, uint32_t width, uint32_t height, GLuint outBufId,
    GLuint& stagingTex, GLuint& eglTex) {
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
    glGenTextures(1, &stagingTex);
    glBindTexture(GL_TEXTURE_2D, stagingTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, internalFmt, static_cast<GLsizei>(width), static_cast<GLsizei>(height));
    checkGL();
    if (!dispatchHdrSurfaceStore(ctx, stagingTex, internalFmt, is8Bit, pixelFormat, width, height, outBufId)) {
        throw GlesFailure(glGetError());
    }
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, internalFmt);

    glGenTextures(1, &eglTex);
    glBindTexture(GL_TEXTURE_2D, eglTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    ctx.hwExt.imageTargetTexture2D(GL_TEXTURE_2D, static_cast<GlesGlEglImage>(eglImg));
    checkGL();
    glBindTexture(GL_TEXTURE_2D, 0);

    glBindFramebuffer(GL_FRAMEBUFFER, ctx.surfaceFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, eglTex, 0);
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
    glBindTexture(GL_TEXTURE_2D, stagingTex);
    const GLint srcLoc = glGetUniformLocation(ctx.surfaceBlitProg, "uSrcTex");
    if (srcLoc >= 0) glUniform1i(srcLoc, 0);
    glBindVertexArray(ctx.surfaceVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    checkGL();
}

void waitHdrSurfaceFence(GlesHdrContext& ctx) {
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
}

} // namespace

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
#endif // __ANDROID__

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
        if (checkHdrDisplayFlags(hostFlags, packedHdr, packedSdr, width, height, nullptr, packedStride,
                                 displayHeadroom, contentHeadroom, flags, outResult, outcome)) {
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
        if (!tryWriteHdrSurfaceDirect(ctx, eglImg, internalFmt, is8Bit, surface.pixelFormat,
                                      width, height, outBuf.id, eglTexGuard.tex)) {
            writeHdrSurfaceBlitFallback(ctx, eglImg, internalFmt, is8Bit, is16f, surface.pixelFormat,
                                        width, height, outBuf.id, stagingTexGuard.tex, eglTexGuard.tex);
        }
        waitHdrSurfaceFence(ctx);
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
