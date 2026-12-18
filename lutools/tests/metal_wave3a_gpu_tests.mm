#include "core/chroma_denoise.h"
#include "core/photo_atmosphere.h"
#include "core/photo_geometry.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline.h"
#include "core/quantize_dither.h"
#include "gpu/compute_denoise.h"
#include "gpu/denoise.h"
#include "gpu/metal_denoise.h"
#include "gpu/metal_library_loader.h"
#include "gpu/photo_gpu.h"
#include "native_gpu_test_support.h"
#include "test_harness.h"

#include <Metal/Metal.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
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
void testLazyOptionalMetalLibraryLoading() {
    // Must run before any spatial/effects/dcp/filmOptics GPU pass in this process so cold startup
    // behavior on default RAW open is verified: only photo_core should compile on a neutral render.
    const PhotoGpuCapabilities baseCaps = queryMetalPhotoCapabilities(64u, 64u);
    require(baseCaps.compiled && baseCaps.ready, "Core Metal photo capabilities must be ready");
    require(MetalPhotoRenderer::loadedLibraryMask() == kMetalLibCore,
        "Cold queryMetalPhotoCapabilities must only load photo_core (deferring spatial/effects/dcp/film_optics)");

    ImageData input = makeTestFloatImage(64, 48);
    RenderParams basic{};
    basic.intent = RenderIntent::Preview;
    basic.exposureEV = 0.25f;
    ImageData outBasic;
    MetalPhotoRenderer renderer;
    const auto basicOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, basic, 64, 48, 1u, outBasic);
    require(basicOutcome.succeeded(), "Basic Metal photo render succeeds with only core library loaded");
    require(MetalPhotoRenderer::loadedLibraryMask() == kMetalLibCore,
        "Default photo render must not eagerly compile photo_spatial, photo_effects, photo_dcp, or photo_film_optics");

    RenderParams fx = basic;
    fx.effects.vignetteAmount = -25.0f;
    ImageData outFx;
    const auto fxOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, fx, 64, 48, 1u, outFx);
    require(fxOutcome.succeeded(), "Effects Metal render lazily compiles photo_effects and succeeds");
    require(MetalPhotoRenderer::loadedLibraryMask() == (kMetalLibCore | kMetalLibEffects),
        "Effects render must only add photo_effects without compiling spatial, dcp, or film_optics");

    RenderParams fo = basic;
    fo.filmOptics.halationAmount = 0.35f;
    ImageData outFo;
    const auto foOutcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, fo, 64, 48, 1u, outFo);
    require(foOutcome.succeeded(), "FilmOptics Metal render lazily compiles photo_film_optics and succeeds");
    require(MetalPhotoRenderer::loadedLibraryMask() == (kMetalLibCore | kMetalLibEffects | kMetalLibFilmOptics),
        "FilmOptics render must only add photo_film_optics without compiling spatial or dcp");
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

struct EnvVarGuard {
    std::string name;
    std::string prev;
    bool hadPrev = false;
    EnvVarGuard(const char* n, const std::string& val) : name(n) {
        if (const char* old = std::getenv(n)) {
            hadPrev = true;
            prev = old;
        }
        setenv(n, val.c_str(), 1);
    }
    ~EnvVarGuard() {
        if (hadPrev) setenv(name.c_str(), prev.c_str(), 1);
        else unsetenv(name.c_str());
    }
};

