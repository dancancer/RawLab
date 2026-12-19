#include "test_harness.h"
#include "backends/cpu_hwy/lut_hwy.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/color/photo_calibration.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_effects.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/color/photo_rendering.h"
#include "domain/effects/photo_sharpen_v2.h"
#include "base/simd_float.h"

#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core/utility.hpp>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

using rawlab::test::checkPass;
using sony2fuji::ImageData;
using sony2fuji::RGB;

struct ThreadCountGuard {
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    int previous = cv::getNumThreads();
    explicit ThreadCountGuard(int target) { cv::setNumThreads(target); }
    ~ThreadCountGuard() { cv::setNumThreads(previous); }
#else
    explicit ThreadCountGuard(int) {}
#endif
};

int multiThreadCount() {
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    return std::max(4, cv::getNumberOfCPUs());
#else
    return 1;
#endif
}

inline float smooth01(float x) {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

inline float refDecodeSrgb(float x) {
    return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
}

inline float refEncodeSrgb(float x) {
    return x <= 0.0031308f ? 12.92f * x : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
}

inline float refLuma(const RGB& p) {
    return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
}

inline bool isFiniteRgb(const RGB& p) {
    return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
}

ImageData makeRichTestImage(int w, int h, bool injectSpecial = false) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        const float fy = h > 1 ? static_cast<float>(y) / static_cast<float>(h - 1) : 0.35f;
        for (int x = 0; x < w; ++x) {
            const float fx = w > 1 ? static_cast<float>(x) / static_cast<float>(w - 1) : 0.45f;
            const float step = ((x % 17) < 3 || (y % 19) < 3) ? 0.32f : 0.0f;
            const float fine = ((x + y) & 1) ? 0.045f : -0.045f;
            float r = std::clamp(0.12f + 0.55f * fx + step + fine, 0.0f, 1.0f);
            float g = std::clamp(0.10f + 0.52f * fy + 0.5f * step - 0.5f * fine, 0.0f, 1.0f);
            float b = std::clamp(0.16f + 0.48f * (1.0f - fx * fy) + 0.8f * step, 0.0f, 1.0f);
            if ((x % 17) == 3) { r = 0.84f; g = 0.11f; b = 0.88f; } // purple fringe
            if ((x % 17) == 4) { r = 0.11f; g = 0.86f; b = 0.14f; } // green fringe
            img.pixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = RGB(r, g, b);
        }
    }
    if (injectSpecial && w >= 5 && h >= 5) {
        img.at(0, 0) = RGB(0.0f, 0.0f, 0.0f);
        img.at(1, 0) = RGB(1.0f, 1.0f, 1.0f);
        img.at(2, 0) = RGB(0.42f, 0.42f, 0.42f);
        img.at(w / 2, h / 2) = RGB(std::numeric_limits<float>::quiet_NaN(), 0.5f, 0.5f);
        img.at(w - 1, h / 2) = RGB(0.5f, std::numeric_limits<float>::infinity(), 0.5f);
        img.at(w / 2, h - 1) = RGB(-0.20f, 0.50f, 1.25f);
    }
    return img;
}

float maxChannelDiff(const ImageData& a, const ImageData& b, bool* nonFiniteMatch = nullptr) {
    if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) {
        return std::numeric_limits<float>::infinity();
    }
    float maxDiff = 0.0f;
    bool nfOk = true;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        const float pa[3] = {a.pixels[i].r, a.pixels[i].g, a.pixels[i].b};
        const float pb[3] = {b.pixels[i].r, b.pixels[i].g, b.pixels[i].b};
        for (int c = 0; c < 3; ++c) {
            if (std::isnan(pa[c]) && std::isnan(pb[c])) continue;
            if (std::isinf(pa[c]) && std::isinf(pb[c]) && std::signbit(pa[c]) == std::signbit(pb[c])) continue;
            if (!std::isfinite(pa[c]) || !std::isfinite(pb[c])) {
                nfOk = false;
                continue;
            }
            maxDiff = std::max(maxDiff, std::abs(pa[c] - pb[c]));
        }
    }
    if (nonFiniteMatch) *nonFiniteMatch = nfOk;
    return maxDiff;
}

bool imagesBitEqual(const ImageData& a, const ImageData& b) {
    if (a.width != b.width || a.height != b.height || a.pixels.size() != b.pixels.size()) return false;
    return a.pixels.empty() ||
        std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(RGB)) == 0;
}

std::vector<float> refSeparableGaussian(const std::vector<float>& src, int w, int h, float sigma, int maxRadius) {
    const int r = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, maxRadius);
    std::vector<float> weights(static_cast<size_t>(2 * r + 1));
    const float invTwoSigmaSq = 0.5f / (sigma * sigma);
    float sum = 0.0f;
    for (int k = -r; k <= r; ++k) {
        const float wt = std::exp(-float(k * k) * invTwoSigmaSq);
        weights[static_cast<size_t>(k + r)] = wt;
        sum += wt;
    }
    for (float& wt : weights) wt /= sum;

    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<float> horiz(count, 0.0f), out(count, 0.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int k = -r; k <= r; ++k) {
                const int sx = std::clamp(x + k, 0, w - 1);
                acc += src[static_cast<size_t>(y) * w + sx] * weights[static_cast<size_t>(k + r)];
            }
            horiz[static_cast<size_t>(y) * w + x] = acc;
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int k = -r; k <= r; ++k) {
                const int sy = std::clamp(y + k, 0, h - 1);
                acc += horiz[static_cast<size_t>(sy) * w + x] * weights[static_cast<size_t>(k + r)];
            }
            out[static_cast<size_t>(y) * w + x] = acc;
        }
    }
    return out;
}

std::vector<float> refComputeSharpenEdgeMask(const std::vector<float>& luma, int w, int h, float radius, float masking) {
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<float> outMask(count, 1.0f);
    if (!std::isfinite(masking) || masking <= 0.0f) return outMask;
    const auto range = sony2fuji::sharpenMaskRange(masking);
    const float clampedRadius = std::clamp(std::isfinite(radius) ? radius : 1.0f, 0.5f, 3.0f);

    std::vector<float> sobel(count, 0.0f), maxH(count, 0.0f), dilated(count, 0.0f);
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1);
        const int y2 = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - 1);
            const int x2 = std::min(w - 1, x + 1);
            const float gx = ((luma[size_t(y0) * w + x2] + 2.0f * luma[size_t(y) * w + x2] + luma[size_t(y2) * w + x2]) -
                              (luma[size_t(y0) * w + x0] + 2.0f * luma[size_t(y) * w + x0] + luma[size_t(y2) * w + x0])) * 0.125f;
            const float gy = ((luma[size_t(y2) * w + x0] + 2.0f * luma[size_t(y2) * w + x] + luma[size_t(y2) * w + x2]) -
                              (luma[size_t(y0) * w + x0] + 2.0f * luma[size_t(y0) * w + x] + luma[size_t(y0) * w + x2])) * 0.125f;
            sobel[size_t(y) * w + x] = std::hypot(gx, gy);
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - 1);
            const int x2 = std::min(w - 1, x + 1);
            maxH[size_t(y) * w + x] = std::max({sobel[size_t(y) * w + x0], sobel[size_t(y) * w + x], sobel[size_t(y) * w + x2]});
        }
    }
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1);
        const int y2 = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            dilated[size_t(y) * w + x] = std::max({maxH[size_t(y0) * w + x], maxH[size_t(y) * w + x], maxH[size_t(y2) * w + x]});
        }
    }
    const auto field = refSeparableGaussian(dilated, w, h, 0.5f * clampedRadius, 5);
    for (size_t i = 0; i < count; ++i) {
        outMask[i] = smooth01((field[i] - range.low) / range.span);
    }
    return outMask;
}

