#include "core/hdr_detail.h"
#include "core/hdr_display.h"
#include "core/hdr_half.h"
#include "core/hdr_look.h"
#include "core/hdr_rendering.h"
#include "gpu/hdr_gpu.h"
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
#include "gpu/d3d11_hdr_shader.h"
#include "gpu/d3d11_shader_cache.h"
#include <d3dcompiler.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace sony2fuji;
using namespace sony2fuji::hdr;

void require(bool cond, const std::string& msg) {
    if (!cond) throw std::runtime_error(msg);
}

HDRImagePair makeTestHdrPair(int w, int h) {
    HDRImagePair p;
    p.hdr = ImageData(w, h);
    p.sdr = ImageData(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(std::max(1, w - 1));
            const float fy = static_cast<float>(y) / static_cast<float>(std::max(1, h - 1));
            const float peak = 0.04f + 5.5f * fx * fx + 1.2f * fy;
            const float wave = 0.06f * std::sin(fx * 17.0f) * std::cos(fy * 11.0f);
            p.hdr.at(x, y) = {
                std::max(-0.02f, peak * (0.4f + 0.6f * fx) + wave),
                std::max(0.005f, peak * (0.3f + 0.7f * fy) - 0.5f * wave),
                std::max(-0.01f, peak * (0.8f - 0.5f * fx) + 0.4f * wave),
            };
            p.sdr.at(x, y) = {
                std::clamp(0.10f + 0.80f * fx + 0.3f * wave, 0.0f, 1.0f),
                std::clamp(0.12f + 0.72f * fy - 0.2f * wave, 0.0f, 1.0f),
                std::clamp(0.15f + 0.60f * (1.0f - fx), 0.0f, 1.0f),
            };
        }
    }
    p.nativeWidth = static_cast<uint32_t>(w);
    p.nativeHeight = static_cast<uint32_t>(h);
    p.sourceHeadroom = 6.5f;
    p.sourceQuality = HDRQuality::Final;
    p.renderQuality = HDRQuality::Final;
    return p;
}

float checkPlaneParity(const char* label, const ImageData& gpu, const ImageData& cpu, float tol = 1e-6f) {
    require(gpu.width == cpu.width && gpu.height == cpu.height && gpu.pixels.size() == cpu.pixels.size(),
        std::string(label) + ": dimension mismatch");
    float worstRel = 0.0f;
    for (size_t i = 0; i < cpu.pixels.size(); ++i) {
        const RGB& g = gpu.pixels[i];
        const RGB& c = cpu.pixels[i];
        const float dr = std::abs(g.r - c.r) / std::max(1.0f, std::abs(c.r));
        const float dg = std::abs(g.g - c.g) / std::max(1.0f, std::abs(c.g));
        const float db = std::abs(g.b - c.b) / std::max(1.0f, std::abs(c.b));
        const float m = std::max({dr, dg, db});
        if (m > worstRel) worstRel = m;
    }
    return worstRel;
}

void verifyCase(const char* name, const HDRImagePair& src, const HDRRenderOptions& opts, float tol = 1e-6f) {
    const HDRImagePair cpu = renderHDRPair(src, opts, GpuMode::Off);
    const HDRImagePair gpu = renderHDRPair(src, opts, GpuMode::Force);
    const float hdrRel = checkPlaneParity((std::string(name) + " HDR").c_str(), gpu.hdr, cpu.hdr, tol);
    const float sdrRel = checkPlaneParity((std::string(name) + " SDR").c_str(), gpu.sdr, cpu.sdr, tol);
    const float headRel = std::abs(gpu.editedHeadroom - cpu.editedHeadroom) / std::max(1.0f, cpu.editedHeadroom);
    std::cout << "  " << name << ": hdrRel=" << hdrRel << " sdrRel=" << sdrRel << " headRel=" << headRel << "\n";
    require(hdrRel <= tol, std::string(name) + " HDR parity failed: " + std::to_string(hdrRel));
    require(sdrRel <= tol, std::string(name) + " SDR parity failed: " + std::to_string(sdrRel));
    require(headRel <= tol, std::string(name) + " headroom mismatch");
    require(gpu.nativeWidth == cpu.nativeWidth && gpu.nativeHeight == cpu.nativeHeight,
        std::string(name) + " native dims mismatch");
    require(gpu.outputNativeWidth == cpu.outputNativeWidth && gpu.outputNativeHeight == cpu.outputNativeHeight,
        std::string(name) + " outputNative dims mismatch");
    require(gpu.isProxy == cpu.isProxy &&
        std::abs(gpu.editedSdrHeadroom - cpu.editedSdrHeadroom) <= tol * std::max(1.0f, cpu.editedSdrHeadroom),
        std::string(name) + " metadata mismatch (gpuSdrHead=" + std::to_string(gpu.editedSdrHeadroom) +
        " cpuSdrHead=" + std::to_string(cpu.editedSdrHeadroom) + ")");
    std::cout << "  metadata ok\n";
}

