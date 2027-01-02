import Foundation
import PhotosUI
import RawLabKit
import SwiftUI

extension EditorCoordinator {

    func openBatchSelection() {
        cancelAutoAdjust()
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

    func continueCollectionNavigationWithoutFetch() {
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
        cancelAutoAdjust()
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
        cancelAutoAdjust()
        guard closeEditorDraftCleanly() else { return }
        singleExportFormat = format
        exportLongEdge = nil
        exportOutputSharpening = .off
        showingExportSize = true
    }

    func requestEditorImport(file: Bool, recent: RecentPhoto? = nil) {
        guard !editorBusy else { return }
        cancelAutoAdjust()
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
        cancelAutoAdjust()
        exitMaskLayerIsolation(reschedule: true)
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

    func presentPrivacy() {
        showingPrivacy = true
    }

    func presentAbout() {
        showingAbout = true
    }

    func presentUnreadableLooks() {
        showingUnreadableLooks = true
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
    var exportJpegQuality: Int {
        get { exportState.exportJpegQuality }
        set { exportState.exportJpegQuality = newValue }
    }
    var exportSizeEstimateState: JpegSizeEstimateState {
        get { exportState.exportSizeEstimateState }
        set { exportState.exportSizeEstimateState = newValue }
    }
    var exportIncludeLocation: Bool {
        get { exportState.exportIncludeLocation }
        set { exportState.exportIncludeLocation = newValue }
    }
    var exportIncludeSerialNumbers: Bool {
        get { exportState.exportIncludeSerialNumbers }
        set { exportState.exportIncludeSerialNumbers = newValue }
    }
    var singleExportFormat: BatchOutputFormat {
        get { exportState.singleExportFormat }
        set { exportState.singleExportFormat = newValue }
    }

    func clearFocusPointCache() {
        focusPointGeneration &+= 1
        focusPointInfo = nil
        focusPointSourceRevision = nil
        focusPointLoading = false
    }

    func clearExportSizeEstimate() {
        exportState.exportSizeEstimateTask?.cancel()
        exportState.exportSizeEstimateTask = nil
        exportState.exportSizeEstimateGeneration = UUID()
        exportState.exportSizeEstimateState = .idle
        exportState.exportSizeEstimateCache.removeAll()
    }
}