void refApplySharpenV2(ImageData& img, float amount, const sony2fuji::SharpenV2Options& opts) {
    const int w = img.width, h = img.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    const float radius = std::clamp(opts.radius, 0.5f, 3.0f);
    const auto c = sony2fuji::sharpenV2Coefficients(amount, opts);

    std::vector<float> luma(count, 0.0f);
    for (size_t i = 0; i < count; ++i) {
        const auto& p = img.pixels[i];
        if (!isFiniteRgb(p)) continue;
        luma[i] = refLuma(RGB(std::clamp(p.r, 0.0f, 1.0f), std::clamp(p.g, 0.0f, 1.0f), std::clamp(p.b, 0.0f, 1.0f)));
    }
    const auto blur = refSeparableGaussian(luma, w, h, radius, 9);
    const auto mask = refComputeSharpenEdgeMask(luma, w, h, radius, opts.masking);
    for (size_t i = 0; i < count; ++i) {
        auto& p = img.pixels[i];
        if (!isFiniteRgb(p)) continue;
        if (mask[i] <= 0.0f) continue;
        const float diff = luma[i] - blur[i];
        const float dw = c.coring <= 1e-4f ? 1.0f : smooth01(std::abs(diff) / c.coring);
        float delta = std::clamp(mask[i] * dw * c.detailGain * diff, -0.35f, 0.35f);
        if (delta == 0.0f) continue;
        const float minC = std::min({p.r, p.g, p.b});
        const float maxC = std::max({p.r, p.g, p.b});
        if (minC >= 0.0f && maxC <= 1.0f) delta = std::clamp(delta, -minC, 1.0f - maxC);
        p.r = std::clamp(p.r + delta, 0.0f, 1.0f);
        p.g = std::clamp(p.g + delta, 0.0f, 1.0f);
        p.b = std::clamp(p.b + delta, 0.0f, 1.0f);
    }
}

void refApplyTexture(ImageData& img, float amount, int srcW = 0, int srcH = 0) {
    amount = std::clamp(amount, -1.0f, 1.0f);
    const int w = img.width, h = img.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    const float sigma = sony2fuji::textureBlurSigma(srcW > 0 ? srcW : w, srcH > 0 ? srcH : h);
    const int radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 2, 12);
    std::vector<float> weights(static_cast<size_t>(2 * radius + 1));
    float wSum = 0.0f;
    const float invTwoSigmaSq = 0.5f / (sigma * sigma);
    for (int k = -radius; k <= radius; ++k) {
        const float wt = std::exp(-float(k * k) * invTwoSigmaSq);
        weights[static_cast<size_t>(k + radius)] = wt;
        wSum += wt;
    }
    for (float& wt : weights) wt /= wSum;

    std::vector<float> root(count, 0.0f), luma(count, 0.0f), horiz(count, 0.0f);
    std::vector<uint8_t> valid(count, 0);
    for (size_t i = 0; i < count; ++i) {
        const auto& enc = img.pixels[i];
        if (!isFiniteRgb(enc)) continue;
        valid[i] = 1;
        const RGB p(refDecodeSrgb(enc.r), refDecodeSrgb(enc.g), refDecodeSrgb(enc.b));
        luma[i] = std::max(0.0f, p.g + 0.2126f * (p.r - p.g) + 0.0722f * (p.b - p.g));
        root[i] = std::sqrt(luma[i]);
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                acc += root[size_t(y) * w + std::clamp(x + k, 0, w - 1)] * weights[static_cast<size_t>(k + radius)];
            }
            horiz[size_t(y) * w + x] = acc;
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * w + x;
            if (!valid[idx] || luma[idx] <= 0.0f) continue;
            float blur = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                blur += horiz[size_t(std::clamp(y + k, 0, h - 1)) * w + x] * weights[static_cast<size_t>(k + radius)];
            }
            const float r = root[idx];
            const float detail = r - blur;
            const float weight = smooth01(r / 0.08f) * (1.0f - 0.45f * smooth01((r - 0.85f) / 0.15f));
            const float delta = amount > 0.0f
                ? 0.85f * amount * weight * (detail / (1.0f + (detail * detail) / 0.015f))
                : 0.75f * amount * weight * detail;
            if (std::abs(delta) < 1e-8f) continue;
            const float adj = std::max(0.0f, r + delta);
            const float gain = adj * adj / luma[idx] - 1.0f;
            auto& enc = img.pixels[idx];
            const bool bounded = enc.r >= 0 && enc.r <= 1 && enc.g >= 0 && enc.g <= 1 && enc.b >= 0 && enc.b <= 1;
            const RGB p(refDecodeSrgb(enc.r), refDecodeSrgb(enc.g), refDecodeSrgb(enc.b));
            if (bounded) {
                float scale = 1.0f;
                const float vals[3] = {p.r, p.g, p.b};
                const float ds[3] = {p.r * gain, p.g * gain, p.b * gain};
                for (int c = 0; c < 3; ++c) {
                    if (ds[c] > 0) scale = std::min(scale, (1.0f - vals[c]) / ds[c]);
                    if (ds[c] < 0) scale = std::min(scale, -vals[c] / ds[c]);
                }
                const RGB moved(p.r + scale * ds[0], p.g + scale * ds[1], p.b + scale * ds[2]);
                enc = RGB(refEncodeSrgb(std::clamp(moved.r, 0.0f, 1.0f)),
                          refEncodeSrgb(std::clamp(moved.g, 0.0f, 1.0f)),
                          refEncodeSrgb(std::clamp(moved.b, 0.0f, 1.0f)));
            } else if (gain < 0.0f) {
                enc = RGB(refEncodeSrgb(p.r * (1.0f + gain)),
                          refEncodeSrgb(p.g * (1.0f + gain)),
                          refEncodeSrgb(p.b * (1.0f + gain)));
            }
        }
    }
}

void refApplyDefringe(ImageData& img, const sony2fuji::DefringeOptions& opts) {
    const int w = img.width, h = img.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<float> pLuma(count, 0.0f), minH(count, 0.0f), maxH(count, 0.0f);
    for (size_t i = 0; i < count; ++i) {
        const auto& p = img.pixels[i];
        if (!isFiniteRgb(p)) continue;
        pLuma[i] = std::sqrt(std::clamp(refLuma(p), 0.0f, 4.0f));
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float lo = pLuma[size_t(y) * w + x], hi = lo;
            for (int k = -3; k <= 3; ++k) {
                const float v = pLuma[size_t(y) * w + std::clamp(x + k, 0, w - 1)];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            minH[size_t(y) * w + x] = lo;
            maxH[size_t(y) * w + x] = hi;
        }
    }
    const auto wt = sony2fuji::defringeWeights(opts);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * w + x;
            auto& p = img.pixels[idx];
            if (!isFiniteRgb(p)) continue;
            float pMin = minH[idx], pMax = maxH[idx];
            for (int ky = -3; ky <= 3; ++ky) {
                const size_t si = size_t(std::clamp(y + ky, 0, h - 1)) * w + x;
                pMin = std::min(pMin, minH[si]);
                pMax = std::max(pMax, maxH[si]);
            }
            const float edgeW = smooth01(((pMax - pMin) - 0.08f) / 0.18f);
            if (edgeW <= 0.0f) continue;
            const float sr = refEncodeSrgb(std::clamp(p.r, 0.0f, 1.0f));
            const float sg = refEncodeSrgb(std::clamp(p.g, 0.0f, 1.0f));
            const float sb = refEncodeSrgb(std::clamp(p.b, 0.0f, 1.0f));
            const float hi = std::max({sr, sg, sb});
            const float lo = std::min({sr, sg, sb});
            const float delta = hi - lo;
            if (delta <= 1e-4f || hi <= 1e-4f) continue;
            float hue = (hi == sr) ? 60.0f * (sg - sb) / delta
                      : (hi == sg) ? 60.0f * ((sb - sr) / delta + 2.0f)
                                   : 60.0f * ((sr - sg) / delta + 4.0f);
            if (hue < 0.0f) hue += 360.0f;
            const float satW = smooth01(((delta / hi) - 0.05f) / 0.15f);
            if (satW <= 0.0f) continue;
            auto hdist = [](float a, float b) { const float d = std::abs(a - b); return std::min(d, 360.0f - d); };
            const float wp = wt.purpleNorm > 0 ? wt.purpleNorm * (1.0f - smooth01(hdist(hue, wt.purpleCenter) / 45.0f)) : 0.0f;
            const float wg = wt.greenNorm > 0 ? wt.greenNorm * (1.0f - smooth01(hdist(hue, wt.greenCenter) / 45.0f)) : 0.0f;
            const float sup = std::clamp(edgeW * satW * std::max(wp, wg), 0.0f, 1.0f);
            if (sup <= 0.0f) continue;
            const float yLum = refLuma(p);
            p.r += (yLum - p.r) * sup;
            p.g += (yLum - p.g) * sup;
            p.b += (yLum - p.b) * sup;
        }
    }
}

