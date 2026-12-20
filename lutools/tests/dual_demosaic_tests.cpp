#include "test_harness.h"
#include "raw_quality_scenes.h"
#include "raw_frontend_quality_metrics.h"
#include "base/cpu_executor.h"
#include "codecs/raw/dual_demosaic_weight.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/raw_processor_dual.h"
#include "codecs/raw/raw_processor_roi.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace sony2fuji;
namespace q = rawlab::quality;
namespace dd = sony2fuji::dual_demosaic;
using rawlab::test::require;
using rawlab::test::requirePass;
using Phase = detail::DualDemosaicTrace::Phase;

namespace {

struct TempFile {
    std::filesystem::path path;
    explicit TempFile(const std::string& name)
        : path(std::filesystem::temp_directory_path() / ("rawlab-dual-" + std::to_string(uintptr_t(this)) + "-" + name)) {}
    ~TempFile() { std::error_code ignored; std::filesystem::remove(path, ignored); }
};

bool identical(const ImageData& a, const ImageData& b) {
    return a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size() &&
        std::memcmp(a.pixels.data(), b.pixels.data(), a.pixels.size() * sizeof(RGB)) == 0;
}

bool samePixel(const RGB& a, const RGB& b) { return std::memcmp(&a, &b, sizeof(RGB)) == 0; }

bool sameParams(const dual_demosaic::NoiseParams& a, const dual_demosaic::NoiseParams& b) {
    const float fa[4] = {a.a, a.b, a.kPixel, a.kWindow}, fb[4] = {b.a, b.b, b.kPixel, b.kWindow};
    return std::memcmp(fa, fb, sizeof(fa)) == 0 && a.flatTiles == b.flatTiles &&
        a.calibrationTiles == b.calibrationTiles && a.constantFallback == b.constantFallback && a.available == b.available;
}

RAWProcessOptions options(BayerDemosaicMethod method = BayerDemosaicMethod::DualAAHDVNG) {
    RAWProcessOptions result;
    result.applyBaselineExposure = false;
    result.bayerDemosaic = method;
    return result;
}

ImageData process(RAWProcessor& processor, const RAWProcessOptions& opts) {
    ImageData image;
    require(processor.process(opts, image) == ErrorCode::Success, "RAWProcessor decodes the synthetic RAW");
    return image;
}

class TraceScope {
public:
    explicit TraceScope(detail::DualDemosaicTrace& trace) { detail::setDualDemosaicTrace(&trace); }
    ~TraceScope() { detail::setDualDemosaicTrace(nullptr); }
};

struct Traced {
    ImageData image;
    detail::DualDemosaicTrace::Decode dual;
    RAWDualDemosaicReport report;
};

Traced traced(RAWProcessor& processor, const RAWProcessOptions& opts) {
    detail::DualDemosaicTrace trace;
    trace.keepPixels = true;
    Traced result;
    {
        TraceScope scope(trace);
        result.image = process(processor, opts);
    }
    require(trace.decodes.size() == 1 && trace.decodes.back().blended, "one blended dual decode was traced");
    result.dual = trace.decodes.back();
    result.report = processor.getDualDemosaicReport();
    return result;
}


q::Scene mixedScene(int width, int height) {
    q::Scene scene = q::detail::blankScene("dual_mixed", width, height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            auto& pixel = scene.balanced[size_t(y) * size_t(width) + size_t(x)];
            if (x < width / 2) {
                const double v = y < 128 ? .05 : y < 256 ? .18 : .45;
                pixel = {v, v, v};
                continue;
            }
            const double s = std::sin(2 * q::kPi * x / 7.3) * std::cos(2 * q::kPi * y / 11.1);
            const double t = std::sin(2 * q::kPi * (x + 2 * y) / 23.0);
            const double v = .25 + .12 * s + .06 * t;
            pixel = {v * 1.15, v, v * (.8 + .2 * t)};
        }
    q::detail::requireBelowBlend(scene);
    return scene;
}

q::Scene withNoise(const q::Scene& clean, double sigmaAt018, double readSigma, uint64_t seed) {
    const double a = (sigmaAt018 * sigmaAt018 - readSigma * readSigma) / .18, b = readSigma * readSigma;
    q::DetRng rng(seed);
    q::Scene noisy = clean;
    for (int y = 0; y < clean.height; ++y)
        for (int x = 0; x < clean.width; ++x) {
            const size_t i = size_t(y) * size_t(clean.width) + size_t(x);
            const int c = q::cfaChannel(x, y);
            const double raw = clean.balanced[i][size_t(c)] * q::kAsShotNeutral[size_t(c)];
            noisy.balanced[i][size_t(c)] = std::clamp(raw + std::sqrt(a * raw + b) * rng.normal(), 0.0, 1.0) /
                q::kAsShotNeutral[size_t(c)];
        }
    return noisy;
}

std::vector<uint16_t> mosaic(const q::Scene& scene) { return q::mosaicRggb(scene, q::kAsShotNeutral); }

void writeScene(const TempFile& file, const std::vector<uint16_t>& cfa, int width, int height) {
    q::writeCfaDng(file.path, cfa, width, height);
}


double luma(const RGB& p) { return .2126 * p.r + .7152 * p.g + .0722 * p.b; }

double srgb(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x <= .0031308 ? 12.92 * x : 1.055 * std::pow(x, 1 / 2.4) - .055;
}

std::vector<uint8_t> texturedPixels(const ImageData& vng) {
    std::vector<double> levels;
    for (const auto& p : vng.pixels) levels.push_back(std::max(0.0, luma(p)));
    auto sorted = levels;
    std::nth_element(sorted.begin(), sorted.begin() + ptrdiff_t(sorted.size() * 99 / 100), sorted.end());
    const double gain = 1 / sorted[sorted.size() * 99 / 100];
    std::vector<double> display(levels.size());
    for (size_t i = 0; i < levels.size(); ++i) display[i] = srgb(levels[i] * gain);
    std::vector<uint8_t> textured(vng.pixels.size(), 0);
    for (int y = 16; y < vng.height - 16; ++y)
        for (int x = 16; x < vng.width - 16; ++x) {
            double sum = 0, squares = 0;
            for (int dy = -2; dy <= 2; ++dy)
                for (int dx = -2; dx <= 2; ++dx) {
                    const double v = display[size_t(y + dy) * size_t(vng.width) + size_t(x + dx)];
                    sum += v;
                    squares += v * v;
                }
            const double mean = sum / 25;
            textured[size_t(y) * size_t(vng.width) + size_t(x)] = std::sqrt(std::max(0.0, squares / 25 - mean * mean)) >= .03;
        }
    return textured;
}



dd::NoiseParams unitNoise(float variance) {
    dd::NoiseParams params;
    params.b = variance;
    params.kPixel = 1;
    params.kWindow = 1;
    params.available = true;
    return params;
}

struct LumaField {
    int width = 0, height = 0;
    std::vector<float> values;
    dd::LumaSource source() const {
        return [this](int y, int x0, int x1, float* out) {
            std::copy(values.begin() + ptrdiff_t(size_t(y) * width + x0), values.begin() + ptrdiff_t(size_t(y) * width + x1), out);
        };
    }
};

void bandsAreExact() {
    LumaField field{301, 217, {}};
    q::DetRng rng(911);
    for (int y = 0; y < field.height; ++y)
        for (int x = 0; x < field.width; ++x)
            field.values.push_back(float(.2 + .01 * rng.normal() + (x + .3 * y > 160 ? .15 : 0) + (x % 9 == 0 ? .05 : 0)));
    auto params = unitNoise(1e-4f);
    params.a = 2e-3f;
    params.kPixel = .09f;
    params.kWindow = 1.3f;
    std::vector<float> whole;
    dd::weightRows(field.source(), field.width, field.height, params, 0, field.height, whole);
    size_t mixed = 0;
    for (float w : whole) mixed += w > 0 && w < 1;
    require(mixed > 1000, "the test field has blended weights");
    for (const int band : {1, 7, 33, 256}) {
        std::vector<float> stitched, rows;
        for (int first = 0; first < field.height; first += band) {
            dd::weightRows(field.source(), field.width, field.height, params, first, std::min(field.height, first + band), rows);
            stitched.insert(stitched.end(), rows.begin(), rows.end());
        }
        requirePass(std::memcmp(stitched.data(), whole.data(), whole.size() * sizeof(float)) == 0,
                    "weights computed in " + std::to_string(band) + "-row bands equal the whole-frame weights bit for bit");
    }

    const int width = 263, height = 199;
    std::vector<uint16_t> vng(size_t(width) * height * 4), aahd(vng.size());
    for (size_t i = 0; i < vng.size(); ++i) {
        const double base = 9000 + 3000 * std::sin(double(i % 997) / 41.0);
        vng[i] = uint16_t(std::clamp(base + 600 * rng.normal(), 0.0, 65535.0));
        aahd[i] = uint16_t(std::clamp(base + 600 * rng.normal(), 0.0, 65535.0));
    }
    dd::CameraView view;
    view.pixels = reinterpret_cast<const uint16_t (*)[4]>(vng.data());
    view.width = width;
    view.height = height;
    for (int d = 0; d < 3; ++d)
        for (int c = 0; c < 3; ++c) view.toRgb[d][c] = (d == c ? 1.f : .05f) / 65535.f;
    auto blendParams = unitNoise(1e-5f);
    blendParams.kPixel = .1f;
    blendParams.kWindow = 1.3f;
    const auto blended = [&](int bandRows, int workers) {
        CpuExecutor::ScopedMaxThreads threads(workers);
        auto out = aahd;
        dd::blend(view, reinterpret_cast<uint16_t (*)[4]>(out.data()), blendParams, bandRows);
        return out;
    };
    const auto reference = blended(height, 1);
    require(reference != aahd && reference != vng, "the blend test mixes both inputs");
    for (const int band : {1, 7, 33, 256})
        for (const int workers : {1, 4})
            requirePass(blended(band, workers) == reference, "camera blend with " + std::to_string(band) + "-row bands and " +
                        std::to_string(workers) + " worker(s) equals the single-band result");
}

void strongEdgesStayLocal() {
    for (const float contrast : {30.f, 1000.f, 30000.f}) {
        LumaField field{96, 48, {}};
        const float sigma = 1e-3f;
        for (int y = 0; y < field.height; ++y)
            for (int x = 0; x < field.width; ++x) field.values.push_back(.1f + (x >= 48 ? contrast * sigma : 0.f));
        std::vector<float> w;
        dd::weightRows(field.source(), field.width, field.height, unitNoise(sigma * sigma), 0, field.height, w);
        int reach = 0;
        float edge = 1;
        for (int y = 0; y < field.height; ++y)
            for (int x = 0; x < field.width; ++x) {
                const float value = w[size_t(y) * field.width + x];
                if (value > 0) reach = std::max(reach, std::max(47 - x, x - 48));
                if (x == 47 || x == 48) edge = std::min(edge, value);
            }
        std::cout << "edge contrast " << contrast << " sigma: weight " << edge << " on the edge, reaches " << reach << " px\n";
        requirePass(edge >= (contrast >= 1000 ? .99f : .5f) && reach <= 11,
                    "a step edge at " + std::to_string(int(contrast)) + "x the noise leans to AAHD and stays within 11 px");
    }
    LumaField flat{64, 64, std::vector<float>(64 * 64, .3f)};
    std::vector<float> w;
    dd::weightRows(flat.source(), flat.width, flat.height, unitNoise(1e-6f), 0, flat.height, w);
    requirePass(std::all_of(w.begin(), w.end(), [](float v) { return v == 0.f; }), "a perfectly flat field takes VNG");
    dd::NoiseParams none;
    dd::weightRows(flat.source(), flat.width, flat.height, none, 0, flat.height, w);
    requirePass(std::all_of(w.begin(), w.end(), [](float v) { return v == 1.f; }),
                "without a fitted noise model the weight is 1 (AAHD)");
}

void nonFiniteParamsAreUnusable() {
    LumaField flat{64, 64, std::vector<float>(64 * 64, .3f)};
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (int field = 0; field < 4; ++field)
        for (const float bad : {nan, inf}) {
            auto params = unitNoise(1e-6f);
            float* values[4] = {&params.a, &params.b, &params.kPixel, &params.kWindow};
            *values[field] = bad;
            std::vector<float> w;
            dd::weightRows(flat.source(), flat.width, flat.height, params, 0, flat.height, w);
            std::vector<uint16_t> vng(size_t(64) * 64 * 4, 1000), aahd(vng.size(), 3000);
            dd::CameraView view;
            view.pixels = reinterpret_cast<const uint16_t (*)[4]>(vng.data());
            view.width = view.height = 64;
            for (int d = 0; d < 3; ++d) view.toRgb[d][d] = 1.f / 65535.f;
            auto out = aahd;
            dd::blend(view, reinterpret_cast<uint16_t (*)[4]>(out.data()), params, 16);
            require(!dd::usable(params) && std::all_of(w.begin(), w.end(), [](float v) { return v == 1.f; }) && out == aahd,
                    "a non-finite noise parameter disables the blend");
        }
    requirePass(true, "NaN or infinite noise parameters give weight 1 and leave the AAHD result untouched");
}


void blendEndpoints(const std::string& path) {
    RAWProcessor processor;
    require(processor.loadFile(path) == ErrorCode::Success, "load the noisy mixed scene");
    const auto dual = traced(processor, options());
    const auto aahd = process(processor, options(BayerDemosaicMethod::AAHD));
    const auto vng = process(processor, options(BayerDemosaicMethod::VNG));
    requirePass(dual.report.requested && dual.report.applied && !dual.report.constantNoiseFallback &&
                    dual.report.flatTiles >= 8, "the v4 decode blends with a fitted noise model");
    size_t ones = 0, zeros = 0, mixed = 0, oneDiffers = 0, zeroDiffers = 0, mixedOff = 0, differs = 0;
    for (size_t i = 0; i < dual.image.pixels.size(); ++i) {
        const float w = dual.dual.weights[i];
        const auto& out = dual.image.pixels[i];
        differs += !samePixel(out, aahd.pixels[i]);
        if (w == 1.f) {
            ++ones;
            oneDiffers += !samePixel(out, aahd.pixels[i]);
        } else if (w == 0.f) {
            ++zeros;
            zeroDiffers += !samePixel(out, vng.pixels[i]);
        } else {
            ++mixed;
            const auto& a = aahd.pixels[i];
            const auto& v = vng.pixels[i];
            const float expected[3] = {v.r + w * (a.r - v.r), v.g + w * (a.g - v.g), v.b + w * (a.b - v.b)};
            const float actual[3] = {out.r, out.g, out.b};
            for (int c = 0; c < 3; ++c) mixedOff += std::abs(actual[c] - expected[c]) > 1e-4f;
        }
    }
    std::cout << "weights: " << ones << " AAHD, " << zeros << " VNG, " << mixed << " mixed; " << differs
              << " pixels differ from AAHD\n";
    require(ones > 2000 && zeros > 20000 && mixed > 2000, "the scene exercises both endpoints and the ramp");
    requirePass(oneDiffers == 0, "pixels with weight 1 are byte-identical to AAHD-only output");
    requirePass(zeroDiffers == 0, "pixels with weight 0 are byte-identical to the v3 VNG output");
    requirePass(mixedOff == 0, "pixels in between are the weighted mix of VNG and AAHD (within camera rounding)");
    requirePass(differs <= zeros + mixed && differs * 10 >= (zeros + mixed) * 9,
                "the output differs from AAHD only where the weight is below 1, and does so almost everywhere there");
    requirePass(identical(process(processor, options()), dual.image) && processor.getDualDemosaicReport().reusedNoise,
                "a second decode reuses the photo's noise parameters and gives the same pixels");
}

void flatNoiseHasNoMaze() {
    const auto scene = q::noisyCfaScene(q::flatBandsScene(), 6420);
    TempFile file("flat-bands.dng");
    writeScene(file, mosaic(scene), scene.width, scene.height);
    RAWProcessor processor;
    require(processor.loadFile(file.path.u8string()) == ErrorCode::Success, "load flat ISO 6400 bands");
    const auto dual = process(processor, options());
    const auto aahd = process(processor, options(BayerDemosaicMethod::AAHD));
    const auto vng = process(processor, options(BayerDemosaicMethod::VNG));
    double dualRatio = 0, aahdRatio = 0;
    int patches = 0;
    for (int band = 0; band < 3; ++band)
        for (const int y : {16, 144, 272}) {
            const int x = band * 128 + 16;
            const double base = q::chromaAxisAnisotropy(vng, x, y, 96, 96);
            dualRatio += q::chromaAxisAnisotropy(dual, x, y, 96, 96) / base;
            aahdRatio += q::chromaAxisAnisotropy(aahd, x, y, 96, 96) / base;
            ++patches;
        }
    dualRatio /= patches;
    aahdRatio /= patches;
    std::cout << "chroma axis anisotropy vs VNG: dual " << dualRatio << ", AAHD " << aahdRatio << '\n';
    requirePass(aahdRatio > 1.5, "AAHD alone shows the axis-aligned chroma worms on flat ISO 6400 bands");
    requirePass(dualRatio <= 1.10, "the dual demosaic keeps chroma anisotropy within 1.10x of VNG");
}

void textureKeepsAahd() {
    struct Case {
        std::string name;
        q::Scene scene;
        bool noisy;
    };
    const auto mixed = mixedScene(512, 384);
    std::vector<Case> cases{{"zone plate", q::detail::zonePlate(), false},
                            {"fine lines", q::detail::fineLines(), false},
                            {"noise-free mixed scene", mixed, false},
                            {"ISO 100-like mixed scene", withNoise(mixed, .004, .001, 100), true}};
    for (const auto& item : cases) {
        TempFile file("texture.dng");
        writeScene(file, mosaic(item.scene), item.scene.width, item.scene.height);
        RAWProcessor processor;
        require(processor.loadFile(file.path.u8string()) == ErrorCode::Success, "load " + item.name);
        const auto dual = traced(processor, options());
        const auto aahd = process(processor, options(BayerDemosaicMethod::AAHD));
        const auto textured = texturedPixels(process(processor, options(BayerDemosaicMethod::VNG)));
        size_t count = 0, kept = 0;
        for (size_t i = 0; i < textured.size(); ++i) {
            if (!textured[i]) continue;
            ++count;
            kept += dual.dual.weights[i] >= .95f;
        }
        std::cout << item.name << ": " << kept << " of " << count << " textured pixels at weight >= 0.95\n";
        require(count > 5000, item.name + " has textured pixels");
        requirePass(kept * 100 >= count * 95, item.name + ": at least 95% of textured pixels take AAHD");
        if (!item.noisy)
            requirePass(identical(dual.image, aahd) && !dual.dual.params.available,
                        item.name + " (no noise to fit) decodes exactly as AAHD");
        else
            requirePass(dual.dual.params.available && dual.report.vngShare > .2,
                        item.name + " fits its noise and still smooths the flat half with VNG");
    }
}

void scopeIsBayerInterpolationOnly(const std::string& bayerPath) {
    RAWProcessor processor;
    require(processor.loadFile(bayerPath) == ErrorCode::Success, "load Bayer");
    auto half = options(BayerDemosaicMethod::AAHD);
    half.halfSize = true;
    auto halfDual = options();
    halfDual.halfSize = true;
    requirePass(identical(process(processor, halfDual), process(processor, half)) &&
                    !processor.getDualDemosaicReport().applied,
                "the half-size proxy has no interpolation and stays byte-identical");
    const std::string linear = std::string(TEST_FIXTURE_DIR) + "/linear-uncompressed.dng";
    require(processor.loadFile(linear) == ErrorCode::Success, "load LinearRaw");
    requirePass(identical(process(processor, options()), process(processor, options(BayerDemosaicMethod::AAHD))) &&
                    !processor.getDualDemosaicReport().applied,
                "LinearRaw keeps LibRaw's own path");
}

void unusualLayoutFallsBackToVng() {
    const auto scene = withNoise(mixedScene(512, 384), .02, .004, 6400);
    TempFile file("rrgb.dng");
    q::detail::writeDng(file.path, scene.width, scene.height, 1, 32803, mosaic(scene),
                        {q::detail::bytesTag(33422, {0, 0, 1, 2})});
    RAWProcessor processor;
    require(processor.loadFile(file.path.u8string()) == ErrorCode::Success, "load the R R / G B layout");
    const auto dual = process(processor, options());
    requirePass(!processor.getDualDemosaicReport().applied &&
                    identical(dual, process(processor, options(BayerDemosaicMethod::AAHD))) &&
                    identical(dual, process(processor, options(BayerDemosaicMethod::VNG))),
                "an unusual Bayer layout takes LibRaw's VNG fallback in v4, like plain AAHD");
    RAWBayerSource source;
    ImageData hdr = dual;
    detail::BayerHighlightProtectionStats stats;
    requirePass(!processor.getBayerMetadata(source) &&
                    detail::applyCameraAIHighlightProtectionROI(processor, options(), hdr, {}, &stats) ==
                        ErrorCode::InvalidFormat && !stats.ranReference,
                "the highlight ROI path rejects such a layout before any whole-photo estimate");
}

int32_t cancelWhenArmed(void* context) { return static_cast<std::atomic<bool>*>(context)->load() ? 1 : 0; }

void cancellation(const std::string& path) {
    RAWProcessor fresh;
    require(fresh.loadFile(path) == ErrorCode::Success, "load for cancellation");
    const auto expected = process(fresh, options());
    const std::array<std::pair<Phase, const char*>, 3> phases{{{Phase::Vng, "VNG"}, {Phase::Aahd, "AAHD"}, {Phase::Blend, "blend"}}};
    for (const auto& [phase, name] : phases) {
        std::atomic<bool> armed{false};
        detail::DualDemosaicTrace trace;
        trace.beforePhase = [&armed, target = phase](Phase step) { if (step == target) armed = true; };
        RAWProcessor processor;
        require(processor.loadFile(path) == ErrorCode::Success, "load before cancelling");
        ImageData out;
        bool cancelled = false;
        {
            TraceScope scope(trace);
            ProcessingCancellationScope cancel({&cancelWhenArmed, &armed});
            try {
                processor.process(options(), out);
            } catch (const ProcessingCancelled&) {
                cancelled = true;
            }
        }
        requirePass(armed && cancelled && out.pixels.empty(),
                    std::string("cancelling during the ") + name + " pass reports Cancelled and leaves no output");
        require(processor.loadFile(path) == ErrorCode::Success, "reload after cancel");
        requirePass(identical(process(processor, options()), expected),
                    std::string("after cancelling during the ") + name + " pass the processor decodes normally");
    }
}

void workerCount(const std::string& path) {
    const auto decode = [&](int workers) {
        CpuExecutor::ScopedMaxThreads threads(workers);
        RAWProcessor processor;
        require(processor.loadFile(path) == ErrorCode::Success, "load for worker check");
        return process(processor, options());
    };
    requirePass(identical(decode(1), decode(4)), "1 and 4 workers give byte-identical v4 output");
}

void roiMatchesFullFrame(const std::string& path, int width, int height) {
    auto opts = options();
    opts.exposure = -8;
    RAWProcessor reference;
    require(reference.loadFile(path) == ErrorCode::Success, "load full-frame reference");
    const auto full = traced(reference, opts);

    const std::array<std::array<int, 2>, 2> blocks{{{1, 1}, {3, 2}}};
    const auto roiDecodes = [&](bool aiFirst, uint64_t& admitted) {
        RAWProcessor processor;
        require(processor.loadFile(path) == ErrorCode::Success, "load ROI processor");
        RAWBayerSource source;
        require(processor.readBayerSource(opts, source) == ErrorCode::Success, "read Bayer source");
        RAWBayerOverride replacement;
        replacement.width = source.width;
        replacement.height = source.height;
        for (int y = 0; y < source.height; ++y)
            for (int x = 0; x < source.width; ++x) {
                const float black = source.black[size_t(source.pattern[size_t((y % 2) * 2 + x % 2)])];
                replacement.normalizedMosaic.push_back(
                    .97f * std::clamp((source.pixels[size_t(y) * source.width + x] - black) / (source.white - black), 0.f, 1.f));
            }
        auto first = opts;
        if (aiFirst) first.bayerOverride = &replacement;
        ImageData hdr = process(processor, first);
        for (auto& p : hdr.pixels) p = {0, 0, 0};
        for (const auto& block : blocks)
            for (int y = block[1] * 128; y < block[1] * 128 + 128; ++y)
                for (int x = block[0] * 128; x < block[0] * 128 + 128; ++x) hdr.at(x, y) = {2, 2, 2};
        detail::DualDemosaicTrace trace;
        trace.keepPixels = true;
        detail::BayerHighlightProtectionStats stats;
        admitted = 0;
        {
            TraceScope scope(trace);
            require(detail::applyCameraAIHighlightProtectionROI(processor, opts, hdr,
                        [&](uint64_t bytes) { admitted += bytes; }, &stats) == ErrorCode::Success,
                    "highlight ROI reference path runs");
        }
        require(stats.ranReference && stats.activeBlocks == blocks.size() && stats.roiPixels < uint64_t(width) * height,
                "only the two chosen blocks are decoded as ROIs");
        return trace.decodes;
    };

    for (const bool aiFirst : {true, false}) {
        uint64_t admitted = 0;
        const auto decodes = roiDecodes(aiFirst, admitted);
        const std::string label = aiFirst ? "ROI before any full decode of the original" : "ROI after a full decode";
        size_t windows = 0, estimates = 0, compared = 0, mismatched = 0, reused = 0;
        uint64_t expectedBytes = 0;
        for (const auto& decode : decodes) {
            if (decode.paramsOnly) {
                ++estimates;
                expectedBytes += uint64_t(decode.width) * decode.height * 16;
                requirePass(sameParams(decode.params, full.dual.params),
                            label + ": the whole-photo estimate equals the full decode's noise parameters");
                continue;
            }
            ++windows;
            expectedBytes += uint64_t(decode.width) * decode.height * 24;
            reused += !decode.fullFrame && !decode.estimated;
            for (const auto& block : blocks)
                for (int y = block[1] * 128; y < block[1] * 128 + 128; ++y)
                    for (int x = block[0] * 128; x < block[0] * 128 + 128; ++x) {
                        if (x < decode.left || y < decode.top || x >= decode.left + decode.width ||
                            y >= decode.top + decode.height)
                            continue;
                        ++compared;
                        const size_t roi = (size_t(y - decode.top) * decode.width + size_t(x - decode.left)) * 3;
                        const size_t whole = (size_t(y) * width + size_t(x)) * 3;
                        mismatched += std::memcmp(&decode.camera[roi], &full.dual.camera[whole], 3 * sizeof(uint16_t)) != 0;
                    }
        }
        require(windows == blocks.size() && compared == blocks.size() * 128 * 128, label + ": both windows compared");
        requirePass(estimates == (aiFirst ? 1u : 0u),
                    label + (aiFirst ? ": one whole-photo VNG pass estimates the parameters first"
                                     : ": the cached parameters are reused without another pass"));
        requirePass(mismatched == 0, label + ": every core pixel equals the full-frame decode byte for byte");
        requirePass(reused == windows, label + ": the windows reuse the photo's parameters instead of estimating their own");
        requirePass(admitted == expectedBytes, label + ": memory admission counts the extra pre-interpolation copy");
    }
}

}

