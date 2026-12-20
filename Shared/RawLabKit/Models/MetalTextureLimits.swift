import Foundation
#if canImport(Metal)
import Metal
#endif

/// Metal 2D 纹理宽、高各自的上限，以及整幅显示预览长边的收紧规则。
///
/// 超过上限的纹理描述符不会让 Metal 返回 nil，而是在框架内部断言并直接终止进程。
/// 规则镜像 `lutools/src/gpu/metal_texture_limits.h` 的 `maxMetalTex2DDim`：lutools 在建纹理前用它兜底，
/// Swift 侧决定预览尺寸和在 HDRCanvas 建纹理时也需要同一个数。lutools 没有导出它的 C ABI，
/// 为一个设备常量新增 C ABI 需要改导出清单和 ABI 布局基线，所以在这里镜像，两边需要同步修改。
public enum MetalTextureLimits {
    /// macOS 上所有受支持的 GPU 都是这个值。
    public static let desktopMaxSide = 16384

    #if canImport(Metal)
    public static func maxTexture2DSide(device: MTLDevice?) -> Int {
        #if os(macOS)
        return desktopMaxSide
        #else
        guard let device else { return desktopMaxSide }
        return device.supportsFamily(.apple3) ? desktopMaxSide : 8192
        #endif
    }
    #endif

    /// 系统默认 GPU 的上限，进程内只查询一次。
    public static let systemMaxTexture2DSide: Int = {
        #if os(macOS) || !canImport(Metal)
        return desktopMaxSide
        #else
        return maxTexture2DSide(device: MTLCreateSystemDefaultDevice())
        #endif
    }()

    public static func fits(width: Int, height: Int, maxSide: Int) -> Bool {
        width > 0 && height > 0 && width <= maxSide && height <= maxSide
    }

    /// 整幅显示预览的长边。超过纹理上限时按上限渲染，继续放大显示的是放大后的预览（略软），
    /// 不会建出超限纹理；局部细节交给按区域渲染的瓦片。
    public static func displayPreviewLongEdge(_ requested: Int, maxSide: Int = systemMaxTexture2DSide) -> Int {
        min(requested, maxSide)
    }
}
