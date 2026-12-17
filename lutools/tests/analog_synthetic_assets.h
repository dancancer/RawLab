#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sony2fuji::test_analog {

namespace detail {

inline uint16_t floatToHalf(float f) noexcept {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    const uint32_t sign = (bits >> 16) & 0x8000u;
    int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = bits & 0x007FFFFFu;
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x00800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - exp);
        return static_cast<uint16_t>(sign | (mant >> shift));
    }
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7BFFu);
    return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

inline void writeBytes(std::ofstream& out, const void* data, size_t bytes) {
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(bytes));
}

template <typename T>
inline void writePod(std::ofstream& out, const T& value) {
    writeBytes(out, &value, sizeof(T));
}

inline void writeFixedString(std::ofstream& out, const std::string& s, size_t width) {
    std::vector<char> buf(width, '\0');
    const size_t n = std::min(s.size(), width > 0 ? width - 1 : 0);
    if (n > 0) std::memcpy(buf.data(), s.data(), n);
    writeBytes(out, buf.data(), width);
}

inline float srgbEncode(float x) noexcept {
    x = std::clamp(x, 0.0f, 1.0f);
    return x <= 0.0031308f ? (12.92f * x) : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
}

inline float linearToAcescctSynth(float x) noexcept {
    const float v = std::max(0.0f, x);
    if (v <= 0.0078125f) {
        return std::clamp(10.5402377416545f * v + 0.0729055341958355f, 0.0f, 1.0f);
    }
    return std::clamp((std::log2(v) + 9.72f) * (1.0f / 17.52f), 0.0f, 1.0f);
}

