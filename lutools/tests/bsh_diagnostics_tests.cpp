#include "domain/recipe/agent_policy.generated.h"
#include "domain/recipe/bsh_diagnostics.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#define REQUIRE(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "FAIL at " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            return 1; \
        } \
    } while (0)

namespace {

sony2fuji_buffer makeRgb8Buffer(std::vector<uint8_t>& storage, uint32_t w, uint32_t h, uint32_t stride) {
    sony2fuji_buffer b{};
    b.data = storage.data();
    b.size_bytes = storage.size();
    b.width = w;
    b.height = h;
    b.stride_bytes = stride;
    b.pixel_format = SONY2FUJI_PIXEL_RGB8;
    return b;
}

sony2fuji_buffer makeRgba8Buffer(std::vector<uint8_t>& storage, uint32_t w, uint32_t h, uint32_t stride) {
    sony2fuji_buffer b{};
    b.data = storage.data();
    b.size_bytes = storage.size();
    b.width = w;
    b.height = h;
    b.stride_bytes = stride;
    b.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    return b;
}

sony2fuji_buffer makeRgba16Buffer(std::vector<uint8_t>& storage, uint32_t w, uint32_t h, uint32_t stride) {
    sony2fuji_buffer b{};
    b.data = storage.data();
    b.size_bytes = storage.size();
    b.width = w;
    b.height = h;
    b.stride_bytes = stride;
    b.pixel_format = SONY2FUJI_PIXEL_RGBA16;
    return b;
}

void writeRgba16Pixel(std::vector<uint8_t>& dst, size_t offset, uint16_t r, uint16_t g, uint16_t b) {
    dst[offset + 0] = static_cast<uint8_t>(r & 0xFFu);
    dst[offset + 1] = static_cast<uint8_t>((r >> 8) & 0xFFu);
    dst[offset + 2] = static_cast<uint8_t>(g & 0xFFu);
    dst[offset + 3] = static_cast<uint8_t>((g >> 8) & 0xFFu);
    dst[offset + 4] = static_cast<uint8_t>(b & 0xFFu);
    dst[offset + 5] = static_cast<uint8_t>((b >> 8) & 0xFFu);
    dst[offset + 6] = 0xFFu;
    dst[offset + 7] = 0xFFu;
}

sony2fuji_bsh_diagnosis initDiag() {
    sony2fuji_bsh_diagnosis d{};
    d.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION;
    d.struct_size = sizeof(d);
    return d;
}

sony2fuji_bsh_sample_result initSampleResult() {
    sony2fuji_bsh_sample_result r{};
    r.version = SONY2FUJI_BSH_SAMPLE_VERSION;
    r.struct_size = sizeof(r);
    return r;
}

sony2fuji_agent_scopes initAgentScopes() {
    sony2fuji_agent_scopes s{};
    s.version = SONY2FUJI_AGENT_SCOPES_VERSION;
    s.struct_size = sizeof(s);
    return s;
}

sony2fuji_agent_probe_result initAgentProbeResult() {
    sony2fuji_agent_probe_result r{};
    r.version = SONY2FUJI_AGENT_PROBE_VERSION;
    r.struct_size = sizeof(r);
    return r;
}

const char* skinSourceName(sony2fuji_agent_skin_source source) {
    switch (source) {
        case SONY2FUJI_AGENT_SKIN_EXPLICIT_ANCHOR: return "explicit_anchor";
        case SONY2FUJI_AGENT_SKIN_PROBE_SAMPLE: return "probe_sample";
        case SONY2FUJI_AGENT_SKIN_ORANGE_HSL: return "orange_hsl";
        default: return "none";
    }
}

// 共享用例：Shared/fixtures/agent-scope-metrics-v1.json，Mac 与 Windows 测试消费同一份。
int runAgentScopesFixture() {
    std::ifstream stream(SONY2FUJI_AGENT_SCOPES_FIXTURE);
    REQUIRE(stream.good());
    const auto fixture = nlohmann::json::parse(stream);
    REQUIRE(fixture.at("schema_version").get<int>() == 1);
    const auto& cases = fixture.at("cases");
    REQUIRE(cases.is_array() && cases.size() >= 9);
    for (const auto& c : cases) {
        const std::string id = c.at("id").get<std::string>();
        std::cerr << "agent scopes case: " << id << "\n";
        auto diag = initDiag();
        const auto& d = c.at("diagnosis");
        diag.white_blowout_pct = d.value("white_blowout_pct", 0.0f);
        diag.channel_clip_high_any_pct = d.value("channel_clip_high_any_pct", 0.0f);
        diag.shadow_crush_pct = d.value("shadow_crush_pct", 0.0f);
        diag.melting_saturation_pct = d.value("melting_saturation_pct", 0.0f);
        diag.mean_luma_0_1 = d.value("mean_luma_0_1", 0.0f);
        auto& orange = diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_ORANGE];
        const auto& o = d.at("hsl_orange");
        orange.active = o.at("active").get<int32_t>();
        orange.coverage_pct = o.at("coverage_pct").get<float>();
        orange.mean_hue_deg = o.at("mean_hue_deg").get<float>();
        orange.mean_sat_pct = o.at("mean_sat_pct").get<float>();
        orange.mean_brightness_pct = o.at("mean_brightness_pct").get<float>();

        std::vector<sony2fuji_agent_anchor_sample> anchors;
        for (const auto& a : c.at("anchors")) {
            sony2fuji_agent_anchor_sample s{};
            s.hue_deg = a.at("hue_deg").get<double>();
            s.saturation_pct = a.at("saturation_pct").get<double>();
            s.brightness_pct = a.at("brightness_pct").get<double>();
            s.luma = a.at("luma").get<double>();
            s.is_skin = a.at("kind").get<std::string>() == "skin" ? 1 : 0;
            anchors.push_back(s);
        }
        std::vector<uint32_t> bins;
        if (!c.at("rgb_bins").is_null()) {
            bins.assign(768, 0u);
            const char* channels[] = {"r", "g", "b"};
            for (int ch = 0; ch < 3; ++ch) {
                for (const auto& [bin, count] : c.at("rgb_bins").at(channels[ch]).items()) {
                    bins[static_cast<size_t>(ch) * 256u + std::stoul(bin)] = count.get<uint32_t>();
                }
            }
        }

        auto out = initAgentScopes();
        REQUIRE(sony2fuji_derive_agent_scopes(
            &diag, anchors.empty() ? nullptr : anchors.data(), static_cast<uint32_t>(anchors.size()),
            bins.empty() ? nullptr : bins.data(), &out) == SONY2FUJI_STATUS_OK);

        // 核心已按输出精度舍入，期望值直接按 double 精确比较。
        const auto& e = c.at("expected");
        REQUIRE(out.highlight_clip_pct == e.at("highlight_clip_pct").get<double>());
        REQUIRE(out.shadow_clip_pct == e.at("shadow_clip_pct").get<double>());
        REQUIRE(out.oversat_pct == e.at("oversat_pct").get<double>());
        REQUIRE(out.luma_mean == e.at("luma_mean").get<double>());
        REQUIRE(out.channel_clip_high_any_pct == e.at("channel_clip_high_any_pct").get<double>());
        const auto& skin = e.at("skin_anchor");
        const bool detected = skin.at("detected").get<bool>();
        REQUIRE(out.skin_detected == (detected ? 1 : 0));
        REQUIRE(skin.at("source").get<std::string>() == skinSourceName(out.skin_source));
        REQUIRE(out.skin_anchor_index == skin.at("anchor_index").get<int32_t>());
        REQUIRE(out.skin_in_target_window == (skin.at("in_target_window").get<bool>() ? 1 : 0));
        REQUIRE(out.skin_luma == skin.at("luma").get<double>());
        const auto optional = [](const nlohmann::json& v) { return v.is_null() ? 0.0 : v.get<double>(); };
        REQUIRE(detected || (skin.at("hue_deg").is_null() && skin.at("saturation_pct").is_null() &&
            skin.at("lightness_pct").is_null()));
        REQUIRE(out.skin_hue_deg == optional(skin.at("hue_deg")));
        REQUIRE(out.skin_saturation_pct == optional(skin.at("saturation_pct")));
        REQUIRE(out.skin_lightness_pct == optional(skin.at("lightness_pct")));
        const auto& hist = e.at("histogram");
        REQUIRE(out.histogram_bin_count == hist.at("bin_count").get<uint32_t>());
        std::vector<uint32_t> expectedHist(SONY2FUJI_AGENT_HISTOGRAM_BINS, 0u);
        for (const auto& [bin, count] : hist.at("nonzero").items()) {
            expectedHist[std::stoul(bin)] = count.get<uint32_t>();
        }
        for (uint32_t i = 0; i < SONY2FUJI_AGENT_HISTOGRAM_BINS; ++i) {
            REQUIRE(out.histogram[i] == expectedHist[i]);
        }
    }
    return 0;
}

