import AppKit
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

private struct RasterWBFailure: Error, CustomStringConvertible {
    let message: String
    var description: String { message }
}

private func checkWB(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    if !condition() { throw RasterWBFailure(message: message) }
}

private func makeGradientCGImage(rBias: Int = 0, gBias: Int = 0, bBias: Int = 0) -> CGImage {
    let w = 96, h = 64
    var bytes = [UInt8](repeating: 255, count: w * h * 4)
    for y in 0..<h {
        for x in 0..<w {
            let i = (y * w + x) * 4
            bytes[i] = UInt8(min(255, max(0, 80 + x + rBias)))
            bytes[i + 1] = UInt8(min(255, max(0, 80 + x + gBias)))
            bytes[i + 2] = UInt8(min(255, max(0, 80 + x + y / 2 + bBias)))
        }
    }
    return CGImage(
        width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
        provider: CGDataProvider(data: Data(bytes) as CFData)!,
        decode: nil, shouldInterpolate: false, intent: .defaultIntent
    )!
}

private func writePNG(_ image: CGImage, to url: URL) throws {
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else {
        throw RasterWBFailure(message: "cannot create PNG destination for \(url.lastPathComponent)")
    }
    CGImageDestinationAddImage(dest, image, nil)
    guard CGImageDestinationFinalize(dest) else {
        throw RasterWBFailure(message: "cannot finalize PNG \(url.lastPathComponent)")
    }
}

private func decodePNG(_ url: URL) throws -> CGImage {
    guard let src = CGImageSourceCreateWithURL(url as CFURL, nil),
          let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else {
        throw RasterWBFailure(message: "cannot decode exported PNG \(url.lastPathComponent)")
    }
    return img
}

private func meanRGB(_ image: CGImage) -> (r: Double, g: Double, b: Double) {
    let w = image.width, h = image.height
    var bytes = [UInt8](repeating: 0, count: w * h * 4)
    let ctx = CGContext(
        data: &bytes, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
    )!
    ctx.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))
    var r = 0.0, g = 0.0, b = 0.0
    for i in stride(from: 0, to: bytes.count, by: 4) {
        r += Double(bytes[i])
        g += Double(bytes[i + 1])
        b += Double(bytes[i + 2])
    }
    let count = Double(w * h)
    return (r / count, g / count, b / count)
}

private func waitForSettle(_ model: EditorModel, _ label: String, timeout: TimeInterval = 60) throws {
    let deadline = Date().addingTimeInterval(timeout)
    repeat {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    } while (model.busy || model.importing || model.exporting || model.wbProbeSampling) && Date() < deadline
    RunLoop.main.run(until: Date().addingTimeInterval(0.25))
    while (model.busy || model.importing || model.exporting || model.wbProbeSampling) && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkWB(!model.busy && !model.importing && !model.exporting && !model.wbProbeSampling &&
                model.error == nil && model.result != nil,
                "\(label): busy=\(model.busy) error=\(String(describing: model.error)) result=\(model.result != nil)")
}

