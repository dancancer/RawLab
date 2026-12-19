// Writes the GLES compute program sources that are assembled in headers into <dir>/<name>.comp for
// check_gles_shader.py, plus <dir>/filter_body.glsl: the filter body that gles_photo.cpp and
// gles_denoise.cpp wrap with a prefix and main() kept in those .cpp files. <dir>/programs.tsv lists
// each program as `name<TAB>C++ source expression`; the checker matches those expressions against the
// makeProgram/compileProgram/... call sites in lutools/src.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "analog/gpu/gles_analog_shaders.h"
#include "backends/gpu/common/compute_denoise_shader.h"
#include "backends/gpu/gles/gles_eaw_shader.h"
#include "backends/gpu/gles/gles_hdr_shader.h"
#include "backends/gpu/gles/gles_photo_shader.h"
#include "backends/gpu/common/photo_film_optics_shader.h"

namespace {

struct Program {
    std::string name;
    std::string expression;
    std::string source;
};

// `expression` is the C++ text the product passes as the program source (for analog kernels, the kernel
// body that compileComputeProgram() appends to kGlesAnalogCommonPrefix).
#define GLES_PROGRAM(name, expr) Program{name, #expr, expr}
#define GLES_ANALOG_PROGRAM(name, kernel) Program{name, #kernel, std::string(kGlesAnalogCommonPrefix) + kernel}

std::vector<Program> programs() {
    using namespace sony2fuji;
    std::vector<Program> out = {
        GLES_PROGRAM("photo_compute", kPhotoComputeShader),
        GLES_PROGRAM("photo_spatial", kPhotoSpatialShader),
        GLES_PROGRAM("photo_basic_field", kPhotoBasicFieldShader),
        GLES_PROGRAM("photo_atmo", kPhotoAtmoShader),
        GLES_PROGRAM("photo_geometry", kPhotoGeometryShader),
        GLES_PROGRAM("photo_output_post", kPhotoOutputPostShader),
        GLES_PROGRAM("photo_spot_heal", kPhotoSpotHealShader),
        GLES_PROGRAM("photo_local_masks", kPhotoLocalMasksShader),
        GLES_PROGRAM("photo_local_blur", kPhotoLocalBlurShader),
    };
    for (uint32_t stage = 0; stage < kPhotoChromaStageCount; ++stage) {
        out.push_back(GLES_PROGRAM(kPhotoChromaStageNames[stage], photoChromaStageShader(stage)));
    }
    // Same labels and order as kProgramNames in gles_denoise.cpp.
    static const char* kEawNames[] = {
        "eaw_normalize", "eaw_filter_scale", "eaw_energy_reduce1", "eaw_energy_reduce2", "eaw_extract_patch",
        "eaw_inv_opp_diff", "eaw_gauss_h", "eaw_gauss_v", "eaw_restore_center",
    };
    static_assert(sizeof(kEawNames) / sizeof(kEawNames[0]) == static_cast<size_t>(GlesEawKernel::Count));
    for (int k = 0; k < static_cast<int>(GlesEawKernel::Count); ++k) {
        out.push_back(GLES_PROGRAM(kEawNames[k], glesEawShaderSource(static_cast<GlesEawKernel>(k))));
    }
    using namespace sony2fuji::hdr;
    out.push_back(GLES_PROGRAM("hdr_edit", glesHdrEditShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_geometry", glesHdrGeometryShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_resample_h", glesHdrResampleHShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_resample_v", glesHdrResampleVShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_detail_stops", glesHdrDetailStopsShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_detail_veil", glesHdrDetailVeilShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_detail_apply", glesHdrDetailApplyShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_effects", glesHdrEffectsShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_output_sharpen", glesHdrOutputSharpenShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_analyze_luminance", glesHdrAnalyzeLuminanceShaderSource()));
    out.push_back(GLES_PROGRAM("hdr_map_display", glesHdrMapDisplayShaderSource()));
    using namespace rawlab::analog;
    out.push_back(GLES_ANALOG_PROGRAM("analog_scatter", kGlesKernelScatter));
    out.push_back(GLES_ANALOG_PROGRAM("analog_downsample_h", kGlesKernelDownsampleH));
    out.push_back(GLES_ANALOG_PROGRAM("analog_downsample_v", kGlesKernelDownsampleV));
    out.push_back(GLES_ANALOG_PROGRAM("analog_blur_h", kGlesKernelBlurH));
    out.push_back(GLES_ANALOG_PROGRAM("analog_blur_v", kGlesKernelBlurV));
    out.push_back(GLES_ANALOG_PROGRAM("analog_blur32f_h", kGlesKernelBlur32FH));
    out.push_back(GLES_ANALOG_PROGRAM("analog_blur32f_v", kGlesKernelBlur32FV));
    out.push_back(GLES_ANALOG_PROGRAM("analog_diff_comp", kGlesKernelDiffComp));
    out.push_back(GLES_ANALOG_PROGRAM("analog_copy32f", kGlesKernelCopy32F));
    out.push_back(GLES_ANALOG_PROGRAM("analog_film_prep", kGlesKernelFilmPrep));
    out.push_back(GLES_ANALOG_PROGRAM("analog_mtf_blur_h", kGlesKernelMtfBlurH));
    out.push_back(GLES_ANALOG_PROGRAM("analog_mtf_blur_v", kGlesKernelMtfBlurV));
    out.push_back(GLES_ANALOG_PROGRAM("analog_film_pierce_canvas", kGlesKernelFilmPierceCanvas));
    out.push_back(GLES_ANALOG_PROGRAM("analog_halation_comp", kGlesKernelHalationComp));
    out.push_back(GLES_ANALOG_PROGRAM("analog_stock_grain", kGlesKernelStockGrain));
    out.push_back(GLES_ANALOG_PROGRAM("analog_dir_step", kGlesKernelDirStep));
    out.push_back(GLES_ANALOG_PROGRAM("analog_acutance_sub", kGlesKernelAcutanceSub));
    out.push_back(GLES_ANALOG_PROGRAM("analog_acutance_apply", kGlesKernelAcutanceApply));
    out.push_back(GLES_ANALOG_PROGRAM("analog_scan_auto_wb", kGlesKernelScanAutoWb));
    out.push_back(GLES_ANALOG_PROGRAM("analog_film_finish", kGlesKernelFilmFinish));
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
    std::string manifest;
    for (const Program& program : programs()) {
        ok = writeFile(dir / (program.name + ".comp"), program.source) && ok;
        manifest += program.name + "\t" + program.expression + "\n";
    }
    ok = writeFile(dir / "programs.tsv", manifest) && ok;
    return ok ? 0 : 1;
}
