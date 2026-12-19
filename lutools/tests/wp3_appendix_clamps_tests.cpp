#include "test_harness.h"
#include "sony2fuji/processing_version.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/color/photo_point_color.h"
#include "domain/color/photo_selective_color.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "domain/effects/photo_spot_heal.h"
#include "domain/recipe/render_params.h"
#include "backends/gpu/common/photo_gpu.h"
#ifdef SONY2FUJI_ENABLE_D3D11
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif
#ifdef SONY2FUJI_ENABLE_GLES
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace sony2fuji;
using rawlab::test::checkPass;

bool allFinite(const ImageData& img) {
    for (const RGB& p : img.pixels) {
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) return false;
    }
    return true;
}

float minChannel(const ImageData& img) {
    float mn = 1e9f;
    for (const RGB& p : img.pixels) {
        mn = std::min({mn, p.r, p.g, p.b});
    }
    return mn;
}

float maxChannel(const ImageData& img) {
    float mx = -1e9f;
    for (const RGB& p : img.pixels) {
        mx = std::max({mx, p.r, p.g, p.b});
    }
    return mx;
}

float maxAbsDiff(const ImageData& a, const ImageData& b) {
    float mx = 0.0f;
    const size_t n = std::min(a.pixels.size(), b.pixels.size());
    for (size_t i = 0; i < n; ++i) {
        mx = std::max({mx,
            std::abs(a.pixels[i].r - b.pixels[i].r),
            std::abs(a.pixels[i].g - b.pixels[i].g),
            std::abs(a.pixels[i].b - b.pixels[i].b)});
    }
    return mx;
}

ImageData makeDisplayOogGrid(int w = 32, int h = 32) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const bool hi = ((x + y) & 1) == 0;
            // Checkerboard with strong edges, negative channels, and super-white channels.
            if (x < w / 2) {
                img.pixels[static_cast<size_t>(y) * w + x] = hi
                    ? RGB(1.25f, -0.22f, 0.35f)
                    : RGB(0.65f, -0.08f, 0.25f);
            } else {
                img.pixels[static_cast<size_t>(y) * w + x] = hi
                    ? RGB(1.30f, 1.15f, -0.18f)
                    : RGB(0.15f, 0.85f, 0.10f);
            }
        }
    }
    return img;
}

void testAppendix2LocalMasks() {
    constexpr int W = 24, H = 24;
    ImageData src(W, H);
    for (int i = 0; i < W * H; ++i) {
        src.pixels[i] = RGB(0.85f, -0.20f, 0.15f);
    }

    LocalMaskStackOptions opts;
    LocalMaskLayer layer;
    layer.id = "lm1";
    layer.enabled = true;
    layer.amount = 100.0f;
    layer.adjustments.exposureEv = 0.2f;
    MaskComponent comp;
    comp.kind = MaskComponentKind::LinearGradient;
    comp.linear.start = {0.0f, 0.0f};
    comp.linear.end = {1.0f, 1.0f};
    comp.linear.feather = 0.0f;
    layer.components.push_back(comp);
    opts.layers.push_back(layer);

    ImageData v3 = src, v4 = src;
    applyLocalMasks(v3, opts, false);
    applyLocalMasks(v4, opts, true);
    checkPass(allFinite(v3) && allFinite(v4), "#2 Local Masks non-spatial outputs finite");
    checkPass(v3.pixels[0].g >= -1e-6f, "#2 Local Masks v3 clips negative channel (g=" + std::to_string(v3.pixels[0].g) + ")");
    checkPass(v4.pixels[0].g < -0.15f, "#2 Local Masks v4 preserves negative channel (g=" + std::to_string(v4.pixels[0].g) + ")");

    // Spatial path (clarity != 0)
    opts.layers[0].adjustments.clarity = 0.25f;
    ImageData v3Sp = src, v4Sp = src;
    applyLocalMasks(v3Sp, opts, false);
    applyLocalMasks(v4Sp, opts, true);
    checkPass(allFinite(v3Sp) && allFinite(v4Sp), "#2 Local Masks spatial outputs finite");
    checkPass(v3Sp.pixels[0].g >= -1e-6f, "#2 Local Masks spatial v3 clips negative channel");
    checkPass(v4Sp.pixels[0].g < -0.15f, "#2 Local Masks spatial v4 preserves negative channel (g=" + std::to_string(v4Sp.pixels[0].g) + ")");
}