struct TempArchiveDirGuard {
    std::filesystem::path dir;
    explicit TempArchiveDirGuard(const std::string& tag) {
        dir = std::filesystem::temp_directory_path() / ("rawlab_wave3a_metal_arch_" + tag);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempArchiveDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void testZeroCopyRawCacheAndGpuFields(const std::string& rawPath) {
    Pipeline gpuPipe;
    gpuPipe.setGpuConfig(GpuMode::Force);
    require(gpuPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "BasicV3");
    gpuPipe.setInteractivePreview(true);
    gpuPipe.setViewportPreview(false);

    Pipeline cpuPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    require(cpuPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "CPU BasicV3");
    cpuPipe.setInteractivePreview(true);
    cpuPipe.setViewportPreview(false);

    RenderParams rp;
    rp.inputType = RenderInputType::Raw;
    rp.inputPath = rawPath;
    rp.highlights = -0.45f;
    rp.shadows = 0.55f;
    rp.contrast = 1.0f;
    rp.saturation = 1.0f;
    rp.intent = RenderIntent::Preview;
    rp.sizeMode = RenderSizeMode::LimitLongEdge;
    rp.longEdge = 256;
    rp.outputTarget = RenderOutputTarget::Buffer;
    rp.outputFormat = RenderOutputFormat::RGB8;

    OwnedPixelBuffer gpuOut1, cpuOut1;
    const uint64_t cmdBefore1 = gpuPipe.metalCommandBuffers();
    require(gpuPipe.process(rp, &gpuOut1) == RenderStatus::Ok, "GPU BasicV3 preview render 1");
    require(cpuPipe.process(rp, &cpuOut1) == RenderStatus::Ok, "CPU BasicV3 preview render 1");
    require(gpuPipe.lastBackend() == RenderBackend::Metal, "Executed on Metal");
    require(gpuPipe.metalLastSourceZeroCopy(), "rawCache_ bound via newBufferWithBytesNoCopy zero-copy");
    require(gpuPipe.metalCommandBuffers() == cmdBefore1 + 1,
        "GPU BasicV3 preview uses single MTLCommandBuffer");
    require(gpuPipe.basicToneFieldBuildCount() == 1, "GPU BasicToneV3Field built once");
    const int btDiff1 = maxBufferDiff(gpuOut1, cpuOut1);
    std::cout << "Wave3A BasicToneV3Field zero-copy GPU parity maxDiff=" << btDiff1 << " DN\n";
    require(btDiff1 <= 2, "BasicToneV3Field GPU/CPU parity <= 2 DN");

    // Drag exposureEV: BasicToneV3Field base stays cached on GPU (buildCount remains 1).
    rp.exposureEV = -0.85f;
    OwnedPixelBuffer gpuOut2, cpuOut2;
    require(gpuPipe.process(rp, &gpuOut2) == RenderStatus::Ok, "GPU BasicV3 exposure drag");
    require(cpuPipe.process(rp, &cpuOut2) == RenderStatus::Ok, "CPU BasicV3 exposure drag");
    require(gpuPipe.basicToneFieldBuildCount() == 1,
        "GPU BasicToneV3Field reused across exposure drag (builds=" +
        std::to_string(gpuPipe.basicToneFieldBuildCount()) + ")");
    require(maxBufferDiff(gpuOut2, cpuOut2) <= 2, "Exposure-derived BasicToneV3Field <= 2 DN");

    // GPU Dehaze + Clarity in one command buffer without mid-pipeline readbacks/flushes.
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.65f, 0.55f, 0.0f}) == RenderStatus::Ok, "setAtmo");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.65f, 0.55f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo");
    const uint64_t cmdBeforeAtmo = gpuPipe.metalCommandBuffers();
    OwnedPixelBuffer gpuAtmo1, cpuAtmo1;
    require(gpuPipe.process(rp, &gpuAtmo1) == RenderStatus::Ok, "GPU Dehaze+Clarity 1");
    require(cpuPipe.process(rp, &cpuAtmo1) == RenderStatus::Ok, "CPU Dehaze+Clarity 1");
    require(gpuPipe.metalCommandBuffers() == cmdBeforeAtmo + 1,
        "Dehaze+Clarity executes inside 1 MTLCommandBuffer (no mid-pipeline flush)");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 1,
        "Dehaze & Clarity fields built once");
    const int atmoDiff1 = maxBufferDiff(gpuAtmo1, cpuAtmo1);
    std::cout << "Wave3A Dehaze+Clarity resident Metal parity maxDiff=" << atmoDiff1 << " DN\n";
    require(atmoDiff1 <= 2, "Dehaze+Clarity GPU/CPU parity <= 2 DN");

    // Clarity-only drag reuses BOTH DehazeAnalysis & ClarityField on GPU.
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.55f, 0.0f}) == RenderStatus::Ok, "setAtmo 2");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.55f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo 2");
    OwnedPixelBuffer gpuAtmo2, cpuAtmo2;
    require(gpuPipe.process(rp, &gpuAtmo2) == RenderStatus::Ok, "GPU Dehaze+Clarity 2");
    require(cpuPipe.process(rp, &cpuAtmo2) == RenderStatus::Ok, "CPU Dehaze+Clarity 2");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 1,
        "Clarity-only slider drag reuses both Dehaze & Clarity GPU caches");
    require(maxBufferDiff(gpuAtmo2, cpuAtmo2) <= 2, "Reused Dehaze+Clarity <= 2 DN");

    // Dehaze drag reuses DehazeAnalysis (1) and invalidates ClarityField (2, since dehaze precedes clarity).
    require(gpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.80f, 0.0f}) == RenderStatus::Ok, "setAtmo 3");
    require(cpuPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.80f, 0.0f}) == RenderStatus::Ok, "cpu setAtmo 3");
    OwnedPixelBuffer gpuAtmo3, cpuAtmo3;
    require(gpuPipe.process(rp, &gpuAtmo3) == RenderStatus::Ok, "GPU Dehaze+Clarity 3");
    require(cpuPipe.process(rp, &cpuAtmo3) == RenderStatus::Ok, "CPU Dehaze+Clarity 3");
    require(gpuPipe.dehazeAnalysisBuilds() == 1 && gpuPipe.clarityFieldBuilds() == 2,
        "Dehaze drag reuses DehazeAnalysis (1) and rebuilds ClarityField (2)");
    require(maxBufferDiff(gpuAtmo3, cpuAtmo3) <= 2, "Dehaze drag Clarity rebuild <= 2 DN");

    // Unaligned ImageData span falls back cleanly without zero-copy and produces identical result.
    ImageData src = makeTestFloatImage(64, 48);
    MetalPhotoRenderer renderer;
    RenderParams rpBuf;
    rpBuf.inputType = RenderInputType::Buffer;
    rpBuf.intent = RenderIntent::Final;
    rpBuf.sizeMode = RenderSizeMode::Native;
    ImageData expectedSrgb = src;
    CpuStagePass cpuPass{};
    cpuPass.lookConfig.mode = GpuMode::Off;
    require(runCpuStageChain(expectedSrgb, rpBuf, cpuPass) == RenderStatus::Ok, "CPU bypass reference");

    ImageData outUnaligned;
    const auto outcome = renderer.renderWithOutcome(src, ColorSpace::sRGB, rpBuf, 64, 48, 0, outUnaligned);
    require(outcome.succeeded(), "Unaligned MetalPhotoRenderer render succeeds");
    require(!renderer.lastSourceZeroCopy(), "std::vector unaligned source falls back from zero-copy");
    const float unalignedBypassDiff = maxImageFloatDiff(outUnaligned, expectedSrgb);
    std::cout << "Wave3A unaligned bypass float maxDiff=" << unalignedBypassDiff << '\n';
    require(unalignedBypassDiff <= 1e-5f, "Bypass render matches CPU reference <= 1e-5");
}

