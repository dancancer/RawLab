#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "gles_spirv_vm.h"

#include "gpu/gles_photo.h"
#include "gpu/compute_denoise.h"
#include "gpu/denoise.h"
#include "gpu/lut_gpu_internal.h"
#include "sony2fuji/gpu/lut_gpu.h"
#include "sony2fuji/lut_parser.h"
#include "core/chroma_denoise.h"
#include "core/photo_atmosphere.h"
#include "core/photo_basic_controls_v3.h"
#include "core/photo_geometry.h"
#include "core/quantize_dither.h"
#include "core/render_params.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

void setEnvVar(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

struct ScopedTempDir {
    std::filesystem::path dir;
    explicit ScopedTempDir(const char* suffix) {
        dir = std::filesystem::current_path() / suffix;
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

struct ScopedEnvVar {
    std::string key;
    bool hadPrev = false;
    std::string prev;
    ScopedEnvVar(const char* k, const char* v) : key(k) {
        if (const char* old = std::getenv(k)) {
            hadPrev = true;
            prev = old;
        }
        setEnvVar(k, v);
    }
    ~ScopedEnvVar() {
        setEnvVar(key.c_str(), hadPrev ? prev.c_str() : nullptr);
    }
};

sony2fuji::ImageData makePatternImage(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            const float fy = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
            const float wave = 0.08f * std::sin(fx * 19.0f) * std::cos(fy * 13.0f);
            img.at(x, y) = sony2fuji::RGB(
                std::clamp(0.12f + 0.72f * fx + wave, 0.02f, 0.96f),
                std::clamp(0.16f + 0.60f * fy - 0.5f * wave, 0.02f, 0.96f),
                std::clamp(0.20f + 0.45f * (1.0f - fx) + 0.25f * fy, 0.02f, 0.96f));
        }
    }
    return img;
}

float maxRgbDiff(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(),
        "image dimensions differ");
    float m = 0.0f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        m = std::max(m, std::abs(a.pixels[i].r - b.pixels[i].r));
        m = std::max(m, std::abs(a.pixels[i].g - b.pixels[i].g));
        m = std::max(m, std::abs(a.pixels[i].b - b.pixels[i].b));
    }
    return m;
}

