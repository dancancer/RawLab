#include "codecs/raw/capture_sharpening.h"
#include "codecs/raw/capture_sharpening_psf.h"
#include "backends/gpu/common/denoise.h"
#include "base/cpu_executor.h"
#include "base/processing_cancellation.h"
#include "native_gpu_test_support.h"
#include "raw_frontend_quality_metrics.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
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
    std::vector<uint16_t> data;
    Image(int w, int h) : width(w), height(h), data(size_t(w) * h * 4, 0) {}
    uint16_t (*pixels())[4] { return reinterpret_cast<uint16_t (*)[4]>(data.data()); }
    const uint16_t (*pixels() const)[4] { return reinterpret_cast<const uint16_t (*)[4]>(data.data()); }
    uint16_t& at(int x, int y, int c) { return data[(size_t(y) * width + x) * 4 + c]; }
    uint16_t at(int x, int y, int c) const { return data[(size_t(y) * width + x) * 4 + c]; }
    void setLinear(int x, int y, double r, double g, double b) {
        const double v[3] = {r, g, b};
        for (int c = 0; c < 3; ++c) at(x, y, c) = uint16_t(std::clamp(std::lround(v[c] * 65535.0), 0L, 65535L));
    }
};

constexpr float kScale = 1.f / 65535.f;
const float kIdentity[3][4] = {{kScale, 0, 0, 0}, {0, kScale, 0, 0}, {0, 0, kScale, 0}};

double luminance(const Image& image, int x, int y) {
    return (.2126 * image.at(x, y, 0) + .7152 * image.at(x, y, 1) + .0722 * image.at(x, y, 2)) / 65535.0;
}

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

rawlab::quality::EdgeScore edgeMetrics(const Image& image) {
    ImageData linear(image.width, image.height);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x)
        linear.pixels[size_t(y) * image.width + x] =
            RGB(image.at(x, y, 0) / 65535.f, image.at(x, y, 1) / 65535.f, image.at(x, y, 2) / 65535.f);
    return rawlab::quality::edgeScore(linear, 5.0, 192.3, 191.7);
}

CaptureSharpeningStats run(Image& image, const CaptureClipMask* clip = nullptr, CaptureSharpeningParams params = {}) {
    CaptureSharpeningStats stats;
    const auto status = applyCaptureSharpening(image.pixels(), image.width, image.height, 3, kIdentity, clip, params, &stats);
    require(status == ErrorCode::Success, "capture sharpening failed");
    return stats;
}

void edgeGetsSharperWithoutOvershoot() {
    const Image before = slantedEdge(1.0, .0015, 11);
    Image after = before;
    const auto stats = run(after);
    require(stats.applied, "edge image must be sharpened");
    const auto a = edgeMetrics(before), b = edgeMetrics(after);
    const double gain = b.mtf50 / a.mtf50 - 1;
    std::cout << "edge MTF50 " << a.mtf50 << " -> " << b.mtf50 << " (+" << gain * 100 << " %), overshoot "
              << b.overshootPct << " %, undershoot " << b.undershootPct << " %\n";
    require(gain >= .15, "MTF50 gain below 15 %");
    require(b.overshootPct <= 5 && b.undershootPct <= 5, "overshoot or undershoot above 5 %");
}

