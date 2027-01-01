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

/// 生成带高频细密纹理（细条纹、棋盘格、亮暗点阵和局部偏色）的合成 PNG，
/// 不同预览缩放长边会因采样混叠产生不同测光；用来验证栅格估算始终走全尺寸。
private func makeFineTexturedPNG(to url: URL) throws {
    let w = 1200, h = 900
    var bytes = [UInt8](repeating: 255, count: w * h * 4)
    for y in 0..<h {
        for x in 0..<w {
            let fx = Double(x) / Double(w - 1)
            let fy = Double(y) / Double(h - 1)
            let stripe = ((x % 3) == 0) ? 1.0 : 0.0
            let checker = (((x / 2) + (y / 2)) & 1) == 0 ? 1.0 : 0.0
            let fineDot = ((x % 5) == 1 && (y % 5) == 2) ? 1.0 : 0.0
            let base = 0.05 + 0.16 * fx + 0.10 * fy
            let r = min(1.0, max(0.0, base * (0.72 + 0.65 * stripe) + 0.55 * fineDot))
            let g = min(1.0, max(0.0, base * (0.88 + 0.55 * checker) + 0.12 * stripe))
            let b = min(1.0, max(0.0, base * (0.66 + 0.70 * (1.0 - checker)) + 0.35 * fineDot))
            let i = (y * w + x) * 4
            bytes[i + 0] = UInt8(min(255, max(0, Int((r * 255.0).rounded()))))
            bytes[i + 1] = UInt8(min(255, max(0, Int((g * 255.0).rounded()))))
            bytes[i + 2] = UInt8(min(255, max(0, Int((b * 255.0).rounded()))))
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
        throw AutoAdjustCheckFailure(message: "cannot create textured PNG destination")
    }
    CGImageDestinationAddImage(dest, img, nil)
    guard CGImageDestinationFinalize(dest) else {
        throw AutoAdjustCheckFailure(message: "cannot write textured PNG fixture")
    }
}

private func checkRasterFullSizeIndependenceAndCachePreservation(dir: URL, hdrHEIC: URL) throws {
    let textured = dir.appendingPathComponent("fine-textured.png")
    try makeFineTexturedPNG(to: textured)
    let settings = try RenderEngine.defaultSettings(for: textured, sourceIsHDR: false)

    // 1. 没有缓存（冷引擎）估算，且不得往 displayCache / thumbnailDisplayCache 写入。
    let coldEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    let estCold = try coldEngine.estimateAutoAdjust(textured, settings: settings)
    try checkAuto(coldEngine.displayCache == nil && coldEngine.thumbnailDisplayCache == nil,
                  "cold raster estimateAutoAdjust must not populate displayCache or thumbnailDisplayCache")

    // 2. 预览长边 A（380 px）+ 缩略图缓存预热后估算：结果逐项相等，两份预览缓存都不被替换或清空。
    let engineA = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    _ = try engineA.render(textured, settings: settings, lut: nil, edge: 380, output: nil, interactive: false, viewportPreview: true)
    _ = try engineA.render(textured, settings: settings, lut: nil, edge: MasterRecipePreviewPlan.thumbnailLongEdge, output: nil, interactive: false, viewportPreview: true)
    let cacheA = engineA.displayCache.map { ObjectIdentifier($0.image) }
    let edgeA = engineA.displayCache?.edge
    let thumbA = engineA.thumbnailDisplayCache.map { ObjectIdentifier($0.image) }
    try checkAuto(cacheA != nil && edgeA == 380 && thumbA != nil,
                  "preview edge A and thumbnail display caches warmed before estimateAutoAdjust")
    let estA = try engineA.estimateAutoAdjust(textured, settings: settings)
    try checkAuto(estA == estCold,
                  "raster estimateAutoAdjust with preview edge 380 must equal full-size estimate (cold=\(estCold), edgeA=\(estA))")
    try checkAuto(engineA.displayCache.map { ObjectIdentifier($0.image) } == cacheA &&
                  engineA.displayCache?.edge == edgeA &&
                  engineA.thumbnailDisplayCache.map { ObjectIdentifier($0.image) } == thumbA,
                  "raster estimateAutoAdjust must preserve displayCache and thumbnailDisplayCache untouched")

    // 3. 预览长边 B（720 px）预热后估算：结果同样逐项相等，缓存保持原样。
    let engineB = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    _ = try engineB.render(textured, settings: settings, lut: nil, edge: 720, output: nil, interactive: false, viewportPreview: true)
    let cacheB = engineB.displayCache.map { ObjectIdentifier($0.image) }
    let edgeB = engineB.displayCache?.edge
    try checkAuto(cacheB != nil && edgeB == 720, "preview edge B display cache warmed")
    let estB = try engineB.estimateAutoAdjust(textured, settings: settings)
    try checkAuto(estB == estCold && estB == estA,
                  "raster estimateAutoAdjust with preview edge 720 must equal full-size and edge 380 estimates (cold=\(estCold), edgeB=\(estB))")
    try checkAuto(engineB.displayCache.map { ObjectIdentifier($0.image) } == cacheB &&
                  engineB.displayCache?.edge == edgeB,
                  "raster estimateAutoAdjust must preserve edge B displayCache untouched")

    // 4. HDR 照片按标准（SDR）方式编辑时也能估算，冷启动、预览缓存与已有全尺寸缓存结果完全一致，且不动预览缓存。
    var hdrSdrSettings = try RenderEngine.defaultSettings(for: hdrHEIC, sourceIsHDR: false)
    hdrSdrSettings.hdr = nil
    let hdrCold = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    let estHdrCold = try hdrCold.estimateAutoAdjust(hdrHEIC, settings: hdrSdrSettings)
    try checkAuto(hdrCold.displayCache == nil && hdrCold.thumbnailDisplayCache == nil,
                  "cold HDR-in-SDR estimateAutoAdjust must not populate display caches")

    let hdrFull = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    _ = try hdrFull.render(hdrHEIC, settings: hdrSdrSettings, lut: nil, edge: nil, output: nil, interactive: false, viewportPreview: false)
    let hdrFullCache = hdrFull.displayCache.map { ObjectIdentifier($0.image) }
    try checkAuto(hdrFullCache != nil && hdrFull.displayCache?.edge == nil,
                  "full-size HDR-in-SDR displayCache warmed")
    let estHdrFull = try hdrFull.estimateAutoAdjust(hdrHEIC, settings: hdrSdrSettings)
    try checkAuto(estHdrCold == estHdrFull,
                  "cold HDR-in-SDR estimateAutoAdjust must equal full-size cached estimate (cold=\(estHdrCold), full=\(estHdrFull))")
    try checkAuto(hdrFull.displayCache.map { ObjectIdentifier($0.image) } == hdrFullCache,
                  "full-size HDR-in-SDR estimateAutoAdjust must reuse existing displayCache")

    let hdrPreview = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    _ = try hdrPreview.render(hdrHEIC, settings: hdrSdrSettings, lut: nil, edge: 380, output: nil, interactive: false, viewportPreview: true)
    let hdrPreviewCache = hdrPreview.displayCache.map { ObjectIdentifier($0.image) }
    try checkAuto(hdrPreviewCache != nil && hdrPreview.displayCache?.edge == 380,
                  "preview-edge HDR-in-SDR displayCache warmed")
    let estHdrPreview = try hdrPreview.estimateAutoAdjust(hdrHEIC, settings: hdrSdrSettings)
    try checkAuto(estHdrPreview == estHdrFull,
                  "preview-edge HDR-in-SDR estimateAutoAdjust must equal full-size estimate")
    try checkAuto(hdrPreview.displayCache.map { ObjectIdentifier($0.image) } == hdrPreviewCache &&
                  hdrPreview.displayCache?.edge == 380,
                  "preview-edge HDR-in-SDR estimateAutoAdjust must preserve displayCache untouched")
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

private func checkPureMappingAndTintRange() throws {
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
    let maskLayer = LocalMaskLayer(
        id: "l1", name: "M1",
        components: [LocalMaskComponent(id: "g1", payload: .linear(LocalMaskLinear()))]
    )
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

    // WB_RELATIVE 的色调范围必须按处理版本取（v5 栅格为 -100..100，v4 栅格为 -150..150）。
    let extremeRelative = AutoAdjustEstimate(
        exposure: 0, whiteBalance: .relative(temperature: 7000, tint: 135),
        contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0
    )
    var v5Raster = Adjustments(); v5Raster.processing = .v5
    let appliedV5 = EditorModel.applyingAutoAdjust(extremeRelative, to: v5Raster, isRaw: false)
    try checkAuto(appliedV5.tint == 100.0, "v5 raster WB_RELATIVE clamps tint to -100...100 (got \(appliedV5.tint))")

    var v4Raster = Adjustments(); v4Raster.processing = .v4
    let appliedV4 = EditorModel.applyingAutoAdjust(extremeRelative, to: v4Raster, isRaw: false)
    try checkAuto(appliedV4.tint == 135.0, "v4 raster WB_RELATIVE preserves tint within -150...150 (got \(appliedV4.tint))")
}

private func checkRealRasterAutoAdjust(dir: URL, photoA: URL) throws {
    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("looks"),
        editDirectory: dir.appendingPathComponent("edits-real"),
        batchDirectory: dir.appendingPathComponent("batch")
    )
    model.open(photoA)
    try waitForPhotoRendered(model, label: "photoA")
    try checkAuto(model.canAutoAdjust && model.autoAdjustDisabledReason == nil,
                  "v5 SDR raster photo supports auto-adjust")

    let engineBefore = model.engine.map(ObjectIdentifier.init)
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(model.error == nil, "real autoAdjust succeeded without error")
    try checkAuto(model.engine.map(ObjectIdentifier.init) == engineBefore,
                  "autoAdjust reuses active RenderEngine instead of rebuilding")
    let fromNeutral = model.settings
    try checkAuto(fromNeutral.exposure > 0 && fromNeutral.tint > 0,
                  "dark green raster lifts exposure and corrects green tint")

    let txAfterFirst = model.adjustmentSession!.transactions.count
    try checkAuto(txAfterFirst == 1, "first autoAdjust creates exactly 1 undo transaction (got \(txAfterFirst))")
    let previewDisplayCache = model.engine?.displayCache.map { ObjectIdentifier($0.image) }
    let previewDisplayEdge = model.engine?.displayCache?.edge
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(previewDisplayCache != nil && previewDisplayEdge != nil &&
                  model.engine?.displayCache.map { ObjectIdentifier($0.image) } == previewDisplayCache,
                  "raster autoAdjust preserves warm preview displayCache instead of evicting it")
    try checkAuto(model.settings == fromNeutral, "pressing autoAdjust twice produces identical settings")
    try checkAuto(model.adjustmentSession!.transactions.count == txAfterFirst,
                  "second identical autoAdjust does not push duplicate history")

    model.undoAdjustment()
    try waitForPhotoRendered(model, label: "undo to neutral")
    try checkAuto(model.settings.exposure == 0 && model.settings.tint == 0 &&
                  model.settings.highlights == 0 && model.settings.shadows == 0 &&
                  model.settings.blackPoint == 0 && model.settings.whitePoint == 0 &&
                  model.settings.vibrance == 0 && model.settings.contrast == 1.0,
                  "single undo reverts all auto-adjusted sliders")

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
    preset.curveSettings = ToneCurveSettings(
        mode: .custom,
        points: [ToneCurvePoint(x: 0, y: 0), ToneCurvePoint(x: 0.5, y: 0.62), ToneCurvePoint(x: 1, y: 1)]
    )
    preset.localMaskSettings = LocalMaskStackSettings(layers: [
        LocalMaskLayer(id: "l2", name: "Keep", components: [LocalMaskComponent(id: "g2", payload: .linear(LocalMaskLinear()))])
    ])
    var geom = GeometrySettings()
    geom.cropWidth = 0.85
    geom.straightenDegrees = -1.5
    preset.setGeometrySettings(geom)
    preset.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 18, chroma: 42, coarse: 55)
    preset.applySharpenV2Edit(amount: 0.5, radius: 1.3, detail: 35, masking: 20, luminanceV2: true)
    model.settings = preset
    if let firstFilm = model.films.first { model.selectedFilmID = firstFilm.id }
    let savedFilmID = model.selectedFilmID
    try checkAuto(model.saveEdits(), "save dirty custom edits before autoAdjust")
    try waitForPhotoRendered(model, label: "custom edits rendered")

    let beforeAuto = model.settings
    let txBefore = model.adjustmentSession!.transactions.count
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    let afterAuto = model.settings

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

    model.undoAdjustment()
    try waitForPhotoRendered(model, label: "undo custom autoAdjust")
    try checkAuto(model.settings == beforeAuto, "single undo restores exact pre-autoAdjust state")
    model.redoAdjustment()
    try waitForPhotoRendered(model, label: "redo custom autoAdjust")
    try checkAuto(model.settings == afterAuto, "redo restores exact autoAdjust state")
}

