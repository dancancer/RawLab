import Foundation
import Observation
import PhotosUI
import RawLabKit
import SwiftUI
#if canImport(UIKit)
import UIKit
#endif
import UniformTypeIdentifiers

struct EditorOpaquePresentation: Identifiable {
    let id = UUID()
    let value: Any
}

enum EditorDocumentImportKind {
    case photo
    case referencePhoto
    case looks

    var contentTypes: [UTType] {
        switch self {
        case .photo, .referencePhoto: PhotoImportFile.photoPickerContentTypes
        case .looks: PhotoImportFile.supportedLookContentTypes
        }
    }

    var allowsMultipleSelection: Bool { self == .looks }
}

enum EditorPhotoPickerKind {
    case photo
    case referencePhoto
}

enum RulerFocusPhase: Equatable {
    case idle, dragging, holding, restoring
}

enum IOSCollectionNavigation: Equatable {
    case edit(String)
    case returnToCollection
}

enum IOSAdjustmentSheet: String, Identifiable {
    case copy, paste, history, presets, presetSave, presetApply
    var id: String { rawValue }
}

enum IOSAdjustmentAction: Equatable {
    case copy, paste, history, undo, redo
    case presetSave
    case presetApply(AdjustmentPreset)
    case presetApplyMultiple(AdjustmentPreset)
}

enum PhotoEditFilter: String, CaseIterable, Identifiable {
    case all, edited, unedited
    var id: String { rawValue }
    var title: String {
        switch self {
        case .all: "全部"
        case .edited: "已编辑"
        case .unedited: "未编辑"
        }
    }
    func includes(_ edited: Bool?) -> Bool {
        switch self {
        case .all: true
        case .edited: edited == true
        case .unedited: edited == false
        }
    }
}

struct FileExportRequest: Identifiable {
    let id = UUID()
    let urls: [URL]
    let removeAfterExport: Bool
    let successMessage: String?
    let cancelMessage: String?
    var recordsPhotoExport = true
    // Q6（B1）：另存成功后要登记的导出证据（源照片内容标识，如相机原件 digest）；
    // 空数组表示该导出与相机原件账本无关（如错误日志）。
    var evidenceIdentifiers: [String] = []
}

struct EditorRenamingLook: Equatable {
    let id: String
    let name: String
}

enum EditorCoordinatorPreviewQuality: Equatable {
    case interactive
    case final
}

@MainActor
protocol EditorBatchExportHandle: AnyObject {
    var isRunning: Bool { get }
    func cancel(forBackground: Bool)
}

struct EditorCollectionBatchHandoff {
    private var pending: (handle: any EditorBatchExportHandle, automaticallyStart: Bool)?
    var hasPending: Bool { pending != nil }

    mutating func enqueue(_ handle: any EditorBatchExportHandle, automaticallyStart: Bool) {
        pending = (handle, automaticallyStart)
    }

    mutating func cancelAutomaticStart() {
        pending?.automaticallyStart = false
    }

    mutating func promote<Model: EditorBatchExportHandle>(
        as type: Model.Type = Model.self,
        sceneIsActive: Bool,
        configure: (Model) -> Void,
        start: (Model) -> Bool
    ) -> Model? {
        guard let entry = pending, let model = entry.handle as? Model else { return nil }
        pending = nil
        configure(model)
        if entry.automaticallyStart && sceneIsActive {
            _ = start(model)
        }
        return model
    }
}

protocol EditorToolDraftStoring {
    func save(identity: PhotoIdentity, draft: EditorToolDraft) throws
    func load(identity: PhotoIdentity, committed: RawSettings) throws -> EditorToolDraft?
    func clear(identity: PhotoIdentity) throws
}

extension EditorToolDraftStore: EditorToolDraftStoring {}

@MainActor
protocol EditorCoordinatorBackend: AnyObject {
    var hasImage: Bool { get }
    var isBusy: Bool { get }
    var isLoadingLUTs: Bool { get }
    var isImportingLooks: Bool { get }
    var isUpdatingLooks: Bool { get }
    var previewRendering: Bool { get }
    var previewResizePending: Bool { get }
    var previewFailed: Bool { get }
    var quickPresetsVisible: Bool { get set }
    var quickPresetStateIsPreparing: Bool { get }
    var hasAdjustmentDraft: Bool { get set }
    var hasFailedDraftSave: Bool { get }
    var adjustmentInteractionRejected: Bool { get }
    var hasActiveAdjustmentInteraction: Bool { get }
    var sourceRevision: UUID { get }
    var isRawSource: Bool { get }
    var isRasterSource: Bool { get }
    var isX3fSource: Bool { get }
    var rawSourceSupportsDetail: Bool { get }
    var isCameraRawHDR: Bool { get }
    var sourceIdentity: PhotoIdentity? { get }
    var statusMessage: String? { get set }
    var cameraWhiteBalance: (temperature: Double, tint: Double, isCalibrated: Bool)? { get }
    var committedPreviewSettings: RawSettings? { get set }
    var pendingSettings: RawSettings? { get }

