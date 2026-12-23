#include "backends/ai/linux/linux_ai_probe.h"
#include "backends/ai/onnx_graph.h"

#include <onnxruntime_cxx_api.h>

#include <iostream>

// The CPU provider is the reference here: a malformed probe model or a wrong expected value would make every
// healthy Linux GPU look broken.
int main() {
    try {
        const Ort::SessionOptions options;
        sony2fuji::ai::runLinuxAiProbe(sony2fuji::ai::sharedOrtEnvironment(), options);
        std::cout << "PASS Linux AI probe accepts a correct execution provider\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
