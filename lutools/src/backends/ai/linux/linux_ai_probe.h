#pragma once

namespace Ort {
struct Env;
struct SessionOptions;
}  // namespace Ort

namespace sony2fuji::ai {

// Runs one small convolution with the given options and checks the numbers.
// Throws when the execution provider cannot run it or returns a wrong result.
void runLinuxAiProbe(Ort::Env& env, const Ort::SessionOptions& options);

}  // namespace sony2fuji::ai
