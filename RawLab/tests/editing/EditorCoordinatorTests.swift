import Foundation
import Observation
import PhotosUI
import RawLabKit
import SwiftUI

enum Sony2FujiProcessor {
    struct RawWhiteBalance: Equatable {
        let temperature: Double
        let tint: Double
        let isCalibrated: Bool
    }
}

final class RawEditorViewModel: EditorResetSourceCapabilities {
    enum SourceKind: Equatable { case raw, raster }
    enum EditSaveState: Equatable { case idle, failed(String) }

    var sourceFile: PhotoSourceFile?
    var sourceIdentity: PhotoIdentity?
    var sourceKind: SourceKind? = .raw
    var activeImportRevision: UUID?
    var sourceRevision = UUID()
    var editRecordMetadata: EditorRecordMetadata?
    var isBusy = false
    var hasImage = true
    var rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance? = .init(temperature: 5500, tint: 0, isCalibrated: true)
    var pendingResetMigrationClear: (EditorEditSource, PhotoEditState, Bool)?
    var failedDraftSource: EditorEditSource?
    var persistedEditorSettings: PersistedEditorSettings?
    var editSaveState: EditSaveState = .idle
    var pendingSettings: RawSettings?
    var adjustmentAnalogAvailable = true
    var defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    var sourceIsX3f = false
    var isCameraRawHDR = false

    func cancelQueuedSettingsSave() { pendingSettings = nil }
    func persistEditCandidate(_ candidate: PhotoEditState, source: EditorEditSource) -> Bool { true }
    func queueSettingsSave(_ settings: RawSettings) { pendingSettings = settings }
}

@MainActor
final class MockCoordinatorBackend: EditorCoordinatorBackend {
    var hasImage = true
    var isBusy = false
    var isLoadingLUTs = false
    var isImportingLooks = false
    var isUpdatingLooks = false
    var previewRendering = false
    var previewResizePending = false
    var previewFailed = false
    var quickPresetsVisible = false
    var quickPresetStateIsPreparing = false
    var hasAdjustmentDraft = false
    var hasFailedDraftSave = false
    var adjustmentInteractionRejected = false
    var hasActiveAdjustmentInteraction = false
    var sourceRevision = UUID()
    var isRawSource = true
    var isRasterSource = false
    var isX3fSource = false
    var sourceIsHDR = false
    /// 识别何时返回、返回什么由测试决定。
    var detections: [(settings: RawSettings, request: SubjectMaskRequest, finish: CheckedContinuation<LocalMaskRaster, Error>)] = []
    var objectPackage: ObjectMaskModelPackage?
    var objectCore: ObjectMaskCore?
    var objectPictureImage: CGImage?
    var objectOverlayCalls: [(settings: RawSettings?, layerID: String?, fineEdge: Bool)] = []
    var restoreObjectMaskDetailCount = 0
    var onPreviewUpdate: ((RawSettings) -> Void)?
    var rawSourceSupportsDetail = true
    var isCameraRawHDR = false
    var defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    var captureSharpeningReport: CaptureSharpeningReport? = nil
    var captureSharpeningMaskPreviewActive = false
    var captureSharpeningMaskSetCalls: [(active: Bool, settings: RawSettings)] = []
    var clearCaptureSharpeningMaskCount = 0
    var sourceIdentity: PhotoIdentity? = PhotoIdentity(resourceIdentifier: "coord-test-photo", contentIdentifier: "coord-bytes")
    var statusMessage: String?
    var cameraWhiteBalance: (temperature: Double, tint: Double, isCalibrated: Bool)? = (5500, 0, true)
    var committedPreviewSettings: RawSettings?
    var pendingSettings: RawSettings?
    var clearedHistoryRequestCount = 0

    var savedSettingsHistory: [RawSettings] = []
    var queuedSettingsHistory: [RawSettings] = []
    var previewUpdates: [(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality)] = []
    var isolatedPreviewUpdates: [(settings: RawSettings, isolatedLayerID: String?, quality: EditorCoordinatorPreviewQuality)] = []
    var clearMaskIsolationCacheCount = 0
    var scheduledPreviewUpdates: [(settings: RawSettings, delay: TimeInterval, quality: EditorCoordinatorPreviewQuality)] = []
    var saveShouldSucceed = true
    var draftSaveShouldSucceed = true
    var resetShouldRequireConfirmation = true
    var commitResetShouldSucceed = true
    var committedOnDisk = RawSettings.default
    var appliedPresets: [AdjustmentPreset] = []
    var historyActionOutcomes: [IOSAdjustmentTransferOutcome] = []
    var historyUndoCalls: [Bool] = []
    var renamedLooks: [(id: String, name: String)] = []
    var removedLookIDs: [String] = []
    var appendedBatchSelectionCount = 0
    var returnedToCollectionCount = 0
    var cancelImageImportCount = 0
    var cancelCollectionPrepCount = 0
    var cancelQuickPresetCount = 0
    var cancelHDRExportCount = 0
    var memoryWaitPauses: [Bool] = []
    var closeQuickPresetsCount = 0
    var consumedRestored = false
    var consumedPersisted = false
    var activeInteractionOriginal: RawSettings?
    var retrySaveCalls: [RawSettings] = []
    var lookAvailable = true

    func isLookAvailable(for settings: RawSettings) -> Bool { lookAvailable }

    func detectSubject(settings: RawSettings, request: SubjectMaskRequest) async throws -> LocalMaskRaster {
        try await withCheckedThrowingContinuation { detections.append((settings, request, $0)) }
    }

    var objectMaskPackage: ObjectMaskModelPackage? { objectPackage }
    func makeObjectMaskCore(package: ObjectMaskModelPackage?) -> ObjectMaskCore? { objectCore }
    func loadObjectMaskPicture(settings: RawSettings, request: SubjectMaskRequest, deliver: @escaping (Result<CGImage, Error>) -> Void) {
        if let img = objectPictureImage { deliver(.success(img)) } else { deliver(.failure(ObjectMaskFailure.failed)) }
    }
    func updateObjectSelectOverlay(settings: RawSettings?, layerID: String?, fineEdge: Bool) {
        objectOverlayCalls.append((settings, layerID, fineEdge))
    }
    func restoreObjectMaskDetailIfNeeded() {
        restoreObjectMaskDetailCount += 1
    }

    func saveCurrentSettings(_ settings: RawSettings) -> Bool {
        guard saveShouldSucceed else { return false }
        savedSettingsHistory.append(settings)
        committedOnDisk = settings
        return true
    }

    func queueSettingsSave(_ settings: RawSettings) {
        pendingSettings = settings
        queuedSettingsHistory.append(settings)
    }

