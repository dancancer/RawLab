#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <algorithm>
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

template <typename Fn>
inline void writeAnalyticLut3D(std::ofstream& out, int n, Fn&& fn) {
    const float inv = 1.0f / static_cast<float>(n - 1);
    std::vector<uint16_t> data(static_cast<size_t>(n) * n * n * 3u);
    size_t idx = 0;
    for (int bi = 0; bi < n; ++bi) {
        const float b = static_cast<float>(bi) * inv;
        for (int gi = 0; gi < n; ++gi) {
            const float g = static_cast<float>(gi) * inv;
            for (int ri = 0; ri < n; ++ri) {
                const float r = static_cast<float>(ri) * inv;
                float orv = r, ogv = g, obv = b;
                fn(r, g, b, orv, ogv, obv);
                data[idx++] = floatToHalf(std::clamp(orv, 0.0f, 1.0f));
                data[idx++] = floatToHalf(std::clamp(ogv, 0.0f, 1.0f));
                data[idx++] = floatToHalf(std::clamp(obv, 0.0f, 1.0f));
            }
        }
    }
    writeBytes(out, data.data(), data.size() * sizeof(uint16_t));
}

inline uint32_t packDiffusionFlags(bool isFree, uint32_t sinceMajor) noexcept {
    return (isFree ? 0x80000000u : 0u) | ((sinceMajor & 0x7Fu) << 24);
}

