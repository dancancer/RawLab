#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "gles_spirv_vm.h"

#include "backends/gpu/common/hdr_gpu.h"
#include "backends/gpu/common/hdr_gpu_bands.h"
#include "domain/hdr/hdr_detail.h"
#include "domain/hdr/hdr_display.h"
#include "base/hdr_half.h"
#include "domain/hdr/hdr_look.h"
#include "pipeline/hdr/hdr_rendering.h"
#include "base/hdr_types.h"
#include "base/processing_cancellation.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace sony2fuji;
using namespace sony2fuji::hdr;

void require(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << '\n';
        std::exit(1);
    }
}

HDRImagePair makePatternPair(int w, int h) {
    HDRImagePair pair;
    pair.hdr.width = w;
    pair.hdr.height = h;
    pair.sdr.width = w;
    pair.sdr.height = h;
    pair.hdr.pixels.resize(static_cast<size_t>(w) * h);
    pair.sdr.pixels.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            const float fy = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
            const float hdrGain = 1.0f + 2.8f * fx * fy;
            const RGB sdrPx(0.05f + 0.75f * fx, 0.08f + 0.65f * fy, 0.12f + 0.55f * (1.0f - fx * fy));
            const size_t idx = static_cast<size_t>(y) * w + x;
            pair.sdr.pixels[idx] = sdrPx;
            pair.hdr.pixels[idx] = RGB(sdrPx.r * hdrGain, sdrPx.g * hdrGain, sdrPx.b * hdrGain);
        }
    }
    pair.nativeWidth = static_cast<uint32_t>(w);
    pair.nativeHeight = static_cast<uint32_t>(h);
    pair.outputNativeWidth = static_cast<uint32_t>(w);
    pair.outputNativeHeight = static_cast<uint32_t>(h);
    pair.sourceHeadroom = 6.5f;
    pair.sourceQuality = HDRQuality::Final;
    pair.renderQuality = HDRQuality::Final;
    return pair;
}

float maxRelDiff(const ImageData& actual, const ImageData& ref) {
    require(actual.width == ref.width && actual.height == ref.height, "dimensions match");
    float maxErr = 0.0f;
    for (size_t i = 0; i < actual.pixels.size(); ++i) {
        const RGB& a = actual.pixels[i];
        const RGB& r = ref.pixels[i];
        for (int c = 0; c < 3; ++c) {
            const float av = (&a.r)[c];
            const float rv = (&r.r)[c];
            require(std::isfinite(av), "GPU output pixel finite");
            const float denom = std::max(1.0f, std::abs(rv));
            maxErr = std::max(maxErr, std::abs(av - rv) / denom);
        }
    }
    return maxErr;
}

void runRenderParityCase(const char* name, const HDRImagePair& src, const HDRRenderOptions& opts, float tol = 3e-6f) {
    const HDRImagePair cpu = renderHDRPair(src, opts, GpuMode::Off);
    const HdrGpuRenderPlan hdrPlan = buildHdrGpuRenderPlan(src.hdr.width, src.hdr.height, opts, true);
    const HdrGpuRenderPlan sdrPlan = buildHdrGpuRenderPlan(src.sdr.width, src.sdr.height, opts, false);

    HDRImagePair gpu;
    HdrGpuOutcome outcome;
    const bool ok = detail::glesHdrRenderPair(src, nullptr, opts, hdrPlan, sdrPlan, gpu, outcome);
    require(ok && outcome.executed && outcome.backend == HdrGpuBackend::Gles,
        std::string(name) + ": GLES execution failed: " + outcome.message);

    const float hdrErr = maxRelDiff(gpu.hdr, cpu.hdr);
    const float sdrErr = maxRelDiff(gpu.sdr, cpu.sdr);
    const float headErr = std::abs(gpu.editedHeadroom - cpu.editedHeadroom) / std::max(1.0f, cpu.editedHeadroom);
    require(hdrErr <= tol, std::string(name) + " HDR rel err " + std::to_string(hdrErr) + " > " + std::to_string(tol));
    require(sdrErr <= tol, std::string(name) + " SDR rel err " + std::to_string(sdrErr) + " > " + std::to_string(tol));
    require(headErr <= tol, std::string(name) + " headroom err " + std::to_string(headErr));
    require(gpu.nativeWidth == cpu.nativeWidth && gpu.nativeHeight == cpu.nativeHeight,
        std::string(name) + " native dims mismatch");
    require(gpu.outputNativeWidth == cpu.outputNativeWidth && gpu.outputNativeHeight == cpu.outputNativeHeight,
        std::string(name) + " outputNative dims mismatch");
    require(gpu.isProxy == cpu.isProxy &&
        std::abs(gpu.editedSdrHeadroom - cpu.editedSdrHeadroom) <= tol * std::max(1.0f, cpu.editedSdrHeadroom),
        std::string(name) + " metadata mismatch");
    std::cout << "  PASS " << name << " (hdrRel=" << hdrErr << ", sdrRel=" << sdrErr << ", headRel=" << headErr << ")\n";
}

