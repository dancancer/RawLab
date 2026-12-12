#pragma once

// RAW front-end quality metrics on decoded linear sRGB. Definitions follow the
// 2026-12 evaluation scripts (score_demosaic.py, score_highlight.py,
// noisy_demosaic.py) but read the linear decoder output instead of rendered
// files, so no tone curve or display transform takes part.

#include "sony2fuji/common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <vector>

namespace rawlab::quality {

inline constexpr int kMetricBorder = 8;
inline constexpr std::array<double, 3> kLumaWeights{0.2126, 0.7152, 0.0722};

struct DemosaicScore {
    double relMse, relLuma, relChroma;
};

struct HighlightScore {
    double nrmse, castPct, lumaBiasPct, detailCorr, outsidePct;
};

struct NoiseScore {
    double lumaRmse, chromaRmse, blotchRmse;
};

// Perceptual weighting for every metric: the sRGB OETF extended without a
// clamp, mirrored for negatives and continued above 1. The decoder output is
// unbounded linear sRGB, so out-of-gamut negatives and super-white
// over-reconstruction must stay visible instead of collapsing onto 0 or 1.
inline double encodeSrgb(double linear) {
    const double magnitude = std::abs(linear);
    const double encoded =
        magnitude <= 0.0031308 ? 12.92 * magnitude : 1.055 * std::pow(magnitude, 1.0 / 2.4) - 0.055;
    return std::copysign(encoded, linear);
}

inline bool allFinite(const sony2fuji::ImageData& image) {
    return std::all_of(image.pixels.begin(), image.pixels.end(), [](const sony2fuji::RGB& p) {
        return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
    });
}

inline bool allFinite(std::initializer_list<double> values) {
    return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
}

namespace metrics_detail {

using Rgb = std::array<double, 3>;

struct Plane {
    int width = 0, height = 0;
    std::vector<double> values;
};

// Every public metric goes through here, so a NaN or infinity in any decode
// fails loudly instead of being hidden by min/max or the encoding.
inline void requireUsable(const sony2fuji::ImageData& image, const char* what) {
    if (image.width <= 2 * kMetricBorder || image.height <= 2 * kMetricBorder ||
        image.pixels.size() != size_t(image.width) * size_t(image.height))
        throw std::runtime_error(std::string(what) + " is too small for the metric border");
    if (!allFinite(image)) throw std::runtime_error(std::string(what) + " contains a non-finite pixel");
}

// Never crop to fit: a size mismatch means the two decodes are not comparable.
inline void requireSameSize(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b, const char* what) {
    requireUsable(a, what);
    requireUsable(b, what);
    if (a.width != b.width || a.height != b.height)
        throw std::runtime_error(std::string(what) + ": image sizes differ (" + std::to_string(a.width) + "x" +
            std::to_string(a.height) + " vs " + std::to_string(b.width) + "x" + std::to_string(b.height) + ")");
}

inline std::vector<Rgb> encode(const sony2fuji::ImageData& image) {
    std::vector<Rgb> encoded(image.pixels.size());
    for (size_t i = 0; i < encoded.size(); ++i)
        encoded[i] = {encodeSrgb(image.pixels[i].r), encodeSrgb(image.pixels[i].g), encodeSrgb(image.pixels[i].b)};
    return encoded;
}

inline double luma(const Rgb& value) {
    return kLumaWeights[0] * value[0] + kLumaWeights[1] * value[1] + kLumaWeights[2] * value[2];
}

inline Rgb difference(const Rgb& a, const Rgb& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

inline Rgb chroma(const Rgb& value) {
    const double y = luma(value);
    return {value[0] - y, value[1] - y, value[2] - y};
}

inline double squaredNorm(const Rgb& value) {
    return value[0] * value[0] + value[1] * value[1] + value[2] * value[2];
}

inline bool interior(int x, int y, int width, int height) {
    return x >= kMetricBorder && y >= kMetricBorder && x < width - kMetricBorder && y < height - kMetricBorder;
}

// Reflect-101 borders (edge sample not repeated), matching OpenCV's default.
inline int reflect101(int i, int n) {
    while (i < 0 || i >= n) i = i < 0 ? -i : 2 * (n - 1) - i;
    return i;
}

// Separable Gaussian with a 4-sigma radius, as cv2.GaussianBlur(sigma) uses for
// floating-point images.
inline Plane gaussianBlur(const Plane& plane, double sigma) {
    const int radius = int(std::ceil(4.0 * sigma));
    if (plane.width <= radius || plane.height <= radius)
        throw std::runtime_error("plane too small for Gaussian radius");
    std::vector<double> kernel(size_t(2 * radius + 1));
    double total = 0;
    for (int k = -radius; k <= radius; ++k) total += kernel[size_t(k + radius)] = std::exp(-0.5 * k * k / (sigma * sigma));
    for (double& weight : kernel) weight /= total;
    Plane rows{plane.width, plane.height, std::vector<double>(plane.values.size(), 0.0)};
    for (int y = 0; y < plane.height; ++y)
        for (int x = 0; x < plane.width; ++x) {
            double sum = 0;
            for (int k = -radius; k <= radius; ++k)
                sum += kernel[size_t(k + radius)] *
                    plane.values[size_t(y) * size_t(plane.width) + size_t(reflect101(x + k, plane.width))];
            rows.values[size_t(y) * size_t(plane.width) + size_t(x)] = sum;
        }
    Plane out{plane.width, plane.height, std::vector<double>(plane.values.size(), 0.0)};
    for (int y = 0; y < plane.height; ++y)
        for (int x = 0; x < plane.width; ++x) {
            double sum = 0;
            for (int k = -radius; k <= radius; ++k)
                sum += kernel[size_t(k + radius)] *
                    rows.values[size_t(reflect101(y + k, plane.height)) * size_t(plane.width) + size_t(x)];
            out.values[size_t(y) * size_t(plane.width) + size_t(x)] = sum;
        }
    return out;
}

// Square box dilation; the window is clipped at the image edge.
inline std::vector<uint8_t> dilate(const std::vector<uint8_t>& mask, int width, int height, int size) {
    const int radius = size / 2;
    std::vector<uint8_t> rows(mask.size(), 0), out(mask.size(), 0);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            uint8_t hit = 0;
            for (int k = std::max(0, x - radius); k <= std::min(width - 1, x + radius) && !hit; ++k)
                hit = mask[size_t(y) * size_t(width) + size_t(k)] ? 1 : 0;
            rows[size_t(y) * size_t(width) + size_t(x)] = hit;
        }
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            uint8_t hit = 0;
            for (int k = std::max(0, y - radius); k <= std::min(height - 1, y + radius) && !hit; ++k)
                hit = rows[size_t(k) * size_t(width) + size_t(x)];
            out[size_t(y) * size_t(width) + size_t(x)] = hit;
        }
    return out;
}

inline Plane highPassLuma(const std::vector<Rgb>& encoded, int width, int height) {
    Plane plane{width, height, std::vector<double>(encoded.size())};
    for (size_t i = 0; i < encoded.size(); ++i) plane.values[i] = luma(encoded[i]);
    const Plane low = gaussianBlur(plane, 2.0);
    for (size_t i = 0; i < plane.values.size(); ++i) plane.values[i] -= low.values[i];
    return plane;
}

inline double meanSaturation(const sony2fuji::ImageData& image) {
    double sum = 0;
    size_t count = 0;
    for (int y = kMetricBorder; y < image.height - kMetricBorder; ++y)
        for (int x = kMetricBorder; x < image.width - kMetricBorder; ++x) {
            const auto& p = image.pixels[size_t(y) * size_t(image.width) + size_t(x)];
            const double high = std::max({double(p.r), double(p.g), double(p.b)});
            const double low = std::min({double(p.r), double(p.g), double(p.b)});
            if (high <= 1e-4) continue;
            sum += (high - low) / high;
            ++count;
        }
    if (count == 0) throw std::runtime_error("no pixels bright enough to measure saturation");
    return sum / double(count);
}

}  // namespace metrics_detail

