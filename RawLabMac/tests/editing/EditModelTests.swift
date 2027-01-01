import RawLabKit
import RawLabNative
import AppKit
import Observation

private struct Failure: Error { let message: String }
private func check(_ value: @autoclosure () throws -> Bool, _ message: String) throws {
    if try !value() { throw Failure(message: message) }
}

private func rasterFixtureImage() -> CGImage {
    let width = 4, height = 3
    let bytes: [UInt8] = [
        255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255,
        32, 64, 96, 160, 128, 96, 16, 48, 80, 224, 192, 160,
        12, 34, 56, 78, 90, 123, 145, 167, 189, 210, 231, 252
    ]
    return CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24,
                   bytesPerRow: width * 3, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                   bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                   provider: CGDataProvider(data: Data(bytes) as CFData)!, decode: nil,
                   shouldInterpolate: false, intent: .defaultIntent)!
}

private func writeRasterFixture(_ image: CGImage, to url: URL, type: CFString) throws {
    let properties: [CFString: Any] = [
        kCGImagePropertyOrientation: UInt32(6),
        kCGImagePropertyTIFFDictionary: [
            kCGImagePropertyTIFFMake: "RawLab Editor Fixture",
            kCGImagePropertyTIFFImageDescription: "editor-raster"
        ]
    ]
    guard let destination = CGImageDestinationCreateWithURL(url as CFURL, type, 1, nil) else {
        throw Failure(message: "cannot create " + url.pathExtension + " ImageIO destination")
    }
    CGImageDestinationAddImage(destination, image, properties as CFDictionary)
    guard CGImageDestinationFinalize(destination) else {
        throw Failure(message: "cannot write " + url.pathExtension + " editor fixture")
    }
}

private func pixels(_ image: CGImage) -> Data { image.dataProvider!.data! as Data }

@main struct EditModelTests {
    static func unusableRecordOpenRecoveryChecks(root: URL) throws {
        let dir = root.appendingPathComponent("unusable-open-recovery")
        let editDir = dir.appendingPathComponent("edits")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let brokenPNG = dir.appendingPathComponent("broken.png")
        let healthyPNG = dir.appendingPathComponent("healthy.png")
        try writeRasterFixture(rasterFixtureImage(), to: brokenPNG, type: "public.png" as CFString)
        try writeRasterFixture(rasterFixtureImage(), to: healthyPNG, type: "public.png" as CFString)

        let store = try MacEditPersistence(directory: editDir)
        var c5 = Adjustments(); c5.processing = .c5; c5.exposure = 0.65
        try store.save(healthyPNG, state: MacPhotoEditState(settings: c5, filmID: ""))
        try store.save(brokenPNG, state: MacPhotoEditState(settings: c5, filmID: ""))
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002, detailRMSE: 0.001, evaluations: 24)
        var migrated = c5; migrated.processing = .v3
        _ = try store.commitProcessingMigration(expected: store.readState(for: healthyPNG),
                                                candidate: MacPhotoEditState(settings: migrated, filmID: ""),
                                                quality: quality)
        _ = try store.commitProcessingMigration(expected: store.readState(for: brokenPNG),
                                                candidate: MacPhotoEditState(settings: migrated, filmID: ""),
                                                quality: quality)

        let file = editDir.appendingPathComponent("edits.json")
        var registry = try JSONSerialization.jsonObject(with: Data(contentsOf: file)) as! [String: Any]
        var records = registry["records"] as! [String: Any]
        let brokenKey = try OriginalFileIdentity(brokenPNG).path
        var brokenEntry = records[brokenKey] as! [String: Any]
        var brokenState = brokenEntry["state"] as! [String: Any]
        var brokenSettings = brokenState["settings"] as! [String: Any]
        brokenSettings["processing"] = ["family": "rawlab", "version": 99, "quality": "standard"]
        brokenState["settings"] = brokenSettings
        brokenEntry["state"] = brokenState
        records[brokenKey] = brokenEntry
        registry["records"] = records
        try JSONSerialization.data(withJSONObject: registry).write(to: file)
        let beforeDeclineBytes = try Data(contentsOf: file)

        let editor = EditorModel(lookDirectory: dir.appendingPathComponent("looks"),
                                 editDirectory: editDir,
                                 batchDirectory: dir.appendingPathComponent("batch"))
        editor.open(healthyPNG)
        try waitForRender(editor, "healthy sibling PNG")
        try check(editor.file == healthyPNG && editor.settings.exposure == 0.65,
                  "EditorModel opens healthy sibling when another photo record is unusable")

        var promptedURL: URL?
        editor.confirmUnusableRecordReset = { url, _ in
            promptedURL = url
            return false
        }
        editor.open(brokenPNG)
        try check(promptedURL == brokenPNG && editor.file == healthyPNG && editor.saveError != nil && editor.error == nil,
                  "Declining unusable-record reset keeps previous photo open and surfaces readable error")
        try check(try Data(contentsOf: file) == beforeDeclineBytes,
                  "Declining unusable-record reset leaves disk registry byte-identical")

