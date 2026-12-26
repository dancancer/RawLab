#pragma STDC FP_CONTRACT OFF
#include "backends/gpu/common/local_masks/gpu_brush_prefix_pool.h"
#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#if defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif
#include "base/processing_cancellation.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_local_masks_brush_cache.h"
#include "domain/effects/raster_mask_codec.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <thread>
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

ImageData makePatternImage(int w, int h, float seedOffset = 0.0f) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float fy = static_cast<float>(y) / static_cast<float>(std::max(h - 1, 1));
        for (int x = 0; x < w; ++x) {
            const float fx = static_cast<float>(x) / static_cast<float>(std::max(w - 1, 1));
            const float r = 0.06f + 0.55f * fx + 0.05f * std::sin(fx * 11.0f + seedOffset);
            const float g = 0.08f + 0.45f * fy + 0.05f * std::cos(fy * 9.0f + seedOffset);
            const float b = 0.05f + 0.40f * (1.0f - fx * 0.5f) + 0.04f * std::sin((fx + fy) * 7.0f + seedOffset);
            img.pixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                RGB(std::max(0.01f, r), std::max(0.01f, g), std::max(0.01f, b));
        }
    }
    return img;
}

std::shared_ptr<const RasterMaskImage> makeTestRaster(uint32_t w, uint32_t h, uint32_t seed) {
    std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) / static_cast<float>(w) - 0.5f;
            const float dy = (static_cast<float>(y) + 0.5f) / static_cast<float>(h) - 0.5f;
            const float d = std::sqrt(dx * dx + dy * dy);
            const float v = std::clamp(1.0f - d * 2.1f + 0.05f * static_cast<float>((x + y + seed) & 7u) / 7.0f, 0.0f, 1.0f);
            pixels[static_cast<size_t>(y) * w + x] = static_cast<uint8_t>(std::lround(v * 255.0f));
        }
    }
    std::string encoded;
    const auto encStatus = encodeRasterMask(pixels.data(), w, h, w, encoded);
    check(encStatus == RasterMaskEncodeStatus::Ok, "makeTestRaster encodeRasterMask");
    const std::array<float, 4> rect{0.1f, 0.1f, 0.9f, 0.9f};
    auto img = decodeRasterMask(w, h, std::move(encoded), nullptr, 0.0f, rect);
    check(img != nullptr, "makeTestRaster decodeRasterMask");
    return img;
}

BrushStroke makeStroke(std::mt19937& rng, int ptCount, bool longStroke, bool erase, bool autoMask, float feather) {
    std::uniform_real_distribution<float> u01(0.08f, 0.92f);
    std::uniform_real_distribution<float> stepDist(longStroke ? 0.008f : 0.002f, longStroke ? 0.015f : 0.005f);
    std::uniform_real_distribution<float> angDist(0.0f, 6.2831853f);
    BrushStroke st{};
    st.radius = longStroke ? 0.035f : 0.024f;
    st.feather = feather;
    st.flow = erase ? 80.0f : 70.0f;
    st.density = 90.0f;
    st.erase = erase;
    st.autoMask = autoMask;
    float cx = u01(rng), cy = u01(rng), ang = angDist(rng);
    st.points.reserve(static_cast<size_t>(ptCount));
    for (int i = 0; i < ptCount; ++i) {
        st.points.push_back(MaskPoint{std::clamp(cx, 0.02f, 0.98f), std::clamp(cy, 0.02f, 0.98f)});
        ang += (u01(rng) - 0.5f) * 0.4f;
        const float step = stepDist(rng);
        cx += std::cos(ang) * step;
        cy += std::sin(ang) * step;
    }
    return st;
}

LocalMaskStackOptions makeManyStrokesStack(int totalStrokes, int ptsPerStroke, bool longStroke, bool withRaster, uint32_t seed) {
    std::mt19937 rng(seed);
    LocalMaskStackOptions opts{};
    LocalMaskLayer layer{};
    layer.id = "L0";
    layer.name = "BrushLayer";
    layer.enabled = true;
    layer.amount = 100.0f;
    layer.adjustments.exposureEv = 1.6f;
    layer.adjustments.contrast = 0.25f;
    layer.adjustments.saturation = 0.2f;
    if (withRaster) {
        MaskComponent rc{};
        rc.id = "R0";
        rc.kind = MaskComponentKind::Raster;
        rc.op = MaskBooleanOp::Add;
        rc.raster.image = makeTestRaster(64u, 48u, seed);
        layer.components.push_back(std::move(rc));
    }
    int remaining = totalStrokes;
    int compIdx = 0;
    while (remaining > 0) {
        const int take = std::min(remaining, 120);
        MaskComponent bc{};
        bc.id = "B" + std::to_string(compIdx++);
        bc.kind = MaskComponentKind::Brush;
        bc.op = MaskBooleanOp::Add;
        for (int i = 0; i < take; ++i) {
            bc.brush.strokes.push_back(makeStroke(rng, ptsPerStroke, longStroke, false, false, 60.0f));
        }
        layer.components.push_back(std::move(bc));
        remaining -= take;
    }
    opts.layers.push_back(std::move(layer));
    return opts;
}