void refApplyLegacyNrAndSharpen(ImageData& img, float nr, float sharp) {
    auto boxPass = [&](auto fn) {
        const int w = img.width, h = img.height;
        const std::vector<RGB> src = img.pixels;
        for (int y = 0; y < h; ++y) {
            const int y0 = std::max(0, y - 1), y2 = std::min(h - 1, y + 1);
            for (int x = 0; x < w; ++x) {
                const int x0 = std::max(0, x - 1), x2 = std::min(w - 1, x + 1);
                auto rowSum = [&](int r) {
                    const RGB& a = src[size_t(r) * w + x0];
                    const RGB& b = src[size_t(r) * w + x];
                    const RGB& c = src[size_t(r) * w + x2];
                    return RGB(a.r + b.r + c.r, a.g + b.g + c.g, a.b + b.b + c.b);
                };
                RGB s = rowSum(y0);
                const RGB m = rowSum(y);
                const RGB bt = rowSum(y2);
                s.r += m.r + bt.r; s.g += m.g + bt.g; s.b += m.b + bt.b;
                img.pixels[size_t(y) * w + x] = fn(src[size_t(y) * w + x], RGB(s.r / 9.0f, s.g / 9.0f, s.b / 9.0f));
            }
        }
    };
    if (nr > 0.0f) {
        const float t = std::clamp(nr, 0.0f, 1.0f) * 0.4f;
        boxPass([t](const RGB& cur, const RGB& b) {
            return RGB(cur.r + (b.r - cur.r) * t, cur.g + (b.g - cur.g) * t, cur.b + (b.b - cur.b) * t);
        });
    }
    if (sharp > 0.0f) {
        const float s = std::clamp(sharp, 0.0f, 2.0f);
        boxPass([s](const RGB& cur, const RGB& b) {
            return RGB(std::clamp(cur.r + s * (cur.r - b.r), 0.0f, 1.0f),
                       std::clamp(cur.g + s * (cur.g - b.g), 0.0f, 1.0f),
                       std::clamp(cur.b + s * (cur.b - b.b), 0.0f, 1.0f));
        });
    }
}

void refApplyOutputSharpening(ImageData& img, sony2fuji::OutputSharpening level) {
    if (level == sony2fuji::OutputSharpening::Off || img.width <= 1 || img.height <= 1) return;
    const float strength = level == sony2fuji::OutputSharpening::Low ? 0.20f
                         : level == sony2fuji::OutputSharpening::Standard ? 0.40f : 0.70f;
    const int w = img.width, h = img.height;
    std::vector<float> luma(size_t(w) * h);
    for (size_t i = 0; i < luma.size(); ++i) luma[i] = refLuma(img.pixels[i]);
    auto rowH = [&](int r, int x) {
        const int x0 = std::max(0, x - 1), x2 = std::min(w - 1, x + 1);
        return (luma[size_t(r) * w + x0] + 2.0f * luma[size_t(r) * w + x] + luma[size_t(r) * w + x2]) * 0.25f;
    };
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1), y2 = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * w + x;
            const float blur = (rowH(y0, x) + 2.0f * rowH(y, x) + rowH(y2, x)) * 0.25f;
            const float detail = luma[idx] - blur;
            const float wt = std::clamp((std::abs(detail) - 0.008f) / 0.032f, 0.0f, 1.0f);
            const float delta = std::clamp(detail * wt * strength, -0.15f, 0.15f);
            auto& p = img.pixels[idx];
            p.r = std::clamp(p.r + delta, 0.0f, 1.0f);
            p.g = std::clamp(p.g + delta, 0.0f, 1.0f);
            p.b = std::clamp(p.b + delta, 0.0f, 1.0f);
        }
    }
}