private func checkRealBayerDNGAutoAdjust(dir: URL, bayerDNG: URL) throws {
    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("looks"),
        editDirectory: dir.appendingPathComponent("edits-raw"),
        batchDirectory: dir.appendingPathComponent("batch")
    )
    model.open(bayerDNG)
    try waitForPhotoRendered(model, label: "bayerDNG real")
    try checkAuto(model.canAutoAdjust, "bayerDNG supports autoAdjust")

    // 真实拜耳 DNG 走核心 JSON 接口估算（不设自定义桩），并复用当前引擎与预览 RAW 缓存。
    let engineBefore = model.engine.map(ObjectIdentifier.init)
    let openDecodes = model.engine!.rawDecodeCount
    try checkAuto(openDecodes >= 1, "opening bayerDNG decoded RAW at least once (got \(openDecodes))")
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(model.error == nil, "bayerDNG real autoAdjust succeeded without error")
    try checkAuto(model.engine.map(ObjectIdentifier.init) == engineBefore,
                  "bayerDNG autoAdjust reuses active RenderEngine")
    let rawBaseline = model.settings

    // 打开照片 -> 按自动 -> 再改曝光：预览缓存未被冲掉，全程解码次数不多于打开加一次。
    model.settings.exposure = rawBaseline.exposure + 0.5
    try waitForPhotoRendered(model, label: "bayerDNG exposure change after autoAdjust")
    let decodesAfterExposure = model.engine!.rawDecodeCount
    try checkAuto(decodesAfterExposure <= openDecodes + 1,
                  "open -> autoAdjust -> exposure change must not decode RAW twice (open=\(openDecodes), total=\(decodesAfterExposure))")
    model.settings.exposure = rawBaseline.exposure
    try waitForPhotoRendered(model, label: "bayerDNG restore after decode count check")

    let realEstimate = try model.engine!.estimateAutoAdjust(bayerDNG, settings: model.settings)
    let expectedReal = EditorModel.applyingAutoAdjust(realEstimate, to: rawBaseline, isRaw: true)
    try checkAuto(rawBaseline == expectedReal, "bayerDNG real autoAdjust matches engine estimate")

    // 开启 AI 降噪且机器上没有模型时，估算照常成功且结果与没开 AI 时完全相同。
    if sony2fuji_ai_available() != 0 {
        let emptyAI = dir.appendingPathComponent("empty-ai-models", isDirectory: true)
        let emptyCache = dir.appendingPathComponent("empty-ai-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: emptyAI, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: emptyCache, withIntermediateDirectories: true)
        let aiEngine = try RenderEngine(gpuMode: model.desiredEngineGPUMode)
        var aiCfg = sony2fuji_ai_denoise_config()
        aiCfg.version = UInt32(SONY2FUJI_AI_DENOISE_CONFIG_VERSION)
        aiCfg.struct_size = UInt32(MemoryLayout<sony2fuji_ai_denoise_config>.size)
        aiCfg.enabled = 1
        aiCfg.backend = SONY2FUJI_AI_AUTO
        let aiStatus: sony2fuji_status = emptyAI.path.withCString { mDir in
            emptyCache.path.withCString { cDir in
                aiCfg.model_directory = mDir
                aiCfg.cache_directory = cDir
                return sony2fuji_session_set_ai_denoise(aiEngine.session, &aiCfg)
            }
        }
        try checkAuto(aiStatus == SONY2FUJI_STATUS_OK, "enable AI denoise with empty model dir")
        var aiSettings = model.settings
        aiSettings.aiDenoiseEnabled = true
        let aiEstimate = try aiEngine.estimateAutoAdjust(bayerDNG, settings: aiSettings)
        try checkAuto(aiEstimate == realEstimate,
                      "autoAdjust succeeds with AI denoise enabled and no model, matching non-AI estimate")
    } else {
        print("SKIP: auto-adjust with AI denoise enabled and no model (built without SONY2FUJI_ENABLE_AI_DENOISE)")
    }

    // 故意改乱白平衡与滑杆后再走真实估算，结果应与原片起点一致（且能覆盖 RAW 写回逻辑）。
    model.settings.whiteBalanceMode = .custom
    model.settings.temperature = 3600
    model.settings.tint = -36
    model.settings.exposure = -1.25
    try checkAuto(model.saveEdits(), "save dirty bayerDNG edits")
    try waitForPhotoRendered(model, label: "bayerDNG dirty")

    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(model.settings.exposure == rawBaseline.exposure &&
                  model.settings.whiteBalanceMode == rawBaseline.whiteBalanceMode &&
                  model.settings.temperature == rawBaseline.temperature &&
                  model.settings.tint == rawBaseline.tint &&
                  model.settings.contrast == rawBaseline.contrast &&
                  model.settings.highlights == rawBaseline.highlights &&
                  model.settings.shadows == rawBaseline.shadows &&
                  model.settings.blackPoint == rawBaseline.blackPoint &&
                  model.settings.whitePoint == rawBaseline.whitePoint &&
                  model.settings.vibrance == rawBaseline.vibrance,
                  "bayerDNG real autoAdjust ignores prior custom WB and sliders")

    // 分别验证拜耳 DNG 下的两种 RAW 白平衡写回路径：拍摄时白平衡（WB_AS_SHOT）与写入色温（WB_TEMPERATURE）。
    let stageEstimate = try model.engine!.estimateAutoAdjust(
        bayerDNG, settings: model.settings, scene: SONY2FUJI_AUTO_ADJUST_SCENE_STAGE
    )
    if case .asShot = stageEstimate.whiteBalance {
        // 舞台场景下真实估算回到拍摄时白平衡，验证从自定义色温切回拍摄时白平衡。
        model.settings.whiteBalanceMode = .custom
        model.settings.temperature = 3400
        model.settings.tint = -28
        try checkAuto(model.saveEdits(), "save custom WB before real asShot stage estimate")
        try waitForPhotoRendered(model, label: "bayerDNG custom before asShot")
        model.autoAdjustOperation = { [weak model] url, settings, isCancelled in
            try model!.engine!.estimateAutoAdjust(
                url, settings: settings, scene: SONY2FUJI_AUTO_ADJUST_SCENE_STAGE, shouldCancel: isCancelled
            )
        }
        model.autoAdjust()
        try waitForAutoAdjustIdle(model)
        try checkAuto(model.settings.whiteBalanceMode == .asShot,
                      "bayerDNG WB_AS_SHOT switches whiteBalanceMode back to .asShot")
        if let cam = model.settings.asShotWhiteBalance {
            try checkAuto(model.settings.temperature == cam.temperature && model.settings.tint == cam.tint,
                          "bayerDNG WB_AS_SHOT restores camera as-shot temperature and tint")
        }
    } else {
        let appliedAsShot = EditorModel.applyingAutoAdjust(
            AutoAdjustEstimate(
                exposure: 0, whiteBalance: .asShot(temperature: 5200, tint: 4),
                contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0
            ),
            to: model.settings,
            isRaw: true
        )
        try checkAuto(appliedAsShot.whiteBalanceMode == .asShot, "WB_AS_SHOT switches RAW mode to .asShot")
    }

    // 写入色温（WB_TEMPERATURE）：无论该 DNG 的默认场景是否改白平衡，均验证完整 model.autoAdjust() 写回。
    let tempEstimate: AutoAdjustEstimate
    if case .temperature = realEstimate.whiteBalance {
        tempEstimate = realEstimate
    } else {
        tempEstimate = AutoAdjustEstimate(
            exposure: realEstimate.exposure,
            whiteBalance: .temperature(5850, tint: 11),
            contrast: realEstimate.contrast,
            highlights: realEstimate.highlights,
            shadows: realEstimate.shadows,
            blackPoint: realEstimate.blackPoint,
            whitePoint: realEstimate.whitePoint,
            vibrance: realEstimate.vibrance
        )
    }
    model.autoAdjustOperation = { _, _, _ in tempEstimate }
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(model.settings.whiteBalanceMode == .custom,
                  "bayerDNG WB_TEMPERATURE switches whiteBalanceMode to .custom")
    if case .temperature(let t, let tint) = tempEstimate.whiteBalance {
        try checkAuto(model.settings.temperature == t.rounded() && model.settings.tint == tint.rounded(),
                      "bayerDNG WB_TEMPERATURE writes estimated kelvin and tint")
    }
    model.autoAdjustOperation = nil
}

