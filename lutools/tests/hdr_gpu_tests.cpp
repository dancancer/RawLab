#include "domain/hdr/hdr_detail.h"
#include "domain/hdr/hdr_display.h"
#include "base/hdr_half.h"
#include "domain/hdr/hdr_look.h"
#include "pipeline/hdr/hdr_rendering.h"
#include "base/processing_cancellation.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "backends/gpu/common/hdr_gpu_bands.h"
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/common/d3d11_allocator.h"
#include "backends/gpu/d3d11/d3d11_hdr_shader.h"
#include "backends/gpu/d3d11/d3d11_shader_cache.h"
#include "backends/gpu/common/dxgi_adapter_policy.h"
#include "base/gpu_memory_budget.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif
#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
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

// 取消只能以 ProcessingCancelled 向上抛出、由调用方丢弃结果；若被记成 GPU 失败，
// Force 会报成普通错误，Auto 会回退 CPU 重算。回调从第 cancelAt 次轮询起返回取消，
// cancelAt >= 2 时取消落在首个条带完成之后，即执行中途。
struct CancelOnPoll {
    int cancelAt = 1;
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

// 失败先收集再统一报告，回退验证时能一次看到所有没有传出取消的入口。
void expectCancelled(std::vector<std::string>& failures, const std::string& label, int cancelAt,
                     const std::function<std::string()>& run) {
    CancelOnPoll probe;
    probe.cancelAt = cancelAt;
    std::string observed;
    try {
        const ProcessingCancellationScope scope(ProcessingCancellation{&CancelOnPoll::poll, &probe});
        observed = run();
    } catch (const ProcessingCancelled&) {
        std::cout << "  " << label << ": ProcessingCancelled at poll " << probe.polls.load() << std::endl;
        return;
    } catch (const std::exception& e) {
        observed = std::string("threw non-cancellation exception: ") + e.what();
    }
    failures.push_back(label + ": expected ProcessingCancelled, " + observed +
        " (cancellation polls=" + std::to_string(probe.polls.load()) + ")");
}

constexpr uint32_t kCancelTestWidth = 96u;
constexpr uint32_t kCancelTestHeight = 80u;

// 调用方须已强制条带模式，让各入口在多个条带之间轮询取消。
void testCancellationPropagates(const GpuSurfaceDesc& surface, int surfaceCancelAt) {
    const HDRImagePair src = makeTestHdrPair(static_cast<int>(kCancelTestWidth), static_cast<int>(kCancelTestHeight));
    const int wInt = src.hdr.width;
    const int hInt = src.hdr.height;
    const uint32_t w = kCancelTestWidth;
    const uint32_t h = kCancelTestHeight;
    const float* hdrRgb = reinterpret_cast<const float*>(src.hdr.pixels.data());
    const float* sdrRgb = reinterpret_cast<const float*>(src.sdr.pixels.data());
    std::vector<std::string> failures;

    HDRRenderOptions pairOpts;
    pairOpts.processingVersion = kHdrProcessingDetailVersion;
    pairOpts.exposureEV = 0.3f;
    pairOpts.detail.sharpening = 1.1f;
    pairOpts.detail.clarity = 0.45f;
    expectCancelled(failures, "render_pair", 2, [&] {
        HDRImagePair out;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuRenderPair(src, nullptr, pairOpts, GpuMode::Force, out, &outcome);
        return describeGpuReturn(ok, outcome);
    });

    HDRDetailOptions detailOpts;
    detailOpts.sharpening = 1.1f;
    detailOpts.clarity = 0.45f;
    detailOpts.dehaze = 0.35f;
    detailOpts.denoise = 0.6f;
    const HDRDetailPlan plan = planHDRDetail(wInt, hInt, detailOpts, 4.0,
        [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * wInt + x]; });
    std::vector<RGB> scratch(src.hdr.pixels.size());
    expectCancelled(failures, "render_detail", 2, [&] {
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuRenderDetail(plan, src.hdr.pixels.data(), scratch.data(), GpuMode::Force, &outcome);
        return describeGpuReturn(ok, outcome);
    });
    expectCancelled(failures, "output_sharpening", 2, [&] {
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuRenderOutputSharpening(OutputSharpening::High, wInt, hInt, 4.0,
            src.hdr.pixels.data(), scratch.data(), GpuMode::Force, &outcome);
        return describeGpuReturn(ok, outcome);
    });

