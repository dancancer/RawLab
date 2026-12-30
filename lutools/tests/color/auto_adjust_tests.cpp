#include "domain/tone/photo_auto_adjust.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <vector>

namespace {

using namespace sony2fuji;

constexpr int kWidth = 360, kHeight = 240;
constexpr float kDaylight = 13.0f;  // 采样值到绝对亮度的偏移：正午室外
constexpr float kNight = 0.0f;

struct Scene {
    std::vector<RGB> pixels = std::vector<RGB>(size_t(kWidth) * kHeight);
    AutoAdjustInput input;
};

// shade 收到归一化坐标，返回相对中灰的 EV 和颜色。
using Shade = std::function<RGB(float x, float y)>;

Scene makeScene(const Shade& shade, float luminanceOffset = kDaylight) {
    Scene scene;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) scene.pixels[size_t(y) * kWidth + x] = shade((x + .5f) / kWidth, (y + .5f) / kHeight);
    }
    scene.input.width = kWidth;
    scene.input.height = kHeight;
    scene.input.sceneGamutCompression = true;
    scene.input.sceneLuminanceOffsetEv = luminanceOffset;
    scene.input.sceneLuminanceExact = true;
    return scene;
}

AutoAdjustEstimate run(Scene& scene, AutoAdjustScene hint = AutoAdjustScene::Auto) {
    scene.input.pixels = scene.pixels.data();
    scene.input.scene = hint;
    AutoAdjustEstimate out;
    assert(estimateAutoAdjust(scene.input, out));
    return out;
}

RGB gray(float ev, float red = 1, float green = 1, float blue = 1) {
    const float value = .1845f * std::exp2(ev);
    return {value * red, value * green, value * blue};
}

// 曝光正常的场景：横向铺满从深暗到亮部的影调，带一点颜色变化。
float balancedEv(float x) {
    return -4.2f + 7.6f * x;
}

Scene balanced(float shiftEv, float luminanceOffset = kDaylight) {
    return makeScene([=](float x, float y) {
        const float colour = .25f * std::sin(40 * y);
        return gray(balancedEv(x) + shiftEv, 1 + colour, 1, 1 - colour);
    }, luminanceOffset);
}

const AutoAdjustNote* note(const AutoAdjustReport& report, const char* field) {
    for (const auto& item : report.notes) {
        if (!std::strcmp(item.field, field)) return &item;
    }
    return nullptr;
}

void wellExposedPhotoStaysPut() {
    auto scene = balanced(0);
    const auto out = run(scene);
    const auto& r = out.report;
    assert(r.exposureEv == 0 && r.shadows == 0 && r.highlights == 0);
    assert(!out.whiteBalanceChanged);
    assert(std::abs(r.blackPoint) < .1f && std::abs(r.whitePoint) < .1f);
    assert(note(r, "exposure") && note(r, "white_balance"));
}

void underexposureLiftsButOnlyPartway() {
    auto dark = balanced(-3);
    const auto r = run(dark).report;
    assert(r.exposureEv > .5f && r.exposureEv < 3);
    assert(note(r, "exposure")->confidence > .5f);
    // 夜里同样的像素是现场本来就暗，不能提到同样的亮度。
    auto night = balanced(-3, kNight);
    const auto n = run(night).report;
    assert(n.dimness > .9f);
    assert(n.exposureEv <= .5f && n.exposureEv < r.exposureEv / 2);
    assert(run(dark, AutoAdjustScene::Night).report.exposureEv <= .5f);
}

void overexposureComesDownUnlessItIsSnow() {
    auto bright = balanced(2.2f);
    const auto r = run(bright).report;
    assert(r.exposureEv < -.1f && r.exposureEv > -2.2f);
    const auto snow = run(bright, AutoAdjustScene::Snow).report;
    assert(snow.exposureEv > r.exposureEv);
    bright.input.cameraReferenced = true;
    assert(run(bright).report.exposureEv == 0);  // 起点就是相机的亮度，不再压得更暗
    auto blown = balanced(7);
    assert(run(blown).report.exposureEv >= -2);
    auto dim = balanced(-3);
    assert(run(dim, AutoAdjustScene::HighKey).report.exposureEv == 0);
}

// 上方亮天空、下方大片深暗前景。
Scene backlit(float warmth = 1) {
    return makeScene([=](float x, float y) {
        const float ripple = .8f * std::sin(25 * x);
        return y < .35f ? gray(3 + .3f * ripple, warmth, 1, 1 / warmth) : gray(-4.2f + ripple, warmth, 1, 1 / warmth);
    }, 9.0f);
}

