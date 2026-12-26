#include "backends/gpu/common/local_masks/gpu_brush_prefix_pool.h"
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "base/processing_cancellation.h"
#include "domain/color/photo_rendering.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_local_masks_brush_cache.h"
#undef RGB

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace sony2fuji;

namespace {

int gFailures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

ImageData makePatternImage(int w, int h) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        for (int x = 0; x < w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            img.at(x, y) = RGB(
                std::clamp(0.18f + 0.45f * u + 0.08f * std::sin(u * 11.0f), 0.02f, 0.92f),
                std::clamp(0.16f + 0.40f * v + 0.07f * std::cos(v * 9.0f), 0.02f, 0.92f),
                std::clamp(0.22f + 0.35f * (1.0f - u * v), 0.02f, 0.92f));
        }
    }
    return img;
}

BrushStroke makeStroke(std::mt19937& rng, int pts, bool longStroke, bool erase, float feather) {
    std::uniform_real_distribution<float> u01(0.08f, 0.92f);
    std::uniform_real_distribution<float> rDist(0.018f, 0.045f);
    BrushStroke st{};
    st.radius = rDist(rng);
    st.feather = feather;
    st.flow = 72.0f;
    st.density = 90.0f;
    st.erase = erase;
    st.autoMask = false;
    const float sx = u01(rng);
    const float sy = u01(rng);
    const float span = longStroke ? 0.72f : 0.08f;
    const float ang = u01(rng) * 6.2831853f;
    for (int i = 0; i < pts; ++i) {
        const float t = (pts > 1) ? (static_cast<float>(i) / static_cast<float>(pts - 1)) : 0.0f;
        const float x = std::clamp(sx + std::cos(ang) * span * t, 0.02f, 0.98f);
        const float y = std::clamp(sy + std::sin(ang) * span * t + 0.04f * std::sin(t * 7.0f), 0.02f, 0.98f);
        st.points.push_back(MaskPoint{x, y});
    }
    return st;
}

LocalMaskStackOptions makeManyStrokesStack(int count, int ptsPerStroke, bool longStroke, uint32_t seed) {
    std::mt19937 rng(seed);
    LocalMaskStackOptions opts{};
    LocalMaskLayer layer{};
    layer.id = "L0";
    layer.amount = 100.0f;
    layer.adjustments.exposureEv = 1.15f;
    layer.adjustments.contrast = 0.25f;
    int left = count;
    int ci = 0;
    while (left > 0) {
        const int take = std::min(left, static_cast<int>(kLocalMaskMaxStrokesPerBrush));
        MaskComponent bc{};
        bc.id = "B" + std::to_string(ci++);
        bc.kind = MaskComponentKind::Brush;
        bc.op = MaskBooleanOp::Add;
        bc.opacity = 100.0f;
        for (int i = 0; i < take; ++i) {
            bc.brush.strokes.push_back(makeStroke(rng, ptsPerStroke, longStroke, (i % 7 == 5), (i % 2 == 0) ? 75.0f : 0.0f));
        }
        layer.components.push_back(std::move(bc));
        left -= take;
    }
    opts.layers.push_back(std::move(layer));
    return opts;
}

LocalMaskStackOptions makeEightMasksStrongStack(uint32_t seed) {
    std::mt19937 rng(seed);
    LocalMaskStackOptions opts{};
    for (int li = 0; li < 8; ++li) {
        LocalMaskLayer layer{};
        layer.id = "M" + std::to_string(li);
        layer.amount = 100.0f;
        layer.adjustments.exposureEv = (li % 2 == 0) ? 1.5f : -1.2f;
        layer.adjustments.contrast = 0.35f;
        layer.adjustments.saturation = (li % 3 == 0) ? 0.35f : -0.25f;
        MaskComponent bc{};
        bc.id = "B" + std::to_string(li);
        bc.kind = MaskComponentKind::Brush;
        for (int i = 0; i < 60; ++i) {
            bc.brush.strokes.push_back(makeStroke(rng, 10, false, (i % 6 == 4), 80.0f));
        }
        layer.components.push_back(std::move(bc));
        opts.layers.push_back(std::move(layer));
    }
    return opts;
}

