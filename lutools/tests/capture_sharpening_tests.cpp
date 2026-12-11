// v4 捕获锐化阶段的单元测试：合成相机 RGB（单位矩阵相机），检查锐化幅度、过冲、噪声、旁路、
// 过曝保护、条带与线程无关性和取消语义。整条 v4 解码链路上的门禁在 raw_frontend_quality 中。
#include "core/capture_sharpening.h"
#include "core/cpu_executor.h"
#include "core/processing_cancellation.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sony2fuji;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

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
    double normal() {
        if (hasSpare_) { hasSpare_ = false; return spare_; }
        const double radius = std::sqrt(-2 * std::log(1 - uniform()));
        const double angle = 2 * 3.14159265358979323846 * uniform();
        spare_ = radius * std::sin(angle);
        hasSpare_ = true;
        return radius * std::cos(angle);
    }
private:
    uint64_t state_;
    double spare_ = 0;
    bool hasSpare_ = false;
};

struct Image {
    int width = 0, height = 0;
    std::vector<uint16_t> data;  // 4 samples per pixel, LibRaw layout
    Image(int w, int h) : width(w), height(h), data(size_t(w) * h * 4, 0) {}
    uint16_t (*pixels())[4] { return reinterpret_cast<uint16_t (*)[4]>(data.data()); }
    uint16_t& at(int x, int y, int c) { return data[(size_t(y) * width + x) * 4 + c]; }
    uint16_t at(int x, int y, int c) const { return data[(size_t(y) * width + x) * 4 + c]; }
    void setLinear(int x, int y, double r, double g, double b) {
        const double v[3] = {r, g, b};
        for (int c = 0; c < 3; ++c) at(x, y, c) = uint16_t(std::clamp(std::lround(v[c] * 65535.0), 0L, 65535L));
    }
};

// 单位矩阵相机：camera/65535 即线性 sRGB。
constexpr float kScale = 1.f / 65535.f;
const float kIdentity[3][4] = {{kScale, 0, 0, 0}, {0, kScale, 0, 0}, {0, 0, kScale, 0}};

double luminance(const Image& image, int x, int y) {
    return (.2126 * image.at(x, y, 0) + .7152 * image.at(x, y, 1) + .0722 * image.at(x, y, 2)) / 65535.0;
}

// 斜边：5°，线性 0.05 → 0.5，高斯模糊 sigma（像素），可选独立读出噪声。
Image slantedEdge(double sigma, double noise, uint64_t seed) {
    Image image(384, 384);
    FixtureNoise random(seed);
    const double angle = 5 * 3.14159265358979323846 / 180, nx = std::cos(angle), ny = -std::sin(angle);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        double v = 0;
        for (int sy = 0; sy < 4; ++sy) for (int sx = 0; sx < 4; ++sx) {
            const double d = (x + (sx + .5) / 4 - 192.3) * nx + (y + (sy + .5) / 4 - 191.7) * ny;
            v += .5 * std::erfc(-d / (sigma * std::sqrt(2.0)));
        }
        v = .05 + .45 * v / 16;
        image.setLinear(x, y, v + noise * random.normal(), v + noise * random.normal(), v + noise * random.normal());
    }
    return image;
}

struct EdgeMetrics { double mtf50 = 0, overshoot = 0, undershoot = 0; };

