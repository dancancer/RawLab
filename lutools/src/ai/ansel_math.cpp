#include "ansel_math.h"
#include "core/parallel_pixels.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji::ai {
namespace {

constexpr std::array<float, 5> gaussianKernel5x5Sigma12() noexcept {
    // exp(-d^2 / (2 * 1.2^2)) normalized to sum = 1.0
    // d = -2, -1, 0, 1, 2
    return {0.061359615f, 0.24477023f, 0.38774031f, 0.24477023f, 0.061359615f};
}

void blur3x3Replicate(const float* src, int w, int h, float* dst) noexcept {
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1);
        const int y1 = y;
        const int y2 = std::min(h - 1, y + 1);
        const float* r0 = src + size_t(y0) * w;
        const float* r1 = src + size_t(y1) * w;
        const float* r2 = src + size_t(y2) * w;
        float* out = dst + size_t(y) * w;
        for (int x = 0; x < w; ++x) {
            const int x0 = std::max(0, x - 1);
            const int x1 = x;
            const int x2 = std::min(w - 1, x + 1);
            out[x] = (r0[x0] + r0[x1] + r0[x2] +
                      r1[x0] + r1[x1] + r1[x2] +
                      r2[x0] + r2[x1] + r2[x2]) * (1.0f / 9.0f);
        }
    }
}

float sampleBilinearAlignCornersFalse(const float* src, int w, int h, float sy, float sx) noexcept {
    const float y = std::clamp(sy, 0.0f, float(h - 1));
    const float x = std::clamp(sx, 0.0f, float(w - 1));
    const int y0 = int(std::floor(y));
    const int x0 = int(std::floor(x));
    const int y1 = std::min(y0 + 1, h - 1);
    const int x1 = std::min(x0 + 1, w - 1);
    const float fy = y - float(y0);
    const float fx = x - float(x0);
    const float v00 = src[size_t(y0) * w + x0];
    const float v01 = src[size_t(y0) * w + x1];
    const float v10 = src[size_t(y1) * w + x0];
    const float v11 = src[size_t(y1) * w + x1];
    return ((1.0f - fx) * v00 + fx * v01) * (1.0f - fy) +
           ((1.0f - fx) * v10 + fx * v11) * fy;
}

void upsample2xBilinear(const float* src, int w, int h, float* dst) noexcept {
    const int ow = w * 2;
    const int oh = h * 2;
    for (int y = 0; y < oh; ++y) {
        const float sy = (float(y) + 0.5f) * 0.5f - 0.5f;
        float* row = dst + size_t(y) * ow;
        for (int x = 0; x < ow; ++x) {
            const float sx = (float(x) + 0.5f) * 0.5f - 0.5f;
            row[x] = sampleBilinearAlignCornersFalse(src, w, h, sy, sx);
        }
    }
}

void downsample2xWeighted(const float* srcVal, const float* srcCnt, int w, int h,
                          float* dstVal, float* dstCnt) noexcept {
    const int ow = w / 2;
    const int oh = h / 2;
    for (int y = 0; y < oh; ++y) {
        for (int x = 0; x < ow; ++x) {
            float sumV = 0.0f;
            float sumC = 0.0f;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const size_t idx = size_t(y * 2 + dy) * w + size_t(x * 2 + dx);
                    sumV += srcVal[idx] * srcCnt[idx];
                    sumC += srcCnt[idx];
                }
            }
            const size_t outIdx = size_t(y) * ow + size_t(x);
            dstCnt[outIdx] = sumC;
            dstVal[outIdx] = sumC > 0.0f ? (sumV / sumC) : 0.0f;
        }
    }
}

} // namespace

int reflectPhaseIndex(int u, int dim, int period) noexcept {
    if (dim <= 0) return 0;
    if (u >= 0 && u < dim) return u;
    if (period <= 1) {
        if (dim == 1) return 0;
        while (u < 0 || u >= dim) {
            if (u < 0) u = -u;
            if (u >= dim) u = 2 * dim - 2 - u;
        }
        return u;
    }
    const int phase = ((u % period) + period) % period;
    if (phase >= dim) return dim - 1;
    int block = (u - phase) / period;
    const int maxBlock = (dim - 1 - phase) / period;
    if (maxBlock <= 0) return phase;
    while (block < 0 || block > maxBlock) {
        if (block < 0) block = -block;
        if (block > maxBlock) block = 2 * maxBlock - block;
    }
    return block * period + phase;
}

