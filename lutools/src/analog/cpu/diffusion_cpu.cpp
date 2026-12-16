#include "analog_engine.h"
#include "export_gate.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace rawlab::analog {
namespace {

inline float smoothstep(float e0, float e1, float x) noexcept {
    const float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float luma709(float r, float g, float b) noexcept {
    return std::max(0.0f, 0.2126f * r + 0.7152f * g + 0.0722f * b);
}

// Separable [1,4,6,4,1]/16 2x downsample for anti-aliased mipmap pyramid.
MipLevel downsample2x(const MipLevel& src, EdgeMode edge) {
    const int sw = src.width;
    const int sh = src.height;
    const int dw = std::max(1, (sw + 1) / 2);
    const int dh = std::max(1, (sh + 1) / 2);

    constexpr float k5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};
    std::vector<float> tmp(static_cast<size_t>(dw) * sh * 3u, 0.0f);

    parallelRows(sh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* srow = src.rgb.data() + static_cast<size_t>(y) * sw * 3u;
            float* trow = tmp.data() + static_cast<size_t>(y) * dw * 3u;
            for (int x = 0; x < dw; ++x) {
                const int cx = x * 2;
                float r = 0.0f, g = 0.0f, b = 0.0f, ws = 0.0f;
                for (int d = -2; d <= 2; ++d) {
                    float es = 1.0f;
                    const int sx = wrapIndex(cx + d, sw, edge, es);
                    const float w = k5[d + 2] * es;
                    r += srow[sx * 3 + 0] * w;
                    g += srow[sx * 3 + 1] * w;
                    b += srow[sx * 3 + 2] * w;
                    ws += k5[d + 2];
                }
                const float inv = ws > 1e-6f ? (1.0f / ws) : 0.0f;
                trow[x * 3 + 0] = r * inv;
                trow[x * 3 + 1] = g * inv;
                trow[x * 3 + 2] = b * inv;
            }
        }
    });

    MipLevel dst{};
    dst.width = dw;
    dst.height = dh;
    dst.rgb.assign(static_cast<size_t>(dw) * dh * 3u, 0.0f);

    parallelRows(dh, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const int cy = y * 2;
            float* drow = dst.rgb.data() + static_cast<size_t>(y) * dw * 3u;
            for (int x = 0; x < dw; ++x) {
                float r = 0.0f, g = 0.0f, b = 0.0f, ws = 0.0f;
                for (int d = -2; d <= 2; ++d) {
                    float es = 1.0f;
                    const int sy = wrapIndex(cy + d, sh, edge, es);
                    const float w = k5[d + 2] * es;
                    const size_t idx = (static_cast<size_t>(sy) * dw + x) * 3u;
                    r += tmp[idx + 0] * w;
                    g += tmp[idx + 1] * w;
                    b += tmp[idx + 2] * w;
                    ws += k5[d + 2];
                }
                const float inv = ws > 1e-6f ? (1.0f / ws) : 0.0f;
                drow[x * 3 + 0] = r * inv;
                drow[x * 3 + 1] = g * inv;
                drow[x * 3 + 2] = b * inv;
            }
        }
    });

    return dst;
}

