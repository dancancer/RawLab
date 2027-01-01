#pragma once

#include "base/processing_cancellation.h"
#include "domain/recipe/render_params.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace rawlabtest {

// 去朦胧、清晰度、纹理的分析结果留在显卡缓冲里，下次参数相同就直接用。重算时先改这块缓冲，
// 中途取消会留下写了一半（尺寸变大时是刚分配）的内容。回到原来的画面时，不能再把它当成有效结果。
// 每种情况：正常出 A，出 B 时取消，再出 A，和全新渲染器出的 A 比较。stopStep 为每隔几个取消点试一次。
template <class Renderer, class Report>
void checkCancelledRendersKeepAnalysis(int stopStep, const Report& report) {
    using namespace sony2fuji;
    const auto picture = [](int w, int h, bool other) {
        ImageData img(w, h);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float fx = static_cast<float>(x) / static_cast<float>(w - 1);
                const float fy = static_cast<float>(y) / static_cast<float>(h - 1);
                const float wave = 0.08f * std::sin(fx * 19.0f) * std::cos(fy * 13.0f);
                const RGB c(0.12f + 0.70f * fx + wave, 0.18f + 0.55f * fy - wave, 0.25f + 0.40f * (1.0f - fx));
                img.at(x, y) = other ? RGB(c.b, c.r, c.g) : c;
            }
        }
        return img;
    };
    struct Case { const char* name; ProcessingVersion version; float dehaze, clarity, texture; bool larger; };
    const Case cases[] = {
        {"version 4 dehaze", ProcessingVersion::FrontEndV4, 0.5f, 0.0f, 0.0f, false},
        {"version 5 dehaze", ProcessingVersion::BasicV5, 0.5f, 0.0f, 0.0f, false},
        {"version 5 dehaze, larger picture", ProcessingVersion::BasicV5, 0.5f, 0.0f, 0.0f, true},
        {"version 4 clarity, larger picture", ProcessingVersion::FrontEndV4, 0.0f, 0.5f, 0.0f, true},
        {"version 5 clarity, larger picture", ProcessingVersion::BasicV5, 0.0f, 0.5f, 0.0f, true},
        {"version 5 texture, larger picture", ProcessingVersion::BasicV5, 0.0f, 0.0f, 0.5f, true},
    };
    constexpr int kW = 16, kH = 12;
    const auto shown = picture(kW, kH, false);
    for (const auto& item : cases) {
        const auto cancelled = item.larger ? picture(kW * 2, kH * 2, true) : picture(kW, kH, true);
        RenderParams params{};
        params.processingVersion = item.version;
        params.basicV3 = true;
        params.displayInput = true;
        params.intent = RenderIntent::Preview;
        params.atmosphere.dehaze = item.dehaze;
        params.atmosphere.clarity = item.clarity;
        params.atmosphere.texture = item.texture;
        bool ok = true;
        const auto render = [&](Renderer& renderer, const ImageData& src, ImageData& out) {
            ok = renderer.renderWithOutcome(GpuSourceSpan::fromImageData(src), ColorSpace::sRGB, params,
                static_cast<uint32_t>(src.width), static_cast<uint32_t>(src.height), 0u, out).succeeded() && ok;
        };
        ImageData expected;
        { Renderer fresh; render(fresh, shown, expected); }
        Renderer renderer;
        int points = 0, wrong = 0;
        float worst = 0.0f;
        for (int stopAt = 1; ok; stopAt += stopStep) {
            ImageData out, discarded;
            render(renderer, shown, out);
            struct Counter { int polls, stopAt; } counter{0, stopAt};
            bool stopped = false;
            try {
                ProcessingCancellationScope scope({
                    [](void* ctx) -> int32_t {
                        auto* c = static_cast<Counter*>(ctx);
                        return ++c->polls >= c->stopAt ? 1 : 0;
                    },
                    &counter});
                render(renderer, cancelled, discarded);
            } catch (const ProcessingCancelled&) {
                stopped = true;
            }
            if (!stopped) break;
            ++points;
            render(renderer, shown, out);
            float diff = ok && out.pixels.size() == expected.pixels.size() ? 0.0f : 1.0f;
            for (size_t i = 0; diff < 1.0f && i < out.pixels.size(); ++i) {
                const auto& a = out.pixels[i];
                const auto& b = expected.pixels[i];
                diff = std::max({diff, std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
            }
            // 写成“不小于等于”，NaN 也算错。
            if (!(diff <= 1e-5f)) ++wrong;
            worst = std::max(worst, diff);
        }
        report(ok && points > 1 && wrong == 0, std::string("cancelled render keeps the analysis: ") + item.name +
            " points=" + std::to_string(points) + " wrong=" + std::to_string(wrong) +
            " worstDN=" + std::to_string(worst * 255.0f));
    }
}

}
