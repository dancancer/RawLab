#include "codecs/raw/dual_demosaic_weight.h"

#include "base/cpu_executor.h"
#include "base/luma_noise_model.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace sony2fuji::dual_demosaic {

namespace {

constexpr float kLuma[3] = {.2126f, .7152f, .0722f};
constexpr float kWeightSnap = 1e-6f;

struct Kernel {
    int radius = 0;
    std::vector<float> taps;
};

Kernel gaussian(float sigma) {
    Kernel kernel;
    kernel.radius = gaussianRadius(sigma);
    const int size = 2 * kernel.radius + 1;
    std::vector<double> weights(static_cast<size_t>(size));
    const double scale = -.5 / (double(sigma) * sigma);
    double sum = 0;
    for (int i = 0; i < size; ++i) {
        const double x = i - kernel.radius;
        sum += weights[size_t(i)] = std::exp(scale * x * x);
    }
    kernel.taps.resize(size_t(size));
    for (int i = 0; i < size; ++i) kernel.taps[size_t(i)] = float(weights[size_t(i)] / sum);
    return kernel;
}

const Kernel& preKernel() { static const Kernel kernel = gaussian(kPreSigma); return kernel; }
const Kernel& windowKernel() { static const Kernel kernel = gaussian(kWindowSigma); return kernel; }
const Kernel& postKernel() { static const Kernel kernel = gaussian(kPostSigma); return kernel; }

int reflect101(int i, int n) {
    if (i >= 0 && i < n) return i;
    if (n == 1) return 0;
    const int period = 2 * (n - 1);
    i %= period;
    if (i < 0) i += period;
    return i < n ? i : period - i;
}

struct Rect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int width() const { return x1 - x0; }
    int height() const { return y1 - y0; }
};

Rect grow(const Rect& r, int margin, int width, int height) {
    return {std::max(0, r.x0 - margin), std::max(0, r.y0 - margin), std::min(width, r.x1 + margin),
            std::min(height, r.y1 + margin)};
}

struct Plane {
    Rect rect;
    std::vector<float> values;
    void reset(const Rect& r) {
        rect = r;
        values.resize(size_t(r.width()) * size_t(r.height()));
    }
    float* row(int y) { return values.data() + size_t(y - rect.y0) * size_t(rect.width()); }
    const float* row(int y) const { return values.data() + size_t(y - rect.y0) * size_t(rect.width()); }
};

struct Workspace {
    Plane a, b, scratch;
};

void lumaPlane(const LumaSource& luma, const Rect& r, Plane& out, bool parallel = true) {
    out.reset(r);
    if (parallel) {
        parallelRowRanges(r.height(), r.width(), [&](int first, int last) {
            for (int i = first; i < last; ++i) luma(r.y0 + i, r.x0, r.x1, out.row(r.y0 + i));
        });
    } else {
        for (int i = 0; i < r.height(); ++i) luma(r.y0 + i, r.x0, r.x1, out.row(r.y0 + i));
    }
}

void convolveHorizontalRow(const float* p, int count, const float* k, int taps, float* o) {
    if (taps == 9) {
        const float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8];
        for (int x = 0; x < count; ++x) {
            float s = 0.f;
            s += k0 * p[x];     s += k1 * p[x + 1]; s += k2 * p[x + 2];
            s += k3 * p[x + 3]; s += k4 * p[x + 4]; s += k5 * p[x + 5];
            s += k6 * p[x + 6]; s += k7 * p[x + 7]; s += k8 * p[x + 8];
            o[x] = s;
        }
    } else if (taps == 17) {
        const float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8],
                    k9 = k[9], k10 = k[10], k11 = k[11], k12 = k[12], k13 = k[13], k14 = k[14], k15 = k[15], k16 = k[16];
        for (int x = 0; x < count; ++x) {
            float s = 0.f;
            s += k0 * p[x];       s += k1 * p[x + 1];   s += k2 * p[x + 2];   s += k3 * p[x + 3];
            s += k4 * p[x + 4];   s += k5 * p[x + 5];   s += k6 * p[x + 6];   s += k7 * p[x + 7];
            s += k8 * p[x + 8];   s += k9 * p[x + 9];   s += k10 * p[x + 10]; s += k11 * p[x + 11];
            s += k12 * p[x + 12]; s += k13 * p[x + 13]; s += k14 * p[x + 14]; s += k15 * p[x + 15];
            s += k16 * p[x + 16];
            o[x] = s;
        }
    } else {
        std::fill(o, o + count, 0.f);
        for (int t = 0; t < taps; ++t) {
            const float weight = k[t];
            const float* tap = p + t;
            for (int x = 0; x < count; ++x) o[x] += weight * tap[x];
        }
    }
}

