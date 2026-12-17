#include "analog_engine.h"
#include "export_gate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace rawlab::analog {
namespace {

inline float srgbEncode(float x) noexcept {
    x = std::clamp(x, 0.0f, 1.0f);
    return x <= 0.0031308f ? (12.92f * x) : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
}

inline float rawlabNeutralDisplay(float x) noexcept {
    if (x <= 0.0f) return 0.0f;
    constexpr float g = 0.1845f;
    const float lin = 1.0f / (1.0f + ((1.0f - g) / g) * std::pow(g / x, 1.5f));
    return srgbEncode(lin);
}

inline float linearToAcescct(float x) noexcept {
    x = std::max(0.0f, x);
    if (x <= 0.0078125f) {
        return 10.5402377416545f * x + 0.0729055341958355f;
    }
    return std::clamp((std::log2(x) + 9.72f) * (1.0f / 17.52f), 0.0f, 1.0f);
}

inline Vec3 linearSrgbToRec2020(float r, float g, float b) noexcept {
    return {
        std::max(0.0f, 0.6274039f * r + 0.3292830f * g + 0.0433131f * b),
        std::max(0.0f, 0.0690973f * r + 0.9195404f * g + 0.0113623f * b),
        std::max(0.0f, 0.0163914f * r + 0.0880133f * g + 0.8955953f * b)
    };
}

inline float smoothstep(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline uint8_t encodeSceneEvU8(float ev) noexcept {
    const float t = std::clamp((ev + 7.0f) * (1.0f / 12.0f), 0.0f, 1.0f);
    return static_cast<uint8_t>(t * 255.0f + 0.5f);
}

inline float decodeSceneEvU8(uint8_t q) noexcept {
    return -7.0f + (static_cast<float>(q) * (12.0f / 255.0f));
}

// ============================================================================
// Pure-integer deterministic PCG3D dye-cloud grain (CPU/GPU bit-exact family)
// ============================================================================
inline std::array<uint32_t, 3> pcg3d(uint32_t x, uint32_t y, uint32_t z) noexcept {
    x = x * 1664525u + 1013904223u;
    y = y * 1664525u + 1013904223u;
    z = z * 1664525u + 1013904223u;
    x += y * z;
    y += z * x;
    z += x * y;
    x ^= x >> 16u;
    y ^= y >> 16u;
    z ^= z >> 16u;
    x += y * z;
    y += z * x;
    z += x * y;
    return {x, y, z};
}

inline Vec3 hashDyeGaussian3(int ix, int iy, uint32_t seed) noexcept {
    constexpr float kInv24 = 1.0f / 16777216.0f;
    auto u0 = pcg3d(static_cast<uint32_t>(ix), static_cast<uint32_t>(iy), seed);
    auto u1 = pcg3d(static_cast<uint32_t>(ix), static_cast<uint32_t>(iy), seed ^ 0x9E3779B9u);
    auto u2 = pcg3d(static_cast<uint32_t>(ix), static_cast<uint32_t>(iy), seed ^ 0x85EBCA6Bu);
    auto toG = [&](uint32_t a, uint32_t b, uint32_t c) noexcept -> float {
        const float fa = static_cast<float>(a >> 8u) * kInv24;
        const float fb = static_cast<float>(b >> 8u) * kInv24;
        const float fc = static_cast<float>(c >> 8u) * kInv24;
        return (fa + fb + fc - 1.5f) * 2.0f;
    };
    return {toG(u0[0], u1[0], u2[0]), toG(u0[1], u1[1], u2[1]), toG(u0[2], u1[2], u2[2])};
}

inline Vec3 sampleDyeOctave(float px, float py, uint32_t seed) noexcept {
    const float fx = std::floor(px);
    const float fy = std::floor(py);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    const float tx = px - fx;
    const float ty = py - fy;
    const float ux = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f);
    const float uy = ty * ty * ty * (ty * (ty * 6.0f - 15.0f) + 10.0f);

    const Vec3 n00 = hashDyeGaussian3(ix, iy, seed);
    const Vec3 n10 = hashDyeGaussian3(ix + 1, iy, seed);
    const Vec3 n01 = hashDyeGaussian3(ix, iy + 1, seed);
    const Vec3 n11 = hashDyeGaussian3(ix + 1, iy + 1, seed);

    auto bilerp = [&](float c00, float c10, float c01, float c11) noexcept {
        const float x0 = c00 + (c10 - c00) * ux;
        const float x1 = c01 + (c11 - c01) * ux;
        return (x0 + (x1 - x0) * uy) * 1.41421356f;
    };
    return {
        bilerp(n00.r, n10.r, n01.r, n11.r),
        bilerp(n00.g, n10.g, n01.g, n11.g),
        bilerp(n00.b, n10.b, n01.b, n11.b)
    };
}

inline float exposureGrainGain(
    float ev,
    float density,
    bool isReversal,
    float exposureCoupling
) noexcept {
    const float boundaryGuard = smoothstep(0.005f, 0.06f, density) * (1.0f - smoothstep(0.90f, 0.995f, density));
    float zone = 1.0f;
    if (!isReversal) {
        const float underT = smoothstep(0.0f, 2.8f, -ev);
        const float blackT = smoothstep(-6.0f, -3.6f, ev);
        const float overT  = smoothstep(0.4f, 4.0f, ev);
        const float underBoost = 1.0f + 0.78f * underT;
        const float blackFloor = 0.18f + 0.82f * blackT;
        const float overDecay  = 1.0f - 0.84f * overT;
        zone = underBoost * blackFloor * overDecay;
    } else {
        const float underT = smoothstep(0.0f, 2.0f, -ev);
        const float blackT = smoothstep(-5.2f, -3.2f, ev);
        const float overT  = smoothstep(0.2f, 2.8f, ev);
        const float underBoost = 1.0f + 0.12f * underT;
        const float blackFloor = 0.18f + 0.82f * blackT;
        const float overDecay  = 1.0f - 0.96f * overT;
        zone = underBoost * blackFloor * overDecay;
    }
    const float coupled = 1.0f + (zone - 1.0f) * exposureCoupling;
    return std::max(0.0f, coupled) * boundaryGuard;
}

void applyLinearEmulsionHalation(
    std::vector<float>& linRgb,
    int w,
    int h,
    float effShortPx,
    float amount,
    float thresholdEv,
    float radiusScale,
    float amberRatio,
    float gateMm
) {
    if (amount <= 1e-4f) return;

    const float threshold = 0.18f * std::exp2(thresholdEv);
    const float knee = 0.5f * threshold;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<float> pierce(n * 3u, 0.0f);

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                const float r = std::max(0.0f, linRgb[idx + 0]);
                const float g = std::max(0.0f, linRgb[idx + 1]);
                const float b = std::max(0.0f, linRgb[idx + 2]);
                // Rec.709 luminance + subdued peak pierce to limit warm highlight edge bleed.
                const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                const float maxCh = std::max({r, g, b});
                const float sig = std::max(lum, maxCh * 0.64f);
                const float soft = std::clamp(sig - threshold + knee, 0.0f, 2.0f * knee);
                const float ex = (soft * soft) / (4.0f * knee + 1e-5f) + std::max(0.0f, sig - threshold - knee);
                pierce[idx + 0] = ex;
                pierce[idx + 1] = ex;
                pierce[idx + 2] = ex;
            }
        }
    });

    const auto mips = buildMipPyramid(pierce.data(), w, h, 7, EdgeMode::Repeated);
    const float resScale = halationResScale(effShortPx, gateMm, radiusScale);

    struct HalScale {
        MipLevel mip;
        float wR = 0.0f;
        float wG = 0.0f;
    };
    std::vector<HalScale> redLayers, greenLayers;

    auto blurScale = [&](float sigmaPx) -> MipLevel {
        int level = 0;
        while (level + 1 < static_cast<int>(mips.size()) && (sigmaPx / static_cast<float>(1 << level)) > 4.0f) {
            ++level;
        }
        const float mipScale = static_cast<float>(mips[level].width) / static_cast<float>(w);
        const float effSigma = std::max(0.4f, sigmaPx * mipScale);
        MipLevel out{};
        out.width = mips[level].width;
        out.height = mips[level].height;
        out.rgb.resize(mips[level].rgb.size());
        blurSeparableRgb(mips[level].rgb.data(), out.rgb.data(), out.width, out.height, effSigma, EdgeMode::Repeated);
        return out;
    };

    for (int k = 0; k < 3; ++k) {
        HalScale hr{};
        hr.mip = blurScale(kHalationRedSigmas[k] * resScale);
        hr.wR = kHalationRedWeights[k];
        redLayers.push_back(std::move(hr));

        HalScale hg{};
        hg.mip = blurScale(kHalationRedSigmas[k] * kHalationGreenSigmaMul * resScale);
        hg.wG = kHalationRedWeights[k] * amberRatio;
        greenLayers.push_back(std::move(hg));
    }

    const float invW = 1.0f / static_cast<float>(w);
    const float invH = 1.0f / static_cast<float>(h);

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) * invH;
            for (int x = 0; x < w; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) * invW;
                float hR = 0.0f, hG = 0.0f;
                for (const auto& l : redLayers) hR += sampleMipBilinear(l.mip, u, v).r * l.wR;
                for (const auto& l : greenLayers) hG += sampleMipBilinear(l.mip, u, v).r * l.wG;
                if (hR <= 1e-6f && hG <= 1e-6f) continue;

                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                const float r = std::max(0.0f, linRgb[idx + 0]);
                const float g = std::max(0.0f, linRgb[idx + 1]);
                const float mask = 1.0f / (1.0f + 0.88f * std::max(r, g));
                linRgb[idx + 0] += amount * mask * hR;
                linRgb[idx + 1] += amount * mask * hG;
                linRgb[idx + 2] += amount * mask * (hG * 0.06f);
            }
        }
    });
}

