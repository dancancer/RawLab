#include "pipeline/sdr/noise_aware_sharpen.h"
#include "backends/gpu/metal/metal_sharpen.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>
#import <Metal/Metal.h>

namespace {
std::atomic<int> readbacks{0}, failReadback{0}, injected{0}, position{0}, concurrentFailPeriod{0};
std::atomic<float> nonfinite{0.f};

void reset(int fail = 0) {
    readbacks.store(0, std::memory_order_relaxed);
    injected.store(0, std::memory_order_relaxed);
    failReadback.store(fail, std::memory_order_release);
    concurrentFailPeriod.store(0, std::memory_order_release);
}

bool identical(const sony2fuji::ImageData& a, const sony2fuji::ImageData& b) {
    return a.width == b.width && a.height == b.height &&
        std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(sony2fuji::RGB)) == 0;
}

void readbackFailure() {
    using namespace sony2fuji;
    constexpr int width = 13, height = 9, count = width * height;
    std::vector<float> rgb(3 * count, .5f), luma(count, .5f), residual(count, 0), noise(count, 0);
    std::vector<float> output(3 * count, -23.f);
    reset();
    assert(metalNoiseAwareSharpen(rgb.data(), luma.data(), residual.data(), noise.data(),
        width, height, 2, output.data()));
    assert(readbacks == 1 && injected == 0);
    for (float value : output) assert(value == .5f);

    for (int pos = 0; pos < 3; ++pos) {
        position.store(pos, std::memory_order_release);
        std::fill(output.begin(), output.end(), -23.f);
        const auto original = output;
        reset(1);
        assert(!metalNoiseAwareSharpen(rgb.data(), luma.data(), residual.data(), noise.data(),
            width, height, 2, output.data()));
        assert(readbacks.load() == 1 && injected.load() == 1);
        assert(std::memcmp(output.data(), original.data(), output.size() * sizeof(float)) == 0);
    }
}

void tiledFailure(const sony2fuji::ImageData& source, const sony2fuji::ImageData& cpu,
                  const sony2fuji::ImageData& metal, const sony2fuji::NoiseAwareSharpenDiagnostics& cpuInfo) {
    using namespace sony2fuji;
    auto image = source;
    NoiseAwareSharpenDiagnostics info{false, false, 7, 9};
    position.store(2, std::memory_order_release);
    reset(2);
    assert(applyNoiseAwareSharpen(image, 2, &info, GpuMode::Auto) == ErrorCode::Success);
    assert(readbacks.load() == 3 && injected.load() == 1 && info.applied && info.gpuUsed);
    assert(info.noiseSigmaMedian == cpuInfo.noiseSigmaMedian && info.noiseSigmaMax == cpuInfo.noiseSigmaMax);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const auto& expected = (x >= 768 && x < 1536 ? cpu : metal).at(x, y);
        assert(std::memcmp(&image.at(x, y), &expected, sizeof(RGB)) == 0);
    }

    image = source;
    info = {true, true, 7, 9};
    reset(2);
    assert(applyNoiseAwareSharpen(image, 2, &info, GpuMode::Force) == ErrorCode::ProcessingError);
    assert(readbacks.load() == 2 && injected.load() == 1 && identical(image, source));
    assert(!info.applied && !info.gpuUsed && info.noiseSigmaMedian == 0 && info.noiseSigmaMax == 0);
    reset();
    assert(applyNoiseAwareSharpen(image, 2, &info, GpuMode::Force) == ErrorCode::Success);
    assert(readbacks.load() == 3 && injected.load() == 0 && info.applied && info.gpuUsed && identical(image, metal));
    assert(info.noiseSigmaMedian == cpuInfo.noiseSigmaMedian && info.noiseSigmaMax == cpuInfo.noiseSigmaMax);
}

struct SharpenFixture {
    int width = 0;
    int height = 0;
    std::vector<float> rgb;
    std::vector<float> luma;
    std::vector<float> residual;
    std::vector<float> noise;
    std::vector<float> reference;
};

SharpenFixture makeSharpenFixture(int width, int height, float phase) {
    SharpenFixture f;
    f.width = width;
    f.height = height;
    const size_t count = size_t(width) * height;
    f.rgb.resize(3 * count);
    f.luma.resize(count);
    f.residual.resize(count);
    f.noise.resize(count, 1e-5f);
    f.reference.resize(3 * count, -23.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = size_t(y) * width + x;
            const float edge = 0.5f + 0.3f * std::erf((x - width * 0.5f + phase) / 1.41421356f);
            const float ripple = 0.02f * std::sin(float(x * 13 + y * 29) + phase);
            const float r = std::clamp(edge + ripple, 0.f, 1.f);
            const float g = std::clamp(edge * 0.9f + ripple, 0.f, 1.f);
            const float b = std::clamp(edge * 0.8f - ripple, 0.f, 1.f);
            f.rgb[3 * i] = r;
            f.rgb[3 * i + 1] = g;
            f.rgb[3 * i + 2] = b;
            const float yVal = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            f.luma[i] = yVal;
            f.residual[i] = ripple;
        }
    }
    reset();
    assert(sony2fuji::metalNoiseAwareSharpen(f.rgb.data(), f.luma.data(), f.residual.data(),
        f.noise.data(), width, height, 2.f, f.reference.data()));
    return f;
}

