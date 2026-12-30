#include "LinuxDmabufSurface.h"

#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSGTexture>
#include <QtQuick/qsgtexture_platform.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <limits>
#include <linux/dma-buf.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rawlab {
namespace {

using EglDisplay = void*;
using EglContext = void*;
using EglImage = void*;
using EglClientBuffer = void*;
using EglAttrib = intptr_t;
using EglInt = int32_t;
using EglEnum = uint32_t;
using EglBool = unsigned int;

constexpr EglInt kEglNone = 0x3038;
constexpr EglInt kEglExtensions = 0x3055;
constexpr EglInt kEglWidth = 0x3057;
constexpr EglInt kEglHeight = 0x3056;
constexpr EglEnum kEglLinuxDmaBufExt = 0x3270;
constexpr EglInt kEglLinuxDrmFourccExt = 0x3271;
constexpr EglInt kEglDmaBufPlane0FdExt = 0x3272;
constexpr EglInt kEglDmaBufPlane0OffsetExt = 0x3273;
constexpr EglInt kEglDmaBufPlane0PitchExt = 0x3274;
constexpr EglInt kEglDmaBufPlane0ModLoExt = 0x3443;
constexpr EglInt kEglDmaBufPlane0ModHiExt = 0x3444;
constexpr EglInt kEglDeviceExt = 0x322C;
constexpr EglInt kEglDrmRenderNodeFileExt = 0x3377;

constexpr uint32_t kGlNoError = 0u;
constexpr uint32_t kGlTexture2D = 0x0DE1u;
constexpr uint32_t kGlTextureMagFilter = 0x2800u;
constexpr uint32_t kGlTextureMinFilter = 0x2801u;
constexpr uint32_t kGlTextureWrapS = 0x2802u;
constexpr uint32_t kGlTextureWrapT = 0x2803u;
constexpr int32_t kGlLinear = 0x2601;
constexpr int32_t kGlClampToEdge = 0x812F;
constexpr uint32_t kGlVendor = 0x1F00u;
constexpr uint32_t kGlRenderer = 0x1F01u;
constexpr uint32_t kGlExtensions = 0x1F03u;
constexpr uint32_t kGlTextureBinding2D = 0x8069u;
constexpr uint32_t kGlNumExtensions = 0x821Du;

constexpr uint32_t kGbmBoUseRendering = (1u << 2u);
constexpr uint32_t kGbmBoUseLinear = (1u << 4u);

struct EglGlProcs {
    bool loaded = false;
    bool ok = false;
    EglDisplay (*eglGetCurrentDisplay)() = nullptr;
    EglContext (*eglGetCurrentContext)() = nullptr;
    const char* (*eglQueryString)(EglDisplay, EglInt) = nullptr;
    void* (*eglGetProcAddress)(const char*) = nullptr;
    EglImage (*eglCreateImageKHR)(EglDisplay, EglContext, EglEnum, EglClientBuffer, const EglInt*) = nullptr;
    EglBool (*eglDestroyImageKHR)(EglDisplay, EglImage) = nullptr;
    void (*glEGLImageTargetTexture2DOES)(uint32_t, void*) = nullptr;
    EglBool (*eglQueryDisplayAttribEXT)(EglDisplay, EglInt, EglAttrib*) = nullptr;
    const char* (*eglQueryDeviceStringEXT)(void*, EglInt) = nullptr;
    const char* (*eglGetDisplayDriverName)(EglDisplay) = nullptr;
    void (*glGenTextures)(int, uint32_t*) = nullptr;
    void (*glBindTexture)(uint32_t, uint32_t) = nullptr;
    void (*glTexParameteri)(uint32_t, uint32_t, int32_t) = nullptr;
    void (*glDeleteTextures)(int, const uint32_t*) = nullptr;
    uint32_t (*glGetError)() = nullptr;
    void (*glGetIntegerv)(uint32_t, int32_t*) = nullptr;
    const unsigned char* (*glGetStringi)(uint32_t, uint32_t) = nullptr;
    const unsigned char* (*glGetString)(uint32_t) = nullptr;
};

template <typename Fn>
void loadProc(const EglGlProcs& p, Fn& out, const char* name) noexcept {
    void* sym = p.eglGetProcAddress ? p.eglGetProcAddress(name) : nullptr;
    if (sym == nullptr) {
        sym = ::dlsym(RTLD_DEFAULT, name);
    }
    out = reinterpret_cast<Fn>(sym);
}

const EglGlProcs& resolveEglGlProcs() noexcept {
    static EglGlProcs procs;
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (procs.loaded) return procs;
    procs.loaded = true;
    void* eglLib = ::dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (eglLib == nullptr) return procs;
    procs.eglGetCurrentDisplay = reinterpret_cast<EglDisplay (*)()>(::dlsym(eglLib, "eglGetCurrentDisplay"));
    procs.eglGetCurrentContext = reinterpret_cast<EglContext (*)()>(::dlsym(eglLib, "eglGetCurrentContext"));
    procs.eglQueryString = reinterpret_cast<const char* (*)(EglDisplay, EglInt)>(::dlsym(eglLib, "eglQueryString"));
    procs.eglGetProcAddress = reinterpret_cast<void* (*)(const char*)>(::dlsym(eglLib, "eglGetProcAddress"));
    if (!procs.eglGetCurrentDisplay || !procs.eglGetCurrentContext || !procs.eglQueryString || !procs.eglGetProcAddress) {
        return procs;
    }
    loadProc(procs, procs.eglCreateImageKHR, "eglCreateImageKHR");
    loadProc(procs, procs.eglDestroyImageKHR, "eglDestroyImageKHR");
    loadProc(procs, procs.glEGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES");
    loadProc(procs, procs.eglQueryDisplayAttribEXT, "eglQueryDisplayAttribEXT");
    loadProc(procs, procs.eglQueryDeviceStringEXT, "eglQueryDeviceStringEXT");
    loadProc(procs, procs.eglGetDisplayDriverName, "eglGetDisplayDriverName");
    loadProc(procs, procs.glGenTextures, "glGenTextures");
    loadProc(procs, procs.glBindTexture, "glBindTexture");
    loadProc(procs, procs.glTexParameteri, "glTexParameteri");
    loadProc(procs, procs.glDeleteTextures, "glDeleteTextures");
    loadProc(procs, procs.glGetError, "glGetError");
    loadProc(procs, procs.glGetIntegerv, "glGetIntegerv");
    loadProc(procs, procs.glGetStringi, "glGetStringi");
    loadProc(procs, procs.glGetString, "glGetString");
    procs.ok = procs.eglCreateImageKHR && procs.eglDestroyImageKHR &&
               procs.glEGLImageTargetTexture2DOES && procs.glGenTextures &&
               procs.glBindTexture && procs.glTexParameteri &&
               procs.glDeleteTextures && procs.glGetError;
    return procs;
}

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

unsigned char asciiLower(char c) noexcept {
    const unsigned char u = static_cast<unsigned char>(c);
    return (u >= 'A' && u <= 'Z') ? static_cast<unsigned char>(u - 'A' + 'a') : u;
}

bool containsAsciiCaseInsensitive(const char* haystack, const char* needle) noexcept {
    if (!haystack || !needle || !*needle) return false;
    const size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        size_t i = 0u;
        while (i < nlen && p[i] != '\0' && asciiLower(p[i]) == asciiLower(needle[i])) ++i;
        if (i == nlen) return true;
    }
    return false;
}

bool equalsAsciiCaseInsensitive(const char* a, const char* b) noexcept {
    return a != nullptr && b != nullptr && ::strcasecmp(a, b) == 0;
}

bool nouveauAllowedByEnv() noexcept {
    const char* raw = std::getenv("RAWLAB_ALLOW_NOUVEAU_GLES");
    return raw != nullptr && (raw[0] == '1' || raw[0] == 't' || raw[0] == 'T' || raw[0] == 'y' || raw[0] == 'Y');
}

bool isDrmGpuNodeName(const char* name) noexcept {
    const char* tail = !name ? nullptr : (std::strncmp(name, "renderD", 7) == 0 ? name + 7 :
                       (std::strncmp(name, "card", 4) == 0 ? name + 4 : nullptr));
    if (!tail || !*tail) return false;
    for (const char* p = tail; *p; ++p) if (*p < '0' || *p > '9') return false;
    return true;
}

bool isSoftwareDrmDriverName(const char* drv) noexcept {
    static constexpr const char* kSw[] = {
        "simpledrm", "vkms", "evdi", "udl", "vgem", "bochs", "bochs-drm", "cirrus",
        "qxl", "virtio-gpu", "virtio_gpu", "vmwgfx", "hyperv_drm", "ast", "mgag200", "vboxvideo"
    };
    for (const char* sw : kSw) if (equalsAsciiCaseInsensitive(drv, sw)) return true;
    return false;
}

bool drmSystemUsesOnlyNouveau(const char* drmClassRoot) noexcept {
    if (!drmClassRoot || !*drmClassRoot || nouveauAllowedByEnv()) return false;
    if (const char* sw = std::getenv("LIBGL_ALWAYS_SOFTWARE"); sw && sw[0] != '\0' && sw[0] != '0') return false;
    if (const char* l = std::getenv("MESA_LOADER_DRIVER_OVERRIDE"); l && *l && !equalsAsciiCaseInsensitive(l, "nouveau")) return false;
    if (const char* g = std::getenv("GALLIUM_DRIVER"); g && *g && !equalsAsciiCaseInsensitive(g, "nouveau")) return false;
    DIR* dir = ::opendir(drmClassRoot);
    if (!dir) return false;
    bool sawHardwareDriver = false;
    while (const dirent* ent = ::readdir(dir)) {
        if (!isDrmGpuNodeName(ent->d_name)) continue;
        char target[512];
        const std::string linkPath = std::string(drmClassRoot) + '/' + ent->d_name + "/device/driver";
        const ssize_t n = ::readlink(linkPath.c_str(), target, sizeof(target) - 1);
        if (n <= 0) continue;
        target[n] = '\0';
        const char* base = std::strrchr(target, '/');
        const char* drv = base ? (base + 1) : target;
        if (!*drv || isSoftwareDrmDriverName(drv)) continue;
        sawHardwareDriver = true;
        if (!equalsAsciiCaseInsensitive(drv, "nouveau")) { ::closedir(dir); return false; }
    }
    ::closedir(dir);
    return sawHardwareDriver;
}

bool hasGlExt(const EglGlProcs& p, const char* token) noexcept {
    if (p.glGetIntegerv && p.glGetStringi) {
        while (p.glGetError() != kGlNoError) {}
        int32_t count = 0;
        p.glGetIntegerv(kGlNumExtensions, &count);
        if (p.glGetError() == kGlNoError && count > 0) {
            for (int32_t i = 0; i < count; ++i) {
                const auto* ext = reinterpret_cast<const char*>(p.glGetStringi(kGlExtensions, static_cast<uint32_t>(i)));
                if (ext && std::strcmp(ext, token) == 0) return true;
            }
            return false;
        }
    }
    while (p.glGetError() != kGlNoError) {}
    if (!p.glGetString) return false;
    const auto* raw = reinterpret_cast<const char*>(p.glGetString(kGlExtensions));
    while (p.glGetError() != kGlNoError) {}
    return hasExtToken(raw, token);
}

}  // namespace

