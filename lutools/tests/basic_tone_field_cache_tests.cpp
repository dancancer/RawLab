#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#define setenv(name, value, overwrite) _putenv_s(name, value)
#define unsetenv(name) _putenv_s(name, "")
#endif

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

void verifyBasicV5LocalMaskToneContract(const std::string& rawPath) {
    auto maxDnDiff = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) -> int {
        require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes && a.data && b.data,
            "local mask tone test buffer dimensions match");
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        int maxD = 0;
        for (size_t i = 0; i < a.sizeBytes; ++i) {
            maxD = std::max(maxD, std::abs(int(pa[i]) - int(pb[i])));
        }
        return maxD;
    };
    auto makeFullMask = [](float hl, float sh, float amount = 100.0f, float clarity = 0.0f) {
        LocalMaskStackOptions opts;
        LocalMaskLayer l;
        l.id = "full";
        l.enabled = true;
        l.inverted = true;
        l.amount = amount;
        l.adjustments.highlights = hl;
        l.adjustments.shadows = sh;
        l.adjustments.clarity = clarity;
        opts.layers.push_back(l);
        return opts;
    };
    auto makeGradMask = [](float hl, float sh, float exposureEv = 0.0f, float clarity = 0.0f) {
        LocalMaskStackOptions opts;
        LocalMaskLayer l;
        l.id = "grad";
        l.enabled = true;
        l.amount = 100.0f;
        MaskComponent c;
        c.id = "g0";
        c.kind = MaskComponentKind::LinearGradient;
        c.linear = {{0.15f, 0.1f}, {0.85f, 0.9f}, 50.0f};
        l.components.push_back(c);
        l.adjustments.highlights = hl;
        l.adjustments.shadows = sh;
        l.adjustments.exposureEv = exposureEv;
        l.adjustments.clarity = clarity;
        opts.layers.push_back(l);
        return opts;
    };
    auto makeState = [](ProcessingVersion pv, float wHl, float wSh, const LocalMaskStackOptions& masks) {
        CanonicalEditState st;
        st.processingVersion = pv;
        st.highlights = wHl;
        st.shadows = wSh;
        st.localMasks = masks;
        return st;
    };

    // Synthetic rich ordinary image
    constexpr uint32_t W = 192, H = 128;
    std::vector<uint8_t> ordRgb(size_t(W) * H * 3u);
    for (uint32_t y = 0; y < H; ++y) {
        const float fy = float(y) / float(H - 1);
        for (uint32_t x = 0; x < W; ++x) {
            const float fx = float(x) / float(W - 1);
            const float base = 0.04f + 0.92f * (0.65f * fx + 0.35f * fy);
            const size_t i = (size_t(y) * W + x) * 3u;
            ordRgb[i + 0] = uint8_t(std::lround(std::clamp(base + 0.12f * std::sin(fx * 9.0f), 0.0f, 1.0f) * 255.0f));
            ordRgb[i + 1] = uint8_t(std::lround(std::clamp(base, 0.0f, 1.0f) * 255.0f));
            ordRgb[i + 2] = uint8_t(std::lround(std::clamp(base - 0.10f * std::cos(fy * 7.0f), 0.0f, 1.0f) * 255.0f));
        }
    }

    auto runPrimarySuite = [&](const std::string& label, const Pipeline::RenderExecutionOptions& ro) {
        const std::pair<float, float> cases[] = {
            {0.5f, 0.0f}, {-0.5f, 0.0f}, {1.0f, 0.0f}, {-1.0f, 0.0f},
            {0.0f, -0.5f}, {0.0f, 0.5f}, {0.0f, -1.0f}, {0.0f, 1.0f},
        };
        for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
            Pipeline pWhole, pMask;
            pWhole.setGpuConfig(mode);
            pMask.setGpuConfig(mode);
            pWhole.setRetainCachesAcrossExactRender(true);
            pMask.setRetainCachesAcrossExactRender(true);
            for (const auto& hs : cases) {
                OwnedPixelBuffer bw, bm;
                require(pWhole.applyEditState(makeState(ProcessingVersion::BasicV5, hs.first, hs.second, {})) == RenderStatus::Ok, "apply whole");
                require(pWhole.renderWithOptions(ro, nullptr, &bw) == RenderStatus::Ok, "render whole");
                require(pMask.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeFullMask(hs.first, hs.second))) == RenderStatus::Ok, "apply mask");
                require(pMask.renderWithOptions(ro, nullptr, &bm) == RenderStatus::Ok, "render mask");
                const int d = maxDnDiff(bw, bm);
                require(d <= 2, label + " 100% mask vs whole slider must match <= 2 DN (got " + std::to_string(d) + ")");
            }
            // 0% / 50% / 100% monotonic check + zero-slider bit identity
            OwnedPixelBuffer bZero, bMask0, bMask50, bMask100;
            require(pWhole.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, {})) == RenderStatus::Ok, "apply neutral");
            require(pWhole.renderWithOptions(ro, nullptr, &bZero) == RenderStatus::Ok, "render neutral");
            require(pMask.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeFullMask(0.0f, 0.0f))) == RenderStatus::Ok, "apply zero mask");
            require(pMask.renderWithOptions(ro, nullptr, &bMask0) == RenderStatus::Ok, "render zero mask");
            require(std::memcmp(bZero.data, bMask0.data, bZero.sizeBytes) == 0, label + " zero mask sliders must be bit-identical");
            require(pMask.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeFullMask(0.8f, 0.0f, 50.0f))) == RenderStatus::Ok, "apply 50%");
            require(pMask.renderWithOptions(ro, nullptr, &bMask50) == RenderStatus::Ok, "render 50%");
            require(pMask.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeFullMask(0.8f, 0.0f, 100.0f))) == RenderStatus::Ok, "apply 100%");
            require(pMask.renderWithOptions(ro, nullptr, &bMask100) == RenderStatus::Ok, "render 100%");
            const auto* p0 = static_cast<const uint8_t*>(bZero.data);
            const auto* p50 = static_cast<const uint8_t*>(bMask50.data);
            const auto* p100 = static_cast<const uint8_t*>(bMask100.data);
            double sum0 = 0.0, sum50 = 0.0, sum100 = 0.0;
            for (size_t i = 0; i < bZero.sizeBytes; ++i) { sum0 += p0[i]; sum50 += p50[i]; sum100 += p100[i]; }
            require(sum100 < sum50 && sum50 < sum0, label + " 50% mask amount must lie strictly between 0% and 100%");
        }
        // CPU vs Auto parity <= 1 DN for non-spatial and spatial local mask
        for (float clarity : {0.0f, 0.35f}) {
            Pipeline pCpu, pGpu;
            pCpu.setGpuConfig(GpuMode::Off);
            pGpu.setGpuConfig(GpuMode::Auto);
            const auto st = makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeGradMask(0.65f, 0.45f, 0.0f, clarity));
            OwnedPixelBuffer bCpu, bGpu;
            require(pCpu.applyEditState(st) == RenderStatus::Ok && pCpu.renderWithOptions(ro, nullptr, &bCpu) == RenderStatus::Ok, "cpu grad");
            require(pGpu.applyEditState(st) == RenderStatus::Ok && pGpu.renderWithOptions(ro, nullptr, &bGpu) == RenderStatus::Ok, "gpu grad");
            const int d = maxDnDiff(bCpu, bGpu);
            require(d <= 1, label + " CPU vs GPU local mask parity must be <= 1 DN (got " + std::to_string(d) + ")");
        }
    };

    Pipeline::RenderExecutionOptions ordRo{};
    ordRo.inputType = RenderInputType::DisplayBuffer;
    ordRo.inputPixels = ordRgb.data();
    ordRo.inputWidth = W;
    ordRo.inputHeight = H;
    ordRo.inputPixelFormat = PixelBufferFormat::RGB8;
    ordRo.intent = RenderIntent::Final;
    ordRo.sizeMode = RenderSizeMode::Native;
    ordRo.outputTarget = RenderOutputTarget::Buffer;
    ordRo.outputFormat = RenderOutputFormat::RGB8;
    runPrimarySuite("Ordinary Final", ordRo);

    auto ordRoiRo = ordRo;
    ordRoiRo.intent = RenderIntent::Preview;
    ordRoiRo.viewportRoi = {true, 0.2, 0.15, 0.85, 0.85, 256};
    runPrimarySuite("Ordinary ROI", ordRoiRo);

    Pipeline::RenderExecutionOptions rawRo{};
    rawRo.inputType = RenderInputType::Raw;
    rawRo.inputPath = rawPath;
    rawRo.intent = RenderIntent::Final;
    rawRo.sizeMode = RenderSizeMode::Native;
    rawRo.outputTarget = RenderOutputTarget::Buffer;
    rawRo.outputFormat = RenderOutputFormat::RGB8;
    runPrimarySuite("RAW Final", rawRo);

    auto rawRoiRo = rawRo;
    rawRoiRo.intent = RenderIntent::Preview;
    rawRoiRo.viewportRoi = {true, 0.15, 0.15, 0.85, 0.85, 256};
    runPrimarySuite("RAW ROI", rawRoiRo);

    // Field build gating & caching: exposure-only mask builds 0 fields; highlights mask builds 1 and caches across drags.
    for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
        Pipeline pipe;
        pipe.setGpuConfig(mode);
        pipe.setRetainCachesAcrossExactRender(true);
        OwnedPixelBuffer out;
        require(pipe.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeGradMask(0.0f, 0.0f, 0.4f))) == RenderStatus::Ok, "exp mask");
        require(pipe.renderWithOptions(rawRo, nullptr, &out) == RenderStatus::Ok, "render exp mask");
        require(pipe.basicToneFieldBuildCount() == 0, "exposure-only mask must not build BasicToneV3Field");
        // v3 & v4 local masks with highlights must also NOT build BasicToneV3Field
        for (ProcessingVersion oldPv : {ProcessingVersion::BasicV3, ProcessingVersion::FrontEndV4}) {
            require(pipe.applyEditState(makeState(oldPv, 0.0f, 0.0f, makeGradMask(0.6f, 0.4f))) == RenderStatus::Ok, "old pv mask");
            require(pipe.renderWithOptions(rawRo, nullptr, &out) == RenderStatus::Ok, "render old pv mask");
            require(pipe.basicToneFieldBuildCount() == 0, "v3/v4 local mask must not build BasicToneV3Field");
        }
        // BasicV5 local mask highlights drag: builds once, then 0 rebuilds on subsequent drags
        for (float hl : {0.4f, 0.6f, 0.8f}) {
            require(pipe.applyEditState(makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeGradMask(hl, 0.0f))) == RenderStatus::Ok, "v5 drag");
            require(pipe.renderWithOptions(rawRo, nullptr, &out) == RenderStatus::Ok, "render v5 drag");
        }
        require(pipe.basicToneFieldBuildCount() == 1,
            "BasicV5 local mask highlights drag must build BasicToneV3Field once and reuse cache (builds=" +
            std::to_string(pipe.basicToneFieldBuildCount()) + ")");
    }

    // F2 regression guard: zoomed ROI + auto-source spotHeal + whole H/S == 0 + BasicV5 mask H/S != 0 (no autoMask).
    // Without the RoiGuide early-return fix, CPU falls back to legacy hsApplyHighlightsShadows (~45-104 DN off)
    // and Metal rebuilds the field only over the cropped tile (quantile drift).
    {
        SpotHealOptions sh;
        SpotHealItem item;
        item.id = "auto1";
        item.mode = SpotHealMode::Heal;
        item.shape = SpotHealShape::Circle;
        item.sourceMode = SpotHealSourceMode::Auto;
        item.enabled = true;
        item.radius = 0.02f;
        item.feather = 50.0f;
        item.opacity = 100.0f;
        item.target = {0.10f, 0.10f}; // outside the ROI crop so pixels inside ROI compare directly
        sh.items.push_back(item);

        CanonicalEditState st = makeState(ProcessingVersion::BasicV5, 0.0f, 0.0f, makeFullMask(0.8f, 0.0f));
        st.spotHeal = sh;

        Pipeline::RenderExecutionOptions roiRo = ordRo;
        roiRo.intent = RenderIntent::Preview;
        roiRo.viewportRoi = {true, 0.25, 0.25, 0.75, 0.75, 256};

        for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
            Pipeline fullPipe, roiPipe;
            fullPipe.setGpuConfig(mode);
            roiPipe.setGpuConfig(mode);
            OwnedPixelBuffer fullOut, roiOut;
            require(fullPipe.applyEditState(st) == RenderStatus::Ok &&
                    fullPipe.renderWithOptions(ordRo, nullptr, &fullOut) == RenderStatus::Ok,
                "F2 full reference render");
            require(roiPipe.applyEditState(st) == RenderStatus::Ok &&
                    roiPipe.renderWithOptions(roiRo, nullptr, &roiOut) == RenderStatus::Ok,
                "F2 ROI render");
            int maxDiff = 0;
            const auto* fPtr = static_cast<const unsigned char*>(fullOut.data);
            const auto* rPtr = static_cast<const unsigned char*>(roiOut.data);
            const int ox = fullOut.width / 4, oy = fullOut.height / 4;
            for (int y = 0; y < roiOut.height; ++y) {
                for (int x = 0; x < roiOut.width; ++x) {
                    const size_t fi = (size_t(oy + y) * fullOut.width + (ox + x)) * 3u;
                    const size_t ri = (size_t(y) * roiOut.width + x) * 3u;
                    for (int c = 0; c < 3; ++c) {
                        maxDiff = std::max(maxDiff, std::abs(int(fPtr[fi + c]) - int(rPtr[ri + c])));
                    }
                }
            }
            std::cout << "F2 spotHeal+v5Mask ROI diff (gpu=" << int(mode) << ")=" << maxDiff << " DN\n";
            require(maxDiff <= 2,
                "F2 spotHeal+v5Mask ROI must match full frame <= 2 DN (got " + std::to_string(maxDiff) + " DN)");
        }
    }
}