// Demosaic error relative to the bilinear baseline (score_demosaic.py): MSE of
// the encoded CFA decode against the LinearRaw truth, over the same for bilinear.
inline DemosaicScore demosaicScore(const sony2fuji::ImageData& cfaDecode, const sony2fuji::ImageData& truthDecode,
                                   const sony2fuji::ImageData& bilinearDecode) {
    using namespace metrics_detail;
    requireSameSize(cfaDecode, truthDecode, "demosaic CFA vs truth");
    requireSameSize(bilinearDecode, truthDecode, "demosaic bilinear vs truth");
    const auto cfa = encode(cfaDecode), truth = encode(truthDecode), bilinear = encode(bilinearDecode);
    double all = 0, lumaSum = 0, chromaSum = 0, baseAll = 0, baseLuma = 0, baseChroma = 0;
    for (int y = 0; y < truthDecode.height; ++y)
        for (int x = 0; x < truthDecode.width; ++x) {
            if (!interior(x, y, truthDecode.width, truthDecode.height)) continue;
            const size_t i = size_t(y) * size_t(truthDecode.width) + size_t(x);
            const Rgb error = difference(cfa[i], truth[i]), base = difference(bilinear[i], truth[i]);
            all += squaredNorm(error);
            lumaSum += luma(error) * luma(error);
            chromaSum += squaredNorm(chroma(error));
            baseAll += squaredNorm(base);
            baseLuma += luma(base) * luma(base);
            baseChroma += squaredNorm(chroma(base));
        }
    if (!(baseAll > 0 && baseLuma > 0 && baseChroma > 0))
        throw std::runtime_error("bilinear baseline has zero error; relative demosaic error is undefined");
    return {all / baseAll, lumaSum / baseLuma, chromaSum / baseChroma};
}

