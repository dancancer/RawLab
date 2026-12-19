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

    // Runtime-only read-only RAW shooting WB passed to the analog engine (not serialized into edits).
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

// 渲染用的 Analog 选项。没有注册引擎或提供者未就绪（query_ready() != 1）时，两个挂点按“未启用”渲染，
// 输出与关闭时逐像素一致，GPU 准入也不受影响；present/json 保留，会话状态和回显不变。
// 提供者就绪时原样返回：缺入口或导出门槛限制仍由 runAnalog* 报错。
AnalogOptions analogOptionsForRender(const AnalogOptions& options);

uint32_t analogProviderCapabilities() noexcept;
bool analogSupportsMetalGpu() noexcept;
bool analogSupportsGlesGpu() noexcept;
bool analogSupportsD3d11Gpu() noexcept;

// 视口渲染需要在视口四周多留的像素数：引擎报告的已启用阶段最大空间支撑半径（全画幅像素，
// fullWidth/fullHeight 是 ROI 渲染尺度下的全画幅尺寸）。没有引擎、两个阶段都未启用或回调出错时返回 0；
// 结果不超过全画幅长边，防止异常值让裁剪坐标溢出。
int analogRoiHaloPx(const AnalogOptions& options, int fullWidth, int fullHeight, float exifFocal35mm, uint32_t purpose);

// GPU 会话销毁设备前调用：只让引擎释放绑在 device 上的缓存（Metal 传 id<MTLDevice>，GLES 传 EGLContext
// 且须是当前上下文，D3D11 传 ID3D11Device*）。没有引擎、引擎尚未解析或没有该回调时什么也不做，
// 不会为此去加载引擎；也不调用进程级 trim_memory。
void analogReleaseGpuDevice(uint32_t backend, void* device);

// CPU 视图和三个 GPU 视图共用这一个函数填 ROI 字段：与 SubRectMap 同义（全画幅像素坐标下的源矩形），
// roi_active = 0 表示整幅。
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

} // namespace sony2fuji
