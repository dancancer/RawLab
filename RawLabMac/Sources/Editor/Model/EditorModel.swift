import RawLabKit
import RawLabNative
import AppKit
import Combine
import Observation
import SwiftUI
import UniformTypeIdentifiers

@Observable
final class EditorModel {
    @Observable
    final class CanvasState {
        var neutral: RenderedImage?
        var result: RenderedImage?
        var openingPreview: CGImage?
        var detailTiles: [PhotoDetailOverlay] = []
        var detailLoading = false
        var detailScale: CGFloat = 1
        var sharpenMaskOverlay: CGImage?
        var sharpenMaskPreviewActive = false
        var maskOverlayImage: CGImage?
        var clippingOverlayEnabled = false
        var fullResolution = false
        var previewOutdated = false
        var referenceFrame: RenderedImage?
        var referenceSource: ReferenceSourceKind?
        var referenceLoading = false
        var referenceError: String?
        var referenceGeometrySettings: GeometrySettings?
        var referenceSourceSize: CGSize?
    }

    @Observable
    final class SettingsState {
        var settings = Adjustments()
        var films = Film.bundled()
        var lookBrowser = LookBrowserState()
        var recentLooks = RecentLooks()
        var selectedFilmID = ""
        var independentRecipeLookIDs = Set<String>()
        var selectedPointColorSwatchIndex = 0
        var selectedSelectiveColorBandIndex = 0
        var presetLibraryRevision: UInt64 = 0
        var gpuModePreference = MacGPUModePreference.current()
        var masterRecipePreviews: [String: NSImage] = [:]
    }

    @Observable
    final class ToolState {
        var adjustmentNavigation = EditorAdjustmentNavigation()
        var inspectorExpansion = DesktopInspectorExpansionState.seeded(
            mode: InspectorExpansionMode.parse(UserDefaults.standard.string(forKey: InspectorExpansionMode.preferenceKey)),
            navigation: EditorAdjustmentNavigation()
        )
        var collapsedExclusiveTool: EditorAdjustmentTool?
        var geometryDraft: MacGeometryDraft?
        var geometryDraftPreviewReady = false
        var geometryDraftTab = MacGeometryTab.crop
        var cropAspectPreset = CropAspectPreset.free
        var cropAspectSwapped = false
        var cropLockedRatio: Double?
        var cropGridEnabled = true
        var geometryDraftDeparturePending = false
        var invalidGeometryDraftInputs = Set<String>()
        var geometryCropInteracting = false
        var geometryDraftRevision = 0
        var pendingGeometryPresentation: GeometrySettings?
        var hslTargetEnabled = false
        var hslTargetAxis: HSLAxis = .hue
        var hslTargetInteraction = HSLTargetInteraction()
        var hslTargetPoint: CGPoint?
        var hslTargetNotice: HSLTargetAvailability?
        var inspection = InspectionSessionState()
        var wbEyedropperEnabled = false
        var wbProbeSampling = false
        var wbProbeNotice: WBProbeNotice?
        var pointColorEyedropperEnabled = false
        var curveTargetEnabled = false
        var curveTargetChannel: ToneCurveChannel = .rgb
        var curveTargetInteraction = CurveTargetInteraction()
        var curveTargetPoint: CGPoint?
        var curveTargetNotice: HSLTargetAvailability?
        var localEditMode: MacLocalEditMode = .none
        var localGroupExpanded = false
        var lastActiveLocalEditMode: MacLocalEditMode = .localMasks
        var macLightExposureExpanded = true
        var macLightTonesExpanded = true
        var selectedMaskLayerID: String?
        var selectedMaskComponentID: String?
        var maskOverlayEnabled = true
        var maskBrushRadius = 0.03
        var maskBrushFeather = 50.0
        var maskBrushFlow = 100.0
        var maskBrushDensity = 100.0
        var maskBrushAutoMask = false
        var maskBrushErase = false
        var maskRangeEyedropperEnabled = false
        var maskRangeEyedropperSampling = false
        var maskRangeEyedropperNotice: String?
        var selectedSpotHealID: String?
        var spotHealToolMode: SpotHealMode = .heal
        var spotHealToolSourceMode: SpotHealSourceMode = .auto
        var spotHealToolRadius = 0.015
        var spotHealToolFeather = 50.0
        var spotHealToolOpacity = 100.0
    }

    @Observable
    final class DocumentState {
        var sourceRevision = UUID()
        var file: URL?
        var sourceIsHDR = false
        var rawHDRSource: HDRSourceInfo?
        var importing = false
        var completedEditPreview: (record: MacPhotoEditRecord, image: CGImage)?
        var adjustmentHistoryRevision = 0
        var pendingEditCommitRevision: UInt64 = 0
        var adjustmentClipboard: AdjustmentTransferPayload?
        var adjustmentSheet: AdjustmentSheetKind?
        var adjustmentSheetInCollection = false
        var adjustmentOutcomes: [AdjustmentTransferOutcome] = []
        var pendingExternalReload: PendingExternalReload?
        var processingMigrationReceipt: ProcessingMigrationReceipt<MacPhotoEditState>?
        var matchingProcessing = false
        var resetConfirmation: PreparedReset?
        var resetConfirmationScope: EditorResetScope?
        var resetBlockedMessage: String?
        var quickPresetsVisible = false
        var quickPresetState = QuickPresetState.idle
        var editSnapshots: [EditSnapshotEntry] = []
        var quarantinedEditSnapshots: [QuarantinedEditSnapshot] = []
        var snapshotLoadError: String?
        var snapshotActionError: String?
        var cachedFocusPointInfo: FocusPointInfo?
        var cachedFocusPointSourceRevision: UUID?
        var focusPointLoading = false
        var dngEmbeddedProfiles: [DngEmbeddedProfileEntry] = []
        var importedInputProfiles: [StoredCameraInputProfileRecord] = []
        var inputProfileError: String?
        var inputProfileMissing = false
        var inputProfileCatalogRevision: UUID?
        var pendingXmpPresetImport: XmpPresetImportDraft?
    }

    @Observable
    final class ExportState {
        var exporting = false
        var batch: BatchExportModel?
        var batchSelection = BatchSelectionSession<String>()
        var batchSelectionPhotos: [String: MacCollectionPhoto] = [:]
        var collectionExportPreparing = false
        var collectionExportReview: MacCollectionExportReview?
        var collectionExportError: String?
        var collectionError: String?
        var exportLongEdge: Int?
        var exportOutputSharpening: OutputSharpening = .off
        var exportTiffCompression: TiffCompression = .deflate
        var exportColorSpace: ExportColorSpace = .sRGB
    }

    @Observable
    final class StatusState {
        var busy = false
        var autoExposing = false
        var previewThumbnailAIRunning = false
        var aiState = AIDenoiseState.idle
        var aiModelPackageState: AIModelPackageState = .unavailable
        var aiModelAccessRevision: UInt64 = 0
        var unreadableLooks: [LookLibrary.UnreadableLook] = []
        var lookLibraryBusy = false
        var error: String?
        var lookImportReport: String?
        var statusState = Status.none
        var saveStatusKey = ""
        var adjustmentPasteNotices: [AdjustmentTransferNotice] = []
        var saveError: String?
    }

    @Observable
    final class ActiveBrushPreviewState {
        struct LiveStroke: Equatable {
            var layerID: String
            var componentID: String
            var radius: Double
            var feather: Double
            var flow: Double
            var density: Double
            var autoMask: Bool
            var erase: Bool
            var points: [LocalMaskPoint]
            var awaitingOverlayEpoch: UInt64?
        }
        var stroke: LiveStroke?
    }

    let canvasState = CanvasState()
    let settingsState = SettingsState()
    let toolState = ToolState()
    var activeBrushPreview = ActiveBrushPreviewState()
    let documentState = DocumentState()
    let exportState = ExportState()
    let statusStateSlice = StatusState()
    @ObservationIgnored let viewportTileEngine = MacViewportTileEngine()
    @ObservationIgnored var activeDetailRequest: PhotoDetailRequest?
    @ObservationIgnored var openingPreviewTask: Task<Void, Never>?
    @ObservationIgnored var referenceRenderGeneration = UUID()
    @ObservationIgnored var referenceEngine: RenderEngine?
    let referenceQueue = DispatchQueue(label: "rawlab.reference.render", qos: .userInitiated)
    enum AIDenoiseState: Equatable {
        case idle, running(Int, UInt64, UInt64), ready, cancelled, failed(String)
        var isRunning: Bool { if case .running = self { return true }; return false }
        var progressTitle: String {
            guard case .running(let phase, _, _) = self else { return "" }
            switch phase {
            case 2: return L10n.text("正在处理 RAW 噪声")
            case 3: return L10n.text("正在处理颜色噪声")
            case 4: return L10n.text("正在保存 AI 结果")
            default: return L10n.text("正在准备 AI 降噪")
            }
        }
    }
    struct AIWorkIdentity: Equatable {
        let source: RawWhiteBalanceCacheKey
        let isHDR: Bool
        let processing: ProcessingIdentity
        let x3fMode: X3fMode
        let whiteBalance: [Float]
        let lens: LensCorrectionSettings
        let mode: AIDenoiseMode
        init(_ file: URL, settings: Adjustments) throws {
            source = try RawWhiteBalanceCacheKey(file)
            isHDR = settings.isHDREditing
            processing = settings.processing
            x3fMode = settings.x3fMode
            whiteBalance = settings.aiWhiteBalanceSignature
            lens = settings.lensSettings
            mode = settings.aiDenoiseMode
        }
    }
    enum ResetBlockedReason: Equatable {
        case sourceUnavailable
        case geometryDraftActive
        case geometryDraftRequired
        case invalidDraftInputs
        case adjustment(EditorResetBlockedReason)
    }

