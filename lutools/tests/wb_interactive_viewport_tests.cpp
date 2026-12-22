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

    rp.wbMode = RenderWhiteBalanceMode::Temperature;
    rp.temperature = 4100.0f;
    rp.tint = 25.0f;
    OwnedPixelBuffer cpu2, auto2;
    verifyStep("cam_to_temp4100", rp, cpu1, auto1, cpu2, auto2, 2);

    rp.temperature = 7800.0f;
    rp.tint = -20.0f;
    OwnedPixelBuffer cpu3, auto3;
    verifyStep("temp4100_to_temp7800", rp, cpu2, auto2, cpu3, auto3, 3);

    rp.wbMode = RenderWhiteBalanceMode::Custom;
    rp.wbMul = {2.0f, 1.0f, 1.4f};
    OwnedPixelBuffer cpu4, auto4;
    verifyStep("temp7800_to_custom1", rp, cpu3, auto3, cpu4, auto4, 4);

    rp.wbMul = {1.2f, 1.0f, 2.5f};
    OwnedPixelBuffer cpu5, auto5;
    verifyStep("custom1_to_custom2", rp, cpu4, auto4, cpu5, auto5, 5);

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
    require(autoPipe.rawDecodeCount() == decAfterHalf,
        "enabling Atmosphere with interactive WB change on covering half-size cache must reuse WB matrix shortcut with 0 extra decodes");
    require(maxByteDiff(a2, c2) <= 2, "half->atm interactive Auto vs CPU parity");

    // Requesting a target larger than half-size must upgrade to full-res decode and match cold exact render.
    rp.longEdge = 256u;
    OwnedPixelBuffer cLarge, aLarge;
    require(cpuPipe.process(rp, &cLarge) == RenderStatus::Ok, "half->atm large CPU");
    require(autoPipe.process(rp, &aLarge) == RenderStatus::Ok, "half->atm large Auto");
    require(autoPipe.rawDecodeCount() == decAfterHalf + 1,
        "requesting preview target larger than half-size cache must upgrade to full-res decode");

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
    require(maxByteDiff(cLarge, fc2) == 0, "half->atm upgraded CPU matches cold CPU byte-for-byte");
    require(maxByteDiff(aLarge, fa2) <= 1, "half->atm upgraded Auto matches cold Auto");
    require(maxByteDiff(aLarge, cLarge) <= 2, "half->atm upgraded Auto vs CPU parity");
}

