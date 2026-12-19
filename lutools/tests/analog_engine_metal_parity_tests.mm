#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "export_gate.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "backends/gpu/common/photo_gpu.h"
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

    // 5. A3 Physical Negative Scan: non-diagonal RealDye 400 neutrality & black-floor,
    //    Auto-WB non-inversion (meadow/conifer/night/cast), controls sweep, Auto-WB decoupling,
    //    !hasExtScan fallback, adversarial dye matrix hardening, and B&W/Reversal parity.
    {
        auto renderScanPair = [&](const sony2fuji::ImageData& img, const std::string& filmJson,
                                  const char* label, sony2fuji::ImageData& outCpu, sony2fuji::ImageData& outGpu) {
            sony2fuji::RenderParams p{};
            p.intent = sony2fuji::RenderIntent::Preview;
            p.analog.filmPresent = true;
            p.analog.filmEnabled = true;
            p.analog.filmJson = filmJson;
            outCpu = runCpu(img, p);
            const auto out = sony2fuji::renderPhotoMetalWithOutcome(
                img, sony2fuji::ColorSpace::sRGB, p,
                static_cast<uint32_t>(img.width), static_cast<uint32_t>(img.height), outGpu);
            check(out.succeeded(), std::string(label) + " Metal render succeeded: " + out.message);
            const double mae = computeMae(outCpu, outGpu);
            std::cout << label << " CPU vs Metal MAE = " << mae << "\n";
            check(mae < 0.004, std::string(label) + " CPU vs Metal MAE < 0.004");
        };

        auto meanRegion = [](const sony2fuji::ImageData& img, int x0, int x1, int y0, int y1) {
            double sr = 0.0, sg = 0.0, sb = 0.0;
            int cnt = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const auto& px = img.at(x, y);
                    sr += px.r; sg += px.g; sb += px.b;
                    ++cnt;
                }
            }
            const double inv = 1.0 / static_cast<double>(std::max(1, cnt));
            return std::array<double, 3>{sr * inv, sg * inv, sb * inv};
        };

        // 5A. Neutral ramp on realistic asymmetric-D_min off-diagonal RealDye 400
        {
            const float rampVals[8] = {0.0f, 0.004f, 0.02f, 0.04f, 0.09f, 0.18f, 0.55f, 0.90f};
            sony2fuji::ImageData ramp(256, 128);
            for (int y = 0; y < ramp.height; ++y) {
                for (int x = 0; x < ramp.width; ++x) {
                    const float v = rampVals[std::min(7, x / 32)];
                    ramp.at(x, y) = {v, v, v};
                }
            }
            sony2fuji::ImageData rCpu, rGpu;
            renderScanPair(
                ramp,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{}})",
                "A3 RealDye 400 Neutral Ramp",
                rCpu, rGpu);

            double prevY = -1.0;
            for (int s = 0; s < 8; ++s) {
                const auto m = meanRegion(rGpu, s * 32 + 4, (s + 1) * 32 - 4, 16, 112);
                const double y = 0.2126 * m[0] + 0.7152 * m[1] + 0.0722 * m[2];
                const double spread = std::max({m[0], m[1], m[2]}) - std::min({m[0], m[1], m[2]});
                if (s == 0) {
                    check(std::max({m[0], m[1], m[2]}) < 0.015,
                          "A3 RealDye 400 pure black has zero maroon floor lift");
                } else if (s == 1) {
                    check(std::max({m[0], m[1], m[2]}) < 0.030 && spread < 0.025,
                          "A3 RealDye 400 0.004 near-black stays dark & neutral");
                } else {
                    check(spread < 0.040,
                          "A3 RealDye 400 neutral strip " + std::to_string(s) + " stays neutral (spread=" + std::to_string(spread) + ")");
                }
                if (s == 5) {
                    check(y > 0.36 && y < 0.54,
                          "A3 RealDye 400 18% mid-gray anchors near sRGB(0.18) (y=" + std::to_string(y) + ")");
                }
                if (s > 0) {
                    check(y >= prevY - 1e-4, "A3 RealDye 400 neutral ramp is monotonic");
                }
                prevY = y;
            }
            check(prevY > 0.75, "A3 RealDye 400 0.90 highlight retains bright headroom");
        }

        // 5B. Auto-WB non-inversion on sunlit meadow (p12), dark conifer (p06), night neon (p13), and genuine cast
        {
            // Sunlit yellow-green meadow (80% grass + 20% bright sky)
            sony2fuji::ImageData meadow(128, 128);
            for (int y = 0; y < 128; ++y) {
                for (int x = 0; x < 128; ++x) {
                    if (y < 26) {
                        meadow.at(x, y) = {0.48f, 0.50f, 0.53f};
                    } else {
                        const float mod = 0.90f + 0.20f * static_cast<float>((x + y) & 7) / 7.0f;
                        meadow.at(x, y) = {0.145f * mod, 0.195f * mod, 0.055f * mod};
                    }
                }
            }
            sony2fuji::ImageData mOffCpu, mOffGpu, mAwbCpu, mAwbGpu;
            renderScanPair(
                meadow,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"off"}})",
                "A3 Sunlit Meadow Off", mOffCpu, mOffGpu);
            renderScanPair(
                meadow,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 Sunlit Meadow Auto-WB", mAwbCpu, mAwbGpu);
            const auto grassOff = meanRegion(mOffGpu, 8, 120, 32, 120);
            const auto grassAwb = meanRegion(mAwbGpu, 8, 120, 32, 120);
            check(grassAwb[1] > grassAwb[0] && grassAwb[1] > grassAwb[2] + 0.08,
                  "A3 Sunlit Meadow Auto-WB preserves green grass without magenta flip");
            check((grassAwb[1] - grassAwb[0]) >= (grassOff[1] - grassOff[0]) - 0.035,
                  "A3 Sunlit Meadow Auto-WB does not crush green-red separation");

            // Dark conifer forest (85% deep green + 15% shaded bark)
            sony2fuji::ImageData conifer(128, 128);
            for (int y = 0; y < 128; ++y) {
                for (int x = 0; x < 128; ++x) {
                    if (x < 19) {
                        conifer.at(x, y) = {0.045f, 0.040f, 0.032f};
                    } else {
                        conifer.at(x, y) = {0.030f, 0.055f, 0.018f};
                    }
                }
            }
            sony2fuji::ImageData cCpu, cGpu;
            renderScanPair(
                conifer,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 Dark Conifer Auto-WB", cCpu, cGpu);
            const auto cMean = meanRegion(cGpu, 24, 120, 8, 120);
            check(cMean[1] > cMean[0] && cMean[1] > cMean[2],
                  "A3 Dark Conifer Auto-WB preserves deep green without magenta shift");

            // Night neon (88% dark 0.0025 sky + 12% bright neon)
            sony2fuji::ImageData night(128, 128);
            for (int y = 0; y < 128; ++y) {
                for (int x = 0; x < 128; ++x) {
                    if (y >= 112 && x < 96) {
                        if (x < 48) night.at(x, y) = {0.95f, 0.15f, 0.45f};
                        else night.at(x, y) = {0.10f, 0.80f, 0.95f};
                    } else {
                        night.at(x, y) = {0.0025f, 0.0025f, 0.0030f};
                    }
                }
            }
            sony2fuji::ImageData nOffCpu, nOffGpu, nAwbCpu, nAwbGpu;
            renderScanPair(
                night,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"off"}})",
                "A3 Night Neon Off", nOffCpu, nOffGpu);
            renderScanPair(
                night,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 Night Neon Auto-WB", nAwbCpu, nAwbGpu);
            const auto skyMean = meanRegion(nAwbGpu, 8, 120, 8, 96);
            check(std::max({skyMean[0], skyMean[1], skyMean[2]}) < 0.025,
                  "A3 Night Neon sky stays jet-dark with zero maroon lift");
            check(computeMae(nOffGpu, nAwbGpu) < 0.003,
                  "A3 Night Neon luma gate keeps Auto-WB neutral (no neon cast shift)");

            // Genuine mild fluorescent green cast on a neutral room scene (G/R = 1.11 < 1.14)
            sony2fuji::ImageData castScene(128, 128);
            for (int y = 0; y < 128; ++y) {
                for (int x = 0; x < 128; ++x) {
                    const float base = 0.14f + 0.22f * static_cast<float>(x) / 127.0f;
                    castScene.at(x, y) = {base * 0.95f, base * 1.07f, base * 0.94f};
                }
            }
            sony2fuji::ImageData kOffCpu, kOffGpu, kAwbCpu, kAwbGpu;
            renderScanPair(
                castScene,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"off"}})",
                "A3 Mild Cast Off", kOffCpu, kOffGpu);
            renderScanPair(
                castScene,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 Mild Cast Auto-WB", kAwbCpu, kAwbGpu);
            const auto mCastOff = meanRegion(kOffGpu, 16, 112, 16, 112);
            const auto mCastAwb = meanRegion(kAwbGpu, 16, 112, 16, 112);
            const double spOff = std::max({mCastOff[0], mCastOff[1], mCastOff[2]}) - std::min({mCastOff[0], mCastOff[1], mCastOff[2]});
            const double spAwb = std::max({mCastAwb[0], mCastAwb[1], mCastAwb[2]}) - std::min({mCastAwb[0], mCastAwb[1], mCastAwb[2]});
            check(spAwb < spOff - 0.008,
                  "A3 Auto-WB reduces genuine mild green cast on neutral scene (off=" + std::to_string(spOff) + ", awb=" + std::to_string(spAwb) + ")");
        }

        // 5C. Scan controls sweep + CMY/Exposure Auto-WB decoupling + !hasExtScan fallback + B&W/Reversal parity
        {
            sony2fuji::ImageData ctrlImg(128, 128);
            for (int y = 0; y < 128; ++y) {
                for (int x = 0; x < 128; ++x) {
                    if (x < 32) ctrlImg.at(x, y) = {0.0f, 0.0f, 0.0f};
                    else if (x < 96) ctrlImg.at(x, y) = {0.18f, 0.18f, 0.18f};
                    else ctrlImg.at(x, y) = {0.65f, 0.65f, 0.65f};
                }
            }
            sony2fuji::ImageData baseC, baseG, hiExpC, hiExpG, loExpC, loExpG, hiConC, hiConG, loConC, loConG;
            renderScanPair(ctrlImg, R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{}})", "A3 Ctrl Base", baseC, baseG);
            renderScanPair(ctrlImg, R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"exposure_ev":0.7}})", "A3 Ctrl Exp+0.7", hiExpC, hiExpG);
            renderScanPair(ctrlImg, R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"exposure_ev":-0.7}})", "A3 Ctrl Exp-0.7", loExpC, loExpG);
            renderScanPair(ctrlImg, R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"contrast":1.35}})", "A3 Ctrl Contrast 1.35", hiConC, hiConG);
            renderScanPair(ctrlImg, R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"contrast":0.75}})", "A3 Ctrl Contrast 0.75", loConC, loConG);

            const auto bMid = meanRegion(baseG, 40, 88, 16, 112);
            const auto hMid = meanRegion(hiExpG, 40, 88, 16, 112);
            const auto lMid = meanRegion(loExpG, 40, 88, 16, 112);
            const auto hBlk = meanRegion(hiExpG, 4, 28, 16, 112);
            check(hMid[1] > bMid[1] + 0.05 && lMid[1] < bMid[1] - 0.05, "A3 scan exposure_ev shifts mid-gray monotonically");
            check(std::max({hBlk[0], hBlk[1], hBlk[2]}) < 0.015, "A3 scan exposure_ev=+0.7 keeps black pinned at 0");
            const auto hcHi = meanRegion(hiConG, 100, 124, 16, 112);
            const auto lcHi = meanRegion(loConG, 100, 124, 16, 112);
            check(hcHi[1] > lcHi[1] + 0.04, "A3 scan contrast increases highlight-to-mid separation");

            // Wavelength + narrow/broad FWHM parity & neutrality
            for (const char* wlJson : {
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"red_nm":670,"bandwidth_nm":40}})",
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"bandwidth_nm":15}})",
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"bandwidth_nm":80}})",
            }) {
                sony2fuji::ImageData wC, wG;
                renderScanPair(ctrlImg, wlJson, "A3 Wavelength/FWHM", wC, wG);
                const auto wBlk = meanRegion(wG, 4, 28, 16, 112);
                const auto wMid = meanRegion(wG, 40, 88, 16, 112);
                check(std::max({wBlk[0], wBlk[1], wBlk[2]}) < 0.015, "A3 wavelength/FWHM preserves jet black");
                check(std::max({wMid[0], wMid[1], wMid[2]}) - std::min({wMid[0], wMid[1], wMid[2]}) < 0.06,
                      "A3 wavelength/FWHM stays well-balanced on mid-gray");
            }

            // CMY + Auto-WB decoupling (end-to-end Metal & CPU): cyan=+0.50 MUST NOT be fought by Auto-WB!
            sony2fuji::ImageData awbZeroC, awbZeroG, awbCyanC, awbCyanG, offCyanC, offCyanG;
            renderScanPair(
                ctrlImg,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast","cyan":0.0}})",
                "A3 Decouple AWB Cyan=0", awbZeroC, awbZeroG);
            renderScanPair(
                ctrlImg,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast","cyan":0.5}})",
                "A3 Decouple AWB Cyan=+0.5", awbCyanC, awbCyanG);
            renderScanPair(
                ctrlImg,
                R"({"enabled":true,"stock":"Synthetic RealDye 400","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"off","cyan":0.5}})",
                "A3 Decouple Off Cyan=+0.5", offCyanC, offCyanG);
            const auto zMid = meanRegion(awbZeroG, 40, 88, 16, 112);
            const auto cMid = meanRegion(awbCyanG, 40, 88, 16, 112);
            const auto oMid = meanRegion(offCyanG, 40, 88, 16, 112);
            check(cMid[0] < zMid[0] - 0.025 && cMid[1] > zMid[1] + 0.005 && cMid[2] > zMid[2] + 0.005,
                  "A3 CMY cyan=+0.5 applies full luma-neutral shift when Auto-WB is enabled");
            check(std::abs(cMid[0] - oMid[0]) < 0.005 && std::abs(cMid[1] - oMid[1]) < 0.005 && std::abs(cMid[2] - oMid[2]) < 0.005,
                  "A3 Auto-WB does not fight user cyan=+0.5 trim (matches auto_wb=off on neutral gray)");

            // Direct unit checks on buildNegativeScanKernelParams & solveSmallerCastAutoWbFromSamples
            const auto* store = rawlab::analog::loadAssetStore();
            check(store != nullptr, "loadAssetStore non-null for A3 kernel unit tests");
            if (store) {
                const auto* rdStock = store->findStock("Synthetic RealDye 400");
                check(rdStock != nullptr, "Synthetic RealDye 400 found");
                if (rdStock) {
                    const auto* rdExt = store->findStockExt(*rdStock);
                    const auto* rdLut = &store->stockLuts[rdStock->lutIndex];

                    rawlab::analog::ParsedNegativeScanParams pBase{};
                    pBase.autoWb = rawlab::analog::ScanAutoWbMode::SmallerCast;
                    auto pTrim = pBase;
                    pTrim.cyan = 0.50f;
                    pTrim.magenta = -0.35f;
                    pTrim.yellow = 0.40f;
                    pTrim.exposureEv = -1.50f;
                    auto pRed670 = pBase;
                    pRed670.redNm = 670.0f;

                    const auto kBase = rawlab::analog::buildNegativeScanKernelParams(*rdStock, rdExt, rdLut, &store->cctToCineon, pBase);
                    const auto kTrim = rawlab::analog::buildNegativeScanKernelParams(*rdStock, rdExt, rdLut, &store->cctToCineon, pTrim);
                    const auto kRed670 = rawlab::analog::buildNegativeScanKernelParams(*rdStock, rdExt, rdLut, &store->cctToCineon, pRed670);

                    for (int ch = 0; ch < 3; ++ch) {
                        check(std::abs(kBase.autoWbScanGainRgb[ch] - kTrim.autoWbScanGainRgb[ch]) < 1e-6f,
                              "autoWbScanGainRgb is strictly invariant to user CMY & exposure_ev");
                    }
                    check(std::abs(kBase.autoWbScanGainRgb[0] - kRed670.autoWbScanGainRgb[0]) > 1e-4f ||
                          std::abs(kBase.scanRow0[0] - kRed670.scanRow0[0]) > 1e-4f,
                          "scanner wavelength shift (red_nm=670) remains visible to Auto-WB sampling");

                    std::vector<rawlab::analog::Vec3> samples(64, {kBase.scanRow0[3] + 0.02f, kBase.scanRow1[3] + 0.03f, kBase.scanRow2[3] + 0.01f});
                    const auto gBase = rawlab::analog::solveSmallerCastAutoWbFromSamples(samples.data(), 64, kBase);
                    const auto gTrim = rawlab::analog::solveSmallerCastAutoWbFromSamples(samples.data(), 64, kTrim);
                    check(std::abs(gBase.r - gTrim.r) < 1e-6f && std::abs(gBase.g - gTrim.g) < 1e-6f && std::abs(gBase.b - gTrim.b) < 1e-6f,
                          "solveSmallerCastAutoWbFromSamples returns identical gains regardless of user CMY/exposure_ev");

                    // !hasExtScan fallback (A4-only pack) with nullptr stockLut AND with real stockLut + useCctToCineon=true + baseEv!=0
                    rawlab::analog::StockExtData zeroExt{};
                    zeroExt.valid = true;
                    const auto kNullLut = rawlab::analog::buildNegativeScanKernelParams(*rdStock, &zeroExt, nullptr, nullptr, pBase);
                    check(std::isfinite(kNullLut.invGammaHiContrast[0]) && kNullLut.invGammaHiContrast[0] > 0.1f &&
                          std::isfinite(kNullLut.blackFloorRgb[0]),
                          "!hasExtScan fallback handles nullptr stockLut cleanly");

                    rawlab::analog::StockEntry c2cStock = *rdStock;
                    c2cStock.useCctToCineon = true;
                    c2cStock.baseEv = 0.5f;
                    const auto kC2c = rawlab::analog::buildNegativeScanKernelParams(c2cStock, &zeroExt, rdLut, nullptr, pBase);
                    const float rs0 = kC2c.scanRow0[0] + kC2c.scanRow0[1] + kC2c.scanRow0[2];
                    const float rs1 = kC2c.scanRow1[0] + kC2c.scanRow1[1] + kC2c.scanRow1[2];
                    const float rs2 = kC2c.scanRow2[0] + kC2c.scanRow2[1] + kC2c.scanRow2[2];
                    check(std::abs(rs0 - 1.0f) < 1e-4f && std::abs(rs1 - 1.0f) < 1e-4f && std::abs(rs2 - 1.0f) < 1e-4f,
                          "!hasExtScan + useCctToCineon + baseEv!=0 produces unit row-sum matrix");

                    // Adversarial malformed dye matrix (negative/zero dyes) -> safe identity row-sum fallback
                    rawlab::analog::StockExtData badExt = *rdExt;
                    badExt.dyeC41.fill(0.0f);
                    badExt.dyeM41.fill(-2.0f);
                    badExt.dyeY41.fill(0.0f);
                    auto pAdv = pBase;
                    pAdv.redNm = 685.0f;
                    pAdv.bandwidthNm = 15.0f;
                    const auto kBad = rawlab::analog::buildNegativeScanKernelParams(*rdStock, &badExt, rdLut, nullptr, pAdv);
                    const float brs0 = kBad.scanRow0[0] + kBad.scanRow0[1] + kBad.scanRow0[2];
                    const float brs1 = kBad.scanRow1[0] + kBad.scanRow1[1] + kBad.scanRow1[2];
                    const float brs2 = kBad.scanRow2[0] + kBad.scanRow2[1] + kBad.scanRow2[2];
                    check(std::isfinite(brs0) && std::abs(brs0 - 1.0f) < 1e-4f &&
                          std::isfinite(brs1) && std::abs(brs1 - 1.0f) < 1e-4f &&
                          std::isfinite(brs2) && std::abs(brs2 - 1.0f) < 1e-4f,
                          "Adversarial malformed dye spectra falls back to finite unit row-sum matrix");

                    // Non-monotonic red toe bump (800T unbacked pattern: c(0.003) > c(0.0))
                    rawlab::analog::StockExtData bumpExt = *rdExt;
                    bumpExt.scanBlackNormD = {0.145f, 0.095f, 0.110f};
                    bumpExt.scanGrayNormD = {0.480f, 0.440f, 0.460f};
                    const auto kBump = rawlab::analog::buildNegativeScanKernelParams(*rdStock, &bumpExt, rdLut, nullptr, pBase);
                    const auto pxBump = rawlab::analog::evalNegativeScanNormalizedDensity({0.145f, 0.095f, 0.110f}, kBump);
                    check(pxBump.r < 0.005f && pxBump.g < 0.005f && pxBump.b < 0.005f,
                          "Per-channel blackFloorRgb zeroes non-monotonic red toe bump (zero maroon lift)");
                }
            }

            // End-to-end A4-only !hasExtScan (Synthetic Neg 160, useC2C=true), B&W achromatic, and Reversal Negative Scan parity
            sony2fuji::ImageData c2cC, c2cG, bwScanC, bwScanG, slideScanC, slideScanG;
            renderScanPair(
                scene,
                R"({"enabled":true,"stock":"Synthetic Neg 160","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 A4-Only Fallback (Neg 160 useC2C)", c2cC, c2cG);
            renderScanPair(
                scene,
                R"({"enabled":true,"stock":"Synthetic BW 400","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast","cyan":0.3,"contrast":1.15}})",
                "A3 B&W Negative Scan", bwScanC, bwScanG);
            double maxBwDiff = 0.0;
            for (const auto& px : bwScanG.pixels) {
                maxBwDiff = std::max(maxBwDiff, static_cast<double>(std::max({std::abs(px.r - px.g), std::abs(px.g - px.b), std::abs(px.r - px.b)})));
            }
            check(maxBwDiff < 1e-4, "A3 B&W Negative Scan Metal output stays strictly achromatic (R == G == B)");
            renderScanPair(
                scene,
                R"({"enabled":true,"stock":"Synthetic Slide 100","format":"35mm","strength":1.0,"output_mode":"negative_scan","negative_scan":{"auto_wb":"smaller_cast"}})",
                "A3 Reversal Negative Scan", slideScanC, slideScanG);
        }
    }

    // 6. A2 Layer-by-Layer Spatial Effects + <=3 Full-Res Texture Pool + <=2048px Unified Spatial Canvas
    //    + Odd-Dimension Parity + RAW Shooting WB Pass-Through + Legacy BASE_SIZE ABI Gating.
    {
        // 6A. Full A2 spatial stack (u'v' + MTF + Halation + Grain + DIR + Half-res Acutance Ringing)
        //     on odd dimensions 257x193 + fullResTexCount <= 3 verification.
        {
            const auto oddScene = makeHighDrScene(257, 193);
            sony2fuji::RenderParams p{};
            p.intent = sony2fuji::RenderIntent::Preview;
            p.analog.filmPresent = true;
            p.analog.filmEnabled = true;
            p.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","format":"35mm","strength":1.0,"halation":{"enabled":true,"amount":0.8,"threshold_ev":1.0,"radius_scale":1.0},"grain":{"enabled":true,"amount":1.0,"exposure_coupling":1.0,"seed":1337},"acutance":{"enabled":true,"amount":0.4,"radius":1.5,"ringing":0.35}})";
            const auto oddCpu = runCpu(oddScene, p);
            sony2fuji::ImageData oddGpu;
            const auto out = sony2fuji::renderPhotoMetalWithOutcome(
                oddScene, sony2fuji::ColorSpace::sRGB, p, 257, 193, oddGpu);
            check(out.succeeded(), "A2 odd-dim 257x193 Metal render succeeded: " + out.message);
            const double oddMae = computeMae(oddCpu, oddGpu);
            const int fullResTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
            std::cout << "A2 Odd-Dim 257x193 CPU vs Metal MAE = " << oddMae << " (fullResTex=" << fullResTex << ")\n";
            check(oddMae < 0.004, "A2 Odd-Dim 257x193 CPU vs Metal MAE < 0.004");
            check(fullResTex >= 2 && fullResTex <= 3, "A2 Metal full-res RGBA32F pool strictly <= 3 (got " + std::to_string(fullResTex) + ")");
        }

        // 6B. Real <=2048px unified spatial canvas (div > 1) on wide 2100x128 parity + 2560x1700 Metal canvas check.
        {
            const auto wideStrip = makeHighDrScene(2100, 128);
            sony2fuji::RenderParams p{};
            p.intent = sony2fuji::RenderIntent::Preview;
            p.analog.filmPresent = true;
            p.analog.filmEnabled = true;
            p.analog.filmJson = R"({"enabled":true,"stock":"Synthetic Neg 800","print_profile":"auto","format":"35mm","strength":1.0,"halation":{"enabled":true,"amount":1.0,"threshold_ev":0.8,"radius_scale":1.0}})";
            const auto wideCpu = runCpu(wideStrip, p);
            const int cpuCanvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
            sony2fuji::ImageData wideGpu;
            const auto out = sony2fuji::renderPhotoMetalWithOutcome(
                wideStrip, sony2fuji::ColorSpace::sRGB, p, 2100, 128, wideGpu);
            check(out.succeeded(), "A2 2100x128 unified canvas Metal render succeeded: " + out.message);
            const int gpuCanvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
            const int fullResTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
            const double wideMae = computeMae(wideCpu, wideGpu);
            std::cout << "A2 Unified Canvas 2100x128 CPU vs Metal MAE = " << wideMae
                      << " (cpuCanvasMax=" << cpuCanvasMax << ", gpuCanvasMax=" << gpuCanvasMax << ", fullResTex=" << fullResTex << ")\n";
            check(wideMae < 0.004, "A2 Unified Canvas 2100x128 CPU vs Metal MAE < 0.004");
            check(cpuCanvasMax > 0 && cpuCanvasMax <= rawlab::analog::kUnifiedSpatialCanvasPx,
                  "A2 CPU halation canvas max dim <= 2048");
            check(gpuCanvasMax == cpuCanvasMax && gpuCanvasMax == 1050,
                  "A2 Metal halation canvas max dim == 1050 (div=2 on 2100px)");
            check(fullResTex <= 3, "A2 Metal full-res RGBA32F pool <= 3 on 2100x128");

            // Also verify 2560x1700 on Metal GPU directly (div=2 -> maxDim=1280 <= 2048, fullResTex <= 3)
            const auto hiRes = makeHighDrScene(2560, 1700);
            sony2fuji::ImageData hiOut;
            const auto hiResStatus = sony2fuji::renderPhotoMetalWithOutcome(
                hiRes, sony2fuji::ColorSpace::sRGB, p, 2560, 1700, hiOut);
            check(hiResStatus.succeeded(), "A2 2560x1700 Metal render succeeded");
            const int hiCanvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
            const int hiFullTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
            std::cout << "A2 2560x1700 Metal halationCanvasMaxDim=" << hiCanvasMax << " fullResTex=" << hiFullTex << "\n";
            check(hiCanvasMax == 1280 && hiCanvasMax <= rawlab::analog::kUnifiedSpatialCanvasPx,
                  "A2 2560x1700 Metal halation canvas downscales to 1280 <= 2048");
            check(hiFullTex <= 3, "A2 2560x1700 Metal full-res RGBA32F pool <= 3");
        }

        // 6C. RAW Shooting WB pass-through: default white_balanced zero-shift, opt-in as_shot miredSlope parity
        //     with zero synthetic tint shift, B&W invariance, and legacy BASE_SIZE ABI gating.
        {
            sony2fuji::ImageData midPatch(64, 64);
            for (auto& px : midPatch.pixels) px = {0.22f, 0.22f, 0.22f};

            auto runWithWb = [&](const char* stockName, const char* illumJsonField, bool hasWb, float tempK, float tint,
                                 sony2fuji::ImageData& outCpu, sony2fuji::ImageData& outGpu) {
                sony2fuji::RenderParams p{};
                p.intent = sony2fuji::RenderIntent::Preview;
                p.analog.filmPresent = true;
                p.analog.filmEnabled = true;
                p.analog.filmJson = std::string(R"({"enabled":true,"stock":")") + stockName +
                    R"(","print_profile":"auto","format":"35mm","strength":1.0)" + illumJsonField + "}";
                p.analog.hasRawShootingWb = hasWb;
                p.analog.rawShootingTemp = tempK;
                p.analog.rawShootingTint = tint;
                outCpu = runCpu(midPatch, p);
                const auto st = sony2fuji::renderPhotoMetalWithOutcome(
                    midPatch, sony2fuji::ColorSpace::sRGB, p, 64, 64, outGpu);
                check(st.succeeded(), std::string("RAW WB Metal render ok for ") + stockName);
                check(computeMae(outCpu, outGpu) < 0.004, std::string("RAW WB CPU vs Metal MAE < 0.004 for ") + stockName);
            };

            // (a) Default white_balanced mode: has_raw_shooting_wb=1 at 2850K tint=+25 produces EXACT zero shift vs has_raw_shooting_wb=0
            sony2fuji::ImageData defNoWbC, defNoWbG, defWithWbC, defWithWbG, expWbC, expWbG;
            runWithWb("Synthetic Neg 400", "", false, 5500.0f, 0.0f, defNoWbC, defNoWbG);
            runWithWb("Synthetic Neg 400", "", true, 2850.0f, 25.0f, defWithWbC, defWithWbG);
            runWithWb("Synthetic Neg 400", R"(,"scene_illuminant":"white_balanced")", true, 2850.0f, 25.0f, expWbC, expWbG);
            check(computeMae(defNoWbC, defWithWbC) < 1e-6, "A2 default camera-WB CPU produces exact zero shift at 2850K/+25 tint");
            check(computeMae(defNoWbG, defWithWbG) < 1e-6, "A2 default camera-WB Metal produces exact zero shift at 2850K/+25 tint");
            check(computeMae(defNoWbG, expWbG) < 1e-6, "A2 explicit white_balanced Metal produces exact zero shift at 2850K/+25 tint");

            // (b) Explicit scene_illuminant="as_shot" exercises physical miredSlope identically across CPU & Metal with zero tint shift
            sony2fuji::ImageData cDayC, cDayG, cTungC, cTungG, cTungTintC, cTungTintG, cCoolC, cCoolG;
            runWithWb("Synthetic Neg 400", R"(,"scene_illuminant":"as_shot")", true, 5500.0f, 0.0f, cDayC, cDayG);
            runWithWb("Synthetic Neg 400", R"(,"scene_illuminant":"as_shot")", true, 2800.0f, 0.0f, cTungC, cTungG);
            runWithWb("Synthetic Neg 400", R"(,"scene_illuminant":"as_shot")", true, 2800.0f, 25.0f, cTungTintC, cTungTintG);
            runWithWb("Synthetic Neg 400", R"(,"scene_illuminant":"as_shot")", true, 9000.0f, 0.0f, cCoolC, cCoolG);
            const auto& dPx = cDayG.at(32, 32);
            const auto& tPx = cTungG.at(32, 32);
            const auto& kPx = cCoolG.at(32, 32);
            const float rgDay = dPx.r / std::max(dPx.g, 1e-4f);
            const float rgTung = tPx.r / std::max(tPx.g, 1e-4f);
            const float rgCool = kPx.r / std::max(kPx.g, 1e-4f);
            std::cout << "A2 RAW WB (as_shot) R/G ratio: 2800K=" << rgTung << " 5500K=" << rgDay << " 9000K=" << rgCool << "\n";
            check(rgTung > rgDay + 0.004f, "A2 as_shot 2800K tungsten shifts color film warmer than 5500K");
            check(rgCool < rgDay - 0.0015f, "A2 as_shot 9000K shade shifts color film cooler than 5500K");
            check(computeMae(cTungC, cTungTintC) < 1e-6, "A2 as_shot CPU tint=+25 introduces zero synthetic magenta shift");
            check(computeMae(cTungG, cTungTintG) < 1e-6, "A2 as_shot Metal tint=+25 introduces zero synthetic magenta shift");

            sony2fuji::ImageData bwDayC, bwDayG, bwTungC, bwTungG;
            runWithWb("Synthetic BW 400", R"(,"scene_illuminant":"as_shot")", true, 5500.0f, 0.0f, bwDayC, bwDayG);
            runWithWb("Synthetic BW 400", R"(,"scene_illuminant":"as_shot")", true, 2800.0f, 25.0f, bwTungC, bwTungG);
            check(computeMae(bwDayG, bwTungG) < 1e-5, "A2 as_shot RAW WB produces strictly zero shift on B&W stocks");
            const auto& bwPx = bwTungG.at(32, 32);
            check(std::max({std::abs(bwPx.r - bwPx.g), std::abs(bwPx.g - bwPx.b)}) < 1e-4f,
                  "A2 B&W with RAW WB stays strictly achromatic");

            // Legacy ABI struct_size == RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE must succeed and ignore RAW WB tail even with as_shot
            @autoreleasepool {
                id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
                id<MTLCommandQueue> queue = [dev newCommandQueue];
                if (dev && queue) {
                    const int w = 16, h = 16;
                    const size_t n = static_cast<size_t>(w * h);
                    std::vector<float> lin(n * 3u, 0.22f);
                    std::vector<float> cpuBase(n * 3u, 0.0f), cpuNoWb(n * 3u, 0.0f);
                    rawlab_analog_linear_view_v1 cvIn{}, cvOut1{}, cvOut2{};
                    cvIn.struct_size = sizeof(cvIn); cvIn.rgb = lin.data(); cvIn.width = w; cvIn.height = h;
                    cvOut1 = cvIn; cvOut1.rgb = cpuBase.data();
                    cvOut2 = cvIn; cvOut2.rgb = cpuNoWb.data();

                    rawlab_analog_film_exec_v1 exLegacy{};
                    exLegacy.struct_size = RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE;
                    exLegacy.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
                    exLegacy.params_json = R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","strength":1.0,"scene_illuminant":"as_shot"})";
                    exLegacy.strength_override = -1.0f;
                    exLegacy.has_raw_shooting_wb = 1u;
                    exLegacy.raw_shooting_temp = 2800.0f;

                    rawlab_analog_film_exec_v1 exNoWb = exLegacy;
                    exNoWb.struct_size = sizeof(exNoWb);
                    exNoWb.has_raw_shooting_wb = 0u;

                    check(rawlab::analog::runFilmCpuImpl(&cvIn, &cvOut1, &exLegacy) == RAWLAB_ANALOG_OK,
                          "CPU accepts legacy RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE");
                    check(rawlab::analog::runFilmCpuImpl(&cvIn, &cvOut2, &exNoWb) == RAWLAB_ANALOG_OK,
                          "CPU accepts full struct_size with has_raw_shooting_wb=0");
                    double maxAbiDiff = 0.0;
                    for (size_t i = 0; i < n * 3u; ++i) {
                        maxAbiDiff = std::max(maxAbiDiff, std::abs(static_cast<double>(cpuBase[i] - cpuNoWb[i])));
                    }
                    check(maxAbiDiff < 1e-5, "CPU ignores RAW WB tail when struct_size == BASE_SIZE");

                    id<MTLBuffer> linBuf = [dev newBufferWithBytes:lin.data() length:n * 3u * sizeof(float) options:MTLResourceStorageModeShared];
                    id<MTLBuffer> outBuf = [dev newBufferWithLength:n * 3u * sizeof(float) options:MTLResourceStorageModeShared];
                    rawlab_analog_metal_view_v1 mv{};
                    mv.struct_size = sizeof(mv);
                    mv.mtl_device = (__bridge void*)dev;
                    mv.mtl_command_queue = (__bridge void*)queue;
                    mv.linear_in_buffer = (__bridge void*)linBuf;
                    mv.output_buffer = (__bridge void*)outBuf;
                    mv.width = w;
                    mv.height = h;
                    check(rawlab::analog::runFilmMetalImpl(&mv, &exLegacy) == RAWLAB_ANALOG_OK,
                          "Metal accepts legacy RAWLAB_ANALOG_FILM_EXEC_V1_BASE_SIZE");
                    const auto* mPtr = static_cast<const float*>(outBuf.contents);
                    double maxMtlAbiDiff = 0.0;
                    for (size_t i = 0; i < n * 3u; ++i) {
                        maxMtlAbiDiff = std::max(maxMtlAbiDiff, std::abs(static_cast<double>(mPtr[i] - cpuNoWb[i])));
                    }
                    check(maxMtlAbiDiff < 0.004, "Metal ignores RAW WB tail when struct_size == BASE_SIZE");
                }
            }
        }
    }

    if (gFailures == 0) {
        std::cout << "analog_engine_metal_parity_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
