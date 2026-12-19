// Viewport (ROI) parity on Metal. The reference is the CPU render of the whole frame, cropped to a viewport; the
// candidate is a Metal render of only that viewport, padded by the engine's ROI halo, with the view's ROI fields set.

#include "analog_engine.h"
#include "analog_engine_entry.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "domain/recipe/analog_internal.h"
#include "analog_synthetic_assets.h"

#import <Metal/Metal.h>

#include <algorithm>
#include <cmath>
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

constexpr double kMetalParityTolerance = 0.004;
constexpr double kDiffusionViewportMaxAbs = 0.04;
constexpr double kDiffusionViewportMae = 0.006;

constexpr int kFullW = 1536;
constexpr int kFullH = 1024;
constexpr float kFocal35mm = 50.0f;

constexpr const char* kDiffusionJson =
    R"({"enabled":true,"family":"Synthetic Diffusion","preset":"Wide","intensity":1.4,"edge_mode":"vignette",)"
    R"("highlight_boost_ev":1.0,"highlight_recovery":{"enabled":true,"radius":6,"saturation":1.5,"clip_start":1.0}})";
constexpr const char* kFilmJson =
    R"({"enabled":true,"stock":"Synthetic Neg 160","print_profile":"auto","format":"35mm","strength":1.0,)"
    R"("halation":{"enabled":true,"amount":0.7,"threshold_ev":1.2,"radius_scale":1.0,"amber_ratio":0.28},)"
    R"("grain":{"enabled":true,"amount":1.5,"exposure_coupling":1.0,"seed":4242}})";

struct PixelRect {
    int x0 = 0;
    int y0 = 0;
    int w = 0;
    int h = 0;
};

const PixelRect kViewports[] = {
    {640, 416, 256, 192},  // interior: padded buffer has interior edges on both axes
    {0, 0, 256, 192},      // top-left corner: real frame edges (vignette) inside the padded buffer
    {901, 613, 211, 157},  // odd size and offset
};

std::string describe(const PixelRect& r) {
    return std::to_string(r.w) + "x" + std::to_string(r.h) + "+" + std::to_string(r.x0) + "+" + std::to_string(r.y0);
}

std::vector<float> makeScene() {
    std::vector<float> rgb(static_cast<size_t>(kFullW) * kFullH * 3u);
    const float discs[4][5] = {
        {0.45f, 0.48f, 0.0016f, 14.0f, 9.0f},
        {0.63f, 0.52f, 0.0009f, 6.0f, 11.0f},
        {0.05f, 0.06f, 0.0012f, 10.0f, 8.0f},
        {0.92f, 0.90f, 0.0010f, 9.0f, 12.0f},
    };
    for (int y = 0; y < kFullH; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(kFullH - 1);
        for (int x = 0; x < kFullW; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(kFullW - 1);
            const float texture = 0.04f * std::sin(0.37f * static_cast<float>(x)) * std::cos(0.23f * static_cast<float>(y));
            float r = 0.03f + 0.60f * u + texture;
            float g = 0.05f + 0.45f * (1.0f - v) + texture;
            float b = 0.03f + 0.35f * u * v;
            for (const auto& d : discs) {
                const float dx = u - d[0];
                const float dy = v - d[1];
                if (dx * dx + dy * dy < d[2]) {
                    r += d[3];
                    g += d[4];
                    b += 0.5f * d[4];
                }
            }
            const size_t idx = (static_cast<size_t>(y) * kFullW + x) * 3u;
            rgb[idx + 0] = r;
            rgb[idx + 1] = g;
            rgb[idx + 2] = b;
        }
    }
    return rgb;
}

std::vector<float> crop(const std::vector<float>& src, int srcW, const PixelRect& r) {
    std::vector<float> out(static_cast<size_t>(r.w) * r.h * 3u);
    for (int y = 0; y < r.h; ++y) {
        const size_t srcOff = (static_cast<size_t>(r.y0 + y) * srcW + r.x0) * 3u;
        const size_t dstOff = static_cast<size_t>(y) * r.w * 3u;
        std::copy_n(src.data() + srcOff, static_cast<size_t>(r.w) * 3u, out.data() + dstOff);
    }
    return out;
}

struct Diff {
    double mae = 0.0;
    double maxAbs = 0.0;
};

