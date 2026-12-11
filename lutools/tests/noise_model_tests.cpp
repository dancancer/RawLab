// 共享平坦样块噪声模型（C5 与 v4 捕获锐化共用）的直接测试。
#include "core/noise_model.h"
#include <opencv2/imgproc.hpp>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace sony2fuji;
namespace nm = sony2fuji::noise_model;

namespace {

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
        const double angle = 2 * CV_PI * uniform();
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

// 768×768：12×12 个样块恰好对齐 64 像素网格，每块一个中性灰阶，噪声按通道独立、方差 a·μ + b。
cv::Mat levelsScene(uint64_t seed) {
    cv::Mat image(768, 768, CV_32FC3);
    FixtureNoise random(seed);
    for (int y = 0; y < image.rows; ++y) for (int x = 0; x < image.cols; ++x) {
        const int tile = (y / 64) * 12 + x / 64;
        // 0.01…0.61，按 7 的步长打散，避免亮度与位置相关。
        const float mean = .01f + .6f * float((tile * 7) % 144) / 143.f;
        cv::Vec3f pixel;
        for (int c = 0; c < 3; ++c) pixel[c] = mean + std::sqrt(kA[c] * mean + kB[c]) * random.normal();
        image.at<cv::Vec3f>(y, x) = pixel;
    }
    return image;
}

void within(float measured, float expected, double tolerance, const std::string& what) {
    const double relative = std::abs(double(measured) - expected) / expected;
    std::cout << what << ": measured " << measured << ", expected " << expected << ", rel " << relative << "\n";
    require(relative <= tolerance, what + " outside tolerance");
}

void channelFitRecoversPoissonGaussian() {
    const cv::Mat image = levelsScene(1201);
    WaveletNoiseEstimateDiagnostics diagnostics;
    const auto samples = nm::flatSamples(image, diagnostics, ProcessingVersion::C5V2);
    require(samples.size() >= 120, "most level tiles must be accepted as flat");
    const auto fit = nm::fitChannelNoise(samples);
    for (int c = 0; c < 3; ++c) {
        within(fit.a[c], kA[c], .05, "channel " + std::to_string(c) + " a");
        within(fit.b[c], kB[c], .05, "channel " + std::to_string(c) + " b");
    }
}

void lumaFitMatchesChannelSum() {
    const cv::Mat image = levelsScene(1202);
    float expectedA = 0, expectedB = 0;
    for (int c = 0; c < 3; ++c) {
        expectedA += kLuma[c] * kLuma[c] * kA[c];
        expectedB += kLuma[c] * kLuma[c] * kB[c];
    }
    int loads = 0;
    const auto fit = nm::estimateLumaNoise(image.cols, image.rows, [&](int x, int y, cv::Mat& patch) {
        ++loads;
        image(cv::Rect(x, y, 64, 64)).copyTo(patch);
        return true;
    }, ProcessingVersion::FrontEndV4);
    require(fit.available && !fit.constantFallback, "luma model must come from flat tiles");
    require(loads == 144 && fit.candidateTiles == 144, "one load per 64 px grid tile");
    require(fit.flatTiles >= 120, "luma model uses the C5 tile selection");
    within(fit.a, expectedA, .05, "luma a");
    within(fit.b, expectedB, .05, "luma b");
}

void structuredTileRejected() {
    cv::Mat patch(64, 64, CV_32FC3);
    FixtureNoise random(77);
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
        const float v = (x < 32 ? .1f : .4f) + .002f * random.normal();
        patch.at<cv::Vec3f>(y, x) = {v, v, v};
    }
    WaveletNoiseEstimateDiagnostics diagnostics;
    nm::FlatSample sample{};
    require(!nm::evaluateFlatPatch64(patch, 0, 0, diagnostics, sample), "an edge is not a flat tile");
    require(diagnostics.rejectedStructure == 1 && diagnostics.rejectedPeriodic == 0, "edge counts as structure");
}

void periodicTileRejected() {
    cv::Mat patch(64, 64, CV_32FC3);
    FixtureNoise random(78);
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
        // 周期 3 像素的细纹在 σ=3 平滑后几乎消失，平坦度门放行，只能靠频谱峰剔除。
        const float v = .3f + .05f * std::sin(2 * float(CV_PI) * x / 3.f) + .001f * random.normal();
        patch.at<cv::Vec3f>(y, x) = {v, v, v};
    }
    WaveletNoiseEstimateDiagnostics diagnostics;
    nm::FlatSample sample{};
    require(!nm::evaluateFlatPatch64(patch, 0, 0, diagnostics, sample), "a fine stripe pattern is not noise");
    require(diagnostics.rejectedPeriodic == 1 && diagnostics.rejectedStructure == 0, "stripe counts as periodic");
}

void constantFallbackUsesQuietTiles() {
    // 每块都有强斜坡：没有平坦样块，退回第 10 百分位亮度残差的常数方差。
    cv::Mat image(512, 512, CV_32FC3);
    FixtureNoise random(79);
    for (int y = 0; y < image.rows; ++y) for (int x = 0; x < image.cols; ++x) {
        const float v = .05f + .5f * float((x * 3) % 64) / 64.f + .003f * random.normal();
        image.at<cv::Vec3f>(y, x) = {v, v, v};
    }
    const auto fit = nm::estimateLumaNoise(image.cols, image.rows, [&](int x, int y, cv::Mat& patch) {
        image(cv::Rect(x, y, 64, 64)).copyTo(patch);
        return true;
    }, ProcessingVersion::FrontEndV4);
    require(fit.available && fit.constantFallback, "structured image falls back to a constant model");
    require(fit.flatTiles < 8 && fit.a == 0 && fit.b > 0, "fallback is a positive constant variance");
}

void tooSmallImageHasNoModel() {
    const auto fit = nm::estimateLumaNoise(48, 40, [](int, int, cv::Mat&) { return true; }, ProcessingVersion::FrontEndV4);
    require(!fit.available && fit.flatTiles == 0, "no full 64 px tile means no model");
}

} // namespace

int main() {
    try {
        require(nm::available(), "noise model needs the wavelet build");
        channelFitRecoversPoissonGaussian();
        lumaFitMatchesChannelSum();
        structuredTileRejected();
        periodicTileRejected();
        constantFallbackUsesQuietTiles();
        tooSmallImageHasNoModel();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    std::cout << "PASS: shared flat-tile noise model\n";
    return 0;
}