void verifyBasicV5LocalMaskContrastContract(const std::string& rawPath) {
    auto makeOrdImage = [](int w, int h) {
        std::vector<uint8_t> buf(static_cast<size_t>(w) * h * 3u);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float fx = float(x) / std::max(1, w - 1);
                const float fy = float(y) / std::max(1, h - 1);
                const float r = std::clamp(0.06f + 0.88f * fx, 0.0f, 1.0f);
                const float g = std::clamp(0.08f + 0.82f * fy, 0.0f, 1.0f);
                const float b = std::clamp(0.85f - 0.72f * fx * fy, 0.0f, 1.0f);
                const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
                buf[i + 0] = static_cast<uint8_t>(std::lround(r * 255.0f));
                buf[i + 1] = static_cast<uint8_t>(std::lround(g * 255.0f));
                buf[i + 2] = static_cast<uint8_t>(std::lround(b * 255.0f));
            }
        }
        return buf;
    };
    const int ow = 128, oh = 96;
    const auto ordBuf = makeOrdImage(ow, oh);
    auto makeFullMask = [](float contrast, float dehaze = 0.0f, float hl = 0.0f) {
        LocalMaskStackOptions lm;
        LocalMaskLayer l;
        l.id = "full_c"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
        l.adjustments.contrast = contrast; l.adjustments.dehaze = dehaze; l.adjustments.highlights = hl;
        lm.layers.push_back(l);
        return lm;
    };
    auto diffBuffers = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) -> int {
        require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes && a.data && b.data, "buffer mismatch");
        int mx = 0;
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        for (size_t i = 0; i < a.sizeBytes; ++i) mx = std::max(mx, std::abs(int(pa[i]) - int(pb[i])));
        return mx;
    };

    Pipeline::RenderExecutionOptions ordRo{};
    ordRo.inputType = RenderInputType::DisplayBuffer;
    ordRo.inputPixels = ordBuf.data();
    ordRo.inputWidth = ow; ordRo.inputHeight = oh;
    ordRo.inputPixelFormat = PixelBufferFormat::RGB8;
    ordRo.inputColorSpace = ColorSpace::sRGB;
    ordRo.intent = RenderIntent::Final;
    ordRo.outputFormat = RenderOutputFormat::RGB8;

    Pipeline::RenderExecutionOptions rawRo{};
    rawRo.inputType = RenderInputType::Raw;
    rawRo.inputPath = rawPath;
    rawRo.intent = RenderIntent::Final;
    rawRo.outputFormat = RenderOutputFormat::RGB8;

    // 1) 100% mask contrast == whole contrast on Ordinary (sRGB & DisplayP3) and RAW (sRGB), CPU & Metal; 0 field builds; c==0 bit-exact.
    for (bool isRaw : {false, true}) {
        const auto& baseRo = isRaw ? rawRo : ordRo;
        for (ExportColorSpace ecs : {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3}) {
            if (isRaw && ecs == ExportColorSpace::DisplayP3) continue; // DisplayP3 covered on Ordinary + GLES
            for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
                Pipeline pipe;
                pipe.setGpuConfig(mode);
                CanonicalEditState base{};
                base.processingVersion = ProcessingVersion::BasicV5;
                base.exportColorSpace = ecs;
                base.saturation = 1.15f; // verify whole-contrast -> mask-contrast -> saturation order
                OwnedPixelBuffer outZeroWhole, outZeroMask;
                require(pipe.applyEditState(base) == RenderStatus::Ok && pipe.renderWithOptions(baseRo, nullptr, &outZeroWhole) == RenderStatus::Ok, "02i base render");
                auto stZeroMask = base;
                stZeroMask.localMasks = makeFullMask(0.0f);
                require(pipe.applyEditState(stZeroMask) == RenderStatus::Ok && pipe.renderWithOptions(baseRo, nullptr, &outZeroMask) == RenderStatus::Ok, "02i c=0 mask render");
                require(diffBuffers(outZeroWhole, outZeroMask) == 0, "02i contrast==0 mask must be bit-identical");

                for (float c : {-1.0f, -0.5f, 0.5f, 1.0f}) {
                    auto stW = base; stW.contrast = 1.0f + c;
                    auto stM = base; stM.localMasks = makeFullMask(c);
                    OwnedPixelBuffer outW, outM;
                    require(pipe.applyEditState(stW) == RenderStatus::Ok && pipe.renderWithOptions(baseRo, nullptr, &outW) == RenderStatus::Ok, "02i whole render");
                    require(pipe.applyEditState(stM) == RenderStatus::Ok && pipe.renderWithOptions(baseRo, nullptr, &outM) == RenderStatus::Ok, "02i mask render");
                    const int d = diffBuffers(outW, outM);
                    require(d <= 2, "02i 100% mask contrast must match whole <= 2 DN (isRaw=" +
                        std::to_string(isRaw) + " ecs=" + std::to_string(int(ecs)) + " gpu=" +
                        std::to_string(int(mode)) + " c=" + std::to_string(c) + " got=" + std::to_string(d) + ")");
                }
                require(pipe.basicToneFieldBuildCount() == 0, "02i contrast-only mask must build 0 BasicToneV3Field");
                require(pipe.dehazeAnalysisBuilds() == 0, "02i contrast-only mask must build 0 DehazeAnalysis");
            }
        }
    }

    // 2) Combined highlights + dehaze + contrast 100% mask == whole 3-slider parity on RAW & Ordinary (CPU & Metal).
    for (bool isRaw : {false, true}) {
        const auto& ro = isRaw ? rawRo : ordRo;
        for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
            Pipeline pipe;
            pipe.setGpuConfig(mode);
            CanonicalEditState stW{}, stM{};
            stW.processingVersion = stM.processingVersion = ProcessingVersion::BasicV5;
            stW.highlights = 0.5f; stW.atmosphere.dehaze = 0.4f; stW.contrast = 1.55f;
            stM.localMasks = makeFullMask(0.55f, 0.4f, 0.5f);
            OwnedPixelBuffer outW, outM;
            require(pipe.applyEditState(stW) == RenderStatus::Ok && pipe.renderWithOptions(ro, nullptr, &outW) == RenderStatus::Ok, "02i combo whole");
            require(pipe.applyEditState(stM) == RenderStatus::Ok && pipe.renderWithOptions(ro, nullptr, &outM) == RenderStatus::Ok, "02i combo mask");
            const int d = diffBuffers(outW, outM);
            require(d <= 2, "02i combined hl+dehaze+contrast 100% mask must match whole <= 2 DN (got=" + std::to_string(d) + ")");
        }
    }

    // 3) Stage 6 selection-weight preservation for ColorRange & LuminanceRange on RAW (CPU vs Metal <= 1 DN,
    //    and adding whole-image contrast/dehaze does not shift mask boundary in unaffected regions).
    {
        LocalMaskStackOptions lm;
        LocalMaskLayer lCr;
        lCr.id = "cr"; lCr.enabled = true; lCr.amount = 100.0f;
        MaskComponent compCr;
        compCr.id = "c"; compCr.kind = MaskComponentKind::ColorRange;
        compCr.colorRange = {20.0f, 0.55f, 0.45f, 45.0f, 35.0f, 40.0f, 40.0f};
        lCr.components = {compCr};
        lCr.adjustments.contrast = 0.85f; lCr.adjustments.dehaze = 0.45f;
        lm.layers.push_back(lCr);

        LocalMaskLayer lLr;
        lLr.id = "lr"; lLr.enabled = true; lLr.amount = 100.0f;
        MaskComponent compLr;
        compLr.id = "l"; compLr.kind = MaskComponentKind::LuminanceRange;
        compLr.luminanceRange = {0.55f, 0.95f, 0.10f, 0.10f};
        lLr.components = {compLr};
        lLr.adjustments.contrast = -0.6f;
        lm.layers.push_back(lLr);

        CanonicalEditState st{};
        st.processingVersion = ProcessingVersion::BasicV5;
        st.contrast = 1.4f; st.atmosphere.dehaze = 0.35f; st.saturation = 1.2f;
        st.localMasks = lm;

        Pipeline pCpu, pGpu;
        pCpu.setGpuConfig(GpuMode::Off);
        pGpu.setGpuConfig(GpuMode::Auto);
        OwnedPixelBuffer outCpu, outGpu;
        require(pCpu.applyEditState(st) == RenderStatus::Ok && pCpu.renderWithOptions(rawRo, nullptr, &outCpu) == RenderStatus::Ok, "02i weight CPU");
        require(pGpu.applyEditState(st) == RenderStatus::Ok && pGpu.renderWithOptions(rawRo, nullptr, &outGpu) == RenderStatus::Ok, "02i weight GPU");
        const int dGpu = diffBuffers(outCpu, outGpu);
        require(dGpu <= 1, "02i ColorRange+LuminanceRange CPU vs Metal must match <= 1 DN (got=" + std::to_string(dGpu) + ")");

        // Also verify pixels outside a tight LuminanceRange(0.75..1.0) on Ordinary with strong whole contrast (+1.0)
        // stay untouched by mask contrast (if Stage 8 weights were used, whole contrast +1.0 would push bright/dark across boundary).
        LocalMaskStackOptions darkLm;
        LocalMaskLayer dl;
        dl.id = "dark"; dl.enabled = true; dl.amount = 100.0f;
        MaskComponent dc;
        dc.id = "dc"; dc.kind = MaskComponentKind::LuminanceRange;
        dc.luminanceRange = {0.0f, 0.20f, 0.0f, 0.02f};
        dl.components = {dc};
        dl.adjustments.contrast = -1.0f;
        darkLm.layers.push_back(dl);

        CanonicalEditState stNoMask{}, stWithMask{};
        stNoMask.processingVersion = stWithMask.processingVersion = ProcessingVersion::BasicV5;
        stNoMask.contrast = stWithMask.contrast = 2.0f; // pushes mid-low tones darker in Stage 8
        stWithMask.localMasks = darkLm;
        OwnedPixelBuffer oNo, oYes;
        require(pCpu.applyEditState(stNoMask) == RenderStatus::Ok && pCpu.renderWithOptions(ordRo, nullptr, &oNo) == RenderStatus::Ok, "02i lr no mask");
        require(pCpu.applyEditState(stWithMask) == RenderStatus::Ok && pCpu.renderWithOptions(ordRo, nullptr, &oYes) == RenderStatus::Ok, "02i lr with mask");
        // Check a pixel at x=ow/2, y=oh/2 where Stage 6 sRGB luma is ~0.50 (well outside 0..0.22): MUST be 0 DN diff!
        const size_t midIdx = (static_cast<size_t>(oh / 2) * ow + (ow / 2)) * 3u;
        const auto* pNo = static_cast<const uint8_t*>(oNo.data);
        const auto* pYes = static_cast<const uint8_t*>(oYes.data);
        for (int c = 0; c < 3; ++c) {
            require(pNo[midIdx + c] == pYes[midIdx + c], "02i LuminanceRange Stage 6 boundary must not leak into midtones");
        }
    }

    // 4) Zoomed ROI preview with BasicV5 mask contrast matches full frame (<= 2 DN) on CPU & Metal.
    {
        CanonicalEditState st{};
        st.processingVersion = ProcessingVersion::BasicV5;
        st.saturation = 1.12f;
        st.localMasks = makeFullMask(0.75f);
        auto roiRo = ordRo;
        roiRo.intent = RenderIntent::Preview;
        roiRo.viewportRoi = {true, 0.25, 0.25, 0.75, 0.75, 256};
        for (GpuMode mode : {GpuMode::Off, GpuMode::Auto}) {
            Pipeline fullPipe, roiPipe;
            fullPipe.setGpuConfig(mode);
            roiPipe.setGpuConfig(mode);
            OwnedPixelBuffer fullOut, roiOut;
            require(fullPipe.applyEditState(st) == RenderStatus::Ok && fullPipe.renderWithOptions(ordRo, nullptr, &fullOut) == RenderStatus::Ok, "02i roi full");
            require(roiPipe.applyEditState(st) == RenderStatus::Ok && roiPipe.renderWithOptions(roiRo, nullptr, &roiOut) == RenderStatus::Ok, "02i roi crop");
            int mx = 0;
            const auto* fp = static_cast<const uint8_t*>(fullOut.data);
            const auto* rp = static_cast<const uint8_t*>(roiOut.data);
            const int ox = fullOut.width / 4, oy = fullOut.height / 4;
            for (int y = 0; y < roiOut.height; ++y)
                for (int x = 0; x < roiOut.width; ++x)
                    for (int c = 0; c < 3; ++c)
                        mx = std::max(mx, std::abs(int(fp[(size_t(oy + y) * fullOut.width + ox + x) * 3u + c]) -
                                                   int(rp[(size_t(y) * roiOut.width + x) * 3u + c])));
            require(mx <= 2, "02i mask contrast ROI must match full frame <= 2 DN (got=" + std::to_string(mx) + ")");
        }
    }

    // 5) 03b Tests 1-6: autoMask brush (CPU/Metal Resident/Metal Banded/ROI, Ord & RAW),
    //    same-layer ColorRange sat=-1+dehaze, RAW LuminanceRange [0.85,1.0] vs MaskOverlay,
    //    wide-gamut ColorRange weight invariance (sRGB/DisplayP3/AdobeRGB), and 2-layer ordering.
    {
        auto makeBrushMask = [](bool autoM, float dz, float ct) {
            LocalMaskStackOptions lm;
            LocalMaskLayer l;
            l.id = "bm"; l.enabled = true; l.amount = 100.0f;
            MaskComponent c;
            c.id = "bc"; c.kind = MaskComponentKind::Brush;
            BrushStroke bs;
            bs.radius = 0.25f; bs.feather = 0.0f; bs.flow = 100.0f; bs.density = 100.0f; bs.autoMask = autoM;
            bs.points = {{0.5f, 0.5f}};
            c.brush.strokes = {bs};
            l.components = {c};
            l.adjustments.dehaze = dz; l.adjustments.contrast = ct;
            lm.layers = {l};
            return lm;
        };
        // Test 1 & 2: autoMask brush on uniform patches (0.2..0.8), Ord & RAW, CPU vs Metal Resident vs Metal Banded vs ROI <= 1 DN.
        for (uint8_t lv : {uint8_t(51), uint8_t(128), uint8_t(204)}) {
            std::vector<uint8_t> flat(size_t(ow) * oh * 3u, lv);
            auto fRo = ordRo; fRo.inputPixels = flat.data();
            CanonicalEditState stA{}, stP{};
            stA.processingVersion = stP.processingVersion = ProcessingVersion::BasicV5;
            stA.localMasks = makeBrushMask(true, 0.8f, 0.5f);
            stP.localMasks = makeBrushMask(false, 0.8f, 0.5f);
            Pipeline pCpu, pGpu, pRoi;
            pCpu.setGpuConfig(GpuMode::Off); pGpu.setGpuConfig(GpuMode::Auto); pRoi.setGpuConfig(GpuMode::Auto);
            OwnedPixelBuffer cA, cP, gA, rA;
            require(pCpu.applyEditState(stA) == RenderStatus::Ok && pCpu.renderWithOptions(fRo, nullptr, &cA) == RenderStatus::Ok, "03b cpu auto");
            require(pCpu.applyEditState(stP) == RenderStatus::Ok && pCpu.renderWithOptions(fRo, nullptr, &cP) == RenderStatus::Ok, "03b cpu plain");
            require(pGpu.applyEditState(stA) == RenderStatus::Ok && pGpu.renderWithOptions(fRo, nullptr, &gA) == RenderStatus::Ok, "03b gpu auto");
            require(diffBuffers(cA, cP) <= 1, "03b Test 1 Ord autoMask vs plain <= 1 DN");
            require(diffBuffers(cA, gA) <= 1, "03b Test 2 Ord CPU vs Metal <= 1 DN");
            auto roiF = fRo; roiF.intent = RenderIntent::Preview;
            roiF.viewportRoi = {true, 0.25, 0.25, 0.75, 0.75, 256};
            require(pRoi.applyEditState(stA) == RenderStatus::Ok && pRoi.renderWithOptions(roiF, nullptr, &rA) == RenderStatus::Ok, "03b roi auto");
            int roiDiff = 0;
            const auto* cp = static_cast<const uint8_t*>(cA.data);
            const auto* rp = static_cast<const uint8_t*>(rA.data);
            for (int y = 0; y < rA.height; ++y)
                for (int x = 0; x < rA.width; ++x)
                    for (int ch = 0; ch < 3; ++ch)
                        roiDiff = std::max(roiDiff, std::abs(int(cp[(size_t(oh / 4 + y) * ow + ow / 4 + x) * 3u + ch]) - int(rp[(size_t(y) * rA.width + x) * 3u + ch])));
            require(roiDiff <= 1, "03b Test 2 Ord ROI vs full <= 1 DN (got=" + std::to_string(roiDiff) + ")");
        }
        // Whole-picture dehaze on flat grays. 17/255 steps sit exactly on the edges of the GPU's 4096 airlight bins.
        for (int lv = 17; lv <= 255; lv += 17) {
            std::vector<uint8_t> flat(size_t(ow) * oh * 3u, static_cast<uint8_t>(lv));
            auto fRo = ordRo; fRo.inputPixels = flat.data();
            CanonicalEditState st{}; st.processingVersion = ProcessingVersion::BasicV5; st.atmosphere.dehaze = 0.8f;
            Pipeline pCpu, pGpu; pCpu.setGpuConfig(GpuMode::Off); pGpu.setGpuConfig(GpuMode::Auto);
            OwnedPixelBuffer c, g;
            require(pCpu.applyEditState(st) == RenderStatus::Ok && pCpu.renderWithOptions(fRo, nullptr, &c) == RenderStatus::Ok, "flat gray cpu");
            require(pGpu.applyEditState(st) == RenderStatus::Ok && pGpu.renderWithOptions(fRo, nullptr, &g) == RenderStatus::Ok, "flat gray gpu");
            const int d = diffBuffers(c, g);
            require(d <= 1, "flat gray dehaze CPU vs GPU <= 1 DN (level=" + std::to_string(lv) + ", got=" + std::to_string(d) + ")");
        }
        // Test 1 & 2 on RAW + Metal Banded (1536x1024 with 16MiB VRAM cap)
        {
            CanonicalEditState stA{}; stA.processingVersion = ProcessingVersion::BasicV5;
            stA.localMasks = makeBrushMask(true, 0.8f, 0.5f);
            Pipeline pCpu, pGpu; pCpu.setGpuConfig(GpuMode::Off); pGpu.setGpuConfig(GpuMode::Auto);
            OwnedPixelBuffer cA, gA;
            require(pCpu.applyEditState(stA) == RenderStatus::Ok && pCpu.renderWithOptions(rawRo, nullptr, &cA) == RenderStatus::Ok, "03b raw cpu");
            require(pGpu.applyEditState(stA) == RenderStatus::Ok && pGpu.renderWithOptions(rawRo, nullptr, &gA) == RenderStatus::Ok, "03b raw gpu");
            require(diffBuffers(cA, gA) <= 1, "03b Test 2 RAW autoMask CPU vs Metal <= 1 DN");

            const int bw = 1536, bh = 1024;
            std::vector<uint8_t> bigFlat(size_t(bw) * bh * 3u, uint8_t(153));
            auto bRo = ordRo; bRo.inputPixels = bigFlat.data(); bRo.inputWidth = bw; bRo.inputHeight = bh;
            CanonicalEditState stP = stA; stP.localMasks = makeBrushMask(false, 0.8f, 0.5f);
            setenv("SONY2FUJI_SIMULATED_VRAM_BYTES", "16777216", 1);
            Pipeline pBand; pBand.setGpuConfig(GpuMode::Auto);
            OwnedPixelBuffer bA, bP;
            const bool okBA = pBand.applyEditState(stA) == RenderStatus::Ok && pBand.renderWithOptions(bRo, nullptr, &bA) == RenderStatus::Ok;
            const bool okBP = pBand.applyEditState(stP) == RenderStatus::Ok && pBand.renderWithOptions(bRo, nullptr, &bP) == RenderStatus::Ok;
            unsetenv("SONY2FUJI_SIMULATED_VRAM_BYTES");
            require(okBA && okBP && diffBuffers(bA, bP) <= 1, "03b Test 2 Metal Banded autoMask vs plain <= 1 DN");
        }
        // Test 3: Same-layer blue sky ColorRange: sat=-1 + dehaze=+0.6
        {
            std::vector<uint8_t> sky(size_t(ow) * oh * 3u);
            for (int y = 0; y < oh; ++y)
                for (int x = 0; x < ow; ++x) {
                    const size_t i = (size_t(y) * ow + x) * 3u;
                    if (y < 6) { sky[i] = 248; sky[i + 1] = 248; sky[i + 2] = 248; } // bright cloud sets airlight A > sky
                    else if (y < oh / 2) { sky[i] = 88; sky[i + 1] = 148; sky[i + 2] = 228; }
                    else { sky[i] = 170; sky[i + 1] = 150; sky[i + 2] = 102; }
                }
            auto sRo = ordRo; sRo.inputPixels = sky.data();
            LocalMaskStackOptions lmBoth, lmSat;
            LocalMaskLayer l; l.id = "sky"; l.enabled = true; l.amount = 100.0f;
            MaskComponent cr; cr.id = "c"; cr.kind = MaskComponentKind::ColorRange;
            cr.colorRange = {215.0f, 0.70f, 0.60f, 60.0f, 50.0f, 60.0f, 60.0f};
            l.components = {cr}; l.adjustments.saturation = -1.0f;
            lmSat.layers = {l}; l.adjustments.dehaze = 0.6f; lmBoth.layers = {l};
            CanonicalEditState stS{}, stB{};
            stS.processingVersion = stB.processingVersion = ProcessingVersion::BasicV5;
            stS.localMasks = lmSat; stB.localMasks = lmBoth;
            for (GpuMode gm : {GpuMode::Off, GpuMode::Auto}) {
                Pipeline p; p.setGpuConfig(gm);
                OwnedPixelBuffer oS, oB;
                require(p.applyEditState(stS) == RenderStatus::Ok && p.renderWithOptions(sRo, nullptr, &oS) == RenderStatus::Ok, "03b t3 sat");
                require(p.applyEditState(stB) == RenderStatus::Ok && p.renderWithOptions(sRo, nullptr, &oB) == RenderStatus::Ok, "03b t3 both");
                const size_t skyIdx = (size_t(oh / 4) * ow + ow / 2) * 3u;
                const size_t gndIdx = (size_t(oh * 3 / 4) * ow + ow / 2) * 3u;
                const int skyDelta = std::abs(int(static_cast<const uint8_t*>(oB.data)[skyIdx]) - int(static_cast<const uint8_t*>(oS.data)[skyIdx]));
                const int gndDelta = std::abs(int(static_cast<const uint8_t*>(oB.data)[gndIdx]) - int(static_cast<const uint8_t*>(oS.data)[gndIdx]));
                require(skyDelta > 5 && gndDelta == 0, "03b Test 3 same-layer ColorRange sat=-1+dehaze must affect sky only");
            }
        }
        // Test 4: RAW LuminanceRange [0.85, 1.0] + dehaze matches MaskOverlay active region
        {
            LocalMaskStackOptions lrLm;
            LocalMaskLayer l; l.id = "hl"; l.enabled = true; l.amount = 100.0f;
            MaskComponent c; c.id = "lr"; c.kind = MaskComponentKind::LuminanceRange;
            c.luminanceRange = {0.85f, 1.0f, 0.02f, 0.0f};
            l.components = {c}; l.adjustments.dehaze = 0.8f;
            lrLm.layers = {l};
            CanonicalEditState stBase{}, stMask{};
            stBase.processingVersion = stMask.processingVersion = ProcessingVersion::BasicV5;
            stBase.exposureEv = stMask.exposureEv = 1.5f; // ensure bright pixels exist in [0.85, 1.0]
            stMask.localMasks = lrLm;
            Pipeline p; p.setGpuConfig(GpuMode::Auto);
            OwnedPixelBuffer oBase, oMask, oOverlay;
            require(p.applyEditState(stBase) == RenderStatus::Ok && p.renderWithOptions(rawRo, nullptr, &oBase) == RenderStatus::Ok, "03b t4 base");
            require(p.applyEditState(stMask) == RenderStatus::Ok && p.renderWithOptions(rawRo, nullptr, &oMask) == RenderStatus::Ok, "03b t4 mask");
            Pipeline::MaskOverlayOptions ov{}; ov.layerIndex = 0; ov.opacity = 1.0f;
            require(p.renderMaskOverlayWithOptions(rawRo, ov, nullptr, oOverlay) == RenderStatus::Ok, "03b t4 overlay");
            const auto* pb = static_cast<const uint8_t*>(oBase.data);
            const auto* pm = static_cast<const uint8_t*>(oMask.data);
            const auto* po = static_cast<const uint8_t*>(oOverlay.data);
            int affectedInside = 0, leakedOutside = 0;
            for (int i = 0; i < oBase.width * oBase.height; ++i) {
                const uint8_t a = po[size_t(i) * 4u + 3u];
                const int d = std::max({std::abs(int(pb[i * 3]) - int(pm[i * 3])),
                    std::abs(int(pb[i * 3 + 1]) - int(pm[i * 3 + 1])), std::abs(int(pb[i * 3 + 2]) - int(pm[i * 3 + 2]))});
                if (a >= 200 && d >= 2) ++affectedInside;
                if (a == 0 && d > 0) ++leakedOutside;
            }
            require(affectedInside > 0 && leakedOutside == 0,
                "03b Test 4 RAW LuminanceRange [0.85,1.0] must match MaskOverlay (inside=" +
                std::to_string(affectedInside) + " leaked=" + std::to_string(leakedOutside) + ")");
        }
        // Test 5: ColorRange weights invariant across sRGB, DisplayP3, AdobeRGB
        {
            LocalMaskStackOptions crLm;
            LocalMaskLayer l; l.id = "cr"; l.enabled = true; l.amount = 100.0f;
            MaskComponent cr; cr.id = "c"; cr.kind = MaskComponentKind::ColorRange;
            cr.colorRange = {20.0f, 0.55f, 0.50f, 35.0f, 30.0f, 35.0f, 35.0f};
            l.components = {cr}; l.adjustments.dehaze = 0.7f; l.adjustments.contrast = 0.6f;
            crLm.layers = {l};
            std::vector<uint8_t> footprint[3];
            const ExportColorSpace spaces[3] = {ExportColorSpace::sRGB, ExportColorSpace::DisplayP3, ExportColorSpace::AdobeRGB};
            for (int si = 0; si < 3; ++si) {
                CanonicalEditState st0{}, st1{};
                st0.processingVersion = st1.processingVersion = ProcessingVersion::BasicV5;
                st0.exportColorSpace = st1.exportColorSpace = spaces[si];
                st1.localMasks = crLm;
                Pipeline p; p.setGpuConfig(GpuMode::Auto);
                OwnedPixelBuffer o0, o1;
                require(p.applyEditState(st0) == RenderStatus::Ok && p.renderWithOptions(ordRo, nullptr, &o0) == RenderStatus::Ok, "03b t5 base");
                require(p.applyEditState(st1) == RenderStatus::Ok && p.renderWithOptions(ordRo, nullptr, &o1) == RenderStatus::Ok, "03b t5 mask");
                footprint[si].resize(size_t(ow) * oh);
                const auto* p0 = static_cast<const uint8_t*>(o0.data);
                const auto* p1 = static_cast<const uint8_t*>(o1.data);
                for (int i = 0; i < ow * oh; ++i) {
                    const int d = std::max({std::abs(int(p0[i * 3]) - int(p1[i * 3])),
                        std::abs(int(p0[i * 3 + 1]) - int(p1[i * 3 + 1])), std::abs(int(p0[i * 3 + 2]) - int(p1[i * 3 + 2]))});
                    footprint[si][i] = (d >= 3) ? 2u : (d == 0 ? 0u : 1u);
                }
            }
            int strongMismatch = 0;
            for (int i = 0; i < ow * oh; ++i) {
                if ((footprint[0][i] == 2u && (footprint[1][i] == 0u || footprint[2][i] == 0u)) ||
                    (footprint[0][i] == 0u && (footprint[1][i] == 2u || footprint[2][i] == 2u))) ++strongMismatch;
            }
            require(strongMismatch == 0, "03b Test 5 ColorRange footprint must stay invariant across sRGB/DisplayP3/AdobeRGB");
        }
        // Test 6: 2-layer pixel-dependent masks (Layer 0 +2EV -> Layer 1 LuminanceRange [0.50, 1.0] + dehaze/contrast)
        {
            std::vector<uint8_t> dark(size_t(ow) * oh * 3u, uint8_t(76));
            auto dRo = ordRo; dRo.inputPixels = dark.data();
            LocalMaskStackOptions oneL, twoL;
            LocalMaskLayer l0, l1;
            l0.id = "l0"; l0.enabled = true; l0.inverted = true; l0.amount = 100.0f;
            // Stage 6 non-exposure lift (since BasicV5 displayInput exposureEv runs in pre-Stage-6 DisplayV5ExpWb per 10b).
            l0.adjustments.toneCurve.mode = ToneCurveMode::Custom;
            l0.adjustments.toneCurve.count = 3;
            l0.adjustments.toneCurve.points[0] = {0.0, 0.0};
            l0.adjustments.toneCurve.points[1] = {0.3, 0.75};
            l0.adjustments.toneCurve.points[2] = {1.0, 1.0};
            l0.adjustments.dehaze = 0.2f;
            l1.id = "l1"; l1.enabled = true; l1.amount = 100.0f;
            MaskComponent lr; lr.id = "lr"; lr.kind = MaskComponentKind::LuminanceRange;
            lr.luminanceRange = {0.50f, 1.0f, 0.02f, 0.0f};
            l1.components = {lr}; l1.adjustments.dehaze = 0.8f; l1.adjustments.contrast = 0.8f;
            oneL.layers = {l0}; twoL.layers = {l0, l1};
            CanonicalEditState st1{}, st2{};
            st1.processingVersion = st2.processingVersion = ProcessingVersion::BasicV5;
            st1.localMasks = oneL; st2.localMasks = twoL;
            OwnedPixelBuffer c1, c2, g2;
            Pipeline pCpu, pGpu; pCpu.setGpuConfig(GpuMode::Off); pGpu.setGpuConfig(GpuMode::Auto);
            require(pCpu.applyEditState(st1) == RenderStatus::Ok && pCpu.renderWithOptions(dRo, nullptr, &c1) == RenderStatus::Ok, "03b t6 c1");
            require(pCpu.applyEditState(st2) == RenderStatus::Ok && pCpu.renderWithOptions(dRo, nullptr, &c2) == RenderStatus::Ok, "03b t6 c2");
            require(pGpu.applyEditState(st2) == RenderStatus::Ok && pGpu.renderWithOptions(dRo, nullptr, &g2) == RenderStatus::Ok, "03b t6 g2");
            require(diffBuffers(c1, c2) > 5 && diffBuffers(c2, g2) <= 1, "03b Test 6 2-layer pixel-dependent ordering");
        }
    }
}

