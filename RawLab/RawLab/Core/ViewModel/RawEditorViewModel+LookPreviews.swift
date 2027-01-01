import RawLabKit
import RawLabNative
import Foundation
import UIKit

/// 胶片外观与大师配方实时小图共用的运行时状态（由 `RawEditorViewModel` 持有）。
final class LookPreviewRuntimeState {
    var cache = LookPreviewCache<UIImage>()
    var defaults: UserDefaults = .standard
    var appActive = true
    var interacting = false
    var masterPanelVisible = false
    var filmPanelVisible = false
    var visibleMasterRecipeIDs: Set<String> = []
    var orderedFilmIDs: [String] = []
    var visibleFilmIDs: Set<String> = []
    var baseSettings = RawSettings.default
    var debounce: DispatchWorkItem?
    var running = false
    var runningDomain: LookPreviewDomain?
    let cancelLock = NSLock()
    var cancelEpoch: UInt64 = 0
    var renderLaunchCount: Int = 0
    var autoAdjustCancellation: AutoAdjustCancellation?
    var autoAdjustOperation: ((URL?, Bool, Sony2FujiProcessor.Buffer?, RawSettings, @escaping () -> Bool) throws -> AutoAdjustEstimate)?
}

extension RawEditorViewModel {
    // MARK: - 实时小图开关（本机习惯，默认打开）

    static let lookLivePreviewsPreferenceKey = "looks.livePreviews"

    static func loadLookLivePreviewsEnabled(from defaults: UserDefaults) -> Bool {
        guard let raw = defaults.object(forKey: lookLivePreviewsPreferenceKey) else {
            return true
        }
        if let number = raw as? NSNumber, CFGetTypeID(number) == CFBooleanGetTypeID() {
            return number.boolValue
        }
        return true
    }

    var lookLivePreviewsEnabled: Bool { toolState.lookLivePreviewsEnabled }

    var masterRecipePreviews: [String: UIImage] {
        get { settingsState.masterRecipePreviews }
        set { settingsState.masterRecipePreviews = newValue }
    }

    var filmPreviews: [String: UIImage] {
        get { settingsState.filmPreviews }
        set { settingsState.filmPreviews = newValue }
    }

    var lookPreviewCache: LookPreviewCache<UIImage> {
        get { lookPreviewState.cache }
        set { lookPreviewState.cache = newValue }
    }

    var lookPreviewRunning: Bool { lookPreviewState.running }
    var lookPreviewDebounce: DispatchWorkItem? { lookPreviewState.debounce }
    var lookPreviewRenderLaunchCount: Int { lookPreviewState.renderLaunchCount }
    var masterRecipePreviewPanelVisible: Bool { lookPreviewState.masterPanelVisible }
    var filmPreviewPanelVisible: Bool { lookPreviewState.filmPanelVisible }
    var orderedFilmPreviewIDs: [String] { lookPreviewState.orderedFilmIDs }
    var visibleFilmPreviewIDs: Set<String> { lookPreviewState.visibleFilmIDs }
    var visibleMasterRecipePreviewIDs: Set<String> { lookPreviewState.visibleMasterRecipeIDs }

    func configureLookLivePreviewsDefaults(_ defaults: UserDefaults) {
        lookPreviewState.defaults = defaults
        applyLookLivePreviewsEnabled(Self.loadLookLivePreviewsEnabled(from: defaults), persist: false)
    }

    func setLookLivePreviewsEnabled(_ enabled: Bool) {
        applyLookLivePreviewsEnabled(enabled, persist: true)
    }

    private func applyLookLivePreviewsEnabled(_ enabled: Bool, persist: Bool) {
        if persist {
            lookPreviewState.defaults.set(enabled, forKey: Self.lookLivePreviewsPreferenceKey)
        }
        guard toolState.lookLivePreviewsEnabled != enabled else { return }
        toolState.lookLivePreviewsEnabled = enabled
        if enabled {
            scheduleActiveLookPreviews(for: lookPreviewState.baseSettings, immediate: true)
        } else {
            clearAllLookPreviews()
        }
    }

    /// 唯一门控点：把“开关关着”视为“面板不可见”的同等条件，停和清全走同一套逻辑。
    var masterRecipePreviewsActive: Bool {
        lookPreviewState.masterPanelVisible && lookLivePreviewsEnabled
    }

    var filmPreviewsActive: Bool {
        lookPreviewState.filmPanelVisible && lookLivePreviewsEnabled
    }

