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

class WaveletDenoiseAnalysisCache {
    struct Impl;
    std::unique_ptr<Impl> state;
    friend ErrorCode applyWaveletDenoise(ImageData&, const WaveletDenoiseOptions&,
        WaveletDenoiseDiagnostics*, GpuMode, WaveletDenoiseAnalysisCache*, const std::string&,
        const ImageData*, ColorSpace, const ImageData*);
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
// immutableSource 必须是完整且不变的输入，image 为它按 sourceSpace 转换到 sRGB 的工作副本。
// noiseSource 供缩小的 C5 视口拟合源图噪声模型；滤波及频带统计仍读取 image。
ErrorCode applyWaveletDenoise(ImageData& image, const WaveletDenoiseOptions& options,
                            WaveletDenoiseDiagnostics* diagnostics = nullptr, GpuMode gpuMode = GpuMode::Off,
                            WaveletDenoiseAnalysisCache* analysis = nullptr, const std::string& sourceKey = {},
                            const ImageData* immutableSource = nullptr, ColorSpace sourceSpace = ColorSpace::sRGB,
                            const ImageData* noiseSource = nullptr);

using WaveletLinearSrgbRectLoader = std::function<ErrorCode(int x0, int y0, int x1, int y1, ImageData& outLinearSrgb)>;

// 从完整源画布的稀疏样块与分层能量网格预构建全局小波噪声与频带统计（不分配整幅工作图），
// 供放大视口瓦片与局部修补块共享，避免单块缺少平坦区域时误把树叶/岩石纹理当作噪声底而产生色块与接缝。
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

} // namespace sony2fuji
