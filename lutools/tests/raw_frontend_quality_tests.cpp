#include "raw_frontend_quality_metrics.h"
#include "raw_quality_scenes.h"
#include "test_harness.h"
#include "sony2fuji/raw_processor.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

using namespace sony2fuji;
using namespace rawlab::quality;
using rawlab::test::requirePass;
// Ordered so the report lists scenes in generation order.
using Json = nlohmann::ordered_json;

namespace {

struct FrontEnd {
    const char* name;
    void (*configure)(RAWProcessOptions&);
};

// v1/v3 are the shipped processing versions; dht is informational and anchors
// the ordering check. WP1 appends "v4" here.
const FrontEnd kFrontEnds[] = {
    {"v1", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::Legacy; }},
    {"v3", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::VNG; }},
    {"dht", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::DHT; }},
};

const FrontEnd& frontEnd(const std::string& name) {
    for (const auto& candidate : kFrontEnds)
        if (name == candidate.name) return candidate;
    throw std::runtime_error("unknown front end: " + name);
}

RAWProcessOptions decodeOptions(const FrontEnd& front) {
    RAWProcessOptions options;
    options.useAutoWhiteBalance = false;
    options.useCameraWhiteBalance = true;
    options.useCustomWhiteBalance = false;
    options.useTemperatureWhiteBalance = false;
    options.outputLinear = true;
    options.applyBaselineExposure = false;
    options.matchEmbeddedPreviewExposure = false;
    options.halfSize = false;
    options.rawNoiseReduction = 0;
    options.exposure = 0;
    options.brightness = 1;
    front.configure(options);
    return options;
}

// One directory per process so parallel ctest runs never share files; the
// destructor also runs while a failing check unwinds to main().
class TempDir {
public:
    TempDir() {
        std::random_device entropy;
        for (int attempt = 0; attempt < 16; ++attempt) {
            const uint64_t salt = (uint64_t(entropy()) << 32) ^ uint64_t(entropy()) ^
                uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
            std::ostringstream name;
            name << "rawlab-frontend-quality-" << getpid() << '-' << std::hex << salt;
            const auto candidate = std::filesystem::temp_directory_path() / name.str();
            std::error_code error;
            if (std::filesystem::create_directory(candidate, error) && !error) {
                path_ = candidate;
                return;
            }
        }
        throw std::runtime_error("cannot create a unique temp directory");
    }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

class Decoder {
public:
    ImageData decode(const std::filesystem::path& file, const FrontEnd& front, int width, int height) {
        ImageData image;
        if (processor_.loadFile(file.string()) != ErrorCode::Success)
            throw std::runtime_error("load failed: " + file.string());
        if (processor_.process(decodeOptions(front), image) != ErrorCode::Success)
            throw std::runtime_error("process failed: " + file.string() + " " + processor_.getLastError());
        // Never crop to fit: a size mismatch means orientation or margins differ
        // between the CFA and LinearRaw paths, which would invalidate every metric.
        if (image.width != width || image.height != height ||
            image.pixels.size() != size_t(width) * size_t(height))
            throw std::runtime_error("decoded size " + std::to_string(image.width) + "x" +
                std::to_string(image.height) + " differs from scene " + std::to_string(width) + "x" +
                std::to_string(height) + ": " + file.string());
        return image;
    }

private:
    RAWProcessor processor_;
};

double maxBalanced(const Scene& scene) {
    double maximum = 0;
    for (const auto& pixel : scene.balanced)
        for (double value : pixel) maximum = std::max(maximum, value);
    return maximum;
}

double clippedFraction(const std::vector<uint16_t>& cfa) {
    return double(std::count(cfa.begin(), cfa.end(), uint16_t(65535))) / double(cfa.size());
}

std::vector<std::array<double, 3>> rawRgb(const Scene& scene) {
    std::vector<std::array<double, 3>> raw(scene.balanced.size());
    for (size_t i = 0; i < raw.size(); ++i)
        for (int c = 0; c < 3; ++c) raw[i][c] = scene.balanced[i][c] * kAsShotNeutral[c];
    return raw;
}

Scene scaled(const Scene& scene, double gain, const std::string& id) {
    Scene result = scene;
    result.id = id;
    for (auto& pixel : result.balanced)
        for (double& value : pixel) value *= gain;
    return result;
}

std::filesystem::path writeCfa(const TempDir& dir, const Scene& scene, const std::string& suffix) {
    const auto file = dir.path() / (scene.id + suffix + "_cfa.dng");
    writeCfaDng(file, mosaicRggb(scene, kAsShotNeutral), scene.width, scene.height);
    return file;
}

std::filesystem::path writeTruth(const TempDir& dir, const Scene& scene) {
    const auto file = dir.path() / (scene.id + "_truth.dng");
    writeLinearDng(file, rawRgb(scene), scene.width, scene.height);
    return file;
}

double meanAbsDifference(const ImageData& a, const ImageData& b) {
    double sum = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i)
        sum += std::abs(double(a.pixels[i].r) - b.pixels[i].r) + std::abs(double(a.pixels[i].g) - b.pixels[i].g) +
            std::abs(double(a.pixels[i].b) - b.pixels[i].b);
    return sum / (3.0 * double(a.pixels.size()));
}

