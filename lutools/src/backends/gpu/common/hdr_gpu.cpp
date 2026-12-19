#include "backends/gpu/common/hdr_gpu.h"

#include "base/processing_cancellation.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace sony2fuji::hdr {
namespace {

thread_local bool gHasThreadGpuMode = false;
thread_local GpuMode gThreadGpuMode = GpuMode::Auto;
thread_local HdrGpuBackend gLastHdrRenderBackend = HdrGpuBackend::None;

bool parseEnvGpuMode(GpuMode& outMode) noexcept {
    const char* env = std::getenv("SONY2FUJI_HDR_GPU");
    if (!env || !*env) return false;
    if (std::strcmp(env, "0") == 0 || std::strcmp(env, "off") == 0 || std::strcmp(env, "OFF") == 0 ||
        std::strcmp(env, "cpu") == 0 || std::strcmp(env, "CPU") == 0) {
        outMode = GpuMode::Off;
        return true;
    }
    if (std::strcmp(env, "force") == 0 || std::strcmp(env, "FORCE") == 0) {
        outMode = GpuMode::Force;
        return true;
    }
    if (std::strcmp(env, "1") == 0 || std::strcmp(env, "auto") == 0 || std::strcmp(env, "AUTO") == 0) {
        outMode = GpuMode::Auto;
        return true;
    }
    return false;
}

void setOutcome(HdrGpuOutcome* out, bool executed, bool supported, HdrGpuBackend backend, const std::string& msg) {
    if (!out) return;
    out->executed = executed;
    out->supported = supported;
    out->backend = backend;
    out->message = msg;
}

void packFloatRowsToRgb(
    const float* src, uint32_t width, uint32_t height, size_t rowStrideFloats,
    std::vector<RGB>& packed) {
    packed.resize(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(
            packed.data() + static_cast<size_t>(y) * width,
            src + static_cast<size_t>(y) * rowStrideFloats,
            static_cast<size_t>(width) * 3u * sizeof(float));
    }
}

} // namespace

ScopedHdrGpuMode::ScopedHdrGpuMode(GpuMode mode) noexcept
    : hadPrevious_(gHasThreadGpuMode), previous_(gThreadGpuMode) {
    gHasThreadGpuMode = true;
    gThreadGpuMode = mode;
}

ScopedHdrGpuMode::~ScopedHdrGpuMode() {
    gHasThreadGpuMode = hadPrevious_;
    gThreadGpuMode = previous_;
}

GpuMode currentHdrGpuMode() noexcept {
    if (gHasThreadGpuMode) return gThreadGpuMode;
    GpuMode envMode = GpuMode::Auto;
    if (parseEnvGpuMode(envMode)) return envMode;
    return GpuMode::Auto;
}

bool hasScopedHdrGpuMode() noexcept {
    return gHasThreadGpuMode;
}

size_t hdrGpuAutoMinPixels() noexcept {
    if (const char* env = std::getenv("SONY2FUJI_HDR_GPU_MIN_PIXELS")) {
        char* end = nullptr;
        const unsigned long long val = std::strtoull(env, &end, 10);
        if (end && end != env) {
            return static_cast<size_t>(val);
        }
    }
    return 4096u;
}

HdrGpuBackend activeHdrGpuBackend() noexcept {
    GpuMode envMode = GpuMode::Auto;
    if (parseEnvGpuMode(envMode) && envMode == GpuMode::Off) {
        return HdrGpuBackend::None;
    }
#if defined(SONY2FUJI_ENABLE_METAL)
    if (detail::metalHdrAvailable()) return HdrGpuBackend::Metal;
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (detail::d3d11HdrAvailable()) return HdrGpuBackend::D3D11;
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (detail::glesHdrAvailable()) return HdrGpuBackend::Gles;
#endif
    return HdrGpuBackend::None;
}

bool hdrGpuAvailable() noexcept {
    return activeHdrGpuBackend() != HdrGpuBackend::None;
}

HdrGpuBackend lastHdrRenderBackend() noexcept {
    return gLastHdrRenderBackend;
}

void setLastHdrRenderBackend(HdrGpuBackend backend) noexcept {
    gLastHdrRenderBackend = backend;
}

