#include "raw_frontend_quality_metrics.h"
#include "raw_quality_scenes.h"
#include "test_harness.h"
#include "sony2fuji/raw_processor.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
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

bool finiteImage(const ImageData& image) {
    return std::all_of(image.pixels.begin(), image.pixels.end(), [](const RGB& p) {
        return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b);
    });
}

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
        requirePass(finiteImage(cfa) && finiteImage(truth), scene.id + suffix + " decodes to finite values");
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
        requirePass(finiteImage(decoder.decode(bilinearFile, v3, scene.width, scene.height)),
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
        requirePass(finiteImage(decoder.decode(writeCfa(dir, pushed, "_clip"), v3, ref.width, ref.height)),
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
        requirePass(finiteImage(decoder.decode(writeCfa(dir, noisy, ""), v3, noisy.width, noisy.height)),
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

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::vector<std::string> args(argv + 1, argv + argc);
        if (args.empty()) {
            metricSelfCheck();
            selfCheck();
            return 0;
        }
        if (args.size() == 1 && args[0] == "--self-check") {
            selfCheck();
            return 0;
        }
        if (args.size() == 1 && args[0] == "--metric-self-check") {
            metricSelfCheck();
            return 0;
        }
        std::cerr << "usage: raw_frontend_quality_tests [--self-check | --metric-self-check]\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
