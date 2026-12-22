#include "pipeline/sdr/pipeline.h"
#include "domain/effects/wavelet_denoise.h"
#include "backends/gpu/metal/metal_stats.h"
#include "native_gpu_test_support.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sony2fuji;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

RenderBackend expectedNativeRenderBackend() noexcept {
#if defined(SONY2FUJI_ENABLE_METAL)
    return RenderBackend::Metal;
#elif defined(SONY2FUJI_ENABLE_GLES)
    return RenderBackend::Gles;
#elif defined(SONY2FUJI_ENABLE_D3D11)
    return RenderBackend::D3d11;
#else
    return RenderBackend::Cpu;
#endif
}

class ScopedEnvVar {
public:
    ScopedEnvVar(const char* name, const char* value) : name_(name) {
        if (const char* prev = std::getenv(name)) {
            hadPrevious_ = true;
            previous_ = prev;
        }
        setEnv(value);
    }

    ~ScopedEnvVar() {
        setEnv(hadPrevious_ ? previous_.c_str() : nullptr);
    }

    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

private:
    void setEnv(const char* value) const {
#if defined(_WIN32)
        _putenv_s(name_, value ? value : "");
#else
        if (value) {
            setenv(name_, value, 1);
        } else {
            unsetenv(name_);
        }
#endif
    }

    const char* name_;
    bool hadPrevious_ = false;
    std::string previous_;
};

RenderParams makeRawPreviewParams(
    const std::string& rawPath,
    float exposureEV,
    float brightness,
    const std::string& lutPath,
    float lutStrength,
    float highlights = -0.30f,
    float shadows = 0.25f
) {
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.inputPath = rawPath;
    params.wbMode = RenderWhiteBalanceMode::Camera;
    params.exposureEV = exposureEV;
    params.brightness = brightness;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.highlights = highlights;
    params.shadows = shadows;
    params.lutPath = lutPath;
    params.lutStrength = lutStrength;
    params.intent = RenderIntent::Preview;
    params.sizeMode = RenderSizeMode::LimitLongEdge;
    params.longEdge = 256;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    return params;
}

std::vector<uint8_t> makeSyntheticRgba8(uint32_t width, uint32_t height) {
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4u, 255u);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t idx = (static_cast<size_t>(y) * width + x) * 4u;
            if (x == 0 && y == 0) {
                pixels[idx + 0] = 0u;
                pixels[idx + 1] = 0u;
                pixels[idx + 2] = 0u;
            } else if (x == width - 1u && y == height - 1u) {
                pixels[idx + 0] = 255u;
                pixels[idx + 1] = 255u;
                pixels[idx + 2] = 255u;
            } else {
                pixels[idx + 0] = static_cast<uint8_t>((x * 7u + y * 3u) % 253u + 1u);
                pixels[idx + 1] = static_cast<uint8_t>((x * 5u + y * 11u) % 253u + 1u);
                pixels[idx + 2] = static_cast<uint8_t>((x * 13u + y * 17u) % 253u + 1u);
            }
        }
    }
    return pixels;
}

void assertResidentGpuReport(const Pipeline& pipe, const char* context) {
    const RenderBackend native = expectedNativeRenderBackend();
    require(pipe.lastBackend() == native,
        std::string(context) + ": expected native GPU backend");
    require(pipe.gpuFallbackReason() == GpuFallbackReason::None,
        std::string(context) + ": expected GpuFallbackReason::None");
    require(pipe.unsupportedReason() == UnsupportedReason::None,
        std::string(context) + ": expected UnsupportedReason::None");
    const GpuExecutionReport report = pipe.gpuExecutionReport();
    require(report.planned, std::string(context) + ": expected planned == true");
    require(report.tier == GpuExecutionTier::Resident,
        std::string(context) + ": expected T0 Resident tier");
    require(report.plannedTier == GpuExecutionTier::Resident,
        std::string(context) + ": expected T0 Resident plannedTier");
    require(report.retries == 0u, std::string(context) + ": expected retries == 0");
    require(report.workWidth > 0u && report.workHeight > 0u,
        std::string(context) + ": expected non-zero work dimensions");
}

