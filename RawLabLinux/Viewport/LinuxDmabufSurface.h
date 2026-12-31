#pragma once

#include <QImage>
#include <QSize>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

class QQuickWindow;
class QSGTexture;

namespace rawlab {

constexpr uint32_t kDrmFormatAbgr8888 = 0x34324241u;  // RGBA8 in memory [R,G,B,A]
constexpr uint32_t kDrmFormatArgb8888 = 0x34325241u;  // BGRA8 in memory [B,G,R,A]
constexpr uint64_t kDrmFormatModLinear = 0ull;
constexpr uint64_t kDrmFormatModInvalid = 0x00ffffffffffffffull;
constexpr uint32_t kLinuxDmabufFlagModifier = 1u;
constexpr uint32_t kLinuxDmabufFlagExport = 2u;

struct LinuxDmabufExportSlot {
    int32_t fd = -1;
    uint32_t drmFourcc = 0u;
    uint32_t strideBytes = 0u;
    uint32_t offsetBytes = 0u;
    uint64_t drmModifier = kDrmFormatModInvalid;
    uint32_t planeCount = 0u;
    uint32_t reserved = 0u;
};
static_assert(sizeof(LinuxDmabufExportSlot) == 32u, "LinuxDmabufExportSlot size must match C ABI");

struct LinuxDmabufFrameBuffer {
    int32_t fd = -1;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t strideBytes = 0u;
    uint32_t offsetBytes = 0u;
    uint32_t pixelFormat = 1u;  // SONY2FUJI_PIXEL_RGBA8 = 1, SONY2FUJI_PIXEL_BGRA8 = 3
    uint32_t drmFourcc = kDrmFormatAbgr8888;
    uint64_t drmModifier = kDrmFormatModInvalid;
    bool hasExplicitModifier = false;
    bool isLinearMappable = false;
    bool exportedFromGpu = false;
    std::shared_ptr<void> backingOwner;

    LinuxDmabufFrameBuffer() = default;
    ~LinuxDmabufFrameBuffer();
    LinuxDmabufFrameBuffer(const LinuxDmabufFrameBuffer&) = delete;
    LinuxDmabufFrameBuffer& operator=(const LinuxDmabufFrameBuffer&) = delete;

    bool isValid() const noexcept { return fd >= 0 && width > 0u && height > 0u && strideBytes >= width * 4u; }
    QImage readbackToQImage() const;
};

struct DmabufContextCaps {
    bool canImport = false;
    bool hasModifiers = false;
    bool isSoftwareGl = false;
    std::string drmRenderNode;

    bool operator==(const DmabufContextCaps& o) const noexcept {
        return canImport == o.canImport && hasModifiers == o.hasModifiers &&
               isSoftwareGl == o.isSoftwareGl && drmRenderNode == o.drmRenderNode;
    }
    bool operator!=(const DmabufContextCaps& o) const noexcept { return !(*this == o); }
};

class LinuxDmabufPool {
public:
    static constexpr size_t kMaxPooledBuffers = 6u;

    LinuxDmabufPool();
    ~LinuxDmabufPool();
    LinuxDmabufPool(const LinuxDmabufPool&) = delete;
    LinuxDmabufPool& operator=(const LinuxDmabufPool&) = delete;

    void configureTargetDevice(std::string drmRenderNode, bool isSoftwareGl);
    void disableGbm() noexcept;
    std::shared_ptr<LinuxDmabufFrameBuffer> acquire(uint32_t width, uint32_t height, uint32_t pixelFormat = 1u);
    void clear();
    size_t pooledCount() const noexcept;

private:
    struct GbmState;
    struct PoolStorage;
    void ensureGbmProbedLocked();
    std::unique_ptr<LinuxDmabufFrameBuffer> allocateGbmBufferLocked(uint32_t width, uint32_t height, uint32_t pixelFormat);
    std::unique_ptr<LinuxDmabufFrameBuffer> allocateMemfdBuffer(uint32_t width, uint32_t height, uint32_t pixelFormat);

    std::shared_ptr<PoolStorage> storage_;
    std::shared_ptr<GbmState> gbm_;
    std::string drmRenderNode_;
    bool isSoftwareGl_ = true;
    bool gbmDisabled_ = false;
    bool gbmProbed_ = false;
};

class ImportedGlTextureGuard {
public:
    using FnDestroyEglImage = unsigned int (*)(void*, void*);
    using FnDeleteGlTextures = void (*)(int, const uint32_t*);

    ImportedGlTextureGuard() = default;
    ImportedGlTextureGuard(
        void* eglDisplay,
        void* eglContext,
        void* eglImage,
        uint32_t glTexture,
        FnDestroyEglImage destroyImageFn,
        FnDeleteGlTextures deleteTexturesFn,
        std::shared_ptr<const LinuxDmabufFrameBuffer> backingBuf = {}
    ) noexcept;
    ~ImportedGlTextureGuard();

    ImportedGlTextureGuard(const ImportedGlTextureGuard&) = delete;
    ImportedGlTextureGuard& operator=(const ImportedGlTextureGuard&) = delete;
    ImportedGlTextureGuard(ImportedGlTextureGuard&& other) noexcept;
    ImportedGlTextureGuard& operator=(ImportedGlTextureGuard&& other) noexcept;

    void reset() noexcept;
    bool isValid() const noexcept { return glTexture_ != 0u || eglImage_ != nullptr; }

private:
    void* eglDisplay_ = nullptr;
    void* eglContext_ = nullptr;
    void* eglImage_ = nullptr;
    uint32_t glTexture_ = 0u;
    FnDestroyEglImage destroyImageFn_ = nullptr;
    FnDeleteGlTextures deleteTexturesFn_ = nullptr;
    std::shared_ptr<const LinuxDmabufFrameBuffer> backingBuf_;
};

class LinuxDmabufSurface {
public:
    static bool isUnsupportedDriverForDmabuf(
        const char* eglDriverName,
        const char* glVendor,
        const char* glRenderer,
        const char* drmClassRoot = "/sys/class/drm"
    ) noexcept;
    static DmabufContextCaps probeCurrentContext(QQuickWindow* window) noexcept;
    static bool canImportOnCurrentContext(QQuickWindow* window) noexcept;
    static QSGTexture* importToQsgTexture(
        QQuickWindow* window,
        const std::shared_ptr<const LinuxDmabufFrameBuffer>& buffer,
        ImportedGlTextureGuard& outGuard
    ) noexcept;
};

}  // namespace rawlab