void convolveVerticalRow(const float* const* r, int count, const float* k, int taps, float* o) {
    if (taps == 9) {
        const float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8];
        const float *r0 = r[0], *r1 = r[1], *r2 = r[2], *r3 = r[3], *r4 = r[4], *r5 = r[5], *r6 = r[6], *r7 = r[7], *r8 = r[8];
        for (int x = 0; x < count; ++x) {
            float s = 0.f;
            s += k0 * r0[x]; s += k1 * r1[x]; s += k2 * r2[x];
            s += k3 * r3[x]; s += k4 * r4[x]; s += k5 * r5[x];
            s += k6 * r6[x]; s += k7 * r7[x]; s += k8 * r8[x];
            o[x] = s;
        }
    } else if (taps == 17) {
        const float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8],
                    k9 = k[9], k10 = k[10], k11 = k[11], k12 = k[12], k13 = k[13], k14 = k[14], k15 = k[15], k16 = k[16];
        const float *r0 = r[0], *r1 = r[1], *r2 = r[2], *r3 = r[3], *r4 = r[4], *r5 = r[5], *r6 = r[6], *r7 = r[7], *r8 = r[8],
                    *r9 = r[9], *r10 = r[10], *r11 = r[11], *r12 = r[12], *r13 = r[13], *r14 = r[14], *r15 = r[15], *r16 = r[16];
        for (int x = 0; x < count; ++x) {
            float s = 0.f;
            s += k0 * r0[x];   s += k1 * r1[x];   s += k2 * r2[x];   s += k3 * r3[x];
            s += k4 * r4[x];   s += k5 * r5[x];   s += k6 * r6[x];   s += k7 * r7[x];
            s += k8 * r8[x];   s += k9 * r9[x];   s += k10 * r10[x]; s += k11 * r11[x];
            s += k12 * r12[x]; s += k13 * r13[x]; s += k14 * r14[x]; s += k15 * r15[x];
            s += k16 * r16[x];
            o[x] = s;
        }
    } else {
        std::fill(o, o + count, 0.f);
        for (int t = 0; t < taps; ++t) {
            const float weight = k[t];
            const float* tap = r[t];
            for (int x = 0; x < count; ++x) o[x] += weight * tap[x];
        }
    }
}

void blur(const Plane& src, const Rect& dst, const Kernel& kernel, int width, int height, Plane& scratch, Plane& out,
          bool parallel = true) {
    const int radius = kernel.radius, taps = 2 * radius + 1;
    const Rect rows{dst.x0, std::max(0, dst.y0 - radius), dst.x1, std::min(height, dst.y1 + radius)};
    scratch.reset(rows);
    const int dstW = dst.width();
    const bool interiorInSrc = dst.x0 >= src.rect.x0 && dst.x1 <= src.rect.x1 && dst.x0 >= 0 && dst.x1 <= width;
    auto runHoriz = [&](int first, int last) {
        std::vector<float> padded(size_t(dstW + 2 * radius));
        for (int i = first; i < last; ++i) {
            const int y = rows.y0 + i;
            const float* in = src.row(y);
            if (interiorInSrc) {
                for (int j = 0; j < radius; ++j)
                    padded[size_t(j)] = in[reflect101(dst.x0 - radius + j, width) - src.rect.x0];
                std::copy_n(in + (dst.x0 - src.rect.x0), dstW, padded.data() + radius);
                for (int j = 0; j < radius; ++j)
                    padded[size_t(radius + dstW + j)] = in[reflect101(dst.x1 + j, width) - src.rect.x0];
            } else {
                for (int j = 0; j < int(padded.size()); ++j)
                    padded[size_t(j)] = in[reflect101(dst.x0 - radius + j, width) - src.rect.x0];
            }
            convolveHorizontalRow(padded.data(), dstW, kernel.taps.data(), taps, scratch.row(y));
        }
    };
    if (parallel) parallelRowRanges(rows.height(), rows.width(), runHoriz);
    else runHoriz(0, rows.height());

    out.reset(dst);
    auto runVert = [&](int first, int last) {
        std::vector<const float*> rowsAt(static_cast<size_t>(taps));
        for (int i = first; i < last; ++i) {
            const int y = dst.y0 + i;
            for (int k = 0; k < taps; ++k) rowsAt[size_t(k)] = scratch.row(reflect101(y + k - radius, height));
            convolveVerticalRow(rowsAt.data(), dstW, kernel.taps.data(), taps, out.row(y));
        }
    };
    if (parallel) parallelRowRanges(dst.height(), dst.width(), runVert);
    else runVert(0, dst.height());
}

