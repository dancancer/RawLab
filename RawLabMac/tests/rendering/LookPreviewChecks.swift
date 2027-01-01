import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

private func checkLP(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    guard condition() else {
        throw NSError(domain: "LookPreviewChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }
}

private func waitForEditorIdle(_ model: EditorModel, _ label: String, timeout: TimeInterval = 30) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while (model.busy || model.importing || model.result == nil) && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
    }
    try checkLP(!model.busy && !model.importing && model.error == nil && model.result != nil,
                "\(label): busy=\(model.busy) error=\(String(describing: model.error)) result=\(model.result != nil)")
}

private func pendingFilmPreviewIDs(_ model: EditorModel) -> [String] {
    model.lookPreviewCache.pendingIDs(
        for: .film, masterPanelVisible: false,
        filmPanelVisible: model.filmPreviewPanelVisible && model.lookPreviewInspectorVisible,
        orderedFilmIDs: model.orderedFilmPreviewIDs, visibleFilmIDs: model.visibleFilmPreviewIDs,
        isFilmEligible: { model.isFilmPreviewEligible($0) }
    )
}

private func pendingMasterRecipePreviewIDs(_ model: EditorModel) -> [String] {
    model.lookPreviewCache.pendingIDs(
        for: .masterRecipe,
        masterPanelVisible: model.masterRecipePreviewPanelVisible && model.lookPreviewInspectorVisible,
        visibleMasterRecipeIDs: model.visibleMasterRecipePreviewIDs, filmPanelVisible: false
    )
}

private func waitForLookPreviewsToSettle(_ model: EditorModel, timeout: TimeInterval = 30) {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        if !model.lookPreviewRunning &&
           model.lookPreviewDebounce == nil &&
           pendingFilmPreviewIDs(model).isEmpty &&
           pendingMasterRecipePreviewIDs(model).isEmpty &&
           !model.busy {
            break
        }
    }
}

private func makeRichImage(width: Int, height: Int) -> CGImage {
    var bytes = [UInt8](repeating: 0, count: width * height * 4)
    for y in 0..<height {
        let fy = Double(y) / Double(max(1, height - 1))
        for x in 0..<width {
            let fx = Double(x) / Double(max(1, width - 1))
            let idx = (y * width + x) * 4
            let wave = 0.5 + 0.5 * sin(fx * 6.0) * cos(fy * 5.0)
            let r = min(255.0, max(0.0, (0.15 + 0.72 * fx + 0.10 * wave) * 255.0))
            let g = min(255.0, max(0.0, (0.12 + 0.68 * fy + 0.15 * (1.0 - wave)) * 255.0))
            let b = min(255.0, max(0.0, (0.18 + 0.65 * (1.0 - fx) + 0.12 * fy) * 255.0))
            bytes[idx] = UInt8(r.rounded())
            bytes[idx + 1] = UInt8(g.rounded())
            bytes[idx + 2] = UInt8(b.rounded())
            bytes[idx + 3] = 255
        }
    }
    let cs = CGColorSpace(name: CGColorSpace.sRGB)!
    let provider = CGDataProvider(data: Data(bytes) as CFData)!
    return CGImage(
        width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4,
        space: cs, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
        provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
    )!
}

private func writeRaster(image: CGImage, to url: URL, uti: CFString, properties: CFDictionary? = nil) throws {
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, uti, 1, nil) else {
        throw NSError(domain: "LookPreviewChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "cannot create image destination \(url.lastPathComponent)"])
    }
    CGImageDestinationAddImage(dest, image, properties)
    try checkLP(CGImageDestinationFinalize(dest), "failed to finalize \(url.lastPathComponent)")
}

private func extractRGBA8(_ cg: CGImage, width: Int, height: Int) -> [UInt8]? {
    var rgba = [UInt8](repeating: 0, count: width * height * 4)
    let cs = CGColorSpace(name: CGColorSpace.sRGB)!
    guard let ctx = CGContext(
        data: &rgba, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
        space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
    ) else { return nil }
    ctx.interpolationQuality = .high
    ctx.draw(cg, in: CGRect(x: 0, y: 0, width: width, height: height))
    return rgba
}

private struct PixelDiffStats { let mae: Double; let p95: Double; let maxChannel: Double }

private func compareThumbnail(_ thumb: NSImage, toFullPreview full: CGImage) throws -> PixelDiffStats {
    guard let thumbCG = thumb.cgImage(forProposedRect: nil, context: nil, hints: nil) else {
        throw NSError(domain: "LookPreviewChecks", code: 3, userInfo: [NSLocalizedDescriptionKey: "thumbnail missing CGImage"])
    }
    let w = thumbCG.width
    let h = thumbCG.height
    try checkLP(w > 0 && h > 0, "thumbnail dimensions must be positive")
    guard let a = extractRGBA8(thumbCG, width: w, height: h),
          let b = extractRGBA8(full, width: w, height: h) else {
        throw NSError(domain: "LookPreviewChecks", code: 4, userInfo: [NSLocalizedDescriptionKey: "failed to extract RGBA8"])
    }
    var diffs: [Double] = []
    diffs.reserveCapacity(w * h * 3)
    var sum = 0.0
    var maxDiff = 0.0
    for i in stride(from: 0, to: a.count, by: 4) {
        for c in 0..<3 {
            let d = abs(Double(a[i + c]) - Double(b[i + c]))
            diffs.append(d)
            sum += d
            if d > maxDiff { maxDiff = d }
        }
    }
    diffs.sort()
    let p95 = diffs[min(diffs.count - 1, Int(Double(diffs.count) * 0.95))]
    return PixelDiffStats(mae: sum / Double(max(1, diffs.count)), p95: p95, maxChannel: maxDiff)
}