void testAppendix3SpotHeal() {
    constexpr int W = 32, H = 32;
    ImageData src(W, H);
    // Uniform dark/negative background at target, brighter patch at source with a negative dip at center.
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            src.pixels[static_cast<size_t>(y) * W + x] = RGB(0.10f, -0.12f, 0.05f);
        }
    }
    // Make target center have negative channel, source center also lower than source ring so dstBg + (srcSample - srcBg) < 0.
    src.pixels[static_cast<size_t>(16) * W + 16] = RGB(0.50f, 0.50f, 0.50f);
    src.pixels[static_cast<size_t>(16) * W + 8] = RGB(0.05f, -0.35f, 0.02f);

    SpotHealOptions opts;
    SpotHealItem item;
    item.id = "sh1";
    item.mode = SpotHealMode::Heal;
    item.shape = SpotHealShape::Circle;
    item.sourceMode = SpotHealSourceMode::Manual;
    item.enabled = true;
    item.radius = 0.06f;
    item.feather = 0.0f;
    item.opacity = 100.0f;
    item.target = {0.5f, 0.5f};
    item.source = {0.25f, 0.5f};
    opts.items.push_back(item);

    ImageData v3 = src, v4 = src;
    applySpotHeal(v3, opts, false);
    applySpotHeal(v4, opts, true);
    const RGB& p3 = v3.pixels[static_cast<size_t>(16) * W + 16];
    const RGB& p4 = v4.pixels[static_cast<size_t>(16) * W + 16];
    checkPass(allFinite(v3) && allFinite(v4), "#3 Spot Heal outputs finite");
    checkPass(p3.g >= -1e-6f, "#3 Spot Heal v3 clamps Heal output >= 0 (g=" + std::to_string(p3.g) + ")");
    checkPass(p4.g < -0.10f, "#3 Spot Heal v4 preserves negative Heal output (g=" + std::to_string(p4.g) + ")");
}

void testAppendix18PointColorAnd19SelectiveColor() {
    // #18 Point Color
    PointColorOptions pc;
    pc.swatchCount = 1;
    pc.swatches[0].enabled = true;
    pc.swatches[0].srcHue = 0.0f;
    pc.swatches[0].srcSaturation = 1.0f;
    pc.swatches[0].srcLuminance = 1.0f;
    pc.swatches[0].hueShift = 15.0f;
    pc.swatches[0].range = 80.0f;

    const RGB oog(1.25f, -0.20f, 0.05f);
    const RGB pcV3 = applyPointColorPixel(oog, pc, false);
    const RGB pcV4 = applyPointColorPixel(oog, pc, true);
    checkPass(pcV3.r <= 1.0f + 1e-6f && pcV3.g >= -1e-6f, "#18 Point Color v3 clamps to [0, 1]");
    checkPass(pcV4.r > 1.15f && pcV4.g < -0.05f,
              "#18 Point Color v4 preserves >1 and <0 residuals (r=" + std::to_string(pcV4.r) +
              ", g=" + std::to_string(pcV4.g) + ")");

    // In-gamut pixel must be bit-identical between v3 and v4
    const RGB inGamut(0.85f, 0.20f, 0.15f);
    const RGB pcIn3 = applyPointColorPixel(inGamut, pc, false);
    const RGB pcIn4 = applyPointColorPixel(inGamut, pc, true);
    checkPass(pcIn3.r == pcIn4.r && pcIn3.g == pcIn4.g && pcIn3.b == pcIn4.b,
              "#18 Point Color v4 is bit-identical to v3 inside [0, 1]");

    // #19 Selective Color (Absolute & Relative)
    SelectiveColorOptions sc;
    sc.method = SelectiveColorMethod::Absolute;
    sc.bands[0].cyan = -30.0f; // Reds: increase red
    sc.bands[0].magenta = 20.0f;
    const RGB scV3 = applySelectiveColorPixel(oog, sc, false);
    const RGB scV4 = applySelectiveColorPixel(oog, sc, true);
    checkPass(scV3.r <= 1.0f + 1e-6f && scV3.g >= -1e-6f, "#19 Selective Color Absolute v3 clamps to [0, 1]");
    checkPass(scV4.r > 1.35f && scV4.g < -0.30f,
              "#19 Selective Color Absolute v4 preserves >1 and <0 (r=" + std::to_string(scV4.r) +
              ", g=" + std::to_string(scV4.g) + ")");

    sc.method = SelectiveColorMethod::Relative;
    const RGB scRelV3 = applySelectiveColorPixel(oog, sc, false);
    const RGB scRelV4 = applySelectiveColorPixel(oog, sc, true);
    checkPass(scRelV3.r <= 1.0f + 1e-6f && scRelV3.g >= -1e-6f, "#19 Selective Color Relative v3 clamps to [0, 1]");
    checkPass(scRelV4.r > 1.20f && scRelV4.g < -0.15f, "#19 Selective Color Relative v4 preserves >1 and <0");
}