void testProgramBinaryDiskCache() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_prog_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    const auto src = makePatternImage(32, 24);
    sony2fuji::RenderParams params{};
    params.exposureEV = 0.25f;
    params.outputSharpening = sony2fuji::OutputSharpening::Standard;
    params.applyOutputSharpeningOnGpu = true;

    sony2fuji::ImageData coldOut;
    {
        sony2fuji::GlesPhotoRenderer r1;
        const auto o1 = r1.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 32, 24, 101, coldOut);
        require(o1.succeeded(), "cold render succeeded");
        require(r1.programBinaryCacheMisses() >= 3, "cold run records misses for compute/spatial/outputPost");
        require(r1.programBinaryCacheWrites() >= 3, "cold run persists program binaries to disk");
        require(rawlabtest::glesVmStats().compileShaderCalls >= 3, "cold run compiles shaders via glslang");
    }

    size_t binCount = 0;
    std::filesystem::path firstBin;
    for (const auto& entry : std::filesystem::directory_iterator(cacheDir.dir)) {
        if (entry.path().extension() == ".bin") {
            ++binCount;
            if (firstBin.empty()) firstBin = entry.path();
        }
    }
    require(binCount >= 3, "disk cache holds at least 3 .bin entries");

    // Warm run on brand new renderer instance must hit glProgramBinary without invoking glslang!
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::ImageData warmOut;
    {
        sony2fuji::GlesPhotoRenderer r2;
        const auto o2 = r2.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 32, 24, 101, warmOut);
        require(o2.succeeded(), "warm render succeeded");
        require(r2.programBinaryCacheHits() >= 3, "warm run hits all cached binaries");
        require(r2.programBinaryCacheMisses() == 0, "warm run has zero misses");
        require(rawlabtest::glesVmStats().compileShaderCalls == 0, "warm run skips shader compilation completely");
        require(rawlabtest::glesVmStats().programBinaryCalls >= 3, "warm run calls glProgramBinary");
        require(maxRgbDiff(coldOut, warmOut) == 0.0f, "warm binary produces identical output");
    }

    // Corrupt one binary file -> must detect corruption, fall back cleanly to compile+link, and heal disk cache.
    {
        std::fstream f(firstBin, std::ios::in | std::ios::out | std::ios::binary);
        require(static_cast<bool>(f), "open cached binary for corruption test");
        f.seekp(48, std::ios::beg);
        const char junk[8] = {'B', 'A', 'D', '_', 'B', 'I', 'N', '!'};
        f.write(junk, sizeof(junk));
        f.flush();
    }
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::ImageData healedOut;
    {
        sony2fuji::GlesPhotoRenderer r3;
        const auto o3 = r3.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 32, 24, 101, healedOut);
        require(o3.succeeded(), "corrupt binary fallback succeeded");
        require(r3.programBinaryCacheFallbacks() == 1, "corrupt entry triggered 1 fallback");
        require(rawlabtest::glesVmStats().compileShaderCalls == 1, "fallback compiled only the corrupt program");
        require(maxRgbDiff(coldOut, healedOut) == 0.0f, "healed fallback output matches cold");
    }

    // Simulated driver rejection inside glProgramBinary (even with intact SHA-256) must also fall back cleanly.
    rawlabtest::glesVmStats().resetCounters();
    rawlabtest::glesVmConfig().failNextProgramBinary = true;
    sony2fuji::ImageData driverFallbackOut;
    {
        sony2fuji::GlesPhotoRenderer r4;
        const auto o4 = r4.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 32, 24, 101, driverFallbackOut);
        require(o4.succeeded(), "driver glProgramBinary failure fell back cleanly");
        require(r4.programBinaryCacheFallbacks() == 1, "driver failure recorded fallback");
        require(maxRgbDiff(coldOut, driverFallbackOut) == 0.0f, "driver fallback output matches cold");
    }

    // Unsupported GL_NUM_PROGRAM_BINARY_FORMATS == 0 cleanly compiles without touching disk cache.
    rawlabtest::glesVmConfig().numProgramBinaryFormats = 0;
    rawlabtest::glesVmStats().resetCounters();
    sony2fuji::ImageData noFmtOut;
    {
        sony2fuji::GlesPhotoRenderer r5;
        const auto o5 = r5.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 32, 24, 101, noFmtOut);
        require(o5.succeeded(), "zero binary formats falls back cleanly");
        require(r5.programBinaryCacheWrites() == 0, "zero binary formats skips disk writes");
        require(maxRgbDiff(coldOut, noFmtOut) == 0.0f, "zero binary format output matches cold");
    }
    rawlabtest::glesVmConfig().numProgramBinaryFormats = 1;
    std::cout << "PASS testProgramBinaryDiskCache\n";
}