private func compareThumbnails(_ lhs: NSImage, _ rhs: NSImage) throws -> Double {
    guard let lcg = lhs.cgImage(forProposedRect: nil, context: nil, hints: nil),
          let rcg = rhs.cgImage(forProposedRect: nil, context: nil, hints: nil) else {
        return 0
    }
    return try compareThumbnail(lhs, toFullPreview: rcg).mae + (lcg.width == rcg.width ? 0 : 100)
}

private func loadTestFilms(rootDir: URL) -> [Film] {
    let bundledDir = rootDir.appendingPathComponent("Shared/BundledLooks", isDirectory: true)
    let fixtureDir = rootDir.appendingPathComponent("lutools/tests/fixtures", isDirectory: true)
    var list: [Film] = []
    let goldenFLog = fixtureDir.appendingPathComponent("golden-flog2-look.cube")
    if FileManager.default.isReadableFile(atPath: goldenFLog.path) {
        list.append(Film(name: "Golden FLog2", url: goldenFLog))
    }
    let goldenSRGB = fixtureDir.appendingPathComponent("golden-srgb-look.cube")
    if FileManager.default.isReadableFile(atPath: goldenSRGB.path) {
        list.append(Film(name: "Golden sRGB", url: goldenSRGB))
    }
    if let files = try? FileManager.default.contentsOfDirectory(at: bundledDir, includingPropertiesForKeys: nil) {
        let cubes = files.filter { $0.pathExtension == "cube" }.sorted { $0.lastPathComponent < $1.lastPathComponent }
        for url in cubes {
            let name = BundledLook.file(url.lastPathComponent)?.name ?? url.deletingPathExtension().lastPathComponent
            list.append(Film(name: name, url: url))
        }
    }
    return list
}

