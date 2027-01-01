#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "gles_spirv_vm.h"

#include "backends/gpu/gles/gles_photo.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/eaw_gpu.h"
#include "backends/gpu/common/lut_gpu_internal.h"
#include "sony2fuji/gpu/lut_gpu.h"
#include "sony2fuji/lut_parser.h"
#include "domain/effects/chroma_denoise.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/geometry/photo_geometry.h"
#include "base/processing_cancellation.h"
#include "base/quantize_dither.h"
#include "domain/recipe/render_params.h"
#include "gpu/cancelled_render_cases.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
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

    sony2fuji::ImageData outAfter;
    const auto outcomeAfter = renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        params, 32, 24, 11, outAfter);
    require(outcomeAfter.succeeded(), "renderer remains healthy after FilterExecutionContext destruction");
    require(rawlabtest::glesVmStats().createContextCalls == 1, "still only 1 EGLContext created");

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

void testGlesC5EawWavelet() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    ScopedTempDir cacheDir("wave3d_eaw_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    constexpr int w = 96, h = 80;
    std::mt19937 rng(20261203);
    std::normal_distribution<float> noise(0.0f, 0.015f);
    sony2fuji::ImageData src(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float base = x < 48 ? 0.16f : 0.42f;
            src.at(x, y) = sony2fuji::RGB(base + noise(rng), base + noise(rng), base + noise(rng));
        }
    }

    sony2fuji::EawGpuModel model{};
    for (int c = 0; c < 3; ++c) {
        model.a[c] = 1e-4f;
        model.b[c] = 2.25e-4f + 0.375f * model.a[c] * model.a[c];
        model.r[c] = std::sqrt(model.b[c]);
        model.sqrtB[c] = model.r[c];
    }
    const float guideSigma[3]{0.025f, 0.018f, 0.018f};
    const sony2fuji::EawGpuPatch patches[2]{{8, 8}, {24, 12}};

    auto normalizeRgb = [&](const sony2fuji::RGB& p) -> sony2fuji::RGB {
        auto normCh = [&](float v, int c) {
            return v >= 0.0f ? 2.0f * v / (std::sqrt(model.a[c] * v + model.b[c]) + model.r[c]) : v / model.r[c];
        };
        return {normCh(p.r, 0), normCh(p.g, 1), normCh(p.b, 2)};
    };
    const float oa = 1.0f / std::sqrt(3.0f), ob = 1.0f / std::sqrt(2.0f), oc = 1.0f / std::sqrt(6.0f);
    std::vector<float> coarse(size_t(w) * h * 3u);
    for (int i = 0; i < w * h; ++i) {
        const auto n = normalizeRgb(src.pixels[i]);
        coarse[i * 3 + 0] = oa * n.r + oa * n.g + oa * n.b;
        coarse[i * 3 + 1] = ob * n.r - ob * n.b;
        coarse[i * 3 + 2] = oc * n.r - 2.0f * oc * n.g + oc * n.b;
    }
    constexpr float taps[5]{1.0f, 4.0f, 6.0f, 4.0f, 1.0f};
    const float decay = std::sqrt(70.0f) / 16.0f;
    double refEnergy[6][3]{};
    std::vector<std::vector<float>> refDetails(6, std::vector<float>(size_t(w) * h * 3u));
    for (int scale = 0; scale < 6; ++scale) {
        const int step = 1 << scale;
        float invVar[3]{};
        for (int c = 0; c < 3; ++c) {
            const float sig = guideSigma[c] * std::pow(decay, static_cast<float>(scale));
            invVar[c] = 1.0f / (sig * sig);
        }
        std::vector<float> next(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t cIdx = (size_t(y) * w + x) * 3u;
                const float c0 = coarse[cIdx], c1 = coarse[cIdx + 1], c2 = coarse[cIdx + 2];
                float s0 = 0, s1 = 0, s2 = 0, ws = 0;
                for (int ky = 0; ky < 5; ++ky) {
                    const int ry = std::clamp(y + (ky - 2) * step, 0, h - 1);
                    for (int kx = 0; kx < 5; ++kx) {
                        const int rx = std::clamp(x + (kx - 2) * step, 0, w - 1);
                        const size_t nIdx = (size_t(ry) * w + rx) * 3u;
                        const float n0 = coarse[nIdx], n1 = coarse[nIdx + 1], n2 = coarse[nIdx + 2];
                        const float d0 = c0 - n0, d1 = c1 - n1, d2 = c2 - n2;
                        const float dist = d0 * d0 * invVar[0] + d1 * d1 * invVar[1] + d2 * d2 * invVar[2];
                        const float wt = taps[ky] * taps[kx] * (1.0f / 256.0f) * std::exp2(-std::max(0.0f, 0.02f * dist - 9.0f));
                        s0 += n0 * wt; s1 += n1 * wt; s2 += n2 * wt; ws += wt;
                    }
                }
                const float invW = 1.0f / ws;
                const float o0 = s0 * invW, o1 = s1 * invW, o2 = s2 * invW;
                next[cIdx] = o0; next[cIdx + 1] = o1; next[cIdx + 2] = o2;
                const float det0 = c0 - o0, det1 = c1 - o1, det2 = c2 - o2;
                refDetails[scale][cIdx] = det0;
                refDetails[scale][cIdx + 1] = det1;
                refDetails[scale][cIdx + 2] = det2;
                refEnergy[scale][0] += double(det0) * det0;
                refEnergy[scale][1] += double(det1) * det1;
                refEnergy[scale][2] += double(det2) * det2;
            }
        }
        coarse.swap(next);
    }
    for (int s = 0; s < 6; ++s) {
        for (int c = 0; c < 3; ++c) refEnergy[s][c] /= double(w) * h;
    }

    auto patchMeanAbs = [](const float* patchBuf, int patchCount, float outSigma[3]) {
        for (int c = 0; c < 3; ++c) {
            double acc = 0.0;
            for (int p = 0; p < patchCount; ++p) {
                for (int i = 0; i < 4096; ++i) {
                    acc += std::abs(patchBuf[(size_t(p) * 4096u + i) * 3u + c]);
                }
            }
            outSigma[c] = static_cast<float>(acc / (double(patchCount) * 4096.0));
        }
    };

    float refSigma[6][3]{};
    for (int s = 0; s < 6; ++s) {
        std::vector<float> pBuf(2u * 4096u * 3u);
        for (int pi = 0; pi < 2; ++pi) {
            for (int py = 0; py < 64; ++py) {
                for (int px = 0; px < 64; ++px) {
                    const size_t sIdx = (size_t(patches[pi].y + py) * w + (patches[pi].x + px)) * 3u;
                    const size_t dIdx = (size_t(pi) * 4096u + size_t(py) * 64u + px) * 3u;
                    for (int c = 0; c < 3; ++c) pBuf[dIdx + c] = refDetails[s][sIdx + c];
                }
            }
        }
        patchMeanAbs(pBuf.data(), 2, refSigma[s]);
    }

    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::ImageData warmupOut;
    sony2fuji::RenderParams warmParams{};
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
        warmParams, w, h, 901, warmupOut).succeeded(), "warmup renderer for shared EGLContext");
    const size_t contextsAfterWarmup = rawlabtest::glesVmStats().createContextCalls;

    sony2fuji::FilterExecutionContext fctx;
    fctx.nativeDevice = renderer.glesDisplayHandle();
    fctx.nativeQueue = renderer.glesContextHandle();
    fctx.nativeSurface = renderer.glesSurfaceHandle();
    sony2fuji::ScopedFilterContext filterScope(&fctx);

    sony2fuji::EawGpuAnalysis gpuAnalysis{};
    require(sony2fuji::gpuEawAnalyze(
        reinterpret_cast<const float*>(src.pixels.data()), w, h,
        model, patches, 2, guideSigma, patchMeanAbs, gpuAnalysis),
        "GLES gpuEawAnalyze succeeded");
    require(rawlabtest::glesVmStats().createContextCalls == contextsAfterWarmup,
        "gpuEawAnalyze reused renderer EGLContext with zero extra context creation");

    double maxEnergyErr = 0.0;
    float maxSigmaErr = 0.0f;
    for (int s = 0; s < 6; ++s) {
        for (int c = 0; c < 3; ++c) {
            maxEnergyErr = std::max(maxEnergyErr, std::abs(gpuAnalysis.energy[s][c] - refEnergy[s][c]));
            maxSigmaErr = std::max(maxSigmaErr, std::abs(gpuAnalysis.sigma[s][c] - refSigma[s][c]));
        }
    }
    require(maxEnergyErr < 1e-8, "GLES C5 energy reduction matches CPU double within 1e-8");
    require(maxSigmaErr < 1e-6f, "GLES C5 patch extraction matches CPU within 1e-6");

    float thresholds[6][3]{};
    for (int s = 0; s < 6; ++s) {
        for (int c = 0; c < 3; ++c) {
            thresholds[s][c] = 0.01f * float(s + 1);
        }
    }
    std::vector<float> filtered(size_t(w) * h * 3u, 0.0f);
    for (int s = 0; s < 6; ++s) {
        for (size_t i = 0; i < size_t(w) * h * 3u; ++i) {
            const float d = refDetails[s][i];
            const float t = thresholds[s][i % 3u];
            filtered[i] += std::copysign(std::max(0.0f, std::abs(d) - t), d);
        }
    }
    for (size_t i = 0; i < size_t(w) * h * 3u; ++i) filtered[i] += coarse[i];

    std::vector<float> norm(size_t(w) * h * 3u);
    std::vector<float> diff(size_t(w) * h * 3u);
    for (int i = 0; i < w * h; ++i) {
        const float f0 = filtered[i * 3 + 0], f1 = filtered[i * 3 + 1], f2 = filtered[i * 3 + 2];
        const float n0 = oa * f0 + ob * f1 + oc * f2;
        const float n1 = oa * f0 - 2.0f * oc * f2;
        const float n2 = oa * f0 - ob * f1 + oc * f2;
        norm[i * 3 + 0] = n0; norm[i * 3 + 1] = n1; norm[i * 3 + 2] = n2;
        const auto orig = normalizeRgb(src.pixels[i]);
        diff[i * 3 + 0] = (orig.r - n0) * (orig.r - n0);
        diff[i * 3 + 1] = (orig.g - n1) * (orig.g - n1);
        diff[i * 3 + 2] = (orig.b - n2) * (orig.b - n2);
    }
    constexpr float gauss25[25] = {
        4.46113445e-05f, 0.000160094773f, 0.000514107582f, 0.00147732475f, 0.00379877002f,
        0.00874087773f,  0.0179974996f,   0.0331599899f,   0.0546715781f,  0.0806592032f,
        0.106485695f,    0.125797987f,    0.132984534f,    0.125797987f,   0.106485695f,
        0.0806592032f,   0.0546715781f,   0.0331599899f,   0.0179974996f,  0.00874087773f,
        0.00379877002f,  0.00147732475f,  0.000514107582f, 0.000160094773f, 4.46113445e-05f
    };
    auto reflect101 = [](int idx, int len) {
        if (len <= 1) return 0;
        const int period = 2 * (len - 1);
        idx %= period;
        if (idx < 0) idx += period;
        return idx < len ? idx : period - idx;
    };
    std::vector<float> tmpBlur(size_t(w) * h * 3u, 0.0f), varBlur(size_t(w) * h * 3u, 0.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int k = 0; k < 25; ++k) {
                const int rx = reflect101(x + k - 12, w);
                for (int c = 0; c < 3; ++c) tmpBlur[(y * w + x) * 3 + c] += diff[(y * w + rx) * 3 + c] * gauss25[k];
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int k = 0; k < 25; ++k) {
                const int ry = reflect101(y + k - 12, h);
                for (int c = 0; c < 3; ++c) varBlur[(y * w + x) * 3 + c] += tmpBlur[(ry * w + x) * 3 + c] * gauss25[k];
            }
        }
    }
    sony2fuji::ImageData cpuOut(w, h);
    for (int i = 0; i < w * h; ++i) {
        for (int c = 0; c < 3; ++c) {
            const float variance = std::max(varBlur[i * 3 + c], 0.0f);
            const float radius = std::sqrt(variance);
            const float val = norm[i * 3 + c];
            const float lin = model.sqrtB[c] * val;
            float res;
            if (val >= radius) res = lin + 0.25f * model.a[c] * val * val + 0.25f * model.a[c] * variance;
            else if (val <= -radius) res = lin;
            else {
                const float pos = val + radius;
                res = lin + 0.125f * model.a[c] * pos * pos;
            }
            (&cpuOut.pixels[i].r)[c] = res;
        }
    }

    sony2fuji::ImageData gpuOut(w, h);
    require(sony2fuji::gpuEawFilter(
        reinterpret_cast<const float*>(src.pixels.data()), w, h,
        model, guideSigma, thresholds,
        reinterpret_cast<float*>(gpuOut.pixels.data())),
        "GLES gpuEawFilter succeeded");
    require(rawlabtest::glesVmStats().createContextCalls == contextsAfterWarmup,
        "gpuEawFilter reused renderer EGLContext with zero extra context creation");

    const float eawDiff = maxRgbDiff(cpuOut, gpuOut);
    require(eawDiff < 2e-6f, ("GLES C5 EAW parity < 2e-6 NORM_INF (got " + std::to_string(eawDiff) + ")").c_str());
    std::cout << "PASS testGlesC5EawWavelet (energyErr=" << maxEnergyErr << ", eawDiff=" << eawDiff << ")\n";
}