// -----------------------------------------------------------------------------
// 旧实现参考路径（仅保留于测试中用于 CPU 0-ULP 逐比特对照，绝不进入产品代码）。
// -----------------------------------------------------------------------------
float refEvalBrushComponentOld(
    const BrushMask& brush, float u, float v, float scaleX, float scaleY,
    const RGB& srgb01, float luma, const ImageData& fallbackImg, const SubRectMap& roiMap
) noexcept {
    constexpr float kPi = 3.14159265358979323846f;
    auto sampleImgSrgb = [&](float sx, float sy) noexcept -> RGB {
        float su = sx, sv = sy;
        if (roiMap.active()) {
            const float fw = static_cast<float>(roiMap.fullWidth), fh = static_cast<float>(roiMap.fullHeight);
            su = (sx - static_cast<float>(roiMap.sourceX0) / fw) / std::max(static_cast<float>(roiMap.sourceSpanX) / fw, 1.0e-6f);
            sv = (sy - static_cast<float>(roiMap.sourceY0) / fh) / std::max(static_cast<float>(roiMap.sourceSpanY) / fh, 1.0e-6f);
        }
        const float fx = std::clamp(su, 0.0f, 1.0f) * static_cast<float>(fallbackImg.width) - 0.5f;
        const float fy = std::clamp(sv, 0.0f, 1.0f) * static_cast<float>(fallbackImg.height) - 0.5f;
        const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, fallbackImg.width - 1);
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, fallbackImg.height - 1);
        const int x1 = std::min(x0 + 1, fallbackImg.width - 1);
        const int y1 = std::min(y0 + 1, fallbackImg.height - 1);
        const float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
        const float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        auto toSrgb = [](float c) noexcept {
            const float cl = std::clamp(c, 0.0f, 1.0f);
            return cl <= 0.0031308f ? cl * 12.92f : 1.055f * std::pow(cl, 1.0f / 2.4f) - 0.055f;
        };
        auto ld = [&](int x, int y) noexcept -> RGB {
            const RGB& p = fallbackImg.pixels[static_cast<size_t>(y) * static_cast<size_t>(fallbackImg.width) + static_cast<size_t>(x)];
            return RGB(toSrgb(p.r), toSrgb(p.g), toSrgb(p.b));
        };
        auto lr = [](const RGB& a, const RGB& b, float t) noexcept {
            return RGB(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t);
        };
        return lr(lr(ld(x0, y0), ld(x1, y0), tx), lr(ld(x0, y1), ld(x1, y1), tx), ty);
    };
    const float px = u * scaleX, py = v * scaleY;
    float brushAlpha = 0.0f;
    for (const auto& stroke : brush.strokes) {
        if (stroke.points.empty()) continue;
        const float radius = std::max(stroke.radius, 1.0e-4f);
        const float rx = radius / std::max(scaleX, 1.0e-6f) + 1.0e-4f;
        const float ry = radius / std::max(scaleY, 1.0e-6f) + 1.0e-4f;
        float minX = stroke.points[0].x, maxX = minX, minY = stroke.points[0].y, maxY = minY;
        for (const auto& pt : stroke.points) {
            minX = std::min(minX, pt.x); maxX = std::max(maxX, pt.x);
            minY = std::min(minY, pt.y); maxY = std::max(maxY, pt.y);
        }
        if (u < minX - rx || u > maxX + rx || v < minY - ry || v > maxY + ry) continue;
        const float inner = 1.0f - std::clamp(stroke.feather * 0.01f, 0.0f, 1.0f);
        const float flowNorm = std::clamp(stroke.flow * 0.01f, 0.0f, 1.0f);
        const float densityNorm = std::clamp(stroke.density * 0.01f, 0.0f, 1.0f);
        float strokeMax = 0.0f;
        if (stroke.points.size() == 1u) {
            const float ax = stroke.points[0].x * scaleX, ay = stroke.points[0].y * scaleY;
            const float dNorm = std::sqrt((px - ax) * (px - ax) + (py - ay) * (py - ay)) / radius;
            if (dNorm < 1.0f) {
                const float wSpat = (dNorm <= inner) ? 1.0f : 0.5f * (1.0f + std::cos(kPi * std::clamp((dNorm - inner) / std::max(1.0f - inner, 1.0e-4f), 0.0f, 1.0f)));
                float wEdge = 1.0f;
                if (stroke.autoMask) {
                    const RGB anc = sampleImgSrgb(stroke.points[0].x, stroke.points[0].y);
                    const float ancL = 0.2126f * anc.r + 0.7152f * anc.g + 0.0722f * anc.b;
                    const float dr = srgb01.r - anc.r, dg = srgb01.g - anc.g, db = srgb01.b - anc.b, dL = luma - ancL;
                    wEdge = std::exp(-(0.5f * (dr * dr + dg * dg + db * db) + 0.5f * dL * dL) / (2.0f * 0.14f * 0.14f));
                }
                strokeMax = wSpat * wEdge;
            }
        } else {
            for (size_t pi = 0; pi + 1u < stroke.points.size(); ++pi) {
                const float ax = stroke.points[pi].x * scaleX, ay = stroke.points[pi].y * scaleY;
                const float bx = stroke.points[pi + 1u].x * scaleX, by = stroke.points[pi + 1u].y * scaleY;
                const float abx = bx - ax, aby = by - ay, ab2 = abx * abx + aby * aby;
                const float tSeg = (ab2 <= 1.0e-12f) ? 0.0f : std::clamp(((px - ax) * abx + (py - ay) * aby) / ab2, 0.0f, 1.0f);
                const float qx = ax + tSeg * abx, qy = ay + tSeg * aby;
                const float dNorm = std::sqrt((px - qx) * (px - qx) + (py - qy) * (py - qy)) / radius;
                if (dNorm < 1.0f) {
                    const float wSpat = (dNorm <= inner) ? 1.0f : 0.5f * (1.0f + std::cos(kPi * std::clamp((dNorm - inner) / std::max(1.0f - inner, 1.0e-4f), 0.0f, 1.0f)));
                    float wEdge = 1.0f;
                    if (stroke.autoMask) {
                        const RGB a0 = sampleImgSrgb(stroke.points[pi].x, stroke.points[pi].y);
                        const RGB a1 = sampleImgSrgb(stroke.points[pi + 1u].x, stroke.points[pi + 1u].y);
                        const RGB anc(a0.r + (a1.r - a0.r) * tSeg, a0.g + (a1.g - a0.g) * tSeg, a0.b + (a1.b - a0.b) * tSeg);
                        const float l0 = 0.2126f * a0.r + 0.7152f * a0.g + 0.0722f * a0.b;
                        const float l1 = 0.2126f * a1.r + 0.7152f * a1.g + 0.0722f * a1.b;
                        const float dL = luma - (l0 * (1.0f - tSeg) + l1 * tSeg);
                        const float dr = srgb01.r - anc.r, dg = srgb01.g - anc.g, db = srgb01.b - anc.b;
                        wEdge = std::exp(-(0.5f * (dr * dr + dg * dg + db * db) + 0.5f * dL * dL) / (2.0f * 0.14f * 0.14f));
                    }
                    strokeMax = std::max(strokeMax, wSpat * wEdge);
                }
            }
        }
        const float strokeVal = std::min(densityNorm, std::clamp(strokeMax * flowNorm * densityNorm, 0.0f, 1.0f));
        brushAlpha = !stroke.erase ? (1.0f - (1.0f - brushAlpha) * (1.0f - strokeVal)) : (brushAlpha * (1.0f - strokeVal));
    }
    return std::clamp(brushAlpha, 0.0f, 1.0f);
}

void testIncrementalWorkBoundsCpuAndGpu() {
    clearLocalMaskBrushPrefixCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(kDefaultCpuBrushPrefixCacheBytes);

    // 1) CPU：480 笔（4 组件 x 120 笔）+ 图像蒙版，末笔增长 10 步必须 0 笔重新光栅化前缀。
    LocalMaskStackOptions opts = makeManyStrokesStack(480, 12, false, true, 101u);
    ImageData base = makePatternImage(320, 214);
    ImageData cold = base;
    resetLocalMaskBrushCacheStats();
    applyLocalMasks(cold, opts, SubRectMap{}, nullptr, false);
    const auto coldStats = getLocalMaskBrushCacheStats();
    check(coldStats.strokesRasterized > 100u, "CPU cold 480 strokes builds initial prefixes");

    resetLocalMaskBrushCacheStats();
    auto& activeStroke = opts.layers[0].components.back().brush.strokes.back();
    for (int step = 0; step < 10; ++step) {
        const auto lastPt = activeStroke.points.back();
        activeStroke.points.push_back(MaskPoint{std::min(0.95f, lastPt.x + 0.004f), std::min(0.95f, lastPt.y + 0.002f)});
        ImageData warm = base;
        applyLocalMasks(warm, opts, SubRectMap{}, nullptr, false);
    }
    const auto warmCpu = getLocalMaskBrushCacheStats();
    check(warmCpu.strokesRasterized == 0u, "CPU warm drag of stroke 480 must rasterize 0 prefix strokes");
    check(warmCpu.prefixHits >= 30u, "CPU warm drag must hit cached prefixes");

    // 2) 新开第 481 笔：仅增量光栅化 1 笔（刚落笔的第 480 笔）。
    resetLocalMaskBrushCacheStats();
    std::mt19937 rng(202u);
    opts.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 4, false, false, false, 60.0f));
    {
        ImageData nextImg = base;
        applyLocalMasks(nextImg, opts, SubRectMap{}, nullptr, false);
    }
    const auto incCpu = getLocalMaskBrushCacheStats();
    check(incCpu.incrementalUpdates >= 1u, "CPU starting stroke 481 must use incremental prefix update");
    check(incCpu.strokesRasterized <= 1u, "CPU starting stroke 481 must rasterize at most 1 stroke");

    // 3) Undo（移除第 481 笔）：命中已保留的旧前缀，0 笔重新光栅化。
    resetLocalMaskBrushCacheStats();
    opts.layers[0].components.back().brush.strokes.pop_back();
    {
        ImageData undoImg = base;
        applyLocalMasks(undoImg, opts, SubRectMap{}, nullptr, false);
    }
    const auto undoCpu = getLocalMaskBrushCacheStats();
    check(undoCpu.strokesRasterized == 0u, "CPU undo back to 480 must rasterize 0 strokes");

    // 4) GPU Planner（不依赖挂钟时间）：480 笔热态拖动 10 步 = 0 次构建 dispatch，每步直出 <= 1 笔。
    GpuBrushPrefixPool pool(64u * 1024u * 1024u);
    const float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f};
    const auto coldGpuPlan = pool.planFrame(opts, 2000, 1333, fullRoi, true);
    pool.confirmFrame();
    check(!coldGpuPlan.buildDispatches.empty(), "GPU cold 480 strokes emits build dispatches");
    check(coldGpuPlan.layers.size() == 1u && coldGpuPlan.layers[0].components.size() == 2u,
          "GPU 480 strokes (4 components) folds completed Add components into <= 2 prefix slots");

    pool.resetStats();
    for (int step = 0; step < 10; ++step) {
        const auto lastPt = activeStroke.points.back();
        activeStroke.points.push_back(MaskPoint{std::min(0.95f, lastPt.x + 0.002f), lastPt.y});
        const auto p = pool.planFrame(opts, 2000, 1333, fullRoi, true);
        pool.confirmFrame();
        check(p.buildDispatches.empty(), "GPU warm drag must emit 0 prefix build dispatches");
        check(p.layers[0].components.back().suffixStrokeIndices.size() <= 1u,
              "GPU warm drag must emit <= 1 direct suffix stroke");
    }
    const auto warmGpu = pool.stats();
    check(warmGpu.strokesBuilt == 0u, "GPU warm drag must build 0 strokes");
    check(warmGpu.directStrokesEmitted <= 10u, "GPU warm drag 10 steps <= 10 total direct strokes");

    // 5) GPU 新开第 481 笔：仅增量构建 1 笔；随后 Undo 回第 480 笔：0 笔构建。
    pool.resetStats();
    opts.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 4, false, false, false, 60.0f));
    const auto incPlan = pool.planFrame(opts, 2000, 1333, fullRoi, true);
    pool.confirmFrame();
    const auto incGpu = pool.stats();
    check(incGpu.incrementalAppends == 1u, "GPU stroke 481 uses incremental append");
    check(incGpu.strokesBuilt == 1u, "GPU stroke 481 builds exactly 1 stroke");
    check(!incPlan.buildDispatches.empty(), "GPU stroke 481 emits incremental build dispatch");

    pool.resetStats();
    opts.layers[0].components.back().brush.strokes.pop_back();
    const auto undoPlan = pool.planFrame(opts, 2000, 1333, fullRoi, true);
    check(undoPlan.buildDispatches.empty(), "GPU undo back to 480 hits preserved LRU prefix (0 builds)");

    // 6) 8 层蒙版：仅修改第 8 层，前 7 层 0 构建、0 直出笔触。
    LocalMaskStackOptions eightOpts{};
    for (int li = 0; li < 8; ++li) {
        auto single = makeManyStrokesStack(60, 10, false, true, 300u + static_cast<uint32_t>(li));
        single.layers[0].id = "M" + std::to_string(li);
        eightOpts.layers.push_back(std::move(single.layers[0]));
    }
    GpuBrushPrefixPool pool8(128u * 1024u * 1024u);
    (void)pool8.planFrame(eightOpts, 1600, 1067, fullRoi, true);
    pool8.confirmFrame();
    (void)pool8.planFrame(eightOpts, 1600, 1067, fullRoi, true); // 第 2 帧将静止组件提升为完整命中
    pool8.confirmFrame();
    pool8.resetStats();
    auto& l8Stroke = eightOpts.layers[7].components.back().brush.strokes.back();
    l8Stroke.points.push_back(MaskPoint{0.5f, 0.5f});
    const auto l8Plan = pool8.planFrame(eightOpts, 1600, 1067, fullRoi, true);
    check(l8Plan.buildDispatches.empty(), "8-mask layer 8 drag emits 0 prefix build dispatches");
    for (int li = 0; li < 7; ++li) {
        check(l8Plan.layers[static_cast<size_t>(li)].directBrushPoints == 0u,
              "8-mask unchanged layers 1..7 emit 0 direct brush points");
    }
}

