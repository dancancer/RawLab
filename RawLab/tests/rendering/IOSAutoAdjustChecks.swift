import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import UIKit

private func checkIAA(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    guard condition() else {
        throw NSError(domain: "IOSAutoAdjustChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }
}

private func settleIAA(_ seconds: TimeInterval = 0.02) {
    RunLoop.main.run(until: Date().addingTimeInterval(seconds))
}

private func makeDarkGreenJPEG(at url: URL, width: Int = 160, height: Int = 120) throws {
    var bytes = [UInt8](repeating: 255, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let fx = Double(x) / Double(width - 1)
            let base = 0.03 + 0.22 * fx
            let i = (y * width + x) * 4
            bytes[i + 0] = UInt8(min(255, max(0, Int((base * 0.90 * 255.0).rounded()))))
            bytes[i + 1] = UInt8(min(255, max(0, Int((base * 1.12 * 255.0).rounded()))))
            bytes[i + 2] = UInt8(min(255, max(0, Int((base * 0.90 * 255.0).rounded()))))
        }
    }
    try writeRGB8JPEG(bytes: bytes, width: width, height: height, to: url)
}

private func makeFineTexturedJPEG(at url: URL, width: Int = 1200, height: Int = 900) throws {
    var bytes = [UInt8](repeating: 255, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let fx = Double(x) / Double(width - 1)
            let fy = Double(y) / Double(height - 1)
            let stripe = ((x % 3) == 0) ? 1.0 : 0.0
            let checker = (((x / 2) + (y / 2)) & 1) == 0 ? 1.0 : 0.0
            let fineDot = ((x % 5) == 1 && (y % 5) == 2) ? 1.0 : 0.0
            let base = 0.05 + 0.16 * fx + 0.10 * fy
            let r = min(1.0, max(0.0, base * (0.72 + 0.65 * stripe) + 0.55 * fineDot))
            let g = min(1.0, max(0.0, base * (0.88 + 0.55 * checker) + 0.12 * stripe))
            let b = min(1.0, max(0.0, base * (0.66 + 0.70 * (1.0 - checker)) + 0.35 * fineDot))
            let i = (y * width + x) * 4
            bytes[i + 0] = UInt8(min(255, max(0, Int((r * 255.0).rounded()))))
            bytes[i + 1] = UInt8(min(255, max(0, Int((g * 255.0).rounded()))))
            bytes[i + 2] = UInt8(min(255, max(0, Int((b * 255.0).rounded()))))
        }
    }
    try writeRGB8JPEG(bytes: bytes, width: width, height: height, to: url)
}

private func makeBlackJPEG(at url: URL, width: Int = 64, height: Int = 64) throws {
    let bytes = [UInt8](repeating: 0, count: width * height * 4)
    try writeRGB8JPEG(bytes: bytes, width: width, height: height, to: url)
}

private func writeRGB8JPEG(bytes: [UInt8], width: Int, height: Int, to url: URL) throws {
    guard let space = CGColorSpace(name: CGColorSpace.sRGB),
          let provider = CGDataProvider(data: Data(bytes) as CFData),
          let img = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
            space: space,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
            provider: provider,
            decode: nil, shouldInterpolate: false, intent: .defaultIntent
          ),
          let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil) else {
        throw NSError(domain: "IOSAutoAdjustChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "failed to write JPEG fixture"])
    }
    CGImageDestinationAddImage(dest, img, [kCGImageDestinationLossyCompressionQuality: 0.95] as CFDictionary)
    try checkIAA(CGImageDestinationFinalize(dest), "CGImageDestinationFinalize failed")
}

private func runAndAwaitAutoAdjust(
    model: RawEditorViewModel,
    settings: inout RawSettings,
    canCommit: @escaping () -> Bool = { true },
    timeout: TimeInterval = 20
) throws -> Bool {
    var done = false
    var applied: RawSettings?
    let started = model.runAutoAdjust(
        settings: settings,
        canCommit: canCommit,
        onApply: { next in
            applied = next
            model.queueSettingsSave(next)
            _ = model.saveCurrentSettings(next)
        },
        onComplete: { done = true }
    )
    try checkIAA(started, "runAutoAdjust must start")
    let deadline = Date().addingTimeInterval(timeout)
    while (!done || model.isAutoAdjusting) && Date() < deadline {
        settleIAA(0.01)
    }
    try checkIAA(done && !model.isAutoAdjusting, "runAutoAdjust did not finish within timeout")
    if let applied {
        settings = applied
        return true
    }
    return false
}

