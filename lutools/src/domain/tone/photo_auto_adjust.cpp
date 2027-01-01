#include "domain/tone/photo_auto_adjust.h"

#include "domain/color/photo_color.h"
#include "domain/color/photo_rendering.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_display_v5_exposure.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <vector>

namespace sony2fuji {
namespace {

constexpr int kGridEdge = 256;
constexpr int kCellSamples = 3;
constexpr float kGray = .1845f;

float luminance(const RGB& p) {
    return p.g + .2126f * (p.r - p.g) + .0722f * (p.b - p.g);
}

float smooth01(float v) {
    v = std::clamp(v, 0.f, 1.f);
    return v * v * (3 - 2 * v);
}

// v 从 low 走到 high 时由 0 平滑升到 1；low > high 时方向相反。
float ramp(float v, float low, float high) {
    return smooth01((v - low) / (high - low));
}

float quantile(std::vector<float> values, double q) {
    if (values.empty()) return 0;
    const auto k = std::min(values.size() - 1, static_cast<size_t>(q * double(values.size() - 1)));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k), values.end());
    return values[k];
}

struct Grid {
    std::vector<RGB> pixels;
    int width = 0;
    int height = 0;
};

// 每格取 3×3 个点的平均：保留构图比例，同时压住高感光度噪点对暗部统计的影响。
Grid sampleGrid(const AutoAdjustInput& input) {
    Grid grid;
    const double scale = std::min(1.0, double(kGridEdge) / std::max(input.width, input.height));
    grid.width = std::max(1, int(std::lround(input.width * scale)));
    grid.height = std::max(1, int(std::lround(input.height * scale)));
    grid.pixels.resize(size_t(grid.width) * grid.height);
    const auto matrix = ColorConverter::getConversionMatrix(input.space, ColorSpace::sRGB);
    const int64_t rows = int64_t(grid.height) * kCellSamples, columns = int64_t(grid.width) * kCellSamples;
    for (int y = 0; y < grid.height; ++y) {
        for (int x = 0; x < grid.width; ++x) {
            double r = 0, g = 0, b = 0;
            int count = 0;
            for (int j = 0; j < kCellSamples; ++j) {
                const auto sy = ((int64_t(y) * kCellSamples + j) * 2 + 1) * input.height / (2 * rows);
                for (int i = 0; i < kCellSamples; ++i) {
                    const auto sx = ((int64_t(x) * kCellSamples + i) * 2 + 1) * input.width / (2 * columns);
                    const RGB& p = input.pixels[size_t(sy) * input.width + size_t(sx)];
                    if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) continue;
                    r += p.r;
                    g += p.g;
                    b += p.b;
                    ++count;
                }
            }
            if (count == 0) continue;
            grid.pixels[size_t(y) * grid.width + x] =
                ColorConverter::applyMatrix(RGB(float(r / count), float(g / count), float(b / count)), matrix);
        }
    }
    return grid;
}

RGB encode(const RGB& linear, const AutoAdjustInput& input) {
    if (input.displayReferred) {
        return RGB(GammaConverter::applySRGBGamma(std::clamp(linear.r, 0.f, 1.f)),
            GammaConverter::applySRGBGamma(std::clamp(linear.g, 0.f, 1.f)),
            GammaConverter::applySRGBGamma(std::clamp(linear.b, 0.f, 1.f)));
    }
    return neutralDisplayRgb(linear, input.sceneGamutCompression);
}

struct Meter {
    float median = 0, p05 = 0, p95 = 0, p995 = 0;
    float weightedMedian = 0;
    float brightWarm = 0, brightTint = 0;  // 亮部的 log2(R/B) 与 log2(√(RB)/G)
    float darkTint = 0, greenShare = 0;    // 暗部的 log2(√(RB)/G)；明显偏绿（多半是草木）的面积
    float bright = 0, dark = 0, nearWhite = 0, deep = 0;
    float span = 0;  // P2 到 P98 的影调跨度，单位 EV
};

