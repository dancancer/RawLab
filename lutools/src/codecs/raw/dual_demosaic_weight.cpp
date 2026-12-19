#include "codecs/raw/dual_demosaic_weight.h"

#include "base/luma_noise_model.h"
#include "base/parallel_pixels.h"
#include <algorithm>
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

// 与 OpenCV 的 getGaussianKernel 相同：双精度求值、归一化后转成单精度。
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

// reflect-101（OpenCV BORDER_REFLECT_101）；短于核半径的图像按周期反射。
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

// 覆盖整幅坐标里一个矩形的浮点平面。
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

void lumaPlane(const LumaSource& luma, const Rect& r, Plane& out) {
    out.reset(r);
    parallelRowRanges(r.height(), r.width(), [&](int first, int last) {
        for (int i = first; i < last; ++i) luma(r.y0 + i, r.x0, r.x1, out.row(r.y0 + i));
    });
}

// 可分离高斯：src 必须覆盖 dst 外扩半径（在图像内、按 reflect-101 折回）的范围。
// 每个输出按抽头顺序 k = −r…r 累加，与条带或窗口的划分无关。
void blur(const Plane& src, const Rect& dst, const Kernel& kernel, int width, int height, Plane& scratch, Plane& out) {
    const int radius = kernel.radius, taps = 2 * radius + 1;
    const Rect rows{dst.x0, std::max(0, dst.y0 - radius), dst.x1, std::min(height, dst.y1 + radius)};
    scratch.reset(rows);
    parallelRowRanges(rows.height(), rows.width(), [&](int first, int last) {
        std::vector<float> padded(size_t(dst.width() + 2 * radius));
        for (int i = first; i < last; ++i) {
            const int y = rows.y0 + i;
            const float* in = src.row(y);
            for (int j = 0; j < int(padded.size()); ++j)
                padded[size_t(j)] = in[reflect101(dst.x0 - radius + j, width) - src.rect.x0];
            float* o = scratch.row(y);
            std::fill(o, o + dst.width(), 0.f);
            for (int k = 0; k < taps; ++k) {
                const float weight = kernel.taps[size_t(k)];
                const float* tap = padded.data() + k;
                for (int x = 0; x < dst.width(); ++x) o[x] += weight * tap[x];
            }
        }
    });
    out.reset(dst);
    parallelRowRanges(dst.height(), dst.width(), [&](int first, int last) {
        std::vector<const float*> rowsAt(static_cast<size_t>(taps));
        for (int i = first; i < last; ++i) {
            const int y = dst.y0 + i;
            for (int k = 0; k < taps; ++k) rowsAt[size_t(k)] = scratch.row(reflect101(y + k - radius, height));
            float* o = out.row(y);
            std::fill(o, o + dst.width(), 0.f);
            for (int k = 0; k < taps; ++k) {
                const float weight = kernel.taps[size_t(k)];
                const float* tap = rowsAt[size_t(k)];
                for (int x = 0; x < dst.width(); ++x) o[x] += weight * tap[x];
            }
        }
    });
}

// 逐像素归一化梯度能量 (gx² + gy²) / varY(Ys)，未除 kPixel、未封顶；ys 覆盖 dst 外扩 1 像素。
void energyPlane(const Plane& ys, const Rect& dst, const NoiseParams& params, int width, int height, Plane& out) {
    out.reset(dst);
    parallelRowRanges(dst.height(), dst.width(), [&](int first, int last) {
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
    });
}