// Highlight reconstruction inside the clipped area (score_highlight.py). The
// mask holds one byte per pixel, non-zero where the pushed CFA sample clipped.
inline HighlightScore highlightScore(const sony2fuji::ImageData& clipDecodeScaled,
                                     const sony2fuji::ImageData& refDecode, const std::vector<uint8_t>& clipMaskPx) {
    using namespace metrics_detail;
    requireSameSize(clipDecodeScaled, refDecode, "highlight clip vs reference");
    const int width = refDecode.width, height = refDecode.height;
    if (clipMaskPx.size() != size_t(width) * size_t(height))
        throw std::runtime_error("clip mask size differs from the decoded image");
    const auto nearMask = dilate(clipMaskPx, width, height, 9);
    const auto farMask = dilate(clipMaskPx, width, height, 21);
    const auto clip = encode(clipDecodeScaled), ref = encode(refDecode);
    const Plane clipDetail = highPassLuma(clip, width, height), refDetail = highPassLuma(ref, width, height);

    size_t inside = 0, outside = 0;
    double errorSum = 0, refSum = 0, refSquared = 0, lumaError = 0, outsideError = 0;
    Rgb chromaError{0, 0, 0};
    double hr = 0, hc = 0, hrr = 0, hcc = 0, hrc = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            if (!interior(x, y, width, height)) continue;
            const size_t i = size_t(y) * size_t(width) + size_t(x);
            const Rgb error = difference(clip[i], ref[i]);
            if (!farMask[i]) {
                outsideError += squaredNorm(error);
                ++outside;
            }
            if (!nearMask[i]) continue;
            ++inside;
            errorSum += squaredNorm(error);
            for (int c = 0; c < 3; ++c) {
                refSum += ref[i][size_t(c)];
                refSquared += ref[i][size_t(c)] * ref[i][size_t(c)];
            }
            lumaError += luma(error);
            const Rgb errorChroma = chroma(error);
            for (int c = 0; c < 3; ++c) chromaError[size_t(c)] += errorChroma[size_t(c)];
            const double r = refDetail.values[i], d = clipDetail.values[i];
            hr += r;
            hc += d;
            hrr += r * r;
            hcc += d * d;
            hrc += r * d;
        }
    if (inside == 0) throw std::runtime_error("clip mask is empty inside the metric border");
    if (outside == 0) throw std::runtime_error("no unclipped pixels outside the dilated clip mask");

    const double n = double(inside), samples = 3.0 * n;
    const double refMean = refSum / samples;
    const double refStd = std::sqrt(std::max(0.0, refSquared / samples - refMean * refMean));
    const Rgb meanChroma{chromaError[0] / n, chromaError[1] / n, chromaError[2] / n};
    const double covariance = hrc / n - (hr / n) * (hc / n);
    const double refVariance = hrr / n - (hr / n) * (hr / n), clipVariance = hcc / n - (hc / n) * (hc / n);
    // A textureless reference makes the correlation meaningless; report NaN so
    // the gate's finiteness check fails instead of locking a fake number.
    const double detail = std::sqrt(std::max(0.0, refVariance)) > 1e-6 && clipVariance > 0
        ? covariance / std::sqrt(refVariance * clipVariance)
        : std::nan("");
    return {std::sqrt(errorSum / samples) / std::max(refStd, 1e-6), std::sqrt(squaredNorm(meanChroma)) * 100,
            lumaError / n * 100, detail, std::sqrt(outsideError / (3.0 * double(outside))) * 100};
}