    // MARK: - 基线键与展示读取

    func masterRecipePreviewKey(for settings: RawSettings) -> MasterRecipePreviewKey? {
        guard hasImage else { return nil }
        return MasterRecipePreviewPlan.makeKey(
            sourceID: sourceRevision.uuidString,
            settings: settings,
            isRaw: sourceKind == .raw
        )
    }

    func filmPreviewKey(for settings: RawSettings) -> FilmLookPreviewKey? {
        guard hasImage else { return nil }
        return LookPreviewPlan.makeFilmKey(
            sourceID: sourceRevision.uuidString,
            settings: settings,
            isRaw: sourceKind == .raw,
            analogAvailable: adjustmentAnalogAvailable
        )
    }

    func liveMasterRecipePreview(for recipeID: String, settings: RawSettings) -> UIImage? {
        // 先读取 `masterRecipePreviews`，确保 SwiftUI `@Observable` 在首次挂载（key 尚为 nil）时也能订阅更新。
        // 同一张照片改参数时只要来源一致就继续显示旧图，直到新图算好逐张替换。
        guard let live = masterRecipePreviews[recipeID],
              let currentKey = masterRecipePreviewKey(for: settings),
              lookPreviewState.cache.masterRecipeKey?.sourceID == currentKey.sourceID else {
            return nil
        }
        return live
    }

    func liveFilmPreview(for filmID: String, settings: RawSettings) -> UIImage? {
        // 先读取 `filmPreviews`，确保 SwiftUI `@Observable` 在首次挂载时即可建立依赖订阅。
        // 同一张照片改参数时只要来源一致就继续显示旧图，直到新图算好逐张替换。
        guard let live = filmPreviews[filmID],
              let currentKey = filmPreviewKey(for: settings),
              lookPreviewState.cache.filmKey?.sourceID == currentKey.sourceID else {
            return nil
        }
        return live
    }

    // MARK: - 面板可见性、视口项与应用前后台控制

    func setMasterRecipePreviewPanelVisible(_ visible: Bool, settings: RawSettings) {
        lookPreviewState.baseSettings = settings
        guard lookPreviewState.masterPanelVisible != visible else {
            if visible { scheduleMasterRecipePreviews(for: settings, immediate: true) }
            return
        }
        lookPreviewState.masterPanelVisible = visible
        if visible {
            scheduleMasterRecipePreviews(for: settings, immediate: true)
        } else {
            lookPreviewState.visibleMasterRecipeIDs.removeAll()
            lookPreviewState.cache.cancelInFlight(domain: .masterRecipe)
            if lookPreviewState.runningDomain == .masterRecipe {
                bumpLookPreviewCancelEpoch()
            }
            cancelLookPreviewDebounceIfIdle()
        }
    }

    func setMasterRecipePreviewItemVisible(_ recipeID: String, visible: Bool) {
        let changed = visible
            ? lookPreviewState.visibleMasterRecipeIDs.insert(recipeID).inserted
            : (lookPreviewState.visibleMasterRecipeIDs.remove(recipeID) != nil)
        guard changed else { return }
        if visible {
            lookPreviewState.cache.touchVisible([LookPreviewItemID(domain: .masterRecipe, itemID: recipeID)])
            if masterRecipePreviewsActive {
                scheduleMasterRecipePreviews(for: lookPreviewState.baseSettings, immediate: true)
            }
        }
    }

    func setFilmPreviewPanelVisible(_ visible: Bool, settings: RawSettings) {
        lookPreviewState.baseSettings = settings
        guard lookPreviewState.filmPanelVisible != visible else {
            if visible { scheduleFilmPreviews(for: settings, immediate: true) }
            return
        }
        lookPreviewState.filmPanelVisible = visible
        if visible {
            scheduleFilmPreviews(for: settings, immediate: true)
        } else {
            lookPreviewState.visibleFilmIDs.removeAll()
            lookPreviewState.cache.cancelInFlight(domain: .film)
            if lookPreviewState.runningDomain == .film {
                bumpLookPreviewCancelEpoch()
            }
            cancelLookPreviewDebounceIfIdle()
        }
    }