    expectCancelled(failures, "analyze_luminance", 2, [&] {
        LuminanceStatistics stats;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuAnalyzeLuminance(hdrRgb, w, h, size_t(w) * 3u, stats, GpuMode::Force, &outcome);
        return describeGpuReturn(ok, outcome);
    });
    // Auto 下取消也不能变成一份正常返回的结果。
    expectCancelled(failures, "analyze_luminance_auto", 2, [&] {
        LuminanceStatistics stats;
        const bool ok = analyzeLuminance(hdrRgb, w, h, size_t(w) * 3u, stats, GpuMode::Auto);
        return std::string("public analyzeLuminance(Auto) returned ") + (ok ? "true" : "false");
    });

    std::vector<uint8_t> dst(size_t(w) * h * 8u);
    const DisplayPlanes planes{hdrRgb, size_t(w) * 3u, sdrRgb, size_t(w) * 3u, dst.data(), size_t(w) * 8u, w, h};
    expectCancelled(failures, "map_display", 2, [&] {
        DisplayResult result = DisplayResult::Ok;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuMapDisplay(planes, 4.0f, 4.0f, 0u, result, GpuMode::Force, &outcome);
        return describeGpuReturn(ok, outcome);
    });
    expectCancelled(failures, "map_display_auto", 2, [&] {
        const DisplayResult result = mapDisplay(planes, 4.0f, 4.0f, 0u, GpuMode::Auto);
        return "public mapDisplay(Auto) returned DisplayResult " + std::to_string(static_cast<int>(result));
    });

    DisplayPlanes surfacePlanes = planes;
    surfacePlanes.dst = nullptr;
    surfacePlanes.dstStride = 0;
    {
        // 先确认无取消时表面可写，排除"表面不可用而提前返回"冒充通过。
        DisplayResult result = DisplayResult::Ok;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuMapDisplaySurface(
            surfacePlanes, 4.0f, 4.0f, 0u, surface, result, GpuMode::Force, &outcome);
        require(ok && outcome.executed && result == DisplayResult::Ok,
            "map_display_surface baseline must succeed without cancellation: " + describeGpuReturn(ok, outcome));
    }
    expectCancelled(failures, "map_display_surface", surfaceCancelAt, [&] {
        DisplayResult result = DisplayResult::Ok;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuMapDisplaySurface(
            surfacePlanes, 4.0f, 4.0f, 0u, surface, result, GpuMode::Force, &outcome);
        return describeGpuReturn(ok, outcome);
    });

    {
        // 取消不是设备故障，之后同一后端必须照常可用。
        LuminanceStatistics stats;
        HdrGpuOutcome outcome;
        const bool ok = hdrGpuAnalyzeLuminance(hdrRgb, w, h, size_t(w) * 3u, stats, GpuMode::Force, &outcome);
        require(ok && outcome.executed,
            "HDR GPU backend must stay usable after cancellation: " + describeGpuReturn(ok, outcome));
    }

    if (!failures.empty()) {
        std::string joined;
        for (const auto& f : failures) {
            std::cerr << "  FAIL " << f << std::endl;
            joined += "\n  " + f;
        }
        throw std::runtime_error(std::to_string(failures.size()) +
            " HDR GPU entries did not propagate cancellation:" + joined);
    }
    std::cout << "PASS HDR GPU cancellation propagates through every entry" << std::endl;
}

