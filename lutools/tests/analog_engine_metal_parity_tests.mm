#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "export_gate.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "core/photo_pipeline_stages.h"
#include "gpu/photo_gpu.h"
#include "analog_synthetic_assets.h"

#import <Metal/Metal.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

sony2fuji::ImageData makeHighDrScene(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
        for (int x = 0; x < w; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            float r = 0.02f + 0.75f * u;
            float g = 0.03f + 0.55f * (1.0f - v);
            float b = 0.02f + 0.45f * u * v;
            const float dx1 = (u - 0.30f);
            const float dy1 = (v - 0.25f);
            if (dx1 * dx1 + dy1 * dy1 < 0.0025f) {
                r = 12.0f; g = 8.5f; b = 3.2f;
            }
            const float dx2 = (u - 0.75f);
            const float dy2 = (v - 0.65f);
            if (dx2 * dx2 + dy2 * dy2 < 0.0018f) {
                r = 4.0f; g = 9.0f; b = 11.0f;
            }
            img.at(x, y) = {r, g, b};
        }
    }
    return img;
}

double computeMae(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.empty()) return 1.0;
    double sum = 0.0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        sum += std::abs(a.pixels[i].r - b.pixels[i].r);
        sum += std::abs(a.pixels[i].g - b.pixels[i].g);
        sum += std::abs(a.pixels[i].b - b.pixels[i].b);
    }
    return sum / (static_cast<double>(a.pixels.size()) * 3.0);
}

