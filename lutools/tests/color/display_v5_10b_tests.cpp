#include "domain/color/photo_color.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/tone/photo_auto_adjust.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/effects/photo_clarity_v5.h"
#include "domain/tone/photo_display_v5_exposure.h"
#include "pipeline/sdr/pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

double srgbEnc(double lin) {
    const double c = std::clamp(lin, 0.0, 1.0);
    return (c <= 0.0031308) ? (c * 12.92) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
}

double srgbDec(double enc) {
    const double c = std::clamp(enc, 0.0, 1.0);
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

uint8_t toU8(double lin) {
    return static_cast<uint8_t>(std::lround(std::clamp(srgbEnc(lin), 0.0, 1.0) * 255.0));
}

sony2fuji::Pipeline::RenderExecutionOptions makeDisplayOpt(const std::vector<uint8_t>& rgb8, int w, int h) {
    sony2fuji::Pipeline::RenderExecutionOptions opt{};
    opt.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    opt.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    opt.inputPixels = rgb8.data();
    opt.inputWidth = static_cast<uint32_t>(w);
    opt.inputHeight = static_cast<uint32_t>(h);
    opt.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    opt.inputIsLinear = false;
    opt.intent = sony2fuji::RenderIntent::Final;
    opt.sizeMode = sony2fuji::RenderSizeMode::Native;
    opt.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    opt.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    return opt;
}

sony2fuji::RenderParams makeDisplayParams(const std::vector<uint8_t>& rgb8, int w, int h) {
    sony2fuji::RenderParams rp{};
    rp.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    rp.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    rp.inputPixels = rgb8.data();
    rp.inputWidth = static_cast<uint32_t>(w);
    rp.inputHeight = static_cast<uint32_t>(h);
    rp.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    rp.inputIsLinear = false;
    rp.wbMode = sony2fuji::RenderWhiteBalanceMode::Camera;
    rp.intent = sony2fuji::RenderIntent::Final;
    rp.sizeMode = sony2fuji::RenderSizeMode::Native;
    rp.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    rp.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    return rp;
}

const uint8_t* bytesOf(const sony2fuji::OwnedPixelBuffer& b) {
    return static_cast<const uint8_t*>(b.data);
}

// Build a 64x64 colorful image: left half dark saturated (sRGB luma ~0.18),
// right half bright saturated (sRGB luma ~0.68), with fine checkerboard texture for spatial ops.
std::vector<uint8_t> makeTwoZoneColorfulRgb8(int w, int h) {
    std::vector<uint8_t> rgb(size_t(w) * h * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = (size_t(y) * w + x) * 3u;
            const int tex = (((x + y) & 1) == 0) ? 10 : -10;
            if (x < w / 2) {
                rgb[idx + 0] = static_cast<uint8_t>(std::clamp(88 + tex, 0, 255));
                rgb[idx + 1] = static_cast<uint8_t>(std::clamp(34 + tex / 2, 0, 255));
                rgb[idx + 2] = static_cast<uint8_t>(std::clamp(22 + tex / 2, 0, 255));
            } else {
                rgb[idx + 0] = static_cast<uint8_t>(std::clamp(215 + tex, 0, 255));
                rgb[idx + 1] = static_cast<uint8_t>(std::clamp(165 + tex / 2, 0, 255));
                rgb[idx + 2] = static_cast<uint8_t>(std::clamp(115 + tex / 2, 0, 255));
            }
        }
    }
    return rgb;
}

sony2fuji::MaskComponent makeLumaComp(float lo, float hi, float fLo = 0.02f, float fHi = 0.02f) {
    sony2fuji::MaskComponent c{};
    c.id = "lum";
    c.enabled = true;
    c.kind = sony2fuji::MaskComponentKind::LuminanceRange;
    c.luminanceRange = {lo, hi, fLo, fHi};
    return c;
}

