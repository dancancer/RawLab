#pragma once

#include "base/hdr_sdr_bridge.h"
#include "domain/hdr/hdr_detail.h"
#include "domain/hdr/hdr_display.h"
#include "domain/hdr/hdr_rendering_types.h"
#include "domain/recipe/render_params.h"
#include "sony2fuji/common.h"
#include "sony2fuji/gpu/lut_gpu.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace sony2fuji {
struct GpuExecutionPlan;
struct GpuMemoryBudget;
}

namespace sony2fuji::hdr {

enum class HdrGpuBackend {
    None,
    Metal,
    D3D11,
    Gles,
};

struct HdrGpuOutcome {
    bool executed = false;
    bool supported = true;
    HdrGpuBackend backend = HdrGpuBackend::None;
    std::string message;
};

class ScopedHdrGpuMode {
public:
    explicit ScopedHdrGpuMode(GpuMode mode) noexcept;
    ~ScopedHdrGpuMode();
    ScopedHdrGpuMode(const ScopedHdrGpuMode&) = delete;
    ScopedHdrGpuMode& operator=(const ScopedHdrGpuMode&) = delete;

private:
    bool hadPrevious_ = false;
    GpuMode previous_ = GpuMode::Auto;
};

GpuMode currentHdrGpuMode() noexcept;
bool hasScopedHdrGpuMode() noexcept;
bool hdrGpuAvailable() noexcept;
HdrGpuBackend activeHdrGpuBackend() noexcept;
HdrGpuBackend lastHdrRenderBackend() noexcept;
void setLastHdrRenderBackend(HdrGpuBackend backend) noexcept;
size_t hdrGpuAutoMinPixels() noexcept;

struct alignas(16) HdrEditGpuParams {
    uint32_t dims[4]{};
    uint32_t meta[4]{};
    uint32_t geom[4]{};
    uint32_t flags0[4]{};
    uint32_t flags1[4]{};
    uint32_t flags2[4]{};
    float wbExp[4]{};
    float tone0[4]{};
    float tone1[4]{};
    float rendition[4]{};
    float lookScalars[4]{};
    float domainMin[4]{};
    float domainMax[4]{};
    float hslHue[2][4]{};
    float hslSat[2][4]{};
    float hslLight[2][4]{};
    float gradingCoef[4][4]{};
    float gradingMix[4]{};
    float gradingParams[4]{};
};
static_assert(sizeof(HdrEditGpuParams) == 400, "HdrEditGpuParams must be 400 bytes");
static_assert(sizeof(HdrEditGpuParams) % 16 == 0);

struct alignas(16) HdrCurveGpuParams {
    uint32_t counts[4]{};
    uint32_t flags[4]{};
    float parametricAmps[4]{};
    float parametricSplits[4]{};
    float ranges[128][4]{};
    float tangents[128][4]{};
};
static_assert(sizeof(HdrCurveGpuParams) == 4160, "HdrCurveGpuParams must be 4160 bytes");

struct alignas(16) HdrGeomGpuParams {
    uint32_t dims[4]{};
    uint32_t xform[4]{};
    float crop[4]{};
    float coeffs[4]{};
    float canvas[4]{};
};
static_assert(sizeof(HdrGeomGpuParams) == 80, "HdrGeomGpuParams must be 80 bytes");

struct alignas(16) HdrResampleGpuParams {
    uint32_t dims[4]{};
};
static_assert(sizeof(HdrResampleGpuParams) == 16, "HdrResampleGpuParams must be 16 bytes");

struct alignas(16) HdrDetailGpuParams {
    uint32_t dims[4]{};
    float scalars[4]{};
    float extra[4]{};
};
static_assert(sizeof(HdrDetailGpuParams) == 48, "HdrDetailGpuParams must be 48 bytes");

struct alignas(16) HdrEffectsGpuParams {
    uint32_t dims[4]{};
    uint32_t flags[4]{};
    float vignette[4]{};
    float vignetteEx[4]{};
    float grain[4]{};
    float grainEx[4]{};
    float extra[4]{};
};
static_assert(sizeof(HdrEffectsGpuParams) == 112, "HdrEffectsGpuParams must be 112 bytes");

struct alignas(16) HdrDisplayGpuParams {
    uint32_t dims[4]{};
    uint32_t strides[4]{};
    float headroom[4]{};
};
static_assert(sizeof(HdrDisplayGpuParams) == 48, "HdrDisplayGpuParams must be 48 bytes");

struct HdrGpuRenderPlan {
    bool isHdr = true;
    int srcWidth = 0;
    int srcHeight = 0;
    int editWidth = 0;
    int editHeight = 0;
    int geomWidth = 0;
    int geomHeight = 0;
    int outWidth = 0;
    int outHeight = 0;
    bool integerGeometry = false;
    bool hasNonIntegerGeometry = false;
    bool needsResize = false;
    bool hasEdit = false;
    bool hasDetail = false;
    bool hasEffects = false;
    bool hasOutputSharpening = false;
    float peakLimit = 0.0f;
    float outputSharpenStrength = 0.0f;
    float dehazeVeil = 0.0f;
    HdrEditGpuParams editParams{};
    HdrCurveGpuParams curveParams{};
    HdrGeomGpuParams geomParams{};
    HdrResampleGpuParams resampleParams{};
    HdrDetailGpuParams detailParams{};
    HdrEffectsGpuParams effectsParams{};
    HdrDetailGpuParams outputSharpenParams{};
};

HdrGpuRenderPlan buildHdrGpuRenderPlan(
    int srcWidth, int srcHeight, const HDRRenderOptions& options, bool isHdr);
HdrDetailGpuParams buildHdrDetailGpuParams(
    int width, int height, const HDRDetailOptions& detail, float veil, float peakLimit);
HdrDetailGpuParams buildHdrOutputSharpenGpuParams(
    int width, int height, OutputSharpening level, float peakLimit);
HdrDisplayGpuParams buildHdrDisplayGpuParams(
    int width, int height, float displayHeadroom, float contentHeadroom, uint32_t flags, uint32_t strideBytes = 0);
HdrGeomGpuParams buildHdrGeomGpuParams(
    int srcWidth, int srcHeight, const GeometryOptions& geometry, int outWidth, int outHeight);

bool hdrGpuSupportsRenderOptions(const HDRRenderOptions& options, std::string* unsupportedReason = nullptr);
std::vector<RGB> extractHdrLookTable(const HDRLook& look);

bool hdrGpuRenderPair(
    const HDRImagePair& source, HDRImagePair* reusableSource, const HDRRenderOptions& options,
    GpuMode mode, HDRImagePair& outPair, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuRenderPlane(
    const HDRImagePair& source, const HDRRenderOptions& options, bool isHdr,
    GpuMode mode, ImageData& outPlane, float* outContentMax = nullptr, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuRenderDetail(
    const HDRDetailPlan& plan, const RGB* input, RGB* output,
    GpuMode mode, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuRenderOutputSharpening(
    OutputSharpening level, int width, int height, double peak, const RGB* input, RGB* output,
    GpuMode mode, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuAnalyzeLuminance(
    const float* rgb, uint32_t width, uint32_t height, size_t rowStride,
    LuminanceStatistics& out, GpuMode mode, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuMapDisplay(
    const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, GpuMode mode, HdrGpuOutcome* outcome = nullptr);
bool hdrGpuMapDisplaySurface(
    const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult,
    GpuMode mode, HdrGpuOutcome* outcome = nullptr);

namespace detail {

#if defined(SONY2FUJI_ENABLE_METAL)
bool metalHdrAvailable() noexcept;
bool metalHdrRenderPair(const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome);
bool metalHdrRenderPlane(const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome);
bool metalHdrRenderDetail(const HDRDetailPlan& plan, const RGB* input, RGB* output,
    HdrGpuOutcome& outcome);
bool metalHdrRenderOutputSharpening(OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome);
bool metalHdrAnalyzeLuminance(const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome);
bool metalHdrMapDisplay(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome);
bool metalHdrMapDisplaySurface(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome);
uint64_t metalHdrBandedDispatchCount() noexcept;
#endif

#if defined(SONY2FUJI_ENABLE_D3D11)
bool d3d11HdrAvailable() noexcept;
bool d3d11HdrRenderPair(const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome);
bool d3d11HdrRenderPlane(const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome);
bool d3d11HdrRenderDetail(const HDRDetailPlan& plan, const RGB* input, RGB* output,
    HdrGpuOutcome& outcome);
bool d3d11HdrRenderOutputSharpening(OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome);
bool d3d11HdrAnalyzeLuminance(const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome);
bool d3d11HdrMapDisplay(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome);
bool d3d11HdrMapDisplaySurface(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome);
void d3d11HdrTrimMemory() noexcept;
uint64_t d3d11HdrBandedDispatchCount() noexcept;
size_t d3d11HdrResidentBudget() noexcept;
GpuExecutionPlan d3d11HdrLastExecutionPlan() noexcept;
GpuMemoryBudget d3d11HdrLastMemoryBudget() noexcept;
uint64_t d3d11HdrDeviceMemoryPeakBytes(bool reset = false) noexcept;
#endif

#if defined(SONY2FUJI_ENABLE_GLES)
bool glesHdrAvailable() noexcept;
bool glesHdrRenderPair(const HDRImagePair& source, HDRImagePair* reusableSource,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& hdrPlan, const HdrGpuRenderPlan& sdrPlan,
    HDRImagePair& outPair, HdrGpuOutcome& outcome);
bool glesHdrRenderPlane(const ImageData& sourcePlane, ImageData* reusablePlane,
    const HDRRenderOptions& options, const HdrGpuRenderPlan& plan,
    ImageData& outPlane, float* outContentMax, HdrGpuOutcome& outcome);
bool glesHdrRenderDetail(const HDRDetailPlan& plan, const RGB* input, RGB* output,
    HdrGpuOutcome& outcome);
bool glesHdrRenderOutputSharpening(OutputSharpening level, int width, int height, double peak,
    const RGB* input, RGB* output, HdrGpuOutcome& outcome);
bool glesHdrAnalyzeLuminance(const float* packedRgb, uint32_t width, uint32_t height,
    LuminanceStatistics& outStats, HdrGpuOutcome& outcome);
bool glesHdrMapDisplay(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    uint8_t* dst, size_t dstStride, float displayHeadroom, float contentHeadroom, uint32_t flags,
    DisplayResult& outResult, HdrGpuOutcome& outcome);
bool glesHdrMapDisplaySurface(const RGB* packedHdr, const RGB* packedSdr, uint32_t width, uint32_t height,
    float displayHeadroom, float contentHeadroom, uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface, DisplayResult& outResult, HdrGpuOutcome& outcome);
uint64_t glesHdrBandedDispatchCount() noexcept;
#endif

}
}