    enum ResetPreparation: Equatable {
        case unchanged
        case prepared(PreparedReset)
        case blocked(ResetBlockedReason)
    }

    struct PreparedReset: Equatable {
        let scope: EditorResetScope
        let source: URL
        let identity: OriginalFileIdentity
        let revision: UUID
        let original: MacPhotoEditState
        let candidate: MacPhotoEditState
        let selectedFilmID: String
        let draft: MacGeometryDraft?
    }

    struct RenderWork: Equatable {
        let file: URL
        let settings: Adjustments
        let source: MacReferenceSource
        let lut: URL?
        let edge: Int?
        let pass: RenderPass
        let draftEpoch: UUID
        let editingGeometry: Bool
        let previewScope: MacExactPreviewCache.Scope?
        let includeClipping: Bool
    }

    var adjustmentNavigation: EditorAdjustmentNavigation {
        get { toolState.adjustmentNavigation }
        set {
            let oldValue = toolState.adjustmentNavigation
            toolState.adjustmentNavigation = newValue
            if quickPresetsVisible && (newValue.expandedGroup != .looks || oldValue.tool != newValue.tool) { closeQuickPresets(restoreExpansion: false) }
        }
    }
    var inspectorExpansion: DesktopInspectorExpansionState {
        get { toolState.inspectorExpansion }
        set { toolState.inspectorExpansion = newValue }
    }
    var inspectorExpansionMode: InspectorExpansionMode {
        toolState.inspectorExpansion.mode
    }
    var collapsedExclusiveTool: EditorAdjustmentTool? {
        get { toolState.collapsedExclusiveTool }
        set { toolState.collapsedExclusiveTool = newValue }
    }
    var localGroupExpanded: Bool {
        get { toolState.localGroupExpanded }
        set { toolState.localGroupExpanded = newValue }
    }
    var lastActiveLocalEditMode: MacLocalEditMode {
        get { toolState.lastActiveLocalEditMode }
        set { toolState.lastActiveLocalEditMode = newValue }
    }
    var macLightExposureExpanded: Bool {
        get { toolState.macLightExposureExpanded }
        set { toolState.macLightExposureExpanded = newValue }
    }
    var macLightTonesExpanded: Bool {
        get { toolState.macLightTonesExpanded }
        set { toolState.macLightTonesExpanded = newValue }
    }
    var inModalInspectorMode: Bool {
        localGroupExpanded || localEditMode != .none || geometryDraft != nil || quickPresetsVisible
    }
    var hasActiveInteractiveCurveOrGrading: Bool {
        isAdjustmentToolExpanded(.colorGrading) || isAdjustmentToolExpanded(.toneCurve)
    }
    func isAdjustmentGroupExpanded(_ group: EditorAdjustmentGroup) -> Bool {
        if group == .geometry {
            return !localGroupExpanded && localEditMode == .none && !quickPresetsVisible &&
                (geometryDraft != nil || (inspectorExpansion.mode == .exclusive && adjustmentNavigation.expandedGroup == .geometry))
        }
        return inspectorExpansion.isGroupExpanded(group, navigation: adjustmentNavigation, inModalMode: inModalInspectorMode)
    }
    func isAdjustmentToolExpanded(_ tool: EditorAdjustmentTool) -> Bool {
        if tool.isInlineSingleParameter {
            return isAdjustmentGroupExpanded(tool.group)
        }
        return inspectorExpansion.isToolExpanded(
            tool,
            navigation: adjustmentNavigation,
            collapsedTool: collapsedExclusiveTool,
            inModalMode: inModalInspectorMode
        )
    }
    func setInspectorExpansionMode(_ next: InspectorExpansionMode, persist: Bool = true) {
        let currentMode = toolState.inspectorExpansion.mode
        if persist {
            UserDefaults.standard.set(next.rawValue, forKey: InspectorExpansionMode.preferenceKey)
        }
        guard currentMode != next else { return }
        if !currentMode.allowsToolCoExpansion && next.allowsToolCoExpansion {
            let activeTool = toolState.adjustmentNavigation.tool
            let collapsed = collapsedExclusiveTool
            if toolState.adjustmentNavigation.expandedGroup == .light {
                macLightExposureExpanded = true
                macLightTonesExpanded = true
                if collapsed != nil && [.exposure, .contrast].contains(activeTool) {
                    macLightExposureExpanded = false
                }
            } else {
                macLightExposureExpanded = true
                macLightTonesExpanded = true
            }
        }
        var nav = toolState.adjustmentNavigation
        toolState.inspectorExpansion.setMode(
            next,
            navigation: &nav,
            inModalMode: inModalInspectorMode,
            collapsedTool: collapsedExclusiveTool,
            isHDREditing: settings.isHDREditing
        )
        toolState.adjustmentNavigation = nav
        if next.allowsToolCoExpansion {
            collapsedExclusiveTool = nil
        }
        cancelInactiveCanvasProbes()
    }
    var gpuModePreference: MacGPUModePreference {
        settingsState.gpuModePreference
    }
    func setGPUModePreference(_ next: MacGPUModePreference, persist: Bool = true, defaults: UserDefaults = .standard) {
        if persist {
            defaults.set(next.rawValue, forKey: MacGPUModePreference.preferenceKey)
        }
        let current = settingsState.gpuModePreference
        let currentCore = desiredEngineGPUMode
        guard current != next || currentCore != next.coreMode else { return }
        settingsState.gpuModePreference = next
        setDesiredEngineGPUMode(next.coreMode)
        batch?.setGPUMode(next.coreMode)
        viewportTileEngine.setGPUMode(next.coreMode)
        exactPreviewCache.useScope(nil)
        clearDetailTiles(evictCache: true)
        queue.async { [weak self] in
            guard let self else { return }
            self.originalCache = nil
            self.geometryReferenceCache = nil
            self.invalidateManagedEngine()
        }
        if file != nil {
            schedule(forceExact: true)
        }
    }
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
    var showingAnalogLicenseSheet = false
    var analogLicensePromptMessage: String?
    var analogLicenseVersion = 0
    @ObservationIgnored var resetReturnTool: EditorAdjustmentTool?
    @ObservationIgnored var resetReturnGeometryTab: MacGeometryTab?
    @ObservationIgnored var resetSource: URL?

    var settings: Adjustments {
        get { settingsState.settings }
        set {
            let oldValue = settingsState.settings
            settingsState.settings = newValue
            if !updatingMetadata && oldValue != newValue {
                edited()
                if sharpenMaskPreviewActive && (oldValue.sharpenV2Settings.radius != newValue.sharpenV2Settings.radius ||
                    oldValue.sharpenV2Settings.masking != newValue.sharpenV2Settings.masking) {
                    refreshSharpenMaskPreviewIfNeeded()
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
                        refreshMaskOverlayIfNeeded()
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
        // 一次提交显影身份和兼容设置，保存与预览始终使用同一候选状态。
        next.selectX3fMode(mode)
        settings = next
    }
    // 运行时解码源能力（不落盘）：仅在核心报告支持捕获锐化（Bayer / X-Trans）时显示 RAW 细节优化开关。
    var rawSourceSupportsDetail: Bool? = nil

    var showsProcessingVersionPicker: Bool {
        !settings.isHDREditing || sourceIsBayerHDR
    }

    private var effectiveRawSourceSupportsDetail: Bool {
        if settings.isHDREditing {
            return sourceIsBayerHDR && (rawHDRSource?.supportsRawDetail ?? (rawSourceSupportsDetail ?? false))
        }
        return rawSourceSupportsDetail ?? false
    }

    // 显示与可用规则与 iOS 共用 EditorAdjustmentRules，Mac 只补充自己的来源判断和几何草稿锁。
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
        // 与 X3F 显影一样整体提交，撤销历史与保存走同一条设置路径。
        var next = settings
        next.rawDetail = on
        settings = next
    }

    var dngEmbeddedProfiles: [DngEmbeddedProfileEntry] {
        get { documentState.dngEmbeddedProfiles }
        set { documentState.dngEmbeddedProfiles = newValue }
    }
    var importedInputProfiles: [StoredCameraInputProfileRecord] {
        get { documentState.importedInputProfiles }
        set { documentState.importedInputProfiles = newValue }
    }
    var inputProfileError: String? {
        get { documentState.inputProfileError }
        set { documentState.inputProfileError = newValue }
    }
    var showsCameraInputProfileControls: Bool {
        EditorAdjustmentRules.showsCameraInputProfileControls(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            sourceSupportsInputProfile: effectiveRawSourceSupportsDetail
        )
    }
    var canEditCameraInputProfile: Bool {
        EditorAdjustmentRules.canEditCameraInputProfile(
            isRawSource: file != nil && !RenderEngine.isRasterInput(file),
            isX3fSource: RenderEngine.isX3fInput(file),
            settings: settings,
            locked: geometryDraft != nil || exporting || aiState.isRunning,
            sourceSupportsInputProfile: effectiveRawSourceSupportsDetail
        )
    }
    var inputProfileMissing: Bool {
        documentState.inputProfileMissing
    }

    func refreshInputProfileStatus() {
        guard !settings.isHDREditing, settings.processing == .v4,
              let ip = settings.inputProfile, ip.source == .dcpFile else {
            documentState.inputProfileMissing = false
            return
        }
        let rev = sourceRevision
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let isMissing = CameraInputProfileLibrary.resolveURLIfValid(for: ip) == nil
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == rev, self.settings.inputProfile == ip else { return }
                self.documentState.inputProfileMissing = isMissing
            }
        }
    }