void buildHighlightScatterSource(
    const float* inRgb,
    std::vector<float>& outRgb,
    int w,
    int h,
    float boostStops,
    bool recoveryEnabled,
    float recoveryRadius,
    float recoverySaturation,
    float clipStart
) {
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    outRgb.assign(inRgb, inRgb + n * 3u);
    if (boostStops <= 1e-4f && !recoveryEnabled) {
        return;
    }

    const int ring = std::clamp(static_cast<int>(std::lround(recoveryRadius)), 2, 24);
    const float satGain = std::clamp(recoverySaturation, 0.0f, 3.0f);
    const float boostGain = std::exp2(std::clamp(boostStops, 0.0f, 4.0f));
    // Neutral knee thresholds relative to clipStart; TODO(A5): recalibrate from clean primary data.
    constexpr float kClipKneeLo = 0.80f;
    constexpr float kNeighborKneeLo = 0.70f;
    constexpr float kNeighborKneeHi = 1.00f;

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t idx = (static_cast<size_t>(y) * w + x) * 3u;
                float r = std::max(0.0f, inRgb[idx + 0]);
                float g = std::max(0.0f, inRgb[idx + 1]);
                float b = std::max(0.0f, inRgb[idx + 2]);
                const float peak = std::max({r, g, b});
                if (peak <= clipStart * kClipKneeLo) continue;

                const float clipMask = smoothstep(clipStart * kClipKneeLo, clipStart, peak);
                if (recoveryEnabled && clipMask > 1e-3f) {
                    static constexpr int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
                    static constexpr int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
                    float cr = 0.0f, cg = 0.0f, cb = 0.0f, wsum = 0.0f;
                    for (int k = 0; k < 8; ++k) {
                        const int sx = std::clamp(x + kDx[k] * ring, 0, w - 1);
                        const int sy = std::clamp(y + kDy[k] * ring, 0, h - 1);
                        const size_t nIdx = (static_cast<size_t>(sy) * w + sx) * 3u;
                        const float nr = std::max(0.0f, inRgb[nIdx + 0]);
                        const float ng = std::max(0.0f, inRgb[nIdx + 1]);
                        const float nb = std::max(0.0f, inRgb[nIdx + 2]);
                        const float np = std::max({nr, ng, nb});
                        const float unclipped = 1.0f - smoothstep(clipStart * kNeighborKneeLo, clipStart * kNeighborKneeHi, np);
                        const float nl = luma709(nr, ng, nb);
                        if (unclipped > 1e-3f && nl > 1e-4f) {
                            const float wt = unclipped * nl;
                            cr += (nr / nl) * wt;
                            cg += (ng / nl) * wt;
                            cb += (nb / nl) * wt;
                            wsum += wt;
                        }
                    }
                    if (wsum > 1e-4f) {
                        const float l = luma709(r, g, b);
                        const float rr = l * (1.0f + (cr / wsum - 1.0f) * satGain);
                        const float rg = l * (1.0f + (cg / wsum - 1.0f) * satGain);
                        const float rb = l * (1.0f + (cb / wsum - 1.0f) * satGain);
                        r = r + (std::max(0.0f, rr) - r) * clipMask;
                        g = g + (std::max(0.0f, rg) - g) * clipMask;
                        b = b + (std::max(0.0f, rb) - b) * clipMask;
                    }
                }
                if (boostStops > 1e-4f) {
                    const float mult = 1.0f + (boostGain - 1.0f) * clipMask;
                    r = std::min(r * mult, 65536.0f);
                    g = std::min(g * mult, 65536.0f);
                    b = std::min(b * mult, 65536.0f);
                }
                outRgb[idx + 0] = r;
                outRgb[idx + 1] = g;
                outRgb[idx + 2] = b;
            }
        }
    });
}

} // namespace

std::vector<MipLevel> buildMipPyramid(const float* srcRgb, int w, int h, int maxLevels, EdgeMode edge) {
    std::vector<MipLevel> mips;
    mips.reserve(static_cast<size_t>(maxLevels));
    MipLevel base{};
    base.width = w;
    base.height = h;
    base.rgb.assign(srcRgb, srcRgb + static_cast<size_t>(w) * h * 3u);
    mips.push_back(std::move(base));
    for (int level = 1; level < maxLevels; ++level) {
        if (mips.back().width <= 2 && mips.back().height <= 2) break;
        mips.push_back(downsample2x(mips.back(), edge));
    }
    return mips;
}

