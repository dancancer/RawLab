#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/compute_denoise.h"
#include "codecs/raw/capture_sharpening.h"
#include "native_gpu_test_support.h"
#include "domain/effects/wavelet_denoise.h"
#include "domain/effects/chroma_denoise.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/ximgproc/edge_filter.hpp>
#include <wavelib.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

using namespace sony2fuji;

static void compare(const std::vector<float>& expected, const std::vector<float>& actual,
                    float absolute, float relative, const char* label) {
    assert(expected.size() == actual.size());
    double square = 0;
    float maximum = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        const float error = std::abs(expected[i] - actual[i]);
        if (!std::isfinite(actual[i]) || error > absolute + relative * std::abs(expected[i])) {
            std::cerr << label << " index=" << i << " CPU=" << expected[i] << " GPU=" << actual[i] << '\n';
            std::abort();
        }
        maximum = std::max(maximum, error); square += double(error) * error;
    }
    std::cout << "PASS " << label << " max=" << maximum << " RMSE=" << std::sqrt(square / expected.size()) << std::endl;
}

static std::vector<float> waveletReference(const std::vector<float>& input, int width, int height,
                                          const WaveletFilterSettings& settings) {
    const size_t count = input.size();
    auto wave = wave_init("db2");
    auto transform = wt2_init(wave, "swt", height, width, settings.depth);
    std::vector<double> source(input.begin(), input.end()), result(count);
    double* coefficients = swt2(transform, source.data());
    for (int scale = 0; scale < settings.depth; ++scale) {
        const int level = settings.depth - scale;
        const float divisor = float(1 << level);
        constexpr int lumaWindows[] = {7, 15, 29, 57, 113, 113};
        constexpr int chromaWindows[] = {7, 15, 29, 57, 17, 33};
        constexpr int legacyWindows[] = {7, 7, 7, 7, 17, 33};
        const int window = (settings.processingVersion == ProcessingVersion::Legacy ? legacyWindows :
            settings.luminance ? lumaWindows : chromaWindows)[level - 1];
        for (int direction = 0; direction < 3; ++direction) {
            double* block = coefficients + (1 + scale * 3 + direction) * count;
            cv::Mat band(height, width, CV_32F), power;
            for (size_t i = 0; i < count; ++i) band.ptr<float>()[i] = float(block[i] / divisor);
            cv::boxFilter(band.mul(band), power, -1, {window, window});
            const float variance = std::pow(settings.sigma[scale * 3 + direction], 2);
            for (size_t i = 0; i < count; ++i) {
                const float value = band.ptr<float>()[i];
                const float threshold = settings.thresholdScale[scale] * variance /
                    std::sqrt(std::max(power.ptr<float>()[i] - variance, .05f * variance));
                const float magnitude = std::abs(value);
                float filtered = std::max(magnitude - threshold, 0.f);
                if (settings.processingVersion != ProcessingVersion::Legacy && !settings.luminance && level >= 2 && level <= 4) {
                    if (magnitude >= 2 * threshold) filtered = magnitude;
                    else if (magnitude > threshold) filtered = 2 * (magnitude - threshold);
                }
                block[i] = std::copysign(filtered, value) * divisor;
            }
        }
    }
    iswt2(transform, coefficients, result.data());
    std::free(coefficients); wt2_free(transform); wave_free(wave);
    return std::vector<float>(result.begin(), result.end());
}

static void waveletTests() {
    std::mt19937 random(42);
    std::normal_distribution<float> noise(0, .7f);
    for (auto version : {ProcessingVersion::Legacy})
    for (int depth : {4, 6}) for (bool shrink : {false, true}) for (bool luminance : {false, true}) {
        const int width = depth == 6 ? 320 : 192, height = depth == 6 ? 256 : 128;
        std::vector<float> input(width * height), result(input.size(), -999);
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
            input[y * width + x] = noise(random) + x * .001f + (x >= 97 ? 1.f : 0.f);
        input[0] = 25; input.back() = -20;
        WaveletFilterSettings settings;
        settings.depth = depth;
        settings.luminance = luminance;
        settings.processingVersion = version;
        std::fill(std::begin(settings.sigma), std::end(settings.sigma), .4f);
        std::fill(std::begin(settings.thresholdScale), std::end(settings.thresholdScale), shrink ? 1.5f : 0.f);
        assert(gpuWaveletFilter(input.data(), width, height, settings, result.data()));
        compare(waveletReference(input, width, height, settings), result, 5e-5f, 5e-5f, "db2 tiled filter");
        if (!shrink) compare(input, result, 5e-5f, 5e-5f, "db2 reconstruction");
        auto repeated = result;
        assert(gpuWaveletFilter(input.data(), width, height, settings, repeated.data()));
        assert(repeated == result);
        settings.processingVersion = static_cast<ProcessingVersion>(99);
        assert(!gpuWaveletFilter(input.data(), width, height, settings, repeated.data()));
        assert(repeated == result);
        settings.processingVersion = version;
        settings.depth = 7;
        assert(!gpuWaveletFilter(input.data(), width, height, settings, repeated.data()));
        assert(repeated == result);
    }
}