// D3D11 WARP：在每一个取消点取消一次，随后的画面（含中间穿插无蒙版帧）必须与全新渲染器一致。
void testD3d11CancelledRenderLeavesNoStalePrefix() {
    const int w = 320, h = 214;
    const ImageData base = makePatternImage(w, h);
    std::mt19937 rng(701u);
    const auto before = makeManyStrokesStack(40, 12, false, 700u);
    auto after = before;
    after.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 12, false, false, 60.0f));
    const LocalMaskStackOptions emptyMasks{};

    auto render = [&](D3D11PhotoRenderer& renderer, const LocalMaskStackOptions& masks, ImageData& out) {
        RenderParams params{};
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Preview;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = masks;
        return renderer.render(base, ColorSpace::sRGB, params,
            static_cast<uint32_t>(w), static_cast<uint32_t>(h), 101u, out);
    };

    ImageData want;
    {
        D3D11PhotoRenderer fresh;
        check(render(fresh, after, want), "D3D11 WARP cancel test reference render succeeds");
    }

    struct Trip { int at = 0; int polls = 0; } trip;
    int cancelledRounds = 0;
    int wrongAfter = 0;
    for (int at = 1; at < 200; ++at) {
        D3D11PhotoRenderer renderer;
        ImageData scratch, got;
        check(render(renderer, before, scratch), "D3D11 WARP cancel test first render succeeds");
        bool cancelled = false;
        trip = {at, 0};
        try {
            ProcessingCancellationScope scope({[](void* ctx) -> int32_t {
                auto& t = *static_cast<Trip*>(ctx);
                return ++t.polls >= t.at ? 1 : 0;
            }, &trip});
            (void)render(renderer, after, scratch);
        } catch (const ProcessingCancelled&) {
            cancelled = true;
        }
        if (!cancelled) break;
        ++cancelledRounds;
        if ((at & 1) == 0) {
            check(render(renderer, emptyMasks, scratch),
                  "D3D11 WARP non-mask render after cancel succeeds");
        }
        check(render(renderer, after, got), "D3D11 WARP render after a cancelled one succeeds");
        float maxDiff = 0.0f;
        for (size_t i = 0; i < want.pixels.size(); ++i) {
            maxDiff = std::max({maxDiff, std::abs(got.pixels[i].r - want.pixels[i].r),
                std::abs(got.pixels[i].g - want.pixels[i].g), std::abs(got.pixels[i].b - want.pixels[i].b)});
        }
        if (maxDiff > 2.0e-3f) {
            ++wrongAfter;
            std::cerr << "[D3D11 WARP cancel] poll " << at << ": maxDiff=" << maxDiff << "\n";
        }
    }
    std::cout << "[D3D11 WARP cancel] cancelledRounds=" << cancelledRounds
              << " wrongAfter=" << wrongAfter << "\n";
    check(cancelledRounds > 0, "D3D11 WARP cancellation was exercised");
    check(wrongAfter == 0, "D3D11 WARP cancelled render leaves no stale brush prefix behind");
}

} // namespace

int main() {
    clearLocalMaskBrushPrefixCache();
    testD3d11CancelledRenderLeavesNoStalePrefix();
    const int w = 240;
    const int h = 160;
    D3D11PhotoRenderer renderer;
    const ImageData base = makePatternImage(w, h);

    auto verifyCase = [&](const char* label, const LocalMaskStackOptions& opts, const SubRectMap& roi, uint64_t rev) {
        RenderParams params{};
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Final;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = opts;
        params.roiMap = roi;

        ImageData gpuOut;
        const bool ok = renderer.render(base, ColorSpace::sRGB, params, static_cast<uint32_t>(w),
                                        static_cast<uint32_t>(h), rev, gpuOut);
        check(ok && gpuOut.width == w && gpuOut.height == h, label);
        if (!ok) return;

        ImageData cpuOut = base;
        applyLocalMasks(cpuOut, opts, roi, nullptr, false);

        int maxDn = 0;
        double sumDn = 0.0;
        const size_t n = gpuOut.pixels.size();
        for (size_t i = 0; i < n; ++i) {
            // D3D11PhotoRenderer 输出 sRGB 编码浮点，applyLocalMasks 输出线性浮点。
            auto srgbToDn = [](float s) -> int {
                return std::clamp(static_cast<int>(std::lround(std::clamp(s, 0.0f, 1.0f) * 255.0f)), 0, 255);
            };
            auto linToDn = [](float lin) -> int {
                const float c = std::clamp(lin, 0.0f, 1.0f);
                const float s = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
                return std::clamp(static_cast<int>(std::lround(s * 255.0f)), 0, 255);
            };
            const int dr = std::abs(srgbToDn(gpuOut.pixels[i].r) - linToDn(cpuOut.pixels[i].r));
            const int dg = std::abs(srgbToDn(gpuOut.pixels[i].g) - linToDn(cpuOut.pixels[i].g));
            const int db = std::abs(srgbToDn(gpuOut.pixels[i].b) - linToDn(cpuOut.pixels[i].b));
            maxDn = std::max({maxDn, dr, dg, db});
            sumDn += static_cast<double>(dr + dg + db);
        }
        const double meanDn = sumDn / static_cast<double>(n * 3u);
        std::cout << "[D3D11 WARP parity] " << label << ": maxDnDiff=" << maxDn
                  << " meanDnDiff=" << meanDn << "\n";
        check(maxDn <= 2, label);
    };

    SubRectMap full{};
    SubRectMap roiPan{};
    roiPan.fullWidth = w * 2;
    roiPan.fullHeight = h * 2;
    roiPan.sourceX0 = w / 2;
    roiPan.sourceY0 = h / 2;
    roiPan.sourceSpanX = w;
    roiPan.sourceSpanY = h;

    auto s480 = makeManyStrokesStack(480, 12, false, 1501u);
    verifyCase("480 short cold", s480, full, 1u);
    s480.layers[0].components.back().brush.strokes.back().points.push_back(MaskPoint{0.52f, 0.48f});
    verifyCase("480 short warm drag", s480, full, 1u);
    {
        std::mt19937 rng(1502u);
        s480.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 10, false, false, 70.0f));
    }
    verifyCase("481 incremental append", s480, full, 1u);
    s480.layers[0].components.back().brush.strokes.pop_back();
    verifyCase("480 undo", s480, full, 1u);
    verifyCase("480 200% ROI pan", s480, roiPan, 1u);

    auto long120 = makeManyStrokesStack(120, 64, true, 1601u);
    verifyCase("120 long cold", long120, full, 1u);
    long120.layers[0].components.back().brush.strokes.back().points.push_back(MaskPoint{0.62f, 0.55f});
    verifyCase("120 long warm", long120, full, 1u);

    auto eight = makeEightMasksStrongStack(1701u);
    verifyCase("8 masks strong cold", eight, full, 1u);
    verifyCase("8 masks strong warm", eight, full, 1u);

    if (gFailures > 0) {
        std::cerr << gFailures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: d3d11_brush_prefix_tests (WARP software device)\n";
    return 0;
}
