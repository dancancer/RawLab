import AppKit
import Foundation
import RawLabKit
import RawLabNative

extension EditorModel {
    // MARK: - 实时小图基线键与展示读取

    var currentMasterRecipePreviewKey: MasterRecipePreviewKey? {
        guard let file else { return nil }
        return MasterRecipePreviewPlan.makeKey(
            sourceID: "\(file.standardizedFileURL.path)#\(sourceRevision.uuidString)",
            settings: geometryPreviewSettings,
            isRaw: !RenderEngine.isRasterInput(file)
        )
    }

    var currentFilmPreviewKey: FilmLookPreviewKey? {
        guard let file else { return nil }
        return LookPreviewPlan.makeFilmKey(
            sourceID: "\(file.standardizedFileURL.path)#\(sourceRevision.uuidString)",
            settings: geometryPreviewSettings,
            isRaw: !RenderEngine.isRasterInput(file),
            analogAvailable: adjustmentAnalogAvailable
        )
    }

    func liveMasterRecipePreview(for recipeID: String) -> NSImage? {
        // 先读取 `masterRecipePreviews`，确保 SwiftUI `@Observable` 在首次挂载（key 尚为 nil）时也能订阅更新。
        // 同一张照片改参数时只要来源一致就继续显示旧图，直到新图算好替换。
        guard let live = masterRecipePreviews[recipeID],
              let currentKey = currentMasterRecipePreviewKey,
              lookPreviewCache.masterRecipeKey?.sourceID == currentKey.sourceID else {
            return nil
        }
        return live
    }

    func liveFilmPreview(for filmID: String) -> NSImage? {
        // 先读取 `filmPreviews`，确保 SwiftUI `@Observable` 在首次挂载时即可建立依赖订阅。
        // 同一张照片改参数时只要来源一致就继续显示旧图，直到新图算好替换。
        guard let live = filmPreviews[filmID],
              let currentKey = currentFilmPreviewKey,
              lookPreviewCache.filmKey?.sourceID == currentKey.sourceID else {
            return nil
        }
        return live
    }

    // MARK: - 兼容旧测试与状态观测属性

    var masterRecipePreviewRunning: Bool { lookPreviewRunning }
    var masterRecipePreviewDebounce: DispatchWorkItem? { lookPreviewDebounce }
    var masterRecipePreviewQueue: [MasterRecipe] {
        let ids = lookPreviewCache.pendingIDs(
            for: .masterRecipe,
            masterPanelVisible: masterRecipePreviewPanelVisible && lookPreviewInspectorVisible,
            visibleMasterRecipeIDs: visibleMasterRecipePreviewIDs,
            filmPanelVisible: false,
            analogAvailable: adjustmentAnalogAvailable
        )
        return ids.compactMap(MasterRecipe.recipe(for:))
    }

    var filmPreviewQueueIDs: [String] {
        lookPreviewCache.pendingIDs(
            for: .film,
            masterPanelVisible: false,
            filmPanelVisible: filmPreviewPanelVisible && lookPreviewInspectorVisible,
            orderedFilmIDs: orderedFilmPreviewIDs,
            visibleFilmIDs: visibleFilmPreviewIDs,
            filmNeighborPadding: filmPreviewNeighborPadding,
            analogAvailable: adjustmentAnalogAvailable,
            isFilmEligible: { self.isFilmPreviewEligible($0) }
        )
    }

    // MARK: - 面板可见性、视口项与应用前后台控制

    func setMasterRecipePreviewPanelVisible(_ visible: Bool) {
        guard masterRecipePreviewPanelVisible != visible else {
            if visible { scheduleMasterRecipePreviews(immediate: true) }
            return
        }
        masterRecipePreviewPanelVisible = visible
        if visible {
            scheduleMasterRecipePreviews(immediate: true)
        } else {
            visibleMasterRecipePreviewIDs.removeAll()
            lookPreviewCache.cancelInFlight(domain: .masterRecipe)
            if lookPreviewRunningDomain == .masterRecipe {
                bumpLookPreviewCancelEpoch()
            }
            cancelLookPreviewDebounceIfIdle()
        }
    }

