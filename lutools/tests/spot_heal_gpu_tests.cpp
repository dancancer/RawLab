#include "test_harness.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_spot_heal.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/recipe/render_params.h"
#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"

#if defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/d3d11/d3d11_photo.h"
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

using rawlab::test::require;

sony2fuji::ImageData makePatternImage(int w, int h) {
    sony2fuji::ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float v = (y + 0.5f) / static_cast<float>(h);
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / static_cast<float>(w);
            float r = 0.15f + 0.35f * u + 0.08f * std::sin(u * 25.0f);
            float g = 0.18f + 0.30f * v + 0.06f * std::cos(v * 21.0f);
            float b = 0.22f + 0.25f * (1.0f - u);
            const float dx = u - 0.5f;
            const float dy = v - 0.5f;
            if (dx * dx + dy * dy < 0.0020f) {
                r = 0.92f;
                g = 0.10f;
                b = 0.12f;
            }
            if (u < 0.22f && v < 0.22f) {
                r = 0.12f;
                g = 0.78f;
                b = 0.22f;
            }
            img.pixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                sony2fuji::RGB(r, g, b);
        }
    }
    return img;
}

int maxRgb8Diff(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    require(a.width == b.width && a.height == b.height, "Image dims mismatch", __FILE__, __LINE__);
    int maxDiff = 0;
    auto q = [](float v) -> int {
        return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
    };
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].r) - q(b.pixels[i].r)));
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].g) - q(b.pixels[i].g)));
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].b) - q(b.pixels[i].b)));
    }
    return maxDiff;
}

sony2fuji::SpotHealOptions makeMixedSpotHeal() {
    sony2fuji::SpotHealOptions opts;
    sony2fuji::SpotHealItem i0;
    i0.id = "heal-circle";
    i0.mode = sony2fuji::SpotHealMode::Heal;
    i0.shape = sony2fuji::SpotHealShape::Circle;
    i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    i0.radius = 0.05f;
    i0.feather = 45.0f;
    i0.opacity = 100.0f;
    i0.target = {0.50f, 0.50f};
    i0.source = {0.15f, 0.15f};
    opts.items.push_back(i0);

    sony2fuji::SpotHealItem i1;
    i1.id = "clone-stroke";
    i1.mode = sony2fuji::SpotHealMode::Clone;
    i1.shape = sony2fuji::SpotHealShape::Stroke;
    i1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    i1.radius = 0.03f;
    i1.feather = 30.0f;
    i1.opacity = 90.0f;
    i1.target = {0.72f, 0.72f};
    i1.source = {0.15f, 0.15f};
    i1.points = {{0.68f, 0.72f}, {0.72f, 0.72f}, {0.76f, 0.74f}};
    opts.items.push_back(i1);

    sony2fuji::SpotHealItem i2;
    i2.id = "auto-heal";
    i2.mode = sony2fuji::SpotHealMode::Heal;
    i2.shape = sony2fuji::SpotHealShape::Circle;
    i2.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
    i2.radius = 0.04f;
    i2.feather = 50.0f;
    i2.opacity = 100.0f;
    i2.target = {0.35f, 0.70f};
    opts.items.push_back(i2);
    return opts;
}

void testDescriptorPackingAndBudgetCap() {
    sony2fuji::SpotHealOptions maxOpts;
    for (size_t i = 0; i < 32; ++i) {
        sony2fuji::SpotHealItem s;
        s.id = "max-stroke-" + std::to_string(i);
        s.shape = sony2fuji::SpotHealShape::Stroke;
        s.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        s.radius = 0.02f;
        s.target = {0.5f, 0.5f};
        s.source = {0.2f, 0.2f};
        for (size_t p = 0; p < sony2fuji::kSpotHealMaxPointsPerStroke; ++p) {
            s.points.push_back({0.2f + 0.5f * static_cast<float>(p) / 256.0f, 0.1f + 0.025f * static_cast<float>(i)});
        }
        maxOpts.items.push_back(s);
    }
    while (maxOpts.items.size() < sony2fuji::kSpotHealMaxItems) {
        sony2fuji::SpotHealItem c;
        c.id = "max-c-" + std::to_string(maxOpts.items.size());
        c.radius = 0.01f;
        c.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        c.target = {0.3f, 0.3f};
        c.source = {0.7f, 0.7f};
        maxOpts.items.push_back(c);
    }
    require(maxOpts.valid(), "Max SpotHeal payload valid", __FILE__, __LINE__);

    std::vector<sony2fuji::ResolvedSpotHealItem> resolved;
    sony2fuji::resolveSpotHealSources(sony2fuji::ImageData{}, maxOpts, sony2fuji::SubRectMap{}, resolved);
    const auto packed = sony2fuji::packSpotHealGpuDescriptor(
        1024u, 768u, sony2fuji::SubRectMap{}, maxOpts, resolved, nullptr);
    require(packed.valid && packed.items.size() == sony2fuji::kSpotHealMaxItems,
        "Packed 128 SpotHeal items cleanly", __FILE__, __LINE__);
    require(packed.descWords.size() * sizeof(uint32_t) < 512u * 1024u,
        "Max SpotHeal GPU descriptor stays well under 8 MiB", __FILE__, __LINE__);
}

void testPipelineQueryResidentGate() {
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Auto);
    const char* editJson = R"json({
        "schema_version": 22,
        "edits": {
            "spot_heal": {
                "items": [{
                    "id": "q-spot",
                    "mode": "heal",
                    "shape": "circle",
                    "source_mode": "manual",
                    "target": {"x": 0.5, "y": 0.5},
                    "source": {"x": 0.2, "y": 0.2},
                    "radius": 0.05,
                    "feather": 50.0,
                    "opacity": 100.0,
                    "enabled": true
                }]
            }
        }
    })json";

    // Oversized image beyond any GPU single-buffer resident budget must report supported=false cleanly
    sony2fuji::Pipeline::FastFullResGpuQuery oversized;
    oversized.inputType = sony2fuji::RenderInputType::Raw;
    oversized.inputWidth = 32768u;
    oversized.inputHeight = 32768u;
    bool supported = true;
    require(pipe.supportsFastFullResGpu(oversized, editJson, supported) == sony2fuji::RenderStatus::Ok,
        "supportsFastFullResGpu query succeeds", __FILE__, __LINE__);
    require(!supported, "32768x32768 exceeds resident Spot Heal budget -> supported=false", __FILE__, __LINE__);
}

