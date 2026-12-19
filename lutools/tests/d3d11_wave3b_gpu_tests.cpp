#if defined(SONY2FUJI_ENABLE_D3D11)
#include "domain/effects/chroma_denoise.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/geometry/photo_geometry.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline.h"
#include "base/quantize_dither.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "backends/gpu/common/denoise.h"
#include "native_gpu_test_support.h"
#include "test_harness.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sony2fuji;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

ImageData makeTestFloatImage(int width, int height) {
    ImageData img(width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(std::max(1, width - 1));
            const float v = static_cast<float>(y) / static_cast<float>(std::max(1, height - 1));
            const float noise = static_cast<float>(((x * 73 + y * 139 + x * y * 17) % 29) - 14) * 0.008f;
            const float r = std::clamp(0.15f + 0.65f * u + noise, 0.01f, 0.99f);
            const float g = std::clamp(0.18f + 0.55f * v - 0.5f * noise, 0.01f, 0.99f);
            const float b = std::clamp(0.20f + 0.50f * (1.0f - u) + 0.7f * noise, 0.01f, 0.99f);
            img.at(x, y) = {r, g, b};
        }
    }
    return img;
}

int maxBufferDiff(const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
    require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes &&
        a.data != nullptr && b.data != nullptr, "OwnedPixelBuffer dimensions/bytes match");
    const auto* pa = static_cast<const uint8_t*>(a.data);
    const auto* pb = static_cast<const uint8_t*>(b.data);
    int maxDiff = 0;
    for (size_t i = 0; i < a.sizeBytes; ++i) {
        maxDiff = std::max(maxDiff, std::abs(int(pa[i]) - int(pb[i])));
    }
    return maxDiff;
}

float maxImageFloatDiff(const ImageData& a, const ImageData& b) {
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(),
        "ImageData dimensions match");
    float maxDiff = 0.0f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        maxDiff = std::max({maxDiff,
            std::abs(a.pixels[i].r - b.pixels[i].r),
            std::abs(a.pixels[i].g - b.pixels[i].g),
            std::abs(a.pixels[i].b - b.pixels[i].b)});
    }
    return maxDiff;
}