    func refreshInputProfileOptions(force: Bool = false) {
        refreshInputProfileStatus()
        guard let url = file, !RenderEngine.isRasterInput(url), !RenderEngine.isX3fInput(url) else {
            dngEmbeddedProfiles = []
            importedInputProfiles = []
            documentState.inputProfileCatalogRevision = nil
            return
        }
        let rev = sourceRevision
        if !force, documentState.inputProfileCatalogRevision == rev { return }
        documentState.inputProfileCatalogRevision = rev
        let isDng = url.pathExtension.lowercased() == "dng"
        let currentCamera = settings.inputProfile?.uniqueCameraModel
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let dngList: [DngEmbeddedProfileEntry] = isDng
                ? ((try? CameraInputProfileBridge.listDngEmbeddedProfiles(dngURL: url)) ?? [])
                : []
            let cameraModel = dngList.first?.uniqueCameraModel.isEmpty == false
                ? dngList.first?.uniqueCameraModel
                : currentCamera
            let imported = CameraInputProfileStore.listImportedProfiles(matchingCameraModel: cameraModel)
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == rev else { return }
                self.dngEmbeddedProfiles = dngList
                self.importedInputProfiles = imported
            }
        }
    }

    func selectEmbeddedMatrixInputProfile() {
        guard canEditCameraInputProfile else { return }
        inputProfileError = nil
        guard settings.inputProfile != nil else { return }
        var next = settings
        next.inputProfile = nil
        settings = next
        refreshInputProfileStatus()
    }

    func selectDngEmbeddedInputProfile(index: Int) {
        guard canEditCameraInputProfile,
              let entry = dngEmbeddedProfiles.first(where: { $0.dngProfileIndex == index }) else { return }
        inputProfileError = nil
        let existing = settings.inputProfile
        var next = settings
        next.inputProfile = CameraInputProfileSettings(
            source: .dngEmbedded,
            sha256: entry.sha256.isEmpty ? nil : entry.sha256,
            dngProfileIndex: entry.dngProfileIndex,
            profileName: entry.profileName.isEmpty ? nil : entry.profileName,
            uniqueCameraModel: entry.uniqueCameraModel.isEmpty ? nil : entry.uniqueCameraModel,
            hueSatMap: existing?.hueSatMap ?? true,
            lookTable: existing?.lookTable ?? true,
            toneCurve: existing?.toneCurve ?? false
        )
        settings = next
        refreshInputProfileStatus()
    }

    func selectImportedInputProfile(_ record: StoredCameraInputProfileRecord) {
        guard canEditCameraInputProfile, let file else { return }
        inputProfileError = nil
        let url = CameraInputProfileStore.assetURL(forSHA256: record.sha256)
        do {
            let info = try CameraInputProfileBridge.probe(dcpURL: url, rawURL: file)
            guard info.matchesRaw else {
                let code = info.rawErrorCode == .ok ? CameraInputProfileErrorCode.cameraModelMismatch : info.rawErrorCode
                inputProfileError = CameraInputProfileStoreError.incompatible(code).localizedMessage
                return
            }
            let existing = settings.inputProfile
            var next = settings
            next.inputProfile = CameraInputProfileSettings(
                source: .dcpFile,
                sha256: record.sha256,
                dngProfileIndex: nil,
                profileName: record.displayName,
                uniqueCameraModel: record.uniqueCameraModel.isEmpty ? nil : record.uniqueCameraModel,
                hueSatMap: existing?.hueSatMap ?? true,
                lookTable: existing?.lookTable ?? true,
                toneCurve: existing?.toneCurve ?? false
            )
            settings = next
        } catch let error as CameraInputProfileStoreError {
            inputProfileError = error.localizedMessage
        } catch {
            inputProfileError = CameraInputProfileStoreError.probeFailed(.malformed).localizedMessage
        }
    }

    func importCameraInputProfilePanel() {
        guard canEditCameraInputProfile, let file else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("选择相机 DCP 配置文件")
        if let dcpType = UTType(filenameExtension: "dcp", conformingTo: .data) {
            panel.allowedContentTypes = [dcpType]
        }
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let selectedURL = panel.url else { return }
        importCameraInputProfile(from: selectedURL, for: file)
    }

    func importCameraInputProfile(from sourceURL: URL, for rawURL: URL) {
        inputProfileError = nil
        do {
            let installed = try CameraInputProfileStore.install(from: sourceURL, matchingRawURL: rawURL)
            var next = settings
            next.inputProfile = installed.settings
            settings = next
            refreshInputProfileOptions(force: true)
        } catch let error as CameraInputProfileStoreError {
            inputProfileError = error.localizedMessage
        } catch {
            inputProfileError = CameraInputProfileStoreError.ioFailed.localizedMessage
        }
    }

    func setInputProfileHueSatMap(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.hueSatMap != on else { return }
        ip.hueSatMap = on
        var next = settings
        next.inputProfile = ip
        settings = next
    }

    func setInputProfileLookTable(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.lookTable != on else { return }
        ip.lookTable = on
        var next = settings
        next.inputProfile = ip
        settings = next
    }

    func setInputProfileToneCurve(_ on: Bool) {
        guard canEditCameraInputProfile, var ip = settings.inputProfile, ip.toneCurve != on else { return }
        ip.toneCurve = on
        var next = settings
        next.inputProfile = ip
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
    @ObservationIgnored var geometryDraftEntryResult: RenderedImage?
    @ObservationIgnored var geometryDraftEntryNeutral: RenderedImage?
    @ObservationIgnored var geometryDraftEpoch = UUID()
    @ObservationIgnored var geometryDepartureAction: (() -> Void)?
    @ObservationIgnored var geometryDepartureStay: (() -> Void)?
    @ObservationIgnored var geometryDraftEntrySaveError: String?
    @ObservationIgnored var geometryDraftSaveFailed = false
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
        guard let draft = geometryDraft else { return settings }
        var preview = settings
        preview.setGeometrySettings(draft.previewGeometry)
        preview.lensCorrection = draft.lens == LensCorrectionSettings() ? nil : draft.lens
        return preview
    }
    @ObservationIgnored var updatingMetadata = false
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
    let recentLooksURL: URL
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
    @ObservationIgnored var previewLongEdge = 2000
    @ObservationIgnored var renderPreviewLongEdge = 2000
    @ObservationIgnored var wbProbeDisplayLongEdge: Int?
    enum CanvasProbeKind {
        case hsl, curve, whiteBalance, pointColor, maskRange, inspectionPin
    }

    func deactivateOtherCanvasProbes(keeping active: CanvasProbeKind) {
        if active != .inspectionPin && toolState.inspection.pinModeEnabled {
            toolState.inspection.pinModeEnabled = false
        }
        if active != .hsl && toolState.hslTargetEnabled {
            cancelHSLTarget()
            toolState.hslTargetEnabled = false
        }
        if active != .curve && toolState.curveTargetEnabled {
            cancelCurveTarget()
            toolState.curveTargetEnabled = false
        }
        if active != .whiteBalance && toolState.wbEyedropperEnabled {
            cancelWBProbe()
            toolState.wbEyedropperEnabled = false
        }
        if active != .pointColor && toolState.pointColorEyedropperEnabled {
            cancelPointColorEyedropper()
        }
        if active != .maskRange && toolState.maskRangeEyedropperEnabled {
            cancelMaskRangeEyedropper()
        }
    }

    var hslTargetEnabled: Bool {
        get { toolState.hslTargetEnabled }
        set {
            let wasEnabled = toolState.hslTargetEnabled
            toolState.hslTargetEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .hsl) }
        }
    }
    var hslTargetAxis: HSLAxis {
        get { toolState.hslTargetAxis }
        set { toolState.hslTargetAxis = newValue }
    }
    var hslTargetInteraction: HSLTargetInteraction {
        get { toolState.hslTargetInteraction }
        set { toolState.hslTargetInteraction = newValue }
    }
    var hslTargetPoint: CGPoint? {
        get { toolState.hslTargetPoint }
        set { toolState.hslTargetPoint = newValue }
    }
    var hslTargetNotice: HSLTargetAvailability? {
        get { toolState.hslTargetNotice }
        set { toolState.hslTargetNotice = newValue }
    }
    var inspection: InspectionSessionState {
        get { toolState.inspection }
        set {
            let oldValue = toolState.inspection
            toolState.inspection = newValue
            if !oldValue.pinModeEnabled && newValue.pinModeEnabled {
                deactivateOtherCanvasProbes(keeping: .inspectionPin)
            }
        }
    }
    var sourceNativeSize: CGSize?
    enum WBProbeNotice: Equatable { case overexposed, outside, stale, unavailable, failed }
    var wbEyedropperEnabled: Bool {
        get { toolState.wbEyedropperEnabled }
        set {
            let wasEnabled = toolState.wbEyedropperEnabled
            toolState.wbEyedropperEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .whiteBalance) }
        }
    }
    var wbProbeSampling: Bool {
        get { toolState.wbProbeSampling }
        set { toolState.wbProbeSampling = newValue }
    }
    var wbProbeNotice: WBProbeNotice? {
        get { toolState.wbProbeNotice }
        set { toolState.wbProbeNotice = newValue }
    }
    var pointColorEyedropperEnabled: Bool {
        get { toolState.pointColorEyedropperEnabled }
        set {
            let wasEnabled = toolState.pointColorEyedropperEnabled
            toolState.pointColorEyedropperEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .pointColor) }
        }
    }
    var selectedPointColorSwatchIndex: Int {
        get { settingsState.selectedPointColorSwatchIndex }
        set { settingsState.selectedPointColorSwatchIndex = newValue }
    }
    var selectedSelectiveColorBandIndex: Int {
        get { settingsState.selectedSelectiveColorBandIndex }
        set { settingsState.selectedSelectiveColorBandIndex = newValue }
    }
    @ObservationIgnored var hslTargetHistoryActive = false
    @ObservationIgnored var hslPendingKeyDelta: Double = 0
    var curveTargetEnabled: Bool {
        get { toolState.curveTargetEnabled }
        set {
            let wasEnabled = toolState.curveTargetEnabled
            toolState.curveTargetEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .curve) }
        }
    }
    var curveTargetChannel: ToneCurveChannel {
        get { toolState.curveTargetChannel }
        set { toolState.curveTargetChannel = newValue }
    }
    var curveTargetInteraction: CurveTargetInteraction {
        get { toolState.curveTargetInteraction }
        set { toolState.curveTargetInteraction = newValue }
    }
    var curveTargetPoint: CGPoint? {
        get { toolState.curveTargetPoint }
        set { toolState.curveTargetPoint = newValue }
    }
    var curveTargetNotice: HSLTargetAvailability? {
        get { toolState.curveTargetNotice }
        set { toolState.curveTargetNotice = newValue }
    }
    @ObservationIgnored var curveTargetHistoryActive = false
    @ObservationIgnored var curvePendingKeyDelta: Double = 0
    @ObservationIgnored var hslAcceptedRequest: RenderRequest<RenderWork>?
    @ObservationIgnored var hslAcceptedSettings: Adjustments?
    @ObservationIgnored var hslSourceRevision: UInt64 = 1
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
            InspectionOverlayRenderer.shared.clear()
            viewportTileEngine.reset(forNewSource: true)
            activeDetailRequest = nil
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
            clearMaskOverlayCache()
            clearOpeningPreview()
            clearReferenceView(evictCache: true)
            clearFocusPointCache()
            documentState.dngEmbeddedProfiles = []
            documentState.importedInputProfiles = []
            documentState.inputProfileError = nil
            documentState.inputProfileMissing = false
            documentState.inputProfileCatalogRevision = nil
        }
    }
    var file: URL? {
        get { documentState.file }
        set {
            documentState.file = newValue
            if newValue == nil {
                clearOpeningPreview()
                clearReferenceView(evictCache: true)
                clearFocusPointCache()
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
    @ObservationIgnored var pendingOpenID = UUID()
    var neutral: RenderedImage? {
        get { canvasState.neutral }
        set { canvasState.neutral = newValue }
    }
    var result: RenderedImage? {
        get { canvasState.result }
        set {
            canvasState.result = newValue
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
            statusStateSlice.busy = newValue
            if oldValue && !newValue { resumeResetToolIfReady() }
        }
    }
    var autoExposing: Bool {
        get { statusStateSlice.autoExposing }
        set { statusStateSlice.autoExposing = newValue }
    }
    @ObservationIgnored var editRevision = UUID() { didSet {
        cancelProcessingMigration()
        exactPreviewCache.useScope(nil)
        if quickPresetState.isPreparing { cancelQuickPreset() }
        if collectionExportPreparing { cancelCollectionExportPreparation() }
    } }
    var exporting: Bool {
        get { exportState.exporting }
        set { exportState.exporting = newValue }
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
    let aiModelManager: AIModelPackageManager
    let aiModelAccessTracker: AIModelAccessTracker
    @ObservationIgnored private var aiModelStateCancellable: AnyCancellable?
    @ObservationIgnored private var aiModelAccessCancellable: AnyCancellable?
    var aiIdentity: AIWorkIdentity?
    var aiGeneration = UUID()
    var aiPreparation: AIPreparation?
    var aiDebounce: DispatchWorkItem?
    var aiManuallyRequested = false
    var aiRequiresExplicitRetry = false
    // 全窗口串行化，避免多个整图推理同时争用内存。
    static let aiQueue = DispatchQueue(label: "rawlab.ai.prepare", qos: .utility)
    static let sharedAIModelManager = AIModelPackageManager(
        store: RenderEngine.aiModelStore,
        isRuntimeSupported: {
            #if arch(arm64)
            return RenderEngine.aiAvailable
            #else
            return false
            #endif
        },
        isHardwareAvailable: { RenderEngine.aiHardwareAvailable },
        overrideProvider: { RenderEngine.resolvedAIModelOverride },
        bundledProvider: { RenderEngine.bundledAIModel }
    )
    var prepareAIOperation: (URL, Adjustments, AIPreparation) throws -> Void = {
        try RenderEngine().prepareAI($0, settings: $1, progress: $2)
    }
    var aiModelDownloadVisible: Bool {
        aiModelPackageState != .unavailable
    }
    var hasAIModel: Bool {
        aiModelPackageState.isInstalled || RenderEngine.resolvedAIModelDirectory != nil
    }
    var aiControlsVisible: Bool {
        if settings.isHDREditing {
            return settings.hdrCameraAIEnabled || (RenderEngine.hdrCameraAIAvailable && (hasAIModel || aiModelDownloadVisible) &&
                RenderEngine.isHDRCameraAICandidate(info: rawHDRSource, settings: settings))
        }
        return RenderEngine.aiAvailable || settings.aiDenoiseEnabled
    }
    var canStartAI: Bool {
        if settings.isHDREditing {
            return RenderEngine.hdrCameraAIAvailable && hasAIModel &&
                RenderEngine.isHDRCameraAICandidate(info: rawHDRSource, settings: settings) &&
                !exporting && geometryDraft == nil && !aiModelPackageState.isBusy
        }
        return file != nil && !RenderEngine.isRasterInput(file) && RenderEngine.aiAvailable &&
            RenderEngine.aiHardwareAvailable &&
            !(RenderEngine.isX3fInput(file) && settings.x3fMode == .normal) &&
            hasAIModel && !exporting && geometryDraft == nil && !aiModelPackageState.isBusy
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
        set { canvasState.previewOutdated = newValue }
    }
    var error: String? {
        get { statusStateSlice.error }
        set {
            statusStateSlice.error = newValue
            if newValue != nil { clearOpeningPreview() }
        }
    }
    var lookImportReport: String? {
        get { statusStateSlice.lookImportReport }
        set { statusStateSlice.lookImportReport = newValue }
    }
    enum Status {
        case none, applied(Int), interactive(Int, Int), preview(Int, Int, original: Bool), exported(String)
    }
    var statusState: Status {
        get { statusStateSlice.statusState }
        set { statusStateSlice.statusState = newValue }
    }
    var status: String {
        switch statusState {
        case .none: return ""
        case .applied(let count): return L10n.format("已将当前设置应用到 %@ 张照片", String(count))
        case .interactive(let width, let height):
            return settings.isHDREditing ? L10n.format("交互预览… %@ × %@ · HDR",String(width),String(height)) :
                L10n.format("交互预览… %@ × %@ · sRGB", String(width), String(height))
        case .preview(let width, let height, let original):
            return "\(original ? L10n.text("原尺寸") : L10n.text("预览")) \(width) × \(height) · \(settings.isHDREditing ? "HDR" : "sRGB")"
        case .exported(let name): return L10n.format("已导出：%@", name)
        }
    }
    var saveStatusKey: String {
        get { statusStateSlice.saveStatusKey }
        set { statusStateSlice.saveStatusKey = newValue }
    }
    // Q3/Q4：粘贴面板内嵌的一次性提示（按实际应用结果过滤），不随状态条 3 秒超时消失。
    var adjustmentPasteNotices: [AdjustmentTransferNotice] {
        get { statusStateSlice.adjustmentPasteNotices }
        set { statusStateSlice.adjustmentPasteNotices = newValue }
    }
    @ObservationIgnored var pendingSDRFallbackNotice = false
    @ObservationIgnored var sourceUsesSDRFallback = false
    @ObservationIgnored var probeHDRSource: HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) }
    @ObservationIgnored var probeCameraRAWSource: (URL, sony2fuji_processing_version) throws -> HDRSourceInfo? = {
        try HDRSourceInfo.probeRAW($0, processing: $1)
    }
    @ObservationIgnored var probedCameraRAWCache: (source: MacReferenceSource, processing: sony2fuji_processing_version, info: HDRSourceInfo?)?
    var saveStatus: String { L10n.text(saveStatusKey) }
    var saveError: String? {
        get { statusStateSlice.saveError }
        set { statusStateSlice.saveError = newValue }
    }
    var batch: BatchExportModel? {
        get { exportState.batch }
        set { exportState.batch = newValue }
    }
    var batchSelection: BatchSelectionSession<String> {
        get { exportState.batchSelection }
        set { exportState.batchSelection = newValue }
    }
    var batchSelectionPhotos: [String: MacCollectionPhoto] {
        get { exportState.batchSelectionPhotos }
        set { exportState.batchSelectionPhotos = newValue }
    }
    var collectionExportPreparing: Bool {
        get { exportState.collectionExportPreparing }
        set { exportState.collectionExportPreparing = newValue }
    }
    var collectionExportReview: MacCollectionExportReview? {
        get { exportState.collectionExportReview }
        set { exportState.collectionExportReview = newValue }
    }
    var collectionExportError: String? {
        get { exportState.collectionExportError }
        set { exportState.collectionExportError = newValue }
    }
    @ObservationIgnored var collectionExportGeneration = UUID()
    let collectionExportQueue = DispatchQueue(label: "rawlab.collection.prepare", qos: .userInitiated)
    @ObservationIgnored var prepareCollectionExportOperation: (MacCollectionExportPreparation) throws -> MacCollectionExportReview = { try $0.prepare() }
    var collectionError: String? {
        get { exportState.collectionError }
        set { exportState.collectionError = newValue }
    }
    var exportLongEdge: Int? {
        get { exportState.exportLongEdge }
        set { exportState.exportLongEdge = newValue }
    }
    var exportOutputSharpening: OutputSharpening {
        get { exportState.exportOutputSharpening }
        set { exportState.exportOutputSharpening = newValue }
    }
    var exportTiffCompression: TiffCompression {
        get { exportState.exportTiffCompression }
        set { exportState.exportTiffCompression = newValue }
    }
    var exportColorSpace: ExportColorSpace {
        get { exportState.exportColorSpace }
        set { exportState.exportColorSpace = newValue }
    }
    let queue = DispatchQueue(label: "rawlab.render", qos: .userInitiated)
    let debounceQueue = DispatchQueue(label: "rawlab.render.debounce", qos: .userInitiated)
    @ObservationIgnored var scheduler = RenderScheduler<RenderWork>()
    @ObservationIgnored private let renderSupersedeLock = NSLock()
    @ObservationIgnored private var latestSubmittedRenderID = 0
    @ObservationIgnored private var renderInvalidationEpoch: UInt64 = 0

    func submitScheduledRender(_ work: RenderWork, fileID: String, pass: RenderPass) -> RenderRequest<RenderWork> {
        let req = scheduler.submit(work, fileID: fileID, pass: pass)
        renderSupersedeLock.withLock { latestSubmittedRenderID = req.id }
        return req
    }

    func invalidateScheduledRenders() {
        scheduler.invalidatePending()
        renderSupersedeLock.withLock { renderInvalidationEpoch &+= 1 }
    }

    func currentRenderInvalidationEpoch() -> UInt64 {
        renderSupersedeLock.withLock { renderInvalidationEpoch }
    }

    func isRenderRequestSuperseded(_ requestID: Int, invalidationEpoch: UInt64) -> Bool {
        renderSupersedeLock.withLock {
            latestSubmittedRenderID != requestID || renderInvalidationEpoch != invalidationEpoch
        }
    }
    @ObservationIgnored var debounceTimer: DispatchSourceTimer?
    @ObservationIgnored var immediateRenderScheduled = false
    @ObservationIgnored var viewportResizeWork: DispatchWorkItem?
    @ObservationIgnored var workerActive = false
    @ObservationIgnored private let focusPointEngineLock = NSLock()
    @ObservationIgnored private weak var _focusPointEngine: RenderEngine?
    var focusPointSessionEngine: RenderEngine? {
        focusPointEngineLock.withLock { _focusPointEngine }
    }
    @ObservationIgnored var engine: RenderEngine? {
        didSet {
            focusPointEngineLock.withLock { _focusPointEngine = engine }
        }
    }
    // 仅在渲染队列访问：记录由 EditorModel 自行创建的默认引擎，避免外部/测试注入的自定义配置引擎被静默替换。
    @ObservationIgnored private var managedEngineID: ObjectIdentifier?
    @ObservationIgnored private let engineConfigLock = NSLock()
    @ObservationIgnored private var _desiredEngineGPUMode: sony2fuji_gpu_mode = MacGPUModePreference.current().coreMode
    var desiredEngineGPUMode: sony2fuji_gpu_mode {
        engineConfigLock.withLock { _desiredEngineGPUMode }
    }
    private func setDesiredEngineGPUMode(_ mode: sony2fuji_gpu_mode) {
        engineConfigLock.withLock { _desiredEngineGPUMode = mode }
    }
    // 与请求调度器一样，仅主线程访问。
    @ObservationIgnored var exactPreviewCache = MacExactPreviewCache()
    // 仅渲染队列读写；主线程使用已发布的来源身份。
    @ObservationIgnored var acceptedOriginalSource: MacReferenceSource?
    @ObservationIgnored var originalCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?
    @ObservationIgnored var geometryReferenceCache: (key: MacNeutralReferenceKey, frame: RenderedImage)?
    @ObservationIgnored var editStore: MacEditPersistence? {
        didSet {
            if editStore !== oldValue {
                adjustmentSession = editStore.map(AdjustmentTransferSession.init)
                committedEdit = nil
                unsettledAsyncCommitTokens.removeAll()
                pendingExternalReload = nil
                deferredExternalEditsCheck = false
                deferredExternalReloadAccept = false
            }
        }
    }
    @ObservationIgnored var adjustmentSession: AdjustmentTransferSession?
    @ObservationIgnored var committedEdit: MacPhotoEditRecord?
    @ObservationIgnored var unsettledAsyncCommitTokens: [UUID] = []
    var hasPendingEditCommits: Bool {
        _ = documentState.pendingEditCommitRevision
        return editStore?.hasPendingCommits == true || adjustmentSession?.hasPendingCommits == true
    }
    @ObservationIgnored private(set) var lookInvalidationDiagnostics: [String] = []
    func recordLookInvalidationDiagnostics(_ messages: [String]) {
        guard !messages.isEmpty else { return }
        lookInvalidationDiagnostics = messages
    }
    var processingMigrationReceipt: ProcessingMigrationReceipt<MacPhotoEditState>? {
        get { documentState.processingMigrationReceipt }
        set { documentState.processingMigrationReceipt = newValue }
    }
    var matchingProcessing: Bool {
        get { documentState.matchingProcessing }
        set { documentState.matchingProcessing = newValue }
    }
    @ObservationIgnored var processingMigrationCancellation: ProcessingMigrationCancellation?
    @ObservationIgnored var processingMigrationAttemptSource: UUID?
    @ObservationIgnored var pendingAllResetRevision: UUID?
    @ObservationIgnored var pendingMigrationClearToken: UUID?
    static let processingMigrationQueue = DispatchQueue(label: "rawlab.processing-migration", qos: .utility)
    @ObservationIgnored var interactionEntry: MacPhotoEditState?
    @ObservationIgnored var interactionWasDirty = false
    var completedEditPreview: (record: MacPhotoEditRecord, image: CGImage)? {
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
        set { documentState.adjustmentSheet = newValue }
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
    @ObservationIgnored var maskOverlayRequestEpoch: UInt64 = 0
    @ObservationIgnored var maskOverlayLoading = false
    @ObservationIgnored var activeMaskBrushEntrySelection: (layerID: String?, componentID: String?)?
    @ObservationIgnored var activeMaskBrushLayerHasAdjustments = false
    @ObservationIgnored var activeMaskBrushLastInteractiveRenderTime: CFAbsoluteTime = 0
    @ObservationIgnored var activeMaskBrushOtherPointsCount = 0
    @ObservationIgnored var activeSpotHealStrokeID: String?
    @ObservationIgnored var activeSpotHealStrokeRawPoints: [SpotHealPoint] = []
    private let sharpenMaskQueue = DispatchQueue(label: "rawlab.sharpen-mask-preview", qos: .userInteractive)
    @ObservationIgnored private var sharpenMaskRequestEpoch: UInt64 = 0
    @ObservationIgnored private var cachedMaskSourceFrameID: ObjectIdentifier?
    @ObservationIgnored private var cachedMaskSourceSize: (width: Int, height: Int) = (0, 0)
    @ObservationIgnored private var cachedMaskSourceData: Data?
    var sharpenMaskCacheBytes: Int { cachedMaskSourceData?.count ?? 0 }
    @ObservationIgnored private var memoryPressureSource: DispatchSourceMemoryPressure?
    var adjustmentSheetInCollection: Bool {
        get { documentState.adjustmentSheetInCollection }
        set { documentState.adjustmentSheetInCollection = newValue }
    }
    @ObservationIgnored var adjustmentSheetPayload: AdjustmentTransferPayload?
    @ObservationIgnored var adjustmentSheetPreset: AdjustmentPreset?
    @ObservationIgnored var adjustmentSheetStartsPresetSave = false
    @ObservationIgnored var adjustmentSheetTargets: [URL]?
    @ObservationIgnored var adjustmentSheetExcludedSource: String?
    @ObservationIgnored var adjustmentSheetExcludedIdentity: String?
    @ObservationIgnored var pendingAdjustmentHistory: AdjustmentHistoryRequest?
    var independentRecipeLookIDs: Set<String> {
        get { settingsState.independentRecipeLookIDs }
        set { settingsState.independentRecipeLookIDs = newValue }
    }
    var masterRecipePreviews: [String: NSImage] {
        get { settingsState.masterRecipePreviews }
        set { settingsState.masterRecipePreviews = newValue }
    }
    @ObservationIgnored var masterRecipePreviewCache = MasterRecipePreviewCache<NSImage>()
    @ObservationIgnored var masterRecipePreviewPanelVisible = false
    @ObservationIgnored var masterRecipePreviewDebounce: DispatchWorkItem?
    @ObservationIgnored var masterRecipePreviewRunning = false
    @ObservationIgnored var masterRecipePreviewQueue: [MasterRecipe] = []
    @ObservationIgnored var masterRecipePreviewBatchKey: MasterRecipePreviewKey?
    @ObservationIgnored var masterRecipePreviewBatchGeneration: UInt64 = 0
    var adjustmentOutcomes: [AdjustmentTransferOutcome] {
        get { documentState.adjustmentOutcomes }
        set { documentState.adjustmentOutcomes = newValue }
    }
    @ObservationIgnored var lastAdjustmentTransaction: UUID?
    @ObservationIgnored var presetStore: AdjustmentPresetStore
    var quickPresetsVisible: Bool {
        get { documentState.quickPresetsVisible }
        set { documentState.quickPresetsVisible = newValue }
    }
    var quickPresetState: QuickPresetState {
        get { documentState.quickPresetState }
        set { documentState.quickPresetState = newValue }
    }
    @ObservationIgnored var quickPresetGeneration = UUID()
    let quickPresetQueue = DispatchQueue(label: "rawlab.preset.prepare", qos: .userInitiated)
    @ObservationIgnored var prepareQuickPresetOperation: (AdjustmentTransferSession, AdjustmentTransferPayload, [AdjustmentTransferTarget]) throws -> PreparedAdjustmentTransfer = {
        try $0.prepare(payload: $1, targets: $2, action: .preset)
    }
    @ObservationIgnored var confirmUnusableRecordReset: ((URL, String) -> Bool)?
    static let defaultEditedThumbnailCacheDirectory: URL = FileManager.default
        .urls(for: .cachesDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("RawLab/EditedPhotoPreviews", isDirectory: true)
    static let didClearEditedThumbnailCacheNotification = Notification.Name("RawLabMac.EditorModel.didClearEditedThumbnailCache")
    let editDirectory: URL
    let presetDirectory: URL
    let editedThumbnailCacheDirectory: URL
    let batchJournal: MacBatchJournal
    @ObservationIgnored var updateJournalLoadFailed = false
    @ObservationIgnored var saveWork: DispatchWorkItem?
    @ObservationIgnored var dirty = false
    var pendingExternalReload: PendingExternalReload? {
        get { documentState.pendingExternalReload }
        set { documentState.pendingExternalReload = newValue }
    }
    var presetLibraryRevision: UInt64 {
        get { settingsState.presetLibraryRevision }
        set { settingsState.presetLibraryRevision = newValue }
    }
    var dismissedExternalReloadFingerprints: Set<FileStatFingerprint> = []
    var deferredExternalEditsCheck = false
    var deferredExternalReloadAccept = false
    var externalStoreWatcher: ExternalStoreFileWatcher?
    var lookLibrary: LookLibrary?
    let onUsage: (UsageEvent) -> Void
    var pendingImportEvent = false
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
    var missingFilm: Bool { !settings.isHDREditing && !selectedFilmID.isEmpty && (selectedFilm == nil || !FileManager.default.isReadableFile(atPath: selectedFilm!.url.path)) }
    var missingMasterRecipe: Bool {
        guard !settings.isHDREditing, settings.masterRecipeID != nil else { return false }
        return selectedMasterRecipe?.isLookAvailable(forSettingsVersion: settings.recipeSettingsVersion) != true
    }
    var lookDegradationNotice: String? {
        (missingFilm || missingMasterRecipe)
            ? L10n.text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。")
            : nil
    }
    private var canChangePhotoSettings: Bool {
        file != nil && !busy && !importing && !exporting && !aiState.isRunning && !lookLibraryBusy &&
            !missingFilm && !missingMasterRecipe && geometryDraft == nil
    }
    var canApplySettings: Bool { canChangePhotoSettings && result != nil && !previewOutdated }
    var canApplyHDRCameraDevelopment: Bool {
        canApplySettings || (canChangePhotoSettings && settings.hdr?.cameraDevelopmentSettings.cameraProfile != nil)
    }
    var canExport: Bool { canApplySettings && (!settings.isHDREditing || settings.hdr?.missingResourceMessage == nil) }


    init(lookDirectory: URL = LookLibrary.defaultDirectory,
         editDirectory: URL = MacEditPersistence.defaultDirectory,
         batchDirectory: URL = MacBatchJournal.defaultDirectory,
         presetDirectory: URL = AdjustmentPresetStore.defaultDirectory,
         editedThumbnailCacheDirectory: URL = EditorModel.defaultEditedThumbnailCacheDirectory,
         aiModelManager: AIModelPackageManager = EditorModel.sharedAIModelManager,
         aiModelAccessTracker: AIModelAccessTracker = .shared,
         onUsage: @escaping (UsageEvent) -> Void = { _ in }) {
        RawLabNativeBootstrap.registerAll()
        self.aiModelManager = aiModelManager
        self.aiModelAccessTracker = aiModelAccessTracker
        recentLooksURL = editDirectory.appendingPathComponent("recent-looks.json")
        self.onUsage = onUsage
        self.editDirectory = editDirectory
        self.presetDirectory = presetDirectory
        self.editedThumbnailCacheDirectory = editedThumbnailCacheDirectory
        let initialGPUMode = MacGPUModePreference.current()
        settingsState.gpuModePreference = initialGPUMode
        _desiredEngineGPUMode = initialGPUMode.coreMode
        viewportTileEngine.setGPUMode(initialGPUMode.coreMode)
        presetStore = AdjustmentPresetStore(directory: presetDirectory)
        batchJournal = MacBatchJournal(directory: batchDirectory)
        aiModelPackageState = aiModelManager.state
        recentLooks = RecentLooks.load(from: recentLooksURL)
        independentRecipeLookIDs.formUnion(recentLooks.ids.filter { $0.hasPrefix("recipe-lut:") })
        do {
            let library = try LookLibrary(directory: lookDirectory)
            lookLibrary = library
            unreadableLooks = library.unreadableLooks
            films += library.looks.map { Film(name: $0.name, url: library.url(for: $0), managedID: $0.id, colorNotice: $0.colorNotice, isCompatibility: $0.isCompatibility) }
            pruneRecentLooks()
        } catch {
            self.error = error.localizedDescription
        }
        selectedFilmID = ""
        do { editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics) }
        catch {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .editPersistence, stage: "openStore")
            saveError = L10n.format("无法读取调整记录：%@", String(describing: error.localizedDescription))
        }
        do {
            if let job = try batchJournal.load() {
                attachBatch(job)
            } else if let quarantined = batchJournal.consumeQuarantinedError() {
                self.error = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription))
            }
        } catch { updateJournalLoadFailed = true; self.error = L10n.format("无法读取上次批量任务：%@", String(describing: error.localizedDescription)) }
        let timer = DispatchSource.makeTimerSource(queue: debounceQueue)
        timer.setEventHandler { [weak self] in
            DispatchQueue.main.async { [weak self] in self?.launchNextRender() }
        }
        timer.resume()
        debounceTimer = timer
        startExternalStoreWatcher()
        let pressureSource = DispatchSource.makeMemoryPressureSource(eventMask: [.warning, .critical], queue: .main)
        pressureSource.setEventHandler { [weak self] in self?.reclaimPreviewCaches() }
        pressureSource.resume()
        memoryPressureSource = pressureSource
        aiModelManager.refresh()
        aiModelPackageState = aiModelManager.state
        aiModelStateCancellable = aiModelManager.$state.dropFirst().sink { [weak self] newState in
            guard let self else { return }
            let previousDirectory = Self.installedAIModelDirectory(for: self.aiModelPackageState)
            let nextDirectory = Self.installedAIModelDirectory(for: newState)
            self.aiModelPackageState = newState
            if previousDirectory != nextDirectory {
                self.handleAIModelAvailabilityChanged(installed: newState.isInstalled)
            }
        }
        aiModelAccessCancellable = aiModelAccessTracker.didChange.sink { [weak self] in
            self?.statusStateSlice.aiModelAccessRevision &+= 1
        }
    }
    deinit {
        aiModelStateCancellable?.cancel()
        aiModelAccessCancellable?.cancel()
        memoryPressureSource?.cancel()
        memoryPressureSource = nil
        externalStoreWatcher?.stop(); debounceTimer?.cancel(); viewportResizeWork?.cancel(); saveWork?.cancel(); aiDebounce?.cancel(); aiPreparation?.cancel(); openingPreviewTask?.cancel(); masterRecipePreviewDebounce?.cancel()
        referenceRenderGeneration = UUID()
        viewportTileEngine.reset(forNewSource: true)
    }
}

