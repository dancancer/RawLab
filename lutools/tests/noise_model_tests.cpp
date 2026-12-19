// 共享平坦样块噪声模型（C5 与 v4 捕获锐化共用）的直接测试。纯 C++ 部分在任何构建中运行；
// C5 的 OpenCV 版本只在小波降噪构建中测，并检查两种底层运算对同一样块的取舍一致。
#include "domain/effects/noise_model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace sony2fuji;
namespace nm = sony2fuji::noise_model;

namespace {

constexpr double kPi = 3.14159265358979323846;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// 固定整数序列与分布映射，避免 MSVC/libc++ 的标准库分布生成不同测试输入。
class FixtureNoise {
public:
    explicit FixtureNoise(uint64_t seed) : state_(seed) {}
    double uniform() {
        uint64_t value = (state_ += UINT64_C(0x9e3779b97f4a7c15));
        value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
        value ^= value >> 31;
        return static_cast<double>(value >> 11) * 0x1.0p-53;
    }
    float normal() {
        if (hasSpare_) { hasSpare_ = false; return static_cast<float>(spare_); }
        const double radius = std::sqrt(-2 * std::log(1 - uniform()));
        const double angle = 2 * kPi * uniform();
        spare_ = radius * std::sin(angle);
        hasSpare_ = true;
        return static_cast<float>(radius * std::cos(angle));
    }
private:
    uint64_t state_;
    double spare_ = 0;
    bool hasSpare_ = false;
};

constexpr float kA[3] = {.0010f, .0008f, .0012f};
constexpr float kB[3] = {4e-5f, 3e-5f, 5e-5f};
constexpr float kLuma[3] = {.2126f, .7152f, .0722f};

// 交错 RGB 浮点图（行优先）。
struct Image {
    int width = 0, height = 0;
    std::vector<float> rgb;
    Image(int w, int h) : width(w), height(h), rgb(size_t(w) * h * 3) {}
    float* at(int x, int y) { return &rgb[(size_t(y) * width + x) * 3]; }
    const float* at(int x, int y) const { return &rgb[(size_t(y) * width + x) * 3]; }
    nm::TileLoader loader(int* loads = nullptr) const {
        return [this, loads](int x, int y, float* tile) {
            if (loads) ++*loads;
            for (int py = 0; py < 64; ++py) std::copy_n(at(x, y + py), 64 * 3, tile + size_t(py) * 64 * 3);
            return true;
        };
    }
};

// 768×768：12×12 个样块恰好对齐 64 像素网格，每块一个中性灰阶，噪声按通道独立、方差 a·μ + b。
Image levelsScene(uint64_t seed) {
    Image image(768, 768);
    FixtureNoise random(seed);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const int tile = (y / 64) * 12 + x / 64;
        // 0.01…0.61，按 7 的步长打散，避免亮度与位置相关。
        const float mean = .01f + .6f * float((tile * 7) % 144) / 143.f;
        for (int c = 0; c < 3; ++c) image.at(x, y)[c] = mean + std::sqrt(kA[c] * mean + kB[c]) * random.normal();
    }
    return image;
}

void within(float measured, float expected, double tolerance, const std::string& what) {
    const double relative = std::abs(double(measured) - expected) / expected;
    std::cout << what << ": measured " << measured << ", expected " << expected << ", rel " << relative << "\n";
    require(relative <= tolerance, what + " outside tolerance");
}

void channelFitRecoversPoissonGaussian() {
    const Image image = levelsScene(1201);
    std::vector<nm::FlatSample> samples;
    nm::estimateLumaNoise(image.width, image.height, image.loader(), ProcessingVersion::FrontEndV4, &samples);
    require(samples.size() >= 120, "most level tiles must be accepted as flat");
    const auto fit = nm::fitChannelNoise(samples);
    for (int c = 0; c < 3; ++c) {
        within(fit.a[c], kA[c], .05, "channel " + std::to_string(c) + " a");
        within(fit.b[c], kB[c], .05, "channel " + std::to_string(c) + " b");
    }
}

void lumaFitMatchesChannelSum() {
    const Image image = levelsScene(1202);
    float expectedA = 0, expectedB = 0;
    for (int c = 0; c < 3; ++c) {
        expectedA += kLuma[c] * kLuma[c] * kA[c];
        expectedB += kLuma[c] * kLuma[c] * kB[c];
    }
    int loads = 0;
    const auto fit = nm::estimateLumaNoise(image.width, image.height, image.loader(&loads), ProcessingVersion::FrontEndV4);
    require(fit.available && !fit.constantFallback, "luma model must come from flat tiles");
    require(loads == 144 && fit.candidateTiles == 144, "one load per 64 px grid tile");
    require(fit.flatTiles >= 120, "luma model uses the C5 tile selection");
    require(fit.flatTileOrigins.size() == size_t(fit.flatTiles) &&
                std::all_of(fit.flatTileOrigins.begin(), fit.flatTileOrigins.end(), [](const auto& o) {
                    return o[0] >= 0 && o[1] >= 0 && o[0] + 64 <= 768 && o[1] + 64 <= 768 && o[0] % 64 == 0 && o[1] % 64 == 0;
                }), "the fitted flat tiles are reported by their grid origins");
    within(fit.a, expectedA, .05, "luma a");
    within(fit.b, expectedB, .05, "luma b");
}

std::vector<float> stepTile() {
    std::vector<float> tile(nm::kTileValues);
    FixtureNoise random(77);
    for (int i = 0; i < 64 * 64; ++i) {
        const float v = (i % 64 < 32 ? .1f : .4f) + .002f * random.normal();
        for (int c = 0; c < 3; ++c) tile[size_t(i) * 3 + c] = v;
    }
    return tile;
}