private func checkConcurrencyCancellationAndExportDiscard(dir: URL, photoA: URL, photoB: URL) throws {
    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("looks"),
        editDirectory: dir.appendingPathComponent("edits-switch"),
        batchDirectory: dir.appendingPathComponent("batch")
    )
    model.open(photoA)
    try waitForPhotoRendered(model, label: "switch photoA")

    // 1. 拖动滑杆时按钮禁用，松开后恢复。
    model.setInteracting(true)
    try checkAuto(!model.canAutoAdjust, "autoAdjust is disabled while dragging a slider")
    model.setInteracting(false)
    try checkAuto(model.canAutoAdjust, "autoAdjust is re-enabled after slider interaction ends")

    // 2. 估算进行时互斥重复自动调整、导出与改设置；切图时触发取消信号并丢弃旧结果。
    let entered = DispatchSemaphore(value: 0)
    let release = DispatchSemaphore(value: 0)
    var sawCancelOnSwitch = false
    model.autoAdjustOperation = { _, _, isCancelled in
        entered.signal()
        _ = release.wait(timeout: .now() + 10)
        sawCancelOnSwitch = isCancelled()
        return AutoAdjustEstimate(
            exposure: 1.85,
            whiteBalance: .relative(temperature: 7800, tint: 24),
            contrast: 0.14, highlights: -0.4, shadows: 0.3,
            blackPoint: -0.15, whitePoint: 0.1, vibrance: 0.2
        )
    }

    model.autoAdjust()
    try checkAuto(model.autoAdjusting, "autoAdjust sets in-progress state immediately on main thread")
    try checkAuto(!model.canAutoAdjust && !model.canExport && !model.canApplySettings,
                  "auto-adjust, export, and setting changes are blocked while autoAdjusting")
    try checkAuto(entered.wait(timeout: .now() + 5) == .success, "autoAdjust runs work on background queue")

    model.open(photoB)
    try checkAuto(!model.autoAdjusting, "switching photos immediately clears in-progress state")
    release.signal()
    try waitForPhotoRendered(model, label: "switch photoB")
    try waitForAutoAdjustIdle(model)
    try checkAuto(sawCancelOnSwitch, "switching photos signals cancellation callback to in-flight autoAdjust")
    try checkAuto(model.file == photoB && model.settings.exposure == 0 &&
                  model.settings.contrast == 1.0 && model.settings.highlights == 0 &&
                  model.settings.temperature == 6500 && model.settings.tint == 0 &&
                  model.error == nil,
                  "stale autoAdjust result from photoA is discarded after switching to photoB")

    // 3. 正在导出时到达的估算结果必须作废，不能覆盖当前参数。
    let expEntered = DispatchSemaphore(value: 0)
    let expRelease = DispatchSemaphore(value: 0)
    model.autoAdjustOperation = { _, _, _ in
        expEntered.signal()
        _ = expRelease.wait(timeout: .now() + 10)
        return AutoAdjustEstimate(
            exposure: 1.4, whiteBalance: .relative(temperature: 7100, tint: 12),
            contrast: 0.1, highlights: -0.2, shadows: 0.2,
            blackPoint: -0.05, whitePoint: 0.05, vibrance: 0.15
        )
    }
    model.autoAdjust()
    try checkAuto(expEntered.wait(timeout: .now() + 5) == .success, "export-discard autoAdjust entered")
    model.exporting = true
    expRelease.signal()
    try waitForAutoAdjustIdle(model)
    model.exporting = false
    try checkAuto(model.settings.exposure == 0 && model.settings.temperature == 6500 && model.error == nil,
                  "autoAdjust result arriving while exporting is discarded")

    // 4. 估算期间开始拖滑杆：写回前再次检查，丢弃结果避免和拖动混成一步撤销。
    let dragEntered = DispatchSemaphore(value: 0)
    let dragRelease = DispatchSemaphore(value: 0)
    model.autoAdjustOperation = { _, _, _ in
        dragEntered.signal()
        _ = dragRelease.wait(timeout: .now() + 10)
        return AutoAdjustEstimate(
            exposure: 1.2, whiteBalance: .relative(temperature: 6900, tint: 8),
            contrast: 0.05, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0.1
        )
    }
    model.autoAdjust()
    try checkAuto(dragEntered.wait(timeout: .now() + 5) == .success, "drag-guard autoAdjust entered")
    model.setInteracting(true)
    dragRelease.signal()
    let dragDeadline = Date().addingTimeInterval(5)
    while model.autoAdjusting && Date() < dragDeadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    try checkAuto(!model.autoAdjusting && model.settings.exposure == 0 && model.error == nil,
                  "autoAdjust result arriving during slider drag is discarded")
    model.setInteracting(false)
    try waitForPhotoRendered(model, label: "post drag")

    // 5. 关窗口取消（cancelAutoAdjust）触发取消标志且不弹错误。
    let closeEntered = DispatchSemaphore(value: 0)
    let closeRelease = DispatchSemaphore(value: 0)
    var sawCancelOnClose = false
    model.autoAdjustOperation = { _, _, isCancelled in
        closeEntered.signal()
        _ = closeRelease.wait(timeout: .now() + 10)
        sawCancelOnClose = isCancelled()
        if isCancelled() { throw RenderError.aiCancelled }
        return AutoAdjustEstimate(
            exposure: 1.0, whiteBalance: .unavailable,
            contrast: 0, highlights: 0, shadows: 0, blackPoint: 0, whitePoint: 0, vibrance: 0
        )
    }
    model.autoAdjust()
    try checkAuto(closeEntered.wait(timeout: .now() + 5) == .success, "close-cancel autoAdjust entered")
    model.cancelAutoAdjust()
    closeRelease.signal()
    try waitForAutoAdjustIdle(model)
    try checkAuto(sawCancelOnClose && model.settings.exposure == 0 && model.error == nil,
                  "cancelAutoAdjust cancels in-flight work cleanly without surfacing error")

    // 6. 失败时通过现有 error 状态说明原因并恢复按钮状态。
    model.autoAdjustOperation = { _, _, _ in
        throw RenderError.failed("simulated auto-adjust failure")
    }
    model.autoAdjust()
    try waitForAutoAdjustIdle(model)
    try checkAuto(!model.autoAdjusting && model.error == "simulated auto-adjust failure",
                  "autoAdjust failure clears busy state and surfaces error through model.error")
    model.error = nil
    model.autoAdjustOperation = nil
}