void testMetalParityIfAvailable() {
#if defined(SONY2FUJI_ENABLE_METAL)
    const auto caps = sony2fuji::queryMetalPhotoCapabilities(256u, 192u);
    if (!caps.ready) {
        return;
    }
    require(caps.fitsResidentFullRes, "256x192 fits Metal resident budget", __FILE__, __LINE__);

    const int W = 256;
    const int H = 192;
    const auto input = makePatternImage(W, H);
    const auto sh = makeMixedSpotHeal();

    std::vector<uint8_t> rgb8(input.pixels.size() * 3u);
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        rgb8[i * 3u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].r * 255.0f), 0l, 255l));
        rgb8[i * 3u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].g * 255.0f), 0l, 255l));
        rgb8[i * 3u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].b * 255.0f), 0l, 255l));
    }

    auto runPipeline = [&](sony2fuji::GpuMode mode, bool displayInput, bool basicTone, bool releaseAfter) {
        sony2fuji::CanonicalEditState state;
        state.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        state.spotHeal = sh;
        state.exposureEv = 0.35f;
        state.temperatureKelvin = 5600.0f;
        if (basicTone) {
            state.highlights = -0.35f;
            state.shadows = 0.45f;
        }
        state.calibration.redHue = 12.0f;
        state.calibration.blueSaturation = 15.0f;
        state.defringe.purpleAmount = 4.0f;
        state.atmosphere.dehaze = 0.25f;

        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(mode);
        require(pipe.applyEditState(state) == sony2fuji::RenderStatus::Ok, "applyEditState failed", __FILE__, __LINE__);

        sony2fuji::RenderParams rp = state.toRenderParams();
        rp.inputType = displayInput ? sony2fuji::RenderInputType::DisplayBuffer : sony2fuji::RenderInputType::Buffer;
        rp.inputPixels = rgb8.data();
        rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        rp.inputIsLinear = false;
        rp.inputWidth = static_cast<uint32_t>(W);
        rp.inputHeight = static_cast<uint32_t>(H);
        rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        rp.intent = sony2fuji::RenderIntent::Final;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

        sony2fuji::ImageData out;
        const auto st = pipe.processToImageData(rp, out);
        require(st == sony2fuji::RenderStatus::Ok, "Pipeline processToImageData succeeded", __FILE__, __LINE__);
        if (mode == sony2fuji::GpuMode::Force) {
            require(pipe.lastBackend() == sony2fuji::RenderBackend::Metal,
                "Force mode ran on Metal", __FILE__, __LINE__);
        }
        if (releaseAfter) {
            pipe.releaseCaches();
            require(pipe.metalWorkspaceBytes() == 0u,
                "releaseCaches reclaimed Metal SpotHeal workspace buffers", __FILE__, __LINE__);
            sony2fuji::ImageData out2;
            require(pipe.processToImageData(rp, out2) == sony2fuji::RenderStatus::Ok,
                "Re-render after releaseCaches succeeded cleanly", __FILE__, __LINE__);
            require(maxRgb8Diff(out, out2) == 0,
                "Re-render after releaseCaches matches exactly", __FILE__, __LINE__);
        }
        return out;
    };

    const auto cpuBuffer = runPipeline(sony2fuji::GpuMode::Off, false, true, false);
    const auto metalBuffer = runPipeline(sony2fuji::GpuMode::Force, false, true, true);
    const int bufDiff = maxRgb8Diff(cpuBuffer, metalBuffer);
    if (bufDiff > 2) {
        int worstX = 0, worstY = 0;
        int worstDiff = -1;
        auto q = [](float v) -> int {
            return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
        };
        auto fmtPx = [&](const sony2fuji::ImageData& img, int x, int y) {
            const auto& p = img.at(x, y);
            return "[" + std::to_string(q(p.r)) + "," + std::to_string(q(p.g)) + "," + std::to_string(q(p.b)) + "]";
        };
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const auto& a = cpuBuffer.at(x, y);
                const auto& b = metalBuffer.at(x, y);
                const int d = std::max({std::abs(q(a.r) - q(b.r)), std::abs(q(a.g) - q(b.g)), std::abs(q(a.b) - q(b.b))});
                if (d > worstDiff) {
                    worstDiff = d;
                    worstX = x;
                    worstY = y;
                }
            }
        }
        auto runSpotOnlyDiag = [&](bool singleItem) {
            sony2fuji::CanonicalEditState s;
            s.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
            s.spotHeal = sh;
            if (singleItem) s.spotHeal.items.resize(1);
            auto eval = [&](sony2fuji::GpuMode mode, sony2fuji::ImageData& out) {
                sony2fuji::Pipeline p;
                p.setGpuConfig(mode);
                if (p.applyEditState(s) != sony2fuji::RenderStatus::Ok) return false;
                sony2fuji::RenderParams rp = s.toRenderParams();
                rp.inputType = sony2fuji::RenderInputType::Buffer;
                rp.inputPixels = rgb8.data();
                rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
                rp.inputIsLinear = false;
                rp.inputWidth = static_cast<uint32_t>(W);
                rp.inputHeight = static_cast<uint32_t>(H);
                rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
                rp.intent = sony2fuji::RenderIntent::Final;
                rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
                rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
                return p.processToImageData(rp, out) == sony2fuji::RenderStatus::Ok;
            };
            sony2fuji::ImageData cImg, mImg;
            if (!eval(sony2fuji::GpuMode::Off, cImg) || !eval(sony2fuji::GpuMode::Force, mImg)) {
                return std::string("err");
            }
            int wx = 0, wy = 0, wd = -1;
            for (int y = 0; y < H; ++y) {
                for (int x = 0; x < W; ++x) {
                    const auto& a = cImg.at(x, y);
                    const auto& b = mImg.at(x, y);
                    const int d = std::max({std::abs(q(a.r) - q(b.r)), std::abs(q(a.g) - q(b.g)), std::abs(q(a.b) - q(b.b))});
                    if (d > wd) { wd = d; wx = x; wy = y; }
                }
            }
            return std::to_string(wd) + "@(" + std::to_string(wx) + "," + std::to_string(wy) + ")";
        };
        require(false,
            "Buffer SpotHeal+Calib+BasicToneV3+Defringe+Dehaze CPU vs Metal <= 2 DN (got " +
            std::to_string(bufDiff) + " at (" + std::to_string(worstX) + "," + std::to_string(worstY) +
            ") cpu=" + fmtPx(cpuBuffer, worstX, worstY) + " metal=" + fmtPx(metalBuffer, worstX, worstY) +
            " spotOnly1=" + runSpotOnlyDiag(true) +
            " spotOnly3=" + runSpotOnlyDiag(false) +
            " p124_103=" + fmtPx(cpuBuffer, 124, 103) + "/" + fmtPx(metalBuffer, 124, 103) +
            " p126_106=" + fmtPx(cpuBuffer, 126, 106) + "/" + fmtPx(metalBuffer, 126, 106) +
            " p127_106=" + fmtPx(cpuBuffer, 127, 106) + "/" + fmtPx(metalBuffer, 127, 106) +
            " p128_96=" + fmtPx(cpuBuffer, 128, 96) + "/" + fmtPx(metalBuffer, 128, 96) +
            " p132_96=" + fmtPx(cpuBuffer, 132, 96) + "/" + fmtPx(metalBuffer, 132, 96) + ")",
            __FILE__, __LINE__);
    }

    const auto cpuDisplay = runPipeline(sony2fuji::GpuMode::Off, true, true, false);
    const auto metalDisplay = runPipeline(sony2fuji::GpuMode::Force, true, true, false);
    const int dispDiff = maxRgb8Diff(cpuDisplay, metalDisplay);
    require(dispDiff <= 2,
        "DisplayBuffer SpotHeal+Calib+BasicToneV3+Defringe+Dehaze CPU vs Metal <= 2 DN (got " +
        std::to_string(dispDiff) + ")", __FILE__, __LINE__);

    // Direct distant-ROI aux patch test comparing CPU applySpotHeal vs Metal renderPhotoMetalWithOutcome
    {
        sony2fuji::SpotHealOptions roiSh;
        sony2fuji::SpotHealItem it;
        it.id = "roi-metal";
        it.mode = sony2fuji::SpotHealMode::Heal;
        it.shape = sony2fuji::SpotHealShape::Circle;
        it.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        it.radius = 0.08f;
        it.feather = 35.0f;
        it.opacity = 100.0f;
        it.target = {0.85f, 0.85f};
        it.source = {0.15f, 0.15f};
        roiSh.items.push_back(it);

        std::vector<sony2fuji::ResolvedSpotHealItem> res;
        sony2fuji::resolveSpotHealSources(input, roiSh, sony2fuji::SubRectMap{}, res);

        const sony2fuji::SubRectMap roiMap{W, H, 192.0, 144.0, 64.0, 48.0};
        sony2fuji::ImageData tile(64, 48);
        for (int y = 0; y < 48; ++y) {
            for (int x = 0; x < 64; ++x) {
                tile.at(x, y) = input.at(192 + x, 144 + y);
            }
        }
        auto auxSet = std::make_shared<sony2fuji::SpotHealAuxPatchSet>();
        sony2fuji::SpotHealAuxPatch aux;
        aux.normX0 = 0.0f;
        aux.normY0 = 0.0f;
        aux.normX1 = 0.4f;
        aux.normY1 = 0.4f;
        aux.width = static_cast<int>(std::lround(0.4f * W));
        aux.height = static_cast<int>(std::lround(0.4f * H));
        aux.pixels.resize(static_cast<size_t>(aux.width) * static_cast<size_t>(aux.height));
        for (int y = 0; y < aux.height; ++y) {
            for (int x = 0; x < aux.width; ++x) {
                aux.pixels[static_cast<size_t>(y) * aux.width + x] = input.at(x, y);
            }
        }
        auxSet->patches.push_back(std::move(aux));

        sony2fuji::ImageData cpuTile = tile;
        sony2fuji::applySpotHeal(cpuTile, roiSh, roiMap, &res, auxSet.get());

        sony2fuji::RenderParams gp;
        gp.inputType = sony2fuji::RenderInputType::Buffer;
        gp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        gp.inputIsLinear = true;
        gp.displayInput = true;
        gp.preserveSourceResolution = true;
        gp.roiMap = roiMap;
        gp.spotHeal = roiSh;
        gp.resolvedSpotHeal = std::make_shared<std::vector<sony2fuji::ResolvedSpotHealItem>>(res);
        gp.spotHealAuxPatches = auxSet;
        sony2fuji::ImageData gpuTile;
        const auto mOut = sony2fuji::renderPhotoMetalWithOutcome(tile, sony2fuji::ColorSpace::sRGB, gp, 64u, 48u, gpuTile);
        require(mOut.succeeded(), "Metal ROI SpotHeal aux patch render succeeded", __FILE__, __LINE__);
        for (auto& px : cpuTile.pixels) {
            auto srgbEnc = [](float c) {
                c = std::clamp(c, 0.0f, 1.0f);
                return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
            };
            px.r = srgbEnc(px.r);
            px.g = srgbEnc(px.g);
            px.b = srgbEnc(px.b);
        }
        require(maxRgb8Diff(cpuTile, gpuTile) <= 2,
            "Distant ROI aux patch CPU vs Metal parity <= 2 DN", __FILE__, __LINE__);
    }