void testItem1PreExposureMaskWeightsCpu() {
    const int w = 64, h = 64;
    const auto rgb = makeTwoZoneColorfulRgb8(w, h);
    const auto opt = makeDisplayOpt(rgb, w, h);
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    // 1a. LuminanceRange [0, 0.30] + exposure +1.5 + saturation -1.0:
    // Left half (orig sRGB luma ~0.18) gets lifted above 0.30 by +1.5 EV,
    // yet must still be selected (desaturated) identically to saturation-only selection.
    {
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sony2fuji::LocalMaskLayer layer{};
        layer.id = "m1a";
        layer.enabled = true;
        layer.amount = 100.0f;
        layer.components = {makeLumaComp(0.0f, 0.30f)};
        layer.adjustments.exposureEv = 1.5f;
        layer.adjustments.saturation = -1.0f;
        st.localMasks.layers = {layer};

        sony2fuji::OwnedPixelBuffer out{};
        const bool ok = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &out) == sony2fuji::RenderStatus::Ok;
        // Sample center of left dark zone (x=16, y=32) and right bright zone (x=48, y=32).
        const size_t leftOff = (size_t(32) * w + 16) * 3u;
        const size_t rightOff = (size_t(32) * w + 48) * 3u;
        const auto* od = bytesOf(out);
        const int leftChroma = std::max({
            std::abs(int(od[leftOff]) - int(od[leftOff + 1])),
            std::abs(int(od[leftOff + 1]) - int(od[leftOff + 2])),
            std::abs(int(od[leftOff]) - int(od[leftOff + 2]))
        });
        const int rightChroma = std::max({
            std::abs(int(od[rightOff]) - int(od[rightOff + 1])),
            std::abs(int(od[rightOff + 1]) - int(od[rightOff + 2])),
            std::abs(int(od[rightOff]) - int(od[rightOff + 2]))
        });
        check(ok && leftChroma <= 1 && rightChroma >= 80,
              "10b-1a LuminanceRange+exp+1.5+sat-1 keeps pre-exp selection leftChroma=" +
              std::to_string(leftChroma) + " rightChroma=" + std::to_string(rightChroma));

        // Compare against explicit two-step: first exposure only (saving pre-exp weights), then saturation with same mask.
        sony2fuji::CanonicalEditState stSatOnly = st;
        stSatOnly.localMasks.layers[0].adjustments.exposureEv = 0.0f;
        sony2fuji::OwnedPixelBuffer outSatOnly{};
        const bool okSat = pipe.applyEditState(stSatOnly) == sony2fuji::RenderStatus::Ok &&
                           pipe.renderWithOptions(opt, nullptr, &outSatOnly) == sony2fuji::RenderStatus::Ok;
        const auto* osd = bytesOf(outSatOnly);
        const int satOnlyLeftChroma = std::abs(int(osd[leftOff]) - int(osd[leftOff + 2]));
        check(okSat && satOnlyLeftChroma <= 1 && leftChroma <= 1,
              "10b-1a selection matches sat-only leftChroma=" + std::to_string(leftChroma) +
              " satOnly=" + std::to_string(satOnlyLeftChroma));
    }

    // 1b. autoMask Brush + exposure +2.0 + highlights -0.9:
    // Brush center must NOT punch a hole (weight stays ~1.0, highlights still act on center).
    {
        std::vector<uint8_t> uniform(size_t(w) * h * 3u);
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            uniform[i * 3 + 0] = 110;
            uniform[i * 3 + 1] = 100;
            uniform[i * 3 + 2] = 95;
        }
        const auto uOpt = makeDisplayOpt(uniform, w, h);
        sony2fuji::LocalMaskLayer autoLayer{};
        autoLayer.id = "m1b";
        autoLayer.enabled = true;
        autoLayer.amount = 100.0f;
        sony2fuji::MaskComponent bc{};
        bc.id = "b1";
        bc.enabled = true;
        bc.kind = sony2fuji::MaskComponentKind::Brush;
        sony2fuji::BrushStroke st1{};
        st1.radius = 0.25f;
        st1.feather = 20.0f;
        st1.flow = 100.0f;
        st1.density = 100.0f;
        st1.autoMask = true;
        st1.points = {{0.5f, 0.5f}};
        bc.brush.strokes = {st1};
        autoLayer.components = {bc};
        autoLayer.adjustments.exposureEv = 2.0f;
        autoLayer.adjustments.highlights = -0.9f;

        sony2fuji::LocalMaskLayer nonAutoLayer = autoLayer;
        nonAutoLayer.components[0].brush.strokes[0].autoMask = false;

        sony2fuji::CanonicalEditState sAuto{}, sNoAuto{};
        sAuto.processingVersion = sNoAuto.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sAuto.localMasks.layers = {autoLayer};
        sNoAuto.localMasks.layers = {nonAutoLayer};
        sony2fuji::OwnedPixelBuffer oAuto{}, oNoAuto{};
        const bool ok = pipe.applyEditState(sAuto) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(uOpt, nullptr, &oAuto) == sony2fuji::RenderStatus::Ok &&
                        pipe.applyEditState(sNoAuto) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(uOpt, nullptr, &oNoAuto) == sony2fuji::RenderStatus::Ok;
        // On a uniform image, autoMask brush must equal non-autoMask brush at the center (no hole!).
        const size_t ctr = (size_t(h / 2) * w + w / 2) * 3u;
        const auto* oa = bytesOf(oAuto);
        const auto* on = bytesOf(oNoAuto);
        const int ctrDiff = ok ? std::max({
            std::abs(int(oa[ctr]) - int(on[ctr])),
            std::abs(int(oa[ctr + 1]) - int(on[ctr + 1])),
            std::abs(int(oa[ctr + 2]) - int(on[ctr + 2]))
        }) : 999;
        check(ok && ctrDiff <= 1, "10b-1b autoMask brush+exp+2+highlights center has no hole diff=" + std::to_string(ctrDiff));
    }

    // 1c. Layer 0 LuminanceRange [0, 0.30] + saturation -1.0 (no exp), Layer 1 full-image exposure -1.5:
    // Layer 0 selection must NOT be polluted by Layer 1's darkening (right half stays saturated!).
    {
        sony2fuji::LocalMaskLayer l0{};
        l0.id = "l0";
        l0.enabled = true;
        l0.amount = 100.0f;
        l0.components = {makeLumaComp(0.0f, 0.30f)};
        l0.adjustments.saturation = -1.0f;

        sony2fuji::LocalMaskLayer l1{};
        l1.id = "l1";
        l1.enabled = true;
        l1.inverted = true;
        l1.amount = 100.0f;
        l1.adjustments.exposureEv = -1.5f;

        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.localMasks.layers = {l0, l1};
        sony2fuji::OwnedPixelBuffer out{};
        const bool ok = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &out) == sony2fuji::RenderStatus::Ok;
        const size_t leftOff = (size_t(32) * w + 16) * 3u;
        const size_t rightOff = (size_t(32) * w + 48) * 3u;
        const auto* od = bytesOf(out);
        const int leftChroma = std::abs(int(od[leftOff]) - int(od[leftOff + 2]));
        const int rightChroma = std::abs(int(od[rightOff]) - int(od[rightOff + 2]));
        check(ok && leftChroma <= 1 && rightChroma >= 40,
              "10b-1c Layer0 luma+sat unaffected by Layer1 exp-1.5 leftChroma=" +
              std::to_string(leftChroma) + " rightChroma=" + std::to_string(rightChroma));
    }

    // 1d. Spatial Stage 6 (sharpening + denoise) with LuminanceRange [0, 0.30] + exposure +1.5:
    // Left dark textured half lifted above 0.30 must still receive spatial denoise/sharpening.
    {
        sony2fuji::LocalMaskLayer lBase{};
        lBase.id = "l1d";
        lBase.enabled = true;
        lBase.amount = 100.0f;
        lBase.components = {makeLumaComp(0.0f, 0.30f)};
        lBase.adjustments.exposureEv = 1.5f;

        sony2fuji::LocalMaskLayer lSpatial = lBase;
        lSpatial.adjustments.denoise = 1.0f;

        sony2fuji::CanonicalEditState sBase{}, sSp{};
        sBase.processingVersion = sSp.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sBase.localMasks.layers = {lBase};
        sSp.localMasks.layers = {lSpatial};
        sony2fuji::OwnedPixelBuffer oBase{}, oSp{};
        const bool ok = pipe.applyEditState(sBase) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oBase) == sony2fuji::RenderStatus::Ok &&
                        pipe.applyEditState(sSp) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oSp) == sony2fuji::RenderStatus::Ok;
        // Denoise blurs the +/-10 checkerboard on the left half -> significant diff vs exposure-only!
        int maxLeftDiff = 0;
        const auto* osp = bytesOf(oSp);
        const auto* ob = bytesOf(oBase);
        for (int y = 12; y < h - 12; ++y) {
            for (int x = 8; x < w / 2 - 8; ++x) {
                const size_t off = (size_t(y) * w + x) * 3u;
                maxLeftDiff = std::max(maxLeftDiff, std::abs(int(osp[off]) - int(ob[off])));
            }
        }
        check(ok && maxLeftDiff >= 5,
              "10b-1d Spatial denoise with LuminanceRange+exp+1.5 acts on lifted dark zone diff=" + std::to_string(maxLeftDiff));
    }

    // 1e. Cross-layer Stage 8 post-look: Layer 0 luma [0, 0.30] + dehaze +0.8 (no exp), Layer 1 full exp -1.5.
    {
        sony2fuji::LocalMaskLayer l0{};
        l0.id = "l0dz";
        l0.enabled = true;
        l0.amount = 100.0f;
        l0.components = {makeLumaComp(0.0f, 0.30f)};
        l0.adjustments.dehaze = 0.8f;

        sony2fuji::LocalMaskLayer l1{};
        l1.id = "l1dz";
        l1.enabled = true;
        l1.inverted = true;
        l1.amount = 100.0f;
        l1.adjustments.exposureEv = -1.5f;

        sony2fuji::CanonicalEditState sBoth{}, sExpOnly{};
        sBoth.processingVersion = sExpOnly.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sBoth.localMasks.layers = {l0, l1};
        sExpOnly.localMasks.layers = {l1};
        sony2fuji::OwnedPixelBuffer oBoth{}, oExp{};
        const bool ok = pipe.applyEditState(sBoth) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oBoth) == sony2fuji::RenderStatus::Ok &&
                        pipe.applyEditState(sExpOnly) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oExp) == sony2fuji::RenderStatus::Ok;
        // Right half (originally bright > 0.30, darkened into <= 0.30 by Layer 1) must NOT get Layer 0 dehaze!
        int maxRightDiff = 0;
        const auto* ob = bytesOf(oBoth);
        const auto* oe = bytesOf(oExp);
        for (int y = 8; y < h - 8; ++y) {
            for (int x = w / 2 + 8; x < w - 8; ++x) {
                const size_t off = (size_t(y) * w + x) * 3u;
                for (int c = 0; c < 3; ++c) {
                    maxRightDiff = std::max(maxRightDiff, std::abs(int(ob[off + c]) - int(oe[off + c])));
                }
            }
        }
        check(ok && maxRightDiff <= 1,
              "10b-1e Layer0 post-look dehaze uses pre-exp weight rightDiff=" + std::to_string(maxRightDiff));
    }
}