void testFusedMetalChromaDenoise() {
    ImageData input = makeTestFloatImage(128, 96);
    MetalPhotoRenderer renderer;
    for (int mode : {1, 2}) {
        RenderParams rp;
        rp.inputType = RenderInputType::Buffer;
        rp.intent = RenderIntent::Final;
        rp.chromaDenoise = mode;
        rp.preserveSourceResolution = true;

        const uint64_t cmdsBefore = renderer.commandBufferCount();
        ImageData gpuOut;
        const auto outcome = renderer.renderWithOutcome(
            input, ColorSpace::sRGB, rp, 128, 96, 0, gpuOut);
        require(outcome.succeeded(), "Fused Metal chroma denoise succeeded for mode=" + std::to_string(mode));
        require(renderer.commandBufferCount() == cmdsBefore + 1,
            "Fused Metal chroma denoise used exactly 1 MTLCommandBuffer (mode=" + std::to_string(mode) + ")");

        // Obtain exact GPU pre-chroma display-sRGB input by rendering bypass on the same MetalPhotoRenderer,
        // then run CPU applyChromaDenoiseWorking on that exact image so the parity test isolates chromaDenoise!
        RenderParams rpBypass;
        rpBypass.inputType = RenderInputType::Buffer;
        rpBypass.intent = RenderIntent::Final;
        rpBypass.preserveSourceResolution = true;
        ImageData srgbBase;
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rpBypass, 128, 96, 0, srgbBase).succeeded(),
            "Chroma base sRGB render succeeded");

        ImageData cpuOut = srgbBase;
        require(applyChromaDenoiseWorking(cpuOut, mode, nullptr, GpuMode::Off) == ErrorCode::Success,
            "CPU chroma denoise reference succeeded");
        const float maxChromaDiff = maxImageFloatDiff(gpuOut, cpuOut);
        std::cout << "Wave3A Fused Metal ChromaDenoise mode=" << mode
                  << " float maxDiff=" << maxChromaDiff << '\n';
        require(maxChromaDiff <= 2e-4f,
            "Fused Metal chroma denoise float parity <= 2e-4 (got " + std::to_string(maxChromaDiff) + ")");
    }
}