private func checkMappingAndWhiteBalanceStates() throws {
    var base = RawSettings.default
    base.whiteBalanceMode = .custom
    base.temperature = 7200
    base.tint = -18
    base.saturation = 1.22
    base.lutID = "custom-look-id"
    base.lutStrength = 0.65
    base.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
    base.toneCurve = 0.35
    base.curveSettings = ToneCurveSettings(
        mode: .custom,
        points: [ToneCurvePoint(x: 0, y: 0), ToneCurvePoint(x: 0.5, y: 0.62), ToneCurvePoint(x: 1, y: 1)]
    )
    base.sharpening = 0.6
    base.applySharpenV2Edit(amount: 0.6, radius: 1.3, detail: 35, masking: 20, luminanceV2: true)
    base.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 12, chroma: 45, coarse: 55)
    var geom = GeometrySettings()
    geom.cropWidth = 0.8
    geom.straightenDegrees = 2.5
    base.setGeometrySettings(geom)
    base.localMaskSettings = LocalMaskStackSettings(layers: [
        LocalMaskLayer(id: "l1", name: "M1", components: [LocalMaskComponent(id: "g1", payload: .linear(LocalMaskLinear()))])
    ])

    let unavailable = AutoAdjustEstimate(
        exposure: 0.754, whiteBalance: .unavailable,
        contrast: 0.124, highlights: -0.354, shadows: 0.254,
        blackPoint: -0.104, whitePoint: 0.084, vibrance: 0.184
    )
    let applied = RawEditorViewModel.applyingAutoAdjust(unavailable, to: base, isRaw: true)
    try checkIAA(applied.exposure == 0.75, "exposure rounded to 2 decimals")
    try checkIAA(applied.contrast == 1.12, "contrast applied on top of 1.0")
    try checkIAA(applied.highlights == 0.35, "highlights negated into model storage")
    try checkIAA(applied.shadows == 0.25, "shadows written in UI direction")
    try checkIAA(applied.blackPoint == -10.0 && applied.whitePoint == 8.0 && applied.vibrance == 18.0,
                 "blackPoint/whitePoint/vibrance scaled to -100..100")
    try checkIAA(applied.whiteBalanceMode == .custom && applied.temperature == 7200 && applied.tint == -18,
                 "WB_UNAVAILABLE keeps existing white balance untouched")
    try checkIAA(applied.lutID == base.lutID && applied.lutStrength == base.lutStrength &&
                 applied.masterRecipeID == base.masterRecipeID &&
                 applied.toneCurve == base.toneCurve && applied.curveSettings == base.curveSettings &&
                 applied.localMaskSettings == base.localMaskSettings &&
                 applied.geometrySettings == base.geometrySettings &&
                 applied.waveletNoiseReduction == base.waveletNoiseReduction &&
                 applied.sharpening == base.sharpening && applied.sharpenV2Settings == base.sharpenV2Settings &&
                 applied.saturation == base.saturation,
                 "look, recipe, curve, masks, crop, denoise, sharpening, and saturation remain untouched")

    // WB_AS_SHOT 恢复相机拍摄时白平衡（无旧版配方色调保护时）
    var wbBase = base
    wbBase.masterRecipeID = nil
    let cameraWB = Sony2FujiProcessor.RawWhiteBalance(temperature: 5400, tint: 6, isCalibrated: true)
    let asShotApplied = RawEditorViewModel.applyingAutoAdjust(
        AutoAdjustEstimate(exposure: 0, whiteBalance: .asShot(temperature: 5100, tint: 2),
                           contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0),
        to: wbBase, isRaw: true, cameraWhiteBalance: cameraWB
    )
    try checkIAA(asShotApplied.whiteBalanceMode == .asShot &&
                 asShotApplied.temperature == 5400 && asShotApplied.tint == 6,
                 "WB_AS_SHOT restores calibrated camera WB")

    // WB_TEMPERATURE 写自定义色温与色调
    let tempApplied = RawEditorViewModel.applyingAutoAdjust(
        AutoAdjustEstimate(exposure: 0, whiteBalance: .temperature(5850, tint: 11),
                           contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0),
        to: wbBase, isRaw: true
    )
    try checkIAA(tempApplied.whiteBalanceMode == .custom &&
                 tempApplied.temperature == 5850 && tempApplied.tint == 11,
                 "WB_TEMPERATURE writes custom kelvin and tint")

    // WB_RELATIVE 按处理版本裁剪色调范围（v5 栅格 -100..100，v4 栅格 -150..150）
    let extremeRel = AutoAdjustEstimate(
        exposure: 0, whiteBalance: .relative(temperature: 7000, tint: 135),
        contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0
    )
    var v5Raster = RawSettings.default; v5Raster.processing = .v5
    var v4Raster = RawSettings.default; v4Raster.processing = .v4
    try checkIAA(RawEditorViewModel.applyingAutoAdjust(extremeRel, to: v5Raster, isRaw: false).tint == 100.0,
                 "v5 raster clamps relative tint to -100...100")
    try checkIAA(RawEditorViewModel.applyingAutoAdjust(extremeRel, to: v4Raster, isRaw: false).tint == 135.0,
                 "v4 raster preserves relative tint within -150...150")
}

