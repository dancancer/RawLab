#pragma once

// 供 Linux 软件 EGL 零拷贝测试共用的扩展探测辅助函数。
// 默认保持严格断言不变；仅当显式设置 RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF=1（例如 Ubuntu 22.04
// 的 Mesa 23.2 llvmpipe 尚未实现 memfd 版 EGL_EXT_image_dma_buf_import）时，先向当前 EGL 查询扩展：
// 若确实未公布该扩展，则改为校验能力查询诚实不含 LINUX_DMABUF 且常规回退渲染画面正确；
// 若实际上公布了该扩展，则忽略环境变量，继续执行严格零拷贝断言。

#if defined(__linux__) && !defined(__ANDROID__)

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

namespace rawlab::test {

inline bool hasEglExtensionToken(const char* exts, const char* token) noexcept {
    if (!exts || !token || !*token) return false;
    const size_t len = std::strlen(token);
    const char* cur = exts;
    while (const char* hit = std::strstr(cur, token)) {
        const bool startOk = (hit == exts || hit[-1] == ' ');
        const char endCh = hit[len];
        const bool endOk = (endCh == '\0' || endCh == ' ');
        if (startOk && endOk) return true;
        cur = hit + len;
    }
    return false;
}

inline bool probeCurrentEglDmabufImportExtension(bool* outEglReady = nullptr) noexcept {
    if (outEglReady) *outEglReady = false;
    void* lib = ::dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) return false;

    using EGLDisplay = void*;
    using EGLBoolean = unsigned int;
    using EGLint = int;
    using EGLenum = unsigned int;
    using EGLAttrib = intptr_t;
    using FnGetDisplay = EGLDisplay (*)(void*);
    using FnInitialize = EGLBoolean (*)(EGLDisplay, EGLint*, EGLint*);
    using FnQueryString = const char* (*)(EGLDisplay, EGLint);
    using FnGetProcAddress = void* (*)(const char*);
    using FnGetPlatformDisplayExt = EGLDisplay (*)(EGLenum, void*, const EGLint*);
    using FnGetPlatformDisplay = EGLDisplay (*)(EGLenum, void*, const EGLAttrib*);

    auto getDisplay = reinterpret_cast<FnGetDisplay>(::dlsym(lib, "eglGetDisplay"));
    auto initialize = reinterpret_cast<FnInitialize>(::dlsym(lib, "eglInitialize"));
    auto queryString = reinterpret_cast<FnQueryString>(::dlsym(lib, "eglQueryString"));
    auto getProc = reinterpret_cast<FnGetProcAddress>(::dlsym(lib, "eglGetProcAddress"));
    if (!getDisplay || !initialize || !queryString) return false;

    constexpr EGLint kEglExtensions = 0x3055;
    constexpr EGLenum kEglPlatformSurfacelessMesa = 0x31DD;

    // 按 lutools openGlesOffscreenDisplay 的同一顺序取得当前 EGLDisplay；不调用 eglTerminate，以免影响进程内已建立的上下文。
    EGLDisplay dpy = getDisplay(nullptr);
    bool ready = (dpy != nullptr && initialize(dpy, nullptr, nullptr) != 0u);
    if (!ready && getProc && hasEglExtensionToken(queryString(nullptr, kEglExtensions), "EGL_MESA_platform_surfaceless")) {
        if (auto getPlatExt = reinterpret_cast<FnGetPlatformDisplayExt>(getProc("eglGetPlatformDisplayEXT"))) {
            dpy = getPlatExt(kEglPlatformSurfacelessMesa, nullptr, nullptr);
            ready = (dpy != nullptr && initialize(dpy, nullptr, nullptr) != 0u);
        }
        if (!ready) {
            if (auto getPlat = reinterpret_cast<FnGetPlatformDisplay>(getProc("eglGetPlatformDisplay"))) {
                dpy = getPlat(kEglPlatformSurfacelessMesa, nullptr, nullptr);
                ready = (dpy != nullptr && initialize(dpy, nullptr, nullptr) != 0u);
            }
        }
    }
    if (!ready) return false;
    if (outEglReady) *outEglReady = true;
    return hasEglExtensionToken(queryString(dpy, kEglExtensions), "EGL_EXT_image_dma_buf_import");
}

inline bool softwareEglExpectsDmabuf(const char* callerName) noexcept {
    const char* flag = std::getenv("RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF");
    if (!flag || std::strcmp(flag, "1") != 0) {
        std::fprintf(stdout,
                     "[%s] software EGL DMA-BUF mode: strict default (RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF unset)\n",
                     callerName ? callerName : "test");
        std::fflush(stdout);
        return true;
    }
    bool eglReady = false;
    const bool hasExt = probeCurrentEglDmabufImportExtension(&eglReady);
    if (!eglReady || hasExt) {
        std::fprintf(stdout,
                     "[%s] software EGL DMA-BUF mode: strict (EGL advertises EGL_EXT_image_dma_buf_import; env override ignored)\n",
                     callerName ? callerName : "test");
        std::fflush(stdout);
        return true;
    }
    std::fprintf(stdout,
                 "[%s] software EGL DMA-BUF mode: fallback verification (RAWLAB_TEST_SOFTWARE_EGL_WITHOUT_DMABUF=1 and EGL_EXT_image_dma_buf_import absent)\n",
                 callerName ? callerName : "test");
    std::fflush(stdout);
    return false;
}

}  // namespace rawlab::test

#endif
