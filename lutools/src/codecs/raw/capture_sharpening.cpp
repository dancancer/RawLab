#include "codecs/raw/capture_sharpening.h"

#include "base/luma_noise_model.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>

namespace sony2fuji {

namespace {

// 条带上下的光晕行数，由参数推出：RL 每次迭代做两次半径 ⌈3σ⌉ 的模糊，条带边缘的截断误差向内传播
// 2·迭代数·半径 行；细节遮罩（σ=1 模糊、Sobel、再一次 σ=1 模糊）7 行；过曝保护的位图按整幅读取，只有
// σ=1 羽化在条带内截断，3 行。三者并行，取最大值；默认参数时不少于原来的 32 行，参数上限（σ 4、10 次迭代）时为 240 行。
int haloRows(const CaptureSharpeningParams& params) {
    const int psfRadius = std::max(1, int(std::ceil(3 * params.sigma)));
    return std::max({32, 2 * params.iterations * psfRadius, 7});
}
constexpr float kEpsilon = 1e-6f;
constexpr float kLuma[3] = {.2126f, .7152f, .0722f};

std::vector<float> gaussianKernel(float sigma) {
    const int radius = std::max(1, int(std::ceil(3 * sigma)));
    std::vector<double> weights(size_t(2 * radius + 1));
    double sum = 0;
    for (int i = -radius; i <= radius; ++i) sum += weights[size_t(i + radius)] = std::exp(-double(i * i) / (2.0 * sigma * sigma));
    std::vector<float> kernel(weights.size());
    for (size_t i = 0; i < weights.size(); ++i) kernel[i] = float(weights[i] / sum);
    return kernel;
}

// 高斯（σ=1）后接 Sobel/8 对单位白噪声的梯度幅值均方根：遮罩用它把梯度换算成噪声倍数。
float detailNoiseResponse(const std::vector<float>& g1) {
    const int r = int(g1.size() / 2);
    const int n = 2 * r + 3;
    std::vector<double> hx(size_t(n) * n, 0);
    // hx = (g1 ⊗ g1) * sobel_x / 8，sobel_x = [1,2,1]^T ⊗ [-1,0,1]（卷积，方向不影响平方和）。
    const double smooth[3] = {1, 2, 1}, diff[3] = {-1, 0, 1};
    for (int y = -r; y <= r; ++y) for (int x = -r; x <= r; ++x)
        for (int sy = -1; sy <= 1; ++sy) for (int sx = -1; sx <= 1; ++sx)
            hx[size_t(y + sy + r + 1) * n + size_t(x + sx + r + 1)] +=
                double(g1[size_t(y + r)]) * g1[size_t(x + r)] * smooth[sy + 1] * diff[sx + 1] / 8;
    double energy = 0;
    for (double v : hx) energy += v * v;
    return float(std::sqrt(2 * energy));
}

float smoothstep(float edge0, float edge1, float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

struct Plane {
    int width = 0, rows = 0;
    std::vector<float> values;
    void resize(int w, int r) {
        width = w;
        rows = r;
        values.resize(size_t(w) * size_t(r));
    }
    float* row(int r) { return values.data() + size_t(r) * size_t(width); }
    const float* row(int r) const { return values.data() + size_t(r) * size_t(width); }
};

struct StoreSum {
    void operator()(float* out, int, int x, float sum) const { out[x] = sum; }
};

// 可分离卷积；左右按图像边界复制，上下按缓冲区边界复制（缓冲区内部边界只影响光晕行）。
// finish 在竖向求和后逐像素收尾（默认写入 target），让后续逐点运算并入同一遍，结果不变。
template <class Finish = StoreSum>
void separableBlur(const Plane& source, Plane& target, Plane& scratch, const std::vector<float>& kernel,
                   Finish finish = {}) {
    const int radius = int(kernel.size() / 2), width = source.width, rows = source.rows;
    scratch.resize(width, rows);
    target.resize(width, rows);
    parallelRowRanges(rows, width, [&](int first, int last) {
        // 复制边界后按抽头外层、像素内层累加，便于向量化；每个像素的求和顺序仍是 k = -radius..radius。
        std::vector<float> padded(size_t(width + 2 * radius));
        for (int r = first; r < last; ++r) {
            const float* in = source.row(r);
            std::fill(padded.begin(), padded.begin() + radius, in[0]);
            std::copy(in, in + width, padded.begin() + radius);
            std::fill(padded.begin() + radius + width, padded.end(), in[width - 1]);
            float* out = scratch.row(r);
            std::fill(out, out + width, 0.f);
            for (int k = 0; k <= 2 * radius; ++k) {
                const float weight = kernel[size_t(k)];
                const float* tap = padded.data() + k;
                for (int x = 0; x < width; ++x) out[x] += weight * tap[x];
            }
        }
    });
    parallelRowRanges(rows, width, [&](int first, int last) {
        std::vector<const float*> taps(kernel.size());
        for (int r = first; r < last; ++r) {
            float* out = target.row(r);
            for (int k = -radius; k <= radius; ++k) taps[size_t(k + radius)] = scratch.row(std::clamp(r + k, 0, rows - 1));
            if (radius == 3) {
                // 常用半径（σ 0.8 与 σ 1）：七个抽头在寄存器里累加，少读写输出行；求和顺序不变。
                const float k0 = kernel[0], k1 = kernel[1], k2 = kernel[2], k3 = kernel[3], k4 = kernel[4], k5 = kernel[5],
                            k6 = kernel[6];
                const float *t0 = taps[0], *t1 = taps[1], *t2 = taps[2], *t3 = taps[3], *t4 = taps[4], *t5 = taps[5],
                            *t6 = taps[6];
                for (int x = 0; x < width; ++x) {
                    float sum = 0.f;
                    sum += k0 * t0[x];
                    sum += k1 * t1[x];
                    sum += k2 * t2[x];
                    sum += k3 * t3[x];
                    sum += k4 * t4[x];
                    sum += k5 * t5[x];
                    sum += k6 * t6[x];
                    finish(out, r, x, sum);
                }
                continue;
            }
            std::fill(out, out + width, 0.f);
            for (size_t k = 0; k < kernel.size(); ++k) {
                const float weight = kernel[k];
                const float* in = taps[k];
                for (int x = 0; x < width; ++x) out[x] += weight * in[x];
            }
            for (int x = 0; x < width; ++x) finish(out, r, x, out[x]);
        }
    });
}

class Stage {
public:
    Stage(uint16_t (*image)[4], int width, int height, const float cameraToRgb[3][4], const CaptureClipMask* clip,
          const CaptureSharpeningParams& params, const noise_model::LumaNoiseFit& noise)
        : image_(image), width_(width), height_(height), clip_(clip), params_(params), noise_(noise),
          psf_(gaussianKernel(params.sigma)), g1_(gaussianKernel(1.f)), response_(detailNoiseResponse(g1_)),
          halo_(haloRows(params)) {
        for (int c = 0; c < 3; ++c) {
            weights_[c] = 0;
            for (int d = 0; d < 3; ++d) weights_[c] += kLuma[d] * cameraToRgb[d][c];
        }
    }

    int halo() const { return halo_; }

    int bandRows() const {
        if (params_.bandRows > 0) return params_.bandRows;
        // 5 个浮点平面 ×（条带 + 上下光晕）；默认参数时 61 MP 约 146 行，33 MP 约 221 行。
        const int fit = int((40.0 * 1024 * 1024) / (20.0 * double(width_))) - 2 * halo_;
        return std::clamp(fit, 64, 256);
    }

    // first 之前的光晕行取自上一条带保存的原始亮度，此后的行直接由尚未改写的相机数据计算。
    void loadLuma(int first, int last, int bandStart) {
        luma_.resize(width_, last - first);
        const int savedRows = std::min(bandStart, last) - first;
        for (int r = 0; r < savedRows; ++r) {
            const int y = first + r;
            std::copy_n(savedLuma_.row(y - savedFirst_), width_, luma_.row(r));
        }
        parallelRowRanges(last - first - std::max(savedRows, 0), width_, [&](int a, int b) {
            for (int r = a + std::max(savedRows, 0); r < b + std::max(savedRows, 0); ++r) {
                const uint16_t (*pixels)[4] = image_ + size_t(first + r) * size_t(width_);
                float* out = luma_.row(r);
                for (int x = 0; x < width_; ++x)
                    out[x] = std::max(0.f, weights_[0] * pixels[x][0] + weights_[1] * pixels[x][1] + weights_[2] * pixels[x][2]);
            }
        });
    }

    // 过曝保护 h：外扩半径内为 1，外侧按 σ=1 高斯羽化；遮罩乘以 1 - h。结果写入 guard，blurred 作临时平面。
    bool buildGuard(int first, int last, Plane& guard, Plane& blurred) {
        if (!clip_ || clippedPixels_ == 0) return false;
        const int radius = params_.clipGuardRadius, rows = last - first;
        guard.resize(width_, rows);
        std::vector<int> reach(size_t(2 * radius + 1));
        for (int dy = -radius; dy <= radius; ++dy)
            reach[size_t(dy + radius)] = int(std::floor(std::sqrt(double(radius * radius - dy * dy)) + 1e-9));
        // 先对条带涉及的每一行位图按各个横向半径做一次膨胀（0/1 字节），再按圆盘的行组合。
        const int firstSource = std::max(0, first - radius), lastSource = std::min(height_, last + radius);
        const int reaches = radius + 1;
        dilated_.assign(size_t(lastSource - firstSource) * size_t(reaches) * size_t(width_), 0);
        parallelRowRanges(lastSource - firstSource, width_, [&](int a, int b) {
            std::vector<int> prefix(size_t(width_) + 1);
            for (int i = a; i < b; ++i) {
                const int y = firstSource + i;
                if (!rowHasClip_[size_t(y)]) continue;
                prefix[0] = 0;
                for (int x = 0; x < width_; ++x) prefix[size_t(x) + 1] = prefix[size_t(x)] + (clip_->test(x, y) ? 1 : 0);
                for (int reachX = 0; reachX <= radius; ++reachX) {
                    uint8_t* out = dilated_.data() + (size_t(i) * size_t(reaches) + size_t(reachX)) * size_t(width_);
                    for (int x = 0; x < width_; ++x) {
                        const int lo = std::max(0, x - reachX), hi = std::min(width_ - 1, x + reachX);
                        out[x] = prefix[size_t(hi) + 1] - prefix[size_t(lo)] > 0;
                    }
                }
            }
        });
        parallelRowRanges(rows, width_, [&](int a, int b) {
            for (int r = a; r < b; ++r) {
                float* out = guard.row(r);
                std::fill(out, out + width_, 0.f);
                const int y = first + r;
                for (int dy = -radius; dy <= radius; ++dy) {
                    const int yy = y + dy;
                    if (yy < 0 || yy >= height_ || !rowHasClip_[size_t(yy)]) continue;
                    const uint8_t* in = dilated_.data() +
                        (size_t(yy - firstSource) * size_t(reaches) + size_t(reach[size_t(dy + radius)])) * size_t(width_);
                    for (int x = 0; x < width_; ++x) if (in[x]) out[x] = 1;
                }
            }
        });
        separableBlur(guard, blurred, scratch_, g1_);
        parallelRowRanges(rows, width_, [&](int a, int b) {
            for (int r = a; r < b; ++r) {
                float* out = guard.row(r);
                const float* soft = blurred.row(r);
                for (int x = 0; x < width_; ++x) out[x] = std::max(out[x], soft[x]);
            }
        });
        return true;
    }

    // 只用成员平面（亮度、遮罩、估计、工作、临时），条带之间复用容量，峰值为 5 个平面。
    void buildMask(int first, int last) {
        Plane& smooth = work_;
        separableBlur(luma_, smooth, scratch_, g1_);
        const int rows = last - first;
        mask_.resize(width_, rows);
        const float a = noise_.a, b = noise_.b;
        parallelRowRanges(rows, width_, [&](int lo, int hi) {
            for (int r = lo; r < hi; ++r) {
                const float* up = smooth.row(std::max(r - 1, 0));
                const float* mid = smooth.row(r);
                const float* down = smooth.row(std::min(r + 1, rows - 1));
                const float* y = luma_.row(r);
                float* out = mask_.row(r);
                for (int x = 0; x < width_; ++x) {
                    const int xl = std::max(x - 1, 0), xr = std::min(x + 1, width_ - 1);
                    const float gx = ((up[xr] - up[xl]) + 2 * (mid[xr] - mid[xl]) + (down[xr] - down[xl])) * .125f;
                    const float gy = ((down[xl] - up[xl]) + 2 * (down[x] - up[x]) + (down[xr] - up[xr])) * .125f;
                    const float sigma = std::sqrt(std::max(a * y[x] + b, 1e-12f));
                    out[x] = smoothstep(params_.maskLow, params_.maskHigh, std::sqrt(gx * gx + gy * gy) / (response_ * sigma));
                }
            }
        });
        separableBlur(mask_, mask_, scratch_, g1_);
        Plane& guard = estimate_;
        if (buildGuard(first, last, guard, work_)) {
            parallelRowRanges(rows, width_, [&](int lo, int hi) {
                for (int r = lo; r < hi; ++r) {
                    float* out = mask_.row(r);
                    const float* h = guard.row(r);
                    for (int x = 0; x < width_; ++x) out[x] = h[x] >= 1.f ? 0.f : out[x] * (1.f - h[x]);
                }
            });
        }
    }

    // u0 = Y；u <- u · G(Y / max(G(u), ε))。比值与乘法并入两次模糊的竖向收尾，逐像素运算与分开写时相同。
    void deconvolve() {
        estimate_.resize(luma_.width, luma_.rows);
        Plane& work = work_;
        for (int iteration = 0; iteration < params_.iterations; ++iteration) {
            const Plane& current = iteration == 0 ? luma_ : estimate_;
            separableBlur(current, work, scratch_, psf_, [&](float* out, int r, int x, float sum) {
                out[x] = luma_.row(r)[x] / std::max(sum, kEpsilon);
            });
            separableBlur(work, work, scratch_, psf_, [&, iteration](float*, int r, int x, float sum) {
                float* u = estimate_.row(r);
                u[x] = (iteration == 0 ? luma_.row(r)[x] : u[x]) * sum;
            });
        }
    }

    void saveLuma(int first, int bandEnd) {
        // 下一条带上方光晕的原始亮度：本条带最后 halo_ 行，写回前保存。
        savedFirst_ = std::max(first, bandEnd - halo_);
        savedLuma_.resize(width_, bandEnd - savedFirst_);
        for (int y = savedFirst_; y < bandEnd; ++y) std::copy_n(luma_.row(y - first), width_, savedLuma_.row(y - savedFirst_));
    }

    void write(int first, int bandStart, int bandEnd, std::vector<double>& maskSums) {
        const int rows = luma_.rows;
        const float tolerance = params_.rangeTolerance;
        parallelRowRanges(bandEnd - bandStart, width_, [&](int lo, int hi) {
            for (int band = lo; band < hi; ++band) {
                const int r = bandStart - first + band;
                const float* up = luma_.row(std::max(r - 1, 0));
                const float* mid = luma_.row(r);
                const float* down = luma_.row(std::min(r + 1, rows - 1));
                const float* u = estimate_.row(r);
                const float* m = mask_.row(r);
                uint16_t (*pixels)[4] = image_ + size_t(bandStart + band) * size_t(width_);
                double sum = 0;
                for (int x = 0; x < width_; ++x) {
                    sum += m[x];
                    const float y = mid[x];
                    if (m[x] <= 0.f || y <= kEpsilon) continue;
                    float sharpened = y + m[x] * (u[x] - y);
                    if (tolerance >= 0) {
                        const int xl = std::max(x - 1, 0), xr = std::min(x + 1, width_ - 1);
                        const float lowest = std::min({up[xl], up[x], up[xr], mid[xl], y, mid[xr], down[xl], down[x], down[xr]});
                        const float highest = std::max({up[xl], up[x], up[xr], mid[xl], y, mid[xr], down[xl], down[x], down[xr]});
                        sharpened = std::clamp(sharpened, lowest * (1 - tolerance), highest * (1 + tolerance));
                    }
                    const float gain = sharpened / y;
                    for (int c = 0; c < 3; ++c) {
                        const float value = float(pixels[x][c]) * gain;
                        pixels[x][c] = uint16_t(std::clamp(std::lround(value), 0L, 65535L));
                    }
                }
                maskSums[size_t(bandStart + band)] = sum;
            }
        });
    }

    void countClipped() {
        rowHasClip_.assign(size_t(height_), 0);
        if (!clip_) return;
        for (int y = 0; y < height_; ++y) {
            const uint8_t* bits = clip_->bits.data() + size_t(y) * clip_->rowBytes;
            size_t count = 0;
            for (size_t i = 0; i < clip_->rowBytes; ++i) {
                uint8_t v = bits[i];
                if (i + 1 == clip_->rowBytes && (width_ & 7)) v &= uint8_t((1u << (width_ & 7)) - 1);
                while (v) { count += v & 1u; v >>= 1; }
            }
            rowHasClip_[size_t(y)] = count > 0;
            clippedPixels_ += count;
        }
    }

    size_t clippedPixels() const { return clippedPixels_; }

private:
    uint16_t (*image_)[4];
    int width_, height_;
    const CaptureClipMask* clip_;
    CaptureSharpeningParams params_;
    noise_model::LumaNoiseFit noise_;
    std::vector<float> psf_, g1_;
    float response_;
    int halo_;
    float weights_[3]{};
    Plane luma_, mask_, estimate_, work_, scratch_, savedLuma_;
    std::vector<uint8_t> dilated_;
    int savedFirst_ = 0;
    std::vector<uint8_t> rowHasClip_;
    size_t clippedPixels_ = 0;
};

} // namespace

ErrorCode applyCaptureSharpening(uint16_t (*image)[4], int width, int height, int channels,
                                 const float cameraToRgb[3][4], const CaptureClipMask* clip,
                                 const CaptureSharpeningParams& params, CaptureSharpeningStats* stats) {
    if (stats) *stats = {};
    if (!image || width <= 0 || height <= 0 || channels != 3 || !cameraToRgb) return ErrorCode::InvalidFormat;
    if (!std::isfinite(params.sigma) || params.sigma <= 0 || params.sigma > 4 || params.iterations < 0 || params.iterations > 10 ||
        !(params.maskHigh > params.maskLow) || params.clipGuardRadius < 0 || params.clipGuardRadius > 16 ||
        !std::isfinite(params.rangeTolerance) || params.bandRows < 0)
        return ErrorCode::InvalidFormat;
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) if (!std::isfinite(cameraToRgb[r][c])) return ErrorCode::InvalidFormat;
    if (clip && (clip->width != width || clip->height != height || clip->rowBytes != (size_t(width) + 7) / 8 ||
                 clip->bits.size() != clip->rowBytes * size_t(height)))
        return ErrorCode::InvalidFormat;
    if (params.iterations == 0) return ErrorCode::Success;