#endif
}

void testMetalPingPongStageOrderRoiAndLifecycle() {
#if defined(SONY2FUJI_ENABLE_METAL)
    const auto caps = sony2fuji::queryMetalPhotoCapabilities(512u, 384u);
    if (!caps.ready) {
        return;
    }

    const int W = 256;
    const int H = 192;
    const auto input = makePatternImage(W, H);
    std::vector<uint8_t> rgb8(input.pixels.size() * 3u);
    for (size_t i = 0; i < input.pixels.size(); ++i) {
        rgb8[i * 3u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].r * 255.0f), 0l, 255l));
        rgb8[i * 3u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].g * 255.0f), 0l, 255l));
        rgb8[i * 3u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(input.pixels[i].b * 255.0f), 0l, 255l));
    }

    auto makePingPongSpotHeal = [](size_t count) {
        sony2fuji::SpotHealOptions opts;
        for (size_t i = 0; i < count; ++i) {
            sony2fuji::SpotHealItem it;
            it.id = "pp-" + std::to_string(i);
            it.mode = (i % 2u == 0u) ? sony2fuji::SpotHealMode::Heal : sony2fuji::SpotHealMode::Clone;
            it.shape = (i % 3u == 1u) ? sony2fuji::SpotHealShape::Stroke : sony2fuji::SpotHealShape::Circle;
            it.sourceMode = (i % 4u == 3u) ? sony2fuji::SpotHealSourceMode::Auto : sony2fuji::SpotHealSourceMode::Manual;
            it.radius = 0.03f;
            it.feather = 35.0f;
            it.opacity = (i % 5u == 0u) ? 85.0f : 100.0f;
            // Deliberately create overlapping chains and disjoint regions
            const float tx = (i < 4u) ? (0.46f + 0.02f * static_cast<float>(i)) : (0.15f + 0.055f * static_cast<float>(i % 13u));
            const float ty = (i < 4u) ? (0.48f + 0.01f * static_cast<float>(i)) : (0.15f + 0.07f * static_cast<float>((i / 13u) % 10u));
            it.target = {std::clamp(tx, 0.08f, 0.92f), std::clamp(ty, 0.08f, 0.92f)};
            it.source = {std::clamp(0.14f + 0.03f * static_cast<float>(i % 5u), 0.08f, 0.92f),
                         std::clamp(0.14f + 0.03f * static_cast<float>((i / 5u) % 5u), 0.08f, 0.92f)};
            if (it.shape == sony2fuji::SpotHealShape::Stroke) {
                it.points = {
                    {std::clamp(it.target.x - 0.02f, 0.05f, 0.95f), it.target.y},
                    it.target,
                    {std::clamp(it.target.x + 0.02f, 0.05f, 0.95f), std::clamp(it.target.y + 0.015f, 0.05f, 0.95f)}
                };
            }
            opts.items.push_back(std::move(it));
        }
        return opts;
    };

    // 1. Sequential multi-item ping-pong parity: count = 1, 2, 16, 128 on CPU vs Metal Force
    for (size_t count : {size_t(1), size_t(2), size_t(16), size_t(128)}) {
        sony2fuji::CanonicalEditState st;
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        st.spotHeal = makePingPongSpotHeal(count);
        st.exposureEv = 0.20f;
        st.highlights = -0.30f;
        st.shadows = 0.40f;
        st.calibration.redHue = 14.0f;
        st.calibration.blueSaturation = 16.0f;
        st.toneCurve = {sony2fuji::ToneCurveMode::Custom, 4, {
            {{0.0, 0.0}, {0.25, 0.16}, {0.65, 0.78}, {1.0, 1.0}}
        }};
        st.parametricCurve = {15.0f, -10.0f, 18.0f, -8.0f, 0.25f, 0.50f, 0.75f};

        auto runMode = [&](sony2fuji::GpuMode mode, bool displayInput) {
            sony2fuji::Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "applyEditState ping-pong", __FILE__, __LINE__);
            sony2fuji::RenderParams rp = st.toRenderParams();
            rp.inputType = displayInput ? sony2fuji::RenderInputType::DisplayBuffer : sony2fuji::RenderInputType::Buffer;
            rp.inputPixels = rgb8.data();
            rp.inputWidth = static_cast<uint32_t>(W);
            rp.inputHeight = static_cast<uint32_t>(H);
            rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            rp.inputIsLinear = false;
            rp.intent = sony2fuji::RenderIntent::Final;
            rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            sony2fuji::ImageData out;
            require(pipe.processToImageData(rp, out) == sony2fuji::RenderStatus::Ok, "ping-pong render", __FILE__, __LINE__);
            if (mode == sony2fuji::GpuMode::Force) {
                require(pipe.lastBackend() == sony2fuji::RenderBackend::Metal, "Force mode ran on Metal", __FILE__, __LINE__);
            }
            return out;
        };

        const auto cpuBuf = runMode(sony2fuji::GpuMode::Off, false);
        const auto mtlBuf = runMode(sony2fuji::GpuMode::Force, false);
        const int bufDiff = maxRgb8Diff(cpuBuf, mtlBuf);
        require(bufDiff <= 2,
            "Ping-pong Buffer CPU vs Metal count=" + std::to_string(count) + " <= 2 DN (got " + std::to_string(bufDiff) + ")",
            __FILE__, __LINE__);

        const auto cpuDisp = runMode(sony2fuji::GpuMode::Off, true);
        const auto mtlDisp = runMode(sony2fuji::GpuMode::Force, true);
        const int dispDiff = maxRgb8Diff(cpuDisp, mtlDisp);
        require(dispDiff <= 2,
            "Ping-pong DisplayBuffer CPU vs Metal count=" + std::to_string(count) + " <= 2 DN (got " + std::to_string(dispDiff) + ")",
            __FILE__, __LINE__);
    }

    // 2. Full-pipeline ViewportROI on Metal (Force) with DisplayBuffer + distant auxPatchSet + Calibration + BasicToneV3 + ToneCurve
    {
        const int RW = 640;
        const int RH = 480;
        const auto roiSrc = makePatternImage(RW, RH);
        std::vector<uint8_t> roiRgb8(roiSrc.pixels.size() * 3u);
        for (size_t i = 0; i < roiSrc.pixels.size(); ++i) {
            roiRgb8[i * 3u + 0u] = static_cast<uint8_t>(std::clamp(std::lround(roiSrc.pixels[i].r * 255.0f), 0l, 255l));
            roiRgb8[i * 3u + 1u] = static_cast<uint8_t>(std::clamp(std::lround(roiSrc.pixels[i].g * 255.0f), 0l, 255l));
            roiRgb8[i * 3u + 2u] = static_cast<uint8_t>(std::clamp(std::lround(roiSrc.pixels[i].b * 255.0f), 0l, 255l));
        }

        sony2fuji::CanonicalEditState st;
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        st.highlights = -0.45f;
        st.shadows = 0.55f;
        st.calibration.redHue = 16.0f;
        st.calibration.blueHue = -14.0f;
        st.toneCurve = {sony2fuji::ToneCurveMode::Custom, 3, {{{0.0, 0.0}, {0.5, 0.62}, {1.0, 1.0}}}};

        sony2fuji::SpotHealItem d0;
        d0.id = "roi-distant-heal";
        d0.mode = sony2fuji::SpotHealMode::Heal;
        d0.shape = sony2fuji::SpotHealShape::Circle;
        d0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        d0.radius = 0.04f;
        d0.feather = 35.0f;
        d0.target = {0.86f, 0.86f};
        d0.source = {0.12f, 0.12f}; // green corner far outside ROI
        st.spotHeal.items.push_back(d0);

        sony2fuji::SpotHealItem d1;
        d1.id = "roi-distant-clone-stroke";
        d1.mode = sony2fuji::SpotHealMode::Clone;
        d1.shape = sony2fuji::SpotHealShape::Stroke;
        d1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        d1.radius = 0.025f;
        d1.feather = 20.0f;
        d1.target = {0.82f, 0.78f};
        d1.source = {0.10f, 0.10f};
        d1.points = {{0.80f, 0.78f}, {0.84f, 0.79f}, {0.88f, 0.80f}};
        st.spotHeal.items.push_back(d1);

        auto renderRoiAndFull = [&](sony2fuji::GpuMode mode, sony2fuji::ImageData& outFull, sony2fuji::ImageData& outRoi,
                                    sony2fuji::Pipeline::ViewportRoiResult& outMeta) {
            sony2fuji::Pipeline pipe;
            pipe.setGpuConfig(mode);
            require(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "applyEditState ROI GPU", __FILE__, __LINE__);
            sony2fuji::RenderParams rp = st.toRenderParams();
            rp.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            rp.inputPixels = roiRgb8.data();
            rp.inputWidth = static_cast<uint32_t>(RW);
            rp.inputHeight = static_cast<uint32_t>(RH);
            rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            rp.inputIsLinear = false;
            rp.intent = sony2fuji::RenderIntent::Final;
            rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            require(pipe.processToImageData(rp, outFull) == sony2fuji::RenderStatus::Ok, "Full GPU render", __FILE__, __LINE__);

            sony2fuji::Pipeline::ViewportRoiConfig roi{};
            roi.enabled = true;
            roi.normX0 = 0.75;
            roi.normY0 = 0.75;
            roi.normX1 = 1.0;
            roi.normY1 = 1.0;
            require(pipe.setViewportRoi(roi) == sony2fuji::RenderStatus::Ok, "setViewportRoi GPU", __FILE__, __LINE__);
            rp.intent = sony2fuji::RenderIntent::Preview;
            sony2fuji::OwnedPixelBuffer pb;
            require(pipe.process(rp, &pb) == sony2fuji::RenderStatus::Ok, "ROI GPU render", __FILE__, __LINE__);
            if (mode == sony2fuji::GpuMode::Force) {
                require(pipe.lastBackend() == sony2fuji::RenderBackend::Metal, "ROI Force ran on Metal", __FILE__, __LINE__);
            }
            outMeta = pipe.viewportRoiResult();
            outRoi = sony2fuji::ImageData(static_cast<int>(pb.width), static_cast<int>(pb.height));
            const auto* bytes = static_cast<const uint8_t*>(pb.data);
            for (uint32_t y = 0; y < pb.height; ++y) {
                for (uint32_t x = 0; x < pb.width; ++x) {
                    const size_t idx = static_cast<size_t>(y) * pb.strideBytes + static_cast<size_t>(x) * 3u;
                    outRoi.at(static_cast<int>(x), static_cast<int>(y)) =
                        sony2fuji::RGB(bytes[idx] / 255.0f, bytes[idx + 1] / 255.0f, bytes[idx + 2] / 255.0f);
                }
            }
        };

        sony2fuji::ImageData cpuFull, cpuRoi, mtlFull, mtlRoi;
        sony2fuji::Pipeline::ViewportRoiResult cpuMeta{}, mtlMeta{};
        renderRoiAndFull(sony2fuji::GpuMode::Off, cpuFull, cpuRoi, cpuMeta);
        renderRoiAndFull(sony2fuji::GpuMode::Force, mtlFull, mtlRoi, mtlMeta);

        const int roiCpuVsMtl = maxRgb8Diff(cpuRoi, mtlRoi);
        require(roiCpuVsMtl <= 2,
            "Metal ViewportROI + distant auxPatches + Calibration + BasicToneV3 + ToneCurve <= 2 DN vs CPU (got " +
            std::to_string(roiCpuVsMtl) + ")", __FILE__, __LINE__);

        int mtlRoiVsFull = 0;
        auto q = [](float v) { return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l)); };
        for (int y = 0; y < mtlRoi.height; ++y) {
            for (int x = 0; x < mtlRoi.width; ++x) {
                const auto& rp = mtlRoi.at(x, y);
                const auto& fp = mtlFull.at(static_cast<int>(mtlMeta.nativeX0) + x, static_cast<int>(mtlMeta.nativeY0) + y);
                mtlRoiVsFull = std::max(mtlRoiVsFull, std::abs(q(rp.r) - q(fp.r)));
                mtlRoiVsFull = std::max(mtlRoiVsFull, std::abs(q(rp.g) - q(fp.g)));
                mtlRoiVsFull = std::max(mtlRoiVsFull, std::abs(q(rp.b) - q(fp.b)));
            }
        }
        require(mtlRoiVsFull <= 2,
            "Metal ViewportROI matches Metal Full Export <= 2 DN (got " + std::to_string(mtlRoiVsFull) + ")",
            __FILE__, __LINE__);
    }

    // 3. Metal DisplayBuffer photo switch (same dims, different content) + Dehaze + BasicToneV3 + Auto SpotHeal
    {
        const int SW = 128, SH = 96;
        std::vector<uint8_t> p1(static_cast<size_t>(SW) * SH * 3u);
        std::vector<uint8_t> p2(static_cast<size_t>(SW) * SH * 3u);
        for (int y = 0; y < SH; ++y) {
            for (int x = 0; x < SW; ++x) {
                const float u = (x + 0.5f) / SW;
                const float v = (y + 0.5f) / SH;
                const bool center = std::abs(u - 0.5f) < 0.04f && std::abs(v - 0.5f) < 0.04f;
                const size_t idx = (static_cast<size_t>(y) * SW + x) * 3u;
                // Photo 1: bright gray surround with red center
                p1[idx + 0] = center ? 245 : 70;
                p1[idx + 1] = center ? 15 : 70;
                p1[idx + 2] = center ? 15 : 70;
                // Photo 2: yellow surround with blue center
                p2[idx + 0] = center ? 15 : 220;
                p2[idx + 1] = center ? 15 : 220;
                p2[idx + 2] = center ? 245 : 35;
            }
        }
        sony2fuji::CanonicalEditState swState;
        swState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        swState.highlights = -0.25f;
        swState.shadows = 0.35f;
        swState.atmosphere.dehaze = 0.25f;
        sony2fuji::SpotHealItem aIt;
        aIt.id = "mtl-switch-auto";
        aIt.mode = sony2fuji::SpotHealMode::Clone;
        aIt.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
        aIt.radius = 0.05f;
        aIt.feather = 0.0f;
        aIt.target = {0.50f, 0.50f};
        swState.spotHeal.items.push_back(aIt);

        sony2fuji::Pipeline mtlPipe;
        mtlPipe.setGpuConfig(sony2fuji::GpuMode::Force);
        require(mtlPipe.applyEditState(swState) == sony2fuji::RenderStatus::Ok, "applyEditState switch", __FILE__, __LINE__);
        auto renderSw = [&](const std::vector<uint8_t>& buf) {
            sony2fuji::RenderParams rp = swState.toRenderParams();
            rp.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            rp.inputPixels = buf.data();
            rp.inputWidth = static_cast<uint32_t>(SW);
            rp.inputHeight = static_cast<uint32_t>(SH);
            rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            rp.inputIsLinear = false;
            rp.intent = sony2fuji::RenderIntent::Preview;
            rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            sony2fuji::ImageData out;
            require(mtlPipe.processToImageData(rp, out) == sony2fuji::RenderStatus::Ok, "switch render", __FILE__, __LINE__);
            return out;
        };
        const auto o1 = renderSw(p1);
        require(o1.at(SW / 2, SH / 2).r < 0.55f, "Metal photo1 cloned gray surround", __FILE__, __LINE__);
        const auto o2 = renderSw(p2);
        const auto c2 = o2.at(SW / 2, SH / 2);
        require(c2.r > 0.65f && c2.g > 0.65f && c2.b < 0.35f,
            "Metal DisplayBuffer photo switch invalidated SpotHeal/BasicTone/Dehaze caches", __FILE__, __LINE__);

        // Legacy recipe 0 DN diff on Metal
        sony2fuji::CanonicalEditState legEmpty;
        legEmpty.processingVersion = sony2fuji::ProcessingVersion::Legacy;
        legEmpty.contrast = 1.2f;
        legEmpty.saturation = 1.1f;
        legEmpty.sCurve = 0.25f;
        sony2fuji::CanonicalEditState legDisabled = legEmpty;
        aIt.enabled = false;
        legDisabled.spotHeal.items.push_back(aIt);
        sony2fuji::Pipeline legMtl;
        legMtl.setGpuConfig(sony2fuji::GpuMode::Force);
        auto runLeg = [&](const sony2fuji::CanonicalEditState& s) {
            require(legMtl.applyEditState(s) == sony2fuji::RenderStatus::Ok, "leg apply", __FILE__, __LINE__);
            sony2fuji::RenderParams rp = s.toRenderParams();
            rp.inputType = sony2fuji::RenderInputType::Buffer;
            rp.inputPixels = rgb8.data();
            rp.inputWidth = static_cast<uint32_t>(W);
            rp.inputHeight = static_cast<uint32_t>(H);
            rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            rp.inputIsLinear = false;
            rp.intent = sony2fuji::RenderIntent::Final;
            rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            sony2fuji::ImageData out;
            require(legMtl.processToImageData(rp, out) == sony2fuji::RenderStatus::Ok, "leg render", __FILE__, __LINE__);
            return out;
        };
        require(maxRgb8Diff(runLeg(legEmpty), runLeg(legDisabled)) == 0,
            "Metal legacy recipe with disabled SpotHeal produces 0 DN diff", __FILE__, __LINE__);
    }