private func checkLifecyclePriorityCapAndErrors(dir: URL, bayerDNG: URL, testFilms: [Film]) throws {
    let photoA = dir.appendingPathComponent("lifecycle-a.dng")
    let photoB = dir.appendingPathComponent("lifecycle-b.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: photoA)
    try FileManager.default.copyItem(at: bayerDNG, to: photoB)

    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("life-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("life-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("life-batch", isDirectory: true)
    )
    model.updatePreviewLongEdge(800)
    // 包含 1 个损坏不可读外观，验证静默退回占位且不死循环
    let missingURL = dir.appendingPathComponent("nonexistent.cube")
    let brokenFilm = Film(
        name: "Broken Film",
        url: missingURL,
        managedID: "broken-film-test"
    )
    model.films = [brokenFilm] + testFilms
    let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + model.films.map(\.id)
    try checkLP(orderedIDs.count >= 20, "expected >= 20 film items for window/cap test, got \(orderedIDs.count)")

    model.open(photoA)
    try waitForEditorIdle(model, "open photoA")
    model.setFilmPreviewCatalog(orderedIDs)

    // 1. 看不见的不算：没有可见卡片时，即使面板打开也不渲染
    model.setFilmPreviewPanelVisible(true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.filmPreviews.isEmpty, "when no film card is visible, 0 previews should render (got \(model.filmPreviews.count))")

    // 2. 应用进后台 / 拖滑杆 / 放大查看（detailLoading）时都不抢渲染
    let visibleIDs = Array(orderedIDs.prefix(6)) // ["", brokenFilm, testFilms[0], testFilms[1], testFilms[2], testFilms[3]]
    model.setLookPreviewAppActive(false)
    for id in visibleIDs { model.setFilmPreviewItemVisible(id, visible: true) }
    RunLoop.main.run(until: Date().addingTimeInterval(0.08))
    try checkLP(model.filmPreviews.isEmpty && !model.lookPreviewRunning,
                "backgrounded app must not render film previews")

    model.setLookPreviewAppActive(true)
    model.setInteracting(true)
    RunLoop.main.run(until: Date().addingTimeInterval(0.08))
    try checkLP(model.filmPreviews.isEmpty, "interacting/slider drag must not allow film previews to steal queue")
    model.setInteracting(false)
    try waitForEditorIdle(model, "settle after interaction")
    model.clearFilmPreviews()

    model.detailLoading = true
    model.scheduleFilmPreviews(immediate: true)
    RunLoop.main.run(until: Date().addingTimeInterval(0.08))
    try checkLP(model.filmPreviews.isEmpty && !model.lookPreviewRunning,
                "zoom detailLoading must block film previews")
    model.detailLoading = false

    // 3. 不可读胶片不报错、不死循环；其余可见项正常出图且不重复解码 RAW
    let decodesBefore = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }
    model.scheduleFilmPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    let decodesAfter = model.queue.sync { model.engine?.rawDecodeCount ?? 0 }

    try checkLP(decodesAfter == decodesBefore,
                "film previews on warm RAW must incur 0 extra RAW decodes (got +\(decodesAfter - decodesBefore))")
    try checkLP(model.liveFilmPreview(for: LookPreviewPlan.neutralFilmItemID) != nil,
                "visible neutral film preview must render")
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) != nil && model.liveFilmPreview(for: testFilms[1].id) != nil,
                "visible regular film previews must render")
    try checkLP(model.liveFilmPreview(for: brokenFilm.id) == nil && model.error == nil,
                "broken film must stay fallback without setting editor error")

    // 可视区（0..5）+ 默认邻近（6..11）已算，远在可视区外的（>= 12）绝不算
    let offscreenStart = visibleIDs.count + LookPreviewPlan.defaultFilmNeighborPadding
    for idx in offscreenStart..<orderedIDs.count {
        try checkLP(model.filmPreviews[orderedIDs[idx]] == nil,
                    "offscreen film at index \(idx) must not be rendered")
    }

    // 4. 切换所选胶片时缓存保持命中（同一对象引用）
    let cachedFirst = model.liveFilmPreview(for: testFilms[0].id)
    model.selectFilm(testFilms[1].id)
    try waitForEditorIdle(model, "select film 1")
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) === cachedFirst,
                "switching selected film must reuse warm film preview cache without re-rendering")

    // 5. 调整参数后键变化并刷新
    let keyBefore = model.currentFilmPreviewKey
    model.settings.exposure = 0.45
    model.settings.strength = 0.6
    let keyAfter = model.currentFilmPreviewKey
    try checkLP(keyBefore != keyAfter, "changing exposure & strength must invalidate film preview key")
    model.schedule(forceExact: true)
    try waitForEditorIdle(model, "render adjusted exposure+strength")
    model.scheduleFilmPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) !== cachedFirst &&
                model.liveFilmPreview(for: testFilms[0].id) != nil,
                "film previews must re-render after user adjustment changes")

    // 6. 大师配方 + 胶片面板同时打开时共享同一缓存上限，不超出 maxEntries
    model.lookPreviewCache = LookPreviewCache<NSImage>(maxEntries: 14)
    model.setMasterRecipePreviewPanelVisible(true)
    for id in orderedIDs.prefix(12) { model.setFilmPreviewItemVisible(id, visible: true) }
    model.scheduleActiveLookPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.lookPreviewCache.totalCount <= 14 &&
                (model.masterRecipePreviews.count + model.filmPreviews.count) <= 14,
                "shared MasterRecipe+Film preview cache must respect combined maxEntries=14 (got total=\(model.lookPreviewCache.totalCount))")

    // 7. 换照片立即作废
    model.open(photoB)
    try checkLP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                "switching photo must immediately clear both film and master recipe previews")
    try waitForEditorIdle(model, "open photoB")
    model.scheduleActiveLookPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(!model.filmPreviews.isEmpty, "photoB renders fresh film previews")

    // 8. 内存压力清理
    model.reclaimPreviewCaches(releaseEngine: false)
    try checkLP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                "memory pressure reclaim must clear all film & master recipe previews")
    model.setFilmPreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
    print("PASS: LookPreviewChecks lifecycle/priority/window/cap/errors/memory-pressure")
}