    func retrySave(settings: RawSettings) {
        retrySaveCalls.append(settings)
    }

    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {
        updateCoordinatorPreview(settings: settings, includeHistogram: includeHistogram, quality: quality, isolatedMaskLayerID: nil)
    }

    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) {
        previewUpdates.append((settings, includeHistogram, quality))
        isolatedPreviewUpdates.append((settings, isolatedMaskLayerID, quality))
        onPreviewUpdate?(settings)
    }

    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {
        scheduleCoordinatorPreviewUpdate(settings: settings, delay: delay, includeHistogram: includeHistogram, quality: quality, isolatedMaskLayerID: nil)
    }

    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) {
        scheduledPreviewUpdates.append((settings, delay, quality))
        isolatedPreviewUpdates.append((settings, isolatedMaskLayerID, quality))
        onPreviewUpdate?(settings)
    }

    func clearMaskIsolationPreviewCaches() {
        clearMaskIsolationCacheCount += 1
    }

    func beginAdjustmentInteraction(settings: RawSettings) -> Bool {
        guard !adjustmentInteractionRejected else { return false }
        hasActiveAdjustmentInteraction = true
        activeInteractionOriginal = settings
        return true
    }

    func endAdjustmentInteraction(settings: RawSettings) -> Bool {
        hasActiveAdjustmentInteraction = false
        return saveShouldSucceed
    }

    func cancelAdjustmentInteraction() -> RawSettings? {
        guard hasActiveAdjustmentInteraction else { return nil }
        hasActiveAdjustmentInteraction = false
        let original = activeInteractionOriginal
        activeInteractionOriginal = nil
        return original
    }

    func prepareDraft(settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PreparedEditorDraft? {
        guard draft.isActive, draft.isChanged(from: settings), let sourceIdentity else { return nil }
        let projected = draft.projecting(on: settings)
        let source = EditorEditSource(file: .externallyManaged(URL(fileURLWithPath: "/tmp/coord.arw")), identity: sourceIdentity, revision: sourceRevision)
        let committed = PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
        let context = EditorAdjustmentContext(isRaw: isRawSource, defaultExposureMode: RawSettings.default.exposureMode,
                                              cameraTemperature: cameraWhiteBalance?.temperature, cameraTint: cameraWhiteBalance?.tint, analogAvailable: true,
                                              defaultCaptureSharpening: defaultCaptureSharpening, isX3f: isX3fSource, isCameraRawHDR: isCameraRawHDR)
        let snap = EditorEditSnapshot(source: source, editRevision: revision, committed: committed, draft: draft,
                                      context: context, whiteBalance: nil)
        return PreparedEditorDraft(original: snap, candidate: committed.replacing(settings: projected, preservingFilmID: committed.filmID))
    }

    func saveDraft(_ prepared: PreparedEditorDraft, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> Bool {
        if !draftSaveShouldSucceed {
            hasFailedDraftSave = true
            return false
        }
        hasFailedDraftSave = false
        committedOnDisk = prepared.candidate.settings
        savedSettingsHistory.append(prepared.candidate.settings)
        return true
    }

    func discardDraftSaveFailure(settings: RawSettings) {
        hasFailedDraftSave = false
    }

    func prepareReset(_ scope: EditorAdjustmentScope, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> EditorResetPreparation {
        guard hasImage, let sourceIdentity else { return .blocked(.sourceNotReady) }
        if draft.isActive {
            switch scope {
            case .tool(let tool) where tool == draft.tool: break
            case .hslChannel where draft.tool == .adjustment(.hsl),
                 .allHSL where draft.tool == .adjustment(.hsl): break
            case .gradingZone where draft.tool == .adjustment(.colorGrading),
                 .gradingGlobal where draft.tool == .adjustment(.colorGrading),
                 .allGrading where draft.tool == .adjustment(.colorGrading): break
            case .group(.geometry) where draft.tool == .geometry || draft.tool == .lens: break
            default: return .blocked(.draftConflict)
            }
        }
        let snapshot = PhotoEditState(settings: draft.isActive ? draft.projecting(on: settings) : settings, updatedAt: Date(timeIntervalSince1970: 0))
        let context = EditorAdjustmentContext(isRaw: isRawSource, defaultExposureMode: RawSettings.default.exposureMode,
                                              cameraTemperature: cameraWhiteBalance?.temperature, cameraTint: cameraWhiteBalance?.tint, analogAvailable: true,
                                              defaultCaptureSharpening: defaultCaptureSharpening, isX3f: isX3fSource, isCameraRawHDR: isCameraRawHDR)
        switch EditorAdjustmentRules.prepareReset(scope, snapshot: snapshot, context: context) {
        case .unchanged: return .unchanged
        case .blocked(let reason): return .blocked(.adjustment(reason))
        case .candidate(let candidate, let requiresConfirmation):
            let source = EditorEditSource(file: .externallyManaged(URL(fileURLWithPath: "/tmp/coord.arw")), identity: sourceIdentity, revision: sourceRevision)
            let original = EditorEditSnapshot(source: source, editRevision: revision, committed: snapshot, draft: draft,
                                              context: context, whiteBalance: nil)
            return .prepared(PreparedEditorReset(scope: scope, original: original, candidate: candidate,
                                                 updatesDraft: draft.isActive,
                                                 requiresConfirmation: resetShouldRequireConfirmation && requiresConfirmation))
        }
    }

    func commitReset(_ prepared: PreparedEditorReset, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PhotoEditState? {
        guard commitResetShouldSucceed else { return nil }
        return prepared.candidate
    }

    func currentEditState(settings: RawSettings) -> PhotoEditState {
        PhotoEditState(settings: settings, updatedAt: Date(timeIntervalSince1970: 0))
    }

    func closeQuickPresets() {
        quickPresetsVisible = false
        closeQuickPresetsCount += 1
    }

    func setCaptureSharpeningMaskPreview(_ active: Bool, settings: RawSettings) {
        captureSharpeningMaskPreviewActive = active
        captureSharpeningMaskSetCalls.append((active, settings))
    }

    func clearCaptureSharpeningMaskPreviewCache() {
        captureSharpeningMaskPreviewActive = false
        clearCaptureSharpeningMaskCount += 1
    }

    func applyPresetToCurrentPhoto(_ preset: AdjustmentPreset, settings: RawSettings) {
        appliedPresets.append(preset)
    }

    func clearAdjustmentHistoryRequest() {
        clearedHistoryRequestCount += 1
    }

    func performAdjustmentHistoryStep(undo: Bool) -> [IOSAdjustmentTransferOutcome] {
        historyUndoCalls.append(undo)
        return historyActionOutcomes
    }

    func restoreCommittedSettings() throws -> RawSettings {
        committedOnDisk
    }

    func cancelActiveImageImport() { cancelImageImportCount += 1 }
    func cancelCollectionExportPreparation() { cancelCollectionPrepCount += 1 }
    func cancelQuickPreset() { cancelQuickPresetCount += 1 }
    func cancelHDRExport() { cancelHDRExportCount += 1 }
    func pauseMemoryWait(_ paused: Bool) { memoryWaitPauses.append(paused) }

    func consumeRestoredSettings(_ settings: RawSettings) -> Bool {
        defer { consumedRestored = false }
        return consumedRestored
    }

    func consumePersistedEditorSettings(_ settings: RawSettings) -> Bool {
        defer { consumedPersisted = false }
        return consumedPersisted
    }

    func returnBatchSelectionToCollection() { returnedToCollectionCount += 1 }
    func appendCurrentBatchSelectionPhoto() { appendedBatchSelectionCount += 1 }
    func renameLook(id: String, name: String) { renamedLooks.append((id, name)) }
    func removeLook(id: String) { removedLookIDs.append(id) }
}

@MainActor
private final class MockBatchHandle: EditorBatchExportHandle {
    var isRunning: Bool
    var backgroundCancelCount = 0
    init(isRunning: Bool = false) { self.isRunning = isRunning }
    func cancel(forBackground: Bool) {
        if forBackground { backgroundCancelCount += 1 }
        isRunning = false
    }
}

@MainActor
func check(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else {
        fputs("FAIL: \(message)\n", stderr)
        exit(1)
    }
    print("PASS: \(message)")
}

@MainActor
@main
struct EditorCoordinatorTests {
    static func main() {
        testNavigationAndDraftTransitions()
        testExpansionAndOverviewNavigation()
        testResetConfirmationAndFailureRollback()
        testModalsSheetsAndPresets()
        testImportExportAndSceneLifecycle()
        testDraftPersistenceRoundTrip()
        testLoadingPresentationAndProgressMath()
        testWBProbeAvailability()
        testObservableSliceIsolationAndLifetime()
        testLocalMasksAndSpotHealWorkspaces()
        ImageMaskChecks.run()
        ObjectMaskChecks.run()
        testProcessingVersionPickerAndRawDetailToggle()
        testEditedRasterProcessingV4ToV5PersistenceAndUndo()
        testCameraInputProfileControls()
        testInteractiveSliderSchedulingUsesZeroDelay()
        testCaptureSharpeningV2ControlsAndLifecycle()
        testNeutralComparisonSettingsMatchesAutoCaptureSharpeningBaseline()
        testToneCurveLegacySingleStepUndoParametricTargetAndPhotoSwitch()
        print("PASS: all EditorCoordinator unit tests passed")
    }

    static func testNavigationAndDraftTransitions() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-nav-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectEditorGroup(.color)
        check(coordinator.selectedGroup == .color && !coordinator.isEditorDraftActive,
              "selectEditorGroup switches group in overview")

        coordinator.geometryAspectPreset = .square
        coordinator.geometryLockedRatio = 1.0
        coordinator.geometryAspectSwapped = true
        coordinator.selectEditorTool(.geometry)
        check(coordinator.toolWorkspaceOpen && coordinator.isEditorDraftActive && coordinator.geometrySelected &&
              coordinator.selectedGroup == .geometry && coordinator.geometryAspectPreset == .free &&
              coordinator.geometryLockedRatio == nil && !coordinator.geometryAspectSwapped &&
              coordinator.geometryDraft == coordinator.settings.geometrySettings && !coordinator.isEditorDraftChanged,
              "selectEditorTool(.geometry) initializes geometry workspace cleanly")

        coordinator.selectEditorGroup(.light)
        check(coordinator.selectedGroup == .geometry, "selectEditorGroup is blocked while tool workspace is active")

        coordinator.selectEditorTool(.adjustment(.exposure))
        check(!coordinator.draftExitPresented && coordinator.currentEditorTool == .adjustment(.exposure) &&
              !coordinator.geometrySelected && coordinator.toolWorkspaceOpen,
              "Unchanged draft switches tools directly without exit confirmation")

        coordinator.workingSettings.exposure = 1.25
        check(coordinator.isEditorDraftChanged, "Editing workingSettings marks draft changed")
        coordinator.selectEditorTool(.adjustment(.contrast))
        check(coordinator.draftExitPresented && coordinator.pendingToolSelection == .adjustment(.contrast),
              "Modified draft prompts draftExitPresented with pendingToolSelection")

        coordinator.cancelDraftNavigation()
        coordinator.draftExitPresented = false
        check(coordinator.pendingToolSelection == nil && coordinator.isEditorDraftChanged &&
              coordinator.workingSettings.exposure == 1.25 && coordinator.currentEditorTool == .adjustment(.exposure),
              "cancelDraftNavigation clears destination while preserving modified draft")

        coordinator.selectEditorTool(.adjustment(.contrast))
        coordinator.finishDraftNavigation(apply: false)
        check(!coordinator.draftExitPresented && coordinator.currentEditorTool == .adjustment(.contrast) &&
              coordinator.settings.exposure == 0 && !coordinator.isEditorDraftChanged,
              "finishDraftNavigation(apply: false) discards dirty draft and opens destination")

        coordinator.workingSettings.contrast = 1.35
        coordinator.selectEditorTool(.lens)
        coordinator.finishDraftNavigation(apply: true)
        check(abs(coordinator.settings.contrast - 1.35) < 0.0001 && coordinator.lensSelected &&
              coordinator.currentEditorTool == .lens && !coordinator.isEditorDraftChanged &&
              backend.savedSettingsHistory.last?.contrast == coordinator.settings.contrast,
              "finishDraftNavigation(apply: true) commits draft and transitions to .lens")

        coordinator.lensDraft?.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: false)
        backend.draftSaveShouldSucceed = false
        coordinator.selectEditorTool(.film)
        coordinator.finishDraftNavigation(apply: true)
        check(coordinator.pendingToolSelection == .film && coordinator.lensSelected &&
              coordinator.isEditorDraftChanged && coordinator.settings.lensCorrection == nil,
              "Failed saveDraft keeps pendingToolSelection, draft, and committed settings")

        backend.draftSaveShouldSucceed = true
        coordinator.retryEditorSave()
        check(coordinator.pendingToolSelection == nil && coordinator.currentEditorTool == .film &&
              coordinator.settings.lensCorrection?.distortion == true,
              "retryEditorSave commits failed draft and completes pending navigation")

        coordinator.selectEditorTool(.adjustment(.exposure))
        coordinator.workingSettings.exposure = 0.5
        coordinator.workingSettings.exposure = 1.0
        coordinator.undoEditorDraft()
        check(abs(coordinator.workingSettings.exposure - 0.5) < 0.0001, "undoEditorDraft steps back local draft edit")
        coordinator.redoEditorDraft()
        check(abs(coordinator.workingSettings.exposure - 1.0) < 0.0001, "redoEditorDraft restores local draft edit")

        coordinator.selectEditorTool(.pointColor)
        coordinator.finishDraftNavigation(apply: false)
        coordinator.pointColorEyedropperEnabled = true
        check(coordinator.selectedColorScienceTool == .pointColor && coordinator.currentEditorTool == .pointColor &&
              coordinator.pointColorEyedropperEnabled,
              "Selecting .pointColor activates selectedColorScienceTool")
        coordinator.normalizeHDRNavigation(isHDREditing: true)
        check(coordinator.selectedColorScienceTool == nil && coordinator.selectedGroup == .light &&
              coordinator.selectedAdjustment == .exposure && coordinator.selectedHDRRenditionTool == nil &&
              !coordinator.pointColorEyedropperEnabled && coordinator.currentEditorTool == .adjustment(.exposure),
              "normalizeHDRNavigation(isHDREditing: true) clears SDR-only selectedColorScienceTool and eyedropper")
    }

    static func testExpansionAndOverviewNavigation() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-exp-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectEditorGroup(.color)
        check(coordinator.selectedGroup == .color && !coordinator.toolWorkspaceOpen,
              "selectEditorGroup stays in overview without opening a tool workspace")

        coordinator.selectEditorTool(.recipe)
        coordinator.gradingGlobalSelected = true
        coordinator.draftExitPresented = true
        coordinator.resetForNewSource()
        check(!coordinator.choosingMasterRecipe && !coordinator.toolWorkspaceOpen && !coordinator.draftExitPresented &&
              !coordinator.gradingGlobalSelected && coordinator.pendingToolSelection == nil,
              "resetForNewSource clears active workspace, gradingGlobalSelected, recipe picker, and pending modal state")
    }

    static func testResetConfirmationAndFailureRollback() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-reset-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.settings.exposure = 1.0
        coordinator.selectEditorTool(.geometry)
        coordinator.geometryDraft?.quarterTurns = 1

        coordinator.requestEditorReset(.all)
        check(!coordinator.resetConfirmationPresented && coordinator.preparedReset == nil &&
              backend.statusMessage == EditorResetBlock.draftConflict.message,
              "requestEditorReset(.all) during active draft is blocked with draftConflict")

        coordinator.cancelEditorDraft()
        coordinator.requestEditorReset(.all)
        check(coordinator.resetConfirmationPresented && coordinator.preparedReset != nil &&
              coordinator.preparedResetScope == .all && coordinator.settings.exposure == 1.0,
              "requestEditorReset(.all) presents confirmation before mutating settings")

        coordinator.cancelEditorReset()
        coordinator.resetConfirmationPresented = false
        check(coordinator.preparedReset == nil && coordinator.settings.exposure == 1.0,
              "cancelEditorReset keeps settings untouched")

        coordinator.requestEditorReset(.all)
        coordinator.confirmEditorReset()
        coordinator.resetConfirmationPresented = false
        check(coordinator.settings.exposure == 0 && coordinator.preparedReset == nil,
              "confirmEditorReset resets settings to default")

        coordinator.settings.exposure = 0.75
        coordinator.requestEditorReset(.all)
        backend.commitResetShouldSucceed = false
        coordinator.confirmEditorReset()
        check(coordinator.settings.exposure == 0.75 && backend.statusMessage != nil,
              "Stale commitReset failure preserves settings and surfaces statusMessage")
    }

    static func testModalsSheetsAndPresets() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-modal-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectEditorTool(.adjustment(.contrast))
        coordinator.requestAdjustmentAction(.copy)
        check(!coordinator.toolWorkspaceOpen && !coordinator.isEditorDraftActive &&
              coordinator.adjustmentSheet == .copy && !backend.hasAdjustmentDraft,
              "Clean subtool draft closes cleanly and opens .copy sheet")

        coordinator.adjustmentSheet = nil
        coordinator.selectEditorTool(.adjustment(.contrast))
        coordinator.workingSettings.contrast = 1.4
        coordinator.requestAdjustmentAction(.paste)
        check(coordinator.draftExitPresented && coordinator.adjustmentSheet == nil &&
              coordinator.pendingAdjustmentAction == .paste,
              "Dirty subtool draft prompts before opening .paste sheet")
        coordinator.finishDraftNavigation(apply: false)
        check(!coordinator.toolWorkspaceOpen && coordinator.adjustmentSheet == .paste &&
              coordinator.pendingAdjustmentAction == nil,
              "Discarding dirty draft opens pending .paste sheet")

        let payload = try! AdjustmentTransferPayload(
            source: AdjustmentTransferSource(identifier: "coord-test-photo", isRaw: true, processingVersion: 1, recipe: nil),
            values: ["light.exposure": .number(0.5)]
        )
        let preset = AdjustmentPreset(id: "preset-test-1", name: "Test", createdAt: 1, updatedAt: 1, payload: payload)
        coordinator.adjustmentSheet = .presets
        coordinator.queuePresetAction(.presetApplyMultiple(preset))
        check(coordinator.adjustmentSheet == nil && coordinator.queuedPresetAction == .presetApplyMultiple(preset),
              "queuePresetAction dismisses presets sheet before executing")
        coordinator.finishAdjustmentSheet()
        check(coordinator.adjustmentSheet == .presetApply && coordinator.returnToPresetLibrary &&
              coordinator.applyingPreset == preset,
              "finishAdjustmentSheet executes queued presetApplyMultiple and sets returnToPresetLibrary")
        coordinator.adjustmentSheet = nil
        coordinator.finishAdjustmentSheet()
        check(coordinator.adjustmentSheet == .presets && !coordinator.returnToPresetLibrary &&
              coordinator.applyingPreset == nil,
              "Dismissing presetApply returns to .presets library")

        coordinator.adjustmentSheet = nil
        coordinator.selectEditorTool(.adjustment(.contrast))
        coordinator.workingSettings.contrast = 1.25
        coordinator.requestAdjustmentAction(.presetApply(preset))
        coordinator.finishDraftNavigation(apply: true)
        check(backend.quickPresetsVisible && coordinator.selectedGroup == .looks &&
              backend.appliedPresets == [preset] && abs(coordinator.settings.contrast - 1.25) < 0.0001,
              "presetApply commits draft, shows quick presets, and applies preset")
        coordinator.closeQuickPresets()
        check(!backend.quickPresetsVisible, "closeQuickPresets delegates to backend")

        coordinator.beginLookRename(id: "custom-look", name: "Old Name")
        check(coordinator.showingLookRename && coordinator.renamingLook?.id == "custom-look",
              "beginLookRename presents look rename alert")
        coordinator.renamedLUTName = "New Name"
        coordinator.completeLookRename()
        check(!coordinator.showingLookRename && coordinator.renamingLook == nil &&
              backend.renamedLooks.count == 1 && backend.renamedLooks[0].name == "New Name",
              "completeLookRename delegates renameLook and dismisses alert")

        let deleteBackend = MockCoordinatorBackend()
        let deleteTempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-del-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: deleteTempDir) }
        let deleteCoordinator = EditorCoordinator(backend: deleteBackend, draftStoreProvider: { EditorToolDraftStore(directory: deleteTempDir) })
        deleteCoordinator.settings.lutID = "custom-look"
        deleteCoordinator.selectEditorTool(.film)
        deleteCoordinator.beginLookDeletion(id: "custom-look", name: "My Look")
        check(deleteCoordinator.deletingLook == EditorRenamingLook(id: "custom-look", name: "My Look"),
              "beginLookDeletion presents confirmation target")
        deleteCoordinator.cancelLookDeletion()
        check(deleteCoordinator.deletingLook == nil && deleteBackend.removedLookIDs.isEmpty,
              "cancelLookDeletion dismisses target without removing look")
        deleteCoordinator.beginLookDeletion(id: "custom-look", name: "My Look")
        deleteCoordinator.completeLookDeletion()
        check(deleteCoordinator.deletingLook == nil &&
              deleteBackend.removedLookIDs == ["custom-look"] &&
              deleteCoordinator.settings.lutID == "custom-look" &&
              deleteCoordinator.workingSettings.lutID == "custom-look" &&
              !deleteCoordinator.isEditorDraftChanged &&
              deleteBackend.savedSettingsHistory.isEmpty &&
              deleteBackend.queuedSettingsHistory.isEmpty,
              "completeLookDeletion delegates removeLook without mutating photo settings or saving")
        deleteCoordinator.cancelEditorDraft()
        check(deleteCoordinator.settings.lutID == "custom-look",
              "cancelling film workspace keeps committed look ID intact after look removal")
        deleteBackend.isUpdatingLooks = true
        check(deleteCoordinator.editorBusy, "isUpdatingLooks marks editorBusy true")
        deleteBackend.isUpdatingLooks = false

        coordinator.showRecentPhotos()
        check(coordinator.showingRecentPhotos, "showRecentPhotos opens recent photos sheet")
        coordinator.showingRecentPhotos = false
        coordinator.recentImportRequested = true
        coordinator.finishRecentPhotos { _ in
            check(false, "Should import instead of opening recent photo when recentImportRequested is true")
        }
        check(!coordinator.recentImportRequested && coordinator.showingPhotoImporter,
              "finishRecentPhotos triggers photo importer when recentImportRequested is set")
        coordinator.showingPhotoImporter = false
        coordinator.presentProcessingContext()
        check(coordinator.showingProcessingContext, "presentProcessingContext shows sheet")
        coordinator.dismissProcessingContext()
        check(!coordinator.showingProcessingContext, "dismissProcessingContext hides sheet")
        coordinator.presentPrivacy()
        check(coordinator.showingPrivacy, "presentPrivacy shows global settings/privacy sheet")
        coordinator.showingPrivacy = false
        check(!coordinator.showingAbout, "showingAbout starts false")
        coordinator.presentAbout()
        check(coordinator.showingAbout, "presentAbout shows About sheet")
        coordinator.showingAbout = false
        check(EditorCoordinator.defaultPhotoMarginPreferenceKey == "rawlab.photoMargin.enabled",
              "EditorCoordinator exposes stable default photo margin preference key")
        coordinator.presentCameraWorkspace()
        check(coordinator.showingCameraWorkspace, "presentCameraWorkspace shows camera workspace")
    }

    static func testImportExportAndSceneLifecycle() {
        let backend = MockCoordinatorBackend()
        var releasedURLs: [URL] = []
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-life-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(
            backend: backend,
            draftStoreProvider: { EditorToolDraftStore(directory: tempDir) },
            releaseImportedFile: { releasedURLs.append($0) }
        )

        coordinator.requestEditorImport(file: true)
        check(coordinator.documentImportKind == .photo && coordinator.showingDocumentImporter && !coordinator.showingPhotoImporter,
              "requestEditorImport(file: true) opens document importer for photo")
        coordinator.showingDocumentImporter = false

        coordinator.selectEditorTool(.adjustment(.exposure))
        coordinator.requestLookImport()
        check(!coordinator.showingDocumentImporter, "requestLookImport is blocked during non-film active tool draft")
        coordinator.selectEditorTool(.film)
        coordinator.requestLookImport()
        check(coordinator.documentImportKind == .looks && coordinator.showingDocumentImporter,
              "requestLookImport opens document importer for looks inside .film tool")
        coordinator.showingDocumentImporter = false
        coordinator.finishEditorTool()

        coordinator.selectEditorTool(.adjustment(.contrast))
        coordinator.workingSettings.contrast = 1.2
        coordinator.requestSingleExport(.renderedDNG)
        check(!coordinator.toolWorkspaceOpen && coordinator.showingExportSize &&
              coordinator.singleExportFormat == .renderedDNG && abs(coordinator.settings.contrast - 1.2) < 0.0001,
              "requestSingleExport commits active draft and opens export size sheet")

        coordinator.showingExportSize = false
        coordinator.exportTiffCompression = .lzw
        coordinator.exportColorSpace = .displayP3
        coordinator.requestSingleExport(.tiff)
        check(coordinator.showingExportSize && coordinator.singleExportFormat == .tiff &&
              coordinator.exportTiffCompression == .lzw && coordinator.exportColorSpace == .displayP3,
              "requestSingleExport remembers tiffCompression and exportColorSpace across single exports")
        coordinator.showingExportSize = false
        coordinator.openBatchSelection()
        check(coordinator.showingBatchSelection && backend.appendedBatchSelectionCount == 1,
              "openBatchSelection appends current photo and opens collection sheet")
        coordinator.showingBatchSelection = false

        coordinator.selectEditorTool(.adjustment(.exposure))
        coordinator.workingSettings.exposure = 0.8
        coordinator.requestCollectionNavigation(.returnToCollection)
        check(coordinator.draftExitPresented && coordinator.pendingCollectionNavigation == .returnToCollection,
              "requestCollectionNavigation prompts on dirty draft")
        coordinator.finishDraftNavigation(apply: false)
        check(coordinator.showingBatchSelection && backend.returnedToCollectionCount == 1 &&
              coordinator.settings.exposure == 0,
              "finishDraftNavigation(apply: false) returns to collection without committing dirty draft")

        let dropped = URL(fileURLWithPath: "/tmp/dropped-\(UUID().uuidString).arw")
        coordinator.pendingSystemPhotoURLs = [[dropped]]
        var skippedCallbackCalled = false
        coordinator.cancelDraftNavigation(onSystemPhotoSkipped: { skippedCallbackCalled = true })
        check(coordinator.pendingSystemPhotoURLs.isEmpty && releasedURLs == [dropped] && !skippedCallbackCalled,
              "cancelDraftNavigation releases skipped system photo URLs immediately")

        let batch = MockBatchHandle(isRunning: true)
        coordinator.batchExportHandle = batch
        coordinator.photoViewing.beginHolding(isDraft: false)
        coordinator.handleScenePhaseChange(.background)
        check(batch.backgroundCancelCount == 1 && !batch.isRunning &&
              backend.cancelHDRExportCount == 1 && backend.cancelCollectionPrepCount == 1 &&
              backend.cancelQuickPresetCount == 1 && !coordinator.photoViewing.holdingBefore,
              "handleScenePhaseChange(.background) cancels running batch, HDR export, presets, and temporary viewing")
        check(backend.memoryWaitPauses == [true], "moving to the background stops waiting for memory")
        coordinator.handleScenePhaseChange(.active)
        check(backend.memoryWaitPauses == [true, false], "coming back lets the preview go on")
    }

    static func testDraftPersistenceRoundTrip() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-store-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectEditorTool(.geometry)
        coordinator.geometryDraft?.cropX = 0.25
        coordinator.geometryDraft?.cropWidth = 0.5
        coordinator.syncGeometryDraft()
        coordinator.preserveEditorDraft()

        coordinator.resetForNewSource()
        check(!coordinator.toolWorkspaceOpen && coordinator.geometryDraft == nil, "resetForNewSource clears in-memory draft")

        coordinator.restoreEditorDraft()
        check(coordinator.toolWorkspaceOpen && coordinator.geometrySelected &&
              coordinator.geometryDraft?.cropX == 0.25 && coordinator.geometryDraft?.cropWidth == 0.5,
              "restoreEditorDraft recovers saved geometry draft from EditorToolDraftStore")
    }

    static func resolveLoading(
        hasImage: Bool = false,
        isImporting: Bool = false,
        isViewModelBusy: Bool = false,
        isSaving: Bool = false,
        isExportingHDR: Bool = false,
        cameraHDRPreflight: Bool = false,
        isImportingLooks: Bool = false,
        isUpdatingLooks: Bool = false,
        isLoadingLUTs: Bool = false,
        previewRendering: Bool = false,
        previewResizePending: Bool = false,
        matchingProcessing: Bool = false,
        autoAdjusting: Bool = false,
        isBatchExportRunning: Bool = false,
        isAdjustingSlider: Bool = false
    ) -> EditorLoadingPresentation {
        EditorLoadingPresentation.resolve(
            hasImage: hasImage,
            isImporting: isImporting,
            isViewModelBusy: isViewModelBusy,
            isSaving: isSaving,
            isExportingHDR: isExportingHDR,
            cameraHDRPreflight: cameraHDRPreflight,
            isImportingLooks: isImportingLooks,
            isUpdatingLooks: isUpdatingLooks,
            isLoadingLUTs: isLoadingLUTs,
            previewRendering: previewRendering,
            previewResizePending: previewResizePending,
            matchingProcessing: matchingProcessing,
            autoAdjusting: autoAdjusting,
            isBatchExportRunning: isBatchExportRunning,
            isAdjustingSlider: isAdjustingSlider
        )
    }

    static func testLoadingPresentationAndProgressMath() {
        let phases = [0.0, 0.1, 0.25, 0.5, 0.75, 0.9, 1.0]
        for phase in phases {
            let seg = IndeterminateProgressMath.segment(forPhase: phase)
            check(seg.lowerBound >= 0.0 && seg.upperBound <= 1.0 && seg.lowerBound <= seg.upperBound,
                  "IndeterminateProgressMath segment stays bounded at phase \(phase)")
        }
        let midA = IndeterminateProgressMath.segment(forPhase: 0.2)
        let midB = IndeterminateProgressMath.segment(forPhase: 0.5)
        let midC = IndeterminateProgressMath.segment(forPhase: 0.85)
        check(midA.upperBound > midA.lowerBound && midB.upperBound > midB.lowerBound && midC.upperBound > midC.lowerBound,
              "IndeterminateProgressMath produces non-zero bar width mid-cycle")
        check(midA.upperBound < midB.upperBound && midB.lowerBound < midC.lowerBound,
              "IndeterminateProgressMath bar head and tail advance across cycle")

        let wrapped = IndeterminateProgressMath.segment(elapsed: IndeterminateProgressMath.cycleDuration + 0.4)
        let base = IndeterminateProgressMath.segment(elapsed: 0.4)
        check(abs(wrapped.lowerBound - base.lowerBound) < 1e-9 && abs(wrapped.upperBound - base.upperBound) < 1e-9,
              "IndeterminateProgressMath wraps cleanly modulo cycleDuration")
        let negative = IndeterminateProgressMath.segment(elapsed: -0.25)
        check(negative.lowerBound >= 0 && negative.upperBound <= 1, "negative elapsed stays clamped inside 0...1")
        let nonFinite = IndeterminateProgressMath.segment(elapsed: .nan)
        check(nonFinite.lowerBound == 0 && nonFinite.upperBound == 0, "NaN elapsed resets cleanly to 0...0")

        let idleEmpty = resolveLoading(hasImage: false)
        check(!idleEmpty.showsTopProgressLine && !idleEmpty.showsEmptyCanvasLoading &&
              idleEmpty.topBannerMessageKey == nil && idleEmpty.delayedBannerKey == nil,
              "idle empty state hides progress line and loading card")

        let initialOpen = resolveLoading(hasImage: false, isImporting: true)
        check(initialOpen.showsTopProgressLine && initialOpen.showsEmptyCanvasLoading &&
              initialOpen.topBannerMessageKey == nil && !initialOpen.showsTopBannerImmediately &&
              initialOpen.progressAccessibilityKey == "正在导入照片…",
              "initial RAW open shows empty-canvas loading and top bar without duplicate top pill")

        let fallbackBusyOpen = resolveLoading(hasImage: false, isViewModelBusy: true)
        check(fallbackBusyOpen.showsTopProgressLine && fallbackBusyOpen.showsEmptyCanvasLoading &&
              fallbackBusyOpen.progressAccessibilityKey == "正在导入照片…",
              "viewModel busy without active export triggers empty-canvas photo opening loading")

        let coldLookLoad = resolveLoading(hasImage: false, isLoadingLUTs: true)
        check(coldLookLoad.showsTopProgressLine && !coldLookLoad.showsEmptyCanvasLoading &&
              coldLookLoad.topBannerMessageKey == nil && coldLookLoad.progressAccessibilityKey == "正在加载胶片",
              "cold-launch look loading animates top bar without hiding empty state buttons")

        let secondOpen = resolveLoading(hasImage: true, isImporting: true, previewRendering: true)
        check(secondOpen.showsTopProgressLine && !secondOpen.showsEmptyCanvasLoading &&
              secondOpen.topBannerMessageKey == "正在导入照片…" && secondOpen.showsTopBannerImmediately &&
              secondOpen.delayedBannerKey == nil,
              "opening second RAW shows immediate importing pill and top bar")

        let scrubbing = resolveLoading(hasImage: true, previewRendering: true, isAdjustingSlider: true)
        check(!scrubbing.showsTopProgressLine && scrubbing.topBannerMessageKey == nil && scrubbing.delayedBannerKey == nil,
              "dragging a slider or painting shows neither the banner nor a flickering progress bar")
        let scrubbingWhileSaving = resolveLoading(hasImage: true, isSaving: true, previewRendering: true, isAdjustingSlider: true)
        check(scrubbingWhileSaving.showsTopProgressLine && !scrubbingWhileSaving.delaysTopProgressLine,
              "a longer task still shows its progress bar at once")

        let slowRender = resolveLoading(hasImage: true, previewRendering: true, isAdjustingSlider: false)
        check(slowRender.showsTopProgressLine && slowRender.delaysTopProgressLine && slowRender.topBannerMessageKey == "正在显影…" &&
              !slowRender.showsTopBannerImmediately && slowRender.delayedBannerKey == "正在显影…",
              "non-scrubbing preview render schedules delayed rendering banner")

        let resizePending = resolveLoading(hasImage: true, previewResizePending: true)
        check(resizePending.showsTopProgressLine && resizePending.delayedBannerKey == "正在显影…",
              "previewResizePending activates top progress bar and delayed rendering banner")

        let preflight = resolveLoading(hasImage: true, isViewModelBusy: true, cameraHDRPreflight: true)
        check(preflight.showsTopProgressLine && !preflight.showsEmptyCanvasLoading &&
              preflight.topBannerMessageKey == "正在显影…" && preflight.showsTopBannerImmediately,
              "cameraHDRPreflight shows immediate developing banner instead of import banner")

        let lookImport = resolveLoading(hasImage: true, isImportingLooks: true)
        check(lookImport.showsTopProgressLine && lookImport.topBannerMessageKey == "正在导入外观" &&
              lookImport.showsTopBannerImmediately && lookImport.progressAccessibilityKey == "正在导入外观",
              "isImportingLooks shows immediate look import banner")

        let lookUpdate = resolveLoading(hasImage: true, isUpdatingLooks: true)
        check(lookUpdate.showsTopProgressLine && lookUpdate.topBannerMessageKey == nil &&
              lookUpdate.delayedBannerKey == nil && lookUpdate.progressAccessibilityKey == "正在处理",
              "isUpdatingLooks animates top bar without showing importing-look banner")

        let matching = resolveLoading(hasImage: true, matchingProcessing: true)
        check(matching.showsTopProgressLine && matching.topBannerMessageKey == "正在匹配原画面…" &&
              matching.showsTopBannerImmediately && matching.progressAccessibilityKey == "正在匹配原画面…",
              "matchingProcessing shows immediate processing migration banner")

        let autoAdjust = resolveLoading(hasImage: true, autoAdjusting: true)
        check(autoAdjust.showsTopProgressLine && autoAdjust.topBannerMessageKey == "正在处理" &&
              !autoAdjust.showsTopBannerImmediately && autoAdjust.delayedBannerKey == "正在处理",
              "autoAdjusting activates top bar and delayed processing banner")

        let hdrExport = resolveLoading(hasImage: true, isViewModelBusy: true, isExportingHDR: true, previewRendering: true)
        check(hdrExport.showsTopProgressLine && hdrExport.topBannerMessageKey == nil &&
              hdrExport.delayedBannerKey == nil && hdrExport.progressAccessibilityKey == "正在导出",
              "HDR export suppresses duplicate activity banner while keeping top progress bar")

        let saving = resolveLoading(hasImage: true, isSaving: true)
        check(saving.showsTopProgressLine && saving.topBannerMessageKey == nil &&
              saving.delayedBannerKey == nil && saving.progressAccessibilityKey == "正在保存",
              "saving suppresses duplicate activity banner while keeping top progress bar")

        let batch = resolveLoading(hasImage: true, isBatchExportRunning: true)
        check(batch.showsTopProgressLine, "running batch export activates top progress bar")
    }

    static func testWBProbeAvailability() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-wb-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        backend.isRawSource = true
        backend.isRasterSource = false
        backend.isX3fSource = true
        backend.cameraWhiteBalance = (6500, 0, true)
        coordinator.settings.x3fMode = .normal
        coordinator.selectEditorTool(.adjustment(.temperature))
        coordinator.wbEyedropperEnabled = true
        check(!coordinator.canUseWBProbe && !coordinator.wbProbeActive,
              "normal-mode X3F disables WB probe entry and active probe even with 6500K/0 rawWhiteBalance")

        coordinator.settings.x3fMode = .legacy
        check(coordinator.canUseWBProbe && coordinator.wbProbeActive,
              "legacy-mode X3F enables WB probe entry and active probe when rawWhiteBalance is present")

        coordinator.wbProbeNotice = .outside
        coordinator.settings.x3fMode = .normal
        coordinator.handleSettingsChange(coordinator.settings)
        check(!coordinator.canUseWBProbe && !coordinator.wbProbeActive &&
              !coordinator.wbEyedropperEnabled && coordinator.wbProbeNotice == nil,
              "switching X3F back to normal mode disables WB probe and clears active eyedropper state")

        coordinator.settings.x3fMode = .legacy
        backend.cameraWhiteBalance = nil
        check(!coordinator.canUseWBProbe,
              "legacy-mode X3F without rawWhiteBalance disables WB probe")

        backend.isX3fSource = false
        backend.cameraWhiteBalance = (5500, 0, true)
        coordinator.settings.x3fMode = .normal
        check(coordinator.canUseWBProbe,
              "non-X3F RAW with rawWhiteBalance keeps WB probe enabled")

        backend.cameraWhiteBalance = nil
        check(!coordinator.canUseWBProbe,
              "non-X3F RAW without rawWhiteBalance disables WB probe")

        backend.isRawSource = false
        backend.isRasterSource = true
        backend.cameraWhiteBalance = nil
        coordinator.finishEditorTool()
        coordinator.settings.masterRecipeID = nil
        check(coordinator.canUseWBProbe,
              "raster without master recipe keeps WB probe enabled")

        coordinator.selectEditorTool(.recipe)
        coordinator.workingSettings.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
        coordinator.workingSettings.masterRecipeSettingsVersion = 5
        coordinator.workingSettings.recipeOverlay = nil
        check(!coordinator.canUseWBProbe,
              "raster with locked legacy master recipe in workingSettings disables WB probe")
        var v6Raster = RawSettings.default
        v6Raster.applyMasterRecipe(.hamadaDaylightV2, fromOriginal: false, isRaw: false)
        coordinator.workingSettings = v6Raster
        check(coordinator.canUseWBProbe,
              "raster with v6 master recipe overlay keeps WB probe enabled")
        coordinator.cancelEditorDraft()

        coordinator.settings.hdr = HDRSettings()
        check(coordinator.workingSettings.isHDREditing && !coordinator.canUseWBProbe,
              "HDR editing on raster disables WB probe")
        backend.isRasterSource = false
        backend.isRawSource = true
        backend.cameraWhiteBalance = (5500, 0, true)
        check(coordinator.workingSettings.isHDREditing && !coordinator.canUseWBProbe,
              "HDR editing on RAW disables WB probe")

        coordinator.settings.hdr = nil
        backend.isRawSource = false
        backend.isRasterSource = false
        check(!coordinator.canUseWBProbe,
              "no active source kind disables WB probe")
        let detached = EditorCoordinator(backend: nil, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })
        check(!detached.canUseWBProbe,
              "detached coordinator without backend disables WB probe")
    }

    private final class FlagBox: @unchecked Sendable {
        var count = 0
    }

    static func testObservableSliceIsolationAndLifetime() {
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-obs-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let settingsInvalidated = FlagBox()
        let canvasInvalidated = FlagBox()
        weak var weakCoordinator: EditorCoordinator?

        autoreleasepool {
            let backend = MockCoordinatorBackend()
            let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })
            weakCoordinator = coordinator

            withObservationTracking {
                _ = coordinator.settingsState.settings
            } onChange: {
                settingsInvalidated.count += 1
            }
            withObservationTracking {
                _ = coordinator.canvasState.photoViewport
            } onChange: {
                canvasInvalidated.count += 1
            }

            coordinator.showToolNotice("notice")
            coordinator.showingBatchExport = true
            coordinator.hslTargetEnabled = true
            check(settingsInvalidated.count == 0, "unrelated slice mutations do not invalidate EditorCoordinator.settingsState")
            check(canvasInvalidated.count == 0, "unrelated slice mutations do not invalidate EditorCoordinator.canvasState")

            coordinator.photoViewport.relativeScale = 2.0
            check(canvasInvalidated.count == 1, "canvasState mutation notifies canvasState tracker")
            check(settingsInvalidated.count == 0, "canvasState mutation does not spuriously invalidate settingsState")

            coordinator.settings.exposure = 0.35
            check(settingsInvalidated.count == 1, "settingsState mutation notifies settingsState tracker")
        }
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(weakCoordinator == nil, "EditorCoordinator deallocates cleanly without retain cycles")
    }

    static func testLocalMasksAndSpotHealWorkspaces() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-local-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectWorkspaceTool(.localMasks)
        check(coordinator.localMasksSelected && !coordinator.spotHealSelected &&
              coordinator.localGroupSelected && coordinator.toolWorkspaceOpen &&
              coordinator.currentWorkspaceTool == .localMasks && coordinator.maskOverlayVisible,
              "selectWorkspaceTool(.localMasks) activates Local Masks workspace in dedicated Local group")

        var layer = LocalMaskLayer(
            id: "m1",
            name: "Mask 1",
            components: [.init(id: "c1", payload: .linear(.init()))],
            adjustments: LocalMaskAdjustments(exposureEv: 0.75)
        )
        coordinator.workingSettings.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        coordinator.selectedMaskLayerID = "m1"
        coordinator.selectedMaskComponentID = "c1"
        layer.adjustments.exposureEv = 1.5
        coordinator.workingSettings.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        check(coordinator.isEditorDraftChanged && coordinator.workspaceDraft?.canUndo == true,
              "Editing localMaskSettings inside workspace draft marks changed and supports undo")

        coordinator.undoEditorDraft()
        check(abs((coordinator.workingSettings.localMaskSettings.layers.first?.adjustments.exposureEv ?? 0) - 0.75) < 1e-6,
              "undoEditorDraft steps back local mask adjustment")
        coordinator.redoEditorDraft()
        check(abs((coordinator.workingSettings.localMaskSettings.layers.first?.adjustments.exposureEv ?? 0) - 1.5) < 1e-6,
              "redoEditorDraft restores local mask adjustment")

        coordinator.cancelEditorDraft()
        check(!coordinator.localMasksSelected && !coordinator.toolWorkspaceOpen &&
              coordinator.settings.localMaskSettings.isEmpty && backend.savedSettingsHistory.isEmpty,
              "cancelEditorDraft discards local mask edits without modifying committed settings or history")

        coordinator.selectWorkspaceTool(.localMasks)
        coordinator.workingSettings.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        coordinator.applyEditorDraft()
        check(!coordinator.localMasksSelected && !coordinator.toolWorkspaceOpen &&
              coordinator.settings.localMaskSettings.layers.count == 1 &&
              abs(coordinator.settings.localMaskSettings.layers[0].adjustments.exposureEv - 1.5) < 1e-6,
              "applyEditorDraft commits local mask stack atomically")

        coordinator.selectWorkspaceTool(.spotHeal)
        check(coordinator.spotHealSelected && coordinator.currentWorkspaceTool == .spotHeal,
              "selectWorkspaceTool(.spotHeal) opens Spot Heal workspace")
        coordinator.workingSettings.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "sp1", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.02, target: .init(x: 0.4, y: 0.4))
        ])
        coordinator.applyEditorDraft()
        check(coordinator.settings.spotHealSettings.items.count == 1,
              "applyEditorDraft commits Spot Heal items")

        coordinator.requestLocalReset(.spotHeal)
        check(coordinator.resetConfirmationPresented && coordinator.toolState.preparedLocalResetScope == .spotHeal,
              "requestLocalReset(.spotHeal) presents confirmation before clearing spots")
        coordinator.confirmEditorReset()
        coordinator.resetConfirmationPresented = false
        check(coordinator.settings.spotHealSettings.isEmpty,
              "confirmEditorReset clears Spot Heal items after local reset confirmation")

        coordinator.selectWorkspaceTool(.localMasks)
        coordinator.maskOverlayVisible = true
        coordinator.maskRangeEyedropperActive = true
        coordinator.maskActiveBrushPoint = CGPoint(x: 0.5, y: 0.5)
        coordinator.normalizeHDRNavigation(isHDREditing: true)
        check(!coordinator.localMasksSelected && !coordinator.spotHealSelected &&
              !coordinator.toolWorkspaceOpen && !coordinator.maskOverlayVisible &&
              !coordinator.maskRangeEyedropperActive && coordinator.selectedGroup == .light,
              "normalizeHDRNavigation(isHDREditing: true) exits and clears local mask workspace")

        coordinator.settings.hdr = HDRSettings()
        backend.statusMessage = nil
        coordinator.selectWorkspaceTool(.localMasks)
        check(!coordinator.localMasksSelected && !coordinator.toolWorkspaceOpen && backend.statusMessage != nil,
              "selectWorkspaceTool(.localMasks) refuses HDR photo cleanly")

        coordinator.settings.hdr = nil
        coordinator.maskOverlayVisible = true
        coordinator.maskRangeEyedropperActive = true
        coordinator.maskActiveBrushPoint = CGPoint(x: 0.2, y: 0.3)
        coordinator.maskActiveSpotPoint = CGPoint(x: 0.4, y: 0.5)
        coordinator.resetForNewSource()
        check(!coordinator.maskOverlayVisible && !coordinator.maskRangeEyedropperActive &&
              coordinator.maskActiveBrushPoint == nil && coordinator.maskActiveSpotPoint == nil &&
              coordinator.selectedMaskLayerID == nil && coordinator.selectedSpotHealID == nil &&
              !coordinator.localGroupSelected,
              "resetForNewSource clears all mask overlay, probe, local group, and selection state")

        coordinator.selectLocalEditorGroup()
        check(coordinator.localGroupSelected, "selectLocalEditorGroup activates dedicated Local group")
        coordinator.selectEditorGroup(.effects)
        check(!coordinator.localGroupSelected && coordinator.selectedGroup == .effects,
              "selectEditorGroup clears localGroupSelected")
        coordinator.selectWorkspaceTool(.localMasks)
        check(coordinator.localGroupSelected && coordinator.localMasksSelected,
              "Entering localMasks marks localGroupSelected so exit returns to Local group")
        coordinator.workingSettings.localMaskSettings = LocalMaskStackSettings(layers: [layer])
        coordinator.applyEditorDraft()
        check(coordinator.localGroupSelected && !coordinator.toolWorkspaceOpen,
              "Exiting localMasks keeps dedicated Local group active")
        coordinator.selectWorkspaceTool(.spotHeal)
        coordinator.workingSettings.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "sp2", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.02, target: .init(x: 0.3, y: 0.3))
        ])
        coordinator.applyEditorDraft()
        coordinator.settings.exposure = 0.5
        coordinator.requestLocalReset(.allLocal)
        check(coordinator.resetConfirmationPresented && coordinator.toolState.preparedLocalResetScope == .allLocal,
              "requestLocalReset(.allLocal) prepares group reset for both localMasks and spotHeal")
        coordinator.confirmEditorReset()
        coordinator.resetConfirmationPresented = false
        check(coordinator.settings.localMaskSettings.isEmpty && coordinator.settings.spotHealSettings.isEmpty &&
              abs(coordinator.settings.exposure - 0.5) < 1e-6,
              "confirmEditorReset(.allLocal) clears masks and spots while preserving global exposure")

        coordinator.selectEditorTool(.halation)
        check(!coordinator.localGroupSelected && coordinator.selectedGroup == .effects &&
              coordinator.currentEditorTool == .halation,
              "selectEditorTool(.halation) opens Halation tool in Effects group")
        coordinator.workingSettings.filmOpticsSettings.halationAmount = 35
        coordinator.applyEditorDraft()
        coordinator.selectEditorTool(.bloom)
        check(coordinator.currentEditorTool == .bloom, "selectEditorTool(.bloom) opens Bloom tool")
        coordinator.workingSettings.filmOpticsSettings.bloomAmount = 20
        coordinator.cancelEditorDraft()
        check(coordinator.settings.filmOpticsSettings.halationAmount == 35 &&
              coordinator.settings.filmOpticsSettings.bloomAmount == 0,
              "Cancelling .bloom draft preserves committed .halation without cross-clobbering")

        backend.lookAvailable = false
        coordinator.adjustmentSheet = nil
        coordinator.requestAdjustmentAction(.copy)
        check(coordinator.adjustmentSheet == nil,
              "Missing look blocks coordinator.requestAdjustmentAction(.copy)")
        coordinator.requestAdjustmentAction(.presetSave)
        check(coordinator.adjustmentSheet == nil,
              "Missing look blocks coordinator.requestAdjustmentAction(.presetSave)")
        coordinator.requestAdjustmentAction(.history)
        check(coordinator.adjustmentSheet == .history,
              "Missing look still allows opening Session History")
        coordinator.adjustmentSheet = nil
        backend.lookAvailable = true
        coordinator.requestAdjustmentAction(.copy)
        check(coordinator.adjustmentSheet == .copy,
              "Restoring look availability re-enables coordinator.requestAdjustmentAction(.copy)")
        coordinator.adjustmentSheet = nil

        var v6Base = RawSettings.default
        v6Base.exposure = 0.55
        v6Base.highlights = -0.18
        v6Base.shadows = 0.14
        v6Base.setExactEditingEffect(.vignetteAmount, to: -22)
        coordinator.settings = v6Base
        coordinator.selectEditorTool(.recipe)
        let iwona = MasterRecipe.recipe(for: "iwona_fairy_tale")!
        let rkrkrk = MasterRecipe.recipe(for: "rkrkrk_cyberpunk")!
        let sakai = MasterRecipe.recipe(for: "takahiro_sakai_blue")!
        let retired = MasterRecipe.recipe(for: "cinestill_800t")!
        var tryRetired = coordinator.workingSettings
        check(!tryRetired.applyMasterRecipe(retired, fromOriginal: false, isRaw: true) &&
              tryRetired.masterRecipeID == nil,
              "Retired cinestill_800t is rejected on new apply")

        var applyIwona = coordinator.workingSettings
        applyIwona.applyMasterRecipe(iwona)
        coordinator.workingSettings = applyIwona
        check(coordinator.workingSettings.masterRecipeID == iwona.id &&
              coordinator.workingSettings.masterRecipeSettingsVersion == 6 &&
              coordinator.workingSettings.recipeOverlay == iwona.overlay &&
              coordinator.workingSettings.exposure == 0.55 &&
              coordinator.workingSettings.highlights == -0.18 &&
              coordinator.workingSettings.shadows == 0.14 &&
              coordinator.workingSettings.calibrationSettings == (iwona.calibration ?? CameraCalibrationSettings()) &&
              coordinator.workingSettings.selectiveColorSettings == (iwona.selectiveColor ?? SelectiveColorSettings()) &&
              coordinator.workingSettings.filmOpticsSettings == (iwona.filmOptics ?? FilmOpticsSettings()) &&
              coordinator.workingSettings.opticalDiffusionSettings == (iwona.opticalDiffusion ?? OpticalDiffusionSettings()) &&
              coordinator.workingSettings.filmEmulsionSettings == (iwona.filmEmulsion ?? FilmEmulsionSettings()) &&
              coordinator.workingSettings.effectSettings.grainAmount == (iwona.grain?.amount ?? 0) &&
              coordinator.workingSettings.effectSettings.vignetteAmount == -22,
              "Applying v6 master recipe in .recipe draft projects recipeOverlay, opticalDiffusion, filmEmulsion and style while preserving base values and vignette")

        var switchSakai = coordinator.workingSettings
        switchSakai.applyMasterRecipe(sakai)
        coordinator.workingSettings = switchSakai
        check(coordinator.workingSettings.masterRecipeID == sakai.id &&
              coordinator.workingSettings.recipeOverlay == sakai.overlay &&
              coordinator.workingSettings.exposure == 0.55 &&
              coordinator.workingSettings.opticalDiffusionSettings == (sakai.opticalDiffusion ?? OpticalDiffusionSettings()) &&
              coordinator.workingSettings.filmEmulsionSettings == (sakai.filmEmulsion ?? FilmEmulsionSettings()) &&
              coordinator.workingSettings.filmOpticsSettings == (sakai.filmOptics ?? FilmOpticsSettings()) &&
              coordinator.workingSettings.effectSettings.grainAmount == (sakai.grain?.amount ?? 0) &&
              coordinator.workingSettings.effectSettings.vignetteAmount == -22,
              "Switching between v6 recipes inside one .recipe draft does not accumulate base values or leak prior Analog/filmOptics")

        var applyRkrkrk = coordinator.workingSettings
        applyRkrkrk.applyMasterRecipe(rkrkrk)
        coordinator.workingSettings = applyRkrkrk
        coordinator.applyEditorDraft()
        check(coordinator.settings.masterRecipeID == rkrkrk.id &&
              coordinator.settings.recipeOverlay == rkrkrk.overlay &&
              coordinator.settings.exposure == 0.55 &&
              coordinator.settings.calibrationSettings == (rkrkrk.calibration ?? CameraCalibrationSettings()) &&
              coordinator.settings.selectiveColorSettings == (rkrkrk.selectiveColor ?? SelectiveColorSettings()) &&
              coordinator.settings.filmOpticsSettings == (rkrkrk.filmOptics ?? FilmOpticsSettings()) &&
              coordinator.settings.effectSettings.grainAmount == (rkrkrk.grain?.amount ?? 0) &&
              coordinator.settings.effectSettings.vignetteAmount == -22,
              "Committing .recipe draft persists v6 recipeOverlay and all style fields while preserving base values and vignette")

        var fromOrig = coordinator.settings
        check(fromOrig.canApplyRecipeFromOriginal(isRaw: true) &&
              fromOrig.applyCurrentRecipeFromOriginal(isRaw: true) &&
              fromOrig.exposure == 0 && fromOrig.highlights == 0 && fromOrig.shadows == 0 &&
              fromOrig.masterRecipeID == rkrkrk.id && fromOrig.recipeOverlay == rkrkrk.overlay,
              "applyCurrentRecipeFromOriginal resets five base values and reapplies active v6 recipe")

        // 旧版 v5 配方取消时仍保持无损写回兼容行为。
        let legacyData = try! JSONEncoder().encode(rkrkrk)
        var legacyRow = try! JSONSerialization.jsonObject(with: legacyData) as! [String: Any]
        legacyRow["settingsVersion"] = 5
        legacyRow.removeValue(forKey: "opticalDiffusion")
        legacyRow.removeValue(forKey: "filmEmulsion")
        let legacyV5 = try! JSONDecoder().decode(MasterRecipe.self, from: JSONSerialization.data(withJSONObject: legacyRow))
        var v5Settings = RawSettings.default
        v5Settings.setExactEditingEffect(.vignetteAmount, to: -22)
        v5Settings.applyMasterRecipe(legacyV5)
        v5Settings.strength = 0.5
        coordinator.settings = v5Settings
        let expectedScaledCal = coordinator.settings.renderCalibrationSettings
        let expectedScaledSC = coordinator.settings.renderSelectiveColorSettings
        let expectedScaledOptics = coordinator.settings.renderFilmOpticsSettings
        let expectedScaledGrain = coordinator.settings.renderEffectSettings.grainAmount
        coordinator.selectEditorTool(.film)
        var detachToFilm = coordinator.workingSettings
        let resetCtx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: RawSettings.default.exposureMode,
                                               cameraTemperature: 5500, cameraTint: 0, analogAvailable: true)
        check(detachToFilm.clearMasterRecipe(context: resetCtx) == nil,
              "clearMasterRecipe succeeds for legacy v5 recipe at strength=0.5")
        detachToFilm.lutID = "builtin:provia"
        coordinator.workingSettings = detachToFilm
        coordinator.applyEditorDraft()
        check(coordinator.settings.masterRecipeID == nil &&
              coordinator.settings.lutID == "builtin:provia" &&
              coordinator.settings.calibrationSettings == expectedScaledCal &&
              coordinator.settings.selectiveColorSettings == expectedScaledSC &&
              coordinator.settings.filmOpticsSettings == expectedScaledOptics &&
              abs(coordinator.settings.effectSettings.grainAmount - expectedScaledGrain) < 1e-6 &&
              coordinator.settings.effectSettings.vignetteAmount == -22,
              "Detaching legacy v5 recipe at strength=0.5 inside .film draft preserves materialized calibration, selectiveColor, filmOptics, grain, and untouched vignette")
    }

    static func testProcessingVersionPickerAndRawDetailToggle() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-proc-v4-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        backend.isRawSource = true
        backend.isRasterSource = false
        backend.isX3fSource = false
        backend.rawSourceSupportsDetail = false
        coordinator.settings = RawSettings.default
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle && !coordinator.canToggleRawDetail,
              "Unsupported CFA (ProRAW / LinearRaw) hides and disables RAW detail toggle")
        coordinator.setRawDetail(false)
        check(coordinator.settings.rawDetail, "Hidden RAW detail toggle ignores setRawDetail(false)")
        backend.rawSourceSupportsDetail = true
        check(coordinator.settings.processing == .v5 && coordinator.settings.rawDetail,
              "Fresh RAW defaults to processing v5 with RAW detail on")
        coordinator.selectProcessingVersion(.v4)
        check(coordinator.showsProcessingVersionPicker && coordinator.canChangeProcessingVersion,
              "v4 RAW shows enabled processing version picker")
        check(coordinator.showsRawDetailToggle && coordinator.canToggleRawDetail,
              "v4 RAW shows enabled RAW detail toggle")

        coordinator.selectProcessingVersion(.v5)
        check(coordinator.settings.processing == .v5 && coordinator.showsRawDetailToggle && coordinator.canToggleRawDetail,
              "v5 RAW preserves enabled RAW detail toggle")
        coordinator.selectProcessingVersion(.v4)
        check(coordinator.settings.processing == .v4, "v5 -> v4 switch returns cleanly")

        backend.savedSettingsHistory.removeAll()
        backend.previewUpdates.removeAll()
        coordinator.setRawDetail(false)
        check(!coordinator.settings.rawDetail, "setRawDetail(false) turns RAW detail off")
        coordinator.handleSettingsChange(coordinator.settings)
        check(backend.savedSettingsHistory.last?.rawDetail == false &&
              backend.previewUpdates.last?.quality == .final &&
              backend.previewUpdates.last?.settings.rawDetail == false,
              "handleSettingsChange saves RAW detail off and requests final preview")

        coordinator.settings.aiDenoiseEnabled = true
        check(coordinator.showsRawDetailToggle && !coordinator.canToggleRawDetail,
              "AI denoise keeps RAW detail toggle visible but disabled")
        coordinator.setRawDetail(true)
        check(!coordinator.settings.rawDetail, "Disabled RAW detail toggle ignores setRawDetail(true)")
        coordinator.settings.aiDenoiseEnabled = false

        coordinator.selectEditorTool(.geometry)
        check(coordinator.isEditorDraftActive &&
              !coordinator.canChangeProcessingVersion &&
              !coordinator.canToggleRawDetail,
              "Active geometry draft disables processing version picker and RAW detail toggle")
        coordinator.selectProcessingVersion(.v3)
        coordinator.setRawDetail(true)
        check(coordinator.settings.processing == .v4 && !coordinator.settings.rawDetail,
              "Processing picker and RAW detail toggle ignore changes while draft is active")
        coordinator.cancelEditorDraft()

        backend.isBusy = true
        check(!coordinator.canChangeProcessingVersion && !coordinator.canToggleRawDetail,
              "Busy editor disables processing version picker and RAW detail toggle")
        coordinator.selectProcessingVersion(.v3)
        coordinator.setRawDetail(true)
        check(coordinator.settings.processing == .v4 && !coordinator.settings.rawDetail,
              "Processing picker and RAW detail toggle ignore changes while editor is busy")
        backend.isBusy = false

        backend.savedSettingsHistory.removeAll()
        backend.previewUpdates.removeAll()
        coordinator.selectProcessingVersion(.v3)
        check(coordinator.settings.processing == .v3 && coordinator.settings.rawDetail,
              "Switching v4+off to v3 resets rawDetail to on in the same mutation")
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle,
              "v3 keeps processing picker visible and hides RAW detail toggle")
        coordinator.handleSettingsChange(coordinator.settings)
        check(backend.savedSettingsHistory.last?.processing == .v3 &&
              backend.savedSettingsHistory.last?.rawDetail == true &&
              backend.previewUpdates.last?.quality == .final,
              "Switching to v3 saves v3+detail-on and requests final preview")

        coordinator.selectProcessingVersion(.legacy)
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle,
              "v1 hides RAW detail toggle")
        coordinator.selectProcessingVersion(.c5)
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle,
              "v2 hides RAW detail toggle")

        coordinator.selectProcessingVersion(.v4)
        coordinator.settings.hdr = HDRSettings()
        coordinator.settings.hdr?.mode = .hdr
        backend.isCameraRawHDR = false
        check(!coordinator.showsProcessingVersionPicker && !coordinator.canChangeProcessingVersion &&
              !coordinator.showsRawDetailToggle,
              "Non-Camera-RAW HDR editing hides processing version picker and RAW detail toggle")
        coordinator.selectProcessingVersion(.v3)
        check(coordinator.settings.processing == .v4, "Hidden picker during non-Camera-RAW HDR editing ignores changes")

        backend.isCameraRawHDR = true
        backend.rawSourceSupportsDetail = true
        check(coordinator.showsProcessingVersionPicker && coordinator.canChangeProcessingVersion &&
              coordinator.showsRawDetailToggle && coordinator.canToggleRawDetail,
              "Camera RAW HDR v4 shows enabled processing version picker and RAW detail toggle")
        coordinator.settings.hdrCameraAIEnabled = true
        check(coordinator.showsRawDetailToggle && !coordinator.canToggleRawDetail,
              "Camera RAW HDR AI denoise keeps RAW detail toggle visible but disabled")
        coordinator.settings.hdrCameraAIEnabled = false
        coordinator.selectProcessingVersion(.v3)
        check(coordinator.settings.processing == .v3 && coordinator.showsProcessingVersionPicker &&
              !coordinator.showsRawDetailToggle,
              "Camera RAW HDR v3 keeps processing picker visible and hides RAW detail toggle")
        coordinator.selectProcessingVersion(.v4)
        backend.isCameraRawHDR = false
        coordinator.settings.hdr = nil

        backend.isX3fSource = true
        coordinator.settings.x3fMode = .normal
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle,
              "Normal-mode X3F keeps version picker visible and hides RAW detail toggle")
        coordinator.setRawDetail(false)
        check(coordinator.settings.rawDetail, "Normal-mode X3F ignores setRawDetail(false)")
        coordinator.settings.x3fMode = .legacy
        check(coordinator.showsProcessingVersionPicker && !coordinator.showsRawDetailToggle,
              "Legacy-mode X3F keeps version picker visible and hides RAW detail toggle")
        coordinator.setRawDetail(false)
        check(coordinator.settings.rawDetail, "Legacy-mode X3F ignores setRawDetail(false)")
        backend.isX3fSource = false

        backend.isRawSource = false
        backend.isRasterSource = true
        check(coordinator.showsProcessingVersionPicker && coordinator.canChangeProcessingVersion &&
              !coordinator.showsRawDetailToggle && !coordinator.canToggleRawDetail &&
              !coordinator.showsCaptureSharpeningToolEntry && !coordinator.showsCameraInputProfileControls,
              "Raster SDR photo shows processing version picker while hiding RAW-only controls")
        coordinator.selectProcessingVersion(.v5)
        check(coordinator.settings.processing == .v5, "Raster photo switches cleanly to processing v5")
        coordinator.selectProcessingVersion(.v3)
        check(coordinator.settings.processing == .v3, "Raster photo switches cleanly to processing v3")
        coordinator.switchProcessingToV4ForCaptureSharpening()
        check(coordinator.settings.processing == .v3,
              "Raster photo ignores switchProcessingToV4ForCaptureSharpening even when version picker is visible")

        coordinator.settings.hdr = HDRSettings()
        coordinator.settings.hdr?.mode = .hdr
        backend.isCameraRawHDR = false
        check(!coordinator.showsProcessingVersionPicker && !coordinator.canChangeProcessingVersion,
              "Raster HDR editing hides processing version picker")
        backend.isCameraRawHDR = true
        check(!coordinator.showsProcessingVersionPicker && !coordinator.canChangeProcessingVersion,
              "Raster HDR hides processing version picker even if isCameraRawHDR flag is set")
        coordinator.selectProcessingVersion(.v5)
        check(coordinator.settings.processing == .v3, "Hidden picker during raster HDR editing ignores changes")
        backend.isCameraRawHDR = false
        coordinator.settings.hdr = nil

        backend.hasImage = false
        check(!coordinator.showsProcessingVersionPicker && !coordinator.canChangeProcessingVersion,
              "No open photo hides processing version picker")
        backend.hasImage = true
    }

    static func testEditedRasterProcessingV4ToV5PersistenceAndUndo() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-raster-v5-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        try? FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })
        backend.isRawSource = false
        backend.isRasterSource = true
        backend.isX3fSource = false
        backend.rawSourceSupportsDetail = false

        var v4 = RawSettings.default
        v4.processing = .v4
        v4.exposureMode = .sensor
        v4.exposure = 0.6
        v4.highlights = -0.25
        v4.shadows = 0.35
        v4.temperature = 7200
        v4.tint = 120
        coordinator.settings = v4

        let identity = PhotoIdentity(resourceIdentifier: "raster-v5-photo", contentIdentifier: "jpeg-bytes")
        let persistence = try! EditPersistence(directory: tempDir.appendingPathComponent("edits"))
        let initialRecord = try! persistence.readState(for: identity, isX3f: false)
        let session = IOSAdjustmentTransferSession(store: persistence)
        let seedOutcome = session.commitEdit(expected: initialRecord, state: PhotoEditState(settings: v4), displayName: "edited.jpg")
        check(seedOutcome.status == .applied, "Seeding edited v4 JPEG succeeds")
        let savedV4 = seedOutcome.saved!

        check(coordinator.showsProcessingVersionPicker && coordinator.canChangeProcessingVersion,
              "Edited v4 JPEG allows changing processing version")
        check(!DisplayV5RelativeWhiteBalance.usesRelativeSlider(settings: coordinator.settings, isRaw: false),
              "Edited v4 JPEG uses Kelvin WB scale before switching to v5")

        backend.savedSettingsHistory.removeAll()
        backend.previewUpdates.removeAll()
        coordinator.selectProcessingVersion(.v5)
        coordinator.handleSettingsChange(coordinator.settings)
        check(coordinator.settings.processing == .v5 &&
              coordinator.settings.exposure == 0.6 &&
              coordinator.settings.highlights == -0.25 &&
              coordinator.settings.shadows == 0.35 &&
              coordinator.settings.temperature == 7200 &&
              coordinator.settings.tint == 120,
              "Switching edited JPEG from v4 to v5 preserves all adjustment and WB storage values")
        check(backend.savedSettingsHistory.last?.processing == .v5 &&
              backend.previewUpdates.last?.quality == .final &&
              backend.previewUpdates.last?.settings.processing == .v5,
              "Switching raster photo to v5 saves and requests final preview with v5")
        check(DisplayV5RelativeWhiteBalance.usesRelativeSlider(settings: coordinator.settings, isRaw: false) &&
              DisplayV5RelativeWhiteBalance.clampedTint(coordinator.settings.tint) == 100,
              "Edited JPEG switches to v5 relative WB scale while clamping out-of-range tint only for display")
        let sessionJSON = CanonicalEditRecipe.processingSessionStateJSON(processingVersion: coordinator.settings.processing.version)
        check(sessionJSON.contains("\"version\":5"), "Canonical processing session JSON emits version 5 for raster")
        let transferPayload = try! IOSAdjustmentTransfer.capture(
            scope: .all,
            snapshot: PhotoEditState(settings: coordinator.settings),
            context: AdjustmentTransferContext(identifier: "edited.jpg", isRaw: false)
        )
        check(transferPayload.source.processingVersion == 5, "Copied payload from v5 raster records processing_version 5")

        let switchOutcome = session.commitEdit(expected: savedV4, state: PhotoEditState(settings: coordinator.settings), displayName: "edited.jpg")
        check(switchOutcome.status == .applied, "Committing v4 -> v5 raster switch creates one history step")

        let reopenedPersistence = try! EditPersistence(directory: tempDir.appendingPathComponent("edits"))
        let reopened = try! reopenedPersistence.readState(for: identity, isX3f: false).state!.settings
        check(reopened.processing == .v5 &&
              reopened.exposure == 0.6 &&
              reopened.temperature == 7200 &&
              reopened.tint == 120,
              "Reopening saved JPEG preserves v5 and all parameter values")

        let undoOutcomes = session.undoPhoto(identity)
        check(undoOutcomes.count == 1 && undoOutcomes[0].status == .applied, "One undo step reverts raster v4 -> v5 switch")
        let restored = undoOutcomes[0].saved!.state!.settings
        check(restored == v4, "Undo restores exact pre-switch v4 raster settings")
        let afterUndoOnDisk = try! EditPersistence(directory: tempDir.appendingPathComponent("edits")).readState(for: identity, isX3f: false).state!.settings
        check(afterUndoOnDisk == v4, "Persisted store after undo matches exact pre-switch v4 raster settings")

        coordinator.selectProcessingVersion(.v4)
        check(coordinator.settings == v4, "Switching back from v5 to v4 preserves all raster settings")
    }

    static func testCameraInputProfileControls() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-input-profile-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        backend.isRawSource = true
        backend.isRasterSource = false
        backend.isX3fSource = false
        backend.rawSourceSupportsDetail = true
        coordinator.settings = RawSettings.default
        check(coordinator.showsCameraInputProfileControls && coordinator.canEditCameraInputProfile,
              "v4 SDR RAW with supported CFA shows and enables camera input profile controls")

        let dcp = CameraInputProfileSettings(
            source: .dcpFile,
            sha256: String(repeating: "a", count: 64),
            profileName: "iOS Test DCP",
            uniqueCameraModel: "Sony ILCE-7M4",
            hueSatMap: true,
            lookTable: true,
            toneCurve: false
        )
        coordinator.applyCameraInputProfile(dcp)
        check(coordinator.settings.inputProfile == dcp, "applyCameraInputProfile sets inputProfile on settings")

        coordinator.setInputProfileHueSatMap(false)
        coordinator.setInputProfileLookTable(false)
        coordinator.setInputProfileToneCurve(true)
        check(coordinator.settings.inputProfile?.hueSatMap == false &&
              coordinator.settings.inputProfile?.lookTable == false &&
              coordinator.settings.inputProfile?.toneCurve == true,
              "inputProfile toggle mutations update sub-flags")

        coordinator.settings.exposure = 1.2
        let resetPrep = EditorAdjustmentRules.prepareReset(
            .all,
            snapshot: PhotoEditState(settings: coordinator.settings),
            context: .init(isRaw: true, defaultExposureMode: RawSettings.default.exposureMode, analogAvailable: true)
        )
        if case .candidate(let candidate, _) = resetPrep {
            check(candidate.settings.exposure == 0 && candidate.settings.inputProfile == coordinator.settings.inputProfile,
                  "Reset All preserves camera input profile identity")
        } else {
            check(false, "Reset All must produce candidate preserving camera input profile identity")
        }

        backend.isBusy = true
        check(coordinator.showsCameraInputProfileControls && !coordinator.canEditCameraInputProfile,
              "Busy editor keeps input profile controls visible but disabled")
        coordinator.selectEmbeddedMatrixInputProfile()
        check(coordinator.settings.inputProfile != nil, "Disabled input profile ignores selectEmbeddedMatrixInputProfile")
        backend.isBusy = false

        coordinator.selectEmbeddedMatrixInputProfile()
        check(coordinator.settings.inputProfile == nil, "selectEmbeddedMatrixInputProfile clears inputProfile")

        coordinator.applyCameraInputProfile(dcp)
        coordinator.selectProcessingVersion(.v3)
        check(coordinator.settings.inputProfile == nil && !coordinator.showsCameraInputProfileControls,
              "Switching v4 to v3 clears inputProfile and hides camera input profile controls")
        coordinator.selectProcessingVersion(.v4)

        coordinator.settings.hdr = HDRSettings()
        coordinator.settings.hdr?.mode = .hdr
        check(!coordinator.showsCameraInputProfileControls && !coordinator.canEditCameraInputProfile,
              "HDR editing hides camera input profile controls")
        coordinator.settings.hdr = nil

        backend.isX3fSource = true
        check(!coordinator.showsCameraInputProfileControls, "X3F hides camera input profile controls")
        backend.isX3fSource = false

        backend.rawSourceSupportsDetail = false
        check(!coordinator.showsCameraInputProfileControls, "Unsupported CFA hides camera input profile controls")
        backend.rawSourceSupportsDetail = true

        backend.isRawSource = false
        backend.isRasterSource = true
        check(!coordinator.showsCameraInputProfileControls, "Raster photo hides camera input profile controls")
        print("PASS: iOS EditorCoordinator camera input profile controls, visibility, locking, and lifecycle")
    }

    static func testInteractiveSliderSchedulingUsesZeroDelay() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-slider-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        coordinator.selectEditorTool(.adjustment(.exposure))
        coordinator.setSliderEditing(true)
        coordinator.workingSettings.exposure = 0.65
        coordinator.previewEditorDraft()
        check(backend.scheduledPreviewUpdates.last?.delay == 0 &&
              backend.scheduledPreviewUpdates.last?.quality == .interactive,
              "Draft slider drag schedules interactive preview with zero delay")

        var direct = coordinator.settings
        direct.exposure = 0.45
        coordinator.queueEditorSettingsChange(direct)
        check(backend.scheduledPreviewUpdates.last?.delay == 0 &&
              backend.scheduledPreviewUpdates.last?.quality == .interactive,
              "Direct slider drag schedules interactive preview with zero delay")

        coordinator.setSliderEditing(false)
        check(backend.previewUpdates.last?.quality == .final &&
              backend.previewUpdates.last?.includeHistogram == true,
              "Slider release triggers final preview with histogram")
    }

    static func testCaptureSharpeningV2ControlsAndLifecycle() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-cs-v2-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        backend.isRawSource = true
        backend.isRasterSource = false
        backend.isX3fSource = false
        backend.rawSourceSupportsDetail = true
        let autoDefault = CaptureSharpeningDefaults(enabled: true, radiusMode: .auto, fixedRadiusPx: 0.80).initialSettings
        backend.defaultCaptureSharpening = autoDefault
        var fresh = RawSettings.default
        fresh.captureSharpening = autoDefault
        coordinator.settings = fresh
        check(!coordinator.resetModified(.tool(.captureSharpening)),
              "Brand-new unedited RAW matching global Capture Sharpening default is not marked modified")
        check(coordinator.showsCaptureSharpeningToolEntry && coordinator.showsCaptureSharpeningControls && coordinator.canEditCaptureSharpening,
              "v4 Bayer/X-Trans RAW exposes editable Capture Sharpening v2")

        coordinator.showingProcessingContext = true
        coordinator.jumpToCaptureSharpeningTool()
        check(!coordinator.showingProcessingContext &&
              coordinator.selectedGroup == .detail &&
              coordinator.currentEditorTool == .captureSharpening &&
              coordinator.isEditorDraftActive,
              "jumpToCaptureSharpeningTool dismisses processing sheet and opens Detail -> Capture Sharpening draft")
        check(coordinator.canEditCaptureSharpening,
              "Capture Sharpening controls remain editable inside the Capture Sharpening tool draft")

        backend.setCaptureSharpeningMaskPreview(true, settings: coordinator.workingSettings)
        coordinator.updateCaptureSharpening { cs in
            cs.radiusMode = .manual
            cs.radius = 1.15
            cs.thresholdMode = .manual
            cs.threshold = 35
            cs.iterations = 5
            cs.antiRinging = false
            cs.cornerBoost = 0.20
        }
        check(coordinator.workingSettings.captureSharpening.radius == 1.15 &&
              coordinator.workingSettings.captureSharpening.threshold == 35 &&
              coordinator.workingSettings.captureSharpening.iterations == 5 &&
              !coordinator.workingSettings.captureSharpening.antiRinging &&
              abs(coordinator.workingSettings.captureSharpening.cornerBoost - 0.20) < 1e-6,
              "updateCaptureSharpening mutates draft CaptureSharpeningSettings cleanly")
        check(backend.captureSharpeningMaskSetCalls.last?.active == true &&
              backend.captureSharpeningMaskSetCalls.last?.settings.captureSharpening.radius == 1.15,
              "Updating Capture Sharpening refreshes active mask preview")

        coordinator.updateCanvasZoom(scale: 0.35, fitScale: 0.35)
        check(coordinator.isBelowActualSizeForCaptureSharpening,
              "Fit zoom below 100% activates 1:1 zoom suggestion banner")
        coordinator.zoomToActualSizeForCaptureSharpening()
        check(abs(coordinator.photoViewport.relativeScale - (1.0 / 0.35)) < 1e-4,
              "zoomToActualSizeForCaptureSharpening sets viewport relativeScale to 1:1 actual pixels")
        coordinator.updateCanvasZoom(scale: 1.0, fitScale: 0.35)
        check(!coordinator.isBelowActualSizeForCaptureSharpening,
              "1:1 zoom hides zoom suggestion banner")

        let clearsBeforeExit = backend.clearCaptureSharpeningMaskCount
        coordinator.cancelEditorDraft()
        check(!backend.captureSharpeningMaskPreviewActive &&
              backend.clearCaptureSharpeningMaskCount > clearsBeforeExit,
              "Leaving Capture Sharpening tool auto-clears mask preview")

        coordinator.selectProcessingVersion(.v3)
        check(coordinator.showsCaptureSharpeningToolEntry && !coordinator.showsCaptureSharpeningControls && !coordinator.canEditCaptureSharpening,
              "v3 Bayer RAW keeps tool entry visible for v4 upgrade banner while hiding v4 controls")
        coordinator.selectEditorTool(.captureSharpening)
        coordinator.switchProcessingToV4ForCaptureSharpening()
        check(coordinator.settings.processing == .v4 &&
              coordinator.currentEditorTool == .captureSharpening &&
              coordinator.showsCaptureSharpeningControls &&
              coordinator.canEditCaptureSharpening,
              "switchProcessingToV4ForCaptureSharpening upgrades to v4 and keeps Capture Sharpening active")
        coordinator.cancelEditorDraft()

        coordinator.settings.aiDenoiseEnabled = true
        check(coordinator.showsCaptureSharpeningControls && !coordinator.canEditCaptureSharpening,
              "Active AI denoise disables Capture Sharpening controls")
        coordinator.settings.aiDenoiseEnabled = false

        coordinator.settings.hdr = HDRSettings()
        coordinator.settings.hdr?.mode = .hdr
        backend.isCameraRawHDR = true
        coordinator.selectEditorTool(.captureSharpening)
        coordinator.normalizeHDRNavigation(isHDREditing: true)
        check(coordinator.currentEditorTool == .captureSharpening && coordinator.canEditCaptureSharpening,
              "Camera RAW HDR v4 preserves and allows Capture Sharpening navigation")
        coordinator.cancelEditorDraft()

        backend.isCameraRawHDR = false
        check(!coordinator.showsCaptureSharpeningToolEntry && !coordinator.showsCaptureSharpeningControls &&
              !coordinator.resetModified(.tool(.captureSharpening)),
              "Non-Camera-RAW HDR hides Capture Sharpening and excludes it from HDR modification/reset")
        coordinator.settings.hdr = nil

        backend.isX3fSource = true
        check(!coordinator.showsCaptureSharpeningToolEntry && !coordinator.resetModified(.tool(.captureSharpening)),
              "X3F hides Capture Sharpening and excludes it from modification/reset")
        backend.isX3fSource = false

        backend.rawSourceSupportsDetail = false
        check(!coordinator.showsCaptureSharpeningToolEntry, "Unsupported CFA hides Capture Sharpening")
        backend.rawSourceSupportsDetail = true

        backend.isRawSource = false
        backend.isRasterSource = true
        check(!coordinator.showsCaptureSharpeningToolEntry, "Raster source hides Capture Sharpening")

        backend.isRawSource = true
        backend.isRasterSource = false
        backend.setCaptureSharpeningMaskPreview(true, settings: coordinator.settings)
        coordinator.resetForNewSource()
        check(!backend.captureSharpeningMaskPreviewActive && coordinator.canvasState.canvasZoomScale == 0,
              "Photo switch clears Capture Sharpening mask preview and cached canvas zoom")
        print("PASS: iOS EditorCoordinator Capture Sharpening v2 controls, zoom, jump, HDR, and lifecycle")
    }

    static func testNeutralComparisonSettingsMatchesAutoCaptureSharpeningBaseline() {
        let autoDefault = CaptureSharpeningDefaults.factoryDefault.initialSettings
        var freshAuto = RawSettings.default
        freshAuto.captureSharpening = autoDefault
        let autoNeutral = RawEditorViewModel.neutralComparisonSettings(for: freshAuto, baseline: autoDefault)
        check(autoNeutral == freshAuto && autoNeutral.captureSharpening == autoDefault,
              "iOS neutralComparisonSettings with Auto baseline matches newly opened RAW so Stage-2 neutral dedup fires")

        var editedCS = freshAuto
        editedCS.captureSharpening.radiusMode = .manual
        editedCS.captureSharpening.radius = 1.25
        let editedNeutral = RawEditorViewModel.neutralComparisonSettings(for: editedCS, baseline: autoDefault)
        check(editedNeutral != editedCS && editedNeutral.captureSharpening == autoDefault,
              "iOS neutralComparisonSettings keeps Auto baseline when Capture Sharpening is manually edited")

        let legacyFallback = RawEditorViewModel.neutralComparisonSettings(for: freshAuto)
        check(legacyFallback.captureSharpening == .v4LegacyDefault && legacyFallback != freshAuto,
              "iOS neutralComparisonSettings defaults baseline to v4LegacyDefault rather than copying Auto")

        var legacyPreview = RawSettings.default
        legacyPreview.exposureMode = .preview
        let legacyPreviewNeutral = RawEditorViewModel.neutralComparisonSettings(for: legacyPreview)
        check(legacyPreviewNeutral.exposureMode == .preview && legacyPreviewNeutral == legacyPreview,
              "iOS neutralComparisonSettings follows legacy preview baseline so unmodified old edits deduplicate")

        var sceneEdit = RawSettings.default
        sceneEdit.exposureMode = .scene
        check(RawEditorViewModel.neutralComparisonSettings(for: sceneEdit).exposureMode == .previewDisplay,
              "iOS neutralComparisonSettings keeps preview_display baseline for scene edits")

        var sensorEdit = RawSettings.default
        sensorEdit.exposureMode = .sensor
        check(RawEditorViewModel.neutralComparisonSettings(for: sensorEdit).exposureMode == .previewDisplay,
              "iOS neutralComparisonSettings keeps preview_display baseline for sensor edits")
        print("PASS: iOS neutralComparisonSettings aligns with Auto Capture Sharpening baseline")
    }

    static func testToneCurveLegacySingleStepUndoParametricTargetAndPhotoSwitch() {
        let backend = MockCoordinatorBackend()
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-curve-\(UUID().uuidString)")
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: tempDir) })

        // 1. 旧 S 曲线照片在草稿中首次改动换算为 5 个控制点并清零旧 S 曲线：一步撤销同时恢复原 S 曲线数值与 legacy 模式
        coordinator.settings.toneCurve = 0.40
        coordinator.settings.curveSettings = ToneCurveSettings()
        coordinator.selectEditorTool(.adjustment(.toneCurve))
        check(abs(AdjustmentKind.toneCurve.value(from: coordinator.workingSettings) - 40.0) < 1e-9 &&
              coordinator.workingSettings.editingCurveSettings.mode == .legacy,
              "Tone curve draft opens with legacy S-curve intact before any edit")

        let converted5 = ToneCurveShape.fromLegacySCurve(percent: 40.0, isHDR: false)
        let moved5 = converted5.moving(index: 1, x: 0.25, y: converted5.points[1].y + 0.06)
        coordinator.setSliderEditing(true)
        AdjustmentKind.toneCurve.setValue(0, in: &coordinator.workingSettings)
        coordinator.workingSettings.editingCurveSettings = coordinator.workingSettings.editingCurveSettings.replacing(.rgb, with: moved5)
        coordinator.setSliderEditing(false)

        check(coordinator.workingSettings.toneCurve == 0 &&
              coordinator.workingSettings.editingCurveSettings.mode == .custom &&
              coordinator.workingSettings.editingCurveSettings.points.count == 5 &&
              coordinator.canUndoEditorDraft,
              "Interactive legacy S-curve conversion writes 5-point custom curve and clears scalar S-curve")

        coordinator.undoEditorDraft()
        check(abs(coordinator.workingSettings.toneCurve - 0.40) < 1e-9 &&
              coordinator.workingSettings.editingCurveSettings.mode == .legacy &&
              coordinator.workingSettings.editingCurveSettings.points.isEmpty &&
              !coordinator.canUndoEditorDraft,
              "Single undo step restores both legacy S-curve scalar and mode == .legacy")

        // 2. 目标工具在旧 S 曲线上拖动后再拖回起点 (delta = 0)，保持 5 点换算状态不退回直线；一步撤销回原样
        coordinator.curveTargetEnabled = true
        coordinator.curveTargetChannel = .rgb
        coordinator.curveTargetParametric = false
        check(coordinator.curveTargetActive, "curveTargetActive is true in point curve mode")

        let rev = HSLTargetRevision(source: 1, request: 1)
        let yAtNode1 = ToneCurveShape.evaluateSDRLegacySCurve(at: 0.25, percent: 40.0)
        let sampleNode1 = HSLTargetSample(
            revision: rev, availability: .nearGray,
            rgb: [yAtNode1, yAtNode1, yAtNode1], weights: [Double](repeating: 0, count: 8), preview: false
        )
        let sdrSamples = (0...256).map { i -> ToneCurvePoint in
            let x = Double(i) / 256.0
            return ToneCurvePoint(x: x, y: ToneCurveShape.evaluateSDRLegacySCurve(at: x, percent: 40.0))
        }
        let tok = coordinator.curveTargetInteraction.begin(
            before: coordinator.workingSettings.editingCurveSettings,
            channel: .rgb,
            revision: rev,
            sampledCurve: sdrSamples,
            legacyPercent: 40.0
        )
        if let accepted = coordinator.curveTargetInteraction.accept(sampleNode1, token: tok, currentRevision: rev) {
            coordinator.setSliderEditing(true)
            coordinator.curveTargetHistoryActive = true
            var u0 = coordinator.workingSettings
            if coordinator.curveTargetInteraction.activeConvertedLegacy { AdjustmentKind.toneCurve.setValue(0, in: &u0) }
            u0.editingCurveSettings = accepted
            coordinator.workingSettings = u0
        }
        if let moved = coordinator.curveTargetInteraction.move(delta: 24.0) {
            var u1 = coordinator.workingSettings
            if coordinator.curveTargetInteraction.activeConvertedLegacy { AdjustmentKind.toneCurve.setValue(0, in: &u1) }
            u1.editingCurveSettings = moved
            coordinator.workingSettings = u1
        }
        if let backToOrigin = coordinator.curveTargetInteraction.move(delta: 0.0) {
            var u2 = coordinator.workingSettings
            if coordinator.curveTargetInteraction.activeConvertedLegacy { AdjustmentKind.toneCurve.setValue(0, in: &u2) }
            u2.editingCurveSettings = backToOrigin
            coordinator.workingSettings = u2
        }
        coordinator.curveTargetInteraction.end()
        coordinator.curveTargetHistoryActive = false
        coordinator.setSliderEditing(false)

        check(coordinator.workingSettings.toneCurve == 0 &&
              coordinator.workingSettings.editingCurveSettings.mode == .custom &&
              coordinator.workingSettings.editingCurveSettings.points == converted5.points,
              "Target tool dragged back to origin preserves 5-point converted S-curve instead of collapsing to straight line")
        coordinator.undoEditorDraft()
        check(abs(coordinator.workingSettings.toneCurve - 0.40) < 1e-9 &&
              coordinator.workingSettings.editingCurveSettings.mode == .legacy &&
              !coordinator.canUndoEditorDraft,
              "Single undo after target-tool return-to-origin restores original legacy S-curve")

        // 3. 切到参数曲线时不关闭目标工具，目标工具可调节对应明暗段；换照片遵循既有生命周期
        coordinator.curveTargetParametric = true
        check(coordinator.curveTargetEnabled && coordinator.curveTargetActive,
              "Switching to parametric curve keeps curveTargetEnabled and curveTargetActive enabled")
        let pTok = coordinator.curveTargetInteraction.begin(
            before: coordinator.workingSettings.editingCurveSettings,
            channel: .rgb,
            revision: rev,
            sampledCurve: sdrSamples,
            isParametric: true
        )
        let darkSample = HSLTargetSample(
            revision: rev, availability: .nearGray,
            rgb: [0.35, 0.35, 0.35], weights: [Double](repeating: 0, count: 8), preview: false
        )
        check(coordinator.curveTargetInteraction.accept(darkSample, token: pTok, currentRevision: rev) != nil &&
              coordinator.curveTargetInteraction.selectedParametricBand == .darks,
              "Parametric target tool selects darks band for mid-dark luminance sample")
        if let paramMoved = coordinator.curveTargetInteraction.move(delta: -36.0) {
            check(abs(paramMoved.parametric.darks - (-18.0)) < 1e-9,
                  "Parametric target tool drag adjusts darks band by delta * 0.5")
        }
        coordinator.resetForNewSource()
        check(!coordinator.toolWorkspaceOpen && !coordinator.curveTargetInteraction.isWaiting &&
              coordinator.curveTargetPoint == nil,
              "resetForNewSource cleans up curve target interaction state cleanly on photo switch")
        print("PASS: iOS Tone Curve legacy 1-step undo, return-to-origin target latch, parametric target, and photo switch")
    }
}