// 被取消的帧没有提交构建指令：它登记的前缀不能被后面的帧命中，更早帧的前缀仍可续建。
void testUnconfirmedGpuFrameIsRebuilt() {
    const float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f};
    std::mt19937 rng(611u);
    GpuBrushPrefixPool pool(64u * 1024u * 1024u);
    auto opts = makeManyStrokesStack(40, 12, false, false, 610u);
    (void)pool.planFrame(opts, 1600, 1067, fullRoi, true);
    pool.confirmFrame();

    opts.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 8, false, false, false, 60.0f));
    check(!pool.planFrame(opts, 1600, 1067, fullRoi, true).buildDispatches.empty(), "Stroke 41 needs a build");
    pool.resetStats();
    const auto retry = pool.planFrame(opts, 1600, 1067, fullRoi, true);
    check(!retry.buildDispatches.empty() && retry.layers[0].components.back().suffixStrokeIndices.size() == 1u,
          "A frame that was never confirmed is built again from the last confirmed prefix");
    check(pool.stats().strokesBuilt <= 2u, "Prefixes of confirmed frames survive a cancelled frame");
    pool.confirmFrame();
    (void)pool.planFrame(opts, 1600, 1067, fullRoi, true); // 同一画面第 2 帧才把最后一笔并入前缀
    pool.confirmFrame();
    check(pool.planFrame(opts, 1600, 1067, fullRoi, true).buildDispatches.empty(), "A confirmed frame is reused");
}

void testBoundedGpuDispatchInvariant() {
    const float fullRoi[4]{0.0f, 0.0f, 1.0f, 1.0f};

    // 1) 120 长笔（100 点/笔 = 12,000 点）在平板 1600x1067 与桌面 2000x1333 下每次 dispatch 工作量有界。
    const auto long120 = makeManyStrokesStack(120, 100, true, false, 404u);
    for (const auto [w, h] : std::vector<std::pair<int, int>>{{1600, 1067}, {2000, 1333}}) {
        GpuBrushPrefixPool pool(64u * 1024u * 1024u);
        const auto plan = pool.planFrame(long120, w, h, fullRoi, true);
        check(!plan.buildDispatches.empty(), "120 long strokes emits bounded build dispatches");
        for (const auto& d : plan.buildDispatches) {
            const uint64_t work = static_cast<uint64_t>(d.pixelCount) * static_cast<uint64_t>(std::max(1u, d.pointCount));
            check(work <= kMaxGpuBrushPixelPointWork, "120 long strokes dispatch work <= kMaxGpuBrushPixelPointWork");
        }
        check(pool.stats().maxDispatchPixelPointWork <= kMaxGpuBrushPixelPointWork,
              "120 long strokes maxDispatchPixelPointWork within bound");
    }

    // 2) 极限 32,768 点单笔与 16 组件 32,640 点：无论冷态、热态还是分带直算均满足工作量上界。
    {
        LocalMaskStackOptions singleHuge{};
        LocalMaskLayer layer{};
        layer.id = "Huge"; layer.adjustments.exposureEv = 1.0f;
        MaskComponent bc{}; bc.id = "B0"; bc.kind = MaskComponentKind::Brush;
        BrushStroke st{}; st.radius = 0.03f; st.feather = 50.0f; st.flow = 80.0f; st.density = 100.0f;
        st.points.reserve(kLocalMaskMaxPointsPerStroke);
        for (size_t i = 0; i < kLocalMaskMaxPointsPerStroke; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(kLocalMaskMaxPointsPerStroke);
            st.points.push_back(MaskPoint{0.1f + 0.8f * t, 0.5f + 0.3f * std::sin(t * 40.0f)});
        }
        bc.brush.strokes.push_back(std::move(st));
        layer.components.push_back(std::move(bc));
        singleHuge.layers.push_back(std::move(layer));

        GpuBrushPrefixPool pool(64u * 1024u * 1024u);
        const auto plan = pool.planFrame(singleHuge, 1600, 1067, fullRoi, true);
        check(plan.buildDispatches.size() >= 2u, "Single 32768-pt stroke must split into multiple bounded pixel chunks");
        for (const auto& d : plan.buildDispatches) {
            const uint64_t work = static_cast<uint64_t>(d.pixelCount) * static_cast<uint64_t>(std::max(1u, d.pointCount));
            check(work <= kMaxGpuBrushPixelPointWork, "Single 32768-pt stroke chunk work <= bound");
        }
        const uint32_t directCap = gpuLocalMaskMaxPixelsPerDispatch(static_cast<uint32_t>(kLocalMaskMaxPointsPerStroke));
        check(static_cast<uint64_t>(directCap) * kLocalMaskMaxPointsPerStroke <= kMaxGpuBrushPixelPointWork,
              "Direct execute chunk cap keeps 32768-pt stroke <= bound");
    }
    {
        std::mt19937 rng(505u);
        LocalMaskStackOptions limit16{};
        LocalMaskLayer layer{};
        layer.id = "Lim16"; layer.adjustments.exposureEv = 1.2f;
        for (int ci = 0; ci < 16; ++ci) {
            MaskComponent bc{}; bc.id = "C" + std::to_string(ci); bc.kind = MaskComponentKind::Brush;
            for (int si = 0; si < 102; ++si) bc.brush.strokes.push_back(makeStroke(rng, 20, false, false, false, 50.0f));
            layer.components.push_back(std::move(bc));
        }
        limit16.layers.push_back(std::move(layer));
        GpuBrushPrefixPool pool(64u * 1024u * 1024u);
        const auto plan = pool.planFrame(limit16, 1600, 1067, fullRoi, true);
        check(plan.layers[0].components.size() == 2u, "16-component 32640-pt limit folds into 2 GPU prefix slots");
        check(pool.allocatedBytes() <= 64u * 1024u * 1024u, "16-component limit stays inside 64 MiB mobile budget");
        for (const auto& d : plan.buildDispatches) {
            const uint64_t work = static_cast<uint64_t>(d.pixelCount) * static_cast<uint64_t>(std::max(1u, d.pointCount));
            check(work <= kMaxGpuBrushPixelPointWork, "16-component limit dispatch work <= bound");
        }
    }

    // 3) 超预算优雅降级（不抛异常、不超限、仍走有界直算）。
    {
        GpuBrushPrefixPool tinyPool(4u * 1024u * 1024u);
        const auto plan = tinyPool.planFrame(long120, 2000, 1333, fullRoi, true);
        check(tinyPool.allocatedBytes() <= 4u * 1024u * 1024u, "Over-budget pool never exceeds byte cap");
        check(tinyPool.stats().fallbacksOverBudget >= 1u, "Over-budget triggers graceful fallback counter");
        check(plan.layers.size() == 1u && plan.layers[0].directBrushPoints > 0u,
              "Over-budget fallback still emits valid direct strokes");
    }
}