void concurrentMetalPoolStress() {
    using namespace sony2fuji;
    const std::vector<SharpenFixture> fixtures = {
        makeSharpenFixture(48, 36, 0.0f),
        makeSharpenFixture(73, 51, 1.5f),
        makeSharpenFixture(113, 67, -2.25f),
    };

    auto runPhase = [&](int failPeriod) {
        reset();
        position.store(1, std::memory_order_release);
        nonfinite.store(std::numeric_limits<float>::quiet_NaN(), std::memory_order_release);
        concurrentFailPeriod.store(failPeriod, std::memory_order_release);

        constexpr int kWorkers = 4;
        constexpr int kIterations = 24;
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        std::atomic<bool> done{false};
        std::atomic<int> successes{0};
        std::atomic<int> failures{0};

        std::vector<std::thread> workers;
        workers.reserve(kWorkers);
        for (int w = 0; w < kWorkers; ++w) {
            workers.emplace_back([&, w] {
                ready.fetch_add(1, std::memory_order_acq_rel);
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int iter = 0; iter < kIterations; ++iter) {
                    const auto& f = fixtures[size_t(w + iter) % fixtures.size()];
                    std::vector<float> output(f.reference.size(), -23.f);
                    const bool ok = metalNoiseAwareSharpen(
                        f.rgb.data(), f.luma.data(), f.residual.data(), f.noise.data(),
                        f.width, f.height, 2.f, output.data());
                    if (ok) {
                        assert(std::memcmp(output.data(), f.reference.data(),
                            output.size() * sizeof(float)) == 0);
                        successes.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        assert(failPeriod > 0);
                        for (float v : output) assert(v == -23.f);
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            });
        }
        std::thread releaser([&] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            while (!done.load(std::memory_order_acquire)) {
                metalReleaseIdleSharpenBuffers();
                std::this_thread::yield();
            }
        });

        while (ready.load(std::memory_order_acquire) < kWorkers) std::this_thread::yield();
        go.store(true, std::memory_order_release);
        for (auto& t : workers) t.join();
        done.store(true, std::memory_order_release);
        releaser.join();

        concurrentFailPeriod.store(0, std::memory_order_release);
        if (failPeriod == 0) {
            assert(successes.load() == kWorkers * kIterations && failures.load() == 0);
        } else {
            assert(successes.load() > 0 && failures.load() > 0 &&
                   failures.load() == injected.load() &&
                   successes.load() + failures.load() == kWorkers * kIterations);
        }
    };

    // Phase 1: concurrent normal returns + concurrent releaseIdle().
    runPhase(0);
    // Phase 2: concurrent normal + early-return non-finite failures + releaseIdle().
    runPhase(5);

    reset();
    for (const auto& f : fixtures) {
        std::vector<float> output(f.reference.size(), -23.f);
        assert(metalNoiseAwareSharpen(f.rgb.data(), f.luma.data(), f.residual.data(),
            f.noise.data(), f.width, f.height, 2.f, output.data()));
        assert(std::memcmp(output.data(), f.reference.data(), output.size() * sizeof(float)) == 0);
    }
    metalReleaseIdleSharpenBuffers();
}
}

// 仅独立测试目标启用；真实 command 完成后污染其读回缓冲，不替换 finite 检查。
namespace sony2fuji {
void testNoiseAwareSharpenReadback(float* values, size_t count) {
    const int n = readbacks.fetch_add(1, std::memory_order_relaxed) + 1;
    const int period = concurrentFailPeriod.load(std::memory_order_acquire);
    const int target = failReadback.load(std::memory_order_acquire);
    const bool shouldFail = period > 0 ? (n % period == 0) : (n == target);
    if (!shouldFail) return;
    injected.fetch_add(1, std::memory_order_relaxed);
    const int pos = position.load(std::memory_order_acquire);
    const size_t index = pos == 0 ? 0 : pos == 1 ? count / 2 : count - 1;
    values[index] = nonfinite.load(std::memory_order_acquire);
}
}

int main() {
    @autoreleasepool {
        if (!MTLCreateSystemDefaultDevice()) {
            std::cout << "SKIP: no Metal device\n";
            return 77;
        }
    }
    using namespace sony2fuji;
    ImageData source(1553, 65);
    for (int y = 0; y < source.height; ++y) for (int x = 0; x < source.width; ++x) {
        const float value = .5f + .3f * std::erf(((x % 192) - 96.f) / 1.41421356f) +
            .0005f * std::sin(float(x * 17 + y * 31));
        source.at(x, y) = RGB(value, value * .9f, value * .8f);
    }
    auto cpu = source, metal = source;
    NoiseAwareSharpenDiagnostics info, cpuInfo;
    assert(applyNoiseAwareSharpen(cpu, 2, &cpuInfo) == ErrorCode::Success);
    assert(cpuInfo.noiseSigmaMedian > 0 && std::isfinite(cpuInfo.noiseSigmaMax) &&
        cpuInfo.noiseSigmaMax >= cpuInfo.noiseSigmaMedian);
    assert(!identical(cpu, source));
    reset();
    assert(applyNoiseAwareSharpen(metal, 2, &info, GpuMode::Force) == ErrorCode::Success);
    assert(readbacks.load() == 3 && injected.load() == 0 && info.applied && info.gpuUsed);
    for (const float value : {std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity()}) {
        nonfinite.store(value, std::memory_order_release);
        readbackFailure();
        tiledFailure(source, cpu, metal, cpuInfo);
    }
    concurrentMetalPoolStress();
    std::cout << "Metal NaN/+Inf/-Inf: 9 direct readback rejections, 3 Auto mixed fallbacks, "
                 "3 Force atomic failures, 3 recoveries, and concurrent pool stress passed\n";
}