void testHdrBandDispatchCounts(const char* budgetEnvName, uint64_t (*dispatchCounter)() noexcept) {
    // 1. Exact resident-vs-banded parity (max abs diff == 0.0f for Detail & OutputSharpen).
    {
        const HDRImagePair src = makeTestHdrPair(96, 80);
        HDRDetailOptions dOpts;
        dOpts.sharpening = 1.1f;
        dOpts.clarity = 0.45f;
        dOpts.dehaze = 0.35f;
        dOpts.denoise = 0.6f;
        const HDRDetailPlan plan = planHDRDetail(96, 80, dOpts, 4.0,
            [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * 96 + x]; });
        std::vector<RGB> residentDetail(src.hdr.pixels.size());
        std::vector<RGB> bandedDetail(src.hdr.pixels.size());
        std::vector<RGB> residentSharp(src.hdr.pixels.size());
        std::vector<RGB> bandedSharp(src.hdr.pixels.size());
        HdrGpuOutcome outcome;
        require(hdrGpuRenderDetail(plan, src.hdr.pixels.data(), residentDetail.data(), GpuMode::Force, &outcome) &&
            outcome.executed, "resident detail executed");
        require(hdrGpuRenderOutputSharpening(OutputSharpening::High, 96, 80, 4.0,
            src.hdr.pixels.data(), residentSharp.data(), GpuMode::Force, &outcome) && outcome.executed,
            "resident sharpen executed");

        ScopedEnvVar forceBanded(budgetEnvName, "8192");
        require(hdrGpuRenderDetail(plan, src.hdr.pixels.data(), bandedDetail.data(), GpuMode::Force, &outcome) &&
            outcome.executed, "banded detail executed");
        require(hdrGpuRenderOutputSharpening(OutputSharpening::High, 96, 80, 4.0,
            src.hdr.pixels.data(), bandedSharp.data(), GpuMode::Force, &outcome) && outcome.executed,
            "banded sharpen executed");

        float maxDetailDiff = 0.0f;
        float maxSharpDiff = 0.0f;
        for (size_t i = 0; i < residentDetail.size(); ++i) {
            maxDetailDiff = std::max({maxDetailDiff,
                std::abs(residentDetail[i].r - bandedDetail[i].r),
                std::abs(residentDetail[i].g - bandedDetail[i].g),
                std::abs(residentDetail[i].b - bandedDetail[i].b)});
            maxSharpDiff = std::max({maxSharpDiff,
                std::abs(residentSharp[i].r - bandedSharp[i].r),
                std::abs(residentSharp[i].g - bandedSharp[i].g),
                std::abs(residentSharp[i].b - bandedSharp[i].b)});
        }
        require(maxDetailDiff == 0.0f,
            "Detail resident-vs-banded must be bit-identical, got maxDiff=" + std::to_string(maxDetailDiff));
        require(maxSharpDiff == 0.0f,
            "OutputSharpen resident-vs-banded must be bit-identical, got maxDiff=" + std::to_string(maxSharpDiff));

        // Dehaze-only Detail (halo == 0) forced-banding GPU-vs-CPU parity:
        // exercises planHdrHaloBands(..., halo=0) srcPixelOffset on bands after band 0.
        HDRDetailOptions dehazeOnly;
        dehazeOnly.dehaze = 0.45f;
        const HDRDetailPlan dehazePlan = planHDRDetail(96, 80, dehazeOnly, 4.0,
            [&](int x, int y) { return src.hdr.pixels[static_cast<size_t>(y) * 96 + x]; });
        require(dehazePlan.halo == 0, "Dehaze-only detail plan must have halo == 0");
        ImageData cpuDehaze(96, 80);
        ImageData bandedDehaze(96, 80);
        renderHDRDetail(dehazePlan, src.hdr.pixels.data(), cpuDehaze.pixels.data(), GpuMode::Off);
        const uint64_t beforeDehaze = dispatchCounter();
        require(hdrGpuRenderDetail(dehazePlan, src.hdr.pixels.data(), bandedDehaze.pixels.data(),
            GpuMode::Force, &outcome) && outcome.executed, "banded dehaze-only detail executed");
        require(dispatchCounter() > beforeDehaze + 2u, "dehaze-only detail exercised multiple bands");
        const float dehazeRel = checkPlaneParity("banded_dehaze_only", bandedDehaze, cpuDehaze, 1e-6f);
        require(dehazeRel <= 1e-6f,
            "Forced-banding dehaze-only (halo==0) GPU-vs-CPU parity failed: " + std::to_string(dehazeRel));
    }

    // 2. Scaled 102 MP halo-to-budget ratio dispatch count:
    //    800 x 600 clarity (halo = 4, 2*halo = 8 rows = 76800 B) under 80000 B budget (8 rows):
    //    Old Metal/GLES halving collapsed to rows=1 (1200 dispatches); unified planner uses rows=8 (75 bands = 150 dispatches).
    {
        ScopedEnvVar budget(budgetEnvName, "80000");
        constexpr int w = 800, h = 600;
        std::vector<RGB> in(static_cast<size_t>(w) * h, RGB{0.25f, 0.35f, 0.45f});
        std::vector<RGB> out(in.size());
        HDRDetailOptions opts;
        opts.clarity = 0.45f;
        const HDRDetailPlan plan{opts, w, h, opts.halo(w, h), 0.0, 4.0};
        const auto expected = sony2fuji::hdr::detail::planHdrHaloBands(
            static_cast<uint32_t>(w), static_cast<uint32_t>(h), static_cast<uint32_t>(plan.halo),
            sony2fuji::hdr::detail::makeHdrBandBudget(80000u, size_t(128u) << 20));
        const uint64_t before = dispatchCounter();
        HdrGpuOutcome outcome;
        require(hdrGpuRenderDetail(plan, in.data(), out.data(), GpuMode::Force, &outcome) && outcome.executed,
            "scaled clarity ratio detail executed");
        const uint64_t dispatches = dispatchCounter() - before;
        require(dispatches == expected.slices.size() * 2u && dispatches == 150u,
            "Scaled clarity dispatch count mismatch: expected 150, got " + std::to_string(dispatches));
    }

    // 3. Scaled halo=1 OutputSharpen (400 x 300, rowBytes = 4800 B, budget = 24000 B -> 5 rows):
    //    Old D3D11 did 60 dispatches (exceeding budget); old Metal/GLES halved to 150 dispatches;
    //    unified planner uses fitRows = 5 - 2 = 3 -> exactly 100 dispatches strictly within budget.
    {
        ScopedEnvVar budget(budgetEnvName, "24000");
        constexpr int w = 400, h = 300;
        std::vector<RGB> in(static_cast<size_t>(w) * h, RGB{0.25f, 0.35f, 0.45f});
        std::vector<RGB> out(in.size());
        const uint64_t before = dispatchCounter();
        HdrGpuOutcome outcome;
        require(hdrGpuRenderOutputSharpening(OutputSharpening::High, w, h, 4.0,
            in.data(), out.data(), GpuMode::Force, &outcome) && outcome.executed,
            "scaled output sharpen executed");
        const uint64_t dispatches = dispatchCounter() - before;
        require(dispatches == 100u,
            "Scaled output sharpen dispatch count mismatch: expected 100, got " + std::to_string(dispatches));
    }

    // 4. Real 102 MP (11648 x 8735) clarity (halo = 58) and OutputSharpen (halo = 1) under default 16 MiB band budget:
    //    Old Metal collapsed clarity to ~5824 dispatches and output sharpen to ~146 dispatches;
    //    old D3D11 ignored budget (146 clarity / 73 output sharpen).
    //    Unified planner produces exactly 152 clarity dispatches (76 bands) and 75 output sharpen dispatches (75 bands).
    {
        constexpr int kW = 11648;
        constexpr int kH = 8735;
        std::vector<RGB> in(static_cast<size_t>(kW) * kH, RGB{0.25f, 0.35f, 0.45f});
        for (int x = 0; x < kW; ++x) {
            in[static_cast<size_t>(kH / 2) * kW + x] = RGB{0.75f, 0.65f, 0.55f};
        }
        std::vector<RGB> out(in.size());

        HDRDetailOptions clarityOpts;
        clarityOpts.clarity = 0.45f;
        const HDRDetailPlan plan{clarityOpts, kW, kH, clarityOpts.halo(kW, kH), 0.0, 4.0};
        require(plan.halo == 58, "102 MP clarity halo must be 58");

        const uint64_t beforeClarity = dispatchCounter();
        HdrGpuOutcome outcome;
        require(hdrGpuRenderDetail(plan, in.data(), out.data(), GpuMode::Force, &outcome) && outcome.executed,
            "102 MP clarity GPU detail executed: " + outcome.message);
        const uint64_t clarityDispatches = dispatchCounter() - beforeClarity;
        require(clarityDispatches == 152u,
            "102 MP clarity expected exactly 152 dispatches (76 bands), got " + std::to_string(clarityDispatches));
        require(std::isfinite(out[0].r) && std::isfinite(out[static_cast<size_t>(kH / 2) * kW + kW / 2].r),
            "102 MP clarity output finite");

        const uint64_t beforeSharp = dispatchCounter();
        require(hdrGpuRenderOutputSharpening(OutputSharpening::High, kW, kH, 4.0,
            in.data(), out.data(), GpuMode::Force, &outcome) && outcome.executed,
            "102 MP output sharpen GPU executed: " + outcome.message);
        const uint64_t sharpDispatches = dispatchCounter() - beforeSharp;
        require(sharpDispatches == 75u,
            "102 MP output sharpen expected exactly 75 dispatches (75 bands), got " + std::to_string(sharpDispatches));
        std::cout << "PASS 102 MP (11648x8735) HDR GPU dispatch counts (clarity=" << clarityDispatches
                  << ", output_sharpen=" << sharpDispatches << ")" << std::endl;
    }
}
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