extension EditorModel {
    var detailTiles: [PhotoDetailOverlay] {
        get { canvasState.detailTiles }
        set { canvasState.detailTiles = newValue }
    }
    var detailLoading: Bool {
        get { canvasState.detailLoading }
        set { canvasState.detailLoading = newValue }
    }
    var detailScale: CGFloat {
        get { canvasState.detailScale }
        set { canvasState.detailScale = newValue }
    }
    var detailTileCacheBytes: Int { viewportTileEngine.cachedBytes }
    var detailTileCacheCount: Int { viewportTileEngine.cachedTileCount }

    func reclaimPreviewCaches() {
        clearOpeningPreview()
        clearReferenceView(evictCache: true)
        exactPreviewCache.useScope(nil)
        completedEditPreview = nil
        InspectionSamplerCache.shared.clear()
        InspectionOverlayRenderer.shared.clear()
        clearSharpenMaskPreviewCache()
        AnalogBridge.trimMemory()
        clearMaskOverlayCache()
        clearMasterRecipePreviews()
        clearDetailTiles(evictCache: true)
        clearFocusPointCache()
        queue.async { [weak self] in
            if let self {
                self.originalCache = nil
                self.geometryReferenceCache = nil
                self.engine?.releaseSurfaceCaches()
                self.engine = nil
                self.managedEngineID = nil
            }
            HDRSourceCache.shared.clear()
        }
    }