void testAllStagesParity() {
    const HDRImagePair src = makePatternPair(72, 56);

    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingVersion;
        o.exposureEV = 0.6f;
        o.temperature = 6100.0f;
        o.tint = -12.0f;
        runRenderParityCase("gles_wb_exposure", src, o, 1e-6f);
    }

    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingVersion;
        o.contrast = 25.0f;
        o.highlights = -40.0f;
        o.shadows = 35.0f;
        o.saturation = 15.0f;
        runRenderParityCase("gles_v1_tone_sat", src, o, 2e-6f);
    }

    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingFreeCurveXVersion;
        o.exposureEV = 0.25f;
        o.tone.blackPoint = -25.0f;
        o.tone.whitePoint = 30.0f;
        o.tone.curveStrength = 25.0f;
        o.tone.parametric.shadows = 15.0f;
        o.tone.parametric.darks = -10.0f;
        o.tone.parametric.lights = 12.0f;
        o.tone.parametric.highlights = -18.0f;
        o.tone.curve.mode = ToneCurveMode::Custom;
        o.tone.curve.count = 4;
        o.tone.curve.points[0] = {0.0, 0.0};
        o.tone.curve.points[1] = {0.25, 0.20};
        o.tone.curve.points[2] = {0.72, 0.78};
        o.tone.curve.points[3] = {1.0, 1.0};
        o.tone.channels[0].mode = ToneCurveMode::Custom;
        o.tone.channels[0].count = 3;
        o.tone.channels[0].points[0] = {0.0, 0.0};
        o.tone.channels[0].points[1] = {0.5, 0.54};
        o.tone.channels[0].points[2] = {1.0, 1.0};
        runRenderParityCase("gles_v10_tone_curves", src, o, 3e-6f);
    }

    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingV2GradingCurveVersion;
        o.color.vibrance = 35.0f;
        o.color.hsl.hue = {6.0f, -8.0f, 4.0f, 10.0f, -12.0f, 5.0f, 0.0f, -6.0f};
        o.color.hsl.saturation = {12.0f, 8.0f, -10.0f, 15.0f, 10.0f, -5.0f, 8.0f, 6.0f};
        o.color.hsl.lightness = {5.0f, -4.0f, 6.0f, -8.0f, 4.0f, 10.0f, -6.0f, 3.0f};
        o.color.grading.wheels[0] = {210.0f, 25.0f, -8.0f};
        o.color.grading.wheels[1] = {45.0f, 18.0f, 5.0f};
        o.color.grading.wheels[2] = {35.0f, 22.0f, 10.0f};
        o.color.grading.global = {180.0f, 10.0f, 3.0f};
        o.color.grading.blending = 60.0f;
        o.color.grading.balance = -15.0f;
        runRenderParityCase("gles_v9_color_hsl_grading", src, o, 2e-6f);
    }

    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingFreeCurveXVersion;
        o.rendition.peakLimitEV = 1.5f;
        o.rendition.sdrExposureEV = -0.35f;
        o.rendition.sdrContrast = 18.0f;
        o.rendition.sdrSaturation = -12.0f;
        o.effects.vignetteAmount = -35.0f;
        o.effects.vignetteMidpoint = 45.0f;
        o.effects.vignetteRoundness = 20.0f;
        o.effects.vignetteFeather = 60.0f;
        o.effects.vignetteHighlights = 40.0f;
        o.effects.grainAmount = 30.0f;
        o.effects.grainSize = 24.0f;
        o.effects.grainRoughness = 45.0f;
        o.detail.sharpening = 1.1f;
        o.detail.clarity = 0.45f;
        o.detail.dehaze = 0.35f;
        o.detail.denoise = 0.6f;
        o.outputSharpening = OutputSharpening::Standard;
        o.geometry.quarter_turns = 1;
        o.geometry.flip_horizontal = true;
        o.geometry.crop_x = 0.1f;
        o.geometry.crop_y = 0.05f;
        o.geometry.crop_width = 0.8f;
        o.geometry.crop_height = 0.85f;
        o.geometry.straighten_degrees = 3.5f;
        o.geometry.perspective_horizontal = 0.08f;
        o.longEdge = 48;