void testCpuBitIdenticalRandomSequences() {
    clearLocalMaskBrushPrefixCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(16u * 1024u * 1024u);

    std::mt19937 rng(777u);
    const ImageData base = makePatternImage(128, 96, 1.3f);

    // 验证随机涂抹/擦除/撤销/重排/羽化/多组件/自动蒙版/空间效果/ROI 子区域与旧路径 0-ULP 逐比特一致。
    LocalMaskStackOptions opts{};
    LocalMaskLayer layer{};
    layer.id = "RandLayer";
    layer.amount = 88.0f;
    layer.adjustments.exposureEv = 1.4f;
    layer.adjustments.contrast = 0.2f;
    layer.adjustments.clarity = 0.25f;

    MaskComponent rasterComp{};
    rasterComp.id = "R"; rasterComp.kind = MaskComponentKind::Raster;
    rasterComp.op = MaskBooleanOp::Add; rasterComp.opacity = 75.0f;
    rasterComp.raster.image = makeTestRaster(32u, 24u, 9u);
    layer.components.push_back(rasterComp);

    MaskComponent bAdd{}; bAdd.id = "BAdd"; bAdd.kind = MaskComponentKind::Brush; bAdd.op = MaskBooleanOp::Add; bAdd.opacity = 90.0f;
    MaskComponent bSub{}; bSub.id = "BSub"; bSub.kind = MaskComponentKind::Brush; bSub.op = MaskBooleanOp::Subtract; bSub.opacity = 80.0f;
    MaskComponent bInt{}; bInt.id = "BInt"; bInt.kind = MaskComponentKind::Brush; bInt.op = MaskBooleanOp::Intersect; bInt.inverted = true;
    const float feathers[4]{0.0f, 25.0f, 65.0f, 100.0f};
    for (int i = 0; i < 18; ++i) {
        const bool erase = (i % 4 == 2);
        const bool longSt = (i % 5 == 0);
        const int pts = (i == 0) ? 1 : (longSt ? 32 : 9);
        bAdd.brush.strokes.push_back(makeStroke(rng, pts, longSt, erase, false, feathers[i % 4]));
    }
    bAdd.brush.strokes.push_back(makeStroke(rng, 6, false, false, true, 50.0f)); // 末尾混入 autoMask
    for (int i = 0; i < 6; ++i) {
        bSub.brush.strokes.push_back(makeStroke(rng, 10, false, (i == 3), false, feathers[(i + 1) % 4]));
    }
    bInt.brush.strokes.push_back(makeStroke(rng, 8, false, false, false, 40.0f));
    layer.components.push_back(std::move(bAdd));
    layer.components.push_back(std::move(bSub));
    layer.components.push_back(std::move(bInt));
    opts.layers.push_back(std::move(layer));

    SubRectMap roi{};
    roi.fullWidth = 256; roi.fullHeight = 192;
    roi.sourceX0 = 40; roi.sourceY0 = 32;
    roi.sourceSpanX = 128; roi.sourceSpanY = 96;

    auto verifyStepBitExact = [&](const char* label, const SubRectMap& subRoi) {
        setLocalMaskBrushCacheEnabledForTesting(true);
        ImageData cachedImg = base;
        applyLocalMasks(cachedImg, opts, subRoi, nullptr, false);
        std::vector<float> cachedOv;
        check(evaluateLocalMaskOverlayWeights(base, opts, 0, nullptr, subRoi, nullptr, cachedOv), label);

        setLocalMaskBrushCacheEnabledForTesting(false);
        ImageData uncachedImg = base;
        applyLocalMasks(uncachedImg, opts, subRoi, nullptr, false);
        std::vector<float> uncachedOv;
        check(evaluateLocalMaskOverlayWeights(base, opts, 0, nullptr, subRoi, nullptr, uncachedOv), label);
        setLocalMaskBrushCacheEnabledForTesting(true);

        const bool ovEq = std::memcmp(cachedOv.data(), uncachedOv.data(), cachedOv.size() * sizeof(float)) == 0;
        check(std::memcmp(cachedImg.pixels.data(), uncachedImg.pixels.data(),
                          cachedImg.pixels.size() * sizeof(RGB)) == 0, label);
        check(ovEq, label);

        // 对照测试文件内的独立旧实现（单纯画笔组件无空间滤波，逐像素 0-ULP 校验）。
        const auto& pureBrush = opts.layers[0].components[2].brush; // bSub (无 autoMask)
        const BrushGridKey grid = BrushGridKey::make(base.width, base.height, subRoi);
        const auto resolved = resolveCpuBrushComponent(pureBrush, grid, 0u);
        for (int y = 0; y < base.height; y += 3) {
            const float v = grid.roiOffsetY + ((static_cast<float>(y) + 0.5f) / static_cast<float>(base.height)) * grid.roiScaleY;
            for (int x = 0; x < base.width; x += 3) {
                const float u = grid.roiOffsetX + ((static_cast<float>(x) + 0.5f) / static_cast<float>(base.width)) * grid.roiScaleX;
                const float refA = refEvalBrushComponentOld(pureBrush, u, v, grid.scaleX, grid.scaleY, RGB(), 0.0f, base, subRoi);
                if (resolved.suffix.empty() && resolved.prefix) {
                    const float gotA = std::clamp(resolved.prefix->sampleExact(x, y), 0.0f, 1.0f);
                    if (std::memcmp(&refA, &gotA, sizeof(float)) != 0) {
                        std::cerr << "FAIL: " << label << " ref old brush mismatch at (" << x << "," << y
                                  << ") ref=" << refA << " got=" << gotA << "\n";
                        ++gFailures;
                        return;
                    }
                }
            }
        }
    };

    verifyStepBitExact("CPU bit-exact full-frame initial", SubRectMap{});
    verifyStepBitExact("CPU bit-exact 200% ROI sub-rect", roi);

    // 模拟追加、擦除、撤销与重排。
    auto& stVec = opts.layers[0].components[1].brush.strokes;
    stVec.pop_back(); // 移除末尾 autoMask，验证纯缓存组件
    verifyStepBitExact("CPU bit-exact after pop autoMask", SubRectMap{});
    stVec.push_back(makeStroke(rng, 14, false, true, false, 15.0f)); // 末尾擦除
    verifyStepBitExact("CPU bit-exact after erase append", SubRectMap{});
    stVec.pop_back(); // 撤销擦除
    verifyStepBitExact("CPU bit-exact after undo erase", SubRectMap{});
    std::swap(stVec[1], stVec[stVec.size() - 2u]); // 交换笔触顺序（顺序敏感）
    verifyStepBitExact("CPU bit-exact after stroke reorder", SubRectMap{});
    std::swap(opts.layers[0].components[1], opts.layers[0].components[2]); // 交换组件顺序
    verifyStepBitExact("CPU bit-exact after component reorder", roi);
}