void testSimdMicroKernels() {
    const auto& lut = sony2fuji::simd::SrgbTransferLut::instance();
    float maxDecErr = 0.0f, maxEncErr = 0.0f;
    for (int i = 0; i <= 10000; ++i) {
        const float x = static_cast<float>(i) / 10000.0f;
        maxDecErr = std::max(maxDecErr, std::abs(lut.decode(x) - refDecodeSrgb(x)));
        maxEncErr = std::max(maxEncErr, std::abs(lut.encode(x) - refEncodeSrgb(x)));
    }
    checkPass(maxDecErr < 1e-6f && maxEncErr < 1e-6f,
              "SrgbTransferLut matches std::pow within 1e-6 (dec=" + std::to_string(maxDecErr) +
              ", enc=" + std::to_string(maxEncErr) + ")");
    checkPass(lut.decode(0.0f) == 0.0f && lut.decode(1.0f) == 1.0f &&
              lut.encode(0.0f) == 0.0f && lut.encode(1.0f) == 1.0f,
              "SrgbTransferLut preserves exact 0.0 and 1.0 endpoints");
    checkPass(std::abs(lut.decode(1.35f) - refDecodeSrgb(1.35f)) == 0.0f &&
              std::abs(lut.encode(1.35f) - refEncodeSrgb(1.35f)) == 0.0f &&
              lut.decode(-0.1f) == refDecodeSrgb(-0.1f) &&
              lut.encode(-0.1f) == refEncodeSrgb(-0.1f),
              "SrgbTransferLut matches exact extended transfer outside [0, 1]");
    {
        // Pass through volatile so the compiler cannot constant-fold away runtime LUT indexing on NaN/Inf.
        const volatile float posNan = std::numeric_limits<float>::quiet_NaN();
        const volatile float negNan = -std::numeric_limits<float>::quiet_NaN();
        const volatile float posInf = std::numeric_limits<float>::infinity();
        const volatile float negInf = -std::numeric_limits<float>::infinity();
        const volatile float hugeFinite = 1e20f;
        checkPass(std::isnan(lut.decode(posNan)) && std::isnan(lut.decode(negNan)) &&
                  std::isnan(lut.encode(posNan)) && std::isnan(lut.encode(negNan)),
                  "SrgbTransferLut propagates NaN safely without UB or out-of-bounds table access");
        checkPass(std::isinf(lut.decode(posInf)) && lut.decode(posInf) > 0.0f &&
                  std::isinf(lut.decode(negInf)) && lut.decode(negInf) < 0.0f &&
                  std::isinf(lut.encode(posInf)) && lut.encode(posInf) > 0.0f &&
                  std::isinf(lut.encode(negInf)) && lut.encode(negInf) < 0.0f &&
                  std::isinf(lut.decode(hugeFinite)),
                  "SrgbTransferLut preserves signed Inf and extended huge-finite transfer behavior");
    }

    for (int width : {1, 2, 3, 4, 5, 7, 15, 16, 17, 31, 33, 131}) {
        std::vector<float> r0(width), r1(width), r2(width), dst(width), dst2(width);
        for (int x = 0; x < width; ++x) {
            r0[x] = 0.1f + 0.7f * std::abs(std::sin(x * 0.37f));
            r1[x] = 0.1f + 0.7f * std::abs(std::cos(x * 0.53f));
            r2[x] = 0.1f + 0.7f * std::abs(std::sin(x * 0.91f + 1.0f));
        }

        const float w5[5] = {0.1f, 0.2f, 0.4f, 0.2f, 0.1f};
        sony2fuji::simd::convolveRowHorizontal(r1.data(), dst.data(), width, w5, 2);
        float maxConvErr = 0.0f;
        for (int x = 0; x < width; ++x) {
            float ref = 0.0f;
            for (int k = -2; k <= 2; ++k) ref += r1[std::clamp(x + k, 0, width - 1)] * w5[k + 2];
            maxConvErr = std::max(maxConvErr, std::abs(dst[x] - ref));
        }
        checkPass(maxConvErr < 1e-6f, "convolveRowHorizontal exact for width=" + std::to_string(width));

        const float* rows[3] = {r0.data(), r1.data(), r2.data()};
        const float w3[3] = {0.25f, 0.5f, 0.25f};
        sony2fuji::simd::convolveRowVertical(rows, dst.data(), width, w3, 3);
        float maxVErr = 0.0f;
        for (int x = 0; x < width; ++x) {
            const float ref = r0[x] * 0.25f + r1[x] * 0.5f + r2[x] * 0.25f;
            maxVErr = std::max(maxVErr, std::abs(dst[x] - ref));
        }
        checkPass(maxVErr < 1e-6f, "convolveRowVertical exact for width=" + std::to_string(width));

        sony2fuji::simd::minMaxRowHorizontal(r1.data(), dst.data(), dst2.data(), width, 3);
        bool mmOk = true;
        for (int x = 0; x < width; ++x) {
            float lo = r1[x], hi = r1[x];
            for (int k = -3; k <= 3; ++k) {
                const float v = r1[std::clamp(x + k, 0, width - 1)];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
            if (dst[x] != lo || dst2[x] != hi) mmOk = false;
        }
        checkPass(mmOk, "minMaxRowHorizontal(r=3) exact for width=" + std::to_string(width));

        sony2fuji::simd::max3RowHorizontal(r1.data(), dst.data(), width);
        bool m3Ok = true;
        for (int x = 0; x < width; ++x) {
            const float ref = std::max({r1[std::max(0, x - 1)], r1[x], r1[std::min(width - 1, x + 1)]});
            if (dst[x] != ref) m3Ok = false;
        }
        checkPass(m3Ok, "max3RowHorizontal exact for width=" + std::to_string(width));

        sony2fuji::simd::sobelMagnitudeRow(r0.data(), r1.data(), r2.data(), dst.data(), width);
        float maxSobelErr = 0.0f;
        for (int x = 0; x < width; ++x) {
            const int x0 = std::max(0, x - 1), x2 = std::min(width - 1, x + 1);
            const float gx = ((r0[x2] + 2.0f * r1[x2] + r2[x2]) - (r0[x0] + 2.0f * r1[x0] + r2[x0])) * 0.125f;
            const float gy = ((r2[x0] + 2.0f * r2[x] + r2[x2]) - (r0[x0] + 2.0f * r0[x] + r0[x2])) * 0.125f;
            maxSobelErr = std::max(maxSobelErr, std::abs(dst[x] - std::hypot(gx, gy)));
        }
        checkPass(maxSobelErr < 1e-6f, "sobelMagnitudeRow exact for width=" + std::to_string(width));
    }
}

void testOracleParityAcrossSizes() {
    const std::vector<std::pair<int, int>> sizes = {
        {1, 1}, {1, 5}, {5, 1}, {2, 2}, {3, 5}, {7, 13}, {65, 129}, {131, 137}, {256, 200}, {317, 271}
    };

    for (const auto& [w, h] : sizes) {
        const std::string dim = std::to_string(w) + "x" + std::to_string(h);
        const ImageData base = makeRichTestImage(w, h, true);

        // 1. SharpenV2 + computeSharpenEdgeMask (masking=0 and masking=65, multiple radii)
        for (float radius : {0.5f, 1.5f, 3.0f}) {
            for (float masking : {0.0f, 65.0f}) {
                sony2fuji::SharpenV2Options opts;
                opts.luminanceV2 = true;
                opts.radius = radius;
                opts.detail = 30.0f;
                opts.masking = masking;
                ImageData actual = base, expected = base;
                sony2fuji::applySharpenV2(actual, 0.9f, opts);
                refApplySharpenV2(expected, 0.9f, opts);
                bool nfOk = true;
                const float diff = maxChannelDiff(actual, expected, &nfOk);
                checkPass(nfOk && diff < 1e-5f,
                          "applySharpenV2 oracle parity " + dim + " r=" + std::to_string(radius) +
                          " mask=" + std::to_string(int(masking)) + " (diff=" + std::to_string(diff) + ")");
            }
        }
        {
            std::vector<float> luma(size_t(w) * h);
            for (size_t i = 0; i < luma.size(); ++i) {
                const auto& p = base.pixels[i];
                luma[i] = isFiniteRgb(p) ? refLuma(RGB(std::clamp(p.r, 0.f, 1.f), std::clamp(p.g, 0.f, 1.f), std::clamp(p.b, 0.f, 1.f))) : 0.0f;
            }
            std::vector<float> actualMask;
            sony2fuji::computeSharpenEdgeMask(luma, w, h, 2.2f, 65.0f, actualMask);
            const auto expectedMask = refComputeSharpenEdgeMask(luma, w, h, 2.2f, 65.0f);
            float maxMaskDiff = 0.0f;
            for (size_t i = 0; i < luma.size(); ++i) {
                maxMaskDiff = std::max(maxMaskDiff, std::abs(actualMask[i] - expectedMask[i]));
            }
            checkPass(actualMask.size() == expectedMask.size() && maxMaskDiff < 1e-5f,
                      "computeSharpenEdgeMask oracle parity " + dim + " (diff=" + std::to_string(maxMaskDiff) + ")");
        }

        // 2. applyTexture (+ and - amounts, including large-diagonal sourceWidth/Height for radius=12)
        for (float amt : {0.75f, -0.65f}) {
            ImageData actual = base, expected = base;
            sony2fuji::applyTexture(actual, amt, 6000, 4000);
            refApplyTexture(expected, amt, 6000, 4000);
            bool nfOk = true;
            const float diff = maxChannelDiff(actual, expected, &nfOk);
            checkPass(nfOk && diff < 1e-5f,
                      "applyTexture oracle parity " + dim + " amt=" + std::to_string(amt) +
                      " (diff=" + std::to_string(diff) + ")");
        }

        // 3. applyDefringe
        {
            sony2fuji::DefringeOptions opts;
            opts.purpleAmount = 14.0f;
            opts.purpleHue = 55.0f;
            opts.greenAmount = 12.0f;
            opts.greenHue = 45.0f;
            ImageData actual = base, expected = base;
            sony2fuji::applyDefringe(actual, opts);
            refApplyDefringe(expected, opts);
            bool nfOk = true;
            const float diff = maxChannelDiff(actual, expected, &nfOk);
            checkPass(nfOk && diff < 1e-5f,
                      "applyDefringe oracle parity " + dim + " (diff=" + std::to_string(diff) + ")");
        }

        // 4. Legacy NR + Sharpening (applyBlurredDetail) on finite image
        {
            const ImageData finiteImg = makeRichTestImage(w, h, false);
            ImageData actual = finiteImg, expected = finiteImg;
            sony2fuji::applyDetailAdjustments(actual, 0.45f, 0.85f, 0.0f, w, h, sony2fuji::ProcessingVersion::BasicV3);
            refApplyLegacyNrAndSharpen(expected, 0.45f, 0.85f);
            const float diff = maxChannelDiff(actual, expected);
            checkPass(imagesBitEqual(actual, expected) && diff == 0.0f,
                      "applyBlurredDetail(NR+Sharpen) bit-exact oracle parity " + dim);
        }

        // 5. applyOutputSharpening
        {
            const ImageData finiteImg = makeRichTestImage(w, h, false);
            ImageData actual = finiteImg, expected = finiteImg;
            sony2fuji::applyOutputSharpening(actual, sony2fuji::OutputSharpening::High);
            refApplyOutputSharpening(expected, sony2fuji::OutputSharpening::High);
            const float diff = maxChannelDiff(actual, expected);
            checkPass(diff < 1e-6f,
                      "applyOutputSharpening oracle parity " + dim + " (diff=" + std::to_string(diff) + ")");
        }

        // 6. resizeBilinear
        {
            const ImageData finiteImg = makeRichTestImage(w, h, false);
            const uint32_t tw = static_cast<uint32_t>(std::max(1, (w * 3) / 4 + 1));
            const uint32_t th = static_cast<uint32_t>(std::max(1, (h * 2) / 3 + 1));
            const ImageData actual = sony2fuji::resizeBilinear(finiteImg, tw, th);
            ImageData expected(static_cast<int>(tw), static_cast<int>(th));
            const double sx = tw == 1 ? 0.0 : double(w - 1) / double(tw - 1);
            const double sy = th == 1 ? 0.0 : double(h - 1) / double(th - 1);
            for (uint32_t y = 0; y < th; ++y)
                for (uint32_t x = 0; x < tw; ++x)
                    expected.pixels[size_t(y) * tw + x] = sony2fuji::sampleBilinear(finiteImg, x * sx, y * sy);
            checkPass(imagesBitEqual(actual, expected),
                      "resizeBilinear bit-exact oracle parity " + dim);
        }

        // 7. applyPhotoEffects & applyPhotoEffectsROI
        {
            const ImageData finiteImg = makeRichTestImage(w, h, false);
            sony2fuji::PhotoEffectsOptions fx;
            fx.vignetteAmount = -45.0f;
            fx.vignetteMidpoint = 40.0f;
            fx.vignetteRoundness = -35.0f;
            fx.vignetteHighlights = 60.0f;
            fx.grainAmount = 35.0f;
            fx.grainSize = 28.0f;
            fx.grainRoughness = 55.0f;
            fx.grainToneCurve = sony2fuji::GrainToneCurve::NegativeAsymmetric;
            ImageData actual = finiteImg, expected = finiteImg;
            sony2fuji::applyPhotoEffects(actual, fx);
            const sony2fuji::PhotoEffectSampler sampler(fx, w, h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    expected.at(x, y) = sampler.applySRGB(expected.at(x, y), x, y);
            const float diff = maxChannelDiff(actual, expected);
            checkPass(diff < 1e-6f,
                      "applyPhotoEffects oracle parity " + dim + " (diff=" + std::to_string(diff) + ")");

            if (w >= 7 && h >= 7) {
                sony2fuji::SubRectMap roi;
                roi.fullWidth = w * 2;
                roi.fullHeight = h * 2;
                roi.sourceX0 = w / 3.0;
                roi.sourceY0 = h / 3.0;
                roi.sourceSpanX = double(w);
                roi.sourceSpanY = double(h);
                ImageData actualRoi = finiteImg, expectedRoi = finiteImg;
                sony2fuji::applyPhotoEffectsROI(actualRoi, fx, roi);
                const sony2fuji::PhotoEffectSampler roiSampler(fx, roi.fullWidth, roi.fullHeight);
                for (int y = 0; y < h; ++y) {
                    const int gy = std::clamp(int(std::lround(roi.sourceY0 + (y + 0.5) * roi.sourceSpanY / h - 0.5)),
                                              0, roi.fullHeight - 1);
                    for (int x = 0; x < w; ++x) {
                        const int gx = std::clamp(int(std::lround(roi.sourceX0 + (x + 0.5) * roi.sourceSpanX / w - 0.5)),
                                                  0, roi.fullWidth - 1);
                        expectedRoi.at(x, y) = roiSampler.applySRGB(expectedRoi.at(x, y), gx, gy);
                    }
                }
                const float roiDiff = maxChannelDiff(actualRoi, expectedRoi);
                checkPass(roiDiff < 1e-6f,
                          "applyPhotoEffectsROI oracle parity " + dim + " (diff=" + std::to_string(roiDiff) + ")");
            }
        }
    }
}

void testPreLookFusionParity() {
    const int w = 131, h = 97;
    const ImageData base = makeRichTestImage(w, h, false);

    sony2fuji::RenderParams params;
    params.inputType = sony2fuji::RenderInputType::Buffer;
    params.processingVersion = sony2fuji::ProcessingVersion::BasicV3;
    params.calibration.shadowTint = -25.0f;
    params.calibration.redHue = 30.0f;
    params.calibration.redSaturation = 20.0f;
    params.calibration.blueHue = -25.0f;

    sony2fuji::CpuStagePass pass;
    pass.kind = sony2fuji::CpuStagePass::Kind::Full;
    pass.basicV3 = true;
    pass.basicTone = {-0.35f, 0.40f};
    pass.applyMatrix = true;
    pass.toSrgb = {{{1.08f, -0.05f, -0.03f}, {-0.02f, 1.04f, -0.02f}, {0.01f, -0.04f, 1.03f}}};
    pass.exposureWB = RGB(1.12f, 1.0f, 0.94f);
    pass.analysisWidth = w;
    pass.analysisHeight = h;

    ImageData fused = base;
    auto paramsCopy = params;
    checkPass(sony2fuji::runCpuStageChain(fused, paramsCopy, pass) == sony2fuji::RenderStatus::Ok,
              "runCpuStageChain fused pre-look succeeds");

    // Independent sequential reference
    ImageData ref = base;
    const auto field = sony2fuji::buildBasicToneV3Field(ref, pass.toSrgb, pass.exposureWB, w, h);
    for (auto& p : ref.pixels) {
        p = sony2fuji::ColorConverter::applyMatrix(p, pass.toSrgb);
        p.r *= pass.exposureWB.r;
        p.g *= pass.exposureWB.g;
        p.b *= pass.exposureWB.b;
    }
    sony2fuji::applyCameraCalibration(ref, params.calibration);
    sony2fuji::applyBasicToneV3WithField(ref, pass.basicTone, field);
    checkPass(sony2fuji::applyPhotoLook(ref, nullptr, nullptr, 1.0f, false, {}) == sony2fuji::RenderStatus::Ok,
              "reference neutral look succeeds");

    checkPass(imagesBitEqual(fused, ref),
              "runCpuStageChain fused matrix+exposureWB+calibration+basicToneV3 is bit-identical to sequential stages");
}

void testMultiThreadDeterminism() {
    const int mt = multiThreadCount();
    const std::vector<std::pair<int, int>> sizes = {{257, 257}, {317, 271}, {512, 260}};

    auto checkBitDeterminism = [&](const std::string& label, auto fn) {
        for (const auto& [w, h] : sizes) {
            ImageData seq = makeRichTestImage(w, h, false);
            ImageData par = seq;
            {
                ThreadCountGuard g(1);
                fn(seq);
            }
            {
                ThreadCountGuard g(mt);
                fn(par);
            }
            checkPass(imagesBitEqual(seq, par),
                      label + " 1-thread vs " + std::to_string(mt) + "-thread bit-exact " +
                      std::to_string(w) + "x" + std::to_string(h));
        }
    };

    checkBitDeterminism("applySharpenV2(mask=65)", [](ImageData& img) {
        sony2fuji::SharpenV2Options opts;
        opts.luminanceV2 = true;
        opts.radius = 2.0f;
        opts.detail = 30.0f;
        opts.masking = 65.0f;
        sony2fuji::applySharpenV2(img, 0.85f, opts);
    });
    checkBitDeterminism("applySharpenV2(mask=0)", [](ImageData& img) {
        sony2fuji::SharpenV2Options opts;
        opts.luminanceV2 = true;
        opts.radius = 1.5f;
        opts.detail = 25.0f;
        opts.masking = 0.0f;
        sony2fuji::applySharpenV2(img, 0.85f, opts);
    });
    checkBitDeterminism("applyTexture", [](ImageData& img) {
        sony2fuji::applyTexture(img, 0.70f, 6000, 4000);
    });
    checkBitDeterminism("applyDefringe", [](ImageData& img) {
        sony2fuji::DefringeOptions opts;
        opts.purpleAmount = 14.0f;
        opts.greenAmount = 12.0f;
        sony2fuji::applyDefringe(img, opts);
    });
    checkBitDeterminism("applyBlurredDetail(NR+Sharpen)", [](ImageData& img) {
        sony2fuji::applyDetailAdjustments(img, 0.5f, 0.8f, 0.0f, img.width, img.height,
                                          sony2fuji::ProcessingVersion::BasicV3);
    });
    checkBitDeterminism("applyOutputSharpening", [](ImageData& img) {
        sony2fuji::applyOutputSharpening(img, sony2fuji::OutputSharpening::Standard);
    });
    checkBitDeterminism("resizeBilinear", [](ImageData& img) {
        img = sony2fuji::resizeBilinear(img, static_cast<uint32_t>(img.width / 2),
                                        static_cast<uint32_t>(img.height / 2));
    });
    checkBitDeterminism("applyPhotoEffects", [](ImageData& img) {
        sony2fuji::PhotoEffectsOptions fx;
        fx.vignetteAmount = -40.0f;
        fx.grainAmount = 35.0f;
        sony2fuji::applyPhotoEffects(img, fx);
    });
}

void testOverWhiteAndNonFiniteSafety() {
    // 1. Finite over-white pixels whose sRGB decode overflows pow(x, 2.4) to +Inf must not crash
    // (x86_64 SSE2 SrgbTransferLut OOB) or poison the 25x25 Gaussian neighborhood in applyTexture.
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{64, 64}, {300, 260}}) {
        const auto plan = sony2fuji::simd::RowPartitionPlan::build(w, h, 12);
        const int boundaryY = plan.numPartitions > 1 ? plan.starts[1] : h / 3;
        const std::vector<std::pair<int, int>> hotspots = {
            {w / 2, h / 2},
            {w / 4, boundaryY},
            {0, 0},
            {w - 1, h - 1},
        };
        for (float amt : {0.75f, -0.65f}) {
            ImageData img = makeRichTestImage(w, h, false);
            ImageData refZeroed = img;
            img.at(hotspots[0].first, hotspots[0].second) = RGB(1e20f, 0.5f, 0.5f);
            img.at(hotspots[1].first, hotspots[1].second) = RGB(1e20f, 1e20f, 1e20f);
            img.at(hotspots[2].first, hotspots[2].second) = RGB(0.5f, 1e20f, 0.5f);
            img.at(hotspots[3].first, hotspots[3].second) = RGB(1e20f, -1e20f, 0.5f);
            for (const auto& [hx, hy] : hotspots) {
                refZeroed.at(hx, hy) = RGB(0.0f, 0.0f, 0.0f);
            }

            const ImageData before = img;
            sony2fuji::applyTexture(img, amt, 6000, 4000);
            sony2fuji::applyTexture(refZeroed, amt, 6000, 4000);

            bool allFinite = true;
            bool neighborsMatch = true;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const RGB& got = img.at(x, y);
                    if (!isFiniteRgb(got)) {
                        allFinite = false;
                        break;
                    }
                    bool isHotspot = false;
                    for (const auto& [hx, hy] : hotspots) {
                        if (hx == x && hy == y) { isHotspot = true; break; }
                    }
                    if (!isHotspot) {
                        const RGB& exp = refZeroed.at(x, y);
                        if (got.r != exp.r || got.g != exp.g || got.b != exp.b) {
                            neighborsMatch = false;
                        }
                    }
                }
            }
            bool hotspotsPreserved = true;
            for (const auto& [hx, hy] : hotspots) {
                const RGB& got = img.at(hx, hy);
                const RGB& exp = before.at(hx, hy);
                if (got.r != exp.r || got.g != exp.g || got.b != exp.b) {
                    hotspotsPreserved = false;
                }
            }
            checkPass(allFinite && hotspotsPreserved && neighborsMatch,
                      "applyTexture handles finite over-white decode overflow safely without neighborhood poisoning " +
                      std::to_string(w) + "x" + std::to_string(h) + " amt=" + std::to_string(amt));
        }
    }

    // 2. computeSharpenEdgeMask sanitizes non-finite luma entries to 0.0f consistently across ISAs.
    {
        const int w = 65, h = 65;
        std::vector<float> cleanLuma(size_t(w) * h, 0.0f);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                cleanLuma[size_t(y) * w + x] = (x > w / 2) ? 0.8f : 0.2f;
            }
        }
        std::vector<float> dirtyLuma = cleanLuma;
        const std::array<size_t, 4> badIdx = {
            0u,
            size_t(h / 2) * w + size_t(w / 2),
            size_t(h / 2) * w + size_t(w / 2 + 1),
            size_t(h - 1) * w + size_t(w - 1),
        };
        const float badVals[4] = {
            std::numeric_limits<float>::quiet_NaN(),
            -std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(),
        };
        for (size_t i = 0; i < badIdx.size(); ++i) {
            cleanLuma[badIdx[i]] = 0.0f;
            dirtyLuma[badIdx[i]] = badVals[i];
        }
        std::vector<float> cleanMask, dirtyMask;
        sony2fuji::computeSharpenEdgeMask(cleanLuma, w, h, 2.0f, 65.0f, cleanMask);
        sony2fuji::computeSharpenEdgeMask(dirtyLuma, w, h, 2.0f, 65.0f, dirtyMask);
        bool allFiniteInRange = dirtyMask.size() == cleanMask.size();
        bool exactMatch = dirtyMask.size() == cleanMask.size();
        for (size_t i = 0; i < dirtyMask.size(); ++i) {
            if (!std::isfinite(dirtyMask[i]) || dirtyMask[i] < 0.0f || dirtyMask[i] > 1.0f) {
                allFiniteInRange = false;
            }
            if (dirtyMask[i] != cleanMask[i]) {
                exactMatch = false;
            }
        }
        checkPass(allFiniteInRange && exactMatch,
                  "computeSharpenEdgeMask sanitizes non-finite luma entries to 0.0f deterministically");
    }
}

