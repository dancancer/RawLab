#pragma once

#include "backends/gpu/common/compute_denoise.h"
#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace sony2fuji {

struct alignas(16) EawShaderParams {
    uint32_t srcWidth = 0;
    uint32_t inWidth = 0;
    uint32_t inHeight = 0;
    uint32_t outWidth = 0;

    uint32_t outHeight = 0;
    uint32_t regionX = 0;
    uint32_t regionY = 0;
    uint32_t flags = 0; // bit0=writeDetail, bit1=accumFiltered, bit2=resetFiltered, bit3=addCoarse

    int32_t offsetX = 0;
    int32_t offsetY = 0;
    int32_t restoredOffsetX = 0;
    int32_t restoredOffsetY = 0;

    uint32_t step = 1;
    uint32_t restoredWidth = 0;
    uint32_t restoredHeight = 0;
    uint32_t count = 0;

    uint32_t outStrideWidth = 0;
    uint32_t outBaseX = 0;
    uint32_t outBaseY = 0;
    uint32_t extra = 0;

    float normA[4]{};
    float normB[4]{};
    float normR[4]{};
    float sqrtB[4]{};
    float invVar[4]{};
    float thresholds[4]{};
    float opp[4]{};
};

static_assert(sizeof(EawShaderParams) == 192, "EawShaderParams must match 192-byte std140/cbuffer layout");
static_assert(offsetof(EawShaderParams, outHeight) == 16);
static_assert(offsetof(EawShaderParams, offsetX) == 32);
static_assert(offsetof(EawShaderParams, step) == 48);
static_assert(offsetof(EawShaderParams, outStrideWidth) == 64);
static_assert(offsetof(EawShaderParams, normA) == 80);
static_assert(offsetof(EawShaderParams, opp) == 176);

struct EawGpuModel {
    float a[3]{};
    float b[3]{};
    float r[3]{};
    float sqrtB[3]{};
};

struct EawGpuPatch {
    int x = 0;
    int y = 0;
};

struct EawGpuAnalysis {
    float guideSigma[3]{};
    float sigma[6][3]{};
    double energy[6][3]{};
};

class EawDevice {
public:
    virtual ~EawDevice() = default;
    virtual std::unique_ptr<FilterContext> activate() = 0;
    virtual size_t maxBufferFloats() const = 0;
    virtual void trimPool() {}
    // 同 FilterDevice::releaseIdleBuffers。
    virtual void releaseIdleBuffers() {}
    virtual bool deviceLost() const { return false; }
    virtual void clearErrors() {}

    virtual FilterBufferPtr allocate(size_t count, const float* input = nullptr) = 0;
    virtual void write(FilterBuffer& buffer, size_t count, const float* input) = 0;
    virtual void read(FilterBuffer& buffer, size_t count, float* output) = 0;

    virtual void beginBatch() {}
    virtual bool endBatch() { return true; }

    virtual void dispatchNormalizeOpponent(
        FilterBuffer& srcRgb, FilterBuffer& coarse,
        int srcWidth, int regionX, int regionY, int regionW, int regionH,
        const EawGpuModel& model, const float opp3[3]) = 0;

    virtual void dispatchFilterScale(
        FilterBuffer& coarse, FilterBuffer& next,
        FilterBuffer* detail, FilterBuffer* filtered,
        int inW, int inH, int outW, int outH,
        int offsetX, int offsetY, int step, const float invVar[3],
        int restoredOffsetX, int restoredOffsetY, int restoredW, int restoredH,
        const float thresholds[3], uint32_t flags) = 0;

    virtual void dispatchEnergyReduce(
        FilterBuffer& detail, FilterBuffer& partial, FilterBuffer& tileEnergyOut,
        int detailW, int detailH, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        size_t outFloatOffset) = 0;

    virtual void dispatchExtractPatch(
        FilterBuffer& detail, FilterBuffer& patchOut,
        int detailW, int srcOffsetX, int srcOffsetY,
        int dstOffsetX, int dstOffsetY, int copyW, int copyH,
        size_t patchBaseFloats) = 0;

    virtual void dispatchInvOpponentAndDiff(
        FilterBuffer& filtered, FilterBuffer& srcRgb,
        FilterBuffer& normOut, FilterBuffer& diffOut,
        int srcWidth, int regionX, int regionY, int restoredW, int restoredH,
        const EawGpuModel& model, const float opp3[3]) = 0;

    virtual void dispatchGaussianBlurH(
        FilterBuffer& diffIn, FilterBuffer& tmpOut,
        int width, int height) = 0;

    virtual void dispatchGaussianBlurV(
        FilterBuffer& tmpIn, FilterBuffer& varOut,
        int width, int height) = 0;

    virtual void dispatchRestoreCenter(
        FilterBuffer& normIn, FilterBuffer& varIn, FilterBuffer& centerOut,
        int restoredW, int centerOffsetX, int centerOffsetY, int centerW, int centerH,
        const EawGpuModel& model, int outWidth, int outX, int outY) = 0;
};

std::unique_ptr<EawDevice> createMetalEawDevice(void* nativeDevice = nullptr, void* nativeQueue = nullptr);
std::unique_ptr<EawDevice> createGlesEawDevice(
    void* nativeDisplay = nullptr, void* nativeContext = nullptr, void* nativeSurface = nullptr);
std::unique_ptr<EawDevice> createD3D11EawDevice(void* nativeDevice = nullptr, void* nativeContext = nullptr);

using EawPatchSigmaFn = void (*)(const float* patchesRgb64x64, int patchCount, float outSigma[3]);

bool eawGpuAvailable();

// 渲染结束时调用：进程级 C5 小波设备在锁内把空闲缓冲收回固定上限。
void releaseIdleStandaloneEawBuffers() noexcept;

// C5 小波 GPU 阶段结束时调用，规则同 releaseIdleFilterBuffersAfterStage。
void releaseIdleEawBuffersAfterStage() noexcept;
struct EawStageRelease {
    EawStageRelease() = default;
    EawStageRelease(const EawStageRelease&) = delete;
    EawStageRelease& operator=(const EawStageRelease&) = delete;
    ~EawStageRelease() { releaseIdleEawBuffersAfterStage(); }
};

// Executes C5 6-level EAW analysis (global band energy + 24x 64x64 patch MAD) on GPU.
// On failure sets lastGpuFilterOutcome() and leaves `analysis` unmodified.
bool gpuEawAnalyze(
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const EawGpuPatch* patches, int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis);

// Executes C5 6-level EAW filtering + soft thresholding + sigma=3 variance-aware restoration on GPU.
// On failure sets lastGpuFilterOutcome() and leaves `outputRgb` untouched.
bool gpuEawFilter(
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const float guideSigma[3],
    const float thresholds[6][3],
    float* outputRgb);

namespace detail {

bool runEawAnalyzeDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const EawGpuPatch* patches, int patchCount,
    const float guideSigma[3],
    EawPatchSigmaFn patchSigmaFn,
    EawGpuAnalysis& analysis);

bool runEawFilterDevice(
    EawDevice& dev,
    const float* rgb, int width, int height,
    const EawGpuModel& model,
    const float guideSigma[3],
    const float thresholds[6][3],
    float* outputRgb);

} // namespace detail

} // namespace sony2fuji
