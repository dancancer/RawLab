import RawLabKit
import Foundation
import Observation
import UIKit

private func checkILP(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    guard condition() else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }
}

private func settleILP(_ seconds: TimeInterval = 0.02) {
    RunLoop.main.run(until: Date().addingTimeInterval(seconds))
}

private func waitLookPreviewsSettled(_ model: RawEditorViewModel, timeout: TimeInterval = 25) {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        settleILP(0.01)
        let pendingFilm = model.lookPreviewCache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: model.filmPreviewsActive,
            orderedFilmIDs: model.orderedFilmPreviewIDs,
            visibleFilmIDs: model.visibleFilmPreviewIDs,
            isFilmEligible: { model.isFilmPreviewEligible($0) }
        )
        let pendingRecipe = model.lookPreviewCache.pendingIDs(
            for: .masterRecipe,
            masterPanelVisible: model.masterRecipePreviewsActive,
            visibleMasterRecipeIDs: model.visibleMasterRecipePreviewIDs,
            filmPanelVisible: false
        )
        if !model.lookPreviewRunning && model.lookPreviewDebounce == nil &&
           pendingFilm.isEmpty && pendingRecipe.isEmpty && !model.isBusy && !model.previewRendering {
            break
        }
    }
}

private func makeIsolatedDefaults(_ tag: String) throws -> (suiteName: String, defaults: UserDefaults) {
    let suiteName = "rl.\(tag).\(UUID().uuidString.prefix(8))"
    guard let defaults = UserDefaults(suiteName: suiteName) else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 4, userInfo: [NSLocalizedDescriptionKey: "UserDefaults(suiteName: \(suiteName)) returned nil"])
    }
    defaults.removePersistentDomain(forName: suiteName)
    return (suiteName, defaults)
}

private func makeRichTestJPEG(at url: URL, width: Int = 96, height: Int = 64) throws {
    let image = UIGraphicsImageRenderer(size: CGSize(width: width, height: height)).image { ctx in
        UIColor(red: 0.18, green: 0.42, blue: 0.72, alpha: 1).setFill()
        ctx.fill(CGRect(x: 0, y: 0, width: width / 2, height: height))
        UIColor(red: 0.82, green: 0.36, blue: 0.24, alpha: 1).setFill()
        ctx.fill(CGRect(x: width / 2, y: 0, width: width / 2, height: height))
        UIColor(red: 0.25, green: 0.74, blue: 0.40, alpha: 1).setFill()
        ctx.fill(CGRect(x: width / 4, y: height / 4, width: width / 2, height: height / 2))
    }
    try image.jpegData(compressionQuality: 0.95)!.write(to: url)
}

private func loadBundledLUTReferences(rootDir: URL, limit: Int = 18) -> ([LUTOption], [String: LUTReference]) {
    let bundledDir = rootDir.appendingPathComponent("Shared/BundledLooks", isDirectory: true)
    guard let files = try? FileManager.default.contentsOfDirectory(at: bundledDir, includingPropertiesForKeys: nil) else {
        return ([], [:])
    }
    let cubes = files
        .filter { $0.pathExtension.lowercased() == "cube" }
        .sorted { $0.lastPathComponent < $1.lastPathComponent }
        .prefix(limit)
    var options: [LUTOption] = []
    var map: [String: LUTReference] = [:]
    for url in cubes {
        let id = url.deletingPathExtension().lastPathComponent
        options.append(LUTOption(id: id, name: id))
        map[id] = LUTReference(id: id, name: id, sourceURL: url, isCustom: false)
    }
    return (options, map)
}