int main() {
    try {
        bandsAreExact();
        strongEdgesStayLocal();
        nonFiniteParamsAreUnusable();

        const auto noisy = withNoise(mixedScene(512, 384), .02, .004, 6400);
        TempFile file("mixed.dng");
        writeScene(file, mosaic(noisy), noisy.width, noisy.height);
        const std::string path = file.path.u8string();
        blendEndpoints(path);
        flatNoiseHasNoMaze();
        textureKeepsAahd();
        scopeIsBayerInterpolationOnly(path);
        cancellation(path);
        workerCount(path);
        unusualLayoutFallsBackToVng();

        // （AAHD 按解码窗口取通道极值来限幅，这是 cropbox 本身的性质，与双去马赛克无关）。
        auto cfa = mosaic(noisy);
        for (const auto& block : std::array<std::array<int, 2>, 2>{{{1, 1}, {3, 2}}})
            for (int dy = 0; dy < 6; ++dy)
                for (int dx = 0; dx < 6; ++dx) {
                    cfa[size_t(block[1] * 128 + 60 + dy) * noisy.width + size_t(block[0] * 128 + 60 + dx)] = 65535;
                    cfa[size_t(block[1] * 128 + 20 + dy) * noisy.width + size_t(block[0] * 128 + 20 + dx)] = 1;
                }
        TempFile roiFile("roi.dng");
        writeScene(roiFile, cfa, noisy.width, noisy.height);
        roiMatchesFullFrame(roiFile.path.u8string(), noisy.width, noisy.height);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    std::cout << "PASS: v4 dual demosaic\n";
    return 0;
}
