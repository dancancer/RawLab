#include "backends/ai/directml_device.h"
#include "backends/ai/network_graph.h"
#include "backends/ai/model_package.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace sony2fuji::ai;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::vector<float> read(const std::filesystem::path& path) {
    const auto bytes = std::filesystem::file_size(path);
    require(bytes % 4 == 0, "invalid replay tensor");
    std::vector<float> values(bytes / 4);
    std::ifstream stream(path, std::ios::binary); stream.read(reinterpret_cast<char*>(values.data()), bytes);
    require(bool(stream), "cannot read replay tensor"); return values;
}
int main(int argc, char** argv) {
    try {
        require(argc == 2, "requires model package");
        require(!isDirectMLHardware(2, 0x10de, 1), "software adapter accepted");
        require(!isDirectMLHardware(0, 0x1414, 0x8c), "WARP accepted without software flag");
        require(isDirectMLHardware(0, 0x8086, 1), "hardware candidate rejected before D3D12 check");
        const auto package = loadModelPackage(argv[1]);
        bool hardware = false;
        try { const auto device = findDirectMLAdapter(); hardware = true; std::cout << device.identity << '\n'; }
        catch (const std::runtime_error& error) { std::cout << "NO HARDWARE: " << error.what() << '\n'; }
        const std::vector<GraphKind> kinds = package.isV2()
            ? std::vector<GraphKind>{GraphKind::AnselCoarseBayer, GraphKind::AnselCoarseXTrans, GraphKind::AnselFine, GraphKind::Raw, GraphKind::BlindRGB}
            : std::vector<GraphKind>{GraphKind::Raw, GraphKind::RGB, GraphKind::BlindRGB};
        for (const auto kind : kinds) {
            if (kind == GraphKind::BlindRGB && package.blindRGBPath.empty()) continue;
            if (kind == GraphKind::Raw && package.paths[0].empty()) continue;
            if (kind == GraphKind::AnselCoarseBayer && package.anselCoarseBayerPath.empty()) continue;
            if (kind == GraphKind::AnselCoarseXTrans && package.anselCoarseXTransPath.empty()) continue;
            if (kind == GraphKind::AnselFine && package.anselFinePath.empty()) continue;
            bool rejected = false;
            try {
                NetworkGraph force(package, kind, Backend::DirectML);
                require(hardware && force.backend() == "DirectML", "forced DirectML disguised a CPU/software backend");
                const std::string name = kind == GraphKind::Raw ? "raw" : kind == GraphKind::RGB ? "rgb" : "blind_rgb";
                std::vector<std::vector<float>> inputs;
                for (const auto& input : graphSignature(kind, package.tileSize).inputNames)
                    inputs.push_back(read(std::filesystem::u8path(argv[1]) / (name + "-" + input + ".f32")));
                const auto actual = force.run(inputs), expected = read(std::filesystem::u8path(argv[1]) / (name + "-expected.f32"));
                require(actual.size() == expected.size(), "DirectML output size changed");
                double maximum = 0, sum = 0;
                for (size_t i = 0; i < actual.size(); ++i) {
                    require(std::isfinite(actual[i]), "DirectML returned nonfinite output");
                    const double delta = std::abs(double(actual[i]) - expected[i]); maximum = std::max(maximum, delta); sum += delta;
                }
                std::cout << name << " max_abs=" << maximum << " mean_abs=" << sum / actual.size()
                          << " actual0=" << actual[0] << " expected0=" << expected[0] << '\n';
                require(maximum <= 3e-4 && sum / actual.size() <= 2e-5, "DirectML parity exceeded fixed gate");

                // Persistent Ort::IoBinding ring-slot check across all 4 ring slots.
                for (int slot = 0; slot < NetworkGraph::kRingSlots; ++slot) {
                    for (size_t idx = 0; idx < inputs.size(); ++idx) {
                        float* dst = force.inputSlotData(slot, idx);
                        require(dst != nullptr, "DirectML ring slot input null");
                        std::memcpy(dst, inputs[idx].data(), inputs[idx].size() * sizeof(float));
                    }
                    const float* slotOut = force.runSlot(slot);
                    require(slotOut != nullptr, "DirectML runSlot returned null");
                    double slotMax = 0, slotSum = 0;
                    for (size_t i = 0; i < expected.size(); ++i) {
                        require(std::isfinite(slotOut[i]), "DirectML ring slot output nonfinite");
                        const double d = std::abs(double(slotOut[i]) - expected[i]);
                        slotMax = std::max(slotMax, d);
                        slotSum += d;
                    }
                    require(slotMax <= 3e-4 && slotSum / expected.size() <= 2e-5,
                            "DirectML IoBinding ring slot parity exceeded fixed gate");
                }
            } catch (const std::runtime_error&) { if (hardware) throw; rejected = true; }
            require(hardware || rejected, "Force accepted missing DirectML hardware");
#ifdef _WIN32
            bool autoRejected = false;
            try { NetworkGraph automatic(package, kind, Backend::Auto);
                require(hardware && automatic.backend() == "DirectML", "Auto accepted a CPU backend"); }
            catch (const std::runtime_error&) { if (hardware) throw; autoRejected = true; }
            require(hardware || autoRejected, "Auto accepted missing GPU hardware");
#endif
        }
        if (!package.isV2()) {
            NetworkGraph isp(package, GraphKind::ISP, Backend::DirectML);
            require(isp.backend() == "CPU", "ISP left CPU");
        }
        if (hardware && package.isV2() && !package.anselCoarseBayerPath.empty() && !package.anselFinePath.empty()) {
            NetworkGraph coarse(package, GraphKind::AnselCoarseBayer, Backend::DirectML);
            NetworkGraph fine(package, GraphKind::AnselFine, Backend::DirectML);
            require(coarse.backend() == "DirectML" && fine.backend() == "DirectML",
                    "Concurrent v2 DirectML sessions did not both bind to DirectML");
            const int coarseSize = package.anselTileSize / package.anselBayerBin;
            std::vector<float> coarseIn(size_t(6) * coarseSize * coarseSize, 0.25f);
            std::vector<float> fineIn(size_t(8) * package.anselTileSize * package.anselTileSize, 0.25f);
            const auto cOut = coarse.run({coarseIn});
            const auto fOut = fine.run({fineIn});
            require(!cOut.empty() && !fOut.empty(), "Concurrent DirectML sessions returned empty output");
            for (float v : cOut) require(std::isfinite(v), "Concurrent DirectML coarse output nonfinite");
            for (float v : fOut) require(std::isfinite(v), "Concurrent DirectML fine output nonfinite");
        }
        std::cout << (hardware ? "PASS hardware DirectML IoBinding ring-slot parity"
                               : "PASS DirectML unavailable/Force rejection; hardware inference NOT REACHED") << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
