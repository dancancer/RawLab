import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

private func checkMRP(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    guard condition() else {
        throw NSError(domain: "MasterRecipePreviewChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }
}

private func waitForEditorSettle(_ model: EditorModel, _ label: String, timeout: TimeInterval = 30) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while (model.busy || model.importing || model.result == nil) && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkMRP(!model.busy && !model.importing && model.error == nil && model.result != nil,
                 "\(label): busy=\(model.busy) error=\(String(describing: model.error)) result=\(model.result != nil)")
}

private func pendingMasterRecipePreviewIDs(_ model: EditorModel) -> [String] {
    model.lookPreviewCache.pendingIDs(
        for: .masterRecipe,
        masterPanelVisible: model.masterRecipePreviewPanelVisible && model.lookPreviewInspectorVisible,
        visibleMasterRecipeIDs: model.visibleMasterRecipePreviewIDs,
        filmPanelVisible: false
    )
}

private func waitForRecipePreviews(_ model: EditorModel, expectedCount: Int, timeout: TimeInterval = 30) {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        if model.masterRecipePreviews.count >= expectedCount && !model.lookPreviewRunning {
            break
        }
        if !model.lookPreviewRunning && pendingMasterRecipePreviewIDs(model).isEmpty &&
           model.lookPreviewDebounce == nil && !model.busy {
            break
        }
    }
}

private func writeJPEGFixture(to url: URL, width: Int = 256, height: Int = 192) throws {
    var bytes = [UInt8](repeating: 0, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let i = (y * width + x) * 4
            bytes[i] = UInt8((x * 220) / max(1, width - 1) + 20)
            bytes[i + 1] = UInt8((y * 200) / max(1, height - 1) + 30)
            bytes[i + 2] = UInt8(((width - 1 - x) * 180) / max(1, width - 1) + 40)
            bytes[i + 3] = 255
        }
    }
    let cs = CGColorSpace(name: CGColorSpace.sRGB)!
    let provider = CGDataProvider(data: Data(bytes) as CFData)!
    let image = CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                        bytesPerRow: width * 4, space: cs,
                        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
                        provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil) else {
        throw NSError(domain: "MasterRecipePreviewChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "cannot create JPEG destination"])
    }
    CGImageDestinationAddImage(dest, image, [kCGImageDestinationLossyCompressionQuality: 0.92] as CFDictionary)
    try checkMRP(CGImageDestinationFinalize(dest), "failed to write JPEG fixture")
}

private func averageLuminance(_ image: NSImage) -> Double {
    guard let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return -1 }
    let w = cg.width, h = cg.height
    var rgba = [UInt8](repeating: 0, count: w * h * 4)
    let cs = CGColorSpace(name: CGColorSpace.sRGB)!
    guard let ctx = CGContext(data: &rgba, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                              space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return -1 }
    ctx.draw(cg, in: CGRect(x: 0, y: 0, width: w, height: h))
    var sum = 0.0
    for i in stride(from: 0, to: rgba.count, by: 4) {
        sum += 0.2126 * Double(rgba[i]) + 0.7152 * Double(rgba[i + 1]) + 0.0722 * Double(rgba[i + 2])
    }
    return sum / Double(max(1, w * h))
}