// #936：宽于约 7476 px 的图，guided 暂存按 16 MiB 只放得下不足 2×halo 行，分条却按带 halo 的行数读写，
// 越过缓冲末尾后同一输入每次结果都不同。用高噪声宽图确认两次结果逐字节一致且与 CPU 一致。
// 底色不能是中性灰：越界读回 0 时（如开启 shader validation）色度被清零，在灰底上恰好像“降噪干净”。
void testFusedMetalChromaDenoiseWideImageIsDeterministic() {
    constexpr int kWidth = 8192;
    constexpr int kHeight = 160;
    ImageData input(kWidth, kHeight);
    std::mt19937 rng(936);
    std::normal_distribution<float> noise(0.0f, 0.025f);
    for (auto& p : input.pixels) p = {0.55f + noise(rng), 0.45f + noise(rng), 0.35f + noise(rng)};

    MetalPhotoRenderer renderer;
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
        require(firstOutcome.succeeded(), "Wide fused Metal chroma render succeeded (mode=" + std::to_string(mode) +
            "): " + firstOutcome.message);
        require(renderer.renderWithOutcome(input, ColorSpace::sRGB, rp, kWidth, kHeight, 0, second).succeeded(),
            "Second wide fused Metal chroma render succeeded (mode=" + std::to_string(mode) + ")");
        require(first.pixels.size() == second.pixels.size() &&
            std::memcmp(first.pixels.data(), second.pixels.data(), first.pixels.size() * sizeof(RGB)) == 0,
            "Wide fused Metal chroma denoise repeats byte for byte (mode=" + std::to_string(mode) + ")");

        ImageData cpuOut = srgbBase;
        ChromaDenoiseDiagnostics diagnostics;
        require(applyChromaDenoiseWorking(cpuOut, mode, &diagnostics, GpuMode::Off) == ErrorCode::Success &&
            diagnostics.applied, "CPU chroma denoise reference applied on the wide noisy image");
        require(maxImageFloatDiff(cpuOut, srgbBase) > 1e-2f, "Wide noisy image is strong enough to be denoised");
        const float maxDiff = maxImageFloatDiff(first, cpuOut);
        std::cout << "Wave3A Fused Metal ChromaDenoise wide " << kWidth << "x" << kHeight << " mode=" << mode
                  << " float maxDiff=" << maxDiff << '\n';
        // 滤波真正生效时 GPU 与 OpenCV guided 的浮点差约 3e-3（窄图同样如此，与本缺陷无关），沿用 GLES 色度对照的 5e-3。
        require(maxDiff <= 5e-3f, "Wide fused Metal chroma denoise float parity <= 5e-3 (got " +
            std::to_string(maxDiff) + ")");
    }
}

