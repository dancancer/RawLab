#include "backends/ai/dualdn_bridge.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji::ai {
namespace {
Matrix rowNormalized(Matrix matrix) {
    for (auto& row : matrix) {
        const float sum = row[0] + row[1] + row[2];
        if (!std::isfinite(sum) || std::abs(sum) < 1e-8f ||
            !std::all_of(row.begin(), row.end(), [](float x) { return std::isfinite(x); }))
            throw std::invalid_argument("invalid DualDn camera matrix");
        for (auto& value : row) value /= sum;
    }
    return matrix;
}

Matrix xyzToRgb() {
    return rowNormalized({{{3.2404542f,-1.5371385f,-.4985314f},
                           {-.969266f,1.8760108f,.041556f}, {.0556434f,-.2040259f,1.0572252f}}});
}

bool stableMatrix(const Matrix& input) {
    double m[3][3], norm = 0;
    for (int i = 0; i < 3; ++i) {
        double row = 0;
        for (int j = 0; j < 3; ++j) {
            if (!std::isfinite(input[i][j])) return false;
            m[i][j] = input[i][j]; row += std::abs(m[i][j]);
        }
        norm = std::max(norm,row);
    }
    const double det = m[0][0]*(m[1][1]*m[2][2]-m[1][2]*m[2][1]) -
        m[0][1]*(m[1][0]*m[2][2]-m[1][2]*m[2][0]) + m[0][2]*(m[1][0]*m[2][1]-m[1][1]*m[2][0]);
    return std::abs(det) > 1e-6*norm*norm*norm;
}

// Allocation-free O(1)-per-pixel van Herk-Gil-Werman horizontal max filter.
void maximumHorizontalRow(const float* input, float* output, int count, int radius,
                          float* prefix, float* suffix) noexcept {
    const int block = 2 * radius + 1;
    for (int base = 0; base < count; base += block) {
        const int end = std::min(count, base + block);
        float runMax = input[base];
        prefix[base] = runMax;
        for (int x = base + 1; x < end; ++x) {
            runMax = std::max(runMax, input[x]);
            prefix[x] = runMax;
        }
        runMax = input[end - 1];
        suffix[end - 1] = runMax;
        for (int x = end - 2; x >= base; --x) {
            runMax = std::max(runMax, input[x]);
            suffix[x] = runMax;
        }
    }
    for (int x = 0; x < count; ++x) {
        const int L = std::max(0, x - radius);
        const int R = std::min(count - 1, x + radius);
        const int bL = L / block;
        const int bR = R / block;
        output[x] = (bL == bR) ? ((L == bL * block) ? prefix[R] : suffix[L])
                               : std::max(suffix[L], prefix[R]);
    }
}

void dilateMaxRadius8(const float* input, float* horizontal, float* output,
                      int width, int height, int rowStart, int rowEnd,
                      BridgeScratch& scratch) {
    constexpr int kRadius = 8;
    constexpr int kBlock = 2 * kRadius + 1;
    const size_t pixels = size_t(width) * height;
    if (scratch.vPrefix.size() < pixels) scratch.vPrefix.resize(pixels);
    if (scratch.vSuffix.size() < pixels) scratch.vSuffix.resize(pixels);
    const bool useParallel = pixels >= 65536 && !CpuExecutor::inWorker();

    auto runHoriz = [&](int firstRow, int lastRow, float* hPre, float* hSuf) {
        for (int y = firstRow; y < lastRow; ++y) {
            maximumHorizontalRow(input + size_t(y) * width, horizontal + size_t(y) * width,
                                 width, kRadius, hPre, hSuf);
        }
    };
    if (useParallel) {
        parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
            std::vector<float> hPre(width), hSuf(width);
            runHoriz(firstRow, lastRow, hPre.data(), hSuf.data());
        });
    } else {
        if (scratch.hPrefix.size() < size_t(width)) scratch.hPrefix.resize(width);
        if (scratch.hSuffix.size() < size_t(width)) scratch.hSuffix.resize(width);
        runHoriz(0, height, scratch.hPrefix.data(), scratch.hSuffix.data());
    }

    const int blockCount = (height + kBlock - 1) / kBlock;
    auto runVertBlocks = [&](size_t firstBlock, size_t lastBlock) {
        for (size_t b = firstBlock; b < lastBlock; ++b) {
            const int base = int(b) * kBlock;
            const int end = std::min(height, base + kBlock);
            std::copy_n(horizontal + size_t(base) * width, width, scratch.vPrefix.data() + size_t(base) * width);
            for (int y = base + 1; y < end; ++y) {
                const float* prev = scratch.vPrefix.data() + size_t(y - 1) * width;
                const float* src = horizontal + size_t(y) * width;
                float* dst = scratch.vPrefix.data() + size_t(y) * width;
                for (int x = 0; x < width; ++x) dst[x] = std::max(prev[x], src[x]);
            }
            std::copy_n(horizontal + size_t(end - 1) * width, width, scratch.vSuffix.data() + size_t(end - 1) * width);
            for (int y = end - 2; y >= base; --y) {
                const float* next = scratch.vSuffix.data() + size_t(y + 1) * width;
                const float* src = horizontal + size_t(y) * width;
                float* dst = scratch.vSuffix.data() + size_t(y) * width;
                for (int x = 0; x < width; ++x) dst[x] = std::max(next[x], src[x]);
            }
        }
    };
    if (useParallel && blockCount >= 4) {
        CpuExecutor::parallelForRanges(static_cast<size_t>(blockCount), 1,
            [&](size_t firstBlock, size_t lastBlock) { runVertBlocks(firstBlock, lastBlock); });
    } else {
        runVertBlocks(0, static_cast<size_t>(blockCount));
    }

    auto combineRows = [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const int L = std::max(0, y - kRadius);
            const int R = std::min(height - 1, y + kRadius);
            const int bL = L / kBlock;
            const int bR = R / kBlock;
            float* dst = output + size_t(y) * width;
            if (bL == bR) {
                const float* src = (L == bL * kBlock)
                    ? (scratch.vPrefix.data() + size_t(R) * width)
                    : (scratch.vSuffix.data() + size_t(L) * width);
                std::copy_n(src, width, dst);
            } else {
                const float* sL = scratch.vSuffix.data() + size_t(L) * width;
                const float* pR = scratch.vPrefix.data() + size_t(R) * width;
                for (int x = 0; x < width; ++x) dst[x] = std::max(sL[x], pR[x]);
            }
        }
    };
    if (useParallel && (rowEnd - rowStart) >= 64) {
        parallelRowRanges(rowEnd - rowStart, width, [&](int firstRel, int lastRel) {
            combineRows(rowStart + firstRel, rowStart + lastRel);
        });
    } else {
        combineRows(rowStart, rowEnd);
    }
}