private func checkRawCustomWBLazyLensRecipePreviews(dir: URL, bayerDNG: URL, lensDB: URL, expectedCount: Int) throws {
    let rawCopy = dir.appendingPathComponent("custom-wb-raw.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: rawCopy)
    let rawEditsDir = dir.appendingPathComponent("raw-edits", isDirectory: true)
    let store = try MacEditPersistence(directory: rawEditsDir)
    var saved = Adjustments()
    saved.exposure = -0.25
    saved.highlights = -0.30
    saved.shadows = 0.28
    saved.whiteBalanceMode = .custom
    saved.temperature = 6100
    saved.tint = 4
    _ = saved.applyMasterRecipe(.withlukeEpic, fromOriginal: false, isRaw: true)
    saved.strength = 0.85
    try store.save(rawCopy, state: MacPhotoEditState(settings: saved, filmID: ""))

    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("raw-looks", isDirectory: true),
        editDirectory: rawEditsDir,
        batchDirectory: dir.appendingPathComponent("raw-batch", isDirectory: true)
    )
    model.updatePreviewLongEdge(1000)
    let lazyEngine = try RenderEngine(gpuMode: model.gpuModePreference.coreMode)
    lazyEngine.pendingDefaultLensDatabaseURL = lensDB
    model.queue.sync {
        model.engine = lazyEngine
        model.managedEngineID = ObjectIdentifier(lazyEngine)
    }
    model.open(rawCopy)
    try waitForEditorSettle(model, "open custom-WB RAW with lazy lens DB")
    try checkMRP(model.settings.usesCustomWhiteBalance && !model.settings.usesAsShotWhiteBalance,
                 "saved custom WB must restore as custom WB so neutral uses isolated engine")
    let lensConfiguredAfterOpen = model.queue.sync { lazyEngine.pendingDefaultLensDatabaseURL == nil }
    try checkMRP(lensConfiguredAfterOpen, "lensInfo(for:) after frame 1 must trigger lazy setLensDatabase")

    let decodesBefore = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
    model.setMasterRecipePreviewPanelVisible(true)
    waitForRecipePreviews(model, expectedCount: expectedCount)
    let decodesAfter = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
    try checkMRP(model.masterRecipePreviews.count == expectedCount,
                 "RAW custom-WB + lazy lens DB must render all \(expectedCount) v6 live previews (got \(model.masterRecipePreviews.count))")
    try checkMRP(decodesAfter == decodesBefore,
                 "RAW v6 live previews after lazy lens DB must incur 0 extra RAW decodes (got +\(decodesAfter - decodesBefore))")
    for id in [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.withlukeEpic.id,
               MasterRecipe.billyDinhCinema.id, MasterRecipe.iwonaFairyTale.id] {
        guard let img = model.liveMasterRecipePreview(for: id) else {
            try checkMRP(false, "missing live RAW preview for \(id)")
            return
        }
        try checkMRP(img.size.width > 0 && img.size.height > 0 && averageLuminance(img) >= 0,
                     "invalid live RAW preview image for \(id)")
    }
    let rawHamada = averageLuminance(model.masterRecipePreviews[MasterRecipe.hamadaDaylightV2.id]!)
    let rawIwona = averageLuminance(model.masterRecipePreviews[MasterRecipe.iwonaFairyTale.id]!)
    try checkMRP(abs(rawHamada - rawIwona) > 0.5,
                 "RAW live previews for distinct v6 recipes must differ (hamada=\(rawHamada), iwona=\(rawIwona))")
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
}

private func checkJPGRecipePreviews(dir: URL, expectedCount: Int) throws {
    let jpgURL = dir.appendingPathComponent("sample.jpg")
    try writeJPEGFixture(to: jpgURL)
    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("jpg-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("jpg-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("jpg-batch", isDirectory: true)
    )
    model.open(jpgURL)
    try waitForEditorSettle(model, "open JPG fixture")
    model.settings.exposure = -0.2
    model.settings.temperature = 5800
    model.settings.tint = 8
    model.schedule(forceExact: true)
    try waitForEditorSettle(model, "render adjusted JPG fixture")
    model.setMasterRecipePreviewPanelVisible(true)
    waitForRecipePreviews(model, expectedCount: expectedCount)
    try checkMRP(model.masterRecipePreviews.count == expectedCount,
                 "JPG with base adjustments must render all \(expectedCount) v6 live previews (got \(model.masterRecipePreviews.count))")
    for id in [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.billyDinhCinema.id, MasterRecipe.iwonaFairyTale.id] {
        guard let img = model.liveMasterRecipePreview(for: id) else {
            try checkMRP(false, "missing live JPG preview for \(id)")
            return
        }
        try checkMRP(img.size.width > 0 && img.size.height > 0 && averageLuminance(img) >= 0,
                     "invalid live JPG preview image for \(id)")
    }
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
}

