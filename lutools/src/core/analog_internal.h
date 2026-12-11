#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/ffi/analog_extension.h"
#include "core/photo_geometry.h"
#include "core/pixel_buffer.h"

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

// 渲染用的 Analog 选项。完全没有注册引擎（开源构建）时，两个挂点按“未启用”渲染，
// 输出与关闭时逐像素一致，GPU 准入也不受影响；present/json 保留，会话状态和回显不变。
// 已注册引擎时原样返回：缺入口或需要授权仍由 runAnalog* 报错。
AnalogOptions analogOptionsForRender(const AnalogOptions& options);

// 测试钩子：设了就只尝试这一个引擎库路径，传 nullptr 清除。注册表只解析一次引擎，
// 所以必须在第一次调用任何 sony2fuji_analog_* 之前设置。
void setAnalogLibraryPathForTesting(const char* path);

uint32_t analogProviderCapabilities() noexcept;
bool analogSupportsMetalGpu() noexcept;
bool analogSupportsGlesGpu() noexcept;
bool analogSupportsD3d11Gpu() noexcept;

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
    const AnalogOptions& options,
    bool displayInput,
    uint32_t purpose,
    uint32_t seed
);

} // namespace sony2fuji
