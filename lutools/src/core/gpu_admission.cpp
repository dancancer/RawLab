#include "core/gpu_admission.h"

namespace sony2fuji {
namespace {

GpuAdmission rejectForceGpu(GpuAdmission admission) noexcept {
    admission.unsupported = true;
    admission.unsupportedReason = UnsupportedReason::ForceGpu;
    return admission;
}

using S = GpuStage;
constexpr GpuStageSet stagesOf(S a) noexcept { return GpuStageSet{}.with(a); }
constexpr GpuStageSet stagesOf(S a, S b) noexcept { return GpuStageSet{}.with(a).with(b); }

const ActiveFeatureStage kActiveFeatureStages[] = {
    {&ActiveFeatures::wavelet, "wavelet", stagesOf(S::Wavelet)},
    {&ActiveFeatures::chromaDenoise, "chromaDenoise", stagesOf(S::ChromaDenoise, S::ChromaCandidate)},
    {&ActiveFeatures::effects, "effects", stagesOf(S::Effects)},
    {&ActiveFeatures::filmOptics, "filmOptics", stagesOf(S::FilmOptics)},
    {&ActiveFeatures::hsl, "hsl", stagesOf(S::Hsl)},
    {&ActiveFeatures::toneControls, "toneControls", stagesOf(S::ToneControls)},
    {&ActiveFeatures::atmosphere, "atmosphere", stagesOf(S::Atmosphere, S::Texture)},
    {&ActiveFeatures::basicTone, "basicTone", stagesOf(S::BasicTone)},
    {&ActiveFeatures::basicControls, "basicControls", stagesOf(S::BasicControls)},
    {&ActiveFeatures::colorGrading, "colorGrading", stagesOf(S::ColorGrading)},
    {&ActiveFeatures::calibration, "calibration", stagesOf(S::Calibration)},
    {&ActiveFeatures::bwMixer, "bwMixer", stagesOf(S::BwMixer)},
    {&ActiveFeatures::pointColor, "pointColor", stagesOf(S::PointColor)},
    {&ActiveFeatures::selectiveColor, "selectiveColor", stagesOf(S::SelectiveColor)},
    {&ActiveFeatures::geometry, "geometry", stagesOf(S::Geometry)},
    {&ActiveFeatures::masterCurve, "masterCurve", stagesOf(S::MasterCurve)},
    {&ActiveFeatures::channelCurves, "channelCurves", stagesOf(S::ChannelCurves)},
    {&ActiveFeatures::defringe, "defringe", stagesOf(S::Defringe)},
    {&ActiveFeatures::sharpenV2Luminance, "sharpenV2Luminance", stagesOf(S::SharpenV2Luminance)},
    {&ActiveFeatures::analog, "analog", stagesOf(S::Analog)},
    {&ActiveFeatures::spotHeal, "spotHeal", stagesOf(S::SpotHeal)},
    {&ActiveFeatures::localMasks, "localMasks", stagesOf(S::LocalMasks, S::LocalMaskSpatial)},
};
static_assert(sizeof(kActiveFeatureStages) / sizeof(kActiveFeatureStages[0]) == kActiveFeatureCount,
    "every ActiveFeatures flag needs a footprint stage");

} // namespace

const ActiveFeatureStage* activeFeatureStages() noexcept {
    return kActiveFeatureStages;
}

GpuStageSet gpuStagesFor(const ActiveFeatures& features) noexcept {
    GpuStageSet stages = GpuStageSet::core();
    for (const auto& entry : kActiveFeatureStages) {
        if (features.*(entry.flag)) stages = stages.with(entry.stages);
    }
    return stages;
}

GpuAdmission admitGpuBeforeLook(const GpuAdmissionFacts& facts) noexcept {
    const auto& f = facts.features;
    const auto effectiveMode = facts.cpuAnalysis ? GpuMode::Off : facts.gpuMode;
    const bool force = effectiveMode == GpuMode::Force;
    // 回退原因只描述真正会尝试 GPU 的渲染：CPU 分析渲染和 Off 都不记录。
    const bool reportsFallback = !facts.cpuAnalysis && facts.gpuMode != GpuMode::Off;
    GpuAdmission admission;

    // 1. 显示输入（DisplayBuffer 与普通 X3F）的非 GPU 约束（RAW FBDD 降噪 / 不支持的镜头校正）
    //    在任何 GPU 模式下都必须于输入阶段拒绝，并保留上一次的 lastBackend_。
    if (facts.displayInput && (facts.rawNoiseReduction || facts.unsupportedDisplayLens)) {
        if (facts.normalX3f) {
            admission.x3fError = facts.rawNoiseReduction ? X3fAdmissionError::RawNoiseReduction
                : X3fAdmissionError::LensCorrection;
        }
        admission.unsupported = true;
        admission.rejectedAtInput = true;
        return admission;
    }
    // 2. 普通 X3F 仍沿用 CPU 参考滤镜路径；DisplayBuffer（JPEG/PNG/HEIC/TIFF）在有 GPU 后端时准入 GPU。
    if (facts.normalX3f) {
        if (force) {
            admission.x3fError = X3fAdmissionError::ForceGpu;
            admission.unsupported = true;
            admission.rejectedAtInput = true;
            admission.unsupportedReason = UnsupportedReason::ForceGpu;
            admission.fallbackReason = GpuFallbackReason::DisplayInput;
            return admission;
        }
        if (reportsFallback) {
            admission.fallbackReason = GpuFallbackReason::DisplayInput;
        }
    }
    if (f.geometry && !facts.geometryGpuSupported && force) {
        admission.fallbackReason = GpuFallbackReason::Geometry;
        return rejectForceGpu(admission);
    }

    bool curvesGpuUnsupported = false;
    const bool analogCpuOnly = f.analog && !facts.analogGpuSupported;
    if (facts.gpuBackendCompiled) {
        curvesGpuUnsupported = !facts.masterCurveGpuSupported || !facts.channelCurvesGpuSupported ||
            (f.localMasks && !facts.localMaskCurveGpuSupported);
        admission.cpuOnlyStages = curvesGpuUnsupported || analogCpuOnly;
    } else {
        curvesGpuUnsupported = f.channelCurves || !facts.masterCurveGpuSupported ||
            (f.localMasks && !facts.localMaskCurveGpuSupported);
        admission.cpuOnlyStages = f.stagedOperatorActive() || curvesGpuUnsupported || f.masterCurve;
    }
    const auto cpuStageFallbackReason = [&]() {
        if (analogCpuOnly) return GpuFallbackReason::UnsupportedCapability;
        if (!facts.gpuBackendCompiled) {
            if (f.atmosphere) return GpuFallbackReason::Atmosphere;
            if (f.basicControls) return GpuFallbackReason::BasicV3Controls;
        }
        if (curvesGpuUnsupported) return GpuFallbackReason::Curves;
        if (facts.c5Wavelet && !facts.c5WaveletGpuSupported) return GpuFallbackReason::C5Wavelet;
        return GpuFallbackReason::GpuDisabled;
    };
    const bool c5WaveletCpuOnly = facts.c5Wavelet && !facts.c5WaveletGpuSupported;
    if ((admission.cpuOnlyStages || c5WaveletCpuOnly) && force) {
        admission.fallbackReason = cpuStageFallbackReason();
        return rejectForceGpu(admission);
    }
    if (admission.cpuOnlyStages && reportsFallback && admission.fallbackReason == GpuFallbackReason::None) {
        admission.fallbackReason = cpuStageFallbackReason();
    }
    return admission;
}

GpuAdmission admitGpuAfterLook(const GpuAdmissionFacts& facts, GpuAdmission admission,
    const GpuLookTraits& look) noexcept {
    const auto effectiveMode = facts.cpuAnalysis ? GpuMode::Off : facts.gpuMode;
    const bool force = effectiveMode == GpuMode::Force;
    const bool reportsFallback = !facts.cpuAnalysis && facts.gpuMode != GpuMode::Off;
    auto reportIfFirst = [&](GpuFallbackReason reason) {
        if (reportsFallback && admission.fallbackReason == GpuFallbackReason::None) {
            admission.fallbackReason = reason;
        }
    };

    if (!facts.gpuBackendCompiled) {
        if (look.dcpLook) {
            reportIfFirst(GpuFallbackReason::DcpLook);
            if (force) {
                admission.fallbackReason = GpuFallbackReason::DcpLook;
                return rejectForceGpu(admission);
            }
        }
        admission.sessionGpuPipeline = false;
        reportIfFirst(GpuFallbackReason::GpuDisabled);
        if (force) {
            if (admission.fallbackReason == GpuFallbackReason::None) {
                admission.fallbackReason = GpuFallbackReason::GpuDisabled;
            }
            return rejectForceGpu(admission);
        }
    } else {
        admission.sessionGpuPipeline = !admission.cpuOnlyStages && facts.gpuMode != GpuMode::Off;
    }
    // 普通 X3F 仍沿用 CPU 参考路径；DisplayBuffer 与 ViewportROI 在有 GPU 后端时准入 GPU。
    if (facts.normalX3f) admission.sessionGpuPipeline = false;
    if (look.lutRequiresCpu) {
        reportIfFirst(GpuFallbackReason::LutContract);
        if (force) {
            admission.fallbackReason = GpuFallbackReason::LutContract;
            return rejectForceGpu(admission);
        }
        admission.sessionGpuPipeline = false;
    }
    admission.gpuPipeline = !facts.cpuAnalysis && admission.sessionGpuPipeline;
    return admission;
}

const char* x3fAdmissionErrorText(X3fAdmissionError error) noexcept {
    switch (error) {
    case X3fAdmissionError::RawNoiseReduction:
        return "Normal X3F rendering does not support FBDD RAW denoise";
    case X3fAdmissionError::LensCorrection:
        return "Normal X3F rendering does not support additional lens correction";
    case X3fAdmissionError::ForceGpu:
        return "Normal X3F rendering uses CPU filtering; GPU Force is not supported";
    case X3fAdmissionError::None:
        break;
    }
    return "";
}

} // namespace sony2fuji
