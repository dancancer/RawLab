import AppKit
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

private struct AutoAdjustCheckFailure: Error, CustomStringConvertible {
    let message: String
    var description: String { message }
}

private func checkAuto(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    if !condition() { throw AutoAdjustCheckFailure(message: message) }
}

private func makeDarkGreenPNG(to url: URL) throws {
    let w = 160, h = 120
    var bytes = [UInt8](repeating: 255, count: w * h * 4)
    for y in 0..<h {
        for x in 0..<w {
            let fx = Double(x) / Double(w - 1)
            let base = 0.03 + 0.22 * fx
            let i = (y * w + x) * 4
            bytes[i + 0] = UInt8(min(255, max(0, Int((base * 0.90 * 255.0).rounded()))))
            bytes[i + 1] = UInt8(min(255, max(0, Int((base * 1.12 * 255.0).rounded()))))
            bytes[i + 2] = UInt8(min(255, max(0, Int((base * 0.90 * 255.0).rounded()))))
        }
    }
    let img = CGImage(
        width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
        provider: CGDataProvider(data: Data(bytes) as CFData)!,
        decode: nil, shouldInterpolate: false, intent: .defaultIntent
    )!
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil) else {
        throw AutoAdjustCheckFailure(message: "cannot create PNG destination")
    }
    CGImageDestinationAddImage(dest, img, nil)
    guard CGImageDestinationFinalize(dest) else {
        throw AutoAdjustCheckFailure(message: "cannot write PNG fixture")
    }
}

private func waitForAutoAdjustIdle(_ model: EditorModel, timeout: TimeInterval = 30) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while (model.autoAdjusting || model.busy) && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    // 排空主线程上挂起的异步保存任务。
    for _ in 0..<5 {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkAuto(!model.autoAdjusting, "autoAdjust finished within timeout")
}

private func waitForPhotoRendered(_ model: EditorModel, label: String, timeout: TimeInterval = 30) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while (model.busy || model.result == nil) && Date() < deadline {
        if let err = model.error {
            throw AutoAdjustCheckFailure(message: "\(label) failed to render: \(err)")
        }
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkAuto(model.result != nil && !model.busy, "\(label) rendered")
}

