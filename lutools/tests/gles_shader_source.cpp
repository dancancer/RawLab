// Writes the GLES compute program sources that are assembled in headers into <dir>/<name>.comp for
// check_gles_shader.py, plus <dir>/filter_body.glsl: the filter body that gles_photo.cpp and
// gles_denoise.cpp wrap with a prefix and main() kept in those .cpp files.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "analog/gpu/gles_analog_shaders.h"
#include "gpu/compute_denoise_shader.h"
#include "gpu/gles_eaw_shader.h"
#include "gpu/gles_hdr_shader.h"
#include "gpu/gles_photo_shader.h"
#include "gpu/photo_film_optics_shader.h"

namespace {

std::vector<std::pair<std::string, std::string>> programs() {
    using namespace sony2fuji;
    std::vector<std::pair<std::string, std::string>> out = {
        {"photo_compute", kPhotoComputeShader},
        {"photo_spatial", kPhotoSpatialShader},
        {"photo_basic_field", kPhotoBasicFieldShader},
        {"photo_atmo", kPhotoAtmoShader},
        {"photo_geometry", kPhotoGeometryShader},
        {"photo_output_post", kPhotoOutputPostShader},
        {"photo_spot_heal", kPhotoSpotHealShader},
        {"photo_local_masks", kPhotoLocalMasksShader},
        {"photo_local_blur", kPhotoLocalBlurShader},
    };
    for (uint32_t stage = 0; stage < kPhotoChromaStageCount; ++stage) {
        out.emplace_back(kPhotoChromaStageNames[stage], photoChromaStageShader(stage));
    }
    // Same labels and order as kProgramNames in gles_denoise.cpp.
    static const char* kEawNames[] = {
        "eaw_normalize", "eaw_filter_scale", "eaw_energy_reduce1", "eaw_energy_reduce2", "eaw_extract_patch",
        "eaw_inv_opp_diff", "eaw_gauss_h", "eaw_gauss_v", "eaw_restore_center",
    };
    static_assert(sizeof(kEawNames) / sizeof(kEawNames[0]) == static_cast<size_t>(GlesEawKernel::Count));
    for (int k = 0; k < static_cast<int>(GlesEawKernel::Count); ++k) {
        out.emplace_back(kEawNames[k], glesEawShaderSource(static_cast<GlesEawKernel>(k)));
    }
    using namespace sony2fuji::hdr;
    out.emplace_back("hdr_edit", glesHdrEditShaderSource());
    out.emplace_back("hdr_geometry", glesHdrGeometryShaderSource());
    out.emplace_back("hdr_resample_h", glesHdrResampleHShaderSource());
    out.emplace_back("hdr_resample_v", glesHdrResampleVShaderSource());
    out.emplace_back("hdr_detail_stops", glesHdrDetailStopsShaderSource());
    out.emplace_back("hdr_detail_veil", glesHdrDetailVeilShaderSource());
    out.emplace_back("hdr_detail_apply", glesHdrDetailApplyShaderSource());
    out.emplace_back("hdr_effects", glesHdrEffectsShaderSource());
    out.emplace_back("hdr_output_sharpen", glesHdrOutputSharpenShaderSource());
    out.emplace_back("hdr_analyze_luminance", glesHdrAnalyzeLuminanceShaderSource());
    out.emplace_back("hdr_map_display", glesHdrMapDisplayShaderSource());
    using namespace rawlab::analog;
    const std::pair<const char*, const char*> analogKernels[] = {
        {"analog_scatter", kGlesKernelScatter},
        {"analog_downsample_h", kGlesKernelDownsampleH},
        {"analog_downsample_v", kGlesKernelDownsampleV},
        {"analog_blur_h", kGlesKernelBlurH},
        {"analog_blur_v", kGlesKernelBlurV},
        {"analog_diff_comp", kGlesKernelDiffComp},
        {"analog_copy32f", kGlesKernelCopy32F},
        {"analog_film_prep", kGlesKernelFilmPrep},
        {"analog_halation_comp", kGlesKernelHalationComp},
        {"analog_stock_grain", kGlesKernelStockGrain},
        {"analog_acutance_sub", kGlesKernelAcutanceSub},
        {"analog_acutance_apply", kGlesKernelAcutanceApply},
        {"analog_film_finish", kGlesKernelFilmFinish},
    };
    for (const auto& [name, body] : analogKernels) {
        out.emplace_back(name, std::string(kGlesAnalogCommonPrefix) + body);
    }
    return out;
}

bool writeFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return static_cast<bool>(out);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: gles_shader_source <output-dir>\n";
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    bool ok = writeFile(dir / "filter_body.glsl", std::string(sony2fuji::kFilmOpticsSharedShaderBody) + filterShaderBody());
    for (const auto& [name, source] : programs()) {
        ok = writeFile(dir / (name + ".comp"), source) && ok;
    }
    return ok ? 0 : 1;
}
