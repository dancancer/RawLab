#include "codecs/raw/capture_sharpening_psf.h"

#include "base/cpu_executor.h"
#include "base/processing_cancellation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace sony2fuji {

namespace {

constexpr int kProbeTile = 64;
constexpr int kProbeMargin = 6;
constexpr int kProbeInterior = kProbeTile - 2 * kProbeMargin; // 52
constexpr int kProbeInteriorPixels = kProbeInterior * kProbeInterior;
constexpr float kLuma[3] = {0.2126f, 0.7152f, 0.0722f};

constexpr float kProbeSigmaFine = 0.6f;
constexpr float kProbeSigmaCoarse = 1.5f;
constexpr float kMinImageSigma = 0.45f;
constexpr float kMaxImageSigma = 1.35f;
constexpr float kCalStep = 0.05f;
constexpr int kCalPoints = 19; // 0.45 .. 1.35 inclusive

std::vector<float> makeGaussianKernel(float sigma) {
    const int radius = std::max(1, int(std::ceil(3.0f * sigma)));
    std::vector<double> weights(size_t(2 * radius + 1));
    double sum = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        weights[size_t(i + radius)] = std::exp(-double(i * i) / (2.0 * double(sigma) * double(sigma)));
        sum += weights[size_t(i + radius)];
    }
    std::vector<float> kernel(weights.size());
    for (size_t i = 0; i < weights.size(); ++i) kernel[i] = float(weights[i] / sum);
    return kernel;
}

double forwardDiffNoiseEnergyFactor(const std::vector<float>& g) {
    double gNorm2 = 0.0;
    for (float v : g) gNorm2 += double(v) * double(v);
    double diffNorm2 = 0.0;
    for (size_t i = 0; i <= g.size(); ++i) {
        const double cur = i < g.size() ? double(g[i]) : 0.0;
        const double prev = i > 0 ? double(g[i - 1]) : 0.0;
        const double d = cur - prev;
        diffNorm2 += d * d;
    }
    return 2.0 * gNorm2 * diffNorm2;
}

void blurTile64(const float* src, float* dst, float* scratch, const std::vector<float>& kernel) {
    const int radius = int(kernel.size() / 2);
    for (int y = 0; y < kProbeTile; ++y) {
        const float* rowIn = src + size_t(y) * kProbeTile;
        float* rowOut = scratch + size_t(y) * kProbeTile;
        for (int x = 0; x < kProbeTile; ++x) {
            float sum = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                const int sx = std::clamp(x + k, 0, kProbeTile - 1);
                sum += kernel[size_t(k + radius)] * rowIn[sx];
            }
            rowOut[x] = sum;
        }
    }
    for (int y = 0; y < kProbeTile; ++y) {
        float* rowOut = dst + size_t(y) * kProbeTile;
        for (int x = 0; x < kProbeTile; ++x) {
            float sum = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                const int sy = std::clamp(y + k, 0, kProbeTile - 1);
                sum += kernel[size_t(k + radius)] * scratch[size_t(sy) * kProbeTile + size_t(x)];
            }
            rowOut[x] = sum;
        }
    }
}

void measureTileGradientEnergies(
    const float* blurFine,
    const float* blurCoarse,
    double& outSumE1,
    double& outSumE2,
    double& outPeakE1) {
    double sumE1 = 0.0;
    double sumE2 = 0.0;
    double peakE1 = 0.0;
    for (int y = kProbeMargin; y < kProbeTile - kProbeMargin; ++y) {
        const float* r1 = blurFine + size_t(y) * kProbeTile;
        const float* r1Next = blurFine + size_t(y + 1) * kProbeTile;
        const float* r2 = blurCoarse + size_t(y) * kProbeTile;
        const float* r2Next = blurCoarse + size_t(y + 1) * kProbeTile;
        for (int x = kProbeMargin; x < kProbeTile - kProbeMargin; ++x) {
            const double gx1 = double(r1[x + 1] - r1[x]);
            const double gy1 = double(r1Next[x] - r1[x]);
            const double e1 = gx1 * gx1 + gy1 * gy1;
            sumE1 += e1;
            if (e1 > peakE1) peakE1 = e1;

            const double gx2 = double(r2[x + 1] - r2[x]);
            const double gy2 = double(r2Next[x] - r2[x]);
            sumE2 += gx2 * gx2 + gy2 * gy2;
        }
    }
    outSumE1 = sumE1;
    outSumE2 = sumE2;
    outPeakE1 = peakE1;
}

struct ProbeCalibration {
    std::vector<float> kFine;
    std::vector<float> kCoarse;
    double noiseFactorFine = 0.0;
    double noiseFactorCoarse = 0.0;
    std::array<double, kCalPoints> ratioTable{};