#if defined(SONY2FUJI_HDR_LOOK_FIXTURE)
        o.look = HDRLook::load(SONY2FUJI_HDR_LOOK_FIXTURE);
        o.lookStrength = 0.85f;
#endif
        runRenderParityCase("gles_full_pipeline_geom_resize", src, o, 3e-6f);
    }
}

void testDetailOutputSharpenAnalyzeAndDisplay() {
    const HDRImagePair src = makePatternPair(72, 56);
    const int wInt = src.hdr.width;
    const int hInt = src.hdr.height;

    // 1. Direct detail pass
    HDRDetailOptions detailOpts;
    detailOpts.sharpening = 1.1f;
    detailOpts.clarity = 0.45f;
    detailOpts.dehaze = 0.35f;
    detailOpts.denoise = 0.6f;
    const HDRDetailPlan plan = planHDRDetail(wInt, hInt, detailOpts, 4.0,
        [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * wInt + x]; });
    ImageData cpuDetail(wInt, hInt);
    ImageData gpuDetail(wInt, hInt);
    renderHDRDetail(plan, src.hdr.pixels.data(), cpuDetail.pixels.data(), GpuMode::Off);
    HdrGpuOutcome detailOutcome;
    require(detail::glesHdrRenderDetail(plan, src.hdr.pixels.data(), gpuDetail.pixels.data(), detailOutcome) &&
        detailOutcome.executed, "GLES detail direct executed: " + detailOutcome.message);
    const float detailErr = maxRelDiff(gpuDetail, cpuDetail);
    require(detailErr <= 1e-6f, "GLES detail parity <= 1e-6f, got " + std::to_string(detailErr));

    // 2. Direct output sharpening
    ImageData cpuOutSharp(wInt, hInt);
    ImageData gpuOutSharp(wInt, hInt);
    renderHDROutputSharpening(OutputSharpening::High, wInt, hInt, 4.0,
        src.hdr.pixels.data(), cpuOutSharp.pixels.data(), GpuMode::Off);
    HdrGpuOutcome sharpOutcome;
    require(detail::glesHdrRenderOutputSharpening(OutputSharpening::High, wInt, hInt, 4.0,
        src.hdr.pixels.data(), gpuOutSharp.pixels.data(), sharpOutcome) && sharpOutcome.executed,
        "GLES output sharpen executed: " + sharpOutcome.message);
    const float sharpErr = maxRelDiff(gpuOutSharp, cpuOutSharp);
    require(sharpErr <= 1e-6f, "GLES output sharpen parity <= 1e-6f, got " + std::to_string(sharpErr));

    // 3. Analyze luminance
    LuminanceStatistics cpuStats{};
    LuminanceStatistics gpuStats{};
    require(analyzeLuminance(
        reinterpret_cast<const float*>(src.hdr.pixels.data()),
        static_cast<uint32_t>(wInt), static_cast<uint32_t>(hInt),
        static_cast<size_t>(wInt) * 3u, cpuStats, GpuMode::Off), "CPU analyze ok");
    HdrGpuOutcome statsOutcome;
    require(detail::glesHdrAnalyzeLuminance(
        reinterpret_cast<const float*>(src.hdr.pixels.data()),
        static_cast<uint32_t>(wInt), static_cast<uint32_t>(hInt),
        gpuStats, statsOutcome) && statsOutcome.executed, "GLES analyze luminance executed");
    require(gpuStats.aboveWhite == cpuStats.aboveWhite, "aboveWhite matches CPU");
    require(std::abs(gpuStats.peak - cpuStats.peak) <= 1e-6f * std::max(1.0f, cpuStats.peak), "peak matches CPU");
    for (size_t i = 0; i < kLuminanceBins; ++i) {
        require(gpuStats.bins[i] == cpuStats.bins[i], "bin " + std::to_string(i) + " matches CPU");
    }

    // 4. Display mapping: RGBA16F HDR, RGBA16F ClampSdr, BGRA8 sRGB, FalseColor, unaligned stride, NonFinite, Unrepresentable
    const uint32_t w = static_cast<uint32_t>(wInt);
    const uint32_t h = static_cast<uint32_t>(hInt);
    for (uint32_t flags : {
            uint32_t(kDisplayP3 | kDisplayClampSdr),
            uint32_t(kDisplaySdr | kDisplayP3 | kDisplayClampSdr),
            uint32_t(kDisplayFalseColor | kDisplayP3),
            uint32_t(kDisplaySdr | kDisplayClampSdr | kDisplayBgra8Srgb)}) {
        const bool isBgra = (flags & kDisplayBgra8Srgb) != 0u;
        const size_t stride = static_cast<size_t>(w) * (isBgra ? 4u : 8u) + 8u;
        std::vector<uint8_t> cpuBuf(stride * h, 0u);
        std::vector<uint8_t> gpuBuf(stride * h, 0u);
        DisplayPlanes cp{
            reinterpret_cast<const float*>(src.hdr.pixels.data()), size_t(w) * 3u,
            (flags & kDisplayFalseColor) ? nullptr : reinterpret_cast<const float*>(src.sdr.pixels.data()),
            size_t(w) * 3u, cpuBuf.data(), stride, w, h
        };
        require(mapDisplay(cp, 2.0f, src.sourceHeadroom, flags, GpuMode::Off) == DisplayResult::Ok, "CPU display map ok");

        DisplayResult gpuRes = DisplayResult::NonFinite;
        HdrGpuOutcome dispOutcome;
        require(detail::glesHdrMapDisplay(src.hdr.pixels.data(), src.sdr.pixels.data(), w, h,
            gpuBuf.data(), stride, 2.0f, src.sourceHeadroom, flags, gpuRes, dispOutcome) &&
            dispOutcome.executed && gpuRes == DisplayResult::Ok,
            "GLES display map executed for flags=" + std::to_string(flags));

        if (isBgra) {
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t x = 0; x < w * 4u; ++x) {
                    const size_t off = static_cast<size_t>(y) * stride + x;
                    require(std::abs(int(gpuBuf[off]) - int(cpuBuf[off])) <= 1, "BGRA8 byte parity <= 1");
                }
            }
        } else {
            for (uint32_t y = 0; y < h; ++y) {
                const auto* cr = reinterpret_cast<const uint16_t*>(cpuBuf.data() + static_cast<size_t>(y) * stride);
                const auto* gr = reinterpret_cast<const uint16_t*>(gpuBuf.data() + static_cast<size_t>(y) * stride);
                for (uint32_t x = 0; x < w * 4u; ++x) {
                    require(std::abs(int(gr[x]) - int(cr[x])) <= 2, "RGBA16F ULP parity <= 2");
                }
            }
        }
    }

    // Unaligned stride rejected cleanly with supported=false
    {
        std::vector<uint8_t> oddBuf(static_cast<size_t>(w * 8u + 2u) * h, 0u);
        DisplayResult oddRes = DisplayResult::Ok;
        HdrGpuOutcome oddOutcome;
        const bool ok = detail::glesHdrMapDisplay(src.hdr.pixels.data(), src.sdr.pixels.data(), w, h,
            oddBuf.data(), w * 8u + 2u, 4.0f, 4.0f, 0u, oddRes, oddOutcome);
        require(!ok && !oddOutcome.supported, "unaligned stride rejected cleanly");
    }

    // NonFinite & Unrepresentable checks
    {
        HDRImagePair bad = makePatternPair(8, 8);
        bad.hdr.pixels[5].r = std::numeric_limits<float>::quiet_NaN();
        std::vector<uint8_t> dst(8u * 8u * 8u);
        DisplayResult res = DisplayResult::Ok;
        HdrGpuOutcome out;
        require(detail::glesHdrMapDisplay(bad.hdr.pixels.data(), bad.sdr.pixels.data(), 8, 8,
            dst.data(), 64, 4.0f, 4.0f, 0u, res, out) && res == DisplayResult::NonFinite,
            "GLES display returns NonFinite");

        bad.hdr.pixels[5].r = 70000.0f;
        require(detail::glesHdrMapDisplay(bad.hdr.pixels.data(), bad.sdr.pixels.data(), 8, 8,
            dst.data(), 64, 4.0f, 4.0f, 0u, res, out) && res == DisplayResult::Unrepresentable,
            "GLES display returns Unrepresentable");

        HDRImagePair mixedA = makePatternPair(8, 8);
        mixedA.hdr.pixels[3].r = 70000.0f;
        mixedA.hdr.pixels[50].r = std::numeric_limits<float>::quiet_NaN();
        require(detail::glesHdrMapDisplay(mixedA.hdr.pixels.data(), mixedA.sdr.pixels.data(), 8, 8,
            dst.data(), 64, 4.0f, 4.0f, 0u, res, out) && res == DisplayResult::Unrepresentable,
            "GLES display preserves earlier Unrepresentable over later NonFinite");

        HDRImagePair mixedB = makePatternPair(8, 8);
        mixedB.hdr.pixels[3].r = std::numeric_limits<float>::quiet_NaN();
        mixedB.hdr.pixels[50].r = 70000.0f;
        require(detail::glesHdrMapDisplay(mixedB.hdr.pixels.data(), mixedB.sdr.pixels.data(), 8, 8,
            dst.data(), 64, 4.0f, 4.0f, 0u, res, out) && res == DisplayResult::NonFinite,
            "GLES display preserves earlier NonFinite over later Unrepresentable");
    }

    // Banded streaming under tight SSBO limit (12288 B < 48384 B full plane) + single-row overflow rejection (512 B < 864 B)
    {
        rawlabtest::glesVmConfig().maxSsboBytes = 12288;
        const uint64_t beforeBands = detail::glesHdrBandedDispatchCount();

        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingEffectsVersion;
        o.exposureEV = 0.2f;
        o.geometry.straighten_degrees = 4.5f;
        o.longEdge = 48u;
        o.detail.sharpening = 25.0f;
        o.detail.clarity = 15.0f;
        o.detail.dehaze = 10.0f;
        o.effects.vignetteAmount = -20.0f;
        o.effects.grainAmount = 15.0f;
        o.outputSharpening = OutputSharpening::Standard;
        const HDRImagePair cpuPair = renderHDRPair(src, o, GpuMode::Off);
        const HdrGpuRenderPlan hdrPlan = buildHdrGpuRenderPlan(src.hdr.width, src.hdr.height, o, true);
        const HdrGpuRenderPlan sdrPlan = buildHdrGpuRenderPlan(src.sdr.width, src.sdr.height, o, false);
        HDRImagePair bandedPair;
        HdrGpuOutcome pairOut;
        const bool pairOk = detail::glesHdrRenderPair(src, nullptr, o, hdrPlan, sdrPlan, bandedPair, pairOut);
        require(pairOk && pairOut.executed, "Tight SSBO limit succeeds via GLES HDR banded streaming");
        const float pairErr = maxRelDiff(bandedPair.hdr, cpuPair.hdr);
        require(pairErr <= 2e-4f, "GLES banded pair parity error=" + std::to_string(pairErr));

        ImageData bandedDetail(wInt, hInt);
        HdrGpuOutcome detOut;
        require(detail::glesHdrRenderDetail(plan, src.hdr.pixels.data(), bandedDetail.pixels.data(), detOut) && detOut.executed,
            "GLES banded detail succeeds");
        const float bandedDetailErr = maxRelDiff(bandedDetail, cpuDetail);
        require(bandedDetailErr <= 2e-4f, "GLES banded detail parity mismatch err=" + std::to_string(bandedDetailErr));

        ImageData bandedSharp(wInt, hInt);
        HdrGpuOutcome shOut;
        require(detail::glesHdrRenderOutputSharpening(OutputSharpening::High, wInt, hInt, 4.0,
            src.hdr.pixels.data(), bandedSharp.pixels.data(), shOut) && shOut.executed, "GLES banded output sharpen succeeds");
        const float bandedSharpErr = maxRelDiff(bandedSharp, cpuOutSharp);
        require(bandedSharpErr <= 2e-4f, "GLES banded output sharpen parity mismatch err=" + std::to_string(bandedSharpErr));

        LuminanceStatistics bandedStats;
        HdrGpuOutcome anOut;
        require(detail::glesHdrAnalyzeLuminance(reinterpret_cast<const float*>(src.hdr.pixels.data()),
            static_cast<uint32_t>(w), static_cast<uint32_t>(h), bandedStats, anOut) && anOut.executed,
            "GLES banded analyze succeeds");
        for (size_t i = 0; i < kLuminanceBins; ++i) {
            require(bandedStats.bins[i] == cpuStats.bins[i], "GLES banded analyze bin mismatch");
        }
        require(bandedStats.aboveWhite == cpuStats.aboveWhite &&
            std::abs(bandedStats.peak - cpuStats.peak) <= 1e-5f, "GLES banded analyze parity");

        std::vector<uint8_t> cpuF16(static_cast<size_t>(w) * h * 8u, 0u);
        DisplayPlanes cpF16{
            reinterpret_cast<const float*>(src.hdr.pixels.data()), size_t(w) * 3u,
            reinterpret_cast<const float*>(src.sdr.pixels.data()), size_t(w) * 3u,
            cpuF16.data(), static_cast<size_t>(w) * 8u, w, h
        };
        require(mapDisplay(cpF16, 4.0f, 4.0f, 0u, GpuMode::Off) == DisplayResult::Ok, "CPU F16 display map ok");

        std::vector<uint8_t> dispBuf(static_cast<size_t>(w) * h * 8u, 0u);
        DisplayResult dRes = DisplayResult::Ok;
        HdrGpuOutcome dOut;
        require(detail::glesHdrMapDisplay(src.hdr.pixels.data(), src.sdr.pixels.data(), w, h,
            dispBuf.data(), w * 8u, 4.0f, 4.0f, 0u, dRes, dOut) && dOut.executed && dRes == DisplayResult::Ok,
            "GLES banded mapDisplay succeeds");
        const auto* cr = reinterpret_cast<const uint16_t*>(cpuF16.data());
        const auto* gr = reinterpret_cast<const uint16_t*>(dispBuf.data());
        for (size_t i = 0; i < static_cast<size_t>(w) * h * 4u; ++i) {
            require(std::abs(int(gr[i]) - int(cr[i])) <= 2, "GLES banded mapDisplay RGBA16F ULP parity <= 2");
        }

        const uint64_t afterBands = detail::glesHdrBandedDispatchCount();
        require(afterBands > beforeBands + 10u, "GLES banded path exercised multiple dispatches");

        // Single-row overflow (< 864 B row) must still cleanly reject as unsupported
        rawlabtest::glesVmConfig().maxSsboBytes = 512;
        HDRImagePair rejected;
        HdrGpuOutcome rejOut;
        const bool rejOk = detail::glesHdrRenderPair(src, nullptr, o, hdrPlan, sdrPlan, rejected, rejOut);
        require(!rejOk && !rejOut.supported, "Single-row SSBO overflow marks pair unsupported cleanly");

        DisplayResult rejRes = DisplayResult::Ok;
        HdrGpuOutcome rejDispOut;
        const bool rejDispOk = detail::glesHdrMapDisplay(src.hdr.pixels.data(), src.sdr.pixels.data(), w, h,
            dispBuf.data(), w * 8u, 4.0f, 4.0f, 0u, rejRes, rejDispOut);
        require(!rejDispOk && !rejDispOut.supported, "Single-row SSBO overflow marks display unsupported cleanly");
        rawlabtest::glesVmConfig().maxSsboBytes = 0;
    }

    std::cout << "  PASS gles_detail (err=" << detailErr << "), gles_output_sharpen (err=" << sharpErr
              << "), gles_analyze, gles_display, ssbo_limit\n";
}

