import RawLabKit
import RawLabNative
import AppKit
import SwiftUI

extension EditorModel {
    var resetConfirmation: PreparedReset? {
        get { documentState.resetConfirmation }
        set { documentState.resetConfirmation = newValue }
    }
    var resetConfirmationScope: EditorResetScope? {
        get { documentState.resetConfirmationScope }
        set { documentState.resetConfirmationScope = newValue }
    }
    var resetBlockedMessage: String? {
        get { documentState.resetBlockedMessage }
        set { documentState.resetBlockedMessage = newValue }
    }

    var isHDREditing: Bool { settingsState.isHDREditing }
    var committedGeometry: GeometrySettings { settingsState.committedGeometry }
    var hasResult: Bool { canvasState.hasResult }
    var hasNeutral: Bool { canvasState.hasNeutral }

    var settings: Adjustments {
        get { settingsState.settings }
        set {
            let oldValue = settingsState.settings
            settingsState.settings = newValue
            if settingsState.isHDREditing != newValue.isHDREditing {
                settingsState.isHDREditing = newValue.isHDREditing
            }
            let nextMissingHDR = newValue.hdr?.missingResourceMessage != nil
            if settingsState.hasMissingHDRResource != nextMissingHDR {
                settingsState.hasMissingHDRResource = nextMissingHDR
            }
            let nextGeometry = newValue.geometrySettings
            if settingsState.committedGeometry != nextGeometry {
                settingsState.committedGeometry = nextGeometry
            }
            if settingsState.masterRecipeID != newValue.masterRecipeID {
                settingsState.masterRecipeID = newValue.masterRecipeID
            }
            if settingsState.recipeSettingsVersion != newValue.recipeSettingsVersion {
                settingsState.recipeSettingsVersion = newValue.recipeSettingsVersion
            }
            updateSubjectMaskAlignment()
            if !updatingMetadata && oldValue != newValue {
                edited(from: oldValue)
                if sharpenMaskPreviewActive && (oldValue.sharpenV2Settings.radius != newValue.sharpenV2Settings.radius ||
                    oldValue.sharpenV2Settings.masking != newValue.sharpenV2Settings.masking) {
                    refreshSharpenMaskPreviewIfNeeded()
                }
                if captureSharpeningMaskPreviewActive {
                    if !canEditCaptureSharpening || !newValue.captureSharpening.enabled {
                        setCaptureSharpeningMaskPreview(false)
                    } else if oldValue.captureSharpening != newValue.captureSharpening ||
                        oldValue.geometrySettings != newValue.geometrySettings ||
                        oldValue.rawNoiseReduction != newValue.rawNoiseReduction {
                        refreshCaptureSharpeningMaskPreviewIfNeeded()
                    }
                }
                if oldValue.editingCurveSettings != newValue.editingCurveSettings ||
                   oldValue.geometrySettings != newValue.geometrySettings {
                    refreshScopesIfNeeded()
                }
                if oldValue.isHDREditing != newValue.isHDREditing {
                    if newValue.isHDREditing {
                        let wasLocal = localEditMode != .none || localGroupExpanded
                        localEditMode = .none
                        localGroupExpanded = false
                        cancelMaskRangeEyedropper()
                        endMaskBrushStroke()
                        endSpotHealGesture()
                        clearMaskOverlayCache()
                        if wasLocal {
                            var nav = toolState.adjustmentNavigation
                            _ = toolState.inspectorExpansion.restoreFromModal(navigation: &nav, isHDREditing: true)
                            toolState.adjustmentNavigation = nav
                        }
                    }
                    normalizeAdjustmentNavigation()
                }
                if oldValue.localMaskSettings != newValue.localMaskSettings ||
                    oldValue.spotHealSettings != newValue.spotHealSettings ||
                    oldValue.geometrySettings != newValue.geometrySettings {
                    reconcileLocalEditSelections()
                    if maskOverlayEnabled && !scheduler.interacting {
                        scheduleMaskOverlayAfterPhotoIfNeeded()
                    } else if newValue.localMaskSettings.isEmpty {
                        clearMaskOverlayCache()
                    }
                }
            }
        }
    }
    func selectX3fMode(_ mode: X3fMode) {
        guard RenderEngine.isX3fInput(file), settings.x3fMode != mode else { return }
        var next = settings
        next.selectX3fMode(mode)
        settings = next
    }