void testRequirementA_T0ResidentAndNegativeGuards(
    const std::string& bayerDng,
    const std::string& linearDng,
    const std::string& lutPath
) {
    {
        Pipeline cpuPipe;
        cpuPipe.setGpuConfig(GpuMode::Off);
        require(cpuPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "cpu setPV");
        OwnedPixelBuffer buf;
        const auto params = makeRawPreviewParams(bayerDng, 0.0f, 1.0f, lutPath, 0.8f);
        require(cpuPipe.process(params, &buf) == RenderStatus::Ok, "cpu render failed");
        require(cpuPipe.lastBackend() == RenderBackend::Cpu, "GpuMode::Off must report Cpu");
        require(cpuPipe.gpuFallbackReason() == GpuFallbackReason::None,
            "GpuMode::Off must report GpuFallbackReason::None");
        const GpuExecutionReport report = cpuPipe.gpuExecutionReport();
        require(!report.planned && report.tier == GpuExecutionTier::Unsupported,
            "GpuMode::Off must not report planned/Resident");
    }

    if (!rawlabtest::nativeGpuAvailable()) {
        return;
    }

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
    for (const GpuMode mode : {GpuMode::Auto, GpuMode::Force}) {
        {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "bayer setPV");
            pipe.setInteractivePreview(true);
            pipe.setViewportPreview(true);
            OwnedPixelBuffer buf;
            const auto params = makeRawPreviewParams(bayerDng, 0.15f, 1.0f, lutPath, 0.75f);
            require(pipe.process(params, &buf) == RenderStatus::Ok, "bayer GPU render failed");
            assertResidentGpuReport(pipe, "bayer-demosaic.dng standard recipe");
        }

        {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "linear setPV");
            OwnedPixelBuffer buf;
            const auto params = makeRawPreviewParams(linearDng, 0.0f, 1.0f, std::string{}, 0.0f);
            require(pipe.process(params, &buf) == RenderStatus::Ok, "linear GPU render failed");
            assertResidentGpuReport(pipe, "linear-uncompressed.dng standard recipe");
        }

        {
            const std::vector<uint8_t> rgba = makeSyntheticRgba8(128, 96);
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "buf setPV");
            RenderParams params;
            params.inputType = RenderInputType::DisplayBuffer;
            params.inputPixels = rgba.data();
            params.inputWidth = 128;
            params.inputHeight = 96;
            params.inputPixelFormat = PixelBufferFormat::RGBA8;
            params.inputColorSpace = ColorSpace::sRGB;
            params.lutPath = lutPath;
            params.lutStrength = 0.6f;
            params.highlights = -0.25f;
            params.shadows = 0.2f;
            params.intent = RenderIntent::Preview;
            params.sizeMode = RenderSizeMode::Native;
            params.outputTarget = RenderOutputTarget::Buffer;
            params.outputFormat = RenderOutputFormat::RGBA8;
            OwnedPixelBuffer buf;
            require(pipe.process(params, &buf) == RenderStatus::Ok, "synthetic GPU render failed");
            assertResidentGpuReport(pipe, "synthetic display buffer standard recipe");
        }
    }

    {
        Pipeline roiPipe;
        roiPipe.setGpuConfig(GpuMode::Force);
        require(roiPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "roi setPV");
        require(roiPipe.setViewportRoi({true, 0.1, 0.1, 0.9, 0.9, 256}) == RenderStatus::Ok, "setViewportRoi");
        OwnedPixelBuffer buf;
        const auto params = makeRawPreviewParams(bayerDng, 0.0f, 1.0f, lutPath, 0.5f);
        require(roiPipe.process(params, &buf) == RenderStatus::Ok, "ROI GPU render failed");
        assertResidentGpuReport(roiPipe, "ROI standard recipe");
    }

    {
        ScopedEnvVar vram("SONY2FUJI_SIMULATED_VRAM_BYTES", "16777216");
        const std::vector<uint8_t> bigRgba = makeSyntheticRgba8(1024, 1400);
        Pipeline vramPipe;
        vramPipe.setGpuConfig(GpuMode::Auto);
        require(vramPipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "vram setPV");
        RenderParams params;
        params.inputType = RenderInputType::DisplayBuffer;
        params.inputPixels = bigRgba.data();
        params.inputWidth = 1024;
        params.inputHeight = 1400;
        params.inputPixelFormat = PixelBufferFormat::RGBA8;
        params.inputColorSpace = ColorSpace::sRGB;
        params.highlights = -0.2f;
        params.shadows = 0.2f;
        params.intent = RenderIntent::Preview;
        params.sizeMode = RenderSizeMode::Native;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGBA8;
        OwnedPixelBuffer buf;
        require(vramPipe.process(params, &buf) == RenderStatus::Ok, "constrained VRAM render failed");
        const GpuExecutionReport report = vramPipe.gpuExecutionReport();
        require(report.tier != GpuExecutionTier::Resident,
            "Constrained SONY2FUJI_SIMULATED_VRAM_BYTES=16MiB on 17.2MB frame must NOT report Resident");
        if (vramPipe.lastBackend() != RenderBackend::Cpu) {
            require(report.planned, "Non-CPU constrained GPU render must record planned=true");
            require(report.tier == GpuExecutionTier::PartialResident || report.tier == GpuExecutionTier::Banded,
                "Constrained GPU render must report PartialResident or Banded step-down");
        }
    }
#endif
}