sony2fuji::ImageData runCpu(const sony2fuji::ImageData& src, sony2fuji::RenderParams params) {
    sony2fuji::ImageData out = src;
    sony2fuji::CpuStagePass pass{};
    pass.analysisWidth = src.width;
    pass.analysisHeight = src.height;
    const auto st = sony2fuji::runCpuStageChain(out, params, pass);
    check(st == sony2fuji::RenderStatus::Ok, "CPU stage chain succeeded");
    return out;
}

} // namespace

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    uint32_t caps = 0;
    check(sony2fuji_analog_available(&caps) == 1, "provider available");
    check((caps & RAWLAB_ANALOG_CAP_METAL) != 0u, "Metal capability advertised");

    rawlab_analog_v1 provider{};
    check(rawlab_analog_get_provider_v1(&provider) == RAWLAB_ANALOG_OK, "get_provider_v1 ok");

    const auto scene = makeHighDrScene(256, 192);

    // 1. Diffusion-only CPU vs Metal parity + flat-gray energy conservation.
    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.2,"focal_mm":50,"edge_mode":"mirrored","highlight_boost_ev":1.0,"highlight_recovery":{"enabled":true,"radius":6,"saturation":1.5,"clip_start":1.0}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = sony2fuji::renderPhotoMetalWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), outGpu);
        check(outcome.succeeded(), "Diffusion Metal render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Diffusion CPU vs Metal MAE = " << mae << "\n";
        check(mae < 0.004, "Diffusion CPU vs Metal MAE < 0.004");

        // Flat gray energy conservation (< 0.002 drift).
        sony2fuji::ImageData flat(128, 128);
        for (auto& px : flat.pixels) px = {0.18f, 0.18f, 0.18f};
        sony2fuji::RenderParams baseP{}, diffP{};
        baseP.intent = sony2fuji::RenderIntent::Preview;
        diffP.intent = sony2fuji::RenderIntent::Preview;
        diffP.analog.diffusionPresent = true;
        diffP.analog.diffusionEnabled = true;
        diffP.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Medium","intensity":1.0,"focal_mm":50,"edge_mode":"mirrored"})";

        sony2fuji::ImageData baseOut, diffOut;
        check(sony2fuji::renderPhotoMetalWithOutcome(flat, sony2fuji::ColorSpace::sRGB, baseP, 128, 128, baseOut).succeeded(), "flat base gpu ok");
        check(sony2fuji::renderPhotoMetalWithOutcome(flat, sony2fuji::ColorSpace::sRGB, diffP, 128, 128, diffOut).succeeded(), "flat diff gpu ok");
        const double drift = computeMae(baseOut, diffOut);
        std::cout << "Flat-gray Metal diffusion energy drift = " << drift << "\n";
        check(drift < 0.002, "Flat-gray Metal diffusion energy drift < 0.002");
    }

    // 2. Full Stage Parity (Diffusion + Film + Halation + 3-way PCG3D Grain + Lab + Acutance + Print).
    {
        sony2fuji::RenderParams params{};
        params.intent = sony2fuji::RenderIntent::Preview;
        params.analog.diffusionPresent = true;
        params.analog.diffusionEnabled = true;
        params.analog.diffusionJson = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":1.0,"focal_mm":35})";
        params.analog.filmPresent = true;
        params.analog.filmEnabled = true;
        params.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"Synthetic Alt Print","format":"35mm","strength":0.85,"exposure_ev":0.25,"halation":{"enabled":true,"amount":0.7,"threshold_ev":1.2,"radius_scale":1.0,"amber_ratio":0.28},"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":777},"lab":{"vibrance":0.3,"density":0.2,"separation":-0.15},"acutance":{"enabled":true,"amount":0.35,"radius":1.5,"ringing":0.25}})";

        const auto outCpu = runCpu(scene, params);
        sony2fuji::ImageData outGpu;
        const auto outcome = sony2fuji::renderPhotoMetalWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), outGpu);
        check(outcome.succeeded(), "Full Analog Metal render succeeded: " + outcome.message);

        const double mae = computeMae(outCpu, outGpu);
        std::cout << "Full Analog (Diff+Hal+Grain+Lab+Acutance+Print) CPU vs Metal MAE = " << mae << "\n";
        check(mae < 0.004, "Full Analog CPU vs Metal MAE < 0.004");

        // trim_memory followed by re-render must stay identical.
        sony2fuji_analog_trim_memory();
        sony2fuji::ImageData outGpuAfterTrim;
        const auto outcome2 = sony2fuji::renderPhotoMetalWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, params,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), outGpuAfterTrim);
        check(outcome2.succeeded(), "Metal render after trim_memory ok");
        check(computeMae(outGpu, outGpuAfterTrim) < 1e-5, "Metal output after trim_memory is deterministic");

        // Negative Lab ops + useCctToCineon=true analytic parity check (Synthetic Neg 160).
        sony2fuji::RenderParams negLabP{};
        negLabP.intent = sony2fuji::RenderIntent::Preview;
        negLabP.analog.filmPresent = true;
        negLabP.analog.filmEnabled = true;
        negLabP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 160","print_profile":"auto","format":"120","strength":1.0,"exposure_ev":-0.25,"lab":{"vibrance":-0.45,"density":-0.35,"separation":0.45}})";
        const auto negCpu = runCpu(scene, negLabP);
        sony2fuji::ImageData negGpu;
        const auto negOut = sony2fuji::renderPhotoMetalWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, negLabP,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), negGpu);
        check(negOut.succeeded(), "Negative Lab + useCctToCineon Metal render succeeded");
        const double negMae = computeMae(negCpu, negGpu);
        std::cout << "Negative Lab + useCctToCineon CPU vs Metal MAE = " << negMae << "\n";
        check(negMae < 0.004, "Negative Lab + useCctToCineon CPU vs Metal MAE < 0.004");

        // 2B. A4 EXT1 Grain Curve Parity (Color Neg 35mm/120/4x5 + B&W Achromatic isMono + Reversal)
        for (const char* grainJson : {
            R"({"enabled":true,"stock":"Synthetic Neg 400","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
            R"({"enabled":true,"stock":"Synthetic Neg 400","format":"120","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
            R"({"enabled":true,"stock":"Synthetic Neg 400","format":"4x5","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
            R"({"enabled":true,"stock":"Synthetic Slide 100","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":2026}})",
        }) {
            sony2fuji::RenderParams gp{};
            gp.intent = sony2fuji::RenderIntent::Preview;
            gp.analog.filmPresent = true;
            gp.analog.filmEnabled = true;
            gp.analog.filmJson = grainJson;
            const auto gCpu = runCpu(scene, gp);
            sony2fuji::ImageData gGpu;
            check(sony2fuji::renderPhotoMetalWithOutcome(scene, sony2fuji::ColorSpace::sRGB, gp, 256, 192, gGpu).succeeded(),
                  "A4 grain Metal render ok");
            const double gMae = computeMae(gCpu, gGpu);
            std::cout << "A4 Grain CPU vs Metal MAE = " << gMae << "\n";
            check(gMae < 0.004, "A4 Grain CPU vs Metal MAE < 0.004");
        }

        // B&W isMono achromatic grain proof on Metal & CPU (R == G == B)
        {
            sony2fuji::RenderParams bwP{};
            bwP.intent = sony2fuji::RenderIntent::Preview;
            bwP.analog.filmPresent = true;
            bwP.analog.filmEnabled = true;
            bwP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic BW 400","format":"35mm","strength":1.0,"grain":{"enabled":true,"amount":1.2,"exposure_coupling":1.0,"seed":2026}})";
            const auto bwCpu = runCpu(scene, bwP);
            sony2fuji::ImageData bwGpu;
            check(sony2fuji::renderPhotoMetalWithOutcome(scene, sony2fuji::ColorSpace::sRGB, bwP, 256, 192, bwGpu).succeeded(),
                  "A4 BW grain Metal render ok");
            check(computeMae(bwCpu, bwGpu) < 0.004, "A4 BW Grain CPU vs Metal MAE < 0.004");
            double maxChDiff = 0.0;
            for (const auto& px : bwGpu.pixels) {
                maxChDiff = std::max(maxChDiff, static_cast<double>(std::max({std::abs(px.r - px.g), std::abs(px.g - px.b), std::abs(px.r - px.b)})));
            }
            std::cout << "A4 BW Metal max |R-G|/|G-B| = " << maxChDiff << "\n";
            check(maxChDiff < 1e-4, "A4 BW Metal grain remains strictly achromatic (R == G == B)");
        }
    }

    // 3. Export gate on Metal GPU must return GpuFailureKind::LicenseRequired (NO silent CPU fallback!).
    {
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, 1);
        }
        sony2fuji::RenderParams gatedP{};
        gatedP.intent = sony2fuji::RenderIntent::Final;
        gatedP.analog.filmPresent = true;
        gatedP.analog.filmEnabled = true;
        gatedP.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0})";

        sony2fuji::ImageData dst;
        const auto outcome = sony2fuji::renderPhotoMetalWithOutcome(
            scene, sony2fuji::ColorSpace::sRGB, gatedP,
            static_cast<uint32_t>(scene.width), static_cast<uint32_t>(scene.height), dst);
        check(!outcome.succeeded() && outcome.failure == sony2fuji::GpuFailureKind::LicenseRequired,
              "Metal gated Export returns GpuFailureKind::LicenseRequired");
        if (provider.set_max_unlocked_major) {
            provider.set_max_unlocked_major(provider.context, rawlab::analog::kAllMajorsUnlocked);
        }
    }

    // 4. Direct Metal ABI guards: struct_size, MTLBuffer.length lower bound, >16384 dimension cap (no ObjC crash),
    //    and out-of-place runFilmMetalImpl with {"enabled":false} writing exact neutral display output.
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        check(dev != nil && queue != nil, "Metal default device & queue available");
        if (dev && queue) {
            const int w = 16, h = 16;
            const size_t n = static_cast<size_t>(w * h);
            const size_t bytes = n * 3u * sizeof(float);
            id<MTLBuffer> linBuf = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            id<MTLBuffer> outBuf = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            id<MTLBuffer> tinyBuf = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
            auto* linPtr = static_cast<float*>(linBuf.contents);
            auto* outPtr = static_cast<float*>(outBuf.contents);
            for (size_t i = 0; i < n; ++i) {
                linPtr[i * 3 + 0] = 0.12f + 0.002f * static_cast<float>(i % 16);
                linPtr[i * 3 + 1] = 0.25f;
                linPtr[i * 3 + 2] = 0.60f;
                outPtr[i * 3 + 0] = -99.0f;
                outPtr[i * 3 + 1] = -99.0f;
                outPtr[i * 3 + 2] = -99.0f;
            }

            rawlab_analog_metal_view_v1 view{};
            view.struct_size = sizeof(view);
            view.mtl_device = (__bridge void*)dev;
            view.mtl_command_queue = (__bridge void*)queue;
            view.linear_in_buffer = (__bridge void*)linBuf;
            view.output_buffer = (__bridge void*)outBuf;
            view.width = w;
            view.height = h;

            rawlab_analog_diffusion_exec_v1 diffEx{};
            diffEx.struct_size = sizeof(diffEx);
            diffEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            diffEx.params_json = R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Light","intensity":1.0})";

            rawlab_analog_film_exec_v1 filmEx{};
            filmEx.struct_size = sizeof(filmEx);
            filmEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            filmEx.params_json = R"({"enabled":true,"stock":"Synthetic Neg 160","strength":1.0})";

            // struct_size checks
            auto badView = view;
            badView.struct_size = 4;
            check(rawlab::analog::runDiffusionMetalImpl(&badView, &diffEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal diffusion rejects invalid view struct_size");
            check(rawlab::analog::runFilmMetalImpl(&badView, &filmEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal film rejects invalid view struct_size");
            auto badDiffEx = diffEx;
            badDiffEx.struct_size = 4;
            check(rawlab::analog::runDiffusionMetalImpl(&view, &badDiffEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal diffusion rejects invalid exec struct_size");
            auto badFilmEx = filmEx;
            badFilmEx.struct_size = 4;
            check(rawlab::analog::runFilmMetalImpl(&view, &badFilmEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal film rejects invalid exec struct_size");

            // Undersized buffer length check
            auto smallView = view;
            smallView.linear_in_buffer = (__bridge void*)tinyBuf;
            check(rawlab::analog::runDiffusionMetalImpl(&smallView, &diffEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal diffusion rejects undersized linear_in_buffer");
            check(rawlab::analog::runFilmMetalImpl(&smallView, &filmEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal film rejects undersized linear_in_buffer");
            auto smallOutView = view;
            smallOutView.output_buffer = (__bridge void*)tinyBuf;
            check(rawlab::analog::runFilmMetalImpl(&smallOutView, &filmEx) == RAWLAB_ANALOG_INVALID_ARGUMENT,
                  "Metal film rejects undersized output_buffer");

            // Oversized single dimension (> 16384) returns UNAVAILABLE instead of throwing ObjC exception
            auto panoView = view;
            panoView.width = 20000;
            panoView.height = 4;
            check(rawlab::analog::runDiffusionMetalImpl(&panoView, &diffEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "Metal diffusion returns UNAVAILABLE when width > 16384");
            check(rawlab::analog::runFilmMetalImpl(&panoView, &filmEx) == RAWLAB_ANALOG_UNAVAILABLE,
                  "Metal film returns UNAVAILABLE when width > 16384");

            // Disabled film must populate outBuf matching CPU neutral mapping
            for (uint32_t isDisp : {0u, 1u}) {
                std::fill_n(outPtr, n * 3u, -99.0f);
                rawlab_analog_film_exec_v1 disEx{};
                disEx.struct_size = sizeof(disEx);
                disEx.purpose = RAWLAB_ANALOG_PURPOSE_EXPORT;
                disEx.is_display_input = isDisp;
                disEx.params_json = R"({"enabled":false})";
                check(rawlab::analog::runFilmMetalImpl(&view, &disEx) == RAWLAB_ANALOG_OK,
                      "Metal film enabled=false succeeds");

                std::vector<float> cpuOut(n * 3u, -99.0f);
                rawlab_analog_linear_view_v1 cpuIn{}, cpuOutV{};
                cpuIn.struct_size = sizeof(cpuIn);
                cpuIn.rgb = linPtr;
                cpuIn.width = w;
                cpuIn.height = h;
                cpuOutV = cpuIn;
                cpuOutV.rgb = cpuOut.data();
                check(rawlab::analog::runFilmCpuImpl(&cpuIn, &cpuOutV, &disEx) == RAWLAB_ANALOG_OK,
                      "CPU film enabled=false reference succeeds");

                double maxDiff = 0.0;
                for (size_t i = 0; i < n * 3u; ++i) {
                    maxDiff = std::max(maxDiff, std::abs(static_cast<double>(outPtr[i] - cpuOut[i])));
                }
                check(maxDiff < 1e-4, "Metal film enabled=false matches CPU neutral display (maxDiff=" + std::to_string(maxDiff) + ")");
            }
        }
    }

    if (gFailures == 0) {
        std::cout << "analog_engine_metal_parity_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
