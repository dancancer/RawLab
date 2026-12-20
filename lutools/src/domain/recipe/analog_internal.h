#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "domain/geometry/photo_geometry.h"
#include "base/pixel_buffer.h"

#include <cstdint>
#include <string>

namespace sony2fuji {

struct AnalogOptions {
    bool diffusionPresent = false;
    bool diffusionEnabled = false;
    std::string diffusionJson;

    bool filmPresent = false;
    bool filmEnabled = false;
    std::string filmJson;

    bool hasRawShootingWb = false;
    float rawShootingTemp = 5500.0f;
    float rawShootingTint = 0.0f;

    bool active() const noexcept { return diffusionEnabled || filmEnabled; }
    bool isDefault() const noexcept { return !diffusionPresent && !filmPresent; }
    bool valid() const noexcept {
        if (diffusionEnabled && !diffusionPresent) return false;
        if (filmEnabled && !filmPresent) return false;
        if (diffusionPresent && diffusionJson.empty()) return false;
        if (filmPresent && filmJson.empty()) return false;
        return true;
    }
};

AnalogOptions analogOptionsForRender(const AnalogOptions& options);

uint32_t analogProviderCapabilities() noexcept;
bool analogSupportsMetalGpu() noexcept;
bool analogSupportsGlesGpu() noexcept;
bool analogSupportsD3d11Gpu() noexcept;

int analogRoiHaloPx(const AnalogOptions& options, int fullWidth, int fullHeight, float exifFocal35mm, uint32_t purpose);

void analogReleaseGpuDevice(uint32_t backend, void* device);

template <class View>
void fillAnalogRoi(View& view, const SubRectMap& roi) {
    view.roi_x0 = roi.sourceX0;
    view.roi_y0 = roi.sourceY0;
    view.roi_span_x = roi.sourceSpanX;
    view.roi_span_y = roi.sourceSpanY;
    view.roi_active = roi.active() ? 1 : 0;
}

RenderStatus runAnalogDiffusionCpu(
    ImageData& image,
    const AnalogOptions& options,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
);

RenderStatus runAnalogFilmCpu(
    ImageData& image,
    const AnalogOptions& options,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
);

RenderStatus runAnalogDiffusionMetal(
    void* mtlDevice,
    void* mtlCommandQueue,
    void* linearBuffer,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
);

RenderStatus runAnalogFilmMetal(
    void* mtlDevice,
    void* mtlCommandQueue,
    void* linearInBuffer,
    void* displayOutBuffer,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
);

RenderStatus runAnalogDiffusionGles(
    uint32_t linearTex,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
);

RenderStatus runAnalogFilmGles(
    uint32_t linearInTex,
    uint32_t displayOutTex,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
);

RenderStatus runAnalogDiffusionD3d11(
    void* d3dDevice,
    void* d3dContext,
    void* linearInSrv,
    void* linearInUav,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    float exifFocal35mm,
    bool displayInput,
    uint32_t purpose
);

RenderStatus runAnalogFilmD3d11(
    void* d3dDevice,
    void* d3dContext,
    void* linearInSrv,
    void* displayOutUav,
    int width,
    int height,
    int fullWidth,
    int fullHeight,
    const SubRectMap& roiMap,
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
);

}