private func checkRasterFullSizePreviewIndependence(dir: URL) throws {
    let textured = dir.appendingPathComponent("fine-textured.jpg")
    try makeFineTexturedJPEG(at: textured)
    let processor = Sony2FujiProcessor()
    var settings = RawSettings.default
    settings.processing = .v5

    let estCold = try processor.estimateAutoAdjust(url: textured, isRaw: false, fullSizeBuffer: nil, settings: settings)
    let proxy380 = try processor.loadRasterBuffer(url: textured, previewLongEdge: 380).buffer
    let proxy720 = try processor.loadRasterBuffer(url: textured, previewLongEdge: 720).buffer
    try checkIAA(proxy380.isProxy && proxy720.isProxy, "expected proxy raster buffers for 380 and 720 edges")

    let est380 = try processor.estimateAutoAdjust(url: textured, isRaw: false, fullSizeBuffer: proxy380, settings: settings)
    let est720 = try processor.estimateAutoAdjust(url: textured, isRaw: false, fullSizeBuffer: proxy720, settings: settings)
    try checkIAA(est380 == estCold && est720 == estCold,
                 "raster auto-adjust must stay identical across preview edges 380/720 and cold full-size (cold=\(estCold), 380=\(est380), 720=\(est720))")
}

private func checkRealRasterAndRawUndoRepeatability(dir: URL, bayerDNG: URL) throws {
    let jpgURL = dir.appendingPathComponent("dark-green.jpg")
    try makeDarkGreenJPEG(at: jpgURL)
    if let copyDest = ProcessInfo.processInfo.environment["RAWLAB_AUTO_ADJUST_CLI_JPG"], !copyDest.isEmpty {
        try? FileManager.default.removeItem(atPath: copyDest)
        try FileManager.default.copyItem(at: jpgURL, to: URL(fileURLWithPath: copyDest))
    }

    // 1. 真实 JPEG：原片起步、一步撤销、连按两次不重复入栈、其余字段不动
    let persistence = try EditPersistence(directory: dir.appendingPathComponent("edits-jpg"))
    let model = RawEditorViewModel(editPersistence: persistence)
    model.hasImage = true
    model.sourceKind = .raster
    model.sourceFile = .externallyManaged(jpgURL)
    model.sourceIdentity = try PhotoIdentity.fallback(for: jpgURL)
    let proxy = try model.processor.loadRasterBuffer(url: jpgURL, previewLongEdge: 380).buffer
    model.draftBuffer = proxy
    model.draftPreviewBuffer = proxy
    let initialDefaults = try model.sourceDefaultSettings
    model.acceptImportedEditRecord(nil, settings: initialDefaults)

    var settings = initialDefaults
    settings.processing = .v5
    let firstChanged = try runAndAwaitAutoAdjust(model: model, settings: &settings)
    try checkIAA(firstChanged && model.statusMessage == nil, "first raster auto-adjust succeeded")
    try checkIAA(settings.exposure > 0 && settings.tint > 0, "dark green JPEG lifts exposure and corrects green tint")
    let fromNeutral = settings

    // 打印供命令行 --auto-adjust 比对的数值
    print(String(format: "AUTO_ADJUST_JPEG exp=%.2f temp=%.0f tint=%.0f con=%.2f hi=%.2f sh=%.2f blk=%.0f wht=%.0f vib=%.0f",
                 settings.exposure, settings.temperature, settings.tint, settings.contrast,
                 settings.highlights, settings.shadows, settings.blackPoint, settings.whitePoint, settings.vibrance))

    let txCountAfterFirst = model.adjustmentSession!.transactions.count
    try checkIAA(txCountAfterFirst == 1, "first auto-adjust creates exactly 1 undo transaction (got \(txCountAfterFirst))")

    // 连按两次：结果相同，不产生新撤销步骤
    let secondChanged = try runAndAwaitAutoAdjust(model: model, settings: &settings)
    try checkIAA(!secondChanged && settings == fromNeutral, "second auto-adjust produces identical values")
    try checkIAA(model.adjustmentSession!.transactions.count == txCountAfterFirst,
                 "second identical auto-adjust must not add undo step")

    // 一步撤销回到原样
    _ = model.performAdjustmentHistory(undo: true)
    let undoDeadline = Date().addingTimeInterval(5)
    while model.adjustmentRestoredSettings == nil && Date() < undoDeadline { settleIAA(0.01) }
    guard let restored = model.adjustmentRestoredSettings else {
        throw NSError(domain: "IOSAutoAdjustChecks", code: 10, userInfo: [NSLocalizedDescriptionKey: "undo did not deliver restored settings"])
    }
    try checkIAA(restored == initialDefaults &&
                 restored.exposure == 0 && restored.temperature == 6500 && restored.tint == 0 &&
                 restored.contrast == 1.0 && restored.highlights == 0 && restored.shadows == 0 &&
                 restored.blackPoint == 0 && restored.whitePoint == 0 && restored.vibrance == 0,
                 "single undo reverts all auto-adjusted sliders back to default")
    settings = restored
    model.adjustmentRestoredSettings = nil

    // 故意改乱滑杆 + 留一笔未保存草稿 + 设置不该动的项，再按自动调整
    var edited = settings
    edited.exposure = -1.5
    edited.contrast = 1.35
    edited.highlights = -0.4
    edited.shadows = -0.2
    edited.blackPoint = 25
    edited.whitePoint = -20
    edited.vibrance = -30
    edited.temperature = 4200
    edited.tint = -45
    edited.saturation = 1.25
    edited.lutID = "keep-look"
    edited.lutStrength = 0.7
    edited.toneCurve = 0.25
    edited.sharpening = 0.5
    model.queueSettingsSave(edited)
    let beforeAuto = edited
    let txBeforeCustom = model.adjustmentSession!.transactions.count
    let appliedCustom = try runAndAwaitAutoAdjust(model: model, settings: &edited)
    try checkIAA(appliedCustom, "auto-adjust applies over dirty unsaved edits")
    try checkIAA(edited.exposure == fromNeutral.exposure && edited.contrast == fromNeutral.contrast &&
                 edited.highlights == fromNeutral.highlights && edited.shadows == fromNeutral.shadows &&
                 edited.blackPoint == fromNeutral.blackPoint && edited.whitePoint == fromNeutral.whitePoint &&
                 edited.vibrance == fromNeutral.vibrance && edited.temperature == fromNeutral.temperature &&
                 edited.tint == fromNeutral.tint,
                 "auto-adjust estimates from original pixels regardless of prior sliders")
    try checkIAA(edited.saturation == beforeAuto.saturation && edited.lutID == beforeAuto.lutID &&
                 edited.lutStrength == beforeAuto.lutStrength && edited.toneCurve == beforeAuto.toneCurve &&
                 edited.sharpening == beforeAuto.sharpening,
                 "non-basic fields stay untouched")
    // 前面未保存的 edited 先存成 1 步，再加自动调整独立 1 步；撤回 1 步回到 beforeAuto
    try checkIAA(model.adjustmentSession!.transactions.count == txBeforeCustom + 2,
                 "pending unsaved edit committed first then auto-adjust as its own step")
    _ = model.performAdjustmentHistory(undo: true)
    let undo2Deadline = Date().addingTimeInterval(5)
    while model.adjustmentRestoredSettings == nil && Date() < undo2Deadline { settleIAA(0.01) }
    try checkIAA(model.adjustmentRestoredSettings == beforeAuto,
                 "single undo returns to pre-auto-adjust dirty state")

    // 2. 真实 RAW（bayer-demosaic.dng）：同样从原片起步，并与核心接口一致
    let rawPersistence = try EditPersistence(directory: dir.appendingPathComponent("edits-raw"))
    let rawModel = RawEditorViewModel(editPersistence: rawPersistence)
    rawModel.hasImage = true
    rawModel.sourceKind = .raw
    rawModel.sourceFile = .externallyManaged(bayerDNG)
    rawModel.sourceIdentity = try PhotoIdentity.fallback(for: bayerDNG)
    rawModel.acceptImportedEditRecord(nil, settings: .default)

    var rawSettings = RawSettings.default
    rawSettings.processing = .v5
    _ = try runAndAwaitAutoAdjust(model: rawModel, settings: &rawSettings)
    try checkIAA(rawModel.statusMessage == nil, "bayerDNG auto-adjust succeeded without error")
    print(String(format: "AUTO_ADJUST_RAW exp=%.2f wb=%@ temp=%.0f tint=%.0f con=%.2f hi=%.2f sh=%.2f blk=%.0f wht=%.0f vib=%.0f",
                 rawSettings.exposure, rawSettings.whiteBalanceMode.rawValue, rawSettings.temperature, rawSettings.tint,
                 rawSettings.contrast, rawSettings.highlights, rawSettings.shadows,
                 rawSettings.blackPoint, rawSettings.whitePoint, rawSettings.vibrance))

    let rawDirect = try rawModel.processor.estimateAutoAdjust(url: bayerDNG, isRaw: true, fullSizeBuffer: nil, settings: .default)
    let rawExpected = RawEditorViewModel.applyingAutoAdjust(rawDirect, to: .default, isRaw: true, cameraWhiteBalance: rawModel.rawWhiteBalance)
    try checkIAA(rawSettings == rawExpected, "bayerDNG auto-adjust matches direct native estimate")
}