inline std::array<float, 3> sampleLut3DSynthNeutral(const std::vector<float>& lut, int n, float u) noexcept {
    const float f = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(n - 1);
    const int i0 = std::min(static_cast<int>(f), n - 1);
    const int i1 = std::min(i0 + 1, n - 1);
    const float t = f - static_cast<float>(i0);
    auto at = [&](int idx) -> std::array<float, 3> {
        const size_t off = (static_cast<size_t>(idx) * n * n + static_cast<size_t>(idx) * n + static_cast<size_t>(idx)) * 3u;
        return {lut[off + 0], lut[off + 1], lut[off + 2]};
    };
    const auto a = at(i0);
    const auto b = at(i1);
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

template <typename Fn>
inline std::vector<float> writeAnalyticLut3D(std::ofstream& out, int n, Fn&& fn) {
    const float inv = 1.0f / static_cast<float>(n - 1);
    std::vector<uint16_t> data(static_cast<size_t>(n) * n * n * 3u);
    std::vector<float> fdata(static_cast<size_t>(n) * n * n * 3u);
    size_t idx = 0;
    for (int bi = 0; bi < n; ++bi) {
        const float b = static_cast<float>(bi) * inv;
        for (int gi = 0; gi < n; ++gi) {
            const float g = static_cast<float>(gi) * inv;
            for (int ri = 0; ri < n; ++ri) {
                const float r = static_cast<float>(ri) * inv;
                float orv = r, ogv = g, obv = b;
                fn(r, g, b, orv, ogv, obv);
                const float cr = std::clamp(orv, 0.0f, 1.0f);
                const float cg = std::clamp(ogv, 0.0f, 1.0f);
                const float cb = std::clamp(obv, 0.0f, 1.0f);
                fdata[idx + 0] = cr;
                fdata[idx + 1] = cg;
                fdata[idx + 2] = cb;
                data[idx + 0] = floatToHalf(cr);
                data[idx + 1] = floatToHalf(cg);
                data[idx + 2] = floatToHalf(cb);
                idx += 3;
            }
        }
    }
    writeBytes(out, data.data(), data.size() * sizeof(uint16_t));
    return fdata;
}

inline uint32_t packDiffusionFlags(bool isFree, uint32_t sinceMajor) noexcept {
    return (isFree ? 0x80000000u : 0u) | ((sinceMajor & 0x7Fu) << 24);
}

inline uint32_t packStockFlags(bool useC2C, bool isBw, bool isReversal, bool isFree, bool unbackedHal, uint32_t sinceMajor) noexcept {
    uint32_t f = 0u;
    if (useC2C) f |= 1u;
    if (isBw) f |= 2u;
    if (isReversal) f |= 4u;
    if (isFree) f |= 8u;
    if (unbackedHal) f |= 16u;
    f |= (sinceMajor & 0xFFu) << 8;
    return f;
}

inline bool writeSyntheticDiffusionCatalog(const std::filesystem::path& path) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    struct DiffSpec {
        const char* family;
        const char* preset;
        uint32_t scaleCount;
        bool isFree;
        uint32_t sinceMajor;
        float sigma[4];
        float weight[4][3];
    };
    const DiffSpec presets[] = {
        {
            "Synthetic Diffusion", "Light", 2u, true, 1u,
            {3.0f, 10.0f, 0.0f, 0.0f},
            {{0.20f, 0.20f, 0.20f}, {0.14f, 0.14f, 0.14f}, {0, 0, 0}, {0, 0, 0}}
        },
        {
            "Synthetic Diffusion", "Medium", 3u, false, 1u,
            {3.5f, 12.0f, 24.0f, 0.0f},
            {{0.22f, 0.22f, 0.22f}, {0.18f, 0.18f, 0.18f}, {0.12f, 0.12f, 0.12f}, {0, 0, 0}}
        },
        {
            "Synthetic Diffusion", "Wide", 3u, true, 1u,
            {3.0f, 10.0f, 18.0f, 0.0f},
            {{0.24f, 0.24f, 0.24f}, {0.20f, 0.20f, 0.20f}, {0.16f, 0.16f, 0.16f}, {0, 0, 0}}
        },
        {
            "Synthetic Diffusion", "Major2", 2u, false, 2u,
            {3.0f, 10.0f, 0.0f, 0.0f},
            {{0.22f, 0.22f, 0.22f}, {0.16f, 0.16f, 0.16f}, {0, 0, 0}, {0, 0, 0}}
        },
        {
            "Shadow-Retaining Mist", "Light 1/4", 2u, true, 1u,
            {3.4f, 10.5f, 0.0f, 0.0f},
            {{0.045f, 0.044f, 0.042f}, {0.065f, 0.064f, 0.061f}, {0, 0, 0}, {0, 0, 0}}
        },
    };

    const char magic[4] = {'R', 'O', 'P', 'T'};
    writeBytes(out, magic, 4);
    writePod<uint32_t>(out, 3u);
    writePod<uint32_t>(out, static_cast<uint32_t>(sizeof(presets) / sizeof(presets[0])));
    writePod<uint32_t>(out, 0u);

    for (const auto& p : presets) {
        writeFixedString(out, p.family, 48);
        writeFixedString(out, p.preset, 32);
        writePod<uint32_t>(out, p.scaleCount);
        writePod<uint32_t>(out, packDiffusionFlags(p.isFree, p.sinceMajor));
        writeBytes(out, p.sigma, sizeof(p.sigma));
        writeBytes(out, p.weight, sizeof(p.weight));
    }
    return static_cast<bool>(out);
}

