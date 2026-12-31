#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "domain/recipe/render_params.h"
#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "native_gpu_test_support.h"
#if defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

uint8_t linearToU8(float v) {
    const float cl = std::clamp(v, 0.0f, 1.0f);
    const float s = cl <= 0.0031308f ? 12.92f * cl : 1.055f * std::pow(cl, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f)), 0, 255));
}

sony2fuji::ImageData makeTestInput(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            const float checker = (((x / 3) + (y / 3)) & 1) ? 0.04f : -0.04f;
            img.at(x, y) = sony2fuji::RGB(
                std::clamp(0.12f + 0.45f * u + checker, 0.01f, 0.9f),
                std::clamp(0.14f + 0.35f * v - checker, 0.01f, 0.9f),
                std::clamp(0.10f + 0.40f * (1.0f - u), 0.01f, 0.9f));
        }
    }
    return img;
}

sony2fuji::LocalMaskStackOptions buildRichMaskStack() {
    using namespace sony2fuji;
    LocalMaskStackOptions opts;

    LocalMaskLayer l0;
    l0.id = "l0";
    MaskComponent cLin;
    cLin.id = "lin";
    cLin.kind = MaskComponentKind::LinearGradient;
    cLin.linear = {{0.1f, 0.1f}, {0.9f, 0.9f}, 80.0f};
    MaskComponent cRadSub;
    cRadSub.id = "rsub";
    cRadSub.op = MaskBooleanOp::Subtract;
    cRadSub.kind = MaskComponentKind::RadialGradient;
    cRadSub.radial = {{0.25f, 0.25f}, 0.2f, 0.15f, 25.0f, 60.0f, 35.0f};
    MaskComponent cLsp;
    cLsp.id = "lsp";
    cLsp.op = MaskBooleanOp::Subtract;
    cLsp.kind = MaskComponentKind::LowSatProtect;
    cLsp.lowSatProtect = {0.25f, 0.2f, 50.0f};
    l0.components = {cLin, cRadSub, cLsp};
    l0.adjustments.exposureEv = 0.4f;
    l0.adjustments.temperature = 25.0f;
    l0.adjustments.tint = -15.0f;
    l0.adjustments.highlights = -0.35f;
    l0.adjustments.shadows = 0.3f;
    l0.adjustments.whitePoint = 0.2f;
    l0.adjustments.blackPoint = -0.15f;
    l0.adjustments.contrast = 0.25f;
    l0.adjustments.hueShift = 18.0f;
    l0.adjustments.saturation = 0.2f;
    l0.adjustments.toneCurve.mode = ToneCurveMode::Custom;
    l0.adjustments.toneCurve.count = 3;
    l0.adjustments.toneCurve.points[0] = {0.0, 0.0};
    l0.adjustments.toneCurve.points[1] = {0.5, 0.57};
    l0.adjustments.toneCurve.points[2] = {1.0, 1.0};
    opts.layers.push_back(l0);

    LocalMaskLayer l1;
    l1.id = "l1";
    MaskComponent cBr;
    cBr.id = "br";
    cBr.kind = MaskComponentKind::Brush;
    BrushStroke st;
    st.radius = 0.22f;
    st.feather = 40.0f;
    st.flow = 85.0f;
    st.density = 90.0f;
    st.autoMask = true;
    st.points = {{0.5f, 0.5f}, {0.7f, 0.55f}};
    cBr.brush.strokes.push_back(st);
    MaskComponent cLum;
    cLum.id = "lum";
    cLum.op = MaskBooleanOp::Intersect;
    cLum.kind = MaskComponentKind::LuminanceRange;
    cLum.luminanceRange = {0.15f, 0.95f, 0.1f, 0.05f};
    l1.components = {cBr, cLum};
    l1.adjustments.dehaze = 0.3f;
    l1.adjustments.denoise = 0.35f;
    l1.adjustments.clarity = 0.4f;
    l1.adjustments.texture = 0.35f;
    l1.adjustments.sharpening = 0.45f;
    opts.layers.push_back(l1);

    return opts;
}

void testDescriptorPackingAndMaxCapBudget() {
    using namespace sony2fuji;
    LocalMaskStackOptions maxStack;
    for (int li = 0; li < int(kLocalMaskMaxLayers); ++li) {
        LocalMaskLayer l;
        l.id = "l" + std::to_string(li);
        l.adjustments.exposureEv = 0.1f;
        for (int ci = 0; ci < int(kLocalMaskMaxComponentsPerLayer); ++ci) {
            MaskComponent c;
            c.id = "c" + std::to_string(ci);
            if (ci == 0) {
                c.kind = MaskComponentKind::Brush;
                BrushStroke st;
                for (int pi = 0; pi < 64; ++pi) {
                    st.points.push_back({float(pi) / 64.0f, 0.5f});
                }
                c.brush.strokes.push_back(st);
            } else {
                c.kind = MaskComponentKind::RadialGradient;
            }
            l.components.push_back(c);
        }
        maxStack.layers.push_back(l);
    }
    check(maxStack.valid(), "16x16 max stack with 1024 brush pts validates");
    const float roi[4]{0.0f, 0.0f, 1.0f, 1.0f};
    LocalMaskGpuPackResult pack;
    check(packLocalMasksGpuDescriptor(maxStack, nullptr, 1024, 1024, roi, pack),
        "packLocalMasksGpuDescriptor succeeds on 16x16 max stack");
    check(pack.words.size() * sizeof(uint32_t) < 8u * 1024u * 1024u,
        "max-cap GPU descriptor stays well under 8 MiB budget");
}

