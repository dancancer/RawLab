import AppKit
import Foundation
import RawLabKit
import RawLabNative

private func checkLPS(_ condition: @autoclosure () -> Bool, _ message: String) throws {
    guard condition() else {
        throw NSError(domain: "LookPreviewSwitchChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
    }
}

private func waitEditorIdleForSwitch(_ model: EditorModel, _ label: String, timeout: TimeInterval = 30) throws {
    let deadline = Date().addingTimeInterval(timeout)
    while (model.busy || model.importing || model.result == nil) && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
    }
    try checkLPS(!model.busy && !model.importing && model.error == nil && model.result != nil,
                 "\(label): busy=\(model.busy) error=\(String(describing: model.error)) result=\(model.result != nil)")
}

private func waitSwitchPreviewsSettled(_ model: EditorModel, timeout: TimeInterval = 30) {
    let deadline = Date().addingTimeInterval(timeout)
    while Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        let pendingFilm = model.lookPreviewCache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: model.filmPreviewPanelVisible && model.lookPreviewInspectorVisible && model.lookLivePreviewsEnabled,
            orderedFilmIDs: model.orderedFilmPreviewIDs,
            visibleFilmIDs: model.visibleFilmPreviewIDs,
            isFilmEligible: { model.isFilmPreviewEligible($0) }
        )
        let pendingRecipe = model.lookPreviewCache.pendingIDs(
            for: .masterRecipe,
            masterPanelVisible: model.masterRecipePreviewPanelVisible && model.lookPreviewInspectorVisible && model.lookLivePreviewsEnabled,
            visibleMasterRecipeIDs: model.visibleMasterRecipePreviewIDs,
            filmPanelVisible: false
        )
        if !model.lookPreviewRunning && model.lookPreviewDebounce == nil &&
           pendingFilm.isEmpty && pendingRecipe.isEmpty && !model.busy {
            break
        }
    }
}

private func loadSwitchTestFilms(rootDir: URL) -> [Film] {
    let bundledDir = rootDir.appendingPathComponent("Shared/BundledLooks", isDirectory: true)
    guard let files = try? FileManager.default.contentsOfDirectory(at: bundledDir, includingPropertiesForKeys: nil) else {
        return []
    }
    return files
        .filter { $0.pathExtension == "cube" }
        .sorted { $0.lastPathComponent < $1.lastPathComponent }
        .prefix(8)
        .map { url in
            let name = BundledLook.file(url.lastPathComponent)?.name ?? url.deletingPathExtension().lastPathComponent
            return Film(name: name, url: url)
        }
}

private func makeIsolatedDefaults(_ tag: String) -> (suiteName: String, defaults: UserDefaults) {
    let suiteName = "rawlab.test.look-live-previews.\(tag).\(UUID().uuidString)"
    let defaults = UserDefaults(suiteName: suiteName)!
    defaults.removePersistentDomain(forName: suiteName)
    return (suiteName, defaults)
}