inline bool writeSyntheticFilmPack(const std::filesystem::path& path) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;

    struct StockSpec {
        const char* name;
        const char* displayName;
        const char* system;
        const char* defaultPrint;
        uint32_t lutIndex;
        bool useC2C;
        bool isBw;
        bool isReversal;
        bool isFree;
        bool unbackedHal;
        uint32_t sinceMajor;
        float baseEv;
        float nativeIso;
        float grainFactor;
        float halDefaultAmount;
        float halDefaultAmber;
    };
    const StockSpec stocks[] = {
        {"Synthetic Neg 160",   "Synthetic Neg 160",    "C-41", "Synthetic Print", 0u, true,  false, false, true,  false, 1u, 0.0f, 160.0f,  0.85f, 0.65f, 0.26f},
        {"Synthetic Neg 400",   "Synthetic Neg 400",    "C-41", "Synthetic Print", 0u, false, false, false, false, false, 1u, 0.0f, 400.0f,  1.00f, 0.65f, 0.26f},
        {"Synthetic Neg 800",   "800T Halation-Free",   "C-41", "Synthetic Print", 1u, false, false, false, false, true,  2u, 0.0f, 800.0f,  1.25f, 1.35f, 0.22f},
        {"Synthetic BW 100",    "Synthetic BW 100",     "B&W",  "Synthetic Print", 2u, false, true,  false, true,  false, 1u, 0.0f, 100.0f,  0.75f, 0.50f, 0.00f},
        {"Synthetic BW 400",    "Synthetic BW 400",     "B&W",  "Synthetic Print", 2u, false, true,  false, true,  false, 1u, 0.0f, 400.0f,  1.05f, 0.50f, 0.00f},
        {"Synthetic BW 1600",   "Synthetic BW 1600",    "B&W",  "Synthetic Print", 2u, false, true,  false, true,  false, 1u, 0.0f, 1600.0f, 1.35f, 0.50f, 0.00f},
        {"Synthetic Slide 100", "Synthetic Slide 100",  "E-6",  "Synthetic Print", 3u, false, false, true,  true,  false, 1u, 0.0f, 100.0f,  0.80f, 0.65f, 0.26f},
        {"Synthetic RealDye 400", "Synthetic RealDye 400", "C-41", "Synthetic Print", 4u, false, false, false, true, false, 1u, 0.0f, 400.0f, 1.00f, 0.65f, 0.26f},
    };

    constexpr uint32_t kLutSize = 9u;
    constexpr uint32_t kUniqueStockLuts = 5u;
    constexpr uint32_t kPrintCount = 2u;
    constexpr uint32_t kPackFlagsLinearSrgb = 1u | 2u; // PrintLinearSrgb | ExtSpatialGrain

    const char magic[4] = {'R', 'F', 'L', 'M'};
    writeBytes(out, magic, 4);
    writePod<uint32_t>(out, 4u);
    writePod<uint32_t>(out, static_cast<uint32_t>(sizeof(stocks) / sizeof(stocks[0])));
    writePod<uint32_t>(out, kUniqueStockLuts);
    writePod<uint32_t>(out, kPrintCount);
    writePod<uint32_t>(out, kLutSize);
    writePod<uint32_t>(out, kPackFlagsLinearSrgb);

    for (const auto& s : stocks) {
        writeFixedString(out, s.name, 48);
        writeFixedString(out, s.displayName, 48);
        writeFixedString(out, s.system, 32);
        writeFixedString(out, s.defaultPrint, 32);
        writePod<uint32_t>(out, s.lutIndex);
        writePod<uint32_t>(out, packStockFlags(s.useC2C, s.isBw, s.isReversal, s.isFree, s.unbackedHal, s.sinceMajor));
        writePod<float>(out, s.baseEv);
        writePod<float>(out, s.nativeIso);
        writePod<float>(out, s.grainFactor);
        writePod<float>(out, s.halDefaultAmount);
        writePod<float>(out, s.halDefaultAmber);
    }

    std::vector<std::vector<float>> stockLuts(kUniqueStockLuts);
    // Stock LUT 0: analytic warm negative S-curve
    stockLuts[0] = writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto sc = [](float x) { return x * x * (3.0f - 2.0f * x); };
        orv = std::clamp(sc(r) * 0.96f + 0.03f, 0.0f, 1.0f);
        ogv = std::clamp(sc(g) * 0.94f + 0.02f, 0.0f, 1.0f);
        obv = std::clamp(sc(b) * 0.90f + 0.01f, 0.0f, 1.0f);
    });
    // Stock LUT 1: analytic cool negative S-curve
    stockLuts[1] = writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto sc = [](float x) { return x * x * (3.0f - 2.0f * x); };
        orv = std::clamp(sc(r) * 0.90f + 0.01f, 0.0f, 1.0f);
        ogv = std::clamp(sc(g) * 0.95f + 0.02f, 0.0f, 1.0f);
        obv = std::clamp(sc(b) * 0.97f + 0.03f, 0.0f, 1.0f);
    });
    // Stock LUT 2: analytic monochrome luma curve (strictly achromatic R == G == B)
    stockLuts[2] = writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        const float c = y * y * (3.0f - 2.0f * y);
        orv = ogv = obv = c;
    });
    // Stock LUT 3: analytic high-contrast reversal curve
    stockLuts[3] = writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto rc = [](float x) {
            const float s = x * x * (3.0f - 2.0f * x);
            return s * s * (3.0f - 2.0f * s);
        };
        orv = rc(r);
        ogv = rc(g);
        obv = rc(b);
    });
    // Stock LUT 4: realistic asymmetric D_min + off-diagonal dye crosstalk + dual-slope H&D curve
    // (mirrors real C-41 stocks with asymmetric R/G/B D_min, non-0.479 cMid, and inter-channel dye coupling)
    stockLuts[4] = writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto acctToLogE = [](float u) noexcept -> float {
            float lin = 0.0f;
            if (u <= 0.155251141552511f) {
                lin = std::max(0.0f, (u - 0.0729055341958355f) / 10.5402377416545f);
            } else {
                lin = std::exp2(u * 17.52f - 9.72f);
            }
            return std::log10(std::max(lin, 1e-5f) / 0.18f);
        };
        auto hd = [](float le, float dMin, float dMid, float gSh, float gHi) noexcept -> float {
            const float t = std::clamp((le + 0.5f) / 1.0f, 0.0f, 1.0f);
            const float w = t * t * (3.0f - 2.0f * t);
            const float g = gSh + (gHi - gSh) * w;
            // Soft toe above dMin + soft shoulder near 0.96
            const float raw = dMid + (g / 2.40f) * le;
            const float toe = dMin + std::log1p(std::exp(18.0f * (raw - dMin))) / 18.0f;
            return std::clamp(toe - 0.08f * std::max(0.0f, toe - 0.86f), dMin, 0.97f);
        };
        const float leR = acctToLogE(r);
        const float leG = acctToLogE(g);
        const float leB = acctToLogE(b);
        // Raw coupler-modulated density channels (asymmetric D_min & non-0.479 cMid)
        const float dr0 = hd(leR, 0.194f, 0.525f, 0.62f, 0.78f);
        const float dg0 = hd(leG, 0.090f, 0.445f, 0.66f, 0.82f);
        const float db0 = hd(leB, 0.167f, 0.505f, 0.64f, 0.80f);
        // Subtle inter-channel dye/coupler crosstalk preserving exact neutral gray
        const float mean0 = (dr0 + dg0 + db0) * (1.0f / 3.0f);
        orv = std::clamp(dr0 + 0.07f * (dg0 - mean0) - 0.03f * (db0 - mean0), 0.0f, 1.0f);
        ogv = std::clamp(dg0 - 0.04f * (dr0 - mean0) + 0.05f * (db0 - mean0), 0.0f, 1.0f);
        obv = std::clamp(db0 + 0.03f * (dr0 - mean0) + 0.06f * (dg0 - mean0), 0.0f, 1.0f);
    });

    // 2 Print LUTs (linear sRGB output; neutral per-channel monotonic curves so monochrome remains strictly achromatic)
    writeFixedString(out, "Synthetic Print", 32);
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto pr = [](float x) { return std::clamp(0.02f + 0.96f * std::pow(x, 0.95f), 0.0f, 1.0f); };
        orv = pr(r);
        ogv = pr(g);
        obv = pr(b);
    });
    writeFixedString(out, "Synthetic Alt Print", 32);
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto pr = [](float x) { return std::clamp(0.04f + 0.92f * std::pow(x, 1.05f), 0.0f, 1.0f); };
        orv = pr(r);
        ogv = pr(g);
        obv = pr(b);
    });

    // EXT1 v1 trailer (A2 u'v' tables + spatial MTF/Halation/DIR/RAW WB, A3 negative scan, A4 grain curves)
    const char extMagic[4] = {'E', 'X', 'T', '1'};
    constexpr uint32_t kUvGridN = 16u;
    constexpr uint32_t kUvTableCount = 2u; // 0 = color emulsion, 1 = panchromatic B&W
    constexpr float kUvScaleMax = 32.0f;
    constexpr float kGrainAnchor = 0.00705f;
    writeBytes(out, extMagic, 4);
    writePod<uint32_t>(out, 1u); // ext_ver
    writePod<uint32_t>(out, kUvGridN);
    writePod<uint32_t>(out, kUvTableCount);
    writePod<float>(out, kUvScaleMax);
    writePod<float>(out, kGrainAnchor);

    {
        // Table 0: smooth XYZ->Rec.2020 chromaticity table with subtle emulsion tilt away from D65 (float16)
        std::vector<uint16_t> uvColor(static_cast<size_t>(kUvGridN) * kUvGridN * 3u, 0u);
        std::vector<uint16_t> uvMono(static_cast<size_t>(kUvGridN) * kUvGridN * 3u, 0u);
        for (uint32_t iy = 0; iy < kUvGridN; ++iy) {
            const float v = 0.65f * static_cast<float>(iy) / static_cast<float>(kUvGridN - 1u);
            const float vSafe = std::max(v, 0.05f);
            for (uint32_t ix = 0; ix < kUvGridN; ++ix) {
                const float u = 0.65f * static_cast<float>(ix) / static_cast<float>(kUvGridN - 1u);
                const float X = (9.0f * u) / (4.0f * vSafe);
                const float Y = 1.0f;
                const float Z = std::max(0.0f, (12.0f - 3.0f * u - 20.0f * vSafe) / (4.0f * vSafe));
                float r = std::max(0.0f,  1.7166512f * X - 0.3556708f * Y - 0.2533663f * Z);
                float g = std::max(0.0f, -0.6666844f * X + 1.6164812f * Y + 0.0157685f * Z);
                float b = std::max(0.0f,  0.0176399f * X - 0.0427706f * Y + 0.9421031f * Z);
                const float du = u - 0.19783001f;
                r = std::clamp(r * std::clamp(1.0f + 0.12f * du, 0.85f, 1.15f), 0.0f, kUvScaleMax);
                g = std::clamp(g, 0.0f, kUvScaleMax);
                b = std::clamp(b * std::clamp(1.0f - 0.10f * du, 0.85f, 1.15f), 0.0f, kUvScaleMax);
                const size_t idx = (static_cast<size_t>(iy) * kUvGridN + ix) * 3u;
                uvColor[idx + 0] = floatToHalf(r);
                uvColor[idx + 1] = floatToHalf(g);
                uvColor[idx + 2] = floatToHalf(b);
                const uint16_t monoOne = floatToHalf(1.0f);
                uvMono[idx + 0] = monoOne;
                uvMono[idx + 1] = monoOne;
                uvMono[idx + 2] = monoOne;
            }
        }
        writeBytes(out, uvColor.data(), uvColor.size() * sizeof(uint16_t));
        writeBytes(out, uvMono.data(), uvMono.size() * sizeof(uint16_t));
    }

    for (const auto& s : stocks) {
        const bool isFallbackStock = (std::string(s.name) == "Synthetic Neg 160");
        const uint32_t uvIdx = isFallbackStock ? 0xFFFFFFFFu : (s.isBw ? 1u : 0u);
        writePod<uint32_t>(out, uvIdx);
        std::array<float, 256> f{};
        if (isFallbackStock) {
            // Deliberately keep Synthetic Neg 160 as an A4-only fallback stock (!hasUvTable, !mtf, !hasExtHal, !dir, !hasExtScan)
            f[7] = 1.0f;  // hal_weights_r[0]
            f[10] = 1.0f; // hal_sigma_g_mul
            f[17] = 1.0f; // dir_interlayer[0]
        } else {
            // A2 optical MTF (mm), emulsion halation (mm), DIR inhibition, and RAW shooting WB mired slope
            if (s.isBw) {
                f[0] = 0.0038f; f[1] = 0.0038f; f[2] = 0.0038f;
            } else {
                f[0] = 0.0056f; f[1] = 0.0042f; f[2] = 0.0028f;
            }
            f[3] = 0.36f; // mtf_strength
            if (s.unbackedHal) {
                f[4] = 0.080f; f[5] = 0.240f; f[6] = 0.620f;
            } else {
                f[4] = 0.055f; f[5] = 0.165f; f[6] = 0.420f;
            }
            f[7] = 0.50f; f[8] = 0.34f; f[9] = 0.16f;
            f[10] = 1.58f;
            const float gRatio = s.isBw ? 0.0f : s.halDefaultAmber;
            f[11] = gRatio; f[12] = gRatio; f[13] = gRatio;
            f[14] = s.isBw ? 0.0f : 0.06f;
            f[15] = (s.isBw || s.isReversal) ? 0.0f : 0.16f;
            f[16] = 0.055f;
            f[17] = 0.76f; f[18] = 0.16f; f[19] = 0.08f;
            if (!s.isBw) {
                f[74] = 0.22f; f[75] = 0.0f; f[76] = 0.03f;
            }
        }
        // A4 grain metadata & 16-knot RGB density curves
        f[20] = 9.0f * s.grainFactor;
        f[21] = s.isBw ? 1.0f : 0.92f;
        f[22] = s.isBw ? 1.0f : 0.94f;
        f[23] = s.isBw ? 1.0f : 1.28f;
        f[24] = s.isBw ? 0.28f : 0.24f;
        f[25] = s.isBw ? 0.0f : (s.isReversal ? 0.34f : 0.38f);
        for (int c = 0; c < 3; ++c) {
            for (int k = 0; k < 16; ++k) {
                const float d = static_cast<float>(k) / 15.0f;
                if (s.isReversal) {
                    const float e = 0.75f + 0.45f * std::exp(-std::pow((d - 0.38f) / 0.28f, 2.0f)) -
                                    0.62f * std::pow(std::clamp((d - 0.58f) / 0.42f, 0.0f, 1.0f), 1.3f);
                    f[26 + c * 16 + k] = std::clamp(e, 0.08f, 1.45f);
                } else if (s.isBw) {
                    const float e = 0.78f + 0.38f * std::exp(-std::pow((d - 0.42f) / 0.32f, 2.0f)) -
                                    0.24f * std::clamp((d - 0.65f) / 0.35f, 0.0f, 1.0f);
                    f[26 + c * 16 + k] = std::clamp(e, 0.50f, 1.35f);
                } else {
                    const float e = 0.92f + 0.36f * std::exp(-std::pow((d - 0.28f) / 0.24f, 2.0f)) -
                                    0.34f * std::pow(std::clamp((d - 0.52f) / 0.48f, 0.0f, 1.0f), 1.15f);
                    f[26 + c * 16 + k] = std::clamp(e, 0.45f, 1.50f);
                }
            }
        }
        // A3 negative-scan spectra & dual-slope Cineon calibration in f[77..255].
        // Deliberately leave "Synthetic Neg 160" (useC2C=true) zeroed so tests cover the A4-only !hasExtScan fallback!
        if (std::string(s.name) != "Synthetic Neg 160") {
            for (int i = 0; i < 41; ++i) {
                const float lam = 380.0f + 10.0f * static_cast<float>(i);
                if (s.isBw) {
                    f[77 + i] = 0.14f;
                    f[118 + i] = 1.0f;
                    f[159 + i] = 1.0f;
                    f[200 + i] = 1.0f;
                } else {
                    // Realistic non-diagonal Kodak-like dye spectra with secondary absorption tails
                    const auto gauss = [](float x, float mu, float sig) noexcept {
                        const float z = (x - mu) / sig;
                        return std::exp(-0.5f * z * z);
                    };
                    f[77 + i] = 0.22f + 0.56f * gauss(lam, 450.0f, 46.0f) + 0.16f * gauss(lam, 525.0f, 38.0f);
                    f[118 + i] = 0.96f * gauss(lam, 445.0f, 34.0f) + 0.14f * gauss(lam, 515.0f, 32.0f);
                    f[159 + i] = 0.96f * gauss(lam, 545.0f, 34.0f) + 0.24f * gauss(lam, 440.0f, 36.0f) + 0.08f * gauss(lam, 625.0f, 30.0f);
                    f[200 + i] = 0.95f * gauss(lam, 655.0f, 38.0f) + 0.22f * gauss(lam, 540.0f, 40.0f) + 0.12f * gauss(lam, 445.0f, 35.0f);
                }
            }
            const float gDye = s.isBw ? 0.55f : 0.85f;
            f[241] = gDye; f[242] = gDye; f[243] = gDye;

            const auto& lut = stockLuts[s.lutIndex];
            auto atNeutral = [&](float x) {
                return sampleLut3DSynthNeutral(lut, static_cast<int>(kLutSize), linearToAcescctSynth(x));
            };
            const auto cMid = atNeutral(0.18f);
            const auto c000 = atNeutral(0.0f);
            const auto c001 = atNeutral(0.001f);
            const auto c002 = atNeutral(0.002f);
            const auto c005 = atNeutral(0.005f);
            const auto c020 = atNeutral(0.020f);
            const auto c040 = atNeutral(0.040f);
            const auto c090 = atNeutral(0.090f);
            const auto c360 = atNeutral(0.360f);
            const auto c590 = atNeutral(0.590f);
            const auto c900 = atNeutral(0.900f);

            const double uSh[2] = {std::log10(0.04 / 0.18), std::log10(0.09 / 0.18)};
            const double wSh[2] = {1.0, 1.4};
            const double denSh = wSh[0] * uSh[0] * uSh[0] + wSh[1] * uSh[1] * uSh[1];
            const double uHi[3] = {std::log10(0.36 / 0.18), std::log10(0.59 / 0.18), std::log10(0.90 / 0.18)};
            const double wHi[3] = {1.2, 1.3, 1.0};
            const double denHi = wHi[0] * uHi[0] * uHi[0] + wHi[1] * uHi[1] * uHi[1] + wHi[2] * uHi[2] * uHi[2];

            for (int k = 0; k < 3; ++k) {
                const float rawBlk = std::max({c000[k], c001[k], c002[k], c005[k]});
                const float blk = s.isBw ? rawBlk : std::min(rawBlk, std::max(c000[k], c020[k] - 0.025f));
                const double slopeSh = (wSh[0] * uSh[0] * (c040[k] - cMid[k]) +
                                        wSh[1] * uSh[1] * (c090[k] - cMid[k])) / denSh;
                const double slopeHi = (wHi[0] * uHi[0] * (c360[k] - cMid[k]) +
                                        wHi[1] * uHi[1] * (c590[k] - cMid[k]) +
                                        wHi[2] * uHi[2] * (c900[k] - cMid[k])) / denHi;
                f[244 + k] = static_cast<float>(std::clamp(slopeSh * 2.40, 0.25, 2.20));
                f[247 + k] = static_cast<float>(std::clamp(slopeHi * 2.40, 0.25, 2.20));
                f[250 + k] = cMid[k];
                f[253 + k] = blk;
            }
        }
        writeBytes(out, f.data(), f.size() * sizeof(float));
    }

    return static_cast<bool>(out);
}

} // namespace detail

