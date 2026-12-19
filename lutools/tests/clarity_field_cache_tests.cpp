#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace sony2fuji;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

RenderParams makePreviewParams(const std::string& rawPath, float exposureEV, float contrast) {
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.inputPath = rawPath;
    params.wbMode = RenderWhiteBalanceMode::Camera;
    params.exposureEV = exposureEV;
    params.brightness = 1.0f;
    params.contrast = contrast;
    params.saturation = 1.0f;
    params.intent = RenderIntent::Preview;
    params.sizeMode = RenderSizeMode::LimitLongEdge;
    params.longEdge = 256;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    return params;
}

int maxByteDiff(const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
    require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes &&
        a.data != nullptr && b.data != nullptr, "buffer dimensions match");
    const auto* pa = static_cast<const uint8_t*>(a.data);
    const auto* pb = static_cast<const uint8_t*>(b.data);
    int best = 0;
    for (size_t i = 0; i < a.sizeBytes; ++i) {
        best = std::max(best, std::abs(int(pa[i]) - int(pb[i])));
    }
    return best;
}

void verifyClarityCacheMode(const std::string& rawPath, GpuMode mode, int maxAllowedDiff) {
    Pipeline cached;
    cached.setGpuConfig(mode);
    require(cached.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "setProcessingVersion");
    cached.setInteractivePreview(true);
    cached.setViewportPreview(true);

    // 1. Initial clarity render builds ClarityField once.
    require(cached.setAtmosphere(AtmosphereOptions{0.45f, 0.0f, 0.0f}) == RenderStatus::Ok, "setAtmosphere 1");
    const auto p1 = makePreviewParams(rawPath, 0.0f, 1.0f);
    OwnedPixelBuffer out1;
    require(cached.process(p1, &out1) == RenderStatus::Ok, "first clarity render failed");
    require(cached.clarityFieldBuilds() == 1,
        "first clarity render must build ClarityField once (got " + std::to_string(cached.clarityFieldBuilds()) + ")");

    // 2. Tweaking clarity / texture / sharpening reuses ClarityField without rebuilding.
    require(cached.setAtmosphere(AtmosphereOptions{0.85f, 0.0f, 0.35f}) == RenderStatus::Ok, "setAtmosphere 2");
    auto p2 = makePreviewParams(rawPath, 0.0f, 1.0f);
    p2.sharpening = 0.45f;
    OwnedPixelBuffer out2;
    require(cached.process(p2, &out2) == RenderStatus::Ok, "second clarity render failed");
    require(cached.clarityFieldBuilds() == 1,
        "clarity/texture/sharpening drag must reuse ClarityField cache (builds=" +
        std::to_string(cached.clarityFieldBuilds()) + ")");

    // Parity against fresh uncached pipeline.
    Pipeline fresh;
    fresh.setGpuConfig(GpuMode::Off);
    require(fresh.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "fresh setProcessingVersion");
    fresh.setInteractivePreview(true);
    fresh.setViewportPreview(true);
    require(fresh.setAtmosphere(AtmosphereOptions{0.85f, 0.0f, 0.35f}) == RenderStatus::Ok, "fresh setAtmosphere");
    OwnedPixelBuffer cpuRef;
    require(fresh.process(p2, &cpuRef) == RenderStatus::Ok, "fresh CPU reference render failed");
    const int diff2 = maxByteDiff(out2, cpuRef);
    require(diff2 <= maxAllowedDiff,
        "cached clarity output matches CPU reference (maxDiff=" + std::to_string(diff2) + ")");

    // 3. Changing pre-clarity contrast invalidates ClarityField and triggers rebuild (count -> 2).
    const auto p3 = makePreviewParams(rawPath, 0.0f, 1.25f);
    OwnedPixelBuffer out3;
    require(cached.process(p3, &out3) == RenderStatus::Ok, "third clarity render failed");
    require(cached.clarityFieldBuilds() == 2,
        "pre-clarity contrast edit must invalidate ClarityField (builds=" +
        std::to_string(cached.clarityFieldBuilds()) + ")");

    // Parity on invalidated rebuild too.
    OwnedPixelBuffer cpuRef3;
    require(fresh.process(p3, &cpuRef3) == RenderStatus::Ok, "fresh CPU reference 3 failed");
    const int diff3 = maxByteDiff(out3, cpuRef3);
    require(diff3 <= maxAllowedDiff,
        "rebuilt clarity output matches CPU reference (maxDiff=" + std::to_string(diff3) + ")");
}

} // namespace

int main() {
    try {
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        verifyClarityCacheMode(rawPath, GpuMode::Off, 1);
        verifyClarityCacheMode(rawPath, GpuMode::Auto, 2);
        std::cout << "PASS: ClarityField cache reuses across clarity/texture/sharpening and invalidates on pre-clarity contrast\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
