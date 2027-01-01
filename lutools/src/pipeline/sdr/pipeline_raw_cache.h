#pragma once

#include "codecs/raster/image_header_probe.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "codecs/raw/preview_exposure.h"
#include "domain/recipe/render_params.h"
#include "codecs/raw/white_balance.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

namespace sony2fuji {

struct PipelineRawCache {
    struct RecipeWbCacheEntry {
        bool valid = false;
        std::string fileKey;
        ProcessingVersion processingVersion = ProcessingVersion::Legacy;
        X3fMode x3fMode = X3fMode::Legacy;
        RawExposureMode exposureMode = RawExposureMode::Scene;
        bool calibrated = false;
        bool monochrome = false;
        float temperature = 0.0f;
        float tint = 0.0f;
    };

    // 会话里没有整幅 RAW 时，画蒙版区域要自己解码；缩小后的结果留下来，下一次不用再解码。
    struct MaskOverlayReduced {
        std::string key;
        ImageData image;
        ColorConverter::Matrix3x3 toSrgb{};
        int canvasWidth = 0;
        int canvasHeight = 0;
        float focal35mm = 0.0f;
    };

    PageAlignedRgbBuffer rawCache{};
    MaskOverlayReduced maskOverlayReduced{};
    std::pair<uint32_t, uint32_t> maskOverlayExactSize{};  // 最近一次停下来画的区域有多大
    std::pair<int, int> rawNativeSize{};
    std::string rawKey;
    std::string x3fNotice;  // 这次解码的说明（X3F 换用白平衡或 RAW 局部坏点容错）；跟着缓存的画面走，不随处理器释放
    std::string probedHeaderKey;
    ProbeSizeResult probedHeaderResult = ProbeSizeResult::Unsupported;
    uint32_t probedHeaderWidth = 0;
    uint32_t probedHeaderHeight = 0;

    std::unique_ptr<RAWProcessor> rawProcessor;
    std::string processorKey;
    std::string rawCacheWbBaseKey;
    bool rawCacheWbValid = false;
    bool rawCacheAnchoredPreview = false;
    std::array<float, 3> rawCacheAppliedWbMul{1.0f, 1.0f, 1.0f};
    std::array<float, 3> rawCacheAsShotWbMul{1.0f, 1.0f, 1.0f};
    float rawCacheCamToSrgb[3][3]{};

    std::string previewExposureKey;
    float previewCameraEv = 0.0f;
    PreviewExposureCache previewExposureCache{};

    bool rawNoiseReductionSupported = false;
    RawCfaKind rawCfaKind = RawCfaKind::Unknown;
    bool rawCaptureSharpeningSupported = false;
    bool rawDualDemosaicSupported = false;
    RAWCaptureSharpeningReport lastCaptureSharpeningReport{};
    bool hasCaptureSharpeningReport = false;
    RAWCaptureSharpeningReport hdrCaptureSharpeningReport{};
    bool hasHdrCaptureSharpeningReport = false;
    float baselineEv = 0.0f;
    float metadataEv = 0.0f;
    float rawFocal35mm = 0.0f;
    float asShotTemperature = 6500.0f;
    float asShotTint = 0.0f;
    bool calibratedWb = false;
    bool hasCachedRawWb = false;
    CameraWhiteBalance cachedRawWb{};
    std::array<std::array<float, 3>, 3> cachedRgbCam{};
    std::array<float, 3> cachedWbUsed{1.0f, 1.0f, 1.0f};
    float cachedBaselineEv = 0.0f;
    RecipeWbCacheEntry recipeWbCache{};
    RecipeWbCacheEntry recipeAutoWbCache{};
    uint64_t rawDecodeCount = 0;
    uint64_t demosaicCount = 0;
    uint64_t previewAnchorEstimateCount = 0;
    bool rawDisplayReferred = false;
    std::string lensMetadataKey;
    LensMetadata cachedLensMetadata{};
    std::string focusLensKeyFile;
    uint32_t focusLensActiveW = 0;
    uint32_t focusLensActiveH = 0;
    uint64_t focusLensDbRevision = 0;
    LensCorrectionOptions focusLensOptions{};
    std::shared_ptr<const LensCorrectionTransform> focusLensTransform;

    void rememberNativeSize(const std::string& baseSourceKey, X3fMode x3fMode, int width, int height) {
        probedHeaderKey = baseSourceKey + ":x3f:" + std::to_string(static_cast<int>(x3fMode));
        probedHeaderResult = ProbeSizeResult::Probed;
        probedHeaderWidth = static_cast<uint32_t>(width);
        probedHeaderHeight = static_cast<uint32_t>(height);
    }

    void resetFocusLensCache() noexcept {
        focusLensKeyFile.clear();
        focusLensActiveW = 0;
        focusLensActiveH = 0;
        focusLensDbRevision = 0;
        focusLensOptions = {};
        focusLensTransform.reset();
    }

    void resetProcessorOnly() noexcept {
        rawProcessor.reset();
        processorKey.clear();
    }

    void resetProcessorAndWbValidity() noexcept {
        rawProcessor.reset();
        processorKey.clear();
        rawCacheWbValid = false;
        rawCacheAnchoredPreview = false;
    }

    bool computeCachedTemperatureWhiteBalanceMultipliers(float temperature, float tint, float multipliers[3]) const {
        if (rawDisplayReferred) return false;
        if (rawProcessor && rawProcessor->computeTemperatureWhiteBalanceMultipliers(temperature, tint, multipliers)) {
            return true;
        }
        if (!hasCachedRawWb) return false;
        float mul[4]{};
        if (!cachedRawWb.multipliers(temperature, tint, mul)) return false;
        multipliers[0] = mul[0];
        multipliers[1] = mul[1];
        multipliers[2] = mul[2];
        return true;
    }

    void resetDecodedRawCache() noexcept {
        rawCache.reset();
        rawKey.clear();
        x3fNotice.clear();
        rawCacheWbBaseKey.clear();
        rawCacheWbValid = false;
        rawCacheAnchoredPreview = false;
        rawNoiseReductionSupported = false;
        rawCfaKind = RawCfaKind::Unknown;
        rawCaptureSharpeningSupported = false;
        rawDualDemosaicSupported = false;
        lastCaptureSharpeningReport = {};
        hasCaptureSharpeningReport = false;
        hdrCaptureSharpeningReport = {};
        hasHdrCaptureSharpeningReport = false;
    }
};

struct CanonicalInputProfile;
struct CameraInputProfile;

namespace detail {
RenderStatus resolvePipelineInputProfile(
    const CanonicalInputProfile& spec,
    const std::string& rawPath,
    std::shared_ptr<const CameraInputProfile>& outProfile,
    std::string& outError);
}

}