Meter measure(const Grid& grid, const AutoAdjustInput& input) {
    Meter m;
    const size_t count = grid.pixels.size();
    std::vector<float> light(count);
    for (size_t i = 0; i < count; ++i) light[i] = std::max(0.f, luminance(grid.pixels[i]));
    m.median = quantile(light, .5);
    m.p05 = quantile(light, .05);
    m.p95 = quantile(light, .95);
    m.p995 = quantile(light, .995);
    m.span = std::log2(std::max(quantile(light, .98), 1e-6f) / std::max(quantile(light, .02), 1e-6f));
    std::vector<uint32_t> order(count);
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        return light[a] < light[b] || (light[a] == light[b] && a < b);
    });
    const auto weight = [&](uint32_t i) {
        const float x = (float(i % grid.width) + .5f) / grid.width - .5f;
        const float y = (float(i / grid.width) + .5f) / grid.height - .5f;
        return .35 + std::exp(-(x * x + y * y) / (2 * .22 * .22));
    };
    double total = 0, passed = 0;
    for (uint32_t i : order) total += weight(i);
    for (uint32_t i : order) {
        passed += weight(i);
        if (passed >= total / 2) {
            m.weightedMedian = light[i];
            break;
        }
    }
    double warm = 0, tint = 0;
    size_t brightCount = 0;
    const float brightFloor = quantile(light, .8), darkFloor = m.p05, darkCeiling = quantile(light, .4);
    double darkTint = 0;
    size_t darkCount = 0;
    for (size_t i = 0; i < count; ++i) {
        const RGB e = encode(grid.pixels[i], input);
        const float y = luminance(e);
        m.bright += y >= .75f;
        m.dark += y < .22f;
        m.nearWhite += y >= .95f;
        m.deep += y < .05f;
        const RGB& p = grid.pixels[i];
        const float low = std::min({p.r, p.g, p.b});
        // 已到白的像素没有颜色信息；用显示编码判断，两类输入共用一个标准。
        if (light[i] >= brightFloor && low > 0 && std::max({e.r, e.g, e.b}) < .97f) {
            warm += std::log2(p.r / p.b);
            tint += std::log2(std::sqrt(p.r * p.b) / p.g);
            ++brightCount;
        }
        if (low > 0) {
            const float pixelTint = float(std::log2(std::sqrt(double(p.r) * p.b) / p.g));  // 极暗处单精度相乘会变成 0
            m.greenShare += pixelTint < -.15f;
            if (light[i] > darkFloor && light[i] < darkCeiling) {
                darkTint += pixelTint;
                ++darkCount;
            }
        }
    }
    m.bright /= count;
    m.dark /= count;
    m.nearWhite /= count;
    m.deep /= count;
    m.greenShare /= count;
    if (darkCount * 50 >= count) m.darkTint = float(darkTint / darkCount);
    if (brightCount * 50 >= count) {
        m.brightWarm = float(warm / brightCount);
        m.brightTint = float(tint / brightCount);
    }
    return m;
}

struct Context {
    float key = 0;        // 中央加权中位亮度，相对中灰的 EV
    float top = 0;        // P99.5 亮度，相对中灰的 EV；场景参考输入约 +4.4 才到白
    float dim = 0;        // 0 室外，1 夜晚或舞台
    float ambience = 0;   // 0 中性光，1 亮部带明显暖色或霞光
    float outdoor = 0;    // 0 室内或暗处，1 白天室外
    float daylight = 0;   // 0 室内或傍晚，1 大晴天；现场越亮，照片也该越亮
    float flat = 0;       // 1 薄雾或阴天的平光：白天室外，影调挤在很窄的一段里
    float certainty = 1;  // 场景亮度是否可靠
};

float relativeEv(float linear) {
    return std::log2(std::max(linear, 1e-6f) / kGray);
}

// 第 5 版 RAW 用按认可照片校准过的规则；其余版本和栅格图的结果保持不变。
bool usesV5SceneRules(const AutoAdjustInput& input) {
    return !input.displayReferred && usesBasicV5Controls(input.processingVersion);
}

Context makeContext(const Meter& m, const AutoAdjustInput& input) {
    Context c;
    c.key = relativeEv(m.weightedMedian);
    c.top = relativeEv(m.p995);
    const bool known = input.sceneLuminanceOffsetEv.has_value();
    const float sceneLight = known ? std::log2(std::max(m.median, 1e-6f)) + *input.sceneLuminanceOffsetEv : 6.f;
    c.dim = known ? ramp(sceneLight, 4.5f, -1.f) : 0.f;
    // 亮处只偏洋红、不偏暖，在白天多半是相机的色偏或花，只有天光很弱时才算霞光。
    const float tintWeight = usesV5SceneRules(input) ? ramp(sceneLight, 7.f, 4.f) : 1.f;
    c.ambience = std::max(ramp(m.brightWarm, .4f, 1.1f), ramp(m.brightTint, .15f, .3f) * tintWeight) * ramp(sceneLight, 11.f, 8.5f);
    c.daylight = known ? ramp(sceneLight, 4.f, 11.f) : .5f;
    c.outdoor = ramp(sceneLight, 6.f, 8.f);
    c.certainty = !known ? .7f : input.sceneLuminanceExact ? 1.f : .85f;
    switch (input.scene) {
        case AutoAdjustScene::Night: {
            // 严重欠曝的白天照片常被认成夜景；现场量出来是白天的亮度时，以量到的为准。
            const float night = known && usesV5SceneRules(input) ? ramp(sceneLight, 8.f, 6.f) : 1.f;
            c.dim = std::max(c.dim, night);
            c.certainty = std::max(c.certainty, night);
            break;
        }
        case AutoAdjustScene::Stage: c.dim = 1; c.certainty = 1; break;
        case AutoAdjustScene::Sunset: c.ambience = 1; break;
        case AutoAdjustScene::Silhouette: c.ambience = std::max(c.ambience, .8f); break;
        case AutoAdjustScene::Backlit: c.ambience = 0; break;
        default: break;
    }
    // 草木多的画面影调也窄，但不是雾，不必提亮；放在场景提示生效后计算，避免沿用旧的 dim。
    c.flat = c.outdoor * (1 - c.dim) * ramp(m.span, 4.f, 3.2f) * ramp(m.greenShare, .4f, .15f);
    return c;
}