// 图像放不进一个缓冲时，分析逐块写同一个缓冲，中间没有读回：不能覆盖显卡可能还在读的数据，结果要和整图上传一致。
void testEawTiledUploadKeepsInFlightData() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    ScopedTempDir cacheDir("wave3d_eaw_tiled_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());

    constexpr int w = 370, h = 330, depth = 2;
    const auto src = makePatternImage(w, h);
    const auto* rgb = reinterpret_cast<const float*>(src.pixels.data());
    sony2fuji::EawGpuModel model{};
    for (int c = 0; c < 3; ++c) {
        model.a[c] = 1e-4f;
        model.b[c] = 2.25e-4f;
        model.r[c] = model.sqrtB[c] = std::sqrt(model.b[c]);
    }
    const float guideSigma[3]{0.025f, 0.018f, 0.018f};
    const sony2fuji::EawGpuPatch patches[2]{{8, 8}, {200, 180}};
    const sony2fuji::EawPatchSigmaFn meanAbs = [](const float* data, int count, float sigma[3]) {
        for (int c = 0; c < 3; ++c) {
            double sum = 0.0;
            for (int i = 0; i < count * 4096; ++i) sum += std::abs(data[size_t(i) * 3u + c]);
            sigma[c] = static_cast<float>(sum / (count * 4096.0));
        }
    };
    const auto analyze = [&](sony2fuji::EawGpuAnalysis& out) {
        sony2fuji::FilterExecutionContext context;
        sony2fuji::ScopedFilterContext scope(&context);
        return sony2fuji::gpuEawAnalyze(rgb, w, h, model, patches, 2, guideSigma, meanAbs, out, depth);
    };

    sony2fuji::EawGpuAnalysis whole{}, tiled[3]{}, afterFailure{};
    require(analyze(whole), "whole-image upload analysis");
    rawlabtest::glesVmConfig().maxSsboBytes = 1400 * 1024;
    require(src.pixels.size() * sizeof(src.pixels[0]) > size_t(rawlabtest::glesVmConfig().maxSsboBytes),
        "image must not fit one buffer");
    rawlabtest::glesVmStats().resetCounters();
    for (auto& result : tiled) require(analyze(result), "tiled upload analysis");
    require(rawlabtest::glesVmStats().ssboInFlightOverwrites == 0,
        ("tiled analysis never overwrites a buffer the GPU may still read (got " +
         std::to_string(rawlabtest::glesVmStats().ssboInFlightOverwrites) + ")").c_str());
    double diff = 0.0;
    for (int s = 0; s < depth; ++s) {
        for (int c = 0; c < 3; ++c) {
            diff = std::max(diff, std::abs(tiled[0].energy[s][c] - whole.energy[s][c]));
            diff = std::max(diff, double(std::abs(tiled[0].sigma[s][c] - whole.sigma[s][c])));
            for (int i = 1; i < 3; ++i) {
                require(tiled[i].energy[s][c] == tiled[0].energy[s][c] && tiled[i].sigma[s][c] == tiled[0].sigma[s][c],
                    "repeated tiled analysis is identical");
            }
        }
    }
    require(diff < 1e-6, ("tiled analysis matches the whole-image one (got " + std::to_string(diff) + ")").c_str());

    for (const GLenum failure : {GLenum(GL_NO_ERROR), GLenum(GL_OUT_OF_MEMORY)}) {
        if (failure == GL_NO_ERROR) rawlabtest::glesVmConfig().failNextUnmapBufferError = GL_OUT_OF_MEMORY;
        else rawlabtest::glesVmConfig().failNextMapBufferError = failure;
        require(!analyze(afterFailure), "a failed buffer upload is reported so that the CPU takes over");
        require(analyze(afterFailure) && afterFailure.energy[0][0] == tiled[0].energy[0][0],
            "analysis works again after a failed upload");
    }
    rawlabtest::glesVmConfig() = {};
    std::cout << "PASS testEawTiledUploadKeepsInFlightData (diff=" << diff << ")\n";
}