private func meanAbsPixelDiff(_ a: UIImage, _ b: UIImage) throws -> Double {
    guard let cgA = a.cgImage, let cgB = b.cgImage else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "missing CGImage"])
    }
    try checkILP(cgA.width == cgB.width && cgA.height == cgB.height,
                 "thumbnail dimensions mismatch: \(cgA.width)x\(cgA.height) vs \(cgB.width)x\(cgB.height)")
    let w = cgA.width, h = cgA.height
    let bytesPerRow = w * 4
    var bufA = [UInt8](repeating: 0, count: h * bytesPerRow)
    var bufB = [UInt8](repeating: 0, count: h * bytesPerRow)
    let cs = CGColorSpaceCreateDeviceRGB()
    let info = CGImageAlphaInfo.premultipliedLast.rawValue
    guard let ctxA = CGContext(data: &bufA, width: w, height: h, bitsPerComponent: 8, bytesPerRow: bytesPerRow, space: cs, bitmapInfo: info),
          let ctxB = CGContext(data: &bufB, width: w, height: h, bitsPerComponent: 8, bytesPerRow: bytesPerRow, space: cs, bitmapInfo: info) else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 3, userInfo: [NSLocalizedDescriptionKey: "CGContext creation failed"])
    }
    ctxA.draw(cgA, in: CGRect(x: 0, y: 0, width: w, height: h))
    ctxB.draw(cgB, in: CGRect(x: 0, y: 0, width: w, height: h))
    var total = 0.0
    let count = w * h * 3
    for i in 0..<(w * h) {
        let base = i * 4
        total += abs(Double(bufA[base]) - Double(bufB[base]))
        total += abs(Double(bufA[base + 1]) - Double(bufB[base + 1]))
        total += abs(Double(bufA[base + 2]) - Double(bufB[base + 2]))
    }
    return total / Double(max(1, count))
}

private func makeRasterModel(directory: URL, imageURL: URL, defaults: UserDefaults,
                             options: [LUTOption], map: [String: LUTReference]) throws -> RawEditorViewModel {
    let model = RawEditorViewModel(
        editPersistence: try EditPersistence(directory: directory.appendingPathComponent(UUID().uuidString)),
        lookLivePreviewsDefaults: defaults
    )
    model.hasImage = true
    model.sourceKind = .raster
    model.sourceFile = .externallyManaged(imageURL)
    let buffer = try model.processor.loadRasterBuffer(url: imageURL).buffer
    model.draftBuffer = buffer
    model.draftPreviewBuffer = buffer
    model.availableLUTs = options
    model.lutMap = map
    return model
}