    func setFilmPreviewCatalog(_ orderedIDs: [String], settings: RawSettings? = nil) {
        if let settings { lookPreviewState.baseSettings = settings }
        guard lookPreviewState.orderedFilmIDs != orderedIDs else { return }
        lookPreviewState.orderedFilmIDs = orderedIDs
        let valid = Set(orderedIDs)
        lookPreviewState.visibleFilmIDs.formIntersection(valid)
        if filmPreviewsActive {
            scheduleFilmPreviews(for: lookPreviewState.baseSettings, immediate: true)
        }
    }

    func setFilmPreviewItemVisible(_ itemID: String, visible: Bool) {
        let changed = visible
            ? lookPreviewState.visibleFilmIDs.insert(itemID).inserted
            : (lookPreviewState.visibleFilmIDs.remove(itemID) != nil)
        guard changed else { return }
        if visible {
            lookPreviewState.cache.touchVisible([LookPreviewItemID(domain: .film, itemID: itemID)])
            if filmPreviewsActive {
                scheduleFilmPreviews(for: lookPreviewState.baseSettings, immediate: true)
            }
        }
    }

    func setLookPreviewAppActive(_ active: Bool) {
        guard lookPreviewState.appActive != active else { return }
        lookPreviewState.appActive = active
        if active {
            scheduleActiveLookPreviews(for: lookPreviewState.baseSettings, immediate: true)
        } else {
            pauseLookPreviews()
        }
    }

    func setLookPreviewInteracting(_ interacting: Bool) {
        guard lookPreviewState.interacting != interacting else { return }
        lookPreviewState.interacting = interacting
        if interacting {
            pauseLookPreviews()
        } else {
            scheduleActiveLookPreviews(for: lookPreviewState.baseSettings, immediate: false)
        }
    }

    // MARK: - 清理、取消与失效

    func bumpLookPreviewCancelEpoch() {
        lookPreviewState.cancelLock.lock()
        lookPreviewState.cancelEpoch &+= 1
        lookPreviewState.cancelLock.unlock()
    }

    func isLookPreviewCancelled(epoch: UInt64) -> Bool {
        lookPreviewState.cancelLock.lock()
        let cancelled = lookPreviewState.cancelEpoch != epoch
        lookPreviewState.cancelLock.unlock()
        return cancelled
    }

    func pauseLookPreviews() {
        lookPreviewState.debounce?.cancel()
        lookPreviewState.debounce = nil
        lookPreviewState.cache.cancelInFlight()
        bumpLookPreviewCancelEpoch()
    }

