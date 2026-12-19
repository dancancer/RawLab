#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/dcp_look.h"
#include "domain/gpu_plan/gpu_execution_report.h"
#include "domain/recipe/render_params.h"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>

namespace sony2fuji {

enum class GpuFailureKind : int32_t {
    None = 0,
    Unsupported = 1,
    OutOfMemory = 2,
    ProcessingError = 3,
    LicenseRequired = 4,
    Cancelled = 5
};

enum class GpuBackendFault : int32_t {
    None = 0,
    GpuDisabled = 1,
    NoAdapter = 2,
    Cooldown = 3,
    DeviceError = 4,
    FilterError = 5,
    UnsupportedCapability = 6,
    // #933 G5：显存预算。GpuFailureKind::OutOfMemory 时是运行期设备显存不足（可降一级重试，只在后端内部出现）；
    // GpuFailureKind::Unsupported 时是没有放得下的 GPU 层级（Auto 退 CPU，Force 失败），对外报告回退原因 15。
    VramBudget = 7
};

// Maps a GPU filter failure to an ErrorCode for stages outside the photo tier-retry renderer (e.g., wavelet):
// device VRAM exhaustion (VramBudget) maps to Unsupported so GpuMode::Auto falls back to CPU and GpuMode::Force
// reports UnsupportedReason::ForceGpu with fallback reason 15, while host/non-VramBudget OOM stays OutOfMemory.
inline ErrorCode errorCodeFromGpuFilterFailure(GpuFailureKind failure, GpuBackendFault fault) noexcept {
    if (failure == GpuFailureKind::Unsupported ||
        (failure == GpuFailureKind::OutOfMemory && fault == GpuBackendFault::VramBudget)) {
        return ErrorCode::Unsupported;
    }
    if (failure == GpuFailureKind::OutOfMemory) return ErrorCode::OutOfMemory;
    return ErrorCode::ProcessingError;
}

struct GpuRenderOutcome {
    GpuFailureKind failure = GpuFailureKind::None;
    GpuBackendFault fault = GpuBackendFault::None;
    std::string message;
    bool appliedGeometry = false;
    bool appliedOutputSharpening = false;
    bool wroteDirectBuffer = false;

    bool succeeded() const noexcept { return failure == GpuFailureKind::None; }
};

struct GpuSourceSpan {
    const RGB* pixels = nullptr;
    int width = 0;
    int height = 0;
    size_t pixelCount = 0;
    size_t alignedBytes = 0;
    size_t pageSize = 0;
    std::shared_ptr<const void> owner;

    bool valid() const noexcept {
        return pixels != nullptr && width > 0 && height > 0 &&
               pixelCount >= static_cast<size_t>(width) * static_cast<size_t>(height);
    }

    static GpuSourceSpan fromImageData(const ImageData& image) noexcept {
        GpuSourceSpan span;
        span.pixels = image.pixels.data();
        span.width = image.width;
        span.height = image.height;
        span.pixelCount = image.pixels.size();
        return span;
    }
};

class GpuUnavailableError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class GpuCapabilityLimitError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum MetalPhotoLibraryBits : uint32_t {
    kMetalLibCore = 1u << 0,
    kMetalLibSpatial = 1u << 1,
    kMetalLibEffects = 1u << 2,
    kMetalLibDcp = 1u << 3,
    kMetalLibFilmOptics = 1u << 4
};

struct PhotoGpuCapabilities {
    bool compiled = false;
    bool ready = false;
    bool supportsSpatial = false;
    bool supportsEffects = false;
    bool supportsDcp = false;
    bool supportsFilmOptics = false;
    bool dimensionsSupported = false;
    size_t analogMaxBufferBytes = 0;
    bool fitsResidentFullRes = false;
    size_t residentBudgetBytes = 0;
};

PhotoGpuCapabilities queryMetalPhotoCapabilities(uint32_t width, uint32_t height, uint32_t requiredLibraries = 0) noexcept;

// Wave 1 GPU parameter architecture contract:
// Existing `PhotoParams` (3544 bytes) remains byte-frozen and untouched so historical
// GPU kernels and static_asserts keep zero regression. v0.14.0 GPU stages bind
// separate secondary parameter buffers via dedicated shared shader headers:
//   - `photo_color_science_shader.h` (Camera Calibration, B&W mixer, Point Color 3D/swatches, Selective Color)
//   - `photo_spatial_shader.h`       (Texture pyramid, Luminance USM v2 & edge masking, Defringe)
//   - `dcp_look_shader.h`            (DCP look curve / neutral-preserving calibration compatibility)
//   - `photo_film_optics_shader.h`   (Halation, Bloom, asymmetric negative grain curves)

class MetalPhotoRenderer {
public:
    MetalPhotoRenderer();
    ~MetalPhotoRenderer();
    MetalPhotoRenderer(const MetalPhotoRenderer&) = delete;
    MetalPhotoRenderer& operator=(const MetalPhotoRenderer&) = delete;

    GpuRenderOutcome renderWithOutcome(
        const ImageData& input,
        ColorSpace inputSpace,
        const RenderParams& params,
        uint32_t targetWidth,
        uint32_t targetHeight,
        uint64_t sourceRevision,
        ImageData& output
    );
    GpuRenderOutcome renderWithOutcome(
        const GpuSourceSpan& input,
        ColorSpace inputSpace,
        const RenderParams& params,
        uint32_t targetWidth,
        uint32_t targetHeight,
        uint64_t sourceRevision,
        ImageData& output
    );
    GpuRenderOutcome renderToSurface(
        const GpuSourceSpan& input,
        ColorSpace inputSpace,
        const RenderParams& params,
        const GpuSurfaceDesc& surface,
        GpuRenderStatsRequest* stats,
        uint64_t sourceRevision
    );
    void releaseSourceCache() noexcept;
    void releaseWorkspace() noexcept;
    uint64_t sourceUploadCount() const noexcept;
    uint64_t commandBufferCount() const noexcept;
    bool lastRenderResident() const noexcept;
    GpuExecutionReport lastExecutionReport() const noexcept;
    bool lastSourceZeroCopy() const noexcept;
    bool lastUsedPrecompiledLibrary() const noexcept;
    bool hasPrecompiledLibrary() const noexcept;
    static uint32_t loadedLibraryMask() noexcept;
    size_t sourceCacheBytes() const noexcept;
    size_t workspaceBytes() const noexcept;
    void* metalDeviceHandle() const noexcept;
    void* metalCommandQueueHandle() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    GpuExecutionReport lastReport_{};
};

GpuRenderOutcome renderPhotoMetalWithOutcome(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output,
    GpuExecutionReport* outReport = nullptr
);

bool renderPhotoMetal(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output
);

} // namespace sony2fuji