std::shared_ptr<sony2fuji::LUT3D> makeTestLut3D(bool vlt) {
    std::string data;
    const int n = vlt ? 17 : 4;
    data.reserve(static_cast<size_t>(n * n * n * 30 + 256));
    if (vlt) {
        data += "# panasonic vlt file version 1.0\n# source vlt file \"test.vlt\"\n# gamma: F-Log2\n# gamut: F-Gamut\nLUT_3D_SIZE 17\n";
    } else {
        data += "TITLE \"Test sRGB LUT\"\n# gamma: sRGB\n# gamut: sRGB\nLUT_3D_SIZE 4\nDOMAIN_MIN 0.0 0.0 0.0\nDOMAIN_MAX 1.0 1.0 1.0\n";
    }
    for (int bi = 0; bi < n; ++bi) {
        for (int gi = 0; gi < n; ++gi) {
            for (int ri = 0; ri < n; ++ri) {
                const float r = static_cast<float>(ri) / static_cast<float>(n - 1);
                const float g = static_cast<float>(gi) / static_cast<float>(n - 1);
                const float b = static_cast<float>(bi) / static_cast<float>(n - 1);
                const float outR = std::clamp(0.92f * r + 0.06f * g + 0.02f, 0.0f, 1.0f);
                const float outG = std::clamp(0.03f * r + 0.94f * g + 0.02f * (1.0f - b), 0.0f, 1.0f);
                const float outB = std::clamp(0.05f + 0.90f * b, 0.0f, 1.0f);
                if (vlt) {
                    data += std::to_string(std::lround(outR * 4095.0f)) + " " +
                            std::to_string(std::lround(outG * 4095.0f)) + " " +
                            std::to_string(std::lround(outB * 4095.0f)) + "\n";
                } else {
                    data += std::to_string(outR) + " " + std::to_string(outG) + " " + std::to_string(outB) + "\n";
                }
            }
        }
    }
    auto lut = std::make_shared<sony2fuji::LUT3D>();
    checkPass(lut->loadFromData(data, vlt) == sony2fuji::ErrorCode::Success,
              std::string("makeTestLut3D loadFromData vlt=") + (vlt ? "1" : "0"));
    return lut;
}