inline bool allFiniteFloats(const float* data, size_t count) noexcept {
    uint32_t bad = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, data + i, sizeof(bits));
        bad |= ((bits & 0x7f800000u) == 0x7f800000u) ? 1u : 0u;
    }
    return bad == 0;
}
}

Matrix officialCameraToXYZ(const RAWBayerSource& source) {
    bool nonzero = true;
    for (const auto& row : source.cameraCalibration) for (float value : row)
        nonzero = nonzero && value != 0 && std::isfinite(value);
    // 与固定版本 utils/metadata.py 的两个分支一致；不替换为原生 rgb_cam。
    if (nonzero) return ColorConverter::invertMatrix(rowNormalized(source.cameraCalibration));
    return rowNormalized(ColorConverter::multiplyMatrices(ColorConverter::invertMatrix(xyzToRgb()), source.cameraToSrgb));
}

float inverseRec709(float value) {
    return value < .081f ? value / 4.5f : std::pow((value + .099f) / 1.099f, 1.f / .45f);
}

bool supportsDualDnBridge(const RAWBayerSource& source) {
    const auto& wb = source.whiteBalance;
    if (!std::all_of(wb.begin(),wb.end(),[](float x) { return std::isfinite(x) && x > 0; }) ||
        std::abs(wb[1]-wb[3]) > 1e-5f*std::max(wb[1],wb[3])) return false;
    bool calibrated = true;
    for (const auto& row : source.cameraCalibration) for (float x : row)
        calibrated = calibrated && x != 0 && std::isfinite(x);
    if (!stableMatrix(calibrated ? source.cameraCalibration : source.cameraToSrgb)) return false;
    try {
        const auto transform = ColorConverter::multiplyMatrices(xyzToRgb(),officialCameraToXYZ(source));
        if (!stableMatrix(transform)) return false;
        const auto matrix = ColorConverter::invertMatrix(transform);
        for (const auto& row : matrix) for (float x : row) if (!std::isfinite(x)) return false;
        return true;
    } catch (const std::invalid_argument&) { return false; }
    catch (const std::runtime_error&) { return false; }
}

