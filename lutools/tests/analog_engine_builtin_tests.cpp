#include "sony2fuji/ffi/analog_extension.h"
#include "domain/recipe/analog_internal.h"
#include "pipeline/sdr/pipeline.h"
#include "analog_synthetic_assets.h"

#include "nlohmann/json.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

std::vector<uint8_t> makeTestRgb8(int w, int h) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            px[i + 0] = static_cast<uint8_t>(20 + (x * 200) / std::max(1, w - 1));
            px[i + 1] = static_cast<uint8_t>(30 + (y * 180) / std::max(1, h - 1));
            px[i + 2] = static_cast<uint8_t>(200 - (x * 140) / std::max(1, w - 1));
        }
    }
    return px;
}

sony2fuji::OwnedPixelBuffer renderDisplayWithAnalog(const std::vector<uint8_t>& rgb, int w, int h, bool enabled) {
    sony2fuji::Pipeline pipeline;
    sony2fuji::Pipeline::RenderExecutionOptions opts{};
    opts.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    opts.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    opts.inputPixels = rgb.data();
    opts.inputWidth = static_cast<uint32_t>(w);
    opts.inputHeight = static_cast<uint32_t>(h);
    opts.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    opts.intent = sony2fuji::RenderIntent::Preview;
    opts.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    opts.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    opts.sizeMode = sony2fuji::RenderSizeMode::Native;

    const std::string enStr = enabled ? "true" : "false";
    const std::string state = std::string(R"json({
      "schema_version": 22,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "edits": {
        "optical_diffusion": {
          "enabled": )json") + enStr + R"json(,
          "family": "Synthetic Diffusion",
          "preset": "Wide",
          "intensity": 1.0
        },
        "film_emulsion": {
          "enabled": )json" + enStr + R"json(,
          "stock": "Synthetic Neg 160",
          "print_profile": "auto",
          "format": "35mm",
          "strength": 1.0
        }
      }
    })json";

    sony2fuji::OwnedPixelBuffer out{};
    const auto st = pipeline.renderWithOptions(opts, state.c_str(), &out);
    check(st == sony2fuji::RenderStatus::Ok, "Pipeline::renderWithOptions returns Ok");
    return out;
}

bool sameBuffer(const sony2fuji::OwnedPixelBuffer& a, const sony2fuji::OwnedPixelBuffer& b) {
    return a.data != nullptr && b.data != nullptr &&
           a.width == b.width && a.height == b.height &&
           a.sizeBytes == b.sizeBytes &&
           std::memcmp(a.data, b.data, a.sizeBytes) == 0;
}

} // namespace