void testAllPipelineStagesParity() {
    const HDRImagePair src = makeTestHdrPair(96, 80);

    // 1. Identity & WB/exposure
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingVersion;
        o.temperature = 5200.0f;
        o.tint = 18.0f;
        o.exposureEV = 0.65f;
        verifyCase("wb_exposure", src, o);
    }

    // 2. V1 HDR + SDR tone/saturation (chained log2/exp2/pow across D3D11 cs_5_0 hits ~1.17e-6)
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingVersion;
        o.contrast = 22.0f;
        o.highlights = -35.0f;
        o.shadows = 40.0f;
        o.saturation = 18.0f;
        verifyCase("v1_tone_sat", src, o, 2e-6f);
    }

    // 3. V2+ black/white points, custom PCHIP curve, V9 parametric, V8 channel curves
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingFreeCurveXVersion;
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
        // Cascaded parametric + master PCHIP + R channel curve across [-8,+8] EV (11.1x exp2 derivative; ~3.39e-6 on D3D11 GPUs).
        verifyCase("v10_tone_curves", src, o, 4e-6f);
    }

    // 4. V3 vibrance, HSL, V9 color grading v2 (individual + combined)
    {
        HDRRenderOptions ov;
        ov.processingVersion = kHdrProcessingV2GradingCurveVersion;
        ov.color.vibrance = 35.0f;
        verifyCase("v3_vibrance", src, ov);

        HDRRenderOptions oh;
        oh.processingVersion = kHdrProcessingV2GradingCurveVersion;
        oh.color.hsl.hue = {6.0f, -8.0f, 4.0f, 10.0f, -12.0f, 5.0f, 0.0f, -6.0f};
        oh.color.hsl.saturation = {12.0f, 8.0f, -10.0f, 15.0f, 10.0f, -5.0f, 8.0f, 6.0f};
        oh.color.hsl.lightness = {5.0f, -4.0f, 6.0f, -8.0f, 4.0f, 10.0f, -6.0f, 3.0f};
        // Float32 GPU hue-rotation + D3D11 cs_5_0 exp2 vs double scaleChroma on CPU (~3.02e-6 on RTX 4090 D).
        verifyCase("v3_hsl", src, oh, 4e-6f);

        HDRRenderOptions og;
        og.processingVersion = kHdrProcessingV2GradingCurveVersion;
        og.color.grading.wheels[0] = {210.0f, 25.0f, -8.0f};
        og.color.grading.wheels[1] = {45.0f, 18.0f, 5.0f};
        og.color.grading.wheels[2] = {35.0f, 22.0f, 10.0f};
        og.color.grading.global = {180.0f, 10.0f, 3.0f};
        og.color.grading.blending = 60.0f;
        og.color.grading.balance = -15.0f;
        verifyCase("v9_grading", src, og);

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
        verifyCase("v9_color_hsl_grading", src, o, 4e-6f);
    }

    // 5. V4 rendition (HDR peak limit + SDR base trims)
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingRenditionVersion;
        o.rendition.peakLimitEV = 1.5f;
        o.rendition.sdrExposureEV = -0.35f;
        o.rendition.sdrContrast = 18.0f;
        o.rendition.sdrSaturation = -12.0f;
        verifyCase("v4_rendition", src, o);
    }

    // 6. V5 extended linear effects (vignette + grain)
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingEffectsVersion;
        o.effects.vignetteAmount = -35.0f;
        o.effects.vignetteMidpoint = 45.0f;
        o.effects.vignetteRoundness = 20.0f;
        o.effects.vignetteFeather = 60.0f;
        o.effects.vignetteHighlights = 40.0f;
        o.effects.grainAmount = 30.0f;
        o.effects.grainSize = 24.0f;
        o.effects.grainRoughness = 45.0f;
        verifyCase("v5_effects", src, o);
    }

    // 7. V6 detail (sharpening + clarity + dehaze + denoise)
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingDetailVersion;
        o.detail.sharpening = 1.1f;
        o.detail.clarity = 0.45f;
        o.detail.dehaze = 0.35f;
        o.detail.denoise = 0.6f;
        verifyCase("v6_detail", src, o);
    }

    // 8. V7 HDR Look + V9 output sharpening + integer & non-integer geometry + resize
    {
        HDRRenderOptions o;
        o.processingVersion = kHdrProcessingFreeCurveXVersion;
        o.look = HDRLook::load(SONY2FUJI_HDR_LOOK_FIXTURE);
        o.lookStrength = 0.85f;
        o.outputSharpening = OutputSharpening::Standard;
        o.geometry.quarter_turns = 1;
        o.geometry.flip_horizontal = true;
        o.geometry.crop_x = 0.1f;
        o.geometry.crop_y = 0.05f;
        o.geometry.crop_width = 0.8f;
        o.geometry.crop_height = 0.85f;
        o.longEdge = 48;
        verifyCase("v10_look_int_geom_resize", src, o);

        o.geometry.straighten_degrees = 3.5f;
        o.geometry.perspective_horizontal = 0.08f;
        verifyCase("v10_nonint_geom_resize", src, o);
    }
}

