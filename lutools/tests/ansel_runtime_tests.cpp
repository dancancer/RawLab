#include "backends/ai/ansel_math.h"
#include "backends/ai/dualdn_cache.h"
#include "backends/ai/noise_profile.h"
#include <cmath>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

using namespace sony2fuji;
using namespace sony2fuji::ai;

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void testPhasePreservingReflect() {
    for (int period : {2, 6}) {
        const int dim = period == 2 ? 100 : 120;
        for (int u = -48; u < dim + 48; ++u) {
            const int mapped = reflectPhaseIndex(u, dim, period);
            require(mapped >= 0 && mapped < dim, "reflectPhaseIndex out of range");
            const int wantPhase = ((u % period) + period) % period;
            const int gotPhase = mapped % period;
            require(gotPhase == wantPhase, "reflectPhaseIndex broke CFA phase");
            if (u >= 0 && u < dim) require(mapped == u, "reflectPhaseIndex altered interior coordinate");
        }
    }
}

void testGaussianSmooth5x5() {
    constexpr int kSize = 16;
    constexpr int kPad = kSize + 4;
    std::vector<float> constant(kPad * kPad, 0.375f);
    std::vector<float> out(kSize * kSize, 0.0f);
    gaussianSmooth5x5(constant.data(), kSize, out.data());
    for (float v : out) require(std::abs(v - 0.375f) < 1e-5f, "gaussianSmooth5x5 did not preserve constant plane");
}

void testBinMosaicAndSigma() {
    RAWBayerSource bayer;
    bayer.cfaPeriod = 2;
    bayer.pattern = {0, 1, 3, 2}; // RGGB
    constexpr int kTile = 16, kBin = 4;
    std::vector<float> mosaic(kTile * kTile);
    std::vector<float> sigma(kTile * kTile, 0.04f);
    for (int y = 0; y < kTile; ++y) {
        for (int x = 0; x < kTile; ++x) {
            const int ch = cfaColorAt(bayer, y, x);
            mosaic[size_t(y) * kTile + x] = ch == 0 ? 0.2f : ch == 1 ? 0.5f : 0.8f;
        }
    }
    std::vector<float> coarse(6 * (kTile / kBin) * (kTile / kBin), 0.0f);
    binMosaicAndSigma(mosaic.data(), sigma.data(), bayer, kTile, kBin, coarse.data());
    const int cw = kTile / kBin;
    const size_t plane = size_t(cw) * cw;
    for (size_t i = 0; i < plane; ++i) {
        require(std::abs(coarse[0 * plane + i] - 0.2f) < 1e-5f, "Bayer coarse R mismatch");
        require(std::abs(coarse[1 * plane + i] - 0.5f) < 1e-5f, "Bayer coarse G mismatch");
        require(std::abs(coarse[2 * plane + i] - 0.8f) < 1e-5f, "Bayer coarse B mismatch");
        // In 4x4 bin: 4 R pixels -> sigma_eff = 0.04 / sqrt(4) = 0.02; 8 G pixels -> 0.04 / sqrt(8)
        require(std::abs(coarse[3 * plane + i] - 0.02f) < 1e-5f, "Bayer coarse R sigma mismatch");
        require(std::abs(coarse[4 * plane + i] - (0.04f / std::sqrt(8.0f))) < 1e-5f, "Bayer coarse G sigma mismatch");
        require(std::abs(coarse[5 * plane + i] - 0.02f) < 1e-5f, "Bayer coarse B sigma mismatch");
    }
}

void testOverlapGridAndWeights1D() {
    std::vector<int> starts;
    std::vector<float> window1d, weightSum;
    computeOverlapGridAndWeights1D(4672, 480, 48, starts, window1d, weightSum);
    require(starts.size() > 1 && window1d.size() == 480 && weightSum.size() == 4672, "unexpected 1D overlap grid size");
    for (int x = 0; x < 4672; ++x) {
        require(weightSum[x] > 0.5f, "1D overlap weight sum vanished");
    }
    // Verify exact partition of unity when summing window1d / weightSum over all tiles.
    std::vector<double> accum(4672, 0.0);
    for (int s : starts) {
        for (int i = 0; i < 480; ++i) {
            const int x = (s - 48) + i;
            if (x >= 0 && x < 4672) accum[x] += double(window1d[i]) / double(weightSum[x]);
        }
    }
    for (int x = 0; x < 4672; ++x) {
        require(std::abs(accum[x] - 1.0) < 1e-5, "1D overlap weights failed partition of unity");
    }
}

