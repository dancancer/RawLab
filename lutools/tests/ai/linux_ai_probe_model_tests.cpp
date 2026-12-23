#include "backends/ai/linux/linux_ai_probe_model.h"
#include "backends/ai/onnx_graph.h"

#include <onnxruntime_cxx_api.h>

#include <cstdint>
#include <iostream>

// A malformed probe model makes every Linux GPU look unusable, so load and run it with the real runtime.
int main() {
    try {
        using namespace sony2fuji::ai;
        Ort::SessionOptions options;
        Ort::Session session(sharedOrtEnvironment(), kLinuxAiProbeModelOnnx, sizeof(kLinuxAiProbeModelOnnx), options);
        const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const char* inputName = "x";
        const char* outputName = "y";
        const int64_t shape[] = {1};
        for (const float value : {-1.0f, 2.0f}) {
            float input = value;
            auto tensor = Ort::Value::CreateTensor<float>(memory, &input, 1, shape, 1);
            auto outputs = session.Run(Ort::RunOptions{nullptr}, &inputName, &tensor, 1, &outputName, 1);
            const float actual = outputs.at(0).GetTensorData<float>()[0];
            if (actual != (value > 0.0f ? value : 0.0f)) {
                std::cerr << "FAIL: probe model returned " << actual << " for " << value << '\n';
                return 1;
            }
        }
        std::cout << "PASS Linux AI probe model loads and runs\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
