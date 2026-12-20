#pragma once

namespace sony2fuji {

bool metalNoiseAwareSharpen(const float* rgb, const float* luma, const float* residual,
    const float* noiseVariance, int width, int height, float amount, float* output);

void metalReleaseIdleSharpenBuffers() noexcept;

}
