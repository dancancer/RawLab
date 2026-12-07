#pragma once

#include "core/gpu_admission.h"
#include "core/hdr_progress.h"
#include "core/photo_geometry.h"
#include "core/photo_sharpen_v2.h"
#include "core/photo_spot_heal.h"
#include "core/photo_tone_curve.h"
#include "core/photo_atmosphere.h"
#include "core/photo_basic_controls_v3.h"
#include "core/photo_local_masks.h"
#include "core/pipeline.h"
#include "core/processing_cancellation.h"
#include "core/wavelet_cache.h"
#include "gpu/photo_gpu.h"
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

} // namespace detail_source_identity

inline uint64_t computePhotoSourceIdentityKey(
    const RenderParams& params,
    uint64_t rawRevision,
    const std::string& rawKey,
    bool lensDistortion,
    bool lensTca,
    bool lensVignetting,
    bool lensAutoCrop,
    const std::string& lensProfileId,
    bool hasDisplayLens,
    uint32_t displayLensOrientation
) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const int32_t inputType = static_cast<int32_t>(params.inputType);
    detail_source_identity::fnvMixPod(h, inputType);
    detail_source_identity::fnvMixPod(h, rawRevision);
    detail_source_identity::fnvMixStr(h, rawKey);
    detail_source_identity::fnvMixStr(h, params.inputPath);
    if (!params.inputPath.empty()) {
        std::error_code ec;
        const auto sz = std::filesystem::file_size(params.inputPath, ec);
        if (!ec) detail_source_identity::fnvMixPod(h, static_cast<uint64_t>(sz));
        const auto mt = std::filesystem::last_write_time(params.inputPath, ec);
        if (!ec) {
            const auto ns = mt.time_since_epoch().count();
            detail_source_identity::fnvMixPod(h, static_cast<int64_t>(ns));
        }
    }
    const uint32_t bpp = [&]() noexcept -> uint32_t {
        switch (params.inputPixelFormat) {
        case PixelBufferFormat::RGB8: return 3u;
        case PixelBufferFormat::RGBA8:
        case PixelBufferFormat::BGRA8: return 4u;
        case PixelBufferFormat::RGBA16: return 8u;
        }
        return 3u;
    }();
    detail_source_identity::fnvMixPod(h, params.inputWidth);
    detail_source_identity::fnvMixPod(h, params.inputHeight);
    const int32_t pixFmt = static_cast<int32_t>(params.inputPixelFormat);
    const int32_t cs = static_cast<int32_t>(params.inputColorSpace);
    const uint8_t lin = params.inputIsLinear ? 1u : 0u;
    detail_source_identity::fnvMixPod(h, pixFmt);
    detail_source_identity::fnvMixPod(h, cs);
    detail_source_identity::fnvMixPod(h, lin);
    const uint64_t estimatedBytes = static_cast<uint64_t>(params.inputWidth) *
        static_cast<uint64_t>(params.inputHeight) * static_cast<uint64_t>(bpp);
    detail_source_identity::fnvMixPod(h, estimatedBytes);
    if (params.inputPixels != nullptr && estimatedBytes > 0u) {
        const auto* bytes = static_cast<const uint8_t*>(params.inputPixels);
        constexpr size_t kSamples = 64u;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(kSamples, estimatedBytes));
        for (size_t i = 0; i < n; ++i) {
            const size_t idx = (n == 1u) ? 0u :
                static_cast<size_t>((static_cast<uint64_t>(i) * (estimatedBytes - 1u)) / (n - 1u));
            detail_source_identity::fnvMixPod(h, bytes[idx]);
        }
    }
    const uint8_t lensFlags = (lensDistortion ? 1u : 0u) |
        (lensTca ? 2u : 0u) | (lensVignetting ? 4u : 0u) |
        (lensAutoCrop ? 8u : 0u) | (hasDisplayLens ? 16u : 0u);
    detail_source_identity::fnvMixPod(h, lensFlags);
    detail_source_identity::fnvMixPod(h, displayLensOrientation);
    detail_source_identity::fnvMixStr(h, lensProfileId);
    return h;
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
