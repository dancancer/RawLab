#include "analog_engine_entry.h"
#include "export_gate.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "pipeline/sdr/pipeline.h"
#include "analog_synthetic_assets.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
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
            px[i + 0] = static_cast<uint8_t>(40 + (x * 160) / std::max(1, w - 1));
            px[i + 1] = static_cast<uint8_t>(50 + (y * 140) / std::max(1, h - 1));
            px[i + 2] = static_cast<uint8_t>(180 - (x * 100) / std::max(1, w - 1));
        }
    }
    return px;
}

sony2fuji::RenderStatus renderPipeline(const std::vector<uint8_t>& rgb, int w, int h,
                                       sony2fuji::RenderIntent intent,
                                       const std::string& stockName,
                                       bool withLab = false) {
    sony2fuji::Pipeline pipeline;
    sony2fuji::Pipeline::RenderExecutionOptions opts{};
    opts.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    opts.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    opts.inputPixels = rgb.data();
    opts.inputWidth = static_cast<uint32_t>(w);
    opts.inputHeight = static_cast<uint32_t>(h);
    opts.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    opts.intent = intent;
    opts.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    opts.outputFormat = sony2fuji::RenderOutputFormat::RGB8;
    opts.sizeMode = sony2fuji::RenderSizeMode::Native;

    const std::string labJson = withLab ? R"(,"lab":{"vibrance":0.4})" : "";
    const std::string state = std::string(R"json({
      "schema_version": 22,
      "processing": { "family": "rawlab", "version": 3, "quality": "standard" },
      "edits": {
        "film_emulsion": {
          "enabled": true,
          "stock": ")json") + stockName + R"json(",
          "print_profile": "auto",
          "format": "35mm",
          "strength": 1.0)json" + labJson + R"json(
        }
      }
    })json";
    sony2fuji::OwnedPixelBuffer out{};
    return pipeline.renderWithOptions(opts, state.c_str(), &out);
}

} // namespace

int main() {
    // 1. Default OSS state: all majors are unlocked.
    check(rawlab::analog::maxUnlockedMajor() == rawlab::analog::kAllMajorsUnlocked,
          "default maxUnlockedMajor is kAllMajorsUnlocked");

    // 2. Unit tests for export gate logic.
    rawlab::analog::DiffusionRecord freeDiff{};
    freeDiff.isFree = true;
    freeDiff.sinceMajor = 1;
    rawlab::analog::DiffusionRecord proDiff1{};
    proDiff1.isFree = false;
    proDiff1.sinceMajor = 1;
    rawlab::analog::DiffusionRecord proDiff2{};
    proDiff2.isFree = false;
    proDiff2.sinceMajor = 2;

    rawlab::analog::StockEntry freeStock{};
    freeStock.isFree = true;
    freeStock.sinceMajor = 1;
    rawlab::analog::StockEntry proStock1{};
    proStock1.isFree = false;
    proStock1.sinceMajor = 1;
    rawlab::analog::StockEntry proStock2{};
    proStock2.isFree = false;
    proStock2.sinceMajor = 2;

    rawlab::analog::setMaxUnlockedMajor(0);
    check(rawlab::analog::maxUnlockedMajor() == 0, "setMaxUnlockedMajor(0) stores 0");
    check(rawlab::analog::checkDiffusionExport(RAWLAB_ANALOG_PURPOSE_PREVIEW, proDiff2) == RAWLAB_ANALOG_OK,
          "Preview always allows gated diffusion");
    check(rawlab::analog::checkDiffusionExport(RAWLAB_ANALOG_PURPOSE_EXPORT, freeDiff) == RAWLAB_ANALOG_OK,
          "Export allows free diffusion at major 0");
    check(rawlab::analog::checkDiffusionExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proDiff1) == RAWLAB_ANALOG_LICENSE_REQUIRED,
          "Export blocks sinceMajor=1 diffusion at major 0");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_PREVIEW, proStock2, true) == RAWLAB_ANALOG_OK,
          "Preview always allows gated film + advanced");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, freeStock, false) == RAWLAB_ANALOG_OK,
          "Export allows basic free film at major 0");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, freeStock, true) == RAWLAB_ANALOG_LICENSE_REQUIRED,
          "Export blocks advanced features on free film at major 0");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proStock1, false) == RAWLAB_ANALOG_LICENSE_REQUIRED,
          "Export blocks sinceMajor=1 stock at major 0");

    rawlab::analog::setMaxUnlockedMajor(1);
    check(rawlab::analog::checkDiffusionExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proDiff1) == RAWLAB_ANALOG_OK,
          "major 1 unlocks sinceMajor=1 diffusion");
    check(rawlab::analog::checkDiffusionExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proDiff2) == RAWLAB_ANALOG_LICENSE_REQUIRED,
          "major 1 still blocks sinceMajor=2 diffusion");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, freeStock, true) == RAWLAB_ANALOG_OK,
          "major 1 unlocks advanced Lab/Acutance");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proStock1, false) == RAWLAB_ANALOG_OK,
          "major 1 unlocks sinceMajor=1 stock");
    check(rawlab::analog::checkFilmExport(RAWLAB_ANALOG_PURPOSE_EXPORT, proStock2, false) == RAWLAB_ANALOG_LICENSE_REQUIRED,
          "major 1 still blocks sinceMajor=2 stock");

    // 3. End-to-end Pipeline integration via ABI v2 set_max_unlocked_major.
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    rawlab_analog_v1 provider{};
    check(rawlab_analog_get_provider_v1(&provider) == RAWLAB_ANALOG_OK, "get_provider_v1 succeeds");
    check(provider.set_max_unlocked_major != nullptr, "ABI v2 exposes set_max_unlocked_major");

    const auto rgb = makeTestRgb8(32, 24);
    provider.set_max_unlocked_major(provider.context, 0);
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Preview, "Synthetic Neg 800") ==
              sony2fuji::RenderStatus::Ok,
          "Preview of gated stock succeeds at major 0");
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 160", false) ==
              sony2fuji::RenderStatus::Ok,
          "Export of free stock succeeds at major 0");
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 160", true) ==
              sony2fuji::RenderStatus::LicenseRequired,
          "Export of free stock with Lab fails with LicenseRequired at major 0");
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 800") ==
              sony2fuji::RenderStatus::LicenseRequired,
          "Export of sinceMajor=2 stock fails with LicenseRequired at major 0");

    provider.set_max_unlocked_major(provider.context, 1);
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 160", true) ==
              sony2fuji::RenderStatus::Ok,
          "Export of free stock with Lab succeeds at major 1");
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 800") ==
              sony2fuji::RenderStatus::LicenseRequired,
          "Export of sinceMajor=2 stock still returns LicenseRequired at major 1");

    provider.set_max_unlocked_major(provider.context, 2);
    check(renderPipeline(rgb, 32, 24, sony2fuji::RenderIntent::Final, "Synthetic Neg 800") ==
              sony2fuji::RenderStatus::Ok,
          "Export of sinceMajor=2 stock succeeds at major 2");

    // Restore open-source default.
    provider.set_max_unlocked_major(provider.context, rawlab::analog::kAllMajorsUnlocked);
    check(rawlab::analog::maxUnlockedMajor() == rawlab::analog::kAllMajorsUnlocked,
          "restored maxUnlockedMajor to kAllMajorsUnlocked");

    if (gFailures == 0) {
        std::cout << "analog_engine_export_gate_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