void testGpuCurveGatingAndSupportsQuery() {
    using namespace sony2fuji;
    LocalMaskStackOptions degStack;
    LocalMaskLayer l;
    l.id = "deg";
    l.inverted = true;
    l.adjustments.toneCurve.mode = ToneCurveMode::Custom;
    l.adjustments.toneCurve.count = 3;
    l.adjustments.toneCurve.points[0] = {0.0, 0.0};
    l.adjustments.toneCurve.points[1] = {0.0, 0.5};
    l.adjustments.toneCurve.points[1] = {0.01, 0.5};
    l.adjustments.toneCurve.points[2] = {1.0, 1.0};
    degStack.layers.push_back(l);
    check(degStack.valid() && !degStack.gpuSupported(), "Steep local mask curve disables GPU support");

    RenderParams rp;
    rp.localMasks = degStack;
    check(!rp.validForGpu(), "RenderParams::validForGpu rejects steep local mask curve");
}

void testResidentParityAndBypass() {
    using namespace sony2fuji;
    const int w = 96, h = 72;
    const ImageData input = makeTestInput(w, h);
    const LocalMaskStackOptions stack = buildRichMaskStack();

    RenderParams params;
    params.inputType = RenderInputType::DisplayBuffer;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    params.sizeMode = RenderSizeMode::Native;
    params.intent = RenderIntent::Preview;
    params.displayInput = true;
    params.processingVersion = ProcessingVersion::C5V2;
    params.localMasks = stack;

    ImageData cpuImg = input;
    CpuStagePass cpuPass;
    cpuPass.displayInput = true;
    cpuPass.analysisWidth = w;
    cpuPass.analysisHeight = h;
    RenderParams cpuParams = params;
    check(runCpuStageChain(cpuImg, cpuParams, cpuPass) == RenderStatus::Ok, "CPU reference chain succeeds");

    auto compareGpuVsCpu = [&](const ImageData& gpuImg, const char* backendName) {
        int maxDnDiff = 0;
        bool allFinite = true;
        for (size_t i = 0; i < cpuImg.pixels.size(); ++i) {
            const RGB& g = gpuImg.pixels[i];
            const RGB& c = cpuImg.pixels[i];
            if (!std::isfinite(g.r) || !std::isfinite(g.g) || !std::isfinite(g.b)) {
                allFinite = false;
                break;
            }
            maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.r)) - int(linearToU8(c.r))));
            maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.g)) - int(linearToU8(c.g))));
            maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.b)) - int(linearToU8(c.b))));
        }
        std::cout << backendName << " LocalMasks GPU vs CPU maxDnDiff=" << maxDnDiff << "\n";
        check(allFinite && maxDnDiff <= 2, "GPU vs CPU parity <= 2 RGB8 DN with zero NaN/Inf");
    };