void energyPlane(const Plane& ys, const Rect& dst, const NoiseParams& params, int width, int height, Plane& out,
                 bool parallel = true) {
    out.reset(dst);
    auto run = [&](int first, int last) {
        const int ox = ys.rect.x0;
        for (int i = first; i < last; ++i) {
            const int y = dst.y0 + i;
            const float* up = ys.row(reflect101(y - 1, height));
            const float* mid = ys.row(y);
            const float* down = ys.row(reflect101(y + 1, height));
            float* o = out.row(y);
            for (int x = dst.x0; x < dst.x1; ++x) {
                const int left = reflect101(x - 1, width) - ox, right = reflect101(x + 1, width) - ox;
                const float gx = .5f * (mid[right] - mid[left]);
                const float gy = .5f * (down[x - ox] - up[x - ox]);
                const float variance = std::max(params.a * std::max(mid[x - ox], 0.f) + params.b, kVarianceFloor);
                o[x - dst.x0] = (gx * gx + gy * gy) / variance;
            }
        }
    };
    if (parallel) parallelRowRanges(dst.height(), dst.width(), run);
    else run(0, dst.height());
}

void capEnergy(Plane& energy, float kPixel, bool parallel = true) {
    const float scale = std::max(kPixel, kCalibrationFloor);
    auto run = [&](int first, int last) {
        const size_t w = size_t(energy.rect.width());
        for (size_t i = size_t(first) * w; i < size_t(last) * w; ++i)
            energy.values[i] = std::min(energy.values[i] / scale, kEnergyCap);
    };
    if (parallel) parallelRowRanges(energy.rect.height(), energy.rect.width(), run);
    else run(0, energy.rect.height());
}

void ramp(Plane& energy, float kWindow) {
    const float scale = std::max(kWindow, kCalibrationFloor);
    parallelRowRanges(energy.rect.height(), energy.rect.width(), [&](int first, int last) {
        const size_t w = size_t(energy.rect.width());
        for (size_t i = size_t(first) * w; i < size_t(last) * w; ++i) {
            const float z = std::sqrt(energy.values[i] / scale);
            const float t = std::clamp((z - kRampLow) / (kRampHigh - kRampLow), 0.f, 1.f);
            energy.values[i] = t * t * (3 - 2 * t);
        }
    });
}

void weightPlane(const LumaSource& luma, int width, int height, const NoiseParams& params, const Rect& dst,
                 Workspace& ws) {
    const Rect s0 = grow(dst, postKernel().radius, width, height);
    const Rect s1 = grow(s0, windowKernel().radius, width, height);
    const Rect s2 = grow(s1, 1, width, height);
    const Rect s3 = grow(s2, preKernel().radius, width, height);
    lumaPlane(luma, s3, ws.a);
    blur(ws.a, s2, preKernel(), width, height, ws.scratch, ws.b);
    energyPlane(ws.b, s1, params, width, height, ws.a);
    capEnergy(ws.a, params.kPixel);
    blur(ws.a, s0, windowKernel(), width, height, ws.scratch, ws.b);
    ramp(ws.b, params.kWindow);
    blur(ws.b, dst, postKernel(), width, height, ws.scratch, ws.a);
    parallelRowRanges(dst.height(), dst.width(), [&](int first, int last) {
        const size_t w = size_t(dst.width());
        for (size_t i = size_t(first) * w; i < size_t(last) * w; ++i) {
            const float value = ws.a.values[i];
            ws.a.values[i] = value >= 1.f - kWeightSnap ? 1.f : value <= kWeightSnap ? 0.f : value;
        }
    });
}

float median(std::vector<float>& values) {
    if (values.empty()) return 0;
    const size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + ptrdiff_t(middle), values.end());
    const float upper = values[middle];
    if (values.size() % 2) return upper;
    const float lower = *std::max_element(values.begin(), values.begin() + ptrdiff_t(middle));
    return float((double(lower) + double(upper)) / 2);
}

}