void gaussianSmooth5x5(const float* padded, int size, float* output) noexcept {
    constexpr auto k = gaussianKernel5x5Sigma12();
    const int paddedStride = size + 4;
    std::vector<float> temp(size_t(paddedStride) * size_t(size));
    for (int y = 0; y < paddedStride; ++y) {
        const float* src = padded + size_t(y) * paddedStride;
        float* dst = temp.data() + size_t(y) * size;
        for (int x = 0; x < size; ++x) {
            dst[x] = k[0] * src[x] + k[1] * src[x + 1] + k[2] * src[x + 2] +
                     k[3] * src[x + 3] + k[4] * src[x + 4];
        }
    }
    for (int y = 0; y < size; ++y) {
        const float* r0 = temp.data() + size_t(y) * size;
        const float* r1 = temp.data() + size_t(y + 1) * size;
        const float* r2 = temp.data() + size_t(y + 2) * size;
        const float* r3 = temp.data() + size_t(y + 3) * size;
        const float* r4 = temp.data() + size_t(y + 4) * size;
        float* dst = output + size_t(y) * size;
        for (int x = 0; x < size; ++x) {
            dst[x] = k[0] * r0[x] + k[1] * r1[x] + k[2] * r2[x] +
                     k[3] * r3[x] + k[4] * r4[x];
        }
    }
}

void binMosaicAndSigma(const float* mosaic, const float* sigma, const RAWBayerSource& source,
                       int tile, int bin, float* coarseInput) noexcept {
    const int coarseSize = tile / bin;
    const size_t plane = size_t(coarseSize) * size_t(coarseSize);
    for (int by = 0; by < coarseSize; ++by) {
        const int y0 = by * bin;
        for (int bx = 0; bx < coarseSize; ++bx) {
            const int x0 = bx * bin;
            float sumM[3] = {0.0f, 0.0f, 0.0f};
            float sumS2[3] = {0.0f, 0.0f, 0.0f};
            float cnt[3] = {0.0f, 0.0f, 0.0f};
            for (int dy = 0; dy < bin; ++dy) {
                const int ty = y0 + dy;
                const size_t rowBase = size_t(ty) * tile + size_t(x0);
                for (int dx = 0; dx < bin; ++dx) {
                    const int tx = x0 + dx;
                    const int c = cfaColorAt(source, ty, tx);
                    const float mv = mosaic[rowBase + dx];
                    const float sv = sigma[rowBase + dx];
                    sumM[c] += mv;
                    sumS2[c] += sv * sv;
                    cnt[c] += 1.0f;
                }
            }
            const size_t idx = size_t(by) * coarseSize + size_t(bx);
            for (int c = 0; c < 3; ++c) {
                const float n = std::max(cnt[c], 1.0f);
                coarseInput[size_t(c) * plane + idx] = sumM[c] / n;
                coarseInput[size_t(3 + c) * plane + idx] = std::sqrt(sumS2[c]) / n;
            }
        }
    }
}

void computeOverlapGridAndWeights1D(int dim, int tile, int halo,
                                    std::vector<int>& starts,
                                    std::vector<float>& window1d,
                                    std::vector<float>& weightSum) {
    const int core = tile - 2 * halo;
    starts.clear();
    for (int pos = 0; pos < dim; pos += core) {
        starts.push_back(pos);
    }
    if (starts.empty()) starts.push_back(0);

    window1d.assign(size_t(tile), 1.0f);
    if (halo > 1) {
        for (int i = 0; i < halo; ++i) {
            const float w = 0.05f + 0.95f * float(i) / float(halo - 1);
            window1d[size_t(i)] = w;
            window1d[size_t(tile - 1 - i)] = w;
        }
    } else if (halo == 1) {
        window1d[0] = 0.05f;
        window1d[size_t(tile - 1)] = 0.05f;
    }

    weightSum.assign(size_t(dim), 0.0f);
    for (int pos : starts) {
        const int origin = pos - halo;
        for (int i = 0; i < tile; ++i) {
            const int g = origin + i;
            if (g >= 0 && g < dim) {
                weightSum[size_t(g)] += window1d[size_t(i)];
            }
        }
    }
    for (float& w : weightSum) {
        if (w < 1e-6f) w = 1.0f;
    }
}

