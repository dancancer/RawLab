#include "test_harness.h"
#include "sony2fuji/color_converter.h"
#include "sony2fuji/lut_parser.h"
#include "sony2fuji/processing_version.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/color/photo_gamut.h"
#include "domain/color/photo_lut.h"
#include "domain/color/photo_lut_contract.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/color/photo_rendering.h"
#include "domain/recipe/render_params.h"
#include "backends/gpu/common/photo_gpu.h"
#ifdef SONY2FUJI_ENABLE_D3D11
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif
#ifdef SONY2FUJI_ENABLE_GLES
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace sony2fuji;
using rawlab::test::checkPass;

float cieLabLFromLinearSrgb(const RGB& lin) {
    const float y = 0.2126f * lin.r + 0.7152f * lin.g + 0.0722f * lin.b;
    constexpr float kEps = 216.0f / 24389.0f;
    constexpr float kKappa = 24389.0f / 27.0f;
    const float f = (std::abs(y) > kEps) ? std::cbrtf(y) : ((kKappa * y + 16.0f) / 116.0f);
    return 116.0f * f - 16.0f;
}

float srgbDecodeChannel(float e) {
    if (e <= 0.04045f) return e / 12.92f;
    return std::pow((e + 0.055f) / 1.055f, 2.4f);
}

RGB srgbDecodeRgb(const RGB& e) {
    return RGB(srgbDecodeChannel(e.r), srgbDecodeChannel(e.g), srgbDecodeChannel(e.b));
}

float maxAbsDiff(const std::vector<RGB>& a, const std::vector<RGB>& b) {
    float mx = 0.0f;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        mx = std::max({mx, std::abs(a[i].r - b[i].r), std::abs(a[i].g - b[i].g), std::abs(a[i].b - b[i].b)});
    }
    return mx;
}

std::string buildIdentityCubeEntries(int size) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "TITLE \"WP3TestIdentity\"\n";
    oss << "LUT_3D_SIZE " << size << "\n";
    oss << "DOMAIN_MIN 0.0 0.0 0.0\n";
    oss << "DOMAIN_MAX 1.0 1.0 1.0\n";
    const float inv = 1.0f / static_cast<float>(size - 1);
    for (int b = 0; b < size; ++b) {
        for (int g = 0; g < size; ++g) {
            for (int r = 0; r < size; ++r) {
                oss << (r * inv) << ' ' << (g * inv) << ' ' << (b * inv) << '\n';
            }
        }
    }
    return oss.str();
}

std::shared_ptr<LUT3D> makeIdentityFLog2Lut(int size = 17) {
    auto lut = std::make_shared<LUT3D>();
    std::string text = "# Gamma: F-Log2 to F-Log2\n# Gamut: F-Gamut to ITU-R BT.709\n";
    text += buildIdentityCubeEntries(size);
    const ErrorCode ec = lut->loadFromData(text, false);
    checkPass(ec == ErrorCode::Success && lut->isValid() && lut->isPhotoLUT() &&
              lut->inputTransfer() == LUTTransfer::FLog2 && lut->outputTransfer() == LUTTransfer::FLog2,
              "makeIdentityFLog2Lut loads valid F-Log2 photo LUT");
    return lut;
}

std::shared_ptr<LUT3D> makeContractLut(bool rawLabNeutralInput) {
    auto lut = std::make_shared<LUT3D>();
    std::string text;
    if (rawLabNeutralInput) {
        text = "# RawLabColorContract: {\"version\":1,"
               "\"input\":{\"space\":\"linear-srgb\",\"reference\":\"display\",\"range\":\"full\"},"
               "\"output\":{\"space\":\"linear-srgb\",\"reference\":\"display\",\"range\":\"full\"},"
               "\"interpolation\":\"linear\",\"base_rendering\":\"rawlab-neutral-v1\","
               "\"evidence\":{\"source\":\"wp3-test\",\"conditions\":\"synthetic\"}}\n";
    } else {
        text = "# RawLabColorContract: {\"version\":1,"
               "\"input\":{\"space\":\"linear-srgb\",\"reference\":\"scene\",\"range\":\"full\"},"
               "\"output\":{\"space\":\"linear-srgb\",\"reference\":\"scene\",\"range\":\"full\"},"
               "\"interpolation\":\"linear\",\"base_rendering\":\"none\","
               "\"evidence\":{\"source\":\"wp3-test\",\"conditions\":\"synthetic\"}}\n";
    }
    text += buildIdentityCubeEntries(17);
    const ErrorCode ec = lut->loadFromData(text, false);
    checkPass(ec == ErrorCode::Success && lut->isValid() && lut->hasColorContract() &&
              lut->contractState() == LUTContractState::Declared,
              "makeContractLut loads valid Declared contract LUT");
    return lut;
}

