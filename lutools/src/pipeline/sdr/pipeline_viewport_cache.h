#pragma once

#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "domain/effects/wavelet_denoise.h"
#include "sony2fuji/common.h"

#include <cstdint>
#include <string>

namespace sony2fuji {

struct PipelineEditState;
struct PipelineRawCache;
struct RoiSubRect;

std::string makeRoiWaveletBaseKey(
    uint64_t sourceIdentityKey,
    const RenderParams& local,
    const PipelineRawCache& rawCache,
    const PipelineEditState& state,
    bool needsFullDisplayLens
);

std::string makeRoiWaveletTileKey(
    const std::string& baseKey,
    ProcessingVersion version,
    ColorSpace rawColorSpace,
    bool rawIsLinear,
    const RoiSubRect& srcRect,
    const RoiSubRect& stageRect,
    uint32_t tileW,
    uint32_t tileH,
    bool gpuPipeline
);

struct PipelineViewportCache {
    struct RoiGuideCache {
        std::string key;
        ImageData linearSrgb;
    };

    PageAlignedRgbBuffer viewportRawCache;
    uint64_t viewportRawSourceRev = 0;
    uint64_t viewportRawRevision = 0;
    uint64_t viewportResizeBuilds = 0;
    bool viewportRawAreaResize = false;
    bool interactivePreview = false;
    bool viewportPreview = false;
    Pipeline::ViewportRoiConfig viewportRoi{};
    Pipeline::ViewportRoiResult viewportRoiResult{};
    RoiGuideCache roiGuideCache{};
    WaveletDenoiseAnalysisCache roiWaveletNativeAnalysis{};
    WaveletDenoiseAnalysisCache roiWaveletScaledAnalysis{};

    void clearRoiCaches() noexcept {
        roiGuideCache = {};
        roiWaveletNativeAnalysis.clear();
        roiWaveletScaledAnalysis.clear();
    }

    void clearViewportRawCache() noexcept {
        viewportRawCache.reset();
        viewportRawSourceRev = 0;
        viewportRawRevision = 0;
        viewportRawAreaResize = false;
    }

    bool acquireViewportRawResize(
        const PageAlignedRgbBuffer& rawCache,
        int targetWidth,
        int targetHeight,
        PipelineRuntimeState* runtime,
        ProcessingVersion version = ProcessingVersion::Legacy
    );
};

}
