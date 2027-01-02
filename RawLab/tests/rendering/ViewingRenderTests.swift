import RawLabKit
import RawLabNative
import Foundation
import UIKit

@main
struct ViewingRenderTests {
    static func wait(_ model: RawEditorViewModel) {
        let deadline = Date().addingTimeInterval(8)
        while model.previewRendering && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
    }
    static func check(_ condition: Bool, _ message: String = "contract", line: Int = #line) {
        if !condition { print("FAIL line \(line): \(message)"); exit(1) }
    }
    static func waitForHistogram(_ model: RawEditorViewModel) {
        let deadline = Date().addingTimeInterval(4)
        while model.histogram == nil && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
    }

    @MainActor
    static func checkHDRGeometryViewport(_ model: RawEditorViewModel, geometry: GeometrySettings, name: String,
                                         viewportSize: CGSize = CGSize(width: 430, height: 500)) {
        var settings = RawSettings.default
        settings.hdr = HDRSettings()
        settings.hdr?.geometry = geometry
        let limit = model.viewportPreviewLimit
        if model.previewLongEdge == limit { model.updatePreview(settings: settings) }
        else { model.updatePreviewSize(limit, settings: settings) }
        wait(model)
        guard let initial = model.previewImage, let hdr = model.hdrPresentation else {
            check(false, "HDR \(name) must produce a preview")
            return
        }
        check(!model.previewRendering && !model.previewFailed && model.acceptedPreviewRequest?.settings == settings,
              "HDR \(name) must render the requested geometry")
        if geometry.cropWidth < 1 {
            check(max(hdr.image.outputNativeWidth, hdr.image.outputNativeHeight) < limit,
                  "The cropped native canvas must be smaller than the preview limit")
        }
        let expectedEdge = min(limit, max(hdr.image.nativeWidth, hdr.image.nativeHeight))

        let view = PhotoCanvasView(frame: CGRect(origin: .zero, size: viewportSize))
        var viewport = PhotoViewport()
        var reportedEdge: Int?
        view.onViewportChange = { viewport = $0 }
        view.onPreviewSizeChange = { edge in
            reportedEdge = edge
            model.updatePreviewSize(edge, settings: settings)
        }
        func layoutPreview() {
            view.configure(image: model.previewImage!, reference: nil, label: "HDR preview",
                           state: PhotoViewingState(), viewport: viewport, displayScale: 3,
                           isDraft: false, interactionEnabled: true, nativePixelSize: model.viewportNativeSize,
                           previewSourceSize: model.viewportPreviewSourceSize,
                           previewLongEdgeLimit: model.viewportPreviewLimit, hdr: model.hdrPresentation)
            view.layoutIfNeeded()
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            wait(model)
        }
        for _ in 0..<4 {
            layoutPreview()
            check(reportedEdge != nil, "HDR canvas must report a viewport size")
            check(!model.previewRendering && !model.previewFailed && model.previewImage?.size == initial.size,
                  "HDR \(name) shrank after viewport feedback from \(initial.size) to \(String(describing: model.previewImage?.size)) (request: \(reportedEdge!))")
            check(reportedEdge == expectedEdge, "HDR \(name) viewport must request \(expectedEdge) source pixels")
        }
        view.result.setZoomScale(1, animated: false)
        layoutPreview()
        layoutPreview()
        check(model.previewImage?.size == initial.size && view.result.accessibilityValue == "100%",
              "HDR \(name) changed size at 100% zoom (request: \(reportedEdge!), zoom: \(view.result.zoomScale))")
        print("PASS: HDR \(name) remains \(initial.size) across viewport updates and 100% zoom (source request \(expectedEdge))")
    }