#if defined(SONY2FUJI_ENABLE_METAL)
    const PhotoGpuCapabilities caps = queryMetalPhotoCapabilities(uint32_t(w), uint32_t(h));
    if (caps.ready) {
        check(caps.fitsResidentFullRes, "Metal small buffer fits resident full res");
        ImageData gpuOut;
        const GpuRenderOutcome outcome = renderPhotoMetalWithOutcome(
            input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), gpuOut);
        check(outcome.succeeded(), "Metal local masks render succeeds");
        if (outcome.succeeded()) {
            compareGpuVsCpu(gpuOut, "Metal");
        }
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Force);
        const uint32_t bigW = 16384u;
        const uint32_t bigH = 16384u;
        const PhotoGpuCapabilities bigCaps = queryMetalPhotoCapabilities(bigW, bigH);
        if (!bigCaps.fitsResidentFullRes) {
            std::string jsonState = R"json({
                "schema_version": 22,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "edits": {
                    "local_masks": {
                        "layers": [{"id":"m","enabled":true,"inverted":true,"adjustments":{"exposure_ev":0.5}}]
                    }
                }
            })json";
            bool supported = true;
            Pipeline::FastFullResGpuQuery query{};
            query.inputType = RenderInputType::Raw;
            query.inputWidth = bigW;
            query.inputHeight = bigH;
            check(pipe.supportsFastFullResGpu(query, jsonState.c_str(), supported) == RenderStatus::Ok && !supported,
                "supportsFastFullResGpu returns false for oversized pre-look RAW");
            ImageData bigGpuOut;
            const GpuRenderOutcome bigOutcome = renderPhotoMetalWithOutcome(
                input, ColorSpace::sRGB, params, 65536u, 65536u, bigGpuOut);
            check(!bigOutcome.succeeded() &&
                  bigOutcome.failure == GpuFailureKind::Unsupported &&
                  bigOutcome.fault == GpuBackendFault::UnsupportedCapability,
                "Metal out-of-limits image with active local masks fails explicitly with UnsupportedCapability");
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    check(D3D11PhotoRenderer::fitsDefaultResidentBudget(uint32_t(w), uint32_t(h)), "D3D11 small fits default budget");
    check(!D3D11PhotoRenderer::fitsDefaultResidentBudget(16384u, 16384u), "D3D11 oversized exceeds default budget");
    const bool hasNativeGpu = rawlabtest::nativeGpuAvailable();
    D3D11PhotoRenderer d3d;
    if (d3d.isReadyForQuery()) {
        ImageData gpuOut;
        const GpuRenderOutcome outcome = d3d.renderWithOutcome(
            input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), 1u, gpuOut);
        if (hasNativeGpu) {
            check(outcome.succeeded(), "D3D11 local masks render succeeds");
        } else {
            check(outcome.succeeded() ||
                  outcome.fault == GpuBackendFault::NoAdapter ||
                  outcome.fault == GpuBackendFault::GpuDisabled,
                "D3D11 headless VM only skips on NoAdapter/GpuDisabled, never ShaderError/DeviceError");
        }
        if (outcome.succeeded()) {
            compareGpuVsCpu(gpuOut, "D3D11");
        }
    }
#elif defined(SONY2FUJI_ENABLE_GLES)
    check(GlesPhotoRenderer::fitsDefaultResidentBudget(uint32_t(w), uint32_t(h)), "GLES small fits default budget");
    check(!GlesPhotoRenderer::fitsDefaultResidentBudget(16384u, 16384u), "GLES oversized exceeds default budget");
    const bool hasNativeGpu = rawlabtest::nativeGpuAvailable();
    GlesPhotoRenderer gles;
    if (gles.isReadyForQuery()) {
        ImageData gpuOut;
        const GpuRenderOutcome outcome = gles.renderWithOutcome(
            input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), 1u, gpuOut);
        if (hasNativeGpu) {
            check(outcome.succeeded(), "GLES local masks render succeeds");
        } else {
            check(outcome.succeeded() ||
                  outcome.fault == GpuBackendFault::NoAdapter ||
                  outcome.fault == GpuBackendFault::GpuDisabled,
                "GLES headless env only skips on NoAdapter/GpuDisabled, never ShaderError/DeviceError");
        }
        if (outcome.succeeded()) {
            compareGpuVsCpu(gpuOut, "GLES");
        }
    }
#endif
}

void testExtreme16OperatorsAndPipelineGpuParity() {
    using namespace sony2fuji;
    const int w = 96, h = 72;
    ImageData input(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            const float chk = (((x / 3) + (y / 3)) & 1) ? 0.08f : -0.06f;
            float r = std::max(0.005f, 0.05f + 2.4f * u * u + chk);
            float g = std::max(0.005f, 0.06f + 1.8f * v * v - chk);
            float b = std::max(0.005f, 0.04f + 1.6f * (1.0f - u) + 0.5f * v);
            if (x > w * 3 / 4 && y < h / 4) {
                r = 3.2f; g = 2.6f; b = 2.1f;
            }
            input.at(x, y) = RGB(r, g, b);
        }
    }

    auto runSingleOpCase = [&](const char* label, const LocalMaskAdjustments& adj) {
        LocalMaskStackOptions stack;
        LocalMaskLayer l;
        l.id = label;
        l.inverted = true;
        l.adjustments = adj;
        stack.layers.push_back(l);

        RenderParams params;
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Preview;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = stack;

        ImageData cpuImg = input;
        CpuStagePass cpuPass;
        cpuPass.displayInput = true;
        cpuPass.analysisWidth = w;
        cpuPass.analysisHeight = h;
        RenderParams cpuParams = params;
        if (runCpuStageChain(cpuImg, cpuParams, cpuPass) != RenderStatus::Ok) {
            std::cerr << "FAIL: CPU stage failed for " << label << "\n";
            ++gFailures;
            return;
        }

        auto checkOut = [&](const ImageData& gpuImg, const char* backend) {
            int maxDnDiff = 0;
            bool finite = true;
            for (size_t i = 0; i < cpuImg.pixels.size(); ++i) {
                const RGB& g = gpuImg.pixels[i];
                const RGB& c = cpuImg.pixels[i];
                if (!std::isfinite(g.r) || !std::isfinite(g.g) || !std::isfinite(g.b)) {
                    finite = false;
                    break;
                }
                maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.r)) - int(linearToU8(c.r))));
                maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.g)) - int(linearToU8(c.g))));
                maxDnDiff = std::max(maxDnDiff, std::abs(int(linearToU8(g.b)) - int(linearToU8(c.b))));
            }
            if (!finite || maxDnDiff > 2) {
                std::cerr << "FAIL: " << backend << " extreme op [" << label << "] maxDnDiff=" << maxDnDiff
                          << " finite=" << finite << "\n";
                ++gFailures;
            }
        };