private func checkFormatAndVersionGates(dir: URL, bayerDNG: URL) throws {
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
                  model.autoAdjustDisabledReason == L10n.text("自动调整仅支持处理版本 v3 及以上。"),
                  "v2 processing disables autoAdjust with clear reason")
    model.settings.processing = .legacy
    try checkAuto(!model.canAutoAdjust &&
                  model.autoAdjustDisabledReason == L10n.text("自动调整仅支持处理版本 v3 及以上。"),
                  "v1 processing disables autoAdjust with clear reason")

    model.settings.processing = .v5
    model.settings.hdr = HDRSettings()
    try checkAuto(!model.canAutoAdjust &&
                  model.autoAdjustDisabledReason == L10n.text("HDR 模式暂不支持自动调整。"),
                  "HDR editing mode disables autoAdjust with clear reason")
    model.settings.hdr = nil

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

func runAutoAdjustChecks(root: URL, bayerDNG: URL, hdrHEIC: URL) throws {
    let dir = root.appendingPathComponent("auto-adjust-checks", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let photoA = dir.appendingPathComponent("dark-green-a.png")
    let photoB = dir.appendingPathComponent("dark-green-b.png")
    try makeDarkGreenPNG(to: photoA)
    try makeDarkGreenPNG(to: photoB)

    try checkPureMappingAndTintRange()
    try checkRasterFullSizeIndependenceAndCachePreservation(dir: dir, hdrHEIC: hdrHEIC)
    try checkRealRasterAutoAdjust(dir: dir, photoA: photoA)
    try checkRealBayerDNGAutoAdjust(dir: dir, bayerDNG: bayerDNG)
    try checkConcurrencyCancellationAndExportDiscard(dir: dir, photoA: photoA, photoB: photoB)
    try checkFormatAndVersionGates(dir: dir, bayerDNG: bayerDNG)

    print("PASS: Mac auto-adjust model checks (undo, repeatability, real Bayer DNG WB, export/drag/switch/close guards, tint range, format/version gates)")
}