void testFusedPipelineAndLookParity() {
    const auto vltLut = makeTestLut3D(true);
    const auto srgbLut = makeTestLut3D(false);

    auto makeCurveConfig = [](std::initializer_list<sony2fuji::ToneCurvePoint> pts) {
        sony2fuji::ToneCurveConfig cfg;
        cfg.mode = sony2fuji::ToneCurveMode::Custom;
        for (const auto& p : pts) {
            cfg.points[cfg.count++] = p;
        }
        return cfg;
    };
    const sony2fuji::ToneCurve customCurve(
        makeCurveConfig({{0.08, 0.04}, {0.35, 0.41}, {0.72, 0.77}, {0.92, 0.95}}),
        sony2fuji::ToneCurveEndpoints::Free);
    const sony2fuji::ToneCurve chCurve(
        makeCurveConfig({{0.0, 0.02}, {0.5, 0.54}, {1.0, 0.98}}),
        sony2fuji::ToneCurveEndpoints::FreeY);

    for (const auto& dims : {std::pair<int, int>{131, 97}, {320, 260}}) {
    const int w = dims.first;
    const int h = dims.second;
    const ImageData base = makeRichTestImage(w, h, false);

    auto buildParams = [&](const std::shared_ptr<sony2fuji::LUT3D>& lut, float lutStrength, bool sharpenV2Mode) {
        sony2fuji::RenderParams params;
        params.inputType = sony2fuji::RenderInputType::Buffer;
        params.processingVersion = sony2fuji::ProcessingVersion::C5V2;
        params.basicV3 = true;
        params.basicTone = {-0.25f, 0.30f};
        params.calibration.shadowTint = -15.0f;
        params.calibration.redHue = 18.0f;
        params.calibration.redSaturation = 12.0f;
        params.lut = lut;
        params.lutStrength = lutStrength;
        params.toneControls.blackPoint = -0.15f;
        params.toneControls.whitePoint = 0.22f;
        params.toneControls.vibrance = 18.0f;
        params.contrast = 1.08f;
        params.saturation = 1.12f;
        params.customCurve = customCurve;
        params.channelCurves = {chCurve, sony2fuji::ToneCurve{}, sony2fuji::ToneCurve{}};
        params.parametricCurve = {12.0f, -8.0f, 10.0f, -6.0f, 0.25f, 0.50f, 0.75f};
        params.hsl.hue[0] = 6.0f;
        params.hsl.saturation[2] = 15.0f;
        params.colorGrading.wheels[0] = {210.0f, 18.0f, 4.0f};
        params.atmosphere.dehaze = 28.0f;
        params.atmosphere.clarity = 22.0f;
        params.atmosphere.texture = 26.0f;
        params.sharpening = 0.65f;
        params.sharpenV2.luminanceV2 = sharpenV2Mode;
        params.sharpenV2.radius = 1.4f;
        params.sharpenV2.detail = 32.0f;
        params.sharpenV2.masking = 40.0f;
        params.effects.vignetteAmount = -22.0f;
        params.effects.vignetteMidpoint = 50.0f;
        return params;
    };

    auto runSequentialReference = [&](ImageData img, sony2fuji::RenderParams params, const sony2fuji::CpuStagePass& pass) {
        const auto basicField = sony2fuji::buildBasicToneV3Field(img, pass.toSrgb, pass.exposureWB, w, h);
        for (auto& p : img.pixels) {
            p = sony2fuji::ColorConverter::applyMatrix(p, pass.toSrgb);
            p.r *= pass.exposureWB.r;
            p.g *= pass.exposureWB.g;
            p.b *= pass.exposureWB.b;
        }
        sony2fuji::applyCameraCalibration(img, params.calibration);
        sony2fuji::applyBasicToneV3WithField(img, pass.basicTone, basicField);
        params.highlights = params.shadows = 0.0f;
        checkPass(sony2fuji::applyPhotoLook(img, params.lut, params.dcp, params.lutStrength,
                                            pass.displayInput, pass.lookConfig) == sony2fuji::RenderStatus::Ok,
                  "sequential ref applyPhotoLook succeeds");
        const auto dehazeAn = pass.dehaze ? *pass.dehaze
            : sony2fuji::buildDehazeAnalysis(img, pass.analysisWidth, pass.analysisHeight, params.processingVersion);
        sony2fuji::applyDehazeWithAnalysis(img, params.atmosphere.dehaze, dehazeAn, pass.roiMap);
        sony2fuji::applyPostLookStages(img, params, params.toneControls, params.hsl, params.colorGrading,
                                       params.channelCurves, pass.basicV3, !pass.stopBeforeHsl);
        sony2fuji::applyDetailAdjustments(img, 0.0f, params.sharpening, params.atmosphere.clarity,
                                          w, h, params.processingVersion, nullptr, {},
                                          params.atmosphere.texture, params.sharpenV2, w, h);
        sony2fuji::applyPhotoEffects(img, params.effects);
        return img;
    };

    struct CaseSpec {
        const char* name;
        std::shared_ptr<sony2fuji::LUT3D> lut;
        float strength;
        bool sharpenV2;
        bool prebuiltDehaze;
    };
    const std::array<CaseSpec, 4> cases{{
        {"VLT(F-Log2) str=0.65 SharpenV2", vltLut, 0.65f, true, false},
        {"VLT(F-Log2) str=1.00 SharpenV2 prebuiltDehaze", vltLut, 1.00f, true, true},
        {"sRGB LUT str=0.65 SharpenV2", srgbLut, 0.65f, true, false},
        {"sRGB LUT str=1.00 Sharpen1", srgbLut, 1.00f, false, true},
    }};

    for (const auto& tc : cases) {
        auto paramsFused = buildParams(tc.lut, tc.strength, tc.sharpenV2);
        auto paramsRef = paramsFused;

        sony2fuji::CpuStagePass pass;
        pass.kind = sony2fuji::CpuStagePass::Kind::Full;
        pass.basicV3 = true;
        pass.basicTone = paramsFused.basicTone;
        pass.applyMatrix = true;
        pass.toSrgb = {{{1.06f, -0.04f, -0.02f}, {-0.01f, 1.03f, -0.02f}, {0.01f, -0.03f, 1.02f}}};
        pass.exposureWB = RGB(1.08f, 1.0f, 0.95f);
        pass.analysisWidth = w;
        pass.analysisHeight = h;

        sony2fuji::DehazeAnalysis prebuiltDehaze;
        if (tc.prebuiltDehaze) {
            // Prebuild dehaze analysis after look on a copy so both prebuilt and fused paths share exact field
            ImageData probe = base;
            const auto bf = sony2fuji::buildBasicToneV3Field(probe, pass.toSrgb, pass.exposureWB, w, h);
            for (auto& p : probe.pixels) {
                p = sony2fuji::ColorConverter::applyMatrix(p, pass.toSrgb);
                p.r *= pass.exposureWB.r; p.g *= pass.exposureWB.g; p.b *= pass.exposureWB.b;
            }
            sony2fuji::applyCameraCalibration(probe, paramsFused.calibration);
            sony2fuji::applyBasicToneV3WithField(probe, pass.basicTone, bf);
            checkPass(sony2fuji::applyPhotoLook(probe, paramsFused.lut, paramsFused.dcp, paramsFused.lutStrength,
                                                false, {}) == sony2fuji::RenderStatus::Ok,
                      std::string("prebuilt dehaze probe look ") + tc.name);
            prebuiltDehaze = sony2fuji::buildDehazeAnalysis(probe, w, h, paramsFused.processingVersion);
            pass.dehaze = &prebuiltDehaze;
        }

        ImageData fused1 = base, fusedMt = base;
        {
            ThreadCountGuard g1(1);
            auto p1 = paramsFused;
            checkPass(sony2fuji::runCpuStageChain(fused1, p1, pass) == sony2fuji::RenderStatus::Ok,
                      std::string("runCpuStageChain 1T ") + tc.name);
        }
        {
            ThreadCountGuard gMt(multiThreadCount());
            auto pMt = paramsFused;
            checkPass(sony2fuji::runCpuStageChain(fusedMt, pMt, pass) == sony2fuji::RenderStatus::Ok,
                      std::string("runCpuStageChain MT ") + tc.name);
        }
        checkPass(imagesBitEqual(fused1, fusedMt),
                  std::string("runCpuStageChain 1T vs MT bit-identical: ") + tc.name);

        const ImageData expected = runSequentialReference(base, paramsRef, pass);
        bool nfOk = true;
        const float diff = maxChannelDiff(fused1, expected, &nfOk);
        checkPass(nfOk && diff < 1e-4f,
                  std::string("runCpuStageChain fused parity vs sequential ") +
                  std::to_string(w) + "x" + std::to_string(h) + ": " + tc.name +
                  " (diff=" + std::to_string(diff) + ")");
    }
    }
}