private func checkPixelFidelity(dir: URL, bayerDNG: URL, hdrHEIC: URL, testFilms: [Film]) throws {
    let fLogFilm = testFilms[0] // golden-flog2-look.cube
    let srgbFilm = testFilms[1] // golden-srgb-look.cube
    let bwFilm = testFilms.first { $0.name.localizedCaseInsensitiveContains("T-MAX 100") } ?? srgbFilm

    // --- Case A: SDR RAW + 曝光 + 白平衡 + 旋转 + 局部蒙版 + 强度 60% ---
    do {
        let rawCopy = dir.appendingPathComponent("fidelity-sdr.dng")
        try FileManager.default.copyItem(at: bayerDNG, to: rawCopy)
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("fid-sdr-looks", isDirectory: true),
            editDirectory: dir.appendingPathComponent("fid-sdr-edits", isDirectory: true),
            batchDirectory: dir.appendingPathComponent("fid-sdr-batch", isDirectory: true)
        )
        model.films = [fLogFilm, srgbFilm, bwFilm]
        model.updatePreviewLongEdge(800)
        model.open(rawCopy)
        try waitForEditorIdle(model, "open SDR RAW for pixel fidelity")

        model.settings.exposure = 0.35
        model.settings.whiteBalanceMode = .custom
        model.settings.temperature = 5900
        model.settings.tint = 6
        model.settings.rotateGeometry(clockwise: true)
        model.settings.strength = 0.60
        let radial = LocalMaskComponent(
            id: "comp-1",
            op: .add,
            payload: .radial(LocalMaskRadial(
                center: LocalMaskPoint(x: 0.5, y: 0.5),
                radiusX: 0.35,
                radiusY: 0.35,
                feather: 40
            ))
        )
        var maskAdj = LocalMaskAdjustments()
        maskAdj.exposureEv = 0.45
        model.settings.localMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "layer-1", name: "Center Boost", components: [radial], adjustments: maskAdj)
        ])
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "render adjusted masked SDR RAW")

        let ids = [LookPreviewPlan.neutralFilmItemID, fLogFilm.id, srgbFilm.id, bwFilm.id]
        model.setFilmPreviewCatalog(ids)
        model.setFilmPreviewPanelVisible(true)
        for id in ids { model.setFilmPreviewItemVisible(id, visible: true) }
        waitForLookPreviewsToSettle(model)

        let snapThumbs = Dictionary(uniqueKeysWithValues: ids.compactMap { id in
            model.liveFilmPreview(for: id).map { (id, $0) }
        })
        try checkLP(snapThumbs.count == ids.count, "SDR RAW must render all 4 film previews (got \(snapThumbs.count))")

        // 不同外观（彩色 vs 黑白）缩略图必须明显有区别
        let bwVsColor = try compareThumbnails(snapThumbs[srgbFilm.id]!, snapThumbs[bwFilm.id]!)
        try checkLP(bwVsColor > 3.0, "distinct looks must produce visually distinct thumbnails (mae=\(bwVsColor))")

        // 强度 60% vs 100% 缩略图也应有区别
        let srgb60 = snapThumbs[srgbFilm.id]!
        model.settings.strength = 1.0
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "render strength=100%")
        model.scheduleFilmPreviews(immediate: true)
        waitForLookPreviewsToSettle(model)
        let srgb100 = model.liveFilmPreview(for: srgbFilm.id)!
        let strengthDiff = try compareThumbnails(srgb60, srgb100)
        try checkLP(strengthDiff > 0.5, "strength 60% vs 100% must produce distinct film thumbnails (mae=\(strengthDiff))")

        // 恢复强度 60%，逐个点选胶片并与缩小后的主画面逐像素比对
        model.settings.strength = 0.60
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "restore strength=60%")
        for id in ids {
            model.selectFilm(id)
            try waitForEditorIdle(model, "SDR RAW selectFilm(\(id))")
            let diff = try compareThumbnail(snapThumbs[id]!, toFullPreview: model.result!.image)
            try checkLP(diff.mae < 3.5 && diff.p95 < 10.0,
                        "SDR RAW pixel fidelity mismatch for \(id): mae=\(String(format: "%.2f", diff.mae)), p95=\(String(format: "%.2f", diff.p95)), max=\(String(format: "%.1f", diff.maxChannel))")
            print(String(format: "  [Fidelity SDR RAW] %@ -> MAE=%.2f P95=%.2f Max=%.1f",
                         id.isEmpty ? "Neutral" : URL(fileURLWithPath: id).lastPathComponent, diff.mae, diff.p95, diff.maxChannel))
        }
        model.setFilmPreviewPanelVisible(false)
        model.reclaimPreviewCaches(releaseEngine: true)
        model.queue.sync {}
    }

    // --- Case B: HDR 照片（chart-iso-gainmap.heic）：HDR 模式不生成 SDR 小图；切回 SDR 模式后逐像素相近 ---
    if FileManager.default.isReadableFile(atPath: hdrHEIC.path) {
        let hdrCopy = dir.appendingPathComponent("fidelity-hdr.heic")
        try FileManager.default.copyItem(at: hdrHEIC, to: hdrCopy)
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("fid-hdr-looks", isDirectory: true),
            editDirectory: dir.appendingPathComponent("fid-hdr-edits", isDirectory: true),
            batchDirectory: dir.appendingPathComponent("fid-hdr-batch", isDirectory: true)
        )
        model.films = [fLogFilm, srgbFilm, bwFilm]
        model.updatePreviewLongEdge(800)
        model.open(hdrCopy)
        try waitForEditorIdle(model, "open HDR HEIC")

        let ids = [LookPreviewPlan.neutralFilmItemID, srgbFilm.id, bwFilm.id]
        model.setFilmPreviewCatalog(ids)
        model.setFilmPreviewPanelVisible(true)
        for id in ids { model.setFilmPreviewItemVisible(id, visible: true) }
        waitForLookPreviewsToSettle(model)
        if model.settings.isHDREditing {
            try checkLP(model.currentFilmPreviewKey == nil && model.filmPreviews.isEmpty,
                        "HDR editing mode must not render SDR film previews")
            model.setHDREditing(false)
            try waitForEditorIdle(model, "switch HDR HEIC to SDR editing")
            model.scheduleFilmPreviews(immediate: true)
            waitForLookPreviewsToSettle(model)
        }
        try checkLP(model.filmPreviews.count == ids.count,
                    "HDR photo in SDR mode must render all \(ids.count) film previews (got \(model.filmPreviews.count))")
        let snapThumbs = Dictionary(uniqueKeysWithValues: ids.compactMap { id in
            model.liveFilmPreview(for: id).map { (id, $0) }
        })
        for id in ids {
            model.selectFilm(id)
            try waitForEditorIdle(model, "HDR(SDR) selectFilm(\(id))")
            let diff = try compareThumbnail(snapThumbs[id]!, toFullPreview: model.result!.image)
            try checkLP(diff.mae < 3.5 && diff.p95 < 10.0,
                        "HDR(SDR) pixel fidelity mismatch for \(id): mae=\(String(format: "%.2f", diff.mae)), p95=\(String(format: "%.2f", diff.p95))")
            print(String(format: "  [Fidelity HDR->SDR] %@ -> MAE=%.2f P95=%.2f Max=%.1f",
                         id.isEmpty ? "Neutral" : URL(fileURLWithPath: id).lastPathComponent, diff.mae, diff.p95, diff.maxChannel))
        }
        model.setFilmPreviewPanelVisible(false)
        model.reclaimPreviewCaches(releaseEngine: true)
        model.queue.sync {}
    } else {
        try checkLP(false, "HDR fixture missing at \(hdrHEIC.path)")
    }

    // --- Case C: JPEG 与 TIFF（含曝光与强度 75%）---
    let richCG = makeRichImage(width: 640, height: 480)
    let rasterCases: [(label: String, file: URL, uti: CFString, props: CFDictionary?)] = [
        ("JPEG", dir.appendingPathComponent("fidelity-sample.jpg"), "public.jpeg" as CFString, [kCGImageDestinationLossyCompressionQuality: 0.94] as CFDictionary),
        ("TIFF", dir.appendingPathComponent("fidelity-sample.tif"), "public.tiff" as CFString, nil),
    ]
    for item in rasterCases {
        try writeRaster(image: richCG, to: item.file, uti: item.uti, properties: item.props)
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("fid-\(item.label)-looks", isDirectory: true),
            editDirectory: dir.appendingPathComponent("fid-\(item.label)-edits", isDirectory: true),
            batchDirectory: dir.appendingPathComponent("fid-\(item.label)-batch", isDirectory: true)
        )
        model.films = [fLogFilm, srgbFilm, bwFilm]
        model.updatePreviewLongEdge(800)
        model.open(item.file)
        try waitForEditorIdle(model, "open \(item.label)")
        model.settings.exposure = -0.25
        model.settings.temperature = 6100
        model.settings.strength = 0.75
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "render adjusted \(item.label)")

        let ids = [LookPreviewPlan.neutralFilmItemID, fLogFilm.id, srgbFilm.id, bwFilm.id]
        model.setFilmPreviewCatalog(ids)
        model.setFilmPreviewPanelVisible(true)
        for id in ids { model.setFilmPreviewItemVisible(id, visible: true) }
        waitForLookPreviewsToSettle(model)
        let snapThumbs = Dictionary(uniqueKeysWithValues: ids.compactMap { id in
            model.liveFilmPreview(for: id).map { (id, $0) }
        })
        try checkLP(snapThumbs.count == ids.count, "\(item.label) must render all \(ids.count) film previews")
        for id in ids {
            model.selectFilm(id)
            try waitForEditorIdle(model, "\(item.label) selectFilm(\(id))")
            let diff = try compareThumbnail(snapThumbs[id]!, toFullPreview: model.result!.image)
            try checkLP(diff.mae < 3.5 && diff.p95 < 10.0,
                        "\(item.label) pixel fidelity mismatch for \(id): mae=\(String(format: "%.2f", diff.mae)), p95=\(String(format: "%.2f", diff.p95))")
            print(String(format: "  [Fidelity %@] %@ -> MAE=%.2f P95=%.2f Max=%.1f",
                         item.label, id.isEmpty ? "Neutral" : URL(fileURLWithPath: id).lastPathComponent, diff.mae, diff.p95, diff.maxChannel))
        }
        model.setFilmPreviewPanelVisible(false)
        model.reclaimPreviewCaches(releaseEngine: true)
        model.queue.sync {}
    }
    print("PASS: LookPreviewChecks pixel fidelity (SDR RAW + masks + strength, HDR->SDR, JPEG, TIFF)")
}

