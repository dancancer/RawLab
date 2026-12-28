#include "domain/effects/wavelet_denoise.h"
#include "nlohmann/json.hpp"
#include "processing_reference_fixture.h"
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace sony2fuji;

static void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

static void cacheChecks() {
    WaveletDenoiseAnalysisCache cache;
    WaveletDenoiseOptions options{true, 65, 72, 100};
    ProcessingVersion previous = ProcessingVersion::C5V2;
    bool first = true;
    for (const auto version : {ProcessingVersion::Legacy, ProcessingVersion::Legacy, ProcessingVersion::C5V2,
                               ProcessingVersion::C5V2, ProcessingVersion::BasicV3,
                               ProcessingVersion::BasicV3, ProcessingVersion::FrontEndV4,
                               ProcessingVersion::FrontEndV4, ProcessingVersion::BasicV5,
                               ProcessingVersion::BasicV5, ProcessingVersion::C5V2, ProcessingVersion::Legacy}) {
        options.processingVersion = version;
        auto cached = processingReferenceFixture();
        auto fresh = cached;
        WaveletDenoiseDiagnostics diagnostics;
        require(applyWaveletDenoise(cached, options, &diagnostics, GpuMode::Off, &cache, "same-input") ==
                ErrorCode::Success, "cached filtering");
        require(diagnostics.analysisReused == (!first && previous == version), "analysis must be isolated by version");
        require(applyWaveletDenoise(fresh, options) == ErrorCode::Success, "fresh filtering");
        require(std::memcmp(cached.pixels.data(), fresh.pixels.data(), fresh.pixels.size() * sizeof(RGB)) == 0,
                "version switches equal fresh filtering");
        if (version == ProcessingVersion::BasicV3 || version == ProcessingVersion::FrontEndV4 ||
            version == ProcessingVersion::BasicV5) {
            auto v2 = processingReferenceFixture();
            auto v2Options = options;
            v2Options.processingVersion = ProcessingVersion::C5V2;
            require(applyWaveletDenoise(v2, v2Options) == ErrorCode::Success, "v2 comparison filtering");
            require(std::memcmp(cached.pixels.data(), v2.pixels.data(), v2.pixels.size() * sizeof(RGB)) == 0,
                    "v3, v4 and v5 retain v2 C5 pixels");
        }
        previous = version;
        first = false;
    }
    options.processingVersion = static_cast<ProcessingVersion>(99);
    auto invalid = processingReferenceFixture();
    const auto unchanged = invalid;
    require(applyWaveletDenoise(invalid, options) == ErrorCode::InvalidFormat, "unknown version rejected");
    require(std::memcmp(invalid.pixels.data(), unchanged.pixels.data(), unchanged.pixels.size() * sizeof(RGB)) == 0,
            "unknown version leaves pixels untouched");
}