#endif
}

void testD3D11IfAvailable() {
#if defined(SONY2FUJI_ENABLE_D3D11)
    require(sony2fuji::D3D11PhotoRenderer::fitsDefaultResidentBudget(1024u, 768u),
        "1024x768 fits default D3D11 resident budget", __FILE__, __LINE__);
    require(!sony2fuji::D3D11PhotoRenderer::fitsDefaultResidentBudget(16384u, 16384u),
        "16384x16384 exceeds default D3D11 resident budget", __FILE__, __LINE__);
    sony2fuji::D3D11PhotoRenderer renderer;
    if (!renderer.isReadyForQuery()) return;
    const int W = 128;
    const int H = 96;
    const auto input = makePatternImage(W, H);
    sony2fuji::RenderParams rp;
    rp.inputType = sony2fuji::RenderInputType::Buffer;
    rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    rp.inputIsLinear = true;
    rp.displayInput = true;
    rp.spotHeal = makeMixedSpotHeal();
    sony2fuji::ImageData gpuOut;
    const auto outcome = renderer.renderWithOutcome(input, sony2fuji::ColorSpace::sRGB, rp, W, H, 1u, gpuOut);
    if (outcome.failure == sony2fuji::GpuFailureKind::Unsupported &&
        outcome.fault == sony2fuji::GpuBackendFault::NoAdapter) {
        return;
    }
    require(outcome.succeeded(), "D3D11 SpotHeal render succeeded", __FILE__, __LINE__);
    sony2fuji::ImageData cpuOut = input;
    sony2fuji::applySpotHeal(cpuOut, rp.spotHeal);
    for (auto& px : cpuOut.pixels) {
        auto srgbEnc = [](float c) {
            c = std::clamp(c, 0.0f, 1.0f);
            return c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        };
        px = sony2fuji::RGB(srgbEnc(px.r), srgbEnc(px.g), srgbEnc(px.b));
    }
    require(maxRgb8Diff(cpuOut, gpuOut) <= 2, "CPU vs D3D11 SpotHeal <= 2 DN", __FILE__, __LINE__);
    renderer.releaseWorkspace();
    require(renderer.workspaceBytes() == 0u, "D3D11 releaseWorkspace clears buffers", __FILE__, __LINE__);
#endif
}