    func saveCurrentSettings(_ settings: RawSettings) -> Bool
    func queueSettingsSave(_ settings: RawSettings)
    func retrySave(settings: RawSettings)
    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality)
    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality)
    func beginAdjustmentInteraction(settings: RawSettings) -> Bool
    func endAdjustmentInteraction(settings: RawSettings) -> Bool
    func cancelAdjustmentInteraction() -> RawSettings?
    func prepareDraft(settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PreparedEditorDraft?
    func saveDraft(_ prepared: PreparedEditorDraft, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> Bool
    func discardDraftSaveFailure(settings: RawSettings)
    func prepareReset(_ scope: EditorAdjustmentScope, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> EditorResetPreparation
    func commitReset(_ prepared: PreparedEditorReset, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PhotoEditState?
    func currentEditState(settings: RawSettings) -> PhotoEditState
    func closeQuickPresets()
    func applyPresetToCurrentPhoto(_ preset: AdjustmentPreset, settings: RawSettings)
    func clearAdjustmentHistoryRequest()
    func performAdjustmentHistoryStep(undo: Bool) -> [IOSAdjustmentTransferOutcome]
    func restoreCommittedSettings() throws -> RawSettings
    func cancelActiveImageImport()
    func cancelCollectionExportPreparation()
    func cancelQuickPreset()
    func cancelHDRExport()
    func consumeRestoredSettings(_ settings: RawSettings) -> Bool
    func consumePersistedEditorSettings(_ settings: RawSettings) -> Bool
    func returnBatchSelectionToCollection()
    func appendCurrentBatchSelectionPhoto()
    func renameLook(id: String, name: String)
    func removeLook(id: String)
    func isLookAvailable(for settings: RawSettings) -> Bool
    var adjustmentAnalogAvailable: Bool { get }
}

extension EditorCoordinatorBackend {
    var adjustmentAnalogAvailable: Bool { true }
    var isCameraRawHDR: Bool { false }
    func isLookAvailable(for settings: RawSettings) -> Bool { true }
}

@MainActor
@Observable
final class EditorCoordinator {
    @Observable
    final class CanvasState {
        var photoViewing = PhotoViewingState()
        var photoViewport = PhotoViewport()
        var geometryDraft: GeometrySettings?
        var geometryAspectPreset: CropAspectPreset = .free
        var geometryLockedRatio: Double?
        var geometryAspectSwapped = false
        var geometryGrid = true
        var geometryPerspective = false
        var geometryRotation = false
        var histogramExpanded = false
        var referenceView = ReferenceViewState()
    }

    @Observable
    final class SettingsState {
        var settings = RawSettings.default
        var settingsRevision = UUID()
        var lensDraft: RawSettings?
        var hslChannel = 0
        var selectedPointColorSwatchIndex = 0
        var selectedSelectiveColorBandIndex = 0
        var gradingZone: ColorGradingZone = .shadows
        var gradingGlobalSelected = false
        var lookSearchExpanded = false
        var choosingMasterRecipe = false
        var adjustmentFine = false
        var presetLibraryRevision = UUID()
    }

    @Observable
    final class ToolState {
        var workspaceDraft: EditorToolDraft?
        var toolWorkspaceOpen = false
        var workspaceDraftID = UUID()
        var inspection = InspectionSessionState()
        var focusPointInfo: FocusPointInfo? = nil
        var focusPointSourceRevision: UUID? = nil
        var focusPointLoading: Bool = false
        @ObservationIgnored var focusPointGeneration: UInt64 = 0
        var selectedGroup = EditorAdjustmentGroup.looks
        var localGroupSelected = false
        var selectedAdjustment: AdjustmentKind? = nil
        var selectedHDRRenditionTool: EditorToolSelection? = nil
        var selectedColorScienceTool: EditorToolSelection? = nil
        var lensSelected = false
        var geometrySelected = false
        var localMasksSelected = false
        var spotHealSelected = false
        var pendingToolSelection: EditorToolSelection?
        var pendingWorkspaceTool: IOSEditorWorkspaceTool?
        var draftExitPresented = false
        var isAdjustingSlider = false
        var rulerFocusPhase = RulerFocusPhase.idle
        var hslTargetEnabled = false
        var hslTargetAxis: HSLAxis = .hue
        var hslTargetInteraction = HSLTargetInteraction()
        var hslTargetPoint: CGPoint?
        var hslTargetNotice: HSLTargetAvailability?
        var hslTargetHistoryActive = false
        var curveTargetEnabled = false
        var curveTargetChannel: ToneCurveChannel = .rgb
        var curveTargetInteraction = CurveTargetInteraction()
        var curveTargetPoint: CGPoint?
        var curveTargetNotice: HSLTargetAvailability?
        var curveTargetHistoryActive = false
        var wbEyedropperEnabled = false
        var wbProbeSampling = false
        var wbProbeNotice: WBProbeNotice?
        var pointColorEyedropperEnabled = false
        var selectedMaskLayerID: String? = nil
        var selectedMaskComponentID: String? = nil
        var maskOverlayVisible = false
        var maskOverlaySelectedLayerOnly = false
        var maskBrushRadius: Double = 0.03
        var maskBrushFeather: Double = 50.0
        var maskBrushFlow: Double = 100.0
        var maskBrushDensity: Double = 100.0
        var maskBrushAutoMask = false
        var maskBrushErase = false
        var maskRangeEyedropperActive = false
        var maskRangeSampleNotice: String? = nil
        var selectedSpotHealID: String? = nil
        var spotHealMode: SpotHealMode = .heal
        var spotHealSourceMode: SpotHealSourceMode = .auto
        var spotHealRadius: Double = 0.015
        var spotHealFeather: Double = 50.0
        var spotHealOpacity: Double = 100.0
        var preparedLocalResetCandidate: PhotoEditState? = nil
        var preparedLocalResetScope: IOSAdjustmentResetScope? = nil
        var maskActiveBrushPoint: CGPoint? = nil
        var maskActiveSpotPoint: CGPoint? = nil
        @ObservationIgnored var maskCanvasSession: AnyObject? = nil
    }

    @Observable
    final class DocumentState {
        var showingRecentPhotos = false
        var recentPhotoFilter = PhotoEditFilter.all
        var recentPhotoScrollID: String?
        var recentPhotoToOpen: RecentPhoto?
        var recentImportRequested = false
        var recentOpenError: String?
        var recentFailedPhoto: RecentPhoto?
        var recentReselection: RecentPhoto?
        var showingLegacyAssetEdit = false
        var preparedReset: PreparedEditorReset?
        var preparedResetScope: EditorAdjustmentScope?
        var resetConfirmationPresented = false
        var showingCameraWorkspace = false
        var cameraOriginalToOpen: URL?
        var pendingPhotoImport = false
        var pendingFileImport = false
        var pendingSystemPhotoURLs: [[URL]] = []
        var selectedPhotoItem: PhotosPickerItem?
        var photoImportRequestID: UUID?
        var showingPhotoImporter = false
        var documentImportKind = EditorDocumentImportKind.photo
        var showingDocumentImporter = false
        var pendingLookCompatibility: EditorOpaquePresentation?
        var confirmedLookCompatibility: Any?
        var pendingDCPImportOptions: EditorOpaquePresentation?
        var confirmedDCPImportOptions: Any?
        var renamingLook: EditorRenamingLook?
        var renamedLUTName = ""
        var showingLookRename = false
        var deletingLook: EditorRenamingLook?
        var showingUnreadableLooks = false
        var showingProcessingContext = false
        var confirmingProcessingRollback = false
        var adjustmentSheet: IOSAdjustmentSheet?
        var pendingAdjustmentAction: IOSAdjustmentAction?
        var queuedPresetAction: IOSAdjustmentAction?
        var applyingPreset: AdjustmentPreset?
        var returnToPresetLibrary = false
        var photoPickerKind = EditorPhotoPickerKind.photo
        var showingSnapshots = false
        var showingReferenceRecentPicker = false

        // MARK: - XMP Look & Preset Import
        var pendingXmpLookImport: EditorOpaquePresentation?
        var confirmedXmpLookImport: Bool?
        var pendingXmpParametricRoute: EditorOpaquePresentation?
        var confirmedXmpParametricRoute: Bool?
        var pendingXmpPresetImport: EditorOpaquePresentation?
    }

    @Observable
    final class ExportState {
        var showingBatchSelection = false
        var queuedCollectionEdit: String?
        var queuedCollectionExistingBatch = false
        var pendingCollectionNavigation: IOSCollectionNavigation?
        var showingBatchExport = false
        var batchExportHandle: (any EditorBatchExportHandle)?
        var showingExportSize = false
        var showingPrivacy = false
        var showingAbout = false
        var exportLongEdge: Int?
        var exportOutputSharpening: OutputSharpening = .off
        var exportTiffCompression: TiffCompression = .deflate
        var exportColorSpace: ExportColorSpace = .sRGB
        var singleExportFormat: BatchOutputFormat = .jpeg
        var fileExportRequest: FileExportRequest?
    }

    @Observable
    final class StatusState {
        var isImporting = false
        var isSaving = false
        var autoExposing = false
        var toolNoticeMessage: String?
        var photoInfoMode = PhotoInfoMode.hidden
        var photoInformation: PhotoInformation?
    }

    let canvasState = CanvasState()
    let settingsState = SettingsState()
    let toolState = ToolState()
    let documentState = DocumentState()
    let exportState = ExportState()
    let statusState = StatusState()

    @ObservationIgnored weak var backend: (any EditorCoordinatorBackend)?
    @ObservationIgnored private let draftStoreProvider: () throws -> any EditorToolDraftStoring
    @ObservationIgnored let photoSourceLoader: (PhotosPickerItem) async throws -> PhotoImportSource
    @ObservationIgnored private let releaseImportedFile: (URL) -> Void
#if canImport(UIKit)
    @ObservationIgnored nonisolated(unsafe) private var focusPointMemoryWarningObserver: NSObjectProtocol?
#endif

    // MARK: - Recent photos & legacy asset edit state
    var showingRecentPhotos: Bool {
        get { documentState.showingRecentPhotos }
        set { documentState.showingRecentPhotos = newValue }
    }
    var recentPhotoFilter: PhotoEditFilter {
        get { documentState.recentPhotoFilter }
        set { documentState.recentPhotoFilter = newValue }
    }
    var recentPhotoScrollID: String? {
        get { documentState.recentPhotoScrollID }
        set { documentState.recentPhotoScrollID = newValue }
    }
    var recentPhotoToOpen: RecentPhoto? {
        get { documentState.recentPhotoToOpen }
        set { documentState.recentPhotoToOpen = newValue }
    }
    var recentImportRequested: Bool {
        get { documentState.recentImportRequested }
        set { documentState.recentImportRequested = newValue }
    }
    var recentOpenError: String? {
        get { documentState.recentOpenError }
        set { documentState.recentOpenError = newValue }
    }
    var recentFailedPhoto: RecentPhoto? {
        get { documentState.recentFailedPhoto }
        set { documentState.recentFailedPhoto = newValue }
    }
    var recentReselection: RecentPhoto? {
        get { documentState.recentReselection }
        set { documentState.recentReselection = newValue }
    }
    var showingLegacyAssetEdit: Bool {
        get { documentState.showingLegacyAssetEdit }
        set { documentState.showingLegacyAssetEdit = newValue }
    }
    @ObservationIgnored var legacyAssetEditDecision: CheckedContinuation<Bool?, Never>?

    // MARK: - Settings, tool navigation & workspace draft state
    var settings: RawSettings {
        get { settingsState.settings }
        set { settingsState.settings = newValue }
    }
    var settingsRevision: UUID {
        get { settingsState.settingsRevision }
        set { settingsState.settingsRevision = newValue }
    }
    var workspaceDraft: EditorToolDraft? {
        get { toolState.workspaceDraft }
        set { toolState.workspaceDraft = newValue }
    }
    var toolWorkspaceOpen: Bool {
        get { toolState.toolWorkspaceOpen }
        set { toolState.toolWorkspaceOpen = newValue }
    }
    var workspaceDraftID: UUID {
        get { toolState.workspaceDraftID }
        set { toolState.workspaceDraftID = newValue }
    }
    var lookSearchExpanded: Bool {
        get { settingsState.lookSearchExpanded }
        set { settingsState.lookSearchExpanded = newValue }
    }
    var photoViewing: PhotoViewingState {
        get { canvasState.photoViewing }
        set { canvasState.photoViewing = newValue }
    }
    var photoViewport: PhotoViewport {
        get { canvasState.photoViewport }
        set { canvasState.photoViewport = newValue }
    }
    var inspection: InspectionSessionState {
        get { toolState.inspection }
        set { toolState.inspection = newValue }
    }
    var focusPointInfo: FocusPointInfo? {
        get { toolState.focusPointInfo }
        set { toolState.focusPointInfo = newValue }
    }
    var focusPointSourceRevision: UUID? {
        get { toolState.focusPointSourceRevision }
        set { toolState.focusPointSourceRevision = newValue }
    }
    var focusPointLoading: Bool {
        get { toolState.focusPointLoading }
        set { toolState.focusPointLoading = newValue }
    }
    var focusPointGeneration: UInt64 {
        get { toolState.focusPointGeneration }
        set { toolState.focusPointGeneration = newValue }
    }

    func clearFocusPointCache() {
        focusPointGeneration &+= 1
        focusPointInfo = nil
        focusPointSourceRevision = nil
        focusPointLoading = false
    }
    var selectedGroup: EditorAdjustmentGroup {
        get { toolState.selectedGroup }
        set { toolState.selectedGroup = newValue }
    }
    var localGroupSelected: Bool {
        get { toolState.localGroupSelected }
        set { toolState.localGroupSelected = newValue }
    }
    var selectedAdjustment: AdjustmentKind? {
        get { toolState.selectedAdjustment }
        set { toolState.selectedAdjustment = newValue }
    }
    var selectedHDRRenditionTool: EditorToolSelection? {
        get { toolState.selectedHDRRenditionTool }
        set { toolState.selectedHDRRenditionTool = newValue }
    }
    var selectedColorScienceTool: EditorToolSelection? {
        get { toolState.selectedColorScienceTool }
        set { toolState.selectedColorScienceTool = newValue }
    }
    var lensSelected: Bool {
        get { toolState.lensSelected }
        set { toolState.lensSelected = newValue }
    }
    var geometrySelected: Bool {
        get { toolState.geometrySelected }
        set { toolState.geometrySelected = newValue }
    }
    var localMasksSelected: Bool {
        get { toolState.localMasksSelected }
        set { toolState.localMasksSelected = newValue }
    }
    var spotHealSelected: Bool {
        get { toolState.spotHealSelected }
        set { toolState.spotHealSelected = newValue }
    }
    var choosingMasterRecipe: Bool {
        get { settingsState.choosingMasterRecipe }
        set { settingsState.choosingMasterRecipe = newValue }
    }
    var histogramExpanded: Bool {
        get { canvasState.histogramExpanded }
        set { canvasState.histogramExpanded = newValue }
    }
    var referenceView: ReferenceViewState {
        get { canvasState.referenceView }
        set { canvasState.referenceView = newValue }
    }
    var pendingToolSelection: EditorToolSelection? {
        get { toolState.pendingToolSelection }
        set { toolState.pendingToolSelection = newValue }
    }
    var pendingWorkspaceTool: IOSEditorWorkspaceTool? {
        get { toolState.pendingWorkspaceTool }
        set { toolState.pendingWorkspaceTool = newValue }
    }
    var draftExitPresented: Bool {
        get { toolState.draftExitPresented }
        set { toolState.draftExitPresented = newValue }
    }
    var adjustmentFine: Bool {
        get { settingsState.adjustmentFine }
        set { settingsState.adjustmentFine = newValue }
    }

    // MARK: - Geometry, lens, HSL, grading, slider & reset state
    var isImporting: Bool {
        get { statusState.isImporting }
        set { statusState.isImporting = newValue }
    }
    var isSaving: Bool {
        get { statusState.isSaving }
        set { statusState.isSaving = newValue }
    }
    var isAdjustingSlider: Bool {
        get { toolState.isAdjustingSlider }
        set { toolState.isAdjustingSlider = newValue }
    }
    var rulerFocusPhase: RulerFocusPhase {
        get { toolState.rulerFocusPhase }
        set { toolState.rulerFocusPhase = newValue }
    }
    @ObservationIgnored var rulerFocusTask: Task<Void, Never>?
    var geometryDraft: GeometrySettings? {
        get { canvasState.geometryDraft }
        set { canvasState.geometryDraft = newValue }
    }
    var geometryAspectPreset: CropAspectPreset {
        get { canvasState.geometryAspectPreset }
        set { canvasState.geometryAspectPreset = newValue }
    }
    var geometryLockedRatio: Double? {
        get { canvasState.geometryLockedRatio }
        set { canvasState.geometryLockedRatio = newValue }
    }
    var geometryAspectSwapped: Bool {
        get { canvasState.geometryAspectSwapped }
        set { canvasState.geometryAspectSwapped = newValue }
    }
    var geometryGrid: Bool {
        get { canvasState.geometryGrid }
        set { canvasState.geometryGrid = newValue }
    }
    var geometryPerspective: Bool {
        get { canvasState.geometryPerspective }
        set { canvasState.geometryPerspective = newValue }
    }
    var geometryRotation: Bool {
        get { canvasState.geometryRotation }
        set { canvasState.geometryRotation = newValue }
    }
    var lensDraft: RawSettings? {
        get { settingsState.lensDraft }
        set { settingsState.lensDraft = newValue }
    }
    var hslChannel: Int {
        get { settingsState.hslChannel }
        set { settingsState.hslChannel = newValue }
    }
    var hslTargetEnabled: Bool {
        get { toolState.hslTargetEnabled }
        set { toolState.hslTargetEnabled = newValue }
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
    var hslTargetHistoryActive: Bool {
        get { toolState.hslTargetHistoryActive }
        set { toolState.hslTargetHistoryActive = newValue }
    }
    var curveTargetEnabled: Bool {
        get { toolState.curveTargetEnabled }
        set { toolState.curveTargetEnabled = newValue }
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
    var curveTargetHistoryActive: Bool {
        get { toolState.curveTargetHistoryActive }
        set { toolState.curveTargetHistoryActive = newValue }
    }
    enum WBProbeNotice: Equatable { case overexposed, outside, stale, unavailable, failed }
    var wbEyedropperEnabled: Bool {
        get { toolState.wbEyedropperEnabled }
        set { toolState.wbEyedropperEnabled = newValue }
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
        set { toolState.pointColorEyedropperEnabled = newValue }
    }
    var selectedMaskLayerID: String? {
        get { toolState.selectedMaskLayerID }
        set { toolState.selectedMaskLayerID = newValue }
    }
    var selectedMaskComponentID: String? {
        get { toolState.selectedMaskComponentID }
        set { toolState.selectedMaskComponentID = newValue }
    }
    var maskOverlayVisible: Bool {
        get { toolState.maskOverlayVisible }
        set { toolState.maskOverlayVisible = newValue }
    }
    var maskOverlaySelectedLayerOnly: Bool {
        get { toolState.maskOverlaySelectedLayerOnly }
        set { toolState.maskOverlaySelectedLayerOnly = newValue }
    }
    var maskBrushRadius: Double {
        get { toolState.maskBrushRadius }
        set { toolState.maskBrushRadius = newValue }
    }
    var maskBrushFeather: Double {
        get { toolState.maskBrushFeather }
        set { toolState.maskBrushFeather = newValue }
    }
    var maskBrushFlow: Double {
        get { toolState.maskBrushFlow }
        set { toolState.maskBrushFlow = newValue }
    }
    var maskBrushDensity: Double {
        get { toolState.maskBrushDensity }
        set { toolState.maskBrushDensity = newValue }
    }
    var maskBrushAutoMask: Bool {
        get { toolState.maskBrushAutoMask }
        set { toolState.maskBrushAutoMask = newValue }
    }
    var maskBrushErase: Bool {
        get { toolState.maskBrushErase }
        set { toolState.maskBrushErase = newValue }
    }
    var maskRangeEyedropperActive: Bool {
        get { toolState.maskRangeEyedropperActive }
        set { toolState.maskRangeEyedropperActive = newValue }
    }
    var maskRangeSampleNotice: String? {
        get { toolState.maskRangeSampleNotice }
        set { toolState.maskRangeSampleNotice = newValue }
    }
    var selectedSpotHealID: String? {
        get { toolState.selectedSpotHealID }
        set { toolState.selectedSpotHealID = newValue }
    }
    var spotHealMode: SpotHealMode {
        get { toolState.spotHealMode }
        set { toolState.spotHealMode = newValue }
    }
    var spotHealSourceMode: SpotHealSourceMode {
        get { toolState.spotHealSourceMode }
        set { toolState.spotHealSourceMode = newValue }
    }
    var spotHealRadius: Double {
        get { toolState.spotHealRadius }
        set { toolState.spotHealRadius = newValue }
    }
    var spotHealFeather: Double {
        get { toolState.spotHealFeather }
        set { toolState.spotHealFeather = newValue }
    }
    var spotHealOpacity: Double {
        get { toolState.spotHealOpacity }
        set { toolState.spotHealOpacity = newValue }
    }
    var maskActiveBrushPoint: CGPoint? {
        get { toolState.maskActiveBrushPoint }
        set { toolState.maskActiveBrushPoint = newValue }
    }
    var maskActiveSpotPoint: CGPoint? {
        get { toolState.maskActiveSpotPoint }
        set { toolState.maskActiveSpotPoint = newValue }
    }
    var selectedPointColorSwatchIndex: Int {
        get { settingsState.selectedPointColorSwatchIndex }
        set { settingsState.selectedPointColorSwatchIndex = newValue }
    }
    var selectedSelectiveColorBandIndex: Int {
        get { settingsState.selectedSelectiveColorBandIndex }
        set { settingsState.selectedSelectiveColorBandIndex = newValue }
    }
    var gradingZone: ColorGradingZone {
        get { settingsState.gradingZone }
        set { settingsState.gradingZone = newValue }
    }
    var gradingGlobalSelected: Bool {
        get { settingsState.gradingGlobalSelected }
        set { settingsState.gradingGlobalSelected = newValue }
    }
    var preparedReset: PreparedEditorReset? {
        get { documentState.preparedReset }
        set { documentState.preparedReset = newValue }
    }
    var preparedResetScope: EditorAdjustmentScope? {
        get { documentState.preparedResetScope }
        set { documentState.preparedResetScope = newValue }
    }
    var resetConfirmationPresented: Bool {
        get { documentState.resetConfirmationPresented }
        set { documentState.resetConfirmationPresented = newValue }
    }
    var autoExposing: Bool {
        get { statusState.autoExposing }
        set { statusState.autoExposing = newValue }
    }

    // MARK: - Camera, photo/document/look import & look management modals
    var showingCameraWorkspace: Bool {
        get { documentState.showingCameraWorkspace }
        set { documentState.showingCameraWorkspace = newValue }
    }
    var cameraOriginalToOpen: URL? {
        get { documentState.cameraOriginalToOpen }
        set { documentState.cameraOriginalToOpen = newValue }
    }
    var pendingPhotoImport: Bool {
        get { documentState.pendingPhotoImport }
        set { documentState.pendingPhotoImport = newValue }
    }
    var pendingFileImport: Bool {
        get { documentState.pendingFileImport }
        set { documentState.pendingFileImport = newValue }
    }
    var pendingSystemPhotoURLs: [[URL]] {
        get { documentState.pendingSystemPhotoURLs }
        set { documentState.pendingSystemPhotoURLs = newValue }
    }
    var selectedPhotoItem: PhotosPickerItem? {
        get { documentState.selectedPhotoItem }
        set { documentState.selectedPhotoItem = newValue }
    }
    @ObservationIgnored var photoImportTask: Task<Void, Never>?
    var photoImportRequestID: UUID? {
        get { documentState.photoImportRequestID }
        set { documentState.photoImportRequestID = newValue }
    }
    var showingPhotoImporter: Bool {
        get { documentState.showingPhotoImporter }
        set { documentState.showingPhotoImporter = newValue }
    }
    var documentImportKind: EditorDocumentImportKind {
        get { documentState.documentImportKind }
        set { documentState.documentImportKind = newValue }
    }
    var showingDocumentImporter: Bool {
        get { documentState.showingDocumentImporter }
        set { documentState.showingDocumentImporter = newValue }
    }
    var pendingLookCompatibility: EditorOpaquePresentation? {
        get { documentState.pendingLookCompatibility }
        set { documentState.pendingLookCompatibility = newValue }
    }
    @ObservationIgnored var lookCompatibilityCompletion: Any?
    var confirmedLookCompatibility: Any? {
        get { documentState.confirmedLookCompatibility }
        set { documentState.confirmedLookCompatibility = newValue }
    }
    var pendingDCPImportOptions: EditorOpaquePresentation? {
        get { documentState.pendingDCPImportOptions }
        set { documentState.pendingDCPImportOptions = newValue }
    }
    @ObservationIgnored var dcpImportOptionsCompletion: Any?
    var confirmedDCPImportOptions: Any? {
        get { documentState.confirmedDCPImportOptions }
        set { documentState.confirmedDCPImportOptions = newValue }
    }

    // MARK: - XMP Look & Preset Import
    var pendingXmpLookImport: EditorOpaquePresentation? {
        get { documentState.pendingXmpLookImport }
        set { documentState.pendingXmpLookImport = newValue }
    }
    @ObservationIgnored var xmpLookImportCompletion: Any?
    var confirmedXmpLookImport: Bool? {
        get { documentState.confirmedXmpLookImport }
        set { documentState.confirmedXmpLookImport = newValue }
    }
    var pendingXmpParametricRoute: EditorOpaquePresentation? {
        get { documentState.pendingXmpParametricRoute }
        set { documentState.pendingXmpParametricRoute = newValue }
    }
    @ObservationIgnored var xmpParametricRouteCompletion: Any?
    var confirmedXmpParametricRoute: Bool? {
        get { documentState.confirmedXmpParametricRoute }
        set { documentState.confirmedXmpParametricRoute = newValue }
    }
    var pendingXmpPresetImport: XmpPresetImportDraft? {
        get { documentState.pendingXmpPresetImport?.value as? XmpPresetImportDraft }
        set { documentState.pendingXmpPresetImport = newValue.map { EditorOpaquePresentation(value: $0) } }
    }

    func openXmpPresetImport(_ draft: XmpPresetImportDraft) {
        pendingXmpPresetImport = draft
        if adjustmentSheet == nil {
            adjustmentSheet = .presets
        }
    }
    var renamingLook: EditorRenamingLook? {
        get { documentState.renamingLook }
        set { documentState.renamingLook = newValue }
    }
    var renamedLUTName: String {
        get { documentState.renamedLUTName }
        set { documentState.renamedLUTName = newValue }
    }
    var showingLookRename: Bool {
        get { documentState.showingLookRename }
        set { documentState.showingLookRename = newValue }
    }
    var deletingLook: EditorRenamingLook? {
        get { documentState.deletingLook }
        set { documentState.deletingLook = newValue }
    }
    var showingUnreadableLooks: Bool {
        get { documentState.showingUnreadableLooks }
        set { documentState.showingUnreadableLooks = newValue }
    }
    var toolNoticeMessage: String? {
        get { statusState.toolNoticeMessage }
        set { statusState.toolNoticeMessage = newValue }
    }
    @ObservationIgnored private var toolNoticeTask: Task<Void, Never>?

    func showToolNotice(_ message: String) {
        toolNoticeTask?.cancel()
        toolNoticeMessage = message
        toolNoticeTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 2_500_000_000)
            guard !Task.isCancelled else { return }
            self?.toolNoticeMessage = nil
        }
    }

    // MARK: - Processing context, adjustment transfer, presets, batch & export modals
    var showingProcessingContext: Bool {
        get { documentState.showingProcessingContext }
        set { documentState.showingProcessingContext = newValue }
    }
    var confirmingProcessingRollback: Bool {
        get { documentState.confirmingProcessingRollback }
        set { documentState.confirmingProcessingRollback = newValue }
    }
    var adjustmentSheet: IOSAdjustmentSheet? {
        get { documentState.adjustmentSheet }
        set { documentState.adjustmentSheet = newValue }
    }
    var pendingAdjustmentAction: IOSAdjustmentAction? {
        get { documentState.pendingAdjustmentAction }
        set { documentState.pendingAdjustmentAction = newValue }
    }
    var queuedPresetAction: IOSAdjustmentAction? {
        get { documentState.queuedPresetAction }
        set { documentState.queuedPresetAction = newValue }
    }
    var applyingPreset: AdjustmentPreset? {
        get { documentState.applyingPreset }
        set { documentState.applyingPreset = newValue }
    }
    var returnToPresetLibrary: Bool {
        get { documentState.returnToPresetLibrary }
        set { documentState.returnToPresetLibrary = newValue }
    }
    var photoPickerKind: EditorPhotoPickerKind {
        get { documentState.photoPickerKind }
        set { documentState.photoPickerKind = newValue }
    }
    var showingSnapshots: Bool {
        get { documentState.showingSnapshots }
        set { documentState.showingSnapshots = newValue }
    }
    var showingReferenceRecentPicker: Bool {
        get { documentState.showingReferenceRecentPicker }
        set { documentState.showingReferenceRecentPicker = newValue }
    }
    var presetLibraryRevision: UUID {
        get { settingsState.presetLibraryRevision }
        set { settingsState.presetLibraryRevision = newValue }
    }
    @ObservationIgnored var checkedBatchRecovery = false
    var showingBatchSelection: Bool {
        get { exportState.showingBatchSelection }
        set { exportState.showingBatchSelection = newValue }
    }
    var queuedCollectionEdit: String? {
        get { exportState.queuedCollectionEdit }
        set { exportState.queuedCollectionEdit = newValue }
    }
    @ObservationIgnored var collectionBatchHandoff = EditorCollectionBatchHandoff()
    var queuedCollectionExistingBatch: Bool {
        get { exportState.queuedCollectionExistingBatch }
        set { exportState.queuedCollectionExistingBatch = newValue }
    }
    var pendingCollectionNavigation: IOSCollectionNavigation? {
        get { exportState.pendingCollectionNavigation }
        set { exportState.pendingCollectionNavigation = newValue }
    }
    var showingBatchExport: Bool {
        get { exportState.showingBatchExport }
        set { exportState.showingBatchExport = newValue }
    }
    var batchExportHandle: (any EditorBatchExportHandle)? {
        get { exportState.batchExportHandle }
        set { exportState.batchExportHandle = newValue }
    }
    var photoInfoMode: PhotoInfoMode {
        get { statusState.photoInfoMode }
        set { statusState.photoInfoMode = newValue }
    }
    var photoInformation: PhotoInformation? {
        get { statusState.photoInformation }
        set { statusState.photoInformation = newValue }
    }
    var showingExportSize: Bool {
        get { exportState.showingExportSize }
        set { exportState.showingExportSize = newValue }
    }
    static let defaultPhotoMarginPreferenceKey = "rawlab.photoMargin.enabled"

    var showingPrivacy: Bool {
        get { exportState.showingPrivacy }
        set { exportState.showingPrivacy = newValue }
    }
    var showingAbout: Bool {
        get { exportState.showingAbout }
        set { exportState.showingAbout = newValue }
    }
    var showingAnalogDarkroomTab = false
    var showingAnalogLicenseSheet = false
    var analogLicensePromptMessage: String?
    var analogLicenseVersion = 0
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
    var singleExportFormat: BatchOutputFormat {
        get { exportState.singleExportFormat }
        set { exportState.singleExportFormat = newValue }
    }
    var fileExportRequest: FileExportRequest? {
        get { exportState.fileExportRequest }
        set { exportState.fileExportRequest = newValue }
    }

    init(
        backend: (any EditorCoordinatorBackend)? = nil,
        draftStoreProvider: @escaping () throws -> any EditorToolDraftStoring = { try EditorToolDraftStore.appStore() },
        photoSourceLoader: @escaping (PhotosPickerItem) async throws -> PhotoImportSource = { try await PhotoImportFile.load(from: $0) },
        releaseImportedFile: @escaping (URL) -> Void = { PhotoImportFile.release($0) }
    ) {
        self.backend = backend
        self.draftStoreProvider = draftStoreProvider
        self.photoSourceLoader = photoSourceLoader
        self.releaseImportedFile = releaseImportedFile
#if canImport(UIKit)
        focusPointMemoryWarningObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.didReceiveMemoryWarningNotification,
            object: nil,
            queue: .main
        ) { [weak self] _ in
            MainActor.assumeIsolated {
                self?.clearFocusPointCache()
            }
        }
#endif
    }

    deinit {
#if canImport(UIKit)
        if let observer = focusPointMemoryWarningObserver {
            NotificationCenter.default.removeObserver(observer)
        }
#endif
    }

    func attachIfNeeded(backend: any EditorCoordinatorBackend) {
        if self.backend !== backend {
            self.backend = backend
        }
    }

    // MARK: - Derived state

    var showingBefore: Bool {
        get { photoViewing.holdingBefore }
        set {
            if newValue { photoViewing.beginHolding(isDraft: isEditorDraftActive) }
            else { photoViewing.endTemporaryViewing() }
        }
    }

    var editingLocked: Bool {
        isImporting || isSaving || (backend?.isBusy == true) || (batchExportHandle?.isRunning == true)
    }

    var editorBusy: Bool {
        (backend?.isBusy == true) || (backend?.isLoadingLUTs == true) || (backend?.isImportingLooks == true) || (backend?.isUpdatingLooks == true) || editingLocked
    }

    var workingSettings: RawSettings {
        get { editorDraftSnapshot.projecting(on: settings) }
        set {
            guard !editorBusy else { return }
            if var draft = workspaceDraft {
                draft.update(newValue, geometry: geometryDraftState, interactive: isAdjustingSlider)
                workspaceDraft = draft
            } else {
                settings = newValue
            }
        }
    }

    var geometryDraftState: EditorGeometryDraftState {
        EditorGeometryDraftState(
            preset: geometryAspectPreset.rawValue,
            lockedRatio: geometryLockedRatio,
            swapped: geometryAspectSwapped,
            grid: geometryGrid,
            includesLens: workspaceDraft?.step.geometry.includesLens ?? false
        )
    }

    var effectivePreviewSettings: RawSettings {
        editorDraftSnapshot.projecting(on: settings)
    }

    var editorDraftSnapshot: EditorDraftSnapshot {
        EditorDraftSnapshot(
            geometry: geometryDraft,
            lens: lensDraft,
            tool: currentEditorTool,
            destination: pendingToolSelection,
            workspace: !toolWorkspaceOpen ? nil : workspaceDraft
        )
    }

    var draftPreviewSettings: RawSettings {
        previewSettings(for: editorDraftSnapshot)
    }

    func previewSettings(for draft: EditorDraftSnapshot) -> RawSettings {
        var result = draft.projecting(on: settings)
        if geometrySelected { result.setGeometrySettings(GeometrySettings()) }
        return result
    }

    var isEditorDraftActive: Bool {
        toolWorkspaceOpen && workspaceDraft != nil
    }

    var isEditorDraftChanged: Bool {
        editorDraftSnapshot.isChanged(from: settings)
    }

    var currentEditorTool: EditorToolSelection {
        if geometrySelected { return .geometry }
        if lensSelected { return .lens }
        if choosingMasterRecipe { return .recipe }
        if let selectedHDRRenditionTool { return selectedHDRRenditionTool }
        if let selectedColorScienceTool { return selectedColorScienceTool }
        return selectedAdjustment.map(EditorToolSelection.adjustment) ?? .film
    }

    var currentWorkspaceTool: IOSEditorWorkspaceTool {
        if localMasksSelected { return .localMasks }
        if spotHealSelected { return .spotHeal }
        return .standard(currentEditorTool)
    }

    var localMaskToolActive: Bool {
        localMasksSelected && isEditorDraftActive && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var spotHealToolActive: Bool {
        spotHealSelected && isEditorDraftActive && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var pointColorEyedropperActive: Bool {
        pointColorEyedropperEnabled && isEditorDraftActive &&
            currentEditorTool == .pointColor && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var hslTargetActive: Bool {
        hslTargetEnabled && selectedAdjustment == .hsl && isEditorDraftActive &&
            currentEditorTool == .adjustment(.hsl) && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented
    }

    var curveTargetActive: Bool {
        curveTargetEnabled && selectedAdjustment == .toneCurve && isEditorDraftActive &&
            currentEditorTool == .adjustment(.toneCurve) && !editorBusy &&
            adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented
    }

    var canUseWBProbe: Bool {
        guard let backend, !workingSettings.isHDREditing else { return false }
        if backend.isRasterSource { return workingSettings.masterRecipeID == nil }
        guard backend.isRawSource else { return false }
        if backend.isX3fSource && workingSettings.x3fMode == .normal { return false }
        return backend.cameraWhiteBalance != nil
    }

    var wbProbeActive: Bool {
        wbEyedropperEnabled && canUseWBProbe && (selectedAdjustment == .temperature || selectedAdjustment == .tint) &&
            isEditorDraftActive &&
            (currentEditorTool == .adjustment(.temperature) || currentEditorTool == .adjustment(.tint)) &&
            !editorBusy && adjustmentSheet == nil && !draftExitPresented && !resetConfirmationPresented &&
            !settings.isHDREditing
    }

    var canStartFileExport: Bool {
        !isSaving && !showingExportSize && fileExportRequest == nil
    }

    var resetSnapshot: PhotoEditState {
        let state = backend?.currentEditState(settings: settings)
            ?? PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
        return state.replacing(settings: effectivePreviewSettings, preservingFilmID: state.filmID)
    }

    var resetContext: EditorAdjustmentContext {
        let wb = backend?.cameraWhiteBalance
        return EditorAdjustmentContext(
            isRaw: backend?.isRawSource == true,
            defaultExposureMode: RawSettings.default.exposureMode,
            cameraTemperature: wb?.isCalibrated == true ? wb?.temperature : nil,
            cameraTint: wb?.isCalibrated == true ? wb?.tint : nil,
            analogAvailable: backend?.adjustmentAnalogAvailable ?? true
        )
    }

    func resetModified(_ scope: EditorAdjustmentScope) -> Bool {
        EditorAdjustmentRules.isModified(scope, snapshot: resetSnapshot, context: resetContext)
    }

    // MARK: - Draft & tool navigation transitions

    func syncGeometryDraft() {
        guard var draft = workspaceDraft, draft.tool == .geometry || draft.tool == .lens else { return }
        var value = draft.value
        if let geometryDraft { value.setGeometrySettings(geometryDraft) }
        if let lensDraft { value.lensCorrection = lensDraft.lensCorrection }
        draft.update(value, geometry: geometryDraftState, interactive: isAdjustingSlider)
        workspaceDraft = draft
    }

    func undoEditorDraft() {
        workspaceDraft?.undo()
        restoreDraftControls()
    }

    func redoEditorDraft() {
        workspaceDraft?.redo()
        restoreDraftControls()
    }

    func restoreDraftControls() {
        guard let draft = workspaceDraft else { return }
        if geometrySelected { geometryDraft = draft.value.geometrySettings }
        if lensSelected { lensDraft = draft.value }
        geometryAspectPreset = CropAspectPreset(rawValue: draft.step.geometry.preset) ?? .free
        geometryLockedRatio = draft.step.geometry.lockedRatio
        geometryAspectSwapped = draft.step.geometry.swapped
        geometryGrid = draft.step.geometry.grid
        syncLocalWorkspaceSelectionFromSettings()
    }

    func preserveEditorDraft() {
        guard var draft = workspaceDraft, let identity = backend?.sourceIdentity else { return }
        syncGeometryDraft()
        draft = workspaceDraft ?? draft
        draft.finishInteraction()
        do {
            try draftStoreProvider().save(identity: identity, draft: draft)
        } catch {
            backend?.statusMessage = L10n.text("无法保存编辑草稿。")
        }
    }

    func restoreEditorDraft() {
        guard workspaceDraft == nil, let identity = backend?.sourceIdentity, !editorBusy else { return }
        do {
            guard let draft = try draftStoreProvider().load(identity: identity, committed: settings) else { return }
            if draft.workspaceTool.isLocalWorkspace && settings.isHDREditing {
                clearRecoverableDraft()
                return
            }
            activateWorkspaceTool(draft.workspaceTool)
            workspaceDraft = draft
            restoreDraftControls()
            syncLocalWorkspaceSelectionFromSettings()
            previewEditorDraft()
        } catch {
            backend?.statusMessage = L10n.text("无法恢复编辑草稿，已保留已应用的调整。")
        }
    }

    func syncLocalWorkspaceSelectionFromSettings() {
        if localMasksSelected {
            let layers = workingSettings.localMaskSettings.layers
            if let layerID = selectedMaskLayerID, let layer = layers.first(where: { $0.id == layerID }) {
                if let compID = selectedMaskComponentID, !layer.components.contains(where: { $0.id == compID }) {
                    selectedMaskComponentID = layer.components.first?.id
                }
            } else {
                selectedMaskLayerID = layers.first?.id
                selectedMaskComponentID = layers.first?.components.first?.id
            }
        } else if spotHealSelected {
            let items = workingSettings.spotHealSettings.items
            if let itemID = selectedSpotHealID, !items.contains(where: { $0.id == itemID }) {
                selectedSpotHealID = items.first?.id
            } else if selectedSpotHealID == nil {
                selectedSpotHealID = items.first?.id
            }
        }
    }

    func clearRecoverableDraft() {
        guard let identity = backend?.sourceIdentity else { return }
        try? draftStoreProvider().clear(identity: identity)
    }

    func selectEditorTool(_ selection: EditorToolSelection) {
        selectWorkspaceTool(.standard(selection))
    }

    func selectWorkspaceTool(_ selection: IOSEditorWorkspaceTool) {
        guard !editorBusy else { return }
        if selection.isLocalWorkspace && settings.isHDREditing {
            backend?.statusMessage = L10n.text("HDR 模式暂不支持此工具。")
            return
        }
        closeQuickPresets()
        if selection == currentWorkspaceTool && toolWorkspaceOpen {
            return
        }
        if isEditorDraftChanged {
            pendingWorkspaceTool = selection
            pendingToolSelection = selection.standardTool
            draftExitPresented = true
            return
        }
        activateWorkspaceTool(selection)
    }

    func activateEditorTool(_ selection: EditorToolSelection, resettingFine: Bool = true, leavingWorkspace: Bool = false) {
        activateWorkspaceTool(.standard(selection), resettingFine: resettingFine, leavingWorkspace: leavingWorkspace)
    }

    func activateWorkspaceTool(_ selection: IOSEditorWorkspaceTool, resettingFine: Bool = true, leavingWorkspace: Bool = false) {
        if selection.isLocalWorkspace && settings.isHDREditing {
            return
        }
        backend?.closeQuickPresets()
        cancelHSLTarget()
        cancelCurveTarget()
        cancelSliderInteraction()
        if resettingFine && selection != currentWorkspaceTool { adjustmentFine = false }
        let leavingDraft = isEditorDraftActive || leavingWorkspace
        if leavingDraft {
            clearRecoverableDraft()
            backend?.discardDraftSaveFailure(settings: settings)
        }
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        draftExitPresented = false
        cancelRulerFocus()
        geometryDraft = nil
        lensDraft = nil
        geometrySelected = selection == .standard(.geometry)
        lensSelected = selection == .standard(.lens)
        localMasksSelected = selection == .localMasks
        spotHealSelected = selection == .spotHeal
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        if !localMasksSelected {
            maskOverlayVisible = false
        }
        pointColorEyedropperEnabled = false

        switch selection {
        case .localMasks:
            choosingMasterRecipe = false
            localGroupSelected = true
            maskOverlayVisible = true
            selectedAdjustment = nil
            selectedHDRRenditionTool = nil
            selectedColorScienceTool = nil
        case .spotHeal:
            choosingMasterRecipe = false
            localGroupSelected = true
            selectedAdjustment = nil
            selectedHDRRenditionTool = nil
            selectedColorScienceTool = nil
        case .standard(let standard):
            choosingMasterRecipe = standard == .recipe
            localGroupSelected = false
            selectedGroup = EditorAdjustmentRules.groupFor(standard)
            if case .adjustment(let adjustment) = standard {
                selectedAdjustment = adjustment
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = nil
            } else if standard.hdrRenditionKeyPath != nil {
                selectedAdjustment = nil
                selectedHDRRenditionTool = standard
                selectedColorScienceTool = nil
            } else if standard == .pointColor || standard == .selectiveColor || standard == .bwMixer ||
                        standard == .cameraCalibration || standard == .halation || standard == .bloom {
                selectedAdjustment = nil
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = standard
            } else {
                selectedAdjustment = nil
                selectedHDRRenditionTool = nil
                selectedColorScienceTool = nil
            }
            if geometrySelected {
                geometryAspectPreset = .free
                geometryLockedRatio = nil
                geometryAspectSwapped = false
                geometryDraft = settings.geometrySettings
            }
            if lensSelected { lensDraft = settings }
        }
        workspaceDraftID = UUID()
        workspaceDraft = EditorToolDraft(workspaceTool: selection, original: settings)
        toolWorkspaceOpen = true
        syncLocalWorkspaceSelectionFromSettings()
        backend?.hasAdjustmentDraft = editorDraftSnapshot.isActive
        if leavingDraft && !geometrySelected && !lensSelected {
            backend?.committedPreviewSettings = settings
            backend?.updateCoordinatorPreview(settings: settings, includeHistogram: true, quality: .final)
        } else if geometrySelected || lensSelected {
            previewEditorDraft()
        }
    }

    func applyEditorDraft() {
        guard commitEditorDraft() else { return }
        finishEditorTool()
    }

    func finishEditorTool() {
        cancelHSLTarget()
        cancelCurveTarget()
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        toolWorkspaceOpen = false
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        let keepLocalGroup = localGroupSelected || localMasksSelected || spotHealSelected
        geometrySelected = false
        lensSelected = false
        localGroupSelected = keepLocalGroup
        localMasksSelected = false
        spotHealSelected = false
        maskOverlayVisible = false
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        choosingMasterRecipe = false
        pointColorEyedropperEnabled = false
        geometryDraft = nil
        lensDraft = nil
        backend?.hasAdjustmentDraft = false
        backend?.committedPreviewSettings = settings
        backend?.updateCoordinatorPreview(settings: settings, includeHistogram: true, quality: .final)
    }

    func commitEditorDraft() -> Bool {
        guard let backend,
              !editorBusy,
              !backend.previewRendering,
              !backend.previewResizePending,
              !backend.previewFailed,
              !isAdjustingSlider else { return false }
        if !isEditorDraftChanged {
            discardEditorDraft()
            return true
        }
        let snapshot = editorDraftSnapshot
        guard let prepared = backend.prepareDraft(settings: settings, revision: settingsRevision, draft: snapshot),
              backend.saveDraft(prepared, settings: settings, revision: settingsRevision, draft: snapshot) else {
            return false
        }
        backend.committedPreviewSettings = prepared.candidate.settings
        settings = prepared.candidate.settings
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        geometryDraft = nil
        lensDraft = nil
        cancelRulerFocus()
        return true
    }

    func cancelEditorDraft() {
        discardEditorDraft()
        finishEditorTool()
    }

    func closeEditorDraftCleanly() -> Bool {
        cancelSliderInteraction()
        cancelHSLTarget()
        cancelCurveTarget()
        if isEditorDraftChanged && !commitEditorDraft() { return false }
        if isEditorDraftActive || toolWorkspaceOpen { finishEditorTool() }
        backend?.hasAdjustmentDraft = false
        return true
    }

    func discardEditorDraft() {
        cancelHSLTarget()
        cancelCurveTarget()
        clearRecoverableDraft()
        workspaceDraftID = UUID()
        workspaceDraft = nil
        geometryDraft = nil
        lensDraft = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        backend?.discardDraftSaveFailure(settings: settings)
        cancelRulerFocus()
    }

    func finishDraftNavigation(apply: Bool, continueImport: (() -> Void)? = nil, continueCollection: (() -> Void)? = nil) {
        let leavingWorkspace = isEditorDraftActive
        if apply {
            guard commitEditorDraft() else { return }
        } else {
            discardEditorDraft()
        }
        toolWorkspaceOpen = false
        if pendingCollectionNavigation != nil {
            finishEditorTool()
            if let continueCollection {
                continueCollection()
            } else {
                continueCollectionNavigationWithoutFetch()
            }
            return
        }
        if pendingAdjustmentAction != nil {
            finishEditorTool()
            continueAdjustmentAction()
            return
        }
        if !pendingSystemPhotoURLs.isEmpty {
            finishEditorTool()
            return
        }
        if pendingFileImport || pendingPhotoImport {
            finishEditorTool()
            if let continueImport {
                continueImport()
            } else {
                continueEditorImport()
            }
            return
        }
        let nextWorkspace = pendingWorkspaceTool ?? pendingToolSelection.map(IOSEditorWorkspaceTool.standard)
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        if let nextWorkspace {
            activateWorkspaceTool(nextWorkspace, leavingWorkspace: leavingWorkspace)
        } else {
            finishEditorTool()
        }
    }

    func retryEditorSave(continueImport: (() -> Void)? = nil, continueCollection: (() -> Void)? = nil) {
        if isEditorDraftActive && backend?.hasFailedDraftSave == true {
            if pendingWorkspaceTool != nil || pendingToolSelection != nil || pendingFileImport ||
                pendingPhotoImport || !pendingSystemPhotoURLs.isEmpty || pendingAdjustmentAction != nil ||
                pendingCollectionNavigation != nil {
                finishDraftNavigation(apply: true, continueImport: continueImport, continueCollection: continueCollection)
            } else {
                applyEditorDraft()
            }
        } else if !pendingSystemPhotoURLs.isEmpty {
            continueImport?()
        } else if pendingFileImport || pendingPhotoImport {
            if let continueImport { continueImport() } else { continueEditorImport() }
        } else if pendingCollectionNavigation != nil {
            if let continueCollection { continueCollection() } else { continueCollectionNavigationWithoutFetch() }
        } else if pendingAdjustmentAction != nil {
            continueAdjustmentAction()
        } else {
            backend?.retrySave(settings: settings)
        }
    }

    func selectEditorGroup(_ group: EditorAdjustmentGroup) {
        guard !editorBusy else { return }
        closeQuickPresets()
        guard !isEditorDraftActive else { return }
        localGroupSelected = false
        selectedGroup = group
    }

    func selectLocalEditorGroup() {
        guard !editorBusy, !settings.isHDREditing else { return }
        closeQuickPresets()
        guard !isEditorDraftActive else { return }
        localGroupSelected = true
    }

    func normalizeHDRNavigation(isHDREditing: Bool) {
        if isHDREditing {
            if localGroupSelected {
                localGroupSelected = false
                selectedGroup = .light
            }
            if localMasksSelected || spotHealSelected {
                if toolWorkspaceOpen {
                    discardEditorDraft()
                }
                localMasksSelected = false
                spotHealSelected = false
                toolWorkspaceOpen = false
                maskOverlayVisible = false
                maskRangeEyedropperActive = false
                maskRangeSampleNotice = nil
                selectedAdjustment = .exposure
                selectedGroup = .light
                backend?.hasAdjustmentDraft = false
            }
            if selectedColorScienceTool != nil {
                selectedColorScienceTool = nil
                selectedAdjustment = .exposure
                selectedGroup = .light
                selectedHDRRenditionTool = nil
                pointColorEyedropperEnabled = false
            }
            return
        }
        if selectedGroup == .hdrRendition || selectedHDRRenditionTool != nil {
            selectedGroup = .light
            selectedHDRRenditionTool = nil
            selectedAdjustment = .exposure
        }
    }

    func requestToolWorkspaceExit() {
        guard toolWorkspaceOpen, !editorBusy else { return }
        if !hslTargetEnabled && !curveTargetEnabled { cancelSliderInteraction() }
        if isEditorDraftChanged {
            pendingToolSelection = nil
            pendingWorkspaceTool = nil
            draftExitPresented = true
        } else {
            finishEditorTool()
        }
    }

    func cancelDraftNavigation(onSystemPhotoSkipped: (@MainActor @Sendable () -> Void)? = nil) {
        let skippedSystemPhoto = !pendingSystemPhotoURLs.isEmpty
        if skippedSystemPhoto {
            let skipped = pendingSystemPhotoURLs.removeFirst()
            for url in skipped { releaseImportedFile(url) }
        }
        pendingCollectionNavigation = nil
        pendingAdjustmentAction = nil
        pendingFileImport = false
        pendingPhotoImport = false
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        if skippedSystemPhoto, let onSystemPhotoSkipped {
            DispatchQueue.main.async(execute: onSystemPhotoSkipped)
        }
    }

    func resetForNewSource() {
        workspaceDraft = nil
        toolWorkspaceOpen = false
        workspaceDraftID = UUID()
        geometrySelected = false
        lensSelected = false
        localGroupSelected = false
        localMasksSelected = false
        spotHealSelected = false
        selectedMaskLayerID = nil
        selectedMaskComponentID = nil
        maskOverlayVisible = false
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        selectedSpotHealID = nil
        maskActiveBrushPoint = nil
        maskActiveSpotPoint = nil
        toolState.maskCanvasSession = nil
        toolState.preparedLocalResetCandidate = nil
        toolState.preparedLocalResetScope = nil
        selectedColorScienceTool = nil
        pointColorEyedropperEnabled = false
        selectedPointColorSwatchIndex = 0
        cancelHSLTarget()
        cancelCurveTarget()
        gradingZone = .shadows
        gradingGlobalSelected = false
        photoViewing.sourceChanged()
        referenceView.resetForPhotoSwitch()
        photoViewport = PhotoViewport()
        inspection.resetForNewSource()
        clearFocusPointCache()
        pendingFileImport = false
        pendingPhotoImport = false
        photoPickerKind = .photo
        showingSnapshots = false
        showingReferenceRecentPicker = false
        pendingAdjustmentAction = nil
        queuedPresetAction = nil
        applyingPreset = nil
        returnToPresetLibrary = false
        if adjustmentSheet == .presetSave || adjustmentSheet == .presetApply { adjustmentSheet = nil }
        adjustmentFine = false
        geometryDraft = nil
        lensDraft = nil
        pendingToolSelection = nil
        pendingWorkspaceTool = nil
        preparedReset = nil
        preparedResetScope = nil
        resetConfirmationPresented = false
        draftExitPresented = false
        cancelRulerFocus()
        let clearedTool = EditorToolSourceState(
            choosingMasterRecipe: choosingMasterRecipe
        ).afterSourceChange
        choosingMasterRecipe = clearedTool.choosingMasterRecipe
    }

    func requestLocalReset(_ scope: IOSAdjustmentResetScope) {
        guard !editorBusy else { return }
        switch scope {
        case .shared(let sharedScope):
            requestEditorReset(sharedScope)
        case .localMasks, .spotHeal, .allLocal:
            let baseState = backend?.currentEditState(settings: settings)
                ?? PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
            let workingState = baseState.replacing(settings: effectivePreviewSettings, preservingFilmID: baseState.filmID)
            let result: EditorAdjustmentResetResult
            switch scope {
            case .localMasks: result = EditorAdjustmentRules.resetLocalMasks(in: workingState)
            case .spotHeal: result = EditorAdjustmentRules.resetSpotHeal(in: workingState)
            case .allLocal: result = EditorAdjustmentRules.resetAllLocalAdjustments(in: workingState)
            case .shared: return
            }
            switch result {
            case .unchanged:
                break
            case .blocked(let reason):
                backend?.statusMessage = reason.message
            case .candidate(let candidate, let requiresConfirmation):
                toolState.preparedLocalResetScope = scope
                toolState.preparedLocalResetCandidate = candidate
                if requiresConfirmation {
                    resetConfirmationPresented = true
                } else {
                    confirmEditorReset()
                }
            }
        }
    }

    // MARK: - Reset workflow

    func prepareEditorReset(_ scope: EditorAdjustmentScope) -> EditorResetPreparation {
        guard let backend else { return .blocked(.sourceNotReady) }
        return backend.prepareReset(scope, settings: settings, revision: settingsRevision, draft: editorDraftSnapshot)
    }

    @discardableResult
    func commitEditorReset(_ prepared: PreparedEditorReset) -> Bool {
        guard let backend, !editorBusy,
              let candidate = backend.commitReset(prepared, settings: settings, revision: settingsRevision,
                                                  draft: editorDraftSnapshot) else {
            return false
        }
        if prepared.updatesDraft {
            if currentEditorTool == .geometry || currentEditorTool == .lens {
                var geometry = geometryDraftState
                if preparedResetScope == .group(.geometry) { geometry.includesLens = true }
                workspaceDraft?.update(candidate.settings, geometry: geometry)
                if geometrySelected { geometryDraft = candidate.settings.geometrySettings }
                if lensSelected { lensDraft = candidate.settings }
            } else {
                workspaceDraft?.update(candidate.settings)
            }
        } else {
            let parametersChanged = settings != candidate.settings
            workingSettings = candidate.settings
            if !parametersChanged {
                settingsRevision = UUID()
                queueEditorSettingsChange(candidate.settings)
            }
        }
        return true
    }

    func requestEditorReset(_ scope: EditorAdjustmentScope) {
        guard !editorBusy else { return }
        presentEditorReset(scope)
    }

    func presentEditorReset(_ scope: EditorAdjustmentScope) {
        switch prepareEditorReset(scope) {
        case .unchanged:
            break
        case .blocked(let reason):
            backend?.statusMessage = reason.message
        case .prepared(let candidate):
            preparedResetScope = scope
            preparedReset = candidate
            if candidate.requiresConfirmation {
                resetConfirmationPresented = true
            } else {
                confirmEditorReset()
            }
        }
    }

    func confirmEditorReset() {
        if let localCandidate = toolState.preparedLocalResetCandidate,
           let localScope = toolState.preparedLocalResetScope {
            toolState.preparedLocalResetCandidate = nil
            toolState.preparedLocalResetScope = nil
            if isEditorDraftActive {
                workspaceDraft?.update(localCandidate.settings)
            } else {
                workingSettings = localCandidate.settings
            }
            if localScope == .localMasks || localScope == .allLocal {
                selectedMaskLayerID = nil
                selectedMaskComponentID = nil
                maskRangeEyedropperActive = false
            }
            if localScope == .spotHeal || localScope == .allLocal {
                selectedSpotHealID = nil
            }
            return
        }
        guard let candidate = preparedReset else { return }
        if !commitEditorReset(candidate) {
            backend?.statusMessage = L10n.text("照片或调整已变化，请重新确认重置。")
        }
        preparedReset = nil
        preparedResetScope = nil
    }

    func cancelEditorReset() {
        toolState.preparedLocalResetCandidate = nil
        toolState.preparedLocalResetScope = nil
        preparedReset = nil
        preparedResetScope = nil
    }

    // MARK: - Settings, previews & slider interaction

    func handleSettingsChange(_ newValue: RawSettings) {
        normalizeHDRNavigation(isHDREditing: newValue.isHDREditing)
        if !canUseWBProbe {
            wbEyedropperEnabled = false
            wbProbeNotice = nil
        }
        settingsRevision = UUID()
        backend?.committedPreviewSettings = newValue
        if backend?.consumeRestoredSettings(newValue) == true { return }
        if backend?.consumePersistedEditorSettings(newValue) == true { return }
        queueEditorSettingsChange(newValue)
    }

    func handleDraftSnapshotChange(old: EditorDraftSnapshot, draft: EditorDraftSnapshot) {
        backend?.hasAdjustmentDraft = draft.isActive
        if draft.isActive, previewSettings(for: old) != previewSettings(for: draft) {
            previewEditorDraft()
        }
    }

    func queueEditorSettingsChange(_ newSettings: RawSettings) {
        showingBefore = false
        backend?.queueSettingsSave(newSettings)
        if isAdjustingSlider {
            backend?.scheduleCoordinatorPreviewUpdate(settings: draftPreviewSettings, delay: 0.08,
                                                      includeHistogram: false, quality: .interactive)
        } else {
            _ = backend?.saveCurrentSettings(newSettings)
            backend?.updateCoordinatorPreview(settings: draftPreviewSettings, includeHistogram: true, quality: .final)
        }
    }

    func previewEditorDraft() {
        guard let backend, !editorBusy, backend.hasImage else { return }
        showingBefore = false
        backend.committedPreviewSettings = draftPreviewSettings
        if isAdjustingSlider {
            backend.scheduleCoordinatorPreviewUpdate(settings: draftPreviewSettings, delay: 0.08,
                                                     includeHistogram: false, quality: .interactive)
        } else {
            backend.updateCoordinatorPreview(settings: draftPreviewSettings, includeHistogram: true, quality: .final)
        }
    }

    func setSliderEditing(_ editing: Bool, reduceMotion: Bool = false) {
        guard !editorBusy else {
            isAdjustingSlider = false
            cancelRulerFocus()
            return
        }
        let wasEditing = isAdjustingSlider
        if !isEditorDraftActive {
            if editing && !wasEditing {
                guard backend?.beginAdjustmentInteraction(settings: settings) == true else { return }
            } else if !editing && (wasEditing || backend?.adjustmentInteractionRejected == true) {
                _ = backend?.endAdjustmentInteraction(settings: settings)
            }
        }
        isAdjustingSlider = editing
        updateRulerFocus(editing: editing, wasEditing: wasEditing, reduceMotion: reduceMotion)
        if !editing {
            workspaceDraft?.finishInteraction()
            if !geometrySelected {
                backend?.updateCoordinatorPreview(settings: draftPreviewSettings, includeHistogram: true, quality: .final)
            }
        }
    }

    func cancelSliderInteraction() {
        hslTargetInteraction.cancel()
        hslTargetHistoryActive = false
        hslTargetPoint = nil
        hslTargetNotice = nil
        curveTargetInteraction.cancel()
        curveTargetHistoryActive = false
        curveTargetPoint = nil
        curveTargetNotice = nil
        if let original = backend?.cancelAdjustmentInteraction() {
            settings = original
            backend?.updateCoordinatorPreview(settings: original, includeHistogram: true, quality: .final)
        }
        isAdjustingSlider = false
        cancelRulerFocus()
    }

    func cancelHSLTarget() {
        guard hslTargetPoint != nil || hslTargetNotice != nil || hslTargetInteraction.isWaiting ||
              hslTargetInteraction.isDragging || hslTargetInteraction.selection != nil ||
              hslTargetHistoryActive else { return }
        hslTargetInteraction.cancel()
        hslTargetPoint = nil
        hslTargetNotice = nil
        if hslTargetHistoryActive {
            hslTargetHistoryActive = false
            cancelSliderInteraction()
        }
    }

    func cancelCurveTarget() {
        guard curveTargetPoint != nil || curveTargetNotice != nil || curveTargetInteraction.isWaiting ||
              curveTargetInteraction.isDragging || curveTargetInteraction.selection != nil ||
              curveTargetHistoryActive else { return }
        curveTargetInteraction.cancel()
        curveTargetPoint = nil
        curveTargetNotice = nil
        if curveTargetHistoryActive {
            curveTargetHistoryActive = false
            cancelSliderInteraction()
        }
    }

    func updateRulerFocus(editing: Bool, wasEditing: Bool, reduceMotion: Bool = false) {
        rulerFocusTask?.cancel()
        if editing {
            withAnimation(reduceMotion ? nil : .easeOut(duration: 0.1)) { rulerFocusPhase = .dragging }
            return
        }
        guard wasEditing, !reduceMotion else {
            rulerFocusPhase = .idle
            return
        }
        rulerFocusPhase = .holding
        rulerFocusTask = Task { @MainActor in
            do { try await Task.sleep(for: .milliseconds(160)) } catch { return }
            withAnimation(.easeOut(duration: 0.18)) { rulerFocusPhase = .restoring }
            do { try await Task.sleep(for: .milliseconds(180)) } catch { return }
            rulerFocusPhase = .idle
        }
    }

    func cancelRulerFocus() {
        rulerFocusTask?.cancel()
        rulerFocusTask = nil
        rulerFocusPhase = .idle
        isAdjustingSlider = false
    }

    // MARK: - Adjustment transfer, quick presets & history modals

    func showQuickPresets() {
        guard !editorBusy, backend?.hasImage == true else { return }
        guard closeEditorDraftCleanly() else { return }
        backend?.quickPresetsVisible = true
        localGroupSelected = false
        selectedGroup = .looks
    }

    func closeQuickPresets() {
        backend?.closeQuickPresets()
        if !localGroupSelected {
            selectedGroup = EditorAdjustmentRules.groupFor(currentEditorTool)
        }
    }

    func queuePresetAction(_ action: IOSAdjustmentAction) {
        queuedPresetAction = action
        adjustmentSheet = nil
    }

    func finishAdjustmentSheet() {
        presetLibraryRevision = UUID()
        if let action = queuedPresetAction {
            queuedPresetAction = nil
            requestAdjustmentAction(action)
        } else if returnToPresetLibrary {
            returnToPresetLibrary = false
            applyingPreset = nil
            adjustmentSheet = .presets
        } else {
            applyingPreset = nil
        }
    }

    func requestAdjustmentAction(_ action: IOSAdjustmentAction) {
        guard !editorBusy, let backend, backend.hasImage else { return }
        if backend.quickPresetStateIsPreparing { return }
        if (action == .copy || action == .presetSave) && !backend.isLookAvailable(for: settings) { return }
        cancelHSLTarget()
        cancelCurveTarget()
        cancelSliderInteraction()
        pendingAdjustmentAction = action
        if isEditorDraftChanged {
            draftExitPresented = true
            return
        }
        if isEditorDraftActive { finishEditorTool() }
        continueAdjustmentAction()
    }

    func continueAdjustmentAction() {
        guard let backend,
              let action = pendingAdjustmentAction,
              backend.saveCurrentSettings(settings) else { return }
        pendingAdjustmentAction = nil
        backend.hasAdjustmentDraft = false
        switch action {
        case .copy:
            guard backend.isLookAvailable(for: settings) else { return }
            adjustmentSheet = .copy
        case .paste:
            adjustmentSheet = .paste
        case .presetSave:
            guard backend.isLookAvailable(for: settings) else { return }
            adjustmentSheet = .presetSave
        case .presetApply(let preset):
            showQuickPresets()
            backend.applyPresetToCurrentPhoto(preset, settings: settings)
        case .presetApplyMultiple(let preset):
            applyingPreset = preset
            returnToPresetLibrary = true
            adjustmentSheet = .presetApply
        case .history:
            backend.clearAdjustmentHistoryRequest()
            adjustmentSheet = .history
        case .undo, .redo:
            let results = backend.performAdjustmentHistoryStep(undo: action == .undo)
            if results.contains(where: { [.failed, .blocked, .conflict].contains($0.status) }) {
                adjustmentSheet = .history
            }
        }
    }

    // MARK: - Collection / batch / export / recent / import modal navigation

    func openBatchSelection() {
        guard closeEditorDraftCleanly() else { return }
        backend?.appendCurrentBatchSelectionPhoto()
        showingBatchSelection = true
    }

    func requestCollectionNavigation(_ action: IOSCollectionNavigation, onEdit: ((String) -> Void)? = nil) {
        guard !editorBusy else { return }
        cancelSliderInteraction()
        pendingCollectionNavigation = action
        if isEditorDraftChanged {
            draftExitPresented = true
            return
        }
        if isEditorDraftActive || toolWorkspaceOpen { finishEditorTool() }
        continueCollectionNavigation(onEdit: onEdit)
    }

    func continueCollectionNavigation(onEdit: ((String) -> Void)? = nil) {
        guard let action = pendingCollectionNavigation,
              backend?.saveCurrentSettings(settings) == true else { return }
        pendingCollectionNavigation = nil
        switch action {
        case .returnToCollection:
            backend?.returnBatchSelectionToCollection()
            showingBatchSelection = true
        case .edit(let id):
            onEdit?(id)
        }
    }

    private func continueCollectionNavigationWithoutFetch() {
        continueCollectionNavigation(onEdit: nil)
    }

    func resolveCollectionDraft(_ key: String, apply: Bool) -> Bool {
        guard let backend, backend.sourceIdentity?.key == key, !editorBusy else { return false }
        if apply {
            if backend.hasActiveAdjustmentInteraction {
                guard backend.endAdjustmentInteraction(settings: settings) else { return false }
                isAdjustingSlider = false
            }
            if isEditorDraftChanged && !commitEditorDraft() { return false }
            if isEditorDraftActive || toolWorkspaceOpen { finishEditorTool() }
            backend.hasAdjustmentDraft = false
            return backend.saveCurrentSettings(settings)
        }
        cancelSliderInteraction()
        discardEditorDraft()
        finishEditorTool()
        do {
            let restored = try backend.restoreCommittedSettings()
            settings = restored
            backend.updateCoordinatorPreview(settings: restored, includeHistogram: true, quality: .final)
            return true
        } catch {
            return false
        }
    }

    func showRecentPhotos() {
        guard !editorBusy, !isEditorDraftActive, backend?.saveCurrentSettings(settings) == true else { return }
        showingBefore = false
        showingRecentPhotos = true
    }

    func finishRecentPhotos(onOpenRecent: (RecentPhoto) -> Void) {
        if recentImportRequested {
            recentImportRequested = false
            requestEditorImport(file: false)
        } else if let photo = recentPhotoToOpen {
            recentPhotoToOpen = nil
            onOpenRecent(photo)
        }
    }

    func requestSingleExport(_ format: BatchOutputFormat) {
        guard closeEditorDraftCleanly() else { return }
        singleExportFormat = format
        exportLongEdge = nil
        exportOutputSharpening = .off
        showingExportSize = true
    }

    func requestEditorImport(file: Bool, recent: RecentPhoto? = nil) {
        guard !editorBusy else { return }
        recentReselection = recent
        photoViewing.endTemporaryViewing()
        pendingFileImport = file
        pendingPhotoImport = !file
        if isEditorDraftChanged {
            draftExitPresented = true
            return
        }
        if isEditorDraftActive { activateEditorTool(.adjustment(.exposure)) }
        continueEditorImport()
    }

    func continueEditorImport() {
        guard pendingFileImport || pendingPhotoImport else { return }
        guard backend?.saveCurrentSettings(settings) == true else { return }
        if pendingFileImport { documentImportKind = .photo }
        if pendingPhotoImport { photoPickerKind = .photo }
        showingDocumentImporter = pendingFileImport
        showingPhotoImporter = pendingPhotoImport
        pendingFileImport = false
        pendingPhotoImport = false
    }

    func requestLookImport() {
        guard !editorBusy, !isEditorDraftActive || currentEditorTool == .film else { return }
        documentImportKind = .looks
        showingDocumentImporter = true
    }

    func loadPhotoSource(from item: PhotosPickerItem) async throws -> PhotoImportSource {
        try await PhotoImportFile.loadSource { try await photoSourceLoader(item) }
    }

    func cancelPhotoImport() {
        finishLegacyAssetEditDecision(nil)
        recentReselection = nil
        photoImportRequestID = nil
        photoImportTask?.cancel()
        photoImportTask = nil
        selectedPhotoItem = nil
        backend?.cancelActiveImageImport()
        isImporting = false
    }

    func finishLegacyAssetEditDecision(_ restore: Bool?) {
        let decision = legacyAssetEditDecision
        legacyAssetEditDecision = nil
        showingLegacyAssetEdit = false
        decision?.resume(returning: restore)
    }

    func beginLookRename(id: String, name: String) {
        renamingLook = EditorRenamingLook(id: id, name: name)
        renamedLUTName = name
        showingLookRename = true
    }

    func cancelLookRename() {
        renamingLook = nil
        showingLookRename = false
    }

    func completeLookRename() {
        if let look = renamingLook {
            backend?.renameLook(id: look.id, name: renamedLUTName)
        }
        renamingLook = nil
        showingLookRename = false
    }

    func beginLookDeletion(id: String, name: String) {
        deletingLook = EditorRenamingLook(id: id, name: name)
    }

    func cancelLookDeletion() {
        deletingLook = nil
    }

    func completeLookDeletion() {
        if let look = deletingLook {
            backend?.removeLook(id: look.id)
        }
        deletingLook = nil
    }

    func presentCameraWorkspace() {
        photoViewing.endTemporaryViewing()
        preserveEditorDraft()
        showingCameraWorkspace = true
    }

    func presentProcessingContext() {
        showingProcessingContext = true
    }

    func dismissProcessingContext() {
        showingProcessingContext = false
    }

    // 处理版本选择器与 RAW 细节优化（与 Mac 共用 EditorAdjustmentRules 规则）
    var showsProcessingVersionPicker: Bool {
        backend?.isRawSource == true && (!settings.isHDREditing || backend?.isCameraRawHDR == true)
    }

    var canChangeProcessingVersion: Bool {
        showsProcessingVersionPicker && !isEditorDraftActive && !editorBusy
    }

    var showsRawDetailToggle: Bool {
        EditorAdjustmentRules.showsRawDetailToggle(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            sourceSupportsRawDetail: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var canToggleRawDetail: Bool {
        EditorAdjustmentRules.canToggleRawDetail(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            locked: isEditorDraftActive || editorBusy,
            sourceSupportsRawDetail: backend?.rawSourceSupportsDetail == true,
            isCameraRawHDR: backend?.isCameraRawHDR == true
        )
    }

    var showsCameraInputProfileControls: Bool {
        EditorAdjustmentRules.showsCameraInputProfileControls(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            sourceSupportsInputProfile: backend?.rawSourceSupportsDetail == true
        )
    }

    var canEditCameraInputProfile: Bool {
        EditorAdjustmentRules.canEditCameraInputProfile(
            isRawSource: backend?.isRawSource == true,
            isX3fSource: backend?.isX3fSource == true,
            settings: settings,
            locked: isEditorDraftActive || editorBusy,
            sourceSupportsInputProfile: backend?.rawSourceSupportsDetail == true
        )
    }

    func selectProcessingVersion(_ processing: ProcessingIdentity) {
        guard canChangeProcessingVersion, settings.processing != processing else { return }
        var next = settings
        next.processing = processing
        settings = next
    }

    func setRawDetail(_ on: Bool) {
        guard canToggleRawDetail, settings.rawDetail != on else { return }
        var next = settings
        next.rawDetail = on
        settings = next
    }

    func selectEmbeddedMatrixInputProfile() {
        guard canEditCameraInputProfile, settings.inputProfile != nil else { return }
        var next = settings
        next.inputProfile = nil
        settings = next
    }

    func applyCameraInputProfile(_ profile: CameraInputProfileSettings) {
        guard canEditCameraInputProfile, settings.inputProfile != profile else { return }
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileHueSatMap(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.hueSatMap != enabled else { return }
        profile.hueSatMap = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileLookTable(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.lookTable != enabled else { return }
        profile.lookTable = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func setInputProfileToneCurve(_ enabled: Bool) {
        guard canEditCameraInputProfile, var profile = settings.inputProfile, profile.toneCurve != enabled else { return }
        profile.toneCurve = enabled
        var next = settings
        next.inputProfile = profile
        settings = next
    }

    func presentPrivacy() {
        showingPrivacy = true
    }

    func presentAbout() {
        showingAbout = true
    }

    func presentUnreadableLooks() {
        showingUnreadableLooks = true
    }

    func handleScenePhaseChange(_ phase: ScenePhase) {
        if phase == .background || phase == .inactive {
            preserveEditorDraft()
            cancelSliderInteraction()
            _ = backend?.saveCurrentSettings(settings)
        }
        if phase == .background {
            batchExportHandle?.cancel(forBackground: true)
            backend?.cancelHDRExport()
        }
        if phase != .active {
            collectionBatchHandoff.cancelAutomaticStart()
            backend?.cancelCollectionExportPreparation()
            backend?.cancelQuickPreset()
            cancelRulerFocus()
            photoViewing.endTemporaryViewing()
        }
    }
}

enum IndeterminateProgressMath {
    static let cycleDuration: TimeInterval = 1.25

    static func segment(elapsed: TimeInterval) -> ClosedRange<Double> {
        guard elapsed.isFinite else { return segment(forPhase: 0) }
        let wrapped = elapsed.truncatingRemainder(dividingBy: cycleDuration)
        let normalizedElapsed = wrapped >= 0 ? wrapped : wrapped + cycleDuration
        return segment(forPhase: normalizedElapsed / cycleDuration)
    }

    static func segment(forPhase phase: Double) -> ClosedRange<Double> {
        let p = phase.isFinite ? min(max(phase, 0), 1) : 0
        let front = min(1.0, pow(p, 0.72) * 1.28)
        let tail = max(0.0, pow(p, 1.55) * 1.28 - 0.28)
        return min(tail, front)...front
    }
}

struct EditorLoadingPresentation: Equatable {
    let showsTopProgressLine: Bool
    let showsEmptyCanvasLoading: Bool
    let topBannerMessageKey: String?
    let showsTopBannerImmediately: Bool
    let progressAccessibilityKey: String

    var delayedBannerKey: String? {
        showsTopBannerImmediately ? nil : topBannerMessageKey
    }

    static func resolve(
        hasImage: Bool,
        isImporting: Bool,
        isViewModelBusy: Bool,
        isSaving: Bool,
        isExportingHDR: Bool,
        cameraHDRPreflight: Bool,
        isImportingLooks: Bool,
        isUpdatingLooks: Bool = false,
        isLoadingLUTs: Bool,
        previewRendering: Bool,
        previewResizePending: Bool,
        matchingProcessing: Bool,
        autoExposing: Bool,
        isBatchExportRunning: Bool,
        isAdjustingSlider: Bool
    ) -> EditorLoadingPresentation {
        let isOpeningPhoto = isImporting || (isViewModelBusy && !isSaving && !isExportingHDR && !cameraHDRPreflight)
        let isRendering = previewRendering || previewResizePending
        let showsTopProgressLine = isOpeningPhoto || isExportingHDR || isSaving || cameraHDRPreflight ||
            isImportingLooks || isUpdatingLooks || isLoadingLUTs || isRendering || matchingProcessing || autoExposing || isBatchExportRunning
        let showsEmptyCanvasLoading = !hasImage && isOpeningPhoto

        let topBannerMessageKey: String?
        let showsTopBannerImmediately: Bool
        if isExportingHDR || isSaving {
            topBannerMessageKey = nil
            showsTopBannerImmediately = false
        } else if isOpeningPhoto {
            if showsEmptyCanvasLoading {
                topBannerMessageKey = nil
                showsTopBannerImmediately = false
            } else {
                topBannerMessageKey = "正在导入照片…"
                showsTopBannerImmediately = true
            }
        } else if cameraHDRPreflight {
            topBannerMessageKey = "正在显影…"
            showsTopBannerImmediately = true
        } else if isImportingLooks {
            topBannerMessageKey = "正在导入外观"
            showsTopBannerImmediately = true
        } else if matchingProcessing {
            topBannerMessageKey = "正在匹配原画面…"
            showsTopBannerImmediately = true
        } else if autoExposing {
            topBannerMessageKey = "正在处理"
            showsTopBannerImmediately = false
        } else if isRendering && !isAdjustingSlider {
            topBannerMessageKey = "正在显影…"
            showsTopBannerImmediately = false
        } else {
            topBannerMessageKey = nil
            showsTopBannerImmediately = false
        }

        let progressAccessibilityKey: String
        if isOpeningPhoto {
            progressAccessibilityKey = "正在导入照片…"
        } else if isExportingHDR {
            progressAccessibilityKey = "正在导出"
        } else if isSaving {
            progressAccessibilityKey = "正在保存"
        } else if isImportingLooks {
            progressAccessibilityKey = "正在导入外观"
        } else if isUpdatingLooks {
            progressAccessibilityKey = "正在处理"
        } else if matchingProcessing {
            progressAccessibilityKey = "正在匹配原画面…"
        } else if isLoadingLUTs {
            progressAccessibilityKey = "正在加载胶片"
        } else if autoExposing {
            progressAccessibilityKey = "正在处理"
        } else {
            progressAccessibilityKey = "正在显影…"
        }

        return EditorLoadingPresentation(
            showsTopProgressLine: showsTopProgressLine,
            showsEmptyCanvasLoading: showsEmptyCanvasLoading,
            topBannerMessageKey: topBannerMessageKey,
            showsTopBannerImmediately: showsTopBannerImmediately,
            progressAccessibilityKey: progressAccessibilityKey
        )
    }
}