static void guidedTests() {
    std::mt19937 random(73);
    std::normal_distribution<float> noise(0, 2);
    for (const auto size : {cv::Size(1, 1), cv::Size(3, 7), cv::Size(193, 129), cv::Size(801, 797)}) {
        cv::Mat guide(size, CV_32FC3), source(size, CV_32FC2);
        for (int y = 0; y < size.height; ++y) for (int x = 0; x < size.width; ++x) {
            guide.at<cv::Vec3f>(y, x) = {float(x < size.width / 2 ? 30 : 70) + noise(random),
                12 + noise(random), -8 + noise(random)};
            source.at<cv::Vec2f>(y, x) = {guide.at<cv::Vec3f>(y, x)[1] + noise(random), noise(random)};
        }
        for (int radius : {4, 8}) for (float epsilon : {.05f, 64.f}) {
            cv::Mat reference;
            cv::ximgproc::guidedFilter(guide, source, reference, radius, epsilon);
            std::vector<float> output(source.total() * 2);
            assert(gpuGuidedFilter(guide.ptr<float>(), source.ptr<float>(), size.width, size.height,
                                     radius, epsilon, output.data()));
            compare(std::vector<float>(reference.ptr<float>(), reference.ptr<float>() + output.size()),
                    output, 0.003f, 0.0001f, "RGB-guide chroma filter");
        }
    }
}

static std::vector<float> pixels(const ImageData& image) {
    std::vector<float> result;
    for (const auto& p : image.pixels) { result.push_back(p.r); result.push_back(p.g); result.push_back(p.b); }
    return result;
}

static void denoiserTests() {
    ImageData image(597, 389);
    std::mt19937 random(93);
    std::normal_distribution<float> noise(0, .014f);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const float level = x < 280 ? .18f : .4f;
        image.at(x, y) = {level + noise(random), level + noise(random), level + noise(random)};
    }
    for (auto version : {ProcessingVersion::Legacy})
    for (WaveletDenoiseOptions settings : {WaveletDenoiseOptions{true, 60, 0, 0},
         WaveletDenoiseOptions{true, 0, 70, 100}, WaveletDenoiseOptions{true, 100, 100, 0},
         WaveletDenoiseOptions{true, 10, 72, 100}, WaveletDenoiseOptions{true, 10, 0, 0}}) {
        settings.processingVersion = version;
        auto cpu = image, gpu = image;
        WaveletDenoiseDiagnostics diagnostics;
        assert(applyWaveletDenoise(cpu, settings) == ErrorCode::Success);
        assert(applyWaveletDenoise(gpu, settings, &diagnostics, GpuMode::Force) == ErrorCode::Success);
        assert(diagnostics.applied && diagnostics.gpuUsed);
        compare(pixels(cpu), pixels(gpu), 5e-5f, 5e-5f, "complete wavelet denoiser");
    }
    for (int mode : {1, 2}) {
        auto cpu = image, gpu = image;
        ChromaDenoiseDiagnostics diagnostics;
        assert(applyChromaDenoise(cpu, mode) == ErrorCode::Success);
        assert(applyChromaDenoise(gpu, mode, &diagnostics, GpuMode::Force) == ErrorCode::Success);
        assert(diagnostics.applied && diagnostics.gpuUsed);
        compare(pixels(cpu), pixels(gpu), .0002f, .0002f, "complete chroma denoiser");
    }
    auto colored = image;
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const float texture = x > 96 && x < 500 && y > 96 && y < 300 ?
            .04f * std::sin(.3f * x) * std::cos(.2f * y) : 0;
        const float edge = x > 350 ? .025f : -.025f;
        auto& pixel = colored.at(x, y);
        pixel.r += texture + edge; pixel.g -= .5f * texture; pixel.b -= .5f * texture + edge;
    }
    for (WaveletDenoiseOptions settings : {WaveletDenoiseOptions{true, 10, 72, 100},
         WaveletDenoiseOptions{true, 0, 46, 50}, WaveletDenoiseOptions{true, 0, 72, 0}}) {
        settings.processingVersion = ProcessingVersion::Legacy;
        auto cpu = colored, gpu = colored;
        WaveletDenoiseDiagnostics diagnostics;
        assert(applyWaveletDenoise(cpu, settings) == ErrorCode::Success);
        assert(applyWaveletDenoise(gpu, settings, &diagnostics, GpuMode::Force) == ErrorCode::Success);
        assert(diagnostics.applied && diagnostics.gpuUsed);
        compare(pixels(cpu), pixels(gpu), 5e-5f, 5e-5f, "colored wavelet denoiser");
    }
    auto unchanged = image;
    assert(applyWaveletDenoise(unchanged, {false, 50, 50, 50}, nullptr, GpuMode::Force) == ErrorCode::Success);
    assert(applyChromaDenoise(unchanged, 0, nullptr, GpuMode::Force) == ErrorCode::Success);
    assert(pixels(unchanged) == pixels(image));
    ImageData small(1, 1); small.at(0, 0) = {0, .5f, 2};
    const auto original = pixels(small);
    assert(applyWaveletDenoise(small, {true, 100, 100, 100}, nullptr, GpuMode::Force) == ErrorCode::Success);
    assert(applyChromaDenoise(small, 2, nullptr, GpuMode::Force) == ErrorCode::Success);
    assert(pixels(small) == original);
}