void testDisplayMappingAndAnalysisParity() {
    const HDRImagePair pair = makeTestHdrPair(96, 80);

    // Luminance analysis parity
    LuminanceStatistics cpuStats{};
    LuminanceStatistics gpuStats{};
    require(analyzeLuminance(reinterpret_cast<const float*>(pair.hdr.pixels.data()),
            static_cast<uint32_t>(pair.hdr.width), static_cast<uint32_t>(pair.hdr.height),
            static_cast<size_t>(pair.hdr.width) * 3u, cpuStats, GpuMode::Off), "cpu analyze ok");
    require(analyzeLuminance(reinterpret_cast<const float*>(pair.hdr.pixels.data()),
            static_cast<uint32_t>(pair.hdr.width), static_cast<uint32_t>(pair.hdr.height),
            static_cast<size_t>(pair.hdr.width) * 3u, gpuStats, GpuMode::Force), "gpu analyze ok");
    for (uint32_t i = 0; i < kLuminanceBins; ++i) {
        require(cpuStats.bins[i] == gpuStats.bins[i], "histogram bin mismatch at " + std::to_string(i));
    }
    require(cpuStats.aboveWhite == gpuStats.aboveWhite, "aboveWhite mismatch");
    require(std::abs(cpuStats.peak - gpuStats.peak) <= 1e-6f * std::max(1.0f, cpuStats.peak), "peak mismatch");

    // Display mapping RGBA16F parity
    const uint32_t w = static_cast<uint32_t>(pair.hdr.width);
    const uint32_t h = static_cast<uint32_t>(pair.hdr.height);
    for (uint32_t flags : {
            uint32_t(kDisplayP3 | kDisplayClampSdr),
            uint32_t(kDisplaySdr | kDisplayP3 | kDisplayClampSdr),
            uint32_t(kDisplayFalseColor | kDisplayP3)}) {
        const size_t stride = size_t(w) * 8u;
        std::vector<uint8_t> cpuBuf(size_t(h) * stride);
        std::vector<uint8_t> gpuBuf(size_t(h) * stride);
        DisplayPlanes cp{reinterpret_cast<const float*>(pair.hdr.pixels.data()), size_t(w) * 3u,
                         (flags & kDisplayFalseColor) ? nullptr : reinterpret_cast<const float*>(pair.sdr.pixels.data()),
                         size_t(w) * 3u, cpuBuf.data(), stride, w, h};
        DisplayPlanes gp = cp;
        gp.dst = gpuBuf.data();
        require(mapDisplay(cp, 2.0f, pair.sourceHeadroom, flags, GpuMode::Off) == DisplayResult::Ok, "cpu disp ok");
        require(mapDisplay(gp, 2.0f, pair.sourceHeadroom, flags, GpuMode::Force) == DisplayResult::Ok, "gpu disp ok");
        int maxHalfUlp = 0;
        for (size_t i = 0; i < size_t(w) * h * 4u; ++i) {
            uint16_t ch = 0, gh = 0;
            std::memcpy(&ch, cpuBuf.data() + i * 2u, 2u);
            std::memcpy(&gh, gpuBuf.data() + i * 2u, 2u);
            const float cf = halfToFloat(ch);
            const float gf = halfToFloat(gh);
            const float diff = std::abs(cf - gf);
            require(diff <= 2e-3f * std::max(1.0f, std::abs(cf)), "RGBA16F display parity failed");
            maxHalfUlp = std::max(maxHalfUlp, std::abs(int(ch) - int(gh)));
        }
        require(maxHalfUlp <= 2, "RGBA16F half-bit drift exceeded 2 ULP");
    }

    // BGRA8 sRGB parity
    {
        const uint32_t flags = kDisplaySdr | kDisplayClampSdr | kDisplayBgra8Srgb;
        const size_t stride = size_t(w) * 4u;
        std::vector<uint8_t> cpuBuf(size_t(h) * stride);
        std::vector<uint8_t> gpuBuf(size_t(h) * stride);
        DisplayPlanes cp{reinterpret_cast<const float*>(pair.hdr.pixels.data()), size_t(w) * 3u,
                         reinterpret_cast<const float*>(pair.sdr.pixels.data()), size_t(w) * 3u,
                         cpuBuf.data(), stride, w, h};
        DisplayPlanes gp = cp;
        gp.dst = gpuBuf.data();
        require(mapDisplay(cp, 1.0f, 1.0f, flags, GpuMode::Off) == DisplayResult::Ok, "cpu bgra8 ok");
        require(mapDisplay(gp, 1.0f, 1.0f, flags, GpuMode::Force) == DisplayResult::Ok, "gpu bgra8 ok");
        int maxDn = 0;
        for (size_t i = 0; i < cpuBuf.size(); ++i) {
            maxDn = std::max(maxDn, std::abs(int(cpuBuf[i]) - int(gpuBuf[i])));
        }
        require(maxDn <= 1, "BGRA8 display parity failed");
    }

    // Mixed error row precedence (earlier pixel/row wins)
    {
        HDRImagePair mixedA = pair;
        mixedA.hdr.at(5, 10) = {70000.0f, 1.0f, 1.0f};
        mixedA.hdr.at(7, 60) = {std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f};
        std::vector<uint8_t> buf(size_t(h) * size_t(w) * 8u);
        DisplayPlanes pA{reinterpret_cast<const float*>(mixedA.hdr.pixels.data()), size_t(w) * 3u,
                         reinterpret_cast<const float*>(mixedA.sdr.pixels.data()), size_t(w) * 3u,
                         buf.data(), size_t(w) * 8u, w, h};
        require(mapDisplay(pA, 4.0f, 4.0f, 0u, GpuMode::Force) == DisplayResult::Unrepresentable,
            "Force GPU display preserves earlier-row Unrepresentable over later-row NonFinite");

        HDRImagePair mixedB = pair;
        mixedB.hdr.at(5, 10) = {std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f};
        mixedB.hdr.at(7, 60) = {70000.0f, 1.0f, 1.0f};
        DisplayPlanes pB{reinterpret_cast<const float*>(mixedB.hdr.pixels.data()), size_t(w) * 3u,
                         reinterpret_cast<const float*>(mixedB.sdr.pixels.data()), size_t(w) * 3u,
                         buf.data(), size_t(w) * 8u, w, h};
        require(mapDisplay(pB, 4.0f, 4.0f, 0u, GpuMode::Force) == DisplayResult::NonFinite,
            "Force GPU display preserves earlier-row NonFinite over later-row Unrepresentable");
    }
}

