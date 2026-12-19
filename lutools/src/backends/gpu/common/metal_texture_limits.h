#pragma once

// 只能被 Objective-C++ 源文件包含。

#import <Metal/Metal.h>
#include <TargetConditionals.h>

#include <cstdint>

namespace sony2fuji::gpu {

// Metal 2D 纹理宽、高各自的上限。描述符超过上限时 Metal 不返回 nil，而是在框架内部断言并直接终止进程，
// 所以按图像尺寸建纹理的地方都要先检查，超限时走各自的"不支持"分支。
// macOS 上所有受支持的 GPU 都是 16384；iOS 上不属于 Apple3 家族的旧 GPU 只有 8192。
// Shared/RawLabKit/MetalTextureLimits.swift 镜像同一规则，两边需要同步修改。
static inline int maxMetalTex2DDim(id<MTLDevice> dev) noexcept {
#if TARGET_OS_OSX
    (void)dev;
    return 16384;
#else
    if (!dev) return 16384;
    if (@available(iOS 13.0, *)) {
        return [dev supportsFamily:MTLGPUFamilyApple3] ? 16384 : 8192;
    }
    return 16384;
#endif
}

static inline bool metalTex2DFits(id<MTLDevice> dev, uint64_t width, uint64_t height) noexcept {
    const auto limit = static_cast<uint64_t>(maxMetalTex2DDim(dev));
    return width > 0 && height > 0 && width <= limit && height <= limit;
}

} // namespace sony2fuji::gpu
