#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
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

std::string makeV5EditJson(
    bool isRaster, float exposureEv, float contrast, float highlights, float shadows,
    const char* wbMode, float tempK, float tint, bool withLumaMask,
    float maskLow = 0.145f, float maskHigh = 0.95f
) {
    std::ostringstream os;
    os << "{\"schema_version\":24,"
       << "\"processing\":{\"family\":\"rawlab\",\"version\":5,\"quality\":\"standard\"},";
    if (isRaster) {
        os << "\"input\":{\"type\":\"raster\"},";
    }
    os << "\"edits\":{\"exposure\":{\"ev\":" << exposureEv << "},\"white_balance\":{\"mode\":\"" << wbMode << "\"";
    if (std::strcmp(wbMode, "temperature") == 0) {
        os << ",\"temperature_kelvin\":" << tempK << ",\"tint\":" << tint;
    } else if (std::strcmp(wbMode, "relative") == 0) {
        os << ",\"relative_temperature\":" << tempK << ",\"relative_tint\":" << tint;
    }
    os << "},\"tone\":{\"contrast\":" << contrast
       << ",\"highlights\":" << highlights << ",\"shadows\":" << shadows << "}";
    if (withLumaMask) {
        os << ",\"local_masks\":{\"layers\":[{\"id\":\"lum\",\"enabled\":true,\"amount\":100.0,"
           << "\"components\":[{\"id\":\"lr\",\"kind\":\"luminance_range\","
           << "\"luminance_range\":{\"low\":" << maskLow << ",\"high\":" << maskHigh
           << ",\"low_feather\":0.015,\"high_feather\":0.05}}],"
           << "\"adjustments\":{\"exposure_ev\":0.5}}]}";
    }
    os << "}}";
    return os.str();
}