// Saturation lost by exposing to the right: the bright decode against the dim
// decode scaled back by 4x, both measured on linear RGB.
inline double ettrSaturationLossPct(const sony2fuji::ImageData& bright, const sony2fuji::ImageData& dimTimes4) {
    metrics_detail::requireSameSize(bright, dimTimes4, "ETTR bright vs dim");
    const double reference = metrics_detail::meanSaturation(dimTimes4);
    if (!(reference > 0)) throw std::runtime_error("ETTR reference has no saturation");
    return (1.0 - metrics_detail::meanSaturation(bright) / reference) * 100;
}

// High-ISO demosaic noise against the clean LinearRaw truth (noisy_demosaic.py):
// luma and chroma RMS, plus chroma blurred with sigma 4 for low-frequency blotches.
inline NoiseScore noiseScore(const sony2fuji::ImageData& noisyDecode, const sony2fuji::ImageData& cleanTruthDecode) {
    using namespace metrics_detail;
    requireSameSize(noisyDecode, cleanTruthDecode, "noise vs clean truth");
    const auto noisy = encode(noisyDecode), clean = encode(cleanTruthDecode);
    const int width = cleanTruthDecode.width - 2 * kMetricBorder, height = cleanTruthDecode.height - 2 * kMetricBorder;
    std::array<Plane, 3> chromaPlanes;
    for (auto& plane : chromaPlanes) plane = {width, height, std::vector<double>(size_t(width) * size_t(height))};
    double lumaSum = 0, chromaSum = 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const size_t source = size_t(y + kMetricBorder) * size_t(cleanTruthDecode.width) + size_t(x + kMetricBorder);
            const Rgb error = difference(noisy[source], clean[source]);
            const Rgb errorChroma = chroma(error);
            lumaSum += luma(error) * luma(error);
            chromaSum += squaredNorm(errorChroma);
            for (int c = 0; c < 3; ++c)
                chromaPlanes[size_t(c)].values[size_t(y) * size_t(width) + size_t(x)] = errorChroma[size_t(c)];
        }
    double blotchSum = 0;
    for (const auto& plane : chromaPlanes)
        for (double value : gaussianBlur(plane, 4.0).values) blotchSum += value * value;
    const double n = double(width) * double(height);
    return {std::sqrt(lumaSum / n) * 100, std::sqrt(chromaSum / (3.0 * n)) * 100,
            std::sqrt(blotchSum / (3.0 * n)) * 100};
}

struct EdgeScore {
    double mtf50 = 0;          // cycles per pixel
    double overshootPct = 0;   // of the step, bright side
    double undershootPct = 0;  // of the step, dark side
};

