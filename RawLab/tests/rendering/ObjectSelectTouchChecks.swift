import CoreGraphics
import Foundation
import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import UIKit

@MainActor
enum ObjectSelectTouchChecks {
    private static func check(_ condition: Bool, _ message: String = "contract", line: Int = #line) {
        if !condition {
            print("FAIL line \(line): \(message)")
            exit(1)
        }
    }
    private final class Touch: UITouch {
        var fixedLocation: CGPoint
        var currentPhase: UITouch.Phase
        init(location: CGPoint, phase: UITouch.Phase = .began) {
            self.fixedLocation = location
            self.currentPhase = phase
            super.init()
        }
        override var phase: UITouch.Phase { currentPhase }
        override func location(in view: UIView?) -> CGPoint { fixedLocation }
    }

    private final class Event: UIEvent {
        let syntheticTouches: Set<UITouch>
        init(touches: Set<UITouch>) {
            self.syntheticTouches = touches
            super.init()
        }
        override var allTouches: Set<UITouch>? { syntheticTouches }
    }

    private final class Harness {
        var state = ObjectSelectState()
        var drag: ObjectSelectCanvas.Drag?
        var geometry = GeometrySettings()
        var sourceSize = CGSize(width: 1280, height: 960)
        var brushStrokesStarted = 0
        var hapticTicks = 0
        var fingerDown = false
        var viewport = PhotoViewport()

        init() {
            let photo = ObjectMaskPhoto(revision: UUID(), lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .normal)
            let effects = state.open(photo, hasRoom: true)
            if case .open(let ticket)? = effects.first {
                _ = state.opened(ticket, nil)
            }
        }

        func makeCanvas(imageRect: CGRect) -> ObjectSelectCanvas {
            ObjectSelectCanvas(
                imageRect: imageRect,
                sourceSize: sourceSize,
                geometry: geometry,
                prompt: state.prompt,
                getDrag: { self.drag },
                setDrag: { self.drag = $0 },
                onDrawBox: { area in _ = self.state.draw(area) },
                onTapPoint: { pt, hit in
                    let before = self.state.prompt
                    _ = self.state.click(x: pt.x, y: pt.y, hit: hit)
                    return self.state.prompt != before
                },
                onHapticTick: {
                    if ObjectSelectCanvas.isHapticEnabled() {
                        self.hapticTicks += 1
                    }
                }
            )
        }

        func makeToolInput(scope: String = "photo-draft-objectSelect", brushLayerSelected: Bool = false) -> MaskCanvasToolInput {
            if state.isOpen {
                return ObjectSelectCanvas.makeToolInput(
                    scope: scope,
                    isCurrent: { self.state.isOpen },
                    makeCanvas: { imageRect in self.makeCanvas(imageRect: imageRect) },
                    onTracking: { self.fingerDown = $0 },
                    onCancel: { self.drag = nil }
                )
            }
            return MaskCanvasToolInput(
                scope: "\(scope)-brush",
                touchSlop: 5.0,
                allowsHoldCommit: true,
                coversCanvas: false,
                canAcceptPoint: { _, _ in brushLayerSelected },
                begin: { _, _, _ in
                    if brushLayerSelected { self.brushStrokesStarted += 1 }
                },
                change: { _, _, _ in },
                end: { _, _, _ in },
                cancel: { self.drag = nil }
            )
        }

        func renderState() -> MaskCanvasRenderOverlayState {
            var s = MaskCanvasRenderOverlayState()
            s.isLocalMasksActive = true
            s.isObjectSelectOpen = state.isOpen
            s.geometry = geometry
            s.sourceNativeSize = sourceSize
            s.outputNativeSize = sourceSize
            s.objectPrompt = state.prompt
            s.objectDrag = drag
            s.selectedMaskLayerID = "bg-brush"
            s.selectedMaskComponentID = "bg-comp"
            s.localMasks = LocalMaskStackSettings(layers: [
                LocalMaskLayer(id: "bg-brush", components: [
                    LocalMaskComponent(id: "bg-comp", payload: .linear(.init()))
                ])
            ])
            return s
        }
    }

