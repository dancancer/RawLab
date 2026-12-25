#include "codecs/raw/capture_sharpening.h"

#include "base/luma_noise_model.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simd_ops.h"
#include "platform/sdr_memory_admission.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <type_traits>
#include <utility>

namespace sony2fuji {

namespace {

constexpr float kEpsilon = 1e-6f;
constexpr float kCornerBoostThreshold = 1e-4f;
constexpr float kLuma[3] = {.2126f, .7152f, .0722f};

int haloRows(const CaptureSharpeningParams& params) {
    const float maxSigma = params.sigma + std::max(0.0f, params.cornerBoost);
    const int psfRadius = std::max(1, int(std::ceil(3.0f * maxSigma)));
    return std::max({32, 2 * params.iterations * psfRadius, params.clipGuardRadius + 8, 7});
}

std::vector<float> gaussianKernel(float sigma) {
    const int radius = std::max(1, int(std::ceil(3 * sigma)));
    std::vector<double> weights(size_t(2 * radius + 1));
    double sum = 0;
    for (int i = -radius; i <= radius; ++i) sum += weights[size_t(i + radius)] = std::exp(-double(i * i) / (2.0 * sigma * sigma));
    std::vector<float> kernel(weights.size());
    for (size_t i = 0; i < weights.size(); ++i) kernel[i] = float(weights[i] / sum);
    return kernel;
}

float detailNoiseResponse(const std::vector<float>& g1) {
    const int r = int(g1.size() / 2);
    const int n = 2 * r + 3;
    std::vector<double> hx(size_t(n) * n, 0);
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

template <class Finish = StoreSum>
void separableBlur(const Plane& source, Plane& target, Plane& scratch, const std::vector<float>& kernel,
                   bool useSimd, Finish finish = {}) {
    const int radius = int(kernel.size() / 2), width = source.width, rows = source.rows;
    const int tapCount = int(kernel.size());
    scratch.resize(width, rows);
    target.resize(width, rows);
    if (useSimd) {
        parallelRowRanges(rows, width, [&](int first, int last) {
            for (int r = first; r < last; ++r) {
                simd_hwy::convolveRowHorizontal(source.row(r), scratch.row(r), width, kernel.data(), radius);
            }
        });
        parallelRowRanges(rows, width, [&](int first, int last) {
            std::vector<const float*> taps(static_cast<size_t>(tapCount));
            std::vector<float> rowBuf;
            if constexpr (!std::is_same_v<Finish, StoreSum>) {
                rowBuf.resize(size_t(width));
            }
            for (int r = first; r < last; ++r) {
                float* out = target.row(r);
                for (int k = -radius; k <= radius; ++k) {
                    taps[size_t(k + radius)] = scratch.row(std::clamp(r + k, 0, rows - 1));
                }
                if constexpr (std::is_same_v<Finish, StoreSum>) {
                    simd_hwy::convolveRowVertical(taps.data(), out, width, kernel.data(), tapCount);
                } else {
                    simd_hwy::convolveRowVertical(taps.data(), rowBuf.data(), width, kernel.data(), tapCount);
                    for (int x = 0; x < width; ++x) finish(out, r, x, rowBuf[size_t(x)]);
                }
            }
        });
        return;
    }

    parallelRowRanges(rows, width, [&](int first, int last) {
        std::vector<float> padded(size_t(width + 2 * radius));
        for (int r = first; r < last; ++r) {
            const float* in = source.row(r);
            std::fill(padded.begin(), padded.begin() + radius, in[0]);
            std::copy(in, in + width, padded.begin() + radius);
            std::fill(padded.begin() + radius + width, padded.end(), in[width - 1]);
            float* out = scratch.row(r);
            if (radius == 3) {
                const float k0 = kernel[0], k1 = kernel[1], k2 = kernel[2], k3 = kernel[3], k4 = kernel[4], k5 = kernel[5],
                            k6 = kernel[6];
                const float* p = padded.data();
                for (int x = 0; x < width; ++x) {
                    out[x] = k0 * p[x] + k1 * p[x + 1] + k2 * p[x + 2] + k3 * p[x + 3] +
                        k4 * p[x + 4] + k5 * p[x + 5] + k6 * p[x + 6];
                }
            } else {
                std::fill(out, out + width, 0.f);
                for (int k = 0; k <= 2 * radius; ++k) {
                    const float weight = kernel[size_t(k)];
                    const float* tap = padded.data() + k;
                    for (int x = 0; x < width; ++x) out[x] += weight * tap[x];
                }
            }
        }
    });
    parallelRowRanges(rows, width, [&](int first, int last) {
        std::vector<const float*> taps(kernel.size());
        for (int r = first; r < last; ++r) {
            float* out = target.row(r);
            for (int k = -radius; k <= radius; ++k) taps[size_t(k + radius)] = scratch.row(std::clamp(r + k, 0, rows - 1));
            if (radius == 3) {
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

bool validateInputs(const void* image, int width, int height, int channels,
                    const float cameraToRgb[3][4], const CaptureClipMask* clip,
                    const CaptureSharpeningParams& params) {
    if (!image || width <= 0 || height <= 0 || channels != 3 || !cameraToRgb) return false;
    if (!std::isfinite(params.sigma) || params.sigma <= 0 || params.sigma > 4 || params.iterations < 0 || params.iterations > 10 ||
        !std::isfinite(params.maskLow) || !std::isfinite(params.maskHigh) || !(params.maskHigh > params.maskLow) ||
        params.clipGuardRadius < 0 || params.clipGuardRadius > 16 ||
        !std::isfinite(params.rangeTolerance) || params.bandRows < 0 ||
        !std::isfinite(params.cornerBoost) || params.cornerBoost < 0.0f || params.cornerBoost > 0.50f)
        return false;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(cameraToRgb[r][c])) return false;
        }
    }
    if (clip && (clip->width != width || clip->height != height || clip->rowBytes != (size_t(width) + 7) / 8 ||
                 clip->bits.size() != clip->rowBytes * size_t(height)))
        return false;
    return true;
}

class Stage {
public:
    Stage(const uint16_t (*image)[4], const uint16_t* packedRgb3, int width, int height,
          const float cameraToRgb[3][4], const CaptureClipMask* clip,
          const CaptureSharpeningParams& params, const noise_model::LumaNoiseFit& noise)
        : image_(image), packedRgb3_(packedRgb3), width_(width), height_(height), clip_(clip), params_(params), noise_(noise),
          psf_(gaussianKernel(params.sigma)),
          psfCorner_(params.cornerBoost > kCornerBoostThreshold ? gaussianKernel(params.sigma + params.cornerBoost) : std::vector<float>{}),
          g1_(gaussianKernel(1.f)), response_(detailNoiseResponse(g1_)),
          halo_(haloRows(params)),
          useDualKernel_(params.cornerBoost > kCornerBoostThreshold) {
        for (int c = 0; c < 3; ++c) {
            weights_[c] = 0;
            for (int d = 0; d < 3; ++d) weights_[c] += kLuma[d] * cameraToRgb[d][c];
        }
    }

    int halo() const { return halo_; }

    int bandRows() const {
        if (params_.bandRows > 0) return params_.bandRows;
        const double bytesPerPixel = useDualKernel_ ? 28.0 : 20.0;
        const int fit = int((40.0 * 1024 * 1024) / (bytesPerPixel * double(width_))) - 2 * halo_;
        return std::clamp(fit, 64, 256);
    }

    void loadLuma(int first, int last, int bandStart) {
        const int rows = last - first;
        luma_.resize(width_, rows);
        int copiedRows = 0;
        if (savedLuma_.rows > 0 && first >= savedFirst_ && first < savedFirst_ + savedLuma_.rows) {
            const int savedEnd = std::min({bandStart, last, savedFirst_ + savedLuma_.rows});
            copiedRows = std::max(0, savedEnd - first);
            for (int r = 0; r < copiedRows; ++r) {
                const int y = first + r;
                std::copy_n(savedLuma_.row(y - savedFirst_), width_, luma_.row(r));
            }
        }
        if (rows > copiedRows) {
            parallelRowRanges(rows - copiedRows, width_, [&](int a, int b) {
                for (int r = a + copiedRows; r < b + copiedRows; ++r) {
                    float* out = luma_.row(r);
                    if (packedRgb3_) {
                        const uint16_t* pixels = packedRgb3_ + size_t(first + r) * size_t(width_) * 3u;
                        for (int x = 0; x < width_; ++x) {
                            const size_t base = size_t(x) * 3u;
                            out[x] = std::max(0.f, weights_[0] * pixels[base] + weights_[1] * pixels[base + 1u] + weights_[2] * pixels[base + 2u]);
                        }
                    } else {
                        const uint16_t (*pixels)[4] = image_ + size_t(first + r) * size_t(width_);
                        for (int x = 0; x < width_; ++x)
                            out[x] = std::max(0.f, weights_[0] * pixels[x][0] + weights_[1] * pixels[x][1] + weights_[2] * pixels[x][2]);
                    }
                }
            });
        }
    }

    bool buildGuard(int first, int last, Plane& guard, Plane& blurred) {
        if (!clip_ || clippedPixels_ == 0) return false;
        const int radius = params_.clipGuardRadius, rows = last - first;
        guard.resize(width_, rows);
        std::vector<int> reach(size_t(2 * radius + 1));
        for (int dy = -radius; dy <= radius; ++dy)
            reach[size_t(dy + radius)] = int(std::floor(std::sqrt(double(radius * radius - dy * dy)) + 1e-9));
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
        separableBlur(guard, blurred, scratch_, g1_, params_.useSimd);
        parallelRowRanges(rows, width_, [&](int a, int b) {
            for (int r = a; r < b; ++r) {
                float* out = guard.row(r);
                const float* soft = blurred.row(r);
                for (int x = 0; x < width_; ++x) out[x] = std::max(out[x], soft[x]);
            }
        });
        return true;
    }

    bool buildMask(int first, int last) {
        Plane& smooth = work_;
        separableBlur(luma_, smooth, scratch_, g1_, params_.useSimd);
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
        separableBlur(mask_, mask_, scratch_, g1_, params_.useSimd);
        Plane& guard = estimate_;
        const bool hasGuard = buildGuard(first, last, guard, work_);
        if (hasGuard) {
            parallelRowRanges(rows, width_, [&](int lo, int hi) {
                for (int r = lo; r < hi; ++r) {
                    float* out = mask_.row(r);
                    const float* h = guard.row(r);
                    for (int x = 0; x < width_; ++x) out[x] = h[x] >= 1.f ? 0.f : out[x] * (1.f - h[x]);
                }
            });
        }
        return hasGuard;
    }

    void deconvolve(int first) {
        estimate_.resize(luma_.width, luma_.rows);
        if (!useDualKernel_) {
            Plane& work = work_;
            for (int iteration = 0; iteration < params_.iterations; ++iteration) {
                const Plane& current = iteration == 0 ? luma_ : estimate_;
                separableBlur(current, work, scratch_, psf_, params_.useSimd, [&](float* out, int r, int x, float sum) {
                    out[x] = luma_.row(r)[x] / std::max(sum, kEpsilon);
                });
                separableBlur(work, work, scratch_, psf_, params_.useSimd, [&, iteration](float*, int r, int x, float sum) {
                    float* u = estimate_.row(r);
                    u[x] = (iteration == 0 ? luma_.row(r)[x] : u[x]) * sum;
                });
            }
            return;
        }
        deconvolveDualKernel(first);
    }

    void saveLuma(int first, int bandEnd) {
        savedFirst_ = std::max(first, bandEnd - halo_);
        savedLuma_.resize(width_, bandEnd - savedFirst_);
        for (int y = savedFirst_; y < bandEnd; ++y) std::copy_n(luma_.row(y - first), width_, savedLuma_.row(y - savedFirst_));
    }

    void write(uint16_t (*dstImage)[4], int first, int bandStart, int bandEnd, std::vector<double>& maskSums) {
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
                uint16_t (*pixels)[4] = dstImage + size_t(bandStart + band) * size_t(width_);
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

    void writeMaskPreview(int first, int bandStart, int bandEnd, bool hasGuard,
                          int roiX, int roiY, int roiW, uint8_t* outRgba8) {
        parallelRowRanges(bandEnd - bandStart, roiW, [&](int lo, int hi) {
            for (int band = lo; band < hi; ++band) {
                const int y = bandStart + band;
                const int r = y - first;
                const float* m = mask_.row(r) + roiX;
                const float* h = hasGuard ? (estimate_.row(r) + roiX) : nullptr;
                uint8_t* dst = outRgba8 + size_t(y - roiY) * size_t(roiW) * 4u;
                for (int dx = 0; dx < roiW; ++dx) {
                    const float gray = std::clamp(m[dx], 0.0f, 1.0f) * 255.0f;
                    const float guardVal = h ? std::clamp(h[dx], 0.0f, 1.0f) : 0.0f;
                    const float inv = 1.0f - guardVal;
                    dst[size_t(dx) * 4u + 0u] = uint8_t(std::clamp(std::lround(gray * inv + 235.0f * guardVal), 0L, 255L));
                    dst[size_t(dx) * 4u + 1u] = uint8_t(std::clamp(std::lround(gray * inv + 80.0f * guardVal), 0L, 255L));
                    dst[size_t(dx) * 4u + 2u] = uint8_t(std::clamp(std::lround(gray * inv + 72.0f * guardVal), 0L, 255L));
                    dst[size_t(dx) * 4u + 3u] = 255u;
                }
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
    void buildRadialWeights(int first, int rows) {
        radialWeight_.resize(width_, rows);
        const float cx = 0.5f * float(width_ - 1);
        const float cy = 0.5f * float(height_ - 1);
        const float invRmax = 1.0f / std::max(1e-6f, std::hypot(cx, cy));
        parallelRowRanges(rows, width_, [&](int lo, int hi) {
            for (int r = lo; r < hi; ++r) {
                const float dy = float(first + r) - cy;
                const float dy2 = dy * dy;
                float* out = radialWeight_.row(r);
                for (int x = 0; x < width_; ++x) {
                    const float dx = float(x) - cx;
                    const float normR = std::sqrt(dx * dx + dy2) * invRmax;
                    out[x] = smoothstep(0.25f, 1.0f, normR);
                }
            }
        });
    }

    void deconvolveDualKernel(int first) {
        const int rows = luma_.rows;
        buildRadialWeights(first, rows);
        work2_.resize(width_, rows);
        for (int iteration = 0; iteration < params_.iterations; ++iteration) {
            const Plane& current = iteration == 0 ? luma_ : estimate_;
            // Forward: K u = (1 - w) * (G_s0 * u) + w * (G_s1 * u), then v = y / max(K u, eps).
            separableBlur(current, work_, scratch_, psf_, params_.useSimd);
            separableBlur(current, work2_, scratch_, psfCorner_, params_.useSimd,
                [&](float* out, int r, int x, float blur1) {
                    const float w = radialWeight_.row(r)[x];
                    const float ku = (1.0f - w) * work_.row(r)[x] + w * blur1;
                    out[x] = luma_.row(r)[x] / std::max(ku, kEpsilon);
                });
            // Split weighted ratios for exact linear adjoint: K^T v = G_s0 * ((1 - w) * v) + G_s1 * (w * v).
            parallelRowRanges(rows, width_, [&](int lo, int hi) {
                for (int r = lo; r < hi; ++r) {
                    const float* wRow = radialWeight_.row(r);
                    float* v0 = work_.row(r);
                    float* v1 = work2_.row(r);
                    for (int x = 0; x < width_; ++x) {
                        const float v = v1[x];
                        const float w = wRow[x];
                        v0[x] = (1.0f - w) * v;
                        v1[x] = w * v;
                    }
                }
            });
            separableBlur(work_, work_, scratch_, psf_, params_.useSimd);
            separableBlur(work2_, work2_, scratch_, psfCorner_, params_.useSimd,
                [&, iteration](float*, int r, int x, float adj1) {
                    const float ktv = work_.row(r)[x] + adj1;
                    float* u = estimate_.row(r);
                    u[x] = (iteration == 0 ? luma_.row(r)[x] : u[x]) * ktv;
                });
        }
    }

    const uint16_t (*image_)[4];
    const uint16_t* packedRgb3_ = nullptr;
    int width_, height_;
    const CaptureClipMask* clip_;
    CaptureSharpeningParams params_;
    noise_model::LumaNoiseFit noise_;
    std::vector<float> psf_, psfCorner_, g1_;
    float response_;
    int halo_;
    bool useDualKernel_ = false;
    float weights_[3]{};
    Plane luma_, mask_, estimate_, work_, work2_, radialWeight_, scratch_, savedLuma_;
    std::vector<uint8_t> dilated_;
    int savedFirst_ = 0;
    std::vector<uint8_t> rowHasClip_;
    size_t clippedPixels_ = 0;
};

} // namespace

noise_model::LumaNoiseFit estimateCaptureSharpeningNoise(
    const uint16_t (*image)[4],
    int width,
    int height,
    const float cameraToRgb[3][4]) {
    return noise_model::estimateLumaNoise(width, height, [&](int x0, int y0, float* patch) {
        for (int py = 0; py < 64; ++py) {
            const uint16_t (*pixels)[4] = image + size_t(y0 + py) * size_t(width) + size_t(x0);
            float* out = patch + size_t(py) * 64 * 3;
            for (int px = 0; px < 64; ++px) {
                for (int d = 0; d < 3; ++d) {
                    out[px * 3 + d] = cameraToRgb[d][0] * pixels[px][0] +
                                      cameraToRgb[d][1] * pixels[px][1] +
                                      cameraToRgb[d][2] * pixels[px][2];
                }
            }
        }
        return true;
    }, ProcessingVersion::FrontEndV4);
}

noise_model::LumaNoiseFit estimateCaptureSharpeningNoisePacked(
    const uint16_t* packedRgb3,
    int width,
    int height,
    const float cameraToRgb[3][4]) {
    return noise_model::estimateLumaNoise(width, height, [&](int x0, int y0, float* patch) {
        for (int py = 0; py < 64; ++py) {
            const uint16_t* pixels = packedRgb3 + (size_t(y0 + py) * size_t(width) + size_t(x0)) * 3u;
            float* out = patch + size_t(py) * 64 * 3;
            for (int px = 0; px < 64; ++px) {
                const size_t base = size_t(px) * 3u;
                for (int d = 0; d < 3; ++d) {
                    out[px * 3 + d] = cameraToRgb[d][0] * pixels[base] +
                                      cameraToRgb[d][1] * pixels[base + 1u] +
                                      cameraToRgb[d][2] * pixels[base + 2u];
                }
            }
        }
        return true;
    }, ProcessingVersion::FrontEndV4);
}

const uint16_t* tryPackCaptureFallback(const uint16_t (*image)[4], int width, int height, std::vector<uint16_t>& out) {
    if (!image || width <= 0 || height <= 0) return nullptr;
    const uint64_t bytes = sdrFrameBytes(uint64_t(width), uint64_t(height), 3u * sizeof(uint16_t));
#if defined(__ANDROID__) || defined(SONY2FUJI_PLATFORM_IOS)
    constexpr uint64_t kMaxFallbackBytes = 64ull * 1024ull * 1024ull;
#else
    constexpr uint64_t kMaxFallbackBytes = 256ull * 1024ull * 1024ull;
#endif
    if (bytes == 0 || bytes > kMaxFallbackBytes || (bytes / sizeof(uint16_t)) > size_t(-1)) return nullptr;
    try {
        admitSdrMemory(bytes);
        out.resize(size_t(bytes / sizeof(uint16_t)));
        parallelRowRanges(height, width, [&](int a, int b) {
            for (int y = a; y < b; ++y) {
                const uint16_t (*src)[4] = image + size_t(y) * size_t(width);
                uint16_t* dst = out.data() + size_t(y) * size_t(width) * 3u;
                for (int x = 0; x < width; ++x) { dst[size_t(x) * 3u] = src[x][0]; dst[size_t(x) * 3u + 1u] = src[x][1]; dst[size_t(x) * 3u + 2u] = src[x][2]; }
            }
        });
        return out.data();
    } catch (const ProcessingCancelled&) { out.clear(); out.shrink_to_fit(); throw; }
    catch (...) { out.clear(); out.shrink_to_fit(); return nullptr; }
}

ErrorCode applyCaptureSharpening(uint16_t (*image)[4], int width, int height, int channels,
                                 const float cameraToRgb[3][4], const CaptureClipMask* clip,
                                 const CaptureSharpeningParams& params, CaptureSharpeningStats* stats,
                                 const noise_model::LumaNoiseFit* precomputedNoise,
                                 CaptureSharpeningGpuFn gpuFn,
                                 void* gpuContext,
                                 bool forceGpu,
                                 const uint16_t* cleanPackedRgb3) {
    if (stats) *stats = {};
    if (!validateInputs(image, width, height, channels, cameraToRgb, clip, params)) return ErrorCode::InvalidFormat;
    if (params.iterations == 0) return ErrorCode::Success;

    const bool validPrecomputed = precomputedNoise &&
        std::isfinite(precomputedNoise->a) && std::isfinite(precomputedNoise->b) &&
        precomputedNoise->a >= 0.0f && precomputedNoise->b >= 0.0f;
    const noise_model::LumaNoiseFit noise = validPrecomputed
        ? *precomputedNoise
        : estimateCaptureSharpeningNoise(image, width, height, cameraToRgb);
    if (stats) {
        stats->aY = noise.a;
        stats->bY = noise.b;
        stats->noiseTiles = noise.flatTiles;
        stats->constantNoiseFallback = noise.constantFallback;
    }
    if (!noise.available) return ErrorCode::Success;

    if (gpuFn) {
        CaptureSharpeningGpuRequest gpuReq{};
        gpuReq.image = image;
        gpuReq.width = width;
        gpuReq.height = height;
        for (int c = 0; c < 3; ++c) {
            gpuReq.lumaWeights[c] = 0.0f;
            for (int d = 0; d < 3; ++d) gpuReq.lumaWeights[c] += kLuma[d] * cameraToRgb[d][c];
        }
        if (clip && !clip->bits.empty()) {
            gpuReq.clipBits = clip->bits.data();
            gpuReq.clipRowBytes = clip->rowBytes;
        }
        gpuReq.sigma = params.sigma;
        gpuReq.iterations = params.iterations;
        gpuReq.maskLow = params.maskLow;
        gpuReq.maskHigh = params.maskHigh;
        gpuReq.rangeTolerance = params.rangeTolerance;
        gpuReq.clipGuardRadius = params.clipGuardRadius;
        gpuReq.bandRows = params.bandRows;
        gpuReq.cornerBoost = params.cornerBoost;
        gpuReq.noiseA = noise.a;
        gpuReq.noiseB = noise.b;
        gpuReq.detailNoiseResponse = detailNoiseResponse(gaussianKernel(1.f));
        gpuReq.collectStats = (stats != nullptr);
        CaptureSharpeningGpuResult gpuRes{};
        if (gpuFn(gpuReq, &gpuRes, gpuContext)) {
            if (stats) {
                stats->applied = gpuRes.applied;
                stats->bands = gpuRes.bands;
                stats->clippedPixels = gpuRes.clippedPixels;
                stats->meanMask = gpuRes.meanMask;
            }
            return ErrorCode::Success;
        }
        if (forceGpu) {
            return gpuRes.errorCode != ErrorCode::Success ? gpuRes.errorCode : ErrorCode::ProcessingError;
        }
        checkProcessingCancellation();
        if (gpuRes.partialMutation) {
            if (!cleanPackedRgb3) {
                return gpuRes.errorCode != ErrorCode::Success ? gpuRes.errorCode : ErrorCode::ProcessingError;
            }
            parallelRowRanges(height, width, [&](int a, int b) {
                for (int y = a; y < b; ++y) {
                    uint16_t (*dst)[4] = image + size_t(y) * size_t(width);
                    const uint16_t* src = cleanPackedRgb3 + size_t(y) * size_t(width) * 3u;
                    for (int x = 0; x < width; ++x) {
                        dst[x][0] = src[size_t(x) * 3u + 0u];
                        dst[x][1] = src[size_t(x) * 3u + 1u];
                        dst[x][2] = src[size_t(x) * 3u + 2u];
                    }
                }
            });
        }
    }

    Stage stage(image, nullptr, width, height, cameraToRgb, clip, params, noise);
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
        stage.deconvolve(first);
        stage.saveLuma(first, bandEnd);
        if (bands == 0) {
            checkProcessingCancellation();
            suppress = std::make_unique<ProcessingCancellationScope>(ProcessingCancellation{});
        }
        stage.write(image, first, bandStart, bandEnd, maskSums);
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

namespace {
ErrorCode renderMaskPreviewImpl(
    const uint16_t (*image)[4],
    const uint16_t* packedRgb3,
    int width,
    int height,
    int channels,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const CaptureSharpeningParams& params,
    const noise_model::LumaNoiseFit* precomputedNoise,
    int roiX,
    int roiY,
    int roiW,
    int roiH,
    uint8_t* outRgba8) {
    const void* srcPtr = packedRgb3 ? static_cast<const void*>(packedRgb3) : static_cast<const void*>(image);
    if (!outRgba8 || !validateInputs(srcPtr, width, height, channels, cameraToRgb, clip, params)) {
        return ErrorCode::InvalidFormat;
    }
    if (roiX < 0 || roiY < 0 || roiW <= 0 || roiH <= 0 || roiX + roiW > width || roiY + roiH > height) {
        return ErrorCode::InvalidFormat;
    }

    const noise_model::LumaNoiseFit noise = precomputedNoise
        ? *precomputedNoise
        : (packedRgb3
               ? estimateCaptureSharpeningNoisePacked(packedRgb3, width, height, cameraToRgb)
               : estimateCaptureSharpeningNoise(image, width, height, cameraToRgb));
    if (!noise.available) {
        const size_t pixelCount = size_t(roiW) * size_t(roiH);
        for (size_t i = 0; i < pixelCount; ++i) {
            outRgba8[i * 4u + 0u] = 0u;
            outRgba8[i * 4u + 1u] = 0u;
            outRgba8[i * 4u + 2u] = 0u;
            outRgba8[i * 4u + 3u] = 255u;
        }
        return ErrorCode::Success;
    }

    CaptureSharpeningParams maskParams = params;
    maskParams.cornerBoost = 0.0f;
    maskParams.iterations = std::max(1, maskParams.iterations);
    Stage stage(image, packedRgb3, width, height, cameraToRgb, clip, maskParams, noise);
    stage.countClipped();
    const int bandRows = stage.bandRows();
    const int maskHalo = std::max(32, params.clipGuardRadius + 8);
    const int roiEndY = roiY + roiH;
    for (int bandStart = roiY; bandStart < roiEndY; bandStart += bandRows) {
        const int bandEnd = std::min(roiEndY, bandStart + bandRows);
        const int first = std::max(0, bandStart - maskHalo);
        const int last = std::min(height, bandEnd + maskHalo);
        stage.loadLuma(first, last, bandStart);
        const bool hasGuard = stage.buildMask(first, last);
        stage.saveLuma(first, bandEnd);
        stage.writeMaskPreview(first, bandStart, bandEnd, hasGuard, roiX, roiY, roiW, outRgba8);
    }
    return ErrorCode::Success;
}
} // namespace

ErrorCode renderCaptureSharpeningMaskPreview(
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const CaptureSharpeningParams& params,
    const noise_model::LumaNoiseFit* precomputedNoise,
    int roiX,
    int roiY,
    int roiW,
    int roiH,
    uint8_t* outRgba8) {
    return renderMaskPreviewImpl(image, nullptr, width, height, channels, cameraToRgb, clip, params,
                                 precomputedNoise, roiX, roiY, roiW, roiH, outRgba8);
}

ErrorCode renderCaptureSharpeningMaskPreviewPacked(
    const uint16_t* packedRgb3,
    int width,
    int height,
    int channels,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const CaptureSharpeningParams& params,
    const noise_model::LumaNoiseFit* precomputedNoise,
    int roiX,
    int roiY,
    int roiW,
    int roiH,
    uint8_t* outRgba8) {
    return renderMaskPreviewImpl(nullptr, packedRgb3, width, height, channels, cameraToRgb, clip, params,
                                 precomputedNoise, roiX, roiY, roiW, roiH, outRgba8);
}

}