void testItem2AutoExposureAndAutoAdjustV5() {
    const int w = 160, h = 120;
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    // 2a-1. Green cast (+0.08): applying returned v5 WB reduces cast cleanly without overshooting/reversing sign.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float fx = float(x) / float(w - 1);
                const double base = 0.04 + 0.42 * fx;
                const size_t idx = (size_t(y) * w + x) * 3u;
                // Green cast: G lifted by 2^(+0.08) relative to R,B.
                rgb[idx + 0] = toU8(base);
                rgb[idx + 1] = toU8(base * std::exp2(0.12));
                rgb[idx + 2] = toU8(base);
            }
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        sony2fuji::AutoAdjustReport rep{};
        const auto rp = makeDisplayParams(rgb, w, h);
        const bool ok = pipe.estimateAutoAdjust(rp, sony2fuji::AutoAdjustScene::Auto, rep) == sony2fuji::RenderStatus::Ok;
        check(ok && rep.whiteBalance == sony2fuji::AutoAdjustWhiteBalance::Relative && rep.tint > 2.0f && rep.tint < 25.0f,
              "10b-2a green cast v5 auto-adjust tint reasonable (no 5.4x overshoot) tint=" + std::to_string(rep.tint));

        // Apply returned WB to mid-gray cast sample and verify cast shrinks and does NOT reverse sign.
        const sony2fuji::RGB castPx(0.20f, static_cast<float>(0.20 * std::exp2(0.12)), 0.20f);
        const auto dv5 = sony2fuji::makeDisplayV5ExposureWbParams(
            true, sony2fuji::ProcessingVersion::BasicV5, true, rep.temperature, rep.tint, 0.0f, 1.0f, {1, 1, 1});
        const sony2fuji::RGB fixed = sony2fuji::applyDisplayV5ExposureWb(castPx, dv5);
        const double beforeCast = std::log2(castPx.g / std::sqrt(double(castPx.r) * castPx.b));
        const double afterCast = std::log2(fixed.g / std::sqrt(double(fixed.r) * fixed.b));
        check(afterCast >= -0.01 && std::abs(afterCast) < std::abs(beforeCast) * 0.7,
              "10b-2a green cast shrinks without sign reversal before=" + std::to_string(beforeCast) +
              " after=" + std::to_string(afterCast));
    }

    // 2a-2. Cool cast (matching auto_adjust_tests.cpp cool_cast (0.714, 1.0, 1.2)):
    // v5 auto-adjust warms cleanly without 5.5x overshoot or sign reversal.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float fx = float(x) / float(w - 1);
                const double base = 0.04 + 0.36 * fx;
                const size_t idx = (size_t(y) * w + x) * 3u;
                rgb[idx + 0] = toU8(base * 0.714);
                rgb[idx + 1] = toU8(base * 1.000);
                rgb[idx + 2] = toU8(base * 1.200);
            }
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        sony2fuji::AutoAdjustReport rep{};
        const auto rp = makeDisplayParams(rgb, w, h);
        const bool ok = pipe.estimateAutoAdjust(rp, sony2fuji::AutoAdjustScene::Auto, rep) == sony2fuji::RenderStatus::Ok;
        const float u = sony2fuji::displayV5TempSliderFromKelvin(rep.temperature);
        check(ok && rep.temperature > 6600.0f && u > 1.0f && u < 25.0f,
              "10b-2a cool cast v5 auto-adjust temp reasonable K=" + std::to_string(rep.temperature) + " u=" + std::to_string(u));

        const sony2fuji::RGB castPx(0.20f * 0.714f, 0.20f, 0.20f * 1.200f);
        const auto dv5 = sony2fuji::makeDisplayV5ExposureWbParams(
            true, sony2fuji::ProcessingVersion::BasicV5, true, rep.temperature, rep.tint, 0.0f, 1.0f, {1, 1, 1});
        const sony2fuji::RGB fixed = sony2fuji::applyDisplayV5ExposureWb(castPx, dv5);
        const double beforeBR = std::log2(double(castPx.b) / castPx.r);
        const double afterBR = std::log2(double(fixed.b) / fixed.r);
        check(afterBR >= -0.02 && std::abs(afterBR) < std::abs(beforeBR) * 0.90,
              "10b-2a cool cast shrinks without sign reversal before=" + std::to_string(beforeBR) +
              " after=" + std::to_string(afterBR));
    }

    // 2b. Dark image with linear median 0.04 and P99.5 ~0.30: v5 auto-exposure brings rendered median back to 0.1845 +/- 5%.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (size_t(y) * w + x) * 3u;
                const double lin = (x < 12 && y < 12) ? 0.30 : 0.04;
                const uint8_t v = toU8(lin);
                rgb[idx + 0] = v;
                rgb[idx + 1] = v;
                rgb[idx + 2] = v;
            }
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        float evV5 = 0.0f;
        auto rp = makeDisplayParams(rgb, w, h);
        rp.wbMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        rp.temperature = 6500.0f;
        rp.tint = 0.0f;
        const bool ok5 = pipe.estimateAutoExposure(rp, evV5) == sony2fuji::RenderStatus::Ok;
        // Apply returned EV and check rendered linear median.
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        st.exposureEv = evV5;
        sony2fuji::OwnedPixelBuffer out{};
        const bool okR = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                         pipe.renderWithOptions(makeDisplayOpt(rgb, w, h), nullptr, &out) == sony2fuji::RenderStatus::Ok;
        std::vector<double> lumas;
        lumas.reserve(size_t(w) * h);
        const auto* od = bytesOf(out);
        for (size_t i = 0; i < size_t(w) * h; ++i) {
            const double r = srgbDec(od[i * 3 + 0] / 255.0);
            const double g = srgbDec(od[i * 3 + 1] / 255.0);
            const double b = srgbDec(od[i * 3 + 2] / 255.0);
            lumas.push_back(0.2126 * r + 0.7152 * g + 0.0722 * b);
        }
        std::sort(lumas.begin(), lumas.end());
        const double medAfter = lumas[lumas.size() / 2];
        check(ok5 && okR && std::abs(medAfter - 0.1845) <= 0.1845 * 0.05,
              "10b-2b median=0.04 P99.5=0.30 v5 auto-exposure lands near 0.1845 (+/-5%) ev=" +
              std::to_string(evV5) + " medAfter=" + std::to_string(medAfter));

        // Version 4 unchanged (still uses legacy linear log2(0.1845/0.04) with 4x highlight cap).
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::FrontEndV4);
        float evV4 = 0.0f;
        const bool ok4 = pipe.estimateAutoExposure(rp, evV4) == sony2fuji::RenderStatus::Ok;
        check(ok4 && std::abs(evV4 - evV5) > 0.3f,
              "10b-2b v4 auto-exposure keeps legacy formula evV4=" + std::to_string(evV4) +
              " evV5=" + std::to_string(evV5));
    }

    // 12-1a. 70% pure black + 30% bright subject (0.5..0.8 linear): v5 auto-exposure highlight ceiling prevents subject blowout.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u, 0);
        const size_t total = size_t(w) * h;
        const size_t blackCount = (total * 70u) / 100u;
        for (size_t i = blackCount; i < total; ++i) {
            const double frac = double(i - blackCount) / double(total - blackCount - 1u);
            const double lin = 0.50 + 0.30 * frac;
            const uint8_t v = toU8(lin);
            rgb[i * 3 + 0] = v;
            rgb[i * 3 + 1] = v;
            rgb[i * 3 + 2] = v;
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        float evV5 = 0.0f;
        auto rp = makeDisplayParams(rgb, w, h);
        const bool ok5 = pipe.estimateAutoExposure(rp, evV5) == sony2fuji::RenderStatus::Ok;
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.exposureEv = evV5;
        sony2fuji::OwnedPixelBuffer out{};
        const bool okR = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                         pipe.renderWithOptions(makeDisplayOpt(rgb, w, h), nullptr, &out) == sony2fuji::RenderStatus::Ok;
        const auto* od = bytesOf(out);
        size_t pureWhite = 0;
        for (size_t i = blackCount; i < total; ++i) {
            if (od[i * 3 + 0] >= 254 && od[i * 3 + 1] >= 254 && od[i * 3 + 2] >= 254) ++pureWhite;
        }
        const double subjPureWhitePct = 100.0 * double(pureWhite) / double(total - blackCount);
        check(ok5 && okR && evV5 >= 0.0f && evV5 < 1.0f && subjPureWhitePct < 1.0,
              "12-1a 70% black + 30% bright subject avoids blowout ev=" + std::to_string(evV5) +
              " subjPureWhite%=" + std::to_string(subjPureWhitePct));
    }

    // 12-1b. Ordinary dark-median photo that already has 5% near-white (P98 >= 0.95 sRGB): must not push into blown white.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        const size_t total = size_t(w) * h;
        const size_t nearWhiteCount = (total * 5u) / 100u;
        for (size_t i = 0; i < total; ++i) {
            double lin = 0.06;
            if (i < nearWhiteCount) lin = 0.96;
            else if (i < (total * 20u) / 100u) lin = 0.75;
            const uint8_t v = toU8(lin);
            rgb[i * 3 + 0] = v;
            rgb[i * 3 + 1] = v;
            rgb[i * 3 + 2] = v;
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        float evV5 = 0.0f;
        auto rp = makeDisplayParams(rgb, w, h);
        const bool ok5 = pipe.estimateAutoExposure(rp, evV5) == sony2fuji::RenderStatus::Ok;
        check(ok5 && evV5 >= 0.0f && evV5 <= 0.05f,
              "12-1b 5%-near-white photo not pushed brighter ev=" + std::to_string(evV5));
    }

    // 12b-1c. Dark night scene (median sRGB 0.18) + 0.6% streetlights (250/255): P98 cap lets median lift to ~0.1845 linear.
    {
        const int nw = 100, nh = 100;
        const size_t total = size_t(nw) * nh;
        const size_t lampCount = 60u;  // 0.6%
        std::vector<uint8_t> rgb(total * 3u);
        const uint8_t base = static_cast<uint8_t>(std::lround(0.18 * 255.0));
        for (size_t i = 0; i < total; ++i) {
            const uint8_t v = (i < lampCount) ? 250u : base;
            rgb[i * 3 + 0] = v;
            rgb[i * 3 + 1] = v;
            rgb[i * 3 + 2] = v;
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        float evV5 = 0.0f;
        auto rp = makeDisplayParams(rgb, nw, nh);
        const bool ok5 = pipe.estimateAutoExposure(rp, evV5) == sony2fuji::RenderStatus::Ok;
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.exposureEv = evV5;
        sony2fuji::OwnedPixelBuffer out{};
        const bool okR = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                         pipe.renderWithOptions(makeDisplayOpt(rgb, nw, nh), nullptr, &out) == sony2fuji::RenderStatus::Ok;
        const auto* od = bytesOf(out);
        std::vector<double> lumas(total);
        for (size_t i = 0; i < total; ++i) {
            lumas[i] = 0.2126 * srgbDec(od[i * 3 + 0] / 255.0) +
                       0.7152 * srgbDec(od[i * 3 + 1] / 255.0) +
                       0.0722 * srgbDec(od[i * 3 + 2] / 255.0);
        }
        std::sort(lumas.begin(), lumas.end());
        const double medAfter = lumas[total / 2];
        check(ok5 && okR && evV5 > 1.0f && std::abs(medAfter - 0.1845) <= 0.1845 * 0.05,
              "12b-1c dark night + 0.6% streetlights lifts median to ~0.1845 ev=" +
              std::to_string(evV5) + " medAfter=" + std::to_string(medAfter));
    }

    // 12b-1d. Dark indoor subject (median sRGB 0.25) + 1.5% bright window (245/255): P98 cap lets median lift to ~0.1845 linear.
    {
        const int nw = 100, nh = 100;
        const size_t total = size_t(nw) * nh;
        const size_t winCount = 150u;  // 1.5%
        std::vector<uint8_t> rgb(total * 3u);
        const uint8_t base = static_cast<uint8_t>(std::lround(0.25 * 255.0));
        for (size_t i = 0; i < total; ++i) {
            const uint8_t v = (i < winCount) ? 245u : base;
            rgb[i * 3 + 0] = v;
            rgb[i * 3 + 1] = v;
            rgb[i * 3 + 2] = v;
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        float evV5 = 0.0f;
        auto rp = makeDisplayParams(rgb, nw, nh);
        const bool ok5 = pipe.estimateAutoExposure(rp, evV5) == sony2fuji::RenderStatus::Ok;
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.exposureEv = evV5;
        sony2fuji::OwnedPixelBuffer out{};
        const bool okR = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                         pipe.renderWithOptions(makeDisplayOpt(rgb, nw, nh), nullptr, &out) == sony2fuji::RenderStatus::Ok;
        const auto* od = bytesOf(out);
        std::vector<double> lumas(total);
        for (size_t i = 0; i < total; ++i) {
            lumas[i] = 0.2126 * srgbDec(od[i * 3 + 0] / 255.0) +
                       0.7152 * srgbDec(od[i * 3 + 1] / 255.0) +
                       0.0722 * srgbDec(od[i * 3 + 2] / 255.0);
        }
        std::sort(lumas.begin(), lumas.end());
        const double medAfter = lumas[total / 2];
        check(ok5 && okR && evV5 > 0.8f && std::abs(medAfter - 0.1845) <= 0.1845 * 0.05,
              "12b-1d dark indoor + 1.5% bright window lifts median to ~0.1845 ev=" +
              std::to_string(evV5) + " medAfter=" + std::to_string(medAfter));
    }

    // 12-2a. Muted-color photo auto-adjust vibrance: v5 uses calibrated 0.25 cap while v4 keeps 0.15 cap unchanged.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (size_t(y) * w + x) * 3u;
                const double base = 0.08 + 0.35 * (double(x) / double(w - 1));
                // Low-saturation muted warm/cool tones (HSV sat ~0.075 -> below 0.16, above 0.03..0.07 ramp).
                rgb[idx + 0] = toU8(base * 1.06);
                rgb[idx + 1] = toU8(base * 1.02);
                rgb[idx + 2] = toU8(base * 0.94);
            }
        }
        auto rp = makeDisplayParams(rgb, w, h);
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::FrontEndV4);
        sony2fuji::AutoAdjustReport rep4{};
        const bool ok4 = pipe.estimateAutoAdjust(rp, sony2fuji::AutoAdjustScene::Auto, rep4) == sony2fuji::RenderStatus::Ok;
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::BasicV5);
        sony2fuji::AutoAdjustReport rep5{};
        const bool ok5 = pipe.estimateAutoAdjust(rp, sony2fuji::AutoAdjustScene::Auto, rep5) == sony2fuji::RenderStatus::Ok;
        check(ok4 && ok5 && rep4.vibrance > 0.0f && rep4.vibrance <= 0.15f &&
              rep5.vibrance > rep4.vibrance + 0.04f && rep5.vibrance <= 0.25f,
              "12-2a muted-color auto vibrance scales up for v5 while v4 stays unchanged v4=" +
              std::to_string(rep4.vibrance) + " v5=" + std::to_string(rep5.vibrance));
    }

    // 2c. v4 auto-adjust WB keeps legacy relativeTemperatureTint unchanged.
    {
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float fx = float(x) / float(w - 1);
                const double base = 0.04 + 0.42 * fx;
                const size_t idx = (size_t(y) * w + x) * 3u;
                rgb[idx + 0] = toU8(base);
                rgb[idx + 1] = toU8(base * std::exp2(0.12));
                rgb[idx + 2] = toU8(base);
            }
        }
        pipe.setProcessingVersion(sony2fuji::ProcessingVersion::FrontEndV4);
        sony2fuji::AutoAdjustReport rep4{};
        const auto rp = makeDisplayParams(rgb, w, h);
        const bool ok4 = pipe.estimateAutoAdjust(rp, sony2fuji::AutoAdjustScene::Auto, rep4) == sony2fuji::RenderStatus::Ok;
        check(ok4 && rep4.tint > 30.0f,
              "10b-2c v4 auto-adjust retains legacy relativeTemperatureTint tint=" + std::to_string(rep4.tint));
    }
}