void verifyWaveletAtmosphereGeometryWbShortcut(const std::string& rawPath) {
    Pipeline cpuPipe, autoPipe;
    cpuPipe.setGpuConfig(GpuMode::Off);
    autoPipe.setGpuConfig(GpuMode::Auto);
    GeometryOptions geom{};
    geom.straighten_degrees = 2.0f;
    for (auto* p : {&cpuPipe, &autoPipe}) {
        require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "wav+atm+geom v4");
        require(p->setWaveletDenoise(true, 0.0f, 46.0f, 50.0f) == RenderStatus::Ok, "enable wavelet");
        require(p->setAtmosphere(AtmosphereOptions{0.65f, 0.30f, 0.25f}) == RenderStatus::Ok, "enable atmosphere");
        require(p->setGeometry(geom) == RenderStatus::Ok, "enable geometry");
        p->setInteractivePreview(false);
        p->setViewportPreview(true);
    }

    auto rp = makeBaseParams(rawPath, 96u, true);
    OwnedPixelBuffer c0, a0;
    require(cpuPipe.process(rp, &c0) == RenderStatus::Ok, "wav+atm+geom Camera CPU");
    require(autoPipe.process(rp, &a0) == RenderStatus::Ok, "wav+atm+geom Camera Auto");
    require(maxByteDiff(a0, c0) <= 2, "wav+atm+geom Camera GPU/CPU parity");

    const uint64_t decCpu = cpuPipe.rawDecodeCount();
    const uint64_t decAuto = autoPipe.rawDecodeCount();
    const auto wavCpu0 = cpuPipe.waveletCacheDiagnostics();
    const auto wavAuto0 = autoPipe.waveletCacheDiagnostics();

    cpuPipe.setInteractivePreview(true);
    autoPipe.setInteractivePreview(true);
    rp.wbMode = RenderWhiteBalanceMode::Temperature;
    rp.temperature = 4100.0f;
    rp.tint = 25.0f;
    OwnedPixelBuffer c1, a1;
    require(cpuPipe.process(rp, &c1) == RenderStatus::Ok, "wav+atm+geom inter 4100K CPU");
    require(autoPipe.process(rp, &a1) == RenderStatus::Ok, "wav+atm+geom inter 4100K Auto");

    rp.temperature = 7800.0f;
    rp.tint = -20.0f;
    OwnedPixelBuffer c2, a2;
    require(cpuPipe.process(rp, &c2) == RenderStatus::Ok, "wav+atm+geom inter 7800K CPU");
    require(autoPipe.process(rp, &a2) == RenderStatus::Ok, "wav+atm+geom inter 7800K Auto");

    require(cpuPipe.rawDecodeCount() == decCpu && autoPipe.rawDecodeCount() == decAuto,
        "interactive WB with wavelet+atmosphere+geometry must trigger 0 extra RAW decodes");
    const auto wavCpu1 = cpuPipe.waveletCacheDiagnostics();
    const auto wavAuto1 = autoPipe.waveletCacheDiagnostics();
    require(wavCpu1.filterRuns == wavCpu0.filterRuns && wavAuto1.filterRuns == wavAuto0.filterRuns,
        "interactive WB with wavelet must trigger 0 extra wavelet filter runs");
    require(wavCpu1.outputHits == wavCpu0.outputHits + 2 && wavAuto1.outputHits == wavAuto0.outputHits + 2,
        "interactive WB with wavelet must hit wavelet output cache on both ticks");
    require(!buffersEqual(c1, c0) && !buffersEqual(c2, c1),
        "commuted wavelet WB matrix must noticeably update output colors");
    require(maxByteDiff(a1, c1) <= 2 && maxByteDiff(a2, c2) <= 2,
        "commuted wavelet WB matrix preserves GPU/CPU parity");
}

void verifyFrontEndV4FitToWindowOptionBAndFinalParity(const std::string& rawPath) {
    Pipeline pipe, coldFinalPipe;
    pipe.setGpuConfig(GpuMode::Auto);
    coldFinalPipe.setGpuConfig(GpuMode::Auto);
    for (auto* p : {&pipe, &coldFinalPipe}) {
        require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "optB v4");
        require(p->setWaveletDenoise(true, 0.0f, 46.0f, 50.0f) == RenderStatus::Ok, "optB wavelet");
        require(p->setAtmosphere(AtmosphereOptions{0.4f, 0.2f, 0.0f}) == RenderStatus::Ok, "optB atmosphere");
        p->setInteractivePreview(false);
        p->setViewportPreview(true);
    }

    auto rp = makeBaseParams(rawPath, 48u, true);
    OwnedPixelBuffer camBuf;
    require(pipe.process(rp, &camBuf) == RenderStatus::Ok, "optB initial Camera");
    const uint64_t decAfterCam = pipe.rawDecodeCount();

    rp.wbMode = RenderWhiteBalanceMode::Temperature;
    rp.temperature = 4100.0f;
    rp.tint = 25.0f;
    OwnedPixelBuffer optBBuf;
    require(pipe.process(rp, &optBBuf) == RenderStatus::Ok, "optB fit-to-window WB release");
    require(pipe.rawDecodeCount() == decAfterCam + 1, "optB fit-to-window WB release decodes once");

    // Final export must upgrade from Option B (:interactive) to exact (:exact) and match a cold Final render.
    auto finalRp = rp;
    finalRp.intent = RenderIntent::Final;
    finalRp.sizeMode = RenderSizeMode::LimitLongEdge;
    finalRp.longEdge = 64u;
    OwnedPixelBuffer sessionFinal, coldFinal;
    require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "session Final after optB");
    require(pipe.rawDecodeCount() == decAfterCam + 2,
        "Final export after Option B preview must upgrade to full exact decode");
    require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "cold Final");
    require(maxByteDiff(sessionFinal, coldFinal) <= 1,
        "Final export after Option B preview must match cold Final render");
}