void selfCheck() {
    TempDir dir;
    Decoder decoder;
    const auto& v3 = frontEnd("v3");
    auto decodeBoth = [&](const Scene& scene, const std::string& suffix) {
        const auto cfa = decoder.decode(writeCfa(dir, scene, suffix), v3, scene.width, scene.height);
        const auto truth = decoder.decode(writeTruth(dir, scene), v3, scene.width, scene.height);
        requirePass(allFinite(cfa) && allFinite(truth), scene.id + suffix + " decodes to finite values");
        return std::make_pair(cfa, truth);
    };

    for (const auto& scene : demosaicScenes()) {
        requirePass(maxBalanced(scene) <= 0.85, scene.id + " stays below the highlight blend threshold");
        const auto [cfa, truth] = decodeBoth(scene, "");
        if (scene.id == "natural_texture") {
            const double difference = meanAbsDifference(cfa, truth);
            std::cout << "natural_texture CFA vs LinearRaw mean abs difference " << difference << '\n';
            requirePass(difference < 0.02, "CFA and LinearRaw decodes share scale and orientation");
        }
        const auto bilinear = bilinearDemosaic(mosaicRggb(scene, kAsShotNeutral), scene.width, scene.height);
        const auto bilinearFile = dir.path() / (scene.id + "_bilinear.dng");
        writeLinearDng(bilinearFile, bilinear, scene.width, scene.height);
        requirePass(allFinite(decoder.decode(bilinearFile, v3, scene.width, scene.height)),
                    scene.id + " bilinear baseline decodes");
    }

    for (const auto& highlight : highlightScenes()) {
        const auto& ref = highlight.ref;
        requirePass(maxBalanced(ref) <= 0.85, ref.id + " reference stays below the blend threshold");
        const auto pushed = scaled(ref, std::exp2(highlight.pushEv), ref.id);
        const double fraction = clippedFraction(mosaicRggb(pushed, kAsShotNeutral));
        std::cout << ref.id << " push " << highlight.pushEv << " EV clips " << fraction * 100 << "% of CFA samples\n";
        requirePass(fraction >= 0.15 && fraction <= 0.30, ref.id + " clips 15-30% of CFA samples");
        decodeBoth(ref, "");
        requirePass(allFinite(decoder.decode(writeCfa(dir, pushed, "_clip"), v3, ref.width, ref.height)),
                    ref.id + " clipped CFA decodes");
    }

    const auto ettr = ettrScene();
    double maxRaw = 0;
    size_t overWhite = 0;
    for (const auto& pixel : ettr.bright.balanced) {
        bool over = false;
        for (int c = 0; c < 3; ++c) {
            maxRaw = std::max(maxRaw, pixel[c] * kAsShotNeutral[c]);
            over = over || pixel[c] > 1.0;
        }
        overWhite += over ? 1 : 0;
    }
    requirePass(maxRaw < 0.95, "ETTR bright scene never clips in raw");
    requirePass(double(overWhite) >= 0.30 * double(ettr.bright.balanced.size()),
                "ETTR bright scene exceeds balanced white in at least 30% of pixels");
    bool quarter = ettr.dim.balanced.size() == ettr.bright.balanced.size();
    for (size_t i = 0; quarter && i < ettr.dim.balanced.size(); ++i)
        for (int c = 0; c < 3; ++c) quarter = quarter && ettr.dim.balanced[i][c] == ettr.bright.balanced[i][c] / 4;
    requirePass(quarter, "ETTR dim scene is the bright scene divided by four");
    decodeBoth(ettr.bright, "");
    decodeBoth(ettr.dim, "");

    for (const auto& scene : demosaicScenes()) {
        if (scene.id != "natural_texture") continue;
        const auto dark = scaled(scene, 0.4, scene.id);
        const auto noisy = noisyCfaScene(dark, 6400);
        requirePass(noisy.id == "natural_texture_iso6400", "noisy scene keeps the clean id with an ISO suffix");
        requirePass(maxBalanced(dark) <= 0.85 && maxBalanced(noisy) <= 0.85,
                    "noise scene stays below the highlight blend threshold");
        requirePass(allFinite(decoder.decode(writeCfa(dir, noisy, ""), v3, noisy.width, noisy.height)),
                    "noisy CFA decodes");
    }
}