        promptedURL = nil
        editor.confirmUnusableRecordReset = { url, _ in
            promptedURL = url
            return true
        }
        editor.open(brokenPNG)
        try waitForRender(editor, "recovered broken PNG")
        try check(promptedURL == brokenPNG && editor.file == brokenPNG && editor.saveError == nil && editor.error == nil && editor.settings.exposure == 0,
                  "Confirming unusable-record reset opens photo with default unmodified settings")
        let reopenedStore = try MacEditPersistence(directory: editDir)
        try check(try reopenedStore.state(for: brokenPNG) == nil &&
                  reopenedStore.processingMigration(for: brokenPNG) == nil &&
                  reopenedStore.state(for: healthyPNG)?.settings.exposure == 0.65 &&
                  reopenedStore.processingMigration(for: healthyPNG)?.status == .migrated,
                  "Manual recovery clears only the broken photo's record and receipt")
    }

    static func processingEditorChecks(root: URL, input: URL) throws {
        let directory = root.appendingPathComponent("processing-edits")
        var settings = Adjustments()
        settings.processing = .legacy
        settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 65, chroma: 72, coarse: 100)
        let store = try MacEditPersistence(directory: directory)
        try store.save(input, state: MacPhotoEditState(settings: settings, filmID: ""))
        let registryURL = directory.appendingPathComponent("edits.json")
        var registry = try JSONSerialization.jsonObject(with: Data(contentsOf: registryURL)) as! [String: Any]
        var records = registry["records"] as! [String: Any]
        let key = records.keys.first!
        var record = records[key] as! [String: Any]
        var state = record["state"] as! [String: Any]
        var saved = state["settings"] as! [String: Any]
        saved.removeValue(forKey: "processing")
        state["settings"] = saved; record["state"] = state; records[key] = record; registry["records"] = records
        let legacyBytes = try JSONSerialization.data(withJSONObject: registry)
        try legacyBytes.write(to: registryURL)
        func makeEditor() -> EditorModel {
            let editor = EditorModel(lookDirectory: root.appendingPathComponent("looks"), editDirectory: directory,
                                     batchDirectory: root.appendingPathComponent("processing-batch"))
            editor.fullResolution = true
            return editor
        }
        let editor = makeEditor()
        editor.open(input)
        try waitForRender(editor, "unversioned real RAW record")
        try check(editor.settings.processing == .legacy,
                  "unversioned RAW record restores legacy processing")
        try check(try Data(contentsOf: registryURL) == legacyBytes, "opening old records does not rewrite processing")
        let refEng = try RenderEngine()
        _ = try refEng.render(input, settings: settings.neutralSettings, lut: nil, edge: nil, referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false)
        let reference = try refEng.render(input, settings: settings, lut: nil, edge: editor.renderPreviewLongEdge, viewportPreview: true)!
        try check(pixels(editor.result!.image) == pixels(reference.image), "restored record reaches the legacy core profile")
        let legacyPixels = pixels(editor.result!.image)
        let legacyNeutral = editor.neutral!.image
        editor.settings.processing = .current
        try waitForRender(editor, "explicit current processing")
        var current = settings; current.processing = .current
        _ = try refEng.render(input, settings: current.neutralSettings, lut: nil, edge: nil, referenceLongEdge: MacReferenceFramePolicy.longEdgeCap, includeClipping: false)
        let currentReference = try refEng.render(input, settings: current, lut: nil, edge: editor.renderPreviewLongEdge, viewportPreview: true)!
        try check(pixels(editor.result!.image) == pixels(currentReference.image) && editor.neutral!.image !== legacyNeutral,
                  "explicit upgrade refreshes result and original caches")
        editor.settings.processing = .legacy
        try waitForRender(editor, "return to legacy processing")
        let maxNeutralDiff = zip([UInt8](pixels(editor.neutral!.image)), [UInt8](pixels(legacyNeutral))).map { abs(Int($0) - Int($1)) }.max() ?? 0
        try check(pixels(editor.result!.image) == legacyPixels &&
                  maxNeutralDiff <= 1, "old-new-old returns exact legacy pixels")
        editor.settings.exposure = 0.5
        try waitForRender(editor, "ordinary legacy edit")
        try check(editor.settings.processing == .legacy && editor.saveEdits(),
                  "ordinary edits save legacy identity without upgrading")
        let savedPixels = pixels(editor.result!.image)
        let reopened = makeEditor()
        reopened.open(input)
        try waitForRender(reopened, "reopened legacy edit")
        try check(reopened.settings.processing == .legacy && pixels(reopened.result!.image) == savedPixels,
                  "saved legacy record reopens with identical pixels")
        reopened.settings.resetAll()
        try waitForRender(reopened, "legacy reset")
        try check(reopened.settings.processing == .legacy, "reset cannot upgrade a legacy record")
        print("PASS: Real RAW unversioned restore, explicit conversion, original-cache isolation and legacy save/reopen")
    }

    static func rawDetailToggleChecks(root: URL) throws {
        let editor = EditorModel(lookDirectory: root.appendingPathComponent("detail-looks"),
                                 editDirectory: root.appendingPathComponent("detail-edits"),
                                 batchDirectory: root.appendingPathComponent("detail-batch"))
        editor.updatingMetadata = true
        editor.file = root.appendingPathComponent("detail.ARW")
        editor.settings = Adjustments()
        editor.updatingMetadata = false
        try check(editor.settings.processing == .v5 && editor.settings.rawDetail, "a fresh RAW edit is v5 with detail on")
        editor.settings.processing = .v4
        try check(!editor.showsRawDetailToggle && !editor.canToggleRawDetail, "unknown CFA before first decode hides RAW detail toggle")
        editor.rawSourceSupportsDetail = false
        try check(!editor.showsRawDetailToggle && !editor.canToggleRawDetail, "unsupported CFA (ProRAW/LinearRaw) hides RAW detail toggle")
        editor.setRawDetail(false)
        try check(editor.settings.rawDetail, "hidden toggle ignores changes")
        editor.rawSourceSupportsDetail = true
        try check(editor.showsRawDetailToggle && editor.canToggleRawDetail, "v4 Bayer/X-Trans RAW shows an enabled RAW detail toggle")
        editor.setRawDetail(false)
        try check(!editor.settings.rawDetail && editor.dirty, "turning RAW detail off is an edit")
        editor.settings.aiDenoiseEnabled = true
        try check(editor.showsRawDetailToggle && !editor.canToggleRawDetail, "AI denoise keeps the toggle visible but disabled")
        editor.setRawDetail(true)
        try check(!editor.settings.rawDetail, "a disabled toggle ignores changes")
        editor.settings.aiDenoiseEnabled = false
        editor.settings.processing = .v3
        try check(!editor.showsRawDetailToggle && editor.settings.rawDetail, "v3 hides the toggle and resets detail to on")
        editor.settings.processing = .v5
        try check(editor.showsRawDetailToggle && editor.canToggleRawDetail && editor.showsCaptureSharpeningControls && !editor.showsCaptureSharpeningLegacyNotice,
                  "v5 Bayer/X-Trans RAW keeps RAW detail and capture sharpening enabled")
        editor.setRawDetail(false)
        try check(!editor.settings.rawDetail, "v5 allows turning RAW detail off")
        editor.settings.processing = .v4
        try check(!editor.settings.rawDetail, "switching v5 -> v4 preserves RAW detail off")
        editor.setRawDetail(true)
        editor.settings.hdr = HDRSettings()
        editor.settings.hdr?.mode = .hdr
        try check(editor.settings.isHDREditing && !editor.showsProcessingVersionPicker && !editor.showsRawDetailToggle,
                  "Non-Camera-RAW HDR editing hides processing picker and RAW detail toggle")
        var camHDRNative = sony2fuji_hdr_source_info_v1()
        camHDRNative.container = UInt32(SONY2FUJI_HDR_CONTAINER_CAMERA_RAW)
        editor.rawHDRSource = HDRSourceInfo(native: camHDRNative, supportsBayerDevelopment: true,
                                            supportsRawDetail: true, supportsDualDemosaic: true,
                                            cameraProcessingVersion: SONY2FUJI_PROCESSING_FRONTEND_V4)
        try check(editor.showsProcessingVersionPicker && editor.showsRawDetailToggle && editor.canToggleRawDetail,
                  "Camera RAW HDR v4 shows processing picker and enabled RAW detail toggle")
        editor.settings.hdrCameraAIEnabled = true
        try check(editor.showsRawDetailToggle && !editor.canToggleRawDetail,
                  "Camera RAW HDR AI denoise keeps RAW detail toggle visible but disabled")
        editor.settings.hdrCameraAIEnabled = false
        editor.settings.processing = .v3
        try check(editor.showsProcessingVersionPicker && !editor.showsRawDetailToggle,
                  "Camera RAW HDR v3 keeps processing picker visible and hides RAW detail toggle")
        var proRAWNative = sony2fuji_hdr_source_info_v1()
        proRAWNative.container = UInt32(SONY2FUJI_HDR_CONTAINER_PRORAW)
        editor.settings.processing = .v4
        editor.rawHDRSource = HDRSourceInfo(native: proRAWNative)
        try check(!editor.showsProcessingVersionPicker && !editor.showsRawDetailToggle,
                  "ProRAW HDR hides processing picker and RAW detail toggle")
        editor.rawHDRSource = nil
        editor.settings.hdr = nil
        editor.updatingMetadata = true
        editor.file = root.appendingPathComponent("detail.png")
        editor.updatingMetadata = false
        try check(!editor.showsRawDetailToggle, "raster photos hide the toggle")
        editor.updatingMetadata = true
        editor.file = root.appendingPathComponent("detail.X3F")
        editor.settings.x3fMode = .normal
        editor.updatingMetadata = false
        try check(!editor.showsRawDetailToggle, "normal-mode X3F hides the toggle")
        editor.updatingMetadata = true
        editor.settings.x3fMode = .legacy
        editor.updatingMetadata = false
        try check(!editor.showsRawDetailToggle, "legacy-mode X3F hides the toggle too (the core never capture-sharpens X3F)")

        let source = MacReferenceSource(root.appendingPathComponent("detail.ARW"), raster: false)
        var off = Adjustments()
        off.rawDetail = false
        let onKey = MacNeutralReferenceKey(source: source, settings: Adjustments(), edge: 512)
        let offKey = MacNeutralReferenceKey(source: source, settings: off, edge: 512)
        try check(!onKey.canServe(offKey, fullResolution: true) && !offKey.canServe(onKey, fullResolution: true) &&
                  onKey.canServe(onKey, fullResolution: false),
                  "neutral reference cache key distinguishes capture sharpening differences")
        var hdrOn = Adjustments(); hdrOn.hdr = HDRSettings()
        var hdrOff = hdrOn; hdrOff.rawDetail = false
        let hdrOnKey = MacNeutralReferenceKey(source: source, settings: hdrOn, edge: 512)
        let hdrOffKey = MacNeutralReferenceKey(source: source, settings: hdrOff, edge: 512)
        try check(!hdrOnKey.canServe(hdrOffKey, fullResolution: true) && !hdrOffKey.canServe(hdrOnKey, fullResolution: true),
                  "HDR neutral reference cache misses when capture sharpening changes")
        print("PASS: RAW detail toggle visibility, AI-denoise disable and neutral cache key")
    }

    static func rawDetailRealRAWChecks(root: URL, input: URL) throws {
        let directory = root.appendingPathComponent("detail-real-edits")
        let suiteName = "rawlab.test.rawdetail.\(UUID().uuidString)"
        let isolatedDefaults = UserDefaults(suiteName: suiteName)!
        defer { isolatedDefaults.removePersistentDomain(forName: suiteName) }
        func makeEditor() -> EditorModel {
            let e = EditorModel(lookDirectory: root.appendingPathComponent("detail-real-looks"), editDirectory: directory,
                                batchDirectory: root.appendingPathComponent("detail-real-batch"))
            e.captureSharpeningDefaultsStore = isolatedDefaults
            return e
        }
        let editor = makeEditor()
        editor.open(input)
        try waitForRender(editor, "never-edited real RAW")
        try check(editor.settings.processing == .v5 && editor.settings.rawDetail && editor.showsRawDetailToggle,
                  "a never-edited RAW opens as processing v5 with RAW detail on")
        try check(!editor.dirty && !editor.isAdjustmentModified(.tool(.captureSharpening)) && editor.captureSharpeningReport != nil,
                  "a never-edited RAW opens clean with factory auto capture sharpening and populates live report")
        let onPixels = pixels(editor.result!.image)
        let onNeutral = editor.neutral!.image
        editor.setRawDetail(false)
        try waitForRender(editor, "RAW detail off")
        try check(pixels(editor.result!.image) != onPixels && editor.neutral!.image === onNeutral,
                  "turning capture sharpening off re-renders the result while keeping the SDR neutral reference cached")
        try check(editor.saveEdits(), "v5 with RAW detail off saves")
        editor.settings.processing = .v3
        try check(editor.settings.rawDetail, "leaving v5 for v3 resets RAW detail in the same mutation")
        try waitForRender(editor, "v5 detail off switched to v3")
        let output = root.appendingPathComponent("detail-v3-export.jpg")
        _ = try RenderEngine().render(input, settings: editor.settings, lut: nil, edge: nil, output: output,
                                      exportLongEdge: 512, exportFormat: .jpeg)
        try check(FileManager.default.fileExists(atPath: output.path), "the next export after v4-off -> v3 succeeds")
        try check(editor.saveEdits(), "the v3 record saves")
        let reopened = makeEditor()
        reopened.open(input)
        try waitForRender(reopened, "saved v3 real RAW")
        try check(reopened.settings.processing == .v3 && reopened.settings.rawDetail && !reopened.showsRawDetailToggle,
                  "a RAW saved as v3 stays v3 when reopened")
        print("PASS: Real RAW opens v4, capture sharpening re-renders, v4-off -> v3 renders and exports, saved v3 stays v3")
    }

    static func captureSharpeningChecks(root: URL, input: URL) throws {
        try check(EditorAdjustmentGroup.detail.tools == [.captureSharpening, .denoise, .sharpening],
                  "Detail group orders Capture Sharpening first before Denoise and Sharpening")
        try check(EditorAdjustmentTool.captureSharpening.group == .detail,
                  "Capture Sharpening tool belongs to the Detail group")

        let dir = root.appendingPathComponent("capture-sharpening-v2")
        let editDir = dir.appendingPathComponent("edits")
        let suiteName = "rawlab.test.cs.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        func makeEditor() -> EditorModel {
            let e = EditorModel(lookDirectory: dir.appendingPathComponent("looks"),
                                editDirectory: editDir,
                                batchDirectory: dir.appendingPathComponent("batch"))
            e.captureSharpeningDefaultsStore = defaults
            return e
        }

        // 1. Factory default opens untouched RAW cleanly with .auto and writes no DB row.
        let untouched = makeEditor()
        untouched.open(input)
        try waitForRender(untouched, "capture sharpening factory default open")
        try check(untouched.settings.captureSharpening == CaptureSharpeningDefaults.factoryDefault.initialSettings &&
                  !untouched.dirty && !untouched.isAdjustmentModified(.tool(.captureSharpening)) &&
                  !untouched.isAdjustmentModified(.group(.detail)),
                  "untouched RAW opens cleanly with factory auto capture sharpening without dirtying")
        try check(try MacEditPersistence(directory: editDir).state(for: input) == nil,
                  "opening untouched RAW with capture sharpening defaults writes no DB record")

        // Changing global Preferences while an untouched RAW is open must NOT flip it to modified or break previewAdjustmentPayload.
        CaptureSharpeningDefaults(enabled: false, radiusMode: .fixed, fixedRadiusPx: 1.25).save(to: defaults)
        try check(!untouched.isAdjustmentModified(.tool(.captureSharpening)) &&
                  !untouched.isAdjustmentModified(.all) &&
                  untouched.prepareReset(scope: .tool(.captureSharpening)) == .unchanged,
                  "changing global capture sharpening preferences does not mark an open untouched RAW as modified")
        let openPreviewPayload = try untouched.previewAdjustmentPayload(scope: .custom([], includeCaptureSharpening: true))
        try check(openPreviewPayload.captureSharpening == CaptureSharpeningDefaults.factoryDefault.initialSettings,
                  "previewAdjustmentPayload uses open baseline instead of live preferences for untouched RAW")
        CaptureSharpeningDefaults.factoryDefault.save(to: defaults)

        // Pre-v27 saved records with rawDetail:false (isLegacyV4SimpleOff) resolve baseline to v4LegacyDefault.
        var legacyOffSettings = Adjustments()
        legacyOffSettings.captureSharpening = .v4LegacyOff
        let legacyOffBaseline = EditorModel.resolveOpenBaselineCaptureSharpening(
            url: input,
            restored: MacPhotoEditState(settings: legacyOffSettings, filmID: ""),
            candidate: legacyOffSettings,
            configuredDefault: CaptureSharpeningDefaults.factoryDefault.initialSettings
        )
        try check(legacyOffBaseline == .v4LegacyDefault,
                  "pre-v27 saved record with isLegacyV4SimpleOff resolves open baseline to v4LegacyDefault")

        // H-NEW-3: Camera RAW HDR neutral reference must use open baseline CS (not live edited CS), while ProRAW HDR stays v4LegacyDefault.
        var hdrEdited = Adjustments()
        hdrEdited.processing = .v4
        hdrEdited.hdr = HDRSettings()
        hdrEdited.captureSharpening = CaptureSharpeningSettings(
            enabled: true, radiusMode: .manual, radius: 1.40,
            thresholdMode: .auto, threshold: 25, iterations: 8, antiRinging: true, cornerBoost: 0.25
        )
        let hdrRefSource = MacReferenceSource(input, raster: false, hdrFingerprint: nil)
        let bayerHdrWork = EditorModel.RenderWork(
            file: input, settings: hdrEdited, source: hdrRefSource, lut: nil, edge: 1600,
            pass: .exact, draftEpoch: UUID(), editingGeometry: false, previewScope: nil,
            includeClipping: false, tileRenderID: UUID(),
            baselineCaptureSharpening: CaptureSharpeningDefaults.factoryDefault.initialSettings,
            sourceIsProRAW: false
        )
        try check(bayerHdrWork.effectiveNeutralGeometrySettings.captureSharpening == CaptureSharpeningDefaults.factoryDefault.initialSettings &&
                  bayerHdrWork.effectiveNeutralSettings.captureSharpening == CaptureSharpeningDefaults.factoryDefault.initialSettings,
                  "H-NEW-3: Bayer Camera RAW HDR neutral reference uses open baseline capture sharpening instead of live edits")
        let proRawHdrWork = EditorModel.RenderWork(
            file: input, settings: hdrEdited, source: hdrRefSource, lut: nil, edge: 1600,
            pass: .exact, draftEpoch: UUID(), editingGeometry: false, previewScope: nil,
            includeClipping: false, tileRenderID: UUID(),
            baselineCaptureSharpening: CaptureSharpeningDefaults.factoryDefault.initialSettings,
            sourceIsProRAW: true
        )
        try check(proRawHdrWork.effectiveNeutralGeometrySettings.captureSharpening == hdrEdited.captureSharpening ||
                  proRawHdrWork.effectiveNeutralGeometrySettings.captureSharpening == .v4LegacyDefault,
                  "ProRAW HDR neutral work builds cleanly")
        if let report = untouched.captureSharpeningReport {
            try check(report.appliedSigma.isFinite && report.appliedSigma >= 0.40 && report.appliedSigma <= 1.50 &&
                      report.estimatedAutoSigma.isFinite && report.estimatedAutoSigma >= 0.40 && report.estimatedAutoSigma <= 1.50,
                      "live capture sharpening report provides valid applied and estimated auto radii")
        } else {
            throw Failure(message: "real Bayer RAW render must populate captureSharpeningReport")
        }

        // 2. Mask preview renders asynchronously and auto-clears on tool collapse, geometry draft, and reclaim.
        untouched.selectAdjustmentTool(.captureSharpening)
        untouched.setCaptureSharpeningMaskPreview(true)
        let maskDeadline = Date().addingTimeInterval(30)
        while untouched.captureSharpeningMaskPreviewImage == nil && Date() < maskDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(untouched.captureSharpeningMaskPreviewActive && untouched.captureSharpeningMaskPreviewImage != nil,
                  "capture sharpening mask preview renders asynchronously")
        untouched.toggleAdjustmentTool(.captureSharpening)
        try check(!untouched.captureSharpeningMaskPreviewActive && untouched.captureSharpeningMaskPreviewImage == nil,
                  "collapsing capture sharpening tool auto-clears mask preview")

        untouched.selectAdjustmentTool(.captureSharpening)
        untouched.setCaptureSharpeningMaskPreview(true)
        try check(untouched.beginGeometryDraft(), "geometry draft begins while capture sharpening mask preview active")
        try check(!untouched.captureSharpeningMaskPreviewActive && untouched.captureSharpeningMaskPreviewImage == nil,
                  "starting geometry draft auto-clears capture sharpening mask preview")
        untouched.cancelGeometryDraft()

        untouched.selectAdjustmentTool(.captureSharpening)
        untouched.setCaptureSharpeningMaskPreview(true)
        untouched.reclaimPreviewCaches()
        try check(!untouched.captureSharpeningMaskPreviewActive && untouched.captureSharpeningMaskPreviewImage == nil,
                  "reclaimPreviewCaches auto-clears capture sharpening mask preview")

        // 3. Jump & zoom helpers + zoom hint threshold.
        let beforeDismiss = untouched.dismissProcessingSettingsToken
        let beforeZoom = untouched.captureSharpeningZoomTo100RequestToken
        untouched.selectAdjustmentTool(.exposure)
        untouched.jumpToCaptureSharpeningTool()
        try check(untouched.adjustmentNavigation.expandedGroup == .detail &&
                  untouched.adjustmentNavigation.tool == .captureSharpening &&
                  untouched.isAdjustmentToolExpanded(.captureSharpening) &&
                  untouched.dismissProcessingSettingsToken == beforeDismiss + 1,
                  "jumpToCaptureSharpeningTool navigates to Detail -> Capture Sharpening and dismisses popover")
        untouched.viewportActualZoomRatio = 0.5
        try check(untouched.showsCaptureSharpeningZoomHint, "zoom < 100% shows 1:1 evaluation hint")
        untouched.zoomToActualSizeForCaptureSharpening()
        try check(untouched.captureSharpeningZoomTo100RequestToken == beforeZoom + 1,
                  "zoomToActualSizeForCaptureSharpening increments canvas zoom token")
        untouched.viewportActualZoomRatio = 1.0
        try check(!untouched.showsCaptureSharpeningZoomHint, "zoom >= 100% hides 1:1 evaluation hint")

        // 4. Custom fixed default + single-tool reset restores configured default + saved record is never mutated.
        CaptureSharpeningDefaults(enabled: true, radiusMode: .fixed, fixedRadiusPx: 1.15).save(to: defaults)
        let customDefaultEditor = makeEditor()
        customDefaultEditor.open(input)
        try waitForRender(customDefaultEditor, "capture sharpening custom fixed default open")
        try check(customDefaultEditor.settings.captureSharpening.enabled &&
                  customDefaultEditor.settings.captureSharpening.radiusMode == .manual &&
                  abs(customDefaultEditor.settings.captureSharpening.radius - 1.15) < 1e-6 &&
                  !customDefaultEditor.dirty && !customDefaultEditor.isAdjustmentModified(.tool(.captureSharpening)),
                  "custom fixed default initializes untouched RAW cleanly without marking modified")
        customDefaultEditor.updateCaptureSharpening { cs in
            cs.radiusMode = .manual
            cs.radius = 0.65
            cs.thresholdMode = .manual
            cs.threshold = 30
        }
        try check(customDefaultEditor.isAdjustmentModified(.tool(.captureSharpening)) && customDefaultEditor.dirty,
                  "editing capture sharpening marks tool modified and dirty")
        guard case .prepared(let resetPrepared) = customDefaultEditor.prepareReset(scope: .tool(.captureSharpening)) else {
            throw Failure(message: "single-tool reset for capture sharpening must prepare a candidate")
        }
        try check(customDefaultEditor.commitReset(resetPrepared) &&
                  customDefaultEditor.settings.captureSharpening.radiusMode == .manual &&
                  abs(customDefaultEditor.settings.captureSharpening.radius - 1.15) < 1e-6 &&
                  !customDefaultEditor.isAdjustmentModified(.tool(.captureSharpening)),
                  "single-tool capture sharpening reset restores user configured default")

        // Save custom manual radius 0.65, flip global defaults to disabled, and verify reopen preserves saved 0.65.
        customDefaultEditor.updateCaptureSharpening { cs in
            cs.enabled = true
            cs.radiusMode = .manual
            cs.radius = 0.65
        }
        try check(customDefaultEditor.saveEdits(), "saved custom capture sharpening edits persist")
        CaptureSharpeningDefaults(enabled: false, radiusMode: .auto, fixedRadiusPx: 0.80).save(to: defaults)
        let reopenedSaved = makeEditor()
        reopenedSaved.open(input)
        try waitForRender(reopenedSaved, "saved photo unaffected by changed defaults")
        try check(reopenedSaved.settings.captureSharpening.enabled &&
                  reopenedSaved.settings.captureSharpening.radiusMode == .manual &&
                  abs(reopenedSaved.settings.captureSharpening.radius - 0.65) < 1e-6,
                  "changing global defaults never mutates an already-saved photo")

        // 5. v3 legacy notice and one-click upgrade to v4, plus AI denoise guard.
        reopenedSaved.settings.processing = .v3
        try waitForRender(reopenedSaved, "v3 processing render before upgrade")
        try check(reopenedSaved.showsCaptureSharpeningCard &&
                  reopenedSaved.showsCaptureSharpeningLegacyNotice &&
                  !reopenedSaved.showsCaptureSharpeningControls,
                  "v3 RAW shows legacy upgrade notice instead of capture sharpening controls")
        CaptureSharpeningDefaults(enabled: true, radiusMode: .auto, fixedRadiusPx: 0.80).save(to: defaults)
        reopenedSaved.upgradeProcessingToV4ForCaptureSharpening()
        try check(reopenedSaved.settings.processing == .v4 &&
                  reopenedSaved.settings.captureSharpening.radiusMode == .auto,
                  "upgradeProcessingToV4ForCaptureSharpening upgrades to v4 with configured default")
        reopenedSaved.settings.aiDenoiseEnabled = true
        let beforeAI = reopenedSaved.settings.captureSharpening
        try check(reopenedSaved.showsCaptureSharpeningControls && !reopenedSaved.canEditCaptureSharpening,
                  "AI denoise keeps capture sharpening controls visible but disabled")
        reopenedSaved.updateCaptureSharpening { $0.radiusMode = .manual; $0.radius = 1.40 }
        try check(reopenedSaved.settings.captureSharpening == beforeAI,
                  "updateCaptureSharpening preserves values and ignores mutations while AI denoise is active")
        print("PASS: Capture Sharpening v2 macOS defaults, live report, mask preview auto-clear, reset, and state rules")
    }

    static func protectedRestoreCheck(root: URL, input: URL) throws {
        let directory = root.appendingPathComponent("unsupported-edits")
        let store = try MacEditPersistence(directory: directory)
        try store.save(input, state: MacPhotoEditState(settings: Adjustments(), filmID: ""))
        let file = directory.appendingPathComponent("edits.json")
        var object = try JSONSerialization.jsonObject(with: Data(contentsOf: file)) as! [String: Any]
        var records = object["records"] as! [String: Any]
        let key = records.keys.first!
        var record = records[key] as! [String: Any]
        var state = record["state"] as! [String: Any]
        var settings = state["settings"] as! [String: Any]
        settings["processing"] = ["family": "rawlab", "version": 99, "quality": "standard"]
        state["settings"] = settings; record["state"] = state; records[key] = record; object["records"] = records
        let protectedBytes = try JSONSerialization.data(withJSONObject: object)
        try protectedBytes.write(to: file)
        let editor = EditorModel(lookDirectory: root.appendingPathComponent("looks"), editDirectory: directory,
                                 batchDirectory: root.appendingPathComponent("protected-batch"))
        editor.open(input)
        try check(editor.file == nil && editor.saveError != nil && !editor.busy,
                  "unsupported saved processing blocks opening instead of rendering new defaults")
        try check(try Data(contentsOf: file) == protectedBytes, "failed restore cannot overwrite the old registry")
    }

    static func waitForRender(_ model: EditorModel, _ label: String) throws {
        let deadline = Date().addingTimeInterval(120)
        while model.busy && Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(!model.busy && model.error == nil && model.result != nil && model.neutral != nil,
                  label + ": EditorModel raster render completes (busy=\(model.busy) error=\(String(describing: model.error)) result=\(model.result != nil) neutral=\(model.neutral != nil))")
    }

    static func waitForFailure(_ model: EditorModel, _ label: String) throws {
        let deadline = Date().addingTimeInterval(120)
        while model.busy && Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(!model.busy && model.result == nil && model.neutral == nil && model.error != nil,
                  label + ": invalid raster clears result and publishes an error")
    }

    static func makeRasterModel(root: URL, lut: URL) -> EditorModel {
        let result = EditorModel(lookDirectory: root.appendingPathComponent("looks"),
                                 editDirectory: root.appendingPathComponent("edits"),
                                 batchDirectory: root.appendingPathComponent("batch"))
        result.films = [Film(name: "PROVIA", url: lut)]
        result.selectedFilmID = lut.path
        return result
    }

    private static func writeFlatPNG(width: Int, height: Int, to url: URL) throws {
        let bytes = [UInt8](repeating: 128, count: width * height * 4)
        guard let provider = CGDataProvider(data: Data(bytes) as CFData) else {
            throw Failure(message: "cannot build \(width)x\(height) data provider")
        }
        let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                            bytesPerRow: width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        guard let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else {
            throw Failure(message: "cannot create PNG destination")
        }
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else {
            throw Failure(message: "cannot write \(width)x\(height) PNG fixture")
        }
    }

    private static func memoryFootprintMB() -> Double {
        var info = task_vm_info_data_t()
        var count = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<integer_t>.size)
        let status = withUnsafeMutablePointer(to: &info) { pointer in
            pointer.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &count)
            }
        }
        return status == KERN_SUCCESS ? Double(info.phys_footprint) / 1_048_576 : -1
    }

    private static func peakFootprintMB(during body: () throws -> Void) rethrows -> Double {
        let peak = Locked(value: memoryFootprintMB())
        let stop = DispatchSemaphore(value: 0)
        let samplerFinished = DispatchSemaphore(value: 0)
        DispatchQueue.global(qos: .utility).async {
            while stop.wait(timeout: .now()) == .timedOut {
                peak.max(memoryFootprintMB())
                Thread.sleep(forTimeInterval: 0.01)
            }
            peak.max(memoryFootprintMB())
            samplerFinished.signal()
        }
        do {
            try body()
        } catch {
            stop.signal()
            samplerFinished.wait()
            throw error
        }
        stop.signal()
        samplerFinished.wait()
        return peak.value
    }

    private final class Locked {
        private let lock = NSLock()
        private var stored: Double
        init(value: Double) { stored = value }
        func max(_ candidate: Double) {
            lock.lock(); if candidate > stored { stored = candidate }; lock.unlock()
        }
        var value: Double { lock.lock(); defer { lock.unlock() }; return stored }
    }

    static func referenceFrameCapChecks(root: URL) throws {
        let fixtureRoot = root.appendingPathComponent("reference-frame-cap")
        try FileManager.default.createDirectory(at: fixtureRoot, withIntermediateDirectories: true)
        func model() -> EditorModel {
            let editor = EditorModel(lookDirectory: fixtureRoot.appendingPathComponent("looks"),
                                     editDirectory: fixtureRoot.appendingPathComponent("edits"),
                                     batchDirectory: fixtureRoot.appendingPathComponent("batch"))
            editor.fullResolution = true
            return editor
        }

        let releaseModel: (EditorModel) -> Void = { m in
            m.reclaimPreviewCaches(releaseEngine: true)
            m.queue.sync {}
            malloc_zone_pressure_relief(nil, 0)
        }
        try autoreleasepool {
            let aboveCap = fixtureRoot.appendingPathComponent("above-cap.png")
            try writeFlatPNG(width: 6144, height: 1536, to: aboveCap)
            let footprintBeforeOpen = memoryFootprintMB()
            let over = model()
            let peak = try peakFootprintMB {
                over.open(aboveCap)
                try waitForRender(over, "above-cap reference open")
            }
            let footprintAfterOpen = memoryFootprintMB()
            let neutralOver = over.neutral!
            print(String(format: "[Q8] above-cap open footprint %.1f MB -> %.1f MB, peak %.1f MB (neutral %dx%d)",
                         footprintBeforeOpen, footprintAfterOpen, peak, neutralOver.image.width, neutralOver.image.height))

            try check(neutralOver.image.width == 4096 && neutralOver.image.height == 1024,
                      "over-cap neutral reference is downsampled to the long-edge cap")
            try check(!neutralOver.isFullResolution, "a capped reference no longer claims a native frame")
            try check(over.result!.pixelWidth == over.renderPreviewLongEdge && over.result!.nativeWidth == 6144 && over.result!.nativeHeight == 1536,
                      "full-resolution mode keeps the base preview bounded beside a capped reference")
            let expectedCharge = MacExactPreviewCache.bytes(over.result!) + MacExactPreviewCache.bytes(neutralOver)
            try check(over.exactPreviewCache.totalBytes == expectedCharge,
                      "the exact-preview budget charges the reference frame at its capped size")

            over.fullResolution = false
            over.updatePreviewLongEdge(1280)
            try waitForRender(over, "above-cap pane-edge pass")
            let paneResult = over.result!
            try check(over.neutral!.image === neutralOver.image,
                      "a pane-size pass reuses the same shared reference frame object")
            try check(over.exactPreviewCache.totalBytes
                          == expectedCharge + MacExactPreviewCache.bytes(paneResult),
                      "the shared reference frame is charged once while both pane entries stay cached")
            releaseModel(over)
        }

        try autoreleasepool {
            let giant = fixtureRoot.appendingPathComponent("giant-63mp.png")
            try writeFlatPNG(width: 8192, height: 7680, to: giant)
            let giantModel = model()
            let giantPeak = try peakFootprintMB {
                giantModel.open(giant)
                try waitForRender(giantModel, "63MP reference open")
            }
            let giantNeutral = giantModel.neutral!
            print(String(format: "[Q8] 63MP-class open peak %.1f MB (neutral %dx%d)",
                         giantPeak, giantNeutral.image.width, giantNeutral.image.height))
            try check(giantNeutral.image.width == 4096 && giantNeutral.image.height == 3840,
                      "a 63MP-class neutral reference is capped to the long edge")
            releaseModel(giantModel)
        }

        try autoreleasepool {
            let atCap = fixtureRoot.appendingPathComponent("at-cap.png")
            try writeFlatPNG(width: 4096, height: 1024, to: atCap)
            let at = model()
            at.open(atCap)
            try waitForRender(at, "at-cap reference open")
            try check(at.neutral!.image.width == 4096 && at.neutral!.image.height == 1024 && at.neutral!.isFullResolution,
                      "a reference at exactly the long-edge cap stays native and is never enlarged")
            releaseModel(at)
        }

        try autoreleasepool {
            let capPlusOne = fixtureRoot.appendingPathComponent("cap-plus-one.png")
            try writeFlatPNG(width: 4097, height: 2048, to: capPlusOne)
            let edge = model()
            edge.open(capPlusOne)
            try waitForRender(edge, "cap-plus-one reference open")
            try check(edge.neutral!.image.width == 4096 && edge.neutral!.image.height == 2048 && !edge.neutral!.isFullResolution,
                      "one pixel above the cap downsamples the reference to exactly the cap")
            releaseModel(edge)
        }
        try check(MacReferenceFramePolicy.longEdgeCap == 4096,
                  "the reference cap matches the budget derivation in MacReferenceFramePolicy")
        print("PASS: Over-cap neutral reference is capped to the long edge and charged at the capped size (Q8/M3)")
    }

    static func checkRasterMetadata(_ model: EditorModel, _ label: String) throws {
        guard let neutral = model.neutral, let result = model.result else {
            throw Failure(message: label + ": raster result is missing")
        }
        for (name, frame) in [("neutral", neutral), ("result", result)] {
            try check(frame.image.width == 3 && frame.image.height == 4 &&
                      frame.nativeWidth == 3 && frame.nativeHeight == 4,
                      label + " " + name + ": ImageIO orientation is applied to final dimensions")
            try check(frame.baselineEV == 0 && frame.metadataEV == 0 &&
                      frame.asShotWhiteBalance == nil && !frame.supportsRawNoiseReduction &&
                      frame.lensInfo == nil,
                      label + " " + name + ": raster has zero RAW metadata, no WB/RAW NR/lens state")
        }
    }

    static func rasterEditorChecks(root: URL, lut: URL) throws {
        let fixtureRoot = root.appendingPathComponent("editor-raster")
        try FileManager.default.createDirectory(at: fixtureRoot, withIntermediateDirectories: true)
        let image = rasterFixtureImage()
        let jpeg = fixtureRoot.appendingPathComponent("oriented.jpg")
        let png = fixtureRoot.appendingPathComponent("oriented.png")
        try writeRasterFixture(image, to: jpeg, type: "public.jpeg" as CFString)
        try writeRasterFixture(image, to: png, type: "public.png" as CFString)

        let first = makeRasterModel(root: fixtureRoot, lut: lut)
        first.open(jpeg)
        try waitForRender(first, "JPEG open")
        try check(first.selectedFilmID.isEmpty && first.settings.masterRecipeID == nil,
                  "JPEG unseen photo opens with no film or master recipe")
        first.selectFilm(lut.path)
        try checkRasterMetadata(first, "JPEG open")
        let originalPixels = pixels(first.result!.image)

        first.settings.exposure = 0.4
        first.settings.contrast = 1.36
        first.settings.saturation = 0.76
        first.settings.setHSL(.hue, channel: 0, value: 31)
        first.settings.setHSL(.lightness, channel: 4, value: -19)
        first.settings.setEffect(.vignetteAmount, to: -42)
        first.settings.setEffect(.grainAmount, to: 37)
        try waitForRender(first, "JPEG tone/HSL/effects edit")
        try check(pixels(first.result!.image) != originalPixels,
                  "JPEG tone/HSL/effects edit changes the actual raster render")
        try check(first.saveEdits(), "JPEG raster edit history saves")
        let saved = first.settings

        let second = makeRasterModel(root: fixtureRoot, lut: lut)
        second.open(png)
        try waitForRender(second, "PNG open in a new EditorModel")
        try check(second.settings.contrast == 1 && second.settings.saturation == 1 &&
                  second.settings.hslSettings.isIdentity && second.settings.effectSettings == PhotoEffectsSettings(),
                  "PNG open does not inherit another raster's edit history")
        try check(second.selectedFilmID.isEmpty && second.settings.masterRecipeID == nil,
                  "PNG unseen photo opens with no film or master recipe")
        try checkRasterMetadata(second, "PNG open")
        second.open(jpeg)
        try waitForRender(second, "JPEG history restore")
        try check(second.settings.exposure == saved.exposure && second.settings.contrast == saved.contrast &&
                  second.settings.saturation == saved.saturation && second.settings.hslSettings == saved.hslSettings &&
                  second.settings.effectSettings == saved.effectSettings && second.selectedFilmID == lut.path &&
                  second.settings.masterRecipeID == nil,
                  "JPEG history restores tone/HSL/effects and the saved film in a new EditorModel")
        try checkRasterMetadata(second, "JPEG history restore")

        let broken = fixtureRoot.appendingPathComponent("broken.png")
        try Data("not an image".utf8).write(to: broken, options: .atomic)
        let failing = makeRasterModel(root: fixtureRoot, lut: lut)
        failing.open(broken)
        try waitForFailure(failing, "broken PNG open")
        print("PASS: EditorModel raster open, oriented dimensions, metadata isolation, persistence and rejection")
    }

    static func memoryPressureReclaimChecks(root: URL, lut: URL) throws {
        let fixtureRoot = root.appendingPathComponent("memory-pressure-reclaim")
        try FileManager.default.createDirectory(at: fixtureRoot, withIntermediateDirectories: true)
        let width = 32, height = 24
        var bytes = [UInt8](repeating: 0, count: width * height * 3)
        for y in 0..<height {
            for x in 0..<width {
                let offset = (y * width + x) * 3
                bytes[offset] = UInt8((x * 255) / max(1, width - 1))
                bytes[offset + 1] = UInt8((y * 255) / max(1, height - 1))
                bytes[offset + 2] = UInt8(((x + y) * 255) / max(1, width + height - 2))
            }
        }
        let gradient = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24,
            bytesPerRow: width * 3, space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(bytes) as CFData)!, decode: nil,
            shouldInterpolate: false, intent: .defaultIntent
        )!
        let photo = fixtureRoot.appendingPathComponent("reclaim.png")
        try writeRasterFixture(gradient, to: photo, type: "public.png" as CFString)

        let model = makeRasterModel(root: fixtureRoot, lut: lut)
        model.open(photo)
        try waitForRender(model, "memory-pressure initial open")
        model.selectFilm(lut.path)
        model.settings.exposure = 0.35
        model.settings.contrast = 1.2
        model.settings.rotateGeometry(clockwise: true)
        try check(model.saveEdits(), "memory-pressure edits save to history")
        try waitForRender(model, "memory-pressure edited exact render")

        let sample = model.sampleInspectionAfter(atOutputPoint: CGPoint(x: 0.5, y: 0.5))
        try check(sample != nil, "inspection sampler produces a color sample before reclaim")
        let overlay = InspectionOverlayRenderer.shared.render(model.result!.image, mode: .sketchLuminance)
        try check(overlay != nil, "inspection overlay renders before reclaim")
        model.setSharpenMaskPreview(true)
        let maskDeadline = Date().addingTimeInterval(30)
        while (model.sharpenMaskOverlay == nil || model.sharpenMaskCacheBytes == 0) && Date() < maskDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        final class ObservationFlag: @unchecked Sendable { var fired = false }
        let livePreviewObservation = ObservationFlag()
        let initialObservedPreview = withObservationTracking {
            model.liveMasterRecipePreview(for: MasterRecipe.hamadaDaylightV2.id)
        } onChange: {
            livePreviewObservation.fired = true
        }
        try check(initialObservedPreview == nil, "initial mount before .onAppear returns nil live preview")
        model.setMasterRecipePreviewPanelVisible(true)
        model.scheduleMasterRecipePreviews(immediate: true)
        let recipePreviewDeadline = Date().addingTimeInterval(30)
        while model.masterRecipePreviews.count < MasterRecipe.selectableRecipes.count && Date() < recipePreviewDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.masterRecipePreviews.count == MasterRecipe.selectableRecipes.count,
                  "live master recipe previews render all 13 selectable thumbnails off UI thread before reclaim")
        try check(livePreviewObservation.fired,
                  "liveMasterRecipePreview must subscribe to @Observable masterRecipePreviews on initial mount when cache.key is nil")
        try check(model.liveMasterRecipePreview(for: MasterRecipe.hamadaDaylightV2.id) != nil,
                  "liveMasterRecipePreview returns rendered thumbnail once cache key matches")
        let cachedHamadaPreview = model.masterRecipePreviews[MasterRecipe.hamadaDaylightV2.id]
        model.scheduleMasterRecipePreviews(immediate: true)
        try check(model.masterRecipePreviews[MasterRecipe.hamadaDaylightV2.id] === cachedHamadaPreview,
                  "warm live master recipe preview cache is reused without re-rendering when baseline is unchanged")

        let rasterBytesBeforeRelease = model.queue.sync { model.engine?.cachedRasterBytes ?? 0 }
        try check(rasterBytesBeforeRelease > 0, "raster display + thumbnail caches are populated before releaseSurfaceCaches")
        let rasterBytesAfterRelease = model.queue.sync { () -> Int in
            model.engine?.releaseSurfaceCaches()
            return model.engine?.cachedRasterBytes ?? -1
        }
        try check(rasterBytesAfterRelease == 0,
                  "releaseSurfaceCaches() must clear both displayCache and thumbnailDisplayCache (got \(rasterBytesAfterRelease) bytes)")
        model.schedule(forceExact: true)
        try waitForRender(model, "re-populate raster cache after releaseSurfaceCaches check")

        model.setMasterRecipePreviewPanelVisible(false)
        model.settings.rotateGeometry(clockwise: true)
        model.schedule(forceExact: true)
        try check(model.masterRecipePreviews.isEmpty,
                  "changing baseline while panel is closed must clear stale master recipe previews immediately")
        try waitForRender(model, "rotated render while panel closed")
        model.setMasterRecipePreviewPanelVisible(true)
        let rebuildDeadline = Date().addingTimeInterval(30)
        while model.masterRecipePreviews.count < MasterRecipe.selectableRecipes.count && Date() < rebuildDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.masterRecipePreviews.count == MasterRecipe.selectableRecipes.count,
                  "reopening panel after closed-panel rotation renders fresh 13 selectable thumbnails")

        let beforeQueue = model.queue.sync {
            (hasOriginal: model.originalCache != nil,
             hasGeometryRef: model.geometryReferenceCache != nil,
             hasEngine: model.engine != nil,
             rasterBytes: model.engine?.cachedRasterBytes ?? 0)
        }
        try check(model.exactPreviewCache.totalBytes > 0, "exactPreviewCache is populated before reclaim")
        try check(model.completedEditPreview != nil, "completedEditPreview is populated before reclaim")
        try check(InspectionSamplerCache.shared.entryCount > 0, "InspectionSamplerCache is populated before reclaim")
        try check(InspectionOverlayRenderer.shared.entryCount > 0, "InspectionOverlayRenderer is populated before reclaim")
        try check(model.sharpenMaskOverlay != nil && model.sharpenMaskCacheBytes > 0,
                  "sharpen-mask cache is populated before reclaim")
        try check(beforeQueue.hasOriginal && beforeQueue.hasGeometryRef && beforeQueue.hasEngine && beforeQueue.rasterBytes > 0,
                  "render-queue caches (original, geometry reference, engine display buffer) are populated before reclaim")

        let beforeResult = model.result!
        let beforeNeutral = model.neutral!
        let beforeResultPixels = pixels(beforeResult.image)
        let beforeNeutralPixels = pixels(beforeNeutral.image)
        let beforeHistogram = beforeResult.histogram
        let beforeSettings = model.settings
        let beforeFilmID = model.selectedFilmID
        let beforeFile = model.file
        let beforeSourceRevision = model.sourceRevision
        let beforeCommittedEdit = model.committedEdit
        let beforeCanUndo = model.canUndoAdjustment
        let beforeHistoryRevision = model.adjustmentHistoryRevision
        try check(beforeCanUndo, "saved edit establishes undoable adjustment history")

        model.reclaimPreviewCaches()
        let afterQueue = model.queue.sync {
            (hasOriginal: model.originalCache != nil,
             hasGeometryRef: model.geometryReferenceCache != nil,
             hasEngine: model.engine != nil)
        }
        try check(model.exactPreviewCache.totalBytes == 0, "reclaim clears exactPreviewCache")
        try check(model.completedEditPreview == nil, "reclaim clears completedEditPreview")
        try check(InspectionSamplerCache.shared.entryCount == 0, "reclaim clears InspectionSamplerCache")
        try check(InspectionOverlayRenderer.shared.entryCount == 0, "reclaim clears InspectionOverlayRenderer")
        try check(model.sharpenMaskOverlay == nil && !model.sharpenMaskPreviewActive && model.sharpenMaskCacheBytes == 0,
                  "reclaim clears sharpen-mask preview cache")
        try check(model.masterRecipePreviews.isEmpty,
                  "reclaim clears live master recipe previews to static fallback")
        model.setMasterRecipePreviewPanelVisible(false)
        try check(!afterQueue.hasOriginal && !afterQueue.hasGeometryRef && !afterQueue.hasEngine,
                  "reclaim clears render-queue caches and releases RenderEngine on the render queue")
        try check(HDRSourceCache.shared.bytes == 0, "reclaim clears shared HDRSourceCache")

        try check(model.result?.image === beforeResult.image && model.neutral?.image === beforeNeutral.image,
                  "reclaim preserves currently displayed result and neutral frames")
        try check(model.settings == beforeSettings && model.selectedFilmID == beforeFilmID &&
                  model.file == beforeFile && model.sourceRevision == beforeSourceRevision &&
                  model.committedEdit == beforeCommittedEdit &&
                  model.canUndoAdjustment == beforeCanUndo &&
                  model.adjustmentHistoryRevision == beforeHistoryRevision &&
                  model.error == nil,
                  "reclaim preserves edit settings, history and file identity")

        model.schedule(forceExact: true)
        try waitForRender(model, "post-reclaim exact re-render")
        let rebuiltQueue = model.queue.sync {
            (hasOriginal: model.originalCache != nil,
             hasGeometryRef: model.geometryReferenceCache != nil,
             hasEngine: model.engine != nil)
        }
        try check(rebuiltQueue.hasOriginal && rebuiltQueue.hasGeometryRef && rebuiltQueue.hasEngine &&
                  model.exactPreviewCache.totalBytes > 0,
                  "following exact render rebuilds preview and engine caches")
        try check(pixels(model.result!.image) == beforeResultPixels &&
                  pixels(model.neutral!.image) == beforeNeutralPixels &&
                  model.result!.histogram == beforeHistogram,
                  "following exact render matches pre-reclaim pixels and histogram")

        model.settings.exposure = 0.65
        model.launchNextRender()
        try check(model.workerActive, "in-flight safety check starts a real render on the render queue")
        model.reclaimPreviewCaches()
        try waitForRender(model, "in-flight render during memory-pressure reclaim")
        let postInFlightQueue = model.queue.sync {
            (hasOriginal: model.originalCache != nil,
             hasGeometryRef: model.geometryReferenceCache != nil,
             hasEngine: model.engine != nil)
        }
        let expectedInFlight = try RenderEngine().render(photo, settings: model.settings, lut: lut,
                                                         edge: model.renderPreviewLongEdge, viewportPreview: true)!
        try check(pixels(model.result!.image) == pixels(expectedInFlight.image),
                  "in-flight render during reclaim publishes the exact updated pixels without blanking")
        try check(model.exactPreviewCache.totalBytes == 0 &&
                  !postInFlightQueue.hasOriginal && !postInFlightQueue.hasGeometryRef && !postInFlightQueue.hasEngine,
                  "reclaim queued behind an in-flight render still clears caches once the render finishes")
        print("PASS: Memory-pressure reclaim clears rebuildable caches, preserves displayed/edit state and reproduces exact pixels")
    }

    static func stage1ResponsivenessChecks(root: URL, input raw: URL) throws {
        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("stage1-looks"),
            editDirectory: root.appendingPathComponent("stage1-edits"),
            batchDirectory: root.appendingPathComponent("stage1-batch")
        )
        model.updatePreviewLongEdge(1000)
        model.open(raw)
        try waitForRender(model, "stage1 initial RAW open")

        // 1. Collapsed scopes must not eagerly materialize a GPU surface into a CPU CGImage.
        if let frame = model.result, frame.gpuSurface != nil {
            try check(!model.scopesPanelExpanded && !frame.hasMaterializedCGImage,
                      "collapsed scopes leave GPU surface unmaterialized on main thread")
        }

        // 2. Non-identity geometry outside geometryDraft must use .interactive pass while dragging.
        model.settings.setGeometry(.straightenDegrees, to: 2.0)
        try waitForRender(model, "stage1 non-identity geometry settle")
        model.setInteracting(true)
        model.settings.exposure = 0.5
        let interactiveDeadline = Date().addingTimeInterval(30)
        while (model.workerActive || model.scheduler.hasPending) && Date() < interactiveDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(model.status.hasPrefix(L10n.text("交互预览")),
                  "non-identity geometry outside geometryDraft renders with interactive pass during drag (got \(model.status))")
        model.setInteracting(false)
        try waitForRender(model, "stage1 post-drag exact settle")

        // 3. Soft memory-pressure reclaim (releaseEngine: false) preserves warm engine & originalCache.
        model.reclaimPreviewCaches(releaseEngine: false)
        let afterSoftReclaim = model.queue.sync {
            (hasOriginal: model.originalCache != nil, hasEngine: model.engine != nil)
        }
        try check(model.exactPreviewCache.totalBytes == 0 && model.completedEditPreview == nil,
                  "soft memory-pressure reclaim clears secondary preview caches")
        try check(afterSoftReclaim.hasOriginal && afterSoftReclaim.hasEngine,
                  "soft memory-pressure reclaim retains warm engine and originalCache")

        // 4. Superseding an in-flight exact WB render with an interactive drag cancels cleanly without error.
        let asShotTemp = model.settings.asShotWhiteBalance?.temperature ?? 5500
        model.settings.set(.temperature, to: asShotTemp - 1800)
        model.launchNextRender()
        let startedExact = model.workerActive
        model.setInteracting(true)
        model.settings.exposure = 0.85
        let cancelDeadline = Date().addingTimeInterval(30)
        while (model.workerActive || model.scheduler.hasPending) && Date() < cancelDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(startedExact && model.error == nil && !model.previewOutdated && model.result != nil,
                  "cancelling superseded exact WB render produces no error and publishes queued interactive frame")
        model.setInteracting(false)
        try waitForRender(model, "stage1 post-cancel exact settle")
        print("PASS: Stage 1 responsiveness checks (collapsed scopes, geometry interactive pass, soft reclaim, exact cancellation)")
    }

    static func analogResetHostChecks(root: URL, source: URL) throws {
        defer { EditorModel.analogAvailabilityOverride = nil }
        for available in [false, true] {
            EditorModel.analogAvailabilityOverride = available
            for scope in [EditorResetScope.all, .group(.looks)] {
                let model = EditorModel(lookDirectory: root.appendingPathComponent("analog-reset-looks-\(available)"),
                                        editDirectory: root.appendingPathComponent("analog-reset-edits-\(available)"),
                                        batchDirectory: root.appendingPathComponent("analog-reset-batch-\(available)"))
                model.file = source
                model.debounceTimer?.cancel(); model.debounceTimer = nil
                var diffusion = OpticalDiffusionSettings(); diffusion.enabled = true; diffusion.intensity = 1.5
                var film = FilmEmulsionSettings(); film.enabled = true; film.stock = "Portra 400"
                model.settings.opticalDiffusionSettings = diffusion
                model.settings.filmEmulsionSettings = film
                model.settings.exposure = 1
                let result = model.prepareReset(scope: scope)
                if !available && scope == .group(.looks) {
                    try check(result == .unchanged && model.settings.opticalDiffusionSettings == diffusion &&
                              model.settings.filmEmulsionSettings == film,
                              "looks-group reset without an engine leaves saved Analog data and changes nothing")
                    continue
                }
                guard case .prepared(let prepared) = result else {
                    throw Failure(message: "analog reset must prepare (available=\(available), scope=\(scope)): \(result)")
                }
                try check(model.commitReset(prepared), "analog reset commits (available=\(available), scope=\(scope))")
                if available {
                    try check(model.settings.opticalDiffusion == nil && model.settings.filmEmulsion == nil,
                              "reset clears Analog when the engine is registered (scope=\(scope))")
                } else {
                    try check(model.settings.opticalDiffusionSettings == diffusion && model.settings.filmEmulsionSettings == film,
                              "reset keeps saved Analog data without an engine (scope=\(scope))")
                }
                if scope == .all { try check(model.settings.exposure == 0, "all-reset still clears other fields") }
            }
        }
    }

    static func resetTransactionChecks(root: URL, source: URL, otherSource: URL) throws {
        let model = EditorModel(lookDirectory: root.appendingPathComponent("reset-looks"),
                                editDirectory: root.appendingPathComponent("reset-edits"),
                                batchDirectory: root.appendingPathComponent("reset-batch"))
        model.file = source
        model.debounceTimer?.cancel(); model.debounceTimer = nil
        func prepared(_ scope: EditorResetScope) throws -> EditorModel.PreparedReset {
            guard case .prepared(let value) = model.prepareReset(scope: scope) else {
                throw Failure(message: "reset must prepare: \(scope)")
            }
            return value
        }
        try check(model.prepareReset(scope: .group(.light)) == .unchanged &&
                  model.scheduler.latest == nil && model.saveWork == nil && !model.dirty,
                  "unchanged reset creates no render or save request")
        model.updatingMetadata = true
        var invalidEffects = PhotoEffectsSettings(); invalidEffects.grainSize = .nan
        model.settings.photoEffects = invalidEffects
        model.updatingMetadata = false
        guard case .blocked(.adjustment(.invalidSnapshot)) = model.prepareReset(scope: .group(.light)) else {
            throw Failure(message: "invalid disabled effect must block an unrelated reset")
        }
        try check(model.scheduler.latest == nil && model.saveWork == nil && !model.dirty,
                  "invalid complete snapshot cannot enqueue partial reset")
        model.updatingMetadata = true; model.settings.photoEffects = nil; model.updatingMetadata = false
        model.settings.exposure = 1.25
        let snapshot = model.editState(settings: model.settings), revision = model.editRevision
        let request = model.scheduler.latest!.id, save = model.saveWork
        let light = try prepared(.group(.light))
        try check(model.editState(settings: model.settings) == snapshot && model.editRevision == revision &&
                  model.scheduler.latest!.id == request && model.saveWork === save,
                  "preparing a candidate is pure")
        try check(model.commitReset(light) && model.settings.exposure == 0 &&
                  model.scheduler.latest!.id == request + 1 && model.dirty,
                  "reset commits once through the normal edit scheduler")
        try check(!model.commitReset(light), "a consumed revision cannot overwrite a new edit")
        model.settings.exposure = 2
        let processing = try prepared(.tool(.exposure))
        let originalProcessing = model.settings.processing
        model.settings.processing = originalProcessing == .legacy ? .current : .legacy
        try check(!model.commitReset(processing), "processing identity change invalidates a prepared current-tool reset")
        model.settings.processing = originalProcessing
        let stale = try prepared(.group(.light))
        model.settings.saturation = 1.11
        try check(!model.commitReset(stale) && model.settings.exposure == 2,
                  "old revision is rejected")
        let switched = try prepared(.group(.light))
        model.file = otherSource
        try check(!model.commitReset(switched), "changed source is rejected")
        model.file = source
        let metadata = try prepared(.group(.light)), metadataRevision = model.editRevision
        model.updatingMetadata = true
        model.settings.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 7))
        model.updatingMetadata = false
        try check(model.editRevision == metadataRevision && !model.commitReset(metadata),
                  "same-revision WB metadata change requires preparation again")
        let identity = try prepared(.group(.light))
        try Data("source changed".utf8).write(to: source)
        try check(!model.commitReset(identity), "replaced source file identity is rejected")

        let lut = root.appendingPathComponent("reset.cube")
        try Data("fixture".utf8).write(to: lut)
        model.films = [Film(name: "Reset fixture", url: lut)]
        model.selectFilm(lut.path)
        let keepFilm = try prepared(.group(.light))
        try check(model.commitReset(keepFilm) && model.selectedFilmID == lut.path &&
                  model.editState(settings: model.settings).filmID == "builtin:reset.cube",
                  "ordinary reset preserves UI film ID while persistence keeps storage ID")
        let legacyHamadaData = try JSONEncoder().encode(MasterRecipe.hamadaDaylightV2)
        var legacyHamadaRow = try JSONSerialization.jsonObject(with: legacyHamadaData) as! [String: Any]
        legacyHamadaRow["settingsVersion"] = 5
        legacyHamadaRow.removeValue(forKey: "opticalDiffusion")
        legacyHamadaRow.removeValue(forKey: "filmEmulsion")
        let legacyHamada = try JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: legacyHamadaRow))
        model.selectMasterRecipe(legacyHamada)
        model.settings.strength = 0.5
        let refinedTone = model.settings.renderToneSettings
        let refinedCurve = model.settings.renderCurveSettings
        let conversions = model.resetConversions(try prepared(.tool(.recipe)))
        try check(conversions.contains(L10n.text("曲线")) && conversions.contains(L10n.text("颜色分级")),
                  "legacy recipe reset reports modern materialized controls")
        model.selectFilm(lut.path)
        try check(model.settings.masterRecipeID == nil && model.selectedFilmID == lut.path &&
                  model.settings.toneSettings == refinedTone && model.settings.curveSettings == refinedCurve,
                  "direct film selection uses the same lossless recipe conversion for legacy records")
        model.selectMasterRecipe(legacyHamada)
        model.settings.exposure = 4; model.settings.strength = 2
        let beforeBlockedSelection = model.settings
        model.selectFilm(lut.path)
        try check(model.settings == beforeBlockedSelection && model.selectedFilmID.isEmpty && model.resetBlockedMessage != nil,
                  "unrepresentable legacy film selection keeps the original edit and reports the block")
        model.settings = Adjustments(); model.settings.exposure = 0.45
        model.selectMasterRecipe(.hamadaDaylightV2)
        model.settings.strength = 0.5
        try check(model.resetConversions(try prepared(.tool(.recipe))).isEmpty,
                  "v6 recipe cancel does not materialize style controls")
        model.selectFilm(lut.path)
        try check(model.settings.masterRecipeID == nil && model.settings.recipeOverlay == nil &&
                  model.selectedFilmID == lut.path && model.settings.exposure == 0.45 &&
                  model.settings.toneSettings.isIdentity && model.settings.curveSettings.isIdentity,
                  "v6 film selection clears recipe overlay and style controls while preserving base exposure")
        model.selectMasterRecipe(.hamadaDaylightV2)
        let looks = try prepared(.group(.looks))
        let beforeLooks = model.scheduler.latest!.id
        try check(model.commitReset(looks) && model.selectedFilmID.isEmpty &&
                  model.settings.masterRecipeID == nil && model.editState(settings: model.settings).masterRecipeID == nil &&
                  model.scheduler.latest!.id == beforeLooks + 1,
                  "looks reset clears recipe and film together with one request")
        model.selectFilm(lut.path)
        try check(model.commitReset(try prepared(.all)) && model.selectedFilmID.isEmpty &&
                  model.settings.masterRecipeID == nil && model.settings.exposure == 0,
                  "all reset clears every look identity")
        try check(model.saveEdits(), "reset state persists")
        model.settings.setHSL(.hue, channel: 2, value: 25)
        model.settings.setHSL(.hue, channel: 3, value: 30)
        try check(model.commitReset(try prepared(.hslColor(2))) &&
                  model.settings.hslSettings.value(.hue, channel: 2) == 0 &&
                  model.settings.hslSettings.value(.hue, channel: 3) == 30,
                  "HSL color reset preserves other channels")
        try check(model.commitReset(try prepared(.hslAll)) && model.settings.hslSettings.isIdentity,
                  "all HSL reset uses the same transaction")

        var geometry = GeometrySettings(); geometry.cropWidth = 0.75
        var lens = LensCorrectionSettings(); lens.mode = .manual; lens.profileID = "saved-disabled-profile"
        model.geometryDraft = MacGeometryDraft(geometry: geometry, lens: lens)
        try check(model.prepareReset(scope: .all) == .blocked(.geometryDraftActive) &&
                  model.prepareReset(scope: .group(.light)) == .blocked(.geometryDraftActive),
                  "active geometry draft blocks committed and all resets")
        let staleDraftReset = try prepared(.group(.geometry))
        model.geometryDraft!.geometry.cropWidth = 0.5
        try check(!model.commitReset(staleDraftReset) && model.geometryDraftSettings.cropWidth == 0.5,
                  "changed draft requires preparation again even without a committed revision change")
        let draftReset = try prepared(.group(.geometry))
        let committed = model.settings, draftRequest = model.scheduler.latest!.id, oldSave = model.saveWork
        try check(model.commitReset(draftReset) && model.settings == committed &&
                  model.geometryDraftSettings.isIdentity && model.lensDraftSettings == LensCorrectionSettings() &&
                  model.saveWork === oldSave && model.scheduler.latest!.id == draftRequest + 1,
                  "geometry reset updates geometry and disabled lens metadata only in the draft")
        let unchangedRequest = model.scheduler.latest!.id
        try check(model.prepareReset(scope: .group(.geometry)) == .unchanged &&
                  model.scheduler.latest!.id == unchangedRequest && model.saveWork === oldSave,
                  "unchanged draft reset produces no request")
        model.geometryDraft = nil
        model.settings.exposure = 1
        let failed = try prepared(.group(.light))
        let oldSaveWork = model.saveWork
        let directory = root.appendingPathComponent("reset-edits")
        let backup = root.appendingPathComponent("reset-edits-backup")
        try FileManager.default.moveItem(at: directory, to: backup)
        try Data().write(to: directory)
        try check(model.commitReset(failed) && !model.saveEdits() && model.dirty && model.saveError != nil &&
                  model.settings.exposure == 0,
                  "failed reset autosave retains candidate, dirty and visible error")
        oldSaveWork?.perform()
        try check(model.settings.exposure == 0 && model.dirty,
                  "older queued save cannot restore pre-reset state")
        try FileManager.default.removeItem(at: directory)
        try FileManager.default.moveItem(at: backup, to: directory)
        try check(model.saveEdits() && !model.dirty && model.saveError == nil &&
                  MacEditPersistence(directory: directory).state(for: source)?.settings.exposure == 0,
                  "failed reset save can retry the candidate")

        let migrationStore = try MacEditPersistence(directory: directory)
        var legacySettings = Adjustments(); legacySettings.processing = .c5; legacySettings.exposure = 0.7; legacySettings.saturation = 1.12
        let legacyState = MacPhotoEditState(settings: legacySettings, filmID: "")
        try migrationStore.save(source, state: legacyState)
        var migratedSettings = legacySettings; migratedSettings.processing = .v3
        let migratedState = MacPhotoEditState(settings: migratedSettings, filmID: "")
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002, detailRMSE: 0.001, evaluations: 20)
        let migratedRecord = try migrationStore.commitProcessingMigration(expected: try migrationStore.readState(for: source),
                                                                          candidate: migratedState, quality: quality)
        model.editStore = migrationStore
        model.adjustmentSession = AdjustmentTransferSession(store: migrationStore)
        model.committedEdit = migratedRecord
        model.adjustmentSession?.adoptProcessingMigration(migratedRecord)
        model.processingMigrationReceipt = try migrationStore.processingMigration(for: source)
        model.updatingMetadata = true; model.settings = migratedSettings; model.selectedFilmID = ""; model.updatingMetadata = false
        model.dirty = false; model.saveWork?.cancel(); model.saveWork = nil
        try check(model.processingMigrationReceipt?.status == .migrated && model.canRollbackProcessingMigration &&
                  model.processingMigrationStatus != nil,
                  "migrated receipt enables rollback and status in EditorModel")
        let partialReset = try prepared(.group(.light))
        try check(model.commitReset(partialReset) && model.saveEdits() &&
                  model.processingMigrationReceipt?.status == .migrated &&
                  (try migrationStore.processingMigration(for: source)?.status) == .migrated,
                  "partial group reset preserves migration receipt in memory and on disk")
        let fullReset = try prepared(.all)
        try check(model.commitReset(fullReset) && model.saveEdits() &&
                  model.processingMigrationReceipt == nil && !model.canRollbackProcessingMigration &&
                  model.processingMigrationStatus == nil &&
                  (try migrationStore.state(for: source))?.settings.processing == .v3 &&
                  (try migrationStore.processingMigration(for: source)) == nil,
                  "reset all persists neutral current record and clears migration receipt in EditorModel memory and on disk")
        do {
            _ = try migrationStore.rollbackProcessingMigration(expected: try migrationStore.readState(for: source))
            throw Failure(message: "rollback after reset all must throw expired")
        } catch AdjustmentCommitError.expired { }
        try check(try MacEditPersistence(directory: directory).processingMigration(for: source) == nil,
                  "cleared migration receipt stays nil after reopening EditPersistence")
        model.undoAdjustment()
        try check(model.settings.saturation == 1.12 && model.processingMigrationReceipt == nil &&
                  !model.canRollbackProcessingMigration && model.processingMigrationStatus == nil &&
                  (try migrationStore.processingMigration(for: source)) == nil,
                  "undoing reset all restores pre-reset adjustments while keeping migration receipt nil")
        do {
            _ = try migrationStore.rollbackProcessingMigration(expected: try migrationStore.readState(for: source))
            throw Failure(message: "rollback after undoing reset all must stay expired")
        } catch AdjustmentCommitError.expired { }
        print("PASS: EditorModel reset preparation, stale guards, single commit, draft boundary and retry")
    }

    // 换用白平衡的说明要跟着成功的画面走，诊断记录才写得出来。
    private static func x3fReplacedWhiteBalanceChecks(root: URL) throws {
        guard RenderEngine.x3fAvailable else { return }
        // 这张合成照片随 x3f_render_tests 一起生成在核心的构建目录里。
        let buildDir = ProcessInfo.processInfo.environment["RAWLAB_BUILD_DIR"].map { URL(fileURLWithPath: $0) }
            ?? URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .appendingPathComponent("../../../lutools/build-macos").standardizedFileURL
        let fixture = buildDir.appendingPathComponent("synthetic-merrill.x3f")
        var photo = try Data(contentsOf: fixture)
        photo.replaceSubrange(40..<72, with: Data("ColorTemp".utf8) + Data(count: 23))
        let replaced = root.appendingPathComponent("color-temp.x3f")
        try photo.write(to: replaced)
        var settings = Adjustments()
        settings.x3fMode = .normal
        let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let notice = try engine.render(replaced, settings: settings, lut: nil, edge: 32)?.x3fNotice
        try check(notice?.contains("ColorTemp") == true && notice?.contains("Auto") == true,
                  "a frame with a replaced X3F white balance names both settings, got \(notice ?? "no frame")")
        try check(try engine.render(fixture, settings: settings, lut: nil, edge: 32)?.x3fNotice == "",
                  "the note does not reach the next photo")
    }

    private static func x3fOpenRepairFailureAndLedgerChecks(root: URL) throws {
        let roDir = root.appendingPathComponent("x3f-ro-edits")
        let roX3f = root.appendingPathComponent("readonly-open.X3F")
        try Data("x3f-ro-open".utf8).write(to: roX3f)
        var broken = Adjustments()
        broken.x3fMode = .normal
        broken.exposure = 0.6
        broken.aiDenoiseEnabled = true
        broken.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, profileID: "sigma-45", vignetting: true)
        try MacEditPersistence(directory: roDir).save(roX3f, state: MacPhotoEditState(settings: broken, filmID: ""))

        let fm = FileManager.default
        try fm.setAttributes([.posixPermissions: 0o555], ofItemAtPath: roDir.path)
        defer { try? fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: roDir.path) }

        let roModel = EditorModel(
            lookDirectory: root.appendingPathComponent("looks"),
            editDirectory: roDir,
            batchDirectory: root.appendingPathComponent("x3f-ro-batch")
        )
        roModel.open(roX3f)
        try check(roModel.file == roX3f,
                  "EditorModel.open must still open legacy normal X3F when repair write-back fails")
        try check(!roModel.settings.aiDenoiseEnabled && !roModel.settings.lensSettings.isEnabled &&
                  roModel.settings.exposure == 0.6 && roModel.settings.lensCorrection?.profileID == "sigma-45",
                  "EditorModel.open keeps repaired settings in memory when repair write-back fails")
        try check(roModel.saveError == nil && !roModel.dirty,
                  "EditorModel.open does not surface a save-error banner or dirty state when open-repair cannot write")

        try fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: roDir.path)
        roModel.settings.exposure = 1.25
        try check(roModel.saveEdits() && roModel.saveError == nil && !roModel.dirty,
                  "Later user edit saves once store is writable")
        let persistedRaw = try Data(contentsOf: roDir.appendingPathComponent("edits.json"))
        let persistedText = String(decoding: persistedRaw, as: UTF8.self)
        try check(!persistedText.contains("\"aiDenoiseEnabled\":true") &&
                  !persistedText.contains("\"distortion\":true"),
                  "Persisted edits.json clears stale AI and lens flags after later user edit")
        let persistedRead = try MacEditPersistence(directory: roDir).readState(for: roX3f)
        try check(persistedRead.state?.settings.exposure == 1.25 &&
                  persistedRead.state?.settings.lensCorrection?.profileID == "sigma-45",
                  "Persisted record retains the user edit and non-flag lens preferences")

        let ledgerDir = root.appendingPathComponent("x3f-ledger-edits")
        let ledgerX3f = root.appendingPathComponent("ledger-sync.X3F")
        let otherArw = root.appendingPathComponent("ledger-other.ARW")
        try Data("x3f-ledger".utf8).write(to: ledgerX3f)
        try Data("arw-ledger".utf8).write(to: otherArw)
        let ledgerModel = EditorModel(
            lookDirectory: root.appendingPathComponent("looks"),
            editDirectory: ledgerDir,
            batchDirectory: root.appendingPathComponent("x3f-ledger-batch")
        )
        ledgerModel.open(ledgerX3f)
        ledgerModel.settings.exposure = 0.5
        try check(ledgerModel.saveEdits(), "initial edit to 0.5 saves and populates ledger")
        ledgerModel.open(otherArw)

        var externalBroken = broken
        externalBroken.exposure = 1.0
        try MacEditPersistence(directory: ledgerDir).save(ledgerX3f, state: MacPhotoEditState(settings: externalBroken, filmID: ""))

        let genBefore = ledgerModel.adjustmentSession?.editGeneration(for: ledgerX3f) ?? 0
        ledgerModel.open(ledgerX3f)
        let genAfter = ledgerModel.adjustmentSession?.editGeneration(for: ledgerX3f) ?? 0
        try check(genAfter > genBefore, "EditorModel.open repair advances adjustmentSession editGeneration")
        try check(ledgerModel.settings.exposure == 1.0 && !ledgerModel.settings.aiDenoiseEnabled && !ledgerModel.settings.lensSettings.isEnabled,
                  "EditorModel.open restores repaired external record")

        ledgerModel.settings.exposure = 0.5
        _ = ledgerModel.saveEditsAsync()
        try check(ledgerModel.saveEdits(), "saving back to previously known 0.5 after open-repair must succeed")
        let finalDisk = try MacEditPersistence(directory: ledgerDir).readState(for: ledgerX3f)
        try check(finalDisk.state?.settings.exposure == 0.5 && finalDisk.state?.settings.aiDenoiseEnabled == false,
                  "editing back to previously known exposure after open-repair persists to disk instead of returning unchanged")
        print("PASS: EditorModel open-repair write failure recovery and ledger sync")
    }
    private static func writeSyntheticBayerDNG(width: Int, height: Int, signal: UInt16, to url: URL) throws {
        let stripBytes = UInt32(width * height * 2)
        func putU16(_ dst: inout [UInt8], _ off: Int, _ v: UInt16) {
            dst[off] = UInt8(v & 0xff); dst[off + 1] = UInt8((v >> 8) & 0xff)
        }
        func putU32(_ dst: inout [UInt8], _ off: Int, _ v: UInt32) {
            dst[off] = UInt8(v & 0xff); dst[off + 1] = UInt8((v >> 8) & 0xff)
            dst[off + 2] = UInt8((v >> 16) & 0xff); dst[off + 3] = UInt8((v >> 24) & 0xff)
        }
        struct Tag { let id: UInt16; let type: UInt16; let count: UInt32; var data: [UInt8] }
        func t16(_ id: UInt16, _ vals: [UInt16]) -> Tag {
            var d = [UInt8](repeating: 0, count: vals.count * 2)
            for (i, v) in vals.enumerated() { putU16(&d, i * 2, v) }
            return Tag(id: id, type: 3, count: UInt32(vals.count), data: d)
        }
        func t32(_ id: UInt16, _ vals: [UInt32]) -> Tag {
            var d = [UInt8](repeating: 0, count: vals.count * 4)
            for (i, v) in vals.enumerated() { putU32(&d, i * 4, v) }
            return Tag(id: id, type: 4, count: UInt32(vals.count), data: d)
        }
        func tBytes(_ id: UInt16, _ vals: [UInt8]) -> Tag { Tag(id: id, type: 1, count: UInt32(vals.count), data: vals) }
        func tAscii(_ id: UInt16, _ s: String) -> Tag {
            let d = Array(s.utf8) + [0]
            return Tag(id: id, type: 2, count: UInt32(d.count), data: d)
        }
        func tRationals(_ id: UInt16, _ type: UInt16, _ pairs: [(Int32, Int32)]) -> Tag {
            var d = [UInt8](repeating: 0, count: pairs.count * 8)
            for (i, p) in pairs.enumerated() {
                putU32(&d, i * 8, UInt32(bitPattern: p.0))
                putU32(&d, i * 8 + 4, UInt32(bitPattern: p.1))
            }
            return Tag(id: id, type: type, count: UInt32(pairs.count), data: d)
        }
        var tags: [Tag] = [
            t32(254, [0]), t32(256, [UInt32(width)]), t32(257, [UInt32(height)]),
            t16(258, [16]), t16(259, [1]), t16(262, [32803]),
            tAscii(271, "RawLab"), tAscii(272, "OpenPerfTest"),
            t32(273, [0]), t16(274, [1]), t16(277, [1]),
            t32(278, [UInt32(height)]), t32(279, [stripBytes]), t16(284, [1]),
            t16(33421, [2, 2]), tBytes(33422, [0, 1, 1, 2]),
            tBytes(50706, [1, 4, 0, 0]), tBytes(50707, [1, 3, 0, 0]),
            tAscii(50708, "RawLab OpenPerfTest"),
            tBytes(50710, [0, 1, 2]), t16(50711, [1]), t16(50713, [1, 1]),
            tRationals(50714, 5, [(64, 1)]), t32(50717, [4095]),
            tRationals(50721, 10, [
                (32406, 10000), (-15372, 10000), (-4986, 10000),
                (-9689, 10000), (18758, 10000), (415, 10000),
                (557, 10000), (-2040, 10000), (10570, 10000)
            ]),
            tRationals(50728, 5, [(1, 2), (1, 1), (2, 3)]),
            t16(50778, [21]),
        ]
        var cursor = 8 + 2 + tags.count * 12 + 4
        var offsets = [Int](repeating: 0, count: tags.count)
        for i in tags.indices where tags[i].data.count > 4 {
            offsets[i] = cursor
            cursor += (tags[i].data.count + 1) & ~1
        }
        let stripOffset = (cursor + 15) & ~15
        if let idx = tags.firstIndex(where: { $0.id == 273 }) {
            putU32(&tags[idx].data, 0, UInt32(stripOffset))
        }
        var header = [UInt8](repeating: 0, count: stripOffset)
        header[0] = 0x49; header[1] = 0x49
        putU16(&header, 2, 42); putU32(&header, 4, 8)
        putU16(&header, 8, UInt16(tags.count))
        for i in tags.indices {
            let off = 10 + i * 12
            putU16(&header, off, tags[i].id); putU16(&header, off + 2, tags[i].type)
            putU32(&header, off + 4, tags[i].count)
            if tags[i].data.count <= 4 {
                for j in tags[i].data.indices { header[off + 8 + j] = tags[i].data[j] }
            } else {
                putU32(&header, off + 8, UInt32(offsets[i]))
                for j in tags[i].data.indices { header[offsets[i] + j] = tags[i].data[j] }
            }
        }
        var data = Data(capacity: stripOffset + Int(stripBytes))
        data.append(contentsOf: header)
        let lo = UInt8(signal & 0xff), hi = UInt8((signal >> 8) & 0xff)
        var row = [UInt8](repeating: 0, count: width * 2)
        for x in 0..<width { row[x * 2] = lo; row[x * 2 + 1] = hi }
        for _ in 0..<height { data.append(contentsOf: row) }
        try data.write(to: url, options: .atomic)
    }

    static func largeRawOpenLatencyChecks(root: URL) throws {
        let dng = root.appendingPathComponent("open-perf-12mp.dng")
        try writeSyntheticBayerDNG(width: 4096, height: 3072, signal: 900, to: dng)
        defer { try? FileManager.default.removeItem(at: dng) }

        let probeLock = NSLock()
        var syncMainThreadProbeCalls = 0
        var asyncBackgroundProbeCalls = 0
        let uneditedModel = EditorModel(lookDirectory: root.appendingPathComponent("open-perf-unedited-looks"),
                                        editDirectory: root.appendingPathComponent("open-perf-unedited-edits"),
                                        batchDirectory: root.appendingPathComponent("open-perf-unedited-batch"))
        uneditedModel.probeCameraRAWSource = { url, proc in
            let onMain = Thread.isMainThread
            probeLock.withLock {
                if onMain { syncMainThreadProbeCalls += 1 }
                else { asyncBackgroundProbeCalls += 1 }
            }
            return try HDRSourceInfo.probeRAW(url, processing: proc)
        }
        uneditedModel.open(dng)
        try check(probeLock.withLock { syncMainThreadProbeCalls == 0 },
                  "SDR RAW open() must not probe camera HDR synchronously on the main thread")
        var sawResultBeforeNeutral = false
        var observedResultIDs: [ObjectIdentifier] = []
        let earlyDeadline = Date().addingTimeInterval(30)
        while (uneditedModel.busy || uneditedModel.result == nil) && uneditedModel.error == nil && Date() < earlyDeadline {
            if let r = uneditedModel.result {
                let rid = ObjectIdentifier(r.storageIdentity)
                if observedResultIDs.last != rid { observedResultIDs.append(rid) }
                if uneditedModel.neutral == nil { sawResultBeforeNeutral = true }
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.002))
        }
        if let finalResult = uneditedModel.result {
            let rid = ObjectIdentifier(finalResult.storageIdentity)
            if observedResultIDs.last != rid { observedResultIDs.append(rid) }
        }
        try check(uneditedModel.error == nil && uneditedModel.result != nil && uneditedModel.neutral != nil,
                  "open-latency 12.6MP unedited RAW must settle cleanly")
        try check(sawResultBeforeNeutral,
                  "opening a RAW must publish result before the 4096px neutral reference finishes")
        try check(observedResultIDs.count >= 2,
                  "progressive cold RAW open must publish fast stage-1 preview then upgrade to exact stage-2 (observed \(observedResultIDs.count) frame(s))")
        let uneditedDecodes = uneditedModel.queue.sync { uneditedModel.engine?.rawDecodeCount ?? 0 }
        try check(uneditedDecodes == 2,
                  "progressive >10.67 MP unedited RAW open decodes stage-1 half-size + stage-2 exact with 0 extra decodes for 4096px reference (got \(uneditedDecodes))")
        uneditedModel.settings.exposure = 0.25
        try waitForRender(uneditedModel, "post-open slider edit on unedited RAW")
        let uneditedDecodesAfterSlider = uneditedModel.queue.sync { uneditedModel.engine?.rawDecodeCount ?? 0 }
        try check(uneditedDecodesAfterSlider == uneditedDecodes,
                  "first slider edit after progressive unedited RAW open reuses warm exact cache with 0 extra decodes (got \(uneditedDecodesAfterSlider))")
        try check(probeLock.withLock { asyncBackgroundProbeCalls == 1 } && uneditedModel.sourceSupportsCameraHDR,
                  "SDR RAW open() probes camera HDR asynchronously on a background thread and publishes sourceSupportsCameraHDR")

        let geomDir = root.appendingPathComponent("open-perf-geom-edits")
        let geomStore = try MacEditPersistence(directory: geomDir)
        var geomSettings = Adjustments()
        geomSettings.rotateGeometry(clockwise: true)
        try geomStore.save(dng, state: MacPhotoEditState(settings: geomSettings, filmID: ""))
        let geomModel = EditorModel(lookDirectory: root.appendingPathComponent("open-perf-geom-looks"),
                                    editDirectory: geomDir,
                                    batchDirectory: root.appendingPathComponent("open-perf-geom-batch"))
        geomModel.engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        geomModel.open(dng)
        try waitForRender(geomModel, "open-latency 12.6MP geometry-edited CPU RAW")
        let geomDecodes = geomModel.queue.sync { geomModel.engine?.rawDecodeCount ?? 0 }
        try check(geomDecodes == 1,
                  "opening a >10.67 MP geometry-edited RAW skips progressive half-size and decodes exact once (got \(geomDecodes))")

        let editedDir = root.appendingPathComponent("open-perf-edited-wb-lens-edits")
        let editedStore = try MacEditPersistence(directory: editedDir)
        var editedSettings = Adjustments()
        editedSettings.set(.temperature, to: 4370)
        editedSettings.set(.tint, to: -24)
        editedSettings.lensCorrection = LensCorrectionSettings(distortion: true, tca: false, autoCrop: true, mode: .automatic, vignetting: false)
        try editedStore.save(dng, state: MacPhotoEditState(settings: editedSettings, filmID: ""))
        let editedModel = EditorModel(lookDirectory: root.appendingPathComponent("open-perf-edited-wb-lens-looks"),
                                      editDirectory: editedDir,
                                      batchDirectory: root.appendingPathComponent("open-perf-edited-wb-lens-batch"))
        editedModel.updatePreviewLongEdge(1000)
        editedModel.open(dng)
        try waitForRender(editedModel, "open-latency edited WB+lens RAW")
        let editedInitialState = editedModel.queue.sync {
            (decodes: editedModel.engine?.rawDecodeCount ?? 0,
             hasOriginal: editedModel.originalCache != nil,
             hasGeometryRef: editedModel.geometryReferenceCache != nil)
        }
        try check(editedInitialState.decodes == 2,
                  "opening a custom-WB + lens-corrected RAW isolates neutral reference so activeEngine decodes stage-1 + stage-2 only (got \(editedInitialState.decodes))")
        try check(!editedInitialState.hasOriginal && editedInitialState.hasGeometryRef,
                  "opening a lens-corrected RAW defers unused lens-off originalCache while populating geometryReferenceCache")
        editedModel.settings.exposure = 0.45
        try waitForRender(editedModel, "post-open slider edit on custom-WB + lens RAW")
        let decodesAfterSlider = editedModel.queue.sync { editedModel.engine?.rawDecodeCount ?? 0 }
        try check(decodesAfterSlider == editedInitialState.decodes,
                  "first slider edit after opening custom-WB + lens RAW reuses warm activeEngine cache with 0 extra decodes (got \(decodesAfterSlider))")
        editedModel.settings.lensCorrection = nil
        try waitForRender(editedModel, "disable lens correction lazily populates originalCache")
        let hasOriginalAfterLensOff = editedModel.queue.sync { editedModel.originalCache != nil }
        try check(hasOriginalAfterLensOff,
                  "disabling lens correction lazily populates originalCache")
        for m in [uneditedModel, geomModel, editedModel] { m.reclaimPreviewCaches(releaseEngine: true); m.queue.sync {} }
        malloc_zone_pressure_relief(nil, 0)
        print("PASS: >10.67 MP RAW open publishes progressive stage-1 before exact stage-2 & neutral, preserves warm activeEngine cache on custom-WB+lens opens, and probes camera HDR off main thread")
    }

    static func warmSessionCacheAndPrefetchChecks(root: URL) throws {
        let folder = root.appendingPathComponent("warm-prefetch-folder")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        let p1 = folder.appendingPathComponent("01.dng")
        let p2 = folder.appendingPathComponent("02.dng")
        let p3 = folder.appendingPathComponent("03.dng")
        try writeSyntheticBayerDNG(width: 4096, height: 3072, signal: 700, to: p1)
        try writeSyntheticBayerDNG(width: 4096, height: 3072, signal: 1100, to: p2)
        try writeSyntheticBayerDNG(width: 4096, height: 3072, signal: 1500, to: p3)

        let editDir = root.appendingPathComponent("warm-prefetch-edits")
        let store = try MacEditPersistence(directory: editDir)
        var p2Settings = Adjustments()
        p2Settings.exposure = 0.35
        p2Settings.contrast = 1.15
        try store.save(p2, state: MacPhotoEditState(settings: p2Settings, filmID: ""))

        let model = EditorModel(lookDirectory: root.appendingPathComponent("warm-prefetch-looks"),
                                editDirectory: editDir,
                                batchDirectory: root.appendingPathComponent("warm-prefetch-batch"))
        model.updatePreviewLongEdge(1000)
        model.updateBrowsingFolderPhotos([p1, p2, p3])

        // 1. Open p1 and wait for idle adjacent prefetch to warm p2.
        model.open(p1)
        try waitForRender(model, "warm-prefetch open p1")
        let p1DecodesAfterInitial = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
        let p1Bytes = model.result!.image.dataProvider!.data! as Data
        let prefetchDeadline = Date().addingTimeInterval(30)
        while model.warmSessionCacheCount < 1 && Date() < prefetchDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(model.warmSessionCacheCount == 1,
                  "idle adjacent prefetch warms next photo p2 into standby LRU cache (count=\(model.warmSessionCacheCount))")

        // 2. Step forward to p2: hits prefetched warm session with 0 foreground decodes (1 exact decode total).
        model.open(p2)
        try waitForRender(model, "warm-prefetch open prefetched p2")
        let p2Decodes = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
        try check(p2Decodes == 1,
                  "opening prefetched p2 adopts exact prefetched session with 0 foreground decodes (got \(p2Decodes))")
        try check(abs(model.settings.exposure - 0.35) < 0.001 && abs(model.settings.contrast - 1.15) < 0.001,
                  "opening prefetched p2 restores saved edits")

        // 3. Step backward to p1: hits parked LRU session with 0 extra decodes and updates browsingDirection to -1.
        model.open(p1)
        try waitForRender(model, "warm-prefetch revisit parked p1")
        let p1DecodesAfterRevisit = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
        let p1RevisitBytes = model.result!.image.dataProvider!.data! as Data
        try check(p1DecodesAfterRevisit == p1DecodesAfterInitial && p1RevisitBytes == p1Bytes,
                  "revisiting parked p1 hits LRU warm session with 0 extra decodes and identical pixels")
        try check(model.browsingDirection == -1,
                  "stepping backward updates prefetch browsingDirection to -1 (got \(model.browsingDirection))")

        // 4. Open p3 and verify standby cache stays bounded at <= maxStandbyCount (2) with [p2, p1].
        model.open(p3)
        try waitForRender(model, "warm-prefetch open p3")
        try check(model.warmSessionCacheCount <= MacWarmPhotoSessionCache.maxStandbyCount && model.warmSessionCacheCount >= 1,
                  "standby warm session LRU remains bounded <= \(MacWarmPhotoSessionCache.maxStandbyCount) (got \(model.warmSessionCacheCount))")

        // 4b. Re-opening oldest standby entry p2 while standby is full ([p2, p1]) must take p2 BEFORE parking p3 (0 extra decodes).
        model.open(p2)
        try waitForRender(model, "warm-prefetch revisit oldest standby p2 without self-eviction")
        let p2DecodesAfterFullStandbyRevisit = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
        try check(p2DecodesAfterFullStandbyRevisit == p2Decodes,
                  "re-opening oldest standby entry p2 must take before parking outgoing p3 with 0 extra decodes (got \(p2DecodesAfterFullStandbyRevisit) vs \(p2Decodes))")

        // 5. Modify p1 on disk -> stale LRU entry must be evicted and fresh pixels rendered.
        try FileManager.default.removeItem(at: p1)
        try writeSyntheticBayerDNG(width: 4096, height: 3072, signal: 2100, to: p1)
        model.open(p1)
        try waitForRender(model, "warm-prefetch modified p1 invalidates stale LRU")
        let p1ModifiedBytes = model.result!.image.dataProvider!.data! as Data
        try check(p1ModifiedBytes != p1Bytes,
                  "modifying p1 on disk invalidates stale LRU entry and renders fresh pixels")

        // 6. Memory warning reclaimPreviewCaches(releaseEngine: false) clears all standby LRU entries.
        try check(model.warmSessionCacheCount > 0, "standby LRU cache is non-empty before reclaim")
        model.reclaimPreviewCaches(releaseEngine: false)
        try check(model.warmSessionCacheCount == 0,
                  "reclaimPreviewCaches(releaseEngine: false) clears standby LRU warm sessions")

        // 6b. Memory headroom guard prevents background prefetch / standby parking from starving low-RAM machines.
        let gib: UInt64 = 1024 * 1024 * 1024
        try check(MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: true, candidatePixels: 24_000_000, footprintBytes: 1800 * 1024 * 1024, physicalMemoryBytes: 7 * gib),
                  "warm session prefetch still runs for normal photos when 7 GiB host has >768 MiB headroom")
        try check(!MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: true, candidatePixels: 63_000_000, footprintBytes: 1800 * 1024 * 1024, physicalMemoryBytes: 7 * gib),
                  "warm session prefetch skips oversized 63 MP raster when headroom on 7 GiB host is below 2 GiB")
        try check(!MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: true, candidatePixels: 24_000_000, footprintBytes: 3000 * 1024 * 1024, physicalMemoryBytes: 7 * gib),
                  "warm session prefetch backs off when headroom drops below 768 MiB")
        try check(!MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: false, footprintBytes: 3200 * 1024 * 1024, physicalMemoryBytes: 7 * gib),
                  "standby warm session parking releases when headroom drops below 512 MiB")

        // 7. H4: MacWarmPhotoSession.normalizedSettings preserves raster relative WB edits while normalizing RAW as-shot WB.
        var rasterWarmA = Adjustments()
        rasterWarmA.temperature = 7600
        rasterWarmA.tint = 18
        var rasterWarmB = Adjustments()
        rasterWarmB.temperature = 5100
        rasterWarmB.tint = -14
        try check(MacWarmPhotoSession.normalizedSettings(rasterWarmA, isRaster: true)
                    != MacWarmPhotoSession.normalizedSettings(rasterWarmB, isRaster: true),
                  "H4: raster normalizedSettings distinguishes relative WB edits while in camera WB mode")
        var rasterWithStaleAsShot = rasterWarmA
        rasterWithStaleAsShot.resolveWhiteBalance(WhiteBalance(temperature: 5400, tint: 4))
        rasterWithStaleAsShot.temperature = rasterWarmA.temperature
        rasterWithStaleAsShot.tint = rasterWarmA.tint
        try check(MacWarmPhotoSession.normalizedSettings(rasterWarmA, isRaster: true)
                    == MacWarmPhotoSession.normalizedSettings(rasterWithStaleAsShot, isRaster: true),
                  "H4: raster normalizedSettings ignores stale asShotWhiteBalance metadata")
        let rawAsShotUnresolved = Adjustments()
        var rawAsShotResolved = Adjustments()
        rawAsShotResolved.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 7))
        try check(MacWarmPhotoSession.normalizedSettings(rawAsShotUnresolved, isRaster: false)
                    == MacWarmPhotoSession.normalizedSettings(rawAsShotResolved, isRaster: false),
                  "H4: RAW normalizedSettings collapses as-shot WB metadata differences")
        var rawCustomWB = Adjustments()
        rawCustomWB.set(.temperature, to: 7200)
        rawCustomWB.whiteBalanceMode = .custom
        try check(MacWarmPhotoSession.normalizedSettings(rawCustomWB, isRaster: false)
                    != MacWarmPhotoSession.normalizedSettings(rawAsShotUnresolved, isRaster: false),
                  "H4: RAW normalizedSettings preserves custom WB edits")

        // 8. Cross-PR Semantic #4: adjacent prefetch aligns with Auto CaptureSharpeningDefaults, preserves captureSharpeningReport, and invalidates on defaults change.
        let csSuite = "rawlab.test.warm.cs.\(UUID().uuidString)"
        let csDefaults = UserDefaults(suiteName: csSuite)!
        defer { csDefaults.removePersistentDomain(forName: csSuite) }
        CaptureSharpeningDefaults.factoryDefault.save(to: csDefaults)
        let csModel = EditorModel(lookDirectory: root.appendingPathComponent("warm-cs-looks"),
                                  editDirectory: root.appendingPathComponent("warm-cs-edits"),
                                  batchDirectory: root.appendingPathComponent("warm-cs-batch"))
        csModel.captureSharpeningDefaultsStore = csDefaults
        csModel.updatePreviewLongEdge(1000)
        csModel.updateBrowsingFolderPhotos([p1, p3])
        csModel.open(p1)
        try waitForRender(csModel, "warm-cs open p1")
        let csPrefetchDeadline = Date().addingTimeInterval(30)
        while csModel.warmSessionCacheCount < 1 && Date() < csPrefetchDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        try check(csModel.warmSessionCacheCount == 1, "warm-cs adjacent prefetch warms untouched p3")
        csModel.open(p3)
        try waitForRender(csModel, "warm-cs adopt prefetched p3")
        let csP3Decodes = csModel.queue.sync { csModel.engine?.rawDecodeCount ?? 0 }
        let csAutoDefault = CaptureSharpeningDefaults.factoryDefault.initialSettings
        try check(csP3Decodes == 1,
                  "Cross-PR #4: prefetched untouched RAW with Auto CS hits warm session with 1 total decode (got \(csP3Decodes))")
        try check(csModel.settings.captureSharpening == csAutoDefault &&
                  csModel.openBaselineCaptureSharpening == csAutoDefault &&
                  csModel.captureSharpeningReport != nil &&
                  !csModel.isAdjustmentModified(.tool(.captureSharpening)),
                  "Cross-PR #4: warm exact hit publishes captureSharpeningReport and aligns baseline with Auto CaptureSharpeningDefaults")

        // Changing CaptureSharpeningDefaults invalidates warmSessionCache immediately.
        try check(csModel.warmSessionCacheCount >= 1, "warm-cs cache holds parked p1 before defaults change")
        CaptureSharpeningDefaults(enabled: false, radiusMode: .fixed, fixedRadiusPx: 1.25).save(to: csDefaults)
        try check(csModel.warmSessionCacheCount == 0,
                  "changing CaptureSharpeningDefaults invalidates warmSessionCache")

        // M4 & M5: CachedFrame.matches checks DCP inputProfile file identity, includeClipping + result.clipping, and baselineCaptureSharpening.
        let tinyImg = rasterFixtureImage()
        let baseRendered = RenderedImage(image: tinyImg, isFullResolution: false, clipping: nil,
            histogram: [[1], [1], [1]], shadows: 0, highlights: 0, baselineEV: 0, metadataEV: 0,
            asShotWhiteBalance: nil, supportsRawNoiseReduction: false, supportsRawDetail: true)
        let clipRendered = RenderedImage(image: tinyImg, isFullResolution: false, clipping: tinyImg,
            histogram: [[1], [1], [1]], shadows: 0, highlights: 0, baselineEV: 0, metadataEV: 0,
            asShotWhiteBalance: nil, supportsRawNoiseReduction: false, supportsRawDetail: true)
        let testSource = MacReferenceSource(p1, raster: false, hdrFingerprint: nil)
        let baseWork = EditorModel.RenderWork(
            file: p1, settings: csModel.settings, source: testSource, lut: nil, edge: 1000,
            pass: .exact, draftEpoch: UUID(), editingGeometry: false, previewScope: nil,
            includeClipping: true, tileRenderID: UUID(), baselineCaptureSharpening: csAutoDefault
        )
        let missingClipFrame = MacWarmPhotoSession.CachedFrame(
            normalizedSettings: MacWarmPhotoSession.normalizedSettings(csModel.settings, isRaster: false),
            baselineCaptureSharpening: csAutoDefault, lut: nil, lutIdentity: nil, inputProfileIdentity: nil,
            edge: 1000, includeClipping: true, result: baseRendered, neutral: baseRendered,
            originalSourceSize: nil, probedCameraHDR: nil, probedCameraHDRProcessing: nil
        )
        try check(!missingClipFrame.matches(baseWork),
                  "M5: CachedFrame.matches rejects includeClipping request when result.clipping is nil")
        let wrongBaselineFrame = MacWarmPhotoSession.CachedFrame(
            normalizedSettings: MacWarmPhotoSession.normalizedSettings(csModel.settings, isRaster: false),
            baselineCaptureSharpening: .v4LegacyDefault, lut: nil, lutIdentity: nil, inputProfileIdentity: nil,
            edge: 1000, includeClipping: true, result: clipRendered, neutral: baseRendered,
            originalSourceSize: nil, probedCameraHDR: nil, probedCameraHDRProcessing: nil
        )
        try check(!wrongBaselineFrame.matches(baseWork),
                  "CachedFrame.matches rejects frame with mismatched baselineCaptureSharpening")

        // Cross-PR #8 & M1/M6: publishEarlyResult guards captureSharpeningReport on Stage-1 progressive preview,
        // preserves prior lensInfo when incoming lensInfo is nil, and marks progressive preview interactive/outdated.
        let prevLens = LensInfo(state: .matched, detectedLens: "FE 35mm", selectedLens: "FE 35mm",
                                focalLength: 35, appliedDistortion: true, appliedTCA: false,
                                cropScale: 1.0, candidates: [])
        let settledReport = CaptureSharpeningReport(requested: true, eligible: true, applied: true,
                                                    autoSource: .imageOnly, appliedSigma: 0.72, estimatedAutoSigma: 0.72)
        let stage1Report = CaptureSharpeningReport(requested: true, eligible: true, applied: true,
                                                   autoSource: .imageOnly, appliedSigma: 1.11, estimatedAutoSigma: 1.11)
        let settledFrame = RenderedImage(image: tinyImg, isFullResolution: false, clipping: nil,
            histogram: [[1], [1], [1]], shadows: 0, highlights: 0, baselineEV: 0, metadataEV: 0,
            asShotWhiteBalance: nil, supportsRawNoiseReduction: false, supportsRawDetail: true,
            captureSharpeningReport: settledReport, lensInfo: prevLens)
        let stage1Frame = RenderedImage(image: tinyImg, isFullResolution: false, clipping: nil,
            histogram: [], shadows: nil, highlights: nil, baselineEV: 0, metadataEV: 0,
            asShotWhiteBalance: nil, supportsRawNoiseReduction: false, supportsRawDetail: true,
            captureSharpeningReport: stage1Report, lensInfo: nil)
        csModel.result = settledFrame
        csModel.captureSharpeningReport = settledReport
        csModel.previewOutdated = false
        let earlyWork = csModel.renderWork(file: p3, preview: csModel.settings, edge: 1000, pass: .exact)
        let earlyReq = csModel.submitScheduledRender(earlyWork, fileID: p3.standardizedFileURL.path, pass: .exact)
        csModel.workerActive = true
        csModel.publishEarlyResult(earlyReq, result: stage1Frame, probedCameraHDR: nil, isProgressivePreview: true)
        csModel.workerActive = false
        csModel.invalidateScheduledRenders()
        try check(csModel.captureSharpeningReport == settledReport,
                  "Cross-PR #8: publishEarlyResult(isProgressivePreview: true) does not overwrite captureSharpeningReport with Stage-1 half-res estimate")
        try check(csModel.result?.lensInfo == prevLens,
                  "M1: publishEarlyResult preserves previous lensInfo when incoming frame has nil lensInfo for same photo")
        try check(csModel.statusState == .interactive(stage1Frame.pixelWidth, stage1Frame.pixelHeight) && csModel.previewOutdated,
                  "M6: publishEarlyResult(isProgressivePreview: true) reports interactive status and marks previewOutdated until Stage 2 settles")
        for m in [model, csModel] { m.reclaimPreviewCaches(releaseEngine: true); m.queue.sync {} }
        print("PASS: warm LRU session cache, idle adjacent prefetch, stale-file invalidation, memory-warning eviction, H4/M1/M4/M5/M6, and Cross-PR #4/#8")
    }

    static func main() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let a = root.appendingPathComponent("a.ARW"), b = root.appendingPathComponent("b.ARW")
        try Data("a".utf8).write(to: a); try Data("b".utf8).write(to: b)
        try protectedRestoreCheck(root: root, input: a)
        func model() -> EditorModel {
            EditorModel(lookDirectory: root.appendingPathComponent("looks"),
                        editDirectory: root.appendingPathComponent("edits"),
                        batchDirectory: root.appendingPathComponent("batch"))
        }
        let x3f = model()
        x3f.updatingMetadata = true
        x3f.file = root.appendingPathComponent("switch.X3F")
        x3f.settings.x3fMode = .legacy
        x3f.settings.exposure = 0.25
        x3f.settings.aiDenoiseEnabled = true
        x3f.settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true,
            autoCrop: false, mode: .manual, profileID: "saved-lens-profile",
            focalLength: 35, cropFactor: 1.5, vignetting: true)
        x3f.selectedFilmID = "PROVIA"
        x3f.selectX3fMode(.normal)
        try check(x3f.settings.x3fMode == .normal && !x3f.settings.aiDenoiseEnabled &&
                  x3f.settings.exposure == 0.25 && x3f.selectedFilmID == "PROVIA",
                  "X3F mode switch keeps edits and look while disabling incompatible AI")
        try check(!x3f.settings.lensSettings.distortion && !x3f.settings.lensSettings.tca &&
                  !x3f.settings.lensSettings.vignetting && !x3f.settings.lensSettings.isEnabled &&
                  x3f.settings.lensSettings.profileID == "saved-lens-profile" &&
                  x3f.settings.lensSettings.focalLength == 35 &&
                  x3f.settings.lensSettings.cropFactor == 1.5 &&
                  x3f.settings.lensSettings.mode == .manual && !x3f.settings.lensSettings.autoCrop,
                  "X3F normal switch disables lens corrections while preserving profile preferences")
        try check(!x3f.canUseLensCorrection && !x3f.beginGeometryDraft(tab: .lens),
                  "Normal X3F disables the lens tool and rejects opening its draft")
        x3f.geometryDraft = MacGeometryDraft(geometry: GeometrySettings(), lens: x3f.settings.lensSettings)
        let normalDraft = x3f.geometryDraft
        try check(!x3f.selectGeometryDraftTab(.lens), "Normal X3F cannot switch a crop draft to the lens tab")
        x3f.updateLensDraft { $0.distortion = true; $0.tca = true }
        try check(x3f.geometryDraft == normalDraft, "Normal X3F rejects stale lens draft mutations")
        x3f.geometryDraft = nil
        x3f.selectX3fMode(.legacy)
        try check(x3f.settings.x3fMode == .legacy && !x3f.settings.aiDenoiseEnabled,
                  "Returning to legacy does not unexpectedly enable AI")
        try check(!x3f.settings.lensSettings.isEnabled,
                  "Returning to legacy does not unexpectedly enable lens correction")
        try check(x3f.canUseLensCorrection, "Legacy X3F keeps the lens tool available")
        x3f.file = a
        x3f.settings.x3fMode = .normal
        try check(x3f.canUseLensCorrection, "X3F mode does not disable lens correction for other RAW formats")
        x3f.file = nil
        try resetTransactionChecks(root: root, source: a, otherSource: b)
        try analogResetHostChecks(root: root, source: a)
        try autoreleasepool { try largeRawOpenLatencyChecks(root: root) }
        try autoreleasepool { try warmSessionCacheAndPrefetchChecks(root: root) }
        malloc_zone_pressure_relief(nil, 0)
        let selection = model()
        selection.settings.exposure = 2
        selection.settings.shadows = -0.6
        selection.settings.highlights = 0.8
        selection.settings.contrast = 1.75
        selection.settings.saturation = 1.5
        selection.settings.set(.temperature, to: 8000)
        selection.settings.set(.tint, to: 100)
        selection.settings.sharpening = 0.75
        selection.settings.setEffect(.vignetteAmount, to: -35)
        selection.settings.setEffect(.grainAmount, to: 40)
        selection.selectedFilmID = "PROVIA"
        let hamada = MasterRecipe.hamadaDaylightV2
        selection.selectMasterRecipe(hamada)
        try check(selection.settings.masterRecipeID == hamada.id && selection.selectedFilmID.isEmpty &&
                  selection.settings.recipeOverlay == hamada.overlay,
                  "selecting a v6 recipe writes recipeOverlay and clears film selection")
        try check(selection.settings.exposure == 2 && selection.settings.shadows == -0.6 &&
                  selection.settings.highlights == 0.8 && selection.settings.contrast == 1 + hamada.contrastDelta / 100 &&
                  selection.settings.saturation == 1 + hamada.saturationDelta / 100 &&
                  selection.settings.temperature == 8000 && selection.settings.tint == 100,
                  "applying a v6 recipe preserves all five base values while applying style controls")
        try check(selection.settings.sharpening == 0.75 &&
                  selection.settings.vignetteAmount == -35 &&
                  selection.settings.grainAmount == (hamada.grain?.amount ?? 0),
                  "applying a v6 recipe preserves unrelated adjustments and vignette while applying recipe grain")
        selection.settings.exposure = 1
        selection.selectMasterRecipe(hamada)
        try check(selection.settings.exposure == 1 && selection.settings.masterRecipeID == hamada.id &&
                  selection.settings.recipeOverlay == hamada.overlay,
                  "reapplying the same v6 recipe preserves manual base exposure")
        selection.selectMasterRecipe(.takashiYasuiZen)
        try check(selection.settings.masterRecipeID == MasterRecipe.takashiYasuiZen.id &&
                  selection.settings.recipeOverlay == MasterRecipe.takashiYasuiZen.overlay &&
                  selection.settings.exposure == 1 &&
                  selection.settings.contrast == 1 + MasterRecipe.takashiYasuiZen.contrastDelta / 100,
                  "switching v6 recipe updates overlay and style controls without accumulating exposure")
        selection.selectMasterRecipe(hamada)
        try check(selection.settings.masterRecipeID == hamada.id &&
                  selection.settings.recipeOverlay == hamada.overlay &&
                  selection.settings.exposure == 1,
                  "switching back to a v6 recipe restores its overlay without changing base exposure")
        selection.settings.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 8))
        selection.selectedFilmID = ""
        try check(selection.settings.masterRecipeID == nil, "selecting neutral clears an active recipe")
        selection.selectMasterRecipe(.hamadaDaylightV2)
        selection.selectedFilmID = "PROVIA"
        try check(selection.settings.masterRecipeID == nil, "selecting a film clears an active recipe")
        selection.selectMasterRecipe(nil)
        try check(selection.settings.masterRecipeID == nil && selection.selectedFilmID == "PROVIA",
                  "selecting neutral recipe when no recipe is active preserves the current film")
        fputs("[EXPECTED RAW FAILURE] EditModelTests.persistence: a.ARW and b.ARW in \(root.path) contain one-byte placeholders, not RAW photos. Their asynchronous decoder rejections are expected; assertion failures are not.\n", stderr)
        let first = model()
        first.open(a)
        first.settings.exposure = 0.75
        try check(first.saveEdits(), "save must succeed")
        first.open(b)
        try check(first.settings.exposure == 0, "unseen photo does not inherit adjustments")
        let second = model()
        second.open(a)
        try check(second.settings.exposure == 0.75, "editor must restore from disk")
        let legacyDirectory = root.appendingPathComponent("legacy-edits")
        let legacyStore = try MacEditPersistence(directory: legacyDirectory)
        var legacySettings = Adjustments()
        legacySettings.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
        try legacyStore.save(a, state: MacPhotoEditState(settings: legacySettings, filmID: "",
                                                     masterRecipeID: legacySettings.masterRecipeID))
        let legacyFile = legacyDirectory.appendingPathComponent("edits.json")
        var legacyRegistry = try JSONSerialization.jsonObject(with: Data(contentsOf: legacyFile)) as! [String: Any]
        var records = legacyRegistry["records"] as! [String: [String: Any]]
        let recordKey = try OriginalFileIdentity(a).path
        var record = records[recordKey]!
        var state = record["state"] as! [String: Any]
        var oldSettings = state["settings"] as! [String: Any]
        oldSettings.removeValue(forKey: "masterRecipeSettingsVersion")
        state["settings"] = oldSettings; record["state"] = state
        records[recordKey] = record; legacyRegistry["records"] = records
        try JSONSerialization.data(withJSONObject: legacyRegistry).write(to: legacyFile)
        func legacyModel() -> EditorModel {
            EditorModel(lookDirectory: root.appendingPathComponent("looks"), editDirectory: legacyDirectory,
                        batchDirectory: root.appendingPathComponent("legacy-batch"))
        }
        let migratedEditor = legacyModel()
        migratedEditor.open(a)
        try check(migratedEditor.settings.exposure == 0.4 && migratedEditor.settings.shadows == 0.2 &&
                  migratedEditor.settings.tint == 5 && migratedEditor.selectedFilmID.isEmpty,
                  "actual EditorModel restoration migrates an old recipe record")
        migratedEditor.settings.exposure = 0.71
        try check(migratedEditor.saveEdits(), "migrated editor state saves")
        let migratedRestart = legacyModel(); migratedRestart.open(a)
        try check(migratedRestart.settings.exposure == 0.71 && migratedRestart.settings.tint == 5,
                  "editor restart retains migrated manual changes without applying preset deltas twice")
        second.settings.resetAll()
        try check(second.saveEdits(), "reset must save")
        let third = model(); third.open(a)
        try check(third.settings.exposure == 0, "editor restart restores reset")
        third.settings.exposure = 1.25
        let originalB = try Data(contentsOf: b)
        try check(third.applyCurrentSettings(to: [b, b]) == 1, "apply current settings deduplicates targets")
        let applied = model(); applied.open(b)
        try check(applied.settings.exposure == 1.25 && third.file == a && third.settings.exposure == 1.25,
                  "context action persists target settings without opening the target or changing the source")
        try check(try Data(contentsOf: b) == originalB, "apply settings leaves RAW bytes intact")
        let preset = model()
        preset.open(a)
        preset.selectMasterRecipe(.hamadaDaylightV2)
        preset.settings.exposure = 0.6
        preset.settings.setHSL(.hue, channel: 0, value: 37)
        preset.settings.strength = 0.5
        try check(preset.saveEdits(), "preset adjustments save successfully")
        let restoredPreset = model()
        restoredPreset.open(a)
        try check(restoredPreset.settings.masterRecipeID == MasterRecipe.hamadaDaylightV2.id &&
                  restoredPreset.settings.recipeOverlay == MasterRecipe.hamadaDaylightV2.overlay &&
                  restoredPreset.settings.exposure == 0.6 && restoredPreset.settings.shadows == 0 &&
                  restoredPreset.settings.tint == 0 && restoredPreset.settings.hslSettings.value(.hue, channel: 0) == 37 &&
                  restoredPreset.settings.renderHSLSettings.value(.hue, channel: 0) == 18.5 &&
                  restoredPreset.selectedFilmID.isEmpty,
                  "restoring a v6 recipe keeps later manual edits and recipeOverlay instead of reapplying preset defaults")
        let blocked = root.appendingPathComponent("blocked")
        for recipe in MasterRecipe.selectableRecipes {
            let recipePhoto = root.appendingPathComponent("catalog-\(recipe.id).ARW")
            try Data([1]).write(to: recipePhoto)
            let catalogModel = model()
            catalogModel.open(recipePhoto)
            catalogModel.selectedFilmID = "PROVIA"
            catalogModel.selectMasterRecipe(recipe)
            try check(catalogModel.settings.masterRecipeID == recipe.id && catalogModel.selectedFilmID.isEmpty &&
                      catalogModel.settings.recipeOverlay == recipe.overlay &&
                      catalogModel.settings.tint == 0 &&
                      catalogModel.settings.contrast == 1 + recipe.contrastDelta / 100 &&
                      catalogModel.settings.hslSettings == recipe.hsl,
                      "\(recipe.id): EditorModel applies the v6 catalog entry, writes recipeOverlay, and clears film")
            catalogModel.settings.exposure = 0.63
            catalogModel.settings.setHSL(.saturation, channel: 4, value: -37)
            try check(catalogModel.saveEdits(), "\(recipe.id): recipe saves")
            let restored = model()
            restored.open(recipePhoto)
            try check(restored.settings.masterRecipeID == recipe.id &&
                      restored.settings.recipeOverlay == recipe.overlay &&
                      restored.settings.exposure == 0.63 &&
                      restored.settings.saturation == 1 + recipe.saturationDelta / 100 &&
                      restored.settings.hslSettings.value(.saturation, channel: 4) == -37,
                      "\(recipe.id): editor restoration preserves the v6 recipe, overlay, and manual change")
        }
        try Data().write(to: blocked)
        let failing = EditorModel(lookDirectory: root.appendingPathComponent("looks"),
                                  editDirectory: blocked, batchDirectory: root.appendingPathComponent("batch2"))
        failing.open(a); failing.settings.exposure = 1
        try check(!failing.saveEdits() && failing.saveError != nil, "save failure must be visible")
        failing.open(b)
        try check(failing.file == a && failing.settings.exposure == 1, "failed save must not discard edits on photo switch")
        let repository = URL(fileURLWithPath: ProcessInfo.processInfo.environment["RAWLAB_TEST_ROOT"] ??
                             FileManager.default.currentDirectoryPath)
        let rasterLUT = repository.appendingPathComponent("lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube")
        try check(FileManager.default.isReadableFile(atPath: rasterLUT.path),
                  "raster EditorModel integration has a real PROVIA LUT")
        try rasterEditorChecks(root: root, lut: rasterLUT)
        try memoryPressureReclaimChecks(root: root, lut: rasterLUT)
        try unusableRecordOpenRecoveryChecks(root: root)
        try x3fOpenRepairFailureAndLedgerChecks(root: root)
        try x3fReplacedWhiteBalanceChecks(root: root)
        print("PASS: EditorModel persistent restore, unseen defaults, reset and failed-save protection")
        try referenceFrameCapChecks(root: root)
        try rawDetailToggleChecks(root: root)
        try autoreleasepool {
            try PreviewNoticeChecks.run(root: root, raw: URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .appendingPathComponent("../../../lutools/tests/fixtures/bayer-demosaic.dng").standardizedFileURL)
        }
        let detailRAW = CommandLine.arguments.count > 1 ? URL(fileURLWithPath: CommandLine.arguments[1]) :
            URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .appendingPathComponent("../../../lutools/examples/DJI_20250602164503_0444_D.DNG").standardizedFileURL
        if FileManager.default.fileExists(atPath: detailRAW.path) {
            try autoreleasepool { try rawDetailRealRAWChecks(root: root, input: detailRAW) }
            try autoreleasepool { try stage1ResponsivenessChecks(root: root, input: detailRAW) }
            try autoreleasepool { try captureSharpeningChecks(root: root, input: detailRAW) }
        } else {
            let syntheticBayer = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
                .appendingPathComponent("../../../lutools/tests/fixtures/bayer-demosaic.dng").standardizedFileURL
            if FileManager.default.fileExists(atPath: syntheticBayer.path) {
                try autoreleasepool { try captureSharpeningChecks(root: root, input: syntheticBayer) }
            } else {
                print("SKIP: real RAW detail checks — sample not found at \(detailRAW.path)")
            }
        }
        if CommandLine.arguments.count > 1 {
            fputs("[RAW SUCCESS REQUIRED] EditModelTests.realRAW: \(CommandLine.arguments[1]) must render successfully; decoder failures for this input are not expected.\n", stderr)
            let raw = URL(fileURLWithPath: CommandLine.arguments[1])
            let identity = try OriginalFileIdentity(raw)
            try autoreleasepool { try processingEditorChecks(root: root, input: raw) }
            let live = model()
            func waitForRender() throws {
                let deadline = Date().addingTimeInterval(120)
                while live.busy && Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
                try check(!live.busy && live.error == nil && live.result != nil, "real RAW render must complete")
            }
            let rawOpenPeak = try peakFootprintMB {
                live.open(raw)
                try waitForRender()
            }
            let original = live.neutral!.image
            print(String(format: "[Q8-RAW] real RAW open peak %.1f MB (neutral %dx%d, native %@)",
                         rawOpenPeak, original.width, original.height,
                         live.neutral!.nativeWidth.map { "\($0)x\(live.neutral!.nativeHeight ?? 0)" } ?? "unknown"))
            let baselineNative = max(live.neutral!.nativeWidth ?? live.neutral!.image.width,
                                     live.neutral!.nativeHeight ?? live.neutral!.image.height)
            try check(max(live.neutral!.image.width, live.neutral!.image.height)
                          == min(baselineNative, MacReferenceFramePolicy.longEdgeCap)
                      && live.neutral!.isFullResolution == (baselineNative <= MacReferenceFramePolicy.longEdgeCap),
                      "original baseline provides native source geometry up to the reference long-edge cap")
            live.settings.exposure = 1
            try waitForRender()
            try check(live.neutral!.image === original, "exposure must not replace the original image")
            live.settings.set(.temperature, to: 8000)
            try waitForRender()
            try check(live.neutral!.image === original, "white balance must not replace the original image")
            live.updatePreviewLongEdge(1000)
            live.setInteracting(true)
            live.settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 65, chroma: 72, coarse: 100)
            let deadline = Date().addingTimeInterval(60)
            while live.result.map({ max($0.image.width, $0.image.height) }) != 1000 && Date() < deadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(live.result.map { max($0.image.width, $0.image.height) } == 1000, "interactive proxy long edge must publish while dragging")
            try check(live.neutral!.image === original && !live.result!.isFullResolution,
                      "interactive denoise must retain the same native original")
            live.setInteracting(false)
            try waitForRender()
            try check(live.neutral!.image === original, "exact denoise must retain the same original")
            print("PASS: Original is native and unchanged across exposure, WB and interactive/exact denoise")
            let savedSettings = live.settings
            let savedPixels = pixels(live.result!.image)
            live.fullResolution = true
            try waitForRender()
            while live.detailLoading && Date() < Date().addingTimeInterval(30) {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!live.detailTiles.isEmpty && live.detailTileCacheCount > 0, "saved RAW supports 1:1 tiled inspection")
            let savedTilePixels = pixels(live.detailTiles[0].cgImage!)
            try check(live.saveEdits(), "real RAW denoise edits save to the isolated library")
            let reopened = model()
            reopened.updatePreviewLongEdge(1000)
            reopened.open(raw)
            try Self.waitForRender(reopened, "reopened real RAW")
            try check(reopened.settings == savedSettings, "real RAW reopen restores all current-version denoise settings")
            try check(pixels(reopened.result!.image) == savedPixels,
                      "fresh EditorModel renders the same exact pixels after current-version save/reopen")
            reopened.fullResolution = true
            try Self.waitForRender(reopened, "native-size reopened RAW")
            while reopened.detailLoading && Date() < Date().addingTimeInterval(30) {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            try check(!reopened.detailTiles.isEmpty &&
                      reopened.detailTiles[0].fullNativeSize.width == CGFloat(reopened.result!.nativeWidth ?? 0),
                      "reopened denoised RAW supports 1:1 tiled exact preview")
            try check(pixels(reopened.detailTiles[0].cgImage!) == savedTilePixels,
                      "1:1 tile exact pixels remain identical after current-version save/reopen")
            try check(try OriginalFileIdentity(raw) == identity, "save/reopen leaves original RAW identity unchanged")
            print("PASS: Real RAW current-version save/reopen, exact proxy and native-size pixel parity")
            let decodesBeforeThumbnails = live.queue.sync { live.engine?.rawDecodeCount ?? 0 }
            live.setMasterRecipePreviewPanelVisible(true)
            let previewDeadline = Date().addingTimeInterval(30)
            while live.masterRecipePreviews.count < MasterRecipe.selectableRecipes.count && Date() < previewDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            let decodesAfterThumbnails = live.queue.sync { live.engine?.rawDecodeCount ?? 0 }
            try check(live.masterRecipePreviews.count == MasterRecipe.selectableRecipes.count,
                      "live master recipe previews render all 13 selectable thumbnails off UI thread")
            try check(decodesAfterThumbnails == decodesBeforeThumbnails,
                      "13 live master recipe thumbnails must reuse warm RAW cache with 0 extra RAW decodes (got \(decodesAfterThumbnails - decodesBeforeThumbnails))")
            let cachedHamada = live.masterRecipePreviews[MasterRecipe.hamadaDaylightV2.id]
            live.selectMasterRecipe(.takashiYasuiZen)
            live.settings.strength = 0.5
            live.scheduleMasterRecipePreviews(immediate: true)
            try check(live.masterRecipePreviews[MasterRecipe.hamadaDaylightV2.id] === cachedHamada,
                      "switching recipe and strength keeps warm live recipe preview cache")
            // 验证“从原片套用”作为单步撤销/重做，以及停用配方 cinestill_800t 不可新套。
            try check(live.canApplyRecipeFromOriginal, "apply from original enables while prior base exposure/WB remain modified")
            live.applyCurrentRecipeFromOriginal()
            try check(!live.canApplyRecipeFromOriginal, "apply from original is disabled once base values return to original")
            live.settings.exposure = 0.8
            live.settings.highlights = -0.25
            live.settings.shadows = 0.2
            try check(live.saveEdits(), "save modified base values before apply from original")
            try check(live.canApplyRecipeFromOriginal, "apply from original enables when base values are non-default")
            live.applyCurrentRecipeFromOriginal()
            try check(live.settings.exposure == 0 && live.settings.highlights == 0 && live.settings.shadows == 0 &&
                      live.settings.masterRecipeID == MasterRecipe.takashiYasuiZen.id && !live.canApplyRecipeFromOriginal,
                      "applyCurrentRecipeFromOriginal clears base values and reapplies current v6 recipe")
            live.undoAdjustment()
            try check(abs(live.settings.exposure - 0.8) < 1e-6 && abs(live.settings.highlights - (-0.25)) < 1e-6 &&
                      abs(live.settings.shadows - 0.2) < 1e-6 && live.settings.masterRecipeID == MasterRecipe.takashiYasuiZen.id,
                      "single undo restores all five base values after applyCurrentRecipeFromOriginal")
            live.redoAdjustment()
            try check(live.settings.exposure == 0 && live.settings.highlights == 0 && live.settings.shadows == 0,
                      "single redo reapplies applyCurrentRecipeFromOriginal")
            if let retired = MasterRecipe.recipe(for: "cinestill_800t") {
                live.selectMasterRecipe(retired)
                try check(live.settings.masterRecipeID == MasterRecipe.takashiYasuiZen.id,
                          "selecting retired cinestill_800t is ignored on Mac EditorModel")
            }
            live.settings.rotateGeometry(clockwise: true)
            live.schedule(forceExact: true)
            try Self.waitForRender(live, "rotated exact preview before live recipe thumbnails")
            let decodesBeforeRotatedThumbnails = live.queue.sync { live.engine?.rawDecodeCount ?? 0 }
            live.scheduleMasterRecipePreviews(immediate: true)
            let rotatedPreviewDeadline = Date().addingTimeInterval(30)
            while live.masterRecipePreviews.count < MasterRecipe.selectableRecipes.count && Date() < rotatedPreviewDeadline {
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            let decodesAfterRotatedThumbnails = live.queue.sync { live.engine?.rawDecodeCount ?? 0 }
            try check(live.masterRecipePreviews.count == MasterRecipe.selectableRecipes.count,
                      "rotated RAW renders all 13 selectable live master recipe thumbnails")
            try check(decodesAfterRotatedThumbnails == decodesBeforeRotatedThumbnails,
                      "rotated RAW 13 live master recipe thumbnails must incur 0 extra RAW decodes (got \(decodesAfterRotatedThumbnails - decodesBeforeRotatedThumbnails))")
            live.reclaimPreviewCaches()
            try check(live.masterRecipePreviews.isEmpty,
                      "memory pressure reclaim immediately clears live master recipe previews to static fallback")
            live.setMasterRecipePreviewPanelVisible(false)
            print("PASS: Real RAW live master recipe previews render with 0 extra RAW decodes (identity + rotated), cache across recipe switches, and clear on memory pressure")
            let app = NSApplication.shared
            app.setActivationPolicy(.accessory)
            var fieldAppeared = false
            var changedSize = false
            func hasPixelField(_ view: NSView) -> Bool {
                if let field = view as? NSTextField, field.isEditable { return true }
                return view.subviews.contains { hasPixelField($0) }
            }
            let timer = Timer(timeInterval: 0.3, repeats: true) { timer in
                MainActor.assumeIsolated {
                guard let panel = app.modalWindow as? NSSavePanel else { return }
                if !changedSize {
                    live.exportLongEdge = 2048
                    changedSize = true
                } else {
                    fieldAppeared = panel.accessoryView.map { hasPixelField($0) } ?? false
                    panel.cancel(nil)
                    timer.invalidate()
                }
                }
            }
            RunLoop.main.add(timer, forMode: .common)
            live.export(png: false)
            timer.invalidate()
            try check(fieldAppeared, "save-panel size accessory must update when the chosen long edge changes")
            print("PASS: Save-panel size accessory updates its numeric input")
        } else {
            print("SKIP: Real RAW save/reopen, denoise and native-size parity require a RAW fixture argument")
        }

        do {
            func makeSyntheticDcp(cameraModel: String, profileName: String, cm1: [Double]) -> Data {
                var cm1Bytes = Data()
                for v in cm1 {
                    var num = Int32(v * 10000.0).littleEndian
                    var den = Int32(10000).littleEndian
                    withUnsafeBytes(of: &num) { cm1Bytes.append(contentsOf: $0) }
                    withUnsafeBytes(of: &den) { cm1Bytes.append(contentsOf: $0) }
                }
                var camBytes = Data(cameraModel.utf8); camBytes.append(0)
                var nameBytes = Data(profileName.utf8); nameBytes.append(0)
                var illumBytes = Data()
                var d65 = UInt16(21).littleEndian
                withUnsafeBytes(of: &d65) { illumBytes.append(contentsOf: $0) }
                let entries: [(UInt16, UInt16, UInt32, Data)] = [
                    (50708, 2, UInt32(camBytes.count), camBytes),
                    (50721, 10, 9, cm1Bytes),
                    (50778, 3, 1, illumBytes),
                    (50936, 2, UInt32(nameBytes.count), nameBytes),
                ].sorted { $0.0 < $1.0 }
                let headerSize: UInt32 = 8
                let ifdSize = UInt32(2 + entries.count * 12 + 4)
                let dataOffset = headerSize + ifdSize
                var ifd = Data()
                var count16 = UInt16(entries.count).littleEndian
                withUnsafeBytes(of: &count16) { ifd.append(contentsOf: $0) }
                var extra = Data()
                for (tag, typ, cnt, raw) in entries {
                    var t = tag.littleEndian, ty = typ.littleEndian, c = cnt.littleEndian
                    withUnsafeBytes(of: &t) { ifd.append(contentsOf: $0) }
                    withUnsafeBytes(of: &ty) { ifd.append(contentsOf: $0) }
                    withUnsafeBytes(of: &c) { ifd.append(contentsOf: $0) }
                    if raw.count <= 4 {
                        ifd.append(raw)
                        if raw.count < 4 { ifd.append(Data(repeating: 0, count: 4 - raw.count)) }
                    } else {
                        var off = (dataOffset + UInt32(extra.count)).littleEndian
                        withUnsafeBytes(of: &off) { ifd.append(contentsOf: $0) }
                        extra.append(raw)
                        if extra.count % 2 != 0 { extra.append(0) }
                    }
                }
                var nextIfd = UInt32(0).littleEndian
                withUnsafeBytes(of: &nextIfd) { ifd.append(contentsOf: $0) }
                var out = Data([0x49, 0x49])
                var magic = UInt16(0x4352).littleEndian
                var off = headerSize.littleEndian
                withUnsafeBytes(of: &magic) { out.append(contentsOf: $0) }
                withUnsafeBytes(of: &off) { out.append(contentsOf: $0) }
                out.append(ifd)
                out.append(extra)
                return out
            }

            let rootDir = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            let bayerDng = rootDir.appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
            try check(FileManager.default.isReadableFile(atPath: bayerDng.path), "bayer-demosaic.dng fixture exists")

            let embedded = try CameraInputProfileBridge.listDngEmbeddedProfiles(dngURL: bayerDng)
            try check(!embedded.isEmpty, "listDngEmbeddedProfiles returns >= 1 profile for Bayer DNG")
            let camModel = embedded[0].uniqueCameraModel
            try check(camModel == "RawLab synthetic Bayer", "expected RawLab synthetic Bayer camera model, got \(camModel)")

            let tmpProfileDir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-wp4-mac-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: tmpProfileDir, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: tmpProfileDir) }

            let dcpSource = tmpProfileDir.appendingPathComponent("matching.dcp")
            try makeSyntheticDcp(cameraModel: camModel, profileName: "Mac Test Profile",
                                 cm1: [1.35, -0.15, -0.05, -0.10, 1.10, -0.05, -0.05, -0.10, 1.30]).write(to: dcpSource)
            let storeDir = tmpProfileDir.appendingPathComponent("store", isDirectory: true)
            let installed = try CameraInputProfileStore.install(from: dcpSource, matchingRawURL: bayerDng, in: storeDir)
            try check(installed.info.matchesRaw, "matching DCP installs cleanly")
            try check(installed.settings.isValid, "installed CameraInputProfileSettings is valid")
            let listed = CameraInputProfileStore.listImportedProfiles(matchingCameraModel: camModel, in: storeDir)
            try check(listed.contains { $0.sha256 == installed.settings.sha256 }, "listImportedProfiles returns installed DCP")

            let wrongDcp = tmpProfileDir.appendingPathComponent("wrong.dcp")
            try makeSyntheticDcp(cameraModel: "Other Camera Model", profileName: "Wrong",
                                 cm1: [1, 0, 0, 0, 1, 0, 0, 0, 1]).write(to: wrongDcp)
            var mismatchRejected = false
            do {
                _ = try CameraInputProfileStore.install(from: wrongDcp, matchingRawURL: bayerDng, in: storeDir)
            } catch let err as CameraInputProfileStoreError {
                mismatchRejected = (err == .incompatible(.cameraModelMismatch))
            }
            try check(mismatchRejected, "mismatched camera model DCP rejected with typed cameraModelMismatch")

            let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
            engine.inputProfileDirectory = storeDir
            func rgbaBytes(_ cgImage: CGImage) -> Data {
                let w = cgImage.width, h = cgImage.height
                var buf = Data(count: w * h * 4)
                buf.withUnsafeMutableBytes { ptr in
                    if let ctx = CGContext(
                        data: ptr.baseAddress, width: w, height: h,
                        bitsPerComponent: 8, bytesPerRow: w * 4,
                        space: CGColorSpaceCreateDeviceRGB(),
                        bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                    ) {
                        ctx.draw(cgImage, in: CGRect(x: 0, y: 0, width: w, height: h))
                    }
                }
                return buf
            }
            var baselineSettings = Adjustments()
            baselineSettings.processing = .v4
            let baseRender = try engine.render(bayerDng, settings: baselineSettings, lut: nil, edge: 64)
            var dcpSettings = baselineSettings
            dcpSettings.inputProfile = installed.settings
            let dcpRender = try engine.render(bayerDng, settings: dcpSettings, lut: nil, edge: 64)
            try check(baseRender != nil && dcpRender != nil, "RenderEngine renders both embedded matrix and active DCP")
            if let bImg = baseRender?.image, let dImg = dcpRender?.image {
                try check(rgbaBytes(bImg) != rgbaBytes(dImg), "active non-identity DCP alters rendered pixels vs embedded matrix")
            }

            let storedURL = try CameraInputProfileStore.verifiedURL(for: installed.settings, in: storeDir)
            if let dcpFrameResult = dcpRender, let baseFrameResult = baseRender {
                let dcpSource = MacReferenceSource(bayerDng, raster: false, hdrFingerprint: nil)
                let dcpWork = EditorModel.RenderWork(
                    file: bayerDng, settings: dcpSettings, source: dcpSource, lut: nil, edge: 64,
                    pass: .exact, draftEpoch: UUID(), editingGeometry: false, previewScope: nil,
                    includeClipping: false, tileRenderID: UUID(), baselineCaptureSharpening: .v4LegacyDefault
                )
                let dcpCachedFrame = MacWarmPhotoSession.CachedFrame(
                    normalizedSettings: MacWarmPhotoSession.normalizedSettings(dcpSettings, isRaster: false),
                    baselineCaptureSharpening: .v4LegacyDefault, lut: nil, lutIdentity: nil,
                    inputProfileIdentity: MacWarmPhotoSession.dcpInputProfileIdentity(for: dcpSettings, isRaster: false, directory: storeDir),
                    edge: 64, includeClipping: false, result: dcpFrameResult, neutral: baseFrameResult,
                    originalSourceSize: nil, probedCameraHDR: nil, probedCameraHDRProcessing: nil
                )
                try check(dcpCachedFrame.matches(dcpWork, inputProfileDirectory: storeDir),
                          "M4: CachedFrame.matches hits while DCP inputProfile file identity is intact")
                try Data("tampered-bytes".utf8).write(to: storedURL, options: .atomic)
                try check(!dcpCachedFrame.matches(dcpWork, inputProfileDirectory: storeDir),
                          "M4: CachedFrame.matches rejects warm frame after DCP inputProfile is tampered on disk")
            } else {
                try Data("tampered-bytes".utf8).write(to: storedURL, options: .atomic)
            }
            var tamperDetected = false
            do {
                _ = try CameraInputProfileStore.verifiedURL(for: installed.settings, in: storeDir)
            } catch let err as CameraInputProfileStoreError {
                tamperDetected = (err == .hashMismatch)
            }
            try check(tamperDetected, "tampered DCP at stored path is rejected with hashMismatch")

            var missingSettings = Adjustments()
            missingSettings.processing = .v4
            missingSettings.inputProfile = CameraInputProfileSettings(
                source: .dcpFile,
                sha256: String(repeating: "c", count: 64),
                profileName: "Missing Profile"
            )
            let degradedPreview = try engine.render(bayerDng, settings: missingSettings, lut: nil, edge: 64)
            try check((degradedPreview?.image.width ?? 0) > 0, "missing DCP degrades cleanly to embedded matrix in preview")
            var exportHardFailed = false
            let outPng = tmpProfileDir.appendingPathComponent("should_not_exist.png")
            do {
                _ = try engine.render(bayerDng, settings: missingSettings, lut: nil, edge: nil, output: outPng)
            } catch {
                exportHardFailed = true
            }
            try check(exportHardFailed && !FileManager.default.fileExists(atPath: outPng.path),
                      "missing DCP hard-fails export without silently falling back")
            print("PASS: WP4 CameraInputProfileBridge, CameraInputProfileStore, tamper protection, and Engine preview/export fallback")
        }

        do {
            let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-782-preflight-\(UUID().uuidString)", isDirectory: true)
            let outputDir = dir.appendingPathComponent("output")
            try FileManager.default.createDirectory(at: outputDir, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: dir) }
            let photoURL = dir.appendingPathComponent("hdr-candidate.png")
            try writeRasterFixture(rasterFixtureImage(), to: photoURL, type: "public.png" as CFString)
            let store = try MacEditPersistence(directory: dir.appendingPathComponent("edits"))
            var hdrSettings = Adjustments()
            hdrSettings.hdr = HDRSettings()
            try store.save(photoURL, state: .init(settings: hdrSettings, filmID: ""))
            let photo = try MacCollectionPhoto(photoURL)
            let prep = MacCollectionExportPreparation(
                selection: [photo.id],
                photos: [photo.id: photo],
                drafts: [],
                activeFile: nil,
                activeRecord: nil,
                activeRevision: UUID(),
                activeAIBusy: false,
                store: store,
                films: [],
                skipped: [],
                format: .tiff,
                longEdge: nil,
                directory: outputDir,
                adaptiveJPEG: false,
                probeHDRSource: { _, _ in HDRSourceInfo(native: sony2fuji_hdr_source_info_v1()) }
            )
            let review = try prep.prepare()
            try check(!review.ready && review.rows.count == 1 && review.rows[0].error != nil,
                      "MacCollectionExportPreparation rejects HDR photo with 16-bit TIFF during preflight")
            try check(review.rows[0].error?.localizedDescription == L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"),
                      "MacCollectionExportPreparation surfaces localized HDR TIFF rejection message")
            print("PASS: #782 MacCollectionExportPreparation HDR + 16-bit TIFF preflight rejection")
        }

        do {
            let rootDir = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            let bayerDng = rootDir.appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
            let hdrHeic = rootDir.appendingPathComponent("lutools/tests/fixtures/hdr/chart-iso-gainmap.heic")
            let lensXml = rootDir.appendingPathComponent("lutools/tests/fixtures/lenses.xml")
            let analogDir = rootDir.appendingPathComponent("Shared/AnalogAssets")
            let wbRoot = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-raster-wb-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: wbRoot, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: wbRoot) }
            try runRasterWhiteBalanceChecks(root: wbRoot, bayerDNG: bayerDng)
            try runMasterRecipePreviewChecks(root: wbRoot, bayerDNG: bayerDng, lensDB: lensXml, analogAssetsDir: analogDir)
            try runAutoAdjustChecks(root: wbRoot, bayerDNG: bayerDng, hdrHEIC: hdrHeic)
            try runLookPreviewChecks(root: wbRoot, rootDir: rootDir, bayerDNG: bayerDng, hdrHEIC: hdrHeic)
            try runLookPreviewSwitchChecks(root: wbRoot, rootDir: rootDir, bayerDNG: bayerDng)
        }

        do {
            let backupRoot = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-store-backup-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: backupRoot, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: backupRoot) }
            try StoreBackupChecks.run(root: backupRoot)
            try PhotoIdentityChecks.run(root: backupRoot)
            try PhotoIdentityFlowChecks.run(root: backupRoot)
            try PhotoIdentityRegressionChecks.run(root: backupRoot)
        }
    }
}