// 与存档 wp2metrics.py 相同：0.25 像素分箱的 ESF，汉明窗 LSF，零填充到 4096 的 DFT。
EdgeMetrics edgeMetrics(const Image& image) {
    const double angle = 5 * 3.14159265358979323846 / 180, nx = std::cos(angle), ny = -std::sin(angle);
    constexpr double step = .25;
    constexpr int bins = 128;  // [-16, 16)
    std::vector<double> sum(bins, 0), count(bins, 0);
    for (int y = 65; y < image.height - 64; ++y) for (int x = 65; x < image.width - 64; ++x) {
        const double d = (x + .5 - 192.3) * nx + (y + .5 - 191.7) * ny;
        if (std::abs(d) >= 16) continue;
        const int bin = int(std::floor((d + 16) / step));
        sum[bin] += luminance(image, x, y);
        count[bin] += 1;
    }
    std::vector<double> esf(bins), centers(bins);
    for (int i = 0; i < bins; ++i) {
        centers[i] = -16 + step * (i + .5);
        esf[i] = count[i] > 0 ? sum[i] / count[i] : NAN;
    }
    for (int i = 0; i < bins; ++i) if (std::isnan(esf[i])) {
        int lo = i, hi = i;
        while (lo >= 0 && std::isnan(esf[lo])) --lo;
        while (hi < bins && std::isnan(esf[hi])) ++hi;
        esf[i] = lo < 0 ? esf[hi] : hi >= bins ? esf[lo] : esf[lo] + (esf[hi] - esf[lo]) * (i - lo) / double(hi - lo);
    }
    double low = 0, high = 0, nLow = 0, nHigh = 0;
    for (int i = 0; i < bins; ++i) {
        if (centers[i] > -12 && centers[i] < -6) { low += esf[i]; ++nLow; }
        if (centers[i] > 6 && centers[i] < 12) { high += esf[i]; ++nHigh; }
    }
    low /= nLow;
    high /= nHigh;
    const double span = high - low;
    double peak = -1e9, trough = 1e9;
    for (int i = 0; i < bins; ++i) {
        if (centers[i] >= 0 && centers[i] <= 6) peak = std::max(peak, esf[i]);
        if (centers[i] >= -6 && centers[i] <= 0) trough = std::min(trough, esf[i]);
    }
    EdgeMetrics m;
    m.overshoot = (peak - high) / span * 100;
    m.undershoot = (low - trough) / span * 100;
    std::vector<double> lsf(bins - 1);
    for (int i = 0; i + 1 < bins; ++i) {
        const double window = .54 - .46 * std::cos(2 * 3.14159265358979323846 * i / (bins - 2));
        lsf[i] = (esf[i + 1] - esf[i]) * window;
    }
    auto mtf = [&](double frequency) {
        double re = 0, im = 0;
        for (size_t i = 0; i < lsf.size(); ++i) {
            const double phase = -2 * 3.14159265358979323846 * frequency * step * double(i);
            re += lsf[i] * std::cos(phase);
            im += lsf[i] * std::sin(phase);
        }
        return std::hypot(re, im);
    };
    const double dc = mtf(0);
    const double df = 1.0 / (4096 * step);
    double previous = 1;
    for (int k = 1; k * df <= 2; ++k) {
        const double value = mtf(k * df) / dc;
        if (value < .5) {
            m.mtf50 = (k - 1) * df + (.5 - previous) * df / (value - previous);
            break;
        }
        previous = value;
    }
    return m;
}

CaptureSharpeningStats run(Image& image, const CaptureClipMask* clip = nullptr, CaptureSharpeningParams params = {}) {
    CaptureSharpeningStats stats;
    const auto status = applyCaptureSharpening(image.pixels(), image.width, image.height, 3, kIdentity, clip, params, &stats);
    require(status == ErrorCode::Success, "capture sharpening failed");
    return stats;
}

void edgeGetsSharperWithoutOvershoot() {
    // 光学 σ0.5 加去马赛克软化，合计约 σ1.0；端到端 AAHD 门禁见 raw_frontend_quality。
    const Image before = slantedEdge(1.0, .0015, 11);
    Image after = before;
    const auto stats = run(after);
    require(stats.applied, "edge image must be sharpened");
    const auto a = edgeMetrics(before), b = edgeMetrics(after);
    const double gain = b.mtf50 / a.mtf50 - 1;
    std::cout << "edge MTF50 " << a.mtf50 << " -> " << b.mtf50 << " (+" << gain * 100 << " %), overshoot "
              << b.overshoot << " %, undershoot " << b.undershoot << " %\n";
    require(gain >= .15, "MTF50 gain below 15 %");
    require(b.overshoot <= 5 && b.undershoot <= 5, "overshoot or undershoot above 5 %");
}

