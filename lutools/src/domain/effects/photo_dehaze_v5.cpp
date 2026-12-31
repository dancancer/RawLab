#include "domain/effects/photo_dehaze_v5.h"

#include "base/parallel_pixels.h"
#include "base/simd_float.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <vector>

namespace sony2fuji {
namespace {

constexpr int kDehazeV5AnalysisLongEdge = 1024;

inline bool finiteRgb(const RGB& p) noexcept {
    return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
}

inline bool inGamutRgb(const RGB& p) noexcept {
    return p.r >= 0.0f && p.r <= 1.0f && p.g >= 0.0f && p.g <= 1.0f && p.b >= 0.0f && p.b <= 1.0f;
}

inline float decodeFast(const simd::SrgbTransferLut& lut, float v) noexcept {
    return (v >= 0.0f && v <= 1.0f) ? lut.decode(v) : decodeSrgbWorkingTrc(v);
}

inline float encodeFast(const simd::SrgbTransferLut& lut, float v) noexcept {
    return (v >= 0.0f && v <= 1.0f) ? lut.encode(v) : encodeSrgbWorkingTrc(v);
}

ImageData downsampleToEncodedProPhoto(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut
) {
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = srcWidth;
        sourceHeight = srcHeight;
    }
    const double scale = std::min(1.0, double(kDehazeV5AnalysisLongEdge) / std::max(sourceWidth, sourceHeight));
    const int width = std::max(1, static_cast<int>(std::lround(sourceWidth * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(sourceHeight * scale)));
    ImageData result(width, height);
    const double sx = double(srcWidth) / width;
    const double sy = double(srcHeight) / height;
    const double invArea = 1.0 / (sx * sy);
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const GamutMat3& toProPhoto = targetToProPhotoMatrix(targetGamut);
    RGB* dstPixels = result.pixels.data();
    parallelPixelRanges(result.pixels.size(), [&](size_t first, size_t last) {
        for (size_t index = first; index < last; ++index) {
            const int y = static_cast<int>(index / width);
            const int x = static_cast<int>(index % width);
            const double left = x * sx, right = (x + 1) * sx;
            const double top = y * sy, bottom = (y + 1) * sy;
            const int iy0 = static_cast<int>(top);
            const int iy1 = std::min(srcHeight, static_cast<int>(std::ceil(bottom)));
            const int ix0 = static_cast<int>(left);
            const int ix1 = std::min(srcWidth, static_cast<int>(std::ceil(right)));
            double r = 0.0, g = 0.0, b = 0.0;
            for (int iy = iy0; iy < iy1; ++iy) {
                const double wy = std::min(bottom, double(iy + 1)) - std::max(top, double(iy));
                const RGB* row = sourcePixels + size_t(iy) * srcWidth;
                for (int ix = ix0; ix < ix1; ++ix) {
                    const double w = (std::min(right, double(ix + 1)) - std::max(left, double(ix))) * wy;
                    const RGB& p = row[ix];
                    r += w * srgbLut.decode(std::clamp(p.r, 0.0f, 1.0f));
                    g += w * srgbLut.decode(std::clamp(p.g, 0.0f, 1.0f));
                    b += w * srgbLut.decode(std::clamp(p.b, 0.0f, 1.0f));
                }
            }
            const RGB lin(static_cast<float>(r * invArea), static_cast<float>(g * invArea), static_cast<float>(b * invArea));
            const RGB pp = applyGamutMat3(lin, toProPhoto);
            dstPixels[index] = RGB(
                encodeFast(srgbLut, std::max(0.0f, pp.r)),
                encodeFast(srgbLut, std::max(0.0f, pp.g)),
                encodeFast(srgbLut, std::max(0.0f, pp.b)));
        }
    });
    return result;
}

uint64_t hashImagePixels(const ImageData& image, TargetGamut targetGamut) noexcept {
    const auto* bytes = reinterpret_cast<const uint8_t*>(image.pixels.data());
    const size_t totalBytes = image.pixels.size() * sizeof(RGB);
    uint64_t h0 = 14695981039346656037ull ^ uint64_t(totalBytes) ^ (uint64_t(targetGamut) << 56);
    uint64_t h1 = 0x9e3779b97f4a7c15ull;
    uint64_t h2 = 0xbf58476d1ce4e5b9ull;
    uint64_t h3 = 0x94d049bb133111ebull;
    constexpr uint64_t kPrime = 1099511628211ull;
    size_t i = 0;
    for (; i + 32 <= totalBytes; i += 32) {
        uint64_t w0, w1, w2, w3;
        std::memcpy(&w0, bytes + i, 8);
        std::memcpy(&w1, bytes + i + 8, 8);
        std::memcpy(&w2, bytes + i + 16, 8);
        std::memcpy(&w3, bytes + i + 24, 8);
        h0 = (h0 ^ w0) * kPrime;
        h1 = (h1 ^ w1) * kPrime;
        h2 = (h2 ^ w2) * kPrime;
        h3 = (h3 ^ w3) * kPrime;
    }
    uint64_t hash = h0 ^ (h1 * 0xbf58476d1ce4e5b9ull) ^ (h2 * 0x94d049bb133111ebull) ^ (h3 * 0x9e3779b97f4a7c15ull);
    for (; i + 8 <= totalBytes; i += 8) {
        uint64_t w;
        std::memcpy(&w, bytes + i, 8);
        hash = (hash ^ w) * kPrime;
    }
    for (; i < totalBytes; ++i) {
        hash = (hash ^ bytes[i]) * kPrime;
    }
    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ull;
    hash ^= hash >> 27;
    hash *= 0x94d049bb133111ebull;
    hash ^= hash >> 31;
    return hash;
}

template <bool IsMax>
void extremumLine1D(const float* src, float* dst, int count, int radius, std::vector<int>& q) noexcept {
    int head = 0, tail = 0, right = -1;
    for (int i = 0; i < count; ++i) {
        const int end = std::min(count - 1, i + radius);
        while (right < end) {
            ++right;
            const float v = src[right];
            while (tail > head && (IsMax ? (src[q[tail - 1]] <= v) : (src[q[tail - 1]] >= v))) --tail;
            q[tail++] = right;
        }
        const int start = i - radius;
        while (q[head] < start) ++head;
        dst[i] = src[q[head]];
    }
}

void transposeTiled(const float* src, float* dst, int srcW, int srcH) {
    static constexpr int kTile = 32;
    const int tileRows = (srcH + kTile - 1) / kTile;
    parallelRowRanges(tileRows, srcW * kTile, [&](int firstTileRow, int lastTileRow) {
        for (int tr = firstTileRow; tr < lastTileRow; ++tr) {
            const int y0 = tr * kTile;
            const int y1 = std::min(srcH, y0 + kTile);
            for (int x0 = 0; x0 < srcW; x0 += kTile) {
                const int x1 = std::min(srcW, x0 + kTile);
                for (int y = y0; y < y1; ++y) {
                    const float* srcRow = src + size_t(y) * srcW;
                    for (int x = x0; x < x1; ++x) {
                        dst[size_t(x) * srcH + y] = srcRow[x];
                    }
                }
            }
        }
    });
}

template <bool IsMax>
std::vector<float> extremumWindow2D(const std::vector<float>& in, int width, int height, int radius) {
    std::vector<float> scratchA(in.size()), scratchB(in.size());
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        std::vector<int> q(static_cast<size_t>(width));
        for (int y = firstRow; y < lastRow; ++y) {
            extremumLine1D<IsMax>(in.data() + size_t(y) * width, scratchA.data() + size_t(y) * width, width, radius, q);
        }
    });
    transposeTiled(scratchA.data(), scratchB.data(), width, height);
    parallelRowRanges(width, height, [&](int firstCol, int lastCol) {
        std::vector<int> q(static_cast<size_t>(height));
        for (int x = firstCol; x < lastCol; ++x) {
            extremumLine1D<IsMax>(scratchB.data() + size_t(x) * height, scratchA.data() + size_t(x) * height, height, radius, q);
        }
    });
    transposeTiled(scratchA.data(), scratchB.data(), height, width);
    return scratchB;
}

