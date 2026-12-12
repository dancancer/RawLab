#include "raw_frontend_quality_metrics.h"
#include "raw_quality_scenes.h"
#include "test_harness.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/raw_processor.h"

#include <libraw/libraw.h>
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
#include <memory>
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
// the ordering check. v4 is unreleased and takes its demosaic from the same
// mapping the production decode uses.
const FrontEnd kFrontEnds[] = {
    {"v1", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::Legacy; }},
    {"v3", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::VNG; }},
    {"dht", [](RAWProcessOptions& options) { options.bayerDemosaic = BayerDemosaicMethod::DHT; }},
    {"v4", [](RAWProcessOptions& options) {
         options.bayerDemosaic = bayerDemosaicFor(ProcessingVersion::FrontEndV4);
     }},
    // v4 with WP2 capture sharpening (raw_detail on, the v4 default once clients adopt it).
    {"v4_detail", [](RAWProcessOptions& options) {
         options.bayerDemosaic = bayerDemosaicFor(ProcessingVersion::FrontEndV4);
         options.captureSharpening = true;
     }},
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
        // RAWProcessor takes UTF-8; path::string() would use the Windows ANSI code page.
        const std::string path = file.u8string();
        if (processor_.loadFile(path) != ErrorCode::Success) throw std::runtime_error("load failed: " + path);
        if (processor_.process(decodeOptions(front), image) != ErrorCode::Success)
            throw std::runtime_error("process failed: " + path + " " + processor_.getLastError());
        // Never crop to fit: a size mismatch means orientation or margins differ
        // between the CFA and LinearRaw paths, which would invalidate every metric.
        if (image.width != width || image.height != height ||
            image.pixels.size() != size_t(width) * size_t(height))
            throw std::runtime_error("decoded size " + std::to_string(image.width) + "x" +
                std::to_string(image.height) + " differs from scene " + std::to_string(width) + "x" +
                std::to_string(height) + ": " + path);
        if (!allFinite(image)) throw std::runtime_error(std::string(front.name) + " decoded a non-finite pixel: " + path);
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

std::vector<char> readBytes(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!in.good() && !in.eof()) throw std::runtime_error("cannot read " + file.u8string());
    return bytes;
}

// LibRaw's post-demosaic 16-bit camera image with the explicit parameters of
// raw_demosaic_tests' reference(); only quality and highlight mode vary.
// Decoding from memory avoids narrow-path issues on Windows.
std::vector<uint16_t> libRawImage(const std::vector<char>& bytes, int quality, int highlight) {
    auto raw = std::make_unique<LibRaw>();
    auto& params = raw->imgdata.params;
    params.use_camera_matrix = 3;
    params.use_camera_wb = 1;
    params.use_auto_wb = 0;
    if (raw->open_buffer(bytes.data(), bytes.size()) != LIBRAW_SUCCESS || raw->unpack() != LIBRAW_SUCCESS)
        throw std::runtime_error("LibRaw cannot unpack a generated CFA");
    raw->adjust_to_raw_inset_crop(3);
    params.user_qual = quality;
    params.half_size = 0;
    params.fbdd_noiserd = 0;
    params.output_color = 0;
    params.output_bps = 16;
    params.no_auto_bright = 1;
    params.no_auto_scale = 0;
    params.adjust_maximum_thr = 0;
    params.highlight = highlight;
    params.gamm[0] = params.gamm[1] = 1;
    params.bright = 1;
    params.exp_correc = 0;
    if (raw->dcraw_process() != LIBRAW_SUCCESS) throw std::runtime_error("LibRaw cannot process a generated CFA");
    const auto& sizes = raw->imgdata.sizes;
    const uint16_t* first = &raw->imgdata.image[0][0];
    return std::vector<uint16_t>(first, first + size_t(sizes.iwidth) * size_t(sizes.iheight) * 4);
}