void flatNoiseIsNotAmplified() {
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
        bool nearClip = false;
        for (int dy = -3; dy <= 3 && !nearClip; ++dy) for (int dx = -3; dx <= 3 && !nearClip; ++dx) {
            const int xx = x + dx, yy = y + dy;
            nearClip = dx * dx + dy * dy <= 9 && xx >= 0 && yy >= 0 && xx < image.width && yy < image.height && clip.test(xx, yy);
        }
        const bool same = std::memcmp(&image.data[(size_t(y) * image.width + x) * 4], &source.data[(size_t(y) * image.width + x) * 4], 8) == 0;
        if (nearClip) {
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
    Image image = texture(301, 233, 51);
    CaptureClipMask clip;
    clip.reset(image.width, image.height);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const double dx = x - 150.0, dy = y - 116.0;
        if (dx * dx + dy * dy >= 70 * 70) continue;
        image.setLinear(x, y, 1, 1, 1);
        clip.set(x, y);
    }
    const Image source = image;
    Image full = source;
    CaptureSharpeningParams params;
    params.bandRows = 4096;
    const auto stats = run(full, &clip, params);
    require(stats.bands == 1, "full-height band");
    require(stats.clippedPixels > 15000, "the clipped disk spans many bands");
    for (const int rows : {1, 7, 33, 50}) {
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

void bandsMatchAtLargestParameters() {
    Image image = texture(173, 151, 53);
    CaptureClipMask clip;
    clip.reset(image.width, image.height);
    for (int y = 0; y < image.height; ++y) for (int x = 0; x < image.width; ++x) {
        const double dx = x - 90.0, dy = y - 70.0;
        if (dx * dx + dy * dy >= 30 * 30) continue;
        image.setLinear(x, y, 1, 1, 1);
        clip.set(x, y);
    }
    const Image source = image;
    CaptureSharpeningParams params;
    params.sigma = 4;
    params.iterations = 10;
    params.clipGuardRadius = 16;
    params.bandRows = 4096;
    Image full = source;
    require(run(full, &clip, params).bands == 1, "largest parameters: full-height band");
    require(full.data != source.data, "largest parameters still sharpen");
    for (const int rows : {1, 17, 60}) {
        Image banded = source;
        params.bandRows = rows;
        run(banded, &clip, params);
        require(banded.data == full.data, "largest parameters: band size " + std::to_string(rows) + " changed pixels");
    }
}

struct CountingCancel {
    int calls = 0;
    int cancelAt = 0;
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
    const Image source = image;
    require(applyCaptureSharpening(image.pixels(), 8, 8, 3, kIdentity, nullptr, {}, &stats) == ErrorCode::Success &&
            !stats.applied && image.data == source.data, "tiny image is skipped");
    CaptureSharpeningParams badBoost;
    badBoost.cornerBoost = 0.75f;
    require(applyCaptureSharpening(image.pixels(), 8, 8, 3, kIdentity, nullptr, badBoost, &stats) == ErrorCode::InvalidFormat,
            "cornerBoost above 0.50 is rejected");
}

void configValidationAndResolution() {
    CaptureSharpeningConfig def{};
    require(def.isValid() && def.isLegacyV4Default() && !def.isLegacyV4SimpleOff(), "default config is valid v4 legacy");
    CaptureSharpeningConfig off = def;
    off.enabled = false;
    require(off.isValid() && !off.isLegacyV4Default() && off.isLegacyV4SimpleOff(), "simple off detected");
    require(resolveCaptureSharpeningParams(off, nullptr).iterations == 0, "disabled config resolves to 0 iterations");

    const auto legacyParams = resolveCaptureSharpeningParams(def, nullptr);
    require(std::abs(legacyParams.sigma - 0.80f) < 1e-6f && legacyParams.iterations == 3 &&
            legacyParams.maskLow == 2.0f && legacyParams.maskHigh == 4.0f &&
            legacyParams.rangeTolerance == 0.0f && legacyParams.cornerBoost == 0.0f,
            "v4 legacy resolves to exact v4 baseline");

    CaptureSharpeningConfig manual = def;
    manual.radiusMode = CaptureSharpeningRadiusMode::Manual;
    manual.radius = 1.15f;
    manual.thresholdMode = CaptureSharpeningThresholdMode::Manual;
    manual.threshold = 25.0f;
    manual.iterations = 5;
    manual.antiRinging = false;
    manual.cornerBoost = 0.30f;
    require(manual.isValid() && !manual.isLegacyV4Default() && manual != def, "manual config is valid and distinct");
    const auto mp = resolveCaptureSharpeningParams(manual, nullptr);
    require(std::abs(mp.sigma - 1.15f) < 1e-6f && mp.iterations == 5 &&
            std::abs(mp.rangeTolerance - 0.15f) < 1e-6f && std::abs(mp.cornerBoost - 0.30f) < 1e-6f,
            "manual config resolves expected params");

    CaptureSharpeningConfig bad = def;
    bad.radius = 0.30f;
    require(!bad.isValid(), "radius below 0.40 is invalid");
    bad = def; bad.radius = 1.60f;
    require(!bad.isValid(), "radius above 1.50 is invalid");
    bad = def; bad.threshold = -1.0f;
    require(!bad.isValid(), "negative threshold is invalid");
    bad = def; bad.iterations = 0;
    require(!bad.isValid(), "zero iterations in config is invalid");
    bad = def; bad.cornerBoost = 0.55f;
    require(!bad.isValid(), "cornerBoost above 0.50 is invalid");
    bad = def; bad.radius = std::numeric_limits<float>::quiet_NaN();
    require(!bad.isValid(), "NaN radius is invalid");
}

void thresholdMappingIsMonotonicAndAnchored() {
    float lo = 0, hi = 0;
    for (float t : {0.0f, 25.0f, 50.0f, 100.0f}) {
        mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Auto, t, lo, hi);
        require(lo == 2.0f && hi == 4.0f, "auto threshold must map to exact [2.0, 4.0]");
    }
    mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Manual, 0.0f, lo, hi);
    require(std::abs(lo - 0.35f) < 1e-5f && std::abs(hi - 1.15f) < 1e-5f, "threshold 0 anchor");
    mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Manual, 50.0f, lo, hi);
    require(lo == 2.0f && hi == 4.0f, "threshold 50 exact anchor");
    mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Manual, 100.0f, lo, hi);
    require(std::abs(lo - 5.0f) < 1e-5f && std::abs(hi - 9.0f) < 1e-5f, "threshold 100 anchor");

    float prevLo = -1.0f, prevHi = -1.0f;
    for (int t = 0; t <= 100; ++t) {
        mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Manual, float(t), lo, hi);
        require(lo > prevLo && hi > prevHi && hi > lo + 0.5f, "threshold mapping must be strictly monotonic with gap");
        prevLo = lo;
        prevHi = hi;
    }

    const Image src = texture(256, 256, 701);
    auto meanMaskFor = [&](float threshold) {
        Image copy = src;
        CaptureSharpeningParams p;
        mapCaptureSharpeningThreshold(CaptureSharpeningThresholdMode::Manual, threshold, p.maskLow, p.maskHigh);
        return run(copy, nullptr, p).meanMask;
    };
    const double m0 = meanMaskFor(0.0f), m50 = meanMaskFor(50.0f), m100 = meanMaskFor(100.0f);
    require(m0 > m50 && m50 > m100, "higher threshold must protect more pixels (lower meanMask)");
}