void testD3D11Cancellation() {
    using Microsoft::WRL::ComPtr;
    ScopedEnvVar forceBanded("SONY2FUJI_D3D11_HDR_BUDGET_BYTES", "8192");

    // 与 HDR 上下文相同的选卡规则（硬件适配器中专用显存最大者），共享句柄才能被它打开。
    ComPtr<IDXGIFactory1> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))) && factory,
        "CreateDXGIFactory1 for cancellation surface");
    ComPtr<IDXGIAdapter1> best;
    DXGI_ADAPTER_DESC1 bestDesc{};
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (!adapter || FAILED(adapter->GetDesc1(&desc)) || !isHardwareDxgiAdapterDesc(desc)) continue;
        if (!best || desc.DedicatedVideoMemory > bestDesc.DedicatedVideoMemory) {
            best = adapter;
            bestDesc = desc;
        }
    }
    require(best != nullptr, "No hardware DXGI adapter for D3D11 cancellation surface");
    ComPtr<ID3D11Device> device;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    require(SUCCEEDED(D3D11CreateDevice(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        levels, 1, D3D11_SDK_VERSION, &device, nullptr, nullptr)) && device,
        "D3D11CreateDevice for cancellation surface");

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kCancelTestWidth;
    td.Height = kCancelTestHeight;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> texture;
    require(SUCCEEDED(device->CreateTexture2D(&td, nullptr, &texture)) && texture,
        "Create shared RGBA16F texture for cancellation surface");
    ComPtr<IDXGIResource> resource;
    HANDLE shared = nullptr;
    require(SUCCEEDED(texture.As(&resource)) && SUCCEEDED(resource->GetSharedHandle(&shared)) && shared,
        "GetSharedHandle for cancellation surface");

    GpuSurfaceDesc surface;
    surface.kind = GpuSurfaceKind::D3D11SharedHandle;
    surface.pixelFormat = 2u;
    surface.width = kCancelTestWidth;
    surface.height = kCancelTestHeight;
    surface.nativeHandle = shared;
    surface.adapterLuidLow = static_cast<uint32_t>(bestDesc.AdapterLuid.LowPart);
    surface.adapterLuidHigh = static_cast<int32_t>(bestDesc.AdapterLuid.HighPart);
    // D3D11 表面入口不分条带，提交前只有一个确定的轮询点（围栏等待在 GPU 已完成时不轮询），
    // 所以首次轮询就返回取消。
    testCancellationPropagates(surface, 1);
}

