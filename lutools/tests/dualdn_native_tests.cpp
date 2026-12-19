#include "backends/ai/coreml_graph.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/model_package.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace sony2fuji::ai;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::vector<float> read(const std::filesystem::path& path) {
    const auto bytes = std::filesystem::file_size(path);
    require(bytes % sizeof(float) == 0, "invalid replay size");
    std::vector<float> values(bytes / sizeof(float));
    std::ifstream stream(path, std::ios::binary); stream.read(reinterpret_cast<char*>(values.data()), bytes);
    require(bool(stream), "cannot read replay tensor"); return values;
}
void compare(const std::vector<float>& actual, const std::vector<float>& expected) {
    require(actual.size() == expected.size(), "native shape changed");
    double sum = 0; float maximum = 0;
    for (size_t i = 0; i < actual.size(); ++i) {
        require(std::isfinite(actual[i]), "native output nonfinite");
        const float delta = std::abs(actual[i] - expected[i]); maximum = std::max(maximum, delta); sum += delta;
    }
    require(maximum <= 3e-4f && sum / actual.size() <= 2e-5, "native parity exceeded the fixed gate");
    std::cout << "max_abs=" << maximum << " mean_abs=" << sum / actual.size() << '\n';
}

int main(int argc, char** argv) {
    try {
        require(argc == 2, "requires a native model package with replay fixtures");
        const auto package = loadModelPackage(argv[1]);
        if (package.isV2()) {
            if (package.anselFineCoreMLPath.empty() || !CoreMLGraph::available()) {
                std::cout << "SKIP v2 Core ML resources or Apple Silicon GPU unavailable\n"; return 77;
            }
            struct V2GraphCheck { GraphKind kind; std::string name; std::string path; int tile; };
            const std::vector<V2GraphCheck> checks = {
                {GraphKind::AnselCoarseBayer, "ansel_coarse_bayer", package.anselCoarseBayerCoreMLPath, package.anselCoarseBayerSize},
                {GraphKind::AnselCoarseXTrans, "ansel_coarse_xtrans", package.anselCoarseXTransCoreMLPath, package.anselCoarseXTransSize},
                {GraphKind::AnselFine, "ansel_fine", package.anselFineCoreMLPath, package.anselTileSize},
                {GraphKind::Raw, "raw", package.coreMLPaths[0], package.rawTileSize},
                {GraphKind::BlindRGB, "blind_rgb", package.blindRGBCoreMLPath, package.blindRGBTileSize},
            };
            for (const auto& check : checks) {
                if (check.path.empty()) continue;
                CoreMLGraph::verifyGPUPlacement(check.path, check.kind);
                const auto signature = graphSignature(check.kind, check.tile);
                std::vector<std::vector<float>> inputs;
                for (const auto& shape : signature.inputShapes) {
                    size_t count = 1;
                    for (auto d : shape) count *= size_t(d);
                    inputs.emplace_back(count, 0.25f);
                }
                NetworkGraph graph(package, check.kind, Backend::CoreML);
                require(graph.backend() == "CoreML", "forced v2 native model silently fell back");
                const auto actual = graph.run(inputs);
                require(!actual.empty(), "v2 native output empty");
                for (float v : actual) require(std::isfinite(v), "v2 native output nonfinite");
                CoreMLGraph direct(check.path, check.kind, check.tile);
                for (int slot = 0; slot < CoreMLGraph::kRingSlots; ++slot) {
                    for (size_t idx = 0; idx < inputs.size(); ++idx)
                        std::memcpy(direct.inputSlotData(slot, idx), inputs[idx].data(), inputs[idx].size() * sizeof(float));
                    const float* outPtr = direct.runSlot(slot);
                    require(outPtr != nullptr && direct.outputElementCount() == actual.size(), "v2 runSlot size mismatch");
                    require(direct.lastOutputZeroCopy(), "v2 outputBackings zero-copy fell back to memcpy");
                }
                auto invalid = inputs; invalid[0][0] = std::numeric_limits<float>::quiet_NaN();
                bool rejected = false; try { graph.run(invalid); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "v2 native graph accepted nonfinite input");
                invalid = inputs; invalid[0].pop_back(); rejected = false;
                try { graph.run(invalid); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "v2 native graph accepted wrong tensor size");
                auto missing = package;
                missing.coreMLPaths = {}; missing.blindRGBCoreMLPath.clear();
                missing.anselCoarseBayerCoreMLPath.clear(); missing.anselCoarseXTransCoreMLPath.clear(); missing.anselFineCoreMLPath.clear();
                rejected = false;
                try { NetworkGraph automatic(missing, check.kind, Backend::Auto); }
                catch (const std::runtime_error&) { rejected = true; }
                require(rejected, "v2 Auto accepted missing Core ML model");
                rejected = false;
                try { NetworkGraph forced(missing, check.kind, Backend::CoreML); }
                catch (const std::runtime_error&) { rejected = true; }
                require(rejected, "v2 Force accepted missing Core ML model");
                std::cout << "v2 " << check.name << " GPU + zero-copy OK\n";
            }
            std::cout << "PASS v2 Core ML GPU placement, zero-copy ring slots, tensor validation and GPU-only enforcement\n";
            return 0;
        }
        if (package.coreMLPaths[0].empty() || !CoreMLGraph::available()) {
            std::cout << "SKIP native Core ML resources or Apple Silicon GPU unavailable\n"; return 77;
        }
        for (const auto backend : {Backend::CoreML, Backend::Auto}) {
            NetworkGraph isp(package, GraphKind::ISP, backend);
            require(isp.backend() == "CPU" && isp.fallbackReason().empty(), "official ISP must remain on CPU");
        }
        if (!package.blindRGBPath.empty()) {
            auto invalid = package;
            invalid.blindRGBCoreMLPath = package.coreMLPaths[0];
            bool rejected = false;
            try { NetworkGraph wrongSignature(invalid,GraphKind::BlindRGB,Backend::Auto); }
            catch (const ModelContractError&) { rejected = true; }
            require(rejected,"Auto hid native model signature mismatch with CPU fallback");

        }
        for (const auto kind : {GraphKind::Raw, GraphKind::RGB, GraphKind::BlindRGB}) {
            if (kind == GraphKind::BlindRGB && package.blindRGBPath.empty()) continue;
            const std::string& modelPath = kind == GraphKind::BlindRGB ? package.blindRGBCoreMLPath :
                kind == GraphKind::Raw ? package.coreMLPaths[0] : package.coreMLPaths[1];
            CoreMLGraph::verifyGPUPlacement(modelPath, kind);
            const std::string name = kind == GraphKind::Raw ? "raw" : kind == GraphKind::RGB ? "rgb" : "blind_rgb";
            const auto signature = graphSignature(kind, 640);
            std::vector<std::vector<float>> inputs;
            for (const auto& input : signature.inputNames)
                inputs.push_back(read(std::filesystem::u8path(argv[1]) / (name + "-" + input + ".f32")));
            const auto expected = read(std::filesystem::u8path(argv[1]) / (name + "-expected.f32"));
            NetworkGraph graph(package, kind, Backend::CoreML);
            require(graph.backend() == "CoreML", "forced native model silently fell back");
            for (int iteration = 0; iteration < 2; ++iteration) {
                const auto start = std::chrono::steady_clock::now(); const auto actual = graph.run(inputs);
                std::cout << name << " iteration=" << iteration << " seconds=" <<
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << ' ';
                compare(actual, expected);
            }
            // Ring-slot zero-copy verification via CoreMLGraph & NetworkGraph across all 4 ring slots.
            CoreMLGraph direct(modelPath, kind, 640);
            for (int slot = 0; slot < CoreMLGraph::kRingSlots; ++slot) {
                for (size_t idx = 0; idx < inputs.size(); ++idx) {
                    float* dst = direct.inputSlotData(slot, idx);
                    require(dst != nullptr, "CoreML slot buffer null");
                    std::memcpy(dst, inputs[idx].data(), inputs[idx].size() * sizeof(float));
                }
                const float* outPtr = direct.runSlot(slot);
                require(outPtr != nullptr && direct.outputElementCount() == expected.size(),
                        "CoreML runSlot returned wrong element count");
                require(direct.lastOutputZeroCopy(), "CoreML outputBackings zero-copy fell back to memcpy");
                std::vector<float> slotActual(outPtr, outPtr + expected.size());
                compare(slotActual, expected);

                for (size_t idx = 0; idx < inputs.size(); ++idx)
                    std::memcpy(graph.inputSlotData(slot, idx), inputs[idx].data(), inputs[idx].size() * sizeof(float));
                const float* ngOut = graph.runSlot(slot);
                std::vector<float> ngActual(ngOut, ngOut + expected.size());
                compare(ngActual, expected);
            }
            auto invalid = inputs; invalid[0][0] = std::numeric_limits<float>::quiet_NaN();
            bool rejected = false; try { graph.run(invalid); } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "native graph accepted nonfinite input");
            invalid = inputs; invalid[0].pop_back(); rejected = false;
            try { graph.run(invalid); } catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "native graph accepted wrong tensor size");
            auto legacy = package; legacy.coreMLPaths = {}; legacy.blindRGBCoreMLPath.clear();
            rejected = false;
            try { NetworkGraph automatic(legacy, kind, Backend::Auto); }
            catch (const std::runtime_error&) { rejected = true; }
            require(rejected, "Auto accepted a missing native model instead of requiring GPU");
            rejected = false; try { NetworkGraph forced(legacy, kind, Backend::CoreML); }
            catch (const std::runtime_error&) { rejected = true; }
            require(rejected, "forced Core ML accepted a missing native model");
        }
        std::cout << "PASS native float32 Core ML, zero-copy ring slots, tensor validation, GPU-only Auto and Force failure\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