void verifyFrontEndV4CustomWbFullResOptionBAndCameraExact(const std::string& rawPath) {
    // 1. FrontEndV4 Camera WB + Preview exposure stays exact (DualAAHDVNG) so fit-to-window matches Final/Native.
    {
        Pipeline pipe, coldFinalPipe;
        pipe.setGpuConfig(GpuMode::Auto);
        coldFinalPipe.setGpuConfig(GpuMode::Auto);
        for (auto* p : {&pipe, &coldFinalPipe}) {
            require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "camExact v4");
            p->setRawExposureMode(RawExposureMode::Preview);
            p->setInteractivePreview(false);
            p->setViewportPreview(true);
        }
        auto rp = makeBaseParams(rawPath, 48u, false);
        OwnedPixelBuffer previewBuf;
        require(pipe.process(rp, &previewBuf) == RenderStatus::Ok, "camExact initial Camera Preview");
        require(pipe.rawDecodeCount() == 1, "camExact initial open decodes once");

        auto finalRp = rp;
        finalRp.intent = RenderIntent::Final;
        finalRp.longEdge = 64u;
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "camExact Final reuses exact cache");
        require(pipe.rawDecodeCount() == 1,
            "FrontEndV4 Camera+Preview open decodes exact once and reuses it for Final");
        require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "camExact cold Final");
        require(maxByteDiff(sessionFinal, coldFinal) <= 1, "camExact Final matches cold Final");
    }

    // 2. FrontEndV4 custom Temperature WB + Preview exposure uses full-res Option B even above half-width (< native),
    //    and upgrades cleanly to exact on Final matching cold Final.
    {
        Pipeline pipe, coldFinalPipe;
        pipe.setGpuConfig(GpuMode::Auto);
        coldFinalPipe.setGpuConfig(GpuMode::Auto);
        for (auto* p : {&pipe, &coldFinalPipe}) {
            require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "tempOptB v4");
            p->setRawExposureMode(RawExposureMode::Preview);
            p->setInteractivePreview(false);
            p->setViewportPreview(true);
        }
        auto rp = makeBaseParams(rawPath, 96u, false);
        rp.wbMode = RenderWhiteBalanceMode::Temperature;
        rp.temperature = 4370.0f;
        rp.tint = -24.0f;
        OwnedPixelBuffer previewBuf;
        require(pipe.process(rp, &previewBuf) == RenderStatus::Ok, "tempOptB fit-to-window open");
        require(pipe.rawDecodeCount() == 1, "tempOptB decodes once");

        auto finalRp = rp;
        finalRp.intent = RenderIntent::Final;
        finalRp.longEdge = 96u;
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "tempOptB Final upgrade");
        require(pipe.rawDecodeCount() == 2,
            "FrontEndV4 Temperature+Preview fit-to-window open uses Option B and upgrades to exact on Final");
        require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "tempOptB cold Final");
        require(maxByteDiff(sessionFinal, coldFinal) <= 1, "tempOptB Final matches cold Final");
    }
}

