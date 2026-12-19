#include "domain/gpu_plan/photo_gpu_stages.h"

#include <algorithm>

namespace sony2fuji {

GpuStageSet photoGpuStages(const RenderParams& params, bool resize) noexcept {
    GpuStageSet stages = GpuStageSet::core();
    auto addIf = [&stages](bool on, GpuStage stage) { if (on) stages.add(stage); };
    const bool sharpenV2 = params.sharpening > 0.0f && params.sharpenV2.luminanceV2;
    addIf(resize, GpuStage::Resize);
    addIf(params.directOutBuffer != nullptr, GpuStage::DirectUint8Output);
    addIf(params.gpuSurface != nullptr, GpuStage::SurfaceOutput);
    addIf(params.noiseReduction > 0 || (params.sharpening > 0.0f && !sharpenV2), GpuStage::Detail);
    addIf(params.waveletActive, GpuStage::Wavelet);
    addIf(params.chromaDenoise != 0, GpuStage::ChromaDenoise);
    addIf(params.chromaDenoise == 2, GpuStage::ChromaCandidate);
    addIf(params.effects.active(), GpuStage::Effects);
    addIf(params.filmOptics.active(), GpuStage::FilmOptics);
    addIf(params.atmosphere.dehaze != 0.0f || params.atmosphere.clarity != 0.0f, GpuStage::Atmosphere);
    addIf(params.atmosphere.texture != 0.0f, GpuStage::Texture);
    addIf(params.basicV3 && params.basicTone.active(), GpuStage::BasicTone);
    addIf(params.applyGeometryOnGpu && params.geometry.active(), GpuStage::Geometry);
    addIf(params.defringe.active(), GpuStage::Defringe);
    addIf(sharpenV2, GpuStage::SharpenV2Luminance);
    addIf(params.analog.active(), GpuStage::Analog);
    addIf(params.spotHeal.active(), GpuStage::SpotHeal);
    if (params.localMasks.active()) {
        stages.add(GpuStage::LocalMasks);
        // 只有带空间操作的蒙版层才会分配 localMaskWork0/1/Aux（GPU 打包只收 active 的层）。
        addIf(std::any_of(params.localMasks.layers.begin(), params.localMasks.layers.end(),
            [](const LocalMaskLayer& layer) { return layer.active() && layer.adjustments.hasSpatialOps(); }),
            GpuStage::LocalMaskSpatial);
    }
    return stages;
}

} // namespace sony2fuji