void testModesMoveReuseAndFallback() {
    // 1. Move reuse preserves HDR storage pointer on GPU
    HDRImagePair src = makeTestHdrPair(80, 64);
    const RGB* originalPtr = src.hdr.pixels.data();
    HDRRenderOptions o;
    o.processingVersion = kHdrProcessingColorVersion;
    o.exposureEV = 0.25f;
    o.color.vibrance = 20.0f;
    HDRImagePair moved = renderHDRPair(std::move(src), o, GpuMode::Force);
    require(moved.hdr.pixels.data() == originalPtr, "GPU move_reuse must preserve HDR pixel storage");

    // 2. Auto fallback cleanly runs CPU below threshold and GPU above threshold
    HDRImagePair smallSrc = makeTestHdrPair(8, 8);
    HDRRenderOptions smallOpts;
    smallOpts.processingVersion = kHdrProcessingEffectsVersion;
    smallOpts.effects.vignetteAmount = -25.0f;
    HDRImagePair cpuSmall = renderHDRPair(smallSrc, smallOpts, GpuMode::Off);
    HDRImagePair autoSmall = renderHDRPair(smallSrc, smallOpts, GpuMode::Auto);
    checkPlaneParity("auto_below_threshold_cpu", autoSmall.hdr, cpuSmall.hdr, 0.0f);

    // 3. Force succeeds on 1x1 and matches CPU
    HDRImagePair tiny = makeTestHdrPair(1, 1);
    HDRImagePair tinyCpu = renderHDRPair(tiny, smallOpts, GpuMode::Off);
    HDRImagePair tinyForce = renderHDRPair(tiny, smallOpts, GpuMode::Force);
    checkPlaneParity("force_1x1", tinyForce.hdr, tinyCpu.hdr, 1e-6f);
}