    func clearMasterRecipePreviews() {
        if lookPreviewState.runningDomain == .masterRecipe {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewState.cache.clearDomain(.masterRecipe)
        syncPublishedLookPreviews()
        cancelLookPreviewDebounceIfIdle()
    }

    func clearFilmPreviews() {
        if lookPreviewState.runningDomain == .film {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewState.cache.clearDomain(.film)
        syncPublishedLookPreviews()
        cancelLookPreviewDebounceIfIdle()
    }

    func clearAllLookPreviews() {
        lookPreviewState.debounce?.cancel()
        lookPreviewState.debounce = nil
        bumpLookPreviewCancelEpoch()
        lookPreviewState.cache.clear()
        syncPublishedLookPreviews()
    }

    func invalidateFilmPreviews(forLookIDs ids: Set<String>) {
        guard !ids.isEmpty else { return }
        if lookPreviewState.runningDomain == .film {
            bumpLookPreviewCancelEpoch()
        }
        lookPreviewState.cache.invalidateFilmItems(ids)
        syncPublishedLookPreviews()
        if filmPreviewsActive {
            scheduleFilmPreviews(for: lookPreviewState.baseSettings, immediate: true)
        }
    }

    func clearStaleClosedLookPreviewsIfNeeded(for settings: RawSettings) {
        if !masterRecipePreviewsActive,
           lookPreviewState.cache.masterRecipeKey != nil,
           lookPreviewState.cache.masterRecipeKey != masterRecipePreviewKey(for: settings) {
            clearMasterRecipePreviews()
        }
        if !filmPreviewsActive,
           lookPreviewState.cache.filmKey != nil,
           lookPreviewState.cache.filmKey != filmPreviewKey(for: settings) {
            clearFilmPreviews()
        }
    }

    // MARK: - 统一调度与单槽串行渲染

    func scheduleMasterRecipePreviews(for settings: RawSettings, immediate: Bool = false) {
        lookPreviewState.baseSettings = settings
        guard let key = masterRecipePreviewKey(for: settings) else {
            clearMasterRecipePreviews()
            return
        }
        guard masterRecipePreviewsActive else {
            if lookPreviewState.cache.masterRecipeKey != key {
                clearMasterRecipePreviews()
            }
            return
        }
        let changed = lookPreviewState.cache.syncMasterRecipeKey(key)
        if changed {
            if lookPreviewState.runningDomain == .masterRecipe {
                bumpLookPreviewCancelEpoch()
            }
            syncPublishedLookPreviews()
        }
        scheduleLookPreviewPump(immediate: immediate)
    }

    func scheduleFilmPreviews(for settings: RawSettings, immediate: Bool = false) {
        lookPreviewState.baseSettings = settings
        guard let key = filmPreviewKey(for: settings) else {
            clearFilmPreviews()
            return
        }
        guard filmPreviewsActive else {
            if lookPreviewState.cache.filmKey != key {
                clearFilmPreviews()
            }
            return
        }
        let changed = lookPreviewState.cache.syncFilmKey(key)
        if changed {
            if lookPreviewState.runningDomain == .film {
                bumpLookPreviewCancelEpoch()
            }
            syncPublishedLookPreviews()
        }
        scheduleLookPreviewPump(immediate: immediate)
    }

    func scheduleActiveLookPreviews(for settings: RawSettings? = nil, immediate: Bool = false) {
        let targetSettings = settings ?? lookPreviewState.baseSettings
        if masterRecipePreviewsActive {
            scheduleMasterRecipePreviews(for: targetSettings, immediate: immediate)
        }
        if filmPreviewsActive {
            scheduleFilmPreviews(for: targetSettings, immediate: immediate)
        }
    }

    func pumpNextLookPreview() {
        guard canPumpLookPreview else { return }

        let masterActive = masterRecipePreviewsActive
        let filmActive = filmPreviewsActive
        guard masterActive || filmActive else { return }

        let baseSettings = lookPreviewState.baseSettings
        if masterActive {
            if let key = masterRecipePreviewKey(for: baseSettings) {
                if lookPreviewState.cache.syncMasterRecipeKey(key) {
                    syncPublishedLookPreviews()
                }
            } else {
                clearMasterRecipePreviews()
            }
        }
        if filmActive {
            if let key = filmPreviewKey(for: baseSettings) {
                if lookPreviewState.cache.syncFilmKey(key) {
                    syncPublishedLookPreviews()
                }
            } else {
                clearFilmPreviews()
            }
        }

        guard let nextItem = lookPreviewState.cache.nextPendingItem(
            masterPanelVisible: masterActive,
            visibleMasterRecipeIDs: lookPreviewState.visibleMasterRecipeIDs,
            filmPanelVisible: filmActive,
            orderedFilmIDs: lookPreviewState.orderedFilmIDs,
            visibleFilmIDs: lookPreviewState.visibleFilmIDs,
            isFilmEligible: { self.isFilmPreviewEligible($0) }
        ) else {
            return
        }

        let usesRaw = sourceKind == .raw
        let edge = CGFloat(LookPreviewPlan.thumbnailLongEdge)
        lookPreviewState.cancelLock.lock()
        let cancelEpoch = lookPreviewState.cancelEpoch
        lookPreviewState.cancelLock.unlock()
        let shouldCancel: () -> Bool = { [weak self] in
            self?.isLookPreviewCancelled(epoch: cancelEpoch) ?? true
        }

        switch nextItem.domain {
        case .masterRecipe:
            guard let key = lookPreviewState.cache.masterRecipeKey,
                  key == masterRecipePreviewKey(for: baseSettings),
                  let recipe = MasterRecipe.recipe(for: nextItem.itemID) else {
                return
            }
            let generation = lookPreviewState.cache.masterRecipeGeneration
            let previewSettings = MasterRecipePreviewPlan.previewSettings(
                from: baseSettings,
                recipe: recipe,
                isRaw: usesRaw
            )
            let resolvedLUT = self.lutURL(for: previewSettings)
            launchLookPreviewRender(
                domain: .masterRecipe,
                itemID: recipe.id,
                settings: previewSettings,
                lutURL: resolvedLUT,
                edge: edge,
                shouldCancel: shouldCancel
            ) { [weak self] rendered, wasCancelled in
                guard let self else { return }
                if let rendered {
                    if self.lookPreviewState.cache.acceptMasterRecipe(
                        rendered,
                        for: recipe.id,
                        generation: generation,
                        key: key,
                        protectedVisible: self.currentProtectedVisibleLookItems()
                    ) {
                        self.syncPublishedLookPreviews()
                    }
                } else if !wasCancelled {
                    self.lookPreviewState.cache.markMasterRecipeFailed(
                        recipe.id,
                        generation: generation,
                        key: key
                    )
                    self.syncPublishedLookPreviews()
                }
            }

        case .film:
            guard let key = lookPreviewState.cache.filmKey,
                  key == filmPreviewKey(for: baseSettings) else {
                return
            }
            let filmID = nextItem.itemID
            let resolvedLUT: URL?
            if filmID == LookPreviewPlan.neutralFilmItemID {
                resolvedLUT = nil
            } else {
                var probe = key.normalizedSettings
                probe.lutID = filmID
                guard let url = self.lutURL(for: probe) else {
                    lookPreviewState.cache.markFilmFailed(
                        filmID,
                        generation: lookPreviewState.cache.filmGeneration,
                        key: key
                    )
                    syncPublishedLookPreviews()
                    pumpNextLookPreview()
                    return
                }
                resolvedLUT = url
            }
            let generation = lookPreviewState.cache.filmGeneration
            let previewSettings = key.normalizedSettings
            launchLookPreviewRender(
                domain: .film,
                itemID: filmID,
                settings: previewSettings,
                lutURL: resolvedLUT,
                edge: edge,
                shouldCancel: shouldCancel
            ) { [weak self] rendered, wasCancelled in
                guard let self else { return }
                if let rendered {
                    if self.lookPreviewState.cache.acceptFilm(
                        rendered,
                        for: filmID,
                        generation: generation,
                        key: key,
                        protectedVisible: self.currentProtectedVisibleLookItems()
                    ) {
                        self.syncPublishedLookPreviews()
                    }
                } else if !wasCancelled {
                    self.lookPreviewState.cache.markFilmFailed(
                        filmID,
                        generation: generation,
                        key: key
                    )
                    self.syncPublishedLookPreviews()
                }
            }
        }
    }

    // MARK: - 内部辅助

    var canPumpLookPreview: Bool {
        guard hasImage,
              !lookPreviewState.running,
              lookPreviewState.appActive,
              lookLivePreviewsEnabled,
              (lookPreviewState.masterPanelVisible || lookPreviewState.filmPanelVisible),
              !isBusy,
              !isExportingHDR,
              !isLoadingLUTs,
              !isImportingLooks,
              !isUpdatingLooks,
              !previewRendering,
              !previewResizePending,
              !matchingProcessing,
              !isAutoAdjusting,
              !lookPreviewState.interacting,
              !viewportEngine.isDetailBusy else {
            return false
        }
        return true
    }

    func isFilmPreviewEligible(_ filmID: String) -> Bool {
        if filmID == LookPreviewPlan.neutralFilmItemID {
            return true
        }
        if filmID.hasPrefix("recipe-lut:") {
            return MasterRecipe.recipe(for: String(filmID.dropFirst("recipe-lut:".count)))?.legacyLutURL() != nil
        }
        return lutMap[filmID] != nil
    }

    private func currentProtectedVisibleLookItems() -> Set<LookPreviewItemID> {
        var protected = Set<LookPreviewItemID>()
        if masterRecipePreviewsActive {
            for id in lookPreviewState.visibleMasterRecipeIDs {
                protected.insert(LookPreviewItemID(domain: .masterRecipe, itemID: id))
            }
        }
        if filmPreviewsActive {
            for id in lookPreviewState.visibleFilmIDs {
                protected.insert(LookPreviewItemID(domain: .film, itemID: id))
            }
        }
        return protected
    }

    private func scheduleLookPreviewPump(immediate: Bool) {
        lookPreviewState.debounce?.cancel()
        lookPreviewState.debounce = nil
        guard lookPreviewState.appActive, lookLivePreviewsEnabled else { return }
        guard lookPreviewState.masterPanelVisible || lookPreviewState.filmPanelVisible else { return }
        if immediate {
            pumpNextLookPreview()
            return
        }
        let work = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.lookPreviewState.debounce = nil
            self.pumpNextLookPreview()
        }
        lookPreviewState.debounce = work
        DispatchQueue.main.asyncAfter(
            deadline: .now() + .milliseconds(LookPreviewPlan.refreshDebounceMilliseconds),
            execute: work
        )
    }

    private func cancelLookPreviewDebounceIfIdle() {
        let anyPanelVisible = masterRecipePreviewsActive || filmPreviewsActive
        if !anyPanelVisible {
            lookPreviewState.debounce?.cancel()
            lookPreviewState.debounce = nil
        }
    }

    private func syncPublishedLookPreviews() {
        let nextMaster = lookPreviewState.cache.masterRecipeImages
        if settingsState.masterRecipePreviews.count != nextMaster.count ||
           settingsState.masterRecipePreviews.keys != nextMaster.keys ||
           nextMaster.contains(where: { settingsState.masterRecipePreviews[$0.key] !== $0.value }) {
            settingsState.masterRecipePreviews = nextMaster
        }
        let nextFilm = lookPreviewState.cache.filmImages
        if settingsState.filmPreviews.count != nextFilm.count ||
           settingsState.filmPreviews.keys != nextFilm.keys ||
           nextFilm.contains(where: { settingsState.filmPreviews[$0.key] !== $0.value }) {
            settingsState.filmPreviews = nextFilm
        }
    }

    private func launchLookPreviewRender(
        domain: LookPreviewDomain,
        itemID: String,
        settings: RawSettings,
        lutURL: URL?,
        edge: CGFloat,
        shouldCancel: @escaping () -> Bool,
        onComplete: @escaping (UIImage?, Bool) -> Void
    ) {
        let expectedRevision = self.sourceRevision
        let usesRaw = sourceKind == .raw
        let sourceFile = self.sourceFile
        let rasterBuffer = draftPreviewBuffer ?? draftBuffer
        let existingOrientation = sourceOrientation
        lookPreviewState.running = true
        lookPreviewState.runningDomain = domain
        lookPreviewState.renderLaunchCount &+= 1
        renderQueue.async { [weak self] in
            guard let self else { return }
            var rendered: UIImage?
            var wasCancelled = false
            do {
                if shouldCancel() {
                    throw CancellationError()
                }
                if usesRaw {
                    guard let sourceFile else { throw EditorError.noImageLoaded }
                    try sourceFile.withReadAccess { url in
                        let output = try self.processor.processRaw(
                            url: url,
                            settings: settings,
                            previewLongEdge: edge,
                            lutURL: lutURL,
                            interactive: true,
                            viewportPreview: true,
                            includeLensInfo: false,
                            cancelled: shouldCancel
                        )
                        rendered = self.processor.makeUIImage(
                            from: output.buffer,
                            orientation: output.orientation ?? existingOrientation
                        )
                    }
                } else {
                    var input = rasterBuffer
                    if input == nil, let sourceFile {
                        input = try sourceFile.withReadAccess { url in
                            try self.processor.loadRasterBuffer(url: url, previewLongEdge: Int(edge)).buffer
                        }
                    }
                    guard let input else { throw EditorError.noImageLoaded }
                    if shouldCancel() { throw CancellationError() }
                    let output = try self.processor.processBuffer(
                        buffer: input,
                        settings: settings,
                        previewLongEdge: edge,
                        lutURL: lutURL,
                        interactive: true,
                        viewportPreview: true,
                        cancelled: shouldCancel
                    )
                    rendered = self.processor.makeUIImage(from: output, orientation: .up)
                }
                if rendered == nil && shouldCancel() {
                    wasCancelled = true
                }
            } catch {
                if Self.isLookPreviewCancellationError(error) || shouldCancel() {
                    wasCancelled = true
                }
            }
            self.resultDelivery {
                self.lookPreviewState.running = false
                self.lookPreviewState.runningDomain = nil
                guard self.sourceRevision == expectedRevision else {
                    self.pumpNextLookPreview()
                    return
                }
                onComplete(rendered, wasCancelled)
                self.pumpNextLookPreview()
            }
        }
    }

    private static func isLookPreviewCancellationError(_ error: Error) -> Bool {
        if error is CancellationError { return true }
        if let hdrError = error as? HDRNativeError, hdrError.status == SONY2FUJI_STATUS_CANCELLED {
            return true
        }
        return false
    }
}

extension ViewportRenderEngine {
    /// 放大查看正在算瓦片或排了防抖时，小图让路。
    var isDetailBusy: Bool {
        renderStateLock.lock()
        let busy = detailWorkerActive || !desiredDetailSpecs.isEmpty
        renderStateLock.unlock()
        return busy || detailDebounceWorkItem != nil
    }
}