// Slanted-edge sharpness on linear BT.709 luminance (the WP2 probe's wp2metrics.edge_metrics): edge-spread
// function in 0.25 px bins within 16 px of the edge line (64 px margins), Hamming-windowed line-spread
// function, DFT zero-padded to 4096 bins; MTF50 by linear interpolation.
inline EdgeScore edgeScore(const sony2fuji::ImageData& image, double angleDeg, double cx, double cy) {
    metrics_detail::requireUsable(image, "edge");
    constexpr double pi = 3.14159265358979323846, step = .25;
    constexpr int bins = 128;
    const double angle = angleDeg * pi / 180, nx = std::cos(angle), ny = -std::sin(angle);
    std::vector<double> sum(bins, 0), count(bins, 0);
    for (int y = 65; y < image.height - 64; ++y)
        for (int x = 65; x < image.width - 64; ++x) {
            const double d = (x + .5 - cx) * nx + (y + .5 - cy) * ny;
            if (std::abs(d) >= 16) continue;
            const auto& p = image.pixels[size_t(y) * size_t(image.width) + size_t(x)];
            const int bin = std::min(bins - 1, int(std::floor((d + 16) / step)));
            sum[size_t(bin)] += kLumaWeights[0] * p.r + kLumaWeights[1] * p.g + kLumaWeights[2] * p.b;
            count[size_t(bin)] += 1;
        }
    std::vector<double> esf(bins), centres(bins);
    std::vector<int> filled;
    for (int i = 0; i < bins; ++i) {
        centres[size_t(i)] = -16 + step * (i + .5);
        if (count[size_t(i)] > 0) {
            esf[size_t(i)] = sum[size_t(i)] / count[size_t(i)];
            filled.push_back(i);
        }
    }
    if (filled.size() < 2) throw std::runtime_error("edge has no samples near the edge line");
    for (int i = 0; i < bins; ++i) {
        if (count[size_t(i)] > 0) continue;
        const auto hi = std::lower_bound(filled.begin(), filled.end(), i);
        if (hi == filled.begin()) esf[size_t(i)] = esf[size_t(*hi)];
        else if (hi == filled.end()) esf[size_t(i)] = esf[size_t(filled.back())];
        else {
            const int a = *(hi - 1), b = *hi;
            esf[size_t(i)] = esf[size_t(a)] + (esf[size_t(b)] - esf[size_t(a)]) * (i - a) / double(b - a);
        }
    }
    double low = 0, high = 0, nLow = 0, nHigh = 0, peak = -1e300, trough = 1e300;
    for (int i = 0; i < bins; ++i) {
        const double c = centres[size_t(i)], v = esf[size_t(i)];
        if (c > -12 && c < -6) { low += v; ++nLow; }
        if (c > 6 && c < 12) { high += v; ++nHigh; }
        if (c >= 0 && c <= 6) peak = std::max(peak, v);
        if (c >= -6 && c <= 0) trough = std::min(trough, v);
    }
    low /= nLow;
    high /= nHigh;
    const double span = high - low;
    if (!(span > 0)) throw std::runtime_error("edge has no contrast");
    EdgeScore score;
    score.overshootPct = (peak - high) / span * 100;
    score.undershootPct = (low - trough) / span * 100;
    std::vector<double> lsf(bins - 1);
    for (int i = 0; i + 1 < bins; ++i)
        lsf[size_t(i)] = (esf[size_t(i) + 1] - esf[size_t(i)]) * (.54 - .46 * std::cos(2 * pi * i / (bins - 2)));
    auto mtf = [&](double frequency) {
        double re = 0, im = 0;
        for (size_t i = 0; i < lsf.size(); ++i) {
            const double phase = -2 * pi * frequency * step * double(i);
            re += lsf[i] * std::cos(phase);
            im += lsf[i] * std::sin(phase);
        }
        return std::hypot(re, im);
    };
    const double dc = mtf(0), df = 1.0 / (4096 * step);
    double previous = 1;
    for (int k = 1; k * df <= 2; ++k) {
        const double value = mtf(k * df) / dc;
        if (value < .5) {
            score.mtf50 = (k - 1) * df + (.5 - previous) * df / (value - previous);
            return score;
        }
        previous = value;
    }
    throw std::runtime_error("edge MTF never falls below 0.5");
}