void psfEstimatorDiffractionImageDeterminismAndFallback() {
    // 1. Flat fallback -> 0.80 px when EXIF absent and no edges exist.
    Image flat(256, 256);
    for (int y = 0; y < flat.height; ++y) for (int x = 0; x < flat.width; ++x) flat.setLinear(x, y, .2, .2, .2);
    const auto flatNoise = estimateCaptureSharpeningNoise(flat.pixels(), flat.width, flat.height, kIdentity);
    const auto fallback = estimateCaptureSharpeningPsf(
        flat.pixels(), flat.width, flat.height, kIdentity, nullptr, flatNoise, {});
    require(fallback.source == CaptureSharpeningAutoSource::FallbackBaseline &&
            std::abs(fallback.sigma - 0.80f) < 1e-6f, "flat image with no EXIF falls back to 0.80");

    // 2. EXIF diffraction monotonicity: f/2.8 < f/8 < f/16 < f/22.
    const float apertures[4] = {2.8f, 8.0f, 16.0f, 22.0f};
    float sigmas[4]{};
    for (int i = 0; i < 4; ++i) {
        const auto est = estimateCaptureSharpeningPsf(
            flat.pixels(), flat.width, flat.height, kIdentity, nullptr, flatNoise, {apertures[i], 3.76f, false});
        require(est.source == CaptureSharpeningAutoSource::ExifDiffractionOnly, "flat + EXIF -> ExifDiffractionOnly");
        require(est.diffractionSigma > 0.0f, "diffraction sigma must be positive");
        sigmas[i] = est.sigma;
    }
    std::cout << "EXIF diffraction sigmas (3.76um): f/2.8=" << sigmas[0] << " f/8=" << sigmas[1]
              << " f/16=" << sigmas[2] << " f/22=" << sigmas[3] << "\n";
    require(sigmas[0] < sigmas[1] && sigmas[1] < sigmas[2] && sigmas[2] < sigmas[3],
            "diffraction sigma must strictly increase with f-number");
    const auto xtransEst = estimateCaptureSharpeningPsf(
        flat.pixels(), flat.width, flat.height, kIdentity, nullptr, flatNoise, {2.8f, 3.76f, true});
    require(xtransEst.sigma > sigmas[0], "X-Trans base sigma must exceed Bayer base sigma at wide aperture");

    // 3. Image-driven synthetic edge blur recovery at sigma=0.55, 0.80, 1.15 with aperture=0.
    const double trueSigmas[3] = {0.55, 0.80, 1.15};
    float recovered[3]{};
    for (int i = 0; i < 3; ++i) {
        Image edge = slantedEdge(trueSigmas[i], 0.0015, 71 + uint64_t(i));
        const auto n = estimateCaptureSharpeningNoise(edge.pixels(), edge.width, edge.height, kIdentity);
        const auto est = estimateCaptureSharpeningPsf(edge.pixels(), edge.width, edge.height, kIdentity, nullptr, n, {});
        require(est.source == CaptureSharpeningAutoSource::ImageOnly && est.sharpTiles >= 1,
                "slanted edge with aperture=0 must yield ImageOnly");
        recovered[i] = est.imageSigma;
        require(std::abs(est.imageSigma - float(trueSigmas[i])) <= 0.10f,
                "recovered imageSigma drifted more than 0.10 px from synthetic blur");
    }
    std::cout << "PSF image recovery (aperture=0): true {0.55, 0.80, 1.15} -> est {"
              << recovered[0] << ", " << recovered[1] << ", " << recovered[2] << "}\n";
    require(recovered[0] < recovered[1] && recovered[1] < recovered[2],
            "recovered imageSigma must order 0.55 < 0.80 < 1.15");

    // 4. Fusion behavior: soft image pulls above diffraction, sharp image obeys diffraction floor.
    {
        Image softEdge = slantedEdge(1.15, 0.0015, 73);
        const auto n = estimateCaptureSharpeningNoise(softEdge.pixels(), softEdge.width, softEdge.height, kIdentity);
        const auto fused = estimateCaptureSharpeningPsf(
            softEdge.pixels(), softEdge.width, softEdge.height, kIdentity, nullptr, n, {2.8f, 3.76f, false});
        require(fused.source == CaptureSharpeningAutoSource::ExifDiffractionAndImage, "fused source");
        require(fused.sigma > sigmas[0] + 0.10f && fused.sigma <= 1.50f,
                "soft optical edge must pull fused sigma above wide-open diffraction floor");
    }

    // 5. Thread-count determinism.
    Image tex = texture(512, 512, 79);
    const auto texNoise = estimateCaptureSharpeningNoise(tex.pixels(), tex.width, tex.height, kIdentity);
    CaptureSharpeningPsfEstimate est1, est8;
    {
        CpuExecutor::ScopedMaxThreads one(1);
        est1 = estimateCaptureSharpeningPsf(tex.pixels(), tex.width, tex.height, kIdentity, nullptr, texNoise, {5.6f, 4.3f, false});
    }
    {
        CpuExecutor::ScopedMaxThreads eight(8);
        est8 = estimateCaptureSharpeningPsf(tex.pixels(), tex.width, tex.height, kIdentity, nullptr, texNoise, {5.6f, 4.3f, false});
    }
    require(est1.sigma == est8.sigma && est1.imageSigma == est8.imageSigma &&
            est1.diffractionSigma == est8.diffractionSigma && est1.sharpTiles == est8.sharpTiles &&
            est1.source == est8.source, "PSF estimator must be bit-identical across thread counts");
}

void cornerBoostCenterUntouchedSoftCornersAndInvariance() {
    // 512x512 image: sharp central texture + soft edges in all four corners.
    Image src(512, 512);
    FixtureNoise random(83);
    const double cx = 255.5, cy = 255.5;
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            const double r = std::hypot(double(x) - cx, double(y) - cy);
            double v = 0.25;
            if (r < 75.0) {
                v = 0.20 + 0.18 * std::sin(double(x) * 0.45) * std::cos(double(y) * 0.37);
            } else if ((x < 120 || x >= 392) && (y < 120 || y >= 392)) {
                const double localX = x < 120 ? double(x) - 56.0 : double(x) - 455.0;
                const double localY = y < 120 ? double(y) - 56.0 : double(y) - 455.0;
                const double d = localX * 0.996 - localY * 0.087;
                v = 0.08 + 0.44 * 0.5 * std::erfc(-d / (1.30 * std::sqrt(2.0)));
            }
            const double n = 0.0015 * random.normal();
            src.setLinear(x, y, v + n, v + n, v + n);
        }
    }

    CaptureSharpeningParams baseParams;
    baseParams.sigma = 0.70f;
    baseParams.iterations = 4;
    baseParams.cornerBoost = 0.0f;
    CaptureSharpeningParams boostParams = baseParams;
    boostParams.cornerBoost = 0.45f;

    Image baseImg = src, boostImg = src;
    run(baseImg, nullptr, baseParams);
    run(boostImg, nullptr, boostParams);

    // Center inside r < 0.25*Rmax minus RL footprint (~55 px) must be bit-identical.
    size_t centerPixels = 0;
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            if (std::hypot(double(x) - cx, double(y) - cy) <= 50.0) {
                ++centerPixels;
                for (int c = 0; c < 3; ++c) {
                    require(baseImg.at(x, y, c) == boostImg.at(x, y, c),
                            "cornerBoost altered center pixel inside r < 0.25 Rmax");
                }
            }
        }
    }
    require(centerPixels > 7000, "center verification region populated");

    // Soft corners must gain strictly more edge gradient energy with cornerBoost > 0.
    auto cornerEdgeEnergy = [](const Image& img) {
        double energy = 0.0;
        for (int y = 20; y < 92; ++y) {
            for (int x = 44; x < 68; ++x) {
                const double gx = luminance(img, x + 1, y) - luminance(img, x, y);
                energy += gx * gx;
            }
        }
        return energy;
    };
    const double eSrc = cornerEdgeEnergy(src);
    const double eBase = cornerEdgeEnergy(baseImg);
    const double eBoost = cornerEdgeEnergy(boostImg);
    std::cout << "cornerBoost soft-corner edge energy: src=" << eSrc << " base=" << eBase << " boost=" << eBoost << "\n";
    require(eBase > eSrc && eBoost > eBase * 1.05, "cornerBoost must sharpen soft corners more than cornerBoost=0");

    // Band and thread invariance with cornerBoost > 0.
    Image tex = texture(301, 233, 89);
    CaptureClipMask clip;
    clip.reset(tex.width, tex.height);
    for (int y = 0; y < tex.height; ++y) for (int x = 0; x < tex.width; ++x) {
        if (std::hypot(double(x) - 150.0, double(y) - 116.0) < 40.0) {
            tex.setLinear(x, y, 1, 1, 1);
            clip.set(x, y);
        }
    }
    CaptureSharpeningParams invParams;
    invParams.sigma = 0.80f;
    invParams.cornerBoost = 0.40f;
    invParams.iterations = 4;
    invParams.bandRows = 4096;
    Image full = tex;
    require(run(full, &clip, invParams).bands == 1, "cornerBoost full band");
    for (int rows : {1, 13, 47}) {
        Image banded = tex;
        invParams.bandRows = rows;
        run(banded, &clip, invParams);
        require(banded.data == full.data, "cornerBoost band size " + std::to_string(rows) + " changed pixels");
    }
    Image t1 = tex, t8 = tex;
    invParams.bandRows = 24;
    { CpuExecutor::ScopedMaxThreads one(1); run(t1, &clip, invParams); }
    { CpuExecutor::ScopedMaxThreads eight(8); run(t8, &clip, invParams); }
    require(t1.data == full.data && t8.data == full.data, "cornerBoost thread count changed pixels");
}