// 取消只能以 ProcessingCancelled 向上抛出、由调用方丢弃结果，不能记成 GPU 失败。
// 回调从第 2 次轮询起返回取消，即首个条带完成之后的执行中途。
struct CancelOnPoll {
    int cancelAt = 2;
    std::atomic<int> polls{0};
    static int32_t poll(void* opaque) {
        auto* self = static_cast<CancelOnPoll*>(opaque);
        return self->polls.fetch_add(1, std::memory_order_relaxed) + 1 >= self->cancelAt ? 1 : 0;
    }
};

std::string describeGpuReturn(bool ok, const HdrGpuOutcome& outcome) {
    return "returned ok=" + std::to_string(ok) + " executed=" + std::to_string(outcome.executed) +
        " supported=" + std::to_string(outcome.supported) + " message=\"" + outcome.message + "\"";
}

void expectCancelled(std::vector<std::string>& failures, const std::string& label,
                     const std::function<std::string()>& run) {
    CancelOnPoll probe;
    std::string observed;
    try {
        const ProcessingCancellationScope scope(ProcessingCancellation{&CancelOnPoll::poll, &probe});
        observed = run();
    } catch (const ProcessingCancelled&) {
        std::cout << "  " << label << ": ProcessingCancelled at poll " << probe.polls.load() << '\n';
        return;
    } catch (const std::exception& e) {
        observed = std::string("threw non-cancellation exception: ") + e.what();
    }
    failures.push_back(label + ": expected ProcessingCancelled, " + observed +
        " (cancellation polls=" + std::to_string(probe.polls.load()) + ")");
}

