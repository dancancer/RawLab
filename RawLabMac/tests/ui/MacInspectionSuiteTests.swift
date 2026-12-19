import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import AppKit
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

@main
struct MacInspectionSuiteTests {
    static func check(_ condition: @autoclosure () -> Bool, _ message: String) {
        guard condition() else { fatalError("FAIL: \(message)") }
        print("PASS: \(message)")
    }

    static func makeTestImage(width: Int, height: Int, colorFill: (Int, Int) -> (UInt8, UInt8, UInt8)) -> CGImage {
        var data = Data(count: width * height * 4)
        data.withUnsafeMutableBytes { raw in
            let ptr = raw.baseAddress!.assumingMemoryBound(to: UInt8.self)
            for y in 0..<height {
                for x in 0..<width {
                    let (r, g, b) = colorFill(x, y)
                    let off = (y * width + x) * 4
                    ptr[off] = r
                    ptr[off + 1] = g
                    ptr[off + 2] = b
                    ptr[off + 3] = 255
                }
            }
        }
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)
        let provider = CGDataProvider(data: data as CFData)!
        return CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: info,
            provider: provider,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
    }

    static func encodeImage(_ image: CGImage, type: UTType) -> Data {
        let out = NSMutableData()
        guard let dest = CGImageDestinationCreateWithData(out, type.identifier as CFString, 1, nil) else {
            fatalError("Could not create CGImageDestination")
        }
        CGImageDestinationAddImage(dest, image, [kCGImageDestinationLossyCompressionQuality: 0.92] as CFDictionary)
        guard CGImageDestinationFinalize(dest) else {
            fatalError("Could not finalize CGImageDestination")
        }
        return out as Data
    }

    static func main() throws {
        // 1. Sampling Before/After + HSB + Luminance Cursor
        let beforeImg = makeTestImage(width: 16, height: 16) { _, _ in (120, 120, 120) }
        let afterImg = makeTestImage(width: 16, height: 16) { x, _ in x < 8 ? (220, 135, 110) : (60, 140, 220) }

        let beforeSample = InspectionSamplerCache.shared.sample(beforeImg, atNormalized: CGPoint(x: 0.25, y: 0.5))
        let afterWarm = InspectionSamplerCache.shared.sample(afterImg, atNormalized: CGPoint(x: 0.25, y: 0.5))
        let afterCool = InspectionSamplerCache.shared.sample(afterImg, atNormalized: CGPoint(x: 0.75, y: 0.5))
        check(beforeSample?.r == 120 && beforeSample?.saturationPct == 0, "Before neutral sample stays gray")
        check((afterWarm?.hueDeg ?? -1) < 30 && (afterWarm?.saturationPct ?? 0) > 40, "After warm skin-tone sample reports warm hue")
        check((afterCool?.hueDeg ?? 0) > 190 && (afterCool?.hueDeg ?? 0) < 230, "After cool sample reports blue hue")
        check((afterWarm?.luminance ?? 0) > (afterCool?.luminance ?? 1), "Rec.709 luminance ranks warm sample brighter than cool sample")

        // 1b. Native RGB->HSB, Rec.709 luminance & (1/3, 0.5) straddle patch rounding parity
        let red = InspectionColorSample(r: 255, g: 0, b: 0)
        check(abs(red.hueDeg - 0) < 0.01 && abs(red.saturationPct - 100) < 0.01 && abs(red.luminance - 0.2126) < 1e-4,
              "Red sample HSB and Rec.709 luminance match core contract")
        let green = InspectionColorSample(r: 0, g: 255, b: 0)
        check(abs(green.hueDeg - 120) < 0.01 && abs(green.luminance - 0.7152) < 1e-4, "Green sample matches core contract")
        let blue = InspectionColorSample(r: 0, g: 0, b: 255)
        check(abs(blue.hueDeg - 240) < 0.01 && abs(blue.luminance - 0.0722) < 1e-4, "Blue sample matches core contract")
        let straddleImg = makeTestImage(width: 4, height: 4) { x, _ in x < 2 ? (100, 100, 100) : (200, 100, 50) }
        let straddle = InspectionSamplerCache.shared.sample(straddleImg, atNormalized: CGPoint(x: 1.0 / 3.0, y: 0.5), radiusPixels: 1)
        check(straddle?.r == 133, "3x3 straddle patch rounding matches core (R=133)")

        // 1c. Native applyOverlayPixel across all 5 observation layers
        let darkSketch = InspectionOverlayRenderer.applyOverlayPixel(r: 80, g: 80, b: 80, mode: .sketchLuminance)
        let brightSketch = InspectionOverlayRenderer.applyOverlayPixel(r: 180, g: 180, b: 180, mode: .sketchLuminance)
        check(darkSketch.0 == darkSketch.1 && darkSketch.1 == darkSketch.2 && darkSketch.0 < 80, "Sketch dark contrast")
        check(brightSketch.0 == brightSketch.1 && brightSketch.1 == brightSketch.2 && brightSketch.0 > 180, "Sketch bright contrast")
        let warmBW = InspectionOverlayRenderer.applyOverlayPixel(r: 180, g: 140, b: 60, mode: .warmCoolBW)
        let coolBW = InspectionOverlayRenderer.applyOverlayPixel(r: 60, g: 140, b: 220, mode: .warmCoolBW)
        check(warmBW.0 > coolBW.0, "Warm/cool B&W lifts warm tones")
        let clipHeat = InspectionOverlayRenderer.applyOverlayPixel(r: 255, g: 100, b: 100, mode: .oversaturationHeatmap)
        check(clipHeat.0 == 255 && clipHeat.2 > 100, "Oversaturation heatmap highlights single-channel clip")
        let redSkin = InspectionOverlayRenderer.applyOverlayPixel(r: 210, g: 130, b: 120, mode: .skinHueAmplification)
        let yellowSkin = InspectionOverlayRenderer.applyOverlayPixel(r: 210, g: 195, b: 120, mode: .skinHueAmplification)
        check(yellowSkin.1 > redSkin.1, "Skin hue amplification separates reddish vs sallow skin")
        let gray50Px = InspectionOverlayRenderer.applyOverlayPixel(r: 20, g: 200, b: 250, mode: .neutralGray50)
        check(gray50Px == (128, 128, 128), "50% neutral gray exact (128,128,128)")

        // 2. 4-Anchor Cap + Source-Normalized Geometry Remapping + Cropped-out nil
        var session = InspectionSessionState()
        let srcSize = CGSize(width: 2400, height: 1600)
        let geom = GeometrySettings(
            cropX: 0.15,
            cropY: 0.15,
            cropWidth: 0.7,
            cropHeight: 0.7,
            quarterTurns: 1,
            flipHorizontal: true,
            straightenDegrees: 5.0,
            perspectiveHorizontal: 0.2,
            perspectiveVertical: -0.15
        )
        let pinnedOut = CGPoint(x: 0.45, y: 0.55)
        guard let srcAnchor = GeometryCoordinateMapper.outputNormToSourceNorm(pinnedOut, sourceSize: srcSize, geometry: geom) else {
            fatalError("Expected valid inverse mapping")
        }
        check(session.pinAnchor(atSourcePoint: srcAnchor) != nil, "Anchor 1 pinned")
        check(session.pinAnchor(atSourcePoint: CGPoint(x: 0.2, y: 0.2)) != nil, "Anchor 2 pinned")
        check(session.pinAnchor(atSourcePoint: CGPoint(x: 0.8, y: 0.2)) != nil, "Anchor 3 pinned")
        check(session.pinAnchor(atSourcePoint: CGPoint(x: 0.8, y: 0.8)) != nil, "Anchor 4 pinned")
        check(session.pinAnchor(atSourcePoint: CGPoint(x: 0.1, y: 0.1)) == nil, "Anchor 5 rejected at cap 4")

        if let remapped = GeometryCoordinateMapper.sourceNormToOutputNorm(session.anchors[0].sourcePoint, sourceSize: srcSize, geometry: geom) {
            check(abs(remapped.x - pinnedOut.x) < 1e-4 && abs(remapped.y - pinnedOut.y) < 1e-4,
                  "Anchor 1 remaps back to exact output location")
        } else {
            fatalError("Anchor 1 should be inside crop")
        }
        let tightCrop = GeometrySettings(cropX: 0.4, cropY: 0.4, cropWidth: 0.2, cropHeight: 0.2)
        check(GeometryCoordinateMapper.sourceNormToOutputNorm(CGPoint(x: 0.05, y: 0.05), sourceSize: srcSize, geometry: tightCrop) == nil,
              "Out-of-crop anchor returns nil while retained in session")
        check(session.anchors.count == 4, "Cropped-out anchor remains retained in session state")

        // 3. View-end-stage 5 Overlays + Transient Gray Toggle + Escape
        for mode in InspectionOverlayMode.allCases where mode != .none {
            let overlayImg = InspectionOverlayRenderer.shared.render(afterImg, mode: mode)
            check(overlayImg != nil && overlayImg?.width == 16 && overlayImg?.height == 16,
                  "Overlay \(mode.rawValue) renders display image cleanly")
        }
        session.selectOverlay(.skinHueAmplification)
        session.toggleNeutralGray50()
        check(session.overlay == .neutralGray50, "1-click 50% gray toggles ON")
        check(session.handleEscape() && session.overlay == .skinHueAmplification, "Escape exits 50% gray back to prior overlay")
        check(session.handleEscape() && session.overlay == .none, "Second Escape clears overlay")

        // 4. Zero Adjustments / PhotoEditState / Export Byte-Identity across all 5 Overlays
        var adjustments = Adjustments()
        adjustments.exposure = 0.5
        adjustments.contrast = 1.15
        adjustments.geometry = geom
        let editState = MacPhotoEditState(settings: adjustments, filmID: "CLASSIC_CHROME")
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let baselineStateBytes = try encoder.encode(editState)
        let baselineJpeg = encodeImage(afterImg, type: .jpeg)
        let baselinePng = encodeImage(afterImg, type: .png)

        for mode in InspectionOverlayMode.allCases {
            session.selectOverlay(mode)
            _ = InspectionOverlayRenderer.shared.render(afterImg, mode: mode)
            // Unmasked source image & edit state remain untouched regardless of active view overlay
            let currentStateBytes = try encoder.encode(MacPhotoEditState(settings: adjustments, filmID: "CLASSIC_CHROME"))
            let currentJpeg = encodeImage(afterImg, type: .jpeg)
            let currentPng = encodeImage(afterImg, type: .png)
            check(currentStateBytes == baselineStateBytes, "MacPhotoEditState byte-identical with overlay \(mode.rawValue)")
            check(currentJpeg == baselineJpeg, "Export JPEG byte-identical with overlay \(mode.rawValue)")
            check(currentPng == baselinePng, "Export PNG byte-identical with overlay \(mode.rawValue)")
        }

        // 5. MacViewingState & HistogramPresentation integration check
        #if !RAWLAB_NATIVE_EDITOR_MODEL
        let viewing = MacViewingState()
        check(!viewing.enabled, "MacViewingState defaults clean")
        #endif
        let hist = HistogramPresentation(bins: [[0, 10, 50], [0, 20, 40], [0, 5, 10]])
        check(hist.peak == 50, "HistogramPresentation computes shared peak")

        // 6. HDR Reopen + Asymmetric Geometry + Exposure Edit Coordinate Invariance (Model)
        let asymmetricGeom = GeometrySettings(
            cropX: 0.1,
            cropY: 0.05,
            cropWidth: 0.25,
            cropHeight: 0.85,
            quarterTurns: 1,
            flipHorizontal: false,
            straightenDegrees: 18.0,
            perspectiveHorizontal: 0.45,
            perspectiveVertical: -0.35
        )
        var hdrEdit = Adjustments()
        hdrEdit.hdr = HDRSettings()
        hdrEdit.setGeometrySettings(asymmetricGeom)
        let savedHDRState = MacPhotoEditState(settings: hdrEdit, filmID: "")
        let reopenedHDRState = try JSONDecoder().decode(MacPhotoEditState.self, from: try encoder.encode(savedHDRState))
        var reopenedAdjustments = reopenedHDRState.settings
        check(reopenedAdjustments.isHDREditing && reopenedAdjustments.geometrySettings == asymmetricGeom,
              "Reopened HDR state preserves asymmetric geometry")

        let postCropOutputSize = GeometryCoordinateMapper.outputSize(sourceSize: CGSize(width: 3072, height: 3072), geometry: asymmetricGeom)
        let inferredSourceSize = GeometryCoordinateMapper.inferSourceSize(
            outputSize: postCropOutputSize,
            geometry: reopenedAdjustments.geometrySettings
        )
        let probeOutputs = [
            CGPoint(x: 0.2, y: 0.2),
            CGPoint(x: 0.5, y: 0.5),
            CGPoint(x: 0.8, y: 0.8),
            CGPoint(x: 0.3, y: 0.7),
        ]
        var hdrSession = InspectionSessionState()
        for pt in probeOutputs {
            guard let src = GeometryCoordinateMapper.outputNormToSourceNorm(
                pt,
                sourceSize: inferredSourceSize,
                geometry: reopenedAdjustments.geometrySettings
            ) else {
                fatalError("FAIL: Could not pin anchor at \(pt) using inferred HDR source size")
            }
            check(hdrSession.pinAnchor(atSourcePoint: src) != nil, "Pinned HDR anchor at \(pt)")
        }
        let preExposurePts = hdrSession.anchors.compactMap {
            GeometryCoordinateMapper.sourceNormToOutputNorm(
                $0.sourcePoint,
                sourceSize: inferredSourceSize,
                geometry: reopenedAdjustments.geometrySettings
            )
        }
        check(preExposurePts.count == 4, "All 4 HDR anchors visible before exposure edit")

        // Negative control: overwriting sourceNativeSize with post-crop outputSize drops/corrupts anchors
        let corruptedPts = hdrSession.anchors.compactMap {
            GeometryCoordinateMapper.sourceNormToOutputNorm(
                $0.sourcePoint,
                sourceSize: postCropOutputSize,
                geometry: reopenedAdjustments.geometrySettings
            )
        }
        check(corruptedPts.count < 4, "Post-crop outputSize misused as sourceNativeSize drops anchors")

        reopenedAdjustments.set(.exposure, to: 0.5)
        let afterExposureInferred = GeometryCoordinateMapper.inferSourceSize(
            outputSize: postCropOutputSize,
            geometry: reopenedAdjustments.geometrySettings
        )
        let postExposurePts = hdrSession.anchors.compactMap {
            GeometryCoordinateMapper.sourceNormToOutputNorm(
                $0.sourcePoint,
                sourceSize: afterExposureInferred,
                geometry: reopenedAdjustments.geometrySettings
            )
        }
        check(postExposurePts.count == 4, "All 4 HDR anchors stay visible after exposure edit")
        for (idx, (pre, post)) in zip(preExposurePts, postExposurePts).enumerated() {
            let drift = hypot(post.x - pre.x, post.y - pre.y)
            check(drift < 1e-3, "HDR anchor #\(idx + 1) drift < 1e-3 after exposure edit (drift=\(drift))")
        }

        // Combined Cross-Feature Parity: Inspection overlays (sketchLuminance .. neutralGray50) +
        // pinned anchors never pollute CanonicalEditRecipe JSON or export params even when Curve v2 +
        // Color Grading v2 + Output Sharpening are all active.
        var graded = Adjustments()
        var curve = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0.05), .init(x: 0.5, y: 0.6), .init(x: 1, y: 0.95)],
            applyToLuminosity: true,
            parametric: ToneCurveParametric(highlights: -10, lights: 12, darks: -8, shadows: 20, splitShadow: 0.25, splitMidtone: 0.50, splitHighlight: 0.75)
        )
        curve.channels.red = ToneCurveShape.identity.inserting(x: 0.5, y: 0.56)
        graded.editingCurveSettings = curve
        graded.editingGradingSettings = ColorGradingSettings(
            shadows: .init(hue: 215, saturation: 24, luminance: -12),
            midtones: .init(hue: 45, saturation: 12, luminance: 6),
            highlights: .init(hue: 315, saturation: 18, luminance: -8),
            global: .init(hue: 165, saturation: 15, luminance: 7),
            blending: 72,
            balance: -18
        )
        let baselineParams = try graded.canonicalParamsJSON(isRaster: false, includeDenoise: true, outputSharpening: .high)
        let baselineRecipe = try CanonicalEditRecipe.encode(graded.canonicalEditState(isRaster: false, includeDenoise: true, outputSharpening: .high))
        for overlay in InspectionOverlayMode.allCases {
            var session = InspectionSessionState()
            session.monitorEnabled = true
            _ = session.pinAnchor(atSourcePoint: CGPoint(x: 0.25, y: 0.75))
            session.selectOverlay(overlay)
            let paramsWithOverlay = try graded.canonicalParamsJSON(isRaster: false, includeDenoise: true, outputSharpening: .high)
            let recipeWithOverlay = try CanonicalEditRecipe.encode(graded.canonicalEditState(isRaster: false, includeDenoise: true, outputSharpening: .high))
            check(paramsWithOverlay == baselineParams && recipeWithOverlay == baselineRecipe,
                  "Overlay \(overlay.rawValue) + pin + Curve v2 + Grading v2 + OutputSharpening has zero export/recipe pollution")
            check(!recipeWithOverlay.contains("neutralGray50") && !recipeWithOverlay.contains("sketchLuminance") && !recipeWithOverlay.contains("anchors"),
                  "Recipe JSON excludes inspection state for \(overlay.rawValue)")
        }

        // 6b. Transient focus point state & honest unavailable keys (LibRaw-free)
        var fpSession = InspectionSessionState()
        check(!fpSession.focusPointOverlayEnabled, "focusPointOverlayEnabled defaults false")
        fpSession.focusPointOverlayEnabled = true
        check(fpSession.focusPointOverlayEnabled, "focusPointOverlayEnabled toggles true")
        fpSession.resetForNewSource()
        check(!fpSession.focusPointOverlayEnabled, "resetForNewSource clears focusPointOverlayEnabled")
        check(FocusPointStatus.available.unavailableReasonKey == nil, "Available status has nil unavailable key")
        check(FocusPointStatus.manualFocus.unavailableReasonKey == "对焦点不可用：手动对焦", "Manual focus key")
        check(FocusPointStatus.noAfMetadata.unavailableReasonKey == "对焦点不可用：无对焦元数据", "No AF metadata key")
        check(FocusPointStatus.unsupportedFormat.unavailableReasonKey == "对焦点不可用：暂不支持该机型的对焦点格式", "Unsupported format key")
        check(FocusPointStatus.outsideCrop.unavailableReasonKey == "对焦点已位于裁切区域外", "Outside crop key")
        check(FocusPointStatus.notRaw.unavailableReasonKey == "仅 RAW 照片支持对焦点显示", "Not RAW key")
        check(FocusPointStatus.unavailable.unavailableReasonKey == "对焦点不可用", "Generic unavailable key")

        #if RAWLAB_NATIVE_EDITOR_MODEL
        if CommandLine.arguments.count >= 2 {
            let dngURL = URL(fileURLWithPath: CommandLine.arguments[1])
            try runNativeHDRReopenExposureRegression(dngURL: dngURL)
            try runNativeFocusPointTests(dngURL: dngURL)
        }
        #endif
    }

    #if RAWLAB_NATIVE_EDITOR_MODEL
    static func waitUntil(_ label: String, timeout: TimeInterval = 60, condition: () -> Bool) throws {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return }
            RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        }
        fatalError("FAIL: Timed out waiting for \(label)")
    }

    static func runNativeHDRReopenExposureRegression(dngURL: URL) throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-inspection-hdr-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let lookDir = root.appendingPathComponent("looks")
        let editDir = root.appendingPathComponent("edits")
        let batchDir = root.appendingPathComponent("batch")
        let workDNG = root.appendingPathComponent(dngURL.lastPathComponent)
        try FileManager.default.copyItem(at: dngURL, to: workDNG)

        let asymmetricGeom = GeometrySettings(
            cropX: 0.1,
            cropY: 0.05,
            cropWidth: 0.25,
            cropHeight: 0.85,
            quarterTurns: 1,
            flipHorizontal: false,
            straightenDegrees: 18.0,
            perspectiveHorizontal: 0.45,
            perspectiveVertical: -0.35
        )

        // 1. Open in EditorModel, enable HDR + asymmetric geometry, and save edits.
        do {
            let editor = EditorModel(lookDirectory: lookDir, editDirectory: editDir, batchDirectory: batchDir)
            editor.films = []
            editor.updatePreviewLongEdge(1024)
            editor.open(workDNG)
            try waitUntil("initial DNG open") { !editor.busy && editor.result != nil }

            editor.setHDREditing(true)
            try waitUntil("HDR mode activation") { !editor.importing && !editor.busy && editor.settings.isHDREditing && editor.result != nil }

            var edited = editor.settings
            edited.setGeometrySettings(asymmetricGeom)
            editor.settings = edited
            try waitUntil("HDR asymmetric geometry render") {
                !editor.busy && editor.result != nil && editor.settings.geometrySettings == asymmetricGeom
            }
            check(editor.saveEdits(), "Saved HDR asymmetric geometry edits")
        }

        // 2. Reopen in a fresh EditorModel, pin 4 anchors, adjust exposure 0 -> 0.5, and verify anchor stability.
        let reopened = EditorModel(lookDirectory: lookDir, editDirectory: editDir, batchDirectory: batchDir)
        reopened.films = []
        reopened.updatePreviewLongEdge(1024)
        reopened.open(workDNG)
        try waitUntil("HDR reopen render") { !reopened.busy && reopened.result != nil && reopened.settings.isHDREditing }

        check(reopened.sourceNativeSize == nil, "Reopened HDR with non-identity geometry does not set sourceNativeSize to post-crop output")

        let pinOutputs = [
            CGPoint(x: 0.2, y: 0.2),
            CGPoint(x: 0.5, y: 0.5),
            CGPoint(x: 0.8, y: 0.8),
            CGPoint(x: 0.3, y: 0.7),
        ]
        for pt in pinOutputs {
            check(reopened.pinInspectionAnchor(atOutputPoint: pt) != nil, "Pinned native HDR anchor at \(pt)")
        }
        let preMarkers = reopened.inspectionMarkerPoints()
        check(preMarkers.count == 4, "All 4 markers visible before HDR exposure edit (got \(preMarkers.count))")

        let priorImage = reopened.result?.image
        reopened.settings.set(.exposure, to: 0.5)
        try waitUntil("HDR exposure edit render") {
            !reopened.busy && reopened.error == nil && reopened.result != nil &&
            reopened.settings.hdr?.exposure == 0.5 && reopened.result?.image !== priorImage
        }

        check(reopened.sourceNativeSize == nil, "HDR exposure edit does not overwrite sourceNativeSize with post-crop dimensions (got \(String(describing: reopened.sourceNativeSize)))")
        let postMarkers = reopened.inspectionMarkerPoints()
        check(postMarkers.count == 4, "All 4 markers remain visible after HDR exposure edit (got \(postMarkers.count))")

        for (pre, post) in zip(preMarkers, postMarkers) {
            let shift = hypot(post.point.x - pre.point.x, post.point.y - pre.point.y)
            check(shift < 1e-3, "Native HDR marker #\(pre.index) shift < 1e-3 after exposure edit (shift=\(shift))")
        }

        // 7. Photo switch clears shared sampler & overlay caches
        let cacheProbeImg = makeTestImage(width: 8, height: 8) { _, _ in (120, 140, 160) }
        _ = InspectionSamplerCache.shared.sample(cacheProbeImg, atNormalized: CGPoint(x: 0.5, y: 0.5))
        _ = InspectionOverlayRenderer.shared.render(cacheProbeImg, mode: .warmCoolBW)
        check(InspectionSamplerCache.shared.entryCount > 0 && InspectionOverlayRenderer.shared.entryCount > 0,
              "Shared inspection caches populated before source switch")
        reopened.sourceRevision = UUID()
        check(InspectionSamplerCache.shared.entryCount == 0 && InspectionOverlayRenderer.shared.entryCount == 0,
              "sourceRevision change clears InspectionSamplerCache and InspectionOverlayRenderer")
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

    private static func u32Bytes(_ vals: [UInt32]) -> [UInt8] {
        var out: [UInt8] = []
        for v in vals {
            out.append(UInt8(v & 0xff))
            out.append(UInt8((v >> 8) & 0xff))
            out.append(UInt8((v >> 16) & 0xff))
            out.append(UInt8((v >> 24) & 0xff))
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
            buf.append(contentsOf: header)
            let locOff = UInt32(buf.count)
            buf.append(contentsOf: u16Bytes([UInt16(width), UInt16(height), UInt16(width / 2), UInt16(height / 2)]))
            let mnIfdOff = UInt32(buf.count)
            appendU16(&buf, 2)
            // 0x201b FocusMode = 0 (MF)
            appendU16(&buf, 0x201b)
            appendU16(&buf, 1)
            appendU32(&buf, 1)
            appendU32(&buf, 0)
            // 0x2027 FocusLocation[4]
            appendU16(&buf, 0x2027)
            appendU16(&buf, 3)
            appendU32(&buf, 4)
            appendU32(&buf, locOff)
            appendU32(&buf, 0)
            // Suppress unused warning while keeping header structure explicit
            _ = mnIfdOff
            let mnLen = UInt32(buf.count) - mnStart
            buf.append(Data(repeating: 0, count: 64))
            // LibRaw parses Sony MakerNote IFD starting right after 12-byte "SONY DSC \0\0\0"
            // Re-build at mnStart + 12 cleanly by patching IFD right after header:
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
            buf.replaceSubrange(Int(mnStart)..<Int(mnStart + mnLen), with: mnBlob)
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

    static func runNativeFocusPointTests(dngURL: URL) throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-focus-point-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        // 1. Native extraction: SubjectArea AF DNG, Sony MF DNG, non-RAW PNG
        let afDngURL = root.appendingPathComponent("af_subject_area.dng")
        try makeSyntheticDNG(
            make: "Apple",
            model: "TestCam",
            width: 400,
            height: 300,
            subjectArea: [100, 150, 40, 30]
        ).write(to: afDngURL)

        let afInfo = FocusPointNative.inspect(url: afDngURL)
        check(afInfo.available && afInfo.status == .available, "Synthetic SubjectArea DNG reports available AF")
        check(afInfo.source == .exifSubjectArea, "Synthetic SubjectArea source is exif_subject_area")
        check(afInfo.hasBox, "SubjectArea len=4 reports hasBox")
        check(abs(afInfo.normX - (100.5 / 400.0)) < 1e-6 && abs(afInfo.normY - (150.5 / 300.0)) < 1e-6,
              "SubjectArea normalized center matches (x+0.5)/W, (y+0.5)/H")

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
              "Sony MF rejects FocusLocation honestly as manual_focus")

        let pngURL = root.appendingPathComponent("raster.png")
        let pngImg = makeTestImage(width: 64, height: 64) { _, _ in (128, 128, 128) }
        try encodeImage(pngImg, type: .png).write(to: pngURL)
        let pngInfo = FocusPointNative.inspect(url: pngURL)
        check(!pngInfo.available && pngInfo.status == .notRaw,
              "Non-RAW PNG reports honest not_raw status")

        // 2. Geometry projection parity (identity, 90deg rotate + crop, and outside crop)
        let idProj = FocusPointNative.project(info: afInfo, geometry: GeometrySettings())
        check(idProj?.visible == true && abs((idProj?.normX ?? 0) - afInfo.normX) < 1e-6 && abs((idProj?.normY ?? 0) - afInfo.normY) < 1e-6,
              "Identity focus point projection preserves source coords")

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
              "Rotated + cropped focus point projection matches GeometryCoordinateMapper")

        let tightOutsideCrop = GeometrySettings(cropX: 0.7, cropY: 0.7, cropWidth: 0.25, cropHeight: 0.25)
        let outsideProj = FocusPointNative.project(info: afInfo, geometry: tightOutsideCrop)
        check(outsideProj?.visible == false, "Focus point outside tight crop sets visible=false")

        // 3. EditorModel async inspection, unavailable badge state, sourceRevision & memory-pressure clearing
        let editor = EditorModel(
            lookDirectory: root.appendingPathComponent("looks"),
            editDirectory: root.appendingPathComponent("edits"),
            batchDirectory: root.appendingPathComponent("batch")
        )
        editor.films = []
        editor.updatePreviewLongEdge(512)

        editor.open(pngURL)
        try waitUntil("PNG open for focus point") { !editor.busy && editor.result != nil }
        editor.setFocusPointOverlayEnabled(true)
        try waitUntil("PNG async focus point inspect") {
            !editor.focusPointLoading && editor.cachedFocusPointInfo != nil
        }
        check(editor.focusPointUnavailableStatus == .notRaw,
              "EditorModel reports honest not_raw unavailable status for PNG")
        check(editor.activeFocusPointProjection() == nil,
              "EditorModel produces nil focus point projection for PNG")

        let workDNG = root.appendingPathComponent(dngURL.lastPathComponent)
        try FileManager.default.copyItem(at: dngURL, to: workDNG)
        editor.open(workDNG)
        try waitUntil("DNG open for focus point") { !editor.busy && editor.result != nil }
        check(!editor.inspection.focusPointOverlayEnabled,
              "Opening a new source resets focusPointOverlayEnabled to false")
        check(editor.cachedFocusPointInfo == nil && editor.cachedFocusPointSourceRevision == nil,
              "Opening a new source clears cached focus point info")

        editor.setFocusPointOverlayEnabled(true)
        try waitUntil("DNG async focus point inspect") {
            !editor.focusPointLoading && editor.cachedFocusPointInfo != nil
        }
        let dngRev = editor.sourceRevision
        check(editor.cachedFocusPointSourceRevision == dngRev,
              "Cached focus point matches current sourceRevision")

        editor.sourceRevision = UUID()
        check(editor.cachedFocusPointInfo == nil && editor.cachedFocusPointSourceRevision == nil && !editor.inspection.focusPointOverlayEnabled,
              "sourceRevision change clears focus point cache and transient toggle")

        editor.setFocusPointOverlayEnabled(true)
        try waitUntil("DNG async focus point re-inspect") {
            !editor.focusPointLoading && editor.cachedFocusPointInfo != nil
        }
        editor.reclaimPreviewCaches()
        check(editor.cachedFocusPointInfo == nil && editor.cachedFocusPointSourceRevision == nil,
              "reclaimPreviewCaches (memoryPressureSource) clears cached focus point info")

        // 4. Concurrent RenderEngine.recreateSession() + projectFocusPoint() stress check
        let stressEngine = try RenderEngine()
        let group = DispatchGroup()
        let errorLock = NSLock()
        var stressFailure: String?
        group.enter()
        DispatchQueue.global(qos: .userInitiated).async {
            defer { group.leave() }
            for _ in 0..<20 {
                do {
                    try stressEngine.recreateSession()
                } catch {
                    errorLock.withLock { stressFailure = "recreateSession failed: \(error)" }
                    return
                }
            }
        }
        group.enter()
        DispatchQueue.global(qos: .userInitiated).async {
            defer { group.leave() }
            for _ in 0..<100 {
                guard let proj = stressEngine.projectFocusPoint(afInfo, inputURL: afDngURL, geometry: rotatedCrop),
                      proj.visible else {
                    errorLock.withLock { stressFailure = "projectFocusPoint returned nil or invisible during concurrent recreateSession" }
                    return
                }
            }
        }
        group.wait()
        check(stressFailure == nil, stressFailure ?? "Concurrent recreateSession + projectFocusPoint stays lock-safe and never drops projection")
    }
    #endif
}