private func checkPerformance(dir: URL, bayerDNG: URL, testFilms: [Film]) throws {
    let rawCopy = dir.appendingPathComponent("perf-sample.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: rawCopy)
    let jpgCopy = dir.appendingPathComponent("perf-2400.jpg")
    try writeRaster(
        image: makeRichImage(width: 2400, height: 1600),
        to: jpgCopy,
        uti: "public.jpeg" as CFString,
        properties: [kCGImageDestinationLossyCompressionQuality: 0.92] as CFDictionary
    )

    func measureSample(label: String, photo: URL) throws {
        let model = EditorModel(
            lookDirectory: dir.appendingPathComponent("perf-\(label)-looks", isDirectory: true),
            editDirectory: dir.appendingPathComponent("perf-\(label)-edits", isDirectory: true),
            batchDirectory: dir.appendingPathComponent("perf-\(label)-batch", isDirectory: true)
        )
        model.films = testFilms
        model.updatePreviewLongEdge(1200)
        model.open(photo)
        try waitForEditorIdle(model, "perf open \(label)")

        let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + testFilms.map(\.id)
        let visibleIDs = Array(orderedIDs.prefix(9)) // 3 列 × 3 行可视卡片
        model.setFilmPreviewCatalog(orderedIDs)

        // 测量 1：打开面板到 9 张可见小图全部出图耗时
        let openStart = CFAbsoluteTimeGetCurrent()
        model.setFilmPreviewPanelVisible(true)
        for id in visibleIDs { model.setFilmPreviewItemVisible(id, visible: true) }
        let deadline = Date().addingTimeInterval(30)
        while Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.002))
            if visibleIDs.allSatisfy({ model.liveFilmPreview(for: $0) != nil }) { break }
        }
        let visibleElapsedMs = (CFAbsoluteTimeGetCurrent() - openStart) * 1000.0
        try checkLP(visibleIDs.allSatisfy { model.liveFilmPreview(for: $0) != nil },
                    "perf \(label): all 9 visible thumbnails must complete")
        waitForLookPreviewsToSettle(model)

        // 测量 2：拖滑杆交互刷新延迟（面板关闭 vs 面板打开）
        func measureSliderDragMs(panelOpen: Bool) throws -> [Double] {
            var samples: [Double] = []
            model.setInteracting(true)
            for step in 1...10 {
                let targetEV = Double(step) * 0.12 - 0.6
                let beforeResult = model.result?.storageIdentity
                let t0 = CFAbsoluteTimeGetCurrent()
                model.settings.exposure = targetEV
                if panelOpen {
                    // 模拟 FilmDock.onChange(of: currentFilmPreviewKey) 在拖滑杆期间触发的调度调用
                    model.scheduleFilmPreviews()
                }
                model.schedule()
                let stepDeadline = Date().addingTimeInterval(5)
                while (model.workerActive || model.scheduler.hasPending || model.scheduler.inFlight != nil ||
                       model.result?.storageIdentity === beforeResult) && Date() < stepDeadline {
                    RunLoop.main.run(until: Date().addingTimeInterval(0.001))
                }
                let elapsed = (CFAbsoluteTimeGetCurrent() - t0) * 1000.0
                try checkLP(model.result?.storageIdentity !== beforeResult,
                            "perf \(label): interactive slider frame \(step) must publish without timing out")
                samples.append(elapsed)
            }
            model.setInteracting(false)
            try waitForEditorIdle(model, "perf settle after drag")
            return samples
        }

        // 基线：面板关闭
        model.setFilmPreviewPanelVisible(false)
        model.settings.exposure = 0
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "perf reset closed")
        let closedSamples = try measureSliderDragMs(panelOpen: false)

        // 对比：面板打开（9 张可见）
        model.setFilmPreviewPanelVisible(true)
        for id in visibleIDs { model.setFilmPreviewItemVisible(id, visible: true) }
        model.settings.exposure = 0
        model.schedule(forceExact: true)
        try waitForEditorIdle(model, "perf reset open")
        waitForLookPreviewsToSettle(model)
        let openSamples = try measureSliderDragMs(panelOpen: true)

        let closedMean = closedSamples.reduce(0, +) / Double(closedSamples.count)
        let openMean = openSamples.reduce(0, +) / Double(openSamples.count)
        print(String(format: "  [Perf %@] 9 visible thumbs: %.1f ms | slider drag mean: closed=%.2f ms, open=%.2f ms (delta=%+.2f ms)",
                     label, visibleElapsedMs, closedMean, openMean, openMean - closedMean))

        model.setFilmPreviewPanelVisible(false)
        model.reclaimPreviewCaches(releaseEngine: true)
        model.queue.sync {}
    }

    try measureSample(label: "RAW-DNG", photo: rawCopy)
    try measureSample(label: "JPEG-2400", photo: jpgCopy)
    print("PASS: LookPreviewChecks performance measurements")
}