// ---- #933 G6: D3D11 HDR admission by total footprint through the shared planner (hardware) ----

// Another in-process D3D11 device holding VRAM, the way the photo renderer or DirectML would: the HDR
// context must count it as other usage when it re-reads the DXGI budget before each entry point.
struct VramHog {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    std::vector<Microsoft::WRL::ComPtr<ID3D11Buffer>> buffers;
    uint64_t bytes = 0;

    VramHog() {
        using Microsoft::WRL::ComPtr;
        ComPtr<IDXGIFactory1> factory;
        require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))) && factory, "hog factory");
        DXGI_ADAPTER_DESC1 bestDesc{};
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> cand;
            if (factory->EnumAdapters1(i, &cand) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (!cand || FAILED(cand->GetDesc1(&desc)) || !isHardwareDxgiAdapterDesc(desc)) continue;
            if (!adapter || desc.DedicatedVideoMemory > bestDesc.DedicatedVideoMemory) {
                adapter = cand;
                bestDesc = desc;
            }
        }
        require(adapter != nullptr, "hog: no hardware adapter");
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
        require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 1,
            D3D11_SDK_VERSION, &device, nullptr, &context)) && device && context, "hog device");
    }

    uint64_t localCurrentUsage() const noexcept {
        return sony2fuji::queryD3D11AdapterMemory(adapter.Get()).localCurrentUsage;
    }

    // Allocates committed UAV buffers until DXGI localCurrentUsage reaches targetUsage, using
    // large chunks while far away and 32 MiB chunks near the target so WDDM overhead cannot overshoot.
    void growUntilUsage(uint64_t targetUsage) {
        constexpr uint64_t kLargeChunk = uint64_t(256u) << 20;
        constexpr uint64_t kSmallChunk = uint64_t(32u) << 20;
        constexpr uint64_t kMaxBytes = uint64_t(8u) << 30;
        while (bytes < kMaxBytes) {
            const uint64_t cur = localCurrentUsage();
            if (cur >= targetUsage) break;
            const uint64_t chunk = (targetUsage - cur) > (uint64_t(384u) << 20) ? kLargeChunk : kSmallChunk;
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(chunk);
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
            require(SUCCEEDED(sony2fuji::d3d11CreateBuffer(device.Get(), &desc, nullptr, &buffer)) && buffer,
                "hog buffer");
            D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = DXGI_FORMAT_R32_TYPELESS;
            uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = static_cast<UINT>(chunk / 4u);
            uav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> view;
            require(SUCCEEDED(device->CreateUnorderedAccessView(buffer.Get(), &uav, &view)), "hog view");
            const UINT zero[4]{};
            context->ClearUnorderedAccessViewUint(view.Get(), zero);
            context->Flush();
            buffers.push_back(buffer);
            bytes += chunk;
        }
    }
};