void testAppendix22To26DisplayStagesCpu() {
    const ImageData base = makeDisplayOogGrid(32, 32);

    // #23 Sharpen v2
    SharpenV2Options sv2;
    sv2.luminanceV2 = true;
    sv2.radius = 1.0f;
    sv2.detail = 50.0f;
    sv2.masking = 0.0f;
    ImageData sv3 = base, sv4 = base;
    applySharpenV2(sv3, 0.8f, sv2, false);
    applySharpenV2(sv4, 0.8f, sv2, true);
    checkPass(allFinite(sv3) && allFinite(sv4), "#23 Sharpen v2 outputs finite");
    checkPass(minChannel(sv3) >= -1e-6f && maxChannel(sv3) <= 1.0f + 1e-6f, "#23 Sharpen v2 v3 clamps to [0, 1]");
    checkPass(minChannel(sv4) < -0.15f && maxChannel(sv4) > 1.20f, "#23 Sharpen v2 v4 preserves <0 and >1");

    // #24 Film Optics (Halation + Bloom)
    FilmOpticsOptions fo;
    fo.halationAmount = 50.0f;
    fo.halationThreshold = 50.0f;
    fo.halationRadius = 30.0f;
    fo.bloomAmount = 40.0f;
    fo.bloomThreshold = 50.0f;
    fo.bloomRadius = 30.0f;
    ImageData fo3 = base, fo4 = base;
    applyFilmOptics(fo3, fo, false);
    applyFilmOptics(fo4, fo, true);
    checkPass(allFinite(fo3) && allFinite(fo4), "#24 Film Optics outputs finite");
    checkPass(minChannel(fo3) >= -1e-6f && maxChannel(fo3) <= 1.0f + 1e-6f, "#24 Film Optics v3 clamps to [0, 1]");
    checkPass(minChannel(fo4) < -0.02f && maxChannel(fo4) > 1.25f,
              "#24 Film Optics v4 preserves <0 and >1 (min=" + std::to_string(minChannel(fo4)) +
              ", max=" + std::to_string(maxChannel(fo4)) + ")");

    // #25 Grain
    PhotoEffectsOptions fx;
    fx.grainAmount = 45.0f;
    fx.grainSize = 25.0f;
    fx.grainRoughness = 50.0f;
    ImageData fx3 = base, fx4 = base;
    applyPhotoEffects(fx3, fx, false);
    applyPhotoEffects(fx4, fx, true);
    checkPass(allFinite(fx3) && allFinite(fx4), "#25 Grain outputs finite");
    checkPass(minChannel(fx3) >= -1e-6f && maxChannel(fx3) <= 1.0f + 1e-6f, "#25 Grain v3 clamps to [0, 1]");
    checkPass(minChannel(fx4) < -0.15f && maxChannel(fx4) > 1.20f, "#25 Grain v4 preserves <0 and >1");

    // #26 Output Sharpening
    ImageData os3 = base, os4 = base;
    applyOutputSharpening(os3, OutputSharpening::High, false);
    applyOutputSharpening(os4, OutputSharpening::High, true);
    checkPass(allFinite(os3) && allFinite(os4), "#26 Output Sharpening outputs finite");
    checkPass(minChannel(os3) >= -1e-6f && maxChannel(os3) <= 1.0f + 1e-6f, "#26 Output Sharpening v3 clamps to [0, 1]");
    checkPass(minChannel(os4) < -0.15f && maxChannel(os4) > 1.20f, "#26 Output Sharpening v4 preserves <0 and >1");

    // #22 Legacy Sharpening via runCpuStageChain on DisplayBuffer
    RenderParams pLegV3;
    pLegV3.inputType = RenderInputType::DisplayBuffer;
    pLegV3.processingVersion = ProcessingVersion::BasicV3;
    pLegV3.basicV3 = true;
    pLegV3.sharpening = 0.6f;
    pLegV3.sharpenV2.luminanceV2 = false;
    RenderParams pLegV4 = pLegV3;
    pLegV4.processingVersion = ProcessingVersion::FrontEndV4;
    CpuStagePass pass;
    pass.kind = CpuStagePass::Kind::Full;
    pass.displayInput = true;
    pass.basicV3 = true;
    pass.applyMatrix = false;
    pass.exposureWB = RGB(1.0f, 1.0f, 1.0f);
    pass.analysisWidth = base.width;
    pass.analysisHeight = base.height;
    ImageData leg3 = base, leg4 = base;
    checkPass(runCpuStageChain(leg3, pLegV3, pass) == RenderStatus::Ok, "#22 Legacy Sharpen CPU v3 succeeds");
    checkPass(runCpuStageChain(leg4, pLegV4, pass) == RenderStatus::Ok, "#22 Legacy Sharpen CPU v4 succeeds");
    checkPass(minChannel(leg3) >= -1e-6f && maxChannel(leg3) <= 1.0f + 1e-6f, "#22 Legacy Sharpen v3 clamps to [0, 1]");
    checkPass(minChannel(leg4) < -0.15f && maxChannel(leg4) > 1.20f, "#22 Legacy Sharpen v4 preserves <0 and >1");
}