void testRequirementBI_ExposureLookStrengthDrag(
    const std::string& bayerDng,
    const std::string& lutPath
) {
    auto runBasicToneDrag = [&](GpuMode mode) {
        Pipeline pipe;
        pipe.setGpuConfig(mode);
        require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "b-i basicTone setPV");
        pipe.setInteractivePreview(false);
        pipe.setViewportPreview(true);

        const bool expectGpu = (mode == GpuMode::Auto && rawlabtest::nativeGpuAvailable());
        OwnedPixelBuffer buf;
        const auto p0 = makeRawPreviewParams(bayerDng, 0.0f, 1.0f, lutPath, 0.8f, -0.35f, 0.25f);
        require(pipe.process(p0, &buf) == RenderStatus::Ok, "b-i basicTone initial render failed");
        if (expectGpu) {
            require(pipe.lastBackend() == expectedNativeRenderBackend(),
                "b-i basicTone initial render must run on native GPU backend");
            require(pipe.gpuFallbackReason() == GpuFallbackReason::None,
                "b-i basicTone initial render must have no GPU fallback");
        }

        const uint64_t raw0 = pipe.rawDecodeCount();
        const uint64_t dem0 = pipe.demosaicCount();
        const uint64_t bt0 = pipe.basicToneFieldBuildCount();
        const uint64_t wav0 = pipe.waveletCacheDiagnostics().filterRuns;
        const uint64_t up0 = pipe.metalSourceUploads();
        require(raw0 == 1u, "initial RAW render must decode once (got " + std::to_string(raw0) + ")");
        require(dem0 >= 1u, "initial Bayer RAW render must record demosaic execution (got " + std::to_string(dem0) + ")");
        require(bt0 == 1u, "initial BasicToneV3 render must build field once (got " + std::to_string(bt0) + ")");

        struct Step { float ev; float bright; float strength; };
        const std::vector<Step> steps = {
            {0.35f, 1.0f, 0.8f},
            {-0.60f, 1.15f, 0.5f},
            {0.85f, 0.90f, 1.2f},
            {-0.25f, 1.05f, 0.0f},
        };
        for (const auto& s : steps) {
            const auto p = makeRawPreviewParams(bayerDng, s.ev, s.bright, lutPath, s.strength, -0.35f, 0.25f);
            require(pipe.process(p, &buf) == RenderStatus::Ok, "b-i basicTone drag render failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-i basicTone drag must stay on native GPU backend");
            }
            require(pipe.rawDecodeCount() == raw0, "b-i basicTone drag must not re-decode RAW");
            require(pipe.demosaicCount() == dem0, "b-i basicTone drag must not re-demosaic");
            require(pipe.basicToneFieldBuildCount() == bt0, "b-i basicTone drag must not rebuild BasicToneV3Field");
            require(pipe.waveletCacheDiagnostics().filterRuns == wav0, "b-i basicTone drag must not run wavelet");
            if (mode == GpuMode::Auto && pipe.lastBackend() == RenderBackend::Metal) {
                require(pipe.metalSourceUploads() == up0, "b-i Metal basicTone drag must have zero extra source uploads");
            }
        }

        auto wbChanged = makeRawPreviewParams(bayerDng, 0.1f, 1.0f, lutPath, 0.8f, -0.35f, 0.25f);
        wbChanged.wbMode = RenderWhiteBalanceMode::Temperature;
        wbChanged.temperature = 4200.0f;
        wbChanged.tint = 15.0f;
        require(pipe.process(wbChanged, &buf) == RenderStatus::Ok, "b-i WB invalidation render failed");
        require(pipe.rawDecodeCount() > raw0, "WB change must increment rawDecodeCount");
        require(pipe.demosaicCount() > dem0, "WB change must increment demosaicCount");
    };

    runBasicToneDrag(GpuMode::Off);
    runBasicToneDrag(GpuMode::Auto);

    if (waveletDenoiseAvailable()) {
        auto runWaveletDrag = [&](GpuMode mode) {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "b-i wavelet setPV");
            pipe.setInteractivePreview(false);
            pipe.setViewportPreview(true);
            require(pipe.setWaveletDenoise(true, 0.45f, 0.35f, 0.20f) == RenderStatus::Ok, "b-i setWaveletDenoise");

            const bool expectGpu = (mode == GpuMode::Auto && rawlabtest::nativeGpuAvailable());
            OwnedPixelBuffer buf;
            const auto p0 = makeRawPreviewParams(bayerDng, 0.0f, 1.0f, lutPath, 0.7f, 0.0f, 0.0f);
            require(pipe.process(p0, &buf) == RenderStatus::Ok, "b-i wavelet initial render failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-i wavelet initial render must run on native GPU backend");
                require(pipe.gpuFallbackReason() == GpuFallbackReason::None,
                    "b-i wavelet initial render must have no GPU fallback");
            }

            const uint64_t raw0 = pipe.rawDecodeCount();
            const uint64_t dem0 = pipe.demosaicCount();
            const uint64_t bt0 = pipe.basicToneFieldBuildCount();
            const uint64_t wav0 = pipe.waveletCacheDiagnostics().filterRuns;
            require(raw0 == 1u, "b-i wavelet initial RAW decode (got " + std::to_string(raw0) + ")");
            require(dem0 >= 1u, "b-i wavelet initial demosaic (got " + std::to_string(dem0) + ")");
            require(wav0 == 1u, "b-i wavelet initial filter run (got " + std::to_string(wav0) + ")");

            struct Step { float ev; float bright; float strength; };
            const std::vector<Step> steps = {
                {0.40f, 1.0f, 0.7f},
                {-0.50f, 1.2f, 0.4f},
                {0.75f, 0.85f, 1.0f},
            };
            for (const auto& s : steps) {
                const auto p = makeRawPreviewParams(bayerDng, s.ev, s.bright, lutPath, s.strength, 0.0f, 0.0f);
                require(pipe.process(p, &buf) == RenderStatus::Ok, "b-i wavelet drag render failed");
                if (expectGpu) {
                    require(pipe.lastBackend() == expectedNativeRenderBackend(),
                        "b-i wavelet drag must stay on native GPU backend");
                }
                require(pipe.rawDecodeCount() == raw0, "b-i wavelet drag must have delta(rawDecodeCount)==0");
                require(pipe.demosaicCount() == dem0, "b-i wavelet drag must have delta(demosaicCount)==0");
                require(pipe.basicToneFieldBuildCount() == bt0, "b-i wavelet drag must have delta(basicToneFieldBuildCount)==0");
                require(pipe.waveletCacheDiagnostics().filterRuns == wav0,
                    "b-i wavelet drag must have delta(wavelet filterRuns)==0");
            }
        };
        runWaveletDrag(GpuMode::Off);
        runWaveletDrag(GpuMode::Auto);
    }
}