int runAgentScopesGuards() {
    auto diag = initDiag();
    auto out = initAgentScopes();
    sony2fuji_agent_anchor_sample anchor{};
    anchor.hue_deg = 24.0;
    anchor.saturation_pct = 30.0;
    anchor.brightness_pct = 60.0;
    anchor.luma = 0.5;
    REQUIRE(sony2fuji_derive_agent_scopes(nullptr, nullptr, 0, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, nullptr, 0, nullptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, nullptr, 1, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto badOut = initAgentScopes();
    badOut.version = 2;
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, nullptr, 0, nullptr, &badOut) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    badOut = initAgentScopes();
    badOut.struct_size = sizeof(badOut) - 8;
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, nullptr, 0, nullptr, &badOut) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto badDiag = initDiag();
    badDiag.version = 0;
    REQUIRE(sony2fuji_derive_agent_scopes(&badDiag, nullptr, 0, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto reserved = anchor;
    reserved.reserved = 1;
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, &reserved, 1, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto badKind = anchor;
    badKind.is_skin = 2;
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, &badKind, 1, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto nanAnchor = anchor;
    nanAnchor.brightness_pct = std::numeric_limits<double>::quiet_NaN();
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, &nanAnchor, 1, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    auto nanDiag = initDiag();
    nanDiag.white_blowout_pct = std::numeric_limits<float>::infinity();
    REQUIRE(sony2fuji_derive_agent_scopes(&nanDiag, nullptr, 0, nullptr, &out) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

    // 未检出肤色时下标为 -1、窗口判定为真，且 version / struct_size 保持调用方的值。
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, nullptr, 0, nullptr, &out) == SONY2FUJI_STATUS_OK);
    REQUIRE(out.version == SONY2FUJI_AGENT_SCOPES_VERSION && out.struct_size == sizeof(out));
    REQUIRE(out.skin_detected == 0 && out.skin_anchor_index == -1 && out.skin_in_target_window == 1);
    REQUIRE(out.histogram_bin_count == 0);

    // 计数接近 uint32 上限时合成直方图不溢出。
    std::vector<uint32_t> bins(768, std::numeric_limits<uint32_t>::max());
    REQUIRE(sony2fuji_derive_agent_scopes(&diag, &anchor, 1, bins.data(), &out) == SONY2FUJI_STATUS_OK);
    REQUIRE(out.histogram_bin_count == SONY2FUJI_AGENT_HISTOGRAM_BINS);
    REQUIRE(out.histogram[0] == std::numeric_limits<uint32_t>::max());
    REQUIRE(out.skin_source == SONY2FUJI_AGENT_SKIN_PROBE_SAMPLE && out.skin_anchor_index == 0);
    return 0;
}

int runAgentProbeAndPolicyTests() {
    // Generated C++ policy constants must match Shared/specs/agent-policy-v1.json exactly.
    {
        std::ifstream stream(SONY2FUJI_AGENT_POLICY_SPEC);
        REQUIRE(stream.good());
        const auto spec = nlohmann::json::parse(stream);
        REQUIRE(std::abs(static_cast<double>(sony2fuji::kAgentProbeRadiusNorm) - spec.at("probe_radius_norm").get<double>()) < 1e-6);
        const auto& conv = spec.at("convergence_policy");
        REQUIRE(sony2fuji::kAgentNominalMaxPlanSteps == conv.at("nominal_max_plan_steps").get<int>());
        REQUIRE(sony2fuji::kAgentMaxAutoConvergenceSteps == conv.at("max_auto_convergence_steps").get<int>());
        const auto& triggers = conv.at("triggers");
        REQUIRE(sony2fuji::kAgentHighlightClipThresholdPct == triggers.at("highlight_clip_pct_gt").get<double>());
        REQUIRE(sony2fuji::kAgentOversatThresholdPct == triggers.at("oversat_pct_gt").get<double>());
    }

    // Canonical 0.015 long-edge probe differs sharply from a 3x3 patch and computes Rec.709 luma in lutools.
    {
        const uint32_t w = 401, h = 401; // round(0.015 * 401) = 6 -> 13x13 = 169 samples (vs 3x3 = 9)
        std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4, 255);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
                const bool inCenter3x3 = (x >= 199 && x <= 201 && y >= 199 && y <= 201);
                if (inCenter3x3) {
                    px[off + 0] = 0; px[off + 1] = 255; px[off + 2] = 0;
                } else {
                    px[off + 0] = 0; px[off + 1] = 0; px[off + 2] = 255;
                }
            }
        }
        auto buf = makeRgba8Buffer(px, w, h, w * 4);

        auto probe = initAgentProbeResult();
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 1, &probe) == SONY2FUJI_STATUS_OK);
        REQUIRE(probe.version == SONY2FUJI_AGENT_PROBE_VERSION);
        REQUIRE(probe.struct_size == sizeof(probe));
        REQUIRE(probe.sample_count == 169u);
        REQUIRE(probe.nearest_hsl_channel == SONY2FUJI_HSL_CHANNEL_BLUE);
        REQUIRE(probe.anchor.is_skin == 1 && probe.anchor.reserved == 0);

        // Must match sony2fuji_sample_region_bsh with kAgentProbeRadiusNorm exactly.
        sony2fuji_bsh_sample_query q{
            SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q), 0.5f, 0.5f, sony2fuji::kAgentProbeRadiusNorm, 0
        };
        auto bsh = initSampleResult();
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q, &bsh) == SONY2FUJI_STATUS_OK);
        REQUIRE(probe.sample_count == bsh.sample_count);
        REQUIRE(probe.rgb_8bit[0] == bsh.rgb_8bit[0]);
        REQUIRE(probe.rgb_8bit[1] == bsh.rgb_8bit[1]);
        REQUIRE(probe.rgb_8bit[2] == bsh.rgb_8bit[2]);
        REQUIRE(probe.anchor.hue_deg == static_cast<double>(bsh.hsb[0]));
        REQUIRE(probe.anchor.saturation_pct == static_cast<double>(bsh.hsb[1]));
        REQUIRE(probe.anchor.brightness_pct == static_cast<double>(bsh.hsb[2]));

        const double expectedG = 9.0 / 169.0;
        const double expectedB = 160.0 / 169.0;
        const double expectedLuma = 0.7152 * expectedG + 0.0722 * expectedB;
        REQUIRE(std::abs(probe.anchor.luma - expectedLuma) < 1e-6);

        // Feeding explicit skin probe into derive_agent_scopes yields explicit_anchor.
        auto diag = initDiag();
        auto scopes = initAgentScopes();
        REQUIRE(sony2fuji_derive_agent_scopes(&diag, &probe.anchor, 1, nullptr, &scopes) == SONY2FUJI_STATUS_OK);
        REQUIRE(scopes.skin_source == SONY2FUJI_AGENT_SKIN_EXPLICIT_ANCHOR);
        REQUIRE(scopes.skin_anchor_index == 0);

        // Guard checks.
        REQUIRE(sony2fuji_sample_agent_probe(nullptr, 0.5f, 0.5f, 0, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 0, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_sample_agent_probe(&buf, -0.01f, 0.5f, 0, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 1.01f, 0, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_sample_agent_probe(&buf, std::numeric_limits<float>::quiet_NaN(), 0.5f, 0, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 2, &probe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        auto badProbe = initAgentProbeResult();
        badProbe.version = 99;
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 0, &badProbe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        badProbe = initAgentProbeResult();
        badProbe.struct_size -= 4;
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 0, &badProbe) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }

    // Core Rec.709 luma exactness on non-gray uniform patch.
    {
        const uint32_t w = 8, h = 8;
        std::vector<uint8_t> px(w * h * 4, 255);
        for (size_t i = 0; i < w * h; ++i) {
            px[i * 4 + 0] = 210;
            px[i * 4 + 1] = 140;
            px[i * 4 + 2] = 90;
        }
        auto buf = makeRgba8Buffer(px, w, h, w * 4);
        auto probe = initAgentProbeResult();
        REQUIRE(sony2fuji_sample_agent_probe(&buf, 0.5f, 0.5f, 0, &probe) == SONY2FUJI_STATUS_OK);
        const double expectedLuma = 0.2126 * (210.0 / 255.0) + 0.7152 * (140.0 / 255.0) + 0.0722 * (90.0 / 255.0);
        REQUIRE(std::abs(probe.anchor.luma - expectedLuma) < 1e-12);
        REQUIRE(probe.rgb_8bit[0] == 210u && probe.rgb_8bit[1] == 140u && probe.rgb_8bit[2] == 90u);
    }
    return 0;
}

} // namespace

