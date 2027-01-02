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
protocol EditorCoordinatorBackend: EditorImageMaskSource {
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
    func cancelActiveImageImport(); func cancelCollectionExportPreparation()
    func cancelQuickPreset(); func cancelHDRExport()
    func pauseMemoryWait(_ paused: Bool)
    func consumeRestoredSettings(_ settings: RawSettings) -> Bool
    func consumePersistedEditorSettings(_ settings: RawSettings) -> Bool
    func returnBatchSelectionToCollection()
    func appendCurrentBatchSelectionPhoto()
    func renameLook(id: String, name: String)
    func removeLook(id: String)
    func isLookAvailable(for settings: RawSettings) -> Bool
    var adjustmentAnalogAvailable: Bool { get }; var defaultCaptureSharpening: CaptureSharpeningSettings { get }
    var captureSharpeningReport: CaptureSharpeningReport? { get }; var captureSharpeningMaskPreviewActive: Bool { get }
    func setCaptureSharpeningMaskPreview(_ active: Bool, settings: RawSettings); func clearCaptureSharpeningMaskPreviewCache()
    func setLookPreviewAppActive(_ active: Bool); func setLookPreviewInteracting(_ interacting: Bool); func cancelAutoAdjust(); func clearMaskIsolationPreviewCaches()
    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?)
    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?)
}
extension EditorCoordinatorBackend {
    var adjustmentAnalogAvailable: Bool { true }; var isCameraRawHDR: Bool { false }
    var defaultCaptureSharpening: CaptureSharpeningSettings { .v4LegacyDefault }; var captureSharpeningReport: CaptureSharpeningReport? { nil }
    var captureSharpeningMaskPreviewActive: Bool { false }; func setCaptureSharpeningMaskPreview(_ active: Bool, settings: RawSettings) {}
    func clearCaptureSharpeningMaskPreviewCache() {}; func isLookAvailable(for settings: RawSettings) -> Bool { true }
    func setLookPreviewAppActive(_ active: Bool) {}; func setLookPreviewInteracting(_ interacting: Bool) {}; func cancelAutoAdjust() {}; func clearMaskIsolationPreviewCaches() {}
    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) { updateCoordinatorPreview(settings: settings, includeHistogram: includeHistogram, quality: quality) }
    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) { scheduleCoordinatorPreviewUpdate(settings: settings, delay: delay, includeHistogram: includeHistogram, quality: quality) }
}

@MainActor
@Observable
final class EditorCoordinator {
    @Observable
    final class CanvasState {
        var photoViewing = PhotoViewingState()
        var photoViewport = PhotoViewport()
        var canvasZoomScale: CGFloat = 0; var canvasFitScale: CGFloat = 0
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
        var curveTargetEnabled = false; var curveTargetChannel: ToneCurveChannel = .rgb; var curveTargetParametric = false
        var curveTargetInteraction = CurveTargetInteraction()
        var curveTargetPoint: CGPoint?
        var curveTargetNotice: HSLTargetAvailability?
        var curveTargetHistoryActive = false
        var wbEyedropperEnabled = false
        var wbProbeSampling = false
        var wbProbeNotice: WBProbeNotice?
        var pointColorEyedropperEnabled = false
        var selectedMaskLayerID: String? = nil; var isolatedMaskLayerID: String? = nil
        var selectedMaskComponentID: String? = nil
        var maskOverlayVisible = false
        var maskOverlaySelectedLayerOnly = true
        var maskBrushRadius: Double = 0.03
        var maskBrushFeather: Double = 50.0
        var maskBrushFlow: Double = 100.0
        var maskBrushDensity: Double = 100.0
        var maskBrushAutoMask = false
        var maskBrushErase = false
        var maskRangeEyedropperActive = false
        var maskRangeSampleNotice: String? = nil
        var subjectMaskState = SubjectMaskState.idle
        var objectSelect = ObjectSelectTool()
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