    /// 仅在 `queue` 上调用：获取当前渲染引擎；由编辑器自行创建的默认引擎会在模型目录变化或原片同路径替换时重建，
    /// 外部或测试显式注入的自定义配置引擎则保留原配置（同路径替换时仅重置其底层会话）。
    func ensureEngine(forceRecreate: Bool = false) throws -> RenderEngine {
        let desiredMode = desiredEngineGPUMode
        if let existing = engine {
            if managedEngineID != ObjectIdentifier(existing) {
                if forceRecreate {
                    try existing.recreateSession()
                }
                return existing
            }
            if !forceRecreate
                && existing.currentAIModelDirectory == RenderEngine.resolvedAIModelDirectory
                && existing.currentGPUMode == desiredMode {
                return existing
            }
        }
        let created = try RenderEngine(gpuMode: desiredMode)
        engine = created
        managedEngineID = ObjectIdentifier(created)
        return created
    }

    static func directoryByteCount(at directory: URL) -> Int64 {
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles]
        ) else {
            return 0
        }
        var total: Int64 = 0
        for case let fileURL as URL in enumerator {
            guard let values = try? fileURL.resourceValues(forKeys: keys),
                  values.isRegularFile == true else { continue }
            total += Int64(values.fileSize ?? 0)
        }
        return total
    }

    nonisolated static func editedThumbnailCacheBytesOnDisk(at directory: URL) -> Int64 {
        MacEditedPreviewCacheStore.sizeBytes(at: directory)
    }

    nonisolated static func purgeEditedThumbnailCacheDiskFiles(at directory: URL) {
        MacEditedPreviewCacheStore.clearDiskCache(at: directory)
    }

    static func clearEditedThumbnailCacheFiles(at directory: URL) {
        purgeEditedThumbnailCacheDiskFiles(at: directory)
        PhotoThumbnails.shared.clearEditedThumbnails()
        NotificationCenter.default.post(
            name: didClearEditedThumbnailCacheNotification,
            object: directory,
            userInfo: [MacEditedPreviewCacheStore.didClearDiskAlreadyUserInfoKey: true]
        )
    }

    static func clearEditedThumbnailCacheFilesAsync(at directory: URL) async {
        await Task.detached(priority: .utility) {
            purgeEditedThumbnailCacheDiskFiles(at: directory)
        }.value
        await MainActor.run {
            PhotoThumbnails.shared.clearEditedThumbnails()
            NotificationCenter.default.post(
                name: didClearEditedThumbnailCacheNotification,
                object: directory,
                userInfo: [MacEditedPreviewCacheStore.didClearDiskAlreadyUserInfoKey: true]
            )
        }
    }

    func editedThumbnailCacheBytes() -> Int64 {
        Self.editedThumbnailCacheBytesOnDisk(at: editedThumbnailCacheDirectory)
    }

    func clearEditedThumbnailCache() {
        completedEditPreview = nil
        Self.clearEditedThumbnailCacheFiles(at: editedThumbnailCacheDirectory)
    }

    func clearEditedThumbnailCacheAsync() async {
        completedEditPreview = nil
        await Self.clearEditedThumbnailCacheFilesAsync(at: editedThumbnailCacheDirectory)
    }

    func invalidateManagedEngine() {
        if let existing = engine, managedEngineID == ObjectIdentifier(existing) {
            engine = nil
            managedEngineID = nil
        }
    }

    func clearSharpenMaskPreviewCache() {
        sharpenMaskRequestEpoch &+= 1
        sharpenMaskPreviewActive = false
        sharpenMaskOverlay = nil
        cachedMaskSourceFrameID = nil
        cachedMaskSourceSize = (0, 0)
        cachedMaskSourceData = nil
    }

    func setSharpenMaskPreview(_ active: Bool) {
        guard active != sharpenMaskPreviewActive else {
            if active { refreshSharpenMaskPreviewIfNeeded() }
            return
        }
        sharpenMaskPreviewActive = active
        if active {
            refreshSharpenMaskPreviewIfNeeded()
        } else {
            sharpenMaskRequestEpoch &+= 1
            sharpenMaskOverlay = nil
        }
    }

    func refreshSharpenMaskPreviewIfNeeded() {
        guard sharpenMaskPreviewActive, let frame = result, !settings.isHDREditing, geometryDraft == nil else {
            sharpenMaskOverlay = nil
            return
        }
        let source = sourceRevision
        let radius = settings.sharpenV2Settings.radius
        let masking = settings.sharpenV2Settings.masking
        let cgImage = frame.image
        let frameID = ObjectIdentifier(cgImage)
        sharpenMaskRequestEpoch &+= 1
        let epoch = sharpenMaskRequestEpoch
        let cached = (cachedMaskSourceFrameID == frameID) ? cachedMaskSourceData : nil
        let cachedSize = cachedMaskSourceSize
        sharpenMaskQueue.async { [weak self] in
            let prepared: (width: Int, height: Int, data: Data)? = if let cached, cachedSize.width > 0, cachedSize.height > 0 {
                (cachedSize.width, cachedSize.height, cached)
            } else {
                RenderEngine.extractRGBA8Preview(from: cgImage)
            }
            guard let prepared,
                  let maskImage = RenderEngine.renderSharpenMaskPreview(fromRGBA8: prepared.data,
                      width: prepared.width, height: prepared.height, radius: radius, masking: masking) else {
                return
            }
            DispatchQueue.main.async {
                guard let self, self.sourceRevision == source, self.sharpenMaskRequestEpoch == epoch,
                      self.sharpenMaskPreviewActive else { return }
                self.cachedMaskSourceFrameID = frameID
                self.cachedMaskSourceSize = (prepared.width, prepared.height)
                self.cachedMaskSourceData = prepared.data
                self.sharpenMaskOverlay = maskImage
            }
        }
    }
}