    static func run(viewportImage: UIImage) {
        UserDefaults.standard.set(true, forKey: ObjectSelectCanvas.hapticsDefaultsKey)
        defer { UserDefaults.standard.removeObject(forKey: ObjectSelectCanvas.hapticsDefaultsKey) }

        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 360, height: 270))
        let canvas = PhotoCanvasView(frame: window.bounds)
        window.addSubview(canvas)
        window.isHidden = false

        let harness = Harness()
        func syncCanvas() {
            canvas.configure(
                image: viewportImage,
                reference: nil,
                label: "Object Select",
                state: PhotoViewingState(),
                viewport: harness.viewport,
                displayScale: 2,
                isDraft: false,
                interactionEnabled: true,
                nativePixelSize: harness.sourceSize,
                maskToolInput: harness.makeToolInput(brushLayerSelected: true),
                maskRenderState: harness.renderState()
            )
            canvas.layoutIfNeeded()
        }
        syncCanvas()

        // 0. Two-finger targetMode active while Select Object is open; background linear handles do not intercept touches.
        check(canvas.result.targetMode && canvas.result.panGestureRecognizer.minimumNumberOfTouches == 2,
              "Select Object activates PhotoScrollView.targetMode so two fingers pan/zoom while one finger draws/taps")
        let imgRect0 = canvas.result.imageView.convert(canvas.result.imageView.bounds, to: canvas)
        let center0 = CGPoint(x: imgRect0.midX, y: imgRect0.midY)
        check(MaskCanvasGeometry.hitTestHandle(
            atViewPoint: CGPoint(x: imgRect0.midX, y: imgRect0.minY + imgRect0.height * 0.5),
            state: harness.renderState(),
            imageRect: imgRect0
        ) == nil, "Select Object hides and disables handles of other mask layers")

        // 1. Hold 1.05 s within <10pt slop = a point (no 55ms commit timer) + light haptic tick; dispatch via maskToolGestured!
        let holdTouch = Touch(location: center0, phase: .began)
        let holdEvent = Event(touches: [holdTouch])
        canvas.maskToolRecognizer.touchesBegan([holdTouch], with: holdEvent)
        RunLoop.main.run(until: Date().addingTimeInterval(1.05))
        check(canvas.maskToolRecognizer.lastAppliedState == .possible
              && canvas.maskToolRecognizer.state == .possible
              && harness.drag == nil,
              "holding 1s with Select Object open does not fire 55ms drawing timer")
        holdTouch.fixedLocation = CGPoint(x: center0.x + 7, y: center0.y + 5) // hypot ~8.6 < 10pt slop
        holdTouch.currentPhase = .moved
        canvas.maskToolRecognizer.touchesMoved([holdTouch], with: holdEvent)
        check(canvas.maskToolRecognizer.lastAppliedState == .possible, "movement below 10pt slop stays tentative")
        holdTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([holdTouch], with: holdEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.state.prompt.points.count == 1 && harness.state.prompt.box == nil,
              "1s hold within 10pt slop lands one point through maskToolGestured instead of a box")
        check(harness.hapticTicks == 1 && harness.brushStrokesStarted == 0,
              "landing a point plays one light haptic tick and never paints on selected brush layer")

        // 1b. Point hit radius 12pt removes existing point; haptics off suppresses tick.
        UserDefaults.standard.set(false, forKey: ObjectSelectCanvas.hapticsDefaultsKey)
        let hitTouch = Touch(location: CGPoint(x: center0.x + 9, y: center0.y - 6), phase: .began) // hypot ~10.8 <= 12pt
        let hitEvent = Event(touches: [hitTouch])
        canvas.maskToolRecognizer.touchesBegan([hitTouch], with: hitEvent)
        hitTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([hitTouch], with: hitEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.state.prompt.points.isEmpty && harness.hapticTicks == 1,
              "tapping within 12pt hits and removes existing point, respecting disabled haptics setting")
        UserDefaults.standard.set(true, forKey: ObjectSelectCanvas.hapticsDefaultsKey)

        // 2. Drag past 10pt slop and return to start: MUST NOT become a tap (both staged .began->.ended and coalesced .ended).
        for coalesced in [false, true] {
            let backTouch = Touch(location: center0, phase: .began)
            let backEvent = Event(touches: [backTouch])
            canvas.maskToolRecognizer.touchesBegan([backTouch], with: backEvent)
            backTouch.fixedLocation = CGPoint(x: center0.x + 18, y: center0.y + 4) // >= 10pt slop
            backTouch.currentPhase = .moved
            canvas.maskToolRecognizer.touchesMoved([backTouch], with: backEvent)
            if !coalesced {
                canvas.maskToolGestured(canvas.maskToolRecognizer)
            }
            backTouch.fixedLocation = center0
            canvas.maskToolRecognizer.touchesMoved([backTouch], with: backEvent)
            if !coalesced {
                canvas.maskToolGestured(canvas.maskToolRecognizer)
            }
            backTouch.currentPhase = .ended
            canvas.maskToolRecognizer.touchesEnded([backTouch], with: backEvent)
            canvas.maskToolGestured(canvas.maskToolRecognizer)
            canvas.maskToolRecognizer.reset()
            check(harness.state.prompt.isEmpty && harness.hapticTicks == 1,
                  "drag past 10pt returning to start never becomes a tap (coalesced=\(coalesced))")
        }

        // 3. Box < 24pt is ignored; second finger during active drag cancels cleanly (no box, no tap, no tick).
        let tinyTouch = Touch(location: center0, phase: .began)
        let tinyEvent = Event(touches: [tinyTouch])
        canvas.maskToolRecognizer.touchesBegan([tinyTouch], with: tinyEvent)
        tinyTouch.fixedLocation = CGPoint(x: center0.x + 18, y: center0.y + 18) // >= 10pt slop, < 24pt side
        tinyTouch.currentPhase = .moved
        canvas.maskToolRecognizer.touchesMoved([tinyTouch], with: tinyEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        tinyTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([tinyTouch], with: tinyEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.state.prompt.isEmpty && harness.hapticTicks == 1, "box smaller than 24pt is ignored")

        let f1 = Touch(location: CGPoint(x: imgRect0.minX + 40, y: imgRect0.minY + 40), phase: .began)
        let e1 = Event(touches: [f1])
        canvas.maskToolRecognizer.touchesBegan([f1], with: e1)
        f1.fixedLocation = CGPoint(x: imgRect0.minX + 110, y: imgRect0.minY + 110)
        f1.currentPhase = .moved
        canvas.maskToolRecognizer.touchesMoved([f1], with: e1)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        check(harness.drag != nil, "1-finger drag begins live box")
        let f2 = Touch(location: CGPoint(x: imgRect0.minX + 160, y: imgRect0.minY + 120), phase: .began)
        let e2 = Event(touches: [f1, f2])
        canvas.maskToolRecognizer.touchesBegan([f2], with: e2)
        check(canvas.maskToolRecognizer.lastAppliedState == .cancelled,
              "second finger transitions active recognizer to .cancelled")
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.drag == nil && harness.state.prompt.isEmpty && harness.hapticTicks == 1,
              "second finger landing mid-drag cancels drag leaving neither box nor tap nor haptic tick")

        // 4. Left-edge drag (>80pt from x=0) + running drag scope stability while async results update renderState.
        let leftStart = CGPoint(x: max(0, imgRect0.minX - 6), y: imgRect0.minY + 30)
        let leftEnd = CGPoint(x: imgRect0.minX + 96, y: imgRect0.minY + 110)
        let leftTouch = Touch(location: leftStart, phase: .began)
        let leftEvent = Event(touches: [leftTouch])
        canvas.maskToolRecognizer.touchesBegan([leftTouch], with: leftEvent)
        leftTouch.fixedLocation = CGPoint(x: imgRect0.minX + 50, y: imgRect0.minY + 70)
        leftTouch.currentPhase = .moved
        canvas.maskToolRecognizer.touchesMoved([leftTouch], with: leftEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        // Simulate async selection update reconfiguring PhotoCanvasView with identical scope while finger is still dragging:
        syncCanvas()
        check(harness.drag != nil && canvas.maskToolRecognizer.isEnabled,
              "stable scope preserves running drag across async overlay updates")
        leftTouch.fixedLocation = leftEnd
        leftTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([leftTouch], with: leftEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.state.prompt.box != nil && abs(harness.state.prompt.box!.minX) < 1e-4,
              "left-edge drag clamps cleanly to photo border without closing tool")

        // 5. 300% zoom + two-finger pan offset -> next 1-finger tap lands on exact source coordinate!
        _ = harness.state.stepBack()
        canvas.onViewportChange = { harness.viewport = $0 }
        harness.viewport = PhotoViewport(relativeScale: 3.0, focus: CGPoint(x: 0.72, y: 0.66))
        syncCanvas()
        let zoomedImageRect = canvas.result.imageView.convert(canvas.result.imageView.bounds, to: canvas)
        check(zoomedImageRect.width > canvas.bounds.width * 2.2,
              "300% relative zoom expands displayed image beyond viewport")
        // Also simulate scrollViewWillBeginDragging (two-finger pan interrupting a tentative/active drag):
        harness.drag = ObjectSelectCanvas.Drag(start: center0, end: CGPoint(x: center0.x + 40, y: center0.y + 40), moved: true)
        canvas.result.scrollViewWillBeginDragging(canvas.result)
        check(harness.drag == nil, "two-finger scroll start cancels active object drag")

        // Pan further with two-finger scroll contentOffset change, then tap at screen center and verify exact coordinate!
        let maxOffX = max(0, canvas.result.contentSize.width - canvas.result.bounds.width)
        let maxOffY = max(0, canvas.result.contentSize.height - canvas.result.bounds.height)
        canvas.result.setContentOffset(CGPoint(x: maxOffX * 0.8, y: maxOffY * 0.75), animated: false)
        canvas.result.scrollViewDidScroll(canvas.result)
        canvas.layoutIfNeeded()

        let tapScreenPt = CGPoint(x: canvas.bounds.midX + 24, y: canvas.bounds.midY - 18)
        let pannedImageRect = canvas.result.imageView.convert(canvas.result.imageView.bounds, to: canvas)
        let expectedX = (tapScreenPt.x - pannedImageRect.minX) / pannedImageRect.width
        let expectedY = (tapScreenPt.y - pannedImageRect.minY) / pannedImageRect.height
        let zoomTap = Touch(location: tapScreenPt, phase: .began)
        let zoomTapEvent = Event(touches: [zoomTap])
        canvas.maskToolRecognizer.touchesBegan([zoomTap], with: zoomTapEvent)
        zoomTap.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([zoomTap], with: zoomTapEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        guard let landedZoomPt = harness.state.prompt.points.last else {
            check(false, "tap after 300% zoom and two-finger pan lands a point")
            return
        }
        check(abs(landedZoomPt.x - Double(expectedX)) < 1e-4 && abs(landedZoomPt.y - Double(expectedY)) < 1e-4,
              "tap at 300% zoom after two-finger pan lands on exact panned photo coordinate")

        // 6. Crop + quarter turn + mirror + perspective round-trip & fixed-size overlay rendering.
        _ = harness.state.stepBack()
        harness.viewport = PhotoViewport()
        harness.geometry = GeometrySettings(
            cropX: 0.12,
            cropY: 0.14,
            cropWidth: 0.74,
            cropHeight: 0.70,
            quarterTurns: 1,
            flipHorizontal: true,
            flipVertical: false,
            straightenDegrees: 3.5,
            perspectiveHorizontal: 0.25,
            perspectiveVertical: -0.18
        )
        syncCanvas()
        let geomImageRect = canvas.result.imageView.convert(canvas.result.imageView.bounds, to: canvas)
        let geomBoxScreen = CGRect(
            x: geomImageRect.minX + geomImageRect.width * 0.25,
            y: geomImageRect.minY + geomImageRect.height * 0.22,
            width: max(36, geomImageRect.width * 0.42),
            height: max(36, geomImageRect.height * 0.40)
        )
        let gTouch = Touch(location: geomBoxScreen.origin, phase: .began)
        let gEvent = Event(touches: [gTouch])
        canvas.maskToolRecognizer.touchesBegan([gTouch], with: gEvent)
        gTouch.fixedLocation = CGPoint(x: geomBoxScreen.maxX, y: geomBoxScreen.maxY)
        gTouch.currentPhase = .moved
        canvas.maskToolRecognizer.touchesMoved([gTouch], with: gEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        gTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([gTouch], with: gEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()

        let expectedCorners = ObjectSelectCanvas.corners(of: geomBoxScreen).compactMap {
            MaskCanvasGeometry.viewPointToSource($0, sourceSize: harness.sourceSize, geometry: harness.geometry, imageRect: geomImageRect)
        }
        check(expectedCorners.count == 4 && harness.state.prompt.box != nil,
              "crop + quarter turn + mirror + perspective maps all four box corners")
        if let drawnBox = harness.state.prompt.box {
            let xs = expectedCorners.map(\.x), ys = expectedCorners.map(\.y)
            check(abs(drawnBox.minX - xs.min()!) < 1e-5 &&
                  abs(drawnBox.maxX - xs.max()!) < 1e-5 &&
                  abs(drawnBox.minY - ys.min()!) < 1e-5 &&
                  abs(drawnBox.maxY - ys.max()!) < 1e-5,
                  "drawn box under crop + quarter turn + mirror + perspective equals exact 4-corner source bounding box")
        }

        let geomTapScreen = CGPoint(x: geomImageRect.midX + 14, y: geomImageRect.midY - 11)
        let gtTouch = Touch(location: geomTapScreen, phase: .began)
        let gtEvent = Event(touches: [gtTouch])
        canvas.maskToolRecognizer.touchesBegan([gtTouch], with: gtEvent)
        gtTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([gtTouch], with: gtEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        if let pt = harness.state.prompt.points.last,
           let projectedBack = MaskCanvasGeometry.sourcePointToView(
               CGPoint(x: pt.x, y: pt.y),
               sourceSize: harness.sourceSize,
               geometry: harness.geometry,
               imageRect: geomImageRect
           ) {
            check(hypot(projectedBack.x - geomTapScreen.x, projectedBack.y - geomTapScreen.y) < 0.5,
                  "point under crop + quarter turn + mirror + perspective round-trips within 0.5pt")
        } else {
            check(false, "point under crop + quarter turn + mirror + perspective projects back to view")
        }

        // Render MaskOverlayCanvasView and inspect actual RGBA pixels on the box outline, point disc, and empty background!
        syncCanvas()
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        let drawnOverlay = UIGraphicsImageRenderer(size: canvas.bounds.size, format: format).image { ctx in
            canvas.maskCanvasOverlayView.layer.render(in: ctx.cgContext)
        }
        guard let overlayCG = drawnOverlay.cgImage else {
            check(false, "MaskOverlayCanvasView renders Select Object frame and points")
            return
        }
        let ow = overlayCG.width, oh = overlayCG.height
        var rgba = [UInt8](repeating: 0, count: ow * oh * 4)
        let bmpCtx = CGContext(
            data: &rgba, width: ow, height: oh, bitsPerComponent: 8, bytesPerRow: ow * 4,
            space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        bmpCtx.draw(overlayCG, in: CGRect(x: 0, y: 0, width: ow, height: oh))
        func pixelAlpha(at pt: CGPoint) -> UInt8 {
            let x = max(0, min(ow - 1, Int(pt.x.rounded())))
            let y = max(0, min(oh - 1, Int(pt.y.rounded())))
            return rgba[(y * ow + x) * 4 + 3]
        }
        func maxAlphaAround(_ pt: CGPoint, radius: Int = 2) -> UInt8 {
            var best: UInt8 = 0
            for dy in -radius...radius {
                for dx in -radius...radius {
                    best = max(best, pixelAlpha(at: CGPoint(x: pt.x + CGFloat(dx), y: pt.y + CGFloat(dy))))
                }
            }
            return best
        }
        let frameEdgePt = CGPoint(x: geomBoxScreen.midX, y: geomBoxScreen.minY)
        check(maxAlphaAround(frameEdgePt, radius: 3) > 200,
              "rendered overlay paints opaque box outline pixels on box top edge")
        check(maxAlphaAround(geomTapScreen, radius: 2) > 200,
              "rendered overlay paints opaque point disc pixels at tapped point center")
        check(pixelAlpha(at: CGPoint(x: 2, y: 2)) == 0,
              "rendered overlay keeps empty canvas corner transparent")

        // 7. A3: recognizer sets tracking at touch-down (tentative) and clears on reset(); scope change drops resting finger.
        harness.geometry = GeometrySettings()
        harness.viewport = PhotoViewport()
        syncCanvas()
        let restRect = canvas.result.imageView.convert(canvas.result.imageView.bounds, to: canvas)
        let restPt = CGPoint(x: restRect.midX, y: restRect.midY)
        let restTouch = Touch(location: restPt, phase: .began)
        let restEvent = Event(touches: [restTouch])
        canvas.maskToolRecognizer.touchesBegan([restTouch], with: restEvent)
        check(harness.fingerDown, "A3: touch-down sets fingerDown while recognizer is tentative")
        // Scope changes from Select Object to brush while finger is still resting: recognizer must be reset so lift never paints.
        _ = harness.state.cancel()
        syncCanvas()
        check(!harness.fingerDown, "A3: scope change resets recognizer and clears fingerDown")
        restTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([restTouch], with: restEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.brushStrokesStarted == 0,
              "A3: lifting a finger that touched down before scope change never paints a brush dot")
        // Next fresh touch on brush scope still works normally.
        let freshBrushTouch = Touch(location: restPt, phase: .began)
        let freshBrushEvent = Event(touches: [freshBrushTouch])
        canvas.maskToolRecognizer.touchesBegan([freshBrushTouch], with: freshBrushEvent)
        freshBrushTouch.currentPhase = .ended
        canvas.maskToolRecognizer.touchesEnded([freshBrushTouch], with: freshBrushEvent)
        canvas.maskToolGestured(canvas.maskToolRecognizer)
        canvas.maskToolRecognizer.reset()
        check(harness.brushStrokesStarted == 1, "A3: next brush touch after scope change paints normally")

        // 7b. A dialog switches the canvas off under a resting finger: the flag must not stay, or Done waits for ever.
        let dialogHarness = Harness()
        let dialogCanvas = PhotoCanvasView(frame: CGRect(x: 0, y: 0, width: 360, height: 640))
        func syncDialog(enabled: Bool) {
            dialogCanvas.configure(image: viewportImage, reference: nil, label: "dialog", state: PhotoViewingState(),
                                   viewport: PhotoViewport(), displayScale: 2, isDraft: false, interactionEnabled: enabled,
                                   nativePixelSize: dialogHarness.sourceSize, maskToolInput: dialogHarness.makeToolInput(),
                                   maskRenderState: dialogHarness.renderState())
            dialogCanvas.layoutIfNeeded()
        }
        syncDialog(enabled: true)
        let dialogTouch = Touch(location: CGPoint(x: 180, y: 320), phase: .began)
        let dialogEvent = Event(touches: [dialogTouch])
        dialogCanvas.maskToolRecognizer.touchesBegan([dialogTouch], with: dialogEvent)
        check(dialogHarness.fingerDown, "resting finger is seen before the dialog")
        syncDialog(enabled: false)
        check(!dialogHarness.fingerDown, "a dialog under a resting finger clears fingerDown")
        syncDialog(enabled: true)
        // 7c. The canvas changes size under a resting finger: its start is from the old layout and must not count.
        let movedTouch = Touch(location: CGPoint(x: 180, y: 320), phase: .began)
        let movedEvent = Event(touches: [movedTouch])
        dialogCanvas.maskToolRecognizer.touchesBegan([movedTouch], with: movedEvent)
        check(dialogHarness.fingerDown, "resting finger is seen before the resize")
        dialogCanvas.frame = CGRect(x: 0, y: 0, width: 360, height: 560)
        dialogCanvas.layoutIfNeeded()
        check(!dialogHarness.fingerDown && dialogCanvas.maskToolRecognizer.isEnabled,
              "a canvas resize drops a resting finger and leaves the tool usable")

        // 8. A4: box starting > 28pt outside photo works for Select Object (not brush); tap outside adds nothing;
        // compare views ignore wipe completely and ignore reference pane in side-by-side.
        let tallWindow = UIWindow(frame: CGRect(x: 0, y: 0, width: 360, height: 640))
        let tallCanvas = PhotoCanvasView(frame: tallWindow.bounds)
        tallWindow.addSubview(tallCanvas)
        tallWindow.isHidden = false
        let tallHarness = Harness()
        func syncTall(viewing: PhotoViewingState = PhotoViewingState(), reference: UIImage? = nil, open: Bool = true) {
            if open && !tallHarness.state.isOpen {
                let photo = ObjectMaskPhoto(revision: UUID(), lens: SubjectMaskLensMark(.init(), correctionAvailable: true), x3fMode: .normal)
                let effects = tallHarness.state.open(photo, hasRoom: true)
                if case .open(let ticket)? = effects.first { _ = tallHarness.state.opened(ticket, nil) }
            } else if !open && tallHarness.state.isOpen {
                _ = tallHarness.state.cancel()
            }
            tallCanvas.configure(
                image: viewportImage,
                reference: reference,
                label: "Object Select Tall",
                state: viewing,
                viewport: PhotoViewport(),
                displayScale: 2,
                isDraft: false,
                interactionEnabled: true,
                nativePixelSize: tallHarness.sourceSize,
                maskToolInput: tallHarness.makeToolInput(brushLayerSelected: true),
                maskRenderState: tallHarness.renderState()
            )
            tallCanvas.layoutIfNeeded()
        }
        syncTall()
        let tallImgRect = tallCanvas.result.imageView.convert(tallCanvas.result.imageView.bounds, to: tallCanvas)
        check(tallImgRect.minY > 80, "upright canvas with landscape photo leaves >80pt band above photo")

        // 8a. Drag starting 60pt above photo clamps cleanly into a valid box.
        let farAbove = CGPoint(x: tallImgRect.minX + 30, y: tallImgRect.minY - 60)
        let insideEnd = CGPoint(x: tallImgRect.minX + 120, y: tallImgRect.minY + 90)
        let farTouch = Touch(location: farAbove, phase: .began)
        let farEvent = Event(touches: [farTouch])
        tallCanvas.maskToolRecognizer.touchesBegan([farTouch], with: farEvent)
        farTouch.fixedLocation = insideEnd
        farTouch.currentPhase = .moved
        tallCanvas.maskToolRecognizer.touchesMoved([farTouch], with: farEvent)
        tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
        farTouch.currentPhase = .ended
        tallCanvas.maskToolRecognizer.touchesEnded([farTouch], with: farEvent)
        tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
        tallCanvas.maskToolRecognizer.reset()
        check(tallHarness.state.prompt.box != nil && abs(tallHarness.state.prompt.box!.minY) < 1e-4,
              "A4: drag starting 60pt outside photo produces a box clamped to top edge")

        // 8b. Tap 10pt outside photo (inside 28pt band) and 40pt outside photo both add NO point and NO haptic tick.
        let ticksBeforeOutsideTap = tallHarness.hapticTicks
        for outsideOffset: CGFloat in [10, 40] {
            let outTapPt = CGPoint(x: tallImgRect.midX, y: tallImgRect.minY - outsideOffset)
            let outTapTouch = Touch(location: outTapPt, phase: .began)
            let outTapEvent = Event(touches: [outTapTouch])
            tallCanvas.maskToolRecognizer.touchesBegan([outTapTouch], with: outTapEvent)
            outTapTouch.currentPhase = .ended
            tallCanvas.maskToolRecognizer.touchesEnded([outTapTouch], with: outTapEvent)
            tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
            tallCanvas.maskToolRecognizer.reset()
        }
        check(tallHarness.state.prompt.points.isEmpty && tallHarness.hapticTicks == ticksBeforeOutsideTap,
              "A4: tap 10pt and 40pt outside photo add no point and play no haptic tick")

        // 8c. Brush tool (coversCanvas == false) still enforces the 28pt band outside photo.
        syncTall(open: false)
        check(!tallCanvas.canBeginMaskTool(at: farAbove),
              "A4: brush tool keeps 28pt hit-zone limit outside photo")

        // 8d. Compare wipe view rejects all touches for Select Object.
        var wipeViewing = PhotoViewingState()
        wipeViewing.selectMode(.wipe)
        syncTall(viewing: wipeViewing, reference: viewportImage, open: true)
        let wipeImgRect = tallCanvas.result.imageView.convert(tallCanvas.result.imageView.bounds, to: tallCanvas)
        check(!tallCanvas.canBeginMaskTool(at: CGPoint(x: wipeImgRect.minX + 20, y: wipeImgRect.midY))
              && !tallCanvas.canBeginMaskTool(at: CGPoint(x: wipeImgRect.maxX - 20, y: wipeImgRect.midY)),
              "A4: wipe comparison view rejects Select Object touches on both halves")

        // 8e. Side-by-side comparison rejects reference pane and still accepts result pane.
        var sideViewing = PhotoViewingState()
        sideViewing.selectMode(.sideBySide)
        syncTall(viewing: sideViewing, reference: viewportImage, open: true)
        let refMid = CGPoint(x: tallCanvas.reference.frame.midX, y: tallCanvas.reference.frame.midY)
        let resImgRect = tallCanvas.result.imageView.convert(tallCanvas.result.imageView.bounds, to: tallCanvas)
        let resMid = CGPoint(x: resImgRect.midX, y: resImgRect.midY)
        check(!tallCanvas.canBeginMaskTool(at: refMid),
              "A4: side-by-side comparison rejects touches in before/reference pane")
        check(tallCanvas.canBeginMaskTool(at: resMid),
              "A4: side-by-side comparison still accepts touches in after/result pane")

        // 9. B11: refused 31st point plays NO haptic tick.
        syncTall(open: true)
        var maxPrompt = ObjectPrompt(box: CGRect(x: 0.1, y: 0.1, width: 0.5, height: 0.5))
        for i in 0..<ObjectPrompt.maxPoints {
            maxPrompt.points.append(.init(x: 0.05 + Double(i % 10) * 0.09, y: 0.05 + Double(i / 10) * 0.25, add: true))
        }
        // Populate 30 points directly through ObjectSelectState.click
        _ = tallHarness.state.draw(CGRect(x: 0.05, y: 0.05, width: 0.9, height: 0.9))
        for pt in maxPrompt.points {
            _ = tallHarness.state.click(x: pt.x, y: pt.y)
        }
        check(tallHarness.state.prompt.points.count == ObjectPrompt.maxPoints,
              "B11 setup reached \(ObjectPrompt.maxPoints) points")
        let ticksAtMax = tallHarness.hapticTicks
        let extraTapPt = CGPoint(x: tallImgRect.minX + tallImgRect.width * 0.92, y: tallImgRect.minY + tallImgRect.height * 0.92)
        let extraTouch = Touch(location: extraTapPt, phase: .began)
        let extraEvent = Event(touches: [extraTouch])
        tallCanvas.maskToolRecognizer.touchesBegan([extraTouch], with: extraEvent)
        extraTouch.currentPhase = .ended
        tallCanvas.maskToolRecognizer.touchesEnded([extraTouch], with: extraEvent)
        tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
        tallCanvas.maskToolRecognizer.reset()
        check(tallHarness.state.prompt.points.count == ObjectPrompt.maxPoints
              && tallHarness.state.hint(slow: false) == .notice(.tooManyPoints)
              && tallHarness.hapticTicks == ticksAtMax,
              "B11: refused point beyond maxPoints plays zero haptic ticks")

        // 10. B12: canvas size change under a running drag drops the drag cleanly without committing a distorted box.
        _ = tallHarness.state.draw(CGRect(x: 0.2, y: 0.2, width: 0.2, height: 0.2))
        let boxBeforeResize = tallHarness.state.prompt.box
        let rzStart = CGPoint(x: tallImgRect.minX + 40, y: tallImgRect.minY + 40)
        let rzTouch = Touch(location: rzStart, phase: .began)
        let rzEvent = Event(touches: [rzTouch])
        tallCanvas.maskToolRecognizer.touchesBegan([rzTouch], with: rzEvent)
        rzTouch.fixedLocation = CGPoint(x: rzStart.x + 50, y: rzStart.y + 50)
        rzTouch.currentPhase = .moved
        tallCanvas.maskToolRecognizer.touchesMoved([rzTouch], with: rzEvent)
        tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
        check(tallHarness.drag != nil, "B12: drag is active before canvas resize")
        tallCanvas.frame = CGRect(x: 0, y: 0, width: 420, height: 500)
        tallCanvas.layoutIfNeeded()
        check(tallHarness.drag == nil, "B12: layoutSubviews bounds change drops running Select Object drag")
        rzTouch.currentPhase = .ended
        tallCanvas.maskToolRecognizer.touchesEnded([rzTouch], with: rzEvent)
        tallCanvas.maskToolGestured(tallCanvas.maskToolRecognizer)
        tallCanvas.maskToolRecognizer.reset()
        check(tallHarness.state.prompt.box == boxBeforeResize,
              "B12: lifting finger after resize-cancelled drag writes no distorted box")
        tallWindow.isHidden = true

        print("PASS: iOS Select Object touch slop, 1s hold, drag-back-to-start, outside-photo box/tap, compare guard, 2-finger pan/zoom at 300%, resize cancel, overlay pixels, and full geometry")
    }
}
