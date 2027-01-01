#pragma once

#include "pipeline/sdr/gpu_admission.h"
#include "base/hdr_progress.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/tone/photo_tone_curve.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/pipeline.h"
#include "base/processing_cancellation.h"
#include "domain/effects/wavelet_cache.h"
#include "backends/gpu/common/photo_gpu.h"
#include "sony2fuji/lens_correction.h"

#include <cstdint>
#include <filesystem>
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
    case GpuBackendFault::VramBudget: return GpuFallbackReason::VramBudget;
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
        BasicToneGuideQuantiles baseQuantiles{};
        bool hasDerivedExposure = false;
        uint32_t derivedExposureBits = 0;
        std::shared_ptr<const BasicToneV3Field> derivedField;
    };

    BasicToneFieldCacheEntry basicToneFieldCache{};
    uint64_t basicToneFieldBuildCount = 0;
    uint64_t basicToneFieldFullLoadCount = 0;
    LocalMaskPreparedCache localMaskCache{};
    uint64_t lastSourceIdentityKey = 0;
    uint64_t lastPhotoIdentityKey = 0;
    ClarityField clarityField{};
    ClarityField maskClarityField{};
    DehazeAnalysis dehazeAnalysis{};
    TextureV5Field textureV5Field{};
    WaveletRenderCache waveletCache{};

    struct SpotHealResolvedCache {
        bool valid = false;
        uint64_t sourceIdentityKey = 0;
        SpotHealTargetKind targetKind = SpotHealTargetKind::FullFrame;
        int workingWidth = 0;
        int workingHeight = 0;
        uint64_t spotHealHash = 0;
        std::shared_ptr<const std::vector<ResolvedSpotHealItem>> resolved;

        void reset() noexcept {
            valid = false;
            sourceIdentityKey = 0;
            targetKind = SpotHealTargetKind::FullFrame;
            workingWidth = 0;
            workingHeight = 0;
            spotHealHash = 0;
            resolved.reset();
        }
    };

    SpotHealResolvedCache spotHealCache{};

    ProcessingCancellation cancellation{};
    HdrProgress hdrProgress{};

    RenderBackend lastBackend = RenderBackend::Cpu;
    UnsupportedReason unsupportedReason = UnsupportedReason::None;
    GpuFallbackReason gpuFallbackReason = GpuFallbackReason::None;
    GpuExecutionReport gpuExecution{};
    std::string gpuErrorDetail;
    std::string processingErrorDetail;
    std::string x3fError;

    bool lastRenderRendered = false;
    bool lastRenderWasRaw = false;
    bool lastRenderWasNormalX3f = false;
    uint32_t geometryWidth = 0;
    uint32_t geometryHeight = 0;
    LensCorrectionReport lensReport{};
    LensCorrectionReport rawLensReport{};
};

inline void setProcessingErrorIfEmpty(PipelineFieldCaches& caches, const std::string& detail) {
    if (caches.processingErrorDetail.empty() && !detail.empty()) caches.processingErrorDetail = detail;
}

void computeEffectiveWbAndExposure(
    const RenderParams& local,
    bool displayInput,
    RGB& wb,
    float& exposure
);

inline std::shared_ptr<const BasicToneV3Field> resolveBasicToneFieldDerivedExposure(
    PipelineFieldCaches::BasicToneFieldCacheEntry& entry,
    float scalarExposure
) {
    const auto& baseField = entry.baseField;
    if (!baseField || std::abs(scalarExposure - 1.0f) <= 1e-7f) return baseField;
    const float log2Exposure = std::log2(std::max(scalarExposure, 1e-7f));
    if (std::abs(log2Exposure) <= 1e-7f) return baseField;
    uint32_t exposureBits = 0;
    std::memcpy(&exposureBits, &log2Exposure, sizeof(exposureBits));
    if (entry.hasDerivedExposure && entry.derivedField && entry.derivedExposureBits == exposureBits) {
        return entry.derivedField;
    }
    auto derived = std::make_shared<BasicToneV3Field>();
    derived->width = baseField->width;
    derived->height = baseField->height;
    derived->slope = baseField->slope;
    derived->guideQuantiles = baseField->guideQuantiles.shifted(log2Exposure);
    const size_t count = baseField->intercept.size();
    derived->intercept.resize(count);
    const float* baseIntercept = baseField->intercept.data();
    const float* baseSlope = baseField->slope.data();
    float* dstIntercept = derived->intercept.data();
    for (size_t i = 0; i < count; ++i) {
        dstIntercept[i] = baseIntercept[i] + log2Exposure * (1.0f - baseSlope[i]);
    }
    entry.hasDerivedExposure = true;
    entry.derivedExposureBits = exposureBits;
    entry.derivedField = derived;
    return derived;
}