void testUnifiedDeviceAndOver16MiBResidency() {
    // 1. Unified ID3D11Device sharing via ScopedFilterContext + concurrent threads (no 2nd device / global mutex).
    D3D11PhotoRenderer renderer;
    ImageData smallImg = makeTestFloatImage(64, 48);
    RenderParams rpSmall;
    rpSmall.inputType = RenderInputType::Buffer;
    rpSmall.intent = RenderIntent::Final;
    rpSmall.preserveSourceResolution = true;
    ImageData outSmall;
    require(renderer.renderWithOutcome(smallImg, ColorSpace::sRGB, rpSmall, 64, 48, 1, outSmall).succeeded(),
        "Initial D3D11 render succeeds");
    void* dev = renderer.d3d11DeviceHandle();
    void* ctx = renderer.d3d11ContextHandle();
    require(dev != nullptr && ctx != nullptr, "D3D11PhotoRenderer exposes native device & context handles");

    constexpr int w = 64, h = 64;
    std::vector<float> guide(size_t(w) * h * 3u, 0.5f), srcPlane(size_t(w) * h * 2u, 0.25f);
    for (int i = 0; i < w * h; ++i) {
        const float g = 0.2f + 0.6f * static_cast<float>(i % w) / w;
        guide[size_t(i) * 3u + 0u] = g;
        guide[size_t(i) * 3u + 1u] = g * 0.9f;
        guide[size_t(i) * 3u + 2u] = g * 0.8f;
        srcPlane[size_t(i) * 2u + 0u] = g + ((i % 3) - 1) * 0.05f;
        srcPlane[size_t(i) * 2u + 1u] = g - ((i % 5) - 2) * 0.03f;
    }
    std::vector<float> outA(size_t(w) * h * 2u, 0.0f), outB(size_t(w) * h * 2u, 0.0f);
    bool okA = false, okB = false;
    {
        FilterExecutionContext fctx;
        fctx.nativeDevice = dev;
        fctx.nativeQueue = ctx;
        fctx.device = createD3D11FilterDevice(dev, ctx);
        ScopedFilterContext scope(&fctx);
        okA = fctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outA.data());
    }
    std::thread t1([&]() {
        FilterExecutionContext fctx;
        fctx.device = createD3D11FilterDevice(nullptr, nullptr);
        ScopedFilterContext scope(&fctx);
        okB = fctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outB.data());
    });
    t1.join();
    require(okA && okB, "Shared-device and standalone ScopedFilterContext D3D11 filter calls succeeded");
    for (size_t i = 0; i < outA.size(); ++i) {
        require(std::isfinite(outA[i]) && std::abs(outA[i] - outB[i]) <= 1e-6f,
            "Shared-device D3D11 filter output matches standalone output");
    }

    // 2. >16 MiB (>1.4 MP) image stays GPU-resident on discrete GPU & reuses c.source across slider drags!
    // 1800 x 900 x 12 bytes = 19.44 MiB (> 16 MiB, well under RTX 4090 D 256 MiB resident budget).
    D3D11PhotoRenderer bigRenderer;
    ImageData bigImg = makeTestFloatImage(1800, 900);
    RenderParams rpBig;
    rpBig.inputType = RenderInputType::Buffer;
    rpBig.intent = RenderIntent::Preview;
    rpBig.exposureEV = 0.25f;
    rpBig.preserveSourceResolution = true;
    ImageData bigOut1, bigOut2;
    const auto o1 = bigRenderer.renderWithOutcome(bigImg, ColorSpace::sRGB, rpBig, 1800, 900, 42, bigOut1);
    require(o1.succeeded(), ">16 MiB D3D11 first render succeeds");
    require(bigRenderer.lastRenderResident(), ">16 MiB (19.44 MiB) stays GPU-resident on discrete D3D11 GPU");
    require(bigRenderer.sourceUploadCount() == 1 && bigRenderer.sourceCacheBytes() >= size_t(1800) * 900 * sizeof(RGB),
        ">16 MiB render caches full-frame source buffer cleanly");

    rpBig.exposureEV = 0.75f;
    rpBig.contrast = 1.15f;
    const auto o2 = bigRenderer.renderWithOutcome(bigImg, ColorSpace::sRGB, rpBig, 1800, 900, 42, bigOut2);
    require(o2.succeeded() && bigRenderer.lastRenderResident(), ">16 MiB slider drag stays resident");
    require(bigRenderer.sourceUploadCount() == 1,
        ">16 MiB slider drag reuses cached c.source without re-upload (uploads=" +
        std::to_string(bigRenderer.sourceUploadCount()) + ")");
}