void testMemoryBoundsExportBypassAndLifecycleClear() {
    clearLocalMaskBrushPrefixCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    constexpr size_t kSmallBudget = 256u * 1024u;
    setLocalMaskBrushCacheBudgetForTesting(kSmallBudget);
    resetLocalMaskBrushCacheStats();

    ImageData img = makePatternImage(200, 150);
    for (uint32_t i = 0; i < 12u; ++i) {
        auto opts = makeManyStrokesStack(10, 8, true, false, 900u + i);
        ImageData tmp = img;
        applyLocalMasks(tmp, opts, SubRectMap{}, nullptr, false);
        const auto s = getLocalMaskBrushCacheStats();
        check(s.cachedBytes <= kSmallBudget, "CPU cache stays within tight byte budget");
    }
    check(getLocalMaskBrushCacheStats().evictions > 0u, "CPU cache LRU evicts when exceeding budget");

    // 全尺寸导出旁路（> 8MP 不驻留巨型浮点前缀）。
    clearLocalMaskBrushPrefixCache();
    setLocalMaskBrushCacheBudgetForTesting(kDefaultCpuBrushPrefixCacheBytes);
    resetLocalMaskBrushCacheStats();
    {
        auto opts = makeManyStrokesStack(4, 6, false, false, 950u);
        const BrushGridKey bigGrid = BrushGridKey::make(4000, 3000, SubRectMap{}); // 12 MP > 8 MP
        const auto resolved = resolveCpuBrushComponent(opts.layers[0].components[0].brush, bigGrid, 0u);
        check(resolved.prefix == nullptr, "Full-size >8MP export must not allocate cached prefix");
        const auto s = getLocalMaskBrushCacheStats();
        check(s.exportBypasses >= 1u && s.cachedBytes == 0u, "Full-size export bypass recorded with 0 cached bytes");
    }

    // 生命周期清空：Pipeline::releaseCaches / releaseWorkspaces / 切照片必须彻底清空缓存。
    {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        auto opts = makeManyStrokesStack(6, 8, false, true, 960u);
        ImageData photoA = makePatternImage(160, 120, 0.1f);
        {
            ImageData tmp = photoA;
            applyLocalMasks(tmp, opts, SubRectMap{}, nullptr, false);
        }
        check(getLocalMaskBrushCacheStats().cachedEntries > 0u, "Apply populates CPU brush prefix cache");

        pipe.releaseCaches();
        check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
              "Pipeline::releaseCaches empties CPU brush prefix cache");

        {
            ImageData tmp = photoA;
            applyLocalMasks(tmp, opts, SubRectMap{}, nullptr, false);
        }
        check(getLocalMaskBrushCacheStats().cachedEntries > 0u, "Re-apply repopulates CPU brush prefix cache");
        pipe.releaseWorkspaces();
        check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
              "Pipeline::releaseWorkspaces empties CPU brush prefix cache");

        // 通过真实 Pipeline 渲染两张不同尺寸 RGB8 缓冲触发 sourceIdentityKey 切换，验证切照片清空缓存。
        std::vector<uint8_t> rgbA(160u * 120u * 3u, 110u);
        std::vector<uint8_t> rgbB(128u * 96u * 3u, 140u);
        const char* maskJsonA = R"json({
            "schema_version": 22,
            "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
            "edits": {
                "exposure": {"mode": "preview", "ev": 0.0},
                "local_masks": {
                    "layers": [{
                        "id": "m1", "name": "M1", "enabled": true, "inverted": false, "amount": 100.0,
                        "components": [{
                            "id": "c1", "kind": "brush", "op": "add", "inverted": false, "opacity": 100.0,
                            "brush": {
                                "strokes": [
                                    {"radius": 0.05, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.2, "y": 0.2}, {"x": 0.4, "y": 0.3}]},
                                    {"radius": 0.05, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.5, "y": 0.5}, {"x": 0.7, "y": 0.6}]},
                                    {"radius": 0.05, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.3, "y": 0.7}, {"x": 0.6, "y": 0.8}]}
                                ]
                            }
                        }],
                        "adjustments": {"exposure_ev": 1.0}
                    }]
                }
            }
        })json";
        const char* emptyJsonB = R"json({"schema_version": 22, "processing": {"family": "rawlab", "version": 3, "quality": "standard"}, "edits": {"exposure": {"mode": "preview", "ev": 0.0}}})json";
        Pipeline::RenderExecutionOptions roA{};
        roA.inputType = RenderInputType::DisplayBuffer;
        roA.inputPixelFormat = PixelBufferFormat::RGB8;
        roA.inputPixels = rgbA.data(); roA.inputWidth = 160u; roA.inputHeight = 120u;
        roA.outputTarget = RenderOutputTarget::Buffer;
        roA.outputFormat = RenderOutputFormat::RGB8;
        roA.sizeMode = RenderSizeMode::Native;
        roA.intent = RenderIntent::Preview;
        OwnedPixelBuffer outA;
        check(pipe.renderWithOptions(roA, maskJsonA, &outA) == RenderStatus::Ok, "Pipeline render photoA");
        check(getLocalMaskBrushCacheStats().cachedEntries > 0u, "Pipeline render photoA populates cache");

        Pipeline::RenderExecutionOptions roB = roA;
        roB.inputPixels = rgbB.data(); roB.inputWidth = 128u; roB.inputHeight = 96u;
        OwnedPixelBuffer outB;
        check(pipe.renderWithOptions(roB, emptyJsonB, &outB) == RenderStatus::Ok, "Pipeline render photoB");
        check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
              "Switching photo in Pipeline clears CPU brush prefix cache");
    }
}

std::string makeBrushAndRasterMaskJson() {
    std::vector<uint8_t> rasterPx(32u * 32u, 0u);
    for (size_t y = 6u; y < 26u; ++y) {
        for (size_t x = 6u; x < 26u; ++x) rasterPx[y * 32u + x] = 220u;
    }
    std::string encoded;
    check(encodeRasterMask(rasterPx.data(), 32u, 32u, 32u, encoded) == RasterMaskEncodeStatus::Ok,
          "encodeRasterMask for lifecycle cache test");
    return std::string(R"json({
        "schema_version": 28,
        "processing": {"family": "rawlab", "version": 3, "quality": "standard"},
        "edits": {
            "exposure": {"mode": "preview", "ev": 0.0},
            "local_masks": {
                "layers": [{
                    "id": "m1", "name": "M1", "enabled": true, "inverted": false, "amount": 100.0,
                    "components": [
                        {
                            "id": "r1", "kind": "raster", "op": "add", "inverted": false, "opacity": 100.0,
                            "raster": {"width": 32, "height": 32, "encoding": "zlib-r8", "data": ")json") +
           encoded +
           R"json("}
                        },
                        {
                            "id": "c1", "kind": "brush", "op": "add", "inverted": false, "opacity": 100.0,
                            "brush": {
                                "strokes": [
                                    {"radius": 0.06, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.2, "y": 0.2}, {"x": 0.45, "y": 0.35}]},
                                    {"radius": 0.06, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.5, "y": 0.5}, {"x": 0.75, "y": 0.65}]},
                                    {"radius": 0.06, "feather": 50.0, "flow": 80.0, "density": 100.0, "auto_mask": false, "erase": false, "points": [{"x": 0.25, "y": 0.7}, {"x": 0.65, "y": 0.85}]}
                                ]
                            }
                        }
                    ],
                    "adjustments": {"exposure_ev": 1.0}
                }]
            }
        }
    })json";
}

// 场景 (a)：同一会话切换到另一张照片（包括经过 invalidateRawDerivedCaches 的 RAW -> RAW 与 RAW -> Buffer），
// 必须清空画笔前缀缓存与已解码图像蒙版缓存。
void testPhotoSwitchClearsBrushAndRasterCaches() {
    clearLocalMaskBrushPrefixCache();
    clearRasterMaskDecodeCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(16u * 1024u * 1024u);

    const std::string rawA = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    const std::string rawB = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    const std::string maskJson = makeBrushAndRasterMaskJson();
    const char* emptyJson =
        R"json({"schema_version": 22, "processing": {"family": "rawlab", "version": 3, "quality": "standard"}, "edits": {"exposure": {"mode": "preview", "ev": 0.0}}})json";

    Pipeline pipe;
    pipe.setGpuConfig(GpuMode::Off);
    Pipeline::RenderExecutionOptions roRawA{};
    roRawA.inputType = RenderInputType::Raw;
    roRawA.inputPath = rawA;
    roRawA.outputTarget = RenderOutputTarget::Buffer;
    roRawA.outputFormat = RenderOutputFormat::RGB8;
    roRawA.sizeMode = RenderSizeMode::Native;
    roRawA.intent = RenderIntent::Preview;

    OwnedPixelBuffer outA;
    check(pipe.renderWithOptions(roRawA, maskJson.c_str(), &outA) == RenderStatus::Ok,
          "Case (a): RAW A with brush + raster renders");
    check(getLocalMaskBrushCacheStats().cachedBytes > 0u && getLocalMaskBrushCacheStats().cachedEntries > 0u,
          "Case (a): RAW A populates brush prefix cache");
    check(getRasterMaskDecodeCacheStats().cachedBytes > 0u && getRasterMaskDecodeCacheStats().cachedEntries > 0u,
          "Case (a): RAW A populates decoded raster mask cache");

    Pipeline::RenderExecutionOptions roRawB = roRawA;
    roRawB.inputPath = rawB;
    OwnedPixelBuffer outB;
    check(pipe.renderWithOptions(roRawB, emptyJson, &outB) == RenderStatus::Ok,
          "Case (a): switching same session to RAW B without masks renders");
    check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
          "Case (a): switching session RAW A -> RAW B frees brush prefix cache");
    check(getRasterMaskDecodeCacheStats().cachedBytes == 0u && getRasterMaskDecodeCacheStats().cachedEntries == 0u,
          "Case (a): switching session RAW A -> RAW B frees decoded raster mask cache");

    // 再测 RAW A -> DisplayBuffer B 切换。
    check(pipe.renderWithOptions(roRawA, maskJson.c_str(), &outA) == RenderStatus::Ok,
          "Case (a): re-render RAW A with brush + raster");
    check(getLocalMaskBrushCacheStats().cachedBytes > 0u && getRasterMaskDecodeCacheStats().cachedBytes > 0u,
          "Case (a): both caches populated before RAW -> Buffer switch");
    std::vector<uint8_t> rgbB(96u * 64u * 3u, 128u);
    Pipeline::RenderExecutionOptions roBufB{};
    roBufB.inputType = RenderInputType::DisplayBuffer;
    roBufB.inputPixelFormat = PixelBufferFormat::RGB8;
    roBufB.inputPixels = rgbB.data(); roBufB.inputWidth = 96u; roBufB.inputHeight = 64u;
    roBufB.outputTarget = RenderOutputTarget::Buffer;
    roBufB.outputFormat = RenderOutputFormat::RGB8;
    roBufB.sizeMode = RenderSizeMode::Native;
    roBufB.intent = RenderIntent::Preview;
    OwnedPixelBuffer outBufB;
    check(pipe.renderWithOptions(roBufB, emptyJson, &outBufB) == RenderStatus::Ok,
          "Case (a): switching RAW A -> DisplayBuffer B renders");
    check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
          "Case (a): switching session RAW A -> Buffer B frees brush prefix cache");
    check(getRasterMaskDecodeCacheStats().cachedBytes == 0u && getRasterMaskDecodeCacheStats().cachedEntries == 0u,
          "Case (a): switching session RAW A -> Buffer B frees decoded raster mask cache");
}

