#include "pipeline/hdr/hdr_gpu_facade.h"

#include "backends/gpu/common/hdr_gpu.h"

#include <new>
#include <type_traits>

namespace sony2fuji::hdr {
namespace {

HdrFacadeBackend toFacadeBackend(HdrGpuBackend backend) noexcept {
    switch (backend) {
        case HdrGpuBackend::Metal: return HdrFacadeBackend::Metal;
        case HdrGpuBackend::D3D11: return HdrFacadeBackend::D3D11;
        case HdrGpuBackend::Gles: return HdrFacadeBackend::Gles;
        case HdrGpuBackend::None: return HdrFacadeBackend::None;
    }
    return HdrFacadeBackend::None;
}

} // namespace

ScopedHdrGpuModeFacade::ScopedHdrGpuModeFacade(GpuMode mode) noexcept {
    static_assert(sizeof(ScopedHdrGpuMode) <= sizeof(storage_));
    static_assert(alignof(ScopedHdrGpuMode) <= 8);
    ::new (static_cast<void*>(storage_)) ScopedHdrGpuMode(mode);
}

ScopedHdrGpuModeFacade::~ScopedHdrGpuModeFacade() {
    reinterpret_cast<ScopedHdrGpuMode*>(storage_)->~ScopedHdrGpuMode();
}

GpuMode currentHdrGpuFacadeMode() noexcept {
    return currentHdrGpuMode();
}

HdrFacadeBackend lastHdrFacadeRenderBackend() noexcept {
    return toFacadeBackend(lastHdrRenderBackend());
}

bool mapHdrDisplaySurfaceFacade(
    const DisplayPlanes& planes,
    float displayHeadroom,
    float contentHeadroom,
    uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface,
    DisplayResult& outResult,
    GpuMode mode,
    HdrFacadeOutcome* outcome) {
    HdrGpuOutcome gpuOutcome;
    const bool ok = hdrGpuMapDisplaySurface(
        planes, displayHeadroom, contentHeadroom, flags,
        surface, outResult, mode, outcome ? &gpuOutcome : nullptr);
    if (outcome) {
        outcome->executed = gpuOutcome.executed;
        outcome->supported = gpuOutcome.supported;
        outcome->backend = toFacadeBackend(gpuOutcome.backend);
        outcome->message = std::move(gpuOutcome.message);
    }
    return ok;
}

} // namespace sony2fuji::hdr