void testRequirementBII_PostAtmosphereDrag(
    const std::string& bayerDng,
    const std::string& lutPath
) {
    auto runPostAtmosphere = [&](GpuMode mode) {
        const bool expectGpu = (mode == GpuMode::Auto && rawlabtest::nativeGpuAvailable());
        const bool useWavelet = (mode == GpuMode::Auto && waveletDenoiseAvailable());

        {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "b-ii setPV 1");
            pipe.setInteractivePreview(false);
            pipe.setViewportPreview(true);
            if (useWavelet) {
                require(pipe.setWaveletDenoise(true, 0.35f, 0.25f, 0.15f) == RenderStatus::Ok, "b-ii setWavelet 1");
            }
            require(pipe.setAtmosphere(AtmosphereOptions{0.0f, 0.35f, 0.0f}) == RenderStatus::Ok, "b-ii setDehaze");

            OwnedPixelBuffer buf;
            const auto base = makeRawPreviewParams(bayerDng, 0.2f, 1.0f, lutPath, 0.75f, -0.3f, 0.2f);
            require(pipe.process(base, &buf) == RenderStatus::Ok, "b-ii sub1 initial render failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-ii sub1 initial render must run on native GPU backend");
                require(pipe.gpuFallbackReason() == GpuFallbackReason::None,
                    "b-ii sub1 initial render must have no GPU fallback");
            }

            const uint64_t raw0 = pipe.rawDecodeCount();
            const uint64_t dem0 = pipe.demosaicCount();
            const uint64_t bt0 = pipe.basicToneFieldBuildCount();
            const uint64_t deh0 = pipe.dehazeAnalysisBuilds();
            const uint64_t cla0 = pipe.clarityFieldBuilds();
            const uint64_t wav0 = pipe.waveletCacheDiagnostics().filterRuns;
            require(raw0 == 1u, "b-ii sub1 initial rawDecodeCount must be 1 (got " + std::to_string(raw0) + ")");
            require(dem0 >= 1u, "b-ii sub1 initial demosaicCount must be >= 1 (got " + std::to_string(dem0) + ")");
            require(bt0 >= 1u, "b-ii sub1 initial basicToneFieldBuildCount must be >= 1 (got " + std::to_string(bt0) + ")");
            require(deh0 >= 1u, "b-ii sub1 initial dehazeAnalysisBuilds must be >= 1 (got " + std::to_string(deh0) + ")");
            if (useWavelet) {
                require(wav0 == 1u, "b-ii sub1 initial wavelet filterRuns must be 1 (got " + std::to_string(wav0) + ")");
            }

            require(pipe.setAtmosphere(AtmosphereOptions{0.0f, 0.65f, 0.0f}) == RenderStatus::Ok, "b-ii dehaze drag");
            auto p1 = base;
            p1.contrast = 1.25f;
            p1.saturation = 1.15f;
            require(pipe.process(p1, &buf) == RenderStatus::Ok, "b-ii step1 failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-ii sub1 step1 must stay on native GPU backend");
            }

            ToneCurveConfig curve;
            curve.mode = ToneCurveMode::Custom;
            curve.count = 4;
            curve.points[0] = {0.0, 0.0};
            curve.points[1] = {0.25, 0.20};
            curve.points[2] = {0.75, 0.82};
            curve.points[3] = {1.0, 1.0};
            require(pipe.setToneCurve(curve) == RenderStatus::Ok, "b-ii setToneCurve");
            HslOptions hsl;
            hsl.hue[0] = 8.0f;
            hsl.saturation[2] = 0.2f;
            require(pipe.setHsl(hsl) == RenderStatus::Ok, "b-ii setHsl");
            ColorGradingOptions cg;
            cg.wheels[0] = ColorGradingWheel{40.0f, 0.15f, 0.0f};
            cg.wheels[2] = ColorGradingWheel{210.0f, 0.12f, 0.0f};
            require(pipe.setColorGrading(cg) == RenderStatus::Ok, "b-ii setColorGrading");
            require(pipe.process(p1, &buf) == RenderStatus::Ok, "b-ii step2 failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-ii sub1 step2 must stay on native GPU backend");
            }

            require(pipe.rawDecodeCount() == raw0, "b-ii sub1 delta(rawDecodeCount) != 0");
            require(pipe.demosaicCount() == dem0, "b-ii sub1 delta(demosaicCount) != 0");
            require(pipe.basicToneFieldBuildCount() == bt0, "b-ii sub1 delta(basicToneFieldBuildCount) != 0");
            require(pipe.dehazeAnalysisBuilds() == deh0, "b-ii sub1 delta(dehazeAnalysisBuilds) != 0");
            require(pipe.clarityFieldBuilds() == cla0, "b-ii sub1 delta(clarityFieldBuilds) != 0");
            require(pipe.waveletCacheDiagnostics().filterRuns == wav0, "b-ii sub1 delta(wavelet filterRuns) != 0");
        }

        {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "b-ii setPV 2");
            pipe.setInteractivePreview(false);
            pipe.setViewportPreview(true);
            if (useWavelet) {
                require(pipe.setWaveletDenoise(true, 0.35f, 0.25f, 0.15f) == RenderStatus::Ok, "b-ii setWavelet 2");
            }
            require(pipe.setAtmosphere(AtmosphereOptions{0.35f, 0.40f, 0.15f}) == RenderStatus::Ok, "b-ii setAtmo 2");

            OwnedPixelBuffer buf;
            const auto base = makeRawPreviewParams(bayerDng, 0.1f, 1.0f, lutPath, 0.6f, -0.25f, 0.25f);
            require(pipe.process(base, &buf) == RenderStatus::Ok, "b-ii sub2 initial render failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-ii sub2 initial render must run on native GPU backend");
                require(pipe.gpuFallbackReason() == GpuFallbackReason::None,
                    "b-ii sub2 initial render must have no GPU fallback");
            }

            const uint64_t raw0 = pipe.rawDecodeCount();
            const uint64_t dem0 = pipe.demosaicCount();
            const uint64_t bt0 = pipe.basicToneFieldBuildCount();
            const uint64_t deh0 = pipe.dehazeAnalysisBuilds();
            const uint64_t cla0 = pipe.clarityFieldBuilds();
            const uint64_t wav0 = pipe.waveletCacheDiagnostics().filterRuns;
            require(raw0 == 1u, "b-ii sub2 initial rawDecodeCount must be 1 (got " + std::to_string(raw0) + ")");
            require(dem0 >= 1u, "b-ii sub2 initial demosaicCount must be >= 1 (got " + std::to_string(dem0) + ")");
            require(bt0 >= 1u, "b-ii sub2 initial basicToneFieldBuildCount must be >= 1 (got " + std::to_string(bt0) + ")");
            require(deh0 >= 1u, "b-ii sub2 initial dehazeAnalysisBuilds must be >= 1 (got " + std::to_string(deh0) + ")");
            require(cla0 >= 1u, "b-ii sub2 initial clarityFieldBuilds must be >= 1 (got " + std::to_string(cla0) + ")");
            if (useWavelet) {
                require(wav0 == 1u, "b-ii sub2 initial wavelet filterRuns must be 1 (got " + std::to_string(wav0) + ")");
            }

            require(pipe.setAtmosphere(AtmosphereOptions{0.75f, 0.40f, 0.45f}) == RenderStatus::Ok, "b-ii drag clarity/texture");
            auto dragged = base;
            dragged.sharpening = 0.45f;
            require(pipe.process(dragged, &buf) == RenderStatus::Ok, "b-ii sub2 drag render failed");
            if (expectGpu) {
                require(pipe.lastBackend() == expectedNativeRenderBackend(),
                    "b-ii sub2 drag must stay on native GPU backend");
            }

            require(pipe.rawDecodeCount() == raw0, "b-ii sub2 delta(rawDecodeCount) != 0");
            require(pipe.demosaicCount() == dem0, "b-ii sub2 delta(demosaicCount) != 0");
            require(pipe.basicToneFieldBuildCount() == bt0, "b-ii sub2 delta(basicToneFieldBuildCount) != 0");
            require(pipe.dehazeAnalysisBuilds() == deh0, "b-ii sub2 delta(dehazeAnalysisBuilds) != 0");
            require(pipe.clarityFieldBuilds() == cla0, "b-ii sub2 delta(clarityFieldBuilds) != 0");
            require(pipe.waveletCacheDiagnostics().filterRuns == wav0, "b-ii sub2 delta(wavelet filterRuns) != 0");
        }
    };

    runPostAtmosphere(GpuMode::Off);
    runPostAtmosphere(GpuMode::Auto);
}