// 预览缓存按段填充时也不读回，每段都写同一个源缓冲。一个缓冲只放得下 5 行源图，中间几段都是 5 行，
// 大小相同才会重用缓冲而不是重新分配。
void testBandedPreviewCacheKeepsInFlightData() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    const auto src = makePatternImage(1638, 12);
    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Preview;
    const auto render = [&](sony2fuji::ImageData& out) {
        sony2fuji::GlesPhotoRenderer renderer;
        rawlabtest::glesVmStats().resetCounters();
        require(renderer.renderWithOutcome(sony2fuji::GpuSourceSpan::fromImageData(src), sony2fuji::ColorSpace::sRGB,
            params, 64, 12, 930, out).succeeded(), "preview render");
    };
    sony2fuji::ImageData whole, banded;
    render(whole);
    rawlabtest::glesVmConfig().maxSsboBytes = 96 * 1024;
    render(banded);
    const auto stats = rawlabtest::glesVmStats();
    rawlabtest::glesVmConfig() = {};
    require(stats.dispatchCalls > 2 && stats.totalMapReadBytes == banded.pixels.size() * sizeof(banded.pixels[0]),
        "preview cache is filled in several bands with one readback");
    require(stats.ssboInFlightOverwrites == 0,
        ("banded preview upload never overwrites a buffer the GPU may still read (got " +
         std::to_string(stats.ssboInFlightOverwrites) + ")").c_str());
    const float diff = maxRgbDiff(whole, banded);
    require(diff < 1e-4f, ("banded preview matches the whole-image one (got " + std::to_string(diff) + ")").c_str());
    std::cout << "PASS testBandedPreviewCacheKeepsInFlightData (diff=" << diff << ")\n";
}

}