// 表面入口只在 Android 上有实现（AHardwareBuffer），SPIR-V 虚拟机覆盖不到，由真机验证。
void testCancellationPropagates() {
    rawlabtest::glesVmConfig().maxSsboBytes = 12288;
    const HDRImagePair src = makePatternPair(72, 56);
    const int wInt = src.hdr.width;
    const int hInt = src.hdr.height;
    const uint32_t w = static_cast<uint32_t>(wInt);
    const uint32_t h = static_cast<uint32_t>(hInt);
    std::vector<std::string> failures;

    HDRRenderOptions o;
    o.processingVersion = kHdrProcessingEffectsVersion;
    o.exposureEV = 0.2f;
    o.detail.sharpening = 25.0f;
    o.detail.clarity = 15.0f;
    const HdrGpuRenderPlan hdrPlan = buildHdrGpuRenderPlan(src.hdr.width, src.hdr.height, o, true);
    const HdrGpuRenderPlan sdrPlan = buildHdrGpuRenderPlan(src.sdr.width, src.sdr.height, o, false);
    expectCancelled(failures, "gles_render_pair", [&] {
        HDRImagePair out;
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrRenderPair(src, nullptr, o, hdrPlan, sdrPlan, out, outcome);
        return describeGpuReturn(ok, outcome);
    });

    HDRDetailOptions detailOpts;
    detailOpts.sharpening = 1.1f;
    detailOpts.clarity = 0.45f;
    const HDRDetailPlan plan = planHDRDetail(wInt, hInt, detailOpts, 4.0,
        [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * wInt + x]; });
    std::vector<RGB> scratch(src.hdr.pixels.size());
    expectCancelled(failures, "gles_render_detail", [&] {
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrRenderDetail(plan, src.hdr.pixels.data(), scratch.data(), outcome);
        return describeGpuReturn(ok, outcome);
    });
    expectCancelled(failures, "gles_output_sharpening", [&] {
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrRenderOutputSharpening(OutputSharpening::High, wInt, hInt, 4.0,
            src.hdr.pixels.data(), scratch.data(), outcome);
        return describeGpuReturn(ok, outcome);
    });
    expectCancelled(failures, "gles_analyze_luminance", [&] {
        LuminanceStatistics stats;
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrAnalyzeLuminance(
            reinterpret_cast<const float*>(src.hdr.pixels.data()), w, h, stats, outcome);
        return describeGpuReturn(ok, outcome);
    });
    std::vector<uint8_t> dst(static_cast<size_t>(w) * h * 8u);
    expectCancelled(failures, "gles_map_display", [&] {
        DisplayResult result = DisplayResult::Ok;
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrMapDisplay(src.hdr.pixels.data(), src.sdr.pixels.data(), w, h,
            dst.data(), w * 8u, 4.0f, 4.0f, 0u, result, outcome);
        return describeGpuReturn(ok, outcome);
    });

    {
        // 取消不是设备故障，之后同一后端必须照常可用。
        LuminanceStatistics stats;
        HdrGpuOutcome outcome;
        const bool ok = detail::glesHdrAnalyzeLuminance(
            reinterpret_cast<const float*>(src.hdr.pixels.data()), w, h, stats, outcome);
        require(ok && outcome.executed, "GLES HDR stays usable after cancellation: " + describeGpuReturn(ok, outcome));
    }
    rawlabtest::glesVmConfig().maxSsboBytes = 0;

    for (const auto& f : failures) std::cerr << "  FAIL " << f << '\n';
    require(failures.empty(), std::to_string(failures.size()) + " GLES HDR entries did not propagate cancellation");
    std::cout << "  PASS gles cancellation propagates through every entry\n";
}