std::vector<float> stripeTile() {
    std::vector<float> tile(nm::kTileValues);
    FixtureNoise random(78);
    for (int i = 0; i < 64 * 64; ++i) {
        // 周期 3 像素的细纹在 σ=3 平滑后几乎消失，平坦度门放行，只能靠频谱峰剔除。
        const float v = .3f + .05f * float(std::sin(2 * kPi * (i % 64) / 3.0)) + .001f * random.normal();
        for (int c = 0; c < 3; ++c) tile[size_t(i) * 3 + c] = v;
    }
    return tile;
}

bool plainTile(const std::vector<float>& tile, WaveletNoiseEstimateDiagnostics& diagnostics) {
    std::vector<float> smooth(tile.size());
    nm::gaussianBlurTile(tile.data(), smooth.data(), 3);
    nm::FlatSample sample{};
    return nm::evaluateFlatTile(tile.data(), smooth.data(), 0, 0, diagnostics, sample, nm::periodicResidualTile);
}

void structuredTileRejected() {
    WaveletNoiseEstimateDiagnostics diagnostics;
    require(!plainTile(stepTile(), diagnostics), "an edge is not a flat tile");
    require(diagnostics.rejectedStructure == 1 && diagnostics.rejectedPeriodic == 0, "edge counts as structure");
}

void periodicTileRejected() {
    WaveletNoiseEstimateDiagnostics diagnostics;
    require(!plainTile(stripeTile(), diagnostics), "a fine stripe pattern is not noise");
    require(diagnostics.rejectedPeriodic == 1 && diagnostics.rejectedStructure == 0, "stripe counts as periodic");
}

void blurMatchesGaussianOnImpulse() {
    // 单点脉冲：输出是归一化的 25 抽头 σ=3 核的外积，总和为 1，中心值等于 g0²。
    std::vector<float> impulse(64 * 64, 0), out(64 * 64);
    impulse[32 * 64 + 32] = 1;
    nm::gaussianBlurTile(impulse.data(), out.data(), 1);
    double sum = 0, g0 = 0;
    for (float v : out) sum += v;
    for (int i = -12; i <= 12; ++i) g0 += std::exp(-i * i / 18.0);
    require(std::abs(sum - 1) < 1e-5, "blur keeps the mean");
    require(std::abs(out[32 * 64 + 32] - 1 / (g0 * g0)) < 1e-6, "blur centre weight is the sigma 3 Gaussian");
}

void constantFallbackUsesQuietTiles() {
    // 每块都有强斜坡：没有平坦样块，退回第 10 百分位亮度残差的常数方差。
    Image image(512, 512);
    FixtureNoise random(79);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const float v = .05f + .5f * float((x * 3) % 64) / 64.f + .003f * random.normal();
        for (int c = 0; c < 3; ++c) image.at(x, y)[c] = v;
    }
    const auto fit = nm::estimateLumaNoise(image.width, image.height, image.loader(), ProcessingVersion::FrontEndV4);
    require(fit.available && fit.constantFallback, "structured image falls back to a constant model");
    require(fit.flatTiles < 8 && fit.a == 0 && fit.b > 0, "fallback is a positive constant variance");
    require(fit.flatTileOrigins.size() == size_t(fit.flatTiles), "a constant fallback still lists the tiles that passed");
}

void tooSmallImageHasNoModel() {
    const auto fit = nm::estimateLumaNoise(48, 40, [](int, int, float*) { return true; }, ProcessingVersion::FrontEndV4);
    require(!fit.available && fit.flatTiles == 0, "no full 64 px tile means no model");
}

#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
cv::Mat toMat(const Image& image) {
    cv::Mat mat(image.height, image.width, CV_32FC3);
    std::copy(image.rgb.begin(), image.rgb.end(), mat.ptr<float>());
    return mat;
}

// C5 的 OpenCV 版本：同样的取舍与拟合精度；对同一批样块，两种底层运算接受的样块相同。
void openCvPathAgrees() {
    const Image image = levelsScene(1201);
    WaveletNoiseEstimateDiagnostics diagnostics;
    const auto cvSamples = nm::flatSamples(toMat(image), diagnostics, ProcessingVersion::FrontEndV4);
    std::vector<nm::FlatSample> plainSamples;
    nm::estimateLumaNoise(image.width, image.height, image.loader(), ProcessingVersion::FrontEndV4, &plainSamples);
    require(cvSamples.size() == plainSamples.size(), "OpenCV and plain paths accept the same tiles");
    const auto fit = nm::fitChannelNoise(cvSamples);
    for (int c = 0; c < 3; ++c) within(fit.a[c], kA[c], .05, "OpenCV channel " + std::to_string(c) + " a");
    for (const auto& tile : {stepTile(), stripeTile()}) {
        WaveletNoiseEstimateDiagnostics cvDiag, plainDiag;
        nm::FlatSample sample{};
        cv::Mat mat(64, 64, CV_32FC3);
        std::copy(tile.begin(), tile.end(), mat.ptr<float>());
        require(!nm::evaluateFlatPatch64(mat, 0, 0, cvDiag, sample) && !plainTile(tile, plainDiag) &&
                cvDiag.rejectedStructure == plainDiag.rejectedStructure && cvDiag.rejectedPeriodic == plainDiag.rejectedPeriodic,
                "OpenCV and plain paths reject the same structured and periodic tiles");
    }
}
#endif

} // namespace

int main() {
    try {
        channelFitRecoversPoissonGaussian();
        lumaFitMatchesChannelSum();
        structuredTileRejected();
        periodicTileRejected();
        constantFallbackUsesQuietTiles();
        tooSmallImageHasNoModel();
        blurMatchesGaussianOnImpulse();
#if defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
        openCvPathAgrees();
#endif
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    std::cout << "PASS: shared flat-tile noise model\n";
    return 0;
}