// 拖动滑杆时上一帧会被中途取消，显卡可能还在读它的数据。逐个取消点试一遍：下一帧不能覆盖这些数据，
// 结果要和从没取消过的渲染器完全一样。
void testCancelledPreviewKeepsInFlightData() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    ScopedTempDir cacheDir("wave3c_cancel_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());
    constexpr int kSize = 16;
    const auto first = makePatternImage(kSize, kSize);
    auto second = first;
    for (auto& px : second.pixels) px = {px.b, px.r, px.g};

    sony2fuji::RenderParams sharpen{};
    sharpen.intent = sony2fuji::RenderIntent::Preview;
    sharpen.outputSharpening = sony2fuji::OutputSharpening::High;
    sharpen.applyOutputSharpeningOnGpu = true;
    sony2fuji::RenderParams effects = sharpen;
    effects.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
    effects.basicV3 = true;
    effects.displayInput = true;
    effects.atmosphere.dehaze = 0.5f;
    effects.filmOptics.halationAmount = 40.0f;
    sony2fuji::LocalMaskLayer layer;
    layer.id = "full";
    layer.enabled = true;
    layer.inverted = true;
    layer.amount = 100.0f;
    layer.adjustments.dehaze = 0.3f;
    layer.adjustments.contrast = 0.3f;
    effects.localMasks.layers.push_back(layer);

    struct Case { const char* name; const sony2fuji::RenderParams* params; int step; };
    for (const Case& item : {Case{"sharpening", &sharpen, 1}, Case{"effects and mask", &effects, 4}}) {
        const auto render = [&](sony2fuji::GlesPhotoRenderer& renderer, const sony2fuji::ImageData& src,
                                uint64_t revision, sony2fuji::ImageData& out) {
            const auto outcome = renderer.renderWithOutcome(sony2fuji::GpuSourceSpan::fromImageData(src),
                sony2fuji::ColorSpace::sRGB, *item.params, kSize, kSize, revision, out);
            require(outcome.succeeded(), (std::string(item.name) + ": render failed: " + outcome.message).c_str());
        };
        sony2fuji::ImageData expected;
        {
            sony2fuji::GlesPhotoRenderer fresh;
            render(fresh, second, 0u, expected);
        }
        int cancelledFrames = 0, leftInFlight = 0;
        for (int stopAt = 1;; stopAt += item.step) {
            sony2fuji::GlesPhotoRenderer renderer;
            int polls = 0;
            struct Counter { int* polls; int stopAt; } counter{&polls, stopAt};
            bool cancelled = false;
            sony2fuji::ImageData discarded;
            try {
                sony2fuji::ProcessingCancellationScope scope({
                    [](void* ctx) -> int32_t {
                        auto* c = static_cast<Counter*>(ctx);
                        return ++*c->polls >= c->stopAt ? 1 : 0;
                    },
                    &counter});
                render(renderer, first, 0u, discarded);
            } catch (const sony2fuji::ProcessingCancelled&) {
                cancelled = true;
            }
            if (!cancelled) break;
            ++cancelledFrames;
            for (const auto& entry : rawlabtest::detail::state().buffers) {
                if (entry.second.inFlight) { ++leftInFlight; break; }
            }
            rawlabtest::glesVmStats().resetCounters();
            sony2fuji::ImageData next;
            render(renderer, second, 0u, next);
            require(rawlabtest::glesVmStats().ssboInFlightOverwrites == 0 && maxRgbDiff(next, expected) == 0.0f,
                (std::string(item.name) + ": frame after cancellation " + std::to_string(stopAt) + " is unaffected").c_str());
        }
        require(cancelledFrames > 1 && leftInFlight > 0, "some cancelled frames leave work on the GPU");
        std::cout << "PASS testCancelledPreviewKeepsInFlightData " << item.name << " (" << cancelledFrames
                  << " cancellation points, " << leftInFlight << " with pending work)\n";
    }
}