// Maze metric of the v4 dual-demosaic prototype (B2): axis anisotropy of the linear chroma residual on a
// flat noisy patch. For c in {R-G, B-G}: r = c - G3(c); gx, gy central differences (reflect-101);
// J = G1.5 of [gx^2, gx*gy, gy^2]; A_c = mean((Jxx - Jyy)^2) / mean(4 Jxy^2) over the patch interior
// (8 px border); the result is (A_RG + A_BG) / 2. Isotropic noise gives about 0.6; AAHD's per-pixel
// horizontal/vertical choice leaves axis-aligned chroma worms at about 3x VNG.
inline double chromaAxisAnisotropy(const sony2fuji::ImageData& image, int x0, int y0, int width, int height) {
    metrics_detail::requireUsable(image, "flat patch");
    if (x0 < 0 || y0 < 0 || width <= 2 * kMetricBorder || height <= 2 * kMetricBorder || x0 + width > image.width ||
        y0 + height > image.height)
        throw std::runtime_error("flat patch outside the image");
    double total = 0;
    for (int channel : {0, 2}) {
        metrics_detail::Plane c{width, height, std::vector<double>(size_t(width) * size_t(height))};
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto& p = image.pixels[size_t(y0 + y) * size_t(image.width) + size_t(x0 + x)];
                c.values[size_t(y) * size_t(width) + size_t(x)] = double(channel == 0 ? p.r : p.b) - p.g;
            }
        const auto smooth = metrics_detail::gaussianBlur(c, 3.0);
        for (size_t i = 0; i < c.values.size(); ++i) c.values[i] -= smooth.values[i];
        metrics_detail::Plane xx{width, height, c.values}, yy = xx, xy = xx;
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) {
                const auto at = [&](int xi, int yi) {
                    return c.values[size_t(metrics_detail::reflect101(yi, height)) * size_t(width) +
                                    size_t(metrics_detail::reflect101(xi, width))];
                };
                const double gx = .5 * (at(x + 1, y) - at(x - 1, y)), gy = .5 * (at(x, y + 1) - at(x, y - 1));
                const size_t i = size_t(y) * size_t(width) + size_t(x);
                xx.values[i] = gx * gx;
                yy.values[i] = gy * gy;
                xy.values[i] = gx * gy;
            }
        const auto jxx = metrics_detail::gaussianBlur(xx, 1.5), jyy = metrics_detail::gaussianBlur(yy, 1.5),
                   jxy = metrics_detail::gaussianBlur(xy, 1.5);
        double diff = 0, cross = 0;
        for (int y = kMetricBorder; y < height - kMetricBorder; ++y)
            for (int x = kMetricBorder; x < width - kMetricBorder; ++x) {
                const size_t i = size_t(y) * size_t(width) + size_t(x);
                const double d = jxx.values[i] - jyy.values[i];
                diff += d * d;
                cross += 4 * jxy.values[i] * jxy.values[i];
            }
        if (!(cross > 0)) throw std::runtime_error("flat patch has no chroma noise");
        total += diff / cross;
    }
    return total / 2;
}

// Standard deviation of linear BT.709 luminance in a rectangle.
inline double lumaStd(const sony2fuji::ImageData& image, int x0, int y0, int width, int height) {
    metrics_detail::requireUsable(image, "flat patch");
    if (x0 < 0 || y0 < 0 || width < 2 || height < 2 || x0 + width > image.width || y0 + height > image.height)
        throw std::runtime_error("flat patch outside the image");
    double sum = 0, squares = 0;
    for (int y = y0; y < y0 + height; ++y)
        for (int x = x0; x < x0 + width; ++x) {
            const auto& p = image.pixels[size_t(y) * size_t(image.width) + size_t(x)];
            const double l = kLumaWeights[0] * p.r + kLumaWeights[1] * p.g + kLumaWeights[2] * p.b;
            sum += l;
            squares += l * l;
        }
    const double n = double(width) * height, mean = sum / n;
    return std::sqrt(std::max(0.0, squares / n - mean * mean));
}

}  // namespace rawlab::quality