void capEnergy(Plane& energy, float kPixel) {
    const float scale = std::max(kPixel, kCalibrationFloor);
    parallelRowRanges(energy.rect.height(), energy.rect.width(), [&](int first, int last) {
        const size_t w = size_t(energy.rect.width());
        for (size_t i = size_t(first) * w; i < size_t(last) * w; ++i)
            energy.values[i] = std::min(energy.values[i] / scale, kEnergyCap);
    });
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

// 权重流水线；dst 之外的所需范围按 kReach 自动外扩（在图像内）。结果留在 ws.a（覆盖 dst）。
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
    // 归一化抽头之和在单精度下不正好是 1：全 1 窗口模糊后约为 1 − 6e-8。离 0 或 1 不到 1e-6 时取端点，
    // 让“权重为 1”就是 AAHD、“权重为 0”就是 VNG；(1 − w)·65535 < 0.5，混合结果本来就不变。
    parallelRowRanges(dst.height(), dst.width(), [&](int first, int last) {
        const size_t w = size_t(dst.width());
        for (size_t i = size_t(first) * w; i < size_t(last) * w; ++i) {
            const float value = ws.a.values[i];
            ws.a.values[i] = value >= 1.f - kWeightSnap ? 1.f : value <= kWeightSnap ? 0.f : value;
        }
    });
}

// numpy.median：偶数个取中间两个的平均。
float median(std::vector<float>& values) {
    if (values.empty()) return 0;
    const size_t middle = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + ptrdiff_t(middle), values.end());
    const float upper = values[middle];
    if (values.size() % 2) return upper;
    const float lower = *std::max_element(values.begin(), values.begin() + ptrdiff_t(middle));
    return float((double(lower) + double(upper)) / 2);
}

} // namespace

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
    // 只在噪声模型由平坦样块拟合出来时（至少 8 个，见 noise_model.h）启用混合，标定也只用这些样块。
    // 常数回退说明照片里找不到足够的纯噪声区（无噪声合成图、满幅纹理、细密图案）：这时最安静的样块或
    // 少数通过平坦门的样块往往就是纹理，用它们标定会把纹理本身当成噪声（满幅细线、波带片整幅取 VNG），
    // 所以权重恒为 1，结果就是原来的 AAHD。
    if (!fit.available || fit.constantFallback || fit.flatTileOrigins.empty()) return params;
    const auto& tiles = fit.flatTileOrigins;

    // 标定只需样块周围 kReach 以内的亮度；同一像素的能量与条带计算逐位相同。
    const LumaSource luma = [&](int y, int x0, int x1, float* out) { lumaRow(vng, y, x0, x1, out); };
    const int windowRadius = windowKernel().radius;
    std::vector<Plane> energies(tiles.size());
    std::vector<float> samples;
    samples.reserve(tiles.size() * 64 * 64);
    Workspace ws;
    for (size_t t = 0; t < tiles.size(); ++t) {
        checkProcessingCancellation();
        const Rect tile{tiles[t][0], tiles[t][1], tiles[t][0] + 64, tiles[t][1] + 64};
        const Rect s1 = grow(tile, windowRadius, width, height);
        const Rect s2 = grow(s1, 1, width, height);
        lumaPlane(luma, grow(s2, preKernel().radius, width, height), ws.a);
        blur(ws.a, s2, preKernel(), width, height, ws.scratch, ws.b);
        energyPlane(ws.b, s1, params, width, height, energies[t]);
        for (int y = tile.y0; y < tile.y1; ++y) {
            const float* row = energies[t].row(y) + (tile.x0 - s1.x0);
            samples.insert(samples.end(), row, row + 64);
        }
    }
    params.kPixel = median(samples);
    samples.clear();
    for (size_t t = 0; t < tiles.size(); ++t) {
        const Rect tile{tiles[t][0], tiles[t][1], tiles[t][0] + 64, tiles[t][1] + 64};
        capEnergy(energies[t], params.kPixel);
        blur(energies[t], tile, windowKernel(), width, height, ws.scratch, ws.b);
        samples.insert(samples.end(), ws.b.values.begin(), ws.b.values.end());
    }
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
                        // 结果落在 VNG 与 AAHD 之间，加 0.5 截断即四舍五入，不会越界。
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

} // namespace sony2fuji::dual_demosaic