void testCancelledRenderKeepsAnalysis() {
    rawlabtest::resetGlesVmState();
    rawlabtest::glesVmConfig() = {};
    ScopedTempDir cacheDir("wave3c_cancel_analysis_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());
    std::string failed;
    rawlabtest::checkCancelledRendersKeepAnalysis<sony2fuji::GlesPhotoRenderer>(3, [&](bool ok, const std::string& name) {
        std::cout << (ok ? "PASS " : "FAIL ") << name << std::endl;
        if (!ok) failed += name + "; ";
    });
    require(failed.empty(), failed.c_str());
}

void testFusedChromaCoarseGridFitsBandScratch() {
    rawlabtest::resetGlesVmState();
    ScopedTempDir cacheDir("wave3c_chroma_coarse_cache_tmp");
    ScopedEnvVar envGuard("RAWLAB_GLES_SHADER_CACHE_DIR", cacheDir.dir.string().c_str());
    constexpr int kWidth = 16;
    constexpr int kHeight = 3200;
    sony2fuji::ImageData noisy(kWidth, kHeight);
    uint32_t rng = 1234567u;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            rng = rng * 1664525u + 1013904223u;
            const float nR = ((static_cast<float>(rng & 0xFFFFu) / 65535.0f) - 0.5f) * 0.3f;
            rng = rng * 1664525u + 1013904223u;
            const float nB = ((static_cast<float>(rng & 0xFFFFu) / 65535.0f) - 0.5f) * 0.3f;
            noisy.at(x, y) = sony2fuji::RGB(0.55f + nR, 0.45f, 0.35f + nB);
        }
    }
    sony2fuji::GlesPhotoRenderer renderer;
    sony2fuji::RenderParams base{};
    base.intent = sony2fuji::RenderIntent::Preview;
    sony2fuji::ImageData pre;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(noisy), sony2fuji::ColorSpace::sRGB,
        base, kWidth, kHeight, 710, pre).succeeded(), "GLES tall chroma base succeeded");
    sony2fuji::RenderParams p2 = base;
    p2.chromaDenoise = 2;
    sony2fuji::ImageData out;
    require(renderer.renderWithOutcome(
        sony2fuji::GpuSourceSpan::fromImageData(noisy), sony2fuji::ColorSpace::sRGB,
        p2, kWidth, kHeight, 711, out).succeeded(), "GLES tall chromaDenoise=2 succeeded");
    if (!sony2fuji::chromaDenoiseAvailable()) {
        std::cout << "PASS testFusedChromaCoarseGridFitsBandScratch (no CPU chroma reference in this build)\n";
        return;
    }
    sony2fuji::ImageData cpuRef = pre;
    sony2fuji::ChromaDenoiseDiagnostics diagnostics{};
    require(sony2fuji::applyChromaDenoiseWorking(cpuRef, 2, &diagnostics, sony2fuji::GpuMode::Off) ==
        sony2fuji::ErrorCode::Success && diagnostics.applied, "CPU chroma reference applied on the tall image");
    const float chDiff = maxRgbDiff(out, cpuRef);
    std::cout << "testFusedChromaCoarseGridFitsBandScratch cpuDiff=" << chDiff << '\n';
    require(chDiff <= 3e-3f, ("GPU chromaDenoise=2 tracks CPU on a coarse grid larger than one band (got " +
        std::to_string(chDiff) + ")").c_str());
    std::cout << "PASS testFusedChromaCoarseGridFitsBandScratch\n";
}

int main() {
    testProgramBinaryDiskCache();
    testUnifiedEglContextAndLutConcurrency();
    testGpuGuidanceFieldsAndExposureCache();
    testFusedChromaDenoiseZeroReadback();
    testFusedChromaCoarseGridFitsBandScratch();
    testGeometryOutputSharpenAndTpdfReadback();
    testGlesC5EawWavelet();
    testEawTiledUploadKeepsInFlightData();
    testBandedPreviewCacheKeepsInFlightData();
    testCancelledPreviewKeepsInFlightData();
    testCancelledRenderKeepsAnalysis();
    return 0;
}