private func checkStaleRetentionAndFallback(dir: URL, bayerDNG: URL, testFilms: [Film]) throws {
    let photoA = dir.appendingPathComponent("stale-a.dng")
    let photoB = dir.appendingPathComponent("stale-b.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: photoA)
    try FileManager.default.copyItem(at: bayerDNG, to: photoB)
    let removableLUT = dir.appendingPathComponent("removable-look.cube")
    try FileManager.default.copyItem(at: testFilms[0].url, to: removableLUT)

    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("stale-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("stale-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("stale-batch", isDirectory: true)
    )
    model.updatePreviewLongEdge(800)
    let removableFilm = Film(name: "Removable Film", url: removableLUT, managedID: "removable-look-test")
    model.films = [removableFilm, testFilms[0], testFilms[1]]
    let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + model.films.map(\.id)
    let visibleRecipes = [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.takashiYasuiZen.id]

    model.open(photoA)
    try waitForEditorIdle(model, "stale open photoA")
    model.setFilmPreviewCatalog(orderedIDs)
    model.setFilmPreviewPanelVisible(true)
    for id in orderedIDs { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(true)
    for id in visibleRecipes { model.setMasterRecipePreviewItemVisible(id, visible: true) }
    waitForLookPreviewsToSettle(model)

    let oldFilms = Dictionary(uniqueKeysWithValues: orderedIDs.compactMap { id in
        model.liveFilmPreview(for: id).map { (id, $0) }
    })
    let oldRecipes = Dictionary(uniqueKeysWithValues: visibleRecipes.compactMap { id in
        model.liveMasterRecipePreview(for: id).map { (id, $0) }
    })
    try checkLP(oldFilms.count == orderedIDs.count && oldRecipes.count == visibleRecipes.count,
                "initial film & master recipe previews must all populate before parameter tweak")

    // 1. 同一张照片改参数（拖滑杆中暂停渲染）：旧图依然全部显示，待算列表包含全部可见项
    model.setInteracting(true)
    model.settings.exposure = 0.5
    model.settings.strength = 0.65
    for id in orderedIDs {
        try checkLP(model.liveFilmPreview(for: id) === oldFilms[id],
                    "film preview '\(id)' must keep showing old image immediately after parameter change")
    }
    for id in visibleRecipes {
        try checkLP(model.liveMasterRecipePreview(for: id) === oldRecipes[id],
                    "master recipe preview '\(id)' must keep showing old image immediately after parameter change")
    }
    model.scheduleFilmPreviews(immediate: true)
    model.scheduleMasterRecipePreviews(immediate: true)
    for id in orderedIDs {
        try checkLP(model.liveFilmPreview(for: id) === oldFilms[id],
                    "film preview '\(id)' must keep showing old image after syncing updated baseline key")
    }
    for id in visibleRecipes {
        try checkLP(model.liveMasterRecipePreview(for: id) === oldRecipes[id],
                    "master recipe preview '\(id)' must keep showing old image after syncing updated baseline key")
    }
    let pendingFilms = pendingFilmPreviewIDs(model)
    let pendingRecipes = pendingMasterRecipePreviewIDs(model)
    try checkLP(Set(orderedIDs).isSubset(of: Set(pendingFilms)),
                "pending film queue after parameter change must include all visible items")
    try checkLP(Set(visibleRecipes).isSubset(of: Set(pendingRecipes)),
                "pending master recipe queue after parameter change must include all visible items")

    // 2. 放开滑杆并算好后，旧图替换为新图
    model.setInteracting(false)
    try waitForEditorIdle(model, "stale render after exposure change")
    waitForLookPreviewsToSettle(model)
    for id in orderedIDs {
        let updated = model.liveFilmPreview(for: id)
        try checkLP(updated != nil && updated !== oldFilms[id],
                    "film preview '\(id)' must swap to newly rendered image once ready")
    }
    for id in visibleRecipes {
        let updated = model.liveMasterRecipePreview(for: id)
        try checkLP(updated != nil && updated !== oldRecipes[id],
                    "master recipe preview '\(id)' must swap to newly rendered image once ready")
    }

    // 3. 被取消的渲染不算失败：旧图保留且后续重算
    let neutralID = LookPreviewPlan.neutralFilmItemID
    let beforeCancelNeutral = model.liveFilmPreview(for: neutralID)
    let beforeCancelFilm = model.liveFilmPreview(for: testFilms[0].id)
    model.settings.exposure = -0.15
    model.scheduleFilmPreviews(immediate: true)
    model.pauseLookPreviews()
    RunLoop.main.run(until: Date().addingTimeInterval(0.05))
    try checkLP(model.liveFilmPreview(for: neutralID) === beforeCancelNeutral &&
                model.liveFilmPreview(for: testFilms[0].id) === beforeCancelFilm,
                "cancelled re-render must keep showing old film previews instead of falling back to icon")
    try checkLP(pendingFilmPreviewIDs(model).contains(neutralID) &&
                pendingFilmPreviewIDs(model).contains(testFilms[0].id),
                "cancelled re-render must remain pending for subsequent render")
    model.scheduleFilmPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.liveFilmPreview(for: neutralID) != nil &&
                model.liveFilmPreview(for: neutralID) !== beforeCancelNeutral &&
                model.liveFilmPreview(for: testFilms[0].id) != nil &&
                model.liveFilmPreview(for: testFilms[0].id) !== beforeCancelFilm,
                "cancelled film previews must re-render cleanly once resumed")

    // 4. 重算失败：损坏/丢失的项退回图标（返回 nil），其余正常项继续换新
    try FileManager.default.removeItem(at: removableLUT)
    let survivingBeforeFail = model.liveFilmPreview(for: testFilms[0].id)
    model.settings.exposure = -0.35
    model.schedule(forceExact: true)
    try waitForEditorIdle(model, "stale render before failure check")
    model.scheduleFilmPreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.liveFilmPreview(for: removableFilm.id) == nil,
                "failed film re-render must clear stale image and fall back to icon")
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) != nil &&
                model.liveFilmPreview(for: testFilms[0].id) !== survivingBeforeFail,
                "healthy film preview must still refresh after sibling failure")

    // 5. 换照片后两栏小图立刻清空，绝不显示上一张照片
    model.open(photoB)
    for id in orderedIDs {
        try checkLP(model.liveFilmPreview(for: id) == nil,
                    "switching photo must immediately clear film preview '\(id)'")
    }
    for id in visibleRecipes {
        try checkLP(model.liveMasterRecipePreview(for: id) == nil,
                    "switching photo must immediately clear master recipe preview '\(id)'")
    }
    try waitForEditorIdle(model, "stale open photoB")
    model.scheduleMasterRecipePreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    for id in visibleRecipes {
        try checkLP(model.liveMasterRecipePreview(for: id) != nil,
                    "photoB must render fresh master recipe preview '\(id)'")
    }

    // 6. 大师配方重算失败：也必须退回图标不留过时旧图
    model.setFilmPreviewPanelVisible(false)
    model.queue.sync { model.engine = nil }
    try FileManager.default.removeItem(at: photoB)
    model.settings.exposure = -0.55
    model.scheduleMasterRecipePreviews(immediate: true)
    waitForLookPreviewsToSettle(model)
    for id in visibleRecipes {
        try checkLP(model.liveMasterRecipePreview(for: id) == nil,
                    "failed master recipe re-render '\(id)' must clear stale image and fall back to icon")
    }

    model.setFilmPreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
    print("PASS: LookPreviewChecks stale-retention, replacement, failure-fallback, and photo-switch clear")
}