    func setMasterRecipePreviewItemVisible(_ recipeID: String, visible: Bool) {
        let changed = visible
            ? visibleMasterRecipePreviewIDs.insert(recipeID).inserted
            : (visibleMasterRecipePreviewIDs.remove(recipeID) != nil)
        guard changed else { return }
        if visible {
            lookPreviewCache.touchVisible([LookPreviewItemID(domain: .masterRecipe, itemID: recipeID)])
            if masterRecipePreviewPanelVisible && lookPreviewInspectorVisible {
                scheduleMasterRecipePreviews(immediate: true)
            }
        }
    }

    func setFilmPreviewPanelVisible(_ visible: Bool) {
        guard filmPreviewPanelVisible != visible else {
            if visible { scheduleFilmPreviews(immediate: true) }
            return
        }
        filmPreviewPanelVisible = visible
        if visible {
            scheduleFilmPreviews(immediate: true)
        } else {
            visibleFilmPreviewIDs.removeAll()
            lookPreviewCache.cancelInFlight(domain: .film)
            if lookPreviewRunningDomain == .film {
                bumpLookPreviewCancelEpoch()
            }
            cancelLookPreviewDebounceIfIdle()
        }
    }

    func setFilmPreviewCatalog(_ orderedIDs: [String]) {
        guard orderedFilmPreviewIDs != orderedIDs else { return }
        orderedFilmPreviewIDs = orderedIDs
        let valid = Set(orderedIDs)
        visibleFilmPreviewIDs.formIntersection(valid)
        if filmPreviewPanelVisible && lookPreviewInspectorVisible {
            scheduleFilmPreviews(immediate: true)
        }
    }

    func setFilmPreviewItemVisible(_ itemID: String, visible: Bool) {
        let changed = visible
            ? visibleFilmPreviewIDs.insert(itemID).inserted
            : (visibleFilmPreviewIDs.remove(itemID) != nil)
        guard changed else { return }
        if visible {
            lookPreviewCache.touchVisible([LookPreviewItemID(domain: .film, itemID: itemID)])
            if filmPreviewPanelVisible && lookPreviewInspectorVisible {
                scheduleFilmPreviews(immediate: true)
            }
        }
    }

    func setLookPreviewInspectorVisible(_ visible: Bool) {
        guard lookPreviewInspectorVisible != visible else { return }
        lookPreviewInspectorVisible = visible
        if visible {
            scheduleActiveLookPreviews(immediate: true)
        } else {
            pauseLookPreviews()
        }
    }

    func setLookPreviewAppActive(_ active: Bool) {
        guard lookPreviewAppActive != active else { return }
        lookPreviewAppActive = active
        if active {
            scheduleActiveLookPreviews(immediate: true)
        } else {
            pauseLookPreviews()
        }
    }

    // MARK: - 清理、取消与失效

    func bumpLookPreviewCancelEpoch() {
        lookPreviewCancelLock.withLock {
            lookPreviewCancelEpoch &+= 1
        }
    }

    func isLookPreviewCancelled(epoch: UInt64) -> Bool {
        lookPreviewCancelLock.withLock {
            lookPreviewCancelEpoch != epoch
        }
    }

    func pauseLookPreviews() {
        lookPreviewDebounce?.cancel()
        lookPreviewDebounce = nil
        lookPreviewCache.cancelInFlight()
        bumpLookPreviewCancelEpoch()
    }