void verifyTextureV5CacheAndEarlyResizeContract(const std::string& rawPath) {
    (void)rawPath;
    auto maxBufDn = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) -> int {
        require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes && a.data && b.data,
            "04b buffer dimensions match");
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        int md = 0;
        for (size_t i = 0; i < a.sizeBytes; ++i) md = std::max(md, std::abs(int(pa[i]) - int(pb[i])));
        return md;
    };

    // F1 CPU: 2048x1536 flat image; preview texture=+1, then local mask / spotHeal / clarity strictly between old 4096-sampled columns.
    {
        constexpr uint32_t W = 2048, H = 1536;
        std::vector<uint8_t> flat(size_t(W) * H * 3u, 128u);
        Pipeline::RenderExecutionOptions ro{};
        ro.inputType = RenderInputType::DisplayBuffer;
        ro.inputPixels = flat.data();
        ro.inputWidth = W;
        ro.inputHeight = H;
        ro.inputPixelFormat = PixelBufferFormat::RGB8;
        ro.intent = RenderIntent::Preview;
        ro.sizeMode = RenderSizeMode::Native;
        ro.outputTarget = RenderOutputTarget::Buffer;
        ro.outputFormat = RenderOutputFormat::RGB8;

        CanonicalEditState stBase{};
        stBase.processingVersion = ProcessingVersion::BasicV5;
        stBase.atmosphere.texture = 1.0f;

        // 1) Small radial mask (exposure=+1) at x in [64, 192] (avoids old x % 256 == 0 sampling stride)
        {
            CanonicalEditState stMask = stBase;
            LocalMaskLayer l; l.id = "small"; l.enabled = true; l.amount = 100.0f;
            MaskComponent c; c.id = "r"; c.kind = MaskComponentKind::RadialGradient;
            c.radial = {{128.0f / float(W), 0.5f}, 64.0f / float(W), 128.0f / float(H), 0.0f, 0.0f, 50.0f};
            l.components = {c};
            l.adjustments.exposureEv = 1.0f;
            stMask.localMasks.layers = {l};

            Pipeline cached, fresh;
            cached.setGpuConfig(GpuMode::Off);
            fresh.setGpuConfig(GpuMode::Off);
            OwnedPixelBuffer o1, oC, oF;
            require(cached.applyEditState(stBase) == RenderStatus::Ok && cached.renderWithOptions(ro, nullptr, &o1) == RenderStatus::Ok, "04b F1 mask base");
            require(cached.applyEditState(stMask) == RenderStatus::Ok && cached.renderWithOptions(ro, nullptr, &oC) == RenderStatus::Ok, "04b F1 mask cached");
            require(fresh.applyEditState(stMask) == RenderStatus::Ok && fresh.renderWithOptions(ro, nullptr, &oF) == RenderStatus::Ok, "04b F1 mask fresh");
            const int dn = maxBufDn(oC, oF);
            require(dn <= 1 && cached.textureV5FieldBuilds() == 2,
                "04b F1 CPU small mask between sampled columns must invalidate cache (dn=" + std::to_string(dn) +
                ", builds=" + std::to_string(cached.textureV5FieldBuilds()) + ")");
        }
        // 2) spotHeal clone strictly between sampled columns
        {
            std::vector<uint8_t> imgHeal = flat;
            for (uint32_t y = 700; y < 840; ++y)
                for (uint32_t x = 960; x < 1090; ++x) {
                    const size_t i = (size_t(y) * W + x) * 3u;
                    imgHeal[i] = imgHeal[i + 1] = imgHeal[i + 2] = 230u;
                }
            auto roHeal = ro; roHeal.inputPixels = imgHeal.data();
            CanonicalEditState stHeal = stBase;
            SpotHealItem hi;
            hi.id = "h1"; hi.mode = SpotHealMode::Clone; hi.shape = SpotHealShape::Circle;
            hi.sourceMode = SpotHealSourceMode::Manual; hi.enabled = true;
            hi.target = {128.0f / float(W), 0.5f}; hi.source = {1024.0f / float(W), 0.5f};
            hi.radius = 40.0f / float(W); hi.feather = 0.0f; hi.opacity = 100.0f;
            stHeal.spotHeal.items = {hi};

            Pipeline cached, fresh;
            cached.setGpuConfig(GpuMode::Off);
            fresh.setGpuConfig(GpuMode::Off);
            OwnedPixelBuffer o1, oC, oF;
            require(cached.applyEditState(stBase) == RenderStatus::Ok && cached.renderWithOptions(roHeal, nullptr, &o1) == RenderStatus::Ok, "04b F1 heal base");
            require(cached.applyEditState(stHeal) == RenderStatus::Ok && cached.renderWithOptions(roHeal, nullptr, &oC) == RenderStatus::Ok, "04b F1 heal cached");
            require(fresh.applyEditState(stHeal) == RenderStatus::Ok && fresh.renderWithOptions(roHeal, nullptr, &oF) == RenderStatus::Ok, "04b F1 heal fresh");
            const int dn = maxBufDn(oC, oF);
            require(dn <= 1 && cached.textureV5FieldBuilds() == 2,
                "04b F1 CPU spotHeal between sampled columns must invalidate cache (dn=" + std::to_string(dn) + ")");
        }
        // 3) clarity change affecting a local feature strictly between sampled columns
        {
            std::vector<uint8_t> imgClarity = flat;
            for (uint32_t y = 730; y < 806; ++y)
                for (uint32_t x = 90; x < 166; ++x) {
                    const size_t i = (size_t(y) * W + x) * 3u;
                    imgClarity[i] = imgClarity[i + 1] = imgClarity[i + 2] = 225u;
                }
            auto roCl = ro; roCl.inputPixels = imgClarity.data();
            CanonicalEditState stCl = stBase;
            stCl.atmosphere.clarity = 0.8f;

            Pipeline cached, fresh;
            cached.setGpuConfig(GpuMode::Off);
            fresh.setGpuConfig(GpuMode::Off);
            OwnedPixelBuffer o1, oC, oF;
            require(cached.applyEditState(stBase) == RenderStatus::Ok && cached.renderWithOptions(roCl, nullptr, &o1) == RenderStatus::Ok, "04b F1 clarity base");
            require(cached.applyEditState(stCl) == RenderStatus::Ok && cached.renderWithOptions(roCl, nullptr, &oC) == RenderStatus::Ok, "04b F1 clarity cached");
            require(fresh.applyEditState(stCl) == RenderStatus::Ok && fresh.renderWithOptions(roCl, nullptr, &oF) == RenderStatus::Ok, "04b F1 clarity fresh");
            const int dn = maxBufDn(oC, oF);
            require(dn <= 1 && cached.textureV5FieldBuilds() == 2,
                "04b F1 CPU clarity change must invalidate cache (dn=" + std::to_string(dn) + ")");
        }
    }

    // F3: CPU Preview downscale (viewportPreview=false) with ONLY BasicV5 mask contrast matches Metal <= 1 DN;
    //     Version 4 identical scenario preserves early-resize bit-identically.
    {
        constexpr uint32_t W = 1024, H = 768;
        std::vector<uint8_t> stripes(size_t(W) * H * 3u);
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) {
                const uint8_t v = (((x / 2u) & 1u) == 0u) ? 190u : 0u;
                const size_t i = (size_t(y) * W + x) * 3u;
                stripes[i] = stripes[i + 1] = stripes[i + 2] = v;
            }
        }
        Pipeline::RenderExecutionOptions ro{};
        ro.inputType = RenderInputType::DisplayBuffer;
        ro.inputPixels = stripes.data();
        ro.inputWidth = W;
        ro.inputHeight = H;
        ro.inputPixelFormat = PixelBufferFormat::RGB8;
        ro.intent = RenderIntent::Preview;
        ro.sizeMode = RenderSizeMode::LimitLongEdge;
        ro.longEdge = 256;
        ro.outputTarget = RenderOutputTarget::Buffer;
        ro.outputFormat = RenderOutputFormat::RGB8;

        LocalMaskLayer l; l.id = "mc"; l.enabled = true; l.inverted = true; l.amount = 100.0f;
        l.adjustments.contrast = 1.0f;
        CanonicalEditState stV5{};
        stV5.processingVersion = ProcessingVersion::BasicV5;
        stV5.localMasks.layers = {l};

        Pipeline pCpu, pGpu;
        pCpu.setGpuConfig(GpuMode::Off);
        pCpu.setViewportPreview(false);
        pGpu.setGpuConfig(GpuMode::Auto);
        pGpu.setViewportPreview(false);
        OwnedPixelBuffer bCpu, bGpu;
        require(pCpu.applyEditState(stV5) == RenderStatus::Ok && pCpu.renderWithOptions(ro, nullptr, &bCpu) == RenderStatus::Ok, "04b F3 V5 CPU");
        require(pGpu.applyEditState(stV5) == RenderStatus::Ok && pGpu.renderWithOptions(ro, nullptr, &bGpu) == RenderStatus::Ok, "04b F3 V5 GPU");
        const int dn = maxBufDn(bCpu, bGpu);
        require(dn <= 1, "04b F3 CPU Preview downscale BasicV5 mask-contrast-only must match GPU <= 1 DN (dn=" + std::to_string(dn) + ")");

        // Version 4 must keep early-resize behavior: V4 CPU Preview matches V4 Metal Preview (<= 1 DN) and differs from V4 Final (> 10 DN).
        CanonicalEditState stV4 = stV5;
        stV4.processingVersion = ProcessingVersion::FrontEndV4;
        Pipeline pV4Cpu, pV4Gpu, pV4Final;
        pV4Cpu.setGpuConfig(GpuMode::Off); pV4Cpu.setViewportPreview(false);
        pV4Gpu.setGpuConfig(GpuMode::Auto); pV4Gpu.setViewportPreview(false);
        pV4Final.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer bV4Cpu, bV4Gpu, bV4Final;
        auto roFinal = ro; roFinal.intent = RenderIntent::Final;
        require(pV4Cpu.applyEditState(stV4) == RenderStatus::Ok && pV4Cpu.renderWithOptions(ro, nullptr, &bV4Cpu) == RenderStatus::Ok, "04b F3 V4 CPU");
        require(pV4Gpu.applyEditState(stV4) == RenderStatus::Ok && pV4Gpu.renderWithOptions(ro, nullptr, &bV4Gpu) == RenderStatus::Ok, "04b F3 V4 GPU");
        require(pV4Final.applyEditState(stV4) == RenderStatus::Ok && pV4Final.renderWithOptions(roFinal, nullptr, &bV4Final) == RenderStatus::Ok, "04b F3 V4 Final");
        require(maxBufDn(bV4Cpu, bV4Gpu) <= 1 && maxBufDn(bV4Cpu, bV4Final) > 10,
            "04b F3 Version 4 CPU Preview downscale must keep early-resize behavior (cpuVsGpu=" +
            std::to_string(maxBufDn(bV4Cpu, bV4Gpu)) + ", prevVsFinal=" + std::to_string(maxBufDn(bV4Cpu, bV4Final)) + ")");
    }
    // 05/0.5: releaseWorkspaces, releaseCaches, and source switch truly free textureV5Field.ab heap capacity while keeping builds.
    {
        constexpr uint32_t W = 256, H = 192;
        std::vector<uint8_t> imgA(size_t(W) * H * 3u, 110u);
        std::vector<uint8_t> imgB(size_t(W) * H * 3u, 160u);
        Pipeline::RenderExecutionOptions roA{};
        roA.inputType = RenderInputType::DisplayBuffer;
        roA.inputPixels = imgA.data(); roA.inputWidth = W; roA.inputHeight = H;
        roA.inputPixelFormat = PixelBufferFormat::RGB8;
        roA.intent = RenderIntent::Preview; roA.sizeMode = RenderSizeMode::Native;
        roA.outputTarget = RenderOutputTarget::Buffer; roA.outputFormat = RenderOutputFormat::RGB8;
        Pipeline::RenderExecutionOptions roB = roA;
        roB.inputPixels = imgB.data();

        CanonicalEditState stTex{}; stTex.processingVersion = ProcessingVersion::BasicV5; stTex.atmosphere.texture = 0.5f;
        CanonicalEditState stZero{}; stZero.processingVersion = ProcessingVersion::BasicV5;
        Pipeline p; p.setGpuConfig(GpuMode::Off);
        OwnedPixelBuffer out;
        require(p.applyEditState(stTex) == RenderStatus::Ok && p.renderWithOptions(roA, nullptr, &out) == RenderStatus::Ok, "05/0.5 render 1");
        require(p.textureV5FieldBuilds() == 1 && p.textureV5FieldCapacityBytes() > 0, "05/0.5 texture field allocated");
        p.releaseWorkspaces();
        require(p.textureV5FieldBuilds() == 1 && p.textureV5FieldCapacityBytes() == 0, "05/0.5 releaseWorkspaces frees capacity keeping builds");
        require(p.renderWithOptions(roA, nullptr, &out) == RenderStatus::Ok, "05/0.5 render 2");
        require(p.textureV5FieldBuilds() == 2 && p.textureV5FieldCapacityBytes() > 0, "05/0.5 texture field re-allocated");
        p.releaseCaches();
        require(p.textureV5FieldBuilds() == 2 && p.textureV5FieldCapacityBytes() == 0, "05/0.5 releaseCaches frees capacity keeping builds");
        require(p.renderWithOptions(roA, nullptr, &out) == RenderStatus::Ok, "05/0.5 render 3");
        require(p.textureV5FieldBuilds() == 3 && p.textureV5FieldCapacityBytes() > 0, "05/0.5 texture field allocated before photo switch");
        require(p.applyEditState(stZero) == RenderStatus::Ok && p.renderWithOptions(roB, nullptr, &out) == RenderStatus::Ok, "05/0.5 switch image");
        require(p.textureV5FieldBuilds() == 3 && p.textureV5FieldCapacityBytes() == 0, "05/0.5 source switch frees capacity keeping builds");
    }
}