void antiRingingToggleAffectsEdgeClamping() {
    const Image before = slantedEdge(1.0, 0.0015, 97);
    CaptureSharpeningConfig cfgOn{};
    cfgOn.radiusMode = CaptureSharpeningRadiusMode::Manual;
    cfgOn.radius = 1.05f;
    cfgOn.iterations = 6;
    cfgOn.antiRinging = true;
    CaptureSharpeningConfig cfgOff = cfgOn;
    cfgOff.antiRinging = false;

    const auto pOn = resolveCaptureSharpeningParams(cfgOn, nullptr);
    const auto pOff = resolveCaptureSharpeningParams(cfgOff, nullptr);
    require(pOn.rangeTolerance == 0.0f && std::abs(pOff.rangeTolerance - 0.15f) < 1e-6f,
            "antiRinging maps to rangeTolerance 0.0 vs 0.15");

    Image imgOn = before, imgOff = before;
    run(imgOn, nullptr, pOn);
    run(imgOff, nullptr, pOff);
    require(imgOn.data != imgOff.data, "antiRinging=false must allow stronger edge excursion than antiRinging=true");
    const auto mOn = edgeMetrics(imgOn), mOff = edgeMetrics(imgOff);
    std::cout << "antiRinging=true MTF50=" << mOn.mtf50 << " overshoot=" << mOn.overshootPct
              << "% vs antiRinging=false MTF50=" << mOff.mtf50 << " overshoot=" << mOff.overshootPct << "%\n";
    require(mOff.overshootPct >= mOn.overshootPct || mOff.mtf50 > mOn.mtf50,
            "relaxing anti-ringing must increase edge excursion or MTF50");
}

void maskPreviewHighlightsEdgesFlatsAndClipGuard() {
    Image img(320, 256);
    FixtureNoise random(101);
    CaptureClipMask clip;
    clip.reset(img.width, img.height);
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            const double dx = double(x) - 256.0, dy = double(y) - 128.0;
            if (dx * dx + dy * dy < 24.0 * 24.0) {
                img.setLinear(x, y, 1.0, 1.0, 1.0);
                clip.set(x, y);
            } else {
                const double edge = 0.5 * std::erfc(-(double(x) - 160.0) / (0.9 * std::sqrt(2.0)));
                const double base = (x < 120) ? 0.18 : (0.08 + 0.45 * edge);
                const double n = 0.002 * random.normal();
                img.setLinear(x, y, base + n, base + n, base + n);
            }
        }
    }

    const CaptureSharpeningParams params{};
    std::vector<uint8_t> fullRgba(size_t(img.width) * size_t(img.height) * 4u, 0);
    require(renderCaptureSharpeningMaskPreview(
                img.pixels(), img.width, img.height, 3, kIdentity, &clip, params, nullptr,
                0, 0, img.width, img.height, fullRgba.data()) == ErrorCode::Success,
            "full mask preview succeeded");

    auto pixelAt = [&](const std::vector<uint8_t>& buf, int strideW, int x, int y) {
        return buf.data() + (size_t(y) * size_t(strideW) + size_t(x)) * 4u;
    };

    const uint8_t* flatPx = pixelAt(fullRgba, img.width, 50, 128);
    require(flatPx[0] == flatPx[1] && flatPx[1] == flatPx[2] && flatPx[0] <= 25 && flatPx[3] == 255,
            "flat region must be dark neutral grayscale in mask preview");

    const uint8_t* edgePx = pixelAt(fullRgba, img.width, 160, 128);
    require(edgePx[0] == edgePx[1] && edgePx[1] == edgePx[2] && edgePx[0] >= 180 && edgePx[3] == 255,
            "sharp edge must be bright white in mask preview");

    const uint8_t* clipPx = pixelAt(fullRgba, img.width, 256, 128);
    require(clipPx[0] >= 225 && clipPx[1] >= 72 && clipPx[1] <= 88 &&
            clipPx[2] >= 64 && clipPx[2] <= 80 && clipPx[3] == 255,
            "clip-guarded highlight must show vivid coral-red (235,80,72)");

    // ROI mask preview must match full-frame mask preview byte-for-byte.
    const int rx = 120, ry = 64, rw = 180, rh = 128;
    std::vector<uint8_t> roiRgba(size_t(rw) * size_t(rh) * 4u, 0);
    require(renderCaptureSharpeningMaskPreview(
                img.pixels(), img.width, img.height, 3, kIdentity, &clip, params, nullptr,
                rx, ry, rw, rh, roiRgba.data()) == ErrorCode::Success,
            "ROI mask preview succeeded");
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const uint8_t* a = pixelAt(fullRgba, img.width, rx + x, ry + y);
            const uint8_t* b = pixelAt(roiRgba, rw, x, y);
            require(std::memcmp(a, b, 4) == 0, "ROI mask preview must match full preview byte-for-byte");
        }
    }

    require(renderCaptureSharpeningMaskPreview(
                img.pixels(), img.width, img.height, 3, kIdentity, &clip, params, nullptr,
                img.width, 0, 10, 10, roiRgba.data()) == ErrorCode::InvalidFormat,
            "out-of-bounds ROI rejected");
}