std::vector<float> boxMean2D(const std::vector<float>& in, int width, int height, int radius) {
    std::vector<float> horizontal(in.size()), out(in.size());
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const float* srcRow = in.data() + size_t(y) * width;
            float* dstRow = horizontal.data() + size_t(y) * width;
            double sum = 0.0;
            int right = -1, left = 0;
            for (int x = 0; x < width; ++x) {
                const int end = std::min(width - 1, x + radius);
                const int start = std::max(0, x - radius);
                while (right < end) sum += srcRow[++right];
                while (left < start) sum -= srcRow[left++];
                dstRow[x] = static_cast<float>(sum / (end - start + 1));
            }
        }
    });
    static constexpr int kColStrip = 32;
    const int numStrips = (width + kColStrip - 1) / kColStrip;
    parallelRowRanges(numStrips, height * kColStrip, [&](int firstStrip, int lastStrip) {
        for (int s = firstStrip; s < lastStrip; ++s) {
            const int x0 = s * kColStrip;
            const int w = std::min(kColStrip, width - x0);
            double sum[32]{};
            int bottom = -1, top = 0;
            for (int y = 0; y < height; ++y) {
                const int end = std::min(height - 1, y + radius);
                const int start = std::max(0, y - radius);
                while (bottom < end) {
                    const float* addRow = horizontal.data() + size_t(++bottom) * width + x0;
                    for (int k = 0; k < w; ++k) sum[k] += addRow[k];
                }
                while (top < start) {
                    const float* subRow = horizontal.data() + size_t(top++) * width + x0;
                    for (int k = 0; k < w; ++k) sum[k] -= subRow[k];
                }
                const int denom = end - start + 1;
                float* dstRow = out.data() + size_t(y) * width + x0;
                for (int k = 0; k < w; ++k) dstRow[k] = static_cast<float>(sum[k] / denom);
            }
        }
    });
    return out;
}