struct Exposure {
    float ev = 0;
    float confidence = 0;
    const char* code = "exposure_ok";
    const char* reason = "整体亮度合适，保持不变";
};

// 主体该到的亮度随现场亮度走，亮部余量是上限；夜里相机给出的亮度就是现场的样子，不提。
// 阴影占满画面、只有小块受光时，亮处已经到顶也要提一点，让出的亮部由高光找回。
float subjectLiftV5(const Context& c) {
    const float target = -.6f + 1.5f * c.daylight;
    const float room = std::max(3.8f - c.top, .6f * c.outdoor * ramp(c.key, -1.1f, -1.9f));
    const float lift = std::min(.6f * std::max(0.f, target - c.key), std::max(0.f, room));
    return std::min(lift, 2.5f) * (1 - c.dim);
}

// 平光画面没有真正的亮部，主体不暗也显得灰，改看最亮处离白还有多远。
float flatLiftV5(const Context& c) {
    return std::min(.7f * std::max(0.f, 3.2f - c.top), 1.8f) * c.flat;
}

// 只处理明显偏暗或偏亮的画面，并且只走一部分：剩下的差距多半是拍摄意图。
Exposure solveExposure(const Context& c, const AutoAdjustInput& input) {
    Exposure out;
    const auto scene = input.scene;
    const float brightLimit = input.displayReferred ? 2.1f : 3.3f;
    const float keyGap = -.5f - 1.6f * c.dim - c.key;
    const float topGap = (input.displayReferred ? .9f : 1.6f) - c.top;
    const float fromKey = .55f * std::max(0.f, keyGap - .3f);
    const float fromTop = .6f * std::max(0.f, topGap) * (1 - .45f * c.dim);
    float up = std::min(std::max(fromKey, fromTop), 1.6f + (.45f - 1.6f) * c.dim);
    up = std::min(up, std::max(.35f, brightLimit - c.top)) * (1 - .5f * c.ambience);
    bool flatLight = false;
    if (usesV5SceneRules(input)) {
        const float subject = subjectLiftV5(c), flat = flatLiftV5(c);
        flatLight = flat > subject;
        const float dimLift = scene == AutoAdjustScene::Night ? std::min(up, .45f) * ramp(c.top, 3.f, 1.5f) * c.dim : 0.f;
        up = std::max(std::max(subject, flat) * (1 - .5f * c.ambience), dimLift);
    }
    if (scene == AutoAdjustScene::Snow || scene == AutoAdjustScene::HighKey) {
        // 白的东西本来就亮，不能照主体去提；但最亮处离白还远时是曝光不足，提到接近白为止。
        up = usesV5SceneRules(input) ? std::min(up, std::max(0.f, 3.4f - c.top)) : 0.f;
    }
    if (scene == AutoAdjustScene::Silhouette) up = std::min(up, .15f);
    if (scene == AutoAdjustScene::LowKey) up = std::min(up, .3f);

    const float whiteTop = input.displayReferred ? 1.6f : 2.7f;
    float down = .6f * std::max(0.f, c.key - .6f) * ramp(c.top, whiteTop - .5f, whiteTop + .5f);
    down = std::min({down, std::max(0.f, c.top - whiteTop), 2.f});
    if (scene == AutoAdjustScene::Snow || scene == AutoAdjustScene::HighKey) down *= .4f;
    if (input.cameraReferenced) down = 0;

    // 栅格图已经过相机或他人调色，动得更少。
    const float trust = (input.displayReferred ? .6f : 1.f) * std::min(1.f, c.certainty + .1f);
    if (up > 0 && up >= down) {
        out.ev = up * trust;
        const bool agree = fromKey > 0 && fromTop > 0;
        out.confidence = c.certainty * (agree ? .95f : .75f) * (1 - .3f * c.dim) * (1 - .4f * c.ambience);
        if (c.dim > .5f) {
            out.code = "dim_scene_lift";
            out.reason = "暗光场景，只小幅提亮，保留夜晚气氛";
        } else if (flatLight) {
            out.code = "flat_light";
            out.reason = "薄雾或阴天的平光，最亮处离白还远，提亮去掉灰闷";
        } else if (fromTop > fromKey) {
            out.code = "no_bright_tones";
            out.reason = "画面里没有真正的亮部，判断为曝光不足";
        } else {
            out.code = "subject_dark";
            out.reason = "画面主体偏暗，适度提亮";
        }
    } else if (down > 0) {
        out.ev = -down * trust;
        out.confidence = c.certainty * std::clamp(.5f + .25f * (c.key - .6f), .5f, .95f);
        out.code = "overexposed";
        out.reason = "主体和高光都偏亮，压暗以找回亮部层次";
    }
    if (std::abs(out.ev) < .1f) {
        out = {};
        out.confidence = .8f * c.certainty;
        if (c.ambience > .6f || c.dim > .6f) {
            out.code = "mood_kept";
            out.reason = "暗光或霞光氛围，亮度保持原样";
        }
    }
    return out;
}

