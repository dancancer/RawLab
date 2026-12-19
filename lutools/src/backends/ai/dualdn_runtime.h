#pragma once
#include "backends/ai/dualdn_geometry.h"
#include "backends/ai/model_package.h"
#include "backends/ai/noise_profile.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/scene_rgb_adapter.h"
#include "sony2fuji/raw_processor.h"

namespace sony2fuji::ai {
enum class RGBOutput { CameraCorrection, OfficialLinear, BothForValidation };
struct RuntimeReport {
    std::string backend, fallbackReason;
    double seconds = 0;
};

RAWBayerOverride denoiseRaw(const RAWBayerSource& source, const ModelPackage& package,
                            const NoiseParameters& noise, Backend backend, RuntimeReport& report,
                            const Progress& progress = {}, AIExecution execution = {});
Tensor denoiseRgb(const RAWBayerSource& source, const RAWBayerOverride& denoised,
                   const ModelPackage& package, const NoiseParameters& noise, Backend backend,
                   RGBOutput output, RuntimeReport& report, const Progress& progress = {}, AIExecution execution = {});
Tensor denoiseSceneRGB(const ImageData& source, float gain, const ModelPackage& package,
                       Backend backend, RuntimeReport& report, const Progress& progress = {}, AIExecution execution = {});
} // namespace sony2fuji::ai