void testFuseLowBandsPreservesFlatMeanAndEdges() {
    RAWBayerSource src;
    src.width = 128;
    src.height = 128;
    src.cfaPeriod = 2;
    src.pattern = {0, 1, 3, 2};
    src.black = {0.0f, 0.0f, 0.0f, 0.0f};
    src.white = 10000.0f;
    src.pixels.resize(size_t(src.width) * src.height);
    std::vector<float> pred(size_t(src.width) * src.height, 0.5f);
    for (size_t i = 0; i < src.pixels.size(); ++i) src.pixels[i] = 5000;
    NoiseParameters noise;
    noise.k = 0.001f;
    noise.b = 0.0001f;
    fuseLowBandsInPlace(pred, src, noise, 1.0f);
    for (float v : pred) {
        require(std::isfinite(v) && std::abs(v - 0.5f) < 1e-4f, "fuseLowBandsInPlace drifted on noise-free constant");
    }
}

void testXTransNoiseEstimate() {
    RAWBayerSource xtrans;
    xtrans.width = 360;
    xtrans.height = 360;
    xtrans.cfaPeriod = 6;
    xtrans.xtransPattern = {
        1, 0, 2, 1, 2, 0,
        2, 1, 1, 0, 1, 1,
        0, 1, 1, 2, 1, 1,
        1, 2, 0, 1, 0, 2,
        0, 1, 1, 2, 1, 1,
        2, 1, 1, 0, 1, 1,
    };
    xtrans.black = {512.0f, 512.0f, 512.0f, 512.0f};
    xtrans.white = 16383.0f;
    xtrans.pixels.resize(size_t(xtrans.width) * xtrans.height);
    std::mt19937 rng(42);
    std::normal_distribution<double> normal(0.0, 1.0);
    const double trueK = 0.004;
    const double trueB = 0.00008;
    const double scale = double(xtrans.white) - 512.0;
    for (int y = 0; y < xtrans.height; ++y) {
        // Horizontal ramp in 6 discrete bands to provide wide signal span across flat blocks.
        const double mu = 0.08 + 0.60 * double(y / 60) / 5.0;
        const double sigma = std::sqrt(trueK * mu + trueB);
        for (int x = 0; x < xtrans.width; ++x) {
            const double val = std::clamp(mu + sigma * normal(rng), 0.0, 1.0);
            xtrans.pixels[size_t(y) * xtrans.width + x] = static_cast<uint16_t>(std::lround(512.0 + val * scale));
        }
    }
    const auto est = estimateRawNoise(xtrans);
    require(est.samples >= 6, "X-Trans noise estimator collected too few samples");
    require(std::abs(est.k - trueK) / trueK < 0.35, "X-Trans estimated k too far from ground truth");
    require(est.b >= 0.0f && est.b < 0.002f, "X-Trans estimated b out of range");
}

void testV2CacheKeyIsolation() {
    const std::string srcId = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string runId = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    const auto v1Key = rawCacheKeyFromIdentity(srcId, runId, 1, false, "");
    const auto v2Fast = rawCacheKeyFromIdentity(srcId, runId, 1, false, "ansel_bayer");
    const auto v2Quality = rawCacheKeyFromIdentity(srcId, runId, 1, false, "dualdn_raw");
    const auto v2XTrans = rawCacheKeyFromIdentity(srcId, runId, 1, false, "ansel_xtrans");
    const auto v2Scene = rawCacheKeyFromIdentity(srcId, runId, 1, false, "scene");
    require(v1Key != v2Fast && v2Fast != v2Quality && v2Fast != v2XTrans && v2Fast != v2Scene && v2Quality != v2Scene,
            "v2 cache keys collided across modes or with v1");
}

} // namespace

int main() {
    try {
        testPhasePreservingReflect();
        testGaussianSmooth5x5();
        testBinMosaicAndSigma();
        testOverlapGridAndWeights1D();
        testFuseLowBandsPreservesFlatMeanAndEdges();
        testXTransNoiseEstimate();
        testV2CacheKeyIsolation();
        std::cout << "PASS ansel_runtime_tests (phase reflect, 5x5 blur, binning, 1D weights, fuseLowBands, X-Trans noise, v2 cache keys)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
