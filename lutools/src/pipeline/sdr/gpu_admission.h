#pragma once

#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/gpu/lut_gpu.h"

namespace sony2fuji {

struct ActiveFeatures {
    bool wavelet = false;
    bool chromaDenoise = false;
    bool effects = false;
    bool filmOptics = false;
    bool hsl = false;
    bool toneControls = false;
    bool atmosphere = false;
    bool basicTone = false;
    bool basicControls = false;
    bool colorGrading = false;
    bool calibration = false;
    bool bwMixer = false;
    bool pointColor = false;
    bool selectiveColor = false;
    bool geometry = false;
    bool masterCurve = false;
    bool channelCurves = false;
    bool defringe = false;
    bool sharpenV2Luminance = false;
    bool analog = false;
    bool spotHeal = false;
    bool localMasks = false;

    bool hasPreLookOps() const noexcept { return spotHeal || localMasks; }
    bool neighborhood() const noexcept { return atmosphere || basicTone; }
    bool stagedOperatorActive() const noexcept {
        return neighborhood() || basicControls || hsl || toneControls || colorGrading || calibration ||
            bwMixer || pointColor || selectiveColor || chromaDenoise || wavelet || effects || filmOptics ||
            analog || hasPreLookOps();
    }
};

static_assert(sizeof(ActiveFeatures) == 22 * sizeof(bool), "check photoGpuStages for the new ActiveFeatures flag");

struct GpuAdmissionFacts {
    GpuMode gpuMode = GpuMode::Off;
    bool cpuAnalysis = false;
    bool gpuBackendCompiled = false;
    bool analogGpuSupported = false;
    bool displayInput = false;
    bool normalX3f = false;
    bool rawNoiseReduction = false;
    bool unsupportedDisplayLens = false;
    ActiveFeatures features;
    bool masterCurveGpuSupported = true;
    bool channelCurvesGpuSupported = true;
    bool localMaskCurveGpuSupported = true;
    bool c5Wavelet = false;
    bool c5WaveletGpuSupported = false;
    bool roiActive = false;
    bool geometryGpuSupported = false;
};

struct GpuLookTraits {
    bool dcpLook = false;
    bool lutRequiresCpu = false;
};

enum class X3fAdmissionError : int32_t {
    None = 0,
    RawNoiseReduction = 1,
    LensCorrection = 2,
    ForceGpu = 3
};

struct GpuAdmission {
    bool unsupported = false;
    bool rejectedAtInput = false;
    UnsupportedReason unsupportedReason = UnsupportedReason::None;
    GpuFallbackReason fallbackReason = GpuFallbackReason::None;
    X3fAdmissionError x3fError = X3fAdmissionError::None;
    bool cpuOnlyStages = false;
    bool sessionGpuPipeline = false;
    bool gpuPipeline = false;
};

GpuAdmission admitGpuBeforeLook(const GpuAdmissionFacts& facts) noexcept;
GpuAdmission admitGpuAfterLook(const GpuAdmissionFacts& facts, GpuAdmission admission,
    const GpuLookTraits& look) noexcept;

const char* x3fAdmissionErrorText(X3fAdmissionError error) noexcept;

}