int main() {
    // 1. Cold start without any assets loaded: engine must cleanly report unavailable.
    uint32_t caps = 0xFFFFFFFFu;
    check(sony2fuji_analog_available(&caps) == 0, "cold start without assets reports available=0");
    check(caps == RAWLAB_ANALOG_CAP_NONE, "cold start clears capabilities to NONE");
    // Repeat call hits the negative-result cache for the current generation.
    check(sony2fuji_analog_available(&caps) == 0, "repeated negative-cache call still returns 0");

    char* missingCatalog = reinterpret_cast<char*>(0x1);
    check(sony2fuji_analog_copy_catalog_json(&missingCatalog) == RAWLAB_ANALOG_UNAVAILABLE,
          "copy_catalog_json returns UNAVAILABLE when no assets are loaded");
    check(missingCatalog == nullptr, "copy_catalog_json sets out_json to nullptr on failure");

    check(sony2fuji_analog_set_assets_dir(nullptr) == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "set_assets_dir(nullptr) returns INVALID_ARGUMENT");
    check(sony2fuji_analog_set_assets_dir("") == RAWLAB_ANALOG_INVALID_ARGUMENT,
          "set_assets_dir(\"\") returns INVALID_ARGUMENT");

    // 2. When no assets are loaded, analog stages are cleanly bypassed -> byte-identical output.
    const int w = 64, h = 48;
    const auto inputRgb = makeTestRgb8(w, h);
    const auto baseNoAssets = renderDisplayWithAnalog(inputRgb, w, h, false);
    const auto enabledNoAssets = renderDisplayWithAnalog(inputRgb, w, h, true);
    check(sameBuffer(baseNoAssets, enabledNoAssets),
          "without assets loaded, enabled analog stages match disabled output byte-for-byte");

    // 3. Setting a missing directory keeps availability at 0 while advancing the generation.
    check(sony2fuji_analog_set_assets_dir("/nonexistent/rawlab/analog/assets/path") == RAWLAB_ANALOG_OK,
          "set_assets_dir accepts valid non-empty string path");
    check(sony2fuji_analog_available(&caps) == 0, "nonexistent assets dir reports available=0");

    // 4. Generating runtime synthetic assets and loading them flips availability to 1.
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written to temp dir");
    check(synthAssets.setDirStatus() == RAWLAB_ANALOG_OK, "set_assets_dir succeeds for synthetic dir");
    check(sony2fuji_analog_available(&caps) == 1, "synthetic assets invalidate negative cache and become available");
    check((caps & RAWLAB_ANALOG_CAP_CPU) != 0u, "CPU capability is set once assets are loaded");

    // 5. Catalog JSON exposes synthetic diffusion presets, stocks, prints, and formats.
    char* catalogJson = nullptr;
    check(sony2fuji_analog_copy_catalog_json(&catalogJson) == RAWLAB_ANALOG_OK && catalogJson != nullptr,
          "copy_catalog_json returns OK with synthetic assets");
    if (catalogJson) {
        const auto parsed = nlohmann::json::parse(catalogJson, nullptr, false);
        check(!parsed.is_discarded(), "catalog JSON parses cleanly");
        check(parsed.contains("diffusion") && parsed["diffusion"].is_array() && !parsed["diffusion"].empty(),
              "catalog has non-empty diffusion array");
        check(parsed.contains("stocks") && parsed["stocks"].is_array() && !parsed["stocks"].empty(),
              "catalog has non-empty stocks array");
        check(parsed.contains("prints") && parsed["prints"].is_array() && !parsed["prints"].empty(),
              "catalog has non-empty prints array");
        check(parsed.contains("formats") && parsed["formats"].is_array() && parsed["formats"].size() == 6u,
              "catalog has 6 formats");
        const std::string dump = parsed.dump();
        check(dump.find("Synthetic Diffusion") != std::string::npos, "catalog lists Synthetic Diffusion");
        check(dump.find("Synthetic Neg 160") != std::string::npos, "catalog lists Synthetic Neg 160");
        check(dump.find("800T Halation-Free") != std::string::npos, "catalog exposes non-trademark display_name");

        // Zero trademark strings in loaded diffusion & stock display names
        std::string lowerDump = dump;
        for (char& ch : lowerDump) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        for (const char* tm : {"tiffen", "pro-mist", "promist", "glimmerglass", "glimmer glass", "black satin", "hollywood black magic", "pearlescent", "soft fx", "black frost", "cinestill"}) {
            check(lowerDump.find(tm) == std::string::npos, std::string("catalog JSON must not contain trademark '") + tm + "'");
        }
        sony2fuji_analog_free_string(catalogJson);
    }

    // 5b. Zero optical-filter trademark strings inside lutools/src/analog/ sources.
    {
        const auto analogSrcDir = std::filesystem::path(__FILE__).parent_path().parent_path() / "src" / "analog";
        for (const auto& entry : std::filesystem::recursive_directory_iterator(analogSrcDir)) {
            if (!entry.is_regular_file()) continue;
            std::ifstream in(entry.path());
            std::ostringstream ss;
            ss << in.rdbuf();
            std::string lower = ss.str();
            for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            for (const char* tm : {"tiffen", "pro-mist", "promist", "glimmerglass", "glimmer glass", "black satin", "hollywood black magic", "pearlescent", "soft fx", "black frost"}) {
                check(lower.find(tm) == std::string::npos,
                      "analog source " + entry.path().filename().string() + " must not contain trademark '" + tm + "'");
            }
        }
    }

    // 6. With synthetic assets loaded, enabled analog stages measurably alter output vs disabled.
    const auto baseWithAssets = renderDisplayWithAnalog(inputRgb, w, h, false);
    const auto enabledWithAssets = renderDisplayWithAnalog(inputRgb, w, h, true);
    check(sameBuffer(baseNoAssets, baseWithAssets), "disabled analog output is unchanged after loading assets");
    check(!sameBuffer(baseWithAssets, enabledWithAssets), "enabled analog with synthetic assets renders an effect");

    // 7. v4 parameterized Lab ops (density, vibrance, separation) and monochrome preservation.
    {
        auto renderLab = [&](const std::string& stock, float vib, float den, float sep) {
            sony2fuji::Pipeline p;
            sony2fuji::Pipeline::RenderExecutionOptions opts{};
            opts.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            opts.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            opts.inputPixels = inputRgb.data();
            opts.inputWidth = static_cast<uint32_t>(w);
            opts.inputHeight = static_cast<uint32_t>(h);
            opts.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            opts.intent = sony2fuji::RenderIntent::Preview;
            opts.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            opts.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            opts.sizeMode = sony2fuji::RenderSizeMode::Native;
            std::ostringstream st;
            st << R"json({"schema_version":22,"processing":{"family":"rawlab","version":3,"quality":"standard"},"edits":{"film_emulsion":{"enabled":true,"stock":")json"
               << stock << R"json(","print_profile":"auto","format":"35mm","strength":1.0,"lab":{"vibrance":)json"
               << vib << R"json(,"density":)json" << den << R"json(,"separation":)json" << sep << R"json(}}}})json";
            sony2fuji::OwnedPixelBuffer out{};
            check(p.renderWithOptions(opts, st.str().c_str(), &out) == sony2fuji::RenderStatus::Ok,
                  "Lab parameterized render ok for " + stock);
            return out;
        };
        auto meanLuma = [](const sony2fuji::OwnedPixelBuffer& b) {
            const auto* px = static_cast<const uint8_t*>(b.data);
            double s = 0.0;
            const size_t n = static_cast<size_t>(b.width) * b.height;
            for (size_t i = 0; i < n; ++i) {
                s += 0.2126 * px[i * 3 + 0] + 0.7152 * px[i * 3 + 1] + 0.0722 * px[i * 3 + 2];
            }
            return s / static_cast<double>(n);
        };
        auto meanChroma = [](const sony2fuji::OwnedPixelBuffer& b) {
            const auto* px = static_cast<const uint8_t*>(b.data);
            double s = 0.0;
            const size_t n = static_cast<size_t>(b.width) * b.height;
            for (size_t i = 0; i < n; ++i) {
                const double r = px[i * 3 + 0], g = px[i * 3 + 1], bl = px[i * 3 + 2];
                s += std::max({r, g, bl}) - std::min({r, g, bl});
            }
            return s / static_cast<double>(n);
        };
        const auto neu = renderLab("Synthetic Neg 160", 0.0f, 0.0f, 0.0f);
        const auto denPos = renderLab("Synthetic Neg 160", 0.0f, 0.6f, 0.0f);
        const auto denNeg = renderLab("Synthetic Neg 160", 0.0f, -0.6f, 0.0f);
        const auto vibPos = renderLab("Synthetic Neg 160", 0.7f, 0.0f, 0.0f);
        const auto vibNeg = renderLab("Synthetic Neg 160", -0.7f, 0.0f, 0.0f);
        const auto sepPos = renderLab("Synthetic Neg 160", 0.0f, 0.0f, 0.6f);
        check(meanLuma(denPos) < meanLuma(neu) - 3.0, "Lab density>0 darkens print output");
        check(meanLuma(denNeg) > meanLuma(neu) + 3.0, "Lab density<0 brightens print output");
        check(meanChroma(vibPos) > meanChroma(vibNeg) + 2.0, "Lab vibrance>0 increases chroma vs vibrance<0");
        check(!sameBuffer(neu, sepPos), "Lab separation!=0 alters tone separation");

        const auto bwLab = renderLab("Synthetic BW 400", 0.6f, -0.3f, 0.5f);
        const auto* bwPx = static_cast<const uint8_t*>(bwLab.data);
        int maxDiff = 0;
        for (size_t i = 0; i < static_cast<size_t>(bwLab.width) * bwLab.height; ++i) {
            const int r = bwPx[i * 3 + 0], g = bwPx[i * 3 + 1], b = bwPx[i * 3 + 2];
            maxDiff = std::max(maxDiff, std::max({r, g, b}) - std::min({r, g, b}));
        }
        check(maxDiff <= 1, "B&W monochrome stock stays achromatic under nonzero Lab ops");
    }

    // 8. Legacy diffusion family/preset strings alias cleanly to current descriptive presets.
    {
        auto renderDiff = [&](const std::string& fam, const std::string& pre) {
            sony2fuji::Pipeline p;
            sony2fuji::Pipeline::RenderExecutionOptions opts{};
            opts.inputType = sony2fuji::RenderInputType::DisplayBuffer;
            opts.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
            opts.inputPixels = inputRgb.data();
            opts.inputWidth = static_cast<uint32_t>(w);
            opts.inputHeight = static_cast<uint32_t>(h);
            opts.inputColorSpace = sony2fuji::ColorSpace::sRGB;
            opts.intent = sony2fuji::RenderIntent::Preview;
            opts.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
            opts.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
            opts.sizeMode = sony2fuji::RenderSizeMode::Native;
            std::ostringstream st;
            st << R"json({"schema_version":22,"processing":{"family":"rawlab","version":3,"quality":"standard"},"edits":{"optical_diffusion":{"enabled":true,"family":")json"
               << fam << R"json(","preset":")json" << pre << R"json(","intensity":1.0}}})json";
            sony2fuji::OwnedPixelBuffer out{};
            check(p.renderWithOptions(opts, st.str().c_str(), &out) == sony2fuji::RenderStatus::Ok,
                  "Diffusion render ok for " + fam + "/" + pre);
            return out;
        };
        const auto curOut = renderDiff("Shadow-Retaining Mist", "Light 1/4");
        const auto legOut = renderDiff("Black Pro-Mist", "Quarter");
        check(sameBuffer(curOut, legOut), "Legacy BPM Quarter aliases byte-identically to Shadow-Retaining Mist Light 1/4");
    }

    sony2fuji_analog_trim_memory();

    if (gFailures == 0) {
        std::cout << "analog_engine_builtin_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