void verifyRoiAndMaskOverlayFieldCacheCounts(const std::string& rawPath) {
    struct Tile { double x0, y0, x1, y1; };
    const Tile firstSix[6] = {
        {0.00, 0.00, 0.25, 0.25}, {0.25, 0.00, 0.50, 0.25}, {0.50, 0.00, 0.75, 0.25},
        {0.00, 0.25, 0.25, 0.50}, {0.25, 0.25, 0.50, 0.50}, {0.50, 0.25, 0.75, 0.50},
    };
    const Tile panThree[3] = {
        {0.10, 0.15, 0.35, 0.40}, {0.35, 0.15, 0.60, 0.40}, {0.60, 0.45, 0.85, 0.70},
    };

    auto maxPixelDiff = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) {
        require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes && a.data && b.data,
            "ROI buffer dimensions must match");
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        int md = 0;
        for (size_t i = 0; i < a.sizeBytes; ++i) md = std::max(md, std::abs(int(pa[i]) - int(pb[i])));
        return md;
    };

    // 1. Ordinary DisplayBuffer: 6 tiles -> contrast change -> 3 pan tiles => 1 full load, 1 field build.
    //    Mask overlay (zoomed + non-zoomed) shares the same cache. Exposure change => +1 load, +1 build.
    //    WB change, photo switch, and memory-pressure clear => rebuild each.
    {
        constexpr int W = 640, H = 480;
        std::vector<uint8_t> photoA(size_t(W) * H * 3u);
        std::vector<uint8_t> photoB(size_t(W) * H * 3u);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const size_t idx = (size_t(y) * W + size_t(x)) * 3u;
                photoA[idx + 0] = static_cast<uint8_t>((x * 255) / W);
                photoA[idx + 1] = static_cast<uint8_t>((y * 255) / H);
                photoA[idx + 2] = static_cast<uint8_t>(((x + y) * 127) / (W + H));
                photoB[idx + 0] = static_cast<uint8_t>(255 - photoA[idx + 0]);
                photoB[idx + 1] = static_cast<uint8_t>(255 - photoA[idx + 1]);
                photoB[idx + 2] = static_cast<uint8_t>(180);
            }
        }
        auto makeOpts = [&](const std::vector<uint8_t>& buf, const Tile& t) {
            Pipeline::RenderExecutionOptions ro{};
            ro.inputType = RenderInputType::DisplayBuffer;
            ro.inputPixels = buf.data();
            ro.inputWidth = W;
            ro.inputHeight = H;
            ro.inputPixelFormat = PixelBufferFormat::RGB8;
            ro.inputColorSpace = ColorSpace::sRGB;
            ro.inputIsLinear = false;
            ro.intent = RenderIntent::Preview;
            ro.sizeMode = RenderSizeMode::Native;
            ro.outputTarget = RenderOutputTarget::Buffer;
            ro.outputFormat = RenderOutputFormat::RGB8;
            ro.viewportRoi.enabled = true;
            ro.viewportRoi.normX0 = t.x0;
            ro.viewportRoi.normY0 = t.y0;
            ro.viewportRoi.normX1 = t.x1;
            ro.viewportRoi.normY1 = t.y1;
            ro.viewportRoi.maxOutputLongEdge = 256;
            return ro;
        };

        Pipeline pipe;
        pipe.setGpuConfig(GpuMode::Off);
        const std::string edit1 = makeV5EditJson(true, 0.0f, 1.0f, -0.50f, 0.60f, "none", 6500.0f, 0.0f, true);
        for (const auto& t : firstSix) {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoA, t), edit1.c_str(), &out) == RenderStatus::Ok,
                "ordinary ROI tile render failed");
        }
        require(pipe.basicToneFieldFullLoadCount() == 1 && pipe.basicToneFieldBuildCount() == 1,
            "ordinary 6 zoomed tiles must do exactly 1 full load and 1 field build (loads=" +
            std::to_string(pipe.basicToneFieldFullLoadCount()) + ", builds=" +
            std::to_string(pipe.basicToneFieldBuildCount()) + ")");

        // Contrast + highlights/shadows edits hit the cached field with 0 full loads and 0 rebuilds.
        const std::string editContrast = makeV5EditJson(true, 0.0f, 1.35f, -0.75f, 0.80f, "none", 6500.0f, 0.0f, true);
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoA, firstSix[0]), editContrast.c_str(), &out) == RenderStatus::Ok,
                "ordinary ROI contrast change failed");
        }
        for (const auto& t : panThree) {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoA, t), editContrast.c_str(), &out) == RenderStatus::Ok,
                "ordinary ROI pan tile failed");
        }
        require(pipe.basicToneFieldFullLoadCount() == 1 && pipe.basicToneFieldBuildCount() == 1,
            "ordinary contrast edit + 3 pan tiles must keep full loads == 1 and builds == 1");

        // Zoomed and non-zoomed mask overlays share the exact same cached field (0 extra builds).
        {
            Pipeline::MaskOverlayOptions ov{};
            ov.layerIndex = 0;
            ov.opacity = 1.0f;
            ov.applyGeometry = true;
            OwnedPixelBuffer ovZoom, ovFull;
            auto roZoom = makeOpts(photoA, panThree[0]);
            roZoom.outputFormat = RenderOutputFormat::RGBA8;
            require(pipe.renderMaskOverlayWithOptions(roZoom, ov, nullptr, ovZoom) == RenderStatus::Ok,
                "ordinary zoomed mask overlay failed");
            auto roFull = roZoom;
            roFull.viewportRoi.enabled = false;
            roFull.sizeMode = RenderSizeMode::LimitLongEdge;
            roFull.longEdge = 320;
            roFull.interactivePreview = true;
            require(pipe.renderMaskOverlayWithOptions(roFull, ov, nullptr, ovFull) == RenderStatus::Ok,
                "ordinary non-zoomed interactive mask overlay failed");
            require(pipe.basicToneFieldBuildCount() == 1,
                "zoomed and non-zoomed mask overlays must share the cached full-res field");
        }

        // Exposure change on ordinary image MUST reload & rebuild (+1 load, +1 build) and match fresh pipeline.
        const std::string editExp = makeV5EditJson(true, 0.75f, 1.35f, -0.75f, 0.80f, "none", 6500.0f, 0.0f, true);
        {
            OwnedPixelBuffer cachedOut, freshOut;
            const auto opts = makeOpts(photoA, panThree[1]);
            require(pipe.renderWithOptions(opts, editExp.c_str(), &cachedOut) == RenderStatus::Ok,
                "ordinary ROI exposure change failed");
            require(pipe.basicToneFieldFullLoadCount() == 2 && pipe.basicToneFieldBuildCount() == 2,
                "ordinary exposure change must do +1 full load and +1 field build");
            Pipeline fresh;
            fresh.setGpuConfig(GpuMode::Off);
            require(fresh.renderWithOptions(opts, editExp.c_str(), &freshOut) == RenderStatus::Ok,
                "fresh ordinary exposure reference failed");
            require(maxPixelDiff(cachedOut, freshOut) <= 1, "ordinary cached ROI must match fresh reference");
        }

        // WB change rebuilds (+1).
        const std::string editWb = makeV5EditJson(true, 0.75f, 1.35f, -0.75f, 0.80f, "relative", 5000.0f, 18.0f, true);
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoA, panThree[1]), editWb.c_str(), &out) == RenderStatus::Ok,
                "ordinary WB change failed");
            require(pipe.basicToneFieldFullLoadCount() == 3 && pipe.basicToneFieldBuildCount() == 3,
                "ordinary WB change must rebuild field");
        }

        // Photo switch rebuilds (+1).
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoB, panThree[1]), editWb.c_str(), &out) == RenderStatus::Ok,
                "ordinary photo switch failed");
            require(pipe.basicToneFieldFullLoadCount() == 4 && pipe.basicToneFieldBuildCount() == 4,
                "photo switch must invalidate and rebuild field");
        }

        // Memory pressure releaseCaches() clears the cached field (+1 on next render).
        pipe.releaseCaches();
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeOpts(photoB, panThree[1]), editWb.c_str(), &out) == RenderStatus::Ok,
                "ordinary render after releaseCaches failed");
            require(pipe.basicToneFieldFullLoadCount() == 5 && pipe.basicToneFieldBuildCount() == 5,
                "releaseCaches must clear cached basic tone field");
        }
    }

    // 2. RAW: 6 tiles -> contrast change -> 3 pan tiles -> exposure change => STILL 1 field build!
    //    Mask overlay shares the same cache; WB change & releaseCaches rebuild.
    for (GpuMode gm : {GpuMode::Off, GpuMode::Auto}) {
        auto makeRawOpts = [&](const Tile& t) {
            Pipeline::RenderExecutionOptions ro{};
            ro.inputType = RenderInputType::Raw;
            ro.inputPath = rawPath;
            ro.intent = RenderIntent::Preview;
            ro.sizeMode = RenderSizeMode::Native;
            ro.outputTarget = RenderOutputTarget::Buffer;
            ro.outputFormat = RenderOutputFormat::RGB8;
            ro.viewportRoi.enabled = true;
            ro.viewportRoi.normX0 = t.x0;
            ro.viewportRoi.normY0 = t.y0;
            ro.viewportRoi.normX1 = t.x1;
            ro.viewportRoi.normY1 = t.y1;
            ro.viewportRoi.maxOutputLongEdge = 256;
            return ro;
        };

        Pipeline pipe;
        pipe.setGpuConfig(gm);
        const std::string edit1 = makeV5EditJson(false, 0.0f, 1.0f, -0.50f, 0.60f, "camera", 6500.0f, 0.0f, true);
        for (const auto& t : firstSix) {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeRawOpts(t), edit1.c_str(), &out) == RenderStatus::Ok,
                "RAW ROI tile render failed");
        }
        require(pipe.basicToneFieldBuildCount() == 1,
            "RAW 6 zoomed tiles must do exactly 1 field build (builds=" +
            std::to_string(pipe.basicToneFieldBuildCount()) + ")");

        const std::string editContrast = makeV5EditJson(false, 0.0f, 1.35f, -0.75f, 0.80f, "camera", 6500.0f, 0.0f, true);
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeRawOpts(firstSix[0]), editContrast.c_str(), &out) == RenderStatus::Ok,
                "RAW ROI contrast edit failed");
        }
        for (const auto& t : panThree) {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeRawOpts(t), editContrast.c_str(), &out) == RenderStatus::Ok,
                "RAW ROI pan tile failed");
        }
        require(pipe.basicToneFieldBuildCount() == 1, "RAW contrast edit + 3 pan tiles must keep builds == 1");

        // Exposure change on RAW reuses exposure-shifted cached field (+0 builds) and matches fresh reference.
        const std::string editExp = makeV5EditJson(false, 0.85f, 1.35f, -0.75f, 0.80f, "camera", 6500.0f, 0.0f, true);
        {
            OwnedPixelBuffer cachedOut, freshOut;
            const auto opts = makeRawOpts(panThree[0]);
            require(pipe.renderWithOptions(opts, editExp.c_str(), &cachedOut) == RenderStatus::Ok,
                "RAW ROI exposure change failed");
            require(pipe.basicToneFieldBuildCount() == 1,
                "RAW exposure change must reuse cached field via exposure shift (builds=" +
                std::to_string(pipe.basicToneFieldBuildCount()) + ")");
            Pipeline fresh;
            fresh.setGpuConfig(gm);
            require(fresh.renderWithOptions(opts, editExp.c_str(), &freshOut) == RenderStatus::Ok,
                "fresh RAW exposure reference failed");
            require(maxPixelDiff(cachedOut, freshOut) <= 1, "RAW exposure-shifted ROI must match fresh reference");
        }

        // Mask overlays (zoomed + non-zoomed) share the RAW field cache (+0 builds).
        {
            Pipeline::MaskOverlayOptions ov{};
            ov.layerIndex = 0;
            ov.opacity = 1.0f;
            ov.applyGeometry = true;
            OwnedPixelBuffer ovZoom, ovFull;
            auto roZoom = makeRawOpts(panThree[0]);
            roZoom.outputFormat = RenderOutputFormat::RGBA8;
            require(pipe.renderMaskOverlayWithOptions(roZoom, ov, nullptr, ovZoom) == RenderStatus::Ok,
                "RAW zoomed mask overlay failed");
            auto roFull = roZoom;
            roFull.viewportRoi.enabled = false;
            roFull.sizeMode = RenderSizeMode::LimitLongEdge;
            roFull.longEdge = 256;
            roFull.interactivePreview = true;
            require(pipe.renderMaskOverlayWithOptions(roFull, ov, nullptr, ovFull) == RenderStatus::Ok,
                "RAW non-zoomed mask overlay failed");
            require(pipe.basicToneFieldBuildCount() == 1,
                "RAW zoomed and non-zoomed mask overlays must share the cached field");
        }

        // WB change rebuilds (+1).
        const std::string editWb = makeV5EditJson(false, 0.85f, 1.35f, -0.75f, 0.80f, "temperature", 4300.0f, 18.0f, true);
        {
            OwnedPixelBuffer out;
            require(pipe.renderWithOptions(makeRawOpts(panThree[0]), editWb.c_str(), &out) == RenderStatus::Ok,
                "RAW WB change failed");
            require(pipe.basicToneFieldBuildCount() == 2, "RAW WB change must rebuild field");
        }
    }
}

