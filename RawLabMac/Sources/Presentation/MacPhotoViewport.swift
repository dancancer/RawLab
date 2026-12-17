import Foundation
import AppKit
import RawLabKit

struct PhotoViewport: Equatable {
    private(set) var magnification: CGFloat = 1
    private(set) var pixelMode = false
    var focus = CGPoint(x: 0.5, y: 0.5)
    mutating func fit() { self = PhotoViewport() }
    mutating func actualPixels(anchor: CGPoint? = nil) {
        magnification = 1
        pixelMode = true
        if let anchor, anchor.x.isFinite, anchor.y.isFinite {
            focus = CGPoint(x: min(1, max(0, anchor.x)), y: min(1, max(0, anchor.y)))
        }
    }
    mutating func toggleActualPixels(anchor: CGPoint? = nil) {
        if pixelMode || magnification != 1 { fit() }
        else {
            actualPixels(anchor: anchor)
        }
    }
    func effectiveZoom(fitRatio: CGFloat = 1) -> CGFloat {
        let scale = pixelMode && fitRatio.isFinite && fitRatio > 0 ? fitRatio : 1
        return magnification * scale
    }
    func isZoomed(fitRatio: CGFloat = 1) -> Bool {
        if fitRatio.isFinite && fitRatio > 0 {
            return effectiveZoom(fitRatio: fitRatio) > 1.005
        }
        return pixelMode || magnification > 1.005
    }
    mutating func zoomClampedToFit(by multiplier: CGFloat, anchor: CGPoint? = nil, fitRatio: CGFloat = 1) {
        guard multiplier.isFinite, multiplier > 0 else { return }
        let scale = pixelMode && fitRatio.isFinite && fitRatio > 0 ? fitRatio : 1
        let oldEffective = magnification * scale
        let maxEffective = max(16, scale * 16)
        let rawEffective = oldEffective * multiplier
        if multiplier < 1 {
            if pixelMode && scale < 1 {
                if rawEffective <= scale * 1.005 {
                    magnification = 1
                    focus = CGPoint(x: 0.5, y: 0.5)
                    return
                }
                let nextEffective = min(maxEffective, rawEffective)
                focus = Self.zoomOutFocus(from: focus, oldEffectiveZoom: oldEffective, newEffectiveZoom: nextEffective)
                magnification = nextEffective / scale
                return
            }
            if rawEffective <= 1.005 {
                fit()
                return
            }
            let nextEffective = min(maxEffective, rawEffective)
            focus = Self.zoomOutFocus(from: focus, oldEffectiveZoom: oldEffective, newEffectiveZoom: nextEffective)
            if pixelMode && scale > 1 && nextEffective < scale * 0.999 {
                pixelMode = false
                magnification = nextEffective
            } else if pixelMode {
                magnification = nextEffective / scale
            } else {
                magnification = nextEffective
            }
        } else if multiplier > 1 {
            let floorEffective: CGFloat = pixelMode && scale < 1 ? scale : 1
            let nextEffective = min(maxEffective, max(floorEffective, rawEffective))
            if nextEffective > oldEffective, let anchor, anchor.x.isFinite, anchor.y.isFinite {
                let clamped = CGPoint(x: min(1, max(0, anchor.x)), y: min(1, max(0, anchor.y)))
                let ratio = oldEffective / nextEffective
                focus = CGPoint(
                    x: min(1, max(0, clamped.x - (clamped.x - focus.x) * ratio)),
                    y: min(1, max(0, clamped.y - (clamped.y - focus.y) * ratio))
                )
            }
            if pixelMode {
                magnification = nextEffective / scale
            } else {
                magnification = nextEffective
            }
        }
    }
    mutating func zoom(by multiplier: CGFloat, fitRatio: CGFloat = 1) {
        guard multiplier.isFinite, multiplier > 0 else { return }
        let old = magnification
        let next = min(16, max(0.1, old * multiplier))
        if next < old {
            let scale = pixelMode && fitRatio.isFinite && fitRatio > 0 ? fitRatio : 1
            focus = Self.zoomOutFocus(from: focus, oldEffectiveZoom: old * scale, newEffectiveZoom: next * scale)
        }
        magnification = next
    }
    mutating func zoom(by multiplier: CGFloat, anchor: CGPoint, fitRatio: CGFloat = 1) {
        guard multiplier.isFinite, multiplier > 0 else { return }
        let old = magnification
        let next = min(16, max(0.1, old * multiplier))
        if next > old, anchor.x.isFinite, anchor.y.isFinite {
            let clamped = CGPoint(x: min(1, max(0, anchor.x)), y: min(1, max(0, anchor.y)))
            let ratio = old / next
            focus = CGPoint(
                x: min(1, max(0, clamped.x - (clamped.x - focus.x) * ratio)),
                y: min(1, max(0, clamped.y - (clamped.y - focus.y) * ratio))
            )
        } else if next < old {
            let scale = pixelMode && fitRatio.isFinite && fitRatio > 0 ? fitRatio : 1
            focus = Self.zoomOutFocus(from: focus, oldEffectiveZoom: old * scale, newEffectiveZoom: next * scale)
        }
        magnification = next
    }
    private static func zoomOutFocus(from focus: CGPoint, oldEffectiveZoom: CGFloat, newEffectiveZoom: CGFloat) -> CGPoint {
        guard focus.x.isFinite, focus.y.isFinite, oldEffectiveZoom.isFinite, newEffectiveZoom.isFinite,
              oldEffectiveZoom > 0, newEffectiveZoom > 0, newEffectiveZoom < oldEffectiveZoom else { return focus }
        if newEffectiveZoom <= 1 { return CGPoint(x: 0.5, y: 0.5) }
        let keep = (1 - 1 / newEffectiveZoom) / (1 - 1 / oldEffectiveZoom)
        return CGPoint(
            x: 0.5 + (focus.x - 0.5) * keep,
            y: 0.5 + (focus.y - 0.5) * keep
        )
    }
    func factor(fit: CGFloat, displayScale: CGFloat, sourceWidth: CGFloat = 1, renderedWidth: CGFloat = 1) -> CGFloat {
        let pixelFactor = sourceWidth / max(1, renderedWidth) / max(1, displayScale)
        return (pixelMode ? pixelFactor : fit) * magnification
    }
    static func clampedFocus(_ focus: CGPoint, displayed: CGSize, canvas: CGSize) -> CGPoint {
        let clampAxis = { (value: CGFloat, disp: CGFloat, canv: CGFloat) -> CGFloat in
            guard value.isFinite else { return 0.5 }
            guard disp.isFinite, canv.isFinite, disp > 0, canv > 0 else {
                return min(1, max(0, value))
            }
            guard disp > canv else { return 0.5 }
            let minFocus = canv / (2 * disp)
            return min(1 - minFocus, max(minFocus, value))
        }
        return CGPoint(
            x: clampAxis(focus.x, displayed.width, canvas.width),
            y: clampAxis(focus.y, displayed.height, canvas.height)
        )
    }
    func clampedFocus(displayed: CGSize, canvas: CGSize) -> CGPoint {
        Self.clampedFocus(focus, displayed: displayed, canvas: canvas)
    }
    func pan(displayed: CGSize) -> CGSize {
        CGSize(width: (0.5 - focus.x) * displayed.width, height: (0.5 - focus.y) * displayed.height)
    }
    func clampedPan(displayed: CGSize, visibleDisplayed: CGSize? = nil, canvas: CGSize) -> CGSize {
        let raw = pan(displayed: displayed)
        guard canvas.width.isFinite, canvas.height.isFinite, canvas.width > 0, canvas.height > 0 else {
            return raw
        }
        let visible = visibleDisplayed ?? displayed
        let maxX = max(0, (visible.width - canvas.width) / 2)
        let maxY = max(0, (visible.height - canvas.height) / 2)
        return CGSize(
            width: min(maxX, max(-maxX, raw.width)),
            height: min(maxY, max(-maxY, raw.height))
        )
    }
    mutating func moveFocus(from origin: CGPoint, translation: CGSize, displayed: CGSize, canvas: CGSize? = nil) {
        let raw = CGPoint(
            x: min(1, max(0, origin.x - translation.width / max(1, displayed.width))),
            y: min(1, max(0, origin.y - translation.height / max(1, displayed.height)))
        )
        if let canvas, canvas.width > 0, canvas.height > 0 {
            focus = Self.clampedFocus(raw, displayed: displayed, canvas: canvas)
        } else {
            focus = raw
        }
    }
    mutating func panBy(delta: CGSize, displayed: CGSize, canvas: CGSize? = nil) {
        let start = if let canvas, canvas.width > 0, canvas.height > 0 {
            clampedFocus(displayed: displayed, canvas: canvas)
        } else {
            focus
        }
        moveFocus(from: start, translation: delta, displayed: displayed, canvas: canvas)
    }
    func previewLongEdge(canvas: CGSize, displayScale: CGFloat, source: CGSize, margin: CGFloat = 12) -> Int {
        let width = max(1, canvas.width - 2 * margin), height = max(1, canvas.height - 2 * margin)
        let sourceEdge = max(source.width, source.height)
        guard source.width > 0, source.height > 0, sourceEdge.isFinite else { return 2000 }
        let fit = min(width / source.width, height / source.height)
        let pixels = (pixelMode ? max(width, height) : fit * sourceEdge * magnification) * max(1, displayScale)
        guard pixels.isFinite else { return 2000 }
        // 按小档位取整，窗口微调不会不断产生新的渲染尺寸。整幅预览要整张放进一个 GPU 纹理，
        // 长边不超过纹理上限：超大照片继续放大时显示放大后的预览（略软），细节交给瓦片。
        let demand = Int(min(sourceEdge, max(1, ceil(pixels / 64) * 64)))
        return MetalTextureLimits.displayPreviewLongEdge(demand)
    }
    /// 整张图此刻在屏幕上的显示长边（设备像素），不超过原图。白平衡吸管按它换算取样范围：
    /// 实际像素模式下预览只渲染画布大小，细节靠瓦片显示，屏幕上一个像素仍对应一个源像素乘放大倍数。
    func displayedLongEdge(canvas: CGSize, displayScale: CGFloat, source: CGSize, margin: CGFloat = 12) -> Int {
        let width = max(1, canvas.width - 2 * margin), height = max(1, canvas.height - 2 * margin)
        let sourceEdge = max(source.width, source.height)
        guard source.width > 0, source.height > 0, sourceEdge.isFinite else { return 2000 }
        let fit = min(width / source.width, height / source.height)
        let pixels = pixelMode ? sourceEdge * magnification : fit * sourceEdge * magnification * max(1, displayScale)
        guard pixels.isFinite else { return 2000 }
        return Int(min(65535, sourceEdge, max(1, pixels.rounded())))
    }
}
