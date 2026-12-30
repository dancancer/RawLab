#pragma once

#include "backends/gpu/common/device_retry.h"
#include "base/gpu_software_filter.h"
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif
#include <cstdarg>
#include <cstring>
#include <stdexcept>
#include <string>
#if defined(RAWLAB_GLES_TESTING)
#include "gles_test_hooks.h"
#endif

#ifndef GL_CONTEXT_LOST
#define GL_CONTEXT_LOST 0x0507
#endif

// Real-EGL builds other than Android (Linux and any other Unix) open a headless offscreen
// display. The helpers below and every caller test this one macro, so the definition and the
// call sites cannot disagree on a platform. EGL_EXTENSIONS tells real EGL headers apart from
// tests/gles_stub, which some tests compile this header against without SONY2FUJI_FAKE_EGL_GLES.
#if !defined(__ANDROID__) && !defined(SONY2FUJI_FAKE_EGL_GLES) && defined(EGL_EXTENSIONS)
#define RAWLAB_GLES_OFFSCREEN_EGL 1
#endif

namespace sony2fuji {

class GlesFailure : public std::runtime_error {
public:
    explicit GlesFailure(GLenum code)
        : std::runtime_error("OpenGL error " + std::to_string(code)), code_(code) {}
    bool deviceLost() const { return code_ == GL_CONTEXT_LOST; }
    GLenum code() const { return code_; }
private:
    GLenum code_;
};

class EglFailure : public std::runtime_error {
public:
    explicit EglFailure(EGLint code)
        : std::runtime_error("EGL operation failed: " + std::to_string(code)), code_(code) {}
    // EGL_BAD_ACCESS indicates transient thread contention rather than a lost context.
    bool deviceLost() const { return code_ != EGL_BAD_ACCESS; }
    EGLint code() const { return code_; }
private:
    EGLint code_;
};

// 同一帧里再次写用过的着色器缓冲都走这里。NVIDIA 的 GLES 驱动在缓冲解绑或换绑后，不等显卡读完就让 glBufferSubData
// 覆盖旧数据，多小都会读错；先作废整块再映射，驱动会换一块新内存来写。没写到的部分随之失效，后面不能再读。
inline void overwriteSsbo(GLuint buffer, const void* data, size_t bytes, size_t offset = 0) {
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    void* mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(bytes),
                                    GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
    if (mapped) std::memcpy(mapped, data, bytes);
    const bool written = mapped && glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    const auto error = glGetError();
    if (error != GL_NO_ERROR) throw GlesFailure(error);
    if (!written) throw std::runtime_error("GLES buffer upload failed");
}

inline DeviceRetry::Clock::time_point glesRetryNow() {
#if defined(RAWLAB_GLES_TESTING)
    return gles_test::now;
#else
    return DeviceRetry::Clock::now();
#endif
}

inline bool glesLostDevice(const std::exception& error) {
    if (const auto* gl = dynamic_cast<const GlesFailure*>(&error)) return gl->deviceLost();
    if (const auto* egl = dynamic_cast<const EglFailure*>(&error)) return egl->deviceLost();
    return false;
}

inline void glesLogWarn(const char* fmt, ...) noexcept {
#ifdef __ANDROID__
    va_list args;
    va_start(args, fmt);
    __android_log_vprint(ANDROID_LOG_WARN, "RawLabGPU", fmt, args);
    va_end(args);
#else
    (void)fmt;
#endif
}

inline void glesLogInfo(const char* fmt, ...) noexcept {
#ifdef __ANDROID__
    va_list args;
    va_start(args, fmt);
    __android_log_vprint(ANDROID_LOG_INFO, "RawLabGPU", fmt, args);
    va_end(args);
#else
    (void)fmt;
#endif
}

inline constexpr const char* kNouveauGlesUnsupportedMessage =
    "Mesa nouveau OpenGL ES driver is unsupported; use CPU mode or proprietary NVIDIA drivers";

inline bool glesHasExtensionToken(const char* extList, const char* token) noexcept {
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

inline std::filesystem::path glesLinuxDrmClassRoot() noexcept {
#if defined(RAWLAB_GLES_TESTING)
    if (!gles_test::drmClassRootOverride.empty()) {
        return gles_test::drmClassRootOverride;
    }
#endif
    return std::filesystem::u8path("/sys/class/drm");
}

inline const char* glesQueryDisplayDriverName(EGLDisplay display) noexcept {
#if defined(__ANDROID__) || !defined(EGL_EXTENSIONS)
    (void)display;
    return nullptr;
#else
    if (display == EGL_NO_DISPLAY) return nullptr;
    const char* dpyExts = eglQueryString(display, EGL_EXTENSIONS);
    if (!glesHasExtensionToken(dpyExts, "EGL_MESA_query_driver")) {
        return nullptr;
    }
    using FnGetDisplayDriverName = const char* (*)(EGLDisplay);
    auto getDriverName = reinterpret_cast<FnGetDisplayDriverName>(
        eglGetProcAddress("eglGetDisplayDriverName"));
    if (!getDriverName) return nullptr;
    const char* name = getDriverName(display);
    return (name && *name) ? name : nullptr;
#endif
}

inline bool glesDisplayUsesUnsupportedDriver(EGLDisplay display) noexcept {
#if defined(__ANDROID__)
    (void)display;
    return false;
#else
    const char* driverName = glesQueryDisplayDriverName(display);
    return isUnsupportedLinuxEglDisplayDriver(
        driverName ? driverName : "", glesLinuxDrmClassRoot());
#endif
}

inline bool glesCurrentContextUsesUnsupportedDriver(EGLDisplay display = EGL_NO_DISPLAY) noexcept {
#if defined(__ANDROID__)
    (void)display;
    return false;
#else
    const EGLDisplay activeDisplay = display != EGL_NO_DISPLAY ? display : eglGetCurrentDisplay();
    if (const char* driverName = glesQueryDisplayDriverName(activeDisplay)) {
        return isUnsupportedLinuxGlesContextDriver(driverName, "", "");
    }
    const auto* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    return isUnsupportedLinuxGlesContextDriver("", vendor ? vendor : "", renderer ? renderer : "");
#endif
}

#if defined(RAWLAB_GLES_OFFSCREEN_EGL) || defined(RAWLAB_GLES_TESTING)
inline EGLDisplay openGlesOffscreenDisplay(bool* outRejectedUnsupported = nullptr) noexcept {
    if (outRejectedUnsupported) *outRejectedUnsupported = false;
    auto initAndCheck = [&](EGLDisplay candidate, bool& initialized) noexcept -> EGLDisplay {
        initialized = (candidate != EGL_NO_DISPLAY && eglInitialize(candidate, nullptr, nullptr));
        if (!initialized) return EGL_NO_DISPLAY;
        if (glesDisplayUsesUnsupportedDriver(candidate)) {
            if (outRejectedUnsupported) *outRejectedUnsupported = true;
            return EGL_NO_DISPLAY;
        }
        return candidate;
    };

    bool initialized = false;
    if (EGLDisplay display = initAndCheck(eglGetDisplay(EGL_DEFAULT_DISPLAY), initialized);
        initialized) {
        return display;
    }
    constexpr EGLenum kEglPlatformSurfacelessMesa = 0x31DD;
    const char* clientExts = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
    if (!glesHasExtensionToken(clientExts, "EGL_MESA_platform_surfaceless")) {
        return EGL_NO_DISPLAY;
    }
    using FnGetPlatformDisplayExt = EGLDisplay (*)(EGLenum, void*, const EGLint*);
    auto getPlatformExt = reinterpret_cast<FnGetPlatformDisplayExt>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (getPlatformExt) {
        if (EGLDisplay display = initAndCheck(
                getPlatformExt(kEglPlatformSurfacelessMesa, EGL_DEFAULT_DISPLAY, nullptr),
                initialized);
            initialized) {
            return display;
        }
    }
#ifdef EGL_VERSION_1_5
    using FnGetPlatformDisplay = EGLDisplay (*)(EGLenum, void*, const EGLAttrib*);
    auto getPlatform = reinterpret_cast<FnGetPlatformDisplay>(
        eglGetProcAddress("eglGetPlatformDisplay"));
    if (getPlatform) {
        if (EGLDisplay display = initAndCheck(
                getPlatform(kEglPlatformSurfacelessMesa, EGL_DEFAULT_DISPLAY, nullptr),
                initialized);
            initialized) {
            return display;
        }
    }
#endif
    return EGL_NO_DISPLAY;
}
#endif

#if defined(RAWLAB_GLES_OFFSCREEN_EGL)

inline bool createGlesOffscreenSurface(
    EGLDisplay display,
    bool withRgba8,
    EGLConfig& outConfig,
    EGLSurface& outSurface
) noexcept {
    outConfig = nullptr;
    outSurface = EGL_NO_SURFACE;
    const EGLint pbufferConfigRgba[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    const EGLint pbufferConfigMin[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_NONE
    };
    EGLint count = 0;
    if (eglChooseConfig(display, withRgba8 ? pbufferConfigRgba : pbufferConfigMin, &outConfig, 1, &count) && count > 0) {
        const EGLint surfaceAttributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        outSurface = eglCreatePbufferSurface(display, outConfig, surfaceAttributes);
        if (outSurface != EGL_NO_SURFACE) {
            return true;
        }
    }
    const char* dpyExts = eglQueryString(display, EGL_EXTENSIONS);
    if (!glesHasExtensionToken(dpyExts, "EGL_KHR_surfaceless_context")) {
        return false;
    }
    const EGLint surfacelessConfigRgba[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    const EGLint surfacelessConfigMin[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_NONE
    };
    count = 0;
    if (eglChooseConfig(display, withRgba8 ? surfacelessConfigRgba : surfacelessConfigMin, &outConfig, 1, &count) && count > 0) {
        outSurface = EGL_NO_SURFACE;
        return true;
    }
    return false;
}
#endif

}