void testMetalGeometrySharpenAndDirectReadback() {
    ImageData input = makeTestFloatImage(120, 90);
    MetalPhotoRenderer renderer;

    // 1. Identity geometry bypass parity <= 1e-5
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
    std::cout << "Wave3A Metal Geometry bypass maxDiff=" << geomBypassDiff << '\n';
    require(geomBypassDiff <= 1e-5f, "Bypass matches <= 1e-5");

    // 2. Non-trivial geometry (rotate + flip + crop + straighten + perspective) float parity <= 4e-5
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
    require(gOutcome.succeeded() && gOutcome.appliedGeometry, "Metal geometry transform ran");

    ImageData cpuGeomOut = expectedSrgb;
    require(applyGeometry(cpuGeomOut, geom) == ErrorCode::Success, "CPU geometry reference");
    const float geomFloatDiff = maxImageFloatDiff(gpuGeomOut, cpuGeomOut);
    std::cout << "Wave3A Metal Geometry float maxDiff=" << geomFloatDiff << '\n';
    require(geomFloatDiff <= 4e-5f,
        "Metal geometry float parity <= 4e-5 (got " + std::to_string(geomFloatDiff) + ")");

    // 3. Full Pipeline Force with Geometry + OutputSharpening::Standard + TPDF RGB8/RGBA8 direct readback
    std::vector<uint8_t> srcBytes(static_cast<size_t>(input.width) * input.height * 3u);
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        srcBytes[i * 3 + 0] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].r, 0.0f, 1.0f) * 255.0f));
        srcBytes[i * 3 + 1] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].g, 0.0f, 1.0f) * 255.0f));
        srcBytes[i * 3 + 2] = static_cast<uint8_t>(std::lround(std::clamp(input.pixels[i].b, 0.0f, 1.0f) * 255.0f));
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
        req.inputWidth = static_cast<uint32_t>(input.width);
        req.inputHeight = static_cast<uint32_t>(input.height);
        req.inputPixelFormat = PixelBufferFormat::RGB8;
        req.inputColorSpace = ColorSpace::sRGB;
        req.inputIsLinear = true;
        req.outputTarget = RenderOutputTarget::Buffer;
        req.outputFormat = fmt;
        req.outputSharpening = OutputSharpening::Standard;
        req.sizeMode = RenderSizeMode::Native;
        req.intent = RenderIntent::Final;

        OwnedPixelBuffer gpuBuf, cpuBuf;
        require(gpuPipe.process(req, &gpuBuf) == RenderStatus::Ok, "Metal Force Geometry+Sharpen+TPDF");
        require(gpuPipe.lastBackend() == RenderBackend::Metal &&
                gpuPipe.gpuFallbackReason() == GpuFallbackReason::None,
            "Metal Force admitted geometry with zero fallback");
        require(cpuPipe.process(req, &cpuBuf) == RenderStatus::Ok, "CPU Geometry+Sharpen+TPDF");
        const int endDiff = maxBufferDiff(gpuBuf, cpuBuf);
        std::cout << "Wave3A Metal Geometry+OutputSharpen+TPDF ("
                  << (fmt == RenderOutputFormat::RGBA8 ? "RGBA8" : "RGB8")
                  << ") maxDiff=" << endDiff << " DN\n";
        require(endDiff <= 2, "Metal Geometry+OutputSharpen+TPDF <= 2 DN");
    }
}