void testRequirementD_ZeroClippingAllocation() {
    constexpr uint32_t W = 64;
    constexpr uint32_t H = 48;
    const std::vector<uint8_t> rgba = makeSyntheticRgba8(W, H);
    const PixelBufferView view{
        rgba.data(),
        rgba.size(),
        W,
        H,
        W * 4u,
        PixelBufferFormat::RGBA8,
    };

    ImageStats cpuWithClip;
    ImageStats cpuNoClip;
    require(computeImageStatsCPU(view, cpuWithClip, true), "computeImageStatsCPU(true) failed");
    require(computeImageStatsCPU(view, cpuNoClip, false), "computeImageStatsCPU(false) failed");

    require(cpuWithClip.clipping.size() == static_cast<size_t>(W) * H * 4u,
        "CPU includeClipping=true must populate clipping mask");
    require(cpuNoClip.clipping.empty() && cpuNoClip.clipping.capacity() == 0u,
        "CPU includeClipping=false must allocate zero clipping buffer");
    require(cpuNoClip.histogram == cpuWithClip.histogram &&
        cpuNoClip.shadows == cpuWithClip.shadows &&
        cpuNoClip.highlights == cpuWithClip.highlights,
        "CPU stats must match regardless of includeClipping");

    const sony2fuji_buffer ffiBuf{
        const_cast<uint8_t*>(rgba.data()),
        rgba.size(),
        W,
        H,
        W * 4u,
        SONY2FUJI_PIXEL_RGBA8,
    };
    std::array<uint32_t, 768> ffiHistNoClip{};
    std::array<uint32_t, 768> ffiHistWithClip{};
    uint32_t ffiShadowsNo = 0, ffiHighlightsNo = 0;
    uint32_t ffiShadowsYes = 0, ffiHighlightsYes = 0;
    sony2fuji_buffer ffiMask{};
    require(sony2fuji_analyze_image(&ffiBuf, SONY2FUJI_GPU_OFF, ffiHistNoClip.data(),
            &ffiShadowsNo, &ffiHighlightsNo, nullptr) == SONY2FUJI_STATUS_OK,
        "sony2fuji_analyze_image without clipping_mask failed");
    require(sony2fuji_analyze_image(&ffiBuf, SONY2FUJI_GPU_OFF, ffiHistWithClip.data(),
            &ffiShadowsYes, &ffiHighlightsYes, &ffiMask) == SONY2FUJI_STATUS_OK,
        "sony2fuji_analyze_image with clipping_mask failed");
    require(ffiMask.data != nullptr && ffiMask.size_bytes == static_cast<size_t>(W) * H * 4u,
        "sony2fuji_analyze_image with clipping_mask must allocate mask");
    sony2fuji_release_buffer(&ffiMask);
    require(ffiHistNoClip == ffiHistWithClip && ffiShadowsNo == ffiShadowsYes && ffiHighlightsNo == ffiHighlightsYes,
        "FFI stats must match with and without clipping_mask");
    require(ffiHistNoClip == cpuWithClip.histogram && ffiShadowsNo == cpuWithClip.shadows &&
        ffiHighlightsNo == cpuWithClip.highlights,
        "FFI stats must match CPU ImageStats");

#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only computeImageStatsMetal has no D3D11/GLES path
    if (rawlabtest::nativeGpuAvailable()) {
        ImageStats metalWithClip;
        ImageStats metalNoClip;
        require(computeImageStatsMetal(view, metalWithClip, true), "computeImageStatsMetal(true) failed");
        require(computeImageStatsMetal(view, metalNoClip, false), "computeImageStatsMetal(false) failed");
        require(metalWithClip.clipping.size() == static_cast<size_t>(W) * H * 4u,
            "Metal includeClipping=true must populate clipping mask");
        require(metalNoClip.clipping.empty() && metalNoClip.clipping.capacity() == 0u,
            "Metal includeClipping=false must allocate zero clipping buffer");
        require(metalNoClip.histogram == cpuWithClip.histogram &&
            metalNoClip.shadows == cpuWithClip.shadows &&
            metalNoClip.highlights == cpuWithClip.highlights,
            "Metal stats without clipping must match CPU reference");
        require(metalWithClip.histogram == cpuWithClip.histogram &&
            metalWithClip.shadows == cpuWithClip.shadows &&
            metalWithClip.highlights == cpuWithClip.highlights,
            "Metal stats with clipping must match CPU reference");
    }
#endif
}