#if defined(SONY2FUJI_ENABLE_METAL)
        const PhotoGpuCapabilities caps = queryMetalPhotoCapabilities(uint32_t(w), uint32_t(h));
        if (caps.ready) {
            ImageData gpuOut;
            const GpuRenderOutcome outcome = renderPhotoMetalWithOutcome(
                input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), gpuOut);
            check(outcome.succeeded(), "Metal extreme op render succeeds");
            if (outcome.succeeded()) {
                checkOut(gpuOut, "Metal");
            }
        }
#elif defined(SONY2FUJI_ENABLE_D3D11)
        const bool hasNativeGpu = rawlabtest::nativeGpuAvailable();
        D3D11PhotoRenderer d3d;
        if (d3d.isReadyForQuery()) {
            ImageData gpuOut;
            const GpuRenderOutcome outcome = d3d.renderWithOutcome(
                input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), 1u, gpuOut);
            if (hasNativeGpu) {
                check(outcome.succeeded(), "D3D11 extreme op render succeeds");
            } else {
                check(outcome.succeeded() ||
                      outcome.fault == GpuBackendFault::NoAdapter ||
                      outcome.fault == GpuBackendFault::GpuDisabled,
                    "D3D11 extreme op headless env allows only NoAdapter/GpuDisabled");
            }
            if (outcome.succeeded()) checkOut(gpuOut, "D3D11");
        }
#elif defined(SONY2FUJI_ENABLE_GLES)
        const bool hasNativeGpu = rawlabtest::nativeGpuAvailable();
        GlesPhotoRenderer gles;
        if (gles.isReadyForQuery()) {
            ImageData gpuOut;
            const GpuRenderOutcome outcome = gles.renderWithOutcome(
                input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), 1u, gpuOut);
            if (hasNativeGpu) {
                check(outcome.succeeded(), "GLES extreme op render succeeds");
            } else {
                check(outcome.succeeded() ||
                      outcome.fault == GpuBackendFault::NoAdapter ||
                      outcome.fault == GpuBackendFault::GpuDisabled,
                    "GLES extreme op headless env allows only NoAdapter/GpuDisabled");
            }
            if (outcome.succeeded()) checkOut(gpuOut, "GLES");
        }