Tensor rgbCameraCorrection(const Tensor& mosaic, const Tensor& noisy, const Tensor& skip, const Tensor& result,
                           const std::array<float, 4>& wb, const Matrix& cameraToXYZ) {
    validateTensor(mosaic); validateTensor(noisy); validateTensor(skip); validateTensor(result);
    if (mosaic.channels != 1 || skip.channels != 3 || result.channels != 3 ||
        noisy.channels != 1 || noisy.width != mosaic.width || noisy.height != mosaic.height ||
        skip.width != mosaic.width || skip.height != mosaic.height ||
        result.width != mosaic.width || result.height != mosaic.height ||
        !std::all_of(wb.begin(), wb.end(), [](float x) { return std::isfinite(x) && x > 0; }) ||
        std::abs(wb[1] - wb[3]) > 1e-5f * std::max(wb[1], wb[3]))
        throw std::invalid_argument("unsupported DualDn bridge geometry or white balance");
    const size_t pixels = size_t(mosaic.width) * mosaic.height;
    const float minimum = *std::min_element(wb.begin(), wb.end());
    const float nativeScale = minimum / wb[1];
    const auto transform = ColorConverter::invertMatrix(ColorConverter::multiplyMatrices(xyzToRgb(), cameraToXYZ));
    BridgeScratch scratch;
    scratch.peak.resize(pixels);
    scratch.horizontal.resize(pixels);
    constexpr int identities[] = {0, 1, 3, 2};
    parallelRowRanges(mosaic.height, mosaic.width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const float s0 = wb[identities[(y % 2) * 2 + 0]] / minimum;
            const float s1 = wb[identities[(y % 2) * 2 + 1]] / minimum;
            const float* mRow = mosaic.values.data() + size_t(y) * mosaic.width;
            const float* nRow = noisy.values.data() + size_t(y) * mosaic.width;
            float* pRow = scratch.peak.data() + size_t(y) * mosaic.width;
            for (int x = 0; x < mosaic.width; ++x) {
                pRow[x] = std::max(mRow[x], nRow[x]) * ((x & 1) ? s1 : s0);
            }
        }
    });
    // 保护整个邻域，避免 AHD/网络跨越已裁切像素向附近传播不可信的 RGB 修正。
    dilateMaxRadius8(scratch.peak.data(), scratch.horizontal.data(), scratch.peak.data(),
                     mosaic.width, mosaic.height, 0, mosaic.height, scratch);
    Tensor output{mosaic.width, mosaic.height, 3, std::vector<float>(pixels * 3)};
    parallelPixelRanges(pixels, [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const float t = std::clamp((1 - scratch.peak[i]) / .15f, 0.f, 1.f);
            if (t == 0) continue;
            const float weight = t * t * (3 - 2 * t) * nativeScale;
            const RGB delta(inverseRec709(result.values[i]) - inverseRec709(skip.values[i]),
                            inverseRec709(result.values[pixels + i]) - inverseRec709(skip.values[pixels + i]),
                            inverseRec709(result.values[2 * pixels + i]) - inverseRec709(skip.values[2 * pixels + i]));
            const auto camera = ColorConverter::applyMatrix(delta, transform);
            output.values[i] = weight * camera.r;
            output.values[pixels + i] = weight * camera.g;
            output.values[2 * pixels + i] = weight * camera.b;
        }
    });
    validateTensor(output);
    return output;
}