Diff compare(const std::vector<float>& a, const std::vector<float>& b) {
    Diff d{};
    if (a.size() != b.size() || a.empty()) return d;
    double sum = 0.0, maxAbs = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double e = std::abs(static_cast<double>(a[i]) - static_cast<double>(b[i]));
        sum += e;
        maxAbs = std::max(maxAbs, e);
    }
    d.mae = sum / static_cast<double>(a.size());
    d.maxAbs = maxAbs;
    return d;
}

std::ostream& operator<<(std::ostream& os, const Diff& d) {
    return os << "MAE=" << d.mae << " max=" << d.maxAbs;
}

struct Stages {
    const char* diffusion = nullptr;
    const char* film = nullptr;
};

template <class View, class RunDiffusion, class RunFilm>
bool runStages(View& view, View& outView, const Stages& stages, RunDiffusion runDiffusion, RunFilm runFilm) {
    rawlab_analog_diffusion_exec_v1 dEx{};
    dEx.struct_size = sizeof(dEx);
    dEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
    dEx.params_json = stages.diffusion;
    dEx.exif_focal_35mm = kFocal35mm;
    rawlab_analog_film_exec_v1 fEx{};
    fEx.struct_size = sizeof(fEx);
    fEx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
    fEx.params_json = stages.film ? stages.film : R"({"enabled":false})";
    fEx.strength_override = -1.0f;
    if (stages.diffusion && runDiffusion(view, dEx) != RAWLAB_ANALOG_OK) return false;
    return runFilm(view, outView, fEx) == RAWLAB_ANALOG_OK;
}

template <class View>
void setRoi(View& view, const PixelRect& rect, bool roiActive) {
    view.width = rect.w;
    view.height = rect.h;
    view.full_width = roiActive ? kFullW : rect.w;
    view.full_height = roiActive ? kFullH : rect.h;
    if (roiActive) {
        view.roi_x0 = rect.x0;
        view.roi_y0 = rect.y0;
        view.roi_span_x = rect.w;
        view.roi_span_y = rect.h;
        view.roi_active = 1;
    }
}

std::vector<float> renderCpu(const rawlab_analog_v1& provider, const std::vector<float>& scene, const PixelRect& rect,
                             bool roiActive, const Stages& stages) {
    std::vector<float> lin = crop(scene, kFullW, rect);
    std::vector<float> out(lin.size(), 0.0f);
    rawlab_analog_linear_view_v1 in{};
    in.struct_size = sizeof(in);
    in.rgb = lin.data();
    setRoi(in, rect, roiActive);
    rawlab_analog_linear_view_v1 outView = in;
    outView.rgb = out.data();
    const bool ok = runStages(
        in, outView, stages,
        [&](rawlab_analog_linear_view_v1& v, const rawlab_analog_diffusion_exec_v1& e) {
            return provider.run_diffusion_cpu(provider.context, &v, &e);
        },
        [&](rawlab_analog_linear_view_v1& v, rawlab_analog_linear_view_v1& o, const rawlab_analog_film_exec_v1& e) {
            return provider.run_film_cpu(provider.context, &v, &o, &e);
        });
    check(ok, "CPU render succeeds on " + describe(rect));
    return out;
}

std::vector<float> renderMetal(const rawlab_analog_v1& provider, id<MTLDevice> dev, id<MTLCommandQueue> queue,
                               const std::vector<float>& scene, const PixelRect& rect, bool roiActive,
                               const Stages& stages) {
    const std::vector<float> src = crop(scene, kFullW, rect);
    const NSUInteger bytes = static_cast<NSUInteger>(src.size() * sizeof(float));
    id<MTLBuffer> linBuf = [dev newBufferWithBytes:src.data() length:bytes options:MTLResourceStorageModeShared];
    id<MTLBuffer> outBuf = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
    if (!linBuf || !outBuf) {
        check(false, "Metal buffers allocated");
        return {};
    }
    rawlab_analog_metal_view_v1 view{};
    view.struct_size = sizeof(view);
    view.mtl_device = (__bridge void*)dev;
    view.mtl_command_queue = (__bridge void*)queue;
    view.linear_in_buffer = (__bridge void*)linBuf;
    view.output_buffer = (__bridge void*)outBuf;
    setRoi(view, rect, roiActive);
    const bool ok = runStages(
        view, view, stages,
        [&](rawlab_analog_metal_view_v1& v, const rawlab_analog_diffusion_exec_v1& e) {
            return provider.run_diffusion_metal(provider.context, &v, &e);
        },
        [&](rawlab_analog_metal_view_v1& v, rawlab_analog_metal_view_v1&, const rawlab_analog_film_exec_v1& e) {
            return provider.run_film_metal(provider.context, &v, &e);
        });
    check(ok, "Metal render succeeds on " + describe(rect));
    const auto* outPtr = static_cast<const float*>(outBuf.contents);
    return std::vector<float>(outPtr, outPtr + src.size());
}