void verifyColdInteractiveHalfSizeProgressiveUpgrade(const std::string& rawPath) {
    // 1. Cold FrontEndV4 Camera+Preview interactive open uses half-size (:interactive),
    //    then exact preview upgrades to :exact (DualAAHDVNG), and Final reuses :exact with 0 extra decodes.
    {
        Pipeline pipe, coldFinalPipe;
        pipe.setGpuConfig(GpuMode::Auto);
        coldFinalPipe.setGpuConfig(GpuMode::Auto);
        for (auto* p : {&pipe, &coldFinalPipe}) {
            require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "progCam v4");
            p->setRawExposureMode(RawExposureMode::Preview);
            p->setViewportPreview(true);
        }
        auto rp = makeBaseParams(rawPath, 48u, false);
        pipe.setInteractivePreview(true);
        OwnedPixelBuffer stage1Buf;
        require(pipe.process(rp, &stage1Buf) == RenderStatus::Ok, "progCam stage1");
        require(pipe.rawDecodeCount() == 1, "progCam stage1 decodes half-size once");

        pipe.setInteractivePreview(false);
        OwnedPixelBuffer stage2Buf;
        require(pipe.process(rp, &stage2Buf) == RenderStatus::Ok, "progCam stage2");
        require(pipe.rawDecodeCount() == 2,
            "progCam stage2 upgrades from cold half-size (:interactive) to exact (:exact)");

        // Subsequent interactive preview on warm :exact cache must NOT downgrade or re-decode.
        pipe.setInteractivePreview(true);
        OwnedPixelBuffer warmInterBuf;
        require(pipe.process(rp, &warmInterBuf) == RenderStatus::Ok, "progCam warm interactive");
        require(pipe.rawDecodeCount() == 2,
            "warm exact cache must not be downgraded by subsequent interactive preview");

        auto finalRp = rp;
        finalRp.intent = RenderIntent::Final;
        finalRp.longEdge = 64u;
        pipe.setInteractivePreview(false);
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "progCam Final");
        require(pipe.rawDecodeCount() == 2, "progCam Final reuses stage2 exact cache with 0 extra decodes");
        require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "progCam cold Final");
        require(maxByteDiff(sessionFinal, coldFinal) <= 1, "progCam Final matches cold Final");
    }

    // 2. Cold FrontEndV4 custom Temperature WB + Preview interactive open uses half-size (:interactive),
    //    Stage 2 exact viewport upgrades to full-res Option B (:viewport-fast) without key collision,
    //    and Final upgrades cleanly to :exact matching cold Final.
    {
        Pipeline pipe, coldFinalPipe;
        pipe.setGpuConfig(GpuMode::Auto);
        coldFinalPipe.setGpuConfig(GpuMode::Auto);
        for (auto* p : {&pipe, &coldFinalPipe}) {
            require(p->setProcessingVersion(ProcessingVersion::FrontEndV4) == RenderStatus::Ok, "progTemp v4");
            p->setRawExposureMode(RawExposureMode::Preview);
            p->setViewportPreview(true);
        }
        auto rp = makeBaseParams(rawPath, 48u, false);
        rp.wbMode = RenderWhiteBalanceMode::Temperature;
        rp.temperature = 4370.0f;
        rp.tint = -24.0f;
        pipe.setInteractivePreview(true);
        OwnedPixelBuffer stage1Buf;
        require(pipe.process(rp, &stage1Buf) == RenderStatus::Ok, "progTemp stage1");
        require(pipe.rawDecodeCount() == 1, "progTemp stage1 decodes half-size once");

        pipe.setInteractivePreview(false);
        OwnedPixelBuffer stage2Buf;
        require(pipe.process(rp, &stage2Buf) == RenderStatus::Ok, "progTemp stage2");
        require(pipe.rawDecodeCount() == 2,
            "progTemp stage2 upgrades from :interactive to :viewport-fast without key collision");

        auto finalRp = rp;
        finalRp.intent = RenderIntent::Final;
        finalRp.longEdge = 64u;
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "progTemp Final");
        require(pipe.rawDecodeCount() == 3, "progTemp Final upgrades from :viewport-fast to :exact");
        require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "progTemp cold Final");
        require(maxByteDiff(sessionFinal, coldFinal) <= 1, "progTemp Final matches cold Final");
    }
}