func runAutoAdjustChecks(root: URL, bayerDNG: URL) throws {
    let dir = root.appendingPathComponent("auto-adjust-checks", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let photoA = dir.appendingPathComponent("dark-green-a.png")
    let photoB = dir.appendingPathComponent("dark-green-b.png")
    try makeDarkGreenPNG(to: photoA)
    try makeDarkGreenPNG(to: photoB)

    // 1. 纯函数方向换算 + WB_UNAVAILABLE 不动白平衡 + 不动其他项
    do {
        var base = Adjustments()
        base.whiteBalanceMode = .custom
        base.temperature = 7200
        base.tint = -18
        base.saturation = 1.22
        base.toneCurve = 0.35
        base.sharpening = 0.6
        base.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 12, chroma: 45, coarse: 55)
        var geom = GeometrySettings()
        geom.cropWidth = 0.8
        geom.straightenDegrees = 2.5
        base.setGeometrySettings(geom)
        let maskLayer = LocalMaskLayer(id: "l1", name: "M1", components: [LocalMaskComponent(id: "g1", payload: .linear(LocalMaskLinear()))])
        base.localMaskSettings = LocalMaskStackSettings(layers: [maskLayer])

        let unavailableEstimate = AutoAdjustEstimate(
            exposure: 0.75,
            whiteBalance: .unavailable,
            contrast: 0.12,
            highlights: -0.35,
            shadows: 0.25,
            blackPoint: -0.10,
            whitePoint: 0.08,
            vibrance: 0.18
        )
        let applied = EditorModel.applyingAutoAdjust(unavailableEstimate, to: base, isRaw: true)
        try checkAuto(applied.exposure == 0.75, "exposure written in UI direction")
        try checkAuto(applied.contrast == 1.12, "contrast delta applied on top of 1.0")
        try checkAuto(applied.highlights == 0.35, "highlights negated into model storage (-0.35 UI -> +0.35 model)")
        try checkAuto(applied.shadows == 0.25, "shadows written in UI direction")
        try checkAuto(applied.blackPoint == -10.0, "blackPoint scaled to -100..100")
        try checkAuto(applied.whitePoint == 8.0, "whitePoint scaled to -100..100")
        try checkAuto(applied.vibrance == 18.0, "vibrance scaled to -100..100")
        try checkAuto(applied.whiteBalanceMode == .custom && applied.temperature == 7200 && applied.tint == -18,
                      "WB_UNAVAILABLE leaves existing white balance untouched")
        try checkAuto(applied.saturation == base.saturation &&
                      applied.toneCurve == base.toneCurve &&
                      applied.sharpening == base.sharpening &&
                      applied.waveletNoiseReduction == base.waveletNoiseReduction &&
                      applied.geometrySettings == base.geometrySettings &&
                      applied.localMaskSettings == base.localMaskSettings,
                      "non-basic controls remain untouched")
    }

    // 2. 真实引擎：连按两次一致、不叠加、一步撤销、不该动的项没动
    do {
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits-real"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.open(photoA)
        try waitForPhotoRendered(model, label: "photoA")
        try checkAuto(model.canAutoAdjust && model.autoAdjustDisabledReason == nil,
                      "v5 SDR raster photo supports auto-adjust")

        // 先从原片测一次作为真值基准。
        model.autoAdjust()
        try waitForAutoAdjustIdle(model)
        try checkAuto(model.error == nil, "real autoAdjust succeeded without error")
        let fromNeutral = model.settings
        try checkAuto(fromNeutral.exposure > 0 && fromNeutral.tint > 0,
                      "dark green raster lifts exposure and corrects green tint")

        // 连按两次：结果完全相同，且不增加多余历史记录。
        let txAfterFirst = model.adjustmentSession!.transactions.count
        try checkAuto(txAfterFirst == 1, "first autoAdjust creates exactly 1 undo transaction (got \(txAfterFirst))")
        model.autoAdjust()
        try waitForAutoAdjustIdle(model)
        try checkAuto(model.settings == fromNeutral, "pressing autoAdjust twice produces identical settings")
        try checkAuto(model.adjustmentSession!.transactions.count == txAfterFirst,
                      "second identical autoAdjust does not push duplicate history")

        // 一步撤销回到原片默认。
        model.undoAdjustment()
        try waitForPhotoRendered(model, label: "undo to neutral")
        try checkAuto(model.settings.exposure == 0 && model.settings.tint == 0 &&
                      model.settings.highlights == 0 && model.settings.shadows == 0 &&
                      model.settings.blackPoint == 0 && model.settings.whitePoint == 0 &&
                      model.settings.vibrance == 0 && model.settings.contrast == 1.0,
                      "single undo reverts all auto-adjusted sliders")

        // 预置外观、曲线、蒙版、裁切、降噪、锐化，并把普通滑杆调乱；再点自动调整验证不叠加且不破坏其他项。
        var preset = model.settings
        preset.exposure = -1.5
        preset.contrast = 1.35
        preset.highlights = -0.4
        preset.shadows = -0.2
        preset.blackPoint = 25
        preset.whitePoint = -20
        preset.vibrance = -30
        preset.temperature = 4200
        preset.tint = -45
        preset.saturation = 1.25
        preset.strength = 0.65
        preset.toneCurve = 0.3
        preset.curveSettings = ToneCurveSettings(mode: .custom, points: [ToneCurvePoint(x: 0, y: 0), ToneCurvePoint(x: 0.5, y: 0.62), ToneCurvePoint(x: 1, y: 1)])
        preset.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "l2", name: "Keep", components: [LocalMaskComponent(id: "g2", payload: .linear(LocalMaskLinear()))])])
        var geom = GeometrySettings()
        geom.cropWidth = 0.85
        geom.straightenDegrees = -1.5
        preset.setGeometrySettings(geom)
        preset.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 18, chroma: 42, coarse: 55)
        preset.applySharpenV2Edit(amount: 0.5, radius: 1.3, detail: 35, masking: 20, luminanceV2: true)
        model.settings = preset
        if let firstFilm = model.films.first {
            model.selectedFilmID = firstFilm.id
        }
        let savedFilmID = model.selectedFilmID
        try checkAuto(model.saveEdits(), "save dirty custom edits before autoAdjust")
        try waitForPhotoRendered(model, label: "custom edits rendered")

        let beforeAuto = model.settings
        let txBefore = model.adjustmentSession!.transactions.count
        model.autoAdjust()
        try waitForAutoAdjustIdle(model)
        let afterAuto = model.settings

        // 验证与从原片算出的结果完全一致（不叠加），且其余项毫发无损。
        try checkAuto(afterAuto.exposure == fromNeutral.exposure &&
                      afterAuto.contrast == fromNeutral.contrast &&
                      afterAuto.highlights == fromNeutral.highlights &&
                      afterAuto.shadows == fromNeutral.shadows &&
                      afterAuto.blackPoint == fromNeutral.blackPoint &&
                      afterAuto.whitePoint == fromNeutral.whitePoint &&
                      afterAuto.vibrance == fromNeutral.vibrance &&
                      afterAuto.temperature == fromNeutral.temperature &&
                      afterAuto.tint == fromNeutral.tint,
                      "autoAdjust starts from original pixels rather than stacking on existing sliders")
        try checkAuto(model.selectedFilmID == savedFilmID &&
                      afterAuto.strength == beforeAuto.strength &&
                      afterAuto.masterRecipeID == beforeAuto.masterRecipeID &&
                      afterAuto.toneCurve == beforeAuto.toneCurve &&
                      afterAuto.curveSettings == beforeAuto.curveSettings &&
                      afterAuto.localMaskSettings == beforeAuto.localMaskSettings &&
                      afterAuto.geometrySettings == beforeAuto.geometrySettings &&
                      afterAuto.waveletNoiseReduction == beforeAuto.waveletNoiseReduction &&
                      afterAuto.sharpening == beforeAuto.sharpening &&
                      afterAuto.sharpenV2Settings == beforeAuto.sharpenV2Settings &&
                      afterAuto.saturation == beforeAuto.saturation,
                      "look, recipe, curve, masks, crop, denoise, sharpening, and saturation stay untouched")
        try checkAuto(model.adjustmentSession!.transactions.count == txBefore + 1,
                      "autoAdjust records exactly one undo step")

        // 一步撤销完整回到 beforeAuto，重做完整回到 afterAuto。
        model.undoAdjustment()
        try waitForPhotoRendered(model, label: "undo custom autoAdjust")
        try checkAuto(model.settings == beforeAuto, "single undo restores exact pre-autoAdjust state")
        model.redoAdjustment()
        try waitForPhotoRendered(model, label: "redo custom autoAdjust")
        try checkAuto(model.settings == afterAuto, "redo restores exact autoAdjust state")
    }

    // 3. 后台计算 + 换照片立即作废，不写到另一张照片上 + 失败提示
    do {
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits-switch"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.open(photoA)
        try waitForPhotoRendered(model, label: "switch photoA")

        let entered = DispatchSemaphore(value: 0)
        let release = DispatchSemaphore(value: 0)
        model.autoAdjustOperation = { _, _, _ in
            entered.signal()
            _ = release.wait(timeout: .now() + 10)
            return AutoAdjustEstimate(
                exposure: 1.85,
                whiteBalance: .relative(temperature: 7800, tint: 24),
                contrast: 0.14,
                highlights: -0.4,
                shadows: 0.3,
                blackPoint: -0.15,
                whitePoint: 0.1,
                vibrance: 0.2
            )
        }

        model.autoAdjust()
        try checkAuto(model.autoAdjusting, "autoAdjust sets in-progress state immediately on main thread")
        try checkAuto(entered.wait(timeout: .now() + 5) == .success, "autoAdjust runs work on background queue")

        // 后台还在算时切到另一张照片 B。
        model.open(photoB)
        try checkAuto(!model.autoAdjusting, "switching photos immediately clears in-progress state")
        try waitForPhotoRendered(model, label: "switch photoB")
        release.signal()
        try waitForAutoAdjustIdle(model)

        try checkAuto(model.file == photoB && model.settings.exposure == 0 &&
                      model.settings.contrast == 1.0 && model.settings.highlights == 0 &&
                      model.settings.temperature == 6500 && model.settings.tint == 0 &&
                      model.error == nil,
                      "stale autoAdjust result from photoA is discarded after switching to photoB")

        // 失败时通过现有 error 状态说明原因并恢复按钮状态。
        model.autoAdjustOperation = { _, _, _ in
            throw RenderError.failed("simulated auto-adjust failure")
        }
        model.autoAdjust()
        try waitForAutoAdjustIdle(model)
        try checkAuto(!model.autoAdjusting && model.error == "simulated auto-adjust failure",
                      "autoAdjust failure clears busy state and surfaces error through model.error")
        model.error = nil
    }

    // 4. 格式与处理版本门禁：RAW v5 / v4 / v3 支持，v1 / v2 / HDR / 伪红外 X3F 置灰并给出原因
    do {
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("looks"),
            editDirectory: dir.appendingPathComponent("edits-gates"),
            batchDirectory: dir.appendingPathComponent("batch")
        )
        model.open(bayerDNG)
        try waitForPhotoRendered(model, label: "bayerDNG")
        try checkAuto(model.canAutoAdjust && model.autoAdjustDisabledReason == nil, "v5 RAW supports autoAdjust")

        model.settings.processing = .v4
        try checkAuto(model.autoAdjustDisabledReason == nil, "v4 RAW supports autoAdjust")
        model.settings.processing = .v3
        try checkAuto(model.autoAdjustDisabledReason == nil, "v3 RAW supports autoAdjust")

        model.settings.processing = .c5
        try checkAuto(!model.canAutoAdjust &&
                      model.autoAdjustDisabledReason == L10n.text("旧处理版本暂不支持自动调整，请先升级至处理 v3 及以上。"),
                      "v2 processing disables autoAdjust with clear reason")
        model.settings.processing = .legacy
        try checkAuto(!model.canAutoAdjust &&
                      model.autoAdjustDisabledReason == L10n.text("旧处理版本暂不支持自动调整，请先升级至处理 v3 及以上。"),
                      "v1 processing disables autoAdjust with clear reason")

        model.settings.processing = .v5
        model.settings.hdr = HDRSettings()
        try checkAuto(!model.canAutoAdjust &&
                      model.autoAdjustDisabledReason == L10n.text("HDR 模式暂不支持自动调整。"),
                      "HDR editing mode disables autoAdjust with clear reason")
        model.settings.hdr = nil

        // 构造一个假的 .x3f 路径检查 X3F 正常模式与伪红外模式的门禁区分。
        let fakeX3f = dir.appendingPathComponent("sample.x3f")
        try Data("FOVb".utf8).write(to: fakeX3f)
        model.file = fakeX3f
        model.settings.x3fMode = .normal
        try checkAuto(model.autoAdjustDisabledReason == nil, "normal X3F is eligible for autoAdjust")
        model.settings.x3fMode = .legacy
        try checkAuto(!model.canAutoAdjust &&
                      model.autoAdjustDisabledReason == L10n.text("伪红外模式暂不支持自动调整。"),
                      "legacy false-color X3F disables autoAdjust with clear reason")
    }

    print("PASS: Mac auto-adjust model checks (undo, repeatability, photo-switch cancellation, isolation, format/version gates)")
}