        var pendingXmpLookImport: EditorOpaquePresentation?
        var confirmedXmpLookImport: Bool?
        var pendingXmpParametricRoute: EditorOpaquePresentation?
        var confirmedXmpParametricRoute: Bool?
        var pendingXmpPresetImport: EditorOpaquePresentation?
    }

    @Observable
    final class ExportState {
        static let includeLocationPreferenceKey = "rawlab.export.includeLocation"
        static let includeSerialNumbersPreferenceKey = "rawlab.export.includeSerialNumbers"
        static let jpegQualityPreferenceKey = "rawlab.export.jpegQuality"

        private let defaults: UserDefaults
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
        var exportJpegQuality: Int {
            didSet {
                let clamped = ExportJPEGQuality.clamped(exportJpegQuality)
                if clamped != exportJpegQuality {
                    exportJpegQuality = clamped
                    return
                }
                defaults.set(clamped, forKey: Self.jpegQualityPreferenceKey)
            }
        }
        var exportSizeEstimateState: JpegSizeEstimateState = .idle
        @ObservationIgnored var exportSizeEstimateGeneration = UUID()
        @ObservationIgnored var exportSizeEstimateTask: DispatchWorkItem?
        @ObservationIgnored var exportSizeEstimateCache: [String: JpegSizeEstimate] = [:]
        var exportIncludeLocation: Bool {
            didSet { defaults.set(exportIncludeLocation, forKey: Self.includeLocationPreferenceKey) }
        }
        var exportIncludeSerialNumbers: Bool {
            didSet { defaults.set(exportIncludeSerialNumbers, forKey: Self.includeSerialNumbersPreferenceKey) }
        }
        var singleExportFormat: BatchOutputFormat = .jpeg
        var fileExportRequest: FileExportRequest?

        init(defaults: UserDefaults = .standard) {
            self.defaults = defaults
            let storedQuality = defaults.object(forKey: Self.jpegQualityPreferenceKey) as? Int
            self.exportJpegQuality = ExportJPEGQuality.normalized(storedQuality)
            self.exportIncludeLocation = defaults.bool(forKey: Self.includeLocationPreferenceKey)
            self.exportIncludeSerialNumbers = defaults.bool(forKey: Self.includeSerialNumbersPreferenceKey)
        }
    }

    @Observable
    final class StatusState {
        var isImporting = false
        var isSaving = false
        var autoAdjusting = false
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
    @ObservationIgnored let draftStoreProvider: () throws -> any EditorToolDraftStoring
    @ObservationIgnored let photoSourceLoader: (PhotosPickerItem) async throws -> PhotoImportSource
    @ObservationIgnored let releaseImportedFile: (URL) -> Void
#if canImport(UIKit)
    @ObservationIgnored nonisolated(unsafe) private var focusPointMemoryWarningObserver: NSObjectProtocol?
#endif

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

    var settings: RawSettings {
        get { settingsState.settings }
        set { settingsState.settings = newValue; updateObjectSelectPhoto() }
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
        set { toolState.workspaceDraftID = newValue; cancelSubjectMask(); closeObjectSelect(); exitMaskLayerIsolation(reschedule: false) }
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
    var curveTargetEnabled: Bool { get { toolState.curveTargetEnabled } set { toolState.curveTargetEnabled = newValue } }
    var curveTargetChannel: ToneCurveChannel { get { toolState.curveTargetChannel } set { toolState.curveTargetChannel = newValue } }
    var curveTargetParametric: Bool { get { toolState.curveTargetParametric } set { toolState.curveTargetParametric = newValue } }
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
    var autoAdjusting: Bool {
        get { statusState.autoAdjusting }
        set { statusState.autoAdjusting = newValue }
    }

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
                self?.clearFocusPointCache(); self?.clearExportSizeEstimate(); self?.handleObjectSelectMemoryWarning()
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
}