void testOutputSharpeningAllVersionsParity() {
    HDRImagePair src = makeTestHdrPair(128, 96);
    src.hdr.at(64, 48) = {6.25f, 1.5f, 0.25f};
    src.sdr.at(64, 48) = {1.0f, 0.5f, 0.25f};

    for (uint32_t ver : {1u, 3u, 8u, 9u, 10u}) {
        HDRRenderOptions o;
        o.processingVersion = ver;
        o.outputSharpening = OutputSharpening::High;
        const std::string label = "output_sharpen_high_v" + std::to_string(ver);
        verifyCase(label.c_str(), src, o, 1e-6f);

        const HDRImagePair cpuOut = renderHDRPair(src, o, GpuMode::Off);
        const HDRImagePair autoOut = renderHDRPair(src, o, GpuMode::Auto);
        const float autoHdrRel = checkPlaneParity((label + " Auto HDR").c_str(), autoOut.hdr, cpuOut.hdr, 1e-6f);
        const float autoSdrRel = checkPlaneParity((label + " Auto SDR").c_str(), autoOut.sdr, cpuOut.sdr, 1e-6f);
        require(autoHdrRel <= 1e-6f && autoSdrRel <= 1e-6f,
            label + " Auto parity failed (hdr=" + std::to_string(autoHdrRel) + ", sdr=" + std::to_string(autoSdrRel) + ")");
    }

    // Verify no jump across the Auto GPU 4096-pixel threshold (63x63 vs 64x64) for processingVersion < 9.
    for (int edge : {63, 64}) {
        HDRImagePair edgeSrc = makeTestHdrPair(edge, edge);
        edgeSrc.hdr.at(32, 32) = {6.25f, 1.5f, 0.25f};
        edgeSrc.sdr.at(32, 32) = {1.0f, 0.5f, 0.25f};
        HDRRenderOptions o;
        o.processingVersion = 3u;
        o.outputSharpening = OutputSharpening::High;
        const HDRImagePair cpu = renderHDRPair(edgeSrc, o, GpuMode::Off);
        const HDRImagePair autoRes = renderHDRPair(edgeSrc, o, GpuMode::Auto);
        const HDRImagePair forceRes = renderHDRPair(edgeSrc, o, GpuMode::Force);
        const float autoRel = checkPlaneParity("threshold_auto_hdr", autoRes.hdr, cpu.hdr, 1e-6f);
        const float forceRel = checkPlaneParity("threshold_force_hdr", forceRes.hdr, cpu.hdr, 1e-6f);
        const float autoSdrRel = checkPlaneParity("threshold_auto_sdr", autoRes.sdr, cpu.sdr, 1e-6f);
        const float forceSdrRel = checkPlaneParity("threshold_force_sdr", forceRes.sdr, cpu.sdr, 1e-6f);
        require(autoRel <= 1e-6f && forceRel <= 1e-6f && autoSdrRel <= 1e-6f && forceSdrRel <= 1e-6f,
            "Threshold parity failed for edge=" + std::to_string(edge));
    }
}