    ProbeCalibration()
        : kFine(makeGaussianKernel(kProbeSigmaFine)),
          kCoarse(makeGaussianKernel(kProbeSigmaCoarse)),
          noiseFactorFine(forwardDiffNoiseEnergyFactor(kFine)),
          noiseFactorCoarse(forwardDiffNoiseEnergyFactor(kCoarse)) {
        constexpr double kPi = 3.14159265358979323846;
        constexpr double kAnglesDeg[3] = {5.0, 22.5, 40.0};
        std::array<float, kProbeTile * kProbeTile> tile{};
        std::array<float, kProbeTile * kProbeTile> scratch{};
        std::array<float, kProbeTile * kProbeTile> b1{};
        std::array<float, kProbeTile * kProbeTile> b2{};

        for (int i = 0; i < kCalPoints; ++i) {
            const double sigma = double(kMinImageSigma) + double(i) * double(kCalStep);
            const double invDenom = 1.0 / (sigma * std::sqrt(2.0));
            double ratioSum = 0.0;
            for (double deg : kAnglesDeg) {
                const double rad = deg * kPi / 180.0;
                const double nx = std::cos(rad);
                const double ny = -std::sin(rad);
                for (int y = 0; y < kProbeTile; ++y) {
                    for (int x = 0; x < kProbeTile; ++x) {
                        double acc = 0.0;
                        for (int sy = 0; sy < 4; ++sy) {
                            for (int sx = 0; sx < 4; ++sx) {
                                const double d = (double(x) + (sx + 0.5) / 4.0 - 31.7) * nx +
                                                 (double(y) + (sy + 0.5) / 4.0 - 31.3) * ny;
                                acc += 0.5 * std::erfc(-d * invDenom);
                            }
                        }
                        tile[size_t(y) * kProbeTile + size_t(x)] = float(0.05 + 0.45 * (acc / 16.0));
                    }
                }
                blurTile64(tile.data(), b1.data(), scratch.data(), kFine);
                blurTile64(tile.data(), b2.data(), scratch.data(), kCoarse);
                double e1 = 0.0, e2 = 0.0, peak = 0.0;
                measureTileGradientEnergies(b1.data(), b2.data(), e1, e2, peak);
                ratioSum += std::sqrt(e1 / std::max(e2, 1e-20));
            }
            ratioTable[size_t(i)] = ratioSum / 3.0;
        }
    }

    float invertRatio(double ratio) const noexcept {
        if (!std::isfinite(ratio)) return 0.80f;
        if (ratio >= ratioTable.front()) return kMinImageSigma;
        if (ratio <= ratioTable.back()) return kMaxImageSigma;
        for (int i = 0; i + 1 < kCalPoints; ++i) {
            const double hi = ratioTable[size_t(i)];
            const double lo = ratioTable[size_t(i + 1)];
            if (ratio <= hi && ratio >= lo) {
                const double span = hi - lo;
                const double t = span > 1e-12 ? (hi - ratio) / span : 0.0;
                const double sigma = double(kMinImageSigma) + (double(i) + t) * double(kCalStep);
                return std::clamp(float(sigma), kMinImageSigma, kMaxImageSigma);
            }
        }
        return kMaxImageSigma;
    }
};

const ProbeCalibration& probeCalibration() {
    static const ProbeCalibration kCalibration;
    return kCalibration;
}

std::vector<int> probeTilePositions(int length) {
    std::vector<int> positions;
    if (length < kProbeTile) return positions;
    const int maxPos = length - kProbeTile;
    if (maxPos == 0) {
        positions.push_back(0);
        return positions;
    }
    const int count = std::min(16, std::max(1, maxPos / 32 + 1));
    positions.reserve(size_t(count));
    for (int i = 0; i < count; ++i) {
        positions.push_back(count == 1 ? 0 : int((int64_t(i) * int64_t(maxPos)) / (count - 1)));
    }
    return positions;
}

struct TileCandidate {
    double peakE1 = 0.0;
    double ratio = 0.0;
    size_t tileIndex = 0;
};