private func checkRecipePreviewFailureDiagnostics(dir: URL, bayerDNG: URL, expectedCount: Int) throws {
    let missingRaw = dir.appendingPathComponent("vanishing.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: missingRaw)
    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("diag-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("diag-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("diag-batch", isDirectory: true)
    )
    model.open(missingRaw)
    try waitForEditorSettle(model, "open vanishing RAW before deletion")
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
    try FileManager.default.removeItem(at: missingRaw)

    final class DiagCapture: @unchecked Sendable {
        let lock = NSLock()
        var stages: [String] = []
        var recipes: [String] = []
    }
    let captured = DiagCapture()
    DiagnosticCenter.appErrorDiagnostics.setFailureObserver { operation, stage, _, _, context, _ in
        guard operation == .preview, stage == "renderMasterRecipePreview" else { return }
        captured.lock.lock()
        captured.stages.append(stage)
        if let r = context["recipe"] { captured.recipes.append(r) }
        captured.lock.unlock()
    }
    defer { DiagnosticCenter.appErrorDiagnostics.setFailureObserver(nil) }

    model.setMasterRecipePreviewPanelVisible(true)
    waitForRecipePreviews(model, expectedCount: expectedCount, timeout: 10)
    let (stages, recipes) = captured.lock.withLock { (captured.stages, captured.recipes) }
    try checkMRP(model.masterRecipePreviews.isEmpty,
                 "deleted RAW must keep static icon fallback (0 live previews)")
    try checkMRP(!stages.isEmpty && recipes.contains(MasterRecipe.hamadaDaylightV2.id),
                 "recipe preview render failures must record appErrorDiagnostics (stages=\(stages), recipes=\(recipes))")
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
}

func runMasterRecipePreviewChecks(root: URL, bayerDNG: URL, lensDB: URL, analogAssetsDir: URL) throws {
    let dir = root.appendingPathComponent("master-recipe-previews", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

    try checkMRP(FileManager.default.isReadableFile(atPath: bayerDNG.path), "bayer-demosaic.dng fixture exists")
    try checkMRP(FileManager.default.isReadableFile(atPath: lensDB.path), "lenses.xml fixture exists")
    try checkMRP(FileManager.default.fileExists(atPath: analogAssetsDir.path), "Shared/AnalogAssets exists")
    analogAssetsDir.path.withCString { _ = sony2fuji_analog_set_assets_dir($0) }
    try checkMRP(AnalogBridge.isAvailable, "Analog assets must load for opticalDiffusion & filmEmulsion recipe checks")

    let expectedCount = MasterRecipe.selectableRecipes.count
    try checkMRP(expectedCount == 13, "expected 13 selectable v6 recipes, got \(expectedCount)")
    try checkMRP(MasterRecipe.billyDinhCinema.opticalDiffusion?.enabled == true,
                 "billy_dinh_cinema must exercise opticalDiffusion")
    try checkMRP(MasterRecipe.iwonaFairyTale.opticalDiffusion?.enabled == true &&
                 MasterRecipe.iwonaFairyTale.filmEmulsion?.enabled == true,
                 "iwona_fairy_tale must exercise opticalDiffusion + filmEmulsion")

    try checkRawCustomWBLazyLensRecipePreviews(dir: dir, bayerDNG: bayerDNG, lensDB: lensDB, expectedCount: expectedCount)
    try checkJPGRecipePreviews(dir: dir, expectedCount: expectedCount)
    try checkRecipePreviewFailureDiagnostics(dir: dir, bayerDNG: bayerDNG, expectedCount: expectedCount)

    print("PASS: MasterRecipePreviewChecks (RAW custom-WB + lazy lens DB 13/13 w/ 0 extra decodes, JPG 13/13 incl. opticalDiffusion+filmEmulsion, failure diagnostics)")
}
