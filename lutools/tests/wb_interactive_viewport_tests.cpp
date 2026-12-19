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

bool buffersEqual(const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
    return a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes &&
        a.data != nullptr && b.data != nullptr &&
        std::memcmp(a.data, b.data, a.sizeBytes) == 0;
}

RenderParams makeBaseParams(const std::string& rawPath, uint32_t longEdge, bool withBasicTone) {
    RenderParams params;
    params.inputType = RenderInputType::Raw;
    params.inputPath = rawPath;
    params.wbMode = RenderWhiteBalanceMode::Camera;
    params.temperature = 6500.0f;
    params.tint = 0.0f;
    params.exposureEV = 0.0f;
    params.brightness = 1.0f;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    if (withBasicTone) {
        params.highlights = -0.45f;
        params.shadows = 0.55f;
    }
    params.intent = RenderIntent::Preview;
    params.sizeMode = RenderSizeMode::LimitLongEdge;
    params.longEdge = longEdge;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    return params;
}

void verifyWbSequence(const std::string& rawPath, uint32_t longEdge, bool withAtmosphereAndTone) {
    Pipeline cpuPipe;
    Pipeline autoPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    autoPipe.setGpuConfig(GpuMode::Auto);
    for (auto* p : {&cpuPipe, &autoPipe}) {
        require(p->setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "setProcessingVersion");
        p->setInteractivePreview(true);
        p->setViewportPreview(true);
        if (withAtmosphereAndTone) {
            require(p->setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "setAtmosphere");
        }
    }

    auto rp = makeBaseParams(rawPath, longEdge, withAtmosphereAndTone);
    OwnedPixelBuffer cpu1, auto1;
    require(cpuPipe.process(rp, &cpu1) == RenderStatus::Ok, "step1 Camera CPU");
    require(autoPipe.process(rp, &auto1) == RenderStatus::Ok, "step1 Camera Auto");
    const bool gpuActive = autoPipe.lastBackend() != RenderBackend::Cpu;
    const bool metalActive = autoPipe.lastBackend() == RenderBackend::Metal;

    Pipeline forcePipe;
    if (gpuActive) {
        forcePipe.setGpuConfig(GpuMode::Force);
        require(forcePipe.setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "force setProcessingVersion");
        forcePipe.setInteractivePreview(true);
        forcePipe.setViewportPreview(true);
        if (withAtmosphereAndTone) {
            require(forcePipe.setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "force setAtmosphere");
        }
        OwnedPixelBuffer force1;
        require(forcePipe.process(rp, &force1) == RenderStatus::Ok, "step1 Camera Force");
        require(maxByteDiff(force1, cpu1) <= 2, "step1 Camera Force vs CPU parity");
    }
    require(maxByteDiff(auto1, cpu1) <= 2, "step1 Camera Auto vs CPU parity");

    const uint64_t decBaseCpu = cpuPipe.rawDecodeCount();
    const uint64_t decBaseGpu = autoPipe.rawDecodeCount();
    const uint64_t upBaseMetal = metalActive ? autoPipe.metalSourceUploads() : 0;

    auto verifyStep = [&](const char* label, const RenderParams& nextRp,
                          const OwnedPixelBuffer& prevCpu, const OwnedPixelBuffer& prevAuto,
                          OwnedPixelBuffer& outCpu, OwnedPixelBuffer& outAuto,
                          uint64_t stepIdx) {
        const uint64_t prevBtGpu = autoPipe.basicToneFieldBuildCount();
        const uint64_t prevDehazeGpu = autoPipe.dehazeAnalysisBuilds();
        const uint64_t prevClarityGpu = autoPipe.clarityFieldBuilds();
        const uint64_t prevBtCpu = cpuPipe.basicToneFieldBuildCount();
        const uint64_t prevDehazeCpu = cpuPipe.dehazeAnalysisBuilds();
        const uint64_t prevClarityCpu = cpuPipe.clarityFieldBuilds();

        require(cpuPipe.process(nextRp, &outCpu) == RenderStatus::Ok, std::string(label) + " CPU");
        require(autoPipe.process(nextRp, &outAuto) == RenderStatus::Ok, std::string(label) + " Auto");
        require(cpuPipe.rawDecodeCount() == decBaseCpu, std::string(label) + " CPU preserves wbMatrixShortcut decode count");
        require(autoPipe.rawDecodeCount() == decBaseGpu, std::string(label) + " Auto preserves wbMatrixShortcut decode count");
        require(!buffersEqual(outCpu, prevCpu), std::string(label) + " CPU pixels changed on WB transition");
        require(!buffersEqual(outAuto, prevAuto), std::string(label) + " Auto pixels changed on WB transition");
        const int diffAuto = maxByteDiff(outAuto, outCpu);
        require(diffAuto <= 2, std::string(label) + " Auto vs CPU maxDiff=" + std::to_string(diffAuto));

        if (withAtmosphereAndTone) {
            require(cpuPipe.basicToneFieldBuildCount() == prevBtCpu + 1,
                std::string(label) + " CPU BasicToneV3Field rebuilt on WB change");
            require(cpuPipe.dehazeAnalysisBuilds() == prevDehazeCpu + 1,
                std::string(label) + " CPU DehazeAnalysis rebuilt on WB change");
            require(cpuPipe.clarityFieldBuilds() == prevClarityCpu + 1,
                std::string(label) + " CPU ClarityField rebuilt on WB change");
            if (gpuActive) {
                require(autoPipe.basicToneFieldBuildCount() == prevBtGpu + 1,
                    std::string(label) + " GPU BasicToneV3Field rebuilt on WB change");
                require(autoPipe.dehazeAnalysisBuilds() == prevDehazeGpu + 1,
                    std::string(label) + " GPU DehazeAnalysis rebuilt on WB change");
                require(autoPipe.clarityFieldBuilds() == prevClarityGpu + 1,
                    std::string(label) + " GPU ClarityField rebuilt on WB change");
            }
        }
        if (gpuActive) {
            OwnedPixelBuffer outForce;
            require(forcePipe.process(nextRp, &outForce) == RenderStatus::Ok, std::string(label) + " Force");
            require(forcePipe.rawDecodeCount() == decBaseGpu, std::string(label) + " Force preserves decode count");
            const int diffForce = maxByteDiff(outForce, outCpu);
            require(diffForce <= 2, std::string(label) + " Force vs CPU maxDiff=" + std::to_string(diffForce));
        }
        (void)stepIdx;
    };

    // 2. Camera -> Temperature 4100K/+25
    rp.wbMode = RenderWhiteBalanceMode::Temperature;
    rp.temperature = 4100.0f;
    rp.tint = 25.0f;
    OwnedPixelBuffer cpu2, auto2;
    verifyStep("cam_to_temp4100", rp, cpu1, auto1, cpu2, auto2, 2);

    // 3. Temperature 4100K/+25 -> Temperature 7800K/-20
    rp.temperature = 7800.0f;
    rp.tint = -20.0f;
    OwnedPixelBuffer cpu3, auto3;
    verifyStep("temp4100_to_temp7800", rp, cpu2, auto2, cpu3, auto3, 3);

    // 4. Temperature -> Custom {2.0, 1.0, 1.4}
    rp.wbMode = RenderWhiteBalanceMode::Custom;
    rp.wbMul = {2.0f, 1.0f, 1.4f};
    OwnedPixelBuffer cpu4, auto4;
    verifyStep("temp7800_to_custom1", rp, cpu3, auto3, cpu4, auto4, 4);

    // 5. Custom {2.0, 1.0, 1.4} -> Custom {1.2, 1.0, 2.5}
    rp.wbMul = {1.2f, 1.0f, 2.5f};
    OwnedPixelBuffer cpu5, auto5;
    verifyStep("custom1_to_custom2", rp, cpu4, auto4, cpu5, auto5, 5);

    // 6. Settle (interactivePreview = false): must perform exact WB-before-demosaic decode & re-upload,
    //    matching fresh cold pipelines with maxDiff <= 1 (0 on CPU/Metal).
    const uint64_t vpBeforeSettle = autoPipe.viewportResizeBuilds();
    cpuPipe.setInteractivePreview(false);
    autoPipe.setInteractivePreview(false);
    OwnedPixelBuffer cpuSettled, autoSettled;
    require(cpuPipe.process(rp, &cpuSettled) == RenderStatus::Ok, "settled CPU");
    require(autoPipe.process(rp, &autoSettled) == RenderStatus::Ok, "settled Auto");
    require(cpuPipe.rawDecodeCount() == decBaseCpu + 1, "settled CPU re-decodes exact WB");
    require(autoPipe.rawDecodeCount() == decBaseGpu + 1, "settled Auto re-decodes exact WB");
    if (metalActive) {
        require(autoPipe.metalSourceUploads() == upBaseMetal + 1,
            "settled Metal re-uploads exact WB source buffer");
    }
    if (longEdge == 48) {
        require(autoPipe.viewportResizeBuilds() == vpBeforeSettle + 1,
            "settled downsampled viewport rebuilds viewportRawCache_");
    }

    Pipeline coldCpu, coldAuto;
    coldCpu.setGpuConfig(GpuMode::Off);
    coldAuto.setGpuConfig(GpuMode::Auto);
    for (auto* p : {&coldCpu, &coldAuto}) {
        require(p->setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "cold setProcessingVersion");
        p->setInteractivePreview(false);
        p->setViewportPreview(true);
        if (withAtmosphereAndTone) {
            require(p->setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "cold setAtmosphere");
        }
    }
    OwnedPixelBuffer cpuCold, autoCold;
    require(coldCpu.process(rp, &cpuCold) == RenderStatus::Ok, "cold CPU");
    require(coldAuto.process(rp, &autoCold) == RenderStatus::Ok, "cold Auto");
    require(maxByteDiff(cpuSettled, cpuCold) == 0, "settled CPU matches cold CPU byte-for-byte");
    const int settledAutoDiff = maxByteDiff(autoSettled, autoCold);
    require(settledAutoDiff <= 1, "settled Auto matches cold Auto (maxDiff=" + std::to_string(settledAutoDiff) + ")");
    require(maxByteDiff(autoSettled, cpuSettled) <= 2, "settled Auto vs CPU parity");

    if (gpuActive) {
        forcePipe.setInteractivePreview(false);
        OwnedPixelBuffer forceSettled;
        require(forcePipe.process(rp, &forceSettled) == RenderStatus::Ok, "settled Force");
        require(forcePipe.rawDecodeCount() == decBaseGpu + 1, "settled Force re-decodes exact WB");
        if (metalActive) {
            require(forcePipe.metalSourceUploads() == upBaseMetal + 1,
                "settled Force Metal re-uploads exact WB source buffer");
        }
        require(maxByteDiff(forceSettled, autoCold) <= 1, "settled Force matches cold GPU");
    }
}