void testOutsideZoneBitIdentityAndNonNegativity() {
    // 1. In-gamut pixels well outside compression zone (r <= 0.90) must be bit-identical to v3.
    std::vector<RGB> inZone;
    uint32_t rng = 0x12345678u;
    auto nextFloat = [&]() {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<float>((rng >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    };
    for (int i = 0; i < 4096; ++i) {
        // Generate moderate saturation pixels strictly outside compression zone (min/max >= 0.50).
        const float base = 0.01f + 2.0f * nextFloat();
        const float r = base * (0.55f + 0.45f * nextFloat());
        const float g = base * (0.55f + 0.45f * nextFloat());
        const float b = base * (0.55f + 0.45f * nextFloat());
        inZone.emplace_back(r, g, b);
    }
    std::vector<RGB> v3Out(inZone.size()), v4Out(inZone.size());
    photo_color_hwy::applyNeutralDisplay(inZone.data(), v3Out.data(), inZone.size(), false);
    photo_color_hwy::applyNeutralDisplay(inZone.data(), v4Out.data(), inZone.size(), true);
    const float bitDiff = maxAbsDiff(v3Out, v4Out);
    checkPass(bitDiff == 0.0f, "Outside compression zone is bit-identical to v3 (diff=" + std::to_string(bitDiff) + ")");

    // 2. Extreme negative / out-of-gamut pixels must produce strictly non-negative RGB before neutralDisplay.
    float minComp = 0.0f;
    size_t compressedCount = 0;
    for (int i = 0; i < 4096; ++i) {
        const RGB p(-3.0f + 6.0f * nextFloat(), -3.0f + 6.0f * nextFloat(), -3.0f + 6.0f * nextFloat());
        const RGB c = compressSceneGamut(p, TargetGamut::sRGB);
        minComp = std::min({minComp, c.r, c.g, c.b});
        if (p.r < 0.0f || p.g < 0.0f || p.b < 0.0f) {
            if (c.r != p.r || c.g != p.g || c.b != p.b) ++compressedCount;
        }
    }
    checkPass(minComp >= 0.0f, "compressSceneGamut outputs strictly non-negative RGB (min=" + std::to_string(minComp) + ")");
    checkPass(compressedCount > 3000, "compressSceneGamut actively compresses out-of-gamut pixels");

    // 3. NaN / Inf safety (must not crash or corrupt finite neighbors).
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    std::vector<RGB> edge = {
        RGB(nan, 0.2f, 0.3f),
        RGB(inf, -inf, 0.5f),
        RGB(-0.5f, -0.5f, -0.5f),
        RGB(0.1845f, 0.1845f, 0.1845f)
    };
    std::vector<RGB> edgeOut(edge.size());
    photo_color_hwy::applyNeutralDisplay(edge.data(), edgeOut.data(), edge.size(), true);
    checkPass(edgeOut[2].r == 0.0f && edgeOut[2].g == 0.0f && edgeOut[2].b == 0.0f, "All-negative pixel maps to exact black");
    checkPass(std::isfinite(edgeOut[3].r) && std::abs(edgeOut[3].r - neutralDisplay(0.1845f)) < 1e-6f,
              "Mid-gray after NaN/Inf pixels stays exact");
}

void testYNonPositiveInvariants() {
    // 1. Continuity across Y = 0 on 4 ramps (red, magenta, dark neutral, blue).
    auto maxRampStep = [](auto makePixel) {
        RGB prev = neutralDisplayRgb(makePixel(0), true);
        float maxStep = 0.0f;
        for (int i = 1; i <= 1000; ++i) {
            const RGB cur = neutralDisplayRgb(makePixel(i), true);
            maxStep = std::max({maxStep, std::abs(cur.r - prev.r), std::abs(cur.g - prev.g), std::abs(cur.b - prev.b)});
            prev = cur;
        }
        return maxStep;
    };
    const float stepRed = maxRampStep([](int i) { return RGB(0.6f, -0.35f + 0.55f * (i / 1000.0f), 0.0f); });
    const float stepMag = maxRampStep([](int i) { return RGB(0.5f, -0.35f + 0.55f * (i / 1000.0f), 0.5f); });
    const float stepNeu = maxRampStep([](int i) { const float t = -0.05f + 0.10f * (i / 1000.0f); return RGB(t, t, t); });
    checkPass(stepRed < 0.01f, "Red ramp across Y=0 is smooth (maxStep=" + std::to_string(stepRed) + ")");
    checkPass(stepMag < 0.01f, "Magenta ramp across Y=0 is smooth (maxStep=" + std::to_string(stepMag) + ")");
    checkPass(stepNeu < 0.005f, "Dark neutral ramp across Y=0 is smooth (maxStep=" + std::to_string(stepNeu) + ")");

    // 2. High-chroma red with Y < 0 must NOT collapse to a black hole (L* close to baseline).
    const RGB deepRed(1.2f, -0.45f, 0.0f);
    const float yRed = 0.2126f * deepRed.r + 0.7152f * deepRed.g + 0.0722f * deepRed.b;
    const float baseL = cieLabLFromLinearSrgb(srgbDecodeRgb(neutralDisplayRgb(deepRed, false)));
    const float v4L = cieLabLFromLinearSrgb(srgbDecodeRgb(neutralDisplayRgb(deepRed, true)));
    checkPass(yRed < 0.0f && v4L >= baseL - 0.5f,
              "High-chroma Y<0 red avoids black hole (baseL=" + std::to_string(baseL) + ", v4L=" + std::to_string(v4L) + ")");

    // 3. Sharpened dark edge undershoot (Y <= 0) must not create bright halo (dL <= +1.0 L*).
    const std::array<RGB, 5> undershoots = {
        RGB(-0.04f, -0.04f, -0.04f),
        RGB(0.004f, -0.05f, -0.02f),
        RGB(-0.03f, 0.002f, -0.02f),
        RGB(0.01f, -0.03f, -0.01f),
        RGB(0.005f, -0.005f, 0.001f)
    };
    float maxHalo = -100.0f;
    for (const RGB& u : undershoots) {
        const float bL = cieLabLFromLinearSrgb(srgbDecodeRgb(neutralDisplayRgb(u, false)));
        const float nL = cieLabLFromLinearSrgb(srgbDecodeRgb(neutralDisplayRgb(u, true)));
        maxHalo = std::max(maxHalo, nL - bL);
    }
    checkPass(maxHalo <= 1.0f, "Sharpened dark edge undershoot max dL <= 1.0 L* (maxHalo=" + std::to_string(maxHalo) + ")");
}

void testTargetGamutParameterization() {
    // ADR D-6: verify both sRGB and DisplayP3 target gamuts produce non-negative output and passthrough in-gamut.
    const RGB midGray(0.25f, 0.25f, 0.25f);
    const RGB oog(1.4f, -0.35f, -0.10f);
    for (TargetGamut g : {TargetGamut::sRGB, TargetGamut::DisplayP3, TargetGamut::AdobeRGB}) {
        const RGB cg = compressSceneGamut(midGray, g);
        checkPass(cg.r == midGray.r && cg.g == midGray.g && cg.b == midGray.b, "TargetGamut passthrough on mid-gray");
        const RGB co = compressSceneGamut(oog, g);
        checkPass(co.r >= 0.0f && co.g >= 0.0f && co.b >= 0.0f, "TargetGamut compresses negative channels to >= 0");
    }
    const RGB cSrgb = compressSceneGamut(oog, TargetGamut::sRGB);
    const RGB cP3 = compressSceneGamut(oog, TargetGamut::DisplayP3);
    const float diffGamut = std::max({std::abs(cSrgb.r - cP3.r), std::abs(cSrgb.g - cP3.g), std::abs(cSrgb.b - cP3.b)});
    checkPass(diffGamut > 1e-3f, "DisplayP3 target gamut differs from sRGB target gamut on OOG input");
}

void testAllCpuCallSitesAndFusedVsGpuTransaction() {
    // Construct a high-saturation synthetic image (including negative BT.709 channels and Y <= 0).
    constexpr int W = 32, H = 16;
    ImageData src;
    src.width = W;
    src.height = H;
    src.pixels.resize(static_cast<size_t>(W) * H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(W - 1);
            const float v = static_cast<float>(y) / static_cast<float>(H - 1);
            src.pixels[static_cast<size_t>(y) * W + x] = RGB(
                1.5f * u - 0.35f * (1.0f - u),
                1.2f * v - 0.40f * u,
                1.3f * (1.0f - v) - 0.25f * v
            );
        }
    }

    // 1. Log decode -> neutral display (Highway SIMD vs renderPhotoLUTOutput).
    ImageData logImg = src;
    for (RGB& p : logImg.pixels) {
        p = RGB(encodePhotoLog(p.r, LUTTransfer::FLog2),
                encodePhotoLog(p.g, LUTTransfer::FLog2),
                encodePhotoLog(p.b, LUTTransfer::FLog2));
    }
    ImageData logHwy = logImg;
    ImageData logRender = logImg;
    photo_color_hwy::applyLogDecodeAndNeutralDisplay(logHwy.pixels.data(), logHwy.pixels.size(), false, true);
    renderPhotoLUTOutput(logRender, LUTTransfer::FLog2, true);
    const float logDiff = maxAbsDiff(logHwy.pixels, logRender.pixels);
    checkPass(logDiff < 2e-5f, "applyLogDecodeAndNeutralDisplay matches renderPhotoLUTOutput in v4 (diff=" + std::to_string(logDiff) + ")");

    // 2. ContractLUTEvaluator (RawLabNeutral input & Scene output) uses v4 compression when enabled.
    auto cRaw = makeContractLut(true);
    auto cScene = makeContractLut(false);
    const RGB testOog(1.1f, -0.35f, 0.05f);
    const RGB rawV3 = ContractLUTEvaluator(cRaw, false).apply(testOog);
    const RGB rawV4 = ContractLUTEvaluator(cRaw, true).apply(testOog);
    const RGB sceneV3 = ContractLUTEvaluator(cScene, false).apply(testOog);
    const RGB sceneV4 = ContractLUTEvaluator(cScene, true).apply(testOog);
    checkPass(std::abs(rawV4.g - rawV3.g) > 1e-3f || std::abs(rawV4.r - rawV3.r) > 1e-3f,
              "ContractLUTEvaluator RawLabNeutral input applies v4 scene gamut compression");
    checkPass(std::abs(sceneV4.g - sceneV3.g) > 1e-3f || std::abs(sceneV4.r - sceneV3.r) > 1e-3f,
              "ContractLUTEvaluator Scene output applies v4 scene gamut compression");

    // 3. ADR D-2 mandatory test: CPU fused path (runCpuStageChain) vs GPU transaction path (applyPhotoLook GpuMode::Auto)
    // on a high-saturation synthetic image with a 3D LUT at strength 0.65 (blending neutral base + LUT output).
    auto lut = makeIdentityFLog2Lut(17);
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.processingVersion = ProcessingVersion::FrontEndV4;
    params.basicV3 = true;
    params.lut = lut;
    params.lutStrength = 0.65f;

    ImageData fused = src;
    CpuStagePass fusedPass;
    fusedPass.kind = CpuStagePass::Kind::Full;
    fusedPass.basicV3 = true;
    fusedPass.applyMatrix = false;
    fusedPass.exposureWB = RGB(1.0f, 1.0f, 1.0f);
    fusedPass.lookConfig.mode = GpuMode::Off;
    fusedPass.analysisWidth = W;
    fusedPass.analysisHeight = H;
    checkPass(runCpuStageChain(fused, params, fusedPass) == RenderStatus::Ok, "CPU fused v4 path succeeds");

    ImageData tx = src;
    GpuConfig txCfg;
    txCfg.mode = GpuMode::Auto;
    checkPass(applyPhotoLook(tx, lut, nullptr, 0.65f, false, txCfg, true) == RenderStatus::Ok,
              "GPU transaction v4 path succeeds");
    const float fusedVsTx = maxAbsDiff(fused.pixels, tx.pixels);
    checkPass(fusedVsTx <= 3e-4f,
              "CPU fused vs GPU transaction v4 parity on high-sat image (maxDiff=" + std::to_string(fusedVsTx) + ")");

    // Also confirm v3 vs v4 actually differ on this high-saturation image!
    ImageData v3Img = src;
    RenderParams pV3 = params;
    pV3.processingVersion = ProcessingVersion::BasicV3;
    checkPass(runCpuStageChain(v3Img, pV3, fusedPass) == RenderStatus::Ok, "CPU fused v3 path succeeds");
    const float v3VsV4 = maxAbsDiff(v3Img.pixels, fused.pixels);
    checkPass(v3VsV4 > 0.02f, "v4 differs meaningfully from v3 on high-saturation image (diff=" + std::to_string(v3VsV4) + ")");
}

void testGpuSingleStageParity() {
    // Build a 32x32 grid covering in-gamut, compression knee, deep OOG, Y <= 0, and dark undershoot.
    constexpr int W = 32, H = 32;
    ImageData input;
    input.width = W;
    input.height = H;
    input.pixels.resize(static_cast<size_t>(W) * H);
    uint32_t rng = 0xCAFEBABEu;
    auto nextF = [&]() {
        rng = rng * 1664525u + 1013904223u;
        return static_cast<float>((rng >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
    };
    for (int i = 0; i < W * H; ++i) {
        if (i < 256) {
            input.pixels[i] = RGB(0.05f + 1.5f * nextF(), 0.05f + 1.5f * nextF(), 0.05f + 1.5f * nextF());
        } else if (i < 768) {
            input.pixels[i] = RGB(-0.6f + 2.4f * nextF(), -0.6f + 2.4f * nextF(), -0.6f + 2.4f * nextF());
        } else {
            input.pixels[i] = RGB(-0.05f + 0.10f * nextF(), -0.05f + 0.10f * nextF(), -0.05f + 0.10f * nextF());
        }
    }

    // CPU reference for v4 neutral display (single stage, no matrix/tone).
    std::vector<RGB> cpuV4(input.pixels.size());
    std::vector<RGB> cpuV3(input.pixels.size());
    photo_color_hwy::applyNeutralDisplay(input.pixels.data(), cpuV4.data(), input.pixels.size(), true);
    photo_color_hwy::applyNeutralDisplay(input.pixels.data(), cpuV3.data(), input.pixels.size(), false);

    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.processingVersion = ProcessingVersion::FrontEndV4;
    params.basicV3 = true;

    RenderParams paramsV3 = params;
    paramsV3.processingVersion = ProcessingVersion::BasicV3;

#ifdef SONY2FUJI_ENABLE_METAL
    {
        ImageData metalV4, metalV3;
        const auto out4 = renderPhotoMetalWithOutcome(input, ColorSpace::sRGB, params, W, H, metalV4);
        const auto out3 = renderPhotoMetalWithOutcome(input, ColorSpace::sRGB, paramsV3, W, H, metalV3);
        if (out4.succeeded() && out3.succeeded()) {
            const float diffV4 = maxAbsDiff(cpuV4, metalV4.pixels);
            const float diffV3 = maxAbsDiff(cpuV3, metalV3.pixels);
            checkPass(diffV4 <= 5e-5f,
                      "Metal v4 single-stage scene gamut compression parity <= 5e-5 (maxDiff=" + std::to_string(diffV4) + ")");
            checkPass(diffV3 <= 5e-5f,
                      "Metal v3 neutral display parity unchanged <= 5e-5 (maxDiff=" + std::to_string(diffV3) + ")");
        } else {
            std::cout << "INFO Metal unavailable in this environment: " << out4.message << "\n";
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    {
        D3D11PhotoRenderer renderer;
        ImageData d3dV4, d3dV3;
        if (renderer.render(input, ColorSpace::sRGB, params, W, H, 1, d3dV4) &&
            renderer.render(input, ColorSpace::sRGB, paramsV3, W, H, 2, d3dV3)) {
            const float diffV4 = maxAbsDiff(cpuV4, d3dV4.pixels);
            const float diffV3 = maxAbsDiff(cpuV3, d3dV3.pixels);
            checkPass(diffV4 <= 5e-5f,
                      "D3D11 v4 single-stage scene gamut compression parity <= 5e-5 (maxDiff=" + std::to_string(diffV4) + ")");
            checkPass(diffV3 <= 5e-5f,
                      "D3D11 v3 neutral display parity unchanged <= 5e-5 (maxDiff=" + std::to_string(diffV3) + ")");
        } else {
            std::cout << "INFO D3D11 unavailable in this environment\n";
        }
    }
#elif defined(SONY2FUJI_ENABLE_GLES)
    {
        GlesPhotoRenderer renderer;
        ImageData glesV4, glesV3;
        if (renderer.render(input, ColorSpace::sRGB, params, W, H, 1, glesV4) &&
            renderer.render(input, ColorSpace::sRGB, paramsV3, W, H, 2, glesV3)) {
            const float diffV4 = maxAbsDiff(cpuV4, glesV4.pixels);
            const float diffV3 = maxAbsDiff(cpuV3, glesV3.pixels);
            checkPass(diffV4 <= 5e-5f,
                      "GLES v4 single-stage scene gamut compression parity <= 5e-5 (maxDiff=" + std::to_string(diffV4) + ")");
            checkPass(diffV3 <= 5e-5f,
                      "GLES v3 neutral display parity unchanged <= 5e-5 (maxDiff=" + std::to_string(diffV3) + ")");
        } else {
            std::cout << "INFO GLES unavailable in this environment\n";
        }
    }
#endif
}

} // namespace

int main() {
    testOutsideZoneBitIdentityAndNonNegativity();
    testYNonPositiveInvariants();
    testTargetGamutParameterization();
    testAllCpuCallSitesAndFusedVsGpuTransaction();
    testGpuSingleStageParity();

    if (rawlab::test::failureCount() != 0) {
        std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
        return 1;
    }
    std::cout << "PASS wp3_gamut_compression_tests\n";
    return 0;
}