int engineHaloPx(const Stages& stages) {
    sony2fuji::AnalogOptions options;
    options.diffusionPresent = stages.diffusion != nullptr;
    options.diffusionEnabled = stages.diffusion != nullptr;
    options.diffusionJson = stages.diffusion ? stages.diffusion : "";
    options.filmPresent = stages.film != nullptr;
    options.filmEnabled = stages.film != nullptr;
    options.filmJson = stages.film ? stages.film : "";
    return sony2fuji::analogRoiHaloPx(options, kFullW, kFullH, kFocal35mm, RAWLAB_ANALOG_PURPOSE_PREVIEW);
}

PixelRect padClipped(const PixelRect& viewport, int halo) {
    PixelRect r{};
    r.x0 = std::max(0, viewport.x0 - halo);
    r.y0 = std::max(0, viewport.y0 - halo);
    r.w = std::min(kFullW, viewport.x0 + viewport.w + halo) - r.x0;
    r.h = std::min(kFullH, viewport.y0 + viewport.h + halo) - r.y0;
    return r;
}

void checkStages(const rawlab_analog_v1& provider, id<MTLDevice> dev, id<MTLCommandQueue> queue,
                 const std::vector<float>& scene, const char* label, const Stages& stages) {
    const int halo = engineHaloPx(stages);
    std::cout << label << ": engine ROI halo = " << halo << " px\n";
    check(halo > 0, std::string(label) + ": engine reports a ROI halo");

    const PixelRect frame{0, 0, kFullW, kFullH};
    const auto cpuFull = renderCpu(provider, scene, frame, false, stages);
    const auto metalFull = renderMetal(provider, dev, queue, scene, frame, false, stages);
    for (const PixelRect& vp : kViewports) {
        const PixelRect padded = padClipped(vp, halo);
        const PixelRect inPadded{vp.x0 - padded.x0, vp.y0 - padded.y0, vp.w, vp.h};
        const std::string where = std::string(label) + " viewport " + describe(vp) + " (padded " + describe(padded) + ")";
        check(padded.w < kFullW || padded.h < kFullH, where + ": the padded viewport is not the whole frame");

        const auto cpuCrop = crop(cpuFull, kFullW, vp);
        const auto metalRoi = crop(renderMetal(provider, dev, queue, scene, padded, true, stages), padded.w, inPadded);
        const auto cpuRoi = crop(renderCpu(provider, scene, padded, true, stages), padded.w, inPadded);
        const Diff wholeFrame = compare(cpuCrop, crop(metalFull, kFullW, vp));
        const Diff metalVsWhole = compare(cpuCrop, metalRoi);
        const Diff cpuVsWhole = compare(cpuCrop, cpuRoi);
        const Diff metalVsCpuRoi = compare(cpuRoi, metalRoi);
        std::cout << "  " << describe(vp) << " padded " << describe(padded) << ": whole-frame CPU vs Metal "
                  << wholeFrame << " | CPU whole vs Metal ROI " << metalVsWhole << " | CPU whole vs CPU ROI "
                  << cpuVsWhole << " | CPU ROI vs Metal ROI " << metalVsCpuRoi << "\n";

        check(metalVsCpuRoi.maxAbs <= kMetalParityTolerance,
              where + ": Metal ROI render matches the CPU ROI render (max abs " + std::to_string(metalVsCpuRoi.maxAbs) +
                  ")");
        if (stages.diffusion) {
            for (const auto& [who, d] : {std::pair<const char*, Diff>{"CPU", cpuVsWhole}, {"Metal", metalVsWhole}}) {
                check(d.maxAbs <= kDiffusionViewportMaxAbs && d.mae <= kDiffusionViewportMae,
                      where + ": " + who + " ROI render vs whole-frame CPU crop (max abs " + std::to_string(d.maxAbs) +
                          ", MAE " + std::to_string(d.mae) + ") within max " + std::to_string(kDiffusionViewportMaxAbs) +
                          " / MAE " + std::to_string(kDiffusionViewportMae));
            }
            const PixelRect bare = padClipped(vp, 0);
            const Diff noHalo = compare(cpuCrop, renderMetal(provider, dev, queue, scene, bare, true, stages));
            std::cout << "    without halo: CPU whole vs Metal ROI " << noHalo << "\n";
            check(noHalo.maxAbs > metalVsWhole.maxAbs * 2.0 || noHalo.mae > metalVsWhole.mae * 2.0,
                  where + ": without the halo the Metal ROI render degrades significantly (max abs " +
                      std::to_string(noHalo.maxAbs) + ", MAE " + std::to_string(noHalo.mae) + ")");
        } else {
            check(metalVsWhole.maxAbs <= kMetalParityTolerance,
                  where + ": Metal ROI render matches the whole-frame CPU crop (max abs " +
                      std::to_string(metalVsWhole.maxAbs) + ")");
        }
    }
}