bool estimateImagePsfSigma(
    const uint16_t (*image)[4],
    int width,
    int height,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const noise_model::LumaNoiseFit& noise,
    float& outImageSigma,
    int& outSharpTiles) {
    if (!image || !cameraToRgb || width < kProbeTile || height < kProbeTile) return false;
    float weights[3]{};
    for (int c = 0; c < 3; ++c) {
        for (int d = 0; d < 3; ++d) {
            if (!std::isfinite(cameraToRgb[d][c])) return false;
            weights[c] += kLuma[d] * cameraToRgb[d][c];
        }
    }
    if (clip && (clip->width != width || clip->height != height ||
                 clip->rowBytes != (size_t(width) + 7) / 8 ||
                 clip->bits.size() != clip->rowBytes * size_t(height))) {
        return false;
    }

    const auto& cal = probeCalibration();
    const std::vector<int> xs = probeTilePositions(width);
    const std::vector<int> ys = probeTilePositions(height);
    const size_t nx = xs.size();
    const size_t totalTiles = nx * ys.size();

    const float noiseA = (std::isfinite(noise.a) && noise.a > 0.0f) ? noise.a : 0.0f;
    const float noiseB = (std::isfinite(noise.b) && noise.b > 0.0f) ? noise.b : 0.0f;
    const double respFine = std::sqrt(cal.noiseFactorFine);

    std::vector<TileCandidate> perTile(totalTiles);
    std::vector<uint8_t> tileValid(totalTiles, 0);

    CpuExecutor::parallelForRanges(totalTiles, 1, [&](size_t firstIdx, size_t lastIdx) {
        std::array<float, kProbeTile * kProbeTile> luma{};
        std::array<float, kProbeTile * kProbeTile> scratch{};
        std::array<float, kProbeTile * kProbeTile> blurFine{};
        std::array<float, kProbeTile * kProbeTile> blurCoarse{};

        for (size_t idx = firstIdx; idx < lastIdx; ++idx) {
            checkProcessingCancellation();
            const int x0 = xs[idx % nx];
            const int y0 = ys[idx / nx];

            if (clip) {
                bool clipped = false;
                for (int py = 0; py < kProbeTile && !clipped; ++py) {
                    for (int px = 0; px < kProbeTile; ++px) {
                        if (clip->test(x0 + px, y0 + py)) {
                            clipped = true;
                            break;
                        }
                    }
                }
                if (clipped) continue;
            }

            double interiorLumaSum = 0.0;
            for (int py = 0; py < kProbeTile; ++py) {
                const uint16_t (*row)[4] = image + size_t(y0 + py) * size_t(width) + size_t(x0);
                float* dst = luma.data() + size_t(py) * kProbeTile;
                const bool inInteriorY = py >= kProbeMargin && py < kProbeTile - kProbeMargin;
                for (int px = 0; px < kProbeTile; ++px) {
                    const float yVal = std::max(0.0f,
                        weights[0] * float(row[px][0]) +
                        weights[1] * float(row[px][1]) +
                        weights[2] * float(row[px][2]));
                    dst[px] = yVal;
                    if (inInteriorY && px >= kProbeMargin && px < kProbeTile - kProbeMargin) {
                        interiorLumaSum += double(yVal);
                    }
                }
            }

            const double meanY = interiorLumaSum / double(kProbeInteriorPixels);
            const double varY = std::max(double(noiseA) * meanY + double(noiseB), 0.0);
            const double sigmaNoise = std::sqrt(std::max(varY, 1e-12));

            blurTile64(luma.data(), blurFine.data(), scratch.data(), cal.kFine);
            blurTile64(luma.data(), blurCoarse.data(), scratch.data(), cal.kCoarse);

            double sumE1 = 0.0, sumE2 = 0.0, peakE1 = 0.0;
            measureTileGradientEnergies(blurFine.data(), blurCoarse.data(), sumE1, sumE2, peakE1);

            const double noiseE1 = cal.noiseFactorFine * double(kProbeInteriorPixels) * varY;
            const double noiseE2 = cal.noiseFactorCoarse * double(kProbeInteriorPixels) * varY;
            if (!(std::sqrt(peakE1) > std::max(1e-3, 5.0 * respFine * sigmaNoise))) continue;
            if (!(sumE1 > std::max(1e-8, 1.5 * noiseE1))) continue;
            if (!(sumE2 > std::max(1e-8, 1.5 * noiseE2))) continue;

            const double sigE1 = sumE1 - noiseE1;
            const double sigE2 = sumE2 - noiseE2;
            if (!(sigE1 > 0.0 && sigE2 > 0.0)) continue;

            perTile[idx] = TileCandidate{peakE1, std::sqrt(sigE1 / sigE2), idx};
            tileValid[idx] = 1;
        }
    });

    std::vector<TileCandidate> candidates;
    candidates.reserve(totalTiles);
    for (size_t idx = 0; idx < totalTiles; ++idx) {
        if (tileValid[idx]) candidates.push_back(perTile[idx]);
    }
    if (candidates.empty()) return false;

    std::sort(candidates.begin(), candidates.end(), [](const TileCandidate& a, const TileCandidate& b) {
        if (a.peakE1 != b.peakE1) return a.peakE1 > b.peakE1;
        return a.tileIndex < b.tileIndex;
    });
    const size_t topCount = std::max<size_t>(1, size_t(std::ceil(0.15 * double(candidates.size()))));
    std::vector<double> ratios;
    ratios.reserve(topCount);
    for (size_t i = 0; i < topCount; ++i) ratios.push_back(candidates[i].ratio);
    std::sort(ratios.begin(), ratios.end());
    const double medianRatio = (topCount & 1u)
        ? ratios[topCount / 2]
        : 0.5 * (ratios[topCount / 2 - 1] + ratios[topCount / 2]);

    outImageSigma = cal.invertRatio(medianRatio);
    outSharpTiles = int(topCount);
    return true;
}

} // namespace

