import Foundation
import AppKit

struct PhotoViewport: Equatable {
    private(set) var magnification: CGFloat = 1
    private(set) var pixelMode = false
    var focus = CGPoint(x: 0.5, y: 0.5)
    mutating func fit() { self = PhotoViewport() }
    mutating func actualPixels() { magnification = 1; pixelMode = true }
    mutating func toggleActualPixels(anchor: CGPoint? = nil) {
        if pixelMode || magnification != 1 { fit() }
        else {
            actualPixels()
            if let anchor, anchor.x.isFinite, anchor.y.isFinite {
                focus = CGPoint(x: min(1, max(0, anchor.x)), y: min(1, max(0, anchor.y)))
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
    func pan(displayed: CGSize) -> CGSize {
        CGSize(width: (0.5 - focus.x) * displayed.width, height: (0.5 - focus.y) * displayed.height)
    }
    mutating func moveFocus(from origin: CGPoint, translation: CGSize, displayed: CGSize) {
        focus = CGPoint(x: min(1, max(0, origin.x - translation.width / max(1, displayed.width))),
                        y: min(1, max(0, origin.y - translation.height / max(1, displayed.height))))
    }
    mutating func panBy(delta: CGSize, displayed: CGSize) {
        moveFocus(from: focus, translation: delta, displayed: displayed)
    }
    func previewLongEdge(canvas: CGSize, displayScale: CGFloat, source: CGSize, margin: CGFloat = 12) -> Int {
        let width = max(1, canvas.width - 2 * margin), height = max(1, canvas.height - 2 * margin)
        let sourceEdge = max(source.width, source.height)
        guard source.width > 0, source.height > 0, sourceEdge.isFinite else { return 2000 }
        let fit = min(width / source.width, height / source.height)
        let pixels = (pixelMode ? max(width, height) : fit * sourceEdge * magnification) * max(1, displayScale)
        guard pixels.isFinite else { return 2000 }
        // 按小档位取整，窗口微调不会不断产生新的渲染尺寸。
        return Int(min(65535, sourceEdge, max(1, ceil(pixels / 64) * 64)))
    }
}