struct Illuminant {
    RGB color{1, 1, 1};
    float grayShare = 0;
};

constexpr float kGrayRadii[] = {.5f, .3f, .2f};
constexpr float kMiredPerLog2 = 153.85f;  // 6500 K 附近 log2(B/R) 每单位约合的 mired

// 先用四次幂均值粗估光源，再逐步收紧到接近灰色的像素；强偏色时第一轮也能找到灰点。
bool estimateIlluminant(const std::vector<RGB>& grid, bool displayReferred, Illuminant& out) {
    std::vector<float> light, peak;
    light.reserve(grid.size());
    peak.reserve(grid.size());
    for (const auto& p : grid) {
        if (std::min({p.r, p.g, p.b}) > 0) {
            light.push_back(luminance(p));
            peak.push_back(std::max({p.r, p.g, p.b}));
        }
    }
    if (light.size() < 64) return false;
    const float lower = std::max(quantile(light, .05), quantile(light, .5) / 32);
    const float upper = quantile(peak, .99);
    std::vector<RGB> candidates;
    candidates.reserve(light.size());
    for (const auto& p : grid) {
        const float top = std::max({p.r, p.g, p.b});
        if (std::min({p.r, p.g, p.b}) > 0 && luminance(p) > lower && top < upper && (!displayReferred || top < .98f)) {
            candidates.push_back(p);
        }
    }
    if (candidates.size() < 64) return false;
    std::array<double, 3> power{};
    for (const auto& p : candidates) {
        power[0] += std::pow(double(p.r), 4);
        power[1] += std::pow(double(p.g), 4);
        power[2] += std::pow(double(p.b), 4);
    }
    const double green = std::pow(power[1] / candidates.size(), .25);
    if (!(green > 0)) return false;
    std::array<double, 3> estimate{std::pow(power[0] / candidates.size(), .25) / green, 1.0,
        std::pow(power[2] / candidates.size(), .25) / green};
    const size_t minimum = std::max<size_t>(32, candidates.size() / 200);
    for (float radius : kGrayRadii) {
        std::array<double, 3> sum{};
        size_t count = 0;
        for (const auto& p : candidates) {
            const double lr = std::log2(p.r / estimate[0] / p.g), lb = std::log2(p.b / estimate[2] / p.g);
            if (lr * lr + lb * lb >= double(radius) * radius) continue;
            sum[0] += p.r;
            sum[1] += p.g;
            sum[2] += p.b;
            ++count;
        }
        if (count < minimum || !(sum[1] > 0)) break;
        estimate = {sum[0] / sum[1], 1.0, sum[2] / sum[1]};
        out.grayShare = float(double(count) / candidates.size());
    }
    out.color = RGB(float(estimate[0]), 1.f, float(estimate[2]));
    return std::isfinite(out.color.r) && std::isfinite(out.color.b) && out.color.r > 0 && out.color.b > 0;
}