void backlightLiftsShadowsButSilhouettesStayDark() {
    auto scene = backlit();
    const auto r = run(scene).report;
    assert(r.shadows > .1f && r.shadows <= .5f);
    assert(note(r, "shadows"));
    const auto silhouette = run(scene, AutoAdjustScene::Silhouette).report;
    assert(silhouette.shadows == 0 && silhouette.exposureEv < r.exposureEv);
    assert(run(scene, AutoAdjustScene::Backlit).report.shadows >= r.shadows);
    auto plain = balanced(0);
    assert(note(run(plain, AutoAdjustScene::Backlit).report, "shadows")->confidence >= .5f);
    // 亮部带暖色说明是日落，暗部留作剪影。
    auto sunset = backlit(1.7f);
    const auto s = run(sunset);
    assert(s.report.ambience > .6f);
    assert(s.report.shadows < r.shadows / 2 && s.report.exposureEv < r.exposureEv);
    assert(!s.whiteBalanceChanged);
    assert(!std::strcmp(note(s.report, "white_balance")->reasonCode, "ambient_colour_kept"));
}

Scene tinted(float red, float green, float blue, float luminanceOffset) {
    return makeScene([=](float x, float) { return gray(balancedEv(x), red, green, blue); }, luminanceOffset);
}

void whiteBalanceFixesCastsButKeepsMood() {
    // 室内荧光灯的绿色偏：校正方向应让灰变中性，并且只走一部分。
    auto fluorescent = tinted(.94f, 1.08f, .94f, 7.0f);
    const auto green = run(fluorescent);
    assert(green.whiteBalanceChanged);
    assert(green.neutral.r < 1 && green.neutral.b < 1);
    assert(green.neutral.r > .94f / 1.08f && green.neutral.b > .94f / 1.08f);
    // 室内整体偏蓝：中性点落在偏蓝一侧，校正是压蓝提红。
    auto cool = tinted(.714f, 1, 1.2f, 7.0f);
    const auto blue = run(cool);
    assert(blue.whiteBalanceChanged && !std::strcmp(note(blue.report, "white_balance")->reasonCode, "cool_cast"));
    assert(blue.neutral.r < 1 && blue.neutral.b > 1 && blue.neutral.r > .714f && blue.neutral.b < 1.2f);
    // 白天室外大片偏蓝是天空和远山。
    auto sky = tinted(.7f, 1.02f, 1.3f, kDaylight);
    assert(!run(sky).whiteBalanceChanged);
    // 烛光一类的暖光不校成中性。
    auto candle = tinted(1.5f, 1, .55f, 1.0f);
    assert(!run(candle).whiteBalanceChanged);
    assert(!run(fluorescent, AutoAdjustScene::Stage).whiteBalanceChanged);
    // 同样的偏色，但中性区域太少：不校正，也不能说成“没有明显偏色”。
    auto vivid = makeScene([](float x, float y) {
        const float ev = balancedEv(x), angle = 6.2832f * std::fmod(y * 37 + x * 3, 1.f);
        return y < .1f ? gray(ev, .94f, 1.08f, .94f)
                       : gray(ev, std::exp2(1.3f * std::cos(angle) - .05f), 1.08f, std::exp2(1.3f * std::sin(angle) - .05f));
    }, 7.0f);
    const auto unsure = run(vivid);
    assert(!unsure.whiteBalanceChanged);
    assert(!std::strcmp(note(unsure.report, "white_balance")->reasonCode, "white_balance_uncertain"));
    assert(note(unsure.report, "white_balance")->confidence < .5f);
    fluorescent.input.estimateWhiteBalance = false;
    const auto disabled = run(fluorescent);
    assert(!disabled.whiteBalanceChanged && !note(disabled.report, "white_balance"));
}

void toneEndpointsFollowTheHistogram() {
    auto haze = makeScene([](float x, float) { return gray(-.8f + 2.0f * x); });
    const auto r = run(haze).report;
    assert(r.blackPoint < -.05f && note(r, "black_point"));
    auto clouds = makeScene([](float x, float y) { return y < .3f ? gray(5.2f + .4f * x) : gray(-3.5f + 5 * x); });
    const auto c = run(clouds).report;
    assert(c.highlights < 0 && c.highlights >= -.5f && note(c, "highlights"));
}