void blurSeparableRgb(
    const float* srcRgb,
    float* dstRgb,
    int w,
    int h,
    float sigma,
    EdgeMode edge,
    float edgeGain
) {
    if (sigma < 0.2f || w <= 0 || h <= 0) {
        std::copy_n(srcRgb, static_cast<size_t>(w) * h * 3u, dstRgb);
        return;
    }
    const int rad = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 64);
    std::vector<float> kernel(static_cast<size_t>(2 * rad + 1));
    const float inv2s2 = 0.5f / (sigma * sigma);
    double sum = 0.0;
    for (int d = -rad; d <= rad; ++d) {
        const float k = std::exp(-static_cast<float>(d * d) * inv2s2);
        kernel[static_cast<size_t>(d + rad)] = k;
        sum += k;
    }
    const float invSum = 1.0f / static_cast<float>(std::max(sum, 1e-8));
    for (float& k : kernel) k *= invSum;

    std::vector<float> tmp(static_cast<size_t>(w) * h * 3u, 0.0f);
    const float mirrorGain = (edge == EdgeMode::Mirrored) ? std::max(0.0f, edgeGain) : 1.0f;

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float* srow = srcRgb + static_cast<size_t>(y) * w * 3u;
            float* trow = tmp.data() + static_cast<size_t>(y) * w * 3u;
            for (int x = 0; x < w; ++x) {
                float r = 0.0f, g = 0.0f, b = 0.0f;
                for (int d = -rad; d <= rad; ++d) {
                    const int rawX = x + d;
                    const bool oob = rawX < 0 || rawX >= w;
                    float es = 1.0f;
                    const int sx = wrapIndex(rawX, w, edge, es);
                    const float wk = kernel[static_cast<size_t>(d + rad)] * es * (oob ? mirrorGain : 1.0f);
                    r += srow[sx * 3 + 0] * wk;
                    g += srow[sx * 3 + 1] * wk;
                    b += srow[sx * 3 + 2] * wk;
                }
                trow[x * 3 + 0] = r;
                trow[x * 3 + 1] = g;
                trow[x * 3 + 2] = b;
            }
        }
    });

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            float* drow = dstRgb + static_cast<size_t>(y) * w * 3u;
            for (int x = 0; x < w; ++x) {
                float r = 0.0f, g = 0.0f, b = 0.0f;
                for (int d = -rad; d <= rad; ++d) {
                    const int rawY = y + d;
                    const bool oob = rawY < 0 || rawY >= h;
                    float es = 1.0f;
                    const int sy = wrapIndex(rawY, h, edge, es);
                    const float wk = kernel[static_cast<size_t>(d + rad)] * es * (oob ? mirrorGain : 1.0f);
                    const size_t idx = (static_cast<size_t>(sy) * w + x) * 3u;
                    r += tmp[idx + 0] * wk;
                    g += tmp[idx + 1] * wk;
                    b += tmp[idx + 2] * wk;
                }
                drow[x * 3 + 0] = r;
                drow[x * 3 + 1] = g;
                drow[x * 3 + 2] = b;
            }
        }
    });
}

