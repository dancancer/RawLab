#pragma once

#include "core/gpu_admission.h"
#include "core/hdr_progress.h"
#include "core/photo_atmosphere.h"
#include "core/photo_basic_controls_v3.h"
#include "core/photo_local_masks.h"
#include "core/pipeline.h"
#include "core/processing_cancellation.h"
#include "core/wavelet_cache.h"
#include "gpu/photo_gpu.h"
#include "sony2fuji/lens_correction.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace sony2fuji {

inline GpuFallbackReason fallbackReasonFromFault(GpuBackendFault fault) noexcept {
    switch (fault) {
    case GpuBackendFault::GpuDisabled: return GpuFallbackReason::GpuDisabled;
    case GpuBackendFault::NoAdapter: return GpuFallbackReason::NoAdapter;
    case GpuBackendFault::Cooldown: return GpuFallbackReason::Cooldown;
    case GpuBackendFault::FilterError: return GpuFallbackReason::FilterError;
    case GpuBackendFault::UnsupportedCapability: return GpuFallbackReason::UnsupportedCapability;
    case GpuBackendFault::DeviceError:
    case GpuBackendFault::None:
    default:
        return GpuFallbackReason::DeviceError;
    }
}

struct PipelineFieldCaches {
    struct BasicToneFieldCacheEntry {
        std::string baseKey;
        std::shared_ptr<const BasicToneV3Field> baseField;
        bool hasDerivedExposure = false;
        uint32_t derivedExposureBits = 0;
        std::shared_ptr<const BasicToneV3Field> derivedField;
    };

    BasicToneFieldCacheEntry basicToneFieldCache{};
    uint64_t basicToneFieldBuildCount = 0;
    LocalMaskPreparedCache localMaskCache{};
    uint64_t lastSourceIdentityKey = 0;
    ClarityField clarityField{};
    DehazeAnalysis dehazeAnalysis{};
    WaveletRenderCache waveletCache{};

    ProcessingCancellation cancellation{};
    HdrProgress hdrProgress{};

    RenderBackend lastBackend = RenderBackend::Cpu;
    UnsupportedReason unsupportedReason = UnsupportedReason::None;
    GpuFallbackReason gpuFallbackReason = GpuFallbackReason::None;
    std::string gpuErrorDetail;
    std::string x3fError;

    bool lastRenderRendered = false;
    bool lastRenderWasRaw = false;
    bool lastRenderWasNormalX3f = false;
    uint32_t geometryWidth = 0;
    uint32_t geometryHeight = 0;
    LensCorrectionReport lensReport{};
    LensCorrectionReport rawLensReport{};
};

class PipelineRenderEngine {
public:
    PipelineRenderEngine(
        Pipeline& pipeline,
        const RenderParams& params,
        OwnedPixelBuffer* outBuffer,
        ImageData* preHsl,
        std::shared_ptr<LUT3D> previewLut,
        MigrationFrame* migrationFrame,
        ImageData* outImage
    );

    RenderStatus run();

private:
    RenderStatus preflightAndResolveSource();
    RenderStatus loadLookAndAdmitGpu();
    RenderStatus prepareWorkingPixelsAndFieldCaches();
    void ensureCpuBasicToneField();
    std::optional<RenderStatus> dispatchGpuOrCpuStages();
    RenderStatus finalizeAndWriteOutput(
        bool gpuAppliedGeometry = false,
        bool gpuAppliedOutputSharpening = false,
        bool gpuWroteDirectBuffer = false
    );

    Pipeline& pipeline_;
    const RenderParams& params_;
    OwnedPixelBuffer* outBuffer_;
    ImageData* preHsl_;
    std::shared_ptr<LUT3D> previewLut_;
    MigrationFrame* migrationFrame_;
    ImageData* outImage_;

    RenderParams local_{};
    bool cpuAnalysis_ = false;
    GpuMode effectiveGpuMode_ = GpuMode::Off;
    bool normalX3f_ = false;
    bool displayInput_ = false;
    bool useAI_ = false;
    int chromaMode_ = 0;
    FilmOpticsOptions effectiveFilmOptics_{};
    bool basicV3_ = false;
    BasicToneV3 basicTone_{};
    ActiveFeatures features_{};
    bool previewToBuffer_ = false;
    bool roiActive_ = false;
    bool c5Wavelet_ = false;
    bool viewportPreview_ = false;
    bool fastWavelet_ = false;
    GpuAdmissionFacts admissionFacts_{};
    GpuAdmission admission_{};

    std::shared_ptr<LUT3D> lut_;
    std::shared_ptr<const DcpLook> dcp_;
    bool gpuPipeline_ = false;
    bool sessionGpuPipeline_ = false;
    bool contractCPU_ = false;

    RGB wb_{1.0f, 1.0f, 1.0f};
    float exposure_ = 1.0f;

    ImageData image_;
    ColorSpace colorSpace_ = ColorSpace::sRGB;
    bool isLinear_ = false;
    int atmosphereSourceWidth_ = 0;
    int atmosphereSourceHeight_ = 0;
    uint32_t nativeWidth_ = 0;
    uint32_t nativeHeight_ = 0;
    uint32_t targetWidth_ = 0;
    uint32_t targetHeight_ = 0;
    bool gpuSourceIsViewportRaw_ = false;
    bool gpuSourceIsFullRaw_ = false;
    int basicFieldSourceWidth_ = 0;
    int basicFieldSourceHeight_ = 0;
    ImageData viewportNoiseSource_;
    ImageData waveletRawNoiseCopy_;
    const ImageData* waveletNoiseSource_ = nullptr;
};

} // namespace sony2fuji