extension EditorModel {
    func downloadAIModel() {
        aiModelManager.startDownload()
    }

    func cancelAIModelDownload() {
        aiModelManager.cancelDownload()
    }

    var canRemoveDownloadedAIModel: Bool {
        _ = statusStateSlice.aiModelAccessRevision
        return !aiState.isRunning
            && !aiModelAccessTracker.hasActiveReaders
            && !busy
            && !exporting
            && !importing
            && !autoExposing
            && !matchingProcessing
            && !wbProbeSampling
            && !maskRangeEyedropperSampling
            && !hslTargetInteraction.isWaiting
            && !curveTargetInteraction.isWaiting
            && !collectionExportPreparing
            && !previewThumbnailAIRunning
            && batch?.running != true
            && batch?.previewing != true
            && batch?.validating != true
    }

    func removeDownloadedAIModel() {
        guard canRemoveDownloadedAIModel else { return }
        aiModelManager.removeDownloadedModel()
    }

    private static func installedAIModelDirectory(for state: AIModelPackageState) -> URL? {
        if case .installed(let source, _, _) = state { return source.url }
        return nil
    }

    private func handleAIModelAvailabilityChanged(installed: Bool) {
        queue.async { [weak self] in
            self?.invalidateManagedEngine()
        }
        // 通知缩略图协调器重刷可见瓦片，确保下载/替换/移除模型后侧栏与网格即时更新。
        NotificationCenter.default.post(name: RenderEngine.aiModelAvailabilityDidChangeNotification, object: nil)
        if installed {
            if settings.activeAIDenoise && file != nil && (aiRequiresExplicitRetry || aiState != .ready) && !aiState.isRunning {
                requestAIDenoise()
            }
            batch?.revalidateAfterAIModelInstall()
        } else {
            let hadActiveAI = settings.activeAIDenoise || aiManuallyRequested || aiState != .idle || aiIdentity != nil
            resetAITask()
            if hadActiveAI && settings.activeAIDenoise {
                // 保留已保存的 AI 开关，但移除模型后失效旧的就绪状态与导出可用态，防止假就绪和重装后漏校验。
                previewOutdated = true
                invalidateScheduledRenders()
                refreshBusy()
            }
        }
    }