float maxAbsDiff(const ImageData& a, const ImageData& b) {
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(), "dims");
    float worst = 0.0f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        worst = std::max({worst, std::abs(a.pixels[i].r - b.pixels[i].r), std::abs(a.pixels[i].g - b.pixels[i].g),
            std::abs(a.pixels[i].b - b.pixels[i].b)});
    }
    return worst;
}

struct PlaneRun {
    bool ok = false;
    HdrGpuOutcome outcome;
    ImageData out;
    GpuExecutionPlan plan;
    GpuMemoryBudget budget;
    uint64_t ledgerPeak = 0;
};

PlaneRun renderPlaneForce(const HDRImagePair& src, const HDRRenderOptions& o, const char* label) {
    namespace hd = sony2fuji::hdr::detail;
    PlaneRun run;
    (void)hd::d3d11HdrDeviceMemoryPeakBytes(true);
    float contentMax = 0.0f;
    run.ok = hdrGpuRenderPlane(src, o, true, GpuMode::Force, run.out, &contentMax, &run.outcome);
    run.plan = hd::d3d11HdrLastExecutionPlan();
    run.budget = hd::d3d11HdrLastMemoryBudget();
    run.ledgerPeak = hd::d3d11HdrDeviceMemoryPeakBytes();
    std::cout << "  G6 " << label << " " << src.hdr.width << "x" << src.hdr.height << ": ok=" << run.ok
              << " tier=" << gpuExecutionTierName(run.plan.tier) << " limit=" << int(run.plan.limit)
              << " planned=" << (run.plan.plannedPeakBytes >> 20) << " MiB resident="
              << (run.plan.residentDeviceBytes >> 20) << " MiB ledgerPeak=" << (run.ledgerPeak >> 20)
              << " MiB budget=" << (run.budget.residentBudgetBytes >> 20) << " MiB legacy="
              << (run.budget.legacyResidentBufferBytes >> 20) << " MiB other=" << (run.budget.otherUsageBytes >> 20)
              << " MiB message=\"" << run.outcome.message << "\"" << std::endl;
    return run;
}

void requireLedgerWithinPlan(const PlaneRun& run, const std::string& label) {
    require(run.ledgerPeak * 10u <= run.plan.plannedPeakBytes * 11u,
        label + ": ledger peak " + std::to_string(run.ledgerPeak >> 20) + " MiB exceeds the plan (" +
        std::to_string(run.plan.plannedPeakBytes >> 20) + " MiB) by more than 10%");
    require(run.ledgerPeak * 2u >= run.plan.plannedPeakBytes,
        label + ": ledger saw less than half of the planned buffers (allocation bypassed the ledger?)");
}