void verifyNonRawRoiLocalMaskCacheVersionIsolation() {
    // 08b Item 2: non-RAW DisplayBuffer (> 1024px) in ROI with auto-mask brush must not reuse v4 localMaskCache after switching to v5.
    const int W = 3072, H = 1024;
    std::vector<uint8_t> img(size_t(W) * H * 3u, 0u);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const size_t idx = (size_t(y) * W + x) * 3u;
            if (x < W / 2) {
                // Period-3 vertical stripes at 3x downscale (3072 -> 1024): v4 bilinear samples
                // (gx + 0.5)*3 - 0.5 = 3*gx + 1 (pure 250 across the entire left half), while v5 area-average blends to 90.
                const uint8_t v = (x % 3 == 1) ? 250u : 10u;
                img[idx + 0] = v; img[idx + 1] = v; img[idx + 2] = v;
            } else {
                // Smooth mid-dark right half (90) matches v5 area-average anchor (90) and rejects v4 bilinear (250).
                img[idx + 0] = 90u; img[idx + 1] = 90u; img[idx + 2] = 90u;
            }
        }
    }
    LocalMaskStackOptions lm;
    LocalMaskLayer layer;
    layer.id = "automask_v4v5";
    layer.enabled = true;
    layer.amount = 100.0f;
    layer.adjustments.exposureEv = 1.5f;
    MaskComponent comp;
    comp.kind = MaskComponentKind::Brush;
    comp.op = MaskBooleanOp::Add;
    BrushStroke stroke;
    stroke.autoMask = true;
    stroke.radius = 0.25f;
    stroke.feather = 0.0f;
    stroke.flow = 100.0f;
    stroke.points = {{0.05f, 0.50f}, {0.60f, 0.50f}};
    comp.brush.strokes.push_back(stroke);
    layer.components.push_back(comp);
    lm.layers.push_back(layer);

    Pipeline::RenderExecutionOptions ro{};
    ro.inputType = RenderInputType::DisplayBuffer;
    ro.inputPixels = img.data();
    ro.inputWidth = W;
    ro.inputHeight = H;
    ro.inputPixelFormat = PixelBufferFormat::RGB8;
    ro.inputColorSpace = ColorSpace::sRGB;
    ro.intent = RenderIntent::Preview;
    ro.outputTarget = RenderOutputTarget::Buffer;
    ro.outputFormat = RenderOutputFormat::RGB8;
    ro.viewportRoi = {true, 0.50, 0.35, 0.75, 0.65, 512};

    CanonicalEditState stV4{};
    stV4.processingVersion = ProcessingVersion::FrontEndV4;
    stV4.localMasks = lm;
    CanonicalEditState stV5 = stV4;
    stV5.processingVersion = ProcessingVersion::BasicV5;

    Pipeline reused;
    reused.setGpuConfig(GpuMode::Off);
    OwnedPixelBuffer outV4, outV5Reused, outV5Fresh;
    require(reused.applyEditState(stV4) == RenderStatus::Ok &&
            reused.renderWithOptions(ro, nullptr, &outV4) == RenderStatus::Ok, "08b ROI v4 render");
    require(reused.applyEditState(stV5) == RenderStatus::Ok &&
            reused.renderWithOptions(ro, nullptr, &outV5Reused) == RenderStatus::Ok, "08b ROI v5 reused render");

    Pipeline fresh;
    fresh.setGpuConfig(GpuMode::Off);
    require(fresh.applyEditState(stV5) == RenderStatus::Ok &&
            fresh.renderWithOptions(ro, nullptr, &outV5Fresh) == RenderStatus::Ok, "08b ROI v5 fresh render");

    auto maxDiffBytes = [](const OwnedPixelBuffer& a, const OwnedPixelBuffer& b) -> int {
        require(a.width == b.width && a.height == b.height && a.sizeBytes == b.sizeBytes && a.data && b.data, "08b buf mismatch");
        int mx = 0;
        const auto* pa = static_cast<const uint8_t*>(a.data);
        const auto* pb = static_cast<const uint8_t*>(b.data);
        for (size_t i = 0; i < a.sizeBytes; ++i) mx = std::max(mx, std::abs(int(pa[i]) - int(pb[i])));
        return mx;
    };
    const int diffV4V5 = maxDiffBytes(outV4, outV5Fresh);
    const int diffReusedFresh = maxDiffBytes(outV5Reused, outV5Fresh);
    std::cout << "08b non-RAW ROI localMaskCache v4->v5 diffV4V5=" << diffV4V5
              << " diffReusedFresh=" << diffReusedFresh << " DN\n";
    require(diffV4V5 >= 10, "08b test fixture must differentiate v4 vs v5 guide anchor (got " + std::to_string(diffV4V5) + " DN)");
    require(diffReusedFresh == 0, "08b non-RAW ROI v4->v5 switch must invalidate localMaskCache (got " + std::to_string(diffReusedFresh) + " DN)");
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
        verifyBasicV5LocalMaskToneContract(rawPath);
        verifyBasicV5LocalMaskContrastContract(rawPath);
        verifyTextureV5CacheAndEarlyResizeContract(rawPath);
        verifyNonRawRoiLocalMaskCacheVersionIsolation();
        std::cout << "PASS: BasicToneV3Field cache decouples scalar exposure, caches ROI/mask overlay, and isolates v4/v5 across CPU/Auto\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