static void identityChecks() {
    const auto v4 = ProcessingVersion::FrontEndV4;
    const auto v5 = ProcessingVersion::BasicV5;
    require(static_cast<int>(v4) == 4, "front end v4 identity is 4");
    require(static_cast<int>(v5) == 5, "basic v5 identity is 5");
    require(validProcessingVersion(ProcessingVersion(4)) && validProcessingVersion(ProcessingVersion(5)),
            "versions 4 and 5 are valid");
    require(!validProcessingVersion(ProcessingVersion(0)) && !validProcessingVersion(ProcessingVersion(6)),
            "versions 0 and 6 stay invalid");
    require(validProcessingVersion(int64_t{1}) && validProcessingVersion(int64_t{5}) &&
                !validProcessingVersion(int64_t{0}) && !validProcessingVersion(int64_t{6}) &&
                !validProcessingVersion(int64_t{4294967300LL}) && !validProcessingVersion(int64_t{4294967301LL}) &&
                !validProcessingVersion(int64_t{-4294967291LL}),
            "int64 overload rejects 32-bit wrapped processing versions");
    require(usesFrontEndV4(int64_t{4}) && usesFrontEndV4(int64_t{5}) && !usesFrontEndV4(int64_t{3}) &&
                !usesFrontEndV4(int64_t{4294967300LL}) && !usesFrontEndV4(int64_t{4294967301LL}),
            "int64 usesFrontEndV4 rejects 32-bit wrapped versions");
    require(usesBasicV3Controls(v5) && usesBasicV3Controls(v4) && usesBasicV3Controls(ProcessingVersion::BasicV3),
            "v3, v4 and v5 use basic controls v3 set");
    require(!usesBasicV3Controls(ProcessingVersion::Legacy) && !usesBasicV3Controls(ProcessingVersion::C5V2),
            "v1 and v2 keep their own controls");
    require(usesBasicV5Controls(v5) && !usesBasicV5Controls(v4) && !usesBasicV5Controls(ProcessingVersion::BasicV3) &&
                !usesBasicV5Controls(ProcessingVersion::C5V2) && !usesBasicV5Controls(ProcessingVersion::Legacy),
            "only v5 uses basic controls v5");
    require(usesFrontEndV4(v4) && usesFrontEndV4(v5) && !usesFrontEndV4(ProcessingVersion::BasicV3) &&
                !usesFrontEndV4(ProcessingVersion::C5V2) && !usesFrontEndV4(ProcessingVersion::Legacy),
            "v4 and v5 share the v4 RAW front end");
    require(usesCaptureSharpening(v4) && usesCaptureSharpening(v5) && !usesCaptureSharpening(ProcessingVersion::BasicV3),
            "v4 and v5 enable capture sharpening");
    require(usesSceneGamutCompression(v4) && usesSceneGamutCompression(v5) &&
                !usesSceneGamutCompression(ProcessingVersion::BasicV3),
            "v4 and v5 enable scene gamut compression");
    require(usesC5Denoise(v5) && usesC5Denoise(v4) && usesC5Denoise(ProcessingVersion::C5V2) &&
                usesC5Denoise(ProcessingVersion::BasicV3) && !usesC5Denoise(ProcessingVersion::Legacy),
            "v2, v3, v4 and v5 use C5");
    require(!usesLegacySonyCrop(v5) && !usesLegacySonyCrop(v4) && !usesLegacySonyCrop(ProcessingVersion::BasicV3) &&
                usesLegacySonyCrop(ProcessingVersion::Legacy) && usesLegacySonyCrop(ProcessingVersion::C5V2),
            "v4 and v5 keep the modern Sony crop");
    require(bayerDemosaicFor(v4) == BayerDemosaicMethod::DualAAHDVNG &&
                bayerDemosaicFor(v5) == BayerDemosaicMethod::DualAAHDVNG,
            "v4 and v5 select the noise-adaptive AAHD/VNG blend");
    require(bayerDemosaicFor(ProcessingVersion::BasicV3) == BayerDemosaicMethod::VNG &&
                bayerDemosaicFor(ProcessingVersion::C5V2) == BayerDemosaicMethod::VNG, "v2 and v3 keep VNG");
    require(bayerDemosaicFor(ProcessingVersion::Legacy) == BayerDemosaicMethod::Legacy,
            "v1 keeps LibRaw's released selection");
}

int main() {
    try {
        identityChecks();
        std::ifstream stream(std::string(TEST_FIXTURE_DIR) + "/processing-wavelet-reference.json");
        const auto reference = nlohmann::json::parse(stream);
        for (const auto& expected : reference.at("cases")) {
            const auto& values = expected.at("options");
            WaveletDenoiseOptions options{true, values.at("luma"), values.at("chroma"), values.at("coarse")};
            options.processingVersion = static_cast<ProcessingVersion>(expected.at("version").get<int>());
            auto image = processingReferenceFixture();
            WaveletDenoiseDiagnostics diagnostics;
            require(applyWaveletDenoise(image, options, &diagnostics) == ErrorCode::Success, "filter failed");
            const std::string label = "v" + std::to_string(expected.at("version").get<int>()) + " " +
                expected.at("name").get<std::string>();
            require(diagnostics.applied && diagnostics.flatTiles == expected.at("flat_tiles"), label + " analysis");
            const auto& coordinates = reference.at("coordinates");
            for (size_t i = 0; i < coordinates.size(); ++i) {
                const auto& pixel = image.at(coordinates[i][0], coordinates[i][1]);
                const std::array<float, 3> actual{pixel.r, pixel.g, pixel.b};
                for (size_t c = 0; c < actual.size(); ++c)
                    require(std::abs(actual[c] - expected.at("pixels")[i][c].get<float>()) < 1e-5f,
                            label + " released pixel " + std::to_string(i) + "/" + std::to_string(c));
            }
            std::array<double, 3> sum{}, squared{};
            for (const auto& pixel : image.pixels) {
                const std::array<double, 3> values{pixel.r, pixel.g, pixel.b};
                for (size_t c = 0; c < values.size(); ++c) {
                    sum[c] += values[c];
                    squared[c] += values[c] * values[c];
                }
            }
            for (size_t c = 0; c < sum.size(); ++c) {
                require(std::abs(sum[c] / image.pixels.size() - expected.at("mean")[c].get<double>()) < 2e-6,
                        label + " frame mean");
                require(std::abs(std::sqrt(squared[c] / image.pixels.size()) -
                                 expected.at("rms")[c].get<double>()) < 2e-6, label + " frame rms");
            }
        }
        cacheChecks();
        std::cout << "Processing version references and cache isolation passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
