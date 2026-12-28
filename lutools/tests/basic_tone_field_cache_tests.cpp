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

        const uint64_t buildsAfterWb = cached.basicToneFieldBuildCount();
        const auto wbEv2 = makeParams(rawPath, -1.0f, 1.15f, RenderWhiteBalanceMode::Relative, 4200.0f, 18.0f);
        OwnedPixelBuffer cachedEv2;
        require(cached.process(wbEv2, &cachedEv2) == RenderStatus::Ok, "relative WB ev2 failed");
        require(cached.basicToneFieldBuildCount() == buildsAfterWb,
            "exposure drag under Relative WB reuses unitWB baseField");
    }
}

void verifyV4V5FieldSwitchIsolation(const std::string& rawPath, GpuMode gpuMode) {
    Pipeline pipe;
    pipe.setGpuConfig(gpuMode);
    auto params = makeParams(rawPath, 0.2f, 1.0f);
    params.highlights = -0.7f;
    params.shadows = 0.8f;

    auto renderFresh = [&](ProcessingVersion pv) {
        Pipeline fresh;
        fresh.setGpuConfig(gpuMode);
        require(fresh.setProcessingVersion(pv) == RenderStatus::Ok, "fresh setProcessingVersion");
        OwnedPixelBuffer buf;
        require(fresh.process(params, &buf) == RenderStatus::Ok, "fresh render");
        return buf;
    };
    const auto refV4 = renderFresh(ProcessingVersion::FrontEndV4);
    const auto refV5 = renderFresh(ProcessingVersion::BasicV5);
    auto maxBufDiff = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
        require(a.sizeBytes == b.sizeBytes && a.data && b.data, "matching sizes");
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        int md = 0;
        for (size_t i = 0; i < a.sizeBytes; ++i) md = std::max(md, std::abs(int(pa[i]) - int(pb[i])));
        return md;
    };
    require(maxBufDiff(refV4, refV5) >= 4, "v4 and v5 shadows/highlights outputs must differ on RAW");

    const ProcessingVersion seq[4] = {
        ProcessingVersion::FrontEndV4, ProcessingVersion::BasicV5,
        ProcessingVersion::FrontEndV4, ProcessingVersion::BasicV5
    };
    uint64_t prevBuilds = 0;
    for (int step = 0; step < 4; ++step) {
        require(pipe.setProcessingVersion(seq[step]) == RenderStatus::Ok, "switch setProcessingVersion");
        OwnedPixelBuffer out;
        require(pipe.process(params, &out) == RenderStatus::Ok, "switched render");
        const auto& ref = (seq[step] == ProcessingVersion::BasicV5) ? refV5 : refV4;
        const int diff = maxBufDiff(out, ref);
        require(diff <= 1, "v4<->v5 switch must not cross-contaminate basic field cache (diff=" +
            std::to_string(diff) + ")");
        const uint64_t builds = pipe.basicToneFieldBuildCount();
        require(builds == prevBuilds + 1, "switching between v4 and v5 must rebuild basic field");
        prevBuilds = builds;
    }
}

}

int main() {
    try {
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        verifyCachedMatchesUncached(rawPath, GpuMode::Off, false);
        verifyCachedMatchesUncached(rawPath, GpuMode::Off, true);
        verifyCachedMatchesUncached(rawPath, GpuMode::Auto, false);
        verifyCachedMatchesUncached(rawPath, GpuMode::Auto, true);
        verifyV4V5FieldSwitchIsolation(rawPath, GpuMode::Off);
        verifyV4V5FieldSwitchIsolation(rawPath, GpuMode::Auto);
        std::cout << "PASS: BasicToneV3Field cache decouples scalar exposure and isolates v4/v5 across CPU/Auto\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