private func checkCancellationAndUnsupportedGates(dir: URL, bayerDNG: URL) throws {
    let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: dir.appendingPathComponent("edits-gates")))
    model.hasImage = true
    model.sourceKind = .raw
    model.sourceFile = .externallyManaged(bayerDNG)

    // 四种不支持原因检查
    var hdr = RawSettings.default; hdr.hdr = HDRSettings()
    try checkIAA(model.autoAdjustDisabledReason(for: hdr) == L10n.text("HDR 模式暂不支持自动调整。"), "HDR gate reason")
    var v2 = RawSettings.default; v2.processing = .c5
    try checkIAA(model.autoAdjustDisabledReason(for: v2) == L10n.text("自动调整仅支持处理版本 v3 及以上。"), "v2 gate reason")
    var v1 = RawSettings.default; v1.processing = .legacy
    try checkIAA(model.autoAdjustDisabledReason(for: v1) == L10n.text("自动调整仅支持处理版本 v3 及以上。"), "v1 gate reason")

    let fakeX3f = dir.appendingPathComponent("sample.x3f")
    try Data("FOVb".utf8).write(to: fakeX3f)
    model.sourceFile = .externallyManaged(fakeX3f)
    var x3fLegacy = RawSettings.default; x3fLegacy.x3fMode = .legacy
    try checkIAA(model.autoAdjustDisabledReason(for: x3fLegacy) == L10n.text("伪红外模式暂不支持自动调整。"), "legacy X3F gate reason")
    var x3fNormal = RawSettings.default; x3fNormal.x3fMode = .normal
    try checkIAA(model.autoAdjustDisabledReason(for: x3fNormal) == nil, "normal X3F allowed")

    // 全黑图像返回“画面几乎全黑或暂不支持自动调整。”
    let blackURL = dir.appendingPathComponent("black.jpg")
    try makeBlackJPEG(at: blackURL)
    do {
        _ = try model.processor.estimateAutoAdjust(url: blackURL, isRaw: false, fullSizeBuffer: nil, settings: .default)
        throw NSError(domain: "IOSAutoAdjustChecks", code: 3, userInfo: [NSLocalizedDescriptionKey: "expected black image to fail unsupported"])
    } catch {
        try checkIAA(error.localizedDescription == L10n.text("画面几乎全黑或暂不支持自动调整。"),
                     "all-black image must surface unsupported message (got \(error.localizedDescription))")
    }

    // 算到一半换照片：触发取消回调，结果作废且不报错
    model.sourceKind = .raster
    model.sourceFile = .externallyManaged(blackURL)
    let entered1 = DispatchSemaphore(value: 0)
    let release1 = DispatchSemaphore(value: 0)
    var sawCancelOnSwitch = false
    var appliedSwitch = false
    model.lookPreviewState.autoAdjustOperation = { _, _, _, _, isCancelled in
        entered1.signal()
        _ = release1.wait(timeout: .now() + 10)
        sawCancelOnSwitch = isCancelled()
        return AutoAdjustEstimate(exposure: 1.5, whiteBalance: .unavailable, contrast: 0.1,
                                  highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0)
    }
    try checkIAA(model.runAutoAdjust(settings: .default, onApply: { _ in appliedSwitch = true }), "start switch-cancel test")
    try checkIAA(entered1.wait(timeout: .now() + 5) == .success, "switch-cancel entered")
    model.sourceRevision = UUID()
    release1.signal()
    let d1 = Date().addingTimeInterval(5)
    while model.isAutoAdjusting && Date() < d1 { settleIAA(0.01) }
    settleIAA(0.05)
    try checkIAA(sawCancelOnSwitch && !appliedSwitch && model.statusMessage == nil,
                 "switching photo cancels in-flight auto-adjust and discards result silently")

    // 算到一半开始导出（isBusy = true）：触发取消回调，结果作废
    let entered2 = DispatchSemaphore(value: 0)
    let release2 = DispatchSemaphore(value: 0)
    var sawCancelOnExport = false
    var appliedExport = false
    model.lookPreviewState.autoAdjustOperation = { _, _, _, _, isCancelled in
        entered2.signal()
        _ = release2.wait(timeout: .now() + 10)
        sawCancelOnExport = isCancelled()
        return AutoAdjustEstimate(exposure: 1.2, whiteBalance: .unavailable, contrast: 0.1,
                                  highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0)
    }
    try checkIAA(model.runAutoAdjust(settings: .default, onApply: { _ in appliedExport = true }), "start export-cancel test")
    try checkIAA(entered2.wait(timeout: .now() + 5) == .success, "export-cancel entered")
    model.isBusy = true
    release2.signal()
    settleIAA(0.05)
    model.isBusy = false
    try checkIAA(sawCancelOnExport && !appliedExport && model.statusMessage == nil,
                 "starting export cancels in-flight auto-adjust and discards result silently")

    // 算到一半用户改滑杆（canCommit 返回 false）：结果作废
    let entered3 = DispatchSemaphore(value: 0)
    let release3 = DispatchSemaphore(value: 0)
    var userEdited = false
    var appliedEdit = false
    var done3 = false
    model.lookPreviewState.autoAdjustOperation = { _, _, _, _, _ in
        entered3.signal()
        _ = release3.wait(timeout: .now() + 10)
        return AutoAdjustEstimate(exposure: 1.1, whiteBalance: .unavailable, contrast: 0.1,
                                  highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0)
    }
    try checkIAA(model.runAutoAdjust(settings: .default, canCommit: { !userEdited },
                                     onApply: { _ in appliedEdit = true }, onComplete: { done3 = true }),
                 "start user-edit-discard test")
    try checkIAA(entered3.wait(timeout: .now() + 5) == .success, "user-edit entered")
    userEdited = true
    release3.signal()
    let d3 = Date().addingTimeInterval(5)
    while !done3 && Date() < d3 { settleIAA(0.01) }
    try checkIAA(!appliedEdit && model.statusMessage == nil,
                 "user edit during auto-adjust discards stale result silently")

    model.lookPreviewState.autoAdjustOperation = nil
}

func runIOSAutoAdjustChecks(directory: URL, rootDir: URL) throws {
    let dir = directory.appendingPathComponent("ios-auto-adjust", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let bayerDNG = rootDir.appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
    try checkIAA(FileManager.default.fileExists(atPath: bayerDNG.path), "missing bayer-demosaic.dng fixture")

    try checkMappingAndWhiteBalanceStates()
    try checkRasterFullSizePreviewIndependence(dir: dir)
    try checkRealRasterAndRawUndoRepeatability(dir: dir, bayerDNG: bayerDNG)
    try checkCancellationAndUnsupportedGates(dir: dir, bayerDNG: bayerDNG)
    print("PASS: iOS auto-adjust checks (mapping, full-size raster independence, JPEG+RAW undo/repeatability, cancellation, gates)")
}