struct LinuxDmabufPool::PoolStorage {
    mutable std::mutex mutex;
    uint64_t generation = 0u;
    std::vector<std::unique_ptr<LinuxDmabufFrameBuffer>> freeList;
};

struct LinuxDmabufPool::GbmState {
    std::mutex mutex;
    void* lib = nullptr;
    int drmFd = -1;
    void* device = nullptr;
    void* (*createDevice)(int) = nullptr;
    void (*destroyDevice)(void*) = nullptr;
    void* (*boCreate)(void*, uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
    void (*boDestroy)(void*) = nullptr;
    int (*boGetFd)(void*) = nullptr;
    uint32_t (*boGetStride)(void*) = nullptr;
    uint32_t (*boGetOffset)(void*, int) = nullptr;
    uint64_t (*boGetModifier)(void*) = nullptr;
    int (*boGetPlaneCount)(void*) = nullptr;

    ~GbmState() {
        std::lock_guard<std::mutex> lock(mutex);
        if (device && destroyDevice) destroyDevice(device);
        if (drmFd >= 0) ::close(drmFd);
        if (lib) ::dlclose(lib);
    }
};

LinuxDmabufFrameBuffer::~LinuxDmabufFrameBuffer() {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

QImage LinuxDmabufFrameBuffer::readbackToQImage() const {
    if (!isValid() || !isLinearMappable) return {};
    const uint64_t needed = static_cast<uint64_t>(offsetBytes) +
                            static_cast<uint64_t>(strideBytes) * static_cast<uint64_t>(height);
    if (needed == 0u || needed > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) return {};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<uint64_t>(st.st_size) < needed) {
        return {};
    }
    void* mapped = ::mmap(nullptr, static_cast<size_t>(needed), PROT_READ, MAP_SHARED, fd, 0);
    if (mapped == MAP_FAILED || mapped == nullptr) return {};
    struct DmaBufReadSync {
        int syncFd = -1;
        bool active = false;
        bool ok = true;
        static int ioctlRetry(int f, uint64_t flags) noexcept {
            dma_buf_sync s{};
            s.flags = flags;
            int rc = 0;
            do {
                rc = ::ioctl(f, DMA_BUF_IOCTL_SYNC, &s);
            } while (rc < 0 && (errno == EINTR || errno == EAGAIN));
            return rc;
        }
        explicit DmaBufReadSync(int f) noexcept : syncFd(f) {
            if (ioctlRetry(syncFd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ) == 0) {
                active = true;
            } else if (errno != ENOTTY && errno != EINVAL) {
                ok = false;
            }
        }
        ~DmaBufReadSync() {
            if (active) {
                (void)ioctlRetry(syncFd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
            }
        }
    } syncGuard(fd);
    if (!syncGuard.ok) {
        ::munmap(mapped, static_cast<size_t>(needed));
        return {};
    }
    QImage out(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGBA8888);
    if (!out.isNull()) {
        const auto* base = static_cast<const uint8_t*>(mapped) + offsetBytes;
        const size_t copyBytes = static_cast<size_t>(width) * 4u;
        for (uint32_t y = 0u; y < height; ++y) {
            std::memcpy(
                out.scanLine(static_cast<int>(y)),
                base + static_cast<size_t>(y) * strideBytes,
                copyBytes
            );
        }
        if (pixelFormat == 3u || drmFourcc == kDrmFormatArgb8888) {
            out = std::move(out).rgbSwapped();
        }
    }
    ::munmap(mapped, static_cast<size_t>(needed));
    return out;
}

LinuxDmabufPool::LinuxDmabufPool() : storage_(std::make_shared<PoolStorage>()) {}
LinuxDmabufPool::~LinuxDmabufPool() { clear(); }

void LinuxDmabufPool::clear() {
    std::vector<std::unique_ptr<LinuxDmabufFrameBuffer>> discarded;
    {
        std::lock_guard<std::mutex> lock(storage_->mutex);
        ++storage_->generation;
        discarded.swap(storage_->freeList);
    }
}

size_t LinuxDmabufPool::pooledCount() const noexcept {
    std::lock_guard<std::mutex> lock(storage_->mutex);
    return storage_->freeList.size();
}

void LinuxDmabufPool::configureTargetDevice(std::string drmRenderNode, bool isSoftwareGl) {
    std::vector<std::unique_ptr<LinuxDmabufFrameBuffer>> discarded;
    std::shared_ptr<GbmState> oldGbm;
    {
        std::lock_guard<std::mutex> lock(storage_->mutex);
        if (drmRenderNode_ == drmRenderNode && isSoftwareGl_ == isSoftwareGl) return;
        drmRenderNode_ = std::move(drmRenderNode);
        isSoftwareGl_ = isSoftwareGl;
        gbmProbed_ = false;
        gbmDisabled_ = false;
        ++storage_->generation;
        oldGbm = std::move(gbm_);
        discarded.swap(storage_->freeList);
    }
}

void LinuxDmabufPool::disableGbm() noexcept {
    std::vector<std::unique_ptr<LinuxDmabufFrameBuffer>> discarded;
    std::shared_ptr<GbmState> oldGbm;
    {
        std::lock_guard<std::mutex> lock(storage_->mutex);
        gbmDisabled_ = true;
        ++storage_->generation;
        oldGbm = std::move(gbm_);
        discarded.swap(storage_->freeList);
    }
}

void LinuxDmabufPool::ensureGbmProbedLocked() {
    if (gbmProbed_ || gbmDisabled_ || isSoftwareGl_ || drmRenderNode_.empty()) return;
    gbmProbed_ = true;
    const int drmFd = ::open(drmRenderNode_.c_str(), O_RDWR | O_CLOEXEC);
    if (drmFd < 0) return;
    void* lib = ::dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib) {
        ::close(drmFd);
        return;
    }
    auto state = std::make_shared<GbmState>();
    state->lib = lib;
    state->drmFd = drmFd;
    state->createDevice = reinterpret_cast<void* (*)(int)>(::dlsym(lib, "gbm_create_device"));
    state->destroyDevice = reinterpret_cast<void (*)(void*)>(::dlsym(lib, "gbm_device_destroy"));
    state->boCreate = reinterpret_cast<void* (*)(void*, uint32_t, uint32_t, uint32_t, uint32_t)>(::dlsym(lib, "gbm_bo_create"));
    state->boDestroy = reinterpret_cast<void (*)(void*)>(::dlsym(lib, "gbm_bo_destroy"));
    state->boGetFd = reinterpret_cast<int (*)(void*)>(::dlsym(lib, "gbm_bo_get_fd"));
    state->boGetStride = reinterpret_cast<uint32_t (*)(void*)>(::dlsym(lib, "gbm_bo_get_stride"));
    state->boGetOffset = reinterpret_cast<uint32_t (*)(void*, int)>(::dlsym(lib, "gbm_bo_get_offset"));
    state->boGetModifier = reinterpret_cast<uint64_t (*)(void*)>(::dlsym(lib, "gbm_bo_get_modifier"));
    state->boGetPlaneCount = reinterpret_cast<int (*)(void*)>(::dlsym(lib, "gbm_bo_get_plane_count"));
    if (!state->createDevice || !state->destroyDevice || !state->boCreate ||
        !state->boDestroy || !state->boGetFd || !state->boGetStride) {
        return;
    }
    state->device = state->createDevice(drmFd);
    if (state->device != nullptr) {
        gbm_ = std::move(state);
    }
}

std::unique_ptr<LinuxDmabufFrameBuffer> LinuxDmabufPool::allocateGbmBufferLocked(
    uint32_t width,
    uint32_t height,
    uint32_t pixelFormat
) {
    if (!gbm_ || !gbm_->device) return nullptr;
    auto gbmRef = gbm_;
    std::lock_guard<std::mutex> gbmLock(gbmRef->mutex);
    const uint32_t fourcc = (pixelFormat == 3u) ? kDrmFormatArgb8888 : kDrmFormatAbgr8888;
    bool requestedLinear = true;
    void* bo = gbmRef->boCreate(gbmRef->device, width, height, fourcc, kGbmBoUseRendering | kGbmBoUseLinear);
    if (!bo) {
        requestedLinear = false;
        bo = gbmRef->boCreate(gbmRef->device, width, height, fourcc, kGbmBoUseRendering);
    }
    if (!bo) return nullptr;

    if (gbmRef->boGetPlaneCount && gbmRef->boGetPlaneCount(bo) != 1) {
        gbmRef->boDestroy(bo);
        return nullptr;
    }
    const int fd = gbmRef->boGetFd(bo);
    const uint32_t stride = gbmRef->boGetStride(bo);
    if (fd < 0 || static_cast<uint64_t>(stride) < static_cast<uint64_t>(width) * 4ull) {
        if (fd >= 0) ::close(fd);
        gbmRef->boDestroy(bo);
        return nullptr;
    }
    const uint32_t offset = gbmRef->boGetOffset ? gbmRef->boGetOffset(bo, 0) : 0u;
    const uint64_t mod = gbmRef->boGetModifier ? gbmRef->boGetModifier(bo) : kDrmFormatModInvalid;
    std::shared_ptr<void> boOwner(bo, [gbmRef](void* ptr) {
        if (ptr && gbmRef && gbmRef->boDestroy) {
            std::lock_guard<std::mutex> destroyLock(gbmRef->mutex);
            gbmRef->boDestroy(ptr);
        }
    });
    auto buf = std::make_unique<LinuxDmabufFrameBuffer>();
    buf->fd = static_cast<int32_t>(fd);
    buf->width = width;
    buf->height = height;
    buf->strideBytes = stride;
    buf->offsetBytes = offset;
    buf->pixelFormat = pixelFormat;
    buf->drmFourcc = fourcc;
    if (mod != kDrmFormatModInvalid) {
        buf->drmModifier = mod;
        buf->hasExplicitModifier = true;
    }
    buf->isLinearMappable = buf->hasExplicitModifier
        ? (buf->drmModifier == kDrmFormatModLinear)
        : requestedLinear;
    buf->backingOwner = std::move(boOwner);
    return buf;
}

std::unique_ptr<LinuxDmabufFrameBuffer> LinuxDmabufPool::allocateMemfdBuffer(
    uint32_t width,
    uint32_t height,
    uint32_t pixelFormat
) {
    const uint64_t rawRow = static_cast<uint64_t>(width) * 4u;
    const uint64_t alignedRow = (rawRow + 63u) & ~63ull;
    // Align backing height to 64 rows so Mesa llvmpipe 4x4/64x64 tile stores never fault past
    // page boundaries on odd-height 3:2 frames (e.g. 2048x1365 where stride=8192 is page-aligned).
    const uint64_t alignedHeight = (static_cast<uint64_t>(height) + 63u) & ~63ull;
    const uint64_t totalBytes = alignedRow * alignedHeight;
    if (alignedRow == 0u || alignedRow > static_cast<uint64_t>(std::numeric_limits<int32_t>::max()) ||
        totalBytes == 0u || totalBytes > 512ull * 1024ull * 1024ull) {
        return nullptr;
    }
    const int fd = ::memfd_create("rawlab-dmabuf", MFD_CLOEXEC);
    if (fd < 0) return nullptr;
    if (::ftruncate(fd, static_cast<off_t>(totalBytes)) != 0) {
        ::close(fd);
        return nullptr;
    }
    auto buf = std::make_unique<LinuxDmabufFrameBuffer>();
    buf->fd = static_cast<int32_t>(fd);
    buf->width = width;
    buf->height = height;
    buf->strideBytes = static_cast<uint32_t>(alignedRow);
    buf->offsetBytes = 0u;
    buf->pixelFormat = pixelFormat;
    buf->drmFourcc = (pixelFormat == 3u) ? kDrmFormatArgb8888 : kDrmFormatAbgr8888;
    buf->drmModifier = kDrmFormatModInvalid;
    buf->hasExplicitModifier = false;
    buf->isLinearMappable = true;
    return buf;
}

std::shared_ptr<LinuxDmabufFrameBuffer> LinuxDmabufPool::acquire(
    uint32_t width,
    uint32_t height,
    uint32_t pixelFormat
) {
    if (width == 0u || height == 0u || (pixelFormat != 1u && pixelFormat != 3u)) return nullptr;
    std::unique_ptr<LinuxDmabufFrameBuffer> taken;
    std::vector<std::unique_ptr<LinuxDmabufFrameBuffer>> discarded;
    uint64_t acquiredGen = 0u;
    {
        std::lock_guard<std::mutex> lock(storage_->mutex);
        acquiredGen = storage_->generation;
        for (auto it = storage_->freeList.begin(); it != storage_->freeList.end(); ++it) {
            if (*it && (*it)->width == width && (*it)->height == height && (*it)->pixelFormat == pixelFormat) {
                taken = std::move(*it);
                storage_->freeList.erase(it);
                break;
            }
        }
        if (!taken) {
            // Drop mismatched idle entries outside lock before creating a fresh buffer.
            for (auto it = storage_->freeList.begin(); it != storage_->freeList.end(); ) {
                if (!(*it) || (*it)->width != width || (*it)->height != height) {
                    discarded.push_back(std::move(*it));
                    it = storage_->freeList.erase(it);
                } else {
                    ++it;
                }
            }
            ensureGbmProbedLocked();
            taken = allocateGbmBufferLocked(width, height, pixelFormat);
            if (!taken) {
                taken = allocateMemfdBuffer(width, height, pixelFormat);
            }
        }
    }
    discarded.clear();
    if (!taken) return nullptr;
    std::weak_ptr<PoolStorage> weakStorage = storage_;
    return std::shared_ptr<LinuxDmabufFrameBuffer>(
        taken.release(),
        [weakStorage, acquiredGen](LinuxDmabufFrameBuffer* raw) {
            if (!raw) return;
            if (auto st = weakStorage.lock()) {
                std::lock_guard<std::mutex> lock(st->mutex);
                if (st->generation == acquiredGen && st->freeList.size() < kMaxPooledBuffers) {
                    st->freeList.emplace_back(raw);
                    return;
                }
            }
            delete raw;
        }
    );
}

ImportedGlTextureGuard::ImportedGlTextureGuard(
    void* eglDisplay,
    void* eglContext,
    void* eglImage,
    uint32_t glTexture,
    FnDestroyEglImage destroyImageFn,
    FnDeleteGlTextures deleteTexturesFn,
    std::shared_ptr<const LinuxDmabufFrameBuffer> backingBuf
) noexcept
    : eglDisplay_(eglDisplay),
      eglContext_(eglContext),
      eglImage_(eglImage),
      glTexture_(glTexture),
      destroyImageFn_(destroyImageFn),
      deleteTexturesFn_(deleteTexturesFn),
      backingBuf_(std::move(backingBuf)) {}

ImportedGlTextureGuard::~ImportedGlTextureGuard() { reset(); }

ImportedGlTextureGuard::ImportedGlTextureGuard(ImportedGlTextureGuard&& other) noexcept
    : eglDisplay_(other.eglDisplay_),
      eglContext_(other.eglContext_),
      eglImage_(other.eglImage_),
      glTexture_(other.glTexture_),
      destroyImageFn_(other.destroyImageFn_),
      deleteTexturesFn_(other.deleteTexturesFn_),
      backingBuf_(std::move(other.backingBuf_)) {
    other.eglDisplay_ = nullptr;
    other.eglContext_ = nullptr;
    other.eglImage_ = nullptr;
    other.glTexture_ = 0u;
    other.destroyImageFn_ = nullptr;
    other.deleteTexturesFn_ = nullptr;
}

ImportedGlTextureGuard& ImportedGlTextureGuard::operator=(ImportedGlTextureGuard&& other) noexcept {
    if (this != &other) {
        reset();
        eglDisplay_ = other.eglDisplay_;
        eglContext_ = other.eglContext_;
        eglImage_ = other.eglImage_;
        glTexture_ = other.glTexture_;
        destroyImageFn_ = other.destroyImageFn_;
        deleteTexturesFn_ = other.deleteTexturesFn_;
        backingBuf_ = std::move(other.backingBuf_);
        other.eglDisplay_ = nullptr;
        other.eglContext_ = nullptr;
        other.eglImage_ = nullptr;
        other.glTexture_ = 0u;
        other.destroyImageFn_ = nullptr;
        other.deleteTexturesFn_ = nullptr;
    }
    return *this;
}

void ImportedGlTextureGuard::reset() noexcept {
    if (glTexture_ != 0u && deleteTexturesFn_ != nullptr) {
        const EglGlProcs& p = resolveEglGlProcs();
        if (p.eglGetCurrentDisplay && p.eglGetCurrentContext &&
            p.eglGetCurrentDisplay() == eglDisplay_ && p.eglGetCurrentContext() == eglContext_) {
            deleteTexturesFn_(1, &glTexture_);
        }
    }
    glTexture_ = 0u;
    if (eglImage_ != nullptr && destroyImageFn_ != nullptr && eglDisplay_ != nullptr) {
        destroyImageFn_(eglDisplay_, eglImage_);
    }
    eglImage_ = nullptr;
    eglContext_ = nullptr;
    eglDisplay_ = nullptr;
    destroyImageFn_ = nullptr;
    deleteTexturesFn_ = nullptr;
    backingBuf_.reset();
}

bool LinuxDmabufSurface::isUnsupportedDriverForDmabuf(
    const char* eglDriverName,
    const char* glVendor,
    const char* glRenderer,
    const char* drmClassRoot
) noexcept {
    if (nouveauAllowedByEnv()) return false;
    if (eglDriverName != nullptr && eglDriverName[0] != '\0') {
        return equalsAsciiCaseInsensitive(eglDriverName, "nouveau");
    }
    return containsAsciiCaseInsensitive(glVendor, "nouveau") ||
           containsAsciiCaseInsensitive(glRenderer, "nouveau") ||
           drmSystemUsesOnlyNouveau(drmClassRoot);
}

DmabufContextCaps LinuxDmabufSurface::probeCurrentContext(QQuickWindow* window) noexcept {
    DmabufContextCaps caps{};
    if (window == nullptr) return caps;
    auto* ri = window->rendererInterface();
    if (ri == nullptr || ri->graphicsApi() != QSGRendererInterface::OpenGL) return caps;
    const EglGlProcs& p = resolveEglGlProcs();
    if (!p.ok) return caps;
    EglDisplay dpy = p.eglGetCurrentDisplay();
    EglContext ctx = p.eglGetCurrentContext();
    if (dpy == nullptr || ctx == nullptr) return caps;
    const char* eglExts = p.eglQueryString(dpy, kEglExtensions);
    const char* eglDriverName = nullptr;
    if (hasExtToken(eglExts, "EGL_MESA_query_driver") && p.eglGetDisplayDriverName != nullptr) {
        eglDriverName = p.eglGetDisplayDriverName(dpy);
    }
    const bool hasKhr = hasExtToken(eglExts, "EGL_KHR_image_base") || hasExtToken(eglExts, "EGL_KHR_image");
    const bool hasDma = hasExtToken(eglExts, "EGL_EXT_image_dma_buf_import");
    caps.canImport = hasKhr && hasDma && hasGlExt(p, "GL_OES_EGL_image");
    caps.hasModifiers = hasExtToken(eglExts, "EGL_EXT_image_dma_buf_import_modifiers");
    const char* swEnv = std::getenv("LIBGL_ALWAYS_SOFTWARE");
    bool envSoft = swEnv != nullptr && swEnv[0] != '\0' && swEnv[0] != '0';
    bool glSoft = false;
    const char* vendor = nullptr;
    const char* rend = nullptr;
    if (p.glGetString) {
        vendor = reinterpret_cast<const char*>(p.glGetString(kGlVendor));
        rend = reinterpret_cast<const char*>(p.glGetString(kGlRenderer));
        if (rend != nullptr) {
            glSoft = (std::strstr(rend, "llvmpipe") != nullptr ||
                      std::strstr(rend, "softpipe") != nullptr ||
                      std::strstr(rend, "swrast") != nullptr ||
                      std::strstr(rend, "lavapipe") != nullptr);
        }
    }
    if (isUnsupportedDriverForDmabuf(eglDriverName, vendor, rend)) {
        caps.canImport = false;
        caps.hasModifiers = false;
        return caps;
    }
    caps.isSoftwareGl = envSoft || glSoft;
    if (!caps.isSoftwareGl && p.eglQueryDisplayAttribEXT && p.eglQueryDeviceStringEXT) {
        EglAttrib devAttr = 0;
        if (p.eglQueryDisplayAttribEXT(dpy, kEglDeviceExt, &devAttr) && devAttr != 0) {
            const char* node = p.eglQueryDeviceStringEXT(reinterpret_cast<void*>(devAttr), kEglDrmRenderNodeFileExt);
            if (node != nullptr && *node != '\0' && ::access(node, R_OK | W_OK) == 0) {
                caps.drmRenderNode = node;
            }
        }
    }
    return caps;
}

bool LinuxDmabufSurface::canImportOnCurrentContext(QQuickWindow* window) noexcept {
    return probeCurrentContext(window).canImport;
}

QSGTexture* LinuxDmabufSurface::importToQsgTexture(
    QQuickWindow* window,
    const std::shared_ptr<const LinuxDmabufFrameBuffer>& buffer,
    ImportedGlTextureGuard& outGuard
) noexcept {
    outGuard.reset();
    if (!buffer || !buffer->isValid() || !canImportOnCurrentContext(window)) return nullptr;
    constexpr uint32_t kMaxEglInt = static_cast<uint32_t>(std::numeric_limits<EglInt>::max());
    if (buffer->width > kMaxEglInt || buffer->height > kMaxEglInt ||
        buffer->offsetBytes > kMaxEglInt || buffer->strideBytes > kMaxEglInt ||
        static_cast<uint64_t>(buffer->strideBytes) < static_cast<uint64_t>(buffer->width) * 4ull) {
        return nullptr;
    }
    const EglGlProcs& p = resolveEglGlProcs();
    EglDisplay dpy = p.eglGetCurrentDisplay();
    EglContext ctx = p.eglGetCurrentContext();
    const char* eglExts = p.eglQueryString(dpy, kEglExtensions);
    const bool hasModifiers = hasExtToken(eglExts, "EGL_EXT_image_dma_buf_import_modifiers");

    EglInt attrs[20]{};
    int ai = 0;
    attrs[ai++] = kEglWidth;
    attrs[ai++] = static_cast<EglInt>(buffer->width);
    attrs[ai++] = kEglHeight;
    attrs[ai++] = static_cast<EglInt>(buffer->height);
    attrs[ai++] = kEglLinuxDrmFourccExt;
    attrs[ai++] = static_cast<EglInt>(buffer->drmFourcc);
    attrs[ai++] = kEglDmaBufPlane0FdExt;
    attrs[ai++] = static_cast<EglInt>(buffer->fd);
    attrs[ai++] = kEglDmaBufPlane0OffsetExt;
    attrs[ai++] = static_cast<EglInt>(buffer->offsetBytes);
    attrs[ai++] = kEglDmaBufPlane0PitchExt;
    attrs[ai++] = static_cast<EglInt>(buffer->strideBytes);
    if (buffer->hasExplicitModifier && (hasModifiers || buffer->drmModifier != kDrmFormatModLinear)) {
        if (!hasModifiers) return nullptr;
        attrs[ai++] = kEglDmaBufPlane0ModLoExt;
        attrs[ai++] = static_cast<EglInt>(static_cast<uint32_t>(buffer->drmModifier & 0xffffffffull));
        attrs[ai++] = kEglDmaBufPlane0ModHiExt;
        attrs[ai++] = static_cast<EglInt>(static_cast<uint32_t>(buffer->drmModifier >> 32u));
    }
    attrs[ai++] = kEglNone;

    EglImage eglImg = p.eglCreateImageKHR(dpy, nullptr, kEglLinuxDmaBufExt, nullptr, attrs);
    if (eglImg == nullptr) return nullptr;

    while (p.glGetError() != kGlNoError) {}
    int32_t prevBinding = 0;
    if (p.glGetIntegerv) p.glGetIntegerv(kGlTextureBinding2D, &prevBinding);
    uint32_t glTex = 0u;
    p.glGenTextures(1, &glTex);
    if (glTex == 0u) {
        p.eglDestroyImageKHR(dpy, eglImg);
        return nullptr;
    }
    p.glBindTexture(kGlTexture2D, glTex);
    p.glTexParameteri(kGlTexture2D, kGlTextureMinFilter, kGlLinear);
    p.glTexParameteri(kGlTexture2D, kGlTextureMagFilter, kGlLinear);
    p.glTexParameteri(kGlTexture2D, kGlTextureWrapS, kGlClampToEdge);
    p.glTexParameteri(kGlTexture2D, kGlTextureWrapT, kGlClampToEdge);
    p.glEGLImageTargetTexture2DOES(kGlTexture2D, eglImg);
    const uint32_t glErr = p.glGetError();
    p.glBindTexture(kGlTexture2D, static_cast<uint32_t>(prevBinding));
    if (glErr != kGlNoError) {
        p.glDeleteTextures(1, &glTex);
        p.eglDestroyImageKHR(dpy, eglImg);
        return nullptr;
    }

    QSGTexture* qsgTex = QNativeInterface::QSGOpenGLTexture::fromNative(
        glTex,
        window,
        QSize(static_cast<int>(buffer->width), static_cast<int>(buffer->height)),
        QQuickWindow::TextureIsOpaque
    );
    if (qsgTex == nullptr) {
        p.glDeleteTextures(1, &glTex);
        p.eglDestroyImageKHR(dpy, eglImg);
        return nullptr;
    }

    outGuard = ImportedGlTextureGuard(dpy, ctx, eglImg, glTex, p.eglDestroyImageKHR, p.glDeleteTextures, buffer);
    return qsgTex;
}

}  // namespace rawlab
