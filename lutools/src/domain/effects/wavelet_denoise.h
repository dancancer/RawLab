#pragma once
#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"
#include "sony2fuji/processing_version.h"
#include <functional>
#include <memory>
#include <string>

namespace sony2fuji {

struct WaveletDenoiseOptions {
    bool enabled = false;
    float luma = 40, chroma = 46, coarse = 50;
    ProcessingVersion processingVersion = ProcessingVersion::C5V2;
    bool active() const { return enabled && (luma > 0 || chroma > 0); }
    bool operator==(const WaveletDenoiseOptions& other) const {
        return enabled == other.enabled && luma == other.luma && chroma == other.chroma && coarse == other.coarse &&
            processingVersion == other.processingVersion;
    }
};

enum class WaveletDenoiseOutcome {
    NotRun, Disabled, ZeroStrength, InvalidOptions, InvalidImage, UnsupportedBuild,
    SmallImage, LowNoise, InsufficientSamples, Applied, GpuFailure, ProcessingFailure
};

const char* waveletDenoiseOutcomeName(WaveletDenoiseOutcome outcome);

struct WaveletNoiseEstimateDiagnostics {
    int candidateTiles = 0;
    int rejectedSmall = 0, rejectedStructure = 0, rejectedLowNoise = 0, rejectedPeriodic = 0;
    bool fitAvailable = false;
    float sampleMeanMin[3] = {}, sampleMeanMax[3] = {};
    double relativeFitRmse[3] = {};
    double sampleVarianceMedian[3] = {}, fitRmse[3] = {};
    double relativeFitMedianAbsResidual[3] = {}, fitTopDecileErrorFraction[3] = {};
    bool constantVarianceFallback[3] = {};
};

struct WaveletDenoiseDiagnostics {
    WaveletDenoiseOutcome outcome = WaveletDenoiseOutcome::NotRun;
    WaveletNoiseEstimateDiagnostics estimate;
    int flatTiles = 0;
    bool applied = false;
    bool gpuUsed = false;
    bool analysisReused = false;
    bool coarseAnalysisReused = false;
    float a[3] = {}, b[3] = {};
};

struct WaveletNoiseSourceView {
    const RGB* pixels = nullptr;
    int width = 0;
    int height = 0;
    WaveletNoiseSourceView() = default;
    WaveletNoiseSourceView(std::nullptr_t) noexcept {}
    WaveletNoiseSourceView(const ImageData* img) noexcept
        : pixels(img && !img->pixels.empty() ? img->pixels.data() : nullptr),
          width(img ? img->width : 0),
          height(img ? img->height : 0) {}
    WaveletNoiseSourceView(const RGB* data, int w, int h) noexcept
        : pixels(data), width(w), height(h) {}
    explicit operator bool() const noexcept { return pixels != nullptr && width > 0 && height > 0; }
};

class WaveletDenoiseAnalysisCache {
    struct Impl;
    std::unique_ptr<Impl> state;
    friend ErrorCode applyWaveletDenoise(ImageData&, const WaveletDenoiseOptions&,
        WaveletDenoiseDiagnostics*, GpuMode, WaveletDenoiseAnalysisCache*, const std::string&,
        const ImageData*, ColorSpace, WaveletNoiseSourceView);
    friend ErrorCode prepareWaveletRoiAnalysis(
        int, int, double, const WaveletDenoiseOptions&, const std::string&,
        const std::function<ErrorCode(int, int, int, int, ImageData&)>&,
        WaveletDenoiseAnalysisCache&, WaveletDenoiseDiagnostics*);
    friend ErrorCode applyWaveletDenoiseRoi(
        ImageData&, const WaveletDenoiseOptions&, const WaveletDenoiseAnalysisCache&,
        WaveletDenoiseDiagnostics*, GpuMode);
public:
    WaveletDenoiseAnalysisCache();
    ~WaveletDenoiseAnalysisCache();
    WaveletDenoiseAnalysisCache(WaveletDenoiseAnalysisCache&&) noexcept;
    WaveletDenoiseAnalysisCache& operator=(WaveletDenoiseAnalysisCache&&) noexcept;
    void clear();
};

bool waveletDenoiseAvailable();
bool validWaveletDenoiseOptions(const WaveletDenoiseOptions& options);
ErrorCode applyWaveletDenoise(ImageData& image, const WaveletDenoiseOptions& options,
                            WaveletDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
                            WaveletDenoiseAnalysisCache* analysis = nullptr, const std::string& sourceKey = {},
                            const ImageData* immutableSource = nullptr, ColorSpace sourceSpace = ColorSpace::sRGB,
                            WaveletNoiseSourceView noiseSource = nullptr);

using WaveletLinearSrgbRectLoader = std::function<ErrorCode(int x0, int y0, int x1, int y1, ImageData& outLinearSrgb)>;

ErrorCode prepareWaveletRoiAnalysis(
    int canvasWidth,
    int canvasHeight,
    double workScale,
    const WaveletDenoiseOptions& options,
    const std::string& analysisKey,
    const WaveletLinearSrgbRectLoader& loadNativeLinearSrgbRect,
    WaveletDenoiseAnalysisCache& analysis,
    WaveletDenoiseDiagnostics* diagnostics = nullptr);

ErrorCode applyWaveletDenoiseRoi(
    ImageData& linearSrgbTile,
    const WaveletDenoiseOptions& options,
    const WaveletDenoiseAnalysisCache& analysis,
    WaveletDenoiseDiagnostics* diagnostics = nullptr,
    GpuMode gpuMode = GpuMode::Off);

}