void testGpuAppendixUnboundedParity() {
    // Start from valid [0, 1] linear sRGB checkerboard and use high saturation + contrast
    // to push display-domain working values strictly < 0 and > 1 before stages #18/#19/#23/#24/#25/#26.
    constexpr int W = 32, H = 32;
    ImageData base(W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const bool hi = ((x + y) & 1) == 0;
            if (x < W / 2) {
                base.pixels[static_cast<size_t>(y) * W + x] = hi
                    ? RGB(0.95f, 0.02f, 0.08f)
                    : RGB(0.40f, 0.01f, 0.05f);
            } else {
                base.pixels[static_cast<size_t>(y) * W + x] = hi
                    ? RGB(0.92f, 0.88f, 0.01f)
                    : RGB(0.10f, 0.70f, 0.04f);
            }
        }
    }

    // Combined display-domain stage test (#18 + #19 + #23 + #24 + #25 + #26) on DisplayBuffer.
    RenderParams paramsV4;
    paramsV4.inputType = RenderInputType::DisplayBuffer;
    paramsV4.displayInput = true;
    paramsV4.processingVersion = ProcessingVersion::FrontEndV4;
    paramsV4.basicV3 = true;
    paramsV4.saturation = 1.85f;
    paramsV4.pointColor.swatchCount = 1;
    paramsV4.pointColor.swatches[0].enabled = true;
    paramsV4.pointColor.swatches[0].srcHue = 0.0f;
    paramsV4.pointColor.swatches[0].srcSaturation = 1.0f;
    paramsV4.pointColor.swatches[0].srcLuminance = 1.0f;
    paramsV4.pointColor.swatches[0].hueShift = 10.0f;
    paramsV4.pointColor.swatches[0].range = 80.0f;
    paramsV4.selectiveColor.method = SelectiveColorMethod::Absolute;
    paramsV4.selectiveColor.bands[0].cyan = -15.0f;
    paramsV4.filmOptics.halationAmount = 35.0f;
    paramsV4.filmOptics.halationThreshold = 55.0f;
    paramsV4.filmOptics.halationRadius = 25.0f;
    paramsV4.filmOptics.bloomAmount = 25.0f;
    paramsV4.filmOptics.bloomThreshold = 55.0f;
    paramsV4.filmOptics.bloomRadius = 25.0f;
    paramsV4.sharpening = 0.5f;
    paramsV4.sharpenV2.luminanceV2 = true;
    paramsV4.sharpenV2.radius = 1.0f;
    paramsV4.effects.grainAmount = 30.0f;
    paramsV4.effects.grainSize = 25.0f;
    paramsV4.effects.grainRoughness = 50.0f;
    paramsV4.outputSharpening = OutputSharpening::Standard;
    paramsV4.applyOutputSharpeningOnGpu = true;

    RenderParams paramsV3 = paramsV4;
    paramsV3.processingVersion = ProcessingVersion::BasicV3;

    auto runCpu = [&](RenderParams p) {
        ImageData img = base;
        CpuStagePass pass;
        pass.kind = CpuStagePass::Kind::Full;
        pass.displayInput = true;
        pass.basicV3 = true;
        pass.applyMatrix = false;
        pass.exposureWB = RGB(1.0f, 1.0f, 1.0f);
        pass.analysisWidth = base.width;
        pass.analysisHeight = base.height;
        runCpuStageChain(img, p, pass);
        applyOutputSharpening(img, p.outputSharpening, usesSceneGamutCompression(p.processingVersion));
        return img;
    };

    const ImageData cpuV4 = runCpu(paramsV4);
    const ImageData cpuV3 = runCpu(paramsV3);
    checkPass(allFinite(cpuV4) && minChannel(cpuV4) < -0.05f && maxChannel(cpuV4) > 1.05f,
              "Combined CPU v4 preserves <0 and >1 across display stages (min=" +
              std::to_string(minChannel(cpuV4)) + ", max=" + std::to_string(maxChannel(cpuV4)) + ")");
    checkPass(allFinite(cpuV3) && minChannel(cpuV3) >= -1e-6f && maxChannel(cpuV3) <= 1.0f + 1e-6f,
              "Combined CPU v3 clamps display stages to [0, 1]");

    auto verifyGpuPair = [&](const char* backendName, const ImageData& gpuV4, const ImageData& gpuV3) {
        const float d4 = maxAbsDiff(cpuV4, gpuV4);
        const float d3 = maxAbsDiff(cpuV3, gpuV3);
        checkPass(allFinite(gpuV4) && minChannel(gpuV4) < -0.05f && maxChannel(gpuV4) > 1.05f,
                  std::string(backendName) + " v4 preserves <0 and >1 across display stages (min=" +
                  std::to_string(minChannel(gpuV4)) + ", max=" + std::to_string(maxChannel(gpuV4)) + ")");
        checkPass(allFinite(gpuV3) && minChannel(gpuV3) >= -1e-6f && maxChannel(gpuV3) <= 1.0f + 1e-6f,
                  std::string(backendName) + " v3 clamps display stages to [0, 1]");
        checkPass(d4 <= 5e-4f,
                  std::string(backendName) + " v4 combined unbounded parity <= 5e-4 (maxDiff=" + std::to_string(d4) + ")");
        checkPass(d3 <= 5e-4f,
                  std::string(backendName) + " v3 combined parity unchanged <= 5e-4 (maxDiff=" + std::to_string(d3) + ")");
    };

