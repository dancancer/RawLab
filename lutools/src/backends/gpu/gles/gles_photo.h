#pragma once

#include "domain/gpu_plan/gpu_execution_report.h"
#include "backends/gpu/common/device_retry.h"
#include "backends/gpu/common/photo_gpu.h"
#include <memory>
#include <string>

namespace sony2fuji {

class GlesPhotoRenderer {
public:
    GlesPhotoRenderer();
    ~GlesPhotoRenderer();
    GlesPhotoRenderer(const GlesPhotoRenderer&) = delete;
    GlesPhotoRenderer& operator=(const GlesPhotoRenderer&) = delete;

    GpuRenderOutcome renderWithOutcome(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    GpuRenderOutcome renderWithOutcome(const ImageData& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    GpuRenderOutcome renderToSurface(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, const GpuSurfaceDesc& surface,
        GpuRenderStatsRequest* stats, uint64_t decodeRevision);
    bool render(const ImageData& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output);
    bool isReadyForQuery() const noexcept;
    int maxTextureDimension() const noexcept;
    bool fitsResidentBudget(uint32_t width, uint32_t height) const noexcept;
    static bool fitsDefaultResidentBudget(uint32_t width, uint32_t height) noexcept;
    void* glesDisplayHandle() const noexcept;
    void* glesContextHandle() const noexcept;
    void* glesSurfaceHandle() const noexcept;
    void releaseSourceCache() noexcept;
    void releaseWorkspace() noexcept;
    uint64_t sourceUploadCount() const noexcept;
    uint64_t readbackCount() const noexcept;
    uint64_t textureV5FieldBuilds() const noexcept;
    bool lastRenderResident() const noexcept;
    GpuExecutionReport lastExecutionReport() const noexcept;
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
    uint64_t programBinaryCacheHits() const noexcept;
    uint64_t programBinaryCacheMisses() const noexcept;
    uint64_t programBinaryCacheWrites() const noexcept;
    uint64_t programBinaryCacheFallbacks() const noexcept;
    void resetProgramBinaryCacheStats() noexcept;

private:
    bool renderImpl(const GpuSourceSpan& input, ColorSpace inputSpace,
        const RenderParams& params, uint32_t width, uint32_t height,
        uint64_t decodeRevision, ImageData& output, GpuRenderOutcome& outcome);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    DeviceRetry retry_;
    GpuExecutionReport lastReport_{};
    bool initUnavailable_ = false;
    std::string lastInitError_;
};

bool glesSupportsHardwareBufferSurface() noexcept;
bool glesSupportsLinuxDmabufSurface() noexcept;
#if defined(__linux__) && !defined(__ANDROID__) && !defined(SONY2FUJI_FAKE_EGL_GLES)
bool glesIsSoftwareRenderer() noexcept;
#endif

}