void testItem4Suggestions() {
    // 4a. Backward difference at m == 700 upper bound on extreme saturated red (1, 0, 0).
    {
        double k = 0.0, t = 0.0;
        sony2fuji::solveDisplayV5RelativeWb(sony2fuji::RGB(1.0f, 0.0f, 0.0f), k, t);
        const float u = sony2fuji::displayV5TempSliderFromKelvin(k);
        // With backward difference, d converges cleanly to ~ -32.87 instead of breaking early at -33.98.
        check(std::isfinite(k) && std::isfinite(t) && std::abs(u - (-100.0f)) < 1e-3f &&
              t > -33.3 && t < -32.4,
              "10b-4a extreme red backward diff converges cleanly u=" + std::to_string(u) +
              " tint=" + std::to_string(t));
    }
}

void testItem5ClarityNegativeSrgb() {
    // 5a. Direct pixel check: negative encoded sRGB blue (from display v5 warm+green WB on saturated yellow)
    // must decode via symmetric working TRC (matching GPU DehazeV5Decode3), keeping pure yellow blue near 0.
    {
        const sony2fuji::RGB enc(0.95f, 0.85f, -0.65f);
        const float scaled = sony2fuji::clarityV5Amount(0.4f);
        const sony2fuji::RGB out = sony2fuji::applyClarityV5Pixel(
            enc, 0.05f, 0.05f, 0.0f, 0.4f, scaled, sony2fuji::TargetGamut::sRGB);
        check(out.b <= 0.01f,
              "10b-5a ClarityV5 pixel negative sRGB blue stays near 0 (not ~0.10) b=" + std::to_string(out.b));
    }

    // 5b. Full pipeline CPU: saturated yellow block + dark border with EV=-1, temp=+30, tint=-25,
    // mask clarity +0.4 == whole clarity +0.4 (<= 1 DN) and saturated yellow center blue == 0.
    {
        const int w = 96, h = 96;
        std::vector<uint8_t> rgb(size_t(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const bool yellow = (x >= 20 && x < w - 20 && y >= 20 && y < h - 20);
                const size_t idx = (size_t(y) * w + x) * 3u;
                rgb[idx + 0] = yellow ? 250 : 60;
                rgb[idx + 1] = yellow ? 235 : 55;
                rgb[idx + 2] = yellow ? 5 : 50;
            }
        }
        sony2fuji::Pipeline pipe;
        pipe.setGpuConfig(sony2fuji::GpuMode::Off);
        const auto opt = makeDisplayOpt(rgb, w, h);

        sony2fuji::CanonicalEditState stWhole{}, stMask{};
        stWhole.processingVersion = stMask.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        stWhole.whiteBalanceMode = stMask.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        stWhole.exposureEv = stMask.exposureEv = -1.0f;
        stWhole.temperatureKelvin = stMask.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(30.0);
        stWhole.tint = stMask.tint = -25.0f;
        stWhole.atmosphere.clarity = 0.4f;

        sony2fuji::LocalMaskLayer lm{};
        lm.id = "cl5"; lm.enabled = true; lm.inverted = true; lm.amount = 100.0f;
        lm.adjustments.clarity = 0.4f;
        stMask.localMasks.layers = {lm};

        sony2fuji::OwnedPixelBuffer oWhole{}, oMask{};
        const bool ok = pipe.applyEditState(stWhole) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oWhole) == sony2fuji::RenderStatus::Ok &&
                        pipe.applyEditState(stMask) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &oMask) == sony2fuji::RenderStatus::Ok;
        const auto* pw = bytesOf(oWhole);
        const auto* pm = bytesOf(oMask);
        int maxDiff = 0;
        for (size_t i = 0; i < size_t(w) * h * 3u; ++i) {
            maxDiff = std::max(maxDiff, std::abs(int(pw[i]) - int(pm[i])));
        }
        const size_t cOff = (size_t(h / 2) * w + w / 2) * 3u;
        check(ok && maxDiff <= 1 && pw[cOff + 2] <= 1 && pm[cOff + 2] <= 1,
              "10b-5b CPU saturated yellow clarity mask==whole maxDiff=" + std::to_string(maxDiff) +
              " wholeB=" + std::to_string(int(pw[cOff + 2])) + " maskB=" + std::to_string(int(pm[cOff + 2])));
    }
}

} // namespace

int main() {
    testItem1PreExposureMaskWeightsCpu();
    testItem2AutoExposureAndAutoAdjustV5();
    testItem4Suggestions();
    testItem5ClarityNegativeSrgb();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "PASS display_v5_10b_tests\n";
    return 0;
}
