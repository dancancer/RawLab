#include "backends/gpu/metal/metal_denoise_shader.h"
#include "backends/gpu/metal/metal_eaw_shader.h"
#include "backends/gpu/metal/metal_dcp_shader.h"
#include "backends/gpu/metal/metal_effects_shader.h"
#include "backends/gpu/metal/metal_hdr_shader.h"
#include "backends/gpu/metal/metal_lut_shader.h"
#include "backends/gpu/metal/metal_sharpen_shader.h"
#include "backends/gpu/metal/metal_stats_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"
#include "backends/gpu/metal/photo_metal_shaders.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: dump_metal_shaders <output_dir>\n";
        return 1;
    }
    const std::filesystem::path outDir(argv[1]);
    std::filesystem::create_directories(outDir);

    auto writeShader = [&](const char* name, const std::string& content) {
        std::ofstream out(outDir / (std::string(name) + ".metal"), std::ios::binary);
        out << content;
        if (!out) {
            std::cerr << "Failed to write shader: " << name << '\n';
            std::exit(1);
        }
    };

    const std::string effectsSrc = metalEffectsCombinedShaderSource();

    const std::string dcpSrc = sony2fuji::photoCoreMetalShaderSource() + sony2fuji::metalDcpShaderSource();
    const std::string foSrc = std::string(sony2fuji::kMetalFilmOpticsKernelSource) +
        sony2fuji::kFilmOpticsSharedShaderBody + sony2fuji::kMetalFilmOpticsKernelsTail;

    writeShader("photo_core", sony2fuji::photoCoreMetalShaderSource());
    writeShader("photo_spatial", sony2fuji::photoSpatialMetalShaderSource());
    writeShader("photo_effects", effectsSrc);
    writeShader("photo_dcp", dcpSrc);
    writeShader("photo_film_optics", foSrc);
    writeShader("denoise", kDenoiseShaderSource);
    writeShader("eaw_denoise", kMetalEawShaderSource);
    writeShader("sharpen", kNoiseAwareSharpenShader);
    writeShader("lut", sony2fuji::kMetalLutShaderSource);
    writeShader("stats", sony2fuji::kMetalStatsShaderSource);
    writeShader("hdr_pipeline", sony2fuji::hdr::metalHdrShaderSource());
    return 0;
}