void guidedFilterV5(
    const std::vector<float>& guide,
    const std::vector<float>& input,
    int width,
    int height,
    int radius,
    float epsilon,
    std::vector<float>& outSlope,
    std::vector<float>& outIntercept
) {
    const size_t n = guide.size();
    const auto mI = boxMean2D(guide, width, height, radius);
    const auto mP = boxMean2D(input, width, height, radius);
    std::vector<float> bufA(n), bufB(n);
    parallelPixelRanges(n, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            bufA[i] = guide[i] * guide[i];
            bufB[i] = guide[i] * input[i];
        }
    });
    const auto mII = boxMean2D(bufA, width, height, radius);
    const auto mIP = boxMean2D(bufB, width, height, radius);
    parallelPixelRanges(n, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const float variance = std::max(0.0f, mII[i] - mI[i] * mI[i]);
            bufA[i] = (mIP[i] - mI[i] * mP[i]) / (variance + epsilon);
            bufB[i] = mP[i] - bufA[i] * mI[i];
        }
    });
    outSlope = boxMean2D(bufA, width, height, radius);
    outIntercept = boxMean2D(bufB, width, height, radius);
}

} // namespace

uint64_t dehazeV5Fingerprint(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut
) {
    const ImageData ppImage = downsampleToEncodedProPhoto(
        sourcePixels, srcWidth, srcHeight, sourceWidth, sourceHeight, targetGamut);
    return hashImagePixels(ppImage, targetGamut);
}

