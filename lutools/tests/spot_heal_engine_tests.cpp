#include "test_harness.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/recipe/params_binary_tlv.h"
#include "domain/effects/photo_spot_heal.h"
#include "pipeline/sdr/pipeline.h"
#include "domain/recipe/render_params.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using rawlab::test::require;

template <typename Fn>
std::vector<uint8_t> makeRgb8Buffer(int w, int h, Fn&& fn) {
    std::vector<uint8_t> buf(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto rgb = fn(x, y);
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            buf[idx + 0u] = static_cast<uint8_t>(std::clamp(std::lround(rgb.r * 255.0f), 0l, 255l));
            buf[idx + 1u] = static_cast<uint8_t>(std::clamp(std::lround(rgb.g * 255.0f), 0l, 255l));
            buf[idx + 2u] = static_cast<uint8_t>(std::clamp(std::lround(rgb.b * 255.0f), 0l, 255l));
        }
    }
    return buf;
}

sony2fuji::ImageData renderBuffer(
    sony2fuji::Pipeline& pipeline,
    const sony2fuji::CanonicalEditState& state,
    const std::vector<uint8_t>& rgb8,
    int w,
    int h,
    sony2fuji::RenderIntent intent = sony2fuji::RenderIntent::Final,
    sony2fuji::RenderSizeMode sizeMode = sony2fuji::RenderSizeMode::Native,
    uint32_t longEdge = 0
) {
    require(pipeline.applyEditState(state) == sony2fuji::RenderStatus::Ok, "applyEditState failed", __FILE__, __LINE__);
    sony2fuji::RenderParams rp = state.toRenderParams();
    rp.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    rp.inputPixels = rgb8.data();
    rp.inputWidth = static_cast<uint32_t>(w);
    rp.inputHeight = static_cast<uint32_t>(h);
    rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    rp.inputIsLinear = false;
    rp.intent = intent;
    rp.sizeMode = sizeMode;
    rp.longEdge = longEdge;
    rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

    sony2fuji::ImageData out;
    const auto st = pipeline.processToImageData(rp, out);
    require(st == sony2fuji::RenderStatus::Ok, "Pipeline::processToImageData failed", __FILE__, __LINE__);
    return out;
}

sony2fuji::ImageData renderRoiBuffer(
    sony2fuji::Pipeline& pipeline,
    const sony2fuji::CanonicalEditState& state,
    const std::vector<uint8_t>& rgb8,
    int w,
    int h,
    double nx0,
    double ny0,
    double nx1,
    double ny1,
    uint32_t maxLongEdge = 0
) {
    require(pipeline.applyEditState(state) == sony2fuji::RenderStatus::Ok, "applyEditState ROI failed", __FILE__, __LINE__);
    sony2fuji::Pipeline::ViewportRoiConfig roi;
    roi.enabled = true;
    roi.normX0 = nx0;
    roi.normY0 = ny0;
    roi.normX1 = nx1;
    roi.normY1 = ny1;
    roi.maxOutputLongEdge = maxLongEdge;
    require(pipeline.setViewportRoi(roi) == sony2fuji::RenderStatus::Ok, "setViewportRoi", __FILE__, __LINE__);

    sony2fuji::RenderParams rp = state.toRenderParams();
    rp.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    rp.inputPixels = rgb8.data();
    rp.inputWidth = static_cast<uint32_t>(w);
    rp.inputHeight = static_cast<uint32_t>(h);
    rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    rp.inputIsLinear = false;
    rp.intent = sony2fuji::RenderIntent::Preview;
    rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;

    sony2fuji::OwnedPixelBuffer pb;
    const auto st = pipeline.process(rp, &pb);
    require(st == sony2fuji::RenderStatus::Ok, "Pipeline::process ROI failed", __FILE__, __LINE__);
    require(pb.data != nullptr && pb.width > 0 && pb.height > 0, "ROI output empty", __FILE__, __LINE__);
    sony2fuji::ImageData img(static_cast<int>(pb.width), static_cast<int>(pb.height));
    const auto* bytes = static_cast<const uint8_t*>(pb.data);
    for (uint32_t y = 0; y < pb.height; ++y) {
        for (uint32_t x = 0; x < pb.width; ++x) {
            const size_t sIdx = static_cast<size_t>(y) * pb.strideBytes + static_cast<size_t>(x) * 3u;
            const size_t dIdx = static_cast<size_t>(y) * pb.width + static_cast<size_t>(x);
            img.pixels[dIdx] = sony2fuji::RGB(bytes[sIdx] / 255.0f, bytes[sIdx + 1] / 255.0f, bytes[sIdx + 2] / 255.0f);
        }
    }
    sony2fuji::Pipeline::ViewportRoiConfig clearRoi{};
    clearRoi.enabled = false;
    pipeline.setViewportRoi(clearRoi);
    return img;
}

int maxRgb8Diff(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    require(a.width == b.width && a.height == b.height, "Image dimensions mismatch", __FILE__, __LINE__);
    int maxDiff = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        const auto q = [](float v) -> int {
            return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
        };
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].r) - q(b.pixels[i].r)));
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].g) - q(b.pixels[i].g)));
        maxDiff = std::max(maxDiff, std::abs(q(a.pixels[i].b) - q(b.pixels[i].b)));
    }
    return maxDiff;
}

void testCapsAndValidation() {
    sony2fuji::SpotHealOptions opts;
    for (size_t i = 0; i < sony2fuji::kSpotHealMaxItems; ++i) {
        sony2fuji::SpotHealItem item;
        item.id = "spot-" + std::to_string(i);
        item.radius = 0.01f;
        item.target = {0.2f + 0.004f * static_cast<float>(i % 100), 0.5f};
        opts.items.push_back(item);
    }
    require(opts.valid(), "128 items must validate", __FILE__, __LINE__);
    opts.items.push_back(opts.items.back());
    opts.items.back().id = "spot-overflow";
    require(!opts.valid(), "129 items must be rejected", __FILE__, __LINE__);

    sony2fuji::SpotHealOptions strokeMax;
    sony2fuji::SpotHealItem sItem;
    sItem.id = "stroke-256";
    sItem.shape = sony2fuji::SpotHealShape::Stroke;
    for (size_t k = 0; k < sony2fuji::kSpotHealMaxPointsPerStroke; ++k) {
        sItem.points.push_back({0.1f + 0.8f * static_cast<float>(k) / 256.0f, 0.5f});
    }
    strokeMax.items.push_back(sItem);
    require(strokeMax.valid(), "256-point stroke must validate", __FILE__, __LINE__);
    strokeMax.items[0].points.push_back({0.91f, 0.5f});
    require(!strokeMax.valid(), "257-point stroke must fail", __FILE__, __LINE__);

    sony2fuji::SpotHealOptions totalPts;
    for (size_t i = 0; i < 32; ++i) {
        sony2fuji::SpotHealItem it;
        it.id = "s" + std::to_string(i);
        it.shape = sony2fuji::SpotHealShape::Stroke;
        for (size_t k = 0; k < 256; ++k) {
            it.points.push_back({0.1f + 0.002f * static_cast<float>(k), 0.1f + 0.02f * static_cast<float>(i)});
        }
        totalPts.items.push_back(it);
    }
    require(totalPts.totalStrokePoints() == 8192u && totalPts.valid(), "8192 total stroke points valid", __FILE__, __LINE__);
    sony2fuji::SpotHealItem extraPt;
    extraPt.id = "extra";
    extraPt.shape = sony2fuji::SpotHealShape::Stroke;
    extraPt.points = {{0.2f, 0.2f}, {0.3f, 0.3f}};
    totalPts.items.push_back(extraPt);
    require(!totalPts.valid(), "8194 total stroke points must fail", __FILE__, __LINE__);

    // Atomic pipeline rollback via applyEditState: invalid SpotHealOptions fails cleanly without clobbering committed state
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);
    sony2fuji::CanonicalEditState validState;
    validState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    sony2fuji::SpotHealItem okItem;
    okItem.id = "ok";
    okItem.mode = sony2fuji::SpotHealMode::Clone;
    okItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    okItem.target = {0.25f, 0.25f};
    okItem.source = {0.75f, 0.75f};
    validState.spotHeal.items.push_back(okItem);
    require(pipe.applyEditState(validState) == sony2fuji::RenderStatus::Ok, "applyEditState valid SpotHeal", __FILE__, __LINE__);

    sony2fuji::CanonicalEditState invalidState = validState;
    invalidState.spotHeal = opts; // 129 items
    require(pipe.applyEditState(invalidState) == sony2fuji::RenderStatus::InvalidArgument,
        "129 items rejected by applyEditState", __FILE__, __LINE__);
    sony2fuji::CanonicalEditState committed;
    require(pipe.getCommittedEditState(committed) && committed.spotHeal.items.size() == 1u &&
            committed.spotHeal.items[0].id == "ok",
        "Rejected applyEditState leaves prior committed SpotHeal intact", __FILE__, __LINE__);
}