void simdMatchesScalarAndBenchmarks() {
    const Image src = texture(1024, 768, 107);
    CaptureClipMask clip;
    clip.reset(src.width, src.height);
    for (int y = 300; y < 380; ++y) for (int x = 450; x < 530; ++x) clip.set(x, y);
    const auto preNoise = estimateCaptureSharpeningNoise(src.pixels(), src.width, src.height, kIdentity);

    for (float boost : {0.0f, 0.30f}) {
        CaptureSharpeningParams scalarP;
        scalarP.sigma = 0.85f;
        scalarP.iterations = 3;
        scalarP.cornerBoost = boost;
        scalarP.useSimd = false;
        CaptureSharpeningParams simdP = scalarP;
        simdP.useSimd = true;

        std::vector<double> scalarMs, simdMs;
        Image ref = src, fast = src;
        constexpr int kRuns = 5;
        for (int r = 0; r < kRuns; ++r) {
            ref = src;
            const auto t0 = std::chrono::steady_clock::now();
            require(applyCaptureSharpening(ref.pixels(), ref.width, ref.height, 3, kIdentity, &clip, scalarP, nullptr, &preNoise) == ErrorCode::Success,
                    "scalar run");
            const auto t1 = std::chrono::steady_clock::now();
            scalarMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());

            fast = src;
            const auto t2 = std::chrono::steady_clock::now();
            require(applyCaptureSharpening(fast.pixels(), fast.width, fast.height, 3, kIdentity, &clip, simdP, nullptr, &preNoise) == ErrorCode::Success,
                    "simd run");
            const auto t3 = std::chrono::steady_clock::now();
            simdMs.push_back(std::chrono::duration<double, std::milli>(t3 - t2).count());
        }

        int maxDiff = 0;
        for (size_t i = 0; i < ref.data.size(); ++i) {
            maxDiff = std::max(maxDiff, std::abs(int(ref.data[i]) - int(fast.data[i])));
        }
        std::sort(scalarMs.begin(), scalarMs.end());
        std::sort(simdMs.begin(), simdMs.end());
        const double medScalar = scalarMs[kRuns / 2];
        const double medSimd = simdMs[kRuns / 2];
        std::cout << "SIMD vs scalar (1024x768, cornerBoost=" << boost << ", " << kRuns << " interleaved runs): "
                  << "scalar p50=" << medScalar << "ms [" << scalarMs.front() << ".." << scalarMs.back() << "], "
                  << "simd p50=" << medSimd << "ms [" << simdMs.front() << ".." << simdMs.back() << "], "
                  << "speedup=" << (medScalar / std::max(medSimd, 1e-6)) << "x, maxDiff=" << maxDiff << " DN\n";
        require(maxDiff <= 1, "SIMD vs scalar max diff exceeded 1 DN: " + std::to_string(maxDiff));
    }
}

uint8_t linear16ToSrgb8(uint16_t v) {
    const float lin = static_cast<float>(v) / 65535.0f;
    const float s = (lin <= 0.0031308f) ? (12.92f * lin) : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0L, 255L));
}

bool mockFailingGpuFn(const CaptureSharpeningGpuRequest&, CaptureSharpeningGpuResult* res, void*) {
    if (res) {
        *res = {};
        res->errorCode = ErrorCode::Unsupported;
    }
    return false;
}

void gpuFallbackAndForceSemantics() {
    const Image src = texture(256, 256, 131);
    Image cpuRef = src;
    const auto preNoise = estimateCaptureSharpeningNoise(src.pixels(), src.width, src.height, kIdentity);
    CaptureSharpeningParams params;
    require(applyCaptureSharpening(cpuRef.pixels(), cpuRef.width, cpuRef.height, 3, kIdentity, nullptr, params,
                                   nullptr, &preNoise) == ErrorCode::Success, "cpu ref");

    Image autoFallback = src;
    require(applyCaptureSharpening(autoFallback.pixels(), autoFallback.width, autoFallback.height, 3, kIdentity, nullptr,
                                   params, nullptr, &preNoise, &mockFailingGpuFn, nullptr, false) == ErrorCode::Success,
            "GPU_AUTO must fall back cleanly to CPU when GPU hook fails");
    require(autoFallback.data == cpuRef.data, "GPU_AUTO CPU fallback must match CPU reference bit-for-bit");

    Image forcedFail = src;
    require(applyCaptureSharpening(forcedFail.pixels(), forcedFail.width, forcedFail.height, 3, kIdentity, nullptr,
                                   params, nullptr, &preNoise, &mockFailingGpuFn, nullptr, true) == ErrorCode::Unsupported,
            "GPU_FORCE must return GPU error code cleanly when GPU hook fails");
    require(forcedFail.data == src.data, "GPU_FORCE failure must leave input pixels untouched");

    // Partial mid-band GPU mutation in Auto mode recovers losslessly from cleanPackedRgb3 and matches CPU bit-exactly.
    std::vector<uint16_t> packedClean;
    const uint16_t* cleanPtr = tryPackCaptureFallback(src.pixels(), src.width, src.height, packedClean);
    require(cleanPtr != nullptr && packedClean.size() == size_t(src.width) * size_t(src.height) * 3u,
            "tryPackCaptureFallback must pack 3-channel RGB16 snapshot");
    Image bandedCpuRef = src;
    CaptureSharpeningParams bandedParams = params;
    bandedParams.bandRows = 32;
    require(applyCaptureSharpening(bandedCpuRef.pixels(), bandedCpuRef.width, bandedCpuRef.height, 3, kIdentity, nullptr,
                                   bandedParams, nullptr, &preNoise) == ErrorCode::Success,
            "CPU reference for partial-mutation recovery");

    for (const ErrorCode injectedErr : {ErrorCode::OutOfMemory, ErrorCode::ProcessingError}) {
        struct PartialFailCtx { ErrorCode code; } failCtx{injectedErr};
        auto failingPartialBandGpu = [](const CaptureSharpeningGpuRequest& req, CaptureSharpeningGpuResult* res, void* ctx) -> bool {
            const int mutateRows = std::min(req.height, 32);
            for (int y = 0; y < mutateRows; ++y) {
                for (int x = 0; x < req.width; ++x) {
                    const size_t idx = size_t(y) * size_t(req.width) + size_t(x);
                    req.image[idx][0] = static_cast<uint16_t>(req.image[idx][0] ^ 0x5555u);
                    req.image[idx][1] = static_cast<uint16_t>(req.image[idx][1] ^ 0x2222u);
                    req.image[idx][2] = static_cast<uint16_t>(req.image[idx][2] ^ 0x1111u);
                }
            }
            if (res) {
                res->partialMutation = true;
                res->errorCode = static_cast<PartialFailCtx*>(ctx)->code;
            }
            return false;
        };

        Image autoRecovered = src;
        for (int y = 0; y < autoRecovered.height; ++y) {
            for (int x = 0; x < autoRecovered.width; ++x) autoRecovered.at(x, y, 3) = 43210;
        }
        Image cpuRefWithAlpha = bandedCpuRef;
        for (int y = 0; y < cpuRefWithAlpha.height; ++y) {
            for (int x = 0; x < cpuRefWithAlpha.width; ++x) cpuRefWithAlpha.at(x, y, 3) = 43210;
        }
        CaptureSharpeningStats recStats{};
        const ErrorCode recCode = applyCaptureSharpening(
            autoRecovered.pixels(), autoRecovered.width, autoRecovered.height, 3, kIdentity, nullptr,
            bandedParams, &recStats, &preNoise, failingPartialBandGpu, &failCtx, false, cleanPtr);
        require(recCode == ErrorCode::Success && recStats.applied,
                "Auto mode with cleanPackedRgb3 must recover to CPU after partial GPU mutation");
        require(autoRecovered.data == cpuRefWithAlpha.data,
                "Auto mode CPU fallback after partial GPU mutation must match clean CPU output bit-exactly");

        Image forcePartial = src;
        const ErrorCode forcePartialCode = applyCaptureSharpening(
            forcePartial.pixels(), forcePartial.width, forcePartial.height, 3, kIdentity, nullptr,
            bandedParams, nullptr, &preNoise, failingPartialBandGpu, &failCtx, true, cleanPtr);
        require(forcePartialCode == injectedErr,
                "GPU_FORCE must still fail with injected error even when cleanPackedRgb3 is provided");
    }
}

