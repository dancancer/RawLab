#pragma once
#include "backends/ai/dualdn_runtime.h"

namespace sony2fuji::ai {

// Runs Ansel MSUNet Large (coarse + fine + fuse_low_bands) on Bayer 2x2 or X-Trans 6x6 CFA RAW
// exclusively on hardware GPU (Core ML CPU_AND_GPU / DirectML).
RAWBayerOverride denoiseAnsel(const RAWBayerSource& source, const ModelPackage& package,
                              const NoiseParameters& noise, Backend backend, RuntimeReport& report,
                              const Progress& progress = {}, AIExecution execution = {});

} // namespace sony2fuji::ai