void resultsRepeatAndStayBounded() {
    for (float shift = -6; shift <= 4; shift += 1) {
        for (const float offset : {kNight, 6.0f, kDaylight}) {
            auto scene = balanced(shift, offset);
            const auto a = run(scene), b = run(scene);
            const auto &x = a.report, &y = b.report;
            assert(x.exposureEv == y.exposureEv && x.shadows == y.shadows && x.highlights == y.highlights &&
                x.blackPoint == y.blackPoint && x.whitePoint == y.whitePoint && x.vibrance == y.vibrance &&
                a.neutral.r == b.neutral.r && a.neutral.b == b.neutral.b);
            assert(std::abs(x.exposureEv) <= 2 && x.shadows >= 0 && x.shadows <= .5f && x.highlights <= 0 &&
                x.highlights >= -.5f && x.vibrance >= 0 && x.vibrance <= .2f);
            for (const auto& item : x.notes) assert(item.confidence >= 0 && item.confidence <= 1 && *item.reason);
        }
    }
}

Scene asV5(Scene scene) {
    scene.input.processingVersion = ProcessingVersion::BasicV5;
    scene.input.cameraReferenced = true;
    return scene;
}

void version5LiftsByDaylightAndLeavesNightAlone() {
    // 同样偏暗的画面：现场越亮提得越多，夜里保持相机给的亮度。
    auto noon = asV5(balanced(-2)), room = asV5(balanced(-2, 6.0f)), night = asV5(balanced(-2, kNight));
    const auto n = run(noon).report;
    const float indoor = run(room).report.exposureEv;
    assert(n.exposureEv > indoor && indoor > 0 && n.exposureEv <= 2.5f);
    assert(run(night).report.exposureEv == 0);
    // 亮部已经到顶时不再提。
    auto bright = asV5(balanced(1));
    assert(run(bright).report.exposureEv == 0);
    // 提亮后要压一点高光，白天补一点颜色。
    auto pale = asV5(makeScene([](float x, float y) {
        const float colour = .12f * std::sin(40 * y);
        return gray(balancedEv(x) - 1.2f, 1 + colour, 1, 1 - colour);
    }));
    const auto p = run(pale).report;
    assert(p.exposureEv > .3f && p.highlights < 0 && p.vibrance > 0 && p.vibrance <= .25f);
    auto old = pale;
    old.input.processingVersion = ProcessingVersion::FrontEndV4;
    assert(run(old).report.exposureEv < p.exposureEv);
}

void version5RemovesMagentaCastsInDaylightOnly() {
    const auto cast = [](float offset) { return asV5(tinted(1.1f, .95f, 1.1f, offset)); };
    auto day = cast(kDaylight), dusk = cast(kNight);
    const auto d = run(day);
    assert(d.whiteBalanceChanged && !std::strcmp(note(d.report, "white_balance")->reasonCode, "magenta_cast"));
    assert(d.neutral.r > 1 && d.neutral.b > 1 && d.neutral.r < 1.1f / .95f);  // 只校掉一部分
    assert(d.report.ambience < .1f);  // 偏洋红的亮部不算晚霞
    assert(!run(dusk).whiteBalanceChanged);
    // 树和水的绿不是色偏。
    auto leaves = asV5(tinted(.94f, 1.0f, .94f, kDaylight));
    assert(std::strcmp(note(run(leaves).report, "white_balance")->reasonCode, "magenta_cast"));
}

void displayReferredInputMovesLess() {
    const auto shade = [](float x, float) { return gray(-6.0f + 5.5f * x); };
    auto raw = makeScene(shade);
    auto raster = raw;
    raster.input.displayReferred = true;
    raster.input.sceneGamutCompression = false;
    const float rawEv = run(raw).report.exposureEv, rasterEv = run(raster).report.exposureEv;
    assert(rasterEv > 0 && rasterEv < rawEv);
}

void blackFramesAreRejected() {
    auto scene = makeScene([](float, float) { return RGB(0, 0, 0); });
    scene.input.pixels = scene.pixels.data();
    AutoAdjustEstimate out;
    assert(!estimateAutoAdjust(scene.input, out));
    scene.input.pixels = nullptr;
    assert(!estimateAutoAdjust(scene.input, out));
}

}

int main() {
    wellExposedPhotoStaysPut();
    underexposureLiftsButOnlyPartway();
    overexposureComesDownUnlessItIsSnow();
    backlightLiftsShadowsButSilhouettesStayDark();
    whiteBalanceFixesCastsButKeepsMood();
    toneEndpointsFollowTheHistogram();
    resultsRepeatAndStayBounded();
    version5LiftsByDaylightAndLeavesNightAlone();
    version5RemovesMagentaCastsInDaylightOnly();
    displayReferredInputMovesLess();
    blackFramesAreRejected();
    std::puts("auto adjust tests passed");
}