void testGlesIfAvailable() {
#if defined(SONY2FUJI_ENABLE_GLES)
    require(sony2fuji::GlesPhotoRenderer::fitsDefaultResidentBudget(1024u, 768u),
        "1024x768 fits default GLES resident budget", __FILE__, __LINE__);
    require(!sony2fuji::GlesPhotoRenderer::fitsDefaultResidentBudget(8192u, 8192u),
        "8192x8192 exceeds default GLES resident budget", __FILE__, __LINE__);
#endif
}

void testSpotHealPlusLocalMasksCombinedPipeline() {
    const int W = 128;
    const int H = 96;
    auto src = makePatternImage(W, H);
    std::vector<uint8_t> rgb8(static_cast<size_t>(W) * static_cast<size_t>(H) * 3u);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float u = (x + 0.5f) / static_cast<float>(W);
            const float v = (y + 0.5f) / static_cast<float>(H);
            sony2fuji::RGB p = src.at(x, y);
            if (u < 0.28f && v < 0.28f) {
                p = sony2fuji::RGB(0.18f, 0.52f, 0.22f);
            }
            const float dx = u - 0.55f;
            const float dy = v - 0.55f;
            if (dx * dx + dy * dy < 0.008f) {
                p = sony2fuji::RGB(0.96f, 0.94f, 0.90f);
            }
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 3u;
            rgb8[idx + 0u] = static_cast<uint8_t>(std::clamp(std::lround(p.r * 255.0f), 0l, 255l));
            rgb8[idx + 1u] = static_cast<uint8_t>(std::clamp(std::lround(p.g * 255.0f), 0l, 255l));
            rgb8[idx + 2u] = static_cast<uint8_t>(std::clamp(std::lround(p.b * 255.0f), 0l, 255l));
        }
    }

    sony2fuji::SpotHealItem shItem;
    shItem.id = "comb-manual";
    shItem.mode = sony2fuji::SpotHealMode::Clone;
    shItem.shape = sony2fuji::SpotHealShape::Circle;
    shItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    shItem.radius = 0.09f;
    shItem.feather = 20.0f;
    shItem.opacity = 100.0f;
    shItem.target = {0.55f, 0.55f};
    shItem.source = {0.14f, 0.14f};

    sony2fuji::SpotHealItem shAuto;
    shAuto.id = "comb-auto";
    shAuto.mode = sony2fuji::SpotHealMode::Heal;
    shAuto.shape = sony2fuji::SpotHealShape::Circle;
    shAuto.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
    shAuto.radius = 0.05f;
    shAuto.feather = 30.0f;
    shAuto.opacity = 100.0f;
    shAuto.target = {0.72f, 0.72f};

    sony2fuji::LocalMaskLayer lmLayer;
    lmLayer.id = "comb-lm";
    sony2fuji::MaskComponent cLum;
    cLum.id = "lum";
    cLum.kind = sony2fuji::MaskComponentKind::LuminanceRange;
    cLum.luminanceRange = {0.01f, 0.50f, 0.04f, 0.04f};
    sony2fuji::MaskComponent cBr;
    cBr.id = "br";
    cBr.op = sony2fuji::MaskBooleanOp::Intersect;
    cBr.kind = sony2fuji::MaskComponentKind::Brush;
    sony2fuji::BrushStroke st;
    st.radius = 0.30f;
    st.feather = 20.0f;
    st.flow = 100.0f;
    st.density = 100.0f;
    st.autoMask = true;
    st.points = {{0.55f, 0.55f}};
    cBr.brush.strokes = {st};
    lmLayer.components = {cLum, cBr};
    lmLayer.adjustments.exposureEv = -0.80f;
    lmLayer.adjustments.clarity = 0.35f;

    auto renderFull = [&](const sony2fuji::CanonicalEditState& state, sony2fuji::GpuMode mode, sony2fuji::RenderBackend* usedBackend) {
        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(mode);
        require(pipe.applyEditState(state) == sony2fuji::RenderStatus::Ok, "combined applyEditState", __FILE__, __LINE__);
        sony2fuji::RenderParams rp = state.toRenderParams();
        rp.inputType = sony2fuji::RenderInputType::Buffer;
        rp.inputPixels = rgb8.data();
        rp.inputWidth = static_cast<uint32_t>(W);
        rp.inputHeight = static_cast<uint32_t>(H);
        rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        rp.inputIsLinear = false;
        rp.intent = sony2fuji::RenderIntent::Final;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
        sony2fuji::ImageData out;
        const auto status = pipe.processToImageData(rp, out);
        if (usedBackend) *usedBackend = pipe.lastBackend();
        return std::pair<sony2fuji::RenderStatus, sony2fuji::ImageData>{status, std::move(out)};
    };

    sony2fuji::CanonicalEditState fullState;
    fullState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    fullState.exposureEv = 0.15f;
    fullState.highlights = -0.25f;
    fullState.shadows = 0.30f;
    fullState.calibration.redHue = 10.0f;
    fullState.defringe.purpleAmount = 0.30f;
    fullState.spotHeal.items = {shItem, shAuto};
    fullState.localMasks.layers = {lmLayer};

    const auto [cpuSt, cpuFull] = renderFull(fullState, sony2fuji::GpuMode::Off, nullptr);
    require(cpuSt == sony2fuji::RenderStatus::Ok, "Combined CPU full render succeeded", __FILE__, __LINE__);

    // Confirm LocalMasks actually affected the healed target region (non-trivial delta vs SpotHeal-only)
    sony2fuji::CanonicalEditState shOnlyState = fullState;
    shOnlyState.localMasks.layers.clear();
    const auto [shOnlySt, cpuShOnly] = renderFull(shOnlyState, sony2fuji::GpuMode::Off, nullptr);
    require(shOnlySt == sony2fuji::RenderStatus::Ok, "SpotHeal-only CPU render succeeded", __FILE__, __LINE__);
    require(maxRgb8Diff(cpuFull, cpuShOnly) >= 15,
        "Combined stage order executes LocalMasks on post-SpotHeal pixels", __FILE__, __LINE__);

    // Native GPU (Metal / D3D11 / GLES) parity when GPU adapter is ready
    sony2fuji::RenderBackend backend = sony2fuji::RenderBackend::Cpu;
    const auto [gpuSt, gpuFull] = renderFull(fullState, sony2fuji::GpuMode::Auto, &backend);
    require(gpuSt == sony2fuji::RenderStatus::Ok, "Combined Auto GPU/CPU render succeeded", __FILE__, __LINE__);
    if (backend != sony2fuji::RenderBackend::Cpu) {
        const int diff = maxRgb8Diff(cpuFull, gpuFull);
        require(diff <= 2,
            "Combined SpotHeal[3]+LocalMasks[6] GPU vs CPU parity <= 2 DN (got " + std::to_string(diff) + ")",
            __FILE__, __LINE__);
    }

    // ViewportROI with basicToneActive == false && guideNeedsLook == false:
    // Auto SpotHeal + autoMask Brush LocalMasks MUST still heal guide & sample post-heal anchors,
    // and toggling SpotHeal sourceMode/enabled MUST invalidate cached ROI localMask anchors.
    sony2fuji::CanonicalEditState roiState;
    roiState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    roiState.spotHeal.items = {shItem, shAuto};
    roiState.localMasks.layers = {lmLayer};

    auto renderRoi = [&](sony2fuji::Pipeline& pipe, const sony2fuji::CanonicalEditState& st,
                         sony2fuji::Pipeline::ViewportRoiResult* outMeta = nullptr) {
        require(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "combined ROI applyEditState", __FILE__, __LINE__);
        sony2fuji::Pipeline::ViewportRoiConfig roi{};
        roi.enabled = true;
        roi.normX0 = 0.35;
        roi.normY0 = 0.35;
        roi.normX1 = 0.85;
        roi.normY1 = 0.85;
        roi.maxOutputLongEdge = 128u;
        require(pipe.setViewportRoi(roi) == sony2fuji::RenderStatus::Ok, "combined setViewportRoi", __FILE__, __LINE__);
        sony2fuji::RenderParams rp = st.toRenderParams();
        rp.inputType = sony2fuji::RenderInputType::Buffer;
        rp.inputPixels = rgb8.data();
        rp.inputWidth = static_cast<uint32_t>(W);
        rp.inputHeight = static_cast<uint32_t>(H);
        rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
        rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
        rp.inputIsLinear = false;
        rp.intent = sony2fuji::RenderIntent::Preview;
        rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
        rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
        sony2fuji::OwnedPixelBuffer pb;
        require(pipe.process(rp, &pb) == sony2fuji::RenderStatus::Ok,
            "combined ROI process", __FILE__, __LINE__);
        if (outMeta) *outMeta = pipe.viewportRoiResult();
        return pb;
    };

    const auto [roiFullSt, cpuRoiFullRef] = renderFull(roiState, sony2fuji::GpuMode::Off, nullptr);
    require(roiFullSt == sony2fuji::RenderStatus::Ok, "combined ROI full-frame reference render succeeded", __FILE__, __LINE__);

    sony2fuji::Pipeline cpuPipe;
    cpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    sony2fuji::Pipeline::ViewportRoiResult roiMeta{};
    const auto cpuRoiHealed = renderRoi(cpuPipe, roiState, &roiMeta);
    require(cpuRoiHealed.width > 0u && cpuRoiHealed.height > 0u, "combined ROI non-empty", __FILE__, __LINE__);
    {
        const auto* roiBytes = static_cast<const uint8_t*>(cpuRoiHealed.data);
        int cropDiff = 0;
        for (uint32_t y = 0; y < cpuRoiHealed.height; ++y) {
            for (uint32_t x = 0; x < cpuRoiHealed.width; ++x) {
                const uint32_t fx = roiMeta.nativeX0 + x;
                const uint32_t fy = roiMeta.nativeY0 + y;
                if (fx >= static_cast<uint32_t>(W) || fy >= static_cast<uint32_t>(H)) continue;
                const auto& fp = cpuRoiFullRef.at(static_cast<int>(fx), static_cast<int>(fy));
                const int fr = static_cast<int>(std::clamp(std::lround(std::clamp(fp.r, 0.0f, 1.0f) * 255.0f), 0l, 255l));
                const int fg = static_cast<int>(std::clamp(std::lround(std::clamp(fp.g, 0.0f, 1.0f) * 255.0f), 0l, 255l));
                const int fb = static_cast<int>(std::clamp(std::lround(std::clamp(fp.b, 0.0f, 1.0f) * 255.0f), 0l, 255l));
                const size_t idx = static_cast<size_t>(y) * cpuRoiHealed.strideBytes + static_cast<size_t>(x) * 3u;
                cropDiff = std::max(cropDiff, std::abs(int(roiBytes[idx + 0u]) - fr));
                cropDiff = std::max(cropDiff, std::abs(int(roiBytes[idx + 1u]) - fg));
                cropDiff = std::max(cropDiff, std::abs(int(roiBytes[idx + 2u]) - fb));
            }
        }
        require(cropDiff <= 2,
            "Combined ROI Auto SpotHeal + autoMask LocalMasks (no basicTone/look) matches full-frame <= 2 DN (got " +
            std::to_string(cropDiff) + ")", __FILE__, __LINE__);
    }

    // Disable SpotHeal on the SAME pipeline instance to verify localMaskCache key invalidation
    sony2fuji::CanonicalEditState roiUnhealed = roiState;
    roiUnhealed.spotHeal.items[0].enabled = false;
    roiUnhealed.spotHeal.items[1].enabled = false;
    const auto cpuRoiReused = renderRoi(cpuPipe, roiUnhealed);

    sony2fuji::Pipeline freshCpuPipe;
    freshCpuPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto cpuRoiFresh = renderRoi(freshCpuPipe, roiUnhealed);
    const auto* reusedBytes = static_cast<const uint8_t*>(cpuRoiReused.data);
    const auto* freshBytes = static_cast<const uint8_t*>(cpuRoiFresh.data);
    require(cpuRoiReused.sizeBytes == cpuRoiFresh.sizeBytes &&
            std::equal(reusedBytes, reusedBytes + cpuRoiReused.sizeBytes, freshBytes),
        "Disabling SpotHeal invalidates cached ROI LocalMask guide anchors", __FILE__, __LINE__);

    sony2fuji::Pipeline gpuPipe;
    gpuPipe.setGpuConfig(sony2fuji::GpuMode::Auto);
    const auto gpuRoiHealed = renderRoi(gpuPipe, roiState);
    if (gpuPipe.lastBackend() != sony2fuji::RenderBackend::Cpu) {
        require(cpuRoiHealed.sizeBytes == gpuRoiHealed.sizeBytes, "Combined ROI output sizes match", __FILE__, __LINE__);
        const auto* cBytes = static_cast<const uint8_t*>(cpuRoiHealed.data);
        const auto* gBytes = static_cast<const uint8_t*>(gpuRoiHealed.data);
        int maxDiff = 0;
        for (size_t i = 0; i < cpuRoiHealed.sizeBytes; ++i) {
            maxDiff = std::max(maxDiff, std::abs(int(cBytes[i]) - int(gBytes[i])));
        }
        require(maxDiff <= 2,
            "Combined ROI Auto SpotHeal + autoMask LocalMasks GPU vs CPU <= 2 DN (got " + std::to_string(maxDiff) + ")",
            __FILE__, __LINE__);
    }
}

} // namespace

int main() {
    testDescriptorPackingAndBudgetCap();
    testPipelineQueryResidentGate();
    testMetalParityIfAvailable();
    testMetalPingPongStageOrderRoiAndLifecycle();
    testD3D11IfAvailable();
    testGlesIfAvailable();
    testSpotHealPlusLocalMasksCombinedPipeline();
    return 0;
}