static void captureSharpeningGpuTests() {
    const int width = 256, height = 192;
    std::vector<uint16_t> src(size_t(width) * height * 4u, 0u);
    std::mt19937 rng(2025);
    std::normal_distribution<double> n(0.0, 0.003);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double v = 0.18 + 0.14 * std::sin(x * 0.33 + y * 0.09) * std::cos(y * 0.27) +
                             ((x / 11 + y / 13) % 3 == 0 ? 0.18 : 0.0) + n(rng);
            const double rgb[3] = {v * 1.05, v, v * 0.85};
            for (int c = 0; c < 3; ++c) {
                src[(size_t(y) * width + x) * 4u + c] =
                    static_cast<uint16_t>(std::clamp(std::lround(rgb[c] * 65535.0), 0L, 65535L));
            }
        }
    }
    constexpr float kScale = 1.0f / 65535.0f;
    const float camToRgb[3][4] = {{kScale, 0, 0, 0}, {0, kScale, 0, 0}, {0, 0, kScale, 0}};
    for (float boost : {0.0f, 0.30f}) {
        auto cpuBuf = src, gpuBuf = src;
        CaptureSharpeningParams params;
        params.sigma = 0.85f;
        params.iterations = 3;
        params.cornerBoost = boost;
        CaptureSharpeningStats cpuStats{}, gpuStats{};
        assert(applyCaptureSharpening(reinterpret_cast<uint16_t (*)[4]>(cpuBuf.data()), width, height, 3,
                                      camToRgb, nullptr, params, &cpuStats) == ErrorCode::Success);
        assert(applyCaptureSharpening(reinterpret_cast<uint16_t (*)[4]>(gpuBuf.data()), width, height, 3,
                                      camToRgb, nullptr, params, &gpuStats, nullptr,
                                      &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success);
        assert(gpuStats.applied);
        int maxDiff16 = 0;
        for (size_t i = 0; i < cpuBuf.size(); ++i) {
            maxDiff16 = std::max(maxDiff16, std::abs(int(cpuBuf[i]) - int(gpuBuf[i])));
        }
        std::cout << "PASS GPU capture sharpening (boost=" << boost << ") maxDiff16=" << maxDiff16 << std::endl;
        assert(maxDiff16 <= 4);
    }
}

int main() {
#ifdef SONY2FUJI_ENABLE_D3D11
    if (!rawlabtest::nativeGpuAvailable()) {
        std::cout << "SKIP: native GPU unavailable; GPU filter verification not reached\n";
        return 77;
    }
#endif
    waveletTests();
    guidedTests();
    denoiserTests();
    captureSharpeningGpuTests();
#if defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    ImageData source(513, 257);
    for (size_t i = 0; i < source.pixels.size(); ++i) {
        const float value = float((i * 37 + i / 131) % 997) / 997;
        source.pixels[i] = {value, value * .7f, 1 - value};
    }
    for (const PhotoEffectsOptions options : {PhotoEffectsOptions{},
         PhotoEffectsOptions{-100, 0, -100, 0, 100, 0, 25, 50},
         PhotoEffectsOptions{100, 100, 100, 100, 0, 0, 25, 50},
         PhotoEffectsOptions{0, 50, 0, 50, 0, 100, 0, 0},
         PhotoEffectsOptions{-65, 35, -37, 60, 80, 100, 100, 100}}) {
        auto reference = source, gpu = source;
        applyPhotoEffects(reference, options);
        assert(gpuPhotoEffects(gpu, options));
        compare(pixels(reference), pixels(gpu), .0005f, .0001f, "source-pixel vignette/grain");
        auto repeated = source;
        assert(gpuPhotoEffects(repeated, options));
        assert(pixels(repeated) == pixels(gpu));
    }
    auto unchanged = source;
    auto invalid = PhotoEffectsOptions{}; invalid.grainAmount = 101;
    assert(!gpuPhotoEffects(unchanged, invalid));
    assert(pixels(unchanged) == pixels(source));
#endif
}
