#pragma once

#include <vector>

namespace Ort {
struct Env;
struct SessionOptions;
}  // namespace Ort

namespace sony2fuji::ai {

// Runs one small convolution with the given options. Throws when the execution provider cannot run it.
std::vector<float> computeLinuxAiProbe(Ort::Env& env, const Ort::SessionOptions& options);
bool isLinuxAiProbeResultCorrect(const std::vector<float>& actual);

// Both steps. Throws when the execution provider cannot run the convolution or gets it wrong.
void runLinuxAiProbe(Ort::Env& env, const Ort::SessionOptions& options);

}  // namespace sony2fuji::ai