namespace detail_source_identity {

inline void fnvMixBytes(uint64_t& h, const void* data, size_t n) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
}

template <typename T>
inline void fnvMixPod(uint64_t& h, const T& val) noexcept {
    fnvMixBytes(h, &val, sizeof(T));
}

inline void fnvMixStr(uint64_t& h, const std::string& s) noexcept {
    const uint64_t len = static_cast<uint64_t>(s.size());
    fnvMixPod(h, len);
    if (!s.empty()) fnvMixBytes(h, s.data(), s.size());
}

}

inline uint64_t computeSpotHealGuideAppearanceKey(
    uint64_t photoSourceKey,
    const RGB& wb,
    float exposure,
    const WaveletDenoiseOptions& wavelet,
    ProcessingVersion pv,
    bool hasCustomToSrgb = false,
    const ColorConverter::Matrix3x3* customToSrgb = nullptr
) noexcept {
    uint64_t h = photoSourceKey;
    detail_source_identity::fnvMixPod(h, wb.r);
    detail_source_identity::fnvMixPod(h, wb.g);
    detail_source_identity::fnvMixPod(h, wb.b);
    detail_source_identity::fnvMixPod(h, exposure);
    const uint8_t customMatFlag = (hasCustomToSrgb && customToSrgb != nullptr) ? 1u : 0u;
    detail_source_identity::fnvMixPod(h, customMatFlag);
    if (customMatFlag != 0u) {
        for (const auto& row : *customToSrgb) {
            for (float v : row) {
                detail_source_identity::fnvMixPod(h, v);
            }
        }
    }
    const uint8_t wActive = wavelet.active() ? 1u : 0u;
    detail_source_identity::fnvMixPod(h, wActive);
    detail_source_identity::fnvMixPod(h, wavelet.luma);
    detail_source_identity::fnvMixPod(h, wavelet.chroma);
    detail_source_identity::fnvMixPod(h, wavelet.coarse);
    const int32_t pvi = static_cast<int32_t>(pv);
    detail_source_identity::fnvMixPod(h, pvi);
    return h;
}

inline uint64_t computeAnalogDiffusionCacheKey(const AnalogOptions& analog, float exifFocal35mm) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const uint8_t enabled = analog.diffusionEnabled ? 1u : 0u;
    detail_source_identity::fnvMixPod(h, enabled);
    if (enabled != 0u) {
        detail_source_identity::fnvMixStr(h, analog.diffusionJson);
        const float focal = exifFocal35mm == 0.0f ? 0.0f : exifFocal35mm;
        detail_source_identity::fnvMixPod(h, focal);
    }
    return h;
}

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
    bool computeRequiredViewportSourceSize(int nativeW, int nativeH, int& reqW, int& reqH) const;
    bool computeWbShortcutMatrix(bool& hasMatrix, ColorConverter::Matrix3x3& outMatrix) const;
    bool canUseColdInteractiveHalfSizeRaw() const;
    bool canUseViewportHalfSizeRaw() const;
    void ensureCpuBasicToneField(bool quantilesOnly = false);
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
    AnalogOptions effectiveAnalog_{};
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
    WaveletNoiseSourceView waveletNoiseSource_{};
};

}