func runRasterWhiteBalanceChecks(root: URL, bayerDNG: URL) throws {
    let dir = root.appendingPathComponent("raster-wb-checks")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let png = dir.appendingPathComponent("flat.png")
    let warmPng = dir.appendingPathComponent("warm.png")
    let otherPng = dir.appendingPathComponent("other.png")
    let copyTargetPng = dir.appendingPathComponent("copy-target.png")
    let batchTargetPng = dir.appendingPathComponent("batch-target.png")
    let rawCopy = dir.appendingPathComponent("bayer.dng")
    try writePNG(makeGradientCGImage(), to: png)
    try writePNG(makeGradientCGImage(rBias: 55, gBias: 15, bBias: -35), to: warmPng)
    try writePNG(makeGradientCGImage(), to: otherPng)
    try writePNG(makeGradientCGImage(), to: copyTargetPng)
    try writePNG(makeGradientCGImage(), to: batchTargetPng)
    try FileManager.default.copyItem(at: bayerDNG, to: rawCopy)

    func makeModel() -> EditorModel {
        EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
    }

    let model = makeModel()
    model.open(png)
    try waitForSettle(model, "open neutral png")
    try checkWB(model.settings.temperature == 6500 && model.settings.tint == 0 && model.settings.whiteBalanceMode == .asShot,
                "raster opens at 6500/0/.asShot")
    let neutralRGB = meanRGB(model.result!.image)

    // 版本 5 与 Lightroom 一样，把色温拉到接近最左端时灰色会变亮变淡，所以这里只用正常范围内的值。
    // 1. Typing temperature & tint stays after render and actually shifts rendered pixels.
    model.settings.temperature = 5400
    model.settings.tint = 18
    model.settings.whiteBalanceMode = .asShot
    try waitForSettle(model, "typed raster WB 5400/+18")
    try checkWB(model.settings.temperature == 5400 && model.settings.tint == 18 && model.settings.whiteBalanceMode == .asShot,
                "typed raster WB stays after render (got \(model.settings.temperature)/\(model.settings.tint))")
    let typedRGB = meanRGB(model.result!.image)
    try checkWB(typedRGB.b > neutralRGB.b + 8 && typedRGB.r < neutralRGB.r - 5,
                "5400K/+18 raster render visibly cools image: neutral=\(neutralRGB) typed=\(typedRGB)")

    // 2. Subsequent edit (+0.5 EV exposure) preserves WB and renders both WB and exposure.
    model.settings.set(.exposure, to: 0.5)
    try waitForSettle(model, "exposure +0.5 after WB")
    try checkWB(model.settings.temperature == 5400 && model.settings.tint == 18 && model.settings.exposure == 0.5,
                "raster WB survives subsequent exposure edit (got \(model.settings.temperature)/\(model.settings.tint))")
    let expWithWBRGB = meanRGB(model.result!.image)
    try checkWB(expWithWBRGB.b - expWithWBRGB.r > (neutralRGB.b - neutralRGB.r) + 12,
                "picture still has 5400K WB after exposure edit: rgb=\(expWithWBRGB)")

    // 3. Dragging keeps value during interactive renders and after release.
    model.setInteracting(true)
    for v in stride(from: 6000.0, through: 4800.0, by: -300.0) {
        model.settings.temperature = v
        model.settings.whiteBalanceMode = .asShot
        RunLoop.main.run(until: Date().addingTimeInterval(0.12))
    }
    try checkWB(model.settings.temperature == 4800,
                "dragged raster temperature stays during drag before release (got \(model.settings.temperature))")
    model.setInteracting(false)
    try waitForSettle(model, "drag release 4800K")
    try checkWB(model.settings.temperature == 4800 && model.settings.tint == 18,
                "dragged raster WB stays after release render (got \(model.settings.temperature)/\(model.settings.tint))")
    let draggedRGB = meanRGB(model.result!.image)
    try checkWB(draggedRGB.b > expWithWBRGB.b + 1,
                "4800K render is cooler than 5400K render: 5400K=\(expWithWBRGB) 4800K=\(draggedRGB)")

    // 4. Stays after switching to another photo and back, and after a fresh EditorModel start.
    try checkWB(model.saveEdits(), "save raster WB edits")
    model.open(otherPng)
    try waitForSettle(model, "switch to other png")
    try checkWB(model.settings.temperature == 6500 && model.settings.tint == 0,
                "other neutral png opens at 6500/0")
    model.open(png)
    try waitForSettle(model, "switch back to edited png")
    try checkWB(model.settings.temperature == 4800 && model.settings.tint == 18,
                "raster WB persists after photo switch (got \(model.settings.temperature)/\(model.settings.tint))")
    let reopenedRGB = meanRGB(model.result!.image)
    try checkWB(abs(reopenedRGB.b - draggedRGB.b) < 1.5 && abs(reopenedRGB.r - draggedRGB.r) < 1.5,
                "reopened raster picture still has 4800K WB: expected=\(draggedRGB) got=\(reopenedRGB)")

    let fresh = makeModel()
    fresh.open(png)
    try waitForSettle(fresh, "fresh start open edited png")
    try checkWB(fresh.settings.temperature == 4800 && fresh.settings.tint == 18,
                "raster WB persists across fresh start (got \(fresh.settings.temperature)/\(fresh.settings.tint))")
    let freshRGB = meanRGB(fresh.result!.image)
    try checkWB(abs(freshRGB.b - draggedRGB.b) < 1.5 && abs(freshRGB.r - draggedRGB.r) < 1.5,
                "fresh start raster picture still has 4800K WB: expected=\(draggedRGB) got=\(freshRGB)")

    // 5. Undo and redo preserve raster WB.
    try checkWB(model.canUndoAdjustment, "can undo dragged raster WB")
    model.undoAdjustment()
    try waitForSettle(model, "undo raster WB drag")
    try checkWB(model.settings.temperature == 5400 && model.settings.tint == 18,
                "undo restores previous raster WB 5400/+18 (got \(model.settings.temperature)/\(model.settings.tint))")
    try checkWB(model.canRedoAdjustment, "can redo dragged raster WB")
    model.redoAdjustment()
    try waitForSettle(model, "redo raster WB drag")
    try checkWB(model.settings.temperature == 4800 && model.settings.tint == 18,
                "redo restores raster WB 4800/+18 (got \(model.settings.temperature)/\(model.settings.tint))")

    // 6. Copy to another raster photo via AdjustmentTransfer.
    let transferData = try model.exportAdjustmentTransferData(scope: .custom(AdjustmentTransferField.whiteBalanceFields))
    model.open(copyTargetPng)
    try waitForSettle(model, "open copy target png")
    try model.importAdjustmentTransfer(data: transferData)
    try waitForSettle(model, "after paste WB to copy target png")
    try checkWB(model.settings.temperature == 4800 && model.settings.tint == 18 && model.settings.whiteBalanceMode == .asShot,
                "copied raster WB stays on target raster photo (got \(model.settings.temperature)/\(model.settings.tint))")
    let pastedRGB = meanRGB(model.result!.image)
    try checkWB(pastedRGB.b > neutralRGB.b + 10 && pastedRGB.r < neutralRGB.r - 8,
                "pasted raster photo renders copied WB: neutral=\(neutralRGB) pasted=\(pastedRGB)")

    // 7. Single export and batch export use raster WB (and batch export carries nothing over to RAW).
    let singleExportURL = dir.appendingPathComponent("single-export.png")
    model.export(to: singleExportURL, format: .png)
    try waitForSettle(model, "single export raster with WB")
    let exportedRGB = meanRGB(try decodePNG(singleExportURL))
    try checkWB(exportedRGB.b > neutralRGB.b + 10 && exportedRGB.r < neutralRGB.r - 8,
                "single exported PNG applies raster WB: neutral=\(neutralRGB) exported=\(exportedRGB)")

    let batchOutDir = dir.appendingPathComponent("batch-out")
    try FileManager.default.createDirectory(at: batchOutDir, withIntermediateDirectories: true)
    let batchJournal = MacBatchJournal(directory: dir.appendingPathComponent("batch-journal"))
    var batchJob = MacBatchExportJob(
        source: copyTargetPng,
        settings: model.settings,
        look: nil,
        lookName: "neutral"
    )
    batchJob.format = .png
    batchJob.outputDirectory = batchOutDir
    batchJob.items = [try MacBatchExportItem(url: batchTargetPng)]
    batchJob.items[0].selected = true
    let batchModel = BatchExportModel(job: batchJob, journal: batchJournal)
    try checkWB(batchModel.start(), "start raster batch export")
    let batchDeadline = Date().addingTimeInterval(60)
    while batchModel.running && Date() < batchDeadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkWB(!batchModel.running && batchModel.job.succeededCount == 1,
                "raster batch export succeeded: error=\(String(describing: batchModel.error))")
    let batchOutURL = try checkNotNil(batchModel.job.items[0].output, "batch output URL")
    let batchRGB = meanRGB(try decodePNG(batchOutURL))
    try checkWB(batchRGB.b > neutralRGB.b + 10 && batchRGB.r < neutralRGB.r - 8,
                "batch exported raster PNG applies raster WB: neutral=\(neutralRGB) batch=\(batchRGB)")
    let batchSettingsForRaw = try batchJob.settings(for: rawCopy)
    try checkWB(batchSettingsForRaw.temperature == 6500 && batchSettingsForRaw.tint == 0 && batchSettingsForRaw.whiteBalanceMode == .asShot,
                "raster-source batch export carries no relative WB to RAW target")

    // 8. Reset WB brings back 6500 / 0.
    try checkWB(model.isAdjustmentModified(.tool(.whiteBalance)), "raster WB tool reports modified before reset")
    guard case .prepared(let preparedReset) = model.prepareReset(scope: .tool(.whiteBalance)) else {
        throw RasterWBFailure(message: "prepareReset(.whiteBalance) did not prepare on edited raster")
    }
    try checkWB(model.commitReset(preparedReset), "commit WB reset on raster")
    try waitForSettle(model, "after raster WB reset")
    try checkWB(model.settings.temperature == 6500 && model.settings.tint == 0 && model.settings.whiteBalanceMode == .asShot,
                "raster WB reset brings back 6500/0 (got \(model.settings.temperature)/\(model.settings.tint))")
    let resetRGB = meanRGB(model.result!.image)
    try checkWB(abs(resetRGB.r - neutralRGB.r) < 1.5 && abs(resetRGB.b - neutralRGB.b) < 1.5,
                "raster WB reset restores neutral image: neutral=\(neutralRGB) reset=\(resetRGB)")

    // 9. Eyedropper on a warm-tinted raster photo samples non-6500 WB and keeps it after render.
    model.open(warmPng)
    try waitForSettle(model, "open warm png for eyedropper")
    let warmNeutralRGB = meanRGB(model.result!.image)
    model.selectAdjustmentTool(.whiteBalance)
    model.wbEyedropperEnabled = true
    try checkWB(model.wbProbeActive, "WB eyedropper active on raster photo")
    model.sampleWBProbe(at: CGPoint(x: 0.5, y: 0.5))
    try waitForSettle(model, "eyedropper sample + render on warm png")
    try checkWB(model.wbProbeNotice == nil, "eyedropper succeeded without notice: \(String(describing: model.wbProbeNotice))")
    try checkWB(model.settings.whiteBalanceMode == .asShot &&
                (abs(model.settings.temperature - 6500) > 100 || abs(model.settings.tint) > 2),
                "eyedropper raster WB stays after render (got \(model.settings.temperature)/\(model.settings.tint))")
    let probedRGB = meanRGB(model.result!.image)
    try checkWB(abs(probedRGB.r - probedRGB.b) < abs(warmNeutralRGB.r - warmNeutralRGB.b) - 10,
                "eyedropper raster render neutralizes warm cast: before=\(warmNeutralRGB) after=\(probedRGB)")
    model.wbEyedropperEnabled = false

    // 10. RAW photos behave as before: as-shot shown, custom edit, reset, RAW after raster and raster after RAW carry nothing over.
    model.open(rawCopy)
    try waitForSettle(model, "open RAW after edited raster")
    let rawAsShot = try checkNotNil(model.settings.asShotWhiteBalance, "RAW has asShotWhiteBalance")
    try checkWB(model.settings.whiteBalanceMode == .asShot &&
                model.settings.temperature == rawAsShot.temperature &&
                model.settings.tint == rawAsShot.tint,
                "RAW after raster shows its own as-shot WB without carryover: got \(model.settings.temperature)/\(model.settings.tint) vs \(rawAsShot)")
    let customTemp = rawAsShot.temperature > 5500 ? rawAsShot.temperature - 1500 : rawAsShot.temperature + 1500
    model.settings.set(.temperature, to: customTemp)
    try waitForSettle(model, "RAW custom WB")
    try checkWB(model.settings.whiteBalanceMode == .custom && model.settings.temperature == customTemp,
                "RAW custom WB stays after render")
    var rawBatchJob = MacBatchExportJob(
        source: rawCopy, settings: model.settings, look: nil, lookName: "neutral"
    )
    rawBatchJob.format = .png
    rawBatchJob.outputDirectory = batchOutDir
    let rawBatchForRaster = try rawBatchJob.settings(for: otherPng)
    try checkWB(rawBatchForRaster.temperature == 6500 && rawBatchForRaster.tint == 0 &&
                rawBatchForRaster.whiteBalanceMode == .asShot && rawBatchForRaster.asShotWhiteBalance == nil,
                "RAW-source batch export carries no WB to raster target")

    guard case .prepared(let rawReset) = model.prepareReset(scope: .tool(.whiteBalance)) else {
        throw RasterWBFailure(message: "prepareReset(.whiteBalance) did not prepare on edited RAW")
    }
    try checkWB(model.commitReset(rawReset), "commit WB reset on RAW")
    try waitForSettle(model, "after RAW WB reset")
    try checkWB(model.settings.whiteBalanceMode == .asShot &&
                model.settings.temperature == rawAsShot.temperature &&
                model.settings.tint == rawAsShot.tint,
                "RAW WB reset brings back as-shot WB")

    // Raster after RAW carries nothing over.
    model.open(otherPng)
    try waitForSettle(model, "open raster after RAW")
    try checkWB(model.settings.asShotWhiteBalance == nil &&
                model.settings.whiteBalanceMode == .asShot &&
                model.settings.temperature == 6500 &&
                model.settings.tint == 0,
                "raster after RAW carries nothing over (got \(model.settings.temperature)/\(model.settings.tint))")

    // 11. Master recipe v6 on raster preserves relative WB & unlocks WB probe; legacy v5 recipe still locks WB.
    if let recipe = MasterRecipe.selectableRecipes.first {
        model.settings.temperature = 4000
        model.settings.tint = 12
        model.settings.whiteBalanceMode = .asShot
        try waitForSettle(model, "raster 4000K/+12 before v6 master recipe")
        model.selectMasterRecipe(recipe)
        try waitForSettle(model, "raster with v6 master recipe")
        try checkWB(model.settings.masterRecipeID == recipe.id &&
                    model.settings.hasActiveRecipeOverlay &&
                    model.settings.temperature == 4000 &&
                    model.settings.tint == 12 &&
                    model.canUseWBProbe,
                    "raster with v6 master recipe preserves relative WB and unlocks WB probe (temp=\(model.settings.temperature) tint=\(model.settings.tint) canProbe=\(model.canUseWBProbe))")

        let legacyData = try JSONEncoder().encode(recipe)
        var legacyRow = try JSONSerialization.jsonObject(with: legacyData) as! [String: Any]
        legacyRow["settingsVersion"] = 5
        legacyRow.removeValue(forKey: "opticalDiffusion")
        legacyRow.removeValue(forKey: "filmEmulsion")
        let legacyRecipe = try JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: legacyRow))
        model.settings.applyMasterRecipe(legacyRecipe)
        try waitForSettle(model, "raster with legacy v5 master recipe")
        try checkWB(model.settings.hasLegacyRecipeTint && !model.canUseWBProbe,
                    "raster with legacy v5 master recipe keeps WB probe locked")
    }

    // 12. Warm session normalization for RAW with nil asShotWhiteBalance still collapses stale as-shot WB.
    var rawStaleUnresolved = Adjustments()
    rawStaleUnresolved.temperature = 5300
    rawStaleUnresolved.tint = 7
    rawStaleUnresolved.whiteBalanceMode = .asShot
    try checkWB(MacWarmPhotoSession.normalizedSettings(rawStaleUnresolved, isRaster: false)
                == MacWarmPhotoSession.normalizedSettings(Adjustments(), isRaster: false),
                "RAW normalizedSettings collapses stale as-shot WB even when asShotWhiteBalance is nil")

    print("PASS: raster white balance persistence, dragging, eyedropper, undo/redo, reset, transfer, export, batch, RAW isolation, and master recipe checks")
}

private func checkNotNil<T>(_ value: T?, _ label: String) throws -> T {
    guard let value else { throw RasterWBFailure(message: "unexpected nil: \(label)") }
    return value
}