void testD3D11BasicToneFieldAndAtmosphereGpuZeroReadback() {
    D3D11PhotoRenderer renderer;
    ImageData input = makeTestFloatImage(160, 120);
    DehazeAnalysis dCache;
    ClarityField cCache;
    uint64_t basicBuilds = 0;

    RenderParams rp;
    rp.inputType = RenderInputType::Buffer;
    rp.intent = RenderIntent::Preview;
    rp.processingVersion = ProcessingVersion::BasicV3;
    rp.basicV3 = true;
    rp.basicTone.highlights = -0.35f;
    rp.basicTone.shadows = 0.30f;
    rp.computeBasicToneFieldOnGpu = true;
    rp.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
    rp.basicToneGpuScalarExposure = 1.0f;
    rp.basicToneFieldBuildCounter = &basicBuilds;
    rp.atmosphere.dehaze = 0.45f;
    rp.atmosphere.clarity = 0.35f;
    rp.dehazeCache = &dCache;
    rp.clarityCache = &cCache;
    rp.preserveSourceResolution = true;

    ImageData gpuPreview1;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, 160, 120, 7, gpuPreview1).succeeded(),
        "D3D11 GPU BasicV3+Dehaze+Clarity preview succeeds");
    require(renderer.readbackCount() == 1,
        "Preview BasicV3+Dehaze+Clarity performs only 1 final readback (0 mid-pipeline readbacks)");
    require(basicBuilds == 1 && dCache.builds == 1 && cCache.builds == 1,
        "First render builds GPU BasicToneV3, DehazeAnalysis, and ClarityField once");

    // Drag clarity only: BasicToneV3 base field, DehazeAnalysis, AND ClarityField must reuse GPU caches!
    rp.atmosphere.clarity = 0.55f;
    ImageData gpuPreviewClarity;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, 160, 120, 7, gpuPreviewClarity).succeeded(),
        "D3D11 GPU clarity slider drag succeeds");
    require(basicBuilds == 1 && dCache.builds == 1 && cCache.builds == 1,
        "Clarity-only slider drag reuses cached GPU BasicToneV3, DehazeAnalysis, and ClarityField");

    // Drag dehaze & exposureEV: BasicToneV3 base field must still reuse cache (exposure only re-evaluates stage 4)!
    rp.atmosphere.dehaze = 0.70f;
    rp.basicToneGpuScalarExposure = 1.25f;
    rp.exposureEV = std::log2(1.25f);
    ImageData gpuPreview2;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, 160, 120, 7, gpuPreview2).succeeded(),
        "D3D11 GPU exposure+dehaze slider drag succeeds");
    require(basicBuilds == 1,
        "Exposure+dehaze slider drag reuses cached GPU BasicToneV3 base field");
    require(renderer.readbackCount() == 3,
        "Preview renders still perform only 1 final readback each");

    // Compare Final GPU Dehaze+Clarity+BasicV3 (fresh revision so Final builds & syncs caches) vs CPU stage reference!
    rp.intent = RenderIntent::Final;
    ImageData gpuFinal;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, 160, 120, 8, gpuFinal).succeeded(),
        "D3D11 GPU Final render succeeds");
    require(!dCache.slope.empty() && !cCache.medium.empty(),
        "Final render syncs GPU DehazeAnalysis and ClarityField back into caches");

    RenderParams rpCpu = rp;
    rpCpu.computeBasicToneFieldOnGpu = false;
    const ColorConverter::Matrix3x3 identity{{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}}};
    const auto cpuField = buildBasicToneV3Field(input.pixels.data(), input.width, input.height,
        identity, RGB(1.25f, 1.25f, 1.25f), input.width, input.height);
    rpCpu.basicToneField = std::make_shared<BasicToneV3Field>(cpuField);
    rpCpu.dehazeCache = nullptr;
    rpCpu.clarityCache = nullptr;
    ImageData cpuRef = input;
    CpuStagePass cpuPass{};
    cpuPass.basicV3 = true;
    cpuPass.basicTone = rp.basicTone;
    cpuPass.exposureWB = RGB(1.25f, 1.25f, 1.25f);
    cpuPass.basicField = rpCpu.basicToneField.get();
    cpuPass.lookConfig.mode = GpuMode::Off;
    require(runCpuStageChain(cpuRef, rpCpu, cpuPass) == RenderStatus::Ok, "CPU BasicV3+Dehaze+Clarity reference");
    const float atmoDiff = maxImageFloatDiff(gpuFinal, cpuRef);
    std::cout << "Wave3B D3D11 BasicV3+Dehaze+Clarity float maxDiff=" << atmoDiff << '\n';
    require(atmoDiff <= 5e-3f,
        "D3D11 GPU BasicV3+Dehaze+Clarity float parity <= 5e-3 (got " + std::to_string(atmoDiff) + ")");
}