Vec3 sampleMipBilinear(const MipLevel& mip, float u, float v) noexcept {
    const float fx = std::clamp(u * static_cast<float>(mip.width) - 0.5f, 0.0f, static_cast<float>(mip.width - 1));
    const float fy = std::clamp(v * static_cast<float>(mip.height) - 0.5f, 0.0f, static_cast<float>(mip.height - 1));
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    const int x1 = std::min(x0 + 1, mip.width - 1);
    const int y1 = std::min(y0 + 1, mip.height - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const float* d = mip.rgb.data();
    const size_t i00 = (static_cast<size_t>(y0) * mip.width + x0) * 3u;
    const size_t i10 = (static_cast<size_t>(y0) * mip.width + x1) * 3u;
    const size_t i01 = (static_cast<size_t>(y1) * mip.width + x0) * 3u;
    const size_t i11 = (static_cast<size_t>(y1) * mip.width + x1) * 3u;
    const float w00 = (1.0f - tx) * (1.0f - ty);
    const float w10 = tx * (1.0f - ty);
    const float w01 = (1.0f - tx) * ty;
    const float w11 = tx * ty;
    return {
        d[i00 + 0] * w00 + d[i10 + 0] * w10 + d[i01 + 0] * w01 + d[i11 + 0] * w11,
        d[i00 + 1] * w00 + d[i10 + 1] * w10 + d[i01 + 1] * w01 + d[i11 + 1] * w11,
        d[i00 + 2] * w00 + d[i10 + 2] * w10 + d[i01 + 2] * w01 + d[i11 + 2] * w11
    };
}

int32_t runDiffusionCpuImpl(
    const rawlab_analog_linear_view_v1* image,
    const rawlab_analog_diffusion_exec_v1* exec
) {
    if (!image || image->struct_size != sizeof(rawlab_analog_linear_view_v1) ||
        !image->rgb || image->width <= 0 || image->height <= 0 ||
        !exec || exec->struct_size != sizeof(rawlab_analog_diffusion_exec_v1) || !exec->params_json) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;

    ParsedDiffusionParams p{};
    if (!parseDiffusionParams(*exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.intensity <= 1e-5f) return RAWLAB_ANALOG_OK;

    const DiffusionRecord* rec = store->findDiffusion(p.family, p.preset);
    if (!rec) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const int32_t gate = checkDiffusionExport(exec->purpose, *rec);
    if (gate != RAWLAB_ANALOG_OK) return gate;

    const int w = image->width;
    const int h = image->height;
    const float effW = image->roi_active
        ? static_cast<float>(static_cast<double>(w) * (image->full_width > 0 ? image->full_width : w) / std::max(1.0, image->roi_span_x))
        : static_cast<float>(w);
    const float effH = image->roi_active
        ? static_cast<float>(static_cast<double>(h) * (image->full_height > 0 ? image->full_height : h) / std::max(1.0, image->roi_span_y))
        : static_cast<float>(h);
    const float sigmaFactor = diffusionSigmaFactor(std::max(effW, effH), p.focalMm);

    std::vector<float> scatterSource;
    buildHighlightScatterSource(image->rgb, scatterSource, w, h, p.boostStops,
                                p.recoveryEnabled, p.recoveryRadius, p.recoverySaturation, p.clipStart);

    const auto mips = buildMipPyramid(scatterSource.data(), w, h, 7, p.edgeMode);

    struct BlurredScale {
        MipLevel mip;
        std::array<float, 3> weight{};
    };
    std::vector<BlurredScale> scales;
    scales.reserve(rec->scaleCount);

    std::array<float, 3> totalWeight{0.0f, 0.0f, 0.0f};
    for (uint32_t k = 0; k < rec->scaleCount && k < 4u; ++k) {
        const float sigmaPx = rec->sigma[k] * sigmaFactor;
        const float wMax = std::max({rec->weight[k][0], rec->weight[k][1], rec->weight[k][2]});
        if (sigmaPx <= 0.05f || wMax <= 1e-6f) continue;

        int level = 0;
        while (level + 1 < static_cast<int>(mips.size()) && (sigmaPx / static_cast<float>(1 << level)) > 4.0f) {
            ++level;
        }
        const float mipScale = static_cast<float>(mips[level].width) / static_cast<float>(w);
        const float levelSigma = sigmaPx * mipScale;
        const float preVar = level > 0 ? (0.42f * static_cast<float>(level)) : 0.0f;
        const float effSigma = std::sqrt(std::max(0.04f, levelSigma * levelSigma - preVar));

        BlurredScale bs{};
        bs.mip.width = mips[level].width;
        bs.mip.height = mips[level].height;
        bs.mip.rgb.resize(mips[level].rgb.size());
        blurSeparableRgb(mips[level].rgb.data(), bs.mip.rgb.data(),
                         bs.mip.width, bs.mip.height, effSigma, p.edgeMode, p.edgeGain);
        for (int c = 0; c < 3; ++c) {
            bs.weight[c] = rec->weight[k][c] * p.intensity;
            totalWeight[c] += bs.weight[c];
        }
        scales.push_back(std::move(bs));
    }

    if (scales.empty()) return RAWLAB_ANALOG_OK;

    std::array<float, 3> normScale{1.0f, 1.0f, 1.0f};
    for (int c = 0; c < 3; ++c) {
        if (totalWeight[c] > 0.90f) {
            normScale[c] = 0.90f / totalWeight[c];
            totalWeight[c] = 0.90f;
        }
    }
    for (auto& s : scales) {
        for (int c = 0; c < 3; ++c) s.weight[c] *= normScale[c];
    }

    const float invW = 1.0f / static_cast<float>(w);
    const float invH = 1.0f / static_cast<float>(h);
    const float directR = 1.0f - totalWeight[0];
    const float directG = 1.0f - totalWeight[1];
    const float directB = 1.0f - totalWeight[2];

    parallelRows(h, [&](int y0, int y1) {
        for (int y = y0; y < y1; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) * invH;
            float* row = image->rgb + static_cast<size_t>(y) * w * 3u;
            for (int x = 0; x < w; ++x) {
                const float u = (static_cast<float>(x) + 0.5f) * invW;
                float sr = 0.0f, sg = 0.0f, sb = 0.0f;
                for (const auto& sc : scales) {
                    const Vec3 sample = (sc.mip.width == w && sc.mip.height == h)
                        ? Vec3{sc.mip.rgb[(static_cast<size_t>(y) * w + x) * 3 + 0],
                               sc.mip.rgb[(static_cast<size_t>(y) * w + x) * 3 + 1],
                               sc.mip.rgb[(static_cast<size_t>(y) * w + x) * 3 + 2]}
                        : sampleMipBilinear(sc.mip, u, v);
                    sr += sample.r * sc.weight[0];
                    sg += sample.g * sc.weight[1];
                    sb += sample.b * sc.weight[2];
                }
                row[x * 3 + 0] = directR * row[x * 3 + 0] + sr;
                row[x * 3 + 1] = directG * row[x * 3 + 1] + sg;
                row[x * 3 + 2] = directB * row[x * 3 + 2] + sb;
            }
        }
    });

    return RAWLAB_ANALOG_OK;
}

} // namespace rawlab::analog
