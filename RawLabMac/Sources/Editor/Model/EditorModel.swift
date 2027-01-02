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
        var hasResult = false
        var hasNeutral = false
        var openingPreview: CGImage?
        var detailTiles: [PhotoDetailOverlay] = []
        var detailLoading = false
        var detailScale: CGFloat = 1
        var sharpenMaskOverlay: CGImage?
        var sharpenMaskPreviewActive = false
        var captureSharpeningReport: CaptureSharpeningReport?
        var captureSharpeningMaskPreviewActive = false
        var captureSharpeningMaskPreviewImage: CGImage?
        var captureSharpeningZoomTo100RequestToken: UInt64 = 0
        var viewportActualZoomRatio: CGFloat = 1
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
        var scopesSnapshot: ScopesSnapshot?
        var scopesTraceImages: ScopesTraceImages?
    }

    @Observable
    final class SettingsState {
        var settings = Adjustments()
        var isHDREditing = false
        var hasMissingHDRResource = false
        var committedGeometry = GeometrySettings()
        var masterRecipeID: String? = nil
        var recipeSettingsVersion = Adjustments().recipeSettingsVersion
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
        var filmPreviews: [String: NSImage] = [:]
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
        var curveTargetParametric = false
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
        var isolatedMaskLayerID: String?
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
        var subjectMaskState = SubjectMaskState.idle
        var subjectMasksMisaligned = false
        @ObservationIgnored var subjectMaskLensMark: SubjectMaskLensMark?
        var selectedSpotHealID: String?
        var spotHealToolMode: SpotHealMode = .heal
        var spotHealToolSourceMode: SpotHealSourceMode = .auto
        var spotHealToolRadius = 0.015
        var spotHealToolFeather = 50.0
        var spotHealToolOpacity = 100.0
        var scopesPreferences = ScopeCardPreferences.load()
        var lookLivePreviewsEnabled = EditorModel.loadLookLivePreviewsEnabled(from: .standard)
        var dismissProcessingSettingsToken: UInt64 = 0
    }

    struct CompletedEditPreview: Equatable {
        let record: MacPhotoEditRecord
        let image: CGImage
    }

    @Observable
    final class DocumentState {
        var sourceRevision = UUID()
        var file: URL?
        var sourceIsHDR = false
        var rawHDRSource: HDRSourceInfo?
        var importing = false
        var completedEditPreview: CompletedEditPreview?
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
    final class StatusState {
        var busy = false
        var showsRenderProgress = false
        var autoAdjusting = false
        var interactionRevision: UInt64 = 0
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
        var saveStatusNotice = ""
        var adjustmentPasteNotices: [AdjustmentTransferNotice] = []
        var saveError: String?
        var storeRecoveryNotice: String?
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
            var restoreComponentID: String?
        }
        var stroke: LiveStroke?
    }

    let canvasState = CanvasState()
    let settingsState = SettingsState()
    let toolState = ToolState()
    var activeBrushPreview = ActiveBrushPreviewState()
    var objectSelect = ObjectSelectTool()
    let documentState = DocumentState()
    let exportState = ExportState()
    let statusStateSlice = StatusState()
    let agentController = AgentSessionController()
    @ObservationIgnored var agentIpcServer: AgentIpcServer?
    @ObservationIgnored let viewportTileEngine = MacViewportTileEngine()
    @ObservationIgnored var activeDetailRequest: PhotoDetailRequest?
    @ObservationIgnored var publishedResultTileRenderID: UUID?
    @ObservationIgnored var publishedResultIsolatedMaskLayerID: String?
    @ObservationIgnored var maskIsolationRevision = UUID()
    @ObservationIgnored var openingPreviewTask: Task<Void, Never>?
    @ObservationIgnored var referenceRenderGeneration = UUID()
    @ObservationIgnored var referenceEngine: RenderEngine?
    let referenceQueue = DispatchQueue(label: "rawlab.reference.render", qos: .userInitiated)
    @ObservationIgnored let scopesCoordinator = ScopesComputeCoordinator()
    @ObservationIgnored var scopesPreferencesDefaults: UserDefaults = .standard
    @ObservationIgnored var lookLivePreviewsDefaults: UserDefaults = .standard
    @ObservationIgnored var captureSharpeningDefaultsStore: UserDefaults = .standard {
        didSet {
            if captureSharpeningDefaultsStore !== oldValue {
                observeCaptureSharpeningDefaultsStore()
            }
        }
    }
    @ObservationIgnored var captureSharpeningDefaultsObserver: NSObjectProtocol?
    @ObservationIgnored var lastObservedCaptureSharpeningDefault: CaptureSharpeningSettings = .v4LegacyDefault
    @ObservationIgnored var openBaselineCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    @ObservationIgnored let captureSharpeningMaskEpochLock = NSLock()
    @ObservationIgnored var captureSharpeningMaskRequestEpoch: UInt64 = 0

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
        let tileRenderID: UUID
        var isolatedMaskLayerID: String? = nil
        var baselineCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
        var sourceIsProRAW: Bool = false

        /// 与 `shown` 相比只动了不起作用的蒙版，画质也不更高，画面可以直接沿用。
        func rendersSamePhoto(as shown: Self) -> Bool {
            isolatedMaskLayerID == shown.isolatedMaskLayerID
                && settings.localMaskSettings != shown.settings.localMaskSettings && settings.rendersSamePixels(as: shown.settings)
                && file == shown.file && source == shown.source && lut == shown.lut && edge == shown.edge && (pass == shown.pass || shown.pass == .exact)
                && draftEpoch == shown.draftEpoch && editingGeometry == shown.editingGeometry && includeClipping == shown.includeClipping
        }

        var effectiveNeutralSettings: Adjustments {
            var neutral = settings.neutralSettings
            if !source.raster, !RenderEngine.isX3fInput(file), !sourceIsProRAW, neutral.processing.supportsRawFrontEndV4 {
                neutral.captureSharpening = baselineCaptureSharpening
            }
            neutral.waveletNoiseReduction = WaveletDenoiseSettings.baseline(
                forProcessingVersion: neutral.processing.version,
                isRaw: !source.raster, isX3f: RenderEngine.isX3fInput(file), isHDREditing: neutral.isHDREditing,
                waveletAvailable: RenderEngine.waveletDenoiseAvailable)
            return neutral
        }

        var effectiveNeutralGeometrySettings: Adjustments {
            var neutral = settings.neutralGeometrySettings
            if !source.raster, !RenderEngine.isX3fInput(file), !sourceIsProRAW, neutral.processing.supportsRawFrontEndV4 {
                neutral.captureSharpening = baselineCaptureSharpening
            }
            neutral.waveletNoiseReduction = WaveletDenoiseSettings.baseline(
                forProcessingVersion: neutral.processing.version,
                isRaw: !source.raster, isX3f: RenderEngine.isX3fInput(file), isHDREditing: neutral.isHDREditing,
                waveletAvailable: RenderEngine.waveletDenoiseAvailable)
            return neutral
        }
    }

    enum CanvasProbeKind {
        case hsl, curve, whiteBalance, pointColor, maskRange, inspectionPin, object
    }

    enum WBProbeNotice: Equatable { case overexposed, outside, stale, unavailable, failed }

    enum Status: Equatable {
        case none, applied(Int), interactive(Int, Int), preview(Int, Int, original: Bool), exported(String)
    }

    @ObservationIgnored var resetReturnTool: EditorAdjustmentTool?
    @ObservationIgnored var resetReturnGeometryTab: MacGeometryTab?
    @ObservationIgnored var resetSource: URL?
    var rawSourceSupportsDetail: Bool? = nil
    @ObservationIgnored var geometryDraftEntryResult: RenderedImage?
    @ObservationIgnored var geometryDraftEntryNeutral: RenderedImage?
    @ObservationIgnored var geometryDraftEpoch = UUID()
    @ObservationIgnored var geometryDepartureAction: (() -> Void)?
    @ObservationIgnored var geometryDepartureStay: (() -> Void)?
    @ObservationIgnored var geometryDraftEntrySaveError: String?
    @ObservationIgnored var geometryDraftSaveFailed = false
    @ObservationIgnored var updatingMetadata = false
    let recentLooksURL: URL
    @ObservationIgnored var previewLongEdge = 2000
    @ObservationIgnored var renderPreviewLongEdge = 2000
    @ObservationIgnored var wbProbeDisplayLongEdge: Int?
    var sourceNativeSize: CGSize?
    @ObservationIgnored var hslTargetHistoryActive = false
    @ObservationIgnored var hslPendingKeyDelta: Double = 0
    @ObservationIgnored var curveTargetHistoryActive = false
    @ObservationIgnored var curvePendingKeyDelta: Double = 0
    @ObservationIgnored var hslAcceptedRequest: RenderRequest<RenderWork>?
    @ObservationIgnored var hslAcceptedSettings: Adjustments?
    @ObservationIgnored var hslSourceRevision: UInt64 = 1
    @ObservationIgnored var pendingOpenID = UUID()
    /// 照片画面的版本。只改不起作用的蒙版时不变，完整画面和清晰图块可以接着用。
    @ObservationIgnored private(set) var photoRevision = UUID() { didSet {
        maskIsolationRevision = UUID()
        exactPreviewCache.useScope(nil)
        clearDetailTiles(evictCache: true)
    } }
    @ObservationIgnored private var editKeepsPhoto = false
    @ObservationIgnored var darkroomProposalCache = DarkroomProposalResolutionCache()
    @ObservationIgnored var renderProgressWork: DispatchWorkItem?
    @ObservationIgnored var editRevision = UUID() { didSet {
        cancelProcessingMigration()
        if !editKeepsPhoto { photoRevision = UUID() }
        let previewChanged = syncResolvedAssistantPreviewIfNeeded()
        if previewChanged && editKeepsPhoto && !scheduler.interacting {
            schedule(forceExact: true)
        }
        if quickPresetState.isPreparing { cancelQuickPreset() }
        if collectionExportPreparing { cancelCollectionExportPreparation() }
    } }
    /// 设置从 `old` 改成了现在的样子。
    func renewEditRevision(from old: Adjustments, sameLook: Bool = true) {
        editKeepsPhoto = sameLook && settings != old && settings.rendersSamePixels(as: old) && isolatedMaskPreviewUnchanged(from: old)
        editRevision = UUID()
        editKeepsPhoto = false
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
    @ObservationIgnored var detectSubjectOperation: (CGImage, SubjectMaskRequest) throws -> LocalMaskRaster = {
        try SubjectMaskDetector.detect(in: $0, request: $1)
    }
    @ObservationIgnored var autoAdjustCancellation: AutoAdjustCancellation?
    @ObservationIgnored var autoAdjustOperation: ((URL, Adjustments, @escaping () -> Bool) throws -> AutoAdjustEstimate)?
    @ObservationIgnored var pendingSDRFallbackNotice = false
    @ObservationIgnored var sourceUsesSDRFallback = false
    @ObservationIgnored var probeHDRSource: HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) } {
        didSet { cachedReferenceSource = nil }
    }
    @ObservationIgnored var cachedReferenceSource: MacReferenceSource?
    @ObservationIgnored var cachedFolderReferenceCandidates: (folderPath: String, modified: Date?, photos: [URL])?
    @ObservationIgnored var probeCameraRAWSource: (URL, sony2fuji_processing_version) throws -> HDRSourceInfo? = {
        try HDRSourceInfo.probeRAW($0, processing: $1)
    }
    @ObservationIgnored var probedCameraRAWCache: (source: MacReferenceSource, processing: sony2fuji_processing_version, info: HDRSourceInfo?)?
    @ObservationIgnored var collectionExportGeneration = UUID()
    let collectionExportQueue = DispatchQueue(label: "rawlab.collection.prepare", qos: .userInitiated)
    @ObservationIgnored var prepareCollectionExportOperation: (MacCollectionExportPreparation) throws -> MacCollectionExportReview = { try $0.prepare() }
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
    @ObservationIgnored var managedEngineID: ObjectIdentifier?
    @ObservationIgnored var warmSessionCache = MacWarmPhotoSessionCache()
    @ObservationIgnored var activeManagedEngineSource: MacReferenceSource?
    @ObservationIgnored var activeManagedLastFrame: MacWarmPhotoSession.CachedFrame?
    @ObservationIgnored var browsingFolderPhotos: [URL] = []
    @ObservationIgnored var browsingDirection: Int = 1
    @ObservationIgnored var lastOpenedStandardizedURL: URL?
    @ObservationIgnored var prefetchDebounceWork: DispatchWorkItem?
    @ObservationIgnored var prefetchEnabled = true
    @ObservationIgnored let prefetchControlLock = NSLock()
    @ObservationIgnored var prefetchCancelEpoch: UInt64 = 0
    @ObservationIgnored var inFlightPrefetchSource: MacReferenceSource?
    @ObservationIgnored private let engineConfigLock = NSLock()
    @ObservationIgnored private var _desiredEngineGPUMode: sony2fuji_gpu_mode = MacGPUModePreference.current().coreMode
    var desiredEngineGPUMode: sony2fuji_gpu_mode {
        engineConfigLock.withLock { _desiredEngineGPUMode }
    }
    func setDesiredEngineGPUMode(_ mode: sony2fuji_gpu_mode) {
        engineConfigLock.withLock { _desiredEngineGPUMode = mode }
    }
    @ObservationIgnored var exactPreviewCache = MacExactPreviewCache()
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
    @ObservationIgnored var processingMigrationCancellation: ProcessingMigrationCancellation?
    @ObservationIgnored var processingMigrationAttemptSource: UUID?
    @ObservationIgnored var pendingAllResetRevision: UUID?
    @ObservationIgnored var pendingMigrationClearToken: UUID?
    static let processingMigrationQueue = DispatchQueue(label: "rawlab.processing-migration", qos: .utility)
    @ObservationIgnored var interactionEntry: MacPhotoEditState?
    @ObservationIgnored var interactionWasDirty = false
    @ObservationIgnored var maskOverlayRequestEpoch: UInt64 = 0
    @ObservationIgnored var maskOverlayRequestedLayerID: String?
    @ObservationIgnored var maskOverlayLoading = false
    @ObservationIgnored var pendingMaskOverlayRefresh = false
    @ObservationIgnored var activeMaskBrushEntrySelection: (layerID: String?, componentID: String?)?
    @ObservationIgnored var activeMaskBrushLayerHasAdjustments = false
    @ObservationIgnored var activeMaskBrushLastInteractiveRenderTime: CFAbsoluteTime = 0
    @ObservationIgnored var activeMaskBrushOtherPointsCount = 0
    @ObservationIgnored var activeSpotHealStrokeID: String?
    @ObservationIgnored var activeSpotHealStrokeRawPoints: [SpotHealPoint] = []
    let sharpenMaskQueue = DispatchQueue(label: "rawlab.sharpen-mask-preview", qos: .userInteractive)
    @ObservationIgnored var sharpenMaskRequestEpoch: UInt64 = 0
    @ObservationIgnored var cachedMaskSourceFrameID: ObjectIdentifier?
    @ObservationIgnored var cachedMaskSourceSize: (width: Int, height: Int) = (0, 0)
    @ObservationIgnored var cachedMaskSourceData: Data?
    @ObservationIgnored private var memoryPressureSource: DispatchSourceMemoryPressure?
    @ObservationIgnored var adjustmentSheetPayload: AdjustmentTransferPayload?
    @ObservationIgnored var adjustmentSheetPreset: AdjustmentPreset?
    @ObservationIgnored var adjustmentSheetStartsPresetSave = false
    @ObservationIgnored var adjustmentSheetTargets: [URL]?
    @ObservationIgnored var adjustmentSheetExcludedSource: String?
    @ObservationIgnored var adjustmentSheetExcludedIdentity: String?
    @ObservationIgnored var pendingAdjustmentHistory: AdjustmentHistoryRequest?
    @ObservationIgnored var lookPreviewCache = LookPreviewCache<NSImage>()
    @ObservationIgnored var masterRecipePreviewPanelVisible = false
    @ObservationIgnored var visibleMasterRecipePreviewIDs: Set<String> = []
    @ObservationIgnored var filmPreviewPanelVisible = false
    @ObservationIgnored var orderedFilmPreviewIDs: [String] = []
    @ObservationIgnored var visibleFilmPreviewIDs: Set<String> = []
    @ObservationIgnored var lookPreviewInspectorVisible = true
    @ObservationIgnored var lookPreviewAppActive = true
    @ObservationIgnored var lookPreviewDebounce: DispatchWorkItem?
    @ObservationIgnored var lookPreviewRunning = false
    @ObservationIgnored var lookPreviewRunningDomain: LookPreviewDomain?
    @ObservationIgnored var lookPreviewRenderLaunchCount: Int = 0
    @ObservationIgnored let lookPreviewCancelLock = NSLock()
    @ObservationIgnored var lookPreviewCancelEpoch: UInt64 = 0
    @ObservationIgnored private var appLifecycleObservers: [NSObjectProtocol] = []
    @ObservationIgnored var lastAdjustmentTransaction: UUID?
    @ObservationIgnored var presetStore: AdjustmentPresetStore
    @ObservationIgnored var quickPresetGeneration = UUID()
    let quickPresetQueue = DispatchQueue(label: "rawlab.preset.prepare", qos: .userInitiated)
    @ObservationIgnored var prepareQuickPresetOperation: (AdjustmentTransferSession, AdjustmentTransferPayload, [AdjustmentTransferTarget]) throws -> PreparedAdjustmentTransfer = {
        try $0.prepare(payload: $1, targets: $2, action: .preset)
    }
    @ObservationIgnored var confirmUnusableRecordReset: ((URL, String) -> Bool)?
    @ObservationIgnored var confirmContentChangedDecision: ((URL) -> PhotoContentChangedDecision?)?
    @ObservationIgnored var confirmBatchContentChangedDecision: ((Int, [URL]) -> Bool?)?
    @ObservationIgnored var isCloudOnlyPhoto: (URL) -> Bool = EditorModel.defaultIsCloudOnlyPhoto
    @ObservationIgnored var materializeCloudOnlyPhoto: (URL) throws -> Void = EditorModel.defaultMaterializeCloudOnlyPhoto
    @ObservationIgnored var collectionExportCancelFlag: BatchContentCheckCancelFlag?
    @ObservationIgnored let photoIdentityBackfillInitialDelay: TimeInterval
    @ObservationIgnored let photoIdentityBackfillWriteDebounceDelay: TimeInterval
    // 保存失败时关闭窗口、退出程序或切换照片的确认框钩子（供测试拦截）
    @ObservationIgnored var confirmDiscardUnsavedChanges: ((_ confirmTitle: String, _ reason: String?) -> Bool)?
    @ObservationIgnored var unsavedDeparturePromptActive = false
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
    var dismissedExternalReloadFingerprints: Set<FileStatFingerprint> = []
    var deferredExternalEditsCheck = false
    var deferredExternalReloadAccept = false
    var externalStoreWatcher: ExternalStoreFileWatcher?
    var lookLibrary: LookLibrary?
    let onUsage: (UsageEvent) -> Void
    var pendingImportEvent = false

    init(lookDirectory: URL = LookLibrary.defaultDirectory,
         editDirectory: URL = MacEditPersistence.defaultDirectory,
         batchDirectory: URL = MacBatchJournal.defaultDirectory,
         presetDirectory: URL = AdjustmentPresetStore.defaultDirectory,
         editedThumbnailCacheDirectory: URL = EditorModel.defaultEditedThumbnailCacheDirectory,
         aiModelManager: AIModelPackageManager = EditorModel.sharedAIModelManager,
         aiModelAccessTracker: AIModelAccessTracker = .shared,
         lookLivePreviewsDefaults: UserDefaults = .standard,
         backfillInitialDelay: TimeInterval = 5.0,
         backfillWriteDebounceDelay: TimeInterval = 2.0,
         onUsage: @escaping (UsageEvent) -> Void = { _ in }) {
        RawLabNativeBootstrap.registerAll()
        RenderEngine.warmDefaultLensDatabase()
        self.photoIdentityBackfillInitialDelay = backfillInitialDelay
        self.photoIdentityBackfillWriteDebounceDelay = backfillWriteDebounceDelay
        self.aiModelManager = aiModelManager
        self.aiModelAccessTracker = aiModelAccessTracker
        self.lookLivePreviewsDefaults = lookLivePreviewsDefaults
        toolState.lookLivePreviewsEnabled = Self.loadLookLivePreviewsEnabled(from: lookLivePreviewsDefaults)
        recentLooksURL = editDirectory.appendingPathComponent("recent-looks.json")
        self.onUsage = onUsage
        self.editDirectory = editDirectory
        self.presetDirectory = presetDirectory
        self.editedThumbnailCacheDirectory = editedThumbnailCacheDirectory
        let initialGPUMode = MacGPUModePreference.current()
        settingsState.gpuModePreference = initialGPUMode
        _desiredEngineGPUMode = initialGPUMode.coreMode
        viewportTileEngine.setGPUMode(initialGPUMode.coreMode)
        // 先打开编辑库再打开预设库：两者底层共用 sony2fuji_store_open，
        // 先开编辑库才能拿到 edits.db 损坏恢复的一次性提示。
        var openedEditStore: MacEditPersistence?
        var editStoreOpenError: Error?
        do {
            openedEditStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
        } catch {
            editStoreOpenError = error
        }
        presetStore = AdjustmentPresetStore(directory: presetDirectory)
        batchJournal = MacBatchJournal(directory: batchDirectory)
        agentController.onPreviewOverrideChanged = { [weak self] isActive, forPhotoSwitch in
            guard let self else { return }
            if isActive { self.exitMaskLayerIsolation(reschedule: false) }
            self.clearDetailTiles(evictCache: true)
            if !isActive && !forPhotoSwitch && self.file != nil {
                self.schedule(forceExact: true)
            }
        }
        agentController.onTakeoverChanged = { [weak self] isActive in
            if isActive { self?.exitMaskLayerIsolation() }
        }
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
        if let opened = openedEditStore {
            activateEditStore(opened)
        } else if let error = editStoreOpenError {
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .editPersistence, stage: "openStore")
            saveError = L10n.format("无法读取调整记录：%@", String(describing: error.localizedDescription))
        }
        do {
            if let job = try batchJournal.load() {
                attachBatch(job)
            } else if let quarantined = batchJournal.consumeQuarantinedError() {
                let batchErr = L10n.format("无法读取上次批量任务：%@", String(describing: quarantined.localizedDescription))
                self.error = self.error.map { $0 + "\n" + batchErr } ?? batchErr
            }
        } catch {
            updateJournalLoadFailed = true
            let batchErr = L10n.format("无法读取上次批量任务：%@", String(describing: error.localizedDescription))
            self.error = self.error.map { $0 + "\n" + batchErr } ?? batchErr
        }
        let timer = DispatchSource.makeTimerSource(queue: debounceQueue)
        timer.setEventHandler { [weak self] in
            DispatchQueue.main.async { [weak self] in self?.launchNextRender() }
        }
        timer.resume()
        debounceTimer = timer
        observeCaptureSharpeningDefaultsStore()
        startExternalStoreWatcher()
        let pressureSource = DispatchSource.makeMemoryPressureSource(eventMask: [.warning, .critical], queue: .main)
        pressureSource.setEventHandler { [weak self] in
            guard let self else { return }
            let isCritical = self.memoryPressureSource?.data.contains(.critical) == true
            self.reclaimPreviewCaches(releaseEngine: isCritical)
        }
        pressureSource.resume()
        memoryPressureSource = pressureSource
        let center = NotificationCenter.default
        let deactivateNames: [Notification.Name] = [
            NSApplication.didResignActiveNotification,
            NSApplication.didHideNotification,
        ]
        let activateNames: [Notification.Name] = [
            NSApplication.didBecomeActiveNotification,
            NSApplication.didUnhideNotification,
        ]
        appLifecycleObservers = deactivateNames.map { name in
            center.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                self?.setLookPreviewAppActive(false)
            }
        } + activateNames.map { name in
            center.addObserver(forName: name, object: nil, queue: .main) { [weak self] _ in
                self?.setLookPreviewAppActive(true)
            }
        }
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

    static func recoveryNoticeMessage(for notice: CoreEditStoreRecoveryNotice) -> String {
        if notice.recoveredFromBackup && !notice.backupDate.isEmpty {
            if notice.quarantinedFile.isEmpty {
                return L10n.format(
                    "没有找到编辑库，已用 %@ 的备份恢复。这之后的调整可能丢失。",
                    notice.backupDate
                )
            }
            return L10n.format(
                "编辑库损坏，已用 %@ 的备份恢复。这之后的调整可能丢失；损坏的文件保留在同一文件夹。",
                notice.backupDate
            )
        }
        return L10n.text("编辑库损坏，也没有可用的备份，已新建一个空库；损坏的文件保留在同一文件夹。")
    }

    func consumeEditStoreRecoveryNotice() {
        guard let notice = editStore?.takeRecoveryNotice() else { return }
        storeRecoveryNotice = Self.recoveryNoticeMessage(for: notice)
    }

    func dismissStoreRecoveryNotice() {
        storeRecoveryNotice = nil
    }

    func activateEditStore(_ store: MacEditPersistence) {
        if let old = editStore, old !== store {
            old.stopPhotoIdentityBackfill()
        }
        editStore = store
        store.setOnPossibleRecovery { [weak self, weak store] in
            store?.takeRecoveryNoticeAsync { notice, _ in
                guard let notice else { return }
                DispatchQueue.main.async { [weak self] in
                    self?.storeRecoveryNotice = Self.recoveryNoticeMessage(for: notice)
                }
            }
        }
        consumeEditStoreRecoveryNotice()
        store.startDailyBackup()
        store.setPhotoIdentityBackfillPaused(exporting)
        store.startPhotoIdentityBackfill(
            initialDelay: photoIdentityBackfillInitialDelay,
            writeDebounceDelay: photoIdentityBackfillWriteDebounceDelay
        )
    }

    deinit {
        editStore?.stopPhotoIdentityBackfill()
        aiModelStateCancellable?.cancel()
        aiModelAccessCancellable?.cancel()
        memoryPressureSource?.cancel()
        memoryPressureSource = nil
        if let observer = captureSharpeningDefaultsObserver {
            NotificationCenter.default.removeObserver(observer)
            captureSharpeningDefaultsObserver = nil
        }
        for observer in appLifecycleObservers {
            NotificationCenter.default.removeObserver(observer)
        }
        appLifecycleObservers.removeAll()
        externalStoreWatcher?.stop(); debounceTimer?.cancel(); viewportResizeWork?.cancel(); saveWork?.cancel(); aiDebounce?.cancel(); aiPreparation?.cancel(); openingPreviewTask?.cancel(); lookPreviewDebounce?.cancel(); bumpLookPreviewCancelEpoch(); autoAdjustCancellation?.cancel(); cancelAdjacentPrefetch()
        referenceRenderGeneration = UUID()
        agentIpcServer?.stop()
        agentIpcServer = nil
        viewportTileEngine.reset(forNewSource: true)
    }
}