// 相机自动白平衡通常比画面统计可靠，只纠正明显偏色；暖光与霞光是气氛，不校成中性。
bool solveWhiteBalance(const Grid& grid, const Context& c, const AutoAdjustInput& input, RGB& gain, AutoAdjustNote& note) {
    note = {"white_balance", .8f, "white_balance_ok", "没有明显偏色，沿用拍摄时白平衡"};
    const AutoAdjustNote uncertain{"white_balance", .3f, "white_balance_uncertain", "拿不准有没有偏色，沿用拍摄时白平衡"};
    Illuminant light;
    if (!estimateIlluminant(grid.pixels, input.displayReferred, light)) {
        note = uncertain;
        return false;
    }
    const float shift = kMiredPerLog2 * std::log2(light.color.b / light.color.r);
    const float tint = std::log2(light.color.g / std::sqrt(light.color.r * light.color.b));
    float confidence = std::clamp((light.grayShare - .08f) / .22f, 0.f, 1.f);
    const auto shrink = [](float value, float dead) {
        return std::copysign(std::max(0.f, std::abs(value) - dead), value);
    };
    float mired = shrink(shift, 55.f);
    float green = shrink(tint, .06f);
    // 白天室外大片偏蓝多半是天空、远山和水面，不是相机判错了白平衡。
    confidence *= 1 - ramp(shift, 60.f, 150.f) * c.outdoor;
    const bool colouredLight = input.scene == AutoAdjustScene::Stage || input.scene == AutoAdjustScene::Sunset ||
        (input.scene == AutoAdjustScene::Night && c.dim > .5f);
    if (mired < 0) {
        mired *= .3f * (1 - c.ambience) * (1 - c.dim);
    } else {
        // 蓝天和背阴处的偏蓝落在日光轨迹上，色调几乎不变；只有带色调偏移，或整片中性区域大幅偏蓝，才当作色偏。
        mired *= std::max(ramp(std::abs(tint), .05f, .1f), ramp(shift, 150.f, 220.f) * ramp(light.grayShare, .3f, .5f));
    }
    confidence *= ramp(c.ambience, .4f, .1f) * (1 - .7f * c.dim) * (colouredLight ? 0.f : 1.f);
    if (std::abs(shift) > 55.f || std::abs(tint) > .06f) {
        note = c.ambience > .25f || colouredLight
            ? AutoAdjustNote{"white_balance", .8f, "ambient_colour_kept", "光线本身带颜色，保留现场氛围，不校正"} : uncertain;
    }
    mired = std::clamp(mired, -80.f, 80.f) * confidence;
    green = std::clamp(green, -.08f, .08f) * confidence;
    if (std::abs(mired) < 6.f && std::abs(green) < .01f) return false;
    const float half = mired / kMiredPerLog2 / 2;
    gain = RGB(std::exp2(green + half), 1.f, std::exp2(green - half));
    note = {"white_balance", confidence, mired > 0 ? "cool_cast" : mired < 0 ? "warm_cast" : "green_cast",
        mired > 0 ? "中性区域明显偏冷，部分校正" : mired < 0 ? "中性区域明显偏暖，只校正一小部分" : "中性区域偏绿或偏洋红，部分校正"};
    return true;
}

// 相机的偏色在灰处、亮处、暗处都看得到；只有一处偏洋红多半是花或反光，大片草木会骗过灰处估计，都不算。
RawWhiteBalanceClues rawWhiteBalanceClues(const Grid& grid, const Meter& m, const Context& c, const AutoAdjustInput& input) {
    RawWhiteBalanceClues clues;
    if (!usesV5SceneRules(input) || !input.sceneLuminanceOffsetEv) return clues;
    const float sceneLight = std::log2(std::max(m.median, 1e-6f)) + *input.sceneLuminanceOffsetEv;
    const bool stage = input.scene == AutoAdjustScene::Stage;
    Illuminant light;
    float gray = 0;
    if (estimateIlluminant(grid.pixels, false, light)) {
        gray = std::log2(std::sqrt(light.color.r * light.color.b) / light.color.g);
        clues.gray = light.color;
        if (!stage && input.scene != AutoAdjustScene::Sunset) clues.indoor = ramp(sceneLight, 6.f, 5.f) * ramp(light.grayShare, .05f, .15f);
    }
    std::array<float, 3> seen{ramp(gray, .02f, .08f), ramp(m.brightTint, .02f, .08f), ramp(m.darkTint, .02f, .08f)};
    std::sort(seen.begin(), seen.end());
    const float leafless = ramp(m.greenShare, .45f, .3f);
    const float outdoor = ramp(sceneLight, 4.f, 6.f) * (1 - c.dim) * leafless * ramp(c.ambience, .8f, .3f);
    clues.magentaCast = outdoor * seen[1] * ramp(m.brightTint - gray, .25f, .12f);
    clues.daylight = outdoor * ramp(sceneLight, 5.f, 7.f);
    // 亮处带霞光或指明是日落时要留住暖色；雪地和大片白色也有这么亮，但可能在背阴处；剪影的背景多半是晚霞。
    const bool silhouette = input.scene == AutoAdjustScene::Silhouette;
    const bool whiteOnPurpose = input.scene == AutoAdjustScene::Snow || input.scene == AutoAdjustScene::HighKey;
    if (!whiteOnPurpose && !silhouette) clues.sunlight = ramp(sceneLight, 10.f, 11.3f) * (1 - c.dim) * (1 - c.ambience);
    clues.flat = ramp(m.span, 4.6f, 3.4f);
    if (!stage) {
        clues.skylight = ramp(sceneLight, 10.5f, 9.f) * ramp(m.brightTint, .05f, .12f) * ramp(m.darkTint, 0.f, .05f) * leafless;
        if (input.scene != AutoAdjustScene::Sunset && !silhouette) clues.streetLamp = c.dim * ramp(m.brightWarm, .6f, 1.2f);
    }
    return clues;
}

// fn 随参数单调下降；返回使 fn(a) <= 0 的最小 a（0..high）。
template <typename Fn>
float smallestSatisfying(Fn&& fn, float high) {
    if (fn(0.f) <= 0) return 0;
    if (fn(high) > 0) return high;
    float low = 0;
    for (int i = 0; i < 10; ++i) {
        const float mid = (low + high) / 2;
        if (fn(mid) <= 0) high = mid;
        else low = mid;
    }
    return high;
}