bool usable(const NoiseParams& params) {
    return params.available && std::isfinite(params.a) && std::isfinite(params.b) && std::isfinite(params.kPixel) &&
        std::isfinite(params.kWindow);
}

void lumaRow(const CameraView& view, int y, int x0, int x1, float* out) {
    const uint16_t (*pixels)[4] = view.pixels + size_t(y) * size_t(view.width);
    const auto& m = view.toRgb;
    for (int x = x0; x < x1; ++x) {
        const float c0 = pixels[x][0], c1 = pixels[x][1], c2 = pixels[x][2];
        const float r = std::max(m[0][0] * c0 + m[0][1] * c1 + m[0][2] * c2, 0.f);
        const float g = std::max(m[1][0] * c0 + m[1][1] * c1 + m[1][2] * c2, 0.f);
        const float b = std::max(m[2][0] * c0 + m[2][1] * c1 + m[2][2] * c2, 0.f);
        out[x - x0] = kLuma[0] * r + kLuma[1] * g + kLuma[2] * b;
    }
}

void weightRows(const LumaSource& luma, int width, int height, const NoiseParams& params, int first, int last,
                std::vector<float>& out) {
    out.assign(size_t(width) * size_t(std::max(0, last - first)), 1.f);
    if (!usable(params) || width <= 0 || height <= 0 || first >= last) return;
    Workspace ws;
    weightPlane(luma, width, height, params, {0, first, width, last}, ws);
    std::copy(ws.a.values.begin(), ws.a.values.end(), out.begin());
}

NoiseParams estimateNoiseParams(const CameraView& vng) {
    NoiseParams params;
    const int width = vng.width, height = vng.height;
    const auto fit = noise_model::estimateLumaNoise(width, height, [&](int x0, int y0, float* patch) {
        const auto& m = vng.toRgb;
        for (int py = 0; py < noise_model::kTileSize; ++py) {
            const uint16_t (*pixels)[4] = vng.pixels + size_t(y0 + py) * size_t(width) + size_t(x0);
            float* out = patch + size_t(py) * noise_model::kTileSize * 3;
            for (int px = 0; px < noise_model::kTileSize; ++px)
                for (int d = 0; d < 3; ++d)
                    out[px * 3 + d] =
                        std::max(m[d][0] * pixels[px][0] + m[d][1] * pixels[px][1] + m[d][2] * pixels[px][2], 0.f);
        }
        return true;
    }, ProcessingVersion::FrontEndV4);
    params.a = fit.a;
    params.b = fit.b;
    params.flatTiles = fit.flatTiles;
    params.constantFallback = fit.constantFallback;
    params.calibrationTiles = int(fit.flatTileOrigins.size());
    if (!fit.available || fit.constantFallback || fit.flatTileOrigins.empty()) return params;
    const auto& tiles = fit.flatTileOrigins;

    const LumaSource luma = [&](int y, int x0, int x1, float* out) { lumaRow(vng, y, x0, x1, out); };
    const int windowRadius = windowKernel().radius;
    const auto cancellation = processingCancellation;
    std::atomic<bool> cancelled{false};
    std::vector<Plane> energies(tiles.size());
    std::vector<std::vector<float>> perTile(tiles.size());
    CpuExecutor::parallelForRanges(tiles.size(), 1, [&](size_t first, size_t last) {
        Workspace localWs;
        for (size_t t = first; t < last; ++t) {
            if (cancelled.load(std::memory_order_relaxed)) return;
            if (cancellation.cancelled()) {
                cancelled.store(true, std::memory_order_relaxed);
                return;
            }
            const Rect tile{tiles[t][0], tiles[t][1], tiles[t][0] + 64, tiles[t][1] + 64};
            const Rect s1 = grow(tile, windowRadius, width, height);
            const Rect s2 = grow(s1, 1, width, height);
            lumaPlane(luma, grow(s2, preKernel().radius, width, height), localWs.a, false);
            blur(localWs.a, s2, preKernel(), width, height, localWs.scratch, localWs.b, false);
            energyPlane(localWs.b, s1, params, width, height, energies[t], false);
            auto& dst = perTile[t];
            dst.reserve(64 * 64);
            for (int y = tile.y0; y < tile.y1; ++y) {
                const float* row = energies[t].row(y) + (tile.x0 - s1.x0);
                dst.insert(dst.end(), row, row + 64);
            }
        }
    });
    if (cancelled.load(std::memory_order_relaxed)) throw ProcessingCancelled();
    cancellation.check();
    std::vector<float> samples;
    samples.reserve(tiles.size() * 64 * 64);
    for (const auto& dst : perTile) samples.insert(samples.end(), dst.begin(), dst.end());
    params.kPixel = median(samples);
    samples.clear();
    CpuExecutor::parallelForRanges(tiles.size(), 1, [&](size_t first, size_t last) {
        Workspace localWs;
        for (size_t t = first; t < last; ++t) {
            if (cancelled.load(std::memory_order_relaxed)) return;
            if (cancellation.cancelled()) {
                cancelled.store(true, std::memory_order_relaxed);
                return;
            }
            const Rect tile{tiles[t][0], tiles[t][1], tiles[t][0] + 64, tiles[t][1] + 64};
            capEnergy(energies[t], params.kPixel, false);
            blur(energies[t], tile, windowKernel(), width, height, localWs.scratch, localWs.b, false);
            perTile[t].assign(localWs.b.values.begin(), localWs.b.values.end());
        }
    });
    if (cancelled.load(std::memory_order_relaxed)) throw ProcessingCancelled();
    cancellation.check();
    for (const auto& dst : perTile) samples.insert(samples.end(), dst.begin(), dst.end());
    params.kWindow = median(samples);
    params.available = true;
    params.available = usable(params);
    return params;
}