    func handleAIFailure(_ failure: Error) {
        guard settings.activeAIDenoise else { return }
        if case RenderError.aiNotReady = failure {
            aiResultUnavailable()
        } else if case RenderError.aiFailed(let message) = failure {
            DiagnosticCenter.recordBreadcrumb(level: .error, category: "ai", stage: "aiDenoiseFailed", message: message)
            aiRequiresExplicitRetry = true
            aiState = .failed(message)
        } else { return }
        previewOutdated = true
        invalidateScheduledRenders()
        refreshBusy()
    }

    func aiResultUnavailable() {
        // 已发布结果被删掉或淘汰后需重新准备；失败/取消则等待用户明确重试。
        if aiState == .ready { aiIdentity = nil; aiState = .idle }
        synchronizeAI()
    }

    func resetAITask() {
        aiGeneration = UUID()
        aiDebounce?.cancel(); aiDebounce = nil
        aiPreparation?.cancel(); aiPreparation = nil
        aiIdentity = nil; aiManuallyRequested = false; aiState = .idle
        aiRequiresExplicitRetry = false
    }

    func setAIEnabled(_ enabled: Bool) {
        if enabled { requestAIDenoise() }
        else {
            let wasEnabled = settings.activeAIDenoise
            resetAITask(); settings.activeAIDenoise = false
            if !wasEnabled { schedule() }
        }
    }