void testUnifiedEglContextAndLutConcurrency() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_ctx_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    const auto src = makePatternImage(32, 24);
    sony2fuji::RenderParams params{};
    params.noiseReduction = 0.0f;

    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::ImageData out;
    const auto outcome = renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        params, 32, 24, 11, out);
    require(outcome.succeeded(), "initial GLES render succeeded");
    require(rawlabtest::glesVmStats().createContextCalls == 1, "renderer creates exactly 1 EGLContext");
    require(renderer.glesDisplayHandle() != nullptr, "glesDisplayHandle exposed");
    require(renderer.glesContextHandle() != nullptr, "glesContextHandle exposed");
    require(renderer.glesSurfaceHandle() != nullptr, "glesSurfaceHandle exposed");

    {
        sony2fuji::FilterExecutionContext fctx;
        fctx.nativeDevice = renderer.glesDisplayHandle();
        fctx.nativeQueue = renderer.glesContextHandle();
        fctx.nativeSurface = renderer.glesSurfaceHandle();
        sony2fuji::ScopedFilterContext scope(&fctx);
        sony2fuji::ImageData detailImg = src;
        require(sony2fuji::gpuDetailFilter(detailImg, 0.35f, 0.2f), "gpuDetailFilter runs on shared EGLContext");
        require(rawlabtest::glesVmStats().createContextCalls == 1,
            "ScopedFilterContext reuses renderer EGLContext with zero extra context creation");
    }

    // Verify renderer EGLContext remains healthy after ScopedFilterContext teardown!
    sony2fuji::ImageData outAfter;
    const auto outcomeAfter = renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        params, 32, 24, 11, outAfter);
    require(outcomeAfter.succeeded(), "renderer remains healthy after FilterExecutionContext destruction");
    require(rawlabtest::glesVmStats().createContextCalls == 1, "still only 1 EGLContext created");

    // Verify sourceCacheBytes / workspaceBytes and release APIs
    params.exposureEV = 0.2f;
    params.basicV3 = true;
    params.basicTone = {0.4f, -0.3f};
    params.computeBasicToneFieldOnGpu = true;
    params.atmosphere.clarity = 0.3f;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        params, 32, 24, 22, out).succeeded(), "resident render succeeds");
    require(renderer.sourceCacheBytes() > 0, "sourceCacheBytes tracked > 0");
    require(renderer.workspaceBytes() > 0, "workspaceBytes tracked > 0");
    renderer.releaseWorkspace();
    require(renderer.workspaceBytes() == 0, "releaseWorkspace zeroes workspaceBytes");
    require(renderer.sourceCacheBytes() > 0, "releaseWorkspace retains source cache");
    renderer.releaseSourceCache();
    require(renderer.sourceCacheBytes() == 0, "releaseSourceCache zeroes sourceCacheBytes");

    // Per-thread thread-local GLES LUT contexts (no global static context or gles_mutex, clean RAII destruction on thread exit)
    {
        sony2fuji::LUT3D identityLut;
        require(identityLut.loadFromData(
            "LUT_3D_SIZE 2\n"
            "0.0 0.0 0.0\n1.0 0.0 0.0\n0.0 1.0 0.0\n1.0 1.0 0.0\n"
            "0.0 0.0 1.0\n1.0 0.0 1.0\n0.0 1.0 1.0\n1.0 1.0 1.0\n") == sony2fuji::ErrorCode::Success,
            "load identity cube LUT");
        const size_t createBefore = rawlabtest::glesVmStats().createContextCalls;
        const size_t destroyBefore = rawlabtest::glesVmStats().destroyContextCalls;
        bool t1Ok = false, t2Ok = false;
        std::thread t1([&]() {
            sony2fuji::ImageData img = src;
            size_t done = 0;
            t1Ok = (sony2fuji::applyLutGlesStatus(identityLut, img, &done) == sony2fuji::ErrorCode::Success) &&
                   done == img.pixels.size() && maxRgbDiff(img, src) <= 1e-4f;
        });
        t1.join();
        require(t1Ok, "thread 1 GLES LUT invocation succeeded");
        require(rawlabtest::glesVmStats().createContextCalls == createBefore + 1 &&
                rawlabtest::glesVmStats().destroyContextCalls == destroyBefore + 1,
            "thread 1 created and RAII-destroyed its own thread-local EGLContext");
        std::thread t2([&]() {
            sony2fuji::ImageData img = src;
            size_t done = 0;
            t2Ok = (sony2fuji::applyLutGlesStatus(identityLut, img, &done) == sony2fuji::ErrorCode::Success) &&
                   done == img.pixels.size() && maxRgbDiff(img, src) <= 1e-4f;
        });
        t2.join();
        require(t2Ok, "thread 2 GLES LUT invocation succeeded");
        require(rawlabtest::glesVmStats().createContextCalls == createBefore + 2 &&
                rawlabtest::glesVmStats().destroyContextCalls == destroyBefore + 2,
            "thread 2 created and RAII-destroyed its own thread-local EGLContext");
    }

    std::cout << "PASS testUnifiedEglContextAndLutConcurrency\n";
}

