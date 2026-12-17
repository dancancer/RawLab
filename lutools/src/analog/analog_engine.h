#pragma once

#include "sony2fuji/ffi/analog_extension.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rawlab::analog {

constexpr int32_t kCurrentAnalogMajorVersion = 1;

inline constexpr uint32_t kFilmPackFlagPrintLinearSrgb = 1u << 0;
inline constexpr uint32_t kFilmPackFlagExtSpatialGrain = 1u << 1;

inline constexpr float kGrainPhysicalAnchor48um = 0.00705f;
inline constexpr float kScanGridMinNm = 380.0f;
inline constexpr float kScanGridStepNm = 10.0f;
inline constexpr int kScanGridCount = 41;

struct Vec3 {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

enum class EdgeMode : uint8_t {
    Mirrored = 0,
    Repeated = 1,
    Vignette = 2
};

struct DiffusionRecord {
    std::string family;
    std::string preset;
    uint32_t scaleCount = 0;
    uint32_t flags = 0;
    bool isFree = false;
    uint32_t sinceMajor = 1;
    std::array<float, 4> sigma{};
    std::array<std::array<float, 3>, 4> weight{};
};

struct Lut3DData {
    int size = 0;
    std::vector<float> rgb; // [b][g][r][3] float32
};

struct StockEntry {
    std::string name;
    std::string displayName;
    std::string system;
    std::string defaultPrint;
    uint32_t lutIndex = 0;
    bool useCctToCineon = false;
    bool isMonochrome = false;
    bool isReversal = false;
    bool isFree = false;
    bool unbackedHalation = false;
    uint32_t sinceMajor = 1;
    float baseEv = 0.0f;
    float nativeIso = 400.0f;
    float grainFactor = 1.0f;
    float halDefaultAmount = 0.65f;
    float halDefaultAmber = 0.26f;
};

struct StockExtData {
    bool valid = false;
    uint32_t uvTableIndex = 0;
    std::array<float, 3> mtfSigmaMm{0.0f, 0.0f, 0.0f};
    float mtfStrength = 0.0f;
    std::array<float, 3> halSigmaMm{0.0f, 0.0f, 0.0f};
    std::array<float, 3> halWeightsR{1.0f, 0.0f, 0.0f};
    float halSigmaGMul = 1.0f;
    std::array<float, 3> halWeightsG{0.0f, 0.0f, 0.0f};
    float halBlueLeak = 0.0f;
    float dirStrength = 0.0f;
    float dirRadiusMm = 0.0f;
    std::array<float, 3> dirInterlayer{1.0f, 0.0f, 0.0f};
    float grainRms48um = 9.0f;
    std::array<float, 3> grainChMul{1.0f, 1.0f, 1.0f};
    float grainClump = 0.24f;
    float grainChroma = 0.34f;
    std::array<std::array<float, 16>, 3> grainCurvesRgb{};
    std::array<float, 3> cctMiredSlope{0.0f, 0.0f, 0.0f};
    std::array<float, 41> dMin41{};
    std::array<float, 41> dyeY41{};
    std::array<float, 41> dyeM41{};
    std::array<float, 41> dyeC41{};
    std::array<float, 3> scanGrayDyesRgb{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scanGammaShRgb{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scanGammaRgb{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scanGrayNormD{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scanBlackNormD{0.0f, 0.0f, 0.0f};
};

struct AssetStore {
    uint32_t filmPackVersion = 3u;
    uint32_t filmPackFlags = 0u;
    float grainScaleBase = kGrainPhysicalAnchor48um;
    std::vector<DiffusionRecord> diffusionPresets;
    Lut3DData cctToCineon;
    Lut3DData colorspaceRec709;
    std::vector<StockEntry> stocks;
    std::vector<Lut3DData> stockLuts;
    std::vector<std::pair<std::string, Lut3DData>> labs;
    std::vector<std::pair<std::string, Lut3DData>> prints;
    std::vector<StockExtData> stockExts;

    const DiffusionRecord* findDiffusion(const std::string& family, const std::string& preset) const noexcept;
    const StockEntry* findStock(const std::string& name) const noexcept;
    const StockExtData* findStockExt(const StockEntry& stock) const noexcept;
    const Lut3DData* findLab(const std::string& name) const noexcept;
    const Lut3DData* findPrint(const std::string& name) const noexcept;
};

const AssetStore* loadAssetStore();

// Asset flag words. ROPT packedFlags: bits 0-23 flags, 24-30 since_major, 31 tier=free (v2/v3).
// RFLM v3/v4 stock flags: 1 use_c2c | 2 is_bw | 4 is_reversal | 8 is_free | 16 unbacked_halation, bits 8-15 since_major.
// A since_major of 0 (files packed before the field existed) reads as 1.
void decodeDiffusionFlags(uint32_t packed, uint32_t version, DiffusionRecord& rec) noexcept;
void decodeStockFlags(uint32_t flags, StockEntry& e) noexcept;

#if defined(__APPLE__)
std::string appleBundleAnalogAssetsDir();
#elif defined(_WIN32)
std::vector<std::filesystem::path> windowsAnalogAssetsDirs();
#endif

// Parsed parameter structs shared between CPU & GPU engines (single source of truth).
struct ParsedDiffusionParams {
    bool enabled = false;
    std::string family = "Shadow-Retaining Mist";
    std::string preset = "Light 1/4";
    float intensity = 1.0f;
    float focalMm = 50.0f;
    EdgeMode edgeMode = EdgeMode::Mirrored;
    float edgeGain = 1.0f;
    float boostStops = 0.0f;
    bool recoveryEnabled = false;
    float recoveryRadius = 8.0f;
    float recoverySaturation = 2.0f;
    // Calibrated in A5: highlight recovery/boost start threshold in linear sRGB/Rec.709.
    float clipStart = 0.94f;
};

enum class FilmOutputMode : uint8_t {
    Print = 0,
    NegativeScan = 1
};

enum class ScanAutoWbMode : uint8_t {
    Off = 0,
    SmallerCast = 1
};

struct ParsedNegativeScanParams {
    float redNm = 650.0f;
    float greenNm = 545.0f;
    float blueNm = 450.0f;
    float bandwidthNm = 40.0f;
    ScanAutoWbMode autoWb = ScanAutoWbMode::Off;
    float exposureEv = 0.0f;
    float contrast = 1.0f;
    float cyan = 0.0f;
    float magenta = 0.0f;
    float yellow = 0.0f;
};

struct ParsedFilmParams {
    bool enabled = false;
    std::string stockName = "Portra 160";
    std::string printName = "auto";
    std::string format = "35mm";
    float strength = 1.0f;
    float exposureEv = 0.0f;

    bool halEnabled = false;
    float halAmount = 0.65f;
    float halThresholdEv = 1.6f;
    float halRadiusScale = 1.0f;
    float halAmberRatio = 0.26f;

    bool grainEnabled = false;
    float grainAmount = 1.0f;
    float grainIsoOverride = 0.0f;
    float grainChromaOverride = -1.0f;
    float grainExposureCoupling = 1.0f;
    uint32_t grainSeed = 0x9E3779B9u;

    float labVibrance = 0.0f;
    float labDensity = 0.0f;
    float labSeparation = 0.0f;

    bool acutanceEnabled = false;
    float acutanceAmount = 0.25f;
    float acutanceRadius = 1.5f;
    float acutanceRinging = 0.25f;

    FilmOutputMode outputMode = FilmOutputMode::Print;
    ParsedNegativeScanParams negativeScan{};

    bool usesProAdvanced() const noexcept {
        return std::abs(labVibrance) > 1e-4f || std::abs(labDensity) > 1e-4f ||
               std::abs(labSeparation) > 1e-4f || (acutanceEnabled && acutanceAmount > 1e-4f);
    }
};

struct NegativeScanKernelParams {
    float scanRow0[4]{1.0f, 0.0f, 0.0f, 1.15f / 2.40f}; // [M00, M01, M02, cMidR]
    float scanRow1[4]{0.0f, 1.0f, 0.0f, 1.15f / 2.40f}; // [M10, M11, M12, cMidG]
    float scanRow2[4]{0.0f, 0.0f, 1.0f, 1.15f / 2.40f}; // [M20, M21, M22, cMidB]
    float invGammaHiContrast[3]{1.0f, 1.0f, 1.0f};
    float invGammaShContrast[3]{1.0f, 1.0f, 1.0f};
    float blackFloorRgb[3]{0.008f, 0.008f, 0.008f};
    // Decoupled gain for Pass 4.5 Auto-WB sampling (includes blackNormGain + wavelength dShift, excludes user Exp/CMY).
    float autoWbScanGainRgb[3]{1.0f, 1.0f, 1.0f};
    // Full gain for Pass 5 Finish (includes blackNormGain + user exposureEv + luma-neutral CMY + wavelength dShift).
    float scanGainRgb[3]{1.0f, 1.0f, 1.0f};
    bool isMonochrome = false;
    bool autoWbSmallerCast = false;
};

NegativeScanKernelParams buildNegativeScanKernelParams(
    const StockEntry& stock,
    const StockExtData* ext,
    const Lut3DData* stockLut,
    const Lut3DData* cctToCineon,
    const ParsedNegativeScanParams& scan
) noexcept;

bool parseDiffusionParams(const rawlab_analog_diffusion_exec_v1& exec, ParsedDiffusionParams& out);
bool parseFilmParams(const rawlab_analog_film_exec_v1& exec, ParsedFilmParams& out);

inline float halfToFloat(uint16_t h) noexcept {
    const uint32_t sign = (uint32_t(h & 0x8000u)) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            uint32_t e = 127 - 14;
            uint32_t m = mant;
            while ((m & 0x0400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x03FFu;
            bits = sign | (e << 23) | (m << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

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

template <typename Fn>
inline void parallelRows(int height, Fn&& fn) {
    if (height <= 0) return;
    const unsigned hw = std::max(1u, std::thread::hardware_concurrency());
    const unsigned threads = std::min<unsigned>(hw, static_cast<unsigned>(std::max(1, height / 32)));
    if (threads <= 1u) {
        fn(0, height);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(threads - 1u);
    const int chunk = (height + static_cast<int>(threads) - 1) / static_cast<int>(threads);
    for (unsigned t = 1; t < threads; ++t) {
        const int y0 = static_cast<int>(t) * chunk;
        const int y1 = std::min(height, y0 + chunk);
        if (y0 < y1) {
            pool.emplace_back([&, y0, y1]() { fn(y0, y1); });
        }
    }
    fn(0, std::min(height, chunk));
    for (auto& th : pool) th.join();
}

inline int wrapIndex(int idx, int limit, EdgeMode mode, float& weightScale) noexcept {
    weightScale = 1.0f;
    if (idx >= 0 && idx < limit) return idx;
    if (mode == EdgeMode::Vignette) {
        weightScale = 0.0f;
        return std::clamp(idx, 0, limit - 1);
    }
    if (mode == EdgeMode::Repeated) {
        return std::clamp(idx, 0, limit - 1);
    }
    if (limit <= 1) return 0;
    int period = 2 * (limit - 1);
    int m = idx % period;
    if (m < 0) m += period;
    return m < limit ? m : (period - m);
}

// Standard film gate short-edge dimensions in mm (35mm 24.0mm reference).
inline float gateShortEdgeMm(const std::string& format) noexcept {
    if (format == "8mm") return 4.22f;
    if (format == "16mm") return 7.41f;
    if (format == "120" || format == "645") return 41.5f;
    if (format == "65mm" || format == "6x7") return 56.0f;
    if (format == "4x5" || format == "large") return 95.0f;
    return 24.0f;
}

// Physical aperture grain amplitude scaling calibrated relative to 35mm (24mm short edge).
inline float formatGrainAmpScale(float gateMm) noexcept {
    return std::clamp(std::pow(24.0f / std::max(gateMm, 3.0f), 0.36f), 0.60f, 1.85f);
}

// Physical aperture grain spatial frequency scaling relative to 35mm (24mm short edge).
inline float formatGrainFreqScale(float gateMm) noexcept {
    return std::clamp(std::pow(std::max(gateMm, 3.0f) / 24.0f, 0.25f), 0.62f, 1.50f);
}

inline float sampleGrainCurve16(const float curve[16], float d) noexcept {
    const float k = std::clamp(d, 0.0f, 1.0f) * 15.0f;
    const int k0 = std::min(static_cast<int>(k), 14);
    const float t = k - static_cast<float>(k0);
    return curve[k0] + (curve[k0 + 1] - curve[k0]) * t;
}

inline float smoothstep01(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline Vec3 evalNegativeScanNormalizedDensity(
    Vec3 c,
    const NegativeScanKernelParams& sp,
    Vec3 autoGain = {1.0f, 1.0f, 1.0f},
    bool forAutoWb = false
) noexcept {
    const float dr = c.r - sp.scanRow0[3];
    const float dg = c.g - sp.scanRow1[3];
    const float db = c.b - sp.scanRow2[3];
    const float dR = sp.scanRow0[0] * dr + sp.scanRow0[1] * dg + sp.scanRow0[2] * db;
    const float dG = sp.scanRow1[0] * dr + sp.scanRow1[1] * dg + sp.scanRow1[2] * db;
    const float dB = sp.scanRow2[0] * dr + sp.scanRow2[1] * dg + sp.scanRow2[2] * db;

    const float wR = smoothstep01(-0.06f, 0.06f, dR);
    const float wG = smoothstep01(-0.06f, 0.06f, dG);
    const float wB = smoothstep01(-0.06f, 0.06f, dB);
    const float gR = sp.invGammaShContrast[0] + (sp.invGammaHiContrast[0] - sp.invGammaShContrast[0]) * wR;
    const float gG = sp.invGammaShContrast[1] + (sp.invGammaHiContrast[1] - sp.invGammaShContrast[1]) * wG;
    const float gB = sp.invGammaShContrast[2] + (sp.invGammaHiContrast[2] - sp.invGammaShContrast[2]) * wB;

    const float r0 = 0.18f * std::pow(10.0f, std::clamp(dR * gR, -4.0f, 3.0f));
    const float g0 = 0.18f * std::pow(10.0f, std::clamp(dG * gG, -4.0f, 3.0f));
    const float b0 = 0.18f * std::pow(10.0f, std::clamp(dB * gB, -4.0f, 3.0f));

    const float* gainVec = forAutoWb ? sp.autoWbScanGainRgb : sp.scanGainRgb;
    const float eR = std::max(0.0f, r0 - sp.blackFloorRgb[0]) * gainVec[0] * autoGain.r;
    const float eG = std::max(0.0f, g0 - sp.blackFloorRgb[1]) * gainVec[1] * autoGain.g;
    const float eB = std::max(0.0f, b0 - sp.blackFloorRgb[2]) * gainVec[2] * autoGain.b;

    auto tone = [](float u) noexcept -> float {
        if (u <= 0.55f) return std::max(0.0f, u);
        const float ex = u - 0.55f;
        return std::min(1.0f, 0.55f + ex / (1.0f + ex * 1.45f));
    };
    if (sp.isMonochrome) {
        const float y = tone(0.2126f * eR + 0.7152f * eG + 0.0722f * eB);
        return {y, y, y};
    }
    return {tone(eR), tone(eG), tone(eB)};
}

inline Vec3 solveSmallerCastAutoWbFromSamples(
    const Vec3* densitySamples,
    int count,
    const NegativeScanKernelParams& sp
) noexcept {
    if (!sp.autoWbSmallerCast || sp.isMonochrome || !densitySamples || count <= 0) {
        return {1.0f, 1.0f, 1.0f};
    }
    double nearR = 0.0, nearG = 0.0, nearB = 0.0;
    int nearCount = 0;
    double hiR = 0.0, hiG = 0.0, hiB = 0.0;
    int hiCount = 0;
    int vegCount = 0;
    int brightCount = 0;
    for (int i = 0; i < count; ++i) {
        // Decoupled sampling: excludes user exposure_ev & CMY trims while keeping scanner wavelength dShift.
        const Vec3 s = evalNegativeScanNormalizedDensity(densitySamples[i], sp, {1.0f, 1.0f, 1.0f}, true);
        const float mn = std::min({s.r, s.g, s.b});
        const float mx = std::max({s.r, s.g, s.b});
        const float y = 0.2126f * s.r + 0.7152f * s.g + 0.0722f * s.b;
        const float ratio = mx / std::max(mn, 1e-4f);
        if (y >= 0.08f) {
            ++brightCount;
        }
        const bool isDeepGreen = (s.g > s.r * 1.14f) && (s.g > s.b * 1.12f) && (y >= 0.03f);
        const bool isSunlitGrass = (s.g >= s.r * 0.95f) && (s.g > s.b * 1.24f) &&
                                   (s.r > s.b * 1.14f) && (y >= 0.04f);
        const bool isVeg = isDeepGreen || isSunlitGrass;
        if (isVeg) {
            ++vegCount;
            continue;
        }
        if (y >= 0.08f && y <= 0.85f && ratio < 1.20f) {
            nearR += s.r; nearG += s.g; nearB += s.b;
            ++nearCount;
        }
        if (y >= 0.45f && y <= 0.95f && ratio < 1.22f) {
            hiR += s.r; hiG += s.g; hiB += s.b;
            ++hiCount;
        }
    }
    const float invCount = 1.0f / static_cast<float>(count);
    const float vegFrac = static_cast<float>(vegCount) * invCount;
    const float brightFrac = static_cast<float>(brightCount) * invCount;
    if (brightFrac < 0.15f) {
        return {1.0f, 1.0f, 1.0f};
    }

    const int minSamples = std::max(8, count / 24);
    auto calcGain = [&](double r, double g, double b, int n, float& outCast, bool& outValid) noexcept -> Vec3 {
        const double inv = 1.0 / static_cast<double>(std::max(1, n));
        const double mr = std::max(r * inv, 1e-4);
        const double mg = std::max(g * inv, 1e-4);
        const double mb = std::max(b * inv, 1e-4);
        if (vegFrac > 0.10f && mg > std::min(mr, mb) * 1.03 && mg >= mr * 0.99) {
            outValid = false;
            outCast = 1e9f;
            return {1.0f, 1.0f, 1.0f};
        }
        const double y = 0.2126 * mr + 0.7152 * mg + 0.0722 * mb;
        const float gr = std::clamp(static_cast<float>(y / mr), 0.92f, 1.09f);
        const float gg = std::clamp(static_cast<float>(y / mg), 0.92f, 1.09f);
        const float gb = std::clamp(static_cast<float>(y / mb), 0.92f, 1.09f);
        if (vegFrac > 0.10f && gg < std::max(gr, gb) * 0.98f) {
            outValid = false;
            outCast = 1e9f;
            return {1.0f, 1.0f, 1.0f};
        }
        outValid = true;
        outCast = std::abs(std::log(std::max(gr / std::max(gg, 1e-4f), 1e-4f))) +
                  std::abs(std::log(std::max(gb / std::max(gg, 1e-4f), 1e-4f)));
        return {gr, gg, gb};
    };

    Vec3 best{1.0f, 1.0f, 1.0f};
    float bestCast = 1e9f;
    if (nearCount >= minSamples) {
        float cNear = 1e9f;
        bool okNear = false;
        const Vec3 gNear = calcGain(nearR, nearG, nearB, nearCount, cNear, okNear);
        if (okNear) {
            best = gNear;
            bestCast = cNear;
        }
    }
    if (hiCount >= minSamples) {
        float cHi = 1e9f;
        bool okHi = false;
        const Vec3 gHi = calcGain(hiR, hiG, hiB, hiCount, cHi, okHi);
        if (okHi && cHi < bestCast) best = gHi;
    }
    if (brightFrac < 0.30f) {
        const float wLuma = (brightFrac - 0.15f) / 0.15f;
        best.r = 1.0f + (best.r - 1.0f) * wLuma;
        best.g = 1.0f + (best.g - 1.0f) * wLuma;
        best.b = 1.0f + (best.b - 1.0f) * wLuma;
    }
    return best;
}

struct FilmGrainParams {
    bool runGrain = false;
    float ampBase = 0.0f;
    float grainsPerShort = 1380.0f;
    float baseClump = 0.20f;
    float baseChroma = 0.30f;
    float fineNyquist = 1.0f;
    float clumpNyquist = 1.0f;
    float subPixelClumpBoost = 0.0f;
    float chMul[3]{1.0f, 0.96f, 1.08f};
    bool hasExtGrainCurves = false;
    float grainCurvesRgb[3][16]{};
};

inline FilmGrainParams buildFilmGrainParams(
    const AssetStore& store,
    const StockEntry& stock,
    const StockExtData* ext,
    const ParsedFilmParams& p,
    float renderShort
) noexcept {
    FilmGrainParams gp{};
    if (!p.grainEnabled || p.grainAmount <= 1e-4f) return gp;

    gp.runGrain = true;
    const float gateMm = gateShortEdgeMm(p.format);
    const float effIso = p.grainIsoOverride > 0.0f ? p.grainIsoOverride : stock.nativeIso;
    const float formatAmpScale = formatGrainAmpScale(gateMm);
    const float formatFreqScale = formatGrainFreqScale(gateMm);
    const float isoFreqScale = std::clamp(std::pow(400.0f / effIso, 0.31f), 0.55f, 1.55f);
    gp.grainsPerShort = formatFreqScale * 1380.0f * isoFreqScale;

    const float ratio = std::max(1.0f, renderShort) / std::max(1.0f, gp.grainsPerShort);
    gp.fineNyquist = smoothstep01(0.22f, 0.90f, ratio);
    gp.clumpNyquist = smoothstep01(0.10f, 0.45f, ratio);
    gp.subPixelClumpBoost = (1.0f - gp.fineNyquist) * 0.28f;

    const bool extOk = (ext != nullptr && ext->valid);
    if (extOk) {
        const float isoOverrideAmp = (p.grainIsoOverride > 0.0f)
            ? std::pow(p.grainIsoOverride / std::max(stock.nativeIso, 25.0f), 0.33f)
            : 1.0f;
        gp.ampBase = store.grainScaleBase * (ext->grainRms48um * (1.0f / 7.2f)) *
                     p.grainAmount * formatAmpScale * isoOverrideAmp;
        gp.baseClump = std::clamp(ext->grainClump + 0.03f * (formatAmpScale - 1.0f), 0.12f, 0.32f);
        gp.baseChroma = stock.isMonochrome
            ? 0.0f
            : (p.grainChromaOverride >= 0.0f ? p.grainChromaOverride : ext->grainChroma);
        for (int c = 0; c < 3; ++c) {
            gp.chMul[c] = stock.isMonochrome ? 1.0f : ext->grainChMul[c];
            for (int k = 0; k < 16; ++k) {
                gp.grainCurvesRgb[c][k] = ext->grainCurvesRgb[c][k];
            }
        }
        gp.hasExtGrainCurves = true;
    } else {
        const float isoAmpScale = std::pow(effIso / 400.0f, 0.33f);
        gp.ampBase = store.grainScaleBase * 1.36f * p.grainAmount * stock.grainFactor *
                     formatAmpScale * isoAmpScale;
        gp.baseClump = std::clamp(
            0.15f + 0.045f * std::log2(effIso * (1.0f / 100.0f)) + 0.04f * (formatAmpScale - 1.0f),
            0.12f, 0.28f);
        gp.baseChroma = stock.isMonochrome
            ? 0.0f
            : (p.grainChromaOverride >= 0.0f ? p.grainChromaOverride : (stock.isReversal ? 0.18f : 0.30f));
        gp.chMul[0] = stock.isMonochrome ? 1.0f : 1.00f;
        gp.chMul[1] = stock.isMonochrome ? 1.0f : 0.96f;
        gp.chMul[2] = stock.isMonochrome ? 1.0f : 1.08f;
        gp.hasExtGrainCurves = false;
    }
    return gp;
}

// Calibrated in A5: angular PSF scale relative to 512 px long edge at 50 mm (35 mm equivalent).
inline float diffusionSigmaFactor(float frameLongEdgePx, float focalMm) noexcept {
    const float clampedFocal = std::clamp(focalMm, 12.0f, 300.0f);
    return (frameLongEdgePx / 512.0f) * (clampedFocal / 50.0f);
}

inline Vec3 rec2020ToLinearSrgb(float r, float g, float b) noexcept {
    return {
        std::max(0.0f,  1.6604910f * r - 0.5876411f * g - 0.0728499f * b),
        std::max(0.0f, -0.1245505f * r + 1.1328999f * g - 0.0083494f * b),
        std::max(0.0f, -0.0181508f * r - 0.1005789f * g + 1.1187297f * b)
    };
}

inline float acescctToCineonNormalized(float c) noexcept {
    float lin = 0.0f;
    if (c <= 0.155251141552511f) {
        lin = (c - 0.0729055341958355f) / 10.5402377416545f;
    } else {
        lin = std::exp2(c * 17.52f - 9.72f);
    }
    const float logLin = std::log10(std::max(lin, 1e-6f));
    return std::clamp((logLin + 2.5f) * (1.0f / 4.0f), 0.0f, 1.0f);
}

inline Vec3 applyParametricLab(Vec3 c, float labVibrance, float labDensity, float labSeparation) noexcept {
    if (std::abs(labVibrance) > 1e-4f) {
        const float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        const float mx = std::max({c.r, c.g, c.b});
        const float mn = std::min({c.r, c.g, c.b});
        const float sat = std::clamp(mx - mn, 0.0f, 1.0f);
        const float gain = (labVibrance >= 0.0f)
            ? (1.0f + labVibrance * (0.55f - 0.35f * sat))
            : (1.0f + labVibrance * 0.65f);
        c.r = std::clamp(avg + (c.r - avg) * gain, 0.0f, 1.0f);
        c.g = std::clamp(avg + (c.g - avg) * gain, 0.0f, 1.0f);
        c.b = std::clamp(avg + (c.b - avg) * gain, 0.0f, 1.0f);
    }
    if (std::abs(labDensity) > 1e-4f) {
        const float gamma = std::exp2(0.35f * labDensity);
        c.r = c.r <= 1e-6f ? 0.0f : std::pow(std::clamp(c.r, 0.0f, 1.0f), gamma);
        c.g = c.g <= 1e-6f ? 0.0f : std::pow(std::clamp(c.g, 0.0f, 1.0f), gamma);
        c.b = c.b <= 1e-6f ? 0.0f : std::pow(std::clamp(c.b, 0.0f, 1.0f), gamma);
    }
    if (std::abs(labSeparation) > 1e-4f) {
        const float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        const float gain = 1.0f + 0.35f * labSeparation;
        c.r = std::clamp(avg + (c.r - avg) * gain, 0.0f, 1.0f);
        c.g = std::clamp(avg + (c.g - avg) * gain, 0.0f, 1.0f);
        c.b = std::clamp(avg + (c.b - avg) * gain, 0.0f, 1.0f);
    }
    return c;
}

// Calibrated halation multi-scale PSF weights/sigmas in 1080p 35mm reference pixels.
inline constexpr float kHalationRedSigmas[3] = {2.4f, 6.8f, 17.5f};
inline constexpr float kHalationRedWeights[3] = {0.50f, 0.34f, 0.16f};
inline constexpr float kHalationGreenSigmaMul = 1.58f;

inline float halationResScale(float frameShortEdgePx, float gateMm, float radiusScale) noexcept {
    const float gateScale = std::clamp((24.0f / gateMm) * radiusScale, 0.25f, 4.0f);
    return (frameShortEdgePx / 1080.0f) * gateScale;
}

struct ViewFrame {
    float frameWidth = 0.0f;
    float frameHeight = 0.0f;
    float originX = 0.0f;
    float stepX = 1.0f;
    float denomX = 1.0f;
    float originY = 0.0f;
    float stepY = 1.0f;
    float denomY = 1.0f;
};

template <class View>
ViewFrame viewFrame(const View& view) noexcept {
    ViewFrame f{};
    if (!view.roi_active) {
        f.frameWidth = static_cast<float>(view.width);
        f.frameHeight = static_cast<float>(view.height);
        f.denomX = static_cast<float>(view.width);
        f.denomY = static_cast<float>(view.height);
        return f;
    }
    const int fullW = view.full_width > 0 ? view.full_width : view.width;
    const int fullH = view.full_height > 0 ? view.full_height : view.height;
    f.frameWidth = static_cast<float>(static_cast<double>(view.width) * fullW / std::max(1.0, view.roi_span_x));
    f.frameHeight = static_cast<float>(static_cast<double>(view.height) * fullH / std::max(1.0, view.roi_span_y));
    f.originX = static_cast<float>(view.roi_x0);
    f.stepX = static_cast<float>(view.roi_span_x / view.width);
    f.denomX = static_cast<float>(fullW);
    f.originY = static_cast<float>(view.roi_y0);
    f.stepY = static_cast<float>(view.roi_span_y / view.height);
    f.denomY = static_cast<float>(fullH);
    return f;
}

int32_t queryRoiHaloPx(const rawlab_analog_halo_query_v1* query, int32_t* outHaloPx);

inline Vec3 sampleLut3DTetrahedral(const Lut3DData& lut, float r, float g, float b) noexcept {
    const int n = lut.size;
    const float nm1 = static_cast<float>(n - 1);
    const float fr = std::clamp(r, 0.0f, 1.0f) * nm1;
    const float fg = std::clamp(g, 0.0f, 1.0f) * nm1;
    const float fb = std::clamp(b, 0.0f, 1.0f) * nm1;

    const int r0 = std::min(static_cast<int>(fr), n - 1);
    const int g0 = std::min(static_cast<int>(fg), n - 1);
    const int b0 = std::min(static_cast<int>(fb), n - 1);
    const int r1 = std::min(r0 + 1, n - 1);
    const int g1 = std::min(g0 + 1, n - 1);
    const int b1 = std::min(b0 + 1, n - 1);

    const float dr = fr - static_cast<float>(r0);
    const float dg = fg - static_cast<float>(g0);
    const float db = fb - static_cast<float>(b0);

    const float* data = lut.rgb.data();
    auto at = [data, n](int bi, int gi, int ri) noexcept -> Vec3 {
        const size_t idx = (static_cast<size_t>(bi) * n * n + static_cast<size_t>(gi) * n + static_cast<size_t>(ri)) * 3u;
        return {data[idx + 0], data[idx + 1], data[idx + 2]};
    };

    const Vec3 c000 = at(b0, g0, r0);
    const Vec3 c111 = at(b1, g1, r1);
    Vec3 ca{}, cb{};
    float wa = 0.0f, wb = 0.0f, wc = 0.0f, wd = 0.0f;

    if (dr >= dg) {
        if (dg >= db) {
            ca = at(b0, g0, r1); cb = at(b0, g1, r1);
            wa = 1.0f - dr; wb = dr - dg; wc = dg - db; wd = db;
        } else if (dr >= db) {
            ca = at(b0, g0, r1); cb = at(b1, g0, r1);
            wa = 1.0f - dr; wb = dr - db; wc = db - dg; wd = dg;
        } else {
            ca = at(b1, g0, r0); cb = at(b1, g0, r1);
            wa = 1.0f - db; wb = db - dr; wc = dr - dg; wd = dg;
        }
    } else {
        if (db >= dg) {
            ca = at(b1, g0, r0); cb = at(b1, g1, r0);
            wa = 1.0f - db; wb = db - dg; wc = dg - dr; wd = dr;
        } else if (db >= dr) {
            ca = at(b0, g1, r0); cb = at(b1, g1, r0);
            wa = 1.0f - dg; wb = dg - db; wc = db - dr; wd = dr;
        } else {
            ca = at(b0, g1, r0); cb = at(b0, g1, r1);
            wa = 1.0f - dg; wb = dg - dr; wc = dr - db; wd = db;
        }
    }
    return {
        c000.r * wa + ca.r * wb + cb.r * wc + c111.r * wd,
        c000.g * wa + ca.g * wb + cb.g * wc + c111.g * wd,
        c000.b * wa + ca.b * wb + cb.b * wc + c111.b * wd
    };
}

struct MipLevel {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;
};

std::vector<MipLevel> buildMipPyramid(const float* srcRgb, int w, int h, int maxLevels, EdgeMode edge);
void blurSeparableRgb(const float* srcRgb, float* dstRgb, int w, int h, float sigma, EdgeMode edge, float edgeGain = 1.0f);
Vec3 sampleMipBilinear(const MipLevel& mip, float u, float v) noexcept;

int32_t runDiffusionCpuImpl(const rawlab_analog_linear_view_v1* image, const rawlab_analog_diffusion_exec_v1* exec);
int32_t runFilmCpuImpl(const rawlab_analog_linear_view_v1* linearIn, const rawlab_analog_linear_view_v1* displayOut, const rawlab_analog_film_exec_v1* exec);

#if defined(__APPLE__)
int32_t runDiffusionMetalImpl(const rawlab_analog_metal_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec);
int32_t runFilmMetalImpl(const rawlab_analog_metal_view_v1* view, const rawlab_analog_film_exec_v1* exec);
void trimMetalAnalogMemory() noexcept;
void releaseMetalAnalogDevice(void* mtlDevice) noexcept;
void* metalAnalogCachedDevice() noexcept;
#endif

#if defined(_WIN32)
int32_t runDiffusionD3d11Impl(const rawlab_analog_d3d11_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec);
int32_t runFilmD3d11Impl(const rawlab_analog_d3d11_view_v1* view, const rawlab_analog_film_exec_v1* exec);
void trimD3d11AnalogMemory() noexcept;
void releaseD3d11AnalogDevice(void* d3dDevice) noexcept;
void* d3d11AnalogCachedDevice() noexcept;
#endif

#if defined(__ANDROID__)
int32_t runDiffusionGlesImpl(const rawlab_analog_gles_view_v1* view, const rawlab_analog_diffusion_exec_v1* exec);
int32_t runFilmGlesImpl(const rawlab_analog_gles_view_v1* view, const rawlab_analog_film_exec_v1* exec);
void trimGlesAnalogMemory() noexcept;
void releaseGlesAnalogContext(void* eglContext) noexcept;
bool glesAnalogHoldsContext(void* eglContext) noexcept;
#endif

} // namespace rawlab::analog