void testD3D11PlannerAdmission() {
    HDRRenderOptions o;
    o.processingVersion = kHdrProcessingDetailVersion;
    o.exposureEV = 0.2f;
    o.detail.clarity = 0.4f;

    // 1. Legacy cap still decides when the budget has room: 3000x2000 + Detail (240 MB) stays resident on
    //    any card >= 4 GB; 6000x4000 (960 MB) is resident under 1 GiB and banded under the 8 GiB switch.
    const HDRImagePair mid = makeTestHdrPair(3000, 2000);
    PlaneRun midResident;
    {
        ScopedEnvVar real("SONY2FUJI_SIMULATED_VRAM_BYTES", "");
        midResident = renderPlaneForce(mid, o, "real");
        require(midResident.ok && midResident.plan.tier == GpuExecutionTier::Resident,
            "3000x2000 + Detail renders resident on the real card: " + midResident.outcome.message);
        requireLedgerWithinPlan(midResident, "3000x2000 T0");
    }
    const HDRImagePair big = makeTestHdrPair(6000, 4000);
    PlaneRun bigReal;
    {
        ScopedEnvVar real("SONY2FUJI_SIMULATED_VRAM_BYTES", "");
        bigReal = renderPlaneForce(big, o, "real");
        require(bigReal.ok, "6000x4000 + Detail renders on the real card: " + bigReal.outcome.message);
        requireLedgerWithinPlan(bigReal, "6000x4000 real");
    }
    {
        ScopedEnvVar sim8("SONY2FUJI_SIMULATED_VRAM_BYTES", "8589934592");
        const PlaneRun banded = renderPlaneForce(big, o, "sim8");
        require(banded.ok && banded.plan.tier == GpuExecutionTier::Banded &&
                banded.plan.limit == GpuPlanLimit::LegacyBuffer && banded.budget.legacyResidentBufferBytes == (512ull << 20),
            "6000x4000 + Detail bands under the 8 GiB switch (legacy cap 512 MiB): " + banded.outcome.message);
        requireLedgerWithinPlan(banded, "6000x4000 T2");
        const float diff = maxAbsDiff(banded.out, bigReal.out);
        std::cout << "  G6 6000x4000 sim8 banded vs real " << gpuExecutionTierName(bigReal.plan.tier)
                  << ": maxAbsDiff=" << diff << std::endl;
        require(diff == 0.0f, "banded and resident HDR planes must be bit-identical");
    }

    // 2. Other in-process usage shrinks the total budget: under a 4 GiB switch (legacy 256 MiB still holds
    //    240 MB) a hog device leaves room only for the banded peak -> T2 by total; then for nothing -> T3.
    sony2fuji::hdr::detail::d3d11HdrTrimMemory();
    ScopedEnvVar sim4("SONY2FUJI_SIMULATED_VRAM_BYTES", "4294967296");
    const PlaneRun probe = renderPlaneForce(mid, o, "sim4 probe");
    require(probe.ok && probe.plan.tier == GpuExecutionTier::Resident && probe.budget.source == GpuBudgetSource::DxgiBudget,
        "sim4 probe resident with a DXGI budget: " + probe.outcome.message);
    const uint64_t deviceBudget = probe.budget.deviceBudgetBytes;
    const uint64_t baseOther = probe.budget.otherUsageBytes;
    const uint64_t residentNeed = probe.plan.residentDeviceBytes;
    const uint64_t bandedNeed = probe.plan.bandedDeviceBytes;
    const uint64_t hdrLedgerLive = probe.budget.deviceUsageBytes > probe.budget.otherUsageBytes
        ? probe.budget.deviceUsageBytes - probe.budget.otherUsageBytes : 0u;
    const uint64_t targetBudget = (residentNeed + bandedNeed) / 2u;
    const uint64_t targetAvailable = targetBudget * 100u / 80u;
    require(deviceBudget > baseOther + targetAvailable, "sim4 leaves room to size the hog");
    VramHog hog;
    hog.growUntilUsage(hdrLedgerLive + deviceBudget - targetAvailable);
    const PlaneRun squeezed = renderPlaneForce(mid, o, "sim4 + hog");
    require(squeezed.budget.otherUsageBytes >= hog.bytes * 9u / 10u,
        "the HDR budget counts the hog device as other usage (other=" +
        std::to_string(squeezed.budget.otherUsageBytes >> 20) + " MiB, hog=" + std::to_string(hog.bytes >> 20) + " MiB)");
    require(squeezed.ok && squeezed.plan.tier == GpuExecutionTier::Banded &&
            squeezed.plan.limit == GpuPlanLimit::ResidentTotal,
        "legacy-admitted 3000x2000 bands by total footprint once the hog fills the budget: " + squeezed.outcome.message);
    requireLedgerWithinPlan(squeezed, "3000x2000 T2 by total");
    const float squeezedDiff = maxAbsDiff(squeezed.out, midResident.out);
    require(squeezedDiff == 0.0f, "T2-by-total output equals the T0 output, got " + std::to_string(squeezedDiff));

    hog.growUntilUsage(hdrLedgerLive + deviceBudget + (uint64_t(64u) << 20));
    const PlaneRun starved = renderPlaneForce(mid, o, "sim4 + full hog");
    require(!starved.ok && !starved.outcome.executed && !starved.outcome.supported &&
            starved.plan.tier == GpuExecutionTier::Unsupported &&
            starved.outcome.message.find("VRAM budget") != std::string::npos,
        "no GPU tier fits: Force reports an unsupported VRAM budget instead of paging: " + starved.outcome.message);
    bool forceThrew = false;
    try {
        (void)renderHDRPlane(mid, o, true, GpuMode::Force);
    } catch (const std::exception& e) {
        forceThrew = std::string(e.what()).find("VRAM budget") != std::string::npos;
    }
    require(forceThrew, "renderHDRPlane(Force) fails honestly when no GPU tier fits");
    const ImageData cpu = renderHDRPlane(mid, o, true, GpuMode::Off);
    const ImageData autoOut = renderHDRPlane(mid, o, true, GpuMode::Auto);
    require(lastHdrRenderBackend() == HdrGpuBackend::None && maxAbsDiff(autoOut, cpu) == 0.0f,
        "renderHDRPlane(Auto) falls back to the CPU result when no GPU tier fits");
    std::cout << "PASS D3D11 HDR admission by total footprint (T0 / T2 legacy / T2 by total / T3 Force-fail, "
                 "Auto CPU)" << std::endl;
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

void setSurfaceInt(CFMutableDictionaryRef dict, CFStringRef key, int32_t value) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
    CFDictionarySetValue(dict, key, num);
    CFRelease(num);
}