void verifyHalfSizeToAtmosphereTransition(const std::string& rawPath) {
    // When BasicToneV3 starts with a half-size proxy (longEdge=48, 64x48) and Atmosphere turns on
    // simultaneously with a WB change, wbMatrixShortcutUsed must NOT feed a half-size proxy to Atmosphere.
    Pipeline cpuPipe, autoPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    autoPipe.setGpuConfig(GpuMode::Auto);
    for (auto* p : {&cpuPipe, &autoPipe}) {
        require(p->setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "half->atm v3");
        p->setInteractivePreview(true);
        p->setViewportPreview(true);
    }

    auto rp = makeBaseParams(rawPath, 48u, true);
    OwnedPixelBuffer c1, a1;
    require(cpuPipe.process(rp, &c1) == RenderStatus::Ok, "half->atm step1 CPU");
    require(autoPipe.process(rp, &a1) == RenderStatus::Ok, "half->atm step1 Auto");
    const uint64_t decAfterHalf = autoPipe.rawDecodeCount();

    for (auto* p : {&cpuPipe, &autoPipe}) {
        require(p->setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "enable atmosphere");
    }
    rp.wbMode = RenderWhiteBalanceMode::Temperature;
    rp.temperature = 4100.0f;
    rp.tint = 25.0f;
    OwnedPixelBuffer c2, a2;
    require(cpuPipe.process(rp, &c2) == RenderStatus::Ok, "half->atm step2 CPU");
    require(autoPipe.process(rp, &a2) == RenderStatus::Ok, "half->atm step2 Auto");
    require(autoPipe.rawDecodeCount() == decAfterHalf + 1,
        "enabling Atmosphere with WB change on half-size cache must upgrade to full-res decode");

    Pipeline freshCpu, freshAuto;
    freshCpu.setGpuConfig(GpuMode::Off);
    freshAuto.setGpuConfig(GpuMode::Auto);
    for (auto* p : {&freshCpu, &freshAuto}) {
        require(p->setProcessingVersion(ProcessingVersion::BasicV3) == RenderStatus::Ok, "fresh half->atm v3");
        p->setInteractivePreview(true);
        p->setViewportPreview(true);
        require(p->setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "fresh enable atmosphere");
    }
    OwnedPixelBuffer fc2, fa2;
    require(freshCpu.process(rp, &fc2) == RenderStatus::Ok, "fresh half->atm CPU");
    require(freshAuto.process(rp, &fa2) == RenderStatus::Ok, "fresh half->atm Auto");
    require(maxByteDiff(c2, fc2) == 0, "half->atm CPU matches cold CPU byte-for-byte");
    require(maxByteDiff(a2, fa2) <= 1, "half->atm Auto matches cold Auto");
    require(maxByteDiff(a2, c2) <= 2, "half->atm Auto vs CPU parity");
}

} // namespace

int main() {
    try {
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        for (uint32_t edge : {48u, 256u}) {
            verifyWbSequence(rawPath, edge, false);
            verifyWbSequence(rawPath, edge, true);
        }
        verifyHalfSizeToAtmosphereTransition(rawPath);
        std::cout << "PASS: interactive+viewport WB transitions preserve GPU/CPU parity, cache invalidation, and settled exactness\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