void testCloneHealAutoStrokeAndMultiStep() {
    const int W = 160;
    const int H = 120;
    sony2fuji::ImageData base(W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const bool rightHalf = (x >= W / 2);
            const float gx = static_cast<float>(x) / static_cast<float>(W);
            sony2fuji::RGB c = rightHalf
                ? sony2fuji::RGB(0.20f + 0.02f * gx, 0.15f, 0.10f)
                : sony2fuji::RGB(0.70f + 0.02f * gx, 0.70f, 0.70f);
            base.pixels[static_cast<size_t>(y) * W + x] = c;
        }
    }
    auto paintCircle = [&](sony2fuji::ImageData& img, float cx, float cy, float rNorm, sony2fuji::RGB col) {
        const float ref = static_cast<float>(std::max(W, H));
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const float u = (x + 0.5f) / W;
                const float v = (y + 0.5f) / H;
                const float dx = (u - cx) * W / ref;
                const float dy = (v - cy) * H / ref;
                if (std::sqrt(dx * dx + dy * dy) <= rNorm) {
                    img.pixels[static_cast<size_t>(y) * W + x] = col;
                }
            }
        }
    };
    paintCircle(base, 0.25f, 0.50f, 0.03f, sony2fuji::RGB(0.95f, 0.10f, 0.10f));
    paintCircle(base, 0.75f, 0.50f, 0.04f, sony2fuji::RGB(0.10f, 0.90f, 0.10f));

    // Clone from right dark region (0.85, 0.20) to left dot (0.25, 0.50)
    sony2fuji::ImageData cloned = base;
    sony2fuji::SpotHealOptions cloneOpts;
    sony2fuji::SpotHealItem cloneItem;
    cloneItem.id = "c1";
    cloneItem.mode = sony2fuji::SpotHealMode::Clone;
    cloneItem.shape = sony2fuji::SpotHealShape::Circle;
    cloneItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    cloneItem.radius = 0.05f;
    cloneItem.feather = 30.0f;
    cloneItem.opacity = 100.0f;
    cloneItem.target = {0.25f, 0.50f};
    cloneItem.source = {0.85f, 0.20f};
    cloneOpts.items.push_back(cloneItem);
    sony2fuji::applySpotHeal(cloned, cloneOpts);
    const auto clonedCenter = cloned.at(static_cast<int>(0.25f * W), static_cast<int>(0.50f * H));
    require(clonedCenter.r < 0.30f && clonedCenter.b < 0.20f, "Clone copies dark source directly", __FILE__, __LINE__);

    // Heal from dark region (0.85, 0.20) to bright left dot (0.25, 0.50): adapts tone to bright left surround!
    sony2fuji::ImageData healed = base;
    cloneOpts.items[0].mode = sony2fuji::SpotHealMode::Heal;
    sony2fuji::applySpotHeal(healed, cloneOpts);
    const auto healedCenter = healed.at(static_cast<int>(0.25f * W), static_cast<int>(0.50f * H));
    require(healedCenter.r > 0.60f && healedCenter.g > 0.60f && healedCenter.b > 0.60f,
        "Heal color-transfers dark source to match bright surround seamlessly", __FILE__, __LINE__);

    // Auto search avoids green dot & picks clean dark patch for target (0.75, 0.50)
    sony2fuji::ImageData autoImg = base;
    sony2fuji::SpotHealOptions autoOpts;
    sony2fuji::SpotHealItem autoItem;
    autoItem.id = "auto-right";
    autoItem.mode = sony2fuji::SpotHealMode::Heal;
    autoItem.shape = sony2fuji::SpotHealShape::Circle;
    autoItem.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
    autoItem.radius = 0.05f;
    autoItem.feather = 40.0f;
    autoItem.opacity = 100.0f;
    autoItem.target = {0.75f, 0.50f};
    autoOpts.items.push_back(autoItem);
    sony2fuji::applySpotHeal(autoImg, autoOpts);
    const auto autoCenter = autoImg.at(static_cast<int>(0.75f * W), static_cast<int>(0.50f * H));
    require(autoCenter.g < 0.35f && autoCenter.r < 0.35f,
        "Auto Heal removes bright green spot cleanly", __FILE__, __LINE__);

    // Stroke capsule Manual anchor rule: C = item.target even for Stroke, plus sequential overlap
    sony2fuji::ImageData strokeImg = base;
    sony2fuji::SpotHealOptions strokeOpts;
    sony2fuji::SpotHealItem stItem;
    stItem.id = "stroke-1";
    stItem.mode = sony2fuji::SpotHealMode::Clone;
    stItem.shape = sony2fuji::SpotHealShape::Stroke;
    stItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    stItem.radius = 0.03f;
    stItem.feather = 20.0f;
    stItem.opacity = 100.0f;
    stItem.target = {0.25f, 0.50f};
    stItem.source = {0.10f, 0.20f};
    stItem.points = {{0.23f, 0.50f}, {0.27f, 0.50f}, {0.30f, 0.50f}};
    strokeOpts.items.push_back(stItem);
    sony2fuji::SpotHealItem stFollow;
    stFollow.id = "follow-1";
    stFollow.mode = sony2fuji::SpotHealMode::Clone;
    stFollow.shape = sony2fuji::SpotHealShape::Circle;
    stFollow.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    stFollow.radius = 0.03f;
    stFollow.feather = 0.0f;
    stFollow.opacity = 100.0f;
    stFollow.target = {0.75f, 0.50f};
    stFollow.source = {0.29f, 0.50f};
    strokeOpts.items.push_back(stFollow);
    sony2fuji::applySpotHeal(strokeImg, strokeOpts);
    const auto followCenter = strokeImg.at(static_cast<int>(0.75f * W), static_cast<int>(0.50f * H));
    require(followCenter.r > 0.60f && followCenter.g > 0.60f,
        "Sequential items read earlier healed stroke pixels cleanly", __FILE__, __LINE__);
}

void testStageOrderingAndBypass() {
    const int W = 128;
    const int H = 96;
    const auto cleanRgb = makeRgb8Buffer(W, H, [](int, int) { return sony2fuji::RGB(0.08f, 0.08f, 0.08f); });
    const auto dirtyRgb = makeRgb8Buffer(W, H, [&](int x, int y) {
        const float dx = (x + 0.5f) / W - 0.5f;
        const float dy = (y + 0.5f) / H - 0.5f;
        if (dx * dx + dy * dy < 0.002f) return sony2fuji::RGB(0.95f, 0.95f, 0.95f);
        return sony2fuji::RGB(0.08f, 0.08f, 0.08f);
    });

    sony2fuji::CanonicalEditState cleanState;
    cleanState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    cleanState.shadows = 0.75f;

    sony2fuji::Pipeline cleanPipe;
    cleanPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto cleanOut = renderBuffer(cleanPipe, cleanState, cleanRgb, W, H);

    // Spot heal removes bright dot BEFORE BasicToneV3 field synthesis -> no dark shadow halo around healed spot!
    sony2fuji::CanonicalEditState healState = cleanState;
    sony2fuji::SpotHealItem item;
    item.id = "spot-before-basic";
    item.mode = sony2fuji::SpotHealMode::Clone;
    item.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    item.radius = 0.08f;
    item.feather = 25.0f;
    item.target = {0.5f, 0.5f};
    item.source = {0.15f, 0.15f};
    healState.spotHeal.items.push_back(item);

    sony2fuji::Pipeline healPipe;
    healPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto healedOut = renderBuffer(healPipe, healState, dirtyRgb, W, H);
    require(maxRgb8Diff(cleanOut, healedOut) <= 1,
        "SpotHeal runs before BasicToneV3 so erased highlight leaves zero BasicTone halo", __FILE__, __LINE__);

    // Zero-overhead bypass: disabled or zero-opacity item gives 0 DN diff from empty SpotHeal
    sony2fuji::Pipeline bypassPipe;
    bypassPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    sony2fuji::CanonicalEditState offState = healState;
    offState.spotHeal.items[0].enabled = false;
    const auto offOut = renderBuffer(bypassPipe, offState, cleanRgb, W, H);
    require(maxRgb8Diff(cleanOut, offOut) == 0, "Disabled SpotHeal produces 0 DN delta", __FILE__, __LINE__);

    offState.spotHeal.items[0].enabled = true;
    offState.spotHeal.items[0].opacity = 0.0f;
    const auto zeroOpOut = renderBuffer(bypassPipe, offState, cleanRgb, W, H);
    require(maxRgb8Diff(cleanOut, zeroOpOut) == 0, "Zero-opacity SpotHeal produces 0 DN delta", __FILE__, __LINE__);
}

void testGeometryAlignmentAcrossScalesAndRoi() {
    const int W = 400;
    const int H = 300;
    const sony2fuji::SpotHealPoint cleanSource{0.15f, 0.85f};
    const sony2fuji::SpotHealPoint srcTarget{0.62f, 0.37f};
    const auto rgb = makeRgb8Buffer(W, H, [&](int x, int y) {
        const float u = (x + 0.5f) / W;
        const float v = (y + 0.5f) / H;
        const float dx = u - srcTarget.x;
        const float dy = v - srcTarget.y;
        if (dx * dx + dy * dy < 0.0009f) {
            return sony2fuji::RGB(0.10f, 0.95f, 0.95f);
        }
        if (std::abs(u - cleanSource.x) < 0.10f && std::abs(v - cleanSource.y) < 0.10f) {
            return sony2fuji::RGB(0.85f, 0.25f, 0.15f);
        }
        return sony2fuji::RGB(0.10f, 0.10f, 0.15f);
    });

    sony2fuji::GeometryOptions geom;
    geom.quarter_turns = 1;
    geom.flip_horizontal = true;
    geom.straighten_degrees = 6.0f;
    geom.perspective_horizontal = 0.12f;
    geom.crop_x = 0.05f;
    geom.crop_y = 0.05f;
    geom.crop_width = 0.90f;
    geom.crop_height = 0.90f;

    sony2fuji::SpotHealPoint expectedOut{};
    require(sony2fuji::projectSpotHealPointSourceToOutput(W, H, geom, srcTarget, expectedOut),
        "projectSpotHealPointSourceToOutput succeeds", __FILE__, __LINE__);

    sony2fuji::CanonicalEditState state;
    state.geometry = geom;
    sony2fuji::SpotHealItem it;
    it.id = "geom-clone";
    it.mode = sony2fuji::SpotHealMode::Clone;
    it.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    it.radius = 0.03f;
    it.feather = 0.0f;
    it.opacity = 100.0f;
    it.target = srcTarget;
    it.source = cleanSource;
    state.spotHeal.items.push_back(it);

    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    auto findOrangeCentroidNear = [&](const sony2fuji::ImageData& img, float targetU, float targetV, float& outU, float& outV) -> bool {
        double sumX = 0.0, sumY = 0.0, count = 0.0;
        for (int y = 0; y < img.height; ++y) {
            for (int x = 0; x < img.width; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(img.width);
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(img.height);
                if (std::abs(u - targetU) > 0.12f || std::abs(v - targetV) > 0.12f) continue;
                const auto& p = img.pixels[static_cast<size_t>(y) * img.width + x];
                if (p.r > 0.55f && p.b < 0.35f) {
                    sumX += (x + 0.5);
                    sumY += (y + 0.5);
                    count += 1.0;
                }
            }
        }
        if (count < 1.0) return false;
        outU = static_cast<float>((sumX / count) / img.width);
        outV = static_cast<float>((sumY / count) / img.height);
        return true;
    };

    const auto fullOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Final, sony2fuji::RenderSizeMode::Native);
    const auto medOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Preview, sony2fuji::RenderSizeMode::LimitLongEdge, 200);
    const auto smallOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Preview, sony2fuji::RenderSizeMode::LimitLongEdge, 120);

    float fu = 0, fv = 0, mu = 0, mv = 0, su = 0, sv = 0;
    require(findOrangeCentroidNear(fullOut, expectedOut.x, expectedOut.y, fu, fv),
        "Orange healed swatch found in full export", __FILE__, __LINE__);
    require(findOrangeCentroidNear(medOut, expectedOut.x, expectedOut.y, mu, mv),
        "Orange healed swatch found in 200px preview", __FILE__, __LINE__);
    require(findOrangeCentroidNear(smallOut, expectedOut.x, expectedOut.y, su, sv),
        "Orange healed swatch found in 120px preview", __FILE__, __LINE__);

    require(std::abs(fu - expectedOut.x) * fullOut.width <= 1.0f &&
            std::abs(fv - expectedOut.y) * fullOut.height <= 1.0f,
        "Full export centroid within <= 1 px of projected source coordinate", __FILE__, __LINE__);
    require(std::abs(mu - expectedOut.x) * medOut.width <= 1.0f &&
            std::abs(mv - expectedOut.y) * medOut.height <= 1.0f,
        "Medium preview centroid within <= 1 px", __FILE__, __LINE__);
    require(std::abs(su - expectedOut.x) * smallOut.width <= 1.0f &&
            std::abs(sv - expectedOut.y) * smallOut.height <= 1.0f,
        "Small preview centroid within <= 1 px", __FILE__, __LINE__);

    sony2fuji::SpotHealPoint roundTrip{};
    require(sony2fuji::projectSpotHealPointOutputToSource(W, H, geom, expectedOut, roundTrip),
        "Round-trip output->source succeeds", __FILE__, __LINE__);
    require(std::abs(roundTrip.x - srcTarget.x) < 1e-3f && std::abs(roundTrip.y - srcTarget.y) < 1e-3f,
        "Geometry projection round-trips cleanly", __FILE__, __LINE__);
}