void blend(const CameraView& vng, uint16_t (*image)[4], const NoiseParams& params, int bandRows,
           const BandHook& beforeBand, BlendStats* stats, const WeightRowSink& sink) {
    const int width = vng.width, height = vng.height;
    BlendStats local;
    bandRows = std::max(1, bandRows);
    local.bands = height > 0 ? (height + bandRows - 1) / bandRows : 0;
    std::vector<double> rowSums(size_t(std::max(height, 0)), 0);
    std::vector<uint32_t> rowAahd(rowSums.size(), 0), rowVng(rowSums.size(), 0);
    const LumaSource luma = [&](int y, int x0, int x1, float* out) { lumaRow(vng, y, x0, x1, out); };
    Workspace ws;
    std::vector<float> unavailable;
    for (int band = 0; band < local.bands; ++band) {
        if (beforeBand) beforeBand(band + 1, local.bands);
        const int first = band * bandRows, last = std::min(height, first + bandRows);
        const float* weights = nullptr;
        if (usable(params)) {
            weightPlane(luma, width, height, params, {0, first, width, last}, ws);
            weights = ws.a.values.data();
        } else {
            unavailable.assign(size_t(width) * size_t(last - first), 1.f);
            weights = unavailable.data();
        }
        parallelRowRanges(last - first, width, [&](int lo, int hi) {
            for (int i = lo; i < hi; ++i) {
                const int y = first + i;
                const float* w = weights + size_t(i) * size_t(width);
                const uint16_t (*v)[4] = vng.pixels + size_t(y) * size_t(width);
                uint16_t (*o)[4] = image + size_t(y) * size_t(width);
                double sum = 0;
                uint32_t aahd = 0, flat = 0;
                for (int x = 0; x < width; ++x) {
                    const float wt = w[x];
                    sum += wt;
                    aahd += wt >= 1.f;
                    flat += wt <= 0.f;
                    if (wt >= 1.f) continue;
                    for (int c = 0; c < 3; ++c) {
                        const float base = v[x][c];
                        o[x][c] = uint16_t(base + wt * (float(o[x][c]) - base) + .5f);
                    }
                }
                rowSums[size_t(y)] = sum;
                rowAahd[size_t(y)] = aahd;
                rowVng[size_t(y)] = flat;
            }
        });
        if (sink)
            for (int y = first; y < last; ++y) sink(y, weights + size_t(y - first) * size_t(width));
    }
    double total = 0;
    for (int y = 0; y < height; ++y) {
        total += rowSums[size_t(y)];
        local.aahdPixels += rowAahd[size_t(y)];
        local.vngPixels += rowVng[size_t(y)];
    }
    if (width > 0 && height > 0) {
        local.pixels = size_t(width) * size_t(height);
        local.meanWeight = total / double(local.pixels);
    }
    if (stats) *stats = local;
}