private func checkFilmWindowPixelParityAndInvalidation(directory: URL, rootDir: URL, imageURL: URL) throws {
    let (suite, defaults) = try makeIsolatedDefaults("film")
    defer { defaults.removePersistentDomain(forName: suite) }

    var (options, map) = loadBundledLUTReferences(rootDir: rootDir, limit: 16)
    try checkILP(options.count >= 12, "expected >= 12 bundled LUTs, got \(options.count)")

    // 模拟一个用户导入外观 + 一个文件缺失的坏外观
    let customURL = directory.appendingPathComponent("custom-look.cube")
    try FileManager.default.copyItem(at: map[options[0].id]!.sourceURL, to: customURL)
    let customID = "custom-imported-look"
    options.insert(LUTOption(id: customID, name: "Custom Look"), at: 0)
    map[customID] = LUTReference(id: customID, name: "Custom Look", sourceURL: customURL, isCustom: true)

    let brokenID = "custom-missing-look"
    options.insert(LUTOption(id: brokenID, name: "Broken Look"), at: 1)
    map[brokenID] = LUTReference(id: brokenID, name: "Broken Look",
                                 sourceURL: directory.appendingPathComponent("does-not-exist.cube"), isCustom: true)

    let model = try makeRasterModel(directory: directory, imageURL: imageURL, defaults: defaults,
                                    options: options, map: map)
    let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + options.map(\.id)

    // 1. 仅渲染可视区与前后邻近项，窗口外不渲染；滚动后跟随渲染
    model.setFilmPreviewCatalog(orderedIDs, settings: .default)
    model.setFilmPreviewPanelVisible(true, settings: .default)
    let initialVisible = Array(orderedIDs.prefix(3)) // neutral, customID, brokenID
    for id in initialVisible { model.setFilmPreviewItemVisible(id, visible: true) }
    waitLookPreviewsSettled(model)

    try checkILP(model.liveFilmPreview(for: LookPreviewPlan.neutralFilmItemID, settings: .default) != nil,
                 "neutral film must render live preview")
    try checkILP(model.liveFilmPreview(for: customID, settings: .default) != nil,
                 "custom imported film must render live preview")
    try checkILP(model.liveFilmPreview(for: brokenID, settings: .default) == nil &&
                 model.lookPreviewCache.hasFailed(LookPreviewItemID(domain: .film, itemID: brokenID)) &&
                 model.statusMessage == nil,
                 "missing LUT must fail silently to icon without setting statusMessage")

    let farID = orderedIDs.last!
    try checkILP(model.liveFilmPreview(for: farID, settings: .default) == nil,
                 "far off-screen film '\(farID)' must not be rendered")

    // 横向滑动到列表尾部
    for id in initialVisible { model.setFilmPreviewItemVisible(id, visible: false) }
    let tailVisible = Array(orderedIDs.suffix(2))
    for id in tailVisible { model.setFilmPreviewItemVisible(id, visible: true) }
    waitLookPreviewsSettled(model)
    for id in tailVisible {
        try checkILP(model.liveFilmPreview(for: id, settings: .default) != nil,
                     "scrolled-in film '\(id)' must render live preview")
    }

    // 2. 同一张照片改参数时旧小图不闪烁回图标，算好后替换为新像素
    let sampleID = tailVisible[0]
    guard let beforeEditImage = model.liveFilmPreview(for: sampleID, settings: .default) else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 10, userInfo: [NSLocalizedDescriptionKey: "missing beforeEditImage for \(sampleID)"])
    }
    var edited = RawSettings.default
    edited.exposure = 1.25
    edited.lutStrength = 0.55
    var maskLayer = LocalMaskLayer(
        id: "m1", name: "Mask 1",
        components: [LocalMaskComponent(id: "g1", payload: .linear(LocalMaskLinear()))]
    )
    maskLayer.adjustments.exposureEv = -0.6
    edited.localMaskSettings = LocalMaskStackSettings(layers: [maskLayer])

    model.isBusy = true
    model.scheduleFilmPreviews(for: edited, immediate: true)
    let staleDuringEdit = model.liveFilmPreview(for: sampleID, settings: edited)
    try checkILP(staleDuringEdit === beforeEditImage,
                 "editing same photo must keep old film thumbnail visible until new render completes")
    model.isBusy = false
    waitLookPreviewsSettled(model)
    guard let afterEditImage = model.liveFilmPreview(for: sampleID, settings: edited) else {
        let failed = model.lookPreviewCache.hasFailed(LookPreviewItemID(domain: .film, itemID: sampleID))
        throw NSError(domain: "IOSLookPreviewChecks", code: 11, userInfo: [NSLocalizedDescriptionKey: "missing afterEditImage for \(sampleID) (failed=\(failed), count=\(model.filmPreviews.count))"])
    }
    try checkILP(afterEditImage !== beforeEditImage,
                 "completed film thumbnail must replace stale image")

    // 3. 小图与点选后的画面逐像素一致（含非 100% 强度、蒙版、JPEG）
    var appliedSettings = edited
    appliedSettings.lutID = sampleID
    let expectedBuf = try model.processor.processBuffer(
        buffer: model.draftBuffer!,
        settings: appliedSettings,
        previewLongEdge: CGFloat(LookPreviewPlan.thumbnailLongEdge),
        lutURL: model.lutURL(for: appliedSettings),
        interactive: true,
        viewportPreview: true
    )
    guard let expectedImage = model.processor.makeUIImage(from: expectedBuf, orientation: .up) else {
        throw NSError(domain: "IOSLookPreviewChecks", code: 12, userInfo: [NSLocalizedDescriptionKey: "missing expectedImage"])
    }
    let diff = try meanAbsPixelDiff(afterEditImage, expectedImage)
    try checkILP(diff < 2.0, "film thumbnail must match selected look render (mean diff \(diff))")

    // 4. HDR 编辑不算小图；HDR 照片切回 SDR 编辑时正常出图
    model.sourceIsHDR = true
    var hdrSettings = edited
    hdrSettings.hdr = HDRSettings()
    try checkILP(model.filmPreviewKey(for: hdrSettings) == nil &&
                 model.masterRecipePreviewKey(for: hdrSettings) == nil,
                 "HDR editing must disable look preview keys")
    model.scheduleFilmPreviews(for: hdrSettings, immediate: true)
    try checkILP(model.filmPreviews.isEmpty, "switching into HDR editing must clear film previews")

    var backToSDR = edited
    backToSDR.hdr = nil
    model.scheduleFilmPreviews(for: backToSDR, immediate: true)
    waitLookPreviewsSettled(model)
    try checkILP(model.liveFilmPreview(for: sampleID, settings: backToSDR) != nil,
                 "HDR photo converted to SDR editing must render film preview")

    // 5. 外观改名/删除失效与换照片立即清空
    model.setFilmPreviewItemVisible(customID, visible: true)
    waitLookPreviewsSettled(model)
    try checkILP(model.liveFilmPreview(for: customID, settings: backToSDR) != nil,
                 "expected custom film preview before invalidation")
    model.lutMap.removeValue(forKey: customID)
    model.invalidateFilmPreviews(forLookIDs: [customID])
    try checkILP(model.liveFilmPreview(for: customID, settings: backToSDR) == nil,
                 "deleted look must immediately lose its cached thumbnail")

    model.sourceRevision = UUID()
    try checkILP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                 "switching photo must immediately clear all look previews")
    print("PASS: iOS film window, custom looks, failure fallback, stale preservation, pixel parity, HDR->SDR, invalidation")
}