void verifyNonZoomedMaskOverlayMatchesFullResField() {
    // Fine vertical stripes (6 px period) in the top 75% + uniform shadow patch (linear 0.0115) in bottom 25%.
    // Downsampling 1536x1024 -> 960x640 blurs the stripes and shifts mS by > 1.5 stops, which would strongly
    // shift the V5 shadows lift on the uniform patch unless non-zoomed mask overlay uses the full-res field.
    constexpr int W = 1536, H = 1024;
    std::vector<uint8_t> rgb8(size_t(W) * H * 3u);
    ImageData fullLin(W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float lin = (y >= (H * 3) / 4)
                ? 0.0115f
                : (((x % 6) == 2 || (x % 6) == 3) ? 0.70f : 0.010f);
            const uint8_t u = static_cast<uint8_t>(std::lround(GammaConverter::applySRGBGamma(lin) * 255.0f));
            const float decLin = GammaConverter::removeSRGBGamma(static_cast<float>(u) / 255.0f);
            fullLin.at(x, y) = RGB(decLin, decLin, decLin);
            const size_t idx = (size_t(y) * W + size_t(x)) * 3u;
            rgb8[idx] = rgb8[idx + 1] = rgb8[idx + 2] = u;
        }
    }

    // Confirm full-res vs 960x640 downsampled field diverge sharply on mS (> 1.0 stops).
    const auto fullField = buildBasicToneV3Field(fullLin, W, H, 1.0f, true);
    const auto downLin = resizeBilinear(fullLin, 960u, 640u);
    const auto downField = buildBasicToneV3Field(downLin, W, H, 1.0f, true);
    const auto fullStats = basicToneV5StatsFromQuantiles(fullField.guideQuantiles);
    const auto downStats = basicToneV5StatsFromQuantiles(downField.guideQuantiles);
    require(fullStats.valid && downStats.valid && std::abs(fullStats.mS - downStats.mS) > 1.0f,
        "fine-stripes chart must separate full-res vs downsampled mS by > 1.0 stop");

    // Tune luminance_range threshold between full-res lifted patch (~0.130) and downsampled lifted patch (~0.163).
    const std::string editJson = makeV5EditJson(
        true, 0.0f, 1.0f, -0.60f, 1.0f, "none", 6500.0f, 0.0f, true, 0.148f, 0.95f);

    Pipeline pipe;
    pipe.setGpuConfig(GpuMode::Off);
    require(pipe.applyEditStateJson(editJson.c_str()) == RenderStatus::Ok, "applyEditStateJson failed");

    Pipeline::MaskOverlayOptions ov{};
    ov.layerIndex = 0;
    ov.opacity = 1.0f;
    ov.applyGeometry = true;

    Pipeline::RenderExecutionOptions roNonZoom{};
    roNonZoom.inputType = RenderInputType::DisplayBuffer;
    roNonZoom.inputPixels = rgb8.data();
    roNonZoom.inputWidth = W;
    roNonZoom.inputHeight = H;
    roNonZoom.inputPixelFormat = PixelBufferFormat::RGB8;
    roNonZoom.inputColorSpace = ColorSpace::sRGB;
    roNonZoom.inputIsLinear = false;
    roNonZoom.intent = RenderIntent::Preview;
    roNonZoom.sizeMode = RenderSizeMode::LimitLongEdge;
    roNonZoom.longEdge = 960;
    roNonZoom.outputTarget = RenderOutputTarget::Buffer;
    roNonZoom.outputFormat = RenderOutputFormat::RGBA8;

    OwnedPixelBuffer nonZoomBuf, nonZoomDragBuf, zoomBuf;
    require(pipe.renderMaskOverlayWithOptions(roNonZoom, ov, nullptr, nonZoomBuf) == RenderStatus::Ok,
        "non-zoomed mask overlay failed");
    require(pipe.basicToneFieldBuildCount() == 1, "first non-zoomed mask overlay must build 1 full-res field");

    // Interactive drag frames must reuse the cached full-res field (+0 builds).
    auto roDrag = roNonZoom;
    roDrag.interactivePreview = true;
    for (int i = 0; i < 3; ++i) {
        require(pipe.renderMaskOverlayWithOptions(roDrag, ov, nullptr, nonZoomDragBuf) == RenderStatus::Ok,
            "non-zoomed interactive mask overlay drag failed");
    }
    require(pipe.basicToneFieldBuildCount() == 1,
        "non-zoomed interactive mask overlay drag must not rebuild basic tone field");

    // Zoomed mask overlay over the bottom uniform patch must reuse the exact same cached field (+0 builds)
    // and produce the same overlay alpha on the uniform shadow patch.
    auto roZoom = roNonZoom;
    roZoom.sizeMode = RenderSizeMode::Native;
    roZoom.viewportRoi.enabled = true;
    roZoom.viewportRoi.normX0 = 0.25;
    roZoom.viewportRoi.normY0 = 0.80;
    roZoom.viewportRoi.normX1 = 0.75;
    roZoom.viewportRoi.normY1 = 0.95;
    roZoom.viewportRoi.maxOutputLongEdge = 512;
    require(pipe.renderMaskOverlayWithOptions(roZoom, ov, nullptr, zoomBuf) == RenderStatus::Ok,
        "zoomed mask overlay failed");
    require(pipe.basicToneFieldBuildCount() == 1,
        "zoomed mask overlay must reuse the full-res field cached by non-zoomed mask overlay");

    auto patchMeanAlpha = [](const OwnedPixelBuffer& buf, int y0, int y1, int x0, int x1) {
        const auto* p = static_cast<const uint8_t*>(buf.data);
        double sum = 0.0;
        int n = 0;
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                sum += p[(size_t(y) * buf.width + size_t(x)) * 4u + 3u];
                ++n;
            }
        }
        return sum / std::max(1, n);
    };
    const double nonZoomA = patchMeanAlpha(
        nonZoomBuf, int(nonZoomBuf.height * 82 / 100), int(nonZoomBuf.height * 93 / 100),
        int(nonZoomBuf.width * 30 / 100), int(nonZoomBuf.width * 70 / 100));
    const double zoomA = patchMeanAlpha(
        zoomBuf, int(zoomBuf.height * 20 / 100), int(zoomBuf.height * 80 / 100),
        int(zoomBuf.width * 20 / 100), int(zoomBuf.width * 80 / 100));
    require(std::abs(nonZoomA - zoomA) <= 2.0,
        "non-zoomed mask overlay must match zoomed full-res mask overlay on fine-stripes shadow patch (nonZoomA=" +
        std::to_string(nonZoomA) + ", zoomA=" + std::to_string(zoomA) + ")");
    // Also verify against the exact full-res lifted luminance: patch must stay unselected (alpha < 10),
    // whereas a downsampled field would lift it past 0.148 into alpha > 200.
    require(nonZoomA < 10.0 && zoomA < 10.0,
        "both non-zoomed and zoomed overlays must reflect full-res mS=-4.0 (alpha < 10, got nonZoomA=" +
        std::to_string(nonZoomA) + ", zoomA=" + std::to_string(zoomA) + ")");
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
        verifyRoiAndMaskOverlayFieldCacheCounts(rawPath);
        verifyNonZoomedMaskOverlayMatchesFullResField();
        std::cout << "PASS: BasicToneV3Field cache decouples scalar exposure, caches ROI/mask overlay, and isolates v4/v5 across CPU/Auto\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