bool hdrGpuRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource, const HDRRenderOptions& options,
    GpuMode mode, HDRImagePair& outPair, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    const size_t pixelCount = source.hdr.pixels.size();
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    std::string unsupportedReason;
    if (!hdrGpuSupportsRenderOptions(options, &unsupportedReason)) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, unsupportedReason);
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    const bool lazySdr = source.sdr.pixels.empty() && source.derivedSdr;
    if (reusableSource && lazySdr) {
        // Materialize before HDR runs in case the backend reuses reusableSource->hdr in place.
        reusableSource->sdr = materializeCameraSdr(source.hdr);
        reusableSource->derivedSdr = false;
    }
    const int sdrWidth = (lazySdr && !reusableSource) ? source.hdr.width : source.sdr.width;
    const int sdrHeight = (lazySdr && !reusableSource) ? source.hdr.height : source.sdr.height;
    const auto hdrPlan = buildHdrGpuRenderPlan(source.hdr.width, source.hdr.height, options, true);
    const auto sdrPlan = buildHdrGpuRenderPlan(sdrWidth, sdrHeight, options, false);

    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrRenderPair(source, reusableSource, options, hdrPlan, sdrPlan, outPair, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrRenderPair(source, reusableSource, options, hdrPlan, sdrPlan, outPair, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrRenderPair(source, reusableSource, options, hdrPlan, sdrPlan, outPair, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuRenderPlane(
    const HDRImagePair& source, const HDRRenderOptions& options, bool isHdr,
    GpuMode mode, ImageData& outPlane, float* outContentMax, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    const size_t pixelCount = source.hdr.pixels.size();
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    std::string unsupportedReason;
    if (!hdrGpuSupportsRenderOptions(options, &unsupportedReason)) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, unsupportedReason);
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    ImageData derivedSdr;
    const bool deriveSdr = !isHdr && source.sdr.pixels.empty() && source.derivedSdr;
    const ImageData* planeSrc = isHdr ? &source.hdr : &source.sdr;
    ImageData* reusablePlane = nullptr;
    if (deriveSdr) {
        derivedSdr = materializeCameraSdr(source.hdr);
        planeSrc = &derivedSdr;
        reusablePlane = &derivedSdr;
    }
    const auto plan = buildHdrGpuRenderPlan(planeSrc->width, planeSrc->height, options, isHdr);

    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrRenderPlane(*planeSrc, reusablePlane, options, plan, outPlane, outContentMax, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrRenderPlane(*planeSrc, reusablePlane, options, plan, outPlane, outContentMax, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrRenderPlane(*planeSrc, reusablePlane, options, plan, outPlane, outContentMax, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output,
    GpuMode mode, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    if (!input || !output || plan.width <= 0 || plan.height <= 0) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "Invalid detail buffer");
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(plan.width) * plan.height;
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrRenderDetail(plan, input, output, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrRenderDetail(plan, input, output, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrRenderDetail(plan, input, output, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak, const RGB* input, RGB* output,
    GpuMode mode, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    if (!input || !output || width <= 0 || height <= 0) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "Invalid output sharpening buffer");
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(width) * height;
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrRenderOutputSharpening(level, width, height, peak, input, output, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrRenderOutputSharpening(level, width, height, peak, input, output, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrRenderOutputSharpening(level, width, height, peak, input, output, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuAnalyzeLuminance(
    const float* rgb, uint32_t width, uint32_t height, size_t rowStride,
    LuminanceStatistics& out, GpuMode mode, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    if (!rgb || width == 0u || height == 0u || rowStride < static_cast<size_t>(width) * 3u) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "Invalid luminance buffer");
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(width) * height;
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    std::vector<RGB> packed;
    const float* packedPtr = rgb;
    if (rowStride != static_cast<size_t>(width) * 3u) {
        packFloatRowsToRgb(rgb, width, height, rowStride, packed);
        packedPtr = reinterpret_cast<const float*>(packed.data());
    }
    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrAnalyzeLuminance(packedPtr, width, height, out, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrAnalyzeLuminance(packedPtr, width, height, out, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrAnalyzeLuminance(packedPtr, width, height, out, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuMapDisplay(
    const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, GpuMode mode, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    if (!planes.hdr || !planes.dst || planes.width == 0u || planes.height == 0u) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "Invalid display planes");
        return false;
    }
    const size_t pixelCount = static_cast<size_t>(planes.width) * planes.height;
    if (mode == GpuMode::Auto && pixelCount < hdrGpuAutoMinPixels()) {
        setOutcome(outcome, false, true, HdrGpuBackend::None, "Below Auto pixel threshold");
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    std::vector<RGB> packedHdr;
    std::vector<RGB> packedSdr;
    const RGB* hdrPtr = reinterpret_cast<const RGB*>(planes.hdr);
    if (planes.hdrStride != static_cast<size_t>(planes.width) * 3u) {
        packFloatRowsToRgb(planes.hdr, planes.width, planes.height, planes.hdrStride, packedHdr);
        hdrPtr = packedHdr.data();
    }
    const RGB* sdrPtr = nullptr;
    if (planes.sdr) {
        if (planes.sdrStride != static_cast<size_t>(planes.width) * 3u) {
            packFloatRowsToRgb(planes.sdr, planes.width, planes.height, planes.sdrStride, packedSdr);
            sdrPtr = packedSdr.data();
        } else {
            sdrPtr = reinterpret_cast<const RGB*>(planes.sdr);
        }
    } else {
        sdrPtr = hdrPtr;
    }

    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrMapDisplay(
            hdrPtr, sdrPtr, planes.width, planes.height, planes.dst, planes.dstStride,
            displayHeadroom, contentHeadroom, flags, outResult, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrMapDisplay(
            hdrPtr, sdrPtr, planes.width, planes.height, planes.dst, planes.dstStride,
            displayHeadroom, contentHeadroom, flags, outResult, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrMapDisplay(
            hdrPtr, sdrPtr, planes.width, planes.height, planes.dst, planes.dstStride,
            displayHeadroom, contentHeadroom, flags, outResult, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

bool hdrGpuMapDisplaySurface(
    const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult,
    GpuMode mode, HdrGpuOutcome* outcome) {
    if (mode == GpuMode::Off) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "GPU disabled");
        return false;
    }
    if (!planes.hdr || planes.width == 0u || planes.height == 0u ||
        surface.kind == sony2fuji::GpuSurfaceKind::None || !surface.nativeHandle ||
        surface.width != planes.width || surface.height != planes.height) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "Invalid display surface planes");
        return false;
    }
    const auto backend = activeHdrGpuBackend();
    if (backend == HdrGpuBackend::None) {
        setOutcome(outcome, false, false, HdrGpuBackend::None, "No active HDR GPU backend");
        return false;
    }
    std::vector<RGB> packedHdr;
    std::vector<RGB> packedSdr;
    const RGB* hdrPtr = reinterpret_cast<const RGB*>(planes.hdr);
    if (planes.hdrStride != static_cast<size_t>(planes.width) * 3u) {
        packFloatRowsToRgb(planes.hdr, planes.width, planes.height, planes.hdrStride, packedHdr);
        hdrPtr = packedHdr.data();
    }
    const RGB* sdrPtr = nullptr;
    if (planes.sdr) {
        if (planes.sdrStride != static_cast<size_t>(planes.width) * 3u) {
            packFloatRowsToRgb(planes.sdr, planes.width, planes.height, planes.sdrStride, packedSdr);
            sdrPtr = packedSdr.data();
        } else {
            sdrPtr = reinterpret_cast<const RGB*>(planes.sdr);
        }
    } else {
        sdrPtr = hdrPtr;
    }

    HdrGpuOutcome localOutcome;
    bool ok = false;
#if defined(SONY2FUJI_ENABLE_METAL)
    if (backend == HdrGpuBackend::Metal) {
        ok = detail::metalHdrMapDisplaySurface(
            hdrPtr, sdrPtr, planes.width, planes.height,
            displayHeadroom, contentHeadroom, flags, surface, outResult, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (backend == HdrGpuBackend::D3D11) {
        ok = detail::d3d11HdrMapDisplaySurface(
            hdrPtr, sdrPtr, planes.width, planes.height,
            displayHeadroom, contentHeadroom, flags, surface, outResult, localOutcome);
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (backend == HdrGpuBackend::Gles) {
        ok = detail::glesHdrMapDisplaySurface(
            hdrPtr, sdrPtr, planes.width, planes.height,
            displayHeadroom, contentHeadroom, flags, surface, outResult, localOutcome);
    }
#endif
    setOutcome(outcome, localOutcome.executed, localOutcome.supported, localOutcome.backend, localOutcome.message);
    return ok;
}

} // namespace sony2fuji::hdr
