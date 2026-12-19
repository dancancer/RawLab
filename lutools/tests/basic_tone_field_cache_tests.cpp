#include "pipeline/sdr/pipeline.h"
#include "sony2fuji/common.h"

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

RenderParams makeParams(const std::string& rawPath, float exposureEV, float brightness,
    RenderWhiteBalanceMode wbMode = RenderWhiteBalanceMode::Camera,
    float temperature = 6500.0f, float tint = 0.0f) {
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.inputPath = rawPath;
    params.wbMode = wbMode;
    params.temperature = temperature;
    params.tint = tint;
    params.exposureEV = exposureEV;
    params.brightness = brightness;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.highlights = -0.35f;
    params.shadows = 0.25f;
    params.intent = RenderIntent::Preview;
    params.sizeMode = RenderSizeMode::LimitLongEdge;
    params.longEdge = 256;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    return params;
}

void verifyCachedMatchesUncached(const std::string& rawPath, GpuMode gpuMode, bool viewportPreview) {
    Pipeline cached;
    cached.setGpuConfig(gpuMode);
    require(cached.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "setProcessingVersion");
    cached.setInteractivePreview(viewportPreview);
    cached.setViewportPreview(viewportPreview);

    struct SweepCase {
        float ev;
        float brightness;
    };
    const std::vector<SweepCase> cases = {
        {0.0f, 1.0f},
        {-2.0f, 1.0f},
        {-0.75f, 1.0f},
        {0.75f, 1.0f},
        {1.5f, 1.0f},
        {0.5f, 0.8f},
        {0.5f, 1.3f},
        {0.5f, 1.3f},
        {-1.25f, 0.9f},
    };

    for (size_t i = 0; i < cases.size(); ++i) {
        const auto& c = cases[i];
        const auto params = makeParams(rawPath, c.ev, c.brightness);
        OwnedPixelBuffer cachedBuf;
        require(cached.process(params, &cachedBuf) == RenderStatus::Ok, "cached render failed");
        require(cached.basicToneFieldBuildCount() == 1,
            "exposure/brightness sweep must not rebuild BasicToneV3Field (builds=" +
            std::to_string(cached.basicToneFieldBuildCount()) + ")");

        Pipeline fresh;
        fresh.setGpuConfig(gpuMode);
        require(fresh.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "fresh setProcessingVersion");
        fresh.setInteractivePreview(viewportPreview);
        fresh.setViewportPreview(viewportPreview);
        OwnedPixelBuffer freshBuf;
        require(fresh.process(params, &freshBuf) == RenderStatus::Ok, "fresh render failed");
        require(fresh.basicToneFieldBuildCount() == 1, "fresh build count");

        require(cachedBuf.width == freshBuf.width && cachedBuf.height == freshBuf.height &&
            cachedBuf.sizeBytes == freshBuf.sizeBytes && cachedBuf.data != nullptr && freshBuf.data != nullptr,
            "buffer dimensions match");
        const auto* cachedBytes = static_cast<const uint8_t*>(cachedBuf.data);
        const auto* freshBytes = static_cast<const uint8_t*>(freshBuf.data);
        int maxDiff = 0;
        for (size_t p = 0; p < cachedBuf.sizeBytes; ++p) {
            maxDiff = std::max(maxDiff, std::abs(int(cachedBytes[p]) - int(freshBytes[p])));
        }
        require(maxDiff <= 1, "cached field exposure sweep matches fresh uncached reference (maxDiff=" +
            std::to_string(maxDiff) + ")");
    }

    // Non-positive brightness is rejected cleanly without corrupting cache state.
    {
        const auto zeroParams = makeParams(rawPath, 0.0f, 0.0f);
        OwnedPixelBuffer cachedBuf;
        require(cached.process(zeroParams, &cachedBuf) == RenderStatus::InvalidArgument,
            "zero brightness is rejected as InvalidArgument");
        const auto validAfterZero = makeParams(rawPath, 0.25f, 1.0f);
        require(cached.process(validAfterZero, &cachedBuf) == RenderStatus::Ok,
            "cache remains valid after rejected zero brightness");
        require(cached.basicToneFieldBuildCount() == 1,
            "cache count remains 1 after rejected zero brightness");
    }

    // Changing WB (Relative mode) must invalidate unitWB in baseKey and preserve exact parity.
    {
        const uint64_t buildsBeforeWb = cached.basicToneFieldBuildCount();
        const auto wbParams = makeParams(rawPath, 0.5f, 1.0f, RenderWhiteBalanceMode::Relative, 4200.0f, 18.0f);
        OwnedPixelBuffer cachedBuf;
        require(cached.process(wbParams, &cachedBuf) == RenderStatus::Ok, "relative WB render failed");
        require(cached.basicToneFieldBuildCount() == buildsBeforeWb + 1,
            "Relative WB change must rebuild BasicToneV3Field when unitWB changes");

        Pipeline fresh;
        fresh.setGpuConfig(gpuMode);
        require(fresh.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "fresh WB");
        fresh.setInteractivePreview(viewportPreview);
        fresh.setViewportPreview(viewportPreview);
        OwnedPixelBuffer freshBuf;
        require(fresh.process(wbParams, &freshBuf) == RenderStatus::Ok, "fresh WB render failed");
        require(cachedBuf.sizeBytes == freshBuf.sizeBytes && cachedBuf.data != nullptr && freshBuf.data != nullptr,
            "WB buffer sizes match");
        const auto* cachedBytes = static_cast<const uint8_t*>(cachedBuf.data);
        const auto* freshBytes = static_cast<const uint8_t*>(freshBuf.data);
        int maxDiff = 0;
        for (size_t p = 0; p < cachedBuf.sizeBytes; ++p) {
            maxDiff = std::max(maxDiff, std::abs(int(cachedBytes[p]) - int(freshBytes[p])));
        }
        require(maxDiff <= 1, "Relative WB matches fresh reference");

        // Sweeping exposure at the new Relative WB must reuse the cached unitWB field again.
        const uint64_t buildsAfterWb = cached.basicToneFieldBuildCount();
        const auto wbEv2 = makeParams(rawPath, -1.0f, 1.15f, RenderWhiteBalanceMode::Relative, 4200.0f, 18.0f);
        OwnedPixelBuffer cachedEv2;
        require(cached.process(wbEv2, &cachedEv2) == RenderStatus::Ok, "relative WB ev2 failed");
        require(cached.basicToneFieldBuildCount() == buildsAfterWb,
            "exposure drag under Relative WB reuses unitWB baseField");
    }
}

} // namespace

int main() {
    try {
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        verifyCachedMatchesUncached(rawPath, GpuMode::Off, false);
        verifyCachedMatchesUncached(rawPath, GpuMode::Off, true);
        verifyCachedMatchesUncached(rawPath, GpuMode::Auto, false);
        verifyCachedMatchesUncached(rawPath, GpuMode::Auto, true);
        std::cout << "PASS: BasicToneV3Field cache decouples scalar exposure across CPU/Auto and viewport/preview\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
