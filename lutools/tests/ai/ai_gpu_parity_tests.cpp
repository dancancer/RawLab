#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/model_package.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/onnx_graph.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sony2fuji::ai;

namespace {

#ifdef _WIN32
constexpr Backend kGpuBackend = Backend::DirectML;
std::vector<DirectMLAdapter> enumerateAdapters() { return enumerateDirectMLAdapters(); }
#else
constexpr Backend kGpuBackend = Backend::LinuxGpu;
std::vector<DirectMLAdapter> enumerateAdapters() { return enumerateLinuxAiAdapters(); }
#endif

struct Network {
    GraphKind kind;
    const char* name;
    std::string path;
    int size;
};

std::vector<std::vector<float>> makeInputs(const GraphSignature& signature, float phase) {
    std::vector<std::vector<float>> inputs;
    for (const auto& shape : signature.inputShapes) {
        size_t count = 1;
        for (const auto dimension : shape) count *= static_cast<size_t>(dimension);
        std::vector<float> values(count);
        for (size_t i = 0; i < count; ++i) values[i] = 0.3f + 0.2f * std::sin(phase + 0.013f * float(i % 4099));
        inputs.push_back(std::move(values));
    }
    return inputs;
}

std::vector<float> runOnCpu(Ort::Session& session, const GraphSignature& signature,
                            std::vector<std::vector<float>>& inputs) {
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<Ort::Value> tensors;
    std::vector<const char*> names;
    for (size_t i = 0; i < inputs.size(); ++i) {
        names.push_back(signature.inputNames[i].c_str());
        tensors.push_back(Ort::Value::CreateTensor<float>(memory, inputs[i].data(), inputs[i].size(),
                                                          signature.inputShapes[i].data(),
                                                          signature.inputShapes[i].size()));
    }
    const char* outputName = signature.outputName.c_str();
    const auto outputs =
        session.Run(Ort::RunOptions{nullptr}, names.data(), tensors.data(), tensors.size(), &outputName, 1);
    const float* data = outputs.at(0).GetTensorData<float>();
    return {data, data + outputs.at(0).GetTensorTypeAndShapeInfo().GetElementCount()};
}

}  // namespace

// Runs every shipped network on the real GPU and compares it with the CPU provider. Each buffer slot runs two different
// images, so a graph that keeps using an earlier input fails.
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("requires a model package");
        const auto adapters = enumerateAdapters();
        if (std::none_of(adapters.begin(), adapters.end(), [](const auto& adapter) { return adapter.available; })) {
            for (const auto& adapter : adapters) std::cout << adapter.name << ": " << adapter.error << '\n';
            std::cout << "SKIP no usable GPU for AI denoising\n";
            return 77;
        }
        const auto package = loadModelPackage(argv[1]);
        if (!package.isV2()) throw std::runtime_error("requires a v2 model package");
        const std::vector<Network> networks = {
            {GraphKind::AnselCoarseBayer, "ansel_coarse_bayer", package.anselCoarseBayerPath, package.anselCoarseBayerSize},
            {GraphKind::AnselCoarseXTrans, "ansel_coarse_xtrans", package.anselCoarseXTransPath, package.anselCoarseXTransSize},
            {GraphKind::AnselFine, "ansel_fine", package.anselFinePath, package.anselTileSize},
            {GraphKind::Raw, "raw", package.paths[0], package.rawTileSize},
            {GraphKind::BlindRGB, "blind_rgb", package.blindRGBPath, package.blindRGBTileSize},
        };
        bool passed = true;
        for (const auto& network : networks) {
            const auto signature = graphSignature(network.kind, network.size);
            Ort::Session reference(sharedOrtEnvironment(), std::filesystem::u8path(network.path).c_str(),
                                   Ort::SessionOptions{});
            NetworkGraph graph(package, network.kind, kGpuBackend);
            float maximum = 0.0f;
            for (int run = 0; run < 2 * NetworkGraph::kRingSlots; ++run) {
                auto inputs = makeInputs(signature, float(run));
                const auto expected = runOnCpu(reference, signature, inputs);
                const int slot = run % NetworkGraph::kRingSlots;
                for (size_t i = 0; i < inputs.size(); ++i) {
                    std::copy(inputs[i].begin(), inputs[i].end(), graph.inputSlotData(slot, i));
                }
                const float* actual = graph.runSlot(slot);
                for (size_t i = 0; i < expected.size(); ++i) {
                    maximum = std::max(maximum, std::abs(actual[i] - expected[i]));
                }
            }
            const bool ok = maximum <= 3e-4f;
            passed = passed && ok;
            std::cout << (ok ? "PASS " : "FAIL ") << network.name << " on " << graph.backend()
                      << ": max difference from the CPU result " << maximum << '\n';
        }
        return passed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