void applyChemicalAcutance(std::vector<float>& densRgb, int w, int h, float amount, float radius, float ringing) {
    if (amount <= 1e-4f) return;
    std::vector<float> blurred(densRgb.size());
    blurSeparableRgb(densRgb.data(), blurred.data(), w, h, std::max(0.4f, radius), EdgeMode::Repeated);

    std::vector<float> hi(densRgb.size());
    for (size_t i = 0; i < densRgb.size(); ++i) hi[i] = densRgb[i] - blurred[i];

    if (ringing > 1e-4f) {
        std::vector<float> hiBlur(densRgb.size());
        blurSeparableRgb(hi.data(), hiBlur.data(), w, h, std::max(0.8f, radius * 2.0f), EdgeMode::Repeated);
        for (size_t i = 0; i < hi.size(); ++i) hi[i] += ringing * (hi[i] - hiBlur[i]);
    }
    for (size_t i = 0; i < densRgb.size(); ++i) {
        densRgb[i] = std::clamp(densRgb[i] + hi[i] * amount, 0.0f, 1.0f);
    }
}

} // namespace

int32_t runFilmCpuImpl(
    const rawlab_analog_linear_view_v1* linearIn,
    const rawlab_analog_linear_view_v1* displayOut,
    const rawlab_analog_film_exec_v1* exec
) {
    if (!linearIn || linearIn->struct_size != sizeof(rawlab_analog_linear_view_v1) || !linearIn->rgb ||
        !displayOut || displayOut->struct_size != sizeof(rawlab_analog_linear_view_v1) || !displayOut->rgb ||
        linearIn->width <= 0 || linearIn->height <= 0 ||
        linearIn->width != displayOut->width || linearIn->height != displayOut->height ||
        !exec || exec->struct_size != sizeof(rawlab_analog_film_exec_v1) || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }

    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedFilmParams p{};
    if (!parseFilmParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled) {
        const int w = linearIn->width;
        const int h = linearIn->height;
        const bool isDisplayInput = (exec->is_display_input != 0u);
        parallelRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const size_t rowStart = static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
                for (int x = 0; x < w; ++x) {
                    const size_t idx = rowStart + static_cast<size_t>(x) * 3u;
                    const float lr = linearIn->rgb[idx + 0];
                    const float lg = linearIn->rgb[idx + 1];
                    const float lb = linearIn->rgb[idx + 2];
                    if (isDisplayInput) {
                        displayOut->rgb[idx + 0] = std::clamp(srgbEncode(lr), 0.0f, 1.0f);
                        displayOut->rgb[idx + 1] = std::clamp(srgbEncode(lg), 0.0f, 1.0f);
                        displayOut->rgb[idx + 2] = std::clamp(srgbEncode(lb), 0.0f, 1.0f);
                    } else {
                        displayOut->rgb[idx + 0] = std::clamp(rawlabNeutralDisplay(lr), 0.0f, 1.0f);
                        displayOut->rgb[idx + 1] = std::clamp(rawlabNeutralDisplay(lg), 0.0f, 1.0f);
                        displayOut->rgb[idx + 2] = std::clamp(rawlabNeutralDisplay(lb), 0.0f, 1.0f);
                    }
                }
            }
        });
        return RAWLAB_ANALOG_OK;
    }

    const StockEntry* stock = store->findStock(p.stockName);
    if (!stock || stock->lutIndex >= store->stockLuts.size()) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkFilmExport(exec->purpose, *stock, p.usesProAdvanced());
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const Lut3DData& stockLut = store->stockLuts[stock->lutIndex];
    const StockExtData* stockExt = store->findStockExt(*stock);
    const bool useNegScan = (p.outputMode == FilmOutputMode::NegativeScan);
    const Lut3DData* printLut = nullptr;
    if (!useNegScan && p.printName != "none") {
        const std::string resolvedPrint = (p.printName == "auto" || p.printName.empty())
            ? stock->defaultPrint : p.printName;
        printLut = store->findPrint(resolvedPrint);
        if (!printLut) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }

    const bool isV4 = store->filmPackVersion >= 4u;
    const Lut3DData* vibLut = (!isV4 && p.labVibrance != 0.0f) ? store->findLab(p.labVibrance > 0.0f ? "vibrance" : "devibrance") : nullptr;
    const Lut3DData* denLut = (!isV4 && p.labDensity != 0.0f) ? store->findLab(p.labDensity > 0.0f ? "density_add_V2" : "density_subtract") : nullptr;
    const Lut3DData* sepLut = (!isV4 && p.labSeparation != 0.0f) ? store->findLab(p.labSeparation > 0.0f ? "separation_add" : "separation_subtract") : nullptr;

    const int w = linearIn->width;
    const int h = linearIn->height;
    const int fullW = linearIn->full_width > 0 ? linearIn->full_width : w;
    const int fullH = linearIn->full_height > 0 ? linearIn->full_height : h;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    const float gateMm = gateShortEdgeMm(p.format);
    const float userExpScale = std::exp2(p.exposureEv);
    const float stockExpScale = std::exp2(stock->baseEv);
    const float renderShort = linearIn->roi_active
        ? static_cast<float>(std::min(w * static_cast<double>(fullW) / std::max(1.0, linearIn->roi_span_x),
                                      h * static_cast<double>(fullH) / std::max(1.0, linearIn->roi_span_y)))
        : static_cast<float>(std::min(w, h));

    std::vector<float> work(n * 3u);
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const size_t rowStart = static_cast<size_t>(y) * w * 3u;
            for (size_t i = 0; i < static_cast<size_t>(w) * 3u; ++i) {
                work[rowStart + i] = std::max(0.0f, linearIn->rgb[rowStart + i] * userExpScale);
            }
        }
    });

    if (p.halEnabled && p.halAmount > 1e-4f) {
        applyLinearEmulsionHalation(work, w, h, renderShort,
                                    p.halAmount, p.halThresholdEv, p.halRadiusScale, p.halAmberRatio, gateMm);
    }

    const FilmGrainParams gp = buildFilmGrainParams(*store, *stock, stockExt, p, renderShort);
    const bool runGrain = gp.runGrain;
    std::vector<uint8_t> sceneEvQ;
    if (runGrain) {
        sceneEvQ.resize(n * 3u);
    }

    const bool useC2C = stock->useCctToCineon;
    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                const float lr = work[idx + 0];
                const float lg = work[idx + 1];
                const float lb = work[idx + 2];
                if (runGrain) {
                    const float luma = 0.2126f * lr + 0.7152f * lg + 0.0722f * lb;
                    const float lumaEv = std::log2(std::max(luma, 1e-6f) * (1.0f / 0.18f));
                    const float evR = 0.70f * lumaEv + 0.30f * std::log2(std::max(lr, 1e-6f) * (1.0f / 0.18f));
                    const float evG = 0.70f * lumaEv + 0.30f * std::log2(std::max(lg, 1e-6f) * (1.0f / 0.18f));
                    const float evB = 0.70f * lumaEv + 0.30f * std::log2(std::max(lb, 1e-6f) * (1.0f / 0.18f));
                    sceneEvQ[idx + 0] = encodeSceneEvU8(evR);
                    sceneEvQ[idx + 1] = encodeSceneEvU8(evG);
                    sceneEvQ[idx + 2] = encodeSceneEvU8(evB);
                }
                const Vec3 r2020 = linearSrgbToRec2020(lr, lg, lb);
                const float cr = linearToAcescct(r2020.r * stockExpScale);
                const float cg = linearToAcescct(r2020.g * stockExpScale);
                const float cb = linearToAcescct(r2020.b * stockExpScale);
                Vec3 d = sampleLut3DTetrahedral(stockLut, cr, cg, cb);
                if (useC2C) {
                    if (isV4) {
                        d = {acescctToCineonNormalized(d.r), acescctToCineonNormalized(d.g), acescctToCineonNormalized(d.b)};
                    } else {
                        d = sampleLut3DTetrahedral(store->cctToCineon, d.r, d.g, d.b);
                    }
                }
                work[idx + 0] = d.r;
                work[idx + 1] = d.g;
                work[idx + 2] = d.b;
            }
        }
    });

    if (runGrain) {
        const float fullShort = static_cast<float>(std::min(fullW, fullH));
        const float normScaleX = static_cast<float>(fullW) / std::max(1.0f, fullShort);
        const float normScaleY = static_cast<float>(fullH) / std::max(1.0f, fullShort);
        const bool isReversal = stock->isReversal;
        const bool isMono = stock->isMonochrome;
        const uint32_t clumpSeed = p.grainSeed ^ 0x27D4EB2Du;

        parallelRows(h, [&](int y0, int y1) {
            for (int y = y0; y < y1; ++y) {
                const float v = linearIn->roi_active
                    ? static_cast<float>((linearIn->roi_y0 + (static_cast<double>(y) + 0.5) * linearIn->roi_span_y / h) / fullH)
                    : (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
                const float fy = v * normScaleY * gp.grainsPerShort;
                for (int x = 0; x < w; ++x) {
                    const float u = linearIn->roi_active
                        ? static_cast<float>((linearIn->roi_x0 + (static_cast<double>(x) + 0.5) * linearIn->roi_span_x / w) / fullW)
                        : (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
                    const float fx = u * normScaleX * gp.grainsPerShort;

                    const Vec3 fine = sampleDyeOctave(fx, fy, p.grainSeed);
                    const float cx = (fx * 0.7986355f - fy * 0.6018150f) * (1.0f / 1.75f);
                    const float cy = (fx * 0.6018150f + fy * 0.7986355f) * (1.0f / 1.75f);
                    const Vec3 clump = sampleDyeOctave(cx, cy, clumpSeed);

                    const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                    const float evR = decodeSceneEvU8(sceneEvQ[idx + 0]);
                    const float evG = decodeSceneEvU8(sceneEvQ[idx + 1]);
                    const float evB = decodeSceneEvU8(sceneEvQ[idx + 2]);
                    const float evLuma = 0.2126f * evR + 0.7152f * evG + 0.0722f * evB;

                    const float underShadowT = (!isReversal)
                        ? smoothstep(0.5f, 3.0f, -evLuma) * p.grainExposureCoupling
                        : 0.0f;
                    const float clumpW = std::clamp(gp.baseClump + 0.12f * underShadowT, 0.10f, 0.42f);
                    const float fineW = 1.0f - clumpW;
                    const float localChroma = isMono ? 0.0f : std::min(1.0f, gp.baseChroma + 0.10f * underShadowT);

                    const float cEff = (clumpW + gp.subPixelClumpBoost) * gp.clumpNyquist;
                    const float fEff = fineW * gp.fineNyquist;
                    const float tr = fine.r * fEff + clump.r * cEff;
                    const float tg = fine.g * fEff + clump.g * cEff;
                    const float tb = fine.b * fEff + clump.b * cEff;
                    // ITU-R BT.601 luma weighting for neutral silver-halide grain component.
                    const float shared = 0.299f * tr + 0.587f * tg + 0.114f * tb;

                    const float gr = isMono ? shared : (shared + (tr - shared) * localChroma) * gp.chMul[0];
                    const float gg = isMono ? shared : (shared + (tg - shared) * localChroma) * gp.chMul[1];
                    const float gb = isMono ? shared : (shared + (tb - shared) * localChroma) * gp.chMul[2];

                    const float dr = work[idx + 0];
                    const float dg = work[idx + 1];
                    const float db = work[idx + 2];
                    float gainR = 0.0f, gainG = 0.0f, gainB = 0.0f;
                    if (isMono) {
                        float gMono = exposureGrainGain(evLuma, dg, isReversal, p.grainExposureCoupling);
                        if (gp.hasExtGrainCurves) {
                            const float cG = sampleGrainCurve16(gp.grainCurvesRgb[1], dg);
                            gMono *= (1.0f + (cG - 1.0f) * 0.65f);
                        }
                        gainR = gainG = gainB = gMono;
                    } else {
                        gainR = exposureGrainGain(evR, dr, isReversal, p.grainExposureCoupling);
                        gainG = exposureGrainGain(evG, dg, isReversal, p.grainExposureCoupling);
                        gainB = exposureGrainGain(evB, db, isReversal, p.grainExposureCoupling);
                        if (gp.hasExtGrainCurves) {
                            const float cR = sampleGrainCurve16(gp.grainCurvesRgb[0], dr);
                            const float cG = sampleGrainCurve16(gp.grainCurvesRgb[1], dg);
                            const float cB = sampleGrainCurve16(gp.grainCurvesRgb[2], db);
                            gainR *= (1.0f + (cR - 1.0f) * 0.65f);
                            gainG *= (1.0f + (cG - 1.0f) * 0.65f);
                            gainB *= (1.0f + (cB - 1.0f) * 0.65f);
                        }
                    }

                    work[idx + 0] = std::clamp(dr + gr * gp.ampBase * gainR, 0.0f, 1.0f);
                    work[idx + 1] = std::clamp(dg + gg * gp.ampBase * gainG, 0.0f, 1.0f);
                    work[idx + 2] = std::clamp(db + gb * gp.ampBase * gainB, 0.0f, 1.0f);
                }
            }
        });
    }

    if (p.acutanceEnabled && p.acutanceAmount > 1e-4f) {
        applyChemicalAcutance(work, w, h, p.acutanceAmount, p.acutanceRadius, p.acutanceRinging);
    }

    NegativeScanKernelParams scanParams{};
    Vec3 scanAutoGain{1.0f, 1.0f, 1.0f};
    if (useNegScan) {
        scanParams = buildNegativeScanKernelParams(*stock, stockExt, &stockLut, &store->cctToCineon, p.negativeScan);
        if (scanParams.autoWbSmallerCast && !scanParams.isMonochrome) {
            std::array<Vec3, 256> samples{};
            int sCount = 0;
            for (int sy = 0; sy < 16; ++sy) {
                const int py = std::min(h - 1, (sy * 2 + 1) * h / 32);
                for (int sx = 0; sx < 16; ++sx) {
                    const int px = std::min(w - 1, (sx * 2 + 1) * w / 32);
                    const size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 3u;
                    samples[sCount++] = applyParametricLab(
                        {work[idx + 0], work[idx + 1], work[idx + 2]},
                        isV4 ? p.labVibrance : 0.0f, isV4 ? p.labDensity : 0.0f, isV4 ? p.labSeparation : 0.0f);
                }
            }
            scanAutoGain = solveSmallerCastAutoWbFromSamples(samples.data(), sCount, scanParams);
        }
    }

    const bool displayInput = exec->is_display_input != 0;
    const bool printIsLinearSrgb = isV4 && (store->filmPackFlags & 1u) != 0u;
    const float absVib = std::abs(p.labVibrance);
    const float absDen = std::abs(p.labDensity);
    const float absSep = std::abs(p.labSeparation);

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                Vec3 c{work[idx + 0], work[idx + 1], work[idx + 2]};

                if (isV4) {
                    c = applyParametricLab(c, p.labVibrance, p.labDensity, p.labSeparation);
                } else {
                    if (vibLut) {
                        const Vec3 v = sampleLut3DTetrahedral(*vibLut, c.r, c.g, c.b);
                        c.r += (v.r - c.r) * absVib;
                        c.g += (v.g - c.g) * absVib;
                        c.b += (v.b - c.b) * absVib;
                    }
                    if (denLut) {
                        const Vec3 v = sampleLut3DTetrahedral(*denLut, c.r, c.g, c.b);
                        c.r += (v.r - c.r) * absDen;
                        c.g += (v.g - c.g) * absDen;
                        c.b += (v.b - c.b) * absDen;
                    }
                    if (sepLut) {
                        const Vec3 v = sampleLut3DTetrahedral(*sepLut, c.r, c.g, c.b);
                        c.r += (v.r - c.r) * absSep;
                        c.g += (v.g - c.g) * absSep;
                        c.b += (v.b - c.b) * absSep;
                    }
                }

                Vec3 filmDisplay{};
                if (useNegScan) {
                    const Vec3 linScan = evalNegativeScanNormalizedDensity(c, scanParams, scanAutoGain);
                    filmDisplay = {srgbEncode(linScan.r), srgbEncode(linScan.g), srgbEncode(linScan.b)};
                } else if (printLut) {
                    const Vec3 printOut = sampleLut3DTetrahedral(*printLut, c.r, c.g, c.b);
                    if (isV4) {
                        const Vec3 linSrgb = printIsLinearSrgb
                            ? printOut
                            : rec2020ToLinearSrgb(printOut.r, printOut.g, printOut.b);
                        filmDisplay = {srgbEncode(linSrgb.r), srgbEncode(linSrgb.g), srgbEncode(linSrgb.b)};
                    } else {
                        filmDisplay = sampleLut3DTetrahedral(store->colorspaceRec709,
                                                             printOut.r, printOut.g, printOut.b);
                    }
                } else {
                    filmDisplay = {srgbEncode(c.r), srgbEncode(c.g), srgbEncode(c.b)};
                }

                if (p.strength >= 0.9999f) {
                    displayOut->rgb[idx + 0] = std::clamp(filmDisplay.r, 0.0f, 1.0f);
                    displayOut->rgb[idx + 1] = std::clamp(filmDisplay.g, 0.0f, 1.0f);
                    displayOut->rgb[idx + 2] = std::clamp(filmDisplay.b, 0.0f, 1.0f);
                } else {
                    const float lr = linearIn->rgb[idx + 0];
                    const float lg = linearIn->rgb[idx + 1];
                    const float lb = linearIn->rgb[idx + 2];
                    const float nr = displayInput ? srgbEncode(lr) : rawlabNeutralDisplay(lr);
                    const float ng = displayInput ? srgbEncode(lg) : rawlabNeutralDisplay(lg);
                    const float nb = displayInput ? srgbEncode(lb) : rawlabNeutralDisplay(lb);
                    displayOut->rgb[idx + 0] = std::clamp(nr + (filmDisplay.r - nr) * p.strength, 0.0f, 1.0f);
                    displayOut->rgb[idx + 1] = std::clamp(ng + (filmDisplay.g - ng) * p.strength, 0.0f, 1.0f);
                    displayOut->rgb[idx + 2] = std::clamp(nb + (filmDisplay.b - nb) * p.strength, 0.0f, 1.0f);
                }
            }
        }
    });

    return RAWLAB_ANALOG_OK;
}

} // namespace rawlab::analog