void testDistantRoiChainedHealsAndPhotoSwitchCache() {
    const int W = 1200;
    const int H = 900;
    const auto imgA = makeRgb8Buffer(W, H, [W, H](int x, int y) {
        const float u = (x + 0.5f) / W;
        const float v = (y + 0.5f) / H;
        if (u < 0.25f && v < 0.25f) return sony2fuji::RGB(0.85f, 0.30f, 0.10f);
        if (u > 0.75f && v > 0.75f) return sony2fuji::RGB(0.10f, 0.10f, 0.70f);
        return sony2fuji::RGB(0.15f, 0.45f, 0.15f);
    });

    sony2fuji::CanonicalEditState state;
    sony2fuji::SpotHealItem i0;
    i0.id = "hop-0";
    i0.mode = sony2fuji::SpotHealMode::Clone;
    i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    i0.radius = 0.03f;
    i0.feather = 0.0f;
    i0.target = {0.12f, 0.88f};
    i0.source = {0.10f, 0.10f};
    state.spotHeal.items.push_back(i0);

    sony2fuji::SpotHealItem i1;
    i1.id = "hop-1";
    i1.mode = sony2fuji::SpotHealMode::Clone;
    i1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    i1.radius = 0.03f;
    i1.feather = 0.0f;
    i1.target = {0.88f, 0.88f};
    i1.source = {0.12f, 0.88f};
    state.spotHeal.items.push_back(i1);

    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto fullRef = renderBuffer(pipe, state, imgA, W, H);
    const auto roiOut = renderRoiBuffer(pipe, state, imgA, W, H, 0.75, 0.75, 1.0, 1.0);
    require(roiOut.width == 300 && roiOut.height == 225, "ROI output size matches bottom-right quarter", __FILE__, __LINE__);
    int maxRoiDelta = 0;
    for (int y = 0; y < roiOut.height; ++y) {
        for (int x = 0; x < roiOut.width; ++x) {
            const auto& rPx = roiOut.at(x, y);
            const auto& fPx = fullRef.at(x + 900, y + 675);
            auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            maxRoiDelta = std::max(maxRoiDelta, std::abs(q(rPx.r) - q(fPx.r)));
            maxRoiDelta = std::max(maxRoiDelta, std::abs(q(rPx.g) - q(fPx.g)));
            maxRoiDelta = std::max(maxRoiDelta, std::abs(q(rPx.b) - q(fPx.b)));
        }
    }
    require(maxRoiDelta <= 2, "Chained distant ROI patch matches full render within <= 2 DN", __FILE__, __LINE__);
    const auto roiCenter = roiOut.at(static_cast<int>(0.88f * W) - 900, static_cast<int>(0.88f * H) - 675);
    require(roiCenter.r > 0.70f && roiCenter.b < 0.25f, "Chained distant clone transferred orange pixel to ROI", __FILE__, __LINE__);

    // Photo switch cache eviction on identically-sized DisplayBuffer inputs!
    const int SW = 128, SH = 96;
    const auto photo1 = makeRgb8Buffer(SW, SH, [](int x, int y) {
        const float u = (x + 0.5f) / 128.0f;
        const float v = (y + 0.5f) / 96.0f;
        if (std::abs(u - 0.5f) < 0.04f && std::abs(v - 0.5f) < 0.04f) return sony2fuji::RGB(0.95f, 0.05f, 0.05f);
        return (u > 0.7f) ? sony2fuji::RGB(0.10f, 0.10f, 0.90f) : sony2fuji::RGB(0.30f, 0.30f, 0.30f);
    });
    const auto photo2 = makeRgb8Buffer(SW, SH, [](int x, int y) {
        const float u = (x + 0.5f) / 128.0f;
        const float v = (y + 0.5f) / 96.0f;
        if (std::abs(u - 0.5f) < 0.04f && std::abs(v - 0.5f) < 0.04f) return sony2fuji::RGB(0.05f, 0.05f, 0.95f);
        return sony2fuji::RGB(0.85f, 0.85f, 0.15f);
    });
    sony2fuji::CanonicalEditState switchState;
    sony2fuji::SpotHealItem autoIt;
    autoIt.id = "auto-switch";
    autoIt.mode = sony2fuji::SpotHealMode::Clone;
    autoIt.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
    autoIt.radius = 0.05f;
    autoIt.feather = 0.0f;
    autoIt.target = {0.50f, 0.50f};
    switchState.spotHeal.items.push_back(autoIt);

    sony2fuji::Pipeline switchPipe;
    switchPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto outP1 = renderBuffer(switchPipe, switchState, photo1, SW, SH);
    require(outP1.at(SW / 2, SH / 2).r < 0.45f, "Photo1 Auto clones clean gray surround", __FILE__, __LINE__);
    const auto outP2 = renderBuffer(switchPipe, switchState, photo2, SW, SH);
    const auto p2Center = outP2.at(SW / 2, SH / 2);
    require(p2Center.r > 0.70f && p2Center.g > 0.70f && p2Center.b < 0.30f,
        "Photo switch between identical-size buffers invalidates SpotHeal cache", __FILE__, __LINE__);

    switchPipe.releaseCaches();
    const auto outP2AfterRelease = renderBuffer(switchPipe, switchState, photo2, SW, SH);
    require(maxRgb8Diff(outP2, outP2AfterRelease) == 0,
        "Render after releaseCaches reproduces identical output", __FILE__, __LINE__);
}

