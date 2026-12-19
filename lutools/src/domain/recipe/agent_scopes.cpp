#include "domain/recipe/agent_scopes.h"
#include "domain/recipe/agent_policy.generated.h"
#include "domain/recipe/bsh_diagnostics.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace sony2fuji {
namespace {

// 肤色候选门限：探针样本必须先落在这里才会被当成肤色锚点。
constexpr double kSkinGateHueMin = 10.0;
constexpr double kSkinGateHueMax = 48.0;
constexpr double kSkinGateSatMin = 12.0;
constexpr double kSkinGateSatMax = 68.0;
constexpr double kSkinGateBrightnessMin = 25.0;

// 橙色 HSL 通道兜底：覆盖率太低或平均色相偏出肤色带时不算检出。
constexpr double kOrangeCoverageMinPct = 2.0;
constexpr double kOrangeHueMin = 12.0;
constexpr double kOrangeHueMax = 45.0;

// 肤色目标窗口：色相、饱和度、HSB 亮度三项同时满足才算在窗口内。
constexpr double kSkinWindowHueMin = 16.0;
constexpr double kSkinWindowHueMax = 38.0;
constexpr double kSkinWindowSatMin = 18.0;
constexpr double kSkinWindowSatMax = 48.0;
constexpr double kSkinWindowBrightnessMin = 42.0;
constexpr double kSkinWindowBrightnessMax = 78.0;

// Rec.709 亮度系数（0.2126/0.7152/0.0722）放大一万倍的整数形式。直方图用整数运算，
// 浮点下 x.5 常被算成 x.4999…，且 arm64 可能收缩成 FMA 而 x64 不会，两端会差 1。
constexpr uint64_t kLumaR1e4 = 2126;
constexpr uint64_t kLumaG1e4 = 7152;
constexpr uint64_t kLumaB1e4 = 722;
constexpr uint64_t kLumaScale = 10000;

// 与 bsh_diagnostics.cpp 的 roundN 相同：先放大再按 IEEE 默认的银行家舍入取整。
// 诊断结构里是 float，统一舍入后两端输出的十进制值完全一致。
double roundN(double value, int decimals) noexcept {
    double scale = 1.0;
    for (int i = 0; i < decimals; ++i) {
        scale *= 10.0;
    }
    const double rounded = std::nearbyint(value * scale) / scale;
    return rounded == 0.0 ? 0.0 : rounded;
}

bool within(double value, double lo, double hi) noexcept {
    return value >= lo && value <= hi;
}

struct SkinCandidate {
    double hueDeg = 0.0;
    double saturationPct = 0.0;
    double brightnessPct = 0.0;
    double luma = 0.0;
};

SkinCandidate roundedCandidate(double hue, double sat, double bright, double luma) noexcept {
    // 门限和窗口都按输出精度判断，保证 in_target_window 与对外的数值自洽。
    return {roundN(hue, 1), roundN(sat, 1), roundN(bright, 1), roundN(luma, 3)};
}

bool inSkinGate(const SkinCandidate& c) noexcept {
    return within(c.hueDeg, kSkinGateHueMin, kSkinGateHueMax) &&
        within(c.saturationPct, kSkinGateSatMin, kSkinGateSatMax) &&
        c.brightnessPct >= kSkinGateBrightnessMin;
}

bool inSkinWindow(const SkinCandidate& c) noexcept {
    return within(c.hueDeg, kSkinWindowHueMin, kSkinWindowHueMax) &&
        within(c.saturationPct, kSkinWindowSatMin, kSkinWindowSatMax) &&
        within(c.brightnessPct, kSkinWindowBrightnessMin, kSkinWindowBrightnessMax);
}

bool finiteAnchor(const sony2fuji_agent_anchor_sample& a) noexcept {
    return std::isfinite(a.hue_deg) && std::isfinite(a.saturation_pct) &&
        std::isfinite(a.brightness_pct) && std::isfinite(a.luma);
}

void writeSkin(
    sony2fuji_agent_scopes& out,
    sony2fuji_agent_skin_source source,
    int32_t anchorIndex,
    const SkinCandidate& c
) noexcept {
    out.skin_source = source;
    out.skin_anchor_index = anchorIndex;
    out.skin_detected = 1;
    out.skin_in_target_window = inSkinWindow(c) ? 1 : 0;
    out.skin_hue_deg = c.hueDeg;
    out.skin_saturation_pct = c.saturationPct;
    out.skin_lightness_pct = c.brightnessPct;
    out.skin_luma = c.luma;
}

} // namespace