int main() {
    // 1. Validation & error guards
    {
        std::vector<uint8_t> px(4 * 4 * 4, 128);
        auto buf = makeRgba8Buffer(px, 4, 4, 16);
        auto diag = initDiag();
        REQUIRE(sony2fuji_diagnose_image(nullptr, nullptr, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

        auto badDiag = initDiag();
        badDiag.version = 99;
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &badDiag) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        badDiag = initDiag();
        badDiag.struct_size -= 4;
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &badDiag) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

        sony2fuji_bsh_diagnose_options opts{SONY2FUJI_BSH_DIAGNOSIS_VERSION, sizeof(opts), 0, 1};
        REQUIRE(sony2fuji_diagnose_image(&buf, &opts, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT);

        sony2fuji_bsh_sample_query q{SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q), -0.01f, 0.5f, 0.0f, 0};
        auto res = initSampleResult();
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        q = {SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q), 0.5f, 1.01f, 0.0f, 0};
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
        q = {SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q), 0.5f, 0.5f, -0.01f, 0};
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q, &res) == SONY2FUJI_STATUS_INVALID_ARGUMENT);
    }

    // 2. RGB8 with non-tight stride & balanced neutrals
    {
        const uint32_t w = 24, h = 24, stride = w * 3 + 5;
        std::vector<uint8_t> px(static_cast<size_t>(stride) * h, 0xAA);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = static_cast<size_t>(y) * stride + x * 3;
                px[off + 0] = 128;
                px[off + 1] = 128;
                px[off + 2] = 128;
            }
        }
        auto buf = makeRgb8Buffer(px, w, h, stride);
        auto diag = initDiag();
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &diag) == SONY2FUJI_STATUS_OK);
        REQUIRE(diag.width == w && diag.height == h && diag.bit_depth == 8 && diag.channels == 3);
        REQUIRE(diag.sampled_pixels == w * h);
        REQUIRE(diag.cast_hint == SONY2FUJI_BSH_CAST_BALANCED);
        REQUIRE(std::abs(diag.r_over_g - 1.0f) < 1e-4f);
        REQUIRE(std::abs(diag.b_over_g - 1.0f) < 1e-4f);
        REQUIRE(std::abs(diag.midtones_35_65_pct - 100.0f) < 1e-3f);
        REQUIRE(std::abs(diag.low_sat_pct - 100.0f) < 1e-3f);
        for (int c = 0; c < SONY2FUJI_HSL_CHANNELS; ++c) {
            REQUIRE(diag.hsl_channels[c].active == 0);
        }
    }

    // 3. Cast hint regimes across RGBA8 & RGBA16
    {
        struct CastCase {
            uint8_t r, g, b;
            sony2fuji_bsh_cast_hint expected;
        };
        const CastCase cases[] = {
            {145, 128, 110, SONY2FUJI_BSH_CAST_WARM_YELLOW_AMBER},
            {110, 128, 145, SONY2FUJI_BSH_CAST_COOL_BLUE},
            {110, 128, 110, SONY2FUJI_BSH_CAST_GREEN},
            {140, 120, 140, SONY2FUJI_BSH_CAST_MAGENTA},
        };
        for (const auto& tc : cases) {
            const uint32_t w = 20, h = 20;
            std::vector<uint8_t> px(w * h * 4, 255);
            for (size_t i = 0; i < w * h; ++i) {
                px[i * 4 + 0] = tc.r;
                px[i * 4 + 1] = tc.g;
                px[i * 4 + 2] = tc.b;
            }
            auto buf = makeRgba8Buffer(px, w, h, w * 4);
            auto diag = initDiag();
            REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &diag) == SONY2FUJI_STATUS_OK);
            REQUIRE(diag.cast_hint == tc.expected);
        }
    }

    // 4. Insufficient neutrals (< 20 pixels) & melting saturation & clipping
    {
        const uint32_t w = 4, h = 4; // 16 pixels < 20
        std::vector<uint8_t> px(w * h * 8, 0);
        for (size_t i = 0; i < w * h; ++i) {
            if (i < 4) {
                writeRgba16Pixel(px, i * 8, 0, 0, 0); // shadow crush
            } else if (i < 8) {
                writeRgba16Pixel(px, i * 8, 65535, 65535, 65535); // white blowout
            } else {
                writeRgba16Pixel(px, i * 8, 65535, 1000, 1000); // melting saturation red
            }
        }
        auto buf = makeRgba16Buffer(px, w, h, w * 8);
        auto diag = initDiag();
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &diag) == SONY2FUJI_STATUS_OK);
        REQUIRE(diag.bit_depth == 16 && diag.channels == 4);
        REQUIRE(diag.cast_hint == SONY2FUJI_BSH_CAST_INSUFFICIENT_NEUTRALS);
        REQUIRE(diag.melting_warning == 1);
        REQUIRE(std::abs(diag.shadow_crush_pct - 25.0f) < 0.05f);
        REQUIRE(std::abs(diag.white_blowout_pct - 25.0f) < 0.05f);
        REQUIRE(std::abs(diag.channel_clip_high_r_pct - 75.0f) < 0.05f);
        REQUIRE(diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_RED].active == 1);
        REQUIRE(std::abs(diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_RED].coverage_pct - 50.0f) < 0.05f);
    }

    // 5. Circular hue wrap-around (355 deg + 5 deg -> 0 deg mean)
    {
        const uint32_t w = 20, h = 20;
        std::vector<uint8_t> px(w * h * 4, 255);
        // Half at 355 deg: (255, 0, 21), half at 5 deg: (255, 21, 0)
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = (static_cast<size_t>(y) * w + x) * 4;
                if (x < w / 2) {
                    px[off + 0] = 255; px[off + 1] = 0; px[off + 2] = 21;
                } else {
                    px[off + 0] = 255; px[off + 1] = 21; px[off + 2] = 0;
                }
            }
        }
        auto buf = makeRgba8Buffer(px, w, h, w * 4);
        auto diag = initDiag();
        REQUIRE(sony2fuji_diagnose_image(&buf, nullptr, &diag) == SONY2FUJI_STATUS_OK);
        REQUIRE(diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_RED].active == 1);
        const float mh = diag.hsl_channels[SONY2FUJI_HSL_CHANNEL_RED].mean_hue_deg;
        REQUIRE(mh < 1.0f || mh > 359.0f);
    }

    // 6. Region sampling: 1x1 vs 9x9 box
    {
        const uint32_t w = 31, h = 31;
        std::vector<uint8_t> px(w * h * 4, 255);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = (static_cast<size_t>(y) * w + x) * 4;
                // Center pixel (15,15) is pure green, neighbors are pure blue -> 1x1 vs 9x9 differ sharply.
                if (x == 15 && y == 15) {
                    px[off + 0] = 0; px[off + 1] = 255; px[off + 2] = 0;
                } else {
                    px[off + 0] = 0; px[off + 1] = 0; px[off + 2] = 255;
                }
            }
        }
        auto buf = makeRgba8Buffer(px, w, h, w * 4);
        sony2fuji_bsh_sample_query q1{SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q1), 0.5f, 0.5f, 0.0f, 0};
        auto r1 = initSampleResult();
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q1, &r1) == SONY2FUJI_STATUS_OK);
        REQUIRE(r1.pixel_x == 15 && r1.pixel_y == 15);
        REQUIRE(r1.sample_count == 1);
        REQUIRE(r1.rgb_8bit[0] == 0 && r1.rgb_8bit[1] == 255 && r1.rgb_8bit[2] == 0);
        REQUIRE(r1.nearest_hsl_channel == SONY2FUJI_HSL_CHANNEL_GREEN);

        sony2fuji_bsh_sample_query q9{
            SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q9), 0.5f, 0.5f, 4.0f / 31.0f, 0
        };
        auto r9 = initSampleResult();
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q9, &r9) == SONY2FUJI_STATUS_OK);
        REQUIRE(r9.sample_count == 81);
        REQUIRE(r9.nearest_hsl_channel == SONY2FUJI_HSL_CHANNEL_BLUE);
        REQUIRE(r9.linear_rgb[2] > 0.9f);
    }

    // 7. Sample stride override
    {
        const uint32_t w = 20, h = 20;
        std::vector<uint8_t> px(w * h * 4, 255);
        auto buf = makeRgba8Buffer(px, w, h, w * 4);
        sony2fuji_bsh_diagnose_options opts{SONY2FUJI_BSH_DIAGNOSIS_VERSION, sizeof(opts), 2, 0};
        auto diag = initDiag();
        REQUIRE(sony2fuji_diagnose_image(&buf, &opts, &diag) == SONY2FUJI_STATUS_OK);
        REQUIRE(diag.sampled_pixels == 100);
    }

    // 8. Extreme finite radius_norm must clamp cleanly without int64 overflow
    {
        const uint32_t w = 12, h = 10;
        std::vector<uint8_t> px(w * h * 4, 180);
        auto buf = makeRgba8Buffer(px, w, h, w * 4);
        sony2fuji_bsh_sample_query q{SONY2FUJI_BSH_SAMPLE_VERSION, sizeof(q), 0.5f, 0.5f, 1e30f, 0};
        auto res = initSampleResult();
        REQUIRE(sony2fuji_sample_region_bsh(&buf, &q, &res) == SONY2FUJI_STATUS_OK);
        REQUIRE(res.sample_count == w * h);
    }

    // 9. NaN-safe clamp in encodeRgba16BufferFromImageData for both linearToSrgb=false and linearToSrgb=true
    {
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        sony2fuji::ImageData img(4, 1);
        img.pixels[0] = {qnan, -qnan, -inf};
        img.pixels[1] = {inf, -0.5f, 1.5f};
        img.pixels[2] = {0.0f, 0.5f, 1.0f};
        img.pixels[3] = {-0.0f, 0.002f, 0.999f};

        auto readChan16 = [](const sony2fuji::OwnedPixelBuffer& buf, size_t pxIdx, size_t chanIdx) -> uint16_t {
            const uint8_t* p = static_cast<const uint8_t*>(buf.data) + pxIdx * 8u + chanIdx * 2u;
            return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
        };

        for (bool linearToSrgb : {false, true}) {
            auto encoded = sony2fuji::encodeRgba16BufferFromImageData(img, linearToSrgb);
            REQUIRE(encoded.data != nullptr);
            REQUIRE(encoded.width == 4 && encoded.height == 1);
            REQUIRE(encoded.format == sony2fuji::PixelBufferFormat::RGBA16);

            // {qnan, -qnan, -inf} -> {0, 0, 0}
            REQUIRE(readChan16(encoded, 0, 0) == 0);
            REQUIRE(readChan16(encoded, 0, 1) == 0);
            REQUIRE(readChan16(encoded, 0, 2) == 0);
            // {+inf, -0.5f, 1.5f} -> {65535, 0, 65535}
            REQUIRE(readChan16(encoded, 1, 0) == 65535);
            REQUIRE(readChan16(encoded, 1, 1) == 0);
            REQUIRE(readChan16(encoded, 1, 2) == 65535);
            // {0.0f, 0.5f, 1.0f}
            REQUIRE(readChan16(encoded, 2, 0) == 0);
            REQUIRE(readChan16(encoded, 2, 2) == 65535);
            if (linearToSrgb) {
                REQUIRE(readChan16(encoded, 2, 1) > 48000);
            } else {
                REQUIRE(readChan16(encoded, 2, 1) == 32768);
            }
            // {-0.0f, ...}
            REQUIRE(readChan16(encoded, 3, 0) == 0);

            sony2fuji_buffer view{};
            view.data = encoded.data;
            view.size_bytes = encoded.sizeBytes;
            view.width = encoded.width;
            view.height = encoded.height;
            view.stride_bytes = encoded.strideBytes;
            view.pixel_format = SONY2FUJI_PIXEL_RGBA16;
            auto diag = initDiag();
            REQUIRE(sony2fuji_diagnose_image(&view, nullptr, &diag) == SONY2FUJI_STATUS_OK);
            REQUIRE(std::isfinite(diag.mean_luma_0_1));
            REQUIRE(diag.mean_luma_0_1 >= 0.0f && diag.mean_luma_0_1 <= 1.0f);
        }
    }

    // 10. Stride-aware encodeRgba16BufferFromFloatRgb rejects invalid args and respects non-tight strides
    {
        REQUIRE(sony2fuji::encodeRgba16BufferFromFloatRgb(nullptr, 2, 2, 24, false).data == nullptr);
        const float dummy[6] = {0.0f, 0.5f, 1.0f, 0.25f, 0.5f, 0.75f};
        REQUIRE(sony2fuji::encodeRgba16BufferFromFloatRgb(dummy, 0, 1, 12, false).data == nullptr);
        REQUIRE(sony2fuji::encodeRgba16BufferFromFloatRgb(dummy, 1, 0, 12, false).data == nullptr);
        REQUIRE(sony2fuji::encodeRgba16BufferFromFloatRgb(dummy, 2, 1, 20, false).data == nullptr);

        // 2x2 with 28-byte stride (4 bytes padding after each 24-byte row)
        std::vector<uint8_t> strided(2 * 28, 0xFF);
        const float row0[6] = {0.0f, 0.5f, 1.0f, 0.25f, 0.75f, 0.5f};
        const float row1[6] = {1.0f, 0.0f, 0.5f, 0.5f, 0.25f, 0.0f};
        std::memcpy(strided.data(), row0, sizeof(row0));
        std::memcpy(strided.data() + 28, row1, sizeof(row1));
        auto encoded = sony2fuji::encodeRgba16BufferFromFloatRgb(
            reinterpret_cast<const float*>(strided.data()), 2, 2, 28, false);
        REQUIRE(encoded.data != nullptr);
        REQUIRE(encoded.width == 2 && encoded.height == 2 && encoded.strideBytes == 16);
        auto readPx = [&](size_t x, size_t y, size_t ch) -> uint16_t {
            const uint8_t* p = static_cast<const uint8_t*>(encoded.data) + y * 16u + x * 8u + ch * 2u;
            return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
        };
        REQUIRE(readPx(0, 0, 0) == 0 && readPx(0, 0, 1) == 32768 && readPx(0, 0, 2) == 65535);
        REQUIRE(readPx(0, 1, 0) == 65535 && readPx(0, 1, 1) == 0 && readPx(0, 1, 2) == 32768);
        REQUIRE(readPx(1, 1, 0) == 32768 && readPx(1, 1, 1) == 16384 && readPx(1, 1, 2) == 0);
    }

    // 11. Large parallel (>65536 samples/pixels) determinism for diagnosePixelBuffer and encodeRgba16BufferFromFloatRgb
    {
        constexpr uint32_t w = 320, h = 256;
        constexpr uint32_t rgbaStride = w * 4 + 12;
        std::vector<uint8_t> px(static_cast<size_t>(rgbaStride) * h, 0);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = static_cast<size_t>(y) * rgbaStride + x * 4u;
                px[off + 0] = static_cast<uint8_t>((x * 3u + y) & 0xFFu);
                px[off + 1] = static_cast<uint8_t>((x + y * 5u) & 0xFFu);
                px[off + 2] = static_cast<uint8_t>((x * 7u + y * 2u) & 0xFFu);
                px[off + 3] = 255;
            }
        }
        auto buf = makeRgba8Buffer(px, w, h, rgbaStride);
        sony2fuji_bsh_diagnose_options opts{SONY2FUJI_BSH_DIAGNOSIS_VERSION, sizeof(opts), 1, 0};
        auto diagA = initDiag();
        auto diagB = initDiag();
        REQUIRE(sony2fuji_diagnose_image(&buf, &opts, &diagA) == SONY2FUJI_STATUS_OK);
        REQUIRE(sony2fuji_diagnose_image(&buf, &opts, &diagB) == SONY2FUJI_STATUS_OK);
        REQUIRE(diagA.sampled_pixels == uint64_t(w) * h);
        REQUIRE(std::memcmp(&diagA, &diagB, sizeof(diagA)) == 0);

        const uint64_t srcStride = static_cast<uint64_t>(w) * 12u + 16u;
        std::vector<uint8_t> fStorage(static_cast<size_t>(srcStride) * h, 0);
        for (uint32_t y = 0; y < h; ++y) {
            float* row = reinterpret_cast<float*>(fStorage.data() + static_cast<size_t>(y) * srcStride);
            for (uint32_t x = 0; x < w; ++x) {
                row[x * 3 + 0] = float((x * 13 + y) % 256) / 255.0f;
                row[x * 3 + 1] = float((x + y * 17) % 256) / 255.0f;
                row[x * 3 + 2] = float((x * 5 + y * 11) % 256) / 255.0f;
            }
        }
        auto enc16 = sony2fuji::encodeRgba16BufferFromFloatRgb(
            reinterpret_cast<const float*>(fStorage.data()), w, h, srcStride, true);
        REQUIRE(enc16.data != nullptr && enc16.width == w && enc16.height == h);
        const uint8_t* outBytes = static_cast<const uint8_t*>(enc16.data);
        const uint32_t tx = 319, ty = 255;
        const float* lastSrcRow = reinterpret_cast<const float*>(fStorage.data() + static_cast<size_t>(ty) * srcStride);
        const float vr = lastSrcRow[tx * 3 + 0];
        const float expectedSrgb = vr <= 0.0031308f ? 12.92f * vr : 1.055f * std::pow(vr, 1.0f / 2.4f) - 0.055f;
        const uint16_t expected16 = static_cast<uint16_t>(expectedSrgb * 65535.0f + 0.5f);
        const size_t outOff = static_cast<size_t>(ty) * enc16.strideBytes + tx * 8u;
        const uint16_t got16 = static_cast<uint16_t>(outBytes[outOff]) | (static_cast<uint16_t>(outBytes[outOff + 1]) << 8);
        REQUIRE(std::abs(int(got16) - int(expected16)) <= 1);
    }

    if (runAgentScopesGuards() != 0 || runAgentScopesFixture() != 0 || runAgentProbeAndPolicyTests() != 0) {
        return 1;
    }

    std::cout << "bsh_diagnostics_tests passed\n";
    return 0;
}