float roundTone(float value, float minimum) {
    if (!std::isfinite(value) || std::abs(value) < minimum) return 0;
    return std::round(value * 100) / 100;
}

float shadowLift(const Meter& m, const Context& c, float ev, const AutoAdjustInput& input) {
    const auto scene = input.scene;
    if (scene == AutoAdjustScene::Silhouette || scene == AutoAdjustScene::LowKey) return 0;
    const float limit = input.displayReferred ? .3f : .35f;
    const float top = c.top + ev + (input.displayReferred ? 1.2f : 0.f);
    // 主体本来就亮时，暗部是背景或深色衣物，不必提；没有真正发黑的地方也只提一半。
    const float score = ramp(m.dark, .2f, .5f) * (.5f + .5f * ramp(m.deep, .02f, .12f)) * ramp(c.key, 0.f, -.9f) *
        ramp(top, 1.8f, 3.2f) * (1 - .8f * c.dim) * (1 - c.ambience);
    if (scene == AutoAdjustScene::Backlit) return std::max(score, .7f) * (limit + .1f);
    return score * limit;
}

// 在测光网格上复用渲染的 BasicV3 区域场与权重，不另写一份高光阴影公式。
void solveTone(const Grid& grid, const Meter& m, const Context& c, const RGB& gain, const AutoAdjustInput& input,
    AutoAdjustReport& r) {
    const size_t count = grid.pixels.size();
    const float scale = std::exp2(r.exposureEv);
    const bool useDisplayV5 = input.displayReferred && usesBasicV5Controls(input.processingVersion);
    DisplayV5ExposureWbParams dv5Params{};
    if (useDisplayV5) {
        double tempK = kDisplayV5RelativeWbZeroKelvin, tint = 0.0;
        if (gain.r != 1.f || gain.g != 1.f || gain.b != 1.f) {
            const RGB rawNeutral(1.f / gain.r, 1.f, 1.f / gain.b);
            const float nScale = 0.25f / std::max({rawNeutral.r, rawNeutral.g, rawNeutral.b, 1e-6f});
            solveDisplayV5RelativeWb(RGB(rawNeutral.r * nScale, rawNeutral.g * nScale, rawNeutral.b * nScale), tempK, tint);
        }
        dv5Params = makeDisplayV5ExposureWbParams(true, input.processingVersion, true,
            static_cast<float>(tempK), static_cast<float>(tint), r.exposureEv, 1.0f, RGB(1.f, 1.f, 1.f));
    }
    std::vector<RGB> linear(count);
    std::vector<uint8_t> recoverable(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& p = grid.pixels[i];
        recoverable[i] = !input.displayReferred || std::max({p.r, p.g, p.b}) < .98f;
        linear[i] = useDisplayV5
            ? applyDisplayV5ExposureWb(p, dv5Params)
            : RGB(p.r * gain.r * scale, p.g * gain.g * scale, p.b * gain.b * scale);
    }
    const auto field = buildBasicToneV3Field(linear.data(), grid.width, grid.height,
        0, 0, basicToneFieldVarianceEps(input.processingVersion),
        basicToneV5UnrollsDisplayShoulder(input.processingVersion, !input.displayReferred));
    std::vector<RGB> encoded(count);
    const auto render = [&](float highlights, float shadows) {
        const auto tone = BasicToneV3Prepared::make(grid.width, grid.height, BasicToneV3{highlights, shadows},
            &field, {}, input.processingVersion, !input.displayReferred);
        for (int y = 0; y < grid.height; ++y) {
            const auto row = tone.active ? tone.prepareRow(y) : BasicToneV3Prepared::RowState{};
            for (int x = 0; x < grid.width; ++x) {
                const size_t i = size_t(y) * grid.width + x;
                encoded[i] = encode(tone.active ? tone.applyPixel(linear[i], x, row) : linear[i], input);
            }
        }
    };
    const float shadows = roundTone(shadowLift(m, c, r.exposureEv, input), .05f);
    // 高光：接近纯白的面积超过 2% 才压，压到 2% 为止。
    const float pull = smallestSatisfying([&](float amount) {
        render(-amount, shadows);
        size_t white = 0;
        for (size_t i = 0; i < count; ++i) white += recoverable[i] && luminance(encoded[i]) >= kAutoNearWhiteSrgb;
        return float(double(white) / count) - kAutoNearWhiteMaxFraction;
    }, input.displayReferred ? .25f : .4f);
    float highlights = -roundTone(pull, .05f);
    const bool nearWhite = highlights < 0;
    if (usesV5SceneRules(input)) {
        // 白天亮部接近白时先压高光，云和雪才有层次；灯光和夜景的亮处本来就该亮。
        const float outdoor = c.outdoor * (1 - c.dim), top = c.top + r.exposureEv;
        // 天空占满画面又很亮时会泛白。不降曝光，靠多压高光、多加对比度找回层次。
        const bool whiteOnPurpose = input.scene == AutoAdjustScene::Snow || input.scene == AutoAdjustScene::HighKey;
        const float paleSky = whiteOnPurpose ? 0.f : outdoor * ramp(c.key + r.exposureEv, 1.2f, 2.4f) * ramp(top, 3.f, 3.8f);
        highlights = std::min(highlights, -roundTone(.45f * outdoor * ramp(top, 2.f, 3.6f) + .35f * paleSky, .05f));
        r.contrast = roundTone(.08f * outdoor + .17f * paleSky, .04f);
        if (r.contrast > 0) r.notes.push_back({"contrast", .5f, paleSky > .3f ? "pale_sky" : "daylight_contrast",
            paleSky > .3f ? "天空很亮、层次发白，加一些对比度" : "白天室外，略加对比度"});
    }
    render(highlights, shadows);
    std::vector<float> tones(count);
    for (size_t i = 0; i < count; ++i) tones[i] = luminance(encoded[i]);
    const float darkest = quantile(tones, .005), brightest = quantile(tones, .995);
    const float mood = (1 - c.dim) * (1 - c.ambience);

    r.shadows = shadows;
    r.highlights = highlights;
    // 用户指明是逆光时，不能再因为画面统计不像逆光就说没把握。
    const float backlit = std::max(ramp(m.dark, .2f, .5f) * c.certainty, input.scene == AutoAdjustScene::Backlit ? .6f : 0.f);
    if (shadows > 0) r.notes.push_back({"shadows", backlit, "backlit_shadows", "亮部充足但大片暗部发黑，适度提亮阴影"});
    if (highlights < 0) r.notes.push_back({"highlights", .8f, nearWhite ? "bright_areas" : "daylight_highlights",
        nearWhite ? "接近纯白的面积较大，压一点高光保住层次" : "白天亮部离白不远，先压一点高光，留住云和天空的层次"});

    // 黑场只处理发灰的画面；白场只在没有真正亮部、又不是气氛画面时略提。
    const float lifted = std::max(0.f, darkest - .06f);
    r.blackPoint = roundTone(-std::min(.25f, std::sqrt(lifted)) * (1 - .5f * c.ambience), .05f);
    r.whitePoint = roundTone(.15f * ramp(brightest, .88f, .78f) * mood, .05f);
    if (r.blackPoint < 0) r.notes.push_back({"black_point", std::min(.9f, .5f + lifted * 4), "lifted_blacks", "最暗处发灰，压一点黑场恢复通透"});
    if (r.whitePoint > 0) r.notes.push_back({"white_point", .6f, "dull_whites", "最亮处不够亮，略提白场"});

    double saturation = 0;
    size_t mid = 0;
    for (const auto& p : encoded) {
        const float y = luminance(p), top = std::max({p.r, p.g, p.b});
        if (y > .15f && y < .9f) {
            saturation += top > 1e-6f ? (top - std::min({p.r, p.g, p.b})) / top : 0.f;
            ++mid;
        }
    }
    // 几乎无色的画面多半本来就没有颜色（雪、雾、黑白），不补。
    const float mean = mid ? float(saturation / mid) : 0.f;
    const bool v5 = usesBasicV5Controls(input.processingVersion);
    const float vibSlope = v5 ? 2.0f : 1.2f;
    const float vibMax = v5 ? .25f : .15f;
    r.vibrance = roundTone(std::clamp(vibSlope * (.16f - mean), 0.f, vibMax) * ramp(mean, .03f, .07f) * mood, .04f);
    if (usesV5SceneRules(input)) {
        // 相机起点普遍偏淡，白天补到看着自然为止；已经鲜艳的和几乎无色的不加，暗光只加一点。
        const float base = .2f * ramp(mean, .03f, .07f) * ramp(mean, .6f, .3f) * (1 - .7f * c.dim) * (1 - .5f * c.ambience);
        r.vibrance = std::max(r.vibrance, roundTone(base, .04f));
    }
    if (r.vibrance > 0) r.notes.push_back({"vibrance", .6f, "muted_colour", "整体颜色偏淡，补一点自然饱和度"});
}

}  // namespace