// 场景 (b)：最后一个会话销毁时，两类缓存彻底清空（也是内存告警释放两类缓存的途径）。
void testLastSessionDestroyClearsBrushAndRasterCaches() {
    clearLocalMaskBrushPrefixCache();
    clearRasterMaskDecodeCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(16u * 1024u * 1024u);

    const std::string rawA = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    const std::string maskJson = makeBrushAndRasterMaskJson();
    {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        Pipeline::RenderExecutionOptions roA{};
        roA.inputType = RenderInputType::Raw;
        roA.inputPath = rawA;
        roA.outputTarget = RenderOutputTarget::Buffer;
        roA.outputFormat = RenderOutputFormat::RGB8;
        roA.sizeMode = RenderSizeMode::Native;
        roA.intent = RenderIntent::Preview;
        OwnedPixelBuffer outA;
        check(pipe.renderWithOptions(roA, maskJson.c_str(), &outA) == RenderStatus::Ok,
              "Case (b): sole session renders photo with brush + raster");
        check(getLocalMaskBrushCacheStats().cachedBytes > 0u && getLocalMaskBrushCacheStats().cachedEntries > 0u,
              "Case (b): brush prefix cache populated before last session destroy");
        check(getRasterMaskDecodeCacheStats().cachedBytes > 0u && getRasterMaskDecodeCacheStats().cachedEntries > 0u,
              "Case (b): decoded raster mask cache populated before last session destroy");
    }
    check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
          "Case (b): destroying last session empties brush prefix cache");
    check(getRasterMaskDecodeCacheStats().cachedBytes == 0u && getRasterMaskDecodeCacheStats().cachedEntries == 0u,
          "Case (b): destroying last session empties decoded raster mask cache");
}

// 场景 (c)：照片仍打开期间，缩略图、导出或选区叠加辅助会话结束销毁时，绝不能清空两类缓存。
void testAuxiliarySessionEndPreservesOpenPhotoCaches() {
    clearLocalMaskBrushPrefixCache();
    clearRasterMaskDecodeCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(16u * 1024u * 1024u);

    const std::string rawA = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
    const std::string rawB = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    const std::string maskJson = makeBrushAndRasterMaskJson();
    const char* emptyJson =
        R"json({"schema_version": 22, "processing": {"family": "rawlab", "version": 3, "quality": "standard"}, "edits": {"exposure": {"mode": "preview", "ev": 0.0}}})json";

    {
        Pipeline openPhoto;
        openPhoto.setGpuConfig(GpuMode::Off);
        Pipeline::RenderExecutionOptions roA{};
        roA.inputType = RenderInputType::Raw;
        roA.inputPath = rawA;
        roA.outputTarget = RenderOutputTarget::Buffer;
        roA.outputFormat = RenderOutputFormat::RGB8;
        roA.sizeMode = RenderSizeMode::Native;
        roA.intent = RenderIntent::Preview;
        OwnedPixelBuffer outA;
        check(openPhoto.renderWithOptions(roA, maskJson.c_str(), &outA) == RenderStatus::Ok,
              "Case (c): open photo session renders brush + raster");
        const auto brushBefore = getLocalMaskBrushCacheStats();
        const auto rasterBefore = getRasterMaskDecodeCacheStats();
        check(brushBefore.cachedBytes > 0u && rasterBefore.cachedBytes > 0u,
              "Case (c): both caches populated for open photo");

        // 1) 缩略图会话（Final + LongEdge）渲染另一张照片后销毁，不得清空正在打开照片的缓存。
        {
            Pipeline thumbSession;
            thumbSession.setGpuConfig(GpuMode::Off);
            Pipeline::RenderExecutionOptions roThumb{};
            roThumb.inputType = RenderInputType::Raw;
            roThumb.inputPath = rawB;
            roThumb.outputTarget = RenderOutputTarget::Buffer;
            roThumb.outputFormat = RenderOutputFormat::RGB8;
            roThumb.sizeMode = RenderSizeMode::FitLongEdge;
            roThumb.longEdge = 32u;
            roThumb.intent = RenderIntent::Final;
            OwnedPixelBuffer outThumb;
            check(thumbSession.renderWithOptions(roThumb, emptyJson, &outThumb) == RenderStatus::Ok,
                  "Case (c): thumbnail auxiliary session renders");
        }
        check(getLocalMaskBrushCacheStats().cachedBytes >= brushBefore.cachedBytes &&
              getLocalMaskBrushCacheStats().cachedEntries >= brushBefore.cachedEntries,
              "Case (c): thumbnail session ending preserves brush prefix cache");
        check(getRasterMaskDecodeCacheStats().cachedBytes >= rasterBefore.cachedBytes &&
              getRasterMaskDecodeCacheStats().cachedEntries >= rasterBefore.cachedEntries,
              "Case (c): thumbnail session ending preserves decoded raster mask cache");

        // 2) 导出会话（Final + Native）结束后销毁，不得清空正在打开照片的缓存。
        {
            Pipeline exportSession;
            exportSession.setGpuConfig(GpuMode::Off);
            Pipeline::RenderExecutionOptions roExport{};
            roExport.inputType = RenderInputType::Raw;
            roExport.inputPath = rawB;
            roExport.outputTarget = RenderOutputTarget::Buffer;
            roExport.outputFormat = RenderOutputFormat::RGB8;
            roExport.sizeMode = RenderSizeMode::Native;
            roExport.intent = RenderIntent::Final;
            OwnedPixelBuffer outExport;
            check(exportSession.renderWithOptions(roExport, emptyJson, &outExport) == RenderStatus::Ok,
                  "Case (c): export auxiliary session renders");
        }
        check(getLocalMaskBrushCacheStats().cachedBytes >= brushBefore.cachedBytes &&
              getLocalMaskBrushCacheStats().cachedEntries >= brushBefore.cachedEntries,
              "Case (c): export session ending preserves brush prefix cache");
        check(getRasterMaskDecodeCacheStats().cachedBytes >= rasterBefore.cachedBytes &&
              getRasterMaskDecodeCacheStats().cachedEntries >= rasterBefore.cachedEntries,
              "Case (c): export session ending preserves decoded raster mask cache");

        // 3) 选区叠加/区域辅助会话渲染叠加层后销毁，不得清空正在打开照片的缓存。
        {
            Pipeline areaSession;
            areaSession.setGpuConfig(GpuMode::Off);
            check(areaSession.applyEditStateJson(maskJson.c_str()) == RenderStatus::Ok,
                  "Case (c): area session applies committed edit state");
            Pipeline::MaskOverlayOptions ov{};
            ov.layerId = "m1";
            ov.opacity = 0.6f;
            ov.tintR = 1.0f;
            OwnedPixelBuffer outOv;
            check(areaSession.renderMaskOverlayWithOptions(roA, ov, nullptr, outOv) == RenderStatus::Ok,
                  "Case (c): area auxiliary session renders mask overlay");
        }
        check(getLocalMaskBrushCacheStats().cachedBytes >= brushBefore.cachedBytes &&
              getLocalMaskBrushCacheStats().cachedEntries >= brushBefore.cachedEntries,
              "Case (c): area session ending preserves brush prefix cache");
        check(getRasterMaskDecodeCacheStats().cachedBytes >= rasterBefore.cachedBytes &&
              getRasterMaskDecodeCacheStats().cachedEntries >= rasterBefore.cachedEntries,
              "Case (c): area session ending preserves decoded raster mask cache");
    }
    // 当最后打开的照片会话也销毁后，两类缓存才应被彻底清空。
    check(getLocalMaskBrushCacheStats().cachedBytes == 0u && getLocalMaskBrushCacheStats().cachedEntries == 0u,
          "Case (c): brush prefix cache clears once the last open photo session is destroyed");
    check(getRasterMaskDecodeCacheStats().cachedBytes == 0u && getRasterMaskDecodeCacheStats().cachedEntries == 0u,
          "Case (c): decoded raster mask cache clears once the last open photo session is destroyed");
}