private func checkExportResumeAndWindowClose(dir: URL, bayerDNG: URL, testFilms: [Film]) throws {
    let photo = dir.appendingPathComponent("export-window.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: photo)
    let model = EditorModel(lookDirectory: dir.appendingPathComponent("ew-looks", isDirectory: true),
                            editDirectory: dir.appendingPathComponent("ew-edits", isDirectory: true),
                            batchDirectory: dir.appendingPathComponent("ew-batch", isDirectory: true))
    model.updatePreviewLongEdge(800)
    model.films = [testFilms[0], testFilms[1]]
    let ids = [LookPreviewPlan.neutralFilmItemID, testFilms[0].id, testFilms[1].id]
    let recipeID = MasterRecipe.hamadaDaylightV2.id
    model.open(photo)
    try waitForEditorIdle(model, "export/window open")
    model.setFilmPreviewCatalog(ids)
    model.setFilmPreviewPanelVisible(true)
    for id in ids { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(true)
    model.setMasterRecipePreviewItemVisible(recipeID, visible: true)
    waitForLookPreviewsToSettle(model)

    // 1. 刚改完参数立即导出：exporting=true 暂停小图，exporting=false 自动续算无需滚动
    let beforeExport = Dictionary(uniqueKeysWithValues: ids.compactMap { id in model.liveFilmPreview(for: id).map { (id, $0) } })
    try checkLP(beforeExport.count == ids.count && model.liveMasterRecipePreview(for: recipeID) != nil,
                "previews must populate before export test")
    model.settings.exposure = 0.45
    model.scheduleFilmPreviews()
    model.exporting = true
    try checkLP(model.lookPreviewDebounce == nil, "exporting=true must pause look preview debounce immediately")
    RunLoop.main.run(until: Date().addingTimeInterval(0.05))
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) === beforeExport[testFilms[0].id],
                "exporting=true must keep old preview without finishing new render")
    model.exporting = false
    waitForLookPreviewsToSettle(model)
    for id in ids {
        let updated = model.liveFilmPreview(for: id)
        try checkLP(updated != nil && updated !== beforeExport[id],
                    "exporting=false must automatically resume and update film preview '\(id)'")
    }

    // 2. 关掉主窗口清掉两栏小图，重开窗口后照常算出来
    model.setFilmPreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(false)
    model.handleMainWindowDisappear()
    try checkLP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty && model.lookPreviewCache.totalCount == 0,
                "closing main window must clear all look previews")
    model.setFilmPreviewPanelVisible(true)
    for id in ids { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(true)
    model.setMasterRecipePreviewItemVisible(recipeID, visible: true)
    waitForLookPreviewsToSettle(model)
    try checkLP(model.liveFilmPreview(for: testFilms[0].id) != nil && model.liveMasterRecipePreview(for: recipeID) != nil,
                "reopening main window must render fresh film and master recipe previews")
    model.setFilmPreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
    print("PASS: LookPreviewChecks export pause/resume and window-close clear/reopen")
}

func runLookPreviewChecks(root: URL, rootDir: URL, bayerDNG: URL, hdrHEIC: URL) throws {
    let dir = root.appendingPathComponent("film-look-previews", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

    let testFilms = loadTestFilms(rootDir: rootDir)
    try checkLP(testFilms.count >= 20, "expected >= 20 bundled/fixture LUTs, got \(testFilms.count)")

    try checkLifecyclePriorityCapAndErrors(dir: dir, bayerDNG: bayerDNG, testFilms: testFilms)
    try checkStaleRetentionAndFallback(dir: dir, bayerDNG: bayerDNG, testFilms: testFilms)
    try checkExportResumeAndWindowClose(dir: dir, bayerDNG: bayerDNG, testFilms: testFilms)
    try checkPixelFidelity(dir: dir, bayerDNG: bayerDNG, hdrHEIC: hdrHEIC, testFilms: testFilms)
    try checkPerformance(dir: dir, bayerDNG: bayerDNG, testFilms: testFilms)
}