bool estimateAutoAdjust(const AutoAdjustInput& input, AutoAdjustEstimate& out) {
    out = {};
    if (!input.pixels || input.width <= 0 || input.height <= 0) return false;
    const Grid grid = sampleGrid(input);
    const Meter m = measure(grid, input);
    if (!(m.p995 > 1e-6f)) return false;
    const Context c = makeContext(m, input);
    auto& r = out.report;
    r.medianEv = relativeEv(m.median);
    r.keyEv = c.key;
    r.topEv = c.top;
    r.sceneLuminanceKnown = input.sceneLuminanceOffsetEv.has_value();
    if (r.sceneLuminanceKnown) r.sceneLuminanceLog2 = std::log2(std::max(m.median, 1e-6f)) + *input.sceneLuminanceOffsetEv;
    r.sceneLuminanceExact = input.sceneLuminanceExact;
    r.dimness = c.dim;
    r.ambience = c.ambience;
    r.darkShare = m.dark;
    r.brightShare = m.bright;
    r.nearWhiteShare = m.nearWhite;

    const auto exposure = solveExposure(c, input);
    r.exposureEv = std::round(exposure.ev * 100) / 100;
    r.notes.push_back({"exposure", exposure.confidence, exposure.code, exposure.reason});
    RGB gain(1, 1, 1);
    if (input.estimateWhiteBalance) {
        AutoAdjustNote note;
        if (solveWhiteBalance(grid, c, input, gain, note)) {
            out.whiteBalanceChanged = true;
            out.neutral = RGB(1 / gain.r, 1, 1 / gain.b);
        }
        r.notes.push_back(note);
        out.rawWhiteBalance = rawWhiteBalanceClues(grid, m, c, input);
    }
    solveTone(grid, m, c, gain, input, r);
    return true;
}