#endif
    };

    { LocalMaskAdjustments a; a.exposureEv = 4.0f; runSingleOpCase("ev_+4", a); }
    { LocalMaskAdjustments a; a.exposureEv = -4.0f; runSingleOpCase("ev_-4", a); }
    { LocalMaskAdjustments a; a.temperature = 100.0f; a.tint = 100.0f; runSingleOpCase("wb_+100", a); }
    { LocalMaskAdjustments a; a.temperature = -100.0f; a.tint = -100.0f; runSingleOpCase("wb_-100", a); }
    { LocalMaskAdjustments a; a.highlights = -1.0f; a.shadows = 1.0f; runSingleOpCase("hl-1_sh+1", a); }
    { LocalMaskAdjustments a; a.highlights = 1.0f; a.shadows = -1.0f; runSingleOpCase("hl+1_sh-1", a); }
    { LocalMaskAdjustments a; a.whitePoint = 1.0f; a.blackPoint = -1.0f; runSingleOpCase("wp+1_bp-1", a); }
    { LocalMaskAdjustments a; a.whitePoint = -1.0f; a.blackPoint = 1.0f; runSingleOpCase("wp-1_bp+1", a); }
    { LocalMaskAdjustments a; a.contrast = 1.0f; runSingleOpCase("contrast_+1", a); }
    { LocalMaskAdjustments a; a.contrast = -1.0f; runSingleOpCase("contrast_-1", a); }
    { LocalMaskAdjustments a; a.saturation = 1.0f; a.hueShift = 180.0f; runSingleOpCase("sat+1_hue+180", a); }
    { LocalMaskAdjustments a; a.saturation = -1.0f; a.hueShift = -180.0f; runSingleOpCase("sat-1_hue-180", a); }
    { LocalMaskAdjustments a; a.dehaze = 1.0f; runSingleOpCase("dehaze_+1", a); }
    { LocalMaskAdjustments a; a.dehaze = -1.0f; runSingleOpCase("dehaze_-1", a); }
    { LocalMaskAdjustments a; a.clarity = 1.0f; runSingleOpCase("clarity_+1", a); }
    { LocalMaskAdjustments a; a.clarity = -1.0f; runSingleOpCase("clarity_-1", a); }
    { LocalMaskAdjustments a; a.texture = 1.0f; runSingleOpCase("texture_+1", a); }
    { LocalMaskAdjustments a; a.texture = -1.0f; runSingleOpCase("texture_-1", a); }
    { LocalMaskAdjustments a; a.sharpening = 1.0f; runSingleOpCase("sharpen_+1", a); }
    { LocalMaskAdjustments a; a.sharpening = -1.0f; runSingleOpCase("sharpen_-1", a); }
    { LocalMaskAdjustments a; a.denoise = 1.0f; runSingleOpCase("denoise_1", a); }
    {
        LocalMaskAdjustments a;
        a.toneCurve.mode = ToneCurveMode::Custom;
        a.toneCurve.count = 4;
        a.toneCurve.points[0] = {0.0, 0.05};
        a.toneCurve.points[1] = {0.25, 0.65};
        a.toneCurve.points[2] = {0.75, 0.85};
        a.toneCurve.points[3] = {1.0, 0.95};
        runSingleOpCase("steep_free_curve", a);
    }
    {
        LocalMaskAdjustments a;
        a.exposureEv = 1.5f;
        a.temperature = 65.0f;
        a.tint = -55.0f;
        a.highlights = -1.0f;
        a.shadows = 0.85f;
        a.whitePoint = 0.4f;
        a.blackPoint = -0.35f;
        a.contrast = 0.6f;
        a.hueShift = 135.0f;
        a.saturation = 0.5f;
        a.dehaze = 0.7f;
        a.clarity = 0.8f;
        a.texture = 0.75f;
        a.sharpening = -0.6f;
        a.denoise = 0.8f;
        a.toneCurve.mode = ToneCurveMode::Custom;
        a.toneCurve.count = 3;
        a.toneCurve.points[0] = {0.0, 0.02};
        a.toneCurve.points[1] = {0.4, 0.68};
        a.toneCurve.points[2] = {1.0, 0.98};
        runSingleOpCase("all16_extreme_combo", a);
    }