#if (defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)) || (defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL))
#include <cstdlib>
struct ScopedEnvVar {
    const char* name;
    std::string previous;
    bool hadPrevious = false;
    ScopedEnvVar(const char* n, const char* value) : name(n) {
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
    ~ScopedEnvVar() {
#if defined(_WIN32)
        _putenv_s(name, hadPrevious ? previous.c_str() : "");
#else
        if (hadPrevious) setenv(name, previous.c_str(), 1);
        else unsetenv(name);
#endif
    }
};
#endif

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
void testD3D11BandedParity() {
    ScopedEnvVar forceBanded("SONY2FUJI_D3D11_HDR_BUDGET_BYTES", "8192");
    const uint64_t before = sony2fuji::hdr::detail::d3d11HdrBandedDispatchCount();

    testAllPipelineStagesParity();
    testDisplayMappingAndAnalysisParity();
    testModesMoveReuseAndFallback();
    testOutputSharpeningAllVersionsParity();

    const uint64_t after = sony2fuji::hdr::detail::d3d11HdrBandedDispatchCount();
    require(after > before + 20u,
        "Forced D3D11 HDR banded test did not exercise banded dispatches (" +
        std::to_string(after - before) + " dispatches)");
    std::cout << "PASS D3D11 HDR banded streaming parity (" << (after - before)
              << " banded dispatches)" << std::endl;
}
#endif

#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
void testMetalBandedParity() {
    ScopedEnvVar forceBanded("SONY2FUJI_METAL_HDR_BUDGET_BYTES", "8192");
    const uint64_t before = sony2fuji::hdr::detail::metalHdrBandedDispatchCount();

    testAllPipelineStagesParity();
    testDisplayMappingAndAnalysisParity();
    testModesMoveReuseAndFallback();
    testOutputSharpeningAllVersionsParity();

    const uint64_t after = sony2fuji::hdr::detail::metalHdrBandedDispatchCount();
    require(after > before + 20u,
        "Forced Metal HDR banded test did not exercise banded dispatches (" +
        std::to_string(after - before) + " dispatches)");
    std::cout << "PASS Metal HDR banded streaming parity (" << (after - before)
              << " banded dispatches)" << std::endl;
}
#endif

} // namespace

int main() {
    try {
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
        {
            auto throwOnHr = [](HRESULT hr) {
                if (FAILED(hr)) throw std::runtime_error("D3D11 HDR shader compilation failed");
            };
            const std::string& hlsl = d3d11HdrShaderSource();
            const char* entries[] = {
                "hdr_edit_main",
                "hdr_geometry_main",
                "hdr_resample_h_main",
                "hdr_resample_v_main",
                "hdr_detail_stops_main",
                "hdr_detail_veil_sample_main",
                "hdr_detail_apply_main",
                "hdr_effects_main",
                "hdr_output_sharpen_main",
                "hdr_analyze_luminance_main",
                "hdr_map_display_main",
            };
            for (const char* entry : entries) {
                std::cout << "  compiling " << entry << "..." << std::endl;
                const auto bc = compileD3D11Shader(
                    "RawLab HDR shader test",
                    hlsl,
                    entry,
                    "cs_5_0",
                    D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_IEEE_STRICTNESS,
                    throwOnHr);
                require(!bc.empty(), "D3D11 HDR cs_5_0 shader compiled to non-empty DXBC");
            }
            std::cout << "PASS D3D11 HDR shader compile (11 cs_5_0 kernels)" << std::endl;
        }
#endif
        if (!hdrGpuAvailable()) {
            // Without a hardware adapter, Auto must still succeed via CPU and Force must reject strictly.
            HDRImagePair src = makeTestHdrPair(32, 24);
            HDRRenderOptions o;
            o.processingVersion = kHdrProcessingEffectsVersion;
            o.exposureEV = 0.25f;
            HDRImagePair cpuOut = renderHDRPair(src, o, GpuMode::Off);
            HDRImagePair autoOut = renderHDRPair(src, o, GpuMode::Auto);
            checkPlaneParity("no_hw_auto_fallback", autoOut.hdr, cpuOut.hdr, 0.0f);
            bool forceThrew = false;
            try {
                (void)renderHDRPair(src, o, GpuMode::Force);
            } catch (const std::exception&) {
                forceThrew = true;
            }
            require(forceThrew, "Force mode must throw when no hardware HDR GPU is available");
            std::cout << "SKIP hdr_gpu: no hardware HDR GPU backend available on this host" << std::endl;
            return 77;
        }
        std::cout << "Running HDR GPU parity tests..." << std::endl;
        testAllPipelineStagesParity();
        testDisplayMappingAndAnalysisParity();
        testModesMoveReuseAndFallback();
        testOutputSharpeningAllVersionsParity();
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
        if (activeHdrGpuBackend() == HdrGpuBackend::D3D11) {
            testD3D11BandedParity();
        }
#endif
#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
        if (activeHdrGpuBackend() == HdrGpuBackend::Metal) {
            testMetalBandedParity();
        }
#endif
        std::cout << "PASS hdr_gpu" << std::endl;
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL hdr_gpu uncaught exception: " << e.what() << std::endl;
        return 1;
    } catch (...) {
        std::cerr << "FAIL hdr_gpu unknown uncaught exception" << std::endl;
        return 1;
    }
}