void testGpuGuidanceFieldsAndExposureCache() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_guidance_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    const auto src = makePatternImage(96, 72);
    sony2fuji::GlesPhotoRenderer renderer;

    // 1. BasicToneV3Field GPU build + exposure-invariant cache + parity vs CPU
    uint64_t buildCount = 0;
    sony2fuji::RenderParams gpuParams{};
    gpuParams.basicV3 = true;
    gpuParams.basicTone = {0.45f, -0.35f};
    gpuParams.computeBasicToneFieldOnGpu = true;
    gpuParams.basicToneGpuAfterCalibration = false;
    gpuParams.basicToneGpuUnitWB = sony2fuji::RGB(1.05f, 1.0f, 0.95f);
    gpuParams.basicToneGpuScalarExposure = std::exp2(0.5f);
    gpuParams.basicToneFieldBuildCounter = &buildCount;
    gpuParams.exposureEV = 0.5f;

    sony2fuji::ImageData gpuOut1;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        gpuParams, 96, 72, 501, gpuOut1).succeeded(), "GPU BasicToneV3 render 1 succeeded");
    require(buildCount == 1, "BasicToneV3 GPU build incremented counter once");
    require(renderer.readbackCount() == 1, "BasicToneV3 render performed only 1 readback");

    // CPU reference
    const auto toSrgb = sony2fuji::ColorConverter::getConversionMatrix(
        sony2fuji::ColorSpace::sRGB, sony2fuji::ColorSpace::sRGB);
    const sony2fuji::RGB expWB(
        gpuParams.basicToneGpuUnitWB.r * gpuParams.basicToneGpuScalarExposure,
        gpuParams.basicToneGpuUnitWB.g * gpuParams.basicToneGpuScalarExposure,
        gpuParams.basicToneGpuUnitWB.b * gpuParams.basicToneGpuScalarExposure);
    auto cpuField = std::make_shared<sony2fuji::BasicToneV3Field>(
        sony2fuji::buildBasicToneV3Field(src, toSrgb, expWB, 96, 72));
    sony2fuji::RenderParams cpuFieldParams = gpuParams;
    cpuFieldParams.computeBasicToneFieldOnGpu = false;
    cpuFieldParams.basicToneField = cpuField;
    sony2fuji::ImageData cpuFieldOut;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        cpuFieldParams, 96, 72, 501, cpuFieldOut).succeeded(), "CPU-field render succeeded");
    const float basicDiff = maxRgbDiff(gpuOut1, cpuFieldOut);
    require(basicDiff <= 5e-4f, "GPU BasicToneV3 field matches CPU field within 5e-4");

    // Changing only exposureEV reuses exposure-invariant base field cache (buildCount stays 1!)
    gpuParams.exposureEV = 1.25f;
    gpuParams.basicToneGpuScalarExposure = std::exp2(1.25f);
    sony2fuji::ImageData gpuOut2;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        gpuParams, 96, 72, 501, gpuOut2).succeeded(), "GPU BasicToneV3 render 2 succeeded");
    require(buildCount == 1, "Exposure change reuses exposure-invariant BasicToneV3 GPU cache");

    const sony2fuji::RGB expWB2(
        gpuParams.basicToneGpuUnitWB.r * gpuParams.basicToneGpuScalarExposure,
        gpuParams.basicToneGpuUnitWB.g * gpuParams.basicToneGpuScalarExposure,
        gpuParams.basicToneGpuUnitWB.b * gpuParams.basicToneGpuScalarExposure);
    auto cpuField2 = std::make_shared<sony2fuji::BasicToneV3Field>(
        sony2fuji::buildBasicToneV3Field(src, toSrgb, expWB2, 96, 72));
    sony2fuji::RenderParams cpuFieldParams2 = gpuParams;
    cpuFieldParams2.computeBasicToneFieldOnGpu = false;
    cpuFieldParams2.basicToneField = cpuField2;
    sony2fuji::ImageData cpuFieldOut2;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        cpuFieldParams2, 96, 72, 501, cpuFieldOut2).succeeded(), "CPU-field render 2 succeeded");
    require(maxRgbDiff(gpuOut2, cpuFieldOut2) <= 5e-4f, "Exposure-derived GPU field matches CPU rebuild");

    // 2. Dehaze + Clarity GPU generation parity vs CPU precomputed fields, zero mid-pipeline readback on Preview
    sony2fuji::RenderParams atmoGpu{};
    atmoGpu.basicV3 = true;
    atmoGpu.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    atmoGpu.displayInput = true;
    atmoGpu.intent = sony2fuji::RenderIntent::Preview;
    atmoGpu.atmosphere.dehaze = 0.55f;
    atmoGpu.atmosphere.clarity = 0.45f;

    const uint64_t rbBefore = renderer.readbackCount();
    sony2fuji::ImageData atmoGpuOut;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        atmoGpu, 96, 72, 601, atmoGpuOut).succeeded(), "GPU dehaze+clarity preview succeeded");
    require(renderer.readbackCount() - rbBefore == 1, "GPU dehaze+clarity preview performs ZERO mid-pipeline readbacks");

    // CPU reference via precomputed fields built on the exact pre-dehaze working stage output
    sony2fuji::RenderParams atmoBase = atmoGpu;
    atmoBase.atmosphere = {};
    sony2fuji::ImageData preIn;
    {
        sony2fuji::GlesPhotoRenderer refRenderer;
        require(refRenderer.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            atmoBase, 96, 72, 601, preIn).succeeded(), "base pass for dehaze reference succeeded");
    }
    sony2fuji::DehazeAnalysis cpuDehaze = sony2fuji::buildDehazeAnalysis(preIn, 96, 72, sony2fuji::ProcessingVersion::BasicV3);
    sony2fuji::ImageData dehazedCpu = preIn;
    sony2fuji::applyDehaze(dehazedCpu, atmoGpu.atmosphere.dehaze, nullptr, 96, 72, sony2fuji::ProcessingVersion::BasicV3);
    sony2fuji::ClarityField cpuClarity = sony2fuji::buildClarityField(dehazedCpu, 96, 72, sony2fuji::ProcessingVersion::BasicV3);
    sony2fuji::RenderParams atmoPre = atmoGpu;
    atmoPre.precomputedDehaze = std::make_shared<sony2fuji::DehazeAnalysis>(cpuDehaze);
    atmoPre.precomputedClarity = std::make_shared<sony2fuji::ClarityField>(cpuClarity);
    sony2fuji::ImageData atmoPreOut;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        atmoPre, 96, 72, 601, atmoPreOut).succeeded(), "precomputed dehaze+clarity succeeded");

    const float atmoDiff = maxRgbDiff(atmoGpuOut, atmoPreOut);
    require(atmoDiff <= 2e-3f, ("GPU dehaze+clarity matches CPU analysis within 2e-3 (got " + std::to_string(atmoDiff) + ")").c_str());

    std::cout << "PASS testGpuGuidanceFieldsAndExposureCache (basicDiff=" << basicDiff
              << ", atmoDiff=" << atmoDiff << ")\n";
}

