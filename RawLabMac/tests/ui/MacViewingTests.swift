import RawLabKit
import Foundation

@main struct MacViewingTests {
    static var count = 0
    static func check(_ condition: @autoclosure () -> Bool, _ text: String) {
        guard condition() else { print("FAIL: \(text)"); exit(1) }
        count += 1; print("PASS: \(text)")
    }
    static func main() throws {
        var view = MacViewingState()
        check(!view.enabled && view.preferredMode == .sideBySide && view.split == 0.5 && !view.margins, "comparison starts disabled with side-by-side, midpoint and no margins by default")
        view.select(.wipe); view.close(); view.toggle()
        check(view.enabled && view.preferredMode == .wipe, "closing and reopening restores the preferred comparison mode")
        view.hold(true, allowed: true)
        check(!view.holdingBefore, "persistent comparison excludes temporary before")
        view.close(); view.hold(true, allowed: true)
        check(view.holdingBefore, "hold is a temporary override without changing preferred wipe")
        view.hold(true, allowed: false)
        check(!view.holdingBefore && view.preferredMode == .wipe, "draft or missing reference clears temporary before")
        view.setSplit(-4); check(view.split == 0, "split clamps to photo left edge")
        view.setSplit(3); check(view.split == 1, "split clamps to photo right edge")
        view.setSplit(.nan); check(view.split == 1, "nonfinite split is ignored")
        view.moveSplit(-0.01); check(view.split == 0.99, "split keyboard or accessibility step is normalized")
        view.hold(true, allowed: true); view.sourceChanged()
        check(!view.holdingBefore && !view.enabled && view.preferredMode == .wipe && view.split == 0.5, "source change clears temporary state and old split but retains mode preference")
        check(MacViewingState.horizontalPanes(in: CGSize(width: 800, height: 400)), "wide photo area selects left and right panes")
        check(!MacViewingState.horizontalPanes(in: CGSize(width: 400, height: 800)), "tall photo area selects upper and lower panes")

        var viewport = PhotoViewport()
        viewport.moveFocus(from: CGPoint(x: 0.5, y: 0.5), translation: CGSize(width: -120, height: 80), displayed: CGSize(width: 800, height: 600))
        let large = viewport.pan(displayed: CGSize(width: 800, height: 600))
        let small = viewport.pan(displayed: CGSize(width: 400, height: 300))
        check(abs(large.width + 120) < 0.001 && abs(large.height - 80) < 0.001, "drag updates one photo-coordinate focal point")
        check(abs(small.width / large.width - 0.5) < 0.001 && abs(small.height / large.height - 0.5) < 0.001, "pane resize reprojects pan instead of sharing screen offset")
        let focused = viewport.focus
        viewport.zoom(by: 2)
        check(viewport.focus == focused, "zoom preserves the common photo focal point")
        var anchored = PhotoViewport()
        let cursorAnchor = CGPoint(x: 0.8, y: 0.25)
        let panBefore = (cursorAnchor.x - anchored.focus.x) * anchored.magnification
        anchored.zoom(by: 2, anchor: cursorAnchor)
        let panAfterIn = (cursorAnchor.x - anchored.focus.x) * anchored.magnification
        check(abs(panBefore - panAfterIn) < 1e-6 && anchored.focus.x > 0.5 && anchored.focus.y < 0.5,
              "cursor-anchored zoom keeps the hovered pixel steady while shifting focus toward the cursor")
        anchored.zoom(by: 0.5, anchor: CGPoint(x: 0.1, y: 0.9))
        check(abs(anchored.focus.x - 0.5) < 1e-6 && abs(anchored.focus.y - 0.5) < 1e-6,
              "zoom out aligns image center with viewport center regardless of cursor position")
        var centering = PhotoViewport()
        centering.zoom(by: 4, anchor: cursorAnchor)
        let panAtFour = centering.pan(displayed: CGSize(width: 400 * 4, height: 300 * 4))
        centering.zoom(by: 0.625, anchor: CGPoint(x: 0.05, y: 0.95))
        let panAtTwoPointFive = centering.pan(displayed: CGSize(width: 400 * 2.5, height: 300 * 2.5))
        check(abs(panAtTwoPointFive.width / panAtFour.width - (2.5 - 1) / (4 - 1)) < 1e-6 &&
              abs(panAtTwoPointFive.height / panAtFour.height - (2.5 - 1) / (4 - 1)) < 1e-6,
              "zoom out shrinks center offset linearly toward viewport center")
        centering.toggleActualPixels(anchor: cursorAnchor)
        centering.toggleActualPixels(anchor: cursorAnchor)
        check(centering.pixelMode && centering.focus == cursorAnchor,
              "double-click zoom to 100% centers on the clicked photo point")
        centering.zoom(by: 0.5, anchor: CGPoint(x: 0.1, y: 0.9), fitRatio: 4)
        check(centering.focus.x > 0.5 && centering.focus.x < cursorAnchor.x &&
              centering.focus.y < 0.5 && centering.focus.y > cursorAnchor.y,
              "zooming out from 1:1 pulls focus gradually toward center while still larger than fit")
        anchored.toggleActualPixels(anchor: cursorAnchor)
        check(anchored.pixelMode && anchored.focus == cursorAnchor,
              "double-click zoom to 100% centers on the clicked photo point")
        anchored.toggleActualPixels(anchor: cursorAnchor)
        check(!anchored.pixelMode && anchored.focus == CGPoint(x: 0.5, y: 0.5),
              "double-click return to fit restores center focus")
        let source = CGSize(width: 6000, height: 4000), canvas = CGSize(width: 424, height: 624)
        check(viewport.previewLongEdge(canvas: canvas, displayScale: 2, source: source, margin: 0) >= viewport.previewLongEdge(canvas: canvas, displayScale: 2, source: source), "removing margin changes only viewport demand and keeps a complete fit")
        viewport.fit(); check(viewport.focus == CGPoint(x: 0.5, y: 0.5), "fit resets photo focus")

        // Lightroom zoom floor & Space/Tab helpers
        var lr = PhotoViewport()
        check(!lr.isZoomed(fitRatio: 2.5), "Fit viewport reports isZoomed == false")
        lr.zoomClampedToFit(by: 0.5, fitRatio: 2.5)
        check(!lr.pixelMode && lr.magnification == 1 && lr.focus == CGPoint(x: 0.5, y: 0.5) && !lr.isZoomed(fitRatio: 2.5),
              "zoomClampedToFit never shrinks below Fit")
        lr.actualPixels(anchor: CGPoint(x: 0.8, y: 0.2))
        check(lr.pixelMode && lr.focus == CGPoint(x: 0.8, y: 0.2) && lr.isZoomed(fitRatio: 2.5),
              "actualPixels(anchor:) zooms to 100% centered on anchor")
        lr.zoomClampedToFit(by: 0.8, fitRatio: 2.5)
        check(!lr.pixelMode && abs(lr.magnification - 2.0) < 1e-6 && lr.isZoomed(fitRatio: 2.5),
              "zooming out below 1:1 transitions smoothly to interpolated magnification above Fit")
        lr.zoomClampedToFit(by: 0.4, fitRatio: 2.5)
        check(!lr.pixelMode && lr.magnification == 1 && lr.focus == CGPoint(x: 0.5, y: 0.5) && !lr.isZoomed(fitRatio: 2.5),
              "zooming out past Fit snaps cleanly to Fit and recenters focus")

        // Small image (actualToFitRatio < 1) in 100% pixelMode: not panned/zoomed past canvas, and Zoom Out never enlarges to Fit
        var smallImg = PhotoViewport()
        smallImg.actualPixels(anchor: CGPoint(x: 0.8, y: 0.2))
        check(smallImg.pixelMode && abs(smallImg.effectiveZoom(fitRatio: 0.5) - 0.5) < 1e-6 && !smallImg.isZoomed(fitRatio: 0.5),
              "Small image at 100% native pixels (fitRatio < 1) reports isZoomed == false so canvas never shows a dead Hand cursor")
        smallImg.zoomClampedToFit(by: 0.8, fitRatio: 0.5)
        check(smallImg.pixelMode && abs(smallImg.magnification - 1.0) < 1e-6 &&
              abs(smallImg.effectiveZoom(fitRatio: 0.5) - 0.5) < 1e-6 && !smallImg.isZoomed(fitRatio: 0.5),
              "Zooming out on a small image already at 100% pixelMode stays at 100% instead of enlarging to Fit")
        smallImg.zoomClampedToFit(by: 1.5, anchor: CGPoint(x: 0.75, y: 0.25), fitRatio: 0.5)
        check(smallImg.pixelMode && abs(smallImg.effectiveZoom(fitRatio: 0.5) - 0.75) < 1e-6 && !smallImg.isZoomed(fitRatio: 0.5),
              "Zooming in to 0.75x Fit on a small image stays below canvas size so isZoomed remains false")
        smallImg.zoomClampedToFit(by: 2.0, anchor: CGPoint(x: 0.75, y: 0.25), fitRatio: 0.5)
        check(smallImg.pixelMode && abs(smallImg.effectiveZoom(fitRatio: 0.5) - 1.5) < 1e-6 && smallImg.isZoomed(fitRatio: 0.5),
              "Zooming a small image past Fit (1.5x Fit) enables panning (isZoomed == true)")
        smallImg.zoomClampedToFit(by: 0.5, fitRatio: 0.5)
        check(smallImg.pixelMode && abs(smallImg.effectiveZoom(fitRatio: 0.5) - 0.75) < 1e-6 && !smallImg.isZoomed(fitRatio: 0.5),
              "Zooming out on a small image steps smoothly below Fit toward 100% native floor")
        smallImg.zoomClampedToFit(by: 0.5, fitRatio: 0.5)
        check(smallImg.pixelMode && abs(smallImg.magnification - 1.0) < 1e-6 &&
              abs(smallImg.effectiveZoom(fitRatio: 0.5) - 0.5) < 1e-6,
              "Zooming out further clamps at 100% native pixels without snapping up to Fit")

        // Edge-clicked zoom clamps pan/focus so zoomed photos fill the canvas without empty edge bands
        var edgeZoom = PhotoViewport()
        let edgeCanvas = CGSize(width: 1200, height: 800)
        let edgeDisplayed = CGSize(width: 2400, height: 1600)
        edgeZoom.actualPixels(anchor: CGPoint(x: 0.02, y: 0.98))
        let clampedEdgePan = edgeZoom.clampedPan(displayed: edgeDisplayed, canvas: edgeCanvas)
        let leftEdge = edgeCanvas.width / 2 + clampedEdgePan.width - edgeDisplayed.width / 2
        let rightEdge = leftEdge + edgeDisplayed.width
        let topEdge = edgeCanvas.height / 2 + clampedEdgePan.height - edgeDisplayed.height / 2
        let bottomEdge = topEdge + edgeDisplayed.height
        check(abs(leftEdge) < 1e-6 && rightEdge >= edgeCanvas.width - 1e-6 &&
              topEdge <= 1e-6 && abs(bottomEdge - edgeCanvas.height) < 1e-6,
              "clicking near photo corner to zoom fills canvas flush to edges without empty space")
        let startEdgeFocus = edgeZoom.clampedFocus(displayed: edgeDisplayed, canvas: edgeCanvas)
        check(abs(startEdgeFocus.x - 0.25) < 1e-6 && abs(startEdgeFocus.y - 0.75) < 1e-6,
              "clampedFocus aligns extreme edge anchor to exact edge-flush focus")
        edgeZoom.moveFocus(from: startEdgeFocus, translation: CGSize(width: -120, height: 80), displayed: edgeDisplayed, canvas: edgeCanvas)
        check(abs(edgeZoom.focus.x - 0.30) < 1e-6 && abs(edgeZoom.focus.y - 0.70) < 1e-6,
              "panning inward right after edge-clicked zoom responds immediately with zero dead zone")

        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-reference-key-\(UUID())")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent("source.dng"); try Data([1]).write(to: file)
        let identity = MacReferenceSource(file, raster: false)
        let settings = Adjustments(), base = MacNeutralReferenceKey(source: identity, settings: settings, edge: 800)
        var color = settings; color.exposure = 2; color.temperature = 7777; color.setHSL(.hue, channel: 0, value: 12.3)
        check(base == MacNeutralReferenceKey(source: identity, settings: color, edge: 800), "neutral key excludes user exposure, WB and HSL")
        var lens = settings; lens.lensCorrection = LensCorrectionSettings()
        lens.lensCorrection?.distortion = true
        let lensKey = MacNeutralReferenceKey(source: identity, settings: lens, edge: 800)
        check(base.usesOriginal && !lensKey.usesOriginal && base != lensKey, "lens-only edit cannot reuse uncorrected original reference")
        var geometry = settings; geometry.geometry = GeometrySettings(); geometry.geometry?.quarterTurns = 1
        check(base != MacNeutralReferenceKey(source: identity, settings: geometry, edge: 800), "committed geometry participates in reference identity")
        var hdr = settings; hdr.hdr = HDRSettings()
        let hdrKey = MacNeutralReferenceKey(source: identity, settings: hdr, edge: 800)
        hdr.hdr?.cameraDevelopmentSettings.lensDistortion = true
        let hdrLensKey = MacNeutralReferenceKey(source: identity, settings: hdr, edge: 800)
        check(hdrKey != hdrLensKey && !hdrKey.canServe(hdrLensKey, fullResolution: true),
              "HDR lens development must invalidate the neutral reference")

        var legacy = settings; legacy.processing = .legacy
        check(base != MacNeutralReferenceKey(source: identity, settings: legacy, edge: 800), "processing identity participates in reference identity")
        check(base.canServe(MacNeutralReferenceKey(source: identity, settings: settings, edge: 1600), fullResolution: true), "immutable full-native reference satisfies a larger pane without rerender")
        check(!base.canServe(MacNeutralReferenceKey(source: identity, settings: settings, edge: 1600), fullResolution: false), "a bounded reference cannot satisfy a different pane demand")
        check(base != MacNeutralReferenceKey(source: identity, settings: settings, edge: 1600), "requested pane demand participates in reference identity")
        check(base != MacNeutralReferenceKey(source: MacReferenceSource(file, raster: true), settings: settings, edge: 800), "input kind participates in reference identity")
        try Data([1,2]).write(to: file)
        check(identity != MacReferenceSource(file, raster: false), "same path rewritten source invalidates neutral identity")
        // Q8 cap derivation: two worst-case (square) reference frames with masks at the cap
        // occupy half the 512 MB exact-preview budget (RGBA8 + 32-bit mask = 8 bytes/pixel/frame).
        check(MacReferenceFramePolicy.longEdgeCap == 4096 &&
              MacReferenceFramePolicy.longEdgeCap * MacReferenceFramePolicy.longEdgeCap * 16 == 512 * 1024 * 1024 / 2,
              "the reference long-edge cap bounds two worst-case frames at half the exact-preview budget")
        print("PASS: \(count) Mac viewing checks")
    }
}