class ScopedSyntheticAnalogAssets {
public:
    explicit ScopedSyntheticAnalogAssets(bool activateImmediately = true) {
        static std::atomic<uint64_t> seq{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto id = seq.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rawlab-synth-analog-" + std::to_string(stamp) + "-" + std::to_string(id));
        std::filesystem::create_directories(dir_);
        const bool okDiff = detail::writeSyntheticDiffusionCatalog(dir_ / "diffusion_catalog.roptics");
        const bool okFilm = detail::writeSyntheticFilmPack(dir_ / "film_pack_v4.rfilm");
        ready_ = okDiff && okFilm;
        if (ready_ && activateImmediately) {
            setDirStatus_ = sony2fuji_analog_set_assets_dir(dir_.string().c_str());
        }
    }

    ~ScopedSyntheticAnalogAssets() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    ScopedSyntheticAnalogAssets(const ScopedSyntheticAnalogAssets&) = delete;
    ScopedSyntheticAnalogAssets& operator=(const ScopedSyntheticAnalogAssets&) = delete;

    bool filesWritten() const noexcept { return ready_; }
    int32_t setDirStatus() const noexcept { return setDirStatus_; }
    const std::filesystem::path& dir() const noexcept { return dir_; }

private:
    std::filesystem::path dir_;
    bool ready_ = false;
    int32_t setDirStatus_ = RAWLAB_ANALOG_UNAVAILABLE;
};

} // namespace sony2fuji::test_analog