void flatNoiseIsNotAmplified() {
    // ISO 6400 量级：0.18 处相对标准差约 9 %，三个平坦灰阶带。
    Image image(768, 384);
    FixtureNoise random(23);
    const double a = .0015, b = 2e-5;
    const double levels[3] = {.05, .18, .5};
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const double mean = levels[x / 256];
        const double sigma = std::sqrt(a * mean + b);
        image.setLinear(x, y, mean + sigma * random.normal(), mean + sigma * random.normal(), mean + sigma * random.normal());
    }
    Image after = image;
    const auto stats = run(after);
    for (int band = 0; band < 3; ++band) {
        double s0 = 0, s1 = 0, q0 = 0, q1 = 0, n = 0;
        for (int y = 32; y < image.height - 32; ++y) for (int x = band * 256 + 32; x < band * 256 + 224; ++x) {
            const double l0 = luminance(image, x, y), l1 = luminance(after, x, y);
            s0 += l0; q0 += l0 * l0; s1 += l1; q1 += l1 * l1; n += 1;
        }
        const double sd0 = std::sqrt(q0 / n - (s0 / n) * (s0 / n)), sd1 = std::sqrt(q1 / n - (s1 / n) * (s1 / n));
        std::cout << "flat " << levels[band] << ": luma std " << sd0 << " -> " << sd1 << " (" << (sd1 / sd0 - 1) * 100
                  << " %), noise tiles " << stats.noiseTiles << "\n";
        require(sd1 <= sd0 * 1.10, "flat-area luma noise grew by more than 10 %");
    }
}

void disabledAndFlatAreIdentity() {
    const Image source = slantedEdge(1.0, .0015, 12);
    Image disabled = source;
    CaptureSharpeningParams off;
    off.iterations = 0;
    const auto stats = run(disabled, nullptr, off);
    require(!stats.applied && disabled.data == source.data, "zero iterations must leave the image byte-identical");

    Image flat(256, 256);
    for (int y = 0; y < flat.height; ++y) for (int x = 0; x < flat.width; ++x) flat.setLinear(x, y, .2, .18, .15);
    const Image flatSource = flat;
    run(flat);
    require(flat.data == flatSource.data, "a noise-free flat image must stay byte-identical");
}

void outputStaysInRange() {
    Image image(256, 256);
    FixtureNoise random(31);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const bool bright = ((x / 3) + (y / 5)) % 2 == 0;
        const double v = bright ? .995 + .004 * random.uniform() : .002 * random.uniform();
        image.setLinear(x, y, v, v, v);
    }
    const Image source = image;
    run(image);
    for (size_t i = 0; i < image.data.size(); ++i) {
        // uint16 不会是负数或非有限值；检查没有发生溢出回绕：亮像素不能变成接近 0 的值。
        if (source.data[i] > 60000) require(image.data[i] > 30000, "bright sample wrapped around");
    }
}

void clippedNeighbourhoodIsUntouched() {
    Image image(320, 256);
    FixtureNoise random(41);
    CaptureClipMask clip;
    clip.reset(image.width, image.height);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const double dx = x - 160.0, dy = y - 128.0;
        if (dx * dx + dy * dy < 40 * 40) {
            image.setLinear(x, y, 1, 1, 1);
            clip.set(x, y);
        } else {
            const double v = .2 + .15 * std::sin(x * .7) * std::cos(y * .45) + .002 * random.normal();
            image.setLinear(x, y, v, v * .9, v * 1.1);
        }
    }
    const Image source = image;
    const auto stats = run(image, &clip);
    require(stats.applied && stats.clippedPixels > 0, "the stage must run and see the clipped pixels");
    size_t guarded = 0, changedOutside = 0;
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        bool near = false;
        for (int dy = -3; dy <= 3 && !near; ++dy) for (int dx = -3; dx <= 3 && !near; ++dx) {
            const int xx = x + dx, yy = y + dy;
            near = dx * dx + dy * dy <= 9 && xx >= 0 && yy >= 0 && xx < image.width && yy < image.height && clip.test(xx, yy);
        }
        const bool same = std::memcmp(&image.data[(size_t(y) * image.width + x) * 4], &source.data[(size_t(y) * image.width + x) * 4], 8) == 0;
        if (near) {
            ++guarded;
            require(same, "pixel within 3 px of a clipped sample changed at " + std::to_string(x) + "," + std::to_string(y));
        } else if (!same) {
            ++changedOutside;
        }
    }
    require(guarded > 5000 && changedOutside > 10000, "guard must be local: texture away from the highlight is sharpened");
}

Image texture(int width, int height, uint64_t seed) {
    Image image(width, height);
    FixtureNoise random(seed);
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const double v = .15 + .1 * std::sin(x * .31 + y * .07) * std::cos(y * .23) + ((x / 9 + y / 13) % 3 == 0 ? .2 : 0) +
                         .004 * random.normal();
        image.setLinear(x, y, v * 1.1, v, v * .8);
    }
    return image;
}