void testTwoThreadConcurrency() {
    clearLocalMaskBrushPrefixCache();
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(8u * 1024u * 1024u);

    const ImageData base = makePatternImage(120, 90, 0.5f);
    const auto optsA = makeManyStrokesStack(40, 10, false, true, 1201u);
    const auto optsB = makeManyStrokesStack(40, 10, true, false, 1202u);

    setLocalMaskBrushCacheEnabledForTesting(false);
    ImageData refA = base, refB = base;
    applyLocalMasks(refA, optsA, SubRectMap{}, nullptr, false);
    applyLocalMasks(refB, optsB, SubRectMap{}, nullptr, false);
    std::vector<float> refOvA;
    evaluateLocalMaskOverlayWeights(base, optsA, 0, nullptr, SubRectMap{}, nullptr, refOvA);
    setLocalMaskBrushCacheEnabledForTesting(true);

    std::atomic<int> threadErrors{0};
    std::thread t1([&]() {
        for (int i = 0; i < 30; ++i) {
            ImageData out = base;
            applyLocalMasks(out, optsA, SubRectMap{}, nullptr, false);
            if (std::memcmp(out.pixels.data(), refA.pixels.data(), refA.pixels.size() * sizeof(RGB)) != 0) {
                ++threadErrors;
            }
            if (i % 7 == 3) clearLocalMaskBrushPrefixCache();
        }
    });
    std::thread t2([&]() {
        for (int i = 0; i < 30; ++i) {
            ImageData out = base;
            applyLocalMasks(out, optsB, SubRectMap{}, nullptr, false);
            if (std::memcmp(out.pixels.data(), refB.pixels.data(), refB.pixels.size() * sizeof(RGB)) != 0) {
                ++threadErrors;
            }
            std::vector<float> ov;
            evaluateLocalMaskOverlayWeights(base, optsA, 0, nullptr, SubRectMap{}, nullptr, ov);
            if (std::memcmp(ov.data(), refOvA.data(), refOvA.size() * sizeof(float)) != 0) {
                ++threadErrors;
            }
        }
    });
    t1.join();
    t2.join();
    check(threadErrors.load() == 0, "Two-thread concurrent preview + overlay + clear produces 0 mismatches");
}

#if defined(SONY2FUJI_ENABLE_METAL)
// 在每一个取消点取消一次，随后的画面必须与全新渲染器一致。
void testMetalCancelledRenderLeavesNoStalePrefix() {
    const int w = 320, h = 214;
    if (!queryMetalPhotoCapabilities(static_cast<uint32_t>(w), static_cast<uint32_t>(h)).ready) return;
    const ImageData base = makePatternImage(w, h, 0.4f);
    std::mt19937 rng(701u);
    const auto before = makeManyStrokesStack(40, 12, false, false, 700u);
    auto after = before;
    after.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 12, false, false, false, 60.0f));

    auto render = [&](MetalPhotoRenderer& renderer, const LocalMaskStackOptions& masks, ImageData& out) {
        RenderParams params{};
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Preview;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = masks;
        return renderer.renderWithOutcome(base, ColorSpace::sRGB, params,
            static_cast<uint32_t>(w), static_cast<uint32_t>(h), 101u, out).succeeded();
    };
    ImageData want;
    {
        MetalPhotoRenderer fresh;
        check(render(fresh, after, want), "Reference render succeeds");
    }
    struct Trip { int at = 0; int polls = 0; } trip;
    int cancelledRounds = 0;
    for (int at = 1; at < 200; ++at) {
        MetalPhotoRenderer renderer;
        ImageData scratch, got;
        check(render(renderer, before, scratch), "First render succeeds");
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
        check(render(renderer, after, got), "Render after a cancelled one succeeds");
        float maxDiff = 0.0f;
        for (size_t i = 0; i < want.pixels.size(); ++i) {
            maxDiff = std::max({maxDiff, std::abs(got.pixels[i].r - want.pixels[i].r),
                std::abs(got.pixels[i].g - want.pixels[i].g), std::abs(got.pixels[i].b - want.pixels[i].b)});
        }
        check(maxDiff <= 2.0e-3f, "A cancelled render leaves no stale brush prefix behind");
    }
    check(cancelledRounds > 0, "Cancellation was exercised");
}

void testMetalGpuParityAndColdWarmUndo() {
    clearLocalMaskBrushPrefixCache();
    const int w = 320, h = 214;
    if (!queryMetalPhotoCapabilities(static_cast<uint32_t>(w), static_cast<uint32_t>(h)).ready) return;
    MetalPhotoRenderer metalRenderer;
    const ImageData base = makePatternImage(w, h, 0.9f);

    auto compareGpuVsCpu = [&](const char* label, const LocalMaskStackOptions& opts, const SubRectMap& roi, uint64_t rev) {
        RenderParams params{};
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Preview;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = opts;
        params.roiMap = roi;

        ImageData gpuOut;
        const auto outcome = metalRenderer.renderWithOutcome(
            base, ColorSpace::sRGB, params, static_cast<uint32_t>(w), static_cast<uint32_t>(h), rev, gpuOut);
        check(outcome.succeeded(), label);

        ImageData cpuOut = base;
        CpuStagePass cpuPass{};
        cpuPass.displayInput = true;
        cpuPass.analysisWidth = w;
        cpuPass.analysisHeight = h;
        cpuPass.roiMap = roi;
        RenderParams cpuParams = params;
        check(runCpuStageChain(cpuOut, cpuParams, cpuPass) == RenderStatus::Ok, label);

        check(gpuOut.width == cpuOut.width && gpuOut.height == cpuOut.height, label);
        auto toU8 = [](float lin) -> int {
            const float c = std::clamp(lin, 0.0f, 1.0f);
            const float s = (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
            return std::clamp(static_cast<int>(std::lround(s * 255.0f)), 0, 255);
        };
        int maxDiff = 0;
        double sumDiff = 0.0;
        for (size_t i = 0; i < gpuOut.pixels.size(); ++i) {
            const int dr = std::abs(toU8(gpuOut.pixels[i].r) - toU8(cpuOut.pixels[i].r));
            const int dg = std::abs(toU8(gpuOut.pixels[i].g) - toU8(cpuOut.pixels[i].g));
            const int db = std::abs(toU8(gpuOut.pixels[i].b) - toU8(cpuOut.pixels[i].b));
            maxDiff = std::max({maxDiff, dr, dg, db});
            sumDiff += static_cast<double>(dr + dg + db);
        }
        const double meanDiff = sumDiff / static_cast<double>(gpuOut.pixels.size() * 3u);
        std::cout << "[GPU parity] " << label << ": maxDnDiff=" << maxDiff << " meanDnDiff=" << meanDiff << "\n";
        check(maxDiff <= 2, label);
    };

    // 480 短笔：冷态 -> 热态拖动 -> 新增一笔 -> 撤销 -> 200% ROI 平移。
    auto opts480 = makeManyStrokesStack(480, 12, false, true, 2001u);
    opts480.layers[0].components[1].brush.strokes[10].erase = true; // 含组件内擦除与多组件折叠
    opts480.layers[0].components[2].opacity = 75.0f;                 // 含 <100% 不透明度折叠
    compareGpuVsCpu("Metal 480 short cold", opts480, SubRectMap{}, 101u);
    opts480.layers[0].components.back().brush.strokes.back().points.push_back(MaskPoint{0.55f, 0.55f});
    compareGpuVsCpu("Metal 480 short warm drag", opts480, SubRectMap{}, 101u);
    std::mt19937 rng(2002u);
    opts480.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 6, false, false, false, 60.0f));
    compareGpuVsCpu("Metal 481 incremental append", opts480, SubRectMap{}, 101u);
    opts480.layers[0].components.back().brush.strokes.pop_back();
    compareGpuVsCpu("Metal 480 undo", opts480, SubRectMap{}, 101u);

    SubRectMap panRoi{};
    panRoi.fullWidth = 640; panRoi.fullHeight = 428;
    panRoi.sourceX0 = 120; panRoi.sourceY0 = 90;
    panRoi.sourceSpanX = 320; panRoi.sourceSpanY = 214;
    compareGpuVsCpu("Metal 480 200% ROI pan", opts480, panRoi, 101u);

    // 120 长笔（冷态 + 热态）
    auto opts120Long = makeManyStrokesStack(120, 60, true, false, 2003u);
    compareGpuVsCpu("Metal 120 long cold", opts120Long, SubRectMap{}, 101u);
    opts120Long.layers[0].components.back().brush.strokes.back().points.push_back(MaskPoint{0.62f, 0.42f});
    compareGpuVsCpu("Metal 120 long warm", opts120Long, SubRectMap{}, 101u);

    // 8 层蒙版强调整 + 图像蒙版
    LocalMaskStackOptions eightStrong{};
    for (int li = 0; li < 8; ++li) {
        auto s = makeManyStrokesStack(40, 10, false, true, 2100u + static_cast<uint32_t>(li));
        s.layers[0].id = "S" + std::to_string(li);
        s.layers[0].adjustments.exposureEv = (li % 2 == 0) ? 1.8f : -1.2f;
        s.layers[0].adjustments.contrast = 0.35f;
        s.layers[0].adjustments.saturation = 0.4f;
        eightStrong.layers.push_back(std::move(s.layers[0]));
    }
    compareGpuVsCpu("Metal 8 masks strong adjustments cold", eightStrong, SubRectMap{}, 101u);
    eightStrong.layers[7].components.back().brush.strokes.back().points.push_back(MaskPoint{0.48f, 0.52f});
    compareGpuVsCpu("Metal 8 masks strong adjustments warm", eightStrong, SubRectMap{}, 101u);

    // 切照片与释放工作区清空 GPU 前缀池
    check(metalRenderer.workspaceBytes() > 0u, "Metal workspace holds resident prefix before release");
    metalRenderer.releaseSourceCache();
    metalRenderer.releaseWorkspace();
    check(metalRenderer.workspaceBytes() == 0u, "Metal releaseWorkspace releases GPU brush prefix buffer completely");
}
#endif