namespace {

void runAnalyzeDehazeV5OnPp(
    const ImageData& ppImage,
    uint64_t key,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    DehazeAnalysis& result,
    bool skipMaxFilterForTesting
) {
    const int width = ppImage.width;
    const int height = ppImage.height;
    const int longEdge = std::max(width, height);
    const int r1 = std::max(1, static_cast<int>(std::lround(longEdge * 0.0075)));
    const int r2 = std::max(1, static_cast<int>(std::lround(longEdge * 0.03)));
    const int r3 = std::max(1, static_cast<int>(std::lround(longEdge * 0.06)));
    const size_t pixelCount = ppImage.pixels.size();

    std::vector<float> dark(pixelCount);
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const RGB& p = ppImage.pixels[i];
            dark[i] = std::min({p.r, p.g, p.b});
        }
    });
    dark = extremumWindow2D<false>(dark, width, height, r1);

    const size_t topCount = std::max(size_t(1), pixelCount / 200u);
    std::vector<float> darkCopy = dark;
    std::nth_element(darkCopy.begin(), darkCopy.begin() + static_cast<ptrdiff_t>(topCount - 1u),
                     darkCopy.end(), std::greater<float>());
    const float threshVal = darkCopy[topCount - 1u];
    darkCopy.clear();
    darkCopy.shrink_to_fit();
    double sumAboveR = 0.0, sumAboveG = 0.0, sumAboveB = 0.0;
    double sumEqR = 0.0, sumEqG = 0.0, sumEqB = 0.0;
    size_t cntAbove = 0u, cntEq = 0u;
    for (size_t i = 0; i < pixelCount; ++i) {
        const float v = dark[i];
        if (v > threshVal) {
            const RGB& p = ppImage.pixels[i];
            sumAboveR += p.r; sumAboveG += p.g; sumAboveB += p.b; ++cntAbove;
        } else if (v == threshVal) {
            const RGB& p = ppImage.pixels[i];
            sumEqR += p.r; sumEqG += p.g; sumEqB += p.b; ++cntEq;
        }
    }
    const double needEq = std::max(0.0, double(topCount) - double(cntAbove));
    const double eqScale = cntEq > 0u ? std::min(1.0, needEq / double(cntEq)) : 0.0;
    const double sumR = sumAboveR + sumEqR * eqScale;
    const double sumG = sumAboveG + sumEqG * eqScale;
    const double sumB = sumAboveB + sumEqB * eqScale;

    const RGB air(
        std::max(0.05f, static_cast<float>(sumR / topCount)),
        std::max(0.05f, static_cast<float>(sumG / topCount)),
        std::max(0.05f, static_cast<float>(sumB / topCount)));
    result.airlight = air;

    const float invAirR = 1.0f / air.r;
    const float invAirG = 1.0f / air.g;
    const float invAirB = 1.0f / air.b;
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const RGB& p = ppImage.pixels[i];
            dark[i] = std::min({p.r * invAirR, p.g * invAirG, p.b * invAirB});
        }
    });
    std::vector<float> q = extremumWindow2D<false>(dark, width, height, r2);
    dark.clear();
    dark.shrink_to_fit();
    if (!skipMaxFilterForTesting) {
        q = extremumWindow2D<true>(q, width, height, r2);
    }

    std::vector<float> guide(pixelCount);
    parallelPixelRanges(pixelCount, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            guide[i] = dehazeV5GuideLuma(ppImage.pixels[i]);
        }
    });

    result.width = width;
    result.height = height;
    result.processingVersion = ProcessingVersion::BasicV5;
    result.targetGamut = targetGamut;
    result.sourceWidth = sourceWidth;
    result.sourceHeight = sourceHeight;
    result.workingWidth = srcWidth;
    result.workingHeight = srcHeight;
    result.fingerprint = key;
    result.variance.clear();
    result.variance.shrink_to_fit();
    guidedFilterV5(guide, q, width, height, r3, 1e-3f, result.slope, result.intercept);
    ++result.builds;
}

} // namespace

const DehazeAnalysis& resolveDehazeV5Analysis(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    DehazeAnalysis* cache,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    DehazeAnalysis& scratch
) {
    auto& state = cache ? *cache : scratch;
    if (!sourcePixels || srcWidth <= 0 || srcHeight <= 0) {
        scratch = {};
        return scratch;
    }
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = srcWidth;
        sourceHeight = srcHeight;
    }
    const ImageData ppImage = downsampleToEncodedProPhoto(
        sourcePixels, srcWidth, srcHeight, sourceWidth, sourceHeight, targetGamut);
    const uint64_t key = hashImagePixels(ppImage, targetGamut);
    if (state.slope.empty() || state.processingVersion != ProcessingVersion::BasicV5 ||
        state.targetGamut != targetGamut || state.fingerprint != key ||
        state.sourceWidth != sourceWidth || state.sourceHeight != sourceHeight ||
        state.workingWidth != srcWidth || state.workingHeight != srcHeight) {
        runAnalyzeDehazeV5OnPp(ppImage, key, srcWidth, srcHeight, sourceWidth, sourceHeight, targetGamut, state, false);
    }
    return state;
}