void bandsAndThreadsDoNotChangePixels() {
    const Image source = texture(301, 233, 51);
    CaptureClipMask clip;
    clip.reset(source.width, source.height);
    for (int y = 100; y < 110; ++y) for (int x = 40; x < 60; ++x) clip.set(x, y);
    Image full = source;
    CaptureSharpeningParams params;
    params.bandRows = 4096;
    const auto stats = run(full, &clip, params);
    require(stats.bands == 1, "full-height band");
    for (const int rows : {1, 7}) {
        Image banded = source;
        params.bandRows = rows;
        const auto s = run(banded, &clip, params);
        require(s.bands == (source.height + rows - 1) / rows, "band count");
        require(banded.data == full.data, "band size " + std::to_string(rows) + " changed pixels");
    }
    Image single = source;
    {
        CpuExecutor::ScopedMaxThreads one(1);
        params.bandRows = 16;
        run(single, &clip, params);
    }
    Image multi = source;
    {
        CpuExecutor::ScopedMaxThreads many(8);
        run(multi, &clip, params);
    }
    require(single.data == full.data && multi.data == full.data, "thread count changed pixels");
}

struct CountingCancel {
    int calls = 0;
    int cancelAt = 0;  // 0: never
    static int32_t callback(void* context) {
        auto* self = static_cast<CountingCancel*>(context);
        ++self->calls;
        return self->cancelAt > 0 && self->calls >= self->cancelAt ? 1 : 0;
    }
};

void cancellationLeavesUntouchedOrComplete() {
    CpuExecutor::ScopedMaxThreads one(1);
    const Image source = texture(200, 300, 61);
    CaptureSharpeningParams params;
    params.bandRows = 64;
    Image processed = source;
    CountingCancel counter;
    {
        ProcessingCancellationScope scope({&CountingCancel::callback, &counter});
        run(processed, nullptr, params);
    }
    const int total = counter.calls;
    require(total > 3 && processed.data != source.data, "reference run polls cancellation and changes pixels");
    for (const int at : {1, total / 4, total / 2, total}) {
        Image image = source;
        CountingCancel cancel;
        cancel.cancelAt = at;
        bool thrown = false;
        try {
            ProcessingCancellationScope scope({&CountingCancel::callback, &cancel});
            CaptureSharpeningStats stats;
            applyCaptureSharpening(image.pixels(), image.width, image.height, 3, kIdentity, nullptr, params, &stats);
        } catch (const ProcessingCancelled&) {
            thrown = true;
        }
        require(thrown, "cancellation must throw ProcessingCancelled (at " + std::to_string(at) + ")");
        require(image.data == source.data || image.data == processed.data,
                "cancelled image must be untouched or fully processed (at " + std::to_string(at) + ")");
        if (at == 1) require(image.data == source.data, "early cancellation leaves the input untouched");
        if (at == total) require(image.data == processed.data, "late cancellation keeps the complete result");
    }
}

void rejectsInvalidInput() {
    Image image(8, 8);
    CaptureSharpeningStats stats;
    require(applyCaptureSharpening(image.pixels(), 8, 8, 4, kIdentity, nullptr, {}, &stats) == ErrorCode::InvalidFormat,
            "four-colour input is rejected");
    CaptureClipMask wrong;
    wrong.reset(7, 8);
    require(applyCaptureSharpening(image.pixels(), 8, 8, 3, kIdentity, &wrong, {}, &stats) == ErrorCode::InvalidFormat,
            "clip mask size must match");
    // 小于一个 64×64 噪声样块：没有噪声模型，跳过且不改像素。
    const Image source = image;
    require(applyCaptureSharpening(image.pixels(), 8, 8, 3, kIdentity, nullptr, {}, &stats) == ErrorCode::Success &&
            !stats.applied && image.data == source.data, "tiny image is skipped");
}

} // namespace

int main() {
    try {
        require(captureSharpeningAvailable(), "capture sharpening needs the noise-model build");
        edgeGetsSharperWithoutOvershoot();
        flatNoiseIsNotAmplified();
        disabledAndFlatAreIdentity();
        outputStaysInRange();
        clippedNeighbourhoodIsUntouched();
        bandsAndThreadsDoNotChangePixels();
        cancellationLeavesUntouchedOrComplete();
        rejectsInvalidInput();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    std::cout << "PASS: capture sharpening stage\n";
    return 0;
}