    func setAIDenoiseMode(_ mode: AIDenoiseMode) {
        guard settings.aiDenoiseMode != mode else { return }
        settings.aiDenoiseMode = mode
        if settings.activeAIDenoise || aiManuallyRequested {
            aiRequiresExplicitRetry = false
            scheduler.invalidatePending()
            previewOutdated = true
            refreshBusy()
            synchronizeAI(delay: 0)
        }
    }

    func cancelAIDenoise() {
        aiGeneration = UUID()
        aiDebounce?.cancel(); aiDebounce = nil
        aiPreparation?.cancel(); aiPreparation = nil
        aiManuallyRequested = false; aiState = .cancelled
        // 已保存的 AI 外观不静默关闭；取消重建后，导出继续报告结果未就绪。
        resumeOrdinaryPreviewAfterAI()
    }

    private func resumeOrdinaryPreviewAfterAI() {
        guard !settings.activeAIDenoise else { return }
        // 首次准备尚未改变外观；重绘当前普通参数，同时保留失败或取消提示。
        aiIdentity = nil
        schedule()
    }

    func requestAIDenoise() {
        aiManuallyRequested = !settings.activeAIDenoise
        aiRequiresExplicitRetry = false
        aiIdentity = nil
        // 旧预览不能在重试或取消后覆盖新的 AI 状态。
        invalidateScheduledRenders()
        previewOutdated = true
        refreshBusy()
        synchronizeAI(delay: 0)
    }

    func synchronizeAI(delay: Double = 0.6) {
        guard settings.activeAIDenoise || aiManuallyRequested else {
            if aiIdentity != nil || aiPreparation != nil || aiDebounce != nil { resetAITask() }
            return
        }
        guard !aiRequiresExplicitRetry, let file else { return }
        if !settings.isHDREditing && RenderEngine.isX3fInput(file) && settings.x3fMode == .normal {
            resetAITask()
            aiState = .failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
            return
        }
        do {
            let snapshot = geometryPreviewSettings
            let identity = try AIWorkIdentity(file, settings: snapshot)
            guard identity != aiIdentity else { return }
            aiGeneration = UUID()
            aiDebounce?.cancel(); aiPreparation?.cancel(); aiPreparation = nil
            aiIdentity = identity
            aiState = .running(1, 0, 0)
            let generation = aiGeneration, operation = prepareAIOperation
            let progress = AIPreparation { [weak self] phase, done, total in
                DispatchQueue.main.async {
                    guard let self, self.aiGeneration == generation else { return }
                    self.aiState = .running(phase, done, total)
                }
            }
            aiPreparation = progress
            let start = DispatchWorkItem { [weak self] in
                guard let self, self.aiGeneration == generation else { return }
                self.aiDebounce = nil
                let readerLease = self.aiModelAccessTracker.beginReader()
                Self.aiQueue.async { [weak self] in
                    defer { readerLease.end() }
                    let outcome = Result {
                        guard !progress.isCancelled else { throw RenderError.aiCancelled }
                        try operation(file, snapshot, progress)
                    }
                    DispatchQueue.main.async { [weak self] in
                        guard let self, self.aiGeneration == generation else { return }
                        self.aiPreparation = nil
                        guard self.file == file,
                              (try? AIWorkIdentity(file, settings: self.geometryPreviewSettings)) == identity else {
                            self.aiManuallyRequested = false
                            self.aiState = .failed(L10n.text("照片或白平衡已变化，请重新准备 AI 降噪。"))
                            self.resumeOrdinaryPreviewAfterAI()
                            return
                        }
                        self.aiManuallyRequested = false
                        switch outcome {
                        case .success:
                            self.aiState = .ready
                            if !self.settings.activeAIDenoise { self.settings.activeAIDenoise = true }
                            self.schedule()
                        case .failure(let failure):
                            self.aiState = progress.isCancelled ? .cancelled : .failed(failure.localizedDescription)
                            if !progress.isCancelled, case RenderError.aiFailed = failure {
                                self.aiRequiresExplicitRetry = true
                            }
                            self.resumeOrdinaryPreviewAfterAI()
                        }
                    }
                }
            }
            aiDebounce = start
            DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: start)
        } catch {
            aiGeneration = UUID()
            aiDebounce?.cancel(); aiDebounce = nil
            aiPreparation?.cancel(); aiPreparation = nil
            aiManuallyRequested = false
            aiState = .failed(error.localizedDescription)
            resumeOrdinaryPreviewAfterAI()
        }
    }
}