    var showsProcessingVersionPicker: Bool {
        !settings.isHDREditing || sourceIsBayerHDR
    }

    var effectiveRawSourceSupportsDetail: Bool {
        if settings.isHDREditing {
            return sourceIsBayerHDR && (rawHDRSource?.supportsRawDetail ?? (rawSourceSupportsDetail ?? false))
        }
        return rawSourceSupportsDetail ?? false
    }

    var showsRawDetailToggle: Bool {
        EditorAdjustmentRules.showsRawDetailToggle(isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file), settings: settings,
            sourceSupportsRawDetail: effectiveRawSourceSupportsDetail,
            isCameraRawHDR: sourceIsBayerHDR)
    }
    var canToggleRawDetail: Bool {
        EditorAdjustmentRules.canToggleRawDetail(isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file), settings: settings, locked: geometryDraft != nil,
            sourceSupportsRawDetail: effectiveRawSourceSupportsDetail,
            isCameraRawHDR: sourceIsBayerHDR)
    }
    func setRawDetail(_ on: Bool) {
        guard canToggleRawDetail, settings.rawDetail != on else { return }
        var next = settings
        next.rawDetail = on
        settings = next
    }
    var canUseLensPanel: Bool {
        file != nil && !(RenderEngine.isX3fInput(file) && settings.x3fMode == .normal)
    }
    var canUseLensCorrection: Bool {
        file != nil && !RenderEngine.isRasterInput(file) &&
            !(RenderEngine.isX3fInput(file) && settings.x3fMode == .normal)
    }
    var geometryDraft: MacGeometryDraft? {
        get { toolState.geometryDraft }
        set { toolState.geometryDraft = newValue }
    }
    var geometryDraftPreviewReady: Bool {
        get { toolState.geometryDraftPreviewReady }
        set { toolState.geometryDraftPreviewReady = newValue }
    }
    var geometryDraftTab: MacGeometryTab {
        get { toolState.geometryDraftTab }
        set { toolState.geometryDraftTab = newValue }
    }
    var cropAspectPreset: CropAspectPreset {
        get { toolState.cropAspectPreset }
        set { toolState.cropAspectPreset = newValue }
    }
    var cropAspectSwapped: Bool {
        get { toolState.cropAspectSwapped }
        set { toolState.cropAspectSwapped = newValue }
    }
    var cropLockedRatio: Double? {
        get { toolState.cropLockedRatio }
        set { toolState.cropLockedRatio = newValue }
    }
    var cropGridEnabled: Bool {
        get { toolState.cropGridEnabled }
        set { toolState.cropGridEnabled = newValue }
    }
    var geometryDraftDeparturePending: Bool {
        get { toolState.geometryDraftDeparturePending }
        set { toolState.geometryDraftDeparturePending = newValue }
    }
    var clippingOverlayEnabled: Bool {
        get { canvasState.clippingOverlayEnabled }
        set { canvasState.clippingOverlayEnabled = newValue }
    }
    var invalidGeometryDraftInputs: Set<String> {
        get { toolState.invalidGeometryDraftInputs }
        set { toolState.invalidGeometryDraftInputs = newValue }
    }
    var geometryCropInteracting: Bool {
        get { toolState.geometryCropInteracting }
        set { toolState.geometryCropInteracting = newValue }
    }
    var geometryDraftRevision: Int {
        get { toolState.geometryDraftRevision }
        set { toolState.geometryDraftRevision = newValue }
    }
    var pendingGeometryPresentation: GeometrySettings? {
        get { toolState.pendingGeometryPresentation }
        set { toolState.pendingGeometryPresentation = newValue }
    }
    var geometryDraftSettings: GeometrySettings { geometryDraft?.geometry ?? settings.geometrySettings }
    var lensDraftSettings: LensCorrectionSettings { geometryDraft?.lens ?? settings.lensSettings }
    var geometryDraftHasChanges: Bool { geometryDraft?.hasChanges == true || !invalidGeometryDraftInputs.isEmpty }
    var geometryCropInputEnabled: Bool { geometryDraft != nil && geometryDraftTab == .crop }
    var geometryDraftCanApply: Bool {
        geometryDraft?.hasChanges == true && geometryDraftSettings.isValid && invalidGeometryDraftInputs.isEmpty &&
            geometryDraftPreviewReady && !busy && !previewOutdated && !geometryCropInteracting && !exporting
    }
    var lensDraftPreviewIsCurrent: Bool { geometryDraftPreviewReady && !busy }
    var canComparePreview: Bool { geometryDraft == nil && pendingGeometryPresentation == nil }
    var geometryCanvasSize: CGSize {
        guard let result else { return CGSize(width: 1, height: 1) }
        let source = CGSize(width: CGFloat(result.nativeWidth ?? result.pixelWidth),
                            height: CGFloat(result.nativeHeight ?? result.pixelHeight))
        guard let draft = geometryDraft else { return source }
        return MacStraightenPreview(source: source, degrees: draft.geometry.straightenDegrees).safeCanvas
    }
    var cropAspectRatio: Double? {
        if let cropLockedRatio { return cropAspectSwapped ? 1 / cropLockedRatio : cropLockedRatio }
        return cropAspectPreset.ratio(for: geometryCanvasSize, swapped: cropAspectSwapped)
    }
    var geometryPreviewSettings: Adjustments {
        guard let draft = geometryDraft else { return activeAgentPreviewSettings ?? settings }
        var preview = settings
        preview.setGeometrySettings(draft.previewGeometry)
        preview.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        return preview
    }
    var films: [Film] {
        get { settingsState.films }
        set { settingsState.films = newValue }
    }
    var lookBrowser: LookBrowserState {
        get { settingsState.lookBrowser }
        set { settingsState.lookBrowser = newValue }
    }
    var recentLooks: RecentLooks {
        get { settingsState.recentLooks }
        set { settingsState.recentLooks = newValue }
    }
    var selectedFilmID: String {
        get { settingsState.selectedFilmID }
        set {
            let oldValue = settingsState.selectedFilmID
            settingsState.selectedFilmID = newValue
            if newValue.hasPrefix("recipe-lut:") { independentRecipeLookIDs.insert(newValue) }
            if !updatingMetadata && (oldValue != newValue || settings.masterRecipeID != nil) {
                if settings.masterRecipeID != nil {
                    guard settings.clearMasterRecipe(isRaw: adjustmentContext.isRaw) else {
                        updatingMetadata = true; settingsState.selectedFilmID = oldValue; updatingMetadata = false
                        resetBlockedMessage = L10n.text("现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。")
                        return
                    }
                }
                edited()
            }
        }
    }
    var fullResolution: Bool {
        get { canvasState.fullResolution }
        set {
            let changed = canvasState.fullResolution != newValue
            canvasState.fullResolution = newValue
            if newValue { cancelViewportResize() }
            if changed && !newValue && activeDetailRequest == nil {
                clearDetailTiles()
            }
            schedule()
        }
    }
    var sourceRevision: UUID {
        get { documentState.sourceRevision }
        set {
            documentState.sourceRevision = newValue
            cancelProcessingMigration()
            processingMigrationReceipt = nil
            pendingAllResetRevision = nil
            pendingMigrationClearToken = nil
            pendingExternalReload = nil
            deferredExternalEditsCheck = false
            deferredExternalReloadAccept = false
            dismissedExternalReloadFingerprints.removeAll()
            hslSourceRevision &+= 1; hslAcceptedRequest = nil; hslAcceptedSettings = nil
            inspection.resetForNewSource()
            InspectionSamplerCache.shared.clear()
            AgentProbeSamplerCache.shared.clear()
            InspectionOverlayRenderer.shared.clear()
            viewportTileEngine.reset(forNewSource: true)
            activeDetailRequest = nil
            publishedResultTileRenderID = nil
            canvasState.detailTiles = []
            canvasState.detailLoading = false
            canvasState.detailScale = 1
            sourceNativeSize = nil
            wbEyedropperEnabled = false; wbProbeSampling = false; wbProbeNotice = nil
            pointColorEyedropperEnabled = false; selectedPointColorSwatchIndex = 0
            resetLocalEditsForNewSource()
            closeQuickPresets()
            cancelCollectionExportPreparation()
            clearSharpenMaskPreviewCache()
            clearCaptureSharpeningMaskPreviewCache()
            captureSharpeningReport = nil
            clearMaskOverlayCache()
            clearOpeningPreview()
            clearReferenceView(evictCache: true)
            clearFocusPointCache()
            clearScopesCache()
            clearExportSizeEstimate()
            documentState.dngEmbeddedProfiles = []
            documentState.importedInputProfiles = []
            documentState.inputProfileError = nil
            documentState.inputProfileMissing = false
            documentState.inputProfileCatalogRevision = nil
            agentController.resetForPhotoSwitch()
        }
    }
    var activeRemotePhoto: ActivePinejayPhoto? {
        get { documentState.activeRemotePhoto }
        set { documentState.activeRemotePhoto = newValue }
    }
    var remoteReadOnlyReason: String? {
        get { documentState.remoteReadOnlyReason }
        set { documentState.remoteReadOnlyReason = newValue }
    }
    var displayFileName: String? {
        activeRemotePhoto?.fileName ?? file?.lastPathComponent
    }
    var displayFileStem: String? {
        activeRemotePhoto?.displayStem ?? file?.deletingPathExtension().lastPathComponent
    }
    var displayFileTooltip: String? {
        if let remote = activeRemotePhoto {
            return L10n.format("%@ · 松鸦图库", remote.fileName)
        }
        return file?.path
    }
    func registerRemotePhoto(_ photo: ActivePinejayPhoto) {
        let canonical = photo.cacheURL.resolvingSymlinksInPath().standardizedFileURL.path
        let standardized = photo.cacheURL.standardizedFileURL.path
        remotePhotosByPath[canonical] = photo
        remotePhotosByPath[standardized] = photo
    }
    func remotePhoto(for url: URL) -> ActivePinejayPhoto? {
        let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
        let standardized = url.standardizedFileURL.path
        if let remote = activeRemotePhoto {
            let activeCanon = remote.cacheURL.resolvingSymlinksInPath().standardizedFileURL.path
            let activeStd = remote.cacheURL.standardizedFileURL.path
            if activeCanon == canonical || activeStd == standardized {
                return remote
            }
        }
        return remotePhotosByPath[canonical] ?? remotePhotosByPath[standardized]
    }
    func displayFileName(for url: URL) -> String {
        remotePhoto(for: url)?.fileName ?? displayFileNameResolver?(url) ?? url.lastPathComponent
    }
    func displayFileName(forPath path: String) -> String {
        guard path.hasPrefix("/") else { return path }
        return displayFileName(for: URL(fileURLWithPath: path))
    }
    func isRemoteCachedURL(_ url: URL) -> Bool {
        remotePhoto(for: url) != nil || displayFileNameResolver?(url) != nil
    }
    var file: URL? {
        get { documentState.file }
        set {
            documentState.file = newValue
            syncAgentIpcActivePhoto()
            if newValue == nil {
                clearCaptureSharpeningMaskPreviewCache()
                captureSharpeningReport = nil
                clearOpeningPreview()
                clearReferenceView(evictCache: true)
                clearFocusPointCache()
                clearScopesCache()
                clearExportSizeEstimate()
                documentState.editSnapshots = []
                documentState.quarantinedEditSnapshots = []
                documentState.snapshotLoadError = nil
                documentState.snapshotActionError = nil
            }
        }
    }
    var sourceIsHDR: Bool {
        get { documentState.sourceIsHDR }
        set { documentState.sourceIsHDR = newValue }
    }
    var rawHDRSource: HDRSourceInfo? {
        get { documentState.rawHDRSource }
        set { documentState.rawHDRSource = newValue }
    }
    var sourceSupportsCameraHDR: Bool { rawHDRSource != nil }
    var sourceIsBayerHDR: Bool { rawHDRSource?.isCameraRAW == true }
    var importing: Bool {
        get { documentState.importing }
        set { documentState.importing = newValue }
    }
    var neutral: RenderedImage? {
        get { canvasState.neutral }
        set {
            let same = (canvasState.neutral == nil && newValue == nil) ||
                (canvasState.neutral != nil && newValue != nil &&
                 canvasState.neutral?.storageIdentity === newValue?.storageIdentity)
            if !same {
                canvasState.neutral = newValue
            }
            let nextHasNeutral = newValue != nil
            if canvasState.hasNeutral != nextHasNeutral {
                canvasState.hasNeutral = nextHasNeutral
            }
        }
    }
    var result: RenderedImage? {
        get { canvasState.result }
        set {
            canvasState.result = newValue
            let nextHasResult = newValue != nil
            if canvasState.hasResult != nextHasResult {
                canvasState.hasResult = nextHasResult
            }
            if newValue != nil { clearOpeningPreview() }
            if sharpenMaskPreviewActive { refreshSharpenMaskPreviewIfNeeded() }
        }
    }
    var openingPreview: CGImage? {
        get { canvasState.openingPreview }
        set { canvasState.openingPreview = newValue }
    }
    func clearOpeningPreview() {
        openingPreviewTask?.cancel()
        openingPreviewTask = nil
        if canvasState.openingPreview != nil {
            canvasState.openingPreview = nil
        }
    }
    var busy: Bool {
        get { statusStateSlice.busy }
        set {
            let oldValue = statusStateSlice.busy
            guard oldValue != newValue else { return }
            statusStateSlice.busy = newValue
            updateRenderProgress()
            if oldValue && !newValue { resumeResetToolIfReady() }
        }
    }
    /// “正在显影…”的显示。拖动滑块和涂抹时画面一直在重算，跟着开关只会闪；重算很快就完成时也不用出现。
    var showsRenderProgress: Bool { statusStateSlice.showsRenderProgress }
    func updateRenderProgress() {
        let wanted = busy && !(scheduler.interacting && result != nil)
        if !wanted || result == nil {
            renderProgressWork?.cancel()
            renderProgressWork = nil
            if statusStateSlice.showsRenderProgress != wanted { statusStateSlice.showsRenderProgress = wanted }
        } else if !statusStateSlice.showsRenderProgress, renderProgressWork == nil {
            let work = DispatchWorkItem { [weak self] in self?.statusStateSlice.showsRenderProgress = true }
            renderProgressWork = work
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.35, execute: work)
        }
    }
    var autoExposing: Bool {
        get { statusStateSlice.autoExposing }
        set { statusStateSlice.autoExposing = newValue }
    }
    var previewThumbnailAIRunning: Bool {
        get { statusStateSlice.previewThumbnailAIRunning }
        set { statusStateSlice.previewThumbnailAIRunning = newValue }
    }
    var aiState: AIDenoiseState {
        get { statusStateSlice.aiState }
        set { statusStateSlice.aiState = newValue }
    }
    var aiModelPackageState: AIModelPackageState {
        get { statusStateSlice.aiModelPackageState }
        set { statusStateSlice.aiModelPackageState = newValue }
    }
    var unreadableLooks: [LookLibrary.UnreadableLook] {
        get { statusStateSlice.unreadableLooks }
        set { statusStateSlice.unreadableLooks = newValue }
    }
    var lookLibraryBusy: Bool {
        get { statusStateSlice.lookLibraryBusy }
        set { statusStateSlice.lookLibraryBusy = newValue }
    }
    var previewOutdated: Bool {
        get { canvasState.previewOutdated }
        set {
            guard canvasState.previewOutdated != newValue else { return }
            canvasState.previewOutdated = newValue
        }
    }
    var error: String? {
        get { statusStateSlice.error }
        set {
            guard statusStateSlice.error != newValue else { return }
            statusStateSlice.error = newValue
            if newValue != nil { clearOpeningPreview() }
        }
    }
    var lookImportReport: String? {
        get { statusStateSlice.lookImportReport }
        set { statusStateSlice.lookImportReport = newValue }
    }
    var statusState: Status {
        get { statusStateSlice.statusState }
        set {
            guard statusStateSlice.statusState != newValue else { return }
            statusStateSlice.statusState = newValue
        }
    }
    var status: String {
        switch statusState {
        case .none: return ""
        case .applied(let count): return L10n.format("已将当前设置应用到 %@ 张照片", String(count))
        case .interactive(let width, let height):
            return isHDREditing ? L10n.format("交互预览… %@ × %@ · HDR",String(width),String(height)) :
                L10n.format("交互预览… %@ × %@ · sRGB", String(width), String(height))
        case .preview(let width, let height, let original):
            return "\(original ? L10n.text("原尺寸") : L10n.text("预览")) \(width) × \(height) · \(isHDREditing ? "HDR" : "sRGB")"
        case .exported(let name): return L10n.format("已导出：%@", name)
        }
    }
    var saveStatusKey: String {
        get { statusStateSlice.saveStatusKey }
        set {
            guard statusStateSlice.saveStatusKey != newValue else { return }
            statusStateSlice.saveStatusKey = newValue
        }
    }
    var adjustmentPasteNotices: [AdjustmentTransferNotice] {
        get { statusStateSlice.adjustmentPasteNotices }
        set { statusStateSlice.adjustmentPasteNotices = newValue }
    }
    var saveStatus: String { L10n.text(saveStatusKey) }
    /// 状态栏里是一句提醒，不是“已保存”，所以不带对勾。
    var saveStatusIsNotice: Bool { !saveStatusKey.isEmpty && saveStatusKey == statusStateSlice.saveStatusNotice }
    var saveError: String? {
        get { statusStateSlice.saveError }
        set { statusStateSlice.saveError = newValue }
    }
    var processingMigrationReceipt: ProcessingMigrationReceipt<MacPhotoEditState>? {
        get { documentState.processingMigrationReceipt }
        set { documentState.processingMigrationReceipt = newValue }
    }
    var matchingProcessing: Bool {
        get { documentState.matchingProcessing }
        set { documentState.matchingProcessing = newValue }
    }
    var completedEditPreview: CompletedEditPreview? {
        get { documentState.completedEditPreview }
        set { documentState.completedEditPreview = newValue }
    }
    var adjustmentHistoryRevision: Int {
        get { documentState.adjustmentHistoryRevision }
        set { documentState.adjustmentHistoryRevision = newValue }
    }
    var adjustmentClipboard: AdjustmentTransferPayload? {
        get { documentState.adjustmentClipboard }
        set { documentState.adjustmentClipboard = newValue }
    }
    var adjustmentSheet: AdjustmentSheetKind? {
        get { documentState.adjustmentSheet }
        set {
            let previous = documentState.adjustmentSheet
            documentState.adjustmentSheet = newValue
            if previous != nil && newValue == nil {
                onBatchProtectionSourcesChanged?()
            }
        }
    }
    var pendingXmpPresetImport: XmpPresetImportDraft? {
        get { documentState.pendingXmpPresetImport }
        set { documentState.pendingXmpPresetImport = newValue }
    }
    var sharpenMaskPreviewActive: Bool {
        get { canvasState.sharpenMaskPreviewActive }
        set { canvasState.sharpenMaskPreviewActive = newValue }
    }
    var sharpenMaskOverlay: CGImage? {
        get { canvasState.sharpenMaskOverlay }
        set { canvasState.sharpenMaskOverlay = newValue }
    }
    var maskOverlayImage: CGImage? {
        get { canvasState.maskOverlayImage }
        set { canvasState.maskOverlayImage = newValue }
    }
    var adjustmentSheetInCollection: Bool {
        get { documentState.adjustmentSheetInCollection }
        set { documentState.adjustmentSheetInCollection = newValue }
    }
    var independentRecipeLookIDs: Set<String> {
        get { settingsState.independentRecipeLookIDs }
        set { settingsState.independentRecipeLookIDs = newValue }
    }
    var masterRecipePreviews: [String: NSImage] {
        get { settingsState.masterRecipePreviews }
        set { settingsState.masterRecipePreviews = newValue }
    }
    var adjustmentOutcomes: [AdjustmentTransferOutcome] {
        get { documentState.adjustmentOutcomes }
        set { documentState.adjustmentOutcomes = newValue }
    }
    var quickPresetsVisible: Bool {
        get { documentState.quickPresetsVisible }
        set { documentState.quickPresetsVisible = newValue }
    }
    var quickPresetState: QuickPresetState {
        get { documentState.quickPresetState }
        set { documentState.quickPresetState = newValue }
    }
    var pendingExternalReload: PendingExternalReload? {
        get { documentState.pendingExternalReload }
        set { documentState.pendingExternalReload = newValue }
    }
    var presetLibraryRevision: UInt64 {
        get { settingsState.presetLibraryRevision }
        set { settingsState.presetLibraryRevision = newValue }
    }
    var selectedFilm: Film? {
        Film.independentRecipe(selectedFilmID) ?? films.first { $0.id == selectedFilmID }
    }
    var filmChoices: [Film] { films + independentRecipeLookIDs.sorted().compactMap(Film.independentRecipe) }
    var selectedMasterRecipe: MasterRecipe? { settings.masterRecipe }
    var activeLookName: String {
        if settings.isHDREditing {
            guard let hdrLook = settings.hdr?.lookSettings,
                  let sha = hdrLook.sha256, !sha.isEmpty else {
                return L10n.text("中性")
            }
            let base = hdrLook.name ?? "HDR LUT"
            guard abs(hdrLook.strength - 1.0) >= 0.005 else { return base }
            return "\(base) · \(String(format: "%.0f%%", locale: L10n.locale, hdrLook.strength * 100))"
        }
        if missingFilm || missingMasterRecipe {
            return L10n.text("外观不可用")
        }
        guard let base = selectedMasterRecipe.map({ L10n.format("%@ · 大师配方", String(describing: $0.title)) })
                ?? selectedFilm?.name else {
            return L10n.text("中性")
        }
        guard abs(settings.strength - 1.0) >= 0.005 else { return base }
        return "\(base) · \(String(format: "%.0f%%", locale: L10n.locale, settings.strength * 100))"
    }
    var missingFilm: Bool { !isHDREditing && !selectedFilmID.isEmpty && (selectedFilm == nil || !FileManager.default.isReadableFile(atPath: selectedFilm!.url.path)) }
    var missingMasterRecipe: Bool {
        guard !isHDREditing, let recipeID = settingsState.masterRecipeID else { return false }
        return MasterRecipe.recipe(for: recipeID)?.isLookAvailable(forSettingsVersion: settingsState.recipeSettingsVersion) != true
    }
    var lookDegradationNotice: String? {
        (missingFilm || missingMasterRecipe)
            ? L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
            : nil
    }
    /// 正在显影、正在打开另一张或正在跑 AI 降噪：新画面还在路上，不能说成没更新。
    var previewUpdating: Bool { busy || importing || aiState.isRunning }
    /// “预览未更新”只在画面真的停住时出现；缺外观时由上面的横幅说明。
    var showsPreviewNotUpdated: Bool {
        previewOutdated && !previewUpdating && (lookDegradationNotice == nil || error != nil)
    }
    /// 界面收起提示前仍可能点到按钮，不能让它顶掉正在进行的显影。
    func retryPreview() {
        guard showsPreviewNotUpdated, canRetryPreview else { return }
        if aiAwaitsRetry { requestAIDenoise() } else { schedule() }
    }
    /// 只差 AI 降噪、而它现在又启动不了时，“重试”什么也做不了，和 AI 面板里的按钮一样不可点。
    var canRetryPreview: Bool { !aiAwaitsRetry || canStartAI }
    private var aiAwaitsRetry: Bool {
        guard settings.activeAIDenoise else { return false }
        switch aiState {
        case .failed, .cancelled: return true
        default: return false
        }
    }
    var isEditingLocked: Bool {
        isAgentTakeoverLocked || remoteReadOnlyReason != nil
    }

    private var canChangePhotoSettings: Bool {
        file != nil && !busy && !importing && !exporting && !aiState.isRunning && !lookLibraryBusy &&
            !missingFilm && !missingMasterRecipe && geometryDraft == nil && !isEditingLocked
    }
    var canApplySettings: Bool { canChangePhotoSettings && hasResult && !previewOutdated }
    var canApplyHDRCameraDevelopment: Bool {
        canApplySettings || (canChangePhotoSettings && settings.hdr?.cameraDevelopmentSettings.cameraProfile != nil)
    }
    var canExport: Bool { canApplySettings && (!isHDREditing || !settingsState.hasMissingHDRResource) }
}
