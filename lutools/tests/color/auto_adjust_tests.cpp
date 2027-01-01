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

Scene asV5(Scene scene) {
    scene.input.processingVersion = ProcessingVersion::BasicV5;
    scene.input.cameraReferenced = true;
    return scene;
}

void resultsRepeatAndStayBounded() {
    for (const bool v5 : {false, true}) {
        for (float shift = -6; shift <= 4; shift += 1) {
            for (const float offset : {kNight, 6.0f, kDaylight}) {
                auto scene = v5 ? asV5(balanced(shift, offset)) : balanced(shift, offset);
                const auto a = run(scene), b = run(scene);
                const auto &x = a.report, &y = b.report;
                assert(x.exposureEv == y.exposureEv && x.contrast == y.contrast && x.shadows == y.shadows &&
                    x.highlights == y.highlights && x.blackPoint == y.blackPoint && x.whitePoint == y.whitePoint &&
                    x.vibrance == y.vibrance && a.neutral.r == b.neutral.r && a.neutral.b == b.neutral.b);
                assert(x.exposureEv >= (v5 ? 0 : -2) && x.exposureEv <= (v5 ? 2.5f : 2) && x.shadows >= 0 && x.shadows <= .5f &&
                    x.highlights <= 0 && x.highlights >= (v5 ? -.8f : -.5f) && x.vibrance >= 0 && x.vibrance <= (v5 ? .25f : .2f));
                assert(x.contrast >= 0 && x.contrast <= (v5 ? .25f : 0));
                for (const auto& item : x.notes) assert(item.confidence >= 0 && item.confidence <= 1 && *item.reason);
            }
        }
    }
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

struct Kelvin {
    double temperature = 0, tint = 0;
    bool changed = false;
    const char* reason = "";
};

Kelvin refine(Scene scene, double temperature, double tint, AutoAdjustScene hint = AutoAdjustScene::Auto,
    double grayTemperature = 0, double grayTint = 0) {
    auto out = run(scene, hint);
    Kelvin k{temperature, tint};
    k.changed = refineRawWhiteBalance(out, {temperature, tint, grayTemperature, grayTint}, k.temperature, k.tint);
    k.reason = note(out.report, "white_balance")->reasonCode;
    return k;
}

void version5LiftsFlatHazeAndProtectsBrightSkies() {
    // 薄雾：主体不暗，但影调只有两档多，最亮处离白很远。
    const auto haze = [](float offset) { return asV5(makeScene([](float x, float) { return gray(-1.4f + 2.2f * x); }, offset)); };
    auto day = haze(kDaylight), night = haze(kNight);
    const float lifted = run(day).report.exposureEv;
    assert(lifted > 1 && lifted <= 1.8f);
    assert(run(night).report.exposureEv == 0);
    assert(!std::strcmp(note(run(day).report, "exposure")->reasonCode, "flat_light"));
    // 白天亮部接近白就压高光，不必等提亮；夜里的灯不压。
    auto sky = asV5(balanced(.2f)), lamps = asV5(balanced(.2f, kNight));
    assert(run(sky).report.highlights < -.2f && run(lamps).report.highlights > run(sky).report.highlights);
    // 还没有多少地方接近纯白，说明里不能说成“面积较大”。
    auto cloud = asV5(makeScene([](float x, float) { return x > .985f ? gray(3.4f) : gray(-3.5f + 5 * x); }));
    assert(!std::strcmp(note(run(cloud).report, "highlights")->reasonCode, "daylight_highlights"));
    auto blown = asV5(makeScene([](float x, float y) { return y < .3f ? gray(5.2f + .4f * x) : gray(-3.5f + 5 * x); }));
    assert(!std::strcmp(note(run(blown).report, "highlights")->reasonCode, "bright_areas"));
    // 白天略加对比度；天空占满画面又很亮时压得更多，指明是雪景时不这样做。夜里和旧版本不加。
    auto pale = asV5(makeScene([](float x, float) { return x < .3f ? gray(-3.0f + 8 * x) : gray(1.8f + 2.0f * x); }));
    const auto p = run(pale).report, plain = run(sky).report;
    assert(p.exposureEv == 0 && p.contrast > plain.contrast + .05f && p.highlights < -.55f);
    assert(plain.contrast > 0 && plain.contrast < .1f && run(lamps).report.contrast == 0);
    assert(run(pale, AutoAdjustScene::Snow).report.contrast < .1f);
    pale.input.processingVersion = ProcessingVersion::FrontEndV4;
    assert(run(pale).report.contrast == 0);
}

void version5RemovesMagentaCastsInDaylightOnly() {
    const auto cast = asV5(tinted(1.1f, .95f, 1.1f, kDaylight));
    const auto day = refine(cast, 5200, 20);
    assert(day.changed && !std::strcmp(day.reason, "magenta_cast"));
    assert(day.tint < 3 && day.tint > -3 && std::abs(day.temperature - 5200) < 30);
    // 相机给的色调本来就正常时，画面偏洋红是景物的颜色。
    assert(!refine(cast, 5200, 4).changed);
    // 树和水的绿不是色偏；灯光下和旧版本都不动。
    assert(!refine(asV5(tinted(.94f, 1.0f, .94f, kDaylight)), 5200, 20).changed);
    assert(!refine(asV5(tinted(1.1f, .95f, 1.1f, kNight)), 3200, 20).changed);
    assert(!refine(tinted(1.1f, .95f, 1.1f, kDaylight), 5200, 20).changed);
    // 一片洋红的花：亮处远比灰处偏洋红，不算色偏。
    const auto flowers = asV5(makeScene([](float x, float y) {
        return x > .7f ? gray(2.0f, 1.5f, .8f, 1.5f) : gray(-3.0f + 4 * y, 1.02f, 1, 1.02f);
    }));
    assert(!refine(flowers, 5200, 20).changed);
}

void version5KeepsDaylightWarmAndSkylightCool() {
    const auto plain = asV5(tinted(1, 1, 1, kDaylight));
    const auto cool = refine(plain, 4900, 5), warm = refine(plain, 6000, 5);
    assert(cool.changed && cool.temperature > 4950 && cool.temperature < 5200 && cool.tint == 5);
    assert(!warm.changed);  // 可能真是阴影
    const auto sun = refine(asV5(tinted(1, 1, 1, kDaylight + 2)), 6900, 5);  // 这么亮只能是直射日光
    assert(sun.temperature < 6000 && sun.temperature > 5400);
    assert(!refine(plain, 3200, 5).changed);  // 灯光
    // 天光很弱、亮处带霞光时，不把蓝调校成中性。
    const auto dusk = refine(asV5(tinted(1.15f, .95f, 1.15f, kNight)), 7400, 22);
    assert(dusk.changed && !std::strcmp(dusk.reason, "skylight_kept"));
    assert(dusk.temperature < 6000 && dusk.tint < 12 && dusk.tint > 6);
    assert(!refine(asV5(tinted(1.15f, .95f, 1.15f, kNight)), 7400, 22, AutoAdjustScene::Stage).changed);
    // 竹林阴影：天空偏洋红，画面大半是叶子，不是黄昏。
    const auto shade = asV5(makeScene([](float x, float) {
        return x > .6f ? gray(2.5f, 1.15f, .95f, 1.15f) : gray(-5.0f + 5 * x, .8f, 1.1f, .8f);
    }, 8.0f));
    assert(!refine(shade, 8000, 21).changed);
    // 很亮的日落、背阴的雪地都不是正午日光，指明后不往冷处拉。
    const auto bright = asV5(tinted(1, 1, 1, kDaylight + 2));
    assert(!refine(bright, 6800, 5, AutoAdjustScene::Sunset).changed);
    assert(!refine(bright, 6800, 5, AutoAdjustScene::Snow).changed);
}

void version5CorrectsLampsByTheirGrayAreas() {
    const auto room = asV5(tinted(1, 1, 1, 6.0f));  // 中位亮度约在 3
    const auto hint = AutoAdjustScene::Auto;
    // 荧光灯发绿：灰处的色调比相机给的高很多，校掉大部分。
    const auto green = refine(room, 4600, 14, hint, 4600, 44);
    assert(green.changed && green.tint > 30 && green.tint < 44 && !std::strcmp(green.reason, "lamp_cast"));
    // 相机没当成灯光的暖光收一半多；已经当成灯光的保留暖意。
    const auto warm = refine(room, 4700, 10, hint, 4200, 10);
    assert(warm.temperature < 4600 && warm.temperature > 4300);
    assert(!refine(room, 4000, 10, hint, 3400, 10).changed);
    assert(!refine(room, 4600, 14, AutoAdjustScene::Stage, 4600, 44).changed);
    // 白天的草木也会让灰处估计偏绿，不适用这一条。
    assert(refine(asV5(tinted(1, 1, 1, kDaylight)), 5200, 5, hint, 5200, 40).tint < 6);
    // 夜里的橙色路灯：相机给的色温偏高时往灯光靠。
    const auto street = asV5(makeScene([](float x, float) {
        return x > .85f ? gray(2.0f, 1.8f, 1, .5f) : gray(-6.0f + 3 * x, 1.05f, 1, .95f);
    }, kNight));
    const auto lamps = refine(street, 4200, 8);
    assert(lamps.changed && lamps.temperature < 3800 && lamps.temperature > 3400);
    assert(!refine(street, 5500, 8, AutoAdjustScene::Sunset).changed);  // 指明是晚霞，暖色不是路灯
    // 灰处色温刚越过相机给的值时，色调不能突然跳一截。
    const auto level = refine(room, 4700, 14, hint, 4700, 2), above = refine(room, 4700, 14, hint, 4699, 2);
    assert(std::abs(level.tint - above.tint) < .5);
    assert(refine(room, 4700, 14, hint, 4300, 2).tint < 10);
}

void version5LiftsShadeButNotFoliage() {
    // 阴影占满画面、小块白墙已经到顶：仍要提一点。
    auto shade = asV5(makeScene([](float x, float) { return x > .95f ? gray(4.1f) : gray(-3.5f + 2.5f * x); }));
    const float lifted = run(shade).report.exposureEv;
    assert(lifted > .3f && lifted <= .7f);
    // 满画面草木影调也窄，但不是雾。
    const auto narrow = [](float green) {
        return asV5(makeScene([=](float x, float) { return gray(-1.0f + 2.6f * x, 1 / green, 1, 1 / green); }));
    };
    auto haze = narrow(1.0f), leaves = narrow(1.3f);
    assert(run(leaves).report.exposureEv + .3f < run(haze).report.exposureEv);
}

void version5SceneHintsStillLiftUnderexposure() {
    // 雪地和大片白色严重欠曝：最亮处离白还远，照常提；已经接近白时一点也不提。
    auto dark = asV5(balanced(-3, kDaylight + 3)), fine = asV5(balanced(.1f));
    const float free = run(dark).report.exposureEv;
    assert(run(fine).report.exposureEv > .1f);
    for (auto hint : {AutoAdjustScene::Snow, AutoAdjustScene::HighKey}) {
        assert(run(dark, hint).report.exposureEv > .8f * free);
        assert(run(fine, hint).report.exposureEv == 0);
    }
    auto old = balanced(-3);
    assert(run(old, AutoAdjustScene::Snow).report.exposureEv == 0);
    // 现场量出来是白天，却被说成夜景：以量到的为准，白平衡也照常。
    const auto day = run(dark).report, mistaken = run(dark, AutoAdjustScene::Night).report;
    assert(mistaken.exposureEv == day.exposureEv && mistaken.dimness == day.dimness);
    auto green = asV5(tinted(.94f, 1.08f, .94f, kDaylight));
    const auto corrected = run(green), hinted = run(green, AutoAdjustScene::Night);
    assert(corrected.whiteBalanceChanged && hinted.whiteBalanceChanged && hinted.neutral.r == corrected.neutral.r);
    // 真夜景没有一处亮的，小幅提亮；有灯光到顶的不动。不指明时仍保持相机给的亮度。
    auto night = asV5(balanced(-3, kNight));
    auto lamps = asV5(makeScene([](float x, float) { return x > .95f ? gray(3.3f) : gray(-6.0f + 3 * x); }, kNight));
    const auto lifted = run(night, AutoAdjustScene::Night).report;
    assert(lifted.exposureEv > .2f && lifted.exposureEv <= .5f);
    assert(!std::strcmp(note(lifted, "exposure")->reasonCode, "dim_scene_lift"));
    assert(run(night).report.exposureEv == 0 && run(lamps, AutoAdjustScene::Night).report.exposureEv == 0);
}

void version5SilhouettesAndHighKeyKeepTheirLight() {
    const auto bright = asV5(tinted(1, 1, 1, kDaylight + 2));
    assert(refine(bright, 6800, 5).changed);
    assert(!refine(bright, 6800, 5, AutoAdjustScene::HighKey).changed);     // 大片白色可能在背阴处
    assert(!refine(bright, 6800, 5, AutoAdjustScene::Silhouette).changed);  // 背景多半是晚霞
    const auto street = asV5(makeScene([](float x, float) {
        return x > .85f ? gray(2.0f, 1.8f, 1, .5f) : gray(-6.0f + 3 * x, 1.05f, 1, .95f);
    }, kNight));
    assert(refine(street, 5500, 8).changed);
    assert(!refine(street, 5500, 8, AutoAdjustScene::Silhouette).changed);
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

void sceneHintsUpdateFlatBeforeExposure() {
    // 白天室外薄雾平光：不给提示时按平光大幅提亮。
    auto dayHaze = asV5(makeScene([](float x, float) { return gray(-1.4f + 2.2f * x); }, kDaylight));
    const auto autoDay = run(dayHaze).report;
    assert(autoDay.exposureEv > 1.0f && autoDay.exposureEv <= 1.8f);
    assert(!std::strcmp(note(autoDay, "exposure")->reasonCode, "flat_light"));
    // 给了舞台提示时 dim 变为 1，平光程度应同步归零，不再按平光提亮。
    const auto stage = run(dayHaze, AutoAdjustScene::Stage).report;
    assert(stage.dimness == 1.0f);
    assert(stage.exposureEv == 0.0f);
    // 亮度落在昼夜过渡区（sceneLight 约 7）的平光画面：夜景提示会提高 dim，平光提亮随之收敛。
    auto duskHaze = asV5(makeScene([](float x, float) { return gray(-1.4f + 2.2f * x); }, 9.75f));
    const auto duskAuto = run(duskHaze).report;
    const auto duskNight = run(duskHaze, AutoAdjustScene::Night).report;
    assert(duskAuto.exposureEv > 0.5f);
    assert(duskNight.dimness > duskAuto.dimness);
    assert(duskNight.exposureEv < duskAuto.exposureEv);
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
    version5LiftsFlatHazeAndProtectsBrightSkies();
    version5RemovesMagentaCastsInDaylightOnly();
    version5KeepsDaylightWarmAndSkylightCool();
    version5CorrectsLampsByTheirGrayAreas();
    version5SceneHintsStillLiftUnderexposure();
    version5SilhouettesAndHighKeyKeepTheirLight();
    version5LiftsShadeButNotFoliage();
    sceneHintsUpdateFlatBeforeExposure();
    displayReferredInputMovesLess();
    blackFramesAreRejected();
    std::puts("auto adjust tests passed");
}