void mapCaptureSharpeningThreshold(
    CaptureSharpeningThresholdMode mode,
    float threshold,
    float& outLow,
    float& outHigh) noexcept {
    if (mode == CaptureSharpeningThresholdMode::Auto || !std::isfinite(threshold)) {
        outLow = 2.0f;
        outHigh = 4.0f;
        return;
    }
    const float clamped = std::clamp(threshold, 0.0f, 100.0f);
    if (clamped == 50.0f) {
        outLow = 2.0f;
        outHigh = 4.0f;
        return;
    }
    const float u = clamped / 50.0f; // [0, 2]
    outLow = (0.675f * u + 0.975f) * u + 0.35f;
    outHigh = (1.075f * u + 1.775f) * u + 1.15f;
}

CaptureSharpeningPsfEstimate estimateCaptureSharpeningPsf(
    const uint16_t (*image)[4],
    int width,
    int height,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const noise_model::LumaNoiseFit& noise,
    const CaptureSharpeningExifHint& exif) {
    CaptureSharpeningPsfEstimate result{};

    bool hasExif = false;
    float sigmaPhys = 0.0f;
    if (std::isfinite(exif.aperture) && exif.aperture >= 0.7f && exif.aperture <= 64.0f) {
        result.aperture = exif.aperture;
    }
    if (std::isfinite(exif.pixelPitchUm) && exif.pixelPitchUm >= 0.8f && exif.pixelPitchUm <= 15.0f) {
        result.pixelPitchUm = exif.pixelPitchUm;
    }
    if (result.aperture > 0.0f && result.pixelPitchUm > 0.0f) {
        hasExif = true;
        result.diffractionSigma = 0.231f * result.aperture / result.pixelPitchUm;
        const float baseSigma = exif.isXTrans ? 0.66f : 0.62f;
        sigmaPhys = std::hypot(baseSigma, result.diffractionSigma);
    }

    const bool hasImage = estimateImagePsfSigma(
        image, width, height, cameraToRgb, clip, noise, result.imageSigma, result.sharpTiles);

    if (hasExif && hasImage) {
        const float fused = std::max(sigmaPhys, 0.5f * sigmaPhys + 0.5f * result.imageSigma);
        result.sigma = std::clamp(fused, 0.45f, 1.50f);
        result.source = CaptureSharpeningAutoSource::ExifDiffractionAndImage;
    } else if (hasImage) {
        result.sigma = std::clamp(result.imageSigma, 0.45f, 1.35f);
        result.source = CaptureSharpeningAutoSource::ImageOnly;
    } else if (hasExif) {
        result.sigma = std::clamp(sigmaPhys, 0.45f, 1.50f);
        result.source = CaptureSharpeningAutoSource::ExifDiffractionOnly;
    } else {
        result.sigma = 0.80f;
        result.source = CaptureSharpeningAutoSource::FallbackBaseline;
    }

    return result;
}

CaptureSharpeningParams resolveCaptureSharpeningParams(
    const CaptureSharpeningConfig& cfg,
    const CaptureSharpeningPsfEstimate* autoEstimate) noexcept {
    CaptureSharpeningParams params{};
    if (!cfg.enabled) {
        params.iterations = 0;
        return params;
    }

    switch (cfg.radiusMode) {
    case CaptureSharpeningRadiusMode::V4Legacy:
        params.sigma = 0.80f;
        break;
    case CaptureSharpeningRadiusMode::Auto:
        if (autoEstimate && std::isfinite(autoEstimate->sigma) && autoEstimate->sigma > 0.0f) {
            params.sigma = std::clamp(autoEstimate->sigma, 0.40f, 1.50f);
        } else {
            params.sigma = 0.80f;
        }
        break;
    case CaptureSharpeningRadiusMode::Manual:
        params.sigma = std::isfinite(cfg.radius) ? std::clamp(cfg.radius, 0.40f, 1.50f) : 0.80f;
        break;
    }

    mapCaptureSharpeningThreshold(cfg.thresholdMode, cfg.threshold, params.maskLow, params.maskHigh);
    params.iterations = std::clamp(cfg.iterations, 1, 10);
    params.rangeTolerance = cfg.antiRinging ? 0.0f : 0.15f;
    params.clipGuardRadius = 3;
    params.cornerBoost = std::isfinite(cfg.cornerBoost) ? std::clamp(cfg.cornerBoost, 0.0f, 0.50f) : 0.0f;
    params.useSimd = true;
    return params;
}

}