#if defined(SONY2FUJI_ENABLE_GLES)
// GLES：在每一个取消点取消一次，随后的画面（含中间穿插无蒙版帧）必须与全新渲染器一致。
void testGlesCancelledRenderLeavesNoStalePrefix() {
    const int w = 320, h = 214;
    const ImageData base = makePatternImage(w, h, 0.4f);
    std::mt19937 rng(701u);
    const auto before = makeManyStrokesStack(40, 12, false, false, 700u);
    auto after = before;
    after.layers[0].components.back().brush.strokes.push_back(makeStroke(rng, 12, false, false, false, 60.0f));
    const LocalMaskStackOptions emptyMasks{};

    auto renderOutcome = [&](GlesPhotoRenderer& renderer, const LocalMaskStackOptions& masks, ImageData& out) {
        RenderParams params{};
        params.inputType = RenderInputType::DisplayBuffer;
        params.outputTarget = RenderOutputTarget::Buffer;
        params.outputFormat = RenderOutputFormat::RGB8;
        params.sizeMode = RenderSizeMode::Native;
        params.intent = RenderIntent::Preview;
        params.displayInput = true;
        params.processingVersion = ProcessingVersion::C5V2;
        params.localMasks = masks;
        return renderer.renderWithOutcome(base, ColorSpace::sRGB, params,
            static_cast<uint32_t>(w), static_cast<uint32_t>(h), 101u, out);
    };

    ImageData want;
    {
        GlesPhotoRenderer fresh;
        const auto refOut = renderOutcome(fresh, after, want);
        if (refOut.fault == GpuBackendFault::NoAdapter) return;
        check(refOut.succeeded(), "GLES cancel test reference render succeeds");
    }

    struct Trip { int at = 0; int polls = 0; } trip;
    int cancelledRounds = 0;
    int wrongAfter = 0;
    for (int at = 1; at < 200; ++at) {
        GlesPhotoRenderer renderer;
        ImageData scratch, got;
        check(renderOutcome(renderer, before, scratch).succeeded(), "GLES cancel test first render succeeds");
        bool cancelled = false;
        trip = {at, 0};
        try {
            ProcessingCancellationScope scope({[](void* ctx) -> int32_t {
                auto& t = *static_cast<Trip*>(ctx);
                return ++t.polls >= t.at ? 1 : 0;
            }, &trip});
            (void)renderOutcome(renderer, after, scratch);
        } catch (const ProcessingCancelled&) {
            cancelled = true;
        }
        if (!cancelled) break;
        ++cancelledRounds;
        // 偶数轮在取消后穿插一帧无蒙版渲染，确保后续 confirmFrame 不会误确认已取消的前缀槽位。
        if ((at & 1) == 0) {
            check(renderOutcome(renderer, emptyMasks, scratch).succeeded(),
                  "GLES non-mask render after cancel succeeds");
        }
        check(renderOutcome(renderer, after, got).succeeded(), "GLES render after a cancelled one succeeds");
        float maxDiff = 0.0f;
        for (size_t i = 0; i < want.pixels.size(); ++i) {
            maxDiff = std::max({maxDiff, std::abs(got.pixels[i].r - want.pixels[i].r),
                std::abs(got.pixels[i].g - want.pixels[i].g), std::abs(got.pixels[i].b - want.pixels[i].b)});
        }
        if (maxDiff > 2.0e-3f) {
            ++wrongAfter;
            std::cerr << "[GLES cancel] poll " << at << ": maxDiff=" << maxDiff << "\n";
        }
    }
    std::cout << "[GLES cancel] cancelledRounds=" << cancelledRounds << " wrongAfter=" << wrongAfter << "\n";
    check(cancelledRounds > 0, "GLES cancellation was exercised");
    check(wrongAfter == 0, "GLES cancelled render leaves no stale brush prefix behind");
}
#endif

// 与 Linux 胶片条相同的退出顺序：静态对象先于两类缓存构造，因此晚于它们析构，最后一个会话在那时才结束。
// 缓存若已析构，进程会在 main 返回后崩溃，退出码不为 0。
struct SessionHeldUntilExit {
    std::unique_ptr<Pipeline> session;
} gSessionHeldUntilExit;

void testSessionHeldByStaticObjectSurvivesProcessExit() {
    setLocalMaskBrushCacheEnabledForTesting(true);
    setLocalMaskBrushCacheBudgetForTesting(16u * 1024u * 1024u);
    gSessionHeldUntilExit.session = std::make_unique<Pipeline>();
    Pipeline& pipe = *gSessionHeldUntilExit.session;
    pipe.setGpuConfig(GpuMode::Off);
    std::vector<uint8_t> rgb(96u * 64u * 3u, 128u);
    Pipeline::RenderExecutionOptions ro{};
    ro.inputType = RenderInputType::DisplayBuffer;
    ro.inputPixelFormat = PixelBufferFormat::RGB8;
    ro.inputPixels = rgb.data(); ro.inputWidth = 96u; ro.inputHeight = 64u;
    ro.outputTarget = RenderOutputTarget::Buffer;
    ro.outputFormat = RenderOutputFormat::RGB8;
    ro.sizeMode = RenderSizeMode::Native;
    ro.intent = RenderIntent::Preview;
    OwnedPixelBuffer out;
    check(pipe.renderWithOptions(ro, makeBrushAndRasterMaskJson().c_str(), &out) == RenderStatus::Ok,
          "Session held until exit renders brush + raster");
    check(getLocalMaskBrushCacheStats().cachedEntries > 0u && getRasterMaskDecodeCacheStats().cachedEntries > 0u,
          "Both caches still hold entries when main returns");
}

} // namespace

int main() {
    testIncrementalWorkBoundsCpuAndGpu();
    testUnconfirmedGpuFrameIsRebuilt();
    testBoundedGpuDispatchInvariant();
    testCpuBitIdenticalRandomSequences();
    testMemoryBoundsExportBypassAndLifecycleClear();
    testPhotoSwitchClearsBrushAndRasterCaches();
    testLastSessionDestroyClearsBrushAndRasterCaches();
    testAuxiliarySessionEndPreservesOpenPhotoCaches();
    testTwoThreadConcurrency();
#if defined(SONY2FUJI_ENABLE_METAL)
    testMetalGpuParityAndColdWarmUndo();
    testMetalCancelledRenderLeavesNoStalePrefix();
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    testGlesCancelledRenderLeavesNoStalePrefix();
#endif
    testSessionHeldByStaticObjectSurvivesProcessExit();
    if (gFailures != 0) {
        std::cerr << gFailures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: local_masks_brush_cache_tests\n";
    return 0;
}