void analyzeDehazeV5(
    const RGB* sourcePixels,
    int srcWidth,
    int srcHeight,
    int sourceWidth,
    int sourceHeight,
    TargetGamut targetGamut,
    DehazeAnalysis& result,
    bool skipMaxFilterForTesting
) {
    if (!sourcePixels || srcWidth <= 0 || srcHeight <= 0) return;
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = srcWidth;
        sourceHeight = srcHeight;
    }
    const ImageData ppImage = downsampleToEncodedProPhoto(
        sourcePixels, srcWidth, srcHeight, sourceWidth, sourceHeight, targetGamut);
    const uint64_t key = hashImagePixels(ppImage, targetGamut);
    runAnalyzeDehazeV5OnPp(ppImage, key, srcWidth, srcHeight, sourceWidth, sourceHeight, targetGamut, result, skipMaxFilterForTesting);
}

struct DehazeV5PowLut {
    static constexpr int kSize = 2048;
    float p = -1.0f;
    float table[kSize + 1]{};
    void prepare(float exponent) noexcept {
        if (p == exponent) return;
        p = exponent;
        constexpr double invN = 1.0 / double(kSize);
        for (int i = 0; i <= kSize; ++i) {
            table[i] = static_cast<float>(std::pow(std::max(double(i) * invN, 1e-6), double(exponent)));
        }
    }
    inline float eval(float h) const noexcept {
        if (h < 0.03f) return std::pow(std::max(h, 1e-6f), p);
        const float pos = h * float(kSize);
        const int idx = std::min(static_cast<int>(pos), kSize - 1);
        const float frac = pos - float(idx);
        return table[idx] + (table[idx + 1] - table[idx]) * frac;
    }
};

inline const DehazeV5PowLut& threadLocalDehazePowLut(float exponent) noexcept {
    thread_local DehazeV5PowLut lut;
    lut.prepare(exponent);
    return lut;
}

RGB applyDehazeV5PixelFast(
    const RGB& encodedPixel,
    float slopeSample,
    float intSample,
    const RGB& airlight,
    const DehazeV5Params& params,
    const simd::SrgbTransferLut& srgbLut,
    const GamutMat3& toProPhoto,
    const GamutMat3& fromProPhoto,
    const DehazeV5PowLut& powLut
) noexcept {
    if (!finiteRgb(encodedPixel)) return encodedPixel;
    const bool bounded = inGamutRgb(encodedPixel);
    const RGB lin = bounded
        ? RGB(srgbLut.decode(encodedPixel.r), srgbLut.decode(encodedPixel.g), srgbLut.decode(encodedPixel.b))
        : RGB(decodeFast(srgbLut, encodedPixel.r), decodeFast(srgbLut, encodedPixel.g), decodeFast(srgbLut, encodedPixel.b));
    const RGB ppLin = applyGamutMat3(lin, toProPhoto);
    const RGB pp(
        encodeFast(srgbLut, std::max(0.0f, ppLin.r)),
        encodeFast(srgbLut, std::max(0.0f, ppLin.g)),
        encodeFast(srgbLut, std::max(0.0f, ppLin.b)));
    const float h = std::clamp(slopeSample * dehazeV5GuideLuma(pp) + intSample, 0.0f, 1.0f);
    const float t = std::max(1.0f - params.w * powLut.eval(h), 0.06f);
    const float k = params.negative ? t : (1.0f / t);
    const RGB ppOut(
        std::max(0.0f, airlight.r + (pp.r - airlight.r) * k),
        std::max(0.0f, airlight.g + (pp.g - airlight.g) * k),
        std::max(0.0f, airlight.b + (pp.b - airlight.b) * k));
    const RGB ppOutLin(
        decodeFast(srgbLut, ppOut.r),
        decodeFast(srgbLut, ppOut.g),
        decodeFast(srgbLut, ppOut.b));
    const RGB linOut = applyGamutMat3(ppOutLin, fromProPhoto);
    if (bounded) {
        return RGB(
            srgbLut.encode(std::clamp(linOut.r, 0.0f, 1.0f)),
            srgbLut.encode(std::clamp(linOut.g, 0.0f, 1.0f)),
            srgbLut.encode(std::clamp(linOut.b, 0.0f, 1.0f)));
    }
    return RGB(
        encodeFast(srgbLut, linOut.r),
        encodeFast(srgbLut, linOut.g),
        encodeFast(srgbLut, linOut.b));
}