    func clearMasterRecipePreviews() {
        if lookPreviewRunningDomain == .masterRecipe {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewCache.clearDomain(.masterRecipe)
        syncPublishedLookPreviews()
        cancelLookPreviewDebounceIfIdle()
    }

    func clearFilmPreviews() {
        if lookPreviewRunningDomain == .film {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewCache.clearDomain(.film)
        syncPublishedLookPreviews()
        cancelLookPreviewDebounceIfIdle()
    }

    func clearAllLookPreviews() {
        lookPreviewDebounce?.cancel()
        lookPreviewDebounce = nil
        bumpLookPreviewCancelEpoch()
        lookPreviewCache.clear()
        syncPublishedLookPreviews()
    }

    func invalidateFilmPreviews(forLookIDs ids: Set<String>) {
        guard !ids.isEmpty else { return }
        if lookPreviewRunningDomain == .film {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewCache.invalidateFilmItems(ids)
        syncPublishedLookPreviews()
        if filmPreviewPanelVisible && lookPreviewInspectorVisible {
            scheduleFilmPreviews(immediate: true)
        }
    }

    func clearStaleClosedLookPreviewsIfNeeded() {
        if !(masterRecipePreviewPanelVisible && lookPreviewInspectorVisible),
           lookPreviewCache.masterRecipeKey != nil,
           lookPreviewCache.masterRecipeKey != currentMasterRecipePreviewKey {
            clearMasterRecipePreviews()
        }
        if !(filmPreviewPanelVisible && lookPreviewInspectorVisible),
           lookPreviewCache.filmKey != nil,
           lookPreviewCache.filmKey != currentFilmPreviewKey {
            clearFilmPreviews()
        }
    }

    // MARK: - 统一调度与单槽串行渲染

    func scheduleMasterRecipePreviews(immediate: Bool = false) {
        let key = currentMasterRecipePreviewKey
        guard let key else {
            clearMasterRecipePreviews()
            return
        }
        guard masterRecipePreviewPanelVisible && lookPreviewInspectorVisible else {
            if lookPreviewCache.masterRecipeKey != key {
                clearMasterRecipePreviews()
            }
            return
        }
        let changed = lookPreviewCache.syncMasterRecipeKey(key)
        if changed {
            if lookPreviewRunningDomain == .masterRecipe {
                bumpLookPreviewCancelEpoch()
            }
            syncPublishedLookPreviews()
        }
        scheduleLookPreviewPump(immediate: immediate)
    }

    func scheduleFilmPreviews(immediate: Bool = false) {
        let key = currentFilmPreviewKey
        guard let key else {
            clearFilmPreviews()
            return
        }
        guard filmPreviewPanelVisible && lookPreviewInspectorVisible else {
            if lookPreviewCache.filmKey != key {
                clearFilmPreviews()
            }
            return
        }
        let changed = lookPreviewCache.syncFilmKey(key)
        if changed {
            if lookPreviewRunningDomain == .film {
                bumpLookPreviewCancelEpoch()
            }
            syncPublishedLookPreviews()
        }
        scheduleLookPreviewPump(immediate: immediate)
    }

    func scheduleActiveLookPreviews(immediate: Bool = false) {
        if masterRecipePreviewPanelVisible && lookPreviewInspectorVisible {
            scheduleMasterRecipePreviews(immediate: immediate)
        }
        if filmPreviewPanelVisible && lookPreviewInspectorVisible {
            scheduleFilmPreviews(immediate: immediate)
        }
    }

    func pumpNextMasterRecipePreview() {
        pumpNextLookPreview()
    }

    func pumpNextLookPreview() {
        guard canPumpLookPreview, let file else { return }

        let masterActive = masterRecipePreviewPanelVisible && lookPreviewInspectorVisible
        let filmActive = filmPreviewPanelVisible && lookPreviewInspectorVisible
        guard masterActive || filmActive else { return }

        if masterActive {
            if let key = currentMasterRecipePreviewKey {
                if lookPreviewCache.syncMasterRecipeKey(key) {
                    syncPublishedLookPreviews()
                }
            } else {
                clearMasterRecipePreviews()
            }
        }
        if filmActive {
            if let key = currentFilmPreviewKey {
                if lookPreviewCache.syncFilmKey(key) {
                    syncPublishedLookPreviews()
                }
            } else {
                clearFilmPreviews()
            }
        }

        let analogAvailable = adjustmentAnalogAvailable
        guard let nextItem = lookPreviewCache.nextPendingItem(
            masterPanelVisible: masterActive,
            visibleMasterRecipeIDs: visibleMasterRecipePreviewIDs,
            filmPanelVisible: filmActive,
            orderedFilmIDs: orderedFilmPreviewIDs,
            visibleFilmIDs: visibleFilmPreviewIDs,
            filmNeighborPadding: filmPreviewNeighborPadding,
            analogAvailable: analogAvailable,
            isFilmEligible: { self.isFilmPreviewEligible($0) }
        ) else {
            return
        }

        let isRaw = !RenderEngine.isRasterInput(file)
        let edge = LookPreviewPlan.thumbnailLongEdge
        let cancelEpoch = lookPreviewCancelLock.withLock { lookPreviewCancelEpoch }
        let shouldCancel: () -> Bool = { [weak self] in
            self?.isLookPreviewCancelled(epoch: cancelEpoch) ?? true
        }

        switch nextItem.domain {
        case .masterRecipe:
            guard let key = lookPreviewCache.masterRecipeKey,
                  key == currentMasterRecipePreviewKey,
                  let recipe = MasterRecipe.recipe(for: nextItem.itemID) else {
                return
            }
            let generation = lookPreviewCache.masterRecipeGeneration
            let preview = MasterRecipePreviewPlan.previewSettings(
                from: geometryPreviewSettings,
                recipe: recipe,
                isRaw: isRaw
            )
            let lut = recipe.lutURL()
            launchLookPreviewRender(
                file: file,
                domain: .masterRecipe,
                itemID: recipe.id,
                settings: preview,
                lut: lut,
                edge: edge,
                shouldCancel: shouldCancel,
                diagnosticStage: "renderMasterRecipePreview",
                diagnosticKey: "recipe"
            ) { [weak self] rendered, wasCancelled in
                guard let self else { return }
                if let rendered {
                    if self.lookPreviewCache.acceptMasterRecipe(
                        rendered,
                        for: recipe.id,
                        generation: generation,
                        key: key,
                        protectedVisible: self.currentProtectedVisibleLookItems()
                    ) {
                        self.syncPublishedLookPreviews()
                    }
                } else if !wasCancelled {
                    self.lookPreviewCache.markMasterRecipeFailed(recipe.id, generation: generation, key: key)
                    self.syncPublishedLookPreviews()
                }
            }

        case .film:
            guard let key = lookPreviewCache.filmKey,
                  key == currentFilmPreviewKey else {
                return
            }
            let filmID = nextItem.itemID
            let resolvedLUT: URL?
            if filmID == LookPreviewPlan.neutralFilmItemID {
                resolvedLUT = nil
            } else {
                guard let film = resolvedFilmForPreview(id: filmID),
                      !film.requiresAnalog || analogAvailable,
                      FileManager.default.isReadableFile(atPath: film.url.path) else {
                    lookPreviewCache.markFilmFailed(
                        filmID,
                        generation: lookPreviewCache.filmGeneration,
                        key: key
                    )
                    syncPublishedLookPreviews()
                    pumpNextLookPreview()
                    return
                }
                resolvedLUT = film.url
            }
            let generation = lookPreviewCache.filmGeneration
            let preview = key.normalizedSettings
            launchLookPreviewRender(
                file: file,
                domain: .film,
                itemID: filmID,
                settings: preview,
                lut: resolvedLUT,
                edge: edge,
                shouldCancel: shouldCancel,
                diagnosticStage: "renderFilmPreview",
                diagnosticKey: "film"
            ) { [weak self] rendered, wasCancelled in
                guard let self else { return }
                if let rendered {
                    if self.lookPreviewCache.acceptFilm(
                        rendered,
                        for: filmID,
                        generation: generation,
                        key: key,
                        protectedVisible: self.currentProtectedVisibleLookItems()
                    ) {
                        self.syncPublishedLookPreviews()
                    }
                } else if !wasCancelled {
                    self.lookPreviewCache.markFilmFailed(filmID, generation: generation, key: key)
                    self.syncPublishedLookPreviews()
                }
            }
        }
    }

    // MARK: - 内部辅助

    var canPumpLookPreview: Bool {
        guard file != nil,
              !lookPreviewRunning,
              lookPreviewAppActive,
              lookPreviewInspectorVisible,
              !workerActive,
              !scheduler.isBusy,
              !scheduler.interacting,
              !immediateRenderScheduled,
              !importing,
              !exporting,
              !aiState.isRunning,
              !(settings.activeAIDenoise && aiRequiresExplicitRetry),
              viewportResizeWork == nil,
              !detailLoading,
              geometryDraft == nil,
              !geometryCropInteracting else {
            return false
        }
        return true
    }

    private func resolvedFilmForPreview(id: String) -> Film? {
        if id.hasPrefix("recipe-lut:") {
            return Film.independentRecipe(id)
        }
        return films.first { $0.id == id }
    }

    func isFilmPreviewEligible(_ filmID: String) -> Bool {
        if filmID == LookPreviewPlan.neutralFilmItemID {
            return true
        }
        guard let film = resolvedFilmForPreview(id: filmID) else { return false }
        if film.requiresAnalog && !adjustmentAnalogAvailable { return false }
        return true
    }

    private func currentProtectedVisibleLookItems() -> Set<LookPreviewItemID> {
        var protected = Set<LookPreviewItemID>()
        if masterRecipePreviewPanelVisible && lookPreviewInspectorVisible {
            for id in visibleMasterRecipePreviewIDs {
                protected.insert(LookPreviewItemID(domain: .masterRecipe, itemID: id))
            }
        }
        if filmPreviewPanelVisible && lookPreviewInspectorVisible {
            for id in visibleFilmPreviewIDs {
                protected.insert(LookPreviewItemID(domain: .film, itemID: id))
            }
        }
        return protected
    }

    private func scheduleLookPreviewPump(immediate: Bool) {
        lookPreviewDebounce?.cancel()
        lookPreviewDebounce = nil
        guard lookPreviewAppActive && lookPreviewInspectorVisible else { return }
        guard masterRecipePreviewPanelVisible || filmPreviewPanelVisible else { return }
        if immediate {
            pumpNextLookPreview()
            return
        }
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.lookPreviewDebounce = nil
            self.pumpNextLookPreview()
        }
        lookPreviewDebounce = work
        DispatchQueue.main.asyncAfter(
            deadline: .now() + .milliseconds(LookPreviewPlan.refreshDebounceMilliseconds),
            execute: work
        )
    }

    private func cancelLookPreviewDebounceIfIdle() {
        let anyPanelVisible = lookPreviewInspectorVisible && (masterRecipePreviewPanelVisible || filmPreviewPanelVisible)
        if !anyPanelVisible {
            lookPreviewDebounce?.cancel()
            lookPreviewDebounce = nil
        }
    }

    private func syncPublishedLookPreviews() {
        let nextMaster = lookPreviewCache.masterRecipeImages
        if settingsState.masterRecipePreviews.count != nextMaster.count ||
           settingsState.masterRecipePreviews.keys != nextMaster.keys ||
           nextMaster.contains(where: { settingsState.masterRecipePreviews[$0.key] !== $0.value }) {
            settingsState.masterRecipePreviews = nextMaster
        }
        let nextFilm = lookPreviewCache.filmImages
        if settingsState.filmPreviews.count != nextFilm.count ||
           settingsState.filmPreviews.keys != nextFilm.keys ||
           nextFilm.contains(where: { settingsState.filmPreviews[$0.key] !== $0.value }) {
            settingsState.filmPreviews = nextFilm
        }
    }

    private func launchLookPreviewRender(
        file: URL,
        domain: LookPreviewDomain,
        itemID: String,
        settings: Adjustments,
        lut: URL?,
        edge: Int,
        shouldCancel: @escaping () -> Bool,
        diagnosticStage: String,
        diagnosticKey: String,
        onComplete: @escaping (NSImage?, Bool) -> Void
    ) {
        lookPreviewRunning = true
        lookPreviewRunningDomain = domain
        queue.async { [weak self] in
            guard let self else { return }
            var rendered: NSImage?
            var wasCancelled = false
            do {
                if shouldCancel() {
                    throw RenderError.cancelled
                }
                let activeEngine = try self.ensureEngine(forceRecreate: false)
                if let frame = try activeEngine.render(
                    file,
                    settings: settings,
                    lut: lut,
                    edge: edge,
                    interactive: true,
                    viewportPreview: true,
                    includeStatistics: false,
                    includeClipping: false,
                    shouldCancel: shouldCancel
                ) {
                    rendered = NSImage(
                        cgImage: frame.image,
                        size: NSSize(width: frame.pixelWidth, height: frame.pixelHeight)
                    )
                } else if shouldCancel() {
                    wasCancelled = true
                }
            } catch {
                if Self.isLookPreviewCancellationError(error) || shouldCancel() {
                    wasCancelled = true
                } else {
                    var failContext: [String: String] = [diagnosticKey: itemID]
                    if let ext = ErrorDiagnostics.fileNameExtension(file) { failContext["extension"] = ext }
                    DiagnosticCenter.appErrorDiagnostics.record(
                        error as NSError,
                        operation: .preview,
                        stage: diagnosticStage,
                        context: failContext
                    )
                }
            }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.lookPreviewRunning = false
                self.lookPreviewRunningDomain = nil
                onComplete(rendered, wasCancelled)
                self.pumpNextLookPreview()
            }
        }
    }

    private static func isLookPreviewCancellationError(_ error: Error) -> Bool {
        (error as? RenderError)?.isCancelled == true || (error as? HDRNativeError)?.status == SONY2FUJI_STATUS_CANCELLED
    }
}