#if defined(SONY2FUJI_ENABLE_METAL)
    const PhotoGpuCapabilities caps = queryMetalPhotoCapabilities(uint32_t(w), uint32_t(h));
    if (caps.ready) {
        std::vector<uint8_t> dispBuf(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = (size_t(y) * w + x) * 3u;
                dispBuf[i + 0] = uint8_t(std::clamp(30 + x * 2, 0, 255));
                dispBuf[i + 1] = uint8_t(std::clamp(20 + y * 3, 0, 255));
                dispBuf[i + 2] = uint8_t(std::clamp(210 - x * 2, 0, 255));
            }
        }
        const char* fullPipeJson = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.3},
                "tone": {"highlights": -0.35, "shadows": 0.4, "contrast": 1.1, "saturation": 1.08},
                "effects": {"dehaze": 0.25, "clarity": 0.3},
                "color": {"calibration": {"red_hue": 8.0, "blue_saturation": 12.0}},
                "lens_correction": {"distortion": false, "tca": false, "vignetting": false, "defringe_purple_amount": 10.0},
                "local_masks": {
                    "layers": [
                        {
                            "id": "br_ea",
                            "enabled": true,
                            "amount": 90.0,
                            "components": [{
                                "id": "b1",
                                "kind": "brush",
                                "brush": {
                                    "strokes": [{
                                        "radius": 0.28,
                                        "feather": 35.0,
                                        "auto_mask": true,
                                        "points": [{"x": 0.3, "y": 0.4}, {"x": 0.6, "y": 0.6}]
                                    }]
                                }
                            }],
                            "adjustments": {"exposure_ev": 0.6, "clarity": 0.5, "sharpening": -0.5, "denoise": 0.4}
                        }
                    ]
                }
            }
        })json";

        Pipeline cpuPipe, gpuPipe;
        cpuPipe.setGpuConfig(GpuMode::Off);
        gpuPipe.setGpuConfig(GpuMode::Force);
        Pipeline::RenderExecutionOptions ro{};
        ro.inputType = RenderInputType::DisplayBuffer;
        ro.inputPixels = dispBuf.data();
        ro.inputWidth = uint32_t(w);
        ro.inputHeight = uint32_t(h);
        ro.inputPixelFormat = PixelBufferFormat::RGB8;
        ro.inputColorSpace = ColorSpace::sRGB;
        ro.outputTarget = RenderOutputTarget::Buffer;
        ro.outputFormat = RenderOutputFormat::RGB8;
        ro.sizeMode = RenderSizeMode::Native;
        ro.intent = RenderIntent::Preview;

        OwnedPixelBuffer cpuOut, gpuOut;
        check(cpuPipe.renderWithOptions(ro, fullPipeJson, &cpuOut) == RenderStatus::Ok, "Full pipeline CPU render");
        check(gpuPipe.renderWithOptions(ro, fullPipeJson, &gpuOut) == RenderStatus::Ok &&
              gpuPipe.lastBackend() == RenderBackend::Metal, "Full pipeline Metal Force render");
        if (cpuOut.data && gpuOut.data && cpuOut.sizeBytes == gpuOut.sizeBytes) {
            const auto* cB = static_cast<const uint8_t*>(cpuOut.data);
            const auto* gB = static_cast<const uint8_t*>(gpuOut.data);
            int maxDiff = 0;
            for (size_t i = 0; i < cpuOut.sizeBytes; ++i) {
                maxDiff = std::max(maxDiff, std::abs(int(cB[i]) - int(gB[i])));
            }
            std::cout << "Full pipeline Metal Force vs CPU maxDnDiff=" << maxDiff << "\n";
            check(maxDiff <= 2, "Full pipeline Metal Force vs CPU <= 2 DN");
        }

        std::vector<uint8_t> dispBufB(size_t(w) * h * 3u, 200u);
        ro.inputPixels = dispBufB.data();
        ro.intent = RenderIntent::Final;
        OwnedPixelBuffer gpuOutB;
        check(gpuPipe.renderWithOptions(ro, fullPipeJson, &gpuOutB) == RenderStatus::Ok &&
              gpuPipe.lastBackend() == RenderBackend::Metal, "Metal photo switch + Final reclaim succeeds");
        OwnedPixelBuffer cpuOutB;
        check(cpuPipe.renderWithOptions(ro, fullPipeJson, &cpuOutB) == RenderStatus::Ok, "CPU photo B render");
        if (cpuOutB.data && gpuOutB.data && cpuOutB.sizeBytes == gpuOutB.sizeBytes) {
            const auto* cB = static_cast<const uint8_t*>(cpuOutB.data);
            const auto* gB = static_cast<const uint8_t*>(gpuOutB.data);
            int maxDiff = 0;
            for (size_t i = 0; i < cpuOutB.sizeBytes; ++i) {
                maxDiff = std::max(maxDiff, std::abs(int(cB[i]) - int(gB[i])));
            }
            check(maxDiff <= 2, "Metal photo switch matches CPU <= 2 DN");
        }
        ro.intent = RenderIntent::Preview;
        OwnedPixelBuffer gpuOutAfterReclaim;
        check(gpuPipe.renderWithOptions(ro, fullPipeJson, &gpuOutAfterReclaim) == RenderStatus::Ok &&
              gpuPipe.lastBackend() == RenderBackend::Metal, "Metal re-render after workspace reclaim succeeds");

        LocalMaskStackOptions max16;
        for (int li = 0; li < int(kLocalMaskMaxLayers); ++li) {
            LocalMaskLayer l;
            l.id = "m" + std::to_string(li);
            l.adjustments.exposureEv = 0.05f;
            for (int ci = 0; ci < int(kLocalMaskMaxComponentsPerLayer); ++ci) {
                MaskComponent c;
                c.id = "c" + std::to_string(ci);
                c.kind = MaskComponentKind::RadialGradient;
                l.components.push_back(c);
            }
            max16.layers.push_back(l);
        }
        RenderParams maxParams;
        maxParams.inputType = RenderInputType::DisplayBuffer;
        maxParams.outputTarget = RenderOutputTarget::Buffer;
        maxParams.outputFormat = RenderOutputFormat::RGB8;
        maxParams.sizeMode = RenderSizeMode::Native;
        maxParams.intent = RenderIntent::Preview;
        maxParams.displayInput = true;
        maxParams.processingVersion = ProcessingVersion::C5V2;
        maxParams.localMasks = max16;
        ImageData maxGpuOut;
        const GpuRenderOutcome maxOutcome = renderPhotoMetalWithOutcome(
            input, ColorSpace::sRGB, maxParams, uint32_t(w), uint32_t(h), maxGpuOut);
        check(maxOutcome.succeeded(), "Metal 16x16 max-cap stack executes cleanly");

        const char* steepJson = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "local_masks": {
                    "layers": [{
                        "id": "steep",
                        "enabled": true,
                        "inverted": true,
                        "adjustments": {
                            "tone_curve": {"mode": "custom", "points": [[0.0, 0.0], [0.01, 0.5], [1.0, 1.0]]}
                        }
                    }]
                }
            }
        })json";
        Pipeline autoPipe, forcePipe;
        autoPipe.setGpuConfig(GpuMode::Auto);
        forcePipe.setGpuConfig(GpuMode::Force);
        OwnedPixelBuffer autoOut, forceOut;
        check(autoPipe.renderWithOptions(ro, steepJson, &autoOut) == RenderStatus::Ok &&
              autoPipe.lastBackend() == RenderBackend::Cpu, "Auto GPU falls back to CPU on steep local mask curve");
        check(forcePipe.renderWithOptions(ro, steepJson, &forceOut) == RenderStatus::Unsupported,
            "Force GPU explicitly rejects steep local mask curve");

        const char* legacyJson = R"json({
            "schema_version": 20,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {"exposure": {"mode": "preview", "ev": 0.25}, "tone": {"contrast": 1.15}}
        })json";
        const char* disabledJson = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.25},
                "tone": {"contrast": 1.15},
                "local_masks": {
                    "layers": [{"id": "dis", "enabled": false, "inverted": true, "adjustments": {"exposure_ev": 2.0, "clarity": 1.0}}]
                }
            }
        })json";
        OwnedPixelBuffer legM, disM;
        check(gpuPipe.renderWithOptions(ro, legacyJson, &legM) == RenderStatus::Ok, "Metal legacy render");
        check(gpuPipe.renderWithOptions(ro, disabledJson, &disM) == RenderStatus::Ok, "Metal disabled mask render");
        check(legM.sizeBytes == disM.sizeBytes &&
              std::memcmp(legM.data, disM.data, legM.sizeBytes) == 0,
              "Metal disabled mask stack produces 0 DN bit-identical output vs legacy recipe");

        {
            Pipeline::RenderExecutionOptions roiRo = ro;
            roiRo.inputPixels = dispBuf.data();
            roiRo.viewportRoi.enabled = true;
            roiRo.viewportRoi.normX0 = 0.35;
            roiRo.viewportRoi.normY0 = 0.25;
            roiRo.viewportRoi.normX1 = 0.90;
            roiRo.viewportRoi.normY1 = 0.85;
            const char* roiJson = R"json({
                "schema_version": 22,
                "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
                "edits": {
                    "local_masks": {
                        "layers": [{
                            "id": "roi_ea",
                            "enabled": true,
                            "amount": 100.0,
                            "components": [{
                                "id": "b",
                                "kind": "brush",
                                "brush": {"strokes": [{"radius": 0.3, "feather": 25.0, "auto_mask": true, "points": [{"x": 0.2, "y": 0.2}, {"x": 0.7, "y": 0.7}]}]}
                            }],
                            "adjustments": {"exposure_ev": 0.8, "dehaze": 0.3, "clarity": 0.4, "texture": 0.3, "sharpening": 0.4, "denoise": 0.3}
                        }]
                    }
                }
            })json";
            Pipeline rCpu, rGpu;
            rCpu.setGpuConfig(GpuMode::Off);
            rGpu.setGpuConfig(GpuMode::Force);
            OwnedPixelBuffer rCpuOut, rGpuOut;
            check(rCpu.renderWithOptions(roiRo, roiJson, &rCpuOut) == RenderStatus::Ok, "ROI CPU render");
            check(rGpu.renderWithOptions(roiRo, roiJson, &rGpuOut) == RenderStatus::Ok &&
                  rGpu.lastBackend() == RenderBackend::Metal, "ROI Metal Force render");
            if (rCpuOut.data && rGpuOut.data && rCpuOut.sizeBytes == rGpuOut.sizeBytes) {
                const auto* c = static_cast<const uint8_t*>(rCpuOut.data);
                const auto* g = static_cast<const uint8_t*>(rGpuOut.data);
                int maxRoiDiff = 0;
                for (size_t i = 0; i < rCpuOut.sizeBytes; ++i) {
                    maxRoiDiff = std::max(maxRoiDiff, std::abs(int(c[i]) - int(g[i])));
                }
                check(maxRoiDiff <= 2, "Metal Force ViewportROI matches CPU <= 2 DN");
            }
            std::vector<uint8_t> dispBufC(size_t(w) * h * 3u, 0u);
            for (int i = 0; i < w * h; ++i) {
                dispBufC[i * 3 + 0] = 200u; dispBufC[i * 3 + 1] = 30u; dispBufC[i * 3 + 2] = 200u;
            }
            roiRo.inputPixels = dispBufC.data();
            OwnedPixelBuffer rCpuB, rGpuB;
            check(rCpu.renderWithOptions(roiRo, roiJson, &rCpuB) == RenderStatus::Ok, "ROI CPU photo switch");
            check(rGpu.renderWithOptions(roiRo, roiJson, &rGpuB) == RenderStatus::Ok &&
                  rGpu.lastBackend() == RenderBackend::Metal, "ROI Metal Force photo switch");
            if (rCpuB.data && rGpuB.data && rCpuB.sizeBytes == rGpuB.sizeBytes) {
                const auto* c = static_cast<const uint8_t*>(rCpuB.data);
                const auto* g = static_cast<const uint8_t*>(rGpuB.data);
                int maxRoiDiffB = 0;
                for (size_t i = 0; i < rCpuB.sizeBytes; ++i) {
                    maxRoiDiffB = std::max(maxRoiDiffB, std::abs(int(c[i]) - int(g[i])));
                }
                check(maxRoiDiffB <= 2, "Metal Force ViewportROI photo switch matches CPU <= 2 DN");
            }
        }
        {
            const int w = 48, h = 36;
            std::vector<uint8_t> dispBuf(size_t(w) * h * 3u);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const size_t idx = (size_t(y) * w + x) * 3u;
                    dispBuf[idx + 0] = static_cast<uint8_t>(20 + (x * 210) / (w - 1));
                    dispBuf[idx + 1] = static_cast<uint8_t>(25 + (y * 200) / (h - 1));
                    dispBuf[idx + 2] = static_cast<uint8_t>(40 + ((x + y) * 180) / (w + h - 2));
                }
            }
            Pipeline::RenderExecutionOptions lmRo;
            lmRo.inputType = RenderInputType::DisplayBuffer;
            lmRo.inputPixels = dispBuf.data();
            lmRo.inputWidth = w;
            lmRo.inputHeight = h;
            lmRo.inputPixelFormat = PixelBufferFormat::RGB8;
            lmRo.inputColorSpace = ColorSpace::sRGB;
            lmRo.inputIsLinear = false;
            lmRo.intent = RenderIntent::Final;
            lmRo.sizeMode = RenderSizeMode::Native;
            lmRo.outputTarget = RenderOutputTarget::Buffer;
            lmRo.outputFormat = RenderOutputFormat::RGB8;
            auto makeMaskJson = [](int pv) {
                return std::string(R"json({
                    "schema_version": 22,
                    "processing": {"family": "rawlab", "version": )json") + std::to_string(pv) + R"json(, "quality": "standard"},
                    "edits": {
                        "local_masks": {
                            "layers": [{
                                "id": "v5_c",
                                "enabled": true,
                                "amount": 100.0,
                                "components": [{
                                    "id": "lin",
                                    "kind": "linear_gradient",
                                    "linear": {"start": {"x": 0.0, "y": 0.0}, "end": {"x": 1.0, "y": 1.0}, "feather": 80.0}
                                }],
                                "adjustments": {"contrast": 0.65}
                            }]
                        }
                    }
                })json";
            };
            Pipeline cpuV4, cpuV5, gpuV5;
            cpuV4.setGpuConfig(GpuMode::Off);
            cpuV5.setGpuConfig(GpuMode::Off);
            gpuV5.setGpuConfig(GpuMode::Force);
            OwnedPixelBuffer outCpuV4, outCpuV5, outGpuV5;
            const std::string j4 = makeMaskJson(4);
            const std::string j5 = makeMaskJson(5);
            check(cpuV4.renderWithOptions(lmRo, j4.c_str(), &outCpuV4) == RenderStatus::Ok, "v4 local mask contrast CPU");
            check(cpuV5.renderWithOptions(lmRo, j5.c_str(), &outCpuV5) == RenderStatus::Ok, "v5 local mask contrast CPU");
            check(gpuV5.renderWithOptions(lmRo, j5.c_str(), &outGpuV5) == RenderStatus::Ok &&
                  gpuV5.lastBackend() == RenderBackend::Metal, "v5 local mask contrast Metal Force");
            if (outCpuV4.data && outCpuV5.data && outGpuV5.data &&
                outCpuV4.sizeBytes == outCpuV5.sizeBytes && outCpuV5.sizeBytes == outGpuV5.sizeBytes) {
                const auto* p4 = static_cast<const uint8_t*>(outCpuV4.data);
                const auto* p5c = static_cast<const uint8_t*>(outCpuV5.data);
                const auto* p5g = static_cast<const uint8_t*>(outGpuV5.data);
                int maxV4V5 = 0, maxGpuDiff = 0;
                for (size_t i = 0; i < outCpuV5.sizeBytes; ++i) {
                    maxV4V5 = std::max(maxV4V5, std::abs(int(p4[i]) - int(p5c[i])));
                    maxGpuDiff = std::max(maxGpuDiff, std::abs(int(p5c[i]) - int(p5g[i])));
                }
                check(maxV4V5 >= 4, "v5 local mask contrast differs from v4");
                check(maxGpuDiff <= 2, "Metal Force v5 local mask contrast matches CPU <= 2 DN");
            }
        }
    }
#endif
}

}

int main() {
    testDescriptorPackingAndMaxCapBudget();
    testGpuCurveGatingAndSupportsQuery();
    testResidentParityAndBypass();
    testExtreme16OperatorsAndPipelineGpuParity();
    if (gFailures != 0) {
        std::cerr << gFailures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: local_masks_gpu_tests\n";
    return 0;
}