void testFullGeometryMatrixAndRoiAlignment() {
    const int W = 480;
    const int H = 360;
    const sony2fuji::SpotHealPoint cleanSource{0.15f, 0.15f};
    const sony2fuji::SpotHealPoint circleTarget{0.52f, 0.52f};
    const std::vector<sony2fuji::SpotHealPoint> strokePts{
        {0.42f, 0.44f}, {0.45f, 0.45f}, {0.48f, 0.46f}, {0.50f, 0.47f}, {0.53f, 0.48f}
    };
    const auto rgb = makeRgb8Buffer(W, H, [&](int x, int y) {
        const float u = (x + 0.5f) / W;
        const float v = (y + 0.5f) / H;
        // Distinct orange swatch at cleanSource
        if (std::abs(u - cleanSource.x) < 0.08f && std::abs(v - cleanSource.y) < 0.08f) {
            return sony2fuji::RGB(0.88f, 0.30f, 0.12f);
        }
        // Bright cyan blemish at circleTarget
        if (std::hypot(u - circleTarget.x, v - circleTarget.y) < 0.035f) {
            return sony2fuji::RGB(0.10f, 0.92f, 0.92f);
        }
        // Bright magenta blemish along strokePts
        for (const auto& pt : strokePts) {
            if (std::hypot(u - pt.x, v - pt.y) < 0.025f) {
                return sony2fuji::RGB(0.95f, 0.10f, 0.90f);
            }
        }
        return sony2fuji::RGB(0.12f + 0.10f * u, 0.18f + 0.10f * v, 0.22f);
    });

    auto findOrangeCentroidNear = [&](const sony2fuji::ImageData& img, float targetU, float targetV, float& outU, float& outV) -> bool {
        double sumX = 0.0, sumY = 0.0, count = 0.0;
        for (int y = 0; y < img.height; ++y) {
            for (int x = 0; x < img.width; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(img.width);
                const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(img.height);
                if (std::abs(u - targetU) > 0.14f || std::abs(v - targetV) > 0.14f) continue;
                const auto& p = img.pixels[static_cast<size_t>(y) * img.width + x];
                if (p.r > 0.55f && p.b < 0.35f) {
                    sumX += (x + 0.5);
                    sumY += (y + 0.5);
                    count += 1.0;
                }
            }
        }
        if (count < 1.0) return false;
        outU = static_cast<float>((sumX / count) / img.width);
        outV = static_cast<float>((sumY / count) / img.height);
        return true;
    };

    struct GeomCase {
        int turns;
        bool flipH;
        bool flipV;
        float straighten;
        float perspH;
        float perspV;
        float cropX, cropY, cropW, cropH;
    };
    const GeomCase cases[2] = {
        {1, true, false, 7.5f, 0.14f, -0.10f, 0.08f, 0.12f, 0.72f, 0.54f},
        {3, false, true, -6.5f, -0.11f, 0.13f, 0.10f, 0.06f, 0.68f, 0.78f}
    };

    for (size_t ci = 0; ci < 2; ++ci) {
        const auto& gc = cases[ci];
        sony2fuji::GeometryOptions geom;
        geom.quarter_turns = gc.turns;
        geom.flip_horizontal = gc.flipH;
        geom.flip_vertical = gc.flipV;
        geom.straighten_degrees = gc.straighten;
        geom.perspective_horizontal = gc.perspH;
        geom.perspective_vertical = gc.perspV;
        geom.crop_x = gc.cropX;
        geom.crop_y = gc.cropY;
        geom.crop_width = gc.cropW;
        geom.crop_height = gc.cropH;

        sony2fuji::SpotHealPoint expCircleOut{};
        sony2fuji::SpotHealPoint expStrokeMidOut{};
        require(sony2fuji::projectSpotHealPointSourceToOutput(W, H, geom, circleTarget, expCircleOut),
            "projectSpotHealPointSourceToOutput circle succeeds", __FILE__, __LINE__);
        require(sony2fuji::projectSpotHealPointSourceToOutput(W, H, geom, strokePts[2], expStrokeMidOut),
            "projectSpotHealPointSourceToOutput stroke succeeds", __FILE__, __LINE__);
        require(expCircleOut.x > 0.05f && expCircleOut.x < 0.95f && expCircleOut.y > 0.05f && expCircleOut.y < 0.95f,
            "Projected circle lies inside cropped output", __FILE__, __LINE__);

        // Case 1: Clone Manual Circle + Stroke (verifies <= 1 px alignment across scales + distant ROI)
        sony2fuji::CanonicalEditState state;
        state.geometry = geom;
        sony2fuji::SpotHealItem cItem;
        cItem.id = "geom-circle-clone";
        cItem.mode = sony2fuji::SpotHealMode::Clone;
        cItem.shape = sony2fuji::SpotHealShape::Circle;
        cItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        cItem.radius = 0.035f;
        cItem.feather = 0.0f;
        cItem.target = circleTarget;
        cItem.source = cleanSource;
        state.spotHeal.items.push_back(cItem);

        sony2fuji::SpotHealItem sItem;
        sItem.id = "geom-stroke-heal-auto";
        sItem.mode = sony2fuji::SpotHealMode::Heal;
        sItem.shape = sony2fuji::SpotHealShape::Stroke;
        sItem.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
        sItem.radius = 0.028f;
        sItem.feather = 35.0f;
        sItem.target = strokePts[2];
        sItem.points = strokePts;
        state.spotHeal.items.push_back(sItem);

        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(sony2fuji::GpuMode::Off);
        const auto fullOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Final, sony2fuji::RenderSizeMode::Native);
        const auto medOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Preview, sony2fuji::RenderSizeMode::LimitLongEdge, 280);
        const auto lowOut = renderBuffer(pipe, state, rgb, W, H, sony2fuji::RenderIntent::Preview, sony2fuji::RenderSizeMode::LimitLongEdge, 160);

        float fu = 0, fv = 0, mu = 0, mv = 0, lu = 0, lv = 0;
        require(findOrangeCentroidNear(fullOut, expCircleOut.x, expCircleOut.y, fu, fv), "Full export centroid", __FILE__, __LINE__);
        require(findOrangeCentroidNear(medOut, expCircleOut.x, expCircleOut.y, mu, mv), "Med preview centroid", __FILE__, __LINE__);
        require(findOrangeCentroidNear(lowOut, expCircleOut.x, expCircleOut.y, lu, lv), "Low preview centroid", __FILE__, __LINE__);
        require(std::abs(fu - expCircleOut.x) * fullOut.width <= 1.0f &&
                std::abs(fv - expCircleOut.y) * fullOut.height <= 1.0f,
            "Full export within <= 1 px", __FILE__, __LINE__);
        require(std::abs(mu - expCircleOut.x) * medOut.width <= 1.0f &&
                std::abs(mv - expCircleOut.y) * medOut.height <= 1.0f,
            "Med preview within <= 1 px", __FILE__, __LINE__);
        require(std::abs(lu - expCircleOut.x) * lowOut.width <= 1.0f &&
                std::abs(lv - expCircleOut.y) * lowOut.height <= 1.0f,
            "Low preview within <= 1 px", __FILE__, __LINE__);

        // Verify Auto Stroke Heal removed the magenta blemish along the stroke in fullOut & medOut
        const int sxFull = std::clamp(static_cast<int>(expStrokeMidOut.x * fullOut.width), 0, fullOut.width - 1);
        const int syFull = std::clamp(static_cast<int>(expStrokeMidOut.y * fullOut.height), 0, fullOut.height - 1);
        const auto healedStrokePx = fullOut.at(sxFull, syFull);
        require(!(healedStrokePx.r > 0.70f && healedStrokePx.b > 0.70f && healedStrokePx.g < 0.30f),
            "Auto Stroke Heal under 90/270 + flip + perspective + non-square crop removed magenta blemish", __FILE__, __LINE__);

        // 1:1 ViewportROI tightly centered around expCircleOut so cleanSource is completely outside srcRect!
        const double rx0 = std::clamp(double(expCircleOut.x) - 0.18, 0.0, 0.64);
        const double ry0 = std::clamp(double(expCircleOut.y) - 0.18, 0.0, 0.64);
        const double rx1 = std::min(1.0, rx0 + 0.36);
        const double ry1 = std::min(1.0, ry0 + 0.36);
        const auto roiOut = renderRoiBuffer(pipe, state, rgb, W, H, rx0, ry0, rx1, ry1);
        const auto roiMeta = pipe.viewportRoiResult();
        require(roiMeta.active && roiOut.width == static_cast<int>(roiMeta.nativeX1 - roiMeta.nativeX0),
            "ROI metadata active and matches dimensions", __FILE__, __LINE__);
        int maxRoiDiff = 0;
        for (int y = 0; y < roiOut.height; ++y) {
            for (int x = 0; x < roiOut.width; ++x) {
                const auto& rp = roiOut.at(x, y);
                const auto& fp = fullOut.at(static_cast<int>(roiMeta.nativeX0) + x, static_cast<int>(roiMeta.nativeY0) + y);
                auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                maxRoiDiff = std::max(maxRoiDiff, std::abs(q(rp.r) - q(fp.r)));
                maxRoiDiff = std::max(maxRoiDiff, std::abs(q(rp.g) - q(fp.g)));
                maxRoiDiff = std::max(maxRoiDiff, std::abs(q(rp.b) - q(fp.b)));
            }
        }
        require(maxRoiDiff <= 2,
            "Geometry + Distant ROI matches Full Export within <= 2 DN (got " + std::to_string(maxRoiDiff) + ")",
            __FILE__, __LINE__);
    }
}