void testNonFiniteAndLutChunkInvariance() {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const auto vltLut = makeTestLut3D(true);
    const auto srgbLut = makeTestLut3D(false);

    // 1. applyNeutralDisplay and applyPhotoLook preserve NaN and map +Inf -> 1.0f, -Inf -> 0.0f on unaligned lengths
    auto nearOne = [](float v) { return std::isfinite(v) && std::abs(v - 1.0f) <= 1e-6f; };
    for (int len : {7, 17, 1023}) {
        ImageData src(len, 1);
        for (int i = 0; i < len; ++i) {
            src.pixels[static_cast<size_t>(i)] = RGB(0.1845f, 0.25f, 0.7f);
        }
        src.pixels[0] = RGB(qnan, inf, -inf);
        src.pixels[static_cast<size_t>(len / 2)] = RGB(-inf, -qnan, inf);
        src.pixels[static_cast<size_t>(len - 1)] = RGB(qnan, inf, -inf);

        std::vector<RGB> ndOut(static_cast<size_t>(len));
        sony2fuji::photo_color_hwy::applyNeutralDisplay(src.pixels.data(), ndOut.data(), static_cast<size_t>(len));
        checkPass(std::isnan(ndOut[0].r) && nearOne(ndOut[0].g) && ndOut[0].b == 0.0f &&
                  ndOut[static_cast<size_t>(len / 2)].r == 0.0f && std::isnan(ndOut[static_cast<size_t>(len / 2)].g) &&
                  nearOne(ndOut[static_cast<size_t>(len / 2)].b) &&
                  std::isnan(ndOut[static_cast<size_t>(len - 1)].r) &&
                  nearOne(ndOut[static_cast<size_t>(len - 1)].g) &&
                  ndOut[static_cast<size_t>(len - 1)].b == 0.0f,
                  "photo_color_hwy::applyNeutralDisplay NaN/+Inf/-Inf len=" + std::to_string(len));

        ImageData neutralLook = src;
        checkPass(sony2fuji::applyPhotoLook(neutralLook, nullptr, nullptr, 1.0f, false, {}) == sony2fuji::RenderStatus::Ok,
                  "applyPhotoLook(neutral) succeeds len=" + std::to_string(len));
        checkPass(std::isnan(neutralLook.pixels[0].r) && nearOne(neutralLook.pixels[0].g) && neutralLook.pixels[0].b == 0.0f &&
                  neutralLook.pixels[static_cast<size_t>(len / 2)].r == 0.0f &&
                  std::isnan(neutralLook.pixels[static_cast<size_t>(len / 2)].g) &&
                  nearOne(neutralLook.pixels[static_cast<size_t>(len / 2)].b) &&
                  std::isnan(neutralLook.pixels[static_cast<size_t>(len - 1)].r) &&
                  nearOne(neutralLook.pixels[static_cast<size_t>(len - 1)].g) &&
                  neutralLook.pixels[static_cast<size_t>(len - 1)].b == 0.0f,
                  "applyPhotoLook(neutral) NaN/+Inf/-Inf len=" + std::to_string(len));

        ImageData srgbLookImg = src;
        checkPass(sony2fuji::applyPhotoLook(srgbLookImg, srgbLut, nullptr, 0.65f, false, {}) == sony2fuji::RenderStatus::Ok,
                  "applyPhotoLook(sRGB) succeeds len=" + std::to_string(len));
        {
            const auto& p0 = srgbLookImg.pixels[0];
            const auto& pm = srgbLookImg.pixels[static_cast<size_t>(len / 2)];
            const auto& pt = srgbLookImg.pixels[static_cast<size_t>(len - 1)];
            checkPass(std::isnan(p0.r) && std::isnan(p0.g) && std::isnan(p0.b) &&
                      std::isnan(pm.r) && std::isnan(pm.g) && std::isnan(pm.b) &&
                      std::isnan(pt.r) && std::isnan(pt.g) && std::isnan(pt.b),
                      "applyPhotoLook(sRGB) NaN propagation across LUT len=" + std::to_string(len));
        }

        ImageData vltLookImg = src;
        vltLookImg.pixels[1] = RGB(inf, inf, inf);
        vltLookImg.pixels[static_cast<size_t>(len - 2)] = RGB(-inf, -inf, -inf);
        checkPass(sony2fuji::applyPhotoLook(vltLookImg, vltLut, nullptr, 0.65f, false, {}) == sony2fuji::RenderStatus::Ok,
                  "applyPhotoLook(VLT) succeeds len=" + std::to_string(len));
        {
            const auto& p0 = vltLookImg.pixels[0];
            const auto& p1 = vltLookImg.pixels[1];
            const auto& pm = vltLookImg.pixels[static_cast<size_t>(len / 2)];
            const auto& p2 = vltLookImg.pixels[static_cast<size_t>(len - 2)];
            const auto& pt = vltLookImg.pixels[static_cast<size_t>(len - 1)];
            checkPass(std::isnan(p0.r) && std::isnan(pm.g) && std::isnan(pt.r) &&
                      isFiniteRgb(p1) && isFiniteRgb(p2),
                      "applyPhotoLook(VLT) NaN/Inf propagation len=" + std::to_string(len));
        }
    }

    // 2. lut_hwy::applyLutBuffer produces bit-identical output across 131-px vs 4096/419-px chunks
    constexpr int N = 5;
    std::vector<RGB> table(static_cast<size_t>(N * N * N));
    for (int b = 0; b < N; ++b) {
        for (int g = 0; g < N; ++g) {
            for (int r = 0; r < N; ++r) {
                const float fr = static_cast<float>(r) / static_cast<float>(N - 1);
                const float fg = static_cast<float>(g) / static_cast<float>(N - 1);
                const float fb = static_cast<float>(b) / static_cast<float>(N - 1);
                table[static_cast<size_t>((b * N + g) * N + r)] = RGB(
                    0.92f * fr + 0.06f * fg + 0.01f,
                    0.04f * fr + 0.91f * fg + 0.03f * fb,
                    0.02f + 0.95f * fb);
            }
        }
    }
    constexpr size_t kTotal = 131u * 97u;
    std::vector<RGB> buf(kTotal);
    for (size_t i = 0; i < kTotal; ++i) {
        buf[i] = RGB(
            -0.02f + 1.05f * static_cast<float>(i % 131) / 130.0f,
            0.0f + 1.0f * static_cast<float>((i * 5) % 97) / 96.0f,
            -0.01f + 1.03f * static_cast<float>((i * 11) % 89) / 88.0f);
    }
    buf[130] = RGB(qnan, 0.5f, inf);
    buf[4096 + 418] = RGB(-inf, qnan, 0.25f);
    buf[kTotal - 1] = RGB(inf, -inf, -qnan);

    for (bool isVlt : {false, true}) {
        const RGB low = isVlt ? RGB(0.0f, 0.0f, 0.0f) : RGB(0.05f, 0.05f, 0.05f);
        const RGB high = isVlt ? RGB(1.0f, 1.0f, 1.0f) : RGB(0.95f, 0.95f, 0.95f);
        for (bool tet : {false, true}) {
            std::vector<RGB> rowChunk(kTotal), flatChunk(kTotal);
            for (size_t off = 0; off < kTotal; off += 131) {
                const size_t n = std::min<size_t>(131, kTotal - off);
                sony2fuji::lut_hwy::applyLutBuffer(
                    table.data(), N, low, high, isVlt, tet, buf.data() + off, rowChunk.data() + off, n);
            }
            for (size_t off = 0; off < kTotal; off += 4096) {
                const size_t n = std::min<size_t>(4096, kTotal - off);
                sony2fuji::lut_hwy::applyLutBuffer(
                    table.data(), N, low, high, isVlt, tet, buf.data() + off, flatChunk.data() + off, n);
            }
            checkPass(std::memcmp(rowChunk.data(), flatChunk.data(), kTotal * sizeof(RGB)) == 0,
                      std::string("lut_hwy::applyLutBuffer 131-px vs 4096/419-px bit-identical vlt=") +
                      (isVlt ? "1" : "0") + " tet=" + (tet ? "1" : "0"));
        }
    }
}

} // namespace

int main() {
    testSimdMicroKernels();
    testOracleParityAcrossSizes();
    testPreLookFusionParity();
    testFusedPipelineAndLookParity();
    testMultiThreadDeterminism();
    testOverWhiteAndNonFiniteSafety();
    testNonFiniteAndLutChunkInvariance();
    return rawlab::test::exitCode();
}