void blendIntoVng(uint16_t (*vngInOut)[4], const uint16_t (*aahd)[4], const CameraView& vngMeta,
                  const NoiseParams& params, int bandRows, const BandHook& beforeBand,
                  BlendStats* stats, const WeightRowSink& sink) {
    const int width = vngMeta.width, height = vngMeta.height;
    BlendStats local;
    bandRows = std::max(1, bandRows);
    local.bands = height > 0 ? (height + bandRows - 1) / bandRows : 0;
    std::vector<double> rowSums(size_t(std::max(height, 0)), 0);
    std::vector<uint32_t> rowAahd(rowSums.size(), 0), rowVng(rowSums.size(), 0);
    std::vector<std::array<uint16_t, 4>> savedPrev, savedNext;
    int savedStart = 0, savedEnd = 0;
    const LumaSource luma = [&](int y, int x0, int x1, float* out) {
        const uint16_t (*rowPixels)[4] = (y >= savedStart && y < savedEnd)
            ? reinterpret_cast<const uint16_t (*)[4]>(savedPrev.data() + size_t(y - savedStart) * size_t(width))
            : vngInOut + size_t(y) * size_t(width);
        const auto& m = vngMeta.toRgb;
        for (int x = x0; x < x1; ++x) {
            const float c0 = rowPixels[x][0], c1 = rowPixels[x][1], c2 = rowPixels[x][2];
            const float r = std::max(m[0][0] * c0 + m[0][1] * c1 + m[0][2] * c2, 0.f);
            const float g = std::max(m[1][0] * c0 + m[1][1] * c1 + m[1][2] * c2, 0.f);
            const float b = std::max(m[2][0] * c0 + m[2][1] * c1 + m[2][2] * c2, 0.f);
            out[x - x0] = kLuma[0] * r + kLuma[1] * g + kLuma[2] * b;
        }
    };
    Workspace ws;
    std::vector<float> unavailable;
    for (int band = 0; band < local.bands; ++band) {
        if (beforeBand) beforeBand(band + 1, local.bands);
        const int first = band * bandRows, last = std::min(height, first + bandRows);
        const float* weights = nullptr;
        if (usable(params)) {
            weightPlane(luma, width, height, params, {0, first, width, last}, ws);
            weights = ws.a.values.data();
        } else {
            unavailable.assign(size_t(width) * size_t(last - first), 1.f);
            weights = unavailable.data();
        }
        const int nextStart = std::max(first, last - kReach);
        const int nextRows = last - nextStart;
        savedNext.resize(size_t(nextRows) * size_t(width));
        if (nextRows > 0 && width > 0) {
            std::memcpy(savedNext.data(), vngInOut + size_t(nextStart) * size_t(width),
                size_t(nextRows) * size_t(width) * sizeof(uint16_t[4]));
        }
        parallelRowRanges(last - first, width, [&](int lo, int hi) {
            for (int i = lo; i < hi; ++i) {
                const int y = first + i;
                const float* w = weights + size_t(i) * size_t(width);
                const uint16_t (*a)[4] = aahd + size_t(y) * size_t(width);
                uint16_t (*dst)[4] = vngInOut + size_t(y) * size_t(width);
                double sum = 0;
                uint32_t aahdCount = 0, flatCount = 0;
                for (int x = 0; x < width; ++x) {
                    const float wt = w[x];
                    sum += wt;
                    aahdCount += wt >= 1.f;
                    flatCount += wt <= 0.f;
                    if (wt >= 1.f) {
                        dst[x][0] = a[x][0];
                        dst[x][1] = a[x][1];
                        dst[x][2] = a[x][2];
                        continue;
                    }
                    for (int c = 0; c < 3; ++c) {
                        const float base = dst[x][c];
                        dst[x][c] = uint16_t(base + wt * (float(a[x][c]) - base) + .5f);
                    }
                }
                rowSums[size_t(y)] = sum;
                rowAahd[size_t(y)] = aahdCount;
                rowVng[size_t(y)] = flatCount;
            }
        });
        savedPrev.swap(savedNext);
        savedStart = nextStart;
        savedEnd = last;
        if (sink)
            for (int y = first; y < last; ++y) sink(y, weights + size_t(y - first) * size_t(width));
    }
    double total = 0;
    for (int y = 0; y < height; ++y) {
        total += rowSums[size_t(y)];
        local.aahdPixels += rowAahd[size_t(y)];
        local.vngPixels += rowVng[size_t(y)];
    }
    if (width > 0 && height > 0) {
        local.pixels = size_t(width) * size_t(height);
        local.meanWeight = total / double(local.pixels);
    }
    if (stats) *stats = local;
}

}