RGB applyDehazeV5Pixel(
    const RGB& encodedPixel,
    float slopeSample,
    float intSample,
    const RGB& airlight,
    const DehazeV5Params& params,
    TargetGamut targetGamut
) noexcept {
    if (!params.active) return encodedPixel;
    return applyDehazeV5PixelFast(encodedPixel, slopeSample, intSample, airlight, params,
        simd::SrgbTransferLut::instance(), targetToProPhotoMatrix(targetGamut),
        proPhotoToTargetMatrix(targetGamut), threadLocalDehazePowLut(params.p));
}

void applyDehazeV5RowWithAnalysis(
    RGB* row,
    int count,
    int xOffset,
    int y,
    int imgWidth,
    int imgHeight,
    float amount,
    const DehazeAnalysis& state,
    const SubRectMap& roiMap
) noexcept {
    const DehazeV5Params dp = dehazeV5Params(amount);
    if (!dp.active || count <= 0 || imgWidth <= 0 || imgHeight <= 0 ||
        state.slope.empty() || state.width <= 0 || state.height <= 0) {
        return;
    }
    const bool hasRoi = roiMap.active();
    const int sw = state.width;
    const int sh = state.height;
    const RGB air = state.airlight;
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const GamutMat3& toProPhoto = targetToProPhotoMatrix(state.targetGamut);
    const GamutMat3& fromProPhoto = proPhotoToTargetMatrix(state.targetGamut);
    const auto& powLut = threadLocalDehazePowLut(dp.p);

    float ay = hasRoi
        ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / imgHeight) * sh / roiMap.fullHeight - 0.5f
        : (y + 0.5f) * sh / imgHeight - 0.5f;
    ay = std::clamp(ay, 0.0f, float(sh - 1));
    const int y0 = static_cast<int>(ay);
    const int y1 = std::min(y0 + 1, sh - 1);
    const float dy = ay - y0;
    const float oneMinusDy = 1.0f - dy;
    const float* slopeRow0 = state.slope.data() + size_t(y0) * sw;
    const float* slopeRow1 = state.slope.data() + size_t(y1) * sw;
    const float* intRow0 = state.intercept.data() + size_t(y0) * sw;
    const float* intRow1 = state.intercept.data() + size_t(y1) * sw;

    for (int i = 0; i < count; ++i) {
        const int x = xOffset + i;
        float ax = hasRoi
            ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / imgWidth) * sw / roiMap.fullWidth - 0.5f
            : (x + 0.5f) * sw / imgWidth - 0.5f;
        ax = std::clamp(ax, 0.0f, float(sw - 1));
        const int x0 = static_cast<int>(ax);
        const int x1 = std::min(x0 + 1, sw - 1);
        const float dx = ax - x0;
        const float oneMinusDx = 1.0f - dx;
        const float slopeSample = oneMinusDy * (oneMinusDx * slopeRow0[x0] + dx * slopeRow0[x1]) +
            dy * (oneMinusDx * slopeRow1[x0] + dx * slopeRow1[x1]);
        const float intSample = oneMinusDy * (oneMinusDx * intRow0[x0] + dx * intRow0[x1]) +
            dy * (oneMinusDx * intRow1[x0] + dx * intRow1[x1]);
        row[i] = applyDehazeV5PixelFast(row[i], slopeSample, intSample, air, dp, srgbLut, toProPhoto, fromProPhoto, powLut);
    }
}

} // namespace sony2fuji