void fuseLowBandsInPlace(std::vector<float>& pred, const RAWBayerSource& source,
                         const NoiseParameters& noise, float sigmaScale) {
    const int W = source.width;
    const int H = source.height;
    if (W <= 0 || H <= 0 || pred.size() != size_t(W) * size_t(H) ||
        source.pixels.size() != size_t(W) * size_t(H)) {
        return;
    }
    const int period = source.isXTrans() ? 6 : 2;
    const int H64 = ((H + 63) / 64) * 64;
    const int W64 = ((W + 63) / 64) * 64;
    const int h16 = H64 / 16, w16 = W64 / 16;
    const int h32 = H64 / 32, w32 = W64 / 32;
    const int h64 = H64 / 64, w64 = W64 / 64;
    const size_t p16 = size_t(h16) * size_t(w16);
    const size_t p32 = size_t(h32) * size_t(w32);
    const size_t p64 = size_t(h64) * size_t(w64);

    std::vector<float> M16(3 * p16, 0.0f), D16(3 * p16, 0.0f), C16(3 * p16, 0.0f);
    std::array<double, 3> sumVar{0.0, 0.0, 0.0};
    std::array<double, 3> totalCnt{0.0, 0.0, 0.0};
    const double s2Scale = double(sigmaScale) * double(sigmaScale);

    for (int by = 0; by < h16; ++by) {
        for (int bx = 0; bx < w16; ++bx) {
            float sm[3] = {0, 0, 0}, sd[3] = {0, 0, 0}, sc[3] = {0, 0, 0};
            for (int dy = 0; dy < 16; ++dy) {
                const int y = by * 16 + dy;
                const int sy = reflectPhaseIndex(y, H, period);
                const size_t row = size_t(sy) * size_t(W);
                for (int dx = 0; dx < 16; ++dx) {
                    const int x = bx * 16 + dx;
                    const int sx = reflectPhaseIndex(x, W, period);
                    const int rawCh = cfaRawChannelAt(source, sy, sx);
                    const int c = source.isXTrans() ? rawCh : (rawCh == 3 ? 1 : rawCh);
                    const float black = source.black[rawCh];
                    const float invRange = 1.0f / (source.white - black);
                    const float noisy = (float(source.pixels[row + size_t(sx)]) - black) * invRange;
                    const float denoised = pred[row + size_t(sx)];
                    sm[c] += noisy;
                    sd[c] += denoised;
                    sc[c] += 1.0f;
                    const double var = std::max(double(noise.k) * std::max(double(noisy), 0.0) + double(noise.b), 1e-10) * s2Scale;
                    sumVar[c] += var;
                    totalCnt[c] += 1.0;
                }
            }
            const size_t idx = size_t(by) * size_t(w16) + size_t(bx);
            for (int c = 0; c < 3; ++c) {
                const float n = std::max(sc[c], 1.0f);
                M16[size_t(c) * p16 + idx] = sm[c] / n;
                D16[size_t(c) * p16 + idx] = sd[c] / n;
                C16[size_t(c) * p16 + idx] = sc[c];
            }
        }
    }

    std::vector<float> M32(3 * p32), D32(3 * p32), C32(3 * p32);
    std::vector<float> M64(3 * p64), D64(3 * p64), C64(3 * p64);
    for (int c = 0; c < 3; ++c) {
        downsample2xWeighted(M16.data() + size_t(c) * p16, C16.data() + size_t(c) * p16, w16, h16,
                             M32.data() + size_t(c) * p32, C32.data() + size_t(c) * p32);
        downsample2xWeighted(D16.data() + size_t(c) * p16, C16.data() + size_t(c) * p16, w16, h16,
                             D32.data() + size_t(c) * p32, C32.data() + size_t(c) * p32);
        downsample2xWeighted(M32.data() + size_t(c) * p32, C32.data() + size_t(c) * p32, w32, h32,
                             M64.data() + size_t(c) * p64, C64.data() + size_t(c) * p64);
        downsample2xWeighted(D32.data() + size_t(c) * p32, C32.data() + size_t(c) * p32, w32, h32,
                             D64.data() + size_t(c) * p64, C64.data() + size_t(c) * p64);
    }

    const double totalPixels = double(H64) * double(W64);
    std::array<float, 3> s2{}, dens{};
    for (int c = 0; c < 3; ++c) {
        s2[c] = float(sumVar[c] / std::max(totalCnt[c], 1.0));
        dens[c] = float(std::max(totalCnt[c], 1.0) / totalPixels);
    }

    constexpr float T = 2.5f;
    std::vector<float> delta16(3 * p16);
    std::vector<float> blurBuf(p16), sqBuf(p16), upD(p16), upM(p16), upFused(p16), fused64(p64), fused32(p32);

    for (int c = 0; c < 3; ++c) {
        const float* m64 = M64.data() + size_t(c) * p64;
        const float* d64 = D64.data() + size_t(c) * p64;
        const float* m32 = M32.data() + size_t(c) * p32;
        const float* d32 = D32.data() + size_t(c) * p32;
        const float* m16 = M16.data() + size_t(c) * p16;
        const float* d16 = D16.data() + size_t(c) * p16;

        // Scale S = 64: structure-gated floor
        const float vn64 = s2[c] / (dens[c] * 64.0f * 64.0f);
        blur3x3Replicate(m64, w64, h64, blurBuf.data());
        for (size_t i = 0; i < p64; ++i) {
            const float mloc = m64[i] - blurBuf[i];
            sqBuf[i] = mloc * mloc;
        }
        blur3x3Replicate(sqBuf.data(), w64, h64, blurBuf.data());
        for (size_t i = 0; i < p64; ++i) {
            const float st = std::max(0.0f, blurBuf[i] - T * vn64);
            const float w = st / (st + vn64 + 1e-20f);
            fused64[i] = w * d64[i] + (1.0f - w) * m64[i];
        }

        // Scale s = 32: Wiener band fusion
        upsample2xBilinear(d64, w64, h64, upD.data());
        upsample2xBilinear(m64, w64, h64, upM.data());
        upsample2xBilinear(fused64.data(), w64, h64, upFused.data());
        const float vn32 = s2[c] * (1.0f / (dens[c] * 32.0f * 32.0f) - 1.0f / (dens[c] * 64.0f * 64.0f));
        for (size_t i = 0; i < p32; ++i) {
            const float bd = d32[i] - upD[i];
            const float bm = m32[i] - upM[i];
            const float diff = bd - bm;
            sqBuf[i] = diff * diff;
        }
        blur3x3Replicate(sqBuf.data(), w32, h32, blurBuf.data());
        for (size_t i = 0; i < p32; ++i) {
            const float bd = d32[i] - upD[i];
            const float bm = m32[i] - upM[i];
            const float vm = std::max(0.0f, blurBuf[i] - T * vn32);
            const float w = vn32 / (vn32 + vm + 1e-20f);
            fused32[i] = upFused[i] + w * bd + (1.0f - w) * bm;
        }

        // Scale s = 16: Wiener band fusion -> delta16 = fused16 - D16
        upsample2xBilinear(d32, w32, h32, upD.data());
        upsample2xBilinear(m32, w32, h32, upM.data());
        upsample2xBilinear(fused32.data(), w32, h32, upFused.data());
        const float vn16 = s2[c] * (1.0f / (dens[c] * 16.0f * 16.0f) - 1.0f / (dens[c] * 32.0f * 32.0f));
        for (size_t i = 0; i < p16; ++i) {
            const float bd = d16[i] - upD[i];
            const float bm = m16[i] - upM[i];
            const float diff = bd - bm;
            sqBuf[i] = diff * diff;
        }
        blur3x3Replicate(sqBuf.data(), w16, h16, blurBuf.data());
        float* dstDelta = delta16.data() + size_t(c) * p16;
        for (size_t i = 0; i < p16; ++i) {
            const float bd = d16[i] - upD[i];
            const float bm = m16[i] - upM[i];
            const float vm = std::max(0.0f, blurBuf[i] - T * vn16);
            const float w = vn16 / (vn16 + vm + 1e-20f);
            const float fused16 = upFused[i] + w * bd + (1.0f - w) * bm;
            dstDelta[i] = fused16 - d16[i];
        }
    }

    // Apply 16x bilinear align_corners=False correction in-place onto pred
    parallelRowRanges(H, W, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const float sy = (float(y) + 0.5f) * (1.0f / 16.0f) - 0.5f;
            float* outRow = pred.data() + size_t(y) * size_t(W);
            for (int x = 0; x < W; ++x) {
                const float sx = (float(x) + 0.5f) * (1.0f / 16.0f) - 0.5f;
                const int c = cfaColorAt(source, y, x);
                const float corr = sampleBilinearAlignCornersFalse(
                    delta16.data() + size_t(c) * p16, w16, h16, sy, sx);
                outRow[x] += corr;
            }
        }
    });
}

} // namespace sony2fuji::ai