void testFusedChromaDenoiseZeroReadback() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_chroma_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    // Flat image guarantees confidence == 0 bypass with zero mid-pipeline readback; patterned image with zero noise also bypasses cleanly.
    const auto src = makePatternImage(96, 72);
    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams p0{};
    p0.chromaDenoise = 0;
    p0.intent = sony2fuji::RenderIntent::Preview;
    sony2fuji::ImageData baseOut;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        p0, 96, 72, 700, baseOut).succeeded(), "GLES chromaDenoise=0 baseline succeeded");

    sony2fuji::RenderParams p1{};
    p1.chromaDenoise = 1;
    p1.intent = sony2fuji::RenderIntent::Preview;
    sony2fuji::ImageData out1;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        p1, 96, 72, 701, out1).succeeded(), "GLES chromaDenoise=1 succeeded");
    require(renderer.readbackCount() == 2, "chromaDenoise=1 keeps 1 readback per render");
    require(maxRgbDiff(baseOut, out1) <= 2e-4f, "clean image chromaDenoise=1 preserves input within 2e-4");

    // Mode 2 on noisy synthetic 128x256 image (8 tiles >= 8 required) -> compare against CPU OpenCV reference, and confirm 0 mid-pipeline readbacks!
    sony2fuji::ImageData noisy(128, 256);
    uint32_t rng = 1234567u;
    for (int y = 0; y < 256; ++y) {
        for (int x = 0; x < 128; ++x) {
            rng = rng * 1664525u + 1013904223u;
            const float nR = ((static_cast<float>(rng & 0xFFFFu) / 65535.0f) - 0.5f) * 0.08f;
            rng = rng * 1664525u + 1013904223u;
            const float nB = ((static_cast<float>(rng & 0xFFFFu) / 65535.0f) - 0.5f) * 0.08f;
            noisy.at(x, y) = sony2fuji::RGB(
                std::clamp(0.45f + nR, 0.05f, 0.95f),
                0.45f,
                std::clamp(0.45f + nB, 0.05f, 0.95f));
        }
    }
    sony2fuji::RenderParams p2base{};
    p2base.chromaDenoise = 0;
    p2base.intent = sony2fuji::RenderIntent::Preview;
    sony2fuji::ImageData noisyPre;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(noisy), sony2fuji::ColorSpace::sRGB,
        p2base, 128, 256, 702, noisyPre).succeeded(), "GLES chromaDenoise=2 base succeeded");

    sony2fuji::RenderParams p2{};
    p2.chromaDenoise = 2;
    p2.intent = sony2fuji::RenderIntent::Preview;
    const uint64_t rbBefore = renderer.readbackCount();
    sony2fuji::ImageData out2;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(noisy), sony2fuji::ColorSpace::sRGB,
        p2, 128, 256, 702, out2).succeeded(), "GLES chromaDenoise=2 succeeded");
    require(renderer.readbackCount() - rbBefore == 1, "chromaDenoise=2 keeps readbackCount == 1");

    // Verify noise energy in chroma channels actually dropped significantly!
    auto chromaVar = [](const sony2fuji::ImageData& img) {
        double acc = 0.0;
        for (const auto& px : img.pixels) {
            const double dr = px.r - px.g;
            const double db = px.b - px.g;
            acc += dr * dr + db * db;
        }
        return acc / static_cast<double>(img.pixels.size());
    };
    const double inVar = chromaVar(noisyPre);
    const double outVar = chromaVar(out2);
    require(outVar < inVar * 0.25, "GPU chromaDenoise=2 genuinely suppresses chroma noise");

    if (sony2fuji::chromaDenoiseAvailable()) {
        sony2fuji::ImageData cpuRef = noisyPre;
        require(sony2fuji::applyChromaDenoise(cpuRef, 2, nullptr, sony2fuji::GpuMode::Off) == sony2fuji::ErrorCode::Success,
            "CPU chroma reference");
        const float chDiff = maxRgbDiff(out2, cpuRef);
        require(chDiff <= 5e-3f, ("GPU chromaDenoise=2 tracks CPU OpenCV chroma reference (got " + std::to_string(chDiff) + ")").c_str());
        std::cout << "PASS testFusedChromaDenoiseZeroReadback (inVar=" << inVar
                  << ", outVar=" << outVar << ", cpuDiff=" << chDiff << ")\n";
    } else {
        std::cout << "PASS testFusedChromaDenoiseZeroReadback (inVar=" << inVar << ", outVar=" << outVar << ")\n";
    }
}