struct ScopedGlesEnvVar {
    const char* name;
    std::string previous;
    bool hadPrevious = false;
    ScopedGlesEnvVar(const char* n, const char* value) : name(n) {
        if (const char* cur = std::getenv(name)) {
            hadPrevious = true;
            previous = cur;
        }
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
    }
    ~ScopedGlesEnvVar() {
#if defined(_WIN32)
        _putenv_s(name, hadPrevious ? previous.c_str() : "");
#else
        if (hadPrevious) setenv(name, previous.c_str(), 1);
        else unsetenv(name);
#endif
    }
};

void testGlesBandDispatchCounts() {
    // 1. Exact 102 MP clarity halo-to-budget ratio on GLES backend:
    //    200 x 150, clarity halo = 2 (2*halo = 4 rows = 9600 B), budget = 10000 B (4 rows):
    //    Old GLES halving collapsed to rows=1 (300 dispatches); unified planner uses rows=4 -> 38 bands = 76 dispatches.
    {
        rawlabtest::glesVmConfig().maxSsboBytes = 0;
        ScopedGlesEnvVar budget("SONY2FUJI_GLES_HDR_BUDGET_BYTES", "10000");
        const HDRImagePair src = makePatternPair(200, 150);
        HDRDetailOptions opts;
        opts.clarity = 0.45f;
        const HDRDetailPlan plan = planHDRDetail(200, 150, opts, 4.0,
            [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * 200 + x]; });
        require(plan.halo == 2, "200x150 clarity halo == 2");
        ImageData cpuOut(200, 150);
        ImageData gpuOut(200, 150);
        renderHDRDetail(plan, src.hdr.pixels.data(), cpuOut.pixels.data(), GpuMode::Off);
        const uint64_t before = detail::glesHdrBandedDispatchCount();
        HdrGpuOutcome outcome;
        require(detail::glesHdrRenderDetail(plan, src.hdr.pixels.data(), gpuOut.pixels.data(), outcome) &&
            outcome.executed, "GLES scaled clarity detail executed: " + outcome.message);
        const uint64_t dispatches = detail::glesHdrBandedDispatchCount() - before;
        require(dispatches == 76u,
            "GLES scaled clarity expected 76 dispatches (38 bands), got " + std::to_string(dispatches));
        const float err = maxRelDiff(gpuOut, cpuOut);
        require(err <= 1e-6f, "GLES scaled clarity parity <= 1e-6f, got " + std::to_string(err));
    }

    // 2. OutputSharpen (halo = 1) on 200 x 150 with budget = 12000 B (5 rows):
    //    Old GLES halved 5 -> 2 (75 dispatches); unified planner uses fitRows = 5 - 2 = 3 -> 50 dispatches.
    {
        rawlabtest::glesVmConfig().maxSsboBytes = 0;
        ScopedGlesEnvVar budget("SONY2FUJI_GLES_HDR_BUDGET_BYTES", "12000");
        const HDRImagePair src = makePatternPair(200, 150);
        ImageData cpuOut(200, 150);
        ImageData gpuOut(200, 150);
        renderHDROutputSharpening(OutputSharpening::High, 200, 150, 4.0,
            src.hdr.pixels.data(), cpuOut.pixels.data(), GpuMode::Off);
        const uint64_t before = detail::glesHdrBandedDispatchCount();
        HdrGpuOutcome outcome;
        require(detail::glesHdrRenderOutputSharpening(OutputSharpening::High, 200, 150, 4.0,
            src.hdr.pixels.data(), gpuOut.pixels.data(), outcome) && outcome.executed,
            "GLES scaled output sharpen executed: " + outcome.message);
        const uint64_t dispatches = detail::glesHdrBandedDispatchCount() - before;
        require(dispatches == 50u,
            "GLES scaled output sharpen expected 50 dispatches (50 bands), got " + std::to_string(dispatches));
        const float err = maxRelDiff(gpuOut, cpuOut);
        require(err <= 1e-6f, "GLES scaled output sharpen parity <= 1e-6f, got " + std::to_string(err));
    }

    // 3. Forced-banding Dehaze-only Detail (halo == 0) GPU-vs-CPU parity:
    //    exercises planHdrHaloBands(..., halo=0) srcPixelOffset on bands after band 0.
    {
        rawlabtest::glesVmConfig().maxSsboBytes = 0;
        ScopedGlesEnvVar budget("SONY2FUJI_GLES_HDR_BUDGET_BYTES", "8192");
        const HDRImagePair src = makePatternPair(96, 80);
        HDRDetailOptions dehazeOnly;
        dehazeOnly.dehaze = 0.45f;
        const HDRDetailPlan plan = planHDRDetail(96, 80, dehazeOnly, 4.0,
            [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * 96 + x]; });
        require(plan.halo == 0, "GLES dehaze-only detail halo == 0");
        ImageData cpuOut(96, 80);
        ImageData gpuOut(96, 80);
        renderHDRDetail(plan, src.hdr.pixels.data(), cpuOut.pixels.data(), GpuMode::Off);
        const uint64_t before = detail::glesHdrBandedDispatchCount();
        HdrGpuOutcome outcome;
        require(detail::glesHdrRenderDetail(plan, src.hdr.pixels.data(), gpuOut.pixels.data(), outcome) &&
            outcome.executed, "GLES banded dehaze-only detail executed: " + outcome.message);
        require(detail::glesHdrBandedDispatchCount() > before + 2u,
            "GLES dehaze-only detail exercised multiple bands");
        const float err = maxRelDiff(gpuOut, cpuOut);
        require(err <= 1e-6f, "GLES banded dehaze-only (halo==0) parity <= 1e-6f, got " + std::to_string(err));
    }

    std::cout << "  PASS gles band dispatch counts (clarity=76, output_sharpen=50, dehaze_only_halo0)\n";
}

} // namespace

int main() {
    std::cout << "Running GLES HDR SPIR-V VM tests...\n";
    testAllStagesParity();
    testDetailOutputSharpenAnalyzeAndDisplay();
    testCancellationPropagates();
    testGlesBandDispatchCounts();
    std::cout << "PASS gpu_gles_hdr\n";
    return 0;
}
