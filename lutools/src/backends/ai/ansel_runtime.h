#pragma once
#include "backends/ai/dualdn_runtime.h"

namespace sony2fuji::ai {

RAWBayerOverride denoiseAnsel(const RAWBayerSource& source, const ModelPackage& package,
                              const NoiseParameters& noise, Backend backend, RuntimeReport& report,
                              const Progress& progress = {}, AIExecution execution = {});

}