void gpuParityAndBenchmark() {
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
    if (!rawlabtest::nativeGpuAvailable()) {
        std::cout << "SKIP GPU capture sharpening parity/benchmark: native GPU unavailable\n";
        return;
    }

    // 1. Parity across cornerBoost {0.0, 0.30}, antiRinging {true, false}, and active CaptureClipMask.
    Image src = texture(320, 256, 149);
    CaptureClipMask clip;
    clip.reset(src.width, src.height);
    for (int y = 0; y < src.height; ++y) {
        for (int x = 0; x < src.width; ++x) {
            const double dx = double(x) - 160.0, dy = double(y) - 128.0;
            if (dx * dx + dy * dy < 36.0 * 36.0) {
                src.setLinear(x, y, 1.0, 1.0, 1.0);
                clip.set(x, y);
            }
        }
    }
    const auto preNoise = estimateCaptureSharpeningNoise(src.pixels(), src.width, src.height, kIdentity);

    for (float boost : {0.0f, 0.30f}) {
        for (bool antiRinging : {true, false}) {
            CaptureSharpeningParams params;
            params.sigma = 0.85f;
            params.iterations = 4;
            params.cornerBoost = boost;
            params.rangeTolerance = antiRinging ? 0.0f : 0.15f;

            Image cpuImg = src, gpuImg = src;
            CaptureSharpeningStats cpuStats{}, gpuStats{};
            require(applyCaptureSharpening(cpuImg.pixels(), cpuImg.width, cpuImg.height, 3, kIdentity, &clip,
                                           params, &cpuStats, &preNoise) == ErrorCode::Success, "cpu parity run");
            require(applyCaptureSharpening(gpuImg.pixels(), gpuImg.width, gpuImg.height, 3, kIdentity, &clip,
                                           params, &gpuStats, &preNoise, &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success,
                    "gpu parity run");
            require(gpuStats.applied && gpuStats.clippedPixels == cpuStats.clippedPixels,
                    "gpu stats applied and clippedPixels match cpu");
            require(std::abs(gpuStats.meanMask - cpuStats.meanMask) < 1e-4,
                    "gpu meanMask matches cpu within 1e-4");

            int maxDiff16 = 0;
            int maxDiffSrgb8 = 0;
            size_t guarded = 0;
            for (int y = 0; y < src.height; ++y) {
                for (int x = 0; x < src.width; ++x) {
                    bool nearClip = false;
                    for (int dy = -3; dy <= 3 && !nearClip; ++dy) {
                        for (int dx = -3; dx <= 3 && !nearClip; ++dx) {
                            const int xx = x + dx, yy = y + dy;
                            nearClip = dx * dx + dy * dy <= 9 && xx >= 0 && yy >= 0 &&
                                       xx < src.width && yy < src.height && clip.test(xx, yy);
                        }
                    }
                    for (int c = 0; c < 3; ++c) {
                        const uint16_t sVal = src.at(x, y, c);
                        const uint16_t cVal = cpuImg.at(x, y, c);
                        const uint16_t gVal = gpuImg.at(x, y, c);
                        if (nearClip) {
                            require(gVal == sVal, "GPU modified pixel inside 3 px clip-guard neighborhood");
                        }
                        maxDiff16 = std::max(maxDiff16, std::abs(int(cVal) - int(gVal)));
                        maxDiffSrgb8 = std::max(maxDiffSrgb8, std::abs(int(linear16ToSrgb8(cVal)) - int(linear16ToSrgb8(gVal))));
                    }
                    if (nearClip) ++guarded;
                }
            }
            std::cout << "GPU vs CPU parity (320x256, cornerBoost=" << boost
                      << ", antiRinging=" << (antiRinging ? "true" : "false")
                      << "): maxDiff16=" << maxDiff16 << " u16, maxDiffSrgb8=" << maxDiffSrgb8
                      << " DN, meanMaskDiff=" << std::abs(gpuStats.meanMask - cpuStats.meanMask)
                      << ", guardedPx=" << guarded << "\n";
            require(guarded > 4000, "clip-guard region populated");
            require(maxDiffSrgb8 <= 2 && maxDiff16 <= 4,
                    "GPU vs CPU diff exceeded tolerance (maxDiffSrgb8=" + std::to_string(maxDiffSrgb8) +
                    ", maxDiff16=" + std::to_string(maxDiff16) + ")");
        }
    }

    // 2. Multi-band consistency on GPU (single band vs 33 vs 64 rows).
    {
        CaptureSharpeningParams params;
        params.sigma = 0.85f;
        params.iterations = 4;
        params.cornerBoost = 0.30f;
        params.bandRows = 4096;
        Image fullGpu = src;
        CaptureSharpeningStats fullStats{};
        require(applyCaptureSharpening(fullGpu.pixels(), fullGpu.width, fullGpu.height, 3, kIdentity, &clip,
                                       params, &fullStats, &preNoise, &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success,
                "gpu full band");
        require(fullStats.bands == 1, "gpu full band count == 1");
        for (int rows : {33, 64}) {
            Image bandedGpu = src;
            params.bandRows = rows;
            CaptureSharpeningStats s{};
            require(applyCaptureSharpening(bandedGpu.pixels(), bandedGpu.width, bandedGpu.height, 3, kIdentity, &clip,
                                           params, &s, &preNoise, &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success,
                    "gpu banded run");
            require(s.bands == (src.height + rows - 1) / rows, "gpu band count matches requested bandRows");
            int maxBandDiff = 0;
            for (size_t i = 0; i < fullGpu.data.size(); ++i) {
                maxBandDiff = std::max(maxBandDiff, std::abs(int(fullGpu.data[i]) - int(bandedGpu.data[i])));
            }
            std::cout << "GPU multi-band consistency (bandRows=" << rows << ", bands=" << s.bands
                      << "): maxDiff16=" << maxBandDiff << " u16\n";
            require(maxBandDiff == 0, "GPU multi-band output drifted from single-band GPU output");
        }
    }

    // 3. Invalid GPU request rejection leaves input untouched and reports InvalidFormat.
    {
        CaptureSharpeningGpuRequest bad{};
        bad.image = src.pixels();
        bad.width = src.width;
        bad.height = src.height;
        bad.sigma = 0.0f;
        bad.iterations = 3;
        CaptureSharpeningGpuResult badRes{};
        require(!gpuCaptureSharpening(bad, &badRes), "invalid sigma rejected by gpuCaptureSharpening");
        require(badRes.errorCode == ErrorCode::InvalidFormat,
                "H-NEW-2: invalid GPU request must report ErrorCode::InvalidFormat");
    }

    // 3b. H-NEW-1 / H-NEW-2: Multi-band staging budget exhaustion must map to OutOfMemory,
    // cleanly fall back to CPU under Auto mode, and report OutOfMemory under Force mode.
    {
        struct ScopedEnv {
            const char* name;
            std::string prev;
            bool hadPrev = false;
            ScopedEnv(const char* n, const char* v) : name(n) {
                if (const char* cur = std::getenv(n)) {
                    hadPrev = true;
                    prev = cur;
                }
#ifdef _WIN32
                _putenv_s(n, v);
#else
                setenv(n, v, 1);
#endif
            }
            ~ScopedEnv() {
#ifdef _WIN32
                _putenv_s(name, hadPrev ? prev.c_str() : "");
#else
                if (hadPrev) setenv(name, prev.c_str(), 1);
                else unsetenv(name);
#endif
            }
        } simCap("SONY2FUJI_SIMULATED_VRAM_BYTES", "262144");

        Image forceImg = src;
        CaptureSharpeningParams oomParams;
        oomParams.sigma = 0.85f;
        oomParams.iterations = 3;
        oomParams.cornerBoost = 0.0f;
        oomParams.bandRows = 64;
        const ErrorCode forceCode = applyCaptureSharpening(
            forceImg.pixels(), src.width, src.height, 3, kIdentity, &clip, oomParams, nullptr, &preNoise,
            &gpuCaptureSharpening, nullptr, true);
        require(forceCode == ErrorCode::OutOfMemory,
                "H-NEW-1/H-NEW-2: Force GPU must report ErrorCode::OutOfMemory when multi-band staging exceeds budget");
        require(forceImg.data == src.data,
                "H-NEW-1: Failed multi-band GPU call must leave input image untouched");

        Image cpuRef = src;
        require(applyCaptureSharpening(
                    cpuRef.pixels(), src.width, src.height, 3, kIdentity, &clip, oomParams, nullptr, &preNoise) ==
                ErrorCode::Success,
                "H-NEW-1: CPU reference run");

        Image autoImg = src;
        CaptureSharpeningStats autoStats{};
        const ErrorCode autoCode = applyCaptureSharpening(
            autoImg.pixels(), src.width, src.height, 3, kIdentity, &clip, oomParams, &autoStats, &preNoise,
            &gpuCaptureSharpening, nullptr, false);
        require(autoCode == ErrorCode::Success && autoStats.applied && autoImg.data == cpuRef.data,
                "H-NEW-1: Auto GPU mode must fall back cleanly to CPU when GPU band exceeds budget");
    }

    // 3c. Large-frame multi-band GPU streaming: when full-frame staging exceeds budget (simVram/2)
    // but a single band comfortably fits in VRAM, Force GPU must stream in-place on GPU without OOM
    // and match single-band GPU output bit-exactly.
    {
        struct ScopedEnv {
            const char* name;
            std::string prev;
            bool hadPrev = false;
            ScopedEnv(const char* n, const char* v) : name(n) {
                if (const char* cur = std::getenv(n)) {
                    hadPrev = true;
                    prev = cur;
                }
#ifdef _WIN32
                _putenv_s(n, v);
#else
                setenv(n, v, 1);
#endif
            }
            ~ScopedEnv() {
#ifdef _WIN32
                _putenv_s(name, hadPrev ? prev.c_str() : "");
#else
                if (hadPrev) setenv(name, prev.c_str(), 1);
                else unsetenv(name);
#endif
            }
        };
        // 1024x1024: Metal staging=8 MiB, Compute staging=4 MiB; with simVram=4 MiB, simVram/2=2 MiB
        // rejects full-frame staging while a 64-row band + 2*32 halo = 128 rows fits easily (< 4 MiB).
        const int sw = 1024, sh = 1024;
        const Image streamSrc = texture(sw, sh, 271);
        CaptureClipMask streamClip;
        streamClip.reset(sw, sh);
        for (int y = 480; y < 520; ++y) {
            for (int x = 480; x < 520; ++x) streamClip.set(x, y);
        }
        const auto streamNoise = estimateCaptureSharpeningNoise(streamSrc.pixels(), sw, sh, kIdentity);

        CaptureSharpeningParams singleParams;
        singleParams.sigma = 0.85f;
        singleParams.iterations = 3;
        singleParams.cornerBoost = 0.25f;
        singleParams.bandRows = 2048;
        Image singleGpu = streamSrc;
        CaptureSharpeningStats singleStats{};
        require(applyCaptureSharpening(singleGpu.pixels(), sw, sh, 3, kIdentity, &streamClip,
                                       singleParams, &singleStats, &streamNoise,
                                       &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success,
                "streaming reference single-band GPU run");

        {
            // Band needs 1024 * (32 + 64) * 36 B = ~3.4 MiB on Metal (~2.6 MiB on Compute);
            // simVram=5 MiB keeps band budget >= 5 MiB while simVram/2 = 2.5 MiB < 4 MiB/8 MiB staging.
            ScopedEnv simCap("SONY2FUJI_SIMULATED_VRAM_BYTES", "5242880");
            CaptureSharpeningParams streamParams = singleParams;
            streamParams.bandRows = 32;
            Image streamedGpu = streamSrc;
            CaptureSharpeningStats streamStats{};
            const ErrorCode streamCode = applyCaptureSharpening(
                streamedGpu.pixels(), sw, sh, 3, kIdentity, &streamClip,
                streamParams, &streamStats, &streamNoise, &gpuCaptureSharpening, nullptr, true);
            require(streamCode == ErrorCode::Success && streamStats.applied && streamStats.bands > 1,
                    "Large-frame multi-band Force GPU must stream in-place instead of OOM when staging exceeds budget");
            int maxStreamDiff = 0;
            for (size_t i = 0; i < singleGpu.data.size(); ++i) {
                maxStreamDiff = std::max(maxStreamDiff, std::abs(int(singleGpu.data[i]) - int(streamedGpu.data[i])));
            }
            require(maxStreamDiff == 0,
                    "In-place streamed multi-band GPU output drifted from single-band GPU output (maxDiff=" +
                    std::to_string(maxStreamDiff) + ")");
        }

        // Also verify partialMutation prevents Auto-mode CPU double-sharpening on mid-loop GPU failure.
        {
            auto failingPartialGpu = [](const CaptureSharpeningGpuRequest& req, CaptureSharpeningGpuResult* res, void*) -> bool {
                req.image[0][0] = static_cast<uint16_t>(req.image[0][0] ^ 1u);
                if (res) {
                    res->partialMutation = true;
                    res->errorCode = ErrorCode::ProcessingError;
                }
                return false;
            };
            Image partialImg = streamSrc;
            const ErrorCode partialCode = applyCaptureSharpening(
                partialImg.pixels(), sw, sh, 3, kIdentity, &streamClip,
                singleParams, nullptr, &streamNoise, failingPartialGpu, nullptr, false);
            require(partialCode == ErrorCode::ProcessingError,
                    "Auto mode must not double-sharpen on CPU after partial GPU mutation");
        }
    }

    // 4. Live wall-clock benchmark: Metal/native GPU vs CPU Highway SIMD on 2048x1536 and 4096x3072.
    for (const auto [bw, bh] : std::vector<std::pair<int, int>>{{2048, 1536}, {4096, 3072}}) {
        const Image benchSrc = texture(bw, bh, 191 + uint64_t(bw));
        CaptureClipMask benchClip;
        benchClip.reset(bw, bh);
        for (int y = bh / 2 - 40; y < bh / 2 + 40; ++y) {
            for (int x = bw / 2 - 40; x < bw / 2 + 40; ++x) benchClip.set(x, y);
        }
        const auto benchNoise = estimateCaptureSharpeningNoise(benchSrc.pixels(), bw, bh, kIdentity);

        for (float boost : {0.0f, 0.30f}) {
            CaptureSharpeningParams p;
            p.sigma = 0.85f;
            p.iterations = 3;
            p.cornerBoost = boost;
            p.useSimd = true;

            // Warm-up 1 run each.
            Image warmCpu = benchSrc, warmGpu = benchSrc;
            require(applyCaptureSharpening(warmCpu.pixels(), bw, bh, 3, kIdentity, &benchClip, p, nullptr, &benchNoise) == ErrorCode::Success, "warm cpu");
            require(applyCaptureSharpening(warmGpu.pixels(), bw, bh, 3, kIdentity, &benchClip, p, nullptr, &benchNoise,
                                           &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success, "warm gpu");

            constexpr int kRuns = 5;
            std::vector<double> cpuMs, gpuMs;
            Image lastCpu = benchSrc, lastGpu = benchSrc;
            for (int r = 0; r < kRuns; ++r) {
                lastCpu = benchSrc;
                const auto t0 = std::chrono::steady_clock::now();
                require(applyCaptureSharpening(lastCpu.pixels(), bw, bh, 3, kIdentity, &benchClip, p, nullptr, &benchNoise) == ErrorCode::Success, "bench cpu");
                cpuMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());

                lastGpu = benchSrc;
                const auto t1 = std::chrono::steady_clock::now();
                require(applyCaptureSharpening(lastGpu.pixels(), bw, bh, 3, kIdentity, &benchClip, p, nullptr, &benchNoise,
                                               &gpuCaptureSharpening, nullptr, true) == ErrorCode::Success, "bench gpu");
                gpuMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count());
            }

            int maxDiff16 = 0, maxDiffSrgb8 = 0;
            for (size_t i = 0; i < lastCpu.data.size(); i += 4) {
                for (int c = 0; c < 3; ++c) {
                    const uint16_t a = lastCpu.data[i + c], b = lastGpu.data[i + c];
                    maxDiff16 = std::max(maxDiff16, std::abs(int(a) - int(b)));
                    maxDiffSrgb8 = std::max(maxDiffSrgb8, std::abs(int(linear16ToSrgb8(a)) - int(linear16ToSrgb8(b))));
                }
            }
            std::sort(cpuMs.begin(), cpuMs.end());
            std::sort(gpuMs.begin(), gpuMs.end());
            const double medCpu = cpuMs[kRuns / 2], medGpu = gpuMs[kRuns / 2];
            std::cout << "GPU vs CPU benchmark (" << bw << "x" << bh << ", cornerBoost=" << boost
                      << ", " << kRuns << " interleaved runs): CPU_SIMD p50=" << medCpu << "ms ["
                      << cpuMs.front() << ".." << cpuMs.back() << "], GPU p50=" << medGpu << "ms ["
                      << gpuMs.front() << ".." << gpuMs.back() << "], speedup="
                      << (medCpu / std::max(medGpu, 1e-6)) << "x, maxDiff16=" << maxDiff16
                      << " u16, maxDiffSrgb8=" << maxDiffSrgb8 << " DN\n";
            require(maxDiffSrgb8 <= 2 && maxDiff16 <= 4, "benchmark parity exceeded tolerance");
        }
    }
#else
    // H-NEW-2: When no GPU backend is enabled, Force GPU must report ErrorCode::Unsupported (not ProcessingError).
    {
        Image src = texture(128, 128, 149);
        const auto preNoise = estimateCaptureSharpeningNoise(src.pixels(), src.width, src.height, kIdentity);
        CaptureSharpeningParams params;
        params.sigma = 0.85f;
        params.iterations = 3;
        const ErrorCode code = applyCaptureSharpening(
            src.pixels(), src.width, src.height, 3, kIdentity, nullptr, params, nullptr, &preNoise,
            &gpuCaptureSharpening, nullptr, true);
        require(code == ErrorCode::Unsupported,
                "H-NEW-2: Force GPU without GPU backend must report ErrorCode::Unsupported");
    }
#endif
}

}

int main() {
    try {
        edgeGetsSharperWithoutOvershoot();
        flatNoiseIsNotAmplified();
        disabledAndFlatAreIdentity();
        outputStaysInRange();
        clippedNeighbourhoodIsUntouched();
        bandsAndThreadsDoNotChangePixels();
        bandsMatchAtLargestParameters();
        cancellationLeavesUntouchedOrComplete();
        rejectsInvalidInput();
        configValidationAndResolution();
        thresholdMappingIsMonotonicAndAnchored();
        psfEstimatorDiffractionImageDeterminismAndFallback();
        cornerBoostCenterUntouchedSoftCornersAndInvariance();
        antiRingingToggleAffectsEdgeClamping();
        maskPreviewHighlightsEdgesFlatsAndClipGuard();
        simdMatchesScalarAndBenchmarks();
        gpuFallbackAndForceSemantics();
        gpuParityAndBenchmark();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << "\n";
        return 1;
    }
    std::cout << "PASS: capture sharpening stage\n";
    return 0;
}