void testPersistentBinaryArchiveAndConcurrentFilters() {
    TempArchiveDirGuard tempDir("unit");
    EnvVarGuard envGuard("RAWLAB_METAL_ARCHIVE_DIR", tempDir.dir.string());

    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    require(device != nil, "Metal device exists");
    NSString* src = @"#include <metal_stdlib>\nusing namespace metal;\n"
                    @"kernel void wave3aProbe(device float* a [[buffer(0)]], uint gid [[thread_position_in_grid]]) { a[gid] += 1.0f; }\n";
    NSError* err = nil;
    auto first = loadMetalLibraryWithFallback(device, "wave3a_probe", nullptr, 0, src,
        createSafeMetalCompileOptions(true), &err);
    require(first.library != nil, "Source fallback compiled probe Metal library");
    require(!first.usedPrecompiled, "Empty embedded bytes used source fallback");
    id<MTLComputePipelineState> p1 = makeMetalComputePipeline(device, first, @"wave3aProbe", &err);
    require(p1 != nil, "First pipeline built");
    if (metalDeviceAllowsPrecompiledAndArchive(device)) {
        require(commitMetalBinaryArchive(first), "Serialized persistent MTLBinaryArchive to disk");

        size_t archiveCount = 0;
        for (const auto& entry : std::filesystem::directory_iterator(tempDir.dir)) {
            if (entry.path().extension() == ".metallibarchive" && entry.file_size() > 0) {
                ++archiveCount;
            }
        }
        require(archiveCount == 1, "Created 1 non-empty .metallibarchive on disk");

        auto second = loadMetalLibraryWithFallback(device, "wave3a_probe", nullptr, 0, src,
            createSafeMetalCompileOptions(true), &err);
        require(second.library != nil, "Second load succeeded");
        require(second.archiveLoadedFromDisk, "Second load reloaded warm MTLBinaryArchive from disk");
        id<MTLComputePipelineState> p2 = makeMetalComputePipeline(device, second, @"wave3aProbe", &err);
        require(p2 != nil, "Warm archive pipeline built cleanly");
    } else {
        require(first.binaryArchive == nil && !commitMetalBinaryArchive(first),
            "Device without Metal architecture skips persistent MTLBinaryArchive safely");
    }

    // Verify Renderer precompile metadata query matches host MetalToolchain availability safely.
    MetalPhotoRenderer renderer;
    const bool hasPre = renderer.hasPrecompiledLibrary();
    std::cout << "Wave3A Precompiled .metallib embedded=" << (hasPre ? "true" : "false")
              << ", runtime usedPrecompiled=" << (renderer.lastUsedPrecompiledLibrary() ? "true" : "false") << '\n';

    // Concurrent ScopedFilterContext execution across 2 threads (no global denoise mutex serialization).
    constexpr int w = 64, h = 64;
    std::vector<float> guide(w * h * 3, 0.5f), srcPlane(w * h * 2, 0.25f);
    for (int i = 0; i < w * h; ++i) {
        const float base = 0.2f + 0.6f * static_cast<float>(i % w) / w;
        guide[i * 3 + 0] = base;
        guide[i * 3 + 1] = base * 0.9f + 0.05f;
        guide[i * 3 + 2] = 0.85f - 0.5f * base;
        srcPlane[i * 2 + 0] = base + ((i % 3) - 1) * 0.05f;
        srcPlane[i * 2 + 1] = base * 0.7f - ((i % 5) - 2) * 0.03f;
    }
    std::vector<float> outA(w * h * 2, 0.0f), outB(w * h * 2, 0.0f);
    bool okA = false, okB = false;

    std::thread t1([&]() {
        FilterExecutionContext ctx;
        ctx.device = createMetalFilterDevice(nullptr, nullptr);
        ScopedFilterContext scope(&ctx);
        okA = ctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outA.data());
    });
    std::thread t2([&]() {
        FilterExecutionContext ctx;
        ctx.device = createMetalFilterDevice(nullptr, nullptr);
        ScopedFilterContext scope(&ctx);
        okB = ctx.device && gpuGuidedFilter(guide.data(), srcPlane.data(), w, h, 3, 0.01f, outB.data());
    });
    t1.join();
    t2.join();
    require(okA && okB, "Concurrent ScopedFilterContext Metal filter calls succeeded");
    for (size_t i = 0; i < outA.size(); ++i) {
        require(std::isfinite(outA[i]) && std::abs(outA[i] - outB[i]) <= 1e-6f,
            "Concurrent ScopedFilterContext outputs match");
    }
}

} // namespace

int main() {
    if (!rawlabtest::nativeGpuAvailable()) {
        std::cout << "SKIP: No native Metal GPU device available\n";
        return 77;
    }
    try {
        testLazyOptionalMetalLibraryLoading();
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        testZeroCopyRawCacheAndGpuFields(rawPath);
        testFusedMetalChromaDenoise();
        testFusedMetalChromaDenoiseWideImageIsDeterministic();
        testMetalGeometrySharpenAndDirectReadback();
        testPersistentBinaryArchiveAndConcurrentFilters();
        std::cout << "PASS: All Wave 3A Metal GPU routing/caches/F10/F11/F12 tests passed\n";
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "FAIL: " << err.what() << '\n';
        return 1;
    }
}