#ifdef SONY2FUJI_ENABLE_METAL
    {
        ImageData gpuV4, gpuV3;
        const auto out4 = renderPhotoMetalWithOutcome(base, ColorSpace::sRGB, paramsV4, W, H, gpuV4);
        const auto out3 = renderPhotoMetalWithOutcome(base, ColorSpace::sRGB, paramsV3, W, H, gpuV3);
        if (out4.succeeded() && out3.succeeded()) {
            verifyGpuPair("Metal", gpuV4, gpuV3);
        } else {
            std::cout << "INFO Metal unavailable in this environment: " << out4.message << "\n";
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    {
        D3D11PhotoRenderer renderer;
        ImageData gpuV4, gpuV3;
        if (renderer.render(base, ColorSpace::sRGB, paramsV4, W, H, 1, gpuV4) &&
            renderer.render(base, ColorSpace::sRGB, paramsV3, W, H, 2, gpuV3)) {
            verifyGpuPair("D3D11", gpuV4, gpuV3);
        } else {
            std::cout << "INFO D3D11 unavailable in this environment\n";
        }
    }
#elif defined(SONY2FUJI_ENABLE_GLES)
    {
        GlesPhotoRenderer renderer;
        ImageData gpuV4, gpuV3;
        if (renderer.render(base, ColorSpace::sRGB, paramsV4, W, H, 1, gpuV4) &&
            renderer.render(base, ColorSpace::sRGB, paramsV3, W, H, 2, gpuV3)) {
            verifyGpuPair("GLES", gpuV4, gpuV3);
        } else {
            std::cout << "INFO GLES unavailable in this environment\n";
        }
    }
#endif
}

} // namespace

int main() {
    testAppendix2LocalMasks();
    testAppendix3SpotHeal();
    testAppendix18PointColorAnd19SelectiveColor();
    testAppendix22To26DisplayStagesCpu();
    testGpuAppendixUnboundedParity();

    if (rawlab::test::failureCount() != 0) {
        std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
        return 1;
    }
    std::cout << "PASS wp3_appendix_clamps_tests\n";
    return 0;
}