    @MainActor
    static func main() throws {
        setbuf(stdout, nil)
        let out = URL(fileURLWithPath: CommandLine.arguments[1])
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        let image = UIGraphicsImageRenderer(size: CGSize(width: 64, height: 48), format: format).image { context in
            UIColor.red.setFill(); context.fill(CGRect(x: 0, y: 0, width: 32, height: 48))
            UIColor.blue.setFill(); context.fill(CGRect(x: 32, y: 0, width: 32, height: 48))
        }
        let url = out.appendingPathComponent("source.png")
        try image.pngData()!.write(to: url)
        let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("edits")))
        model.hasImage = true
        model.sourceKind = .raster
        model.updatePreview(settings: .default, includeHistogram: false)
        wait(model)
        check(model.previewFailed, "preview fails when neither its source nor its buffer is present")

        let viewportURL = out.appendingPathComponent("viewport.png")
        let viewportImage = UIGraphicsImageRenderer(size: CGSize(width: 1280, height: 960), format: format).image { context in
            UIColor.red.setFill(); context.fill(CGRect(x: 0, y: 0, width: 640, height: 960))
            UIColor.blue.setFill(); context.fill(CGRect(x: 640, y: 0, width: 640, height: 960))
        }
        try viewportImage.pngData()!.write(to: viewportURL)
        let cacheModel = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("cache-edits")))
        cacheModel.hasImage = true
        cacheModel.sourceKind = .raster
        cacheModel.sourceFile = .externallyManaged(viewportURL)
        cacheModel.updatePreviewSize(320, settings: .default)
        wait(cacheModel)
        waitForHistogram(cacheModel)
        let fitImage = cacheModel.previewImage
        let fitHistogram = cacheModel.histogram
        let fitNativeSize = cacheModel.nativeImageSize
        check(fitImage?.cgImage?.width == 320, "initial Fit preview is bounded by its viewport")
        check(fitHistogram != nil && fitNativeSize != nil, "initial Fit statistics and native size completed")
        cacheModel.updatePreviewSize(1280, settings: .default)
        wait(cacheModel)
        let zoomImage = cacheModel.previewImage
        check(zoomImage?.cgImage?.width == 1280, "zoom renders a larger viewport preview")
        cacheModel.updatePreviewSize(320, settings: .default)
        wait(cacheModel)
        check(cacheModel.previewImage === fitImage,
              "returning from 100% to Fit reuses the completed exact preview image")
        check(cacheModel.histogram == fitHistogram && cacheModel.nativeImageSize == fitNativeSize,
              "returning to Fit reuses the completed preview statistics and native size")
        cacheModel.updatePreviewSize(1280, settings: .default)
        wait(cacheModel)
        check(cacheModel.previewImage === zoomImage, "zoom also reuses pixels if histogram analysis was interrupted")
        waitForHistogram(cacheModel)
        check(cacheModel.histogram?.width == 1280, "reused zoom preview gets its own histogram")
        print("PASS: completed raster Fit and zoom previews reuse pixels and preserve their own histograms")
        cacheModel.invalidatePreviewRequests()
        cacheModel.recordImportedComparison(settings: .default)
        check(cacheModel.acceptedPreviewFrameID.map { cacheModel.isLatestRenderID($0) } == true,
              "recordImportedComparison must register latestRenderID so post-import ROI renders are not self-cancelled")
        cacheModel.updateDetailRequest(PhotoDetailRequest(
            visibleRect: CGRect(x: 0.4, y: 0.4, width: 0.2, height: 0.2),
            overscanRect: CGRect(x: 0.38, y: 0.38, width: 0.24, height: 0.24),
            zoomScale: 1.0,
            baseScale: 0.25,
            maxOutputLongEdge: 2048
        ))
        let rasterDetailDeadline = Date().addingTimeInterval(6)
        while cacheModel.detailOverlay == nil && Date() < rasterDetailDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(cacheModel.detailOverlay?.cgImage != nil && cacheModel.detailOverlay?.beforeCGImage != nil,
              "raster ROI detail overlay completes after recordImportedComparison")
        // Fixed-size canvas (side-panel / landscape): loadObjectMaskPicture reclaims detail tiles and keeping the same
        // canvas frame does not automatically re-send a detail request, so restoreObjectMaskDetailIfNeeded must re-issue it.
        cacheModel.updateDetailRequest(nil)
        cacheModel.updatePreviewSize(320, settings: .default)
        wait(cacheModel)
        cacheModel.recordImportedComparison(settings: .default)
        let fixedWindow = UIWindow(frame: CGRect(x: 0, y: 0, width: 360, height: 270))
        let fixedCanvas = PhotoCanvasView(frame: fixedWindow.bounds)
        fixedWindow.addSubview(fixedCanvas)
        fixedWindow.isHidden = false
        var fixedDetailRequests = 0
        fixedCanvas.onDetailRequest = { req in
            fixedDetailRequests += 1
            cacheModel.updateDetailRequest(req)
        }
        let fixedViewport = PhotoViewport(relativeScale: 2.0, focus: CGPoint(x: 0.5, y: 0.5))
        func syncFixedCanvas() {
            fixedCanvas.configure(
                image: cacheModel.previewImage,
                reference: nil,
                label: "FixedDetail",
                state: PhotoViewingState(),
                viewport: fixedViewport,
                displayScale: 2,
                isDraft: false,
                interactionEnabled: true,
                nativePixelSize: cacheModel.viewportNativeSize,
                previewSourceSize: cacheModel.viewportPreviewSourceSize,
                detailOverlay: cacheModel.detailOverlay,
                detailTiles: cacheModel.detailTiles,
                detailBacking: cacheModel.detailBacking
            )
            fixedCanvas.layoutIfNeeded()
        }
        syncFixedCanvas()
        let fixedPreDeadline = Date().addingTimeInterval(6)
        while cacheModel.detailOverlay == nil && Date() < fixedPreDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(cacheModel.detailOverlay != nil && fixedDetailRequests >= 1,
              "zoomed fixed-size canvas renders sharp detail tiles before Select Object opens")
        let reqsBeforeOpen = fixedDetailRequests
        cacheModel.referenceSource = .externalImage(viewportURL)
        cacheModel.referencePreviewImage = fitImage
        cacheModel.referenceQueue.sync { cacheModel.referenceProcessor = Sony2FujiProcessor() }
        var objPicDone = false
        cacheModel.loadObjectMaskPicture(settings: .default, request: SubjectMaskRequest()) { _ in
            DispatchQueue.main.async { objPicDone = true }
        }
        let picDeadline = Date().addingTimeInterval(6)
        while !objPicDone && Date() < picDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(cacheModel.detailOverlay == nil && cacheModel.detailTiles.isEmpty,
              "loadObjectMaskPicture reclaims detail tiles to free memory for Core ML")
        check(cacheModel.referenceSource == .externalImage(viewportURL) && cacheModel.referencePreviewImage === fitImage,
              "B10: loadObjectMaskPicture preserves referenceSource and reference preview picture while freeing processor")
        check(cacheModel.referenceQueue.sync { cacheModel.referenceProcessor == nil },
              "B10: loadObjectMaskPicture frees the reference processor before the model loads")
        cacheModel.clearReferenceView(evictCache: true)
        syncFixedCanvas()
        RunLoop.main.run(until: Date().addingTimeInterval(0.15))
        check(fixedDetailRequests == reqsBeforeOpen && cacheModel.detailOverlay == nil,
              "unchanged fixed-size canvas does not re-emit detail request on its own")
        cacheModel.restoreObjectMaskDetailIfNeeded()
        let restoreDeadline = Date().addingTimeInterval(6)
        while cacheModel.detailOverlay == nil && Date() < restoreDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(cacheModel.detailOverlay?.cgImage != nil,
              "restoreObjectMaskDetailIfNeeded restores sharp detail tiles on unchanged fixed-size canvas")
        fixedWindow.isHidden = true
        print("PASS: fixed-size zoomed canvas restores sharp detail tiles after Select Object open")

        cacheModel.updateDetailRequest(nil)
        check(cacheModel.detailOverlay == nil, "clearing raster detail request clears detailOverlay")
        print("PASS: post-import ROI detail scheduling is not self-cancelled")

        var arbPinch = MaskGestureArbitrator(touchSlop: 5.0)
        check(arbPinch.touchesBegan(activeTouchCount: 1, point: CGPoint(x: 100, y: 100), canBegin: true) == .none,
              "single touch enters tentative phase without emitting stroke dot")
        check(arbPinch.touchesMoved(activeTouchCount: 2, point: CGPoint(x: 101, y: 101)) == .fail,
              "2-finger landing within slop fails single-finger tool cleanly without emitting begin")

        var arbCancel = MaskGestureArbitrator(touchSlop: 5.0)
        _ = arbCancel.touchesBegan(activeTouchCount: 1, point: CGPoint(x: 100, y: 100), canBegin: true)
        check(arbCancel.touchesMoved(activeTouchCount: 1, point: CGPoint(x: 120, y: 120)) == .begin(CGPoint(x: 100, y: 100)),
              "1-finger move past slop commits tool begin at touch-down point")
        check(arbCancel.touchesMoved(activeTouchCount: 2, point: CGPoint(x: 125, y: 125)) == .cancel,
              "2-finger landing mid-stroke emits cancel so partial stroke rolls back")

        let denseMaskPts = (0..<1200).map { LocalMaskPoint(x: Double($0) / 1200.0, y: 0.5) }
        let decimatedMask = MaskCanvasGeometry.decimatePoints(denseMaskPts, maxCount: LocalMaskLimits.maxPointsPerStroke)
        check(decimatedMask.count <= LocalMaskLimits.maxPointsPerStroke && decimatedMask.count >= 2,
              "mask brush points decimated within 512 limit")
        let denseSpotPts = (0..<600).map { SpotHealPoint(x: Double($0) / 600.0, y: 0.4) }
        let decimatedSpot = MaskCanvasGeometry.decimateSpotPoints(denseSpotPts, maxCount: SpotHealLimits.maxPointsPerStroke)
        check(decimatedSpot.count <= SpotHealLimits.maxPointsPerStroke && decimatedSpot.count >= 2,
              "spot heal stroke points decimated within 256 limit")

        var overlayState = MaskCanvasRenderOverlayState()
        overlayState.isLocalMasksActive = true
        overlayState.sourceNativeSize = CGSize(width: 1280, height: 960)
        overlayState.outputNativeSize = CGSize(width: 1280, height: 960)
        overlayState.selectedMaskLayerID = "m1"
        overlayState.selectedMaskComponentID = "c1"
        overlayState.localMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "m1", components: [
                LocalMaskComponent(id: "c1", payload: .linear(.init(start: .init(x: 0.5, y: 0.25), end: .init(x: 0.5, y: 0.75))))
            ])
        ])
        let imgRect = CGRect(x: 0, y: 0, width: 400, height: 300)
        let nearHit = MaskCanvasGeometry.hitTestHandle(atViewPoint: CGPoint(x: 200 + 20, y: 75), state: overlayState, imageRect: imgRect)
        let farHit = MaskCanvasGeometry.hitTestHandle(atViewPoint: CGPoint(x: 200 + 60, y: 75), state: overlayState, imageRect: imgRect)
        check(nearHit == .linearStart(componentID: "c1") && farHit == nil && MaskCanvasGeometry.minimumHandleHitRadiusPoints >= 24.0,
              "linear handle hit testing enforces >= 24pt target")

        var maskOverlaySettings = RawSettings.default
        maskOverlaySettings.localMaskSettings = overlayState.localMasks
        cacheModel.updateLocalMaskOverlay(visible: true, settings: maskOverlaySettings, layerID: "m1", interactive: false)
        let overlayDeadline = Date().addingTimeInterval(6)
        while cacheModel.canvasState.localMaskOverlayImage == nil && Date() < overlayDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(cacheModel.canvasState.localMaskOverlayImage != nil,
              "async localMaskOverlayImage renders via CoreMaskOverlayBackend")
        var sampledRange: Stage4RangeSample?
        var sampleFinished = false
        cacheModel.sampleLocalMaskStage4Range(outputPoint: CGPoint(x: 0.25, y: 0.5), settings: maskOverlaySettings) { sample in
            sampledRange = sample
            sampleFinished = true
        }
        let sampleDeadline = Date().addingTimeInterval(6)
        while !sampleFinished && Date() < sampleDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        check(sampledRange != nil && sampledRange!.r > sampledRange!.b,
              "Stage-4 local mask range sampler samples pre-look red half accurately")
        NotificationCenter.default.post(name: UIApplication.didReceiveMemoryWarningNotification, object: nil)
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        check(cacheModel.canvasState.localMaskOverlayImage == nil,
              "didReceiveMemoryWarningNotification clears localMaskOverlayImage and cache")

        final class SyntheticMaskTouch: UITouch {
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
        final class SyntheticMaskEvent: UIEvent {
            let syntheticTouches: Set<UITouch>
            init(touches: Set<UITouch>) {
                self.syntheticTouches = touches
                super.init()
            }
            override var allTouches: Set<UITouch>? { syntheticTouches }
        }

        let testWindow = UIWindow(frame: CGRect(x: 0, y: 0, width: 320, height: 240))
        let quickTapCanvas = PhotoCanvasView(frame: testWindow.bounds)
        testWindow.addSubview(quickTapCanvas)
        testWindow.isHidden = false
        var recordedEvents: [String] = []
        var beginPoints: [CGPoint] = []
        var endPoints: [CGPoint] = []
        let quickTapInput = MaskCanvasToolInput(
            scope: "quick-tap-regression",
            canAcceptPoint: { _, _ in true },
            begin: { _, outNorm, _ in
                recordedEvents.append("begin")
                beginPoints.append(outNorm)
            },
            change: { _, _, _ in recordedEvents.append("change") },
            end: { _, outNorm, _ in
                recordedEvents.append("end")
                endPoints.append(outNorm)
            },
            cancel: { recordedEvents.append("cancel") }
        )
        quickTapCanvas.configure(
            image: viewportImage,
            reference: nil,
            label: "Quick Tap",
            state: PhotoViewingState(),
            viewport: PhotoViewport(),
            displayScale: 2,
            isDraft: false,
            interactionEnabled: true,
            maskToolInput: quickTapInput,
            maskRenderState: overlayState
        )
        quickTapCanvas.layoutIfNeeded()

        let photoCenter = quickTapCanvas.result.imageView.convert(
            CGPoint(x: quickTapCanvas.result.imageView.bounds.midX, y: quickTapCanvas.result.imageView.bounds.midY),
            to: quickTapCanvas
        )
        let tapTouch = SyntheticMaskTouch(location: photoCenter, phase: .began)
        let tapEvent = SyntheticMaskEvent(touches: [tapTouch])
        quickTapCanvas.maskToolRecognizer.touchesBegan([tapTouch], with: tapEvent)
        let tapEndPoint = CGPoint(x: photoCenter.x + 1.5, y: photoCenter.y + 1.0)
        tapTouch.fixedLocation = tapEndPoint
        tapTouch.currentPhase = .ended
        quickTapCanvas.maskToolRecognizer.touchesEnded([tapTouch], with: tapEvent)
        check(quickTapCanvas.maskToolRecognizer.pendingBeginPoint == photoCenter &&
              quickTapCanvas.maskToolRecognizer.point == tapEndPoint,
              "quick tap retains pendingBeginPoint and end point when UIKit coalesces .began -> .ended")
        quickTapCanvas.handleMaskToolState(.ended)
        check(recordedEvents == ["begin", "end"] && beginPoints.count == 1 && endPoints.count == 1,
              "coalesced quick tap delivers both begin and end callbacks in order")
        check(quickTapCanvas.maskToolRecognizer.consumePendingBeginPoint() == nil,
              "pendingBeginPoint is cleared after coalesced quick tap")
        quickTapCanvas.maskToolRecognizer.reset()

        recordedEvents.removeAll()
        let dragTouch = SyntheticMaskTouch(location: photoCenter, phase: .began)
        let dragEvent = SyntheticMaskEvent(touches: [dragTouch])
        quickTapCanvas.maskToolRecognizer.touchesBegan([dragTouch], with: dragEvent)
        dragTouch.fixedLocation = CGPoint(x: photoCenter.x + 16, y: photoCenter.y)
        dragTouch.currentPhase = .moved
        quickTapCanvas.maskToolRecognizer.touchesMoved([dragTouch], with: dragEvent)
        check(quickTapCanvas.maskToolRecognizer.pendingBeginPoint == photoCenter,
              "drag past 5pt slop stages pendingBeginPoint at touch-down")
        quickTapCanvas.handleMaskToolState(.began)
        check(recordedEvents == ["begin"] && quickTapCanvas.maskToolRecognizer.pendingBeginPoint == nil,
              ".began consumes pendingBeginPoint and fires begin once")
        dragTouch.currentPhase = .ended
        quickTapCanvas.maskToolRecognizer.touchesEnded([dragTouch], with: dragEvent)
        quickTapCanvas.handleMaskToolState(.ended)
        check(recordedEvents == ["begin", "end"],
              "normal drag after .began does not duplicate begin on .ended")

        ObjectSelectTouchChecks.run(viewportImage: viewportImage)

        print("PASS: M4 gesture arbitrator, quick-tap coalescing, >=24pt handle hits, stroke decimation, async overlay, Stage-4 sampler & memory warning cleanup")
        let buffer = try model.processor.loadRasterBuffer(url: url).buffer
        model.sourceFile = .externallyManaged(url)
        model.draftBuffer = buffer
        model.updatePreview(settings: .default, includeHistogram: false)
        wait(model)
        guard model.previewImage != nil else {
            print("FAIL: retrying identical settings after unavailable input must produce a frame; duplicate failed request was suppressed")
            exit(1)
        }
        print("PASS: identical failed preview can retry without changing edit settings")
        var committed = RawSettings.default
        committed.geometrySettings.cropWidth = 0.75
        model.committedPreviewSettings = committed
        var draft = committed
        draft.geometrySettings.cropWidth = 1
        draft.exposure = 1
        model.updatePreview(settings: draft, includeHistogram: false)
        wait(model)
        check(model.basePreviewGeometry.cropWidth == 0.75)
        print("REFERENCE_RECT before=\(model.basePreviewImage!.size) after=\(model.previewImage!.size) buffer=\(buffer.width)x\(buffer.height)")
        check(model.basePreviewImage!.size.width == model.basePreviewImage!.size.height && model.previewImage!.size.width / model.previewImage!.size.height == 4.0 / 3.0,
                     "reference must keep committed crop while draft result is uncropped")
        let before = model.basePreviewImage!
        let neutral = try model.processor.processBuffer(buffer: buffer, settings: committed,
            previewLongEdge: 1280, lutURL: nil, viewportPreview: true)
        check(before.pngData() == model.processor.makeUIImage(from: neutral, orientation: .up)?.pngData(),
                     "reference pixels must be default neutral, not current exposure")
        check(model.baseHistogram == model.processor.computeRGBHistogram(from: neutral),
              "neutral RGB belongs to the actual committed crop/reference buffer")
        draft.exposure = 2
        model.histogram = model.processor.computeRGBHistogram(from: buffer)
        check(model.histogram != nil)
        model.updatePreview(settings: draft, includeHistogram: false, quality: .interactive)
        wait(model)
        check(model.basePreviewImage === before, "user exposure must reuse unchanged neutral")
        check(model.histogram == nil, "accepted no-statistics frame must not keep prior bins")
        check(model.baseHistogram != nil)
        model.committedPreviewSettings = draft
        model.updatePreview(settings: draft, includeHistogram: false, quality: .interactive)
        wait(model)
        guard model.basePreviewGeometry.cropWidth == 1 else {
            print("FAIL: committing an already-rendered draft must refresh neutral even when result request/settings are identical")
            exit(1)
        }
        committed = draft
        committed.lensCorrection = LensCorrectionSettings(distortion: true)
        model.committedPreviewSettings = committed
        model.updatePreview(settings: committed, includeHistogram: false)
        wait(model)
        check(model.basePreviewLens.distortion && model.comparisonReferenceKey?.lens.distortion == true)
        check(model.basePreviewImage !== before, "lens-only committed change must invalidate neutral")
        let key = model.comparisonReferenceKey!
        model.updatePreviewSize(256, settings: committed)
        wait(model)
        check(model.comparisonReferenceKey?.longEdge == 256 && model.comparisonReferenceKey != key)
        let statisticsDeadline = Date().addingTimeInterval(4)
        while model.histogram == nil && Date() < statisticsDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        for (histogram, image) in [(model.histogram, model.previewImage), (model.baseHistogram, model.basePreviewImage)] {
            check(histogram != nil && histogram?.width == image?.cgImage?.width && histogram?.height == image?.cgImage?.height,
                  "viewport resize binds neutral and after RGB to each actual displayed frame")
        }
        print("PASS: neutral pixels and key follow committed crop/lens/demand, not draft crop or user exposure; empty stats remain empty")
        var masked = committed
        masked.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "layer", components: [
            LocalMaskComponent(id: "brush", payload: .brush(LocalMaskBrush(strokes: [LocalMaskBrushStroke(points: [LocalMaskPoint(x: 0.2, y: 0.5)])])))
        ])])
        var renders = 0
        model.onPreviewRequest = { _, _ in renders += 1 }
        func paintStroke() {
            guard case .brush(var brush) = masked.localMaskSettings.layers[0].components[0].payload else { return }
            for step in 1...6 {
                brush.strokes[0].points.append(LocalMaskPoint(x: 0.2 + Double(step) * 0.05, y: 0.5))
                masked.localMaskSettings.layers[0].components[0].payload = .brush(brush)
                model.updatePreview(settings: masked, includeHistogram: false, quality: .interactive)
            }
            model.updatePreview(settings: masked)
            wait(model)
        }
        let unpainted = model.previewImage
        paintStroke()
        check(renders == 0 && model.previewImage === unpainted && model.currentPreviewSettings == masked,
              "painting a mask without adjustments never renders the photo again, got \(renders)")
        masked.localMaskSettings.layers[0].adjustments.exposureEv = 1
        model.updatePreview(settings: masked)
        wait(model)
        check(renders == 1 && !model.previewFailed && model.previewImage !== unpainted,
              "giving the painted mask an adjustment renders the photo")
        paintStroke()
        check(renders == 8 && model.acceptedPreviewRequest?.settings == masked, "painting an adjusted mask still updates the photo, got \(renders)")
        model.onPreviewRequest = nil
        print("PASS: painting renders the photo only when the mask changes it")
        let accepted = model.previewImage!
        model.sourceFile = nil
        model.draftBuffer = nil
        model.draftPreviewBuffer = nil
        var failed = committed; failed.exposure = 0.4
        model.editSaveState = .failed("fixture unsaved")
        model.updatePreview(settings: failed, includeHistogram: false)
        wait(model)
        check(model.previewFailed && model.previewImage === accepted)
        var exportRejected = false
        model.exportJPEG(settings: failed) { result in if case .failure = result { exportRejected = true } }
        check(exportRejected, "failed preview is not current/exact for export")
        model.sourceFile = .externallyManaged(url)
        model.draftBuffer = buffer
        model.retryPreview(settings: failed)
        wait(model)
        check(!model.previewFailed && model.previewImage !== accepted)
        check(model.editSaveState == .failed("fixture unsaved"), "preview success must not clear save error")
        let sourceKey = model.comparisonReferenceKey!
        model.invalidatePreviewRequests()
        model.sourceRevision = UUID()
        model.updatePreview(settings: failed, includeHistogram: false)
        wait(model)
        check(model.comparisonReferenceKey != sourceKey)
        print("PASS: failure keeps accepted pixels, blocks export, retries same candidate, preserves unsaved error, and source invalidates reference")
        if CommandLine.arguments.count > 2, !CommandLine.arguments[2].isEmpty {
            let raw = URL(fileURLWithPath: CommandLine.arguments[2])
            let rawStore = try EditPersistence(directory: out.appendingPathComponent("raw-edits"))
            let identity = try PhotoIdentity.fallback(for: raw)
            var edited = RawSettings.default
            edited.processing = .legacy
            edited.exposure = 1
            edited.whiteBalanceMode = .custom
            edited.temperature = 7800
            edited.tint = 20
            edited.hslSettings.set(.hue, channel: 0, value: 25)
            edited.geometrySettings.cropWidth = 0.85
            edited.lensCorrection = LensCorrectionSettings(distortion: true, tca: true)
            try rawStore.save(identity, state: PhotoEditState(settings: edited))
            let rawModel = RawEditorViewModel(editPersistence: rawStore)
            rawModel.importImage(from: .raw(raw), identity: identity)
            let deadline = Date().addingTimeInterval(35)
            while rawModel.isBusy && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
            check(rawModel.hasImage, "RAW import succeeds: \(rawModel.statusMessage ?? "nil")")
            let backingDeadline = Date().addingTimeInterval(15)
            while rawModel.detailBacking == nil && Date() < backingDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            check(rawModel.detailBacking != nil &&
                  max(rawModel.detailBacking!.pixelSize.width, rawModel.detailBacking!.pixelSize.height) <= CGFloat(rawModel.detailBackingMaxLongEdge) &&
                  rawModel.detailBacking!.fullNativeSize.width > 1280,
                  "RAW import pre-warms high-resolution detailBacking without clobbering 1280px previewImage")

            let regionA = PhotoDetailRequest(
                visibleRect: CGRect(x: 0.05, y: 0.05, width: 0.15, height: 0.18),
                overscanRect: CGRect(x: 0.03, y: 0.03, width: 0.19, height: 0.22),
                zoomScale: 1.0,
                baseScale: 0.21,
                maxOutputLongEdge: 2048
            )
            let expectedA = ViewportNative.pyramidTiles(
                visibleRect: regionA.visibleRect,
                fullNativeSize: rawModel.viewportNativeSize ?? .zero,
                zoomScale: regionA.zoomScale,
                baseScale: regionA.baseScale
            )
            check(!expectedA.isEmpty, "RAW import produces non-empty tile plan for region A")
            rawModel.updateDetailRequest(regionA)
            let detailDeadlineA = Date().addingTimeInterval(15)
            while !expectedA.allSatisfy({ rawModel.detailTileCache[$0.key] != nil }) &&
                    Date() < detailDeadlineA {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            check(rawModel.detailOverlay != nil &&
                  expectedA.allSatisfy({ rawModel.detailTileCache[$0.key] != nil }) &&
                  !rawModel.detailTiles.isEmpty,
                  "RAW import immediately supports viewport ROI tile rendering without needing preview resize")
            check(rawModel.detailOverlay?.cgImage != nil &&
                  expectedA.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage == nil }),
                  "Single-view edited RAW ROI skips redundant before renders")
            check((rawModel.detailOverlay?.pixelSize.width ?? 0) > 200 &&
                  (rawModel.detailOverlay?.fullNativeSize.width ?? 0) > 1280,
                  "RAW ROI overlay reports full native dimensions and high-res tile pixels")

            rawModel.setDetailNeedsBefore(true)
            let beforeDeadline = Date().addingTimeInterval(15)
            while (!expectedA.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage != nil }) ||
                   rawModel.detailBacking?.beforeCGImage == nil) &&
                    Date() < beforeDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            check(rawModel.detailBacking?.beforeCGImage != nil &&
                  expectedA.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage != nil }),
                  "Enabling comparison lazily populates beforeCGImage on backing and visible RAW tiles")

            let cachedAfterA = rawModel.detailTileCache.count
            let regionB = PhotoDetailRequest(
                visibleRect: CGRect(x: 0.65, y: 0.55, width: 0.15, height: 0.18),
                overscanRect: CGRect(x: 0.63, y: 0.53, width: 0.19, height: 0.22),
                zoomScale: 1.0,
                baseScale: 0.21,
                maxOutputLongEdge: 2048
            )
            let expectedB = ViewportNative.pyramidTiles(
                visibleRect: regionB.visibleRect,
                fullNativeSize: rawModel.viewportNativeSize ?? .zero,
                zoomScale: regionB.zoomScale,
                baseScale: regionB.baseScale
            )
            let preSlicedB = expectedB.allSatisfy({ rawModel.detailTileCache[$0.key] != nil })
            rawModel.updateDetailRequest(regionB)
            let detailDeadlineB = Date().addingTimeInterval(15)
            while !expectedB.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage != nil }) &&
                    Date() < detailDeadlineB {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            check((preSlicedB || rawModel.detailTileCache.count > cachedAfterA) &&
                  expectedA.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage != nil }) &&
                  expectedB.allSatisfy({ rawModel.detailTileCache[$0.key]?.beforeCGImage != nil }),
                  "panning to a second RAW region adds its tiles while retaining previously rendered tiles")
            rawModel.updateDetailRequest(regionA)
            check(rawModel.detailDebounceWorkItem == nil,
                  "panning back to a previously rendered RAW region hits the tile cache without re-rendering")
            rawModel.updateDetailRequest(nil)
            check(rawModel.detailOverlay == nil && rawModel.detailTiles.isEmpty &&
                  !rawModel.detailTileCache.isEmpty && rawModel.detailBacking != nil,
                  "zooming back to Fit clears active tiles while retaining cached RAW tiles and detailBacking")
            rawModel.updateDetailRequest(regionA)
            check(rawModel.detailDebounceWorkItem == nil && !rawModel.detailTiles.isEmpty,
                  "zooming back into a previously rendered RAW region hits the preserved tile cache synchronously")
            rawModel.updateDetailRequest(nil)
            print("PASS: real RAW post-import ROI tile pyramid caches and reuses visited regions")
            let rawZoom = rawModel.previewImage
            rawModel.updatePreviewSize(320, settings: edited)
            wait(rawModel)
            check(!rawModel.previewFailed && rawModel.basePreviewProcessing == .legacy && rawModel.basePreviewLens.distortion,
                  "RAW reference retains legacy processing and committed lens")
            check(rawModel.comparisonReferenceKey?.kind == .raw && rawModel.comparisonReferenceKey?.longEdge == 320)
            var neutral = RawSettings.default
            neutral.processing = .legacy
            neutral.geometrySettings = edited.geometrySettings
            neutral.lensCorrection = edited.lensCorrection
            let expected = try rawModel.processor.processRaw(url: raw, settings: neutral,
                previewLongEdge: 320, lutURL: nil, viewportPreview: true)
            check(rawModel.basePreviewImage?.pngData() == rawModel.processor.makeUIImage(from: expected.buffer, orientation: .up)?.pngData(),
                  "actual RAW neutral uses camera WB/default exposure, no user exposure/WB/HSL, same geometry/lens/processing/demand")
            check(rawModel.baseHistogram == rawModel.processor.computeRGBHistogram(from: expected.buffer),
                  "RAW neutral RGB counts match the shown reference at the requested preview dimensions")
            let rawFit = rawModel.previewImage
            rawModel.updatePreviewSize(1280, settings: edited)
            wait(rawModel)
            check(rawFit != nil && rawZoom != nil && rawZoom !== rawFit && rawModel.previewImage === rawZoom,
                  "first RAW zoom reuses a matching exact frame from import")
            rawModel.updatePreviewSize(320, settings: edited)
            wait(rawModel)
            check(rawModel.previewImage === rawFit, "RAW Fit reuses the completed frame")
            rawModel.updatePreviewSize(1280, settings: edited)
            wait(rawModel)
            check(rawModel.previewImage === rawZoom, "RAW zoom reuses the completed frame")
            print("PASS: RAW matched native pixel oracle; lens report=\(rawModel.lensInfo?.message ?? "none")")
            // “选择主体”和蒙版区域也排在渲染队列里：放大着改完参数，清晰图块都画完后队列必须空下来。
            rawModel.updateDetailRequest(regionA)
            edited.exposure = 0.75
            rawModel.updatePreview(settings: edited)
            wait(rawModel)
            let retileDeadline = Date().addingTimeInterval(20)
            while rawModel.detailBacking?.renderID != rawModel.acceptedPreviewFrameID && Date() < retileDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            check(rawModel.detailBacking?.renderID == rawModel.acceptedPreviewFrameID, "the zoomed RAW photo is sharp again after an edit")
            var queueIsFree = false
            rawModel.renderQueue.async { DispatchQueue.main.async { queueIsFree = true } }
            let queueDeadline = Date().addingTimeInterval(20)
            while !queueIsFree && Date() < queueDeadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
            check(queueIsFree, "the render queue is free again once every wanted RAW tile is rendered")
            print("PASS: the render queue is free again after editing a zoomed RAW photo")
        }
        if CommandLine.arguments.count > 3, !CommandLine.arguments[3].isEmpty {
            let url = URL(fileURLWithPath: CommandLine.arguments[3])
            let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("hdr-edits")))
            model.hasImage = true
            model.sourceKind = .raster
            model.sourceIsHDR = true
            model.sourceFile = .externallyManaged(url)
            var settings = RawSettings.default
            settings.hdr = HDRSettings()
            model.updatePreviewSize(320, settings: settings)
            wait(model)
            let fit = model.hdrPresentation
            check(fit != nil && max(fit!.width, fit!.height) == 320,
                  "HDR Fit produced a bounded pair: \(model.statusMessage ?? "none")")
            model.updatePreviewSize(704, settings: settings)
            wait(model)
            let zoom = model.hdrPresentation
            check(zoom != nil && max(zoom!.width, zoom!.height) == 704, "HDR zoom produced a larger pair")
            model.updatePreviewSize(320, settings: settings)
            wait(model)
            check(model.hdrPresentation === fit, "HDR Fit reuses the completed pair")
            model.updatePreviewSize(704, settings: settings)
            wait(model)
            check(model.hdrPresentation === zoom, "HDR zoom reuses the completed pair")
            let reference = model.hdrReference
            settings.hdr?.exposure = 0.5
            model.updatePreview(settings: settings)
            wait(model)
            check(reference != nil && model.hdrReference === reference && model.hdrPresentation !== zoom,
                  "HDR exposure regenerates edited pixels and reuses the unchanged reference")
            print("PASS: HDR viewport round trip and comparison reuse")

            let acceptedHDR = model.hdrPresentation
            let acceptedFrameID = model.acceptedPreviewFrameID
            let unreadable = out.appendingPathComponent("invalid-hdr.jpg")
            try Data("invalid image".utf8).write(to: unreadable)
            model.sourceFile = .externallyManaged(unreadable)
            var failingSettings = settings
            failingSettings.hdr?.exposure = 0.75
            model.updatePreview(settings: failingSettings)
            wait(model)
            check(model.previewFailed && model.statusHasDiagnostics && model.hdrPresentation === acceptedHDR,
                  "Failed HDR rendering retains the accepted pixels and exposes error diagnostics")
            guard let diagnosticData = try ErrorDiagnostics.app.reportData() else {
                check(false, "Failed HDR rendering records an exportable diagnostic")
                return
            }
            let report = try JSONSerialization.jsonObject(with: diagnosticData) as? [String: Any]
            let last = (report?["events"] as? [[String: Any]])?.last
            let context = last?["context"] as? [String: String]
            check(last?["stage"] as? String == "renderHDR" && context?["mode"] == "hdr" && context?["longEdge"] == "704",
                  "The exported diagnostic includes the HDR stage and viewport demand")
            model.sourceFile = .externallyManaged(url)
            model.updatePreview(settings: settings)
            wait(model)
            check(!model.previewFailed && model.acceptedPreviewFrameID != acceptedFrameID && model.hdrReference === reference,
                  "HDR retry accepts a preview and reuses the still-valid reference")
            print("PASS: HDR preview failure retains pixels, exports diagnostics and preserves comparison reuse on retry")

            let source = model.hdrPresentation!.image
            let limit = model.viewportPreviewLimit
            let sourceEdge = max(source.nativeWidth, source.nativeHeight)
            var straighten = GeometrySettings()
            straighten.straightenDegrees = 15.1
            checkHDRGeometryViewport(model, geometry: straighten, name: "straighten 15.1°")

            let fraction = min(0.5, Double(limit) * 0.75 / Double(sourceEdge))
            var crop = GeometrySettings()
            crop.cropX = (1 - fraction) / 2; crop.cropY = crop.cropX
            crop.cropWidth = fraction; crop.cropHeight = fraction
            crop.quarterTurns = 1
            let viewportScale = CGFloat(limit) / (3 * CGFloat(sourceEdge))
            let viewport = CGSize(width: (CGFloat(source.nativeHeight) * viewportScale).rounded(.up),
                                  height: (CGFloat(source.nativeWidth) * viewportScale).rounded(.up))
            checkHDRGeometryViewport(model, geometry: crop, name: "small crop and rotation 90°", viewportSize: viewport)
        } else {
            print("SKIP: HDR viewport checks require an HDR input via RAWLAB_TEST_HDR")
        }

        try runIOSNativeFocusPointTests(out: out)
        try runRasterWhiteBalanceBeforeAfterChecks(out: out)
        let rawFixture = (CommandLine.arguments.count > 2 && !CommandLine.arguments[2].isEmpty)
            ? URL(fileURLWithPath: CommandLine.arguments[2]) : nil
        try ImageMaskRenderChecks.run(out: out, raw: rawFixture)
        try ImageMaskRenderChecks.runShortOfMemory(out: out, raw: URL(fileURLWithPath: CommandLine.arguments[4]))
        try LargeRawOpenChecks.run(out: out, bayer: URL(fileURLWithPath: CommandLine.arguments[4]))
        try runProgressiveRawOpenTests(raw: rawFixture, out: out)
    }

    private struct SynthIFDEntry {
        let tag: UInt16
        let type: UInt16
        let count: UInt32
        let payload: [UInt8]
        let isAbsoluteOffset: Bool
        let directValue: UInt32
    }

    private static func appendU16(_ out: inout Data, _ v: UInt16) {
        out.append(UInt8(v & 0xff))
        out.append(UInt8((v >> 8) & 0xff))
    }

    private static func appendU32(_ out: inout Data, _ v: UInt32) {
        out.append(UInt8(v & 0xff))
        out.append(UInt8((v >> 8) & 0xff))
        out.append(UInt8((v >> 16) & 0xff))
        out.append(UInt8((v >> 24) & 0xff))
    }

    private static func u16Bytes(_ vals: [UInt16]) -> [UInt8] {
        var out: [UInt8] = []
        for v in vals {
            out.append(UInt8(v & 0xff))
            out.append(UInt8((v >> 8) & 0xff))
        }
        return out
    }

    private static func writeSynthIFD(_ buf: inout Data, entries: [SynthIFDEntry]) -> UInt32 {
        let sorted = entries.sorted { $0.tag < $1.tag }
        var values: [UInt32] = Array(repeating: 0, count: sorted.count)
        for (i, e) in sorted.enumerated() {
            if e.isAbsoluteOffset || e.payload.isEmpty {
                values[i] = e.directValue
            } else if e.payload.count <= 4 {
                var packed: UInt32 = 0
                for (b, byte) in e.payload.enumerated() {
                    packed |= UInt32(byte) << (8 * b)
                }
                values[i] = packed
            } else {
                if buf.count % 2 != 0 { buf.append(0) }
                let off = UInt32(buf.count)
                buf.append(contentsOf: e.payload)
                values[i] = off
            }
        }
        if buf.count % 2 != 0 { buf.append(0) }
        let ifdOff = UInt32(buf.count)
        appendU16(&buf, UInt16(sorted.count))
        for (i, e) in sorted.enumerated() {
            appendU16(&buf, e.tag)
            appendU16(&buf, e.type)
            appendU32(&buf, e.count)
            appendU32(&buf, values[i])
        }
        appendU32(&buf, 0)
        return ifdOff
    }

    private static func makeSyntheticDNG(
        make: String,
        model: String,
        width: UInt32,
        height: UInt32,
        subjectArea: [UInt16]? = nil,
        sonyManualFocusWithLocation: Bool = false
    ) -> Data {
        var buf = Data([0x49, 0x49, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00])
        let stripSize = Int(width * height)
        let stripOff = UInt32(buf.count)
        buf.append(Data(repeating: 0x40, count: max(64, stripSize)))
        buf.append(Data(repeating: 0, count: 32))

        var exifEntries: [SynthIFDEntry] = []
        if let subjectArea {
            exifEntries.append(SynthIFDEntry(
                tag: 0x9214,
                type: 3,
                count: UInt32(subjectArea.count),
                payload: u16Bytes(subjectArea),
                isAbsoluteOffset: false,
                directValue: 0
            ))
        }
        if sonyManualFocusWithLocation {
            let mnStart = UInt32(buf.count)
            let header: [UInt8] = Array("SONY DSC ".utf8) + [0, 0, 0]
            var mnBlob = Data(header)
            let locRelOff = mnStart + UInt32(header.count) + 2 + 2 * 12 + 4
            appendU16(&mnBlob, 2)
            appendU16(&mnBlob, 0x201b)
            appendU16(&mnBlob, 1)
            appendU32(&mnBlob, 1)
            appendU32(&mnBlob, 0)
            appendU16(&mnBlob, 0x2027)
            appendU16(&mnBlob, 3)
            appendU32(&mnBlob, 4)
            appendU32(&mnBlob, locRelOff)
            appendU32(&mnBlob, 0)
            mnBlob.append(contentsOf: u16Bytes([UInt16(width), UInt16(height), UInt16(width / 2), UInt16(height / 2)]))
            buf.append(mnBlob)
            exifEntries.append(SynthIFDEntry(
                tag: 0x927c,
                type: 7,
                count: UInt32(mnBlob.count),
                payload: [],
                isAbsoluteOffset: true,
                directValue: mnStart
            ))
        }

        let exifIfdOff = exifEntries.isEmpty ? 0 : writeSynthIFD(&buf, entries: exifEntries)
        var ifd0: [SynthIFDEntry] = [
            SynthIFDEntry(tag: 256, type: 4, count: 1, payload: [], isAbsoluteOffset: false, directValue: width),
            SynthIFDEntry(tag: 257, type: 4, count: 1, payload: [], isAbsoluteOffset: false, directValue: height),
            SynthIFDEntry(tag: 258, type: 3, count: 1, payload: u16Bytes([8]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 259, type: 3, count: 1, payload: u16Bytes([1]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 262, type: 3, count: 1, payload: u16Bytes([34892]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 271, type: 2, count: UInt32(make.utf8.count + 1), payload: Array(make.utf8) + [0], isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 272, type: 2, count: UInt32(model.utf8.count + 1), payload: Array(model.utf8) + [0], isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 273, type: 4, count: 1, payload: [], isAbsoluteOffset: true, directValue: stripOff),
            SynthIFDEntry(tag: 274, type: 3, count: 1, payload: u16Bytes([1]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 277, type: 3, count: 1, payload: u16Bytes([1]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 278, type: 4, count: 1, payload: [], isAbsoluteOffset: false, directValue: height),
            SynthIFDEntry(tag: 279, type: 4, count: 1, payload: [], isAbsoluteOffset: false, directValue: UInt32(max(64, stripSize))),
            SynthIFDEntry(tag: 284, type: 3, count: 1, payload: u16Bytes([1]), isAbsoluteOffset: false, directValue: 0),
            SynthIFDEntry(tag: 50706, type: 1, count: 4, payload: [1, 4, 0, 0], isAbsoluteOffset: false, directValue: 0),
        ]
        if exifIfdOff != 0 {
            ifd0.append(SynthIFDEntry(tag: 0x8769, type: 13, count: 1, payload: [], isAbsoluteOffset: true, directValue: exifIfdOff))
        }
        let ifd0Off = writeSynthIFD(&buf, entries: ifd0)
        buf[4] = UInt8(ifd0Off & 0xff)
        buf[5] = UInt8((ifd0Off >> 8) & 0xff)
        buf[6] = UInt8((ifd0Off >> 16) & 0xff)
        buf[7] = UInt8((ifd0Off >> 24) & 0xff)
        return buf
    }

    @MainActor
    static func runIOSNativeFocusPointTests(out: URL) throws {
        let root = out.appendingPathComponent("ios-focus-point-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let afDngURL = root.appendingPathComponent("af_subject_area.dng")
        try makeSyntheticDNG(
            make: "Apple",
            model: "TestCam",
            width: 400,
            height: 300,
            subjectArea: [100, 150, 40, 30]
        ).write(to: afDngURL)

        let afInfo = FocusPointNative.inspect(url: afDngURL)
        check(afInfo.available && afInfo.status == .available && afInfo.source == .exifSubjectArea && afInfo.hasBox,
              "iOS native SubjectArea DNG reports available AF box")
        check(abs(afInfo.normX - (100.5 / 400.0)) < 1e-6 && abs(afInfo.normY - (150.5 / 300.0)) < 1e-6,
              "iOS native SubjectArea normalized center matches (x+0.5)/W, (y+0.5)/H")

        let mfDngURL = root.appendingPathComponent("sony_mf.dng")
        try makeSyntheticDNG(
            make: "SONY",
            model: "ILCE-7M4",
            width: 400,
            height: 300,
            sonyManualFocusWithLocation: true
        ).write(to: mfDngURL)
        let mfInfo = FocusPointNative.inspect(url: mfDngURL)
        check(!mfInfo.available && mfInfo.status == .manualFocus && mfInfo.focusMode == .manual,
              "iOS native Sony MF rejects FocusLocation honestly as manual_focus")

        let pngURL = out.appendingPathComponent("source.png")
        let pngInfo = FocusPointNative.inspect(url: pngURL)
        check(!pngInfo.available && pngInfo.status == .notRaw,
              "iOS native PNG reports honest not_raw status")

        let rotatedCrop = GeometrySettings(cropX: 0.1, cropY: 0.1, cropWidth: 0.8, cropHeight: 0.8, quarterTurns: 1)
        let rotProj = FocusPointNative.project(info: afInfo, geometry: rotatedCrop)
        let expectedRot = GeometryCoordinateMapper.sourceNormToOutputNorm(
            CGPoint(x: afInfo.normX, y: afInfo.normY),
            sourceSize: CGSize(width: afInfo.orientedSourceWidth, height: afInfo.orientedSourceHeight),
            geometry: rotatedCrop
        )
        check(rotProj?.visible == true && expectedRot != nil &&
              abs((rotProj?.normX ?? 0) - (expectedRot?.x ?? 0)) < 1e-4 &&
              abs((rotProj?.normY ?? 0) - (expectedRot?.y ?? 0)) < 1e-4,
              "iOS native rotated + cropped focus point projection matches GeometryCoordinateMapper")

        let outsideCrop = GeometrySettings(cropX: 0.7, cropY: 0.7, cropWidth: 0.25, cropHeight: 0.25)
        let outsideProj = FocusPointNative.project(info: afInfo, geometry: outsideCrop)
        check(outsideProj?.visible == false, "iOS native projection outside crop sets visible=false")

        let vm = RawEditorViewModel(editPersistence: try EditPersistence(directory: root.appendingPathComponent("fp-edits")))
        vm.sourceFile = .externallyManaged(afDngURL)
        let vmProj = vm.projectFocusPoint(afInfo, geometry: rotatedCrop)
        check(vmProj?.visible == true && abs((vmProj?.normX ?? 0) - (rotProj?.normX ?? 0)) < 1e-6,
              "RawEditorViewModel.projectFocusPoint matches FocusPointNative projection")
        print("PASS: iOS native FocusPointNative extraction, MF rejection, and geometry projection parity")
    }

    @MainActor
    static func runProgressiveRawOpenTests(raw: URL?, out: URL) throws {
        var cropped = RawSettings.default
        cropped.geometrySettings.cropWidth = 0.8
        var hdrSettings = RawSettings.default
        hdrSettings.hdr = HDRSettings()
        check(RawEditorViewModel.shouldUseProgressiveRawOpen(sourceKind: .raw, isX3f: false, settings: .default),
              "identity SDR Bayer RAW enables progressive two-stage open")
        check(!RawEditorViewModel.shouldUseProgressiveRawOpen(sourceKind: .raster, isX3f: false, settings: .default),
              "raster skips progressive RAW open")
        check(!RawEditorViewModel.shouldUseProgressiveRawOpen(sourceKind: .raw, isX3f: true, settings: .default),
              "X3F skips progressive Bayer open")
        check(!RawEditorViewModel.shouldUseProgressiveRawOpen(sourceKind: .raw, isX3f: false, settings: cropped),
              "cropped RAW skips progressive Stage 1")
        check(!RawEditorViewModel.shouldUseProgressiveRawOpen(sourceKind: .raw, isX3f: false, settings: hdrSettings),
              "HDR editing skips SDR progressive Stage 1")

        let neutral = RawEditorViewModel.neutralComparisonSettings(for: .default)
        check(!Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: .default, neutral: neutral),
              "default camera-WB RAW shares neutral rawCache")
        let autoDefault = CaptureSharpeningDefaults.factoryDefault.initialSettings
        var freshAuto = RawSettings.default
        freshAuto.captureSharpening = autoDefault
        let autoNeutral = RawEditorViewModel.neutralComparisonSettings(for: freshAuto, baseline: autoDefault)
        check(autoNeutral == freshAuto && !Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: freshAuto, neutral: autoNeutral),
              "Auto Capture Sharpening baseline matches newly opened RAW and shares neutral rawCache")
        var editedCS = freshAuto
        editedCS.captureSharpening.radiusMode = .manual
        editedCS.captureSharpening.radius = 1.30
        check(editedCS != autoNeutral && Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: editedCS, neutral: autoNeutral),
              "edited Capture Sharpening differs from baseline neutral rawCache")
        var customWB = RawSettings.default
        customWB.whiteBalanceMode = .custom
        customWB.temperature = 6800
        check(Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: customWB, neutral: neutral),
              "custom WB RAW differs from neutral rawCache")
        var sensorExp = RawSettings.default
        sensorExp.exposureMode = .sensor
        check(Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: sensorExp, neutral: neutral),
              "non-default exposure mode differs from neutral rawCache")
        var aiRaw = RawSettings.default
        aiRaw.aiDenoiseEnabled = true
        check(Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: aiRaw, neutral: neutral),
              "AI denoise differs from neutral rawCache")
        check(!Sony2FujiProcessor.rawCacheDiffersFromNeutral(settings: hdrSettings, neutral: neutral),
              "HDR mode does not flag SDR rawCache mismatch")

        guard let raw else {
            print("PASS: iOS progressive RAW open policy checks (no RAW fixture passed)")
            return
        }
        let storeDir = out.appendingPathComponent("progressive-raw-edits-\(UUID().uuidString)")
        let store = try EditPersistence(directory: storeDir)
        let editedID = PhotoIdentity(resourceIdentifier: "progressive-edited-\(UUID().uuidString)")
        var edited = RawSettings.default
        edited.exposure = 0.45
        edited.contrast = 1.15
        edited.whiteBalanceMode = .custom
        edited.temperature = 6800
        edited.tint = 8
        try store.save(editedID, state: PhotoEditState(settings: edited))

        let model = RawEditorViewModel(editPersistence: store)
        var stage1Captured = false
        var stage1HadPreview = false
        var stage1WasRenderingStage2 = false
        var stage1SkippedLens = false
        var stage1SkippedNeutral = false
        model.importImage(from: .raw(raw), identity: editedID, onImported: {
            stage1Captured = true
            stage1HadPreview = model.hasImage && !model.isBusy && model.previewImage != nil
            stage1WasRenderingStage2 = model.previewRendering && !model.previewFailed
            stage1SkippedLens = model.lensInfo == nil
            stage1SkippedNeutral = model.basePreviewImage == nil
        })
        let stage1Deadline = Date().addingTimeInterval(25)
        while !stage1Captured && Date() < stage1Deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(stage1Captured && stage1HadPreview,
              "progressive RAW open delivers Stage 1 preview immediately without blocking UI")
        check(stage1WasRenderingStage2 && stage1SkippedLens && stage1SkippedNeutral,
              "Stage 1 skips lens/neutral work and immediately queues silent Stage 2 upgrade")
        let stage2Deadline = Date().addingTimeInterval(35)
        while model.previewRendering && Date() < stage2Deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(!model.previewFailed && model.previewImage != nil && model.basePreviewImage != nil &&
              model.comparisonReferenceKey != nil && model.histogram != nil && model.baseHistogram != nil &&
              model.lensInfo != nil,
              "Stage 2 silently upgrades edited RAW with exact pixels, neutral comparison, histograms, and lens info")

        let defaultID = PhotoIdentity(resourceIdentifier: "progressive-default-\(UUID().uuidString)")
        let defaultModel = RawEditorViewModel(editPersistence: store)
        var defaultImported = false
        defaultModel.importImage(from: .raw(raw), identity: defaultID, onImported: { defaultImported = true })
        let defDeadline = Date().addingTimeInterval(35)
        while (!defaultImported || defaultModel.previewRendering) && Date() < defDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(!defaultModel.previewFailed && defaultModel.previewImage != nil && defaultModel.basePreviewImage != nil &&
              defaultModel.comparisonReferenceKey != nil && defaultModel.histogram != nil &&
              defaultModel.baseHistogram != nil && defaultModel.lensInfo != nil,
              "unedited RAW progressive open reuses exact frame for neutral comparison without dropping histograms or lens info")
        print("PASS: iOS progressive two-stage RAW open (edited + unedited) verified on real RAW")
    }

    @MainActor
    static func runRasterWhiteBalanceBeforeAfterChecks(out: URL) throws {
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        let rasterImg = UIGraphicsImageRenderer(size: CGSize(width: 1280, height: 960), format: format).image { ctx in
            UIColor(red: 0.55, green: 0.52, blue: 0.48, alpha: 1).setFill()
            ctx.fill(CGRect(x: 0, y: 0, width: 1280, height: 960))
        }
        let rasterURL = out.appendingPathComponent("raster-wb-compare.png")
        try rasterImg.pngData()!.write(to: rasterURL)

        func meanRGB(_ cg: CGImage) -> (r: Double, g: Double, b: Double) {
            let w = cg.width, h = cg.height
            var buf = [UInt8](repeating: 0, count: w * h * 4)
            let ctx = CGContext(data: &buf, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                                space: CGColorSpaceCreateDeviceRGB(),
                                bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
            ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h))
            var r = 0.0, g = 0.0, b = 0.0
            for i in stride(from: 0, to: buf.count, by: 4) {
                r += Double(buf[i]); g += Double(buf[i + 1]); b += Double(buf[i + 2])
            }
            let n = Double(w * h)
            return (r / n, g / n, b / n)
        }

        let store = try EditPersistence(directory: out.appendingPathComponent("raster-wb-compare-edits"))
        let vm = RawEditorViewModel(editPersistence: store)
        var imported = false
        vm.importImage(from: .raster(rasterURL), identity: PhotoIdentity(resourceIdentifier: "raster-wb-compare"), onImported: { imported = true })
        let importDeadline = Date().addingTimeInterval(15)
        while (!imported || vm.previewRendering) && Date() < importDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(imported && !vm.previewFailed, "raster WB compare fixture imported")

        var wbOnly = RawSettings.default
        wbOnly.exposureMode = .sensor
        wbOnly.whiteBalanceMode = .camera
        wbOnly.temperature = 4000
        wbOnly.tint = 18
        vm.updatePreview(settings: wbOnly, includeHistogram: false)
        wait(vm)
        check(!vm.previewFailed && vm.previewImage != nil && vm.basePreviewImage != nil,
              "raster WB-only edit rendered preview and neutral reference")

        let req = PhotoDetailRequest(
            visibleRect: CGRect(x: 0.1, y: 0.1, width: 0.3, height: 0.3),
            overscanRect: CGRect(x: 0.05, y: 0.05, width: 0.4, height: 0.4),
            zoomScale: 2.0,
            baseScale: 0.5,
            maxOutputLongEdge: 1024
        )
        vm.setDetailNeedsBefore(true)
        vm.updateDetailRequest(req)
        let detailDeadline = Date().addingTimeInterval(15)
        while (vm.detailTiles.isEmpty || vm.detailTiles.contains(where: { $0.beforeCGImage == nil })) && Date() < detailDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        guard let tile = vm.detailTiles.first(where: { $0.cgImage != nil && $0.beforeCGImage != nil }),
              let afterCG = tile.cgImage, let beforeCG = tile.beforeCGImage else {
            check(false, "raster WB-only compare must produce detail tile with both before and after images")
            return
        }
        check(beforeCG !== afterCG,
              "raster photo with only white balance edit must NOT reuse After as Before")
        let afterRGB = meanRGB(afterCG), beforeRGB = meanRGB(beforeCG)
        // 只判断前后像素有明显差异，不依赖具体处理版本的色温曲线。
        let rgbDelta = abs(afterRGB.r - beforeRGB.r) + abs(afterRGB.g - beforeRGB.g) + abs(afterRGB.b - beforeRGB.b)
        check(rgbDelta > 15,
              "raster WB-only Before/After detail tile pixels must differ: before=\(beforeRGB) after=\(afterRGB)")

        // Unedited raster photo still reuses After as Before.
        var unedited = RawSettings.default
        unedited.exposureMode = .sensor
        vm.updatePreview(settings: unedited, includeHistogram: false)
        wait(vm)
        vm.updateDetailRequest(req)
        let uneditedDeadline = Date().addingTimeInterval(15)
        while (vm.detailTiles.isEmpty || vm.detailTiles.contains(where: { $0.beforeCGImage == nil })) && Date() < uneditedDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        guard let neutralTile = vm.detailTiles.first(where: { $0.cgImage != nil && $0.beforeCGImage != nil }) else {
            check(false, "unedited raster compare must produce detail tile")
            return
        }
        check(neutralTile.beforeCGImage === neutralTile.cgImage,
              "truly unedited raster photo still reuses After as Before")
        print("PASS: iOS raster WB-only Before/After detail tiles differ while unedited raster still reuses After as Before")
    }
}