void testRequirementE_WorstCaseStackedInteractiveResponsiveness(
    const std::string& bayerDng,
    const std::string& lutPath
) {
    auto runStacked = [&](GpuMode mode) {
        Pipeline pipe;
        pipe.setGpuConfig(mode);
        require(pipe.setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "e setPV");
        if (waveletDenoiseAvailable()) {
            require(pipe.setWaveletDenoise(true, 0.0f, 46.0f, 50.0f) == RenderStatus::Ok, "e setWavelet");
        }
        require(pipe.setAtmosphere(AtmosphereOptions{0.25f, 0.35f, 0.20f}) == RenderStatus::Ok, "e setAtmosphere");
        GeometryOptions geom{};
        geom.straighten_degrees = 2.0f;
        require(pipe.setGeometry(geom) == RenderStatus::Ok, "e setGeometry");
        pipe.setInteractivePreview(false);
        pipe.setViewportPreview(true);

        auto params = makeRawPreviewParams(bayerDng, 0.0f, 1.0f, lutPath, 0.75f, -0.35f, 0.25f);
        params.longEdge = 48u;
        params.contrast = 1.2f;
        params.saturation = 0.85f;
        LocalMaskLayer maskLayer;
        maskLayer.id = "perf-gate-mask";
        MaskComponent comp;
        comp.id = "lin-1";
        comp.kind = MaskComponentKind::LinearGradient;
        comp.linear = {{0.15f, 0.15f}, {0.85f, 0.85f}, 60.0f};
        maskLayer.components = {comp};
        maskLayer.adjustments.exposureEv = 0.35f;
        params.localMasks.layers = {maskLayer};

        OwnedPixelBuffer buf;
        require(pipe.process(params, &buf) == RenderStatus::Ok, "e initial stacked render failed");

        const uint64_t raw0 = pipe.rawDecodeCount();
        const uint64_t dem0 = pipe.demosaicCount();
        const auto wav0 = pipe.waveletCacheDiagnostics();
        require(raw0 == 1u, "e initial stacked render must decode once");

        pipe.setInteractivePreview(true);
        for (const float ev : {0.35f, -0.45f}) {
            auto p = params;
            p.exposureEV = ev;
            require(pipe.process(p, &buf) == RenderStatus::Ok, "e interactive exposure drag failed");
            require(pipe.rawDecodeCount() == raw0, "e stacked interactive exposure must not re-decode RAW");
            require(pipe.demosaicCount() == dem0, "e stacked interactive exposure must not re-demosaic");
            require(pipe.waveletCacheDiagnostics().filterRuns == wav0.filterRuns,
                "e stacked interactive exposure must not re-run wavelet");
        }

        const std::array<std::pair<float, float>, 2> wbSteps = {{{4100.0f, 24.0f}, {7400.0f, -12.0f}}};
        for (const auto& [temp, tint] : wbSteps) {
            auto p = params;
            p.wbMode = RenderWhiteBalanceMode::Temperature;
            p.temperature = temp;
            p.tint = tint;
            require(pipe.process(p, &buf) == RenderStatus::Ok, "e interactive WB drag failed");
            require(pipe.rawDecodeCount() == raw0, "e stacked interactive WB must not re-decode RAW");
            require(pipe.demosaicCount() == dem0, "e stacked interactive WB must not re-demosaic");
            require(pipe.waveletCacheDiagnostics().filterRuns == wav0.filterRuns,
                "e stacked interactive WB must not re-run wavelet");
        }
        if (waveletDenoiseAvailable()) {
            require(pipe.waveletCacheDiagnostics().outputHits >= wav0.outputHits + 4u,
                "e stacked interactive exposure+WB must reuse wavelet output cache");
        }

        // Release at custom WB (fit-to-window Option B), then immediately chain interactive exposure + WB.
        pipe.setInteractivePreview(false);
        auto customSettled = params;
        customSettled.wbMode = RenderWhiteBalanceMode::Temperature;
        customSettled.temperature = 4100.0f;
        customSettled.tint = 24.0f;
        require(pipe.process(customSettled, &buf) == RenderStatus::Ok, "e custom WB release failed");
        const uint64_t rawAfterCustom = pipe.rawDecodeCount();
        const uint64_t demAfterCustom = pipe.demosaicCount();
        const auto wavAfterCustom = pipe.waveletCacheDiagnostics();
        require(rawAfterCustom == raw0 + 1u, "e custom WB release must decode exactly once");

        pipe.setInteractivePreview(true);
        auto chainExp = customSettled;
        chainExp.exposureEV = 0.25f;
        require(pipe.process(chainExp, &buf) == RenderStatus::Ok, "e post-WB interactive exposure failed");
        auto chainWb = customSettled;
        chainWb.temperature = 5200.0f;
        chainWb.tint = 8.0f;
        require(pipe.process(chainWb, &buf) == RenderStatus::Ok, "e post-WB interactive WB failed");
        require(pipe.rawDecodeCount() == rawAfterCustom, "e post-WB interactive drag must not re-decode RAW");
        require(pipe.demosaicCount() == demAfterCustom, "e post-WB interactive drag must not re-demosaic");
        require(pipe.waveletCacheDiagnostics().filterRuns == wavAfterCustom.filterRuns,
            "e post-WB interactive drag must not re-run wavelet");

        // RenderIntent::Final after Option B preview must upgrade to full exact decode and match cold Final.
        pipe.setInteractivePreview(false);
        pipe.setViewportPreview(false);
        auto finalParams = customSettled;
        finalParams.intent = RenderIntent::Final;
        finalParams.longEdge = 64u;
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalParams, &sessionFinal) == RenderStatus::Ok, "e session Final failed");
        require(pipe.rawDecodeCount() == rawAfterCustom + 1u,
            "e RenderIntent::Final after Option B must upgrade to full exact decode");

        Pipeline coldPipe;
        coldPipe.setGpuConfig(mode);
        require(coldPipe.setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "e cold setPV");
        if (waveletDenoiseAvailable()) {
            require(coldPipe.setWaveletDenoise(true, 0.0f, 46.0f, 50.0f) == RenderStatus::Ok, "e cold setWavelet");
        }
        require(coldPipe.setAtmosphere(AtmosphereOptions{0.25f, 0.35f, 0.20f}) == RenderStatus::Ok, "e cold setAtmo");
        require(coldPipe.setGeometry(geom) == RenderStatus::Ok, "e cold setGeometry");
        require(coldPipe.process(finalParams, &coldFinal) == RenderStatus::Ok, "e cold Final failed");
        require(sessionFinal.width == coldFinal.width && sessionFinal.height == coldFinal.height &&
                sessionFinal.sizeBytes == coldFinal.sizeBytes && sessionFinal.data && coldFinal.data,
            "e session Final dimensions must match cold Final");
        const auto* aBytes = static_cast<const uint8_t*>(sessionFinal.data);
        const auto* bBytes = static_cast<const uint8_t*>(coldFinal.data);
        uint8_t maxDiff = 0;
        for (size_t i = 0; i < sessionFinal.sizeBytes; ++i) {
            const uint8_t d = static_cast<uint8_t>(std::abs(
                static_cast<int>(aBytes[i]) - static_cast<int>(bBytes[i])));
            if (d > maxDiff) maxDiff = d;
        }
        require(maxDiff <= 1u, "e session Final after Option B must match cold Final (maxDiff=" + std::to_string(maxDiff) + ")");
    };

    runStacked(GpuMode::Off);
    runStacked(GpuMode::Auto);
}