    // 阶段一（可取消，不改像素）：在锐化前的数据上拟合亮度噪声模型，样块选择与 C5 相同。
    const auto noise = noise_model::estimateLumaNoise(width, height, [&](int x0, int y0, float* patch) {
        for (int py = 0; py < 64; ++py) {
            const uint16_t (*pixels)[4] = image + size_t(y0 + py) * size_t(width) + size_t(x0);
            float* out = patch + size_t(py) * 64 * 3;
            for (int px = 0; px < 64; ++px)
                for (int d = 0; d < 3; ++d)
                    out[px * 3 + d] = cameraToRgb[d][0] * pixels[px][0] + cameraToRgb[d][1] * pixels[px][1] + cameraToRgb[d][2] * pixels[px][2];
        }
        return true;
    }, ProcessingVersion::FrontEndV4);
    if (stats) {
        stats->aY = noise.a;
        stats->bY = noise.b;
        stats->noiseTiles = noise.flatTiles;
        stats->constantNoiseFallback = noise.constantFallback;
    }
    if (!noise.available) return ErrorCode::Success;

    Stage stage(image, width, height, cameraToRgb, clip, params, noise);
    stage.countClipped();
    const int bandRows = stage.bandRows();
    std::vector<double> maskSums(size_t(height), 0);
    const ProcessingCancellation outer = processingCancellation;
    int bands = 0;
    std::unique_ptr<ProcessingCancellationScope> suppress;
    for (int bandStart = 0; bandStart < height; bandStart += bandRows, ++bands) {
        const int bandEnd = std::min(height, bandStart + bandRows);
        const int halo = stage.halo();
        const int first = std::max(0, bandStart - halo), last = std::min(height, bandEnd + halo);
        stage.loadLuma(first, last, bandStart);
        stage.buildMask(first, last);
        stage.deconvolve();
        stage.saveLuma(first, bandEnd);
        if (bands == 0) {
            // 第一次写回前最后一次响应取消；此后写完全部条带再检查，避免留下半锐化的图像。
            checkProcessingCancellation();
            suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
        }
        stage.write(first, bandStart, bandEnd, maskSums);
    }
    suppress.reset();
    if (stats) {
        stats->applied = true;
        stats->bands = bands;
        stats->clippedPixels = stage.clippedPixels();
        double sum = 0;
        for (double v : maskSums) sum += v;
        stats->meanMask = sum / (double(width) * height);
    }
    outer.check();
    return ErrorCode::Success;
}

} // namespace sony2fuji