void verifyCaptureSharpeningAndParamResponsivenessIntegration(const std::string& rawPath) {
    const char* autoCsJson =
        R"({"schema_version":27,"processing":{"family":"rawlab","version":4,"quality":"standard"},"edits":{"exposure":{"mode":"preview"},"white_balance":{"mode":"camera"},"capture_sharpening":{"enabled":true,"radius_mode":"auto","radius":0.8,"threshold_mode":"auto","threshold":25.0,"iterations":3,"anti_ringing":true,"corner_boost":0.0}}})";
    const char* manualCsJson =
        R"({"schema_version":27,"processing":{"family":"rawlab","version":4,"quality":"standard"},"edits":{"exposure":{"mode":"preview"},"white_balance":{"mode":"camera"},"capture_sharpening":{"enabled":true,"radius_mode":"manual","radius":1.25,"threshold_mode":"auto","threshold":25.0,"iterations":5,"anti_ringing":true,"corner_boost":0.0}}})";
    const char* manualCs2Json =
        R"({"schema_version":27,"processing":{"family":"rawlab","version":4,"quality":"standard"},"edits":{"exposure":{"mode":"preview"},"white_balance":{"mode":"camera"},"capture_sharpening":{"enabled":true,"radius_mode":"manual","radius":1.4,"threshold_mode":"auto","threshold":25.0,"iterations":5,"anti_ringing":true,"corner_boost":0.0}}})";

    // 1. Cold Stage-1 progressive open with Auto CS still runs half-size, Stage-2 upgrades to exact with CS applied,
    //    and subsequent interactive CS drags incur 0 extra demosaics (no cold half-size eviction).
    {
        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Auto);
        require(pipe.applyParams(autoCsJson) == RenderStatus::Ok, "csInt autoCs");
        pipe.setViewportPreview(true);
        pipe.setInteractivePreview(true);

        const auto rp = makeBaseParams(rawPath, 48u, false);
        OwnedPixelBuffer stage1Buf;
        require(pipe.process(rp, &stage1Buf) == RenderStatus::Ok, "csInt stage1");
        require(pipe.rawDecodeCount() == 1, "csInt stage1 decodes half-size once");
        RAWCaptureSharpeningReport stage1Report{};
        require(pipe.getCaptureSharpeningReport(stage1Report) == RenderStatus::Ok && !stage1Report.applied,
                "csInt stage1 half-size skips full-res capture sharpening");

        pipe.setInteractivePreview(false);
        OwnedPixelBuffer stage2Buf;
        require(pipe.process(rp, &stage2Buf) == RenderStatus::Ok, "csInt stage2");
        require(pipe.rawDecodeCount() == 2 && pipe.hasWarmCaptureSharpeningCache(),
                "csInt stage2 upgrades to exact full-res and warms PostDemosaicCaptureCache");
        RAWCaptureSharpeningReport stage2Report{};
        require(pipe.getCaptureSharpeningReport(stage2Report) == RenderStatus::Ok && stage2Report.applied,
                "csInt stage2 applies full-res Auto capture sharpening");

        // Dragging CS while interactive MUST reuse warm PostDemosaicCaptureCache with 0 extra demosaics.
        const uint64_t demosaicsAfterStage2 = pipe.demosaicCount();
        pipe.setInteractivePreview(true);
        require(pipe.applyParams(manualCsJson) == RenderStatus::Ok, "csInt manualCs");
        OwnedPixelBuffer dragBuf;
        require(pipe.process(rp, &dragBuf) == RenderStatus::Ok, "csInt warm interactive CS drag");
        require(pipe.demosaicCount() == demosaicsAfterStage2 && pipe.hasWarmCaptureSharpeningCache(),
                "csInt warm interactive CS drag incurs 0 extra demosaics");

        // Cooperative cancellation during warm capture-cache replay MUST preserve PostDemosaicCaptureCache.
        int32_t cancelled = 1;
        pipe.setCancellation([](void* ctx) -> int32_t { return *static_cast<int32_t*>(ctx); }, &cancelled);
        require(pipe.applyParams(manualCs2Json) == RenderStatus::Ok, "csInt cs2");
        OwnedPixelBuffer cancelledBuf;
        require(pipe.process(rp, &cancelledBuf) == RenderStatus::Cancelled, "csInt cancelled drag");
        require(pipe.hasWarmCaptureSharpeningCache(),
                "csInt cancellation during capture-cache replay preserves PostDemosaicCaptureCache");

        cancelled = 0;
        pipe.setCancellation(nullptr, nullptr);
        OwnedPixelBuffer postCancelBuf;
        require(pipe.process(rp, &postCancelBuf) == RenderStatus::Ok, "csInt post-cancel drag");
        require(pipe.demosaicCount() == demosaicsAfterStage2,
                "csInt post-cancel CS drag still hits preserved PostDemosaicCaptureCache with 0 demosaics");
    }

    // 2. Option B (:viewport-fast) with Auto CS must NEVER poison Final export, and warm exact cache
    //    must not be evicted or re-demosaiced by a subsequent Option B viewport render.
    {
        Pipeline pipe, coldFinalPipe;
        pipe.setGpuConfig(GpuMode::Auto);
        coldFinalPipe.setGpuConfig(GpuMode::Auto);
        for (auto* p : {&pipe, &coldFinalPipe}) {
            require(p->applyParams(autoCsJson) == RenderStatus::Ok, "csOptB autoCs");
            p->setViewportPreview(true);
        }
        auto rp = makeBaseParams(rawPath, 48u, false);
        rp.wbMode = RenderWhiteBalanceMode::Temperature;
        rp.temperature = 4600.0f;
        rp.tint = -12.0f;

        OwnedPixelBuffer optBBuf;
        require(pipe.process(rp, &optBBuf) == RenderStatus::Ok, "csOptB viewport-fast");
        require(pipe.rawDecodeCount() == 1 && pipe.hasWarmCaptureSharpeningCache(),
                "csOptB viewport-fast populates fast-AHD capture cache");

        auto finalRp = rp;
        finalRp.intent = RenderIntent::Final;
        finalRp.longEdge = 64u;
        OwnedPixelBuffer sessionFinal, coldFinal;
        require(pipe.process(finalRp, &sessionFinal) == RenderStatus::Ok, "csOptB Final");
        require(pipe.rawDecodeCount() == 2,
                "csOptB Final must NOT reuse fast-AHD capture cache; upgrades cleanly to exact");
        require(coldFinalPipe.process(finalRp, &coldFinal) == RenderStatus::Ok, "csOptB cold Final");
        require(maxByteDiff(sessionFinal, coldFinal) <= 1,
                "csOptB Final matches cold Dual-AAHD+VNG Final with zero cache poisoning");

        // Warm exact cache now exists: dragging CS in viewport preview reuses exact cache with 0 demosaics.
        const uint64_t demosaicsAfterExact = pipe.demosaicCount();
        require(pipe.applyParams(manualCsJson) == RenderStatus::Ok, "csOptB manualCs after exact");
        OwnedPixelBuffer optBAfterExact;
        require(pipe.process(rp, &optBAfterExact) == RenderStatus::Ok, "csOptB viewport after exact");
        require(pipe.demosaicCount() == demosaicsAfterExact,
                "csOptB reuses warm exact PostDemosaicCaptureCache instead of evicting/re-demosaicing");
    }
}

}

int main() {
    try {
        const std::string rawPath = std::string(TEST_FIXTURE_DIR) + "/bayer-demosaic.dng";
        for (uint32_t edge : {48u, 256u}) {
            verifyWbSequence(rawPath, edge, false);
            verifyWbSequence(rawPath, edge, true);
        }
        verifyHalfSizeToAtmosphereTransition(rawPath);
        verifyWaveletAtmosphereGeometryWbShortcut(rawPath);
        verifyFrontEndV4FitToWindowOptionBAndFinalParity(rawPath);
        verifyFrontEndV4CustomWbFullResOptionBAndCameraExact(rawPath);
        verifyColdInteractiveHalfSizeProgressiveUpgrade(rawPath);
        verifyCaptureSharpeningAndParamResponsivenessIntegration(rawPath);
        std::cout << "PASS: interactive+viewport WB transitions preserve GPU/CPU parity, cache invalidation, and settled exactness\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