void checkRelease(const rawlab_analog_v1& provider, id<MTLDevice> dev, id<MTLCommandQueue> queue,
                  const std::vector<float>& scene, const Stages& stages) {
    const PixelRect padded = padClipped(kViewports[0], engineHaloPx(stages));
    const auto before = renderMetal(provider, dev, queue, scene, padded, true, stages);
    check(rawlab::analog::metalAnalogCachedDevice() == (__bridge void*)dev, "Metal cache is bound to the device");
    int foreignDevice = 0;
    provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_METAL, &foreignDevice);
    provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_GLES, (__bridge void*)dev);
    check(rawlab::analog::metalAnalogCachedDevice() == (__bridge void*)dev,
          "releasing another device or another backend keeps the Metal cache");
    provider.release_gpu_device(provider.context, RAWLAB_ANALOG_GPU_METAL, (__bridge void*)dev);
    check(rawlab::analog::metalAnalogCachedDevice() == nullptr, "releasing the device drops the Metal cache");
    const auto after = renderMetal(provider, dev, queue, scene, padded, true, stages);
    check(compare(before, after).maxAbs < 1e-6, "render after release_gpu_device matches the render before it");
    check(rawlab::analog::metalAnalogCachedDevice() == (__bridge void*)dev, "Metal cache is rebuilt after release");
}

} // namespace

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    rawlab_analog_v1 provider{};
    if (rawlab_analog_get_provider_v1(&provider) != RAWLAB_ANALOG_OK || !provider.run_diffusion_metal ||
        !provider.run_film_metal || !provider.release_gpu_device) {
        std::cerr << "[FAIL] provider lacks the Metal callbacks\n";
        return 1;
    }

    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        if (!dev || !queue) {
            std::cerr << "[FAIL] Metal default device and queue\n";
            return 1;
        }
        const auto scene = makeScene();
        checkStages(provider, dev, queue, scene, "diffusion (vignette) + film (grain, halation)",
                    Stages{kDiffusionJson, kFilmJson});
        checkStages(provider, dev, queue, scene, "film (grain, halation)", Stages{nullptr, kFilmJson});
        const char* a2FilmJson =
            R"({"enabled":true,"stock":"Synthetic Neg 400","print_profile":"auto","format":"35mm","strength":1.0,)"
            R"("halation":{"enabled":true,"amount":0.7,"threshold_ev":1.2,"radius_scale":1.0},)"
            R"("grain":{"enabled":true,"amount":1.2,"exposure_coupling":1.0,"seed":4242},)"
            R"("acutance":{"enabled":true,"amount":0.3,"radius":1.2,"ringing":0.25}})";
        checkStages(provider, dev, queue, scene, "A2 spatial film (MTF, halation, grain, DIR, acutance)",
                    Stages{nullptr, a2FilmJson});

        // A2 unaligned-origin ROI parity on virtual 24MP (6000x4000, div=4) where roi_x0=1003, roi_y0=507
        {
            const int roiW = 320, roiH = 240;
            std::vector<float> patch(static_cast<size_t>(roiW) * roiH * 3u);
            for (int y = 0; y < roiH; ++y) {
                for (int x = 0; x < roiW; ++x) {
                    const size_t idx = (static_cast<size_t>(y) * roiW + x) * 3u;
                    float r = 0.06f + 0.45f * static_cast<float>(x) / static_cast<float>(roiW - 1);
                    float g = 0.08f + 0.35f * static_cast<float>(y) / static_cast<float>(roiH - 1);
                    float b = 0.05f + 0.25f * static_cast<float>((x + y) % 64) / 63.0f;
                    const int dx = x - roiW / 2;
                    const int dy = y - roiH / 2;
                    if (dx * dx + dy * dy < 144) {
                        r = 14.0f; g = 9.0f; b = 4.0f;
                    }
                    patch[idx + 0] = r; patch[idx + 1] = g; patch[idx + 2] = b;
                }
            }
            std::vector<float> cpuOut(patch.size(), 0.0f);
            rawlab_analog_linear_view_v1 cIn{};
            cIn.struct_size = sizeof(cIn);
            cIn.rgb = patch.data();
            cIn.width = roiW;
            cIn.height = roiH;
            cIn.full_width = 6000;
            cIn.full_height = 4000;
            cIn.roi_x0 = 1003;
            cIn.roi_y0 = 507;
            cIn.roi_span_x = roiW;
            cIn.roi_span_y = roiH;
            cIn.roi_active = 1;
            rawlab_analog_linear_view_v1 cOut = cIn;
            cOut.rgb = cpuOut.data();

            rawlab_analog_film_exec_v1 fx{};
            fx.struct_size = sizeof(fx);
            fx.purpose = RAWLAB_ANALOG_PURPOSE_PREVIEW;
            fx.params_json = a2FilmJson;
            fx.strength_override = -1.0f;
            check(provider.run_film_cpu(provider.context, &cIn, &cOut, &fx) == RAWLAB_ANALOG_OK,
                  "A2 24MP unaligned ROI CPU render ok");

            const NSUInteger bytes = static_cast<NSUInteger>(patch.size() * sizeof(float));
            id<MTLBuffer> linBuf = [dev newBufferWithBytes:patch.data() length:bytes options:MTLResourceStorageModeShared];
            id<MTLBuffer> outBuf = [dev newBufferWithLength:bytes options:MTLResourceStorageModeShared];
            rawlab_analog_metal_view_v1 mv{};
            mv.struct_size = sizeof(mv);
            mv.mtl_device = (__bridge void*)dev;
            mv.mtl_command_queue = (__bridge void*)queue;
            mv.linear_in_buffer = (__bridge void*)linBuf;
            mv.output_buffer = (__bridge void*)outBuf;
            mv.width = roiW;
            mv.height = roiH;
            mv.full_width = 6000;
            mv.full_height = 4000;
            mv.roi_x0 = 1003;
            mv.roi_y0 = 507;
            mv.roi_span_x = roiW;
            mv.roi_span_y = roiH;
            mv.roi_active = 1;
            check(provider.run_film_metal(provider.context, &mv, &fx) == RAWLAB_ANALOG_OK,
                  "A2 24MP unaligned ROI Metal render ok");
            const auto* mPtr = static_cast<const float*>(outBuf.contents);
            const Diff d = compare(cpuOut, std::vector<float>(mPtr, mPtr + patch.size()));
            const int canvasMax = rawlab::analog::lastHalationCanvasMaxDimStorage().load(std::memory_order_relaxed);
            const int fullTex = rawlab::analog::lastFilmFullResTexCountStorage().load(std::memory_order_relaxed);
            std::cout << "A2 24MP unaligned ROI (1003,507 div=4) CPU vs Metal " << d
                      << " (canvasMax=" << canvasMax << ", fullTex=" << fullTex << ")\n";
            check(d.mae < kMetalParityTolerance, "A2 24MP unaligned ROI CPU vs Metal MAE < 0.004");
            check(canvasMax == 80 && canvasMax <= rawlab::analog::kUnifiedSpatialCanvasPx,
                  "A2 24MP unaligned ROI uses div=4 canvas (320/4=80)");
            check(fullTex <= 3, "A2 24MP unaligned ROI Metal full-res RGBA32F pool <= 3");
        }

        checkRelease(provider, dev, queue, scene, Stages{kDiffusionJson, kFilmJson});
    }

    if (gFailures == 0) std::cout << "analog_engine_metal_roi_parity_tests: ALL PASSED\n";
    return gFailures == 0 ? 0 : 1;
}