void testGeometryOutputSharpenAndTpdfReadback() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_geom_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    // 1. Float geometry parity vs photo_geometry.cpp (<= 4e-5f)
    const auto src = makePatternImage(95, 73);
    sony2fuji::GeometryOptions geom{};
    geom.quarter_turns = 1;
    geom.flip_vertical = true;
    geom.crop_x = 0.1f;
    geom.crop_y = 0.15f;
    geom.crop_width = 0.75f;
    geom.crop_height = 0.7f;
    geom.straighten_degrees = 7.5f;
    geom.perspective_horizontal = 0.45f;
    geom.perspective_vertical = -0.3f;

    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams baseGp{};
    sony2fuji::ImageData baseGeomOut;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        baseGp, 95, 73, 801, baseGeomOut).succeeded(), "base render for geometry succeeded");
    sony2fuji::ImageData cpuGeom = baseGeomOut;
    require(sony2fuji::applyGeometry(cpuGeom, geom) == sony2fuji::ErrorCode::Success, "CPU geometry succeeded");
    const uint32_t outW = static_cast<uint32_t>(cpuGeom.width);
    const uint32_t outH = static_cast<uint32_t>(cpuGeom.height);

    sony2fuji::RenderParams gp{};
    gp.geometry = geom;
    gp.applyGeometryOnGpu = true;
    sony2fuji::ImageData gpuGeom;
    const auto gOutcome = renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        gp, outW, outH, 801, gpuGeom);
    require(gOutcome.succeeded() && gOutcome.appliedGeometry, "GPU geometry succeeded");
    const float geomDiff = maxRgbDiff(gpuGeom, cpuGeom);
    require(geomDiff <= 4e-5f, ("GLES geometry matches CPU within 4e-5f (got " + std::to_string(geomDiff) + ")").c_str());

    // 2. Output sharpening + TPDF RGB8 & RGBA8 readback parity (including odd byte-unaligned RGB8 dimensions!)
    const auto oddSrc = makePatternImage(67, 43);
    sony2fuji::ImageData oddBase;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(oddSrc), sony2fuji::ColorSpace::sRGB,
        baseGp, 67, 43, 802, oddBase).succeeded(), "base render for output sharpen succeeded");
    for (auto fmt : {sony2fuji::RenderOutputFormat::RGB8, sony2fuji::RenderOutputFormat::RGBA8}) {
        const uint32_t channels = (fmt == sony2fuji::RenderOutputFormat::RGBA8) ? 4u : 3u;
        sony2fuji::OwnedPixelBuffer directOut;
        sony2fuji::RenderParams dp{};
        dp.outputFormat = fmt;
        dp.outputSharpening = sony2fuji::OutputSharpening::Standard;
        dp.applyOutputSharpeningOnGpu = true;
        dp.applyGeometryOnGpu = true;
        dp.directOutBuffer = &directOut;

        sony2fuji::ImageData dummy;
        const uint64_t rbBefore = renderer.readbackCount();
        const auto dOutcome = renderer.renderWithOutcome(
            sony2fuji::GpuSourceSpan::fromImageData(oddSrc), sony2fuji::ColorSpace::sRGB,
            dp, 67, 43, 802, dummy);
        require(dOutcome.succeeded() && dOutcome.appliedGeometry &&
                dOutcome.appliedOutputSharpening && dOutcome.wroteDirectBuffer,
            "direct uint8 render outcomes set");
        require(renderer.readbackCount() - rbBefore == 1, "direct uint8 render uses single readback");
        require(directOut.width == 67 && directOut.height == 43 &&
                directOut.strideBytes == 67 * channels &&
                directOut.sizeBytes == size_t(67) * 43 * channels && directOut.data != nullptr,
            "OwnedPixelBuffer metadata exact");

        sony2fuji::ImageData cpuRef(oddBase.width, oddBase.height);
        for (int y = 0; y < oddBase.height; ++y) {
            for (int x = 0; x < oddBase.width; ++x) {
                auto lumaAt = [&](int sx, int sy) {
                    const auto& q = oddBase.at(std::clamp(sx, 0, oddBase.width - 1), std::clamp(sy, 0, oddBase.height - 1));
                    return 0.2126f * q.r + 0.7152f * q.g + 0.0722f * q.b;
                };
                const float r0 = (lumaAt(x - 1, y - 1) + 2.0f * lumaAt(x, y - 1) + lumaAt(x + 1, y - 1)) * 0.25f;
                const float r1 = (lumaAt(x - 1, y) + 2.0f * lumaAt(x, y) + lumaAt(x + 1, y)) * 0.25f;
                const float r2 = (lumaAt(x - 1, y + 1) + 2.0f * lumaAt(x, y + 1) + lumaAt(x + 1, y + 1)) * 0.25f;
                const float blur = (r0 + 2.0f * r1 + r2) * 0.25f;
                const float detail = lumaAt(x, y) - blur;
                const float wt = std::clamp((std::abs(detail) - 0.008f) / 0.032f, 0.0f, 1.0f);
                const float delta = std::clamp(detail * wt * 0.40f, -0.15f, 0.15f);
                const auto& cur = oddBase.at(x, y);
                cpuRef.at(x, y) = sony2fuji::RGB(
                    std::clamp(cur.r + delta, 0.0f, 1.0f),
                    std::clamp(cur.g + delta, 0.0f, 1.0f),
                    std::clamp(cur.b + delta, 0.0f, 1.0f));
            }
        }
        const auto* gpuBytes = static_cast<const uint8_t*>(directOut.data);
        int maxDn = 0;
        for (int y = 0; y < 43; ++y) {
            for (int x = 0; x < 67; ++x) {
                const size_t px = static_cast<size_t>(y) * 67u + static_cast<size_t>(x);
                const size_t off = px * channels;
                const auto& p = cpuRef.pixels[px];
                maxDn = std::max(maxDn, std::abs(int(gpuBytes[off]) - int(sony2fuji::quantizeFloatToUint8Dithered(p.r, x, y))));
                maxDn = std::max(maxDn, std::abs(int(gpuBytes[off + 1]) - int(sony2fuji::quantizeFloatToUint8Dithered(p.g, x, y))));
                maxDn = std::max(maxDn, std::abs(int(gpuBytes[off + 2]) - int(sony2fuji::quantizeFloatToUint8Dithered(p.b, x, y))));
                if (channels == 4u) require(gpuBytes[off + 3] == 255, "RGBA8 alpha channel is 255");
            }
        }
        require(maxDn <= 1, ("GPU outputSharpen + TPDF uint8 matches CPU within 1 DN (got " + std::to_string(maxDn) + ")").c_str());
    }

    // 3. Force-mode admission / non-resident geometry limit check
    rawlabtest::glesVmConfig().maxSsboBytes = 4096;
    sony2fuji::GlesPhotoRenderer tinyLimitRenderer;
    sony2fuji::ImageData rejected;
    const auto failOut = tinyLimitRenderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        gp, outW, outH, 803, rejected);
    require(!failOut.succeeded() && failOut.failure == sony2fuji::GpuFailureKind::Unsupported,
        "non-resident geometry exceeding SSBO limit returns Unsupported");

    std::cout << "PASS testGeometryOutputSharpenAndTpdfReadback (geomDiff=" << geomDiff << ")\n";
}

} // namespace

int main() {
    testProgramBinaryDiskCache();
    testUnifiedEglContextAndLutConcurrency();
    testGpuGuidanceFieldsAndExposureCache();
    testFusedChromaDenoiseZeroReadback();
    testGeometryOutputSharpenAndTpdfReadback();
    return 0;
}
