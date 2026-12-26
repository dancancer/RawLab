#pragma once
#include "backends/ai/dualdn_geometry.h"
#include "backends/ai/model_package.h"
#include "backends/ai/noise_profile.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/scene_rgb_adapter.h"
#include "sony2fuji/raw_processor.h"

namespace sony2fuji::ai {
// 降噪排队等显卡时也要能取消，可是调用方的回调只能在任务自己的线程上调（见 sony2fuji_ai_progress_callback）。
// 返回的进度回调记下最近一次的数，等的时候拿它再问一遍；跑网络的线程只看任务线程问到的结果。
Progress cancellableWhileWaiting(const Progress& callback, AIExecution& execution);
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
}
