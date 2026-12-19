#pragma once

#include "domain/hdr/hdr_display.h"
#include "domain/recipe/render_params.h"
#include "sony2fuji/gpu/lut_gpu.h"

#include <cstddef>
#include <string>

namespace sony2fuji::hdr {

enum class HdrFacadeBackend {
    None,
    Metal,
    D3D11,
    Gles,
};

struct HdrFacadeOutcome {
    bool executed = false;
    bool supported = true;
    HdrFacadeBackend backend = HdrFacadeBackend::None;
    std::string message;
};

class ScopedHdrGpuModeFacade {
public:
    explicit ScopedHdrGpuModeFacade(GpuMode mode) noexcept;
    ~ScopedHdrGpuModeFacade();
    ScopedHdrGpuModeFacade(const ScopedHdrGpuModeFacade&) = delete;
    ScopedHdrGpuModeFacade& operator=(const ScopedHdrGpuModeFacade&) = delete;

private:
    alignas(8) unsigned char storage_[16]{};
};

GpuMode currentHdrGpuFacadeMode() noexcept;
HdrFacadeBackend lastHdrFacadeRenderBackend() noexcept;
bool mapHdrDisplaySurfaceFacade(
    const DisplayPlanes& planes,
    float displayHeadroom,
    float contentHeadroom,
    uint32_t flags,
    const sony2fuji::GpuSurfaceDesc& surface,
    DisplayResult& outResult,
    GpuMode mode,
    HdrFacadeOutcome* outcome = nullptr);

} // namespace sony2fuji::hdr