void warmupGpuPipelines(const std::string& lutPath) {
    if (!rawlabtest::nativeGpuAvailable()) {
        return;
    }
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
    const std::vector<uint8_t> rgba = makeSyntheticRgba8(16, 16);
    Pipeline pipe;
    pipe.setGpuConfig(GpuMode::Auto);
    if (pipe.setProcessingVersion(ProcessingVersion::BasicV3) != RenderStatus::Ok) {
        return;
    }
    RenderParams params;
    params.inputType = RenderInputType::DisplayBuffer;
    params.inputPixels = rgba.data();
    params.inputWidth = 16;
    params.inputHeight = 16;
    params.inputPixelFormat = PixelBufferFormat::RGBA8;
    params.inputColorSpace = ColorSpace::sRGB;
    params.lutPath = lutPath;
    params.lutStrength = 0.5f;
    params.highlights = -0.2f;
    params.shadows = 0.2f;
    params.intent = RenderIntent::Preview;
    params.sizeMode = RenderSizeMode::Native;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGBA8;
    OwnedPixelBuffer buf;
    (void)pipe.process(params, &buf);
#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only computeImageStatsMetal has no D3D11/GLES path
    const PixelBufferView view{
        rgba.data(),
        rgba.size(),
        16,
        16,
        16 * 4u,
        PixelBufferFormat::RGBA8,
    };
    ImageStats stats;
    (void)computeImageStatsMetal(view, stats, true);
#endif
#else
    (void)lutPath;
#endif
}

}

int main() {
    try {
        const std::string fixtureDir = TEST_FIXTURE_DIR;
        const std::string bayerDng = fixtureDir + "/bayer-demosaic.dng";
        const std::string linearDng = fixtureDir + "/linear-uncompressed.dng";
        const std::string lutPath = fixtureDir + "/golden-flog2-look.cube";

        warmupGpuPipelines(lutPath);
        const auto start = std::chrono::steady_clock::now();

        testRequirementA_T0ResidentAndNegativeGuards(bayerDng, linearDng, lutPath);
        testRequirementBI_ExposureLookStrengthDrag(bayerDng, lutPath);
        testRequirementBII_PostAtmosphereDrag(bayerDng, lutPath);
        testRequirementD_ZeroClippingAllocation();
        testRequirementE_WorstCaseStackedInteractiveResponsiveness(bayerDng, lutPath);

        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        std::cout << "PASS: R-PERF-1 invariants verified in " << elapsedMs << " ms\n";
        require(elapsedMs < 2000,
            "perf_invariants runtime exceeded 2000ms budget (elapsed=" + std::to_string(elapsedMs) + " ms)");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