void rgbCameraCorrectionScatter(
    const float* denoisedMosaic, const float* noisyMosaic,
    const float* skip, const float* result,
    int tileSide, int halo,
    const std::array<float, 4>& wb, const Matrix& cameraToXYZ,
    float* outPlanes, int outWidth, int outHeight,
    int canonicalTop, int canonicalLeft, int offsetX, int offsetY,
    BridgeScratch& scratch) {
    if (!denoisedMosaic || !noisyMosaic || !skip || !result || !outPlanes ||
        tileSide <= 2 * halo || halo < 0 ||
        !std::all_of(wb.begin(), wb.end(), [](float x) { return std::isfinite(x) && x > 0; }) ||
        std::abs(wb[1] - wb[3]) > 1e-5f * std::max(wb[1], wb[3]))
        throw std::invalid_argument("unsupported DualDn bridge geometry or white balance");
    const size_t tilePixels = size_t(tileSide) * tileSide;
    if (!allFiniteFloats(denoisedMosaic, tilePixels) || !allFiniteFloats(noisyMosaic, tilePixels) ||
        !allFiniteFloats(skip, tilePixels * 3) || !allFiniteFloats(result, tilePixels * 3))
        throw ModelContractError("DualDn bridge received nonfinite tensor values");

    const int core = tileSide - 2 * halo;
    const int yStart = std::max(0, offsetY - canonicalTop);
    const int yEnd = std::min(core, offsetY + outHeight - canonicalTop);
    const int xStart = std::max(0, offsetX - canonicalLeft);
    const int xEnd = std::min(core, offsetX + outWidth - canonicalLeft);
    if (yStart >= yEnd || xStart >= xEnd) return;

    const float minimum = *std::min_element(wb.begin(), wb.end());
    const float nativeScale = minimum / wb[1];
    const auto transform = ColorConverter::invertMatrix(ColorConverter::multiplyMatrices(xyzToRgb(), cameraToXYZ));
    if (scratch.peak.size() < tilePixels) scratch.peak.resize(tilePixels);
    if (scratch.horizontal.size() < tilePixels) scratch.horizontal.resize(tilePixels);

    constexpr int identities[] = {0, 1, 3, 2};
    for (int y = 0; y < tileSide; ++y) {
        const float s0 = wb[identities[(y % 2) * 2 + 0]] / minimum;
        const float s1 = wb[identities[(y % 2) * 2 + 1]] / minimum;
        const float* mRow = denoisedMosaic + size_t(y) * tileSide;
        const float* nRow = noisyMosaic + size_t(y) * tileSide;
        float* pRow = scratch.peak.data() + size_t(y) * tileSide;
        for (int x = 0; x < tileSide; ++x) {
            pRow[x] = std::max(mRow[x], nRow[x]) * ((x & 1) ? s1 : s0);
        }
    }
    const int rowBegin = halo + yStart;
    const int rowEnd = halo + yEnd;
    dilateMaxRadius8(scratch.peak.data(), scratch.horizontal.data(), scratch.peak.data(),
                     tileSide, tileSide, rowBegin, rowEnd, scratch);

    const size_t outPlane = size_t(outWidth) * outHeight;
    for (int cy = yStart; cy < yEnd; ++cy) {
        const int ty = halo + cy;
        const int dstY = canonicalTop + cy - offsetY;
        const size_t srcRow = size_t(ty) * tileSide + halo;
        const size_t dstRow = size_t(dstY) * outWidth + (canonicalLeft - offsetX);
        for (int cx = xStart; cx < xEnd; ++cx) {
            const size_t src = srcRow + cx;
            const float t = std::clamp((1.f - scratch.peak[src]) / .15f, 0.f, 1.f);
            const size_t dst = dstRow + cx;
            if (t == 0.f) {
                outPlanes[dst] = 0.f;
                outPlanes[outPlane + dst] = 0.f;
                outPlanes[2 * outPlane + dst] = 0.f;
                continue;
            }
            const float weight = t * t * (3.f - 2.f * t) * nativeScale;
            const RGB delta(
                inverseRec709(result[src]) - inverseRec709(skip[src]),
                inverseRec709(result[tilePixels + src]) - inverseRec709(skip[tilePixels + src]),
                inverseRec709(result[2 * tilePixels + src]) - inverseRec709(skip[2 * tilePixels + src]));
            const auto camera = ColorConverter::applyMatrix(delta, transform);
            const float rOut = weight * camera.r;
            const float gOut = weight * camera.g;
            const float bOut = weight * camera.b;
            if (!std::isfinite(rOut) || !std::isfinite(gOut) || !std::isfinite(bOut))
                throw ModelContractError("DualDn bridge produced nonfinite values");
            outPlanes[dst] = rOut;
            outPlanes[outPlane + dst] = gOut;
            outPlanes[2 * outPlane + dst] = bOut;
        }
    }
}
} // namespace sony2fuji::ai