void testD3D11FusedChromaDenoise() {
    D3D11PhotoRenderer renderer;
    ImageData input = makeTestFloatImage(128, 96);

    RenderParams rpBypass;
    rpBypass.inputType = RenderInputType::Buffer;
    rpBypass.intent = RenderIntent::Final;
    rpBypass.preserveSourceResolution = true;
    ImageData srgbBase;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rpBypass, 128, 96, 0, srgbBase).succeeded(),
        "Chroma base sRGB render succeeded");

    for (int mode : {1, 2}) {
        RenderParams rp;
        rp.inputType = RenderInputType::Buffer;
        rp.intent = RenderIntent::Final;
        rp.chromaDenoise = mode;
        rp.preserveSourceResolution = true;

        const uint64_t readsBefore = renderer.readbackCount();
        ImageData gpuOut;
        const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, 128, 96, 0, gpuOut);
        require(outcome.succeeded(), "Fused D3D11 chroma denoise succeeded for mode=" + std::to_string(mode));
        require(renderer.readbackCount() == readsBefore + 1,
            "Fused D3D11 chroma denoise performs only 1 final readback (0 mid-pipeline readbacks)");

        ImageData cpuOut = srgbBase;
        require(applyChromaDenoiseWorking(cpuOut, mode, nullptr, GpuMode::Off) == ErrorCode::Success,
            "CPU chroma denoise reference succeeded");
        const float maxChromaDiff = maxImageFloatDiff(gpuOut, cpuOut);
        std::cout << "Wave3B Fused D3D11 ChromaDenoise mode=" << mode
                  << " float maxDiff=" << maxChromaDiff << '\n';
        require(maxChromaDiff <= 2e-4f,
            "Fused D3D11 chroma denoise float parity <= 2e-4 (got " + std::to_string(maxChromaDiff) + ")");
    }
}

// #936：宽于约 7476 px 的图，guided 暂存按 16 MiB 只放得下不足 2×halo 行，分条却按带 halo 的行数读写。
// D3D11 越界读回 0、越界写被丢弃，结果可重复但偏离 CPU；用高噪声宽图同时核对重复一致和 CPU 对照。
// 底色不能是中性灰：读回 0 的系数会把色度清零，在灰底上恰好像“降噪干净”，对照就测不出来。
void testD3D11FusedChromaDenoiseWideImage() {
    constexpr int kWidth = 8192;
    constexpr int kHeight = 160;
    ImageData input(kWidth, kHeight);
    std::mt19937 rng(936);
    std::normal_distribution<float> noise(0.0f, 0.025f);
    for (auto& p : input.pixels) p = {0.55f + noise(rng), 0.45f + noise(rng), 0.35f + noise(rng)};

    D3D11PhotoRenderer renderer;
    RenderParams bypass;
    bypass.inputType = RenderInputType::Buffer;
    bypass.intent = RenderIntent::Final;
    bypass.preserveSourceResolution = true;
    ImageData srgbBase;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, bypass, kWidth, kHeight, 0, srgbBase).succeeded(),
        "Wide chroma base sRGB render succeeded");

    for (int mode : {1, 2}) {
        RenderParams rp = bypass;
        rp.chromaDenoise = mode;
        ImageData first, second;
        const auto firstOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, kWidth, kHeight, 0, first);
        require(firstOutcome.succeeded(), "Wide fused D3D11 chroma render succeeded (mode=" + std::to_string(mode) +
            "): " + firstOutcome.message);
        require(renderer.lastRenderResident(), "Wide fused D3D11 chroma render stays GPU-resident");
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, kWidth, kHeight, 0, second).succeeded(),
            "Second wide fused D3D11 chroma render succeeded (mode=" + std::to_string(mode) + ")");
        require(first.pixels.size() == second.pixels.size() &&
            std::memcmp(first.pixels.data(), second.pixels.data(), first.pixels.size() * sizeof(RGB)) == 0,
            "Wide fused D3D11 chroma denoise repeats byte for byte (mode=" + std::to_string(mode) + ")");

        ImageData cpuOut = srgbBase;
        ChromaDenoiseDiagnostics diagnostics;
        require(applyChromaDenoiseWorking(cpuOut, mode, &diagnostics, GpuMode::Off) == ErrorCode::Success &&
            diagnostics.applied, "CPU chroma denoise reference applied on the wide noisy image");
        require(maxImageFloatDiff(cpuOut, srgbBase) > 1e-2f, "Wide noisy image is strong enough to be denoised");
        const float maxDiff = maxImageFloatDiff(first, cpuOut);
        std::cout << "Wave3B Fused D3D11 ChromaDenoise wide " << kWidth << "x" << kHeight << " mode=" << mode
                  << " float maxDiff=" << maxDiff << '\n';
        // 滤波真正生效时 GPU 与 OpenCV guided 的浮点差约 3e-3（Metal 窄图实测，与本缺陷无关），沿用 GLES 色度对照的 5e-3。
        require(maxDiff <= 5e-3f, "Wide fused D3D11 chroma denoise float parity <= 5e-3 (got " +
            std::to_string(maxDiff) + ")");
    }
}