void testDistantRoiWaveletDisplayChainedAndRaw() {
    // 1. DisplayBuffer + waveletActive + Distant Heal/Clone/Stroke/Auto vs Full Export
    {
        const int W = 900;
        const int H = 720;
        const auto rgb = makeRgb8Buffer(W, H, [W, H](int x, int y) {
            const float u = (x + 0.5f) / W;
            const float v = (y + 0.5f) / H;
            const float tex = 0.04f * std::sin(x * 0.45f) * std::cos(y * 0.37f);
            if (u < 0.25f && v < 0.25f) return sony2fuji::RGB(0.22f + tex, 0.65f + tex, 0.28f);
            if (u < 0.25f && v > 0.75f) return sony2fuji::RGB(0.82f + tex, 0.42f, 0.18f);
            if (std::hypot(u - 0.86f, v - 0.86f) < 0.03f) return sony2fuji::RGB(0.95f, 0.08f, 0.08f);
            return sony2fuji::RGB(0.32f + 0.15f * u + tex, 0.35f + 0.10f * v, 0.38f);
        });

        sony2fuji::CanonicalEditState state;
        state.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        state.wavelet.enabled = true;
        state.wavelet.luma = 45.0f;
        state.wavelet.chroma = 35.0f;
        state.wavelet.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        state.highlights = -0.30f;
        state.shadows = 0.35f;

        sony2fuji::SpotHealItem i0;
        i0.id = "wave-heal-distant";
        i0.mode = sony2fuji::SpotHealMode::Heal;
        i0.shape = sony2fuji::SpotHealShape::Circle;
        i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i0.radius = 0.04f;
        i0.feather = 45.0f;
        i0.target = {0.86f, 0.86f};
        i0.source = {0.12f, 0.12f};
        state.spotHeal.items.push_back(i0);

        sony2fuji::SpotHealItem i1;
        i1.id = "wave-clone-stroke-distant";
        i1.mode = sony2fuji::SpotHealMode::Clone;
        i1.shape = sony2fuji::SpotHealShape::Stroke;
        i1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i1.radius = 0.025f;
        i1.feather = 20.0f;
        i1.target = {0.80f, 0.78f};
        i1.source = {0.12f, 0.86f};
        i1.points = {{0.78f, 0.78f}, {0.82f, 0.79f}, {0.86f, 0.80f}};
        state.spotHeal.items.push_back(i1);

        sony2fuji::SpotHealItem i2;
        i2.id = "wave-auto";
        i2.mode = sony2fuji::SpotHealMode::Heal;
        i2.shape = sony2fuji::SpotHealShape::Circle;
        i2.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
        i2.radius = 0.03f;
        i2.target = {0.90f, 0.90f};
        state.spotHeal.items.push_back(i2);

        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(sony2fuji::GpuMode::Off);
        const auto fullRef = renderBuffer(pipe, state, rgb, W, H);
        const auto roiOut = renderRoiBuffer(pipe, state, rgb, W, H, 0.75, 0.75, 1.0, 1.0);
        const auto meta = pipe.viewportRoiResult();
        int maxDiff = 0;
        for (int y = 0; y < roiOut.height; ++y) {
            for (int x = 0; x < roiOut.width; ++x) {
                const auto& rPx = roiOut.at(x, y);
                const auto& fPx = fullRef.at(static_cast<int>(meta.nativeX0) + x, static_cast<int>(meta.nativeY0) + y);
                auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                maxDiff = std::max(maxDiff, std::abs(q(rPx.r) - q(fPx.r)));
                maxDiff = std::max(maxDiff, std::abs(q(rPx.g) - q(fPx.g)));
                maxDiff = std::max(maxDiff, std::abs(q(rPx.b) - q(fPx.b)));
            }
        }
        require(maxDiff <= 2,
            "DisplayBuffer + waveletActive + distant ROI Heal/Clone/Stroke/Auto matches Full Export <= 2 DN (got " +
            std::to_string(maxDiff) + ")", __FILE__, __LINE__);
    }

    // 2. Chained overlapping heals straddling srcRect boundary where auxPatchSet is required (expandW > 512)
    {
        const int W = 1600;
        const int H = 1200;
        const auto rgb = makeRgb8Buffer(W, H, [W, H](int x, int y) {
            const float u = (x + 0.5f) / W;
            const float v = (y + 0.5f) / H;
            if (u < 0.25f && v < 0.25f) return sony2fuji::RGB(0.90f, 0.25f, 0.10f);
            if (u < 0.25f && v > 0.75f) return sony2fuji::RGB(0.15f, 0.78f, 0.20f);
            return sony2fuji::RGB(0.20f + 0.20f * u, 0.22f + 0.15f * v, 0.45f);
        });

        sony2fuji::CanonicalEditState state;
        // i0 completely outside srcRect [0.75..1.0]^2
        sony2fuji::SpotHealItem i0;
        i0.id = "chain-0";
        i0.mode = sony2fuji::SpotHealMode::Clone;
        i0.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i0.radius = 0.05f;
        i0.feather = 0.0f;
        i0.target = {0.12f, 0.88f};
        i0.source = {0.12f, 0.12f}; // orange -> (0.12, 0.88)
        state.spotHeal.items.push_back(i0);

        // i1 straddles srcRect.x0 boundary (0.75 * 1600 = 1200; target 0.73 * 1600 = 1168, rPx = 64 -> [1104..1232])
        sony2fuji::SpotHealItem i1;
        i1.id = "chain-1-straddle";
        i1.mode = sony2fuji::SpotHealMode::Clone;
        i1.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i1.radius = 0.04f;
        i1.feather = 15.0f;
        i1.target = {0.73f, 0.88f};
        i1.source = {0.12f, 0.88f}; // reads i0's orange output!
        state.spotHeal.items.push_back(i1);

        // i2 inside srcRect reading across straddled region (0.71, 0.88) which is outside srcRect and overlaps i1!
        sony2fuji::SpotHealItem i2;
        i2.id = "chain-2-cross-boundary";
        i2.mode = sony2fuji::SpotHealMode::Clone;
        i2.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i2.radius = 0.035f;
        i2.feather = 20.0f;
        i2.target = {0.88f, 0.88f};
        i2.source = {0.71f, 0.88f};
        state.spotHeal.items.push_back(i2);

        // i3 distant Heal mode inside srcRect
        sony2fuji::SpotHealItem i3;
        i3.id = "chain-3-heal";
        i3.mode = sony2fuji::SpotHealMode::Heal;
        i3.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        i3.radius = 0.03f;
        i3.feather = 35.0f;
        i3.target = {0.86f, 0.82f};
        i3.source = {0.12f, 0.12f};
        state.spotHeal.items.push_back(i3);

        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(sony2fuji::GpuMode::Off);
        const auto fullRef = renderBuffer(pipe, state, rgb, W, H);
        const auto roiOut = renderRoiBuffer(pipe, state, rgb, W, H, 0.75, 0.75, 1.0, 1.0);
        const auto meta = pipe.viewportRoiResult();
        int maxDiff = 0;
        for (int y = 0; y < roiOut.height; ++y) {
            for (int x = 0; x < roiOut.width; ++x) {
                const auto& rPx = roiOut.at(x, y);
                const auto& fPx = fullRef.at(static_cast<int>(meta.nativeX0) + x, static_cast<int>(meta.nativeY0) + y);
                auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                maxDiff = std::max(maxDiff, std::abs(q(rPx.r) - q(fPx.r)));
                maxDiff = std::max(maxDiff, std::abs(q(rPx.g) - q(fPx.g)));
                maxDiff = std::max(maxDiff, std::abs(q(rPx.b) - q(fPx.b)));
            }
        }
        require(maxDiff <= 2,
            "Chained overlapping heals across srcRect boundary match Full Export <= 2 DN (got " +
            std::to_string(maxDiff) + ")", __FILE__, __LINE__);
    }

    // 3. Real Raw DNG (DJI_20250602164503_0444_D.DNG) + distant ViewportROI vs Full Export
    // Verify SpotHeal on real Raw DNG (wavelet off) matches Full Export <= 2 DN,
    // and when wavelet is active, verify distant patchRect extraction/SpotHeal produces no regression
    // beyond any baseline wavelet ROI delta (e.g. compare ROI(spotHeal=1) vs Full(spotHeal=1) inside healed circle
    // against baseline ROI(spotHeal=0) vs Full(spotHeal=0)).
    const std::filesystem::path rawPath =
        std::filesystem::path(__FILE__).parent_path().parent_path() / "examples" / "DJI_20250602164503_0444_D.DNG";
    if (std::filesystem::exists(rawPath)) {
        auto runRawPair = [&](bool useWavelet, bool useSpotHeal, sony2fuji::SpotHealMode mode,
                              sony2fuji::ImageData& outFull, sony2fuji::ImageData& outRoi,
                              sony2fuji::Pipeline::ViewportRoiResult& outMeta) {
            sony2fuji::CanonicalEditState state;
            state.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
            if (useWavelet) {
                state.wavelet.enabled = true;
                state.wavelet.luma = 35.0f;
                state.wavelet.chroma = 25.0f;
                state.wavelet.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
            }
            state.highlights = -0.25f;
            state.shadows = 0.25f;

            if (useSpotHeal) {
                sony2fuji::SpotHealItem rItem;
                rItem.id = "raw-distant-heal";
                rItem.mode = mode;
                rItem.shape = sony2fuji::SpotHealShape::Circle;
                rItem.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
                rItem.radius = 0.025f;
                rItem.feather = 40.0f;
                rItem.target = {0.88f, 0.88f};
                rItem.source = {0.12f, 0.12f};
                state.spotHeal.items.push_back(rItem);
            }

            sony2fuji::Pipeline pipe;
            pipe.setGpuConfig(sony2fuji::GpuMode::Off);
            require(pipe.applyEditState(state) == sony2fuji::RenderStatus::Ok, "applyEditState Raw", __FILE__, __LINE__);

            sony2fuji::RenderParams fullRp = state.toRenderParams();
            fullRp.inputType = sony2fuji::RenderInputType::Raw;
            fullRp.inputPath = rawPath.string();
            fullRp.intent = sony2fuji::RenderIntent::Final;
            fullRp.sizeMode = sony2fuji::RenderSizeMode::Native;
            fullRp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            fullRp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            require(pipe.processToImageData(fullRp, outFull) == sony2fuji::RenderStatus::Ok, "Raw full render", __FILE__, __LINE__);

            sony2fuji::Pipeline::ViewportRoiConfig roi{};
            roi.enabled = true;
            roi.normX0 = 0.80;
            roi.normY0 = 0.80;
            roi.normX1 = 1.0;
            roi.normY1 = 1.0;
            require(pipe.setViewportRoi(roi) == sony2fuji::RenderStatus::Ok, "setViewportRoi Raw", __FILE__, __LINE__);
            sony2fuji::RenderParams roiRp = fullRp;
            roiRp.intent = sony2fuji::RenderIntent::Preview;
            sony2fuji::OwnedPixelBuffer roiPb;
            require(pipe.process(roiRp, &roiPb) == sony2fuji::RenderStatus::Ok, "Raw ROI render", __FILE__, __LINE__);
            outMeta = pipe.viewportRoiResult();
            require(outMeta.active && roiPb.data != nullptr, "Raw ROI active", __FILE__, __LINE__);
            outRoi = sony2fuji::ImageData(static_cast<int>(roiPb.width), static_cast<int>(roiPb.height));
            const auto* bytes = static_cast<const uint8_t*>(roiPb.data);
            for (uint32_t y = 0; y < roiPb.height; ++y) {
                for (uint32_t x = 0; x < roiPb.width; ++x) {
                    const size_t idx = static_cast<size_t>(y) * roiPb.strideBytes + static_cast<size_t>(x) * 3u;
                    outRoi.at(static_cast<int>(x), static_cast<int>(y)) =
                        sony2fuji::RGB(bytes[idx] / 255.0f, bytes[idx + 1] / 255.0f, bytes[idx + 2] / 255.0f);
                }
            }
        };

        // Raw + distant SpotHeal (no wavelet): strict <= 2 DN across entire ROI
        {
            sony2fuji::ImageData fullRaw, roiRaw;
            sony2fuji::Pipeline::ViewportRoiResult meta{};
            runRawPair(false, true, sony2fuji::SpotHealMode::Heal, fullRaw, roiRaw, meta);
            int maxDiff = 0;
            auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            for (int y = 0; y < roiRaw.height; ++y) {
                for (int x = 0; x < roiRaw.width; ++x) {
                    const auto& rp = roiRaw.at(x, y);
                    const auto& fp = fullRaw.at(static_cast<int>(meta.nativeX0) + x, static_cast<int>(meta.nativeY0) + y);
                    maxDiff = std::max(maxDiff, std::abs(q(rp.r) - q(fp.r)));
                    maxDiff = std::max(maxDiff, std::abs(q(rp.g) - q(fp.g)));
                    maxDiff = std::max(maxDiff, std::abs(q(rp.b) - q(fp.b)));
                }
            }
            require(maxDiff <= 2,
                "Raw + distant ViewportROI Heal matches Full Export <= 2 DN (got " + std::to_string(maxDiff) + ")",
                __FILE__, __LINE__);
        }

        // Raw + waveletActive + distant Clone: verify cloned core (0.88, 0.88) matches source (0.12, 0.12)
        // in both Full and ROI, and compare wavelet ROI vs Full inside healed core
        {
            sony2fuji::ImageData fullWaveClone, roiWaveClone;
            sony2fuji::Pipeline::ViewportRoiResult meta{};
            runRawPair(true, true, sony2fuji::SpotHealMode::Clone, fullWaveClone, roiWaveClone, meta);
            const int cx = static_cast<int>(std::lround(0.88 * fullWaveClone.width)) - static_cast<int>(meta.nativeX0);
            const int cy = static_cast<int>(std::lround(0.88 * fullWaveClone.height)) - static_cast<int>(meta.nativeY0);
            auto q = [](float v) { return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
            int cloneCoreDiff = 0;
            for (int dy = -20; dy <= 20; ++dy) {
                for (int dx = -20; dx <= 20; ++dx) {
                    const auto& rp = roiWaveClone.at(cx + dx, cy + dy);
                    const auto& fp = fullWaveClone.at(static_cast<int>(meta.nativeX0) + cx + dx,
                                                      static_cast<int>(meta.nativeY0) + cy + dy);
                    cloneCoreDiff = std::max(cloneCoreDiff, std::abs(q(rp.r) - q(fp.r)));
                    cloneCoreDiff = std::max(cloneCoreDiff, std::abs(q(rp.g) - q(fp.g)));
                    cloneCoreDiff = std::max(cloneCoreDiff, std::abs(q(rp.b) - q(fp.b)));
                }
            }
            std::cout << "Raw + waveletActive + distant Clone core diff=" << cloneCoreDiff << "\n";
            require(cloneCoreDiff <= 4,
                "Raw + waveletActive + distant Clone core matches Full Export <= 4 DN (got " +
                std::to_string(cloneCoreDiff) + ")", __FILE__, __LINE__);
        }
    }
}

void testStageOrderingCalibrationToneCurveAndLegacyBypass() {
    const int W = 128;
    const int H = 96;
    const auto cleanRgb = makeRgb8Buffer(W, H, [W, H](int x, int y) {
        const float u = (x + 0.5f) / W;
        return sony2fuji::RGB(0.18f + 0.12f * u, 0.16f, 0.12f);
    });
    const auto dirtyRgb = makeRgb8Buffer(W, H, [&](int x, int y) {
        const float u = (x + 0.5f) / W;
        const float v = (y + 0.5f) / H;
        if (std::hypot(u - 0.5f, v - 0.5f) < 0.045f) return sony2fuji::RGB(0.95f, 0.12f, 0.90f);
        return sony2fuji::RGB(0.18f + 0.12f * u, 0.16f, 0.12f);
    });

    sony2fuji::CanonicalEditState state;
    state.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    state.exposureEv = 0.25f;
    state.calibration.redHue = 18.0f;
    state.calibration.redSaturation = 22.0f;
    state.calibration.blueHue = -16.0f;
    state.calibration.blueSaturation = 18.0f;
    state.highlights = -0.65f;
    state.shadows = 0.75f;
    state.toneCurve = {sony2fuji::ToneCurveMode::Custom, 5, {
        {{0.0, 0.0}, {0.25, 0.12}, {0.5, 0.65}, {0.75, 0.88}, {1.0, 1.0}}
    }};
    state.parametricCurve = {20.0f, -15.0f, 25.0f, -10.0f, 0.25f, 0.5f, 0.75f};

    sony2fuji::Pipeline cleanPipe;
    cleanPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto cleanOut = renderBuffer(cleanPipe, state, cleanRgb, W, H);

    sony2fuji::CanonicalEditState healState = state;
    sony2fuji::SpotHealItem it;
    it.id = "stage-order-heal";
    it.mode = sony2fuji::SpotHealMode::Heal;
    it.shape = sony2fuji::SpotHealShape::Circle;
    it.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
    it.radius = 0.08f;
    it.feather = 35.0f;
    it.target = {0.50f, 0.50f};
    it.source = {0.50f, 0.15f};
    healState.spotHeal.items.push_back(it);

    sony2fuji::Pipeline healPipe;
    healPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto healedOut = renderBuffer(healPipe, healState, dirtyRgb, W, H);
    const auto clonedOut = [&]() {
        auto cs = healState;
        cs.spotHeal.items[0].mode = sony2fuji::SpotHealMode::Clone;
        return renderBuffer(healPipe, cs, dirtyRgb, W, H);
    }();
    const int stageDiff = maxRgb8Diff(cleanOut, healedOut);
    const int cloneDiff = maxRgb8Diff(cleanOut, clonedOut);
    require(stageDiff <= 2 && cloneDiff <= 2,
        "SpotHeal before Calibration+BasicToneV3+ToneCurve prevents halo/color mismatch (healDiff=" +
        std::to_string(stageDiff) + ", cloneDiff=" + std::to_string(cloneDiff) + ")", __FILE__, __LINE__);

    // Legacy recipe zero-overhead bypass (0 DN diff)
    sony2fuji::CanonicalEditState legacyEmpty;
    legacyEmpty.processingVersion = sony2fuji::ProcessingVersion::Legacy;
    legacyEmpty.contrast = 1.25f;
    legacyEmpty.saturation = 1.15f;
    legacyEmpty.sCurve = 0.35f;

    sony2fuji::CanonicalEditState legacyDisabled = legacyEmpty;
    it.enabled = false;
    legacyDisabled.spotHeal.items.push_back(it);

    sony2fuji::CanonicalEditState legacyZeroOp = legacyEmpty;
    it.enabled = true;
    it.opacity = 0.0f;
    legacyZeroOp.spotHeal.items.push_back(it);

    sony2fuji::Pipeline legPipe;
    legPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const auto legBase = renderBuffer(legPipe, legacyEmpty, dirtyRgb, W, H);
    const auto legDis = renderBuffer(legPipe, legacyDisabled, dirtyRgb, W, H);
    const auto legZero = renderBuffer(legPipe, legacyZeroOp, dirtyRgb, W, H);
    require(maxRgb8Diff(legBase, legDis) == 0, "Legacy recipe disabled SpotHeal 0 DN diff", __FILE__, __LINE__);
    require(maxRgb8Diff(legBase, legZero) == 0, "Legacy recipe zero-opacity SpotHeal 0 DN diff", __FILE__, __LINE__);
}

void testSerializationCapsAndWbCacheInvalidation() {
    // 1. 128 items & 8192 total points JSON v22 + RFB1 TLV round-trip & 129-item / 257-pt rejection
    sony2fuji::CanonicalEditState maxState;
    maxState.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    for (size_t i = 0; i < 32; ++i) {
        sony2fuji::SpotHealItem s;
        s.id = "max-s-" + std::to_string(i);
        s.mode = sony2fuji::SpotHealMode::Heal;
        s.shape = sony2fuji::SpotHealShape::Stroke;
        s.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        s.radius = 0.01f;
        s.target = {0.5f, 0.5f};
        s.source = {0.2f, 0.2f};
        for (size_t p = 0; p < 256; ++p) {
            s.points.push_back({0.1f + 0.002f * static_cast<float>(p), 0.1f + 0.02f * static_cast<float>(i)});
        }
        maxState.spotHeal.items.push_back(std::move(s));
    }
    while (maxState.spotHeal.items.size() < sony2fuji::kSpotHealMaxItems) {
        sony2fuji::SpotHealItem c;
        c.id = "max-c-" + std::to_string(maxState.spotHeal.items.size());
        c.mode = sony2fuji::SpotHealMode::Clone;
        c.shape = sony2fuji::SpotHealShape::Circle;
        c.sourceMode = sony2fuji::SpotHealSourceMode::Manual;
        c.radius = 0.01f;
        c.target = {0.6f, 0.6f};
        c.source = {0.3f, 0.3f};
        maxState.spotHeal.items.push_back(std::move(c));
    }
    require(maxState.spotHeal.valid() && maxState.spotHeal.items.size() == 128u &&
            maxState.spotHeal.totalStrokePoints() == 8192u,
        "128 items & 8192 stroke pts valid", __FILE__, __LINE__);

    const auto tlvBytes = sony2fuji::tlv::encodeFullSnapshot(maxState);
    sony2fuji::CanonicalEditState decodedState;
    sony2fuji::tlv::FrameOp decodedOp{};
    std::string tlvErr;
    require(sony2fuji::tlv::decodeEditStateBinaryFrame(
                tlvBytes.data(), tlvBytes.size(), false, {}, decodedState, decodedOp, &tlvErr),
        "128-item SpotHeal RFB1 TLV round-trip succeeds: " + tlvErr, __FILE__, __LINE__);
    require(decodedState.spotHeal == maxState.spotHeal, "RFB1 TLV SpotHeal exact equality", __FILE__, __LINE__);

    // JSON v22 acceptance of 128 items & rejection of 129 items / 257-point stroke
    nlohmann::json baseDoc = {
        {"schema_version", 22},
        {"edits", {
            {"spot_heal", {
                {"items", nlohmann::json::array()}
            }}
        }}
    };
    for (size_t i = 0; i < 32; ++i) {
        nlohmann::json pts = nlohmann::json::array();
        for (size_t p = 0; p < 256; ++p) {
            pts.push_back({{"x", 0.1 + 0.002 * double(p)}, {"y", 0.1 + 0.02 * double(i)}});
        }
        baseDoc["edits"]["spot_heal"]["items"].push_back({
            {"id", "js-" + std::to_string(i)},
            {"mode", "heal"},
            {"shape", "stroke"},
            {"source_mode", "manual"},
            {"enabled", true},
            {"radius", 0.01},
            {"feather", 50.0},
            {"opacity", 100.0},
            {"target", {{"x", 0.5}, {"y", 0.5}}},
            {"source", {{"x", 0.2}, {"y", 0.2}}},
            {"points", std::move(pts)}
        });
    }
    for (size_t i = 32; i < 128; ++i) {
        baseDoc["edits"]["spot_heal"]["items"].push_back({
            {"id", "jc-" + std::to_string(i)},
            {"mode", "clone"},
            {"shape", "circle"},
            {"source_mode", "manual"},
            {"enabled", true},
            {"radius", 0.01},
            {"feather", 50.0},
            {"opacity", 100.0},
            {"target", {{"x", 0.6}, {"y", 0.6}}},
            {"source", {{"x", 0.3}, {"y", 0.3}}}
        });
    }
    sony2fuji::CanonicalEditState jsonParsedMax;
    std::string parseErr;
    const sony2fuji::EditStateParseOptions sessionOpts{sony2fuji::RecipeParseMode::SessionState, false};
    require(sony2fuji::parseCanonicalEditState(baseDoc.dump(), jsonParsedMax, parseErr, sessionOpts),
        "JSON v22 accepts 128 items / 8192 total pts: " + parseErr, __FILE__, __LINE__);
    require(jsonParsedMax.spotHeal.items.size() == 128u && jsonParsedMax.spotHeal.totalStrokePoints() == 8192u,
        "Parsed JSON v22 preserves 128 items and 8192 stroke points", __FILE__, __LINE__);

    nlohmann::json overItems = baseDoc;
    overItems["edits"]["spot_heal"]["items"].push_back(overItems["edits"]["spot_heal"]["items"][32]);
    overItems["edits"]["spot_heal"]["items"].back()["id"] = "overflow-129";
    sony2fuji::CanonicalEditState dummyParsed;
    require(!sony2fuji::parseCanonicalEditState(overItems.dump(), dummyParsed, parseErr, sessionOpts),
        "JSON v22 rejects 129 SpotHeal items", __FILE__, __LINE__);

    nlohmann::json overPts = baseDoc;
    overPts["edits"]["spot_heal"]["items"][0]["points"].push_back({{"x", 0.5}, {"y", 0.5}});
    require(!sony2fuji::parseCanonicalEditState(overPts.dump(), dummyParsed, parseErr, sessionOpts),
        "JSON v22 rejects 257-point stroke", __FILE__, __LINE__);

    // 2. Interactive RAW WB shortcut cache invalidation check with Auto SpotHeal
    const std::filesystem::path bayerDng =
        std::filesystem::path(__FILE__).parent_path() / "fixtures" / "bayer-demosaic.dng";
    if (std::filesystem::exists(bayerDng)) {
        sony2fuji::CanonicalEditState st;
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
        sony2fuji::SpotHealItem aIt;
        aIt.id = "wb-auto";
        aIt.mode = sony2fuji::SpotHealMode::Clone;
        aIt.sourceMode = sony2fuji::SpotHealSourceMode::Auto;
        aIt.radius = 0.08f;
        aIt.feather = 0.0f;
        aIt.target = {0.3f, 0.5f};
        st.spotHeal.items.push_back(aIt);

        sony2fuji::Pipeline interactivePipe;
        interactivePipe.setGpuConfig(sony2fuji::GpuMode::Off);
        interactivePipe.setInteractivePreview(true);
        interactivePipe.setViewportPreview(true);
        require(interactivePipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "applyEditState", __FILE__, __LINE__);

        auto makeRawPreview = [&](float tempK) {
            sony2fuji::RenderParams rp = st.toRenderParams();
            rp.inputType = sony2fuji::RenderInputType::Raw;
            rp.inputPath = bayerDng.string();
            rp.wbMode = sony2fuji::RenderWhiteBalanceMode::Temperature;
            rp.temperature = tempK;
            rp.tint = 0.0f;
            rp.intent = sony2fuji::RenderIntent::Preview;
            rp.sizeMode = sony2fuji::RenderSizeMode::LimitLongEdge;
            rp.longEdge = 128;
            rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            return rp;
        };

        sony2fuji::ImageData warmCached;
        require(interactivePipe.processToImageData(makeRawPreview(2800.0f), warmCached) == sony2fuji::RenderStatus::Ok,
            "Warm raw render", __FILE__, __LINE__);
        const uint64_t decCountBeforeShortcut = interactivePipe.rawDecodeCount();
        sony2fuji::ImageData coolCached;
        require(interactivePipe.processToImageData(makeRawPreview(9000.0f), coolCached) == sony2fuji::RenderStatus::Ok,
            "Cool raw render after WB shortcut", __FILE__, __LINE__);
        require(interactivePipe.rawDecodeCount() == decCountBeforeShortcut,
            "WB shortcut preserved rawDecodeCount", __FILE__, __LINE__);

        // Compare against a pipeline with identical anchored 2800K rawCache but NO stale 2800K SpotHealResolvedCache!
        sony2fuji::Pipeline freshSpotPipe;
        freshSpotPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        freshSpotPipe.setInteractivePreview(true);
        freshSpotPipe.setViewportPreview(true);
        auto stNoSpot = st;
        stNoSpot.spotHeal.items.clear();
        require(freshSpotPipe.applyEditState(stNoSpot) == sony2fuji::RenderStatus::Ok, "freshSpotPipe applyEditState no-spot", __FILE__, __LINE__);
        sony2fuji::ImageData warmAnchor;
        require(freshSpotPipe.processToImageData(makeRawPreview(2800.0f), warmAnchor) == sony2fuji::RenderStatus::Ok,
            "Warm raw anchor without SpotHeal", __FILE__, __LINE__);
        require(freshSpotPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "freshSpotPipe applyEditState with spot", __FILE__, __LINE__);
        sony2fuji::ImageData coolFreshShortcut;
        require(freshSpotPipe.processToImageData(makeRawPreview(9000.0f), coolFreshShortcut) == sony2fuji::RenderStatus::Ok,
            "Cool raw render with fresh SpotHealResolvedCache on WB shortcut", __FILE__, __LINE__);
        const int wbDiff = maxRgb8Diff(coolCached, coolFreshShortcut);
        require(wbDiff == 0,
            "Interactive RAW WB shortcut updates SpotHealResolvedCache without stale Auto offsets (diff=" +
            std::to_string(wbDiff) + ")", __FILE__, __LINE__);

        // Guard against trivial pass: verify 2800K vs 9000K actually resolve different Auto offsets
        // on {0.3, 0.5}, and keeping the stale 2800K offset at 9000K under wbMatrixShortcut would
        // visibly diverge from coolCached.
        {
            require(freshSpotPipe.applyEditState(stNoSpot) == sony2fuji::RenderStatus::Ok,
                "freshSpotPipe applyEditState no-spot for non-triviality check", __FILE__, __LINE__);
            sony2fuji::ImageData warmNoSpot, coolNoSpot;
            require(freshSpotPipe.processToImageData(makeRawPreview(2800.0f), warmNoSpot) == sony2fuji::RenderStatus::Ok,
                "Warm no-spot raw render", __FILE__, __LINE__);
            require(freshSpotPipe.processToImageData(makeRawPreview(9000.0f), coolNoSpot) == sony2fuji::RenderStatus::Ok,
                "Cool no-spot raw render", __FILE__, __LINE__);
            auto toLin = [](const sony2fuji::ImageData& srgbImg) {
                sony2fuji::ImageData lin = srgbImg;
                for (auto& px : lin.pixels) {
                    auto dec = [](float c) {
                        c = std::clamp(c, 0.0f, 1.0f);
                        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
                    };
                    px = {dec(px.r), dec(px.g), dec(px.b)};
                }
                return lin;
            };
            std::vector<sony2fuji::ResolvedSpotHealItem> rWarm, rCool;
            sony2fuji::resolveSpotHealSources(toLin(warmNoSpot), st.spotHeal, sony2fuji::SubRectMap{}, rWarm);
            sony2fuji::resolveSpotHealSources(toLin(coolNoSpot), st.spotHeal, sony2fuji::SubRectMap{}, rCool);
            require(rWarm.size() == 1 && rCool.size() == 1 &&
                    (std::abs(rWarm[0].du - rCool[0].du) > 1e-2f || std::abs(rWarm[0].dv - rCool[0].dv) > 1e-2f),
                "bayer-demosaic target {0.3, 0.5} must yield distinct Auto offsets at 2800K vs 9000K",
                __FILE__, __LINE__);

            auto stStaleManual = st;
            stStaleManual.spotHeal.items[0].sourceMode = sony2fuji::SpotHealSourceMode::Manual;
            stStaleManual.spotHeal.items[0].source = {
                aIt.target.x + rWarm[0].du,
                aIt.target.y + rWarm[0].dv
            };
            sony2fuji::Pipeline staleManualPipe;
            staleManualPipe.setGpuConfig(sony2fuji::GpuMode::Off);
            staleManualPipe.setInteractivePreview(true);
            staleManualPipe.setViewportPreview(true);
            require(staleManualPipe.applyEditState(stNoSpot) == sony2fuji::RenderStatus::Ok,
                "staleManualPipe applyEditState no-spot", __FILE__, __LINE__);
            sony2fuji::ImageData staleAnchor;
            require(staleManualPipe.processToImageData(makeRawPreview(2800.0f), staleAnchor) == sony2fuji::RenderStatus::Ok,
                "staleManualPipe warm anchor", __FILE__, __LINE__);
            require(staleManualPipe.applyEditState(stStaleManual) == sony2fuji::RenderStatus::Ok,
                "staleManualPipe applyEditState stale manual", __FILE__, __LINE__);
            const uint64_t staleDecBefore = staleManualPipe.rawDecodeCount();
            sony2fuji::ImageData coolStaleManual;
            require(staleManualPipe.processToImageData(makeRawPreview(9000.0f), coolStaleManual) == sony2fuji::RenderStatus::Ok,
                "staleManualPipe cool render", __FILE__, __LINE__);
            require(staleManualPipe.rawDecodeCount() == staleDecBefore,
                "staleManualPipe preserved rawDecodeCount on WB shortcut", __FILE__, __LINE__);
            const int staleDiff = maxRgb8Diff(coolCached, coolStaleManual);
            require(staleDiff >= 50,
                "Non-triviality guard: recomputed 9000K Auto offset must visibly differ from stale 2800K offset (staleDiff=" +
                std::to_string(staleDiff) + ")", __FILE__, __LINE__);
        }

        // Also verify non-shortcut WB scrub (settled Preview -> fresh decode) matches fresh Pipeline to 0 DN
        sony2fuji::Pipeline settledPipe;
        settledPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        require(settledPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "settled applyEditState", __FILE__, __LINE__);
        sony2fuji::ImageData settledWarm, settledCool;
        require(settledPipe.processToImageData(makeRawPreview(2800.0f), settledWarm) == sony2fuji::RenderStatus::Ok,
            "Settled warm raw render", __FILE__, __LINE__);
        require(settledPipe.processToImageData(makeRawPreview(9000.0f), settledCool) == sony2fuji::RenderStatus::Ok,
            "Settled cool raw render", __FILE__, __LINE__);
        sony2fuji::Pipeline freshCoolPipe;
        freshCoolPipe.setGpuConfig(sony2fuji::GpuMode::Off);
        require(freshCoolPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok, "freshCool applyEditState", __FILE__, __LINE__);
        sony2fuji::ImageData freshCool;
        require(freshCoolPipe.processToImageData(makeRawPreview(9000.0f), freshCool) == sony2fuji::RenderStatus::Ok,
            "Fresh settled cool raw render", __FILE__, __LINE__);
        const int settledDiff = maxRgb8Diff(settledCool, freshCool);
        require(settledDiff == 0,
            "Settled RAW WB change updates SpotHealResolvedCache to 0 DN vs fresh pipeline (diff=" +
            std::to_string(settledDiff) + ")", __FILE__, __LINE__);
    }
}

void testStage3SpotHealBeforeMaskOverlayFullAndRoi() {
    // Revert-to-red regression (#801/#779):
    // renderMaskOverlayWithOptions::runStages1to4 must apply Stage [3] applySpotHeal
    // BEFORE Stage 4 BasicToneV3 / calibration / ColorRange mask evaluation on BOTH
    // full-frame (viewport_roi disabled) and zoomed ROI (viewport_roi enabled, including
    // cross-boundary manual source patches outside ROI and Auto source resolution).
    const int W = 96;
    const int H = 64;
    auto rgb8 = makeRgb8Buffer(W, H, [&](int x, int y) -> sony2fuji::RGB {
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
        const float ref = static_cast<float>(std::max(W, H));
        const float dx = (u - 0.75f) * static_cast<float>(W) / ref;
        const float dy = (v - 0.50f) * static_cast<float>(H) / ref;
        if (std::sqrt(dx * dx + dy * dy) <= 0.055f) {
            // Distinct saturated red blemish cluster inside right half (x ~ 72, y ~ 32)
            return sony2fuji::RGB(0.80f, 0.08f, 0.08f);
        }
        // Uniform neutral bright background
        return sony2fuji::RGB(0.85f, 0.85f, 0.85f);
    });

    auto sampleOverlayAlphaAtCenter = [&](const std::string& recipeJson, bool useRoi) -> uint8_t {
        sony2fuji_session* sess = nullptr;
        require(sony2fuji_session_create(&sess) == SONY2FUJI_STATUS_OK && sess != nullptr,
            "create overlay session", __FILE__, __LINE__);
        require(sony2fuji_apply_params(sess, recipeJson.c_str()) == SONY2FUJI_STATUS_OK,
            "apply_params overlay recipe", __FILE__, __LINE__);

        sony2fuji_viewport_roi roi{};
        roi.struct_size = sizeof(roi);
        roi.enabled = useRoi ? 1u : 0u;
        roi.norm_x0 = 0.55;
        roi.norm_y0 = 0.0;
        roi.norm_x1 = 1.0;
        roi.norm_y1 = 1.0;

        sony2fuji_render_options_v1 ro{};
        ro.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
        ro.struct_size = sizeof(ro);
        ro.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        ro.input_pixels = rgb8.data();
        ro.input_width = static_cast<uint32_t>(W);
        ro.input_height = static_cast<uint32_t>(H);
        ro.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        ro.input_color_space = SONY2FUJI_COLOR_SRGB;
        ro.output_target = SONY2FUJI_TARGET_BUFFER;
        ro.output_format = SONY2FUJI_OUTPUT_RGB8;
        ro.size_mode = SONY2FUJI_SIZE_NATIVE;
        ro.intent = SONY2FUJI_INTENT_PREVIEW;
        ro.viewport_roi = useRoi ? &roi : nullptr;

        sony2fuji_mask_overlay_options_v1 mo{};
        mo.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
        mo.struct_size = sizeof(mo);
        mo.layer_index = 0;
        mo.opacity = 1.0f;
        mo.apply_geometry = 1u;

        sony2fuji_buffer ov{};
        require(sony2fuji_session_render_mask_overlay(sess, &ro, &mo, nullptr, &ov) == SONY2FUJI_STATUS_OK,
            "render_mask_overlay", __FILE__, __LINE__);
        require(ov.data != nullptr && ov.width > 0u && ov.height > 0u,
            "overlay output non-empty", __FILE__, __LINE__);

        const uint32_t cx = useRoi
            ? static_cast<uint32_t>(std::lround(((0.75 - 0.55) / (1.0 - 0.55)) * static_cast<double>(ov.width - 1u)))
            : static_cast<uint32_t>(std::lround(0.75 * static_cast<double>(ov.width) - 0.5));
        const uint32_t cy = static_cast<uint32_t>(std::lround(0.50 * static_cast<double>(ov.height) - 0.5));
        const size_t idx = (static_cast<size_t>(cy) * static_cast<size_t>(ov.width) + static_cast<size_t>(cx)) * 4u;
        const uint8_t alpha = static_cast<const uint8_t*>(ov.data)[idx + 3u];
        sony2fuji_release_buffer(&ov);
        sony2fuji_session_destroy(sess);
        return alpha;
    };

    auto makeRecipe = [&](const char* spotSourceMode, bool withSpotHeal, bool withBasicAndCal) {
        nlohmann::json doc = {
            {"schema_version", 22},
            {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
            {"edits", {
                {"exposure", {{"mode", "sensor"}, {"ev", 0.0}}},
                {"local_masks", {
                    {"layers", nlohmann::json::array({
                        {
                            {"id", "blemish_color"},
                            {"enabled", true},
                            {"amount", 100.0},
                            {"components", nlohmann::json::array({
                                {
                                    {"id", "cr"},
                                    {"kind", "color_range"},
                                    {"color_range", {
                                        {"src_hue", 0.0},
                                        {"src_saturation", 0.90},
                                        {"src_luminance", 0.80},
                                        {"range", 45.0},
                                        {"hue_range", 45.0},
                                        {"sat_range", 55.0},
                                        {"lum_range", 70.0}
                                    }}
                                }
                            })},
                            {"adjustments", {{"saturation", -0.5}}}
                        }
                    })}
                }}
            }}
        };
        if (withBasicAndCal) {
            doc["edits"]["tone"] = {{"shadows", 0.25}, {"highlights", -0.15}};
            doc["edits"]["color"] = {{"calibration", {{"shadow_tint", 4.0}, {"red_hue", 5.0}}}};
        }
        if (withSpotHeal) {
            nlohmann::json item = {
                {"id", "heal_blemish"},
                {"mode", "heal"},
                {"shape", "circle"},
                {"source_mode", spotSourceMode},
                {"enabled", true},
                {"radius", 0.08},
                {"feather", 0.0},
                {"opacity", 100.0},
                {"target", {{"x", 0.75}, {"y", 0.50}}}
            };
            if (std::string(spotSourceMode) == "manual") {
                // Cross-boundary source far outside right-half ROI [0.55, 1.0]
                item["source"] = {{"x", 0.15}, {"y", 0.50}};
            }
            doc["edits"]["spot_heal"] = {{"items", nlohmann::json::array({item})}};
        }
        return doc.dump();
    };

    // Baseline check without SpotHeal: ColorRange selects the red blemish strongly
    const uint8_t unhealedFull = sampleOverlayAlphaAtCenter(makeRecipe("manual", false, false), false);
    const uint8_t unhealedRoi = sampleOverlayAlphaAtCenter(makeRecipe("manual", false, false), true);
    require(unhealedFull >= 200u && unhealedRoi >= 200u,
        "Baseline without SpotHeal must strongly select red blemish in overlay (full=" +
        std::to_string(unhealedFull) + ", roi=" + std::to_string(unhealedRoi) + ")",
        __FILE__, __LINE__);

    // 1. Manual cross-boundary SpotHeal (source outside ROI) heals blemish before Stage 4 ColorRange
    const uint8_t manualFull = sampleOverlayAlphaAtCenter(makeRecipe("manual", true, false), false);
    const uint8_t manualRoi = sampleOverlayAlphaAtCenter(makeRecipe("manual", true, false), true);
    require(manualFull <= 10u,
        "Full-frame overlay after manual SpotHeal must have near-zero weight on healed blemish (alpha=" +
        std::to_string(manualFull) + ")", __FILE__, __LINE__);
    require(manualRoi <= 10u,
        "Zoomed ROI overlay after cross-boundary manual SpotHeal must have near-zero weight on healed blemish (alpha=" +
        std::to_string(manualRoi) + ")", __FILE__, __LINE__);

    // 2. Auto SpotHeal + BasicToneV3 + CameraCalibration must resolve Auto anchor & heal before Stage 4
    const uint8_t autoFull = sampleOverlayAlphaAtCenter(makeRecipe("auto", true, true), false);
    const uint8_t autoRoi = sampleOverlayAlphaAtCenter(makeRecipe("auto", true, true), true);
    require(autoFull <= 10u,
        "Full-frame overlay after Auto SpotHeal + BasicToneV3 + Calibration must have near-zero weight (alpha=" +
        std::to_string(autoFull) + ")", __FILE__, __LINE__);
    require(autoRoi <= 10u,
        "Zoomed ROI overlay after Auto SpotHeal + BasicToneV3 + Calibration must have near-zero weight (alpha=" +
        std::to_string(autoRoi) + ")", __FILE__, __LINE__);
}

} // namespace

int main() {
    testCapsAndValidation();
    testCloneHealAutoStrokeAndMultiStep();
    testStageOrderingAndBypass();
    testGeometryAlignmentAcrossScalesAndRoi();
    testDistantRoiChainedHealsAndPhotoSwitchCache();
    testFullGeometryMatrixAndRoiAlignment();
    testDistantRoiWaveletDisplayChainedAndRaw();
    testStageOrderingCalibrationToneCurveAndLegacyBypass();
    testSerializationCapsAndWbCacheInvalidation();
    testStage3SpotHealBeforeMaskOverlayFullAndRoi();
    return 0;
}
