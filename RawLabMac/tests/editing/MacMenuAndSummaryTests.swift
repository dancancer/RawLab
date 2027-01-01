import RawLabKit
import AppKit
import Combine
import SwiftUI

@main
struct MacMenuAndSummaryTests {
    static var count = 0

    static func check(_ condition: @autoclosure () -> Bool, _ message: String) {
        guard condition() else {
            fputs("FAIL: \(message)\n", stderr)
            exit(1)
        }
        count += 1
        print("PASS: \(message)")
    }

    @MainActor
    static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)

        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-menu-tests-\(UUID().uuidString)")
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("looks"),
            editDirectory: root.appendingPathComponent("edits"),
            batchDirectory: root.appendingPathComponent("batch"),
            presetDirectory: root.appendingPathComponent("presets")
        )
        let fileMenu = FileMenuCommands(model: model, openBatchSelection: {}, openBatchExport: {})
        _ = fileMenu.body
        check(FileMenuCommands.primaryExportFormat(isHDREditing: false) == .jpeg,
              "SDR file menu routes Cmd+Shift+E to standard JPEG")
        check(FileMenuCommands.primaryExportFormat(isHDREditing: true) == .hdrJPEG,
              "HDR file menu routes Cmd+Shift+E to HDR JPEG")

        var changeNotifications = 0
        withObservationTracking {
            _ = model.settings.isHDREditing
        } onChange: {
            changeNotifications += 1
        }
        model.settings.hdr = HDRSettings()
        check(changeNotifications > 0 && FileMenuCommands.primaryExportFormat(isHDREditing: model.settings.isHDREditing) == .hdrJPEG,
              "Enabling HDR notifies FileMenuCommands observer to update export menu items")
        let countAfterEnable = changeNotifications
        withObservationTracking {
            _ = model.settings.isHDREditing
        } onChange: {
            changeNotifications += 1
        }
        model.settings.hdr = nil
        check(changeNotifications > countAfterEnable && FileMenuCommands.primaryExportFormat(isHDREditing: model.settings.isHDREditing) == .jpeg,
              "Disabling HDR notifies FileMenuCommands observer to restore SDR export menu items")

        let viewState = MacViewCommandState()
        _ = ViewCommands(model: model, commands: viewState).body
        let adjustmentCommands = AdjustmentCommands(model: model, commands: viewState)
        _ = adjustmentCommands.body
        check(!viewState.editorWindowActive, "View and Adjustment commands start inactive before editor window attaches")

        let editorWindow = NSWindow(
            contentRect: NSRect(x: -1000, y: -1000, width: 640, height: 480),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        editorWindow.isReleasedWhenClosed = false
        let batchWindow = NSWindow(
            contentRect: NSRect(x: -1000, y: -1000, width: 480, height: 360),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        batchWindow.isReleasedWhenClosed = false
        let sheetWindow = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 240, height: 140),
            styleMask: [.titled],
            backing: .buffered,
            defer: false
        )
        sheetWindow.isReleasedWhenClosed = false
        defer {
            editorWindow.contentView = nil
            editorWindow.close()
            batchWindow.close()
            sheetWindow.close()
        }

        var trackedWindow: NSWindow?
        let guardHost = MacGeometryWindowGuard(model: model) { trackedWindow = $0 }
        let guardView = MacGeometryWindowGuard.GuardView(model: model)
        guardView.onWindowChange = guardHost.onWindowChange
        editorWindow.contentView = NSView(frame: editorWindow.contentLayoutRect)
        editorWindow.contentView?.addSubview(guardView)
        check(trackedWindow === editorWindow, "Window guard reports editor NSWindow attachment")

        viewState.attachEditorWindow(trackedWindow)
        viewState.refreshEditorWindowActive(keyWindow: editorWindow)
        check(viewState.editorWindowActive, "View commands become active when editor NSWindow is key without a sheet")

        var invoked = 0
        viewState.canZoom = true
        viewState.zoomIn = { invoked += 1 }
        viewState.performIfActive(viewState.canZoom, keyWindow: editorWindow, action: viewState.zoomIn)
        check(invoked == 1, "View commands execute when editor NSWindow is key")

        viewState.performIfActive(viewState.canZoom, keyWindow: batchWindow, action: viewState.zoomIn)
        adjustmentCommands.perform(undo: true, keyWindow: batchWindow)
        check(invoked == 1 && !viewState.editorWindowActive,
              "Secondary NSWindow (Settings/About/Batch Selection/Export) deactivates and blocks editor view and adjustment commands")
        check(!MacViewCommandState.isEditorWindowActive(editorWindow: editorWindow, keyWindow: batchWindow),
              "Window identity check rejects non-panel secondary windows")

        editorWindow.orderBack(nil)
        editorWindow.beginSheet(sheetWindow)
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(!MacViewCommandState.isEditorWindowActive(editorWindow: editorWindow, keyWindow: editorWindow),
              "Attached sheet blocks editor view commands even if keyWindow refers to the editor")
        viewState.performIfActive(viewState.canZoom, keyWindow: editorWindow, action: viewState.zoomIn)
        check(invoked == 1 && !viewState.editorWindowActive,
              "Sheet presentation sets editorWindowActive to false and blocks view command invocation")
        editorWindow.endSheet(sheetWindow)
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        viewState.performIfActive(viewState.canZoom, keyWindow: editorWindow, action: viewState.zoomIn)
        check(invoked == 2 && viewState.editorWindowActive,
              "Ending sheet restores editor view command execution")

        MacGeometryWindowGuard.dismantleNSView(guardView, coordinator: ())
        check(trackedWindow == nil, "Window guard clears tracked window on dismantle")

        var sdr = Adjustments()
        sdr.exposure = 1.25
        sdr.temperature = 6100
        sdr.tint = 8
        check(MacBatchSettingsSummaryView.showsSDRBaselineHeaders(for: sdr, omitTopSummaryFields: false),
              "Full summary renders SDR exposure-baseline and WB headers")
        check(!MacBatchSettingsSummaryView.showsSDRBaselineHeaders(for: sdr, omitTopSummaryFields: true),
              "Deduplicated Batch Export disclosure omits repeated SDR baseline and WB headers")
        let fullParams = MacBatchSettingsSummaryView.summaryParameters(for: sdr, omitTopSummaryFields: false)
        let dedupParams = MacBatchSettingsSummaryView.summaryParameters(for: sdr, omitTopSummaryFields: true)
        check(fullParams.contains(.exposure) && fullParams.contains(.toneCurve),
              "Full SDR summary includes exposure and legacy scalar tone curve when curve mode is legacy")
        check(!dedupParams.contains(.exposure) && dedupParams.contains(.temperature) && dedupParams.contains(.highlights) && dedupParams.contains(.toneCurve),
              "Deduplicated Batch Export disclosure omits repeated exposure row while keeping remaining adjustments")

        var customCurveSDR = sdr
        customCurveSDR.curveSettings = .identity
        let fullCustomParams = MacBatchSettingsSummaryView.summaryParameters(for: customCurveSDR, omitTopSummaryFields: false)
        let dedupCustomParams = MacBatchSettingsSummaryView.summaryParameters(for: customCurveSDR, omitTopSummaryFields: true)
        check(fullCustomParams.contains(.exposure) && !fullCustomParams.contains(.toneCurve) &&
              !dedupCustomParams.contains(.exposure) && !dedupCustomParams.contains(.toneCurve),
              "Custom/parametric curve hides legacy scalar tone curve while Batch Export disclosure still deduplicates exposure")

        var hdr = Adjustments()
        hdr.hdr = HDRSettings()
        check(!MacBatchSettingsSummaryView.showsSDRBaselineHeaders(for: hdr, omitTopSummaryFields: true) &&
              MacBatchSettingsSummaryView.summaryParameters(for: hdr, omitTopSummaryFields: true).contains(.exposure),
              "HDR summary retains HDR exposure parameter regardless of omitTopSummaryFields")

        var rasterV5 = Adjustments()
        rasterV5.processing = .v5
        rasterV5.whiteBalanceMode = .asShot
        rasterV5.temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)
        rasterV5.tint = 12.4
        check(MacBatchSettingsSummaryView.displayValue(for: .temperature, settings: rasterV5, isRaw: false, perPhotoAdaptive: true) == "+37" &&
              MacBatchSettingsSummaryView.displayValue(for: .tint, settings: rasterV5, isRaw: false, perPhotoAdaptive: true) == "+12.4",
              "Mac batch summary formats v5 ordinary photo WB as -100..100 and 1-decimal tint even in single-source mode")
        rasterV5.tint = 130
        check(MacBatchSettingsSummaryView.displayValue(for: .tint, settings: rasterV5, isRaw: false, perPhotoAdaptive: false) == "+100",
              "Mac batch summary clamps out-of-range v5 ordinary photo tint to +100")
        var rasterV4 = Adjustments()
        rasterV4.processing = .v4
        rasterV4.whiteBalanceMode = .asShot
        rasterV4.temperature = 7200
        rasterV4.tint = -12
        check(MacBatchSettingsSummaryView.displayValue(for: .temperature, settings: rasterV4, isRaw: false, perPhotoAdaptive: true) == "7200 K" &&
              MacBatchSettingsSummaryView.displayValue(for: .tint, settings: rasterV4, isRaw: false, perPhotoAdaptive: true) == "-12",
              "Mac batch summary displays actual Kelvin/tint for v4 ordinary photos instead of Per Photo")
        var rawV5 = Adjustments()
        rawV5.processing = .v5
        rawV5.whiteBalanceMode = .asShot
        check(MacBatchSettingsSummaryView.displayValue(for: .temperature, settings: rawV5, isRaw: true, perPhotoAdaptive: true) == L10n.text("按每张照片"),
              "Mac batch summary preserves Per Photo adaptive WB for RAW as-shot sources")

        var localSource = Adjustments()
        localSource.exposure = 0.5
        localSource.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "l1", name: "Layer 1", components: [
                LocalMaskComponent(id: "c1", payload: .linear(LocalMaskLinear(start: .init(x: 0.2, y: 0.2), end: .init(x: 0.8, y: 0.8), feather: 50)))
            ], adjustments: LocalMaskAdjustments(exposureEv: 0.5))
        ])
        localSource.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "s1", radius: 0.02, target: .init(x: 0.4, y: 0.4))
        ])
        check(!AdjustmentTransferScope.all().includeMasks && !AdjustmentTransferScope.all().includeHeal &&
              !AdjustmentTransferScope.all().includeCaptureSharpening &&
              !AdjustmentTransferScope.modified().includeMasks && !AdjustmentTransferScope.modified().includeHeal &&
              !AdjustmentTransferScope.modified().includeCaptureSharpening &&
              !AdjustmentTransferScope.custom([.exposure]).includeMasks && !AdjustmentTransferScope.custom([.exposure]).includeHeal &&
              !AdjustmentTransferScope.custom([.exposure]).includeCaptureSharpening,
              "AdjustmentTransferScope defaults keep includeMasks, includeHeal, and includeCaptureSharpening unchecked")
        let transferSnapshot = PhotoEditState(settings: localSource, filmID: "")
        let transferContext = AdjustmentTransferContext(identifier: "a.png", isRaw: false).withMacCapabilities()
        let defaultPayload = try! AdjustmentTransfer.capture(
            scope: .all(),
            snapshot: transferSnapshot,
            context: transferContext
        )
        check(defaultPayload.localMasks == nil && defaultPayload.spotHeal == nil,
              "Default .all scope excludes localMasks and spotHeal")
        let explicitPayload = try! AdjustmentTransfer.capture(
            scope: .custom([AdjustmentTransferField.exposure], includeMasks: true, includeHeal: true),
            snapshot: transferSnapshot,
            context: transferContext
        )
        let explicitSummary = AdjustmentTransferSummary(payload: explicitPayload)
        check(explicitSummary.includesLocalMasks && explicitSummary.includesSpotHeal && explicitSummary.count == 3,
              "Explicit includeMasks/includeHeal updates AdjustmentTransferSummary counts and descriptions")

        let geom = GeometrySettings(cropX: 0.1, cropY: 0.1, cropWidth: 0.75, cropHeight: 0.8, straightenDegrees: 7.5)
        let srcSize = CGSize(width: 4000, height: 3000)
        let imageRect = CGRect(x: 50, y: 40, width: 750, height: 600)
        let srcPt = CGPoint(x: 0.45, y: 0.52)
        if let viewPt = MaskCanvasGeometry.sourcePointToView(srcPt, sourceSize: srcSize, geometry: geom, imageRect: imageRect),
           let roundTrip = MaskCanvasGeometry.viewPointToSource(viewPt, sourceSize: srcSize, geometry: geom, imageRect: imageRect) {
            check(hypot(roundTrip.x - srcPt.x, roundTrip.y - srcPt.y) < 1e-3,
                  "MaskCanvasGeometry source<->view round-trips accurately under crop + straighten")
        } else {
            check(false, "MaskCanvasGeometry source<->view round-trip returned nil")
        }
        let rOut = MaskCanvasGeometry.displayRadiusPoints(
            sourceLongEdgeRadius: 0.05,
            atSourcePoint: srcPt,
            sourceSize: srcSize,
            geometry: geom,
            imageRect: imageRect
        )
        check((rOut ?? 0) > 0,
              "MaskCanvasGeometry displayRadiusPoints projects non-zero brush/spot radius through GeometryCoordinateMapper")
        let radialProj = MaskCanvasGeometry.projectRadialToView(
            LocalMaskRadial(center: .init(x: 0.45, y: 0.52), radiusX: 0.2, radiusY: 0.15, rotationDeg: 15, feather: 50, midpoint: 50),
            sourceSize: srcSize,
            geometry: geom,
            imageRect: imageRect
        )
        check(radialProj.center != nil && radialProj.positiveX != nil && radialProj.outerContour.count == 64 && !radialProj.midpointContour.isEmpty,
              "MaskCanvasGeometry projectRadialToView projects handles and contours")

        var scopeStr = "custom"
        var fields = AdjustmentTransferField.common
        var incM = false
        var incH = false
        var incCS = true
        var rawSource = Adjustments()
        rawSource.captureSharpening = CaptureSharpeningSettings(enabled: true, radiusMode: .manual, radius: 1.05)
        let rawTransferContext = AdjustmentTransferContext(identifier: "a.ARW", isRaw: true).withMacCapabilities()
        let csPayload = try! AdjustmentTransfer.capture(
            scope: .custom([.exposure], includeCaptureSharpening: true),
            snapshot: PhotoEditState(settings: rawSource, filmID: ""),
            context: rawTransferContext
        )
        let csSummary = AdjustmentTransferSummary(payload: csPayload)
        check(csSummary.includesCaptureSharpening && csSummary.captureSharpeningText != nil && csSummary.count == 2,
              "Explicit includeCaptureSharpening captures Capture Sharpening into payload and summary")

        _ = AdjustmentScopeEditor(
            scope: Binding(get: { scopeStr }, set: { scopeStr = $0 }),
            fields: Binding(get: { fields }, set: { fields = $0 }),
            preview: .success(csPayload),
            lookName: { _, _ in nil },
            errorMessage: { $0.localizedDescription },
            includeMasks: Binding(get: { incM }, set: { incM = $0 }),
            includeHeal: Binding(get: { incH }, set: { incH = $0 }),
            allowsLocalEdits: true,
            includeCaptureSharpening: Binding(get: { incCS }, set: { incCS = $0 }),
            allowsCaptureSharpening: true
        ).body
        _ = AdjustmentSummaryView(payload: csPayload, lookName: { _, _ in nil }).body
        _ = CaptureSharpeningControls(model: model, resetVersion: 0).body
        _ = CaptureSharpeningProcessingStatusRow(model: model).body
        _ = MacCaptureSharpeningSettingsCard().body
        let exifReport = CaptureSharpeningReport(autoSource: .exifAndImage, estimatedAutoSigma: 1.12, aperture: 11.0)
        let exifCaption = CaptureSharpeningControls.autoRadiusCaption(report: exifReport)
        let imgCaption = CaptureSharpeningControls.autoRadiusCaption(report: CaptureSharpeningReport(autoSource: .imageOnly, estimatedAutoSigma: 0.74))
        let fallbackCaption = CaptureSharpeningControls.autoRadiusCaption(report: nil)
        check(exifCaption.contains("1.12 px") && exifCaption.contains("f/11") &&
              imgCaption.contains("0.74 px") && fallbackCaption.contains("0.80 px"),
              "CaptureSharpeningControls.autoRadiusCaption formats EXIF, image-only, and fallback reports")
        _ = LocalMaskInspector(model: model, resetVersion: 0).body
        _ = SpotHealInspector(model: model, resetVersion: 0).body

        check(ExportFormat.available(isHDR: false).contains(.tiff),
              "SDR export menu/picker includes 16-bit TIFF")
        check(!ExportFormat.available(isHDR: true).contains(.tiff),
              "HDR export menu/picker excludes 16-bit TIFF")
        model.exportTiffCompression = .lzw
        model.exportColorSpace = .displayP3
        _ = ExportSizeAccessory(model: model, showOutputSharpening: true, showTiffCompression: true, showColorSpace: true).body
        var comp = TiffCompression.deflate
        _ = TiffCompressionPicker(compression: Binding(get: { comp }, set: { comp = $0 })).body
        var cs = ExportColorSpace.adobeRGB
        _ = ExportColorSpacePicker(colorSpace: Binding(get: { cs }, set: { cs = $0 })).body

        print("PASS: \(count) Mac menu command and summary checks")
    }
}