private func checkSwitchPersistenceAndFallback(dir: URL, photo: URL, films: [Film]) throws {
    let (suiteName, defaults) = makeIsolatedDefaults("persist")
    defer { defaults.removePersistentDomain(forName: suiteName) }

    // 空设置默认打开
    try checkLPS(EditorModel.loadLookLivePreviewsEnabled(from: defaults),
                 "missing looks.livePreviews preference must default to true")

    // 写坏的设置（字符串、整数、数组、二进制）均回退为打开
    let corruptedValues: [Any] = ["invalid", 0, 42, ["bad"], Data([0xDE, 0xAD])]
    for bad in corruptedValues {
        defaults.set(bad, forKey: EditorModel.lookLivePreviewsPreferenceKey)
        try checkLPS(EditorModel.loadLookLivePreviewsEnabled(from: defaults),
                     "corrupted looks.livePreviews value (\(bad)) must default to true")
    }
    defaults.removeObject(forKey: EditorModel.lookLivePreviewsPreferenceKey)

    // 没打开照片时也能切换并持久化
    let model1 = EditorModel(
        lookDirectory: dir.appendingPathComponent("p1-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("p1-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("p1-batch", isDirectory: true),
        lookLivePreviewsDefaults: defaults
    )
    try checkLPS(model1.file == nil && model1.lookLivePreviewsEnabled,
                 "fresh model with empty defaults must start with live previews enabled")
    model1.setLookLivePreviewsEnabled(false)
    try checkLPS(!model1.lookLivePreviewsEnabled,
                 "toggle must work even before any photo is opened")

    // 用同一份设置新建模型，关闭状态仍然保留且不渲染小图
    let model2 = EditorModel(
        lookDirectory: dir.appendingPathComponent("p2-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("p2-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("p2-batch", isDirectory: true),
        lookLivePreviewsDefaults: defaults
    )
    try checkLPS(!model2.lookLivePreviewsEnabled,
                 "new EditorModel sharing UserDefaults must remember off state")
    model2.films = films
    model2.updatePreviewLongEdge(800)
    model2.open(photo)
    try waitEditorIdleForSwitch(model2, "persist open model2")
    let ids = [LookPreviewPlan.neutralFilmItemID] + films.prefix(3).map(\.id)
    model2.setFilmPreviewCatalog(ids)
    model2.setFilmPreviewPanelVisible(true)
    for id in ids { model2.setFilmPreviewItemVisible(id, visible: true) }
    model2.setMasterRecipePreviewPanelVisible(true)
    model2.setMasterRecipePreviewItemVisible(MasterRecipe.hamadaDaylightV2.id, visible: true)
    RunLoop.main.run(until: Date().addingTimeInterval(0.08))
    try checkLPS(model2.lookPreviewRenderLaunchCount == 0 &&
                 model2.filmPreviews.isEmpty &&
                 model2.masterRecipePreviews.isEmpty,
                 "restored off state must not render any previews on new model")

    // 重新打开后，另一份通过 configureLookLivePreviewsDefaults 挂载的模型也能读到打开状态
    model2.setLookLivePreviewsEnabled(true)
    let model3 = EditorModel(
        lookDirectory: dir.appendingPathComponent("p3-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("p3-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("p3-batch", isDirectory: true)
    )
    model3.configureLookLivePreviewsDefaults(defaults)
    try checkLPS(model3.lookLivePreviewsEnabled,
                 "re-enabling live previews must persist true for subsequent models")

    model2.setFilmPreviewPanelVisible(false)
    model2.setMasterRecipePreviewPanelVisible(false)
    model2.reclaimPreviewCaches(releaseEngine: true)
    model2.queue.sync {}
    print("PASS: LookPreviewSwitchChecks persistence, empty/corrupted defaults, and no-photo toggle")
}

private func checkSwitchOffInFlightReopenAndNoHistory(dir: URL, bayerDNG: URL, films: [Film]) throws {
    let (suiteName, defaults) = makeIsolatedDefaults("behavior")
    defer { defaults.removePersistentDomain(forName: suiteName) }

    let photoA = dir.appendingPathComponent("sw-a.dng")
    let photoB = dir.appendingPathComponent("sw-b.dng")
    try FileManager.default.copyItem(at: bayerDNG, to: photoA)
    try FileManager.default.copyItem(at: bayerDNG, to: photoB)

    let model = EditorModel(
        lookDirectory: dir.appendingPathComponent("b-looks", isDirectory: true),
        editDirectory: dir.appendingPathComponent("b-edits", isDirectory: true),
        batchDirectory: dir.appendingPathComponent("b-batch", isDirectory: true),
        lookLivePreviewsDefaults: defaults
    )
    model.films = films
    model.updatePreviewLongEdge(800)
    model.open(photoA)
    try waitEditorIdleForSwitch(model, "switch open photoA")

    let orderedIDs = [LookPreviewPlan.neutralFilmItemID] + films.map(\.id)
    let visibleFilms = Array(orderedIDs.prefix(4))
    let visibleRecipes = [MasterRecipe.hamadaDaylightV2.id, MasterRecipe.takashiYasuiZen.id]
    model.setFilmPreviewCatalog(orderedIDs)
    model.setFilmPreviewPanelVisible(true)
    for id in visibleFilms { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(true)
    for id in visibleRecipes { model.setMasterRecipePreviewItemVisible(id, visible: true) }
    waitSwitchPreviewsSettled(model)

    try checkLPS(visibleFilms.allSatisfy { model.liveFilmPreview(for: $0) != nil } &&
                 visibleRecipes.allSatisfy { model.liveMasterRecipePreview(for: $0) != nil },
                 "both docks must render live previews when switch is on")

    // 5. 切换开关不产生撤销步骤，不把照片标成已修改，不改设置与编辑版本
    let dirtyBefore = model.dirty
    let canUndoBefore = model.canUndoAdjustment
    let historyRevBefore = model.adjustmentHistoryRevision
    let settingsBefore = model.settings
    let editRevBefore = model.editRevision

    // 1. 关掉后两栏小图立刻清空；改参数、换照片、滚动、切走再切回、重开面板计算次数保持 0 且不留计时器
    model.setLookLivePreviewsEnabled(false)
    try checkLPS(model.filmPreviews.isEmpty && model.masterRecipePreviews.isEmpty &&
                 model.lookPreviewDebounce == nil,
                 "turning switch off must immediately clear both preview domains and cancel debounce")
    try checkLPS(model.dirty == dirtyBefore &&
                 model.canUndoAdjustment == canUndoBefore &&
                 model.adjustmentHistoryRevision == historyRevBefore &&
                 model.settings == settingsBefore &&
                 model.editRevision == editRevBefore,
                 "turning switch off must not mark photo dirty, change settings, or add undo history")

    let launchesWhenOff = model.lookPreviewRenderLaunchCount
    model.settings.exposure = 0.45
    model.schedule(forceExact: true)
    try waitEditorIdleForSwitch(model, "switch off exposure tweak")
    model.scheduleFilmPreviews()
    model.scheduleMasterRecipePreviews()
    model.setFilmPreviewItemVisible(orderedIDs[4], visible: true)
    model.setFilmPreviewItemVisible(orderedIDs[5], visible: true)
    model.setMasterRecipePreviewItemVisible(MasterRecipe.takahiroSakaiBlue.id, visible: true)
    model.setLookPreviewAppActive(false)
    model.setLookPreviewAppActive(true)
    model.setLookPreviewInspectorVisible(false)
    model.setLookPreviewInspectorVisible(true)
    model.setFilmPreviewPanelVisible(false)
    model.setFilmPreviewPanelVisible(true)
    for id in visibleFilms { model.setFilmPreviewItemVisible(id, visible: true) }
    model.setMasterRecipePreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(true)
    for id in visibleRecipes { model.setMasterRecipePreviewItemVisible(id, visible: true) }
    model.open(photoB)
    try waitEditorIdleForSwitch(model, "switch off photoB")
    RunLoop.main.run(until: Date().addingTimeInterval(0.25))

    try checkLPS(model.lookPreviewRenderLaunchCount == launchesWhenOff &&
                 model.lookPreviewDebounce == nil &&
                 model.filmPreviews.isEmpty &&
                 model.masterRecipePreviews.isEmpty,
                 "while switch is off, render launches must remain 0 (delta=\(model.lookPreviewRenderLaunchCount - launchesWhenOff))")

    // 3. 重新打开：无需滚动或重开面板，两栏可见卡片立刻出图；且不污染撤销与已修改状态
    let dirtyBeforeOn = model.dirty
    let canUndoBeforeOn = model.canUndoAdjustment
    let historyRevBeforeOn = model.adjustmentHistoryRevision
    let editRevBeforeOn = model.editRevision
    model.setLookLivePreviewsEnabled(true)
    try checkLPS(model.dirty == dirtyBeforeOn &&
                 model.canUndoAdjustment == canUndoBeforeOn &&
                 model.adjustmentHistoryRevision == historyRevBeforeOn &&
                 model.editRevision == editRevBeforeOn,
                 "turning switch on must not mark photo dirty or add undo history")
    waitSwitchPreviewsSettled(model)
    for id in visibleFilms {
        try checkLPS(model.liveFilmPreview(for: id) != nil,
                     "re-enabling switch must render visible film '\(id)' without scrolling")
    }
    for id in visibleRecipes {
        try checkLPS(model.liveMasterRecipePreview(for: id) != nil,
                     "re-enabling switch must render visible master recipe '\(id)' without scrolling")
    }

    // 2. 正在算的时候关掉：那一张算完也不会再出现，也不会启动下一张
    model.settings.exposure = -0.35
    model.scheduleFilmPreviews(immediate: true)
    try checkLPS(model.lookPreviewRunning, "expected an in-flight preview render before toggling off")
    let launchesAtInFlightOff = model.lookPreviewRenderLaunchCount
    model.setLookLivePreviewsEnabled(false)
    let settleDeadline = Date().addingTimeInterval(10)
    while model.lookPreviewRunning && Date() < settleDeadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.005))
    }
    RunLoop.main.run(until: Date().addingTimeInterval(0.05))
    try checkLPS(!model.lookPreviewRunning &&
                 model.filmPreviews.isEmpty &&
                 model.masterRecipePreviews.isEmpty &&
                 model.lookPreviewRenderLaunchCount == launchesAtInFlightOff,
                 "turning switch off during in-flight render must discard completion and stay empty")

    // 6. 正在导出时也能切换：导出中打开开关，导出结束后自动算出来
    model.exporting = true
    model.setLookLivePreviewsEnabled(true)
    try checkLPS(model.lookLivePreviewsEnabled && model.filmPreviews.isEmpty,
                 "toggle must work while exporting and wait until export ends to render")
    model.exporting = false
    waitSwitchPreviewsSettled(model)
    try checkLPS(model.liveFilmPreview(for: visibleFilms[0]) != nil &&
                 model.liveMasterRecipePreview(for: visibleRecipes[0]) != nil,
                 "enabling switch during export must render visible cards once export finishes")

    model.setFilmPreviewPanelVisible(false)
    model.setMasterRecipePreviewPanelVisible(false)
    model.reclaimPreviewCaches(releaseEngine: true)
    model.queue.sync {}
    print("PASS: LookPreviewSwitchChecks off/in-flight/re-enable/export/no-undo")
}

func runLookPreviewSwitchChecks(root: URL, rootDir: URL, bayerDNG: URL) throws {
    let dir = root.appendingPathComponent("look-preview-switch", isDirectory: true)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
    let films = loadSwitchTestFilms(rootDir: rootDir)
    try checkLPS(films.count >= 6, "expected >= 6 bundled LUTs for switch checks, got \(films.count)")
    try checkSwitchPersistenceAndFallback(dir: dir, photo: bayerDNG, films: films)
    try checkSwitchOffInFlightReopenAndNoHistory(dir: dir, bayerDNG: bayerDNG, films: films)
}