bool refineRawWhiteBalance(AutoAdjustEstimate& estimate, const RawWhiteBalanceReading& reading,
    double& temperature, double& tint) {
    // 认可照片里日光大多落在这几个值附近；相机把天光校成中性时，留住一部分冷色和霞光。
    constexpr float kDaylightMired = 1e6f / 5200, kSunlightMired = 1e6f / 5500, kSkylightMired = 1e6f / 5600;
    constexpr float kLampMired = 1e6f / 3400, kSkylightTint = 9;
    const auto& clues = estimate.rawWhiteBalance;
    if (!(temperature > 0) || !(reading.asShotTemperature > 0)) return false;
    const float asShot = float(reading.asShotTemperature);
    const float skylight = clues.skylight * ramp(asShot, 5900.f, 6400.f);
    const float cast = clues.magentaCast * (1 - skylight) * ramp(float(reading.asShotTint), 8.f, 14.f);
    const float daylight = clues.daylight * (1 - skylight);
    float mired = 1e6f / float(temperature), green = float(tint);

    // 薄雾和偏冷的光本来就带一点洋红，全校掉天空会发青。
    const float cleanTint = -2 + 6 * std::max(clues.flat, .7f * ramp(asShot, 5050.f, 5350.f));
    green += (std::min(green, cleanTint) - green) * cast;
    const float gap = kDaylightMired - mired;
    // 色温给低了画面发冷，往日光靠；低很多的是灯光，不动。给高了可能真是阴影，只有同时带色偏才往回收一点。
    mired += gap * (gap < 0 ? .6f * daylight * ramp(mired, 250.f, 232.f) : .3f * cast);
    mired += std::max(0.f, kSunlightMired - mired) * .85f * clues.sunlight * (1 - skylight);

    float lamp = 0;
    if (reading.grayTemperature > 0) {
        // 荧光灯的绿不是气氛，灰处看得到就校掉；暖光是气氛，只在相机没当成灯光时收一半多。
        const float indoor = clues.indoor * (1 - skylight);
        const float extraGreen = ramp(float(reading.grayTint - reading.asShotTint), 6.f, 16.f) * .9f * indoor;
        const float warm = ramp(asShot, 4350.f, 4650.f) * .6f * indoor;
        const float warmGap = 1e6f / float(reading.grayTemperature) - mired;
        const float warmer = std::clamp(warmGap, 0.f, 45.f) * warm;
        const float toGray = float(reading.grayTint) - green;
        green += toGray > 0 ? toGray * extraGreen : std::max(toGray, -10.f) * ramp(warmGap, 0.f, 10.f) * warm;
        mired += warmer;
        lamp = std::max(extraGreen, warmer / 15);
    }
    const float street = clues.streetLamp * (1 - skylight);
    mired += std::max(0.f, kLampMired - mired) * .75f * street;
    mired += (kSkylightMired - mired) * skylight;
    green += (kSkylightTint - green) * skylight;
    if (std::abs(mired - 1e6f / float(temperature)) < 2.f && std::abs(green - float(tint)) < 1.f) return false;
    temperature = 1e6f / mired;
    tint = green;
    for (auto& note : estimate.report.notes) {
        if (std::strcmp(note.field, "white_balance")) continue;
        note = skylight > .5f ? AutoAdjustNote{"white_balance", .7f * skylight, "skylight_kept", "清晨或傍晚的天光，留住一部分冷色和霞光"}
            : cast > .3f ? AutoAdjustNote{"white_balance", .9f * cast, "magenta_cast", "日光下整体偏洋红，校掉"}
            : lamp > .3f || street > .3f ? AutoAdjustNote{"white_balance", .6f, "lamp_cast", "灯光偏色明显，校掉一部分"}
            : AutoAdjustNote{"white_balance", .7f, "daylight_warmth", "白天室外，色温往日光靠"};
    }
    return true;
}

}  // namespace sony2fuji
