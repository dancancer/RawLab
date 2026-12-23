#include "backends/ai/linux/linux_ai_probe.h"
#include "backends/ai/onnx_graph.h"

#include <onnxruntime_cxx_api.h>

#include <iostream>
#include <limits>

// The CPU provider is the reference here: a malformed probe model or a wrong expected value would make every
// healthy Linux GPU look broken.
int main() {
    try {
        using namespace sony2fuji::ai;
        const Ort::SessionOptions options;
        runLinuxAiProbe(sharedOrtEnvironment(), options);
        const auto correct = computeLinuxAiProbe(sharedOrtEnvironment(), options);
        auto wrong = correct;
        wrong.back() += 0.01f;
        auto notANumber = correct;
        notANumber.front() = std::numeric_limits<float>::quiet_NaN();
        if (isLinuxAiProbeResultCorrect(wrong) || isLinuxAiProbeResultCorrect(notANumber) ||
            isLinuxAiProbeResultCorrect({})) {
            std::cerr << "FAIL: the probe accepted a wrong result\n";
            return 1;
        }
        std::cout << "PASS Linux AI probe accepts correct results and rejects wrong ones\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