void testD3D11GeometrySharpenAndDirectReadback() {
    D3D11PhotoRenderer renderer;
    ImageData input = makeTestFloatImage(120, 90);

    // 1. Identity geometry bypass <= 1e-5f
    RenderParams bypassRp;
    bypassRp.inputType = RenderInputType::Buffer;
    bypassRp.intent = RenderIntent::Final;
    bypassRp.applyGeometryOnGpu = true;
    ImageData expectedSrgb = input;
    CpuStagePass cpuPass{};
    cpuPass.lookConfig.mode = GpuMode::Off;
    require(runCpuStageChain(expectedSrgb, bypassRp, cpuPass) == RenderStatus::Ok, "CPU stage reference");

    ImageData bypassOut;
    require(renderer.renderWithOutcome(input, ColorSpace::sRGB, bypassRp, 120, 90, 0, bypassOut).succeeded(),
        "Bypass geometry succeeds");
    const float geomBypassDiff = maxImageFloatDiff(bypassOut, expectedSrgb);
    std::cout << "Wave3B D3D11 Geometry bypass maxDiff=" << geomBypassDiff << '\n';
    require(geomBypassDiff <= 1e-5f, "Bypass matches <= 1e-5");

    // 2. Non-trivial geometry (crop + quarter turn + flip + straighten + perspective) <= 4e-5f
    GeometryOptions geom;
    geom.crop_x = 0.1f;
    geom.crop_y = 0.125f;
    geom.crop_width = 0.75f;
    geom.crop_height = 0.7f;
    geom.quarter_turns = 1;
    geom.flip_horizontal = true;
    geom.straighten_degrees = 11.5f;
    geom.perspective_horizontal = 0.25f;
    geom.perspective_vertical = -0.2f;
    require(geom.valid() && geom.active(), "Geometry valid");

    const auto outSz = geometryOutputSize(input.width, input.height, geom);
    RenderParams geomRp;
    geomRp.inputType = RenderInputType::Buffer;
    geomRp.intent = RenderIntent::Final;
    geomRp.geometry = geom;
    geomRp.applyGeometryOnGpu = true;
    ImageData gpuGeomOut;
    const auto gOutcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, geomRp, static_cast<uint32_t>(outSz.first), static_cast<uint32_t>(outSz.second),
        0, gpuGeomOut);
    require(gOutcome.succeeded() && gOutcome.appliedGeometry, "D3D11 geometry transform ran");

    ImageData cpuGeomOut = expectedSrgb;
    require(applyGeometry(cpuGeomOut, geom) == ErrorCode::Success, "CPU geometry reference");
    const float geomFloatDiff = maxImageFloatDiff(gpuGeomOut, cpuGeomOut);
    std::cout << "Wave3B D3D11 Geometry float maxDiff=" << geomFloatDiff << '\n';
    require(geomFloatDiff <= 4e-5f,
        "D3D11 geometry float parity <= 4e-5 (got " + std::to_string(geomFloatDiff) + ")");

    // 3. Full Pipeline Force with Geometry + OutputSharpening::Standard + TPDF RGB8/RGBA8 direct readback
    // Test both even (120x90) and odd byte-tail (119x89) dimensions!
    for (const auto dims : {std::pair<int, int>{120, 90}, std::pair<int, int>{119, 89}}) {
        ImageData srcImg = makeTestFloatImage(dims.first, dims.second);
        std::vector<uint8_t> srcBytes(static_cast<size_t>(dims.first) * dims.second * 3u);
        for (size_t i = 0; i < srcImg.pixels.size(); ++i) {
            srcBytes[i * 3 + 0] = static_cast<uint8_t>(std::lround(std::clamp(srcImg.pixels[i].r, 0.0f, 1.0f) * 255.0f));
            srcBytes[i * 3 + 1] = static_cast<uint8_t>(std::lround(std::clamp(srcImg.pixels[i].g, 0.0f, 1.0f) * 255.0f));
            srcBytes[i * 3 + 2] = static_cast<uint8_t>(std::lround(std::clamp(srcImg.pixels[i].b, 0.0f, 1.0f) * 255.0f));
        }

        for (RenderOutputFormat fmt : {RenderOutputFormat::RGB8, RenderOutputFormat::RGBA8}) {
            Pipeline gpuPipe, cpuPipe;
            gpuPipe.setGpuConfig(GpuMode::Force);
            cpuPipe.setGpuConfig(GpuMode::Off);
            require(gpuPipe.setGeometry(geom) == RenderStatus::Ok, "setGeometry gpu");
            require(cpuPipe.setGeometry(geom) == RenderStatus::Ok, "setGeometry cpu");
            require(gpuPipe.setPerspective(geom.perspective_horizontal, geom.perspective_vertical) == RenderStatus::Ok, "setPersp gpu");
            require(cpuPipe.setPerspective(geom.perspective_horizontal, geom.perspective_vertical) == RenderStatus::Ok, "setPersp cpu");

            RenderParams req;
            req.inputType = RenderInputType::Buffer;
            req.inputPixels = srcBytes.data();
            req.inputWidth = static_cast<uint32_t>(dims.first);
            req.inputHeight = static_cast<uint32_t>(dims.second);
            req.inputPixelFormat = PixelBufferFormat::RGB8;
            req.inputColorSpace = ColorSpace::sRGB;
            req.inputIsLinear = true;
            req.outputTarget = RenderOutputTarget::Buffer;
            req.outputFormat = fmt;
            req.outputSharpening = OutputSharpening::Standard;
            req.sizeMode = RenderSizeMode::Native;
            req.intent = RenderIntent::Final;

            OwnedPixelBuffer gpuBuf, cpuBuf;
            require(gpuPipe.process(req, &gpuBuf) == RenderStatus::Ok, "D3D11 Force Geometry+Sharpen+TPDF");
            require(gpuPipe.lastBackend() == RenderBackend::D3d11 &&
                    gpuPipe.gpuFallbackReason() == GpuFallbackReason::None,
                "D3D11 Force admitted geometry with zero fallback");
            require(cpuPipe.process(req, &cpuBuf) == RenderStatus::Ok, "CPU Geometry+Sharpen+TPDF");
            const int endDiff = maxBufferDiff(gpuBuf, cpuBuf);
            std::cout << "Wave3B D3D11 Geometry+OutputSharpen+TPDF (" << dims.first << "x" << dims.second << " "
                      << (fmt == RenderOutputFormat::RGBA8 ? "RGBA8" : "RGB8")
                      << ") maxDiff=" << endDiff << " DN\n";
            require(endDiff <= 2, "D3D11 Geometry+OutputSharpen+TPDF <= 2 DN");
        }
    }
}

} // namespace

int main() {
    if (!rawlabtest::nativeGpuAvailable() || rawlabtest::nativeBackend != SONY2FUJI_BACKEND_D3D11) {
        std::cout << "SKIP d3d11_wave3b_gpu_tests: no hardware D3D11 GPU adapter available\n";
        return 77;
    }
    try {
        testUnifiedDeviceAndOver16MiBResidency();
        testD3D11BasicToneFieldAndAtmosphereGpuZeroReadback();
        testD3D11FusedChromaDenoise();
        testD3D11FusedChromaDenoiseWideImage();
        testD3D11GeometrySharpenAndDirectReadback();
        std::cout << "PASS: Wave 3B D3D11 unified device, >16 MiB residency, GPU guidance fields, fused chroma denoise, geometry, output sharpening & TPDF uint8 readback\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
#elif defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES)
#include <iostream>
int main() {
    std::cout << "SKIP d3d11_wave3b_gpu_tests: D3D11 backend not enabled on this platform\n";
    return 77;
}
#else
#include <iostream>
int main() {
    std::cout << "SKIP d3d11_wave3b_gpu_tests: D3D11 backend not enabled\n";
    return 77;
}
#endif