ImageData uniformImage(int width, int height, RGB value) {
    ImageData image(width, height);
    std::fill(image.pixels.begin(), image.pixels.end(), value);
    return image;
}

ImageData texturedImage(int width, int height, uint64_t seed) {
    DetRng rng(seed);
    ImageData image(width, height);
    for (auto& pixel : image.pixels)
        pixel = RGB(float(0.05 + 0.5 * rng.uniform()), float(0.05 + 0.5 * rng.uniform()),
                    float(0.05 + 0.5 * rng.uniform()));
    return image;
}

template <typename Function>
bool throwsRuntimeError(Function function) {
    try {
        function();
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

void metricSelfCheck() {
    constexpr int size = 64;
    const auto image = texturedImage(size, size, 11);
    const auto other = texturedImage(size, size, 12);

    const auto demosaic = demosaicScore(image, image, other);
    requirePass(demosaic.relMse == 0 && demosaic.relLuma == 0 && demosaic.relChroma == 0,
                "identical demosaic inputs score zero");
    std::vector<uint8_t> mask(size_t(size) * size, 0);
    mask[size_t(size / 2) * size + size / 2] = 1;
    const auto highlight = highlightScore(image, image, mask);
    requirePass(highlight.nrmse == 0 && highlight.castPct == 0 && highlight.lumaBiasPct == 0 &&
                    highlight.outsidePct == 0 && std::abs(highlight.detailCorr - 1.0) < 1e-9,
                "identical highlight inputs score zero error and full detail correlation");
    requirePass(ettrSaturationLossPct(image, image) == 0, "identical ETTR inputs lose no saturation");
    const auto same = noiseScore(image, image);
    requirePass(same.lumaRmse == 0 && same.chromaRmse == 0 && same.blotchRmse == 0,
                "identical noise inputs score zero");

    // The sRGB toe is exactly linear (12.92x below 0.0031308), so this linear
    // step is +0.01 in every encoded channel: luma RMS is 0.01, i.e. 1.0 x 100.
    const float base = 0.002f;
    const float lifted = base + float(0.01 / 12.92);
    const auto offset = noiseScore(uniformImage(size, size, {lifted, lifted, lifted}),
                                   uniformImage(size, size, {base, base, base}));
    std::cout << "uniform luma offset lumaRmse " << std::setprecision(10) << offset.lumaRmse << '\n';
    requirePass(std::abs(offset.lumaRmse - 1.0) < 1e-6 && offset.chromaRmse < 1e-6,
                "uniform +0.01 luma offset matches the analytic RMS");

    const double greenStep = -0.01 * kLumaWeights[0] / kLumaWeights[1];
    const auto chroma = noiseScore(
        uniformImage(size, size, {float(base + 0.01 / 12.92), float(base + greenStep / 12.92), base}),
        uniformImage(size, size, {base, base, base}));
    requirePass(chroma.lumaRmse < 1e-6 && chroma.chromaRmse > 0.1 && chroma.blotchRmse > 0.1,
                "chroma-only shift leaves luma error at zero");

    requirePass(throwsRuntimeError([&] { highlightScore(image, image, std::vector<uint8_t>(mask.size(), 0)); }),
                "empty clip mask throws instead of reporting NaN");
    requirePass(throwsRuntimeError([&] { demosaicScore(image, image, image); }),
                "zero bilinear baseline throws instead of reporting NaN");
    requirePass(throwsRuntimeError([&] { noiseScore(image, texturedImage(size, size + 2, 13)); }),
                "mismatched sizes throw instead of cropping");
    auto broken = image;
    broken.pixels[5].g = std::numeric_limits<float>::quiet_NaN();
    requirePass(allFinite(image) && !allFinite(broken) && !allFinite({1.0, std::nan("")}),
                "finite checks catch NaN");
}

struct DemosaicCase {
    std::string id;
    int width, height;
    std::filesystem::path cfa, truth, bilinear;
};

struct HighlightCase {
    std::string id;
    int width, height;
    double pushEv;
    std::filesystem::path ref, clip;
    std::vector<uint8_t> clipMask;
};

struct DecodeCase {
    int width, height;
    std::filesystem::path file;
};

struct GeneratedScenes {
    std::vector<DemosaicCase> demosaic;
    std::vector<HighlightCase> highlight;
    DecodeCase ettrBright, ettrDim, noisy, noiseTruth;
};

GeneratedScenes generateScenes(const TempDir& dir) {
    GeneratedScenes generated;
    for (const auto& scene : demosaicScenes()) {
        const auto cfa = mosaicRggb(scene, kAsShotNeutral);
        const auto bilinear = dir.path() / (scene.id + "_bilinear.dng");
        writeLinearDng(bilinear, bilinearDemosaic(cfa, scene.width, scene.height), scene.width, scene.height);
        generated.demosaic.push_back(
            {scene.id, scene.width, scene.height, writeCfa(dir, scene, ""), writeTruth(dir, scene), bilinear});
        if (scene.id == "natural_texture") {
            const auto dark = scaled(scene, 0.4, scene.id);
            const auto noisy = noisyCfaScene(dark, 6400);
            generated.noisy = {noisy.width, noisy.height, writeCfa(dir, noisy, "")};
            generated.noiseTruth = {dark.width, dark.height, dir.path() / (noisy.id + "_truth.dng")};
            writeLinearDng(generated.noiseTruth.file, rawRgb(dark), dark.width, dark.height);
        }
    }
    if (generated.noisy.file.empty()) throw std::runtime_error("natural_texture scene missing for the noise test");
    for (const auto& highlight : highlightScenes()) {
        const auto& ref = highlight.ref;
        const auto pushed = scaled(ref, std::exp2(highlight.pushEv), ref.id);
        const auto clippedCfa = mosaicRggb(pushed, kAsShotNeutral);
        HighlightCase item{ref.id, ref.width, ref.height, highlight.pushEv, writeCfa(dir, ref, ""),
                           dir.path() / (ref.id + "_clip_cfa.dng"), std::vector<uint8_t>(clippedCfa.size())};
        writeCfaDng(item.clip, clippedCfa, ref.width, ref.height);
        // CFA sites and output pixels are 1:1 here (no binning, no crop).
        for (size_t i = 0; i < clippedCfa.size(); ++i) item.clipMask[i] = clippedCfa[i] == 65535 ? 1 : 0;
        generated.highlight.push_back(std::move(item));
    }
    const auto ettr = ettrScene();
    generated.ettrBright = {ettr.bright.width, ettr.bright.height, writeCfa(dir, ettr.bright, "")};
    generated.ettrDim = {ettr.dim.width, ettr.dim.height, writeCfa(dir, ettr.dim, "")};
    return generated;
}

ImageData scaledImage(ImageData image, double gain) {
    for (auto& pixel : image.pixels)
        pixel = RGB(float(pixel.r * gain), float(pixel.g * gain), float(pixel.b * gain));
    return image;
}

// LinearRaw truth and bilinear decodes skip demosaicing, so the front-end
// choice cannot change them; decode once with the v3 options and reuse.
struct SharedDecodes {
    std::vector<ImageData> truth, bilinear;
    ImageData noiseTruth;
};

SharedDecodes decodeShared(const GeneratedScenes& generated, Decoder& decoder) {
    const auto& v3 = frontEnd("v3");
    SharedDecodes shared;
    for (const auto& item : generated.demosaic) {
        shared.truth.push_back(decoder.decode(item.truth, v3, item.width, item.height));
        shared.bilinear.push_back(decoder.decode(item.bilinear, v3, item.width, item.height));
    }
    const auto& truth = generated.noiseTruth;
    shared.noiseTruth = decoder.decode(truth.file, v3, truth.width, truth.height);
    return shared;
}

Json measureFrontEnd(const FrontEnd& front, const GeneratedScenes& generated, const SharedDecodes& shared,
                     Decoder& decoder) {
    Json result = Json::object();

    Json demosaic = Json::object();
    std::array<double, 3> logSum{0, 0, 0};
    for (size_t i = 0; i < generated.demosaic.size(); ++i) {
        const auto& item = generated.demosaic[i];
        const auto score = demosaicScore(decoder.decode(item.cfa, front, item.width, item.height), shared.truth[i],
                                         shared.bilinear[i]);
        demosaic[item.id] = {{"rel_mse", score.relMse}, {"rel_luma", score.relLuma}, {"rel_chroma", score.relChroma}};
        logSum[0] += std::log(score.relMse);
        logSum[1] += std::log(score.relLuma);
        logSum[2] += std::log(score.relChroma);
    }
    const double scenes = double(generated.demosaic.size());
    demosaic["geomean"] = {{"rel_mse", std::exp(logSum[0] / scenes)},
                           {"rel_luma", std::exp(logSum[1] / scenes)},
                           {"rel_chroma", std::exp(logSum[2] / scenes)}};
    result["demosaic"] = std::move(demosaic);

    Json highlight = Json::object();
    std::array<double, 5> sum{0, 0, 0, 0, 0};
    for (const auto& item : generated.highlight) {
        const auto ref = decoder.decode(item.ref, front, item.width, item.height);
        const auto clip = scaledImage(decoder.decode(item.clip, front, item.width, item.height),
                                      std::exp2(-item.pushEv));
        const auto score = highlightScore(clip, ref, item.clipMask);
        highlight[item.id] = {{"nrmse", score.nrmse}, {"cast_pct", score.castPct},
                              {"luma_bias_pct", score.lumaBiasPct}, {"detail_corr", score.detailCorr},
                              {"outside_pct", score.outsidePct}};
        const std::array<double, 5> values{score.nrmse, score.castPct, score.lumaBiasPct, score.detailCorr,
                                           score.outsidePct};
        for (size_t k = 0; k < sum.size(); ++k) sum[k] += values[k];
    }
    const double count = double(generated.highlight.size());
    highlight["mean"] = {{"nrmse", sum[0] / count}, {"cast_pct", sum[1] / count},
                         {"luma_bias_pct", sum[2] / count}, {"detail_corr", sum[3] / count},
                         {"outside_pct", sum[4] / count}};
    result["highlight"] = std::move(highlight);

    const auto& bright = generated.ettrBright;
    const auto& dim = generated.ettrDim;
    result["ettr_saturation_loss_pct"] = ettrSaturationLossPct(
        decoder.decode(bright.file, front, bright.width, bright.height),
        scaledImage(decoder.decode(dim.file, front, dim.width, dim.height), 4.0));

    const auto& noisy = generated.noisy;
    const auto noise = noiseScore(decoder.decode(noisy.file, front, noisy.width, noisy.height), shared.noiseTruth);
    result["noise"] = {{"luma_rmse", noise.lumaRmse}, {"chroma_rmse", noise.chromaRmse},
                       {"blotch_rmse", noise.blotchRmse}};
    return result;
}

Json measureReport() {
    TempDir dir;
    const auto generated = generateScenes(dir);
    Decoder decoder;
    const auto shared = decodeShared(generated, decoder);
    Json report = {{"version", 1}, {"front_ends", Json::object()}};
    for (const auto& front : kFrontEnds)
        report["front_ends"][front.name] = measureFrontEnd(front, generated, shared, decoder);
    return report;
}

// NaN or infinity anywhere in the report (an empty region, a zero baseline)
// must fail the run instead of being serialised as null.
void collectNonFinite(const Json& node, const std::string& path, std::vector<std::string>& bad) {
    if (node.is_object()) {
        for (const auto& [key, value] : node.items()) collectNonFinite(value, path.empty() ? key : path + "." + key, bad);
    } else if (!node.is_number() || !std::isfinite(node.get<double>())) {
        bad.push_back(path);
    }
}

const Json* findMetric(const Json& frontEndReport, const std::string& dottedPath) {
    const Json* node = &frontEndReport;
    std::stringstream parts(dottedPath);
    for (std::string part; std::getline(parts, part, '.');) {
        if (!node->is_object() || !node->contains(part)) return nullptr;
        node = &(*node)[part];
    }
    return node->is_number() ? node : nullptr;
}

std::string formatNumber(double value) {
    std::ostringstream stream;
    stream << std::setprecision(6) << value;
    return stream.str();
}

int checkManifest(const Json& report, const Json& manifest) {
    int failures = 0;
    auto fail = [&](const std::string& message) {
        std::cerr << "FAIL " << message << '\n';
        ++failures;
    };
    if (manifest.value("version", 0) != 1) fail("manifest version must be 1");
    const auto& measured = report.at("front_ends");
    for (const auto& entry : manifest.at("front_ends").items()) {
        const std::string name = entry.key();
        const auto& bounds = entry.value();
        const bool known = std::any_of(std::begin(kFrontEnds), std::end(kFrontEnds),
                                       [&](const FrontEnd& front) { return name == front.name; });
        if (!known || !measured.contains(name)) {
            fail("manifest front end " + name + " is not in the front-end table");
            continue;
        }
        for (const auto& [path, bound] : bounds.items()) {
            const std::string label = name + "." + path;
            const Json* metric = findMetric(measured.at(name), path);
            if (!metric) {
                fail(label + ": unknown metric path");
                continue;
            }
            const double value = metric->get<double>();
            bool constrained = false;
            for (const auto& [key, limit] : bound.items()) {
                if (key == "rel_tol") continue;
                if (!limit.is_number()) {
                    fail(label + ": bound " + key + " is not a number");
                    continue;
                }
                const double target = limit.get<double>();
                constrained = true;
                if (key == "expected") {
                    if (!bound.contains("rel_tol") || !bound.at("rel_tol").is_number()) {
                        fail(label + ": expected needs rel_tol");
                        continue;
                    }
                    const double tolerance = bound.at("rel_tol").get<double>() * std::abs(target);
                    const bool ok = std::abs(value - target) <= tolerance;
                    (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << label << " measured "
                        << formatNumber(value) << " expected " << formatNumber(target) << " +/- "
                        << formatNumber(tolerance) << '\n';
                    failures += ok ? 0 : 1;
                } else if (key == "max" || key == "min") {
                    const bool ok = key == "max" ? value <= target : value >= target;
                    (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << label << " measured "
                        << formatNumber(value) << ' ' << key << ' ' << formatNumber(target) << '\n';
                    failures += ok ? 0 : 1;
                } else {
                    fail(label + ": unknown bound key " + key);
                }
            }
            if (!constrained) fail(label + ": bound has no expected, max or min");
        }
    }
    // Orderings compare two front ends on one metric; lower is better.
    for (const auto& ordering : manifest.value("orderings", Json::array())) {
        const auto metricPath = ordering.at("metric").get<std::string>();
        const auto better = ordering.at("better").get<std::string>();
        const auto worse = ordering.at("worse").get<std::string>();
        const Json* betterValue = measured.contains(better) ? findMetric(measured.at(better), metricPath) : nullptr;
        const Json* worseValue = measured.contains(worse) ? findMetric(measured.at(worse), metricPath) : nullptr;
        if (!betterValue || !worseValue) {
            fail("ordering " + metricPath + " " + better + " < " + worse + ": unknown front end or metric");
            continue;
        }
        const bool ok = betterValue->get<double>() < worseValue->get<double>();
        (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << "ordering " << metricPath << ": " << better
            << ' ' << formatNumber(betterValue->get<double>()) << " < " << worse << ' '
            << formatNumber(worseValue->get<double>()) << '\n';
        failures += ok ? 0 : 1;
    }
    return failures;
}

Json readManifest(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open manifest " + path.string());
    return Json::parse(in);
}

int runGate(bool measureOnly, const std::string& reportPath) {
    const auto start = std::chrono::steady_clock::now();
    const auto report = measureReport();
    std::cout << report.dump(2) << '\n';
    if (!reportPath.empty()) {
        std::ofstream out(reportPath, std::ios::trunc);
        out << report.dump(2) << '\n';
        if (!out.good()) throw std::runtime_error("cannot write report " + reportPath);
    }
    std::vector<std::string> nonFinite;
    collectNonFinite(report, "", nonFinite);
    for (const auto& path : nonFinite) std::cerr << "FAIL non-finite metric " << path << '\n';
    int failures = int(nonFinite.size());
    if (!measureOnly)
        failures += checkManifest(report, readManifest(std::string(TEST_FIXTURE_DIR) + "/raw-frontend-quality-v1.json"));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::cout << "raw front-end quality " << (measureOnly ? "measure" : "gate") << " took "
              << formatNumber(seconds) << " s, " << failures << " failure(s)\n";
    return failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string> args(argv + 1, argv + argc);
        if (args.size() == 1 && args[0] == "--self-check") {
            selfCheck();
            return 0;
        }
        if (args.size() == 1 && args[0] == "--metric-self-check") {
            metricSelfCheck();
            return 0;
        }
        bool measureOnly = false;
        std::string reportPath;
        for (size_t i = 0; i < args.size(); ++i) {
            if (args[i] == "--measure") {
                measureOnly = true;
            } else if (args[i] == "--report" && i + 1 < args.size()) {
                reportPath = args[++i];
            } else {
                std::cerr << "usage: raw_frontend_quality_tests [--self-check | --metric-self-check | "
                             "[--measure] [--report <path>]]\n";
                return 2;
            }
        }
        if (!measureOnly) {
            // The cheap self-checks guard the generator and metric invariants the
            // gate relies on, so CI runs them on every gate run.
            metricSelfCheck();
            selfCheck();
        }
        return runGate(measureOnly, reportPath);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