void testMetalCancellation() {
    ScopedEnvVar forceBanded("SONY2FUJI_METAL_HDR_BUDGET_BYTES", "8192");
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int32_t bytesPerRow = static_cast<int32_t>(kCancelTestWidth * 8u);
    setSurfaceInt(props, kIOSurfaceWidth, static_cast<int32_t>(kCancelTestWidth));
    setSurfaceInt(props, kIOSurfaceHeight, static_cast<int32_t>(kCancelTestHeight));
    setSurfaceInt(props, kIOSurfaceBytesPerElement, 8);
    setSurfaceInt(props, kIOSurfaceBytesPerRow, bytesPerRow);
    setSurfaceInt(props, kIOSurfaceAllocSize, bytesPerRow * static_cast<int32_t>(kCancelTestHeight));
    setSurfaceInt(props, kIOSurfacePixelFormat, static_cast<int32_t>('RGhA'));
    IOSurfaceRef ioSurface = IOSurfaceCreate(props);
    CFRelease(props);
    require(ioSurface != nullptr, "Create RGBA16F IOSurface for cancellation surface");
    struct SurfaceRelease {
        IOSurfaceRef ref;
        ~SurfaceRelease() { CFRelease(ref); }
    } release{ioSurface};

    GpuSurfaceDesc surface;
    surface.kind = GpuSurfaceKind::MetalIOSurface;
    surface.pixelFormat = 2u;
    surface.width = kCancelTestWidth;
    surface.height = kCancelTestHeight;
    surface.strideBytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(ioSurface));
    surface.nativeHandle = ioSurface;
    // 强制条带后 Metal 表面入口逐条带轮询，第二次轮询取消即落在执行中途。
    testCancellationPropagates(surface, 2);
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
            testD3D11Cancellation();
            testHdrBandDispatchCounts("SONY2FUJI_D3D11_HDR_BUDGET_BYTES",
                &sony2fuji::hdr::detail::d3d11HdrBandedDispatchCount);
            testD3D11PlannerAdmission();
        }
#endif
#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
        if (activeHdrGpuBackend() == HdrGpuBackend::Metal) {
            testMetalBandedParity();
            testMetalCancellation();
            testHdrBandDispatchCounts("SONY2FUJI_METAL_HDR_BUDGET_BYTES",
                &sony2fuji::hdr::detail::metalHdrBandedDispatchCount);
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
