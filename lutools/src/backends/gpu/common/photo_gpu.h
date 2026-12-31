#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/dcp_look.h"
#include "domain/gpu_plan/gpu_execution_report.h"
#include "domain/recipe/render_params.h"
#include "domain/color/photo_calibration.h"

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
    VramBudget = 7
};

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

inline bool renderParamsNeedBasicToneField(const RenderParams& params) noexcept {
    return (params.basicV3 && params.basicTone.active()) ||
           localMasksNeedBasicV5Field(params.processingVersion, params.localMasks);
}

// Shared across Metal, GLES, and D3D11: resolves whole-image BasicV5 guide quantiles without
// GPU readbacks (CPU field / RoiGuide -> precomputed Pipeline cache -> subsampled CPU estimate
// cached on the GPU session) and precomputes the active BasicToneV5GainParams.
inline BasicToneGuideQuantiles resolveGpuBasicToneGuideQuantilesForParams(
    const RenderParams& params,
    const GpuSourceSpan& input,
    const ColorConverter::Matrix3x3& toSrgb,
    uint64_t sourceRev,
    uint64_t* cacheKey,
    BasicToneGuideQuantiles* cacheQuantiles
) {
    const bool active = renderParamsNeedBasicToneField(params);
    const bool useCalib = params.basicToneGpuAfterCalibration && params.calibration.active();
    const bool useDisplayV5 = params.displayV5ExpWb.active;
    struct GpuQuantilePostCtx {
        const DisplayV5ExposureWbParams* dv5 = nullptr;
        PreparedCameraCalibration cal{};
        bool applyCal = false;
    };
    GpuQuantilePostCtx postCtx{
        useDisplayV5 ? &params.displayV5ExpWb : nullptr,
        useCalib ? prepareCameraCalibration(params.calibration) : PreparedCameraCalibration{},
        false
    };
    postCtx.applyCal = useCalib && postCtx.cal.active;
    uint64_t postKey = 0;
    if (useDisplayV5 || postCtx.applyCal) {
        postKey = 14695981039346656037ull;
        if (useDisplayV5) {
            const uint64_t h = params.displayV5ExpWb.hash();
            const auto* bytes = reinterpret_cast<const uint8_t*>(&h);
            for (size_t i = 0; i < sizeof(h); ++i) {
                postKey ^= bytes[i];
                postKey *= 1099511628211ull;
            }
        }
        if (postCtx.applyCal) {
            const auto* bytes = reinterpret_cast<const uint8_t*>(&params.calibration);
            for (size_t i = 0; i < sizeof(params.calibration); ++i) {
                postKey ^= bytes[i];
                postKey *= 1099511628211ull;
            }
        }
    }
    auto applyPost = [](const RGB& linear, const void* ctx) -> RGB {
        const auto& c = *static_cast<const GpuQuantilePostCtx*>(ctx);
        RGB r = c.dv5 ? applyDisplayV5ExposureWb(linear, *c.dv5) : linear;
        if (c.applyCal) r = applyCameraCalibrationPixel(r, c.cal);
        return r;
    };
    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(params.processingVersion, !params.displayInput);
    return resolveGpuBasicToneGuideQuantiles(
        params.processingVersion, active, unrollLuma,
        params.basicToneField.get(), params.basicToneGuideQuantiles,
        input.pixels, input.width, input.height, toSrgb,
        useDisplayV5 ? RGB(1.0f, 1.0f, 1.0f) : params.relativeWB,
        useDisplayV5 ? 0.0f : params.exposureEV,
        useDisplayV5 ? 1.0f : params.brightness,
        (useDisplayV5 || postCtx.applyCal) ? +applyPost : nullptr, &postCtx, postKey,
        sourceRev, params.atmosphereSourceWidth, params.atmosphereSourceHeight,
        cacheKey, cacheQuantiles);
}

inline BasicToneV5GainParams resolveGpuBasicToneV5GainParams(
    const RenderParams& params,
    const BasicToneGuideQuantiles& quantiles
) noexcept {
    const auto stats = basicToneV5StatsFromQuantiles(quantiles);
    return basicToneV5GainParams(
        params.processingVersion,
        params.basicTone.highlights, params.basicTone.shadows,
        stats.valid ? &stats : nullptr);
}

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
    uint64_t textureV5FieldBuilds() const noexcept;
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

}