RenderStatus deriveAgentScopes(
    const sony2fuji_bsh_diagnosis& diagnosis,
    const sony2fuji_agent_anchor_sample* anchors,
    uint32_t anchorCount,
    const uint32_t* rgbBins,
    sony2fuji_agent_scopes& out
) {
    if (anchorCount > 0 && anchors == nullptr) {
        return RenderStatus::InvalidArgument;
    }
    for (uint32_t i = 0; i < anchorCount; ++i) {
        const auto& a = anchors[i];
        if (a.reserved != 0 || (a.is_skin != 0 && a.is_skin != 1) || !finiteAnchor(a)) {
            return RenderStatus::InvalidArgument;
        }
    }
    const auto& orange = diagnosis.hsl_channels[SONY2FUJI_HSL_CHANNEL_ORANGE];
    const float diagValues[] = {
        diagnosis.white_blowout_pct, diagnosis.shadow_crush_pct, diagnosis.melting_saturation_pct,
        diagnosis.mean_luma_0_1, diagnosis.channel_clip_high_any_pct, orange.coverage_pct,
        orange.mean_hue_deg, orange.mean_sat_pct, orange.mean_brightness_pct,
    };
    for (const float v : diagValues) {
        if (!std::isfinite(v)) {
            return RenderStatus::InvalidArgument;
        }
    }

    const uint32_t preservedVersion = out.version;
    const uint32_t preservedSize = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.version = preservedVersion;
    out.struct_size = preservedSize;

    // 高光裁切与阴影裁切对称：都要求三通道同时触顶/触底，单通道触顶只作参考字段。
    out.highlight_clip_pct = roundN(diagnosis.white_blowout_pct, 2);
    out.shadow_clip_pct = roundN(diagnosis.shadow_crush_pct, 2);
    out.oversat_pct = roundN(diagnosis.melting_saturation_pct, 2);
    out.luma_mean = roundN(diagnosis.mean_luma_0_1, 4);
    out.channel_clip_high_any_pct = roundN(diagnosis.channel_clip_high_any_pct, 2);

    out.skin_source = SONY2FUJI_AGENT_SKIN_NONE;
    out.skin_anchor_index = -1;
    out.skin_in_target_window = 1;

    // 肤色锚点优先级：显式 skin 探针 > 落在肤色门限内的第一个普通探针 > 橙色 HSL 通道。
    bool found = false;
    for (uint32_t i = 0; i < anchorCount && !found; ++i) {
        const auto& a = anchors[i];
        if (a.is_skin == 1) {
            writeSkin(out, SONY2FUJI_AGENT_SKIN_EXPLICIT_ANCHOR, static_cast<int32_t>(i),
                roundedCandidate(a.hue_deg, a.saturation_pct, a.brightness_pct, a.luma));
            found = true;
        }
    }
    for (uint32_t i = 0; i < anchorCount && !found; ++i) {
        const auto& a = anchors[i];
        const auto c = roundedCandidate(a.hue_deg, a.saturation_pct, a.brightness_pct, a.luma);
        if (inSkinGate(c)) {
            writeSkin(out, SONY2FUJI_AGENT_SKIN_PROBE_SAMPLE, static_cast<int32_t>(i), c);
            found = true;
        }
    }
    if (!found && orange.active != 0 && roundN(orange.coverage_pct, 2) >= kOrangeCoverageMinPct) {
        // 橙色通道没有逐像素亮度，沿用其平均 HSB 亮度折算的 0..1 值作为 luma。
        const auto c = roundedCandidate(
            orange.mean_hue_deg, orange.mean_sat_pct, orange.mean_brightness_pct,
            static_cast<double>(orange.mean_brightness_pct) / 100.0);
        if (within(c.hueDeg, kOrangeHueMin, kOrangeHueMax)) {
            writeSkin(out, SONY2FUJI_AGENT_SKIN_ORANGE_HSL, -1, c);
        }
    }

    if (rgbBins != nullptr) {
        // 用核心通道直方图按 Rec.709 系数合成一条亮度直方图，逐项 0.5 进位为整数计数。
        // 三项各不超过 7152 × UINT32_MAX，和远小于 uint64 上限，不会溢出。
        out.histogram_bin_count = SONY2FUJI_AGENT_HISTOGRAM_BINS;
        constexpr uint64_t kMax = std::numeric_limits<uint32_t>::max();
        for (uint32_t i = 0; i < SONY2FUJI_AGENT_HISTOGRAM_BINS; ++i) {
            const uint64_t weighted = kLumaR1e4 * rgbBins[i] +
                kLumaG1e4 * rgbBins[SONY2FUJI_AGENT_HISTOGRAM_BINS + i] +
                kLumaB1e4 * rgbBins[2u * SONY2FUJI_AGENT_HISTOGRAM_BINS + i];
            out.histogram[i] = static_cast<uint32_t>(std::min(kMax, (weighted + kLumaScale / 2) / kLumaScale));
        }
    }
    return RenderStatus::Ok;
}

RenderStatus sampleAgentProbe(
    const PixelBufferView& view,
    float normX,
    float normY,
    int32_t isSkin,
    sony2fuji_agent_probe_result& out
) {
    if (isSkin != 0 && isSkin != 1) {
        return RenderStatus::InvalidArgument;
    }
    sony2fuji_bsh_sample_result bsh{};
    bsh.version = SONY2FUJI_BSH_SAMPLE_VERSION;
    bsh.struct_size = sizeof(bsh);
    double luma = 0.0;
    const RenderStatus st = sampleRegionBshBuffer(view, normX, normY, kAgentProbeRadiusNorm, bsh, &luma);
    if (st != RenderStatus::Ok) {
        return st;
    }

    const uint32_t preservedVersion = out.version;
    const uint32_t preservedSize = out.struct_size;
    std::memset(&out, 0, sizeof(out));
    out.version = preservedVersion;
    out.struct_size = preservedSize;
    out.sample_count = bsh.sample_count;
    out.nearest_hsl_channel = bsh.nearest_hsl_channel;
    out.rgb_8bit[0] = bsh.rgb_8bit[0];
    out.rgb_8bit[1] = bsh.rgb_8bit[1];
    out.rgb_8bit[2] = bsh.rgb_8bit[2];
    out.anchor.hue_deg = static_cast<double>(bsh.hsb[0]);
    out.anchor.saturation_pct = static_cast<double>(bsh.hsb[1]);
    out.anchor.brightness_pct = static_cast<double>(bsh.hsb[2]);
    out.anchor.luma = luma;
    out.anchor.is_skin = isSkin;
    out.anchor.reserved = 0;
    return RenderStatus::Ok;
}

} // namespace sony2fuji