inline uint32_t packStockFlags(bool useC2C, bool isBw, bool isReversal, bool isFree, uint32_t sinceMajor) noexcept {
    uint32_t f = 0u;
    if (useC2C) f |= 1u;
    if (isBw) f |= 2u;
    if (isReversal) f |= 4u;
    if (isFree) f |= 8u;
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
    };

    const char magic[4] = {'R', 'O', 'P', 'T'};
    writeBytes(out, magic, 4);
    writePod<uint32_t>(out, 2u);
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
        const char* system;
        const char* defaultPrint;
        uint32_t lutIndex;
        bool useC2C;
        bool isBw;
        bool isReversal;
        bool isFree;
        uint32_t sinceMajor;
        float baseEv;
        float nativeIso;
        float grainFactor;
    };
    const StockSpec stocks[] = {
        {"Synthetic Neg 160",   "C-41", "Synthetic Print", 0u, true,  false, false, true,  1u, 0.0f, 160.0f,  0.85f},
        {"Synthetic Neg 400",   "C-41", "Synthetic Print", 0u, false, false, false, false, 1u, 0.0f, 400.0f,  1.00f},
        {"Synthetic Neg 800",   "C-41", "Synthetic Print", 1u, false, false, false, false, 2u, 0.0f, 800.0f,  1.25f},
        {"Synthetic BW 100",    "B&W",  "Synthetic Print", 2u, false, true,  false, true,  1u, 0.0f, 100.0f,  0.75f},
        {"Synthetic BW 400",    "B&W",  "Synthetic Print", 2u, false, true,  false, true,  1u, 0.0f, 400.0f,  1.05f},
        {"Synthetic BW 1600",   "B&W",  "Synthetic Print", 2u, false, true,  false, true,  1u, 0.0f, 1600.0f, 1.35f},
        {"Synthetic Slide 100", "E-6",  "Synthetic Print", 3u, false, false, true,  true,  1u, 0.0f, 100.0f,  0.80f},
    };

    constexpr uint32_t kLutSize = 9u;
    constexpr uint32_t kUniqueStockLuts = 4u;
    constexpr uint32_t kLabCount = 6u;
    constexpr uint32_t kPrintCount = 2u;

    const char magic[4] = {'R', 'F', 'L', 'M'};
    writeBytes(out, magic, 4);
    writePod<uint32_t>(out, 3u);
    writePod<uint32_t>(out, static_cast<uint32_t>(sizeof(stocks) / sizeof(stocks[0])));
    writePod<uint32_t>(out, kUniqueStockLuts);
    writePod<uint32_t>(out, kLabCount);
    writePod<uint32_t>(out, kPrintCount);
    writePod<uint32_t>(out, kLutSize);

    // cctToCineon: gentle analytic monotonic scaling
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        orv = 0.08f + 0.84f * r;
        ogv = 0.08f + 0.84f * g;
        obv = 0.08f + 0.84f * b;
    });
    // colorspaceRec709: analytic sRGB gamma encoding
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        orv = srgbEncode(r);
        ogv = srgbEncode(g);
        obv = srgbEncode(b);
    });

    for (const auto& s : stocks) {
        writeFixedString(out, s.name, 48);
        writeFixedString(out, s.system, 32);
        writeFixedString(out, s.defaultPrint, 32);
        writePod<uint32_t>(out, s.lutIndex);
        writePod<uint32_t>(out, packStockFlags(s.useC2C, s.isBw, s.isReversal, s.isFree, s.sinceMajor));
        writePod<float>(out, s.baseEv);
        writePod<float>(out, s.nativeIso);
        writePod<float>(out, s.grainFactor);
    }

    // Stock LUT 0: analytic warm negative S-curve
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto sc = [](float x) { return x * x * (3.0f - 2.0f * x); };
        orv = std::clamp(sc(r) * 0.96f + 0.03f, 0.0f, 1.0f);
        ogv = std::clamp(sc(g) * 0.94f + 0.02f, 0.0f, 1.0f);
        obv = std::clamp(sc(b) * 0.90f + 0.01f, 0.0f, 1.0f);
    });
    // Stock LUT 1: analytic cool negative S-curve
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto sc = [](float x) { return x * x * (3.0f - 2.0f * x); };
        orv = std::clamp(sc(r) * 0.90f + 0.01f, 0.0f, 1.0f);
        ogv = std::clamp(sc(g) * 0.95f + 0.02f, 0.0f, 1.0f);
        obv = std::clamp(sc(b) * 0.97f + 0.03f, 0.0f, 1.0f);
    });
    // Stock LUT 2: analytic monochrome luma curve (strictly achromatic R == G == B)
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        const float c = y * y * (3.0f - 2.0f * y);
        orv = ogv = obv = c;
    });
    // Stock LUT 3: analytic high-contrast reversal curve
    writeAnalyticLut3D(out, static_cast<int>(kLutSize), [](float r, float g, float b, float& orv, float& ogv, float& obv) {
        auto rc = [](float x) {
            const float s = x * x * (3.0f - 2.0f * x);
            return s * s * (3.0f - 2.0f * s);
        };
        orv = rc(r);
        ogv = rc(g);
        obv = rc(b);
    });

    // 6 Lab LUTs: vibrance, devibrance, density_add_V2, density_subtract, separation_add, separation_subtract
    struct LabSpec {
        const char* name;
        int kind;
    };
    const LabSpec labs[] = {
        {"vibrance", 0},
        {"devibrance", 1},
        {"density_add_V2", 2},
        {"density_subtract", 3},
        {"separation_add", 4},
        {"separation_subtract", 5},
    };
    for (const auto& l : labs) {
        writeFixedString(out, l.name, 32);
        writeAnalyticLut3D(out, static_cast<int>(kLutSize), [kind = l.kind](float r, float g, float b, float& orv, float& ogv, float& obv) {
            const float avg = (r + g + b) / 3.0f;
            if (kind == 0) {
                orv = avg + (r - avg) * 1.25f;
                ogv = avg + (g - avg) * 1.25f;
                obv = avg + (b - avg) * 1.25f;
            } else if (kind == 1) {
                orv = avg + (r - avg) * 0.75f;
                ogv = avg + (g - avg) * 0.75f;
                obv = avg + (b - avg) * 0.75f;
            } else if (kind == 2) {
                orv = std::pow(r, 1.15f);
                ogv = std::pow(g, 1.15f);
                obv = std::pow(b, 1.15f);
            } else if (kind == 3) {
                orv = std::pow(r, 0.85f);
                ogv = std::pow(g, 0.85f);
                obv = std::pow(b, 0.85f);
            } else if (kind == 4) {
                orv = r * 1.05f - g * 0.03f;
                ogv = g * 1.05f - b * 0.03f;
                obv = b * 1.05f - r * 0.03f;
            } else {
                orv = r * 0.94f + avg * 0.06f;
                ogv = g * 0.94f + avg * 0.06f;
                obv = b * 0.94f + avg * 0.06f;
            }
        });
    }

    // 2 Print LUTs (neutral per-channel monotonic curves so monochrome remains strictly achromatic)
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
        const bool okFilm = detail::writeSyntheticFilmPack(dir_ / "film_pack_v3.rfilm");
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