// Keeping the input at or below 0.85 is not enough by itself: demosaic
// overshoot can push interpolated values past balanced white (1.0) after
// interpolation, where highlight=2 blending would then alter them. Require
// blend-on and blend-off output to be identical for every demosaic LibRaw can
// select (AHD = v1, VNG = v3, DHT, AAHD = v4).
void requireNoHighlightBlend(const std::filesystem::path& cfaFile, const std::string& id) {
    const auto bytes = readBytes(cfaFile);
    for (const auto& [quality, name] :
         {std::pair<int, const char*>{3, "AHD"}, {1, "VNG"}, {11, "DHT"}, {12, "AAHD"}}) {
        const auto blended = libRawImage(bytes, quality, 2);
        const auto unclipped = libRawImage(bytes, quality, 1);
        size_t changed = 0;
        int largest = 0;
        for (size_t i = 0; i < blended.size() && blended.size() == unclipped.size(); ++i)
            if (blended[i] != unclipped[i]) {
                ++changed;
                largest = std::max(largest, std::abs(int(blended[i]) - int(unclipped[i])));
            }
        if (changed) std::cout << id << ' ' << name << ": " << changed << " samples blended, max " << largest << '\n';
        requirePass(blended.size() == unclipped.size() && changed == 0,
                    id + " " + name + " output is untouched by highlight blending");
    }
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
        requireNoHighlightBlend(dir.path() / (scene.id + "_cfa.dng"), scene.id);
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
        // The highlight metrics use this CFA decode as the unclipped reference, so it must not blend either.
        requireNoHighlightBlend(dir.path() / (ref.id + "_cfa.dng"), ref.id);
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
    requireNoHighlightBlend(dir.path() / (ettr.dim.id + "_cfa.dng"), ettr.dim.id);

    for (const auto& scene : demosaicScenes()) {
        if (scene.id != "natural_texture") continue;
        const auto dark = scaled(scene, 0.4, scene.id);
        const auto noisy = noisyCfaScene(dark, 6400);
        requirePass(noisy.id == "natural_texture_iso6400", "noisy scene keeps the clean id with an ISO suffix");
        requirePass(maxBalanced(dark) <= 0.85 && maxBalanced(noisy) <= 0.85,
                    "noise scene stays below the highlight blend threshold");
        const auto noisyFile = writeCfa(dir, noisy, "");
        requirePass(allFinite(decoder.decode(noisyFile, v3, noisy.width, noisy.height)), "noisy CFA decodes");
        requireNoHighlightBlend(noisyFile, noisy.id);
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
    for (auto& pixel : image.pixels) {
        // Separate statements: argument evaluation order is unspecified.
        const double r = rng.uniform(), g = rng.uniform(), b = rng.uniform();
        pixel = RGB(float(0.05 + 0.5 * r), float(0.05 + 0.5 * g), float(0.05 + 0.5 * b));
    }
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

    // A saturated reference already above 1.0 inside the clipped area, against a
    // 4x blow-up of it: a clamped encoding scores this as perfect.
    std::vector<uint8_t> blockMask(size_t(size) * size, 0);
    for (int y = 24; y < 40; ++y)
        for (int x = 24; x < 40; ++x) blockMask[size_t(y) * size + size_t(x)] = 1;
    auto superWhite = image;
    auto blownUp = image;
    DetRng highlightRng(14);
    for (int y = 20; y < 44; ++y)  // the mask after the metric's 9x9 dilation
        for (int x = 20; x < 44; ++x) {
            const double t = highlightRng.uniform();
            const RGB truth(float(1.6 + 0.4 * t), float(1.0 + 0.2 * t), float(1.0 + 0.1 * t));
            superWhite.pixels[size_t(y) * size + size_t(x)] = truth;
            blownUp.pixels[size_t(y) * size + size_t(x)] = RGB(truth.r * 4, truth.g * 4, truth.b * 4);
        }
    const auto exact = highlightScore(superWhite, superWhite, blockMask);
    const auto over = highlightScore(blownUp, superWhite, blockMask);
    std::cout << "4x super-white nrmse " << over.nrmse << " cast_pct " << over.castPct << '\n';
    requirePass(exact.nrmse == 0 && exact.castPct == 0 && over.nrmse > 1.0 && over.castPct > 5.0,
                "4x super-white over-reconstruction raises nrmse and cast");

    const auto negative = noiseScore(uniformImage(size, size, {0.2f, 0.2f, -0.05f}),
                                     uniformImage(size, size, {0.2f, 0.2f, 0.0f}));
    requirePass(negative.chromaRmse > 5.0, "negative out-of-gamut component registers error");

    const float infinity = std::numeric_limits<float>::infinity();
    for (const float bad : {std::numeric_limits<float>::quiet_NaN(), infinity, -infinity}) {
        auto poisoned = image;
        poisoned.pixels[size_t(size / 2) * size + size / 2].g = bad;
        const bool rejected = throwsRuntimeError([&] { demosaicScore(poisoned, image, other); }) &&
            throwsRuntimeError([&] { demosaicScore(image, poisoned, other); }) &&
            throwsRuntimeError([&] { demosaicScore(image, image, poisoned); }) &&
            throwsRuntimeError([&] { highlightScore(poisoned, image, mask); }) &&
            throwsRuntimeError([&] { highlightScore(image, poisoned, mask); }) &&
            throwsRuntimeError([&] { ettrSaturationLossPct(poisoned, image); }) &&
            throwsRuntimeError([&] { ettrSaturationLossPct(image, poisoned); }) &&
            throwsRuntimeError([&] { noiseScore(poisoned, image); }) &&
            throwsRuntimeError([&] { noiseScore(image, poisoned); });
        const std::string name = std::isnan(bad) ? "NaN" : (bad > 0 ? "+inf" : "-inf");
        requirePass(rejected, "a " + name + " pixel makes every metric throw");
    }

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

struct EdgeCase {
    std::string id;
    DecodeCase decode;
};

struct GeneratedScenes {
    std::vector<DemosaicCase> demosaic;
    std::vector<HighlightCase> highlight;
    DecodeCase ettrBright, ettrDim, noisy, noiseTruth;
    std::vector<EdgeCase> edges;
    DecodeCase flatNoise;
};

// Capture-sharpening scenes: optical sigma 0.5 px (the bar) and 0.35 px (sharp lens, no AA filter),
// clean and with ISO 6400 CFA noise, plus three flat ISO 6400 bands.
const std::array<std::pair<const char*, double>, 2> kEdgeSigmas{{{"edge_050", .5}, {"edge_035", .35}}};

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
    uint64_t seed = 6410;
    for (const auto& [id, sigma] : kEdgeSigmas) {
        const auto clean = slantedEdgeScene(id, sigma);
        generated.edges.push_back({id, {clean.width, clean.height, writeCfa(dir, clean, "")}});
        const auto noisy = noisyCfaScene(clean, seed++);
        generated.edges.push_back({noisy.id, {noisy.width, noisy.height, writeCfa(dir, noisy, "")}});
    }
    const auto flat = noisyCfaScene(flatBandsScene(), 6420);
    generated.flatNoise = {flat.width, flat.height, writeCfa(dir, flat, "")};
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

    Json sharpness = Json::object();
    for (const auto& edge : generated.edges) {
        const auto& d = edge.decode;
        const auto score = edgeScore(decoder.decode(d.file, front, d.width, d.height), kEdgeAngleDeg,
                                     kEdgeCentre[0], kEdgeCentre[1]);
        sharpness[edge.id] = {{"mtf50", score.mtf50}, {"overshoot_pct", score.overshootPct},
                              {"undershoot_pct", score.undershootPct}};
    }
    const auto& flat = generated.flatNoise;
    const auto flatImage = decoder.decode(flat.file, front, flat.width, flat.height);
    // Band interiors, 16 px from the band edges and 32 px from the top and bottom.
    sharpness["flat_iso6400"] = {{"luma_std_005", lumaStd(flatImage, 16, 32, 96, 320)},
                                 {"luma_std_018", lumaStd(flatImage, 144, 32, 96, 320)},
                                 {"luma_std_050", lumaStd(flatImage, 272, 32, 96, 320)}};
    result["sharpness"] = std::move(sharpness);
    // The same band interiors: axis-aligned chroma worms (the AAHD maze texture) in flat high-ISO areas.
    result["maze"] = {{"axis_005", chromaAxisAnisotropy(flatImage, 16, 32, 96, 320)},
                      {"axis_018", chromaAxisAnisotropy(flatImage, 144, 32, 96, 320)},
                      {"axis_050", chromaAxisAnisotropy(flatImage, 272, 32, 96, 320)}};
    return result;
}

// v4 against the shipped v3 (VNG): mean over the three flat bands of the maze-metric ratio.
Json mazeVsV3(const Json& v4, const Json& v3) {
    double sum = 0;
    for (const char* level : {"axis_005", "axis_018", "axis_050"})
        sum += v4.at("maze").at(level).get<double>() / v3.at("maze").at(level).get<double>();
    return {{"maze", {{"axis_ratio", sum / 3}}}};
}

// Capture sharpening is judged against the same front end without it: MTF50 gain and flat-noise growth.
Json sharpeningVsBase(const Json& detail, const Json& base) {
    Json result = Json::object();
    for (const auto& [id, value] : detail.at("sharpness").items()) {
        if (id == "flat_iso6400") continue;
        result[id] = {{"mtf50_gain", value.at("mtf50").get<double>() / base.at("sharpness").at(id).at("mtf50").get<double>() - 1}};
    }
    Json flat = Json::object();
    for (const char* level : {"005", "018", "050"}) {
        const std::string key = std::string("luma_std_") + level;
        flat[std::string("luma_increase_") + level] =
            detail.at("sharpness").at("flat_iso6400").at(key).get<double>() /
            base.at("sharpness").at("flat_iso6400").at(key).get<double>() - 1;
    }
    result["flat_iso6400"] = std::move(flat);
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
    report["front_ends"]["v4_detail"]["vs_v4"] =
        sharpeningVsBase(report["front_ends"]["v4_detail"], report["front_ends"]["v4"]);
    report["front_ends"]["v4"]["vs_v3"] = mazeVsV3(report["front_ends"]["v4"], report["front_ends"]["v3"]);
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

bool finiteNumber(const Json& value) { return value.is_number() && std::isfinite(value.get<double>()); }

bool knownFrontEnd(const std::string& name) {
    return std::any_of(std::begin(kFrontEnds), std::end(kFrontEnds),
                       [&](const FrontEnd& front) { return name == front.name; });
}

// Validates the manifest strictly before using it: a typo in a key or an empty
// map must fail, never silently skip the bounds it was meant to hold.
int checkManifest(const Json& report, const Json& manifest, std::ostream& out, std::ostream& err) {
    int failures = 0;
    auto fail = [&](const std::string& message) {
        err << "FAIL " << message << '\n';
        ++failures;
    };
    auto result = [&](bool ok, const std::string& message) {
        (ok ? out : err) << (ok ? "PASS " : "FAIL ") << message << '\n';
        failures += ok ? 0 : 1;
    };
    if (!manifest.is_object()) {
        fail("manifest must be a JSON object");
        return failures;
    }
    for (const auto& entry : manifest.items())
        if (entry.key() != "version" && entry.key() != "front_ends" && entry.key() != "orderings")
            fail("unknown manifest key " + entry.key());
    if (!manifest.contains("version") || !manifest.at("version").is_number_integer() ||
        manifest.at("version").get<int>() != 1)
        fail("manifest version must be 1");
    const auto& measured = report.at("front_ends");

    const bool frontEndsValid = manifest.contains("front_ends") && manifest.at("front_ends").is_object() &&
        !manifest.at("front_ends").empty();
    if (!frontEndsValid) fail("manifest front_ends must be a non-empty object");
    static const Json noFrontEnds = Json::object();
    const Json& frontEnds = frontEndsValid ? manifest.at("front_ends") : noFrontEnds;
    for (const auto& entry : frontEnds.items()) {
        const std::string name = entry.key();
        const auto& bounds = entry.value();
        if (!knownFrontEnd(name) || !measured.contains(name)) {
            fail("manifest front end " + name + " is not in the front-end table");
            continue;
        }
        if (!bounds.is_object() || bounds.empty()) {
            fail("manifest front end " + name + " must map metric paths to bounds");
            continue;
        }
        for (const auto& boundEntry : bounds.items()) {
            const std::string label = name + "." + boundEntry.key();
            const auto& bound = boundEntry.value();
            if (!bound.is_object()) {
                fail(label + ": bound must be an object");
                continue;
            }
            bool wellFormed = true;
            for (const auto& item : bound.items()) {
                const auto& key = item.key();
                if (key != "expected" && key != "rel_tol" && key != "min" && key != "max") {
                    fail(label + ": unknown bound key " + key);
                    wellFormed = false;
                } else if (!finiteNumber(item.value())) {
                    fail(label + ": bound " + key + " is not a finite number");
                    wellFormed = false;
                }
            }
            if (!wellFormed) continue;
            const bool hasExpected = bound.contains("expected"), hasTolerance = bound.contains("rel_tol");
            if (!hasExpected && !bound.contains("min") && !bound.contains("max")) {
                fail(label + ": bound has no expected, min or max");
                continue;
            }
            if (hasExpected != hasTolerance) {
                fail(label + (hasExpected ? ": expected needs rel_tol" : ": rel_tol without expected"));
                continue;
            }
            if (hasTolerance && !(bound.at("rel_tol").get<double>() > 0)) {
                fail(label + ": rel_tol must be positive");
                continue;
            }
            const Json* metric = findMetric(measured.at(name), boundEntry.key());
            if (!metric) {
                fail(label + ": unknown metric path");
                continue;
            }
            const double value = metric->get<double>();
            if (hasExpected) {
                const double target = bound.at("expected").get<double>();
                const double tolerance = bound.at("rel_tol").get<double>() * std::abs(target);
                result(std::abs(value - target) <= tolerance, label + " measured " + formatNumber(value) +
                    " expected " + formatNumber(target) + " +/- " + formatNumber(tolerance));
            }
            if (bound.contains("max")) {
                const double limit = bound.at("max").get<double>();
                result(value <= limit, label + " measured " + formatNumber(value) + " max " + formatNumber(limit));
            }
            if (bound.contains("min")) {
                const double limit = bound.at("min").get<double>();
                result(value >= limit, label + " measured " + formatNumber(value) + " min " + formatNumber(limit));
            }
        }
    }

    if (!manifest.contains("orderings")) return failures;
    const auto& orderings = manifest.at("orderings");
    if (!orderings.is_array()) {
        fail("manifest orderings must be an array");
        return failures;
    }
    // Orderings compare two front ends on one metric; lower is better.
    for (const auto& ordering : orderings) {
        const bool wellFormed = ordering.is_object() && ordering.size() == 3 && ordering.contains("metric") &&
            ordering.contains("better") && ordering.contains("worse") && ordering.at("metric").is_string() &&
            ordering.at("better").is_string() && ordering.at("worse").is_string();
        if (!wellFormed) {
            fail("ordering must have exactly string keys metric, better and worse: " + ordering.dump());
            continue;
        }
        const auto metricPath = ordering.at("metric").get<std::string>();
        const auto better = ordering.at("better").get<std::string>();
        const auto worse = ordering.at("worse").get<std::string>();
        const Json* betterValue = knownFrontEnd(better) && measured.contains(better)
            ? findMetric(measured.at(better), metricPath) : nullptr;
        const Json* worseValue = knownFrontEnd(worse) && measured.contains(worse)
            ? findMetric(measured.at(worse), metricPath) : nullptr;
        if (!betterValue || !worseValue) {
            fail("ordering " + metricPath + " " + better + " < " + worse + ": unknown front end or metric");
            continue;
        }
        result(betterValue->get<double>() < worseValue->get<double>(),
               "ordering " + metricPath + ": " + better + ' ' + formatNumber(betterValue->get<double>()) + " < " +
                   worse + ' ' + formatNumber(worseValue->get<double>()));
    }
    return failures;
}

// Feeds malformed manifests to the checker in memory; each must fail.
void manifestSelfCheck() {
    const Json report = Json::parse(R"({"version":1,"front_ends":{
        "v1":{"demosaic":{"geomean":{"rel_mse":0.5}}},
        "v3":{"demosaic":{"geomean":{"rel_mse":0.9}}},
        "dht":{"demosaic":{"geomean":{"rel_mse":0.6}}}}})");
    auto failuresFor = [&](const std::string& text) {
        std::ostringstream out, err;
        return checkManifest(report, Json::parse(text), out, err);
    };
    requirePass(failuresFor(R"({"version":1,
        "front_ends":{"v1":{"demosaic.geomean.rel_mse":{"expected":0.5,"rel_tol":0.03,"min":0.1,"max":1}}},
        "orderings":[{"metric":"demosaic.geomean.rel_mse","better":"dht","worse":"v3"}]})") == 0,
                "well-formed manifest passes");
    const std::vector<std::pair<const char*, const char*>> malformed{
        {"not an object", R"([])"},
        {"unknown top-level key", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},"ordering":[]})"},
        {"missing version", R"({"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}}})"},
        {"wrong version", R"({"version":2,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}}})"},
        {"missing front_ends", R"({"version":1})"},
        {"empty front_ends", R"({"version":1,"front_ends":{}})"},
        {"null front_ends", R"({"version":1,"front_ends":null})"},
        {"array front_ends", R"({"version":1,"front_ends":[]})"},
        {"unknown front end", R"({"version":1,"front_ends":{"v9":{"demosaic.geomean.rel_mse":{"max":1}}}})"},
        {"empty front-end entry", R"({"version":1,"front_ends":{"v1":{}}})"},
        {"null front-end entry", R"({"version":1,"front_ends":{"v1":null}})"},
        {"non-object front-end entry", R"({"version":1,"front_ends":{"v1":[1]}})"},
        {"bound not an object", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":0.5}}})"},
        {"empty bound", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{}}}})"},
        {"unknown bound key", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"maximum":1}}}})"},
        {"non-numeric bound", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":"1"}}}})"},
        {"expected without rel_tol", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"expected":0.5}}}})"},
        {"rel_tol without expected", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1,"rel_tol":0.03}}}})"},
        {"zero rel_tol", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"expected":0.5,"rel_tol":0}}}})"},
        {"negative rel_tol", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"expected":0.5,"rel_tol":-0.1}}}})"},
        {"string rel_tol", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"expected":0.5,"rel_tol":"0.03"}}}})"},
        {"unknown metric path", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.nope":{"max":1}}}})"},
        {"orderings not an array", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},"orderings":{}})"},
        {"ordering not an object", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},"orderings":["v3"]})"},
        {"ordering missing key", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},
            "orderings":[{"metric":"demosaic.geomean.rel_mse","better":"dht"}]})"},
        {"ordering extra key", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},
            "orderings":[{"metric":"demosaic.geomean.rel_mse","better":"dht","worse":"v3","note":"x"}]})"},
        {"ordering non-string value", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},
            "orderings":[{"metric":"demosaic.geomean.rel_mse","better":"dht","worse":3}]})"},
        {"ordering unknown front end", R"({"version":1,"front_ends":{"v1":{"demosaic.geomean.rel_mse":{"max":1}}},
            "orderings":[{"metric":"demosaic.geomean.rel_mse","better":"dht","worse":"v9"}]})"},
    };
    for (const auto& [name, text] : malformed)
        requirePass(failuresFor(text) > 0, std::string("malformed manifest fails: ") + name);
}

Json readManifest(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open manifest " + path.u8string());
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
        failures += checkManifest(
            report, readManifest(std::filesystem::u8path(TEST_FIXTURE_DIR) / "raw-frontend-quality-v1.json"),
            std::cout, std::cerr);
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
            manifestSelfCheck();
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
            manifestSelfCheck();
            selfCheck();
        }
        return runGate(measureOnly, reportPath);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