private func checkSwitchAndPriority(directory: URL, rootDir: URL, imageURL: URL) throws {
    let (suite, defaults) = try makeIsolatedDefaults("sw")
    defer { defaults.removePersistentDomain(forName: suite) }

    // 空设置与写坏设置均默认打开
    try checkILP(RawEditorViewModel.loadLookLivePreviewsEnabled(from: defaults),
                 "missing looks.livePreviews must default to true")
    for bad in ["invalid", 0, 42, ["bad"], Data([0xDE, 0xAD])] as [Any] {
        defaults.set(bad, forKey: RawEditorViewModel.lookLivePreviewsPreferenceKey)
        try checkILP(RawEditorViewModel.loadLookLivePreviewsEnabled(from: defaults),
                     "corrupted looks.livePreviews (\(bad)) must default to true")
    }
    defaults.removeObject(forKey: RawEditorViewModel.lookLivePreviewsPreferenceKey)

    // 未打开照片时也可切换，新实例记住关闭状态
    let emptyModel = RawEditorViewModel(
        editPersistence: try EditPersistence(directory: directory.appendingPathComponent(UUID().uuidString)),
        lookLivePreviewsDefaults: defaults
    )
    try checkILP(!emptyModel.hasImage && emptyModel.lookLivePreviewsEnabled,
                 "fresh model without photo must default live previews on")
    emptyModel.setLookLivePreviewsEnabled(false)
    try checkILP(!emptyModel.lookLivePreviewsEnabled, "toggle must work with no photo loaded")

    let (options, map) = loadBundledLUTReferences(rootDir: rootDir, limit: 8)
    let model = try makeRasterModel(directory: directory, imageURL: imageURL, defaults: defaults,
                                    options: options, map: map)
    try checkILP(!model.lookLivePreviewsEnabled,
                 "new RawEditorViewModel sharing UserDefaults must remember off state")

    let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + options.map(\.id)
    let visibleFilms = Array(orderedIDs.prefix(3))
    let visibleRecipes = [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.takashiYasuiZen.id]
    model.setFilmPreviewCatalog(orderedIDs, settings: .default)
    model.setFilmPreviewPanelVisible(true, settings: .default)
    for id in visibleFilms { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(true, settings: .default)
    for id in visibleRecipes { model.setMasterRecipePreviewItemVisible(id, visible: true) }
    settleILP(0.08)
    try checkILP(model.lookPreviewRenderLaunchCount == 0 &&
                 model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                 "off switch must prevent all thumbnail launches")

    // 打开后立即为可见项出图，且不产生撤销记录或改动设置
    let histBefore = model.adjustmentHistoryRevision
    let undoBefore = model.canUndoAdjustment
    let settingsBefore = model.currentPreviewSettings
    model.setLookLivePreviewsEnabled(true)
    try checkILP(model.adjustmentHistoryRevision == histBefore &&
                 model.canUndoAdjustment == undoBefore &&
                 model.currentPreviewSettings == settingsBefore,
                 "toggling switch must not add undo history or mutate settings")
    waitLookPreviewsSettled(model)
    for id in visibleFilms {
        try checkILP(model.liveFilmPreview(for: id, settings: .default) != nil,
                     "re-enabling switch must render visible film '\(id)' without scrolling")
    }
    for id in visibleRecipes {
        try checkILP(model.liveMasterRecipePreview(for: id, settings: .default) != nil,
                     "re-enabling switch must render visible master recipe '\(id)'")
    }

    // 关掉后立即清掉两份缓存，改参数/换照片/滚动/前后台/重开面板均不触发计算
    model.setLookLivePreviewsEnabled(false)
    try checkILP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty &&
                 model.lookPreviewDebounce == nil,
                 "turning switch off must immediately clear both caches and cancel debounce")
    let launchesWhenOff = model.lookPreviewRenderLaunchCount
    var tweaked = RawSettings.default; tweaked.exposure = 0.4
    model.scheduleFilmPreviews(for: tweaked, immediate: true)
    model.scheduleMasterRecipePreviews(for: tweaked, immediate: true)
    model.setFilmPreviewItemVisible(orderedIDs[4], visible: true)
    model.setLookPreviewAppActive(false)
    model.setLookPreviewAppActive(true)
    model.setFilmPreviewPanelVisible(false, settings: tweaked)
    model.setFilmPreviewPanelVisible(true, settings: tweaked)
    for id in visibleFilms { model.setFilmPreviewItemVisible(id, visible: true) }
    model.sourceRevision = UUID()
    settleILP(0.15)
    try checkILP(model.lookPreviewRenderLaunchCount == launchesWhenOff &&
                 model.lookPreviewDebounce == nil &&
                 model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                 "while switch is off, render launches must remain 0")

    // 正在算的时候关掉：那一张算完不会出现，也不启动下一张
    model.setLookLivePreviewsEnabled(true)
    try checkILP(model.lookPreviewRunning, "expected in-flight render immediately after enabling switch")
    let launchesAtOff = model.lookPreviewRenderLaunchCount
    model.setLookLivePreviewsEnabled(false)
    let deadline = Date().addingTimeInterval(10)
    while model.lookPreviewRunning && Date() < deadline { settleILP(0.005) }
    settleILP(0.05)
    try checkILP(!model.lookPreviewRunning &&
                 model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty &&
                 model.lookPreviewRenderLaunchCount == launchesAtOff,
                 "turning switch off during in-flight render must discard completion")

    // 导出（isBusy）和拖动滑杆期间让路，结束后自动恢复；后台暂停，前台恢复
    model.isBusy = true
    model.setLookLivePreviewsEnabled(true)
    try checkILP(model.lookLivePreviewsEnabled && model.filmPreviews.isEmpty,
                 "toggle must succeed while exporting and defer render until idle")
    model.setLookPreviewInteracting(true)
    model.isBusy = false
    settleILP(0.05)
    try checkILP(model.filmPreviews.isEmpty, "slider interaction must hold off look previews")
    model.setLookPreviewAppActive(false)
    model.setLookPreviewInteracting(false)
    settleILP(0.05)
    try checkILP(model.filmPreviews.isEmpty, "background state must hold off look previews")
    model.setLookPreviewAppActive(true)
    waitLookPreviewsSettled(model)
    try checkILP(model.liveFilmPreview(for: visibleFilms[0], settings: tweaked) != nil &&
                 model.liveMasterRecipePreview(for: visibleRecipes[0], settings: tweaked) != nil,
                 "returning to foreground after export & interaction must resume look previews")

    // 内存警告立即清空
    NotificationCenter.default.post(name: UIApplication.didReceiveMemoryWarningNotification, object: nil)
    settleILP(0.02)
    try checkILP(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty,
                 "memory warning must immediately clear all look previews")
    print("PASS: iOS live preview switch, persistence, in-flight off, priority yield, and memory warning")
}

func runIOSLookPreviewChecks(directory: URL, rootDir: URL) throws {
    let dir = directory.appendingPathComponent("ios-look-previews", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let imageURL = dir.appendingPathComponent("look-preview-source.jpg")
    try makeRichTestJPEG(at: imageURL)
    try checkFilmWindowPixelParityAndInvalidation(directory: dir, rootDir: rootDir, imageURL: imageURL)
    try checkSwitchAndPriority(directory: dir, rootDir: rootDir, imageURL: imageURL)
}
