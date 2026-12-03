#include "gpu/metal_denoise_shader.h"
#include "gpu/metal_eaw_shader.h"
#include "gpu/metal_dcp_shader.h"
#include "gpu/metal_effects_shader.h"
#include "gpu/metal_hdr_shader.h"
#include "gpu/metal_lut_shader.h"
#include "gpu/metal_sharpen_shader.h"
#include "gpu/metal_stats_shader.h"
#include "gpu/photo_film_optics_shader.h"
#include "gpu/photo_metal_shaders.h"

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

    const std::string effectsSrc = sony2fuji::photoEffectsShader(sony2fuji::ShaderDialect::Metal) + R"metal(
struct PhotoEffectsParams {
    uint width, height;
    PhotoEffectsOptions effects;
    uint rowOffset, rows;
    uint fullWidth, fullHeight;
    float roiOffsetX, roiOffsetY, roiScaleX, roiScaleY;
};
kernel void photoEffects(
    constant PhotoEffectsParams& p [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.width * p.rows) return;
    uint x = gid % p.width;
    uint y = gid / p.width + p.rowOffset;
    uint fullW = p.fullWidth > 0u ? p.fullWidth : p.width;
    uint fullH = p.fullHeight > 0u ? p.fullHeight : p.height;
    float u = p.roiOffsetX + ((float(x) + 0.5f) / float(p.width)) * p.roiScaleX;
    float v = p.roiOffsetY + ((float(y) + 0.5f) / float(p.height)) * p.roiScaleY;
    float gx = u * float(fullW) - 0.5f;
    float gy = v * float(fullH) - 0.5f;
    destination[gid] = packed_float3(applyPhotoEffects(
        float3(source[gid]), gx, gy, float(fullW), float(fullH), p.effects));
}
)metal";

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
