import RawLabKit
import AppKit
import Foundation

extension EditorModel {
    var editSnapshots: [EditSnapshotEntry] {
        get { documentState.editSnapshots }
        set { documentState.editSnapshots = newValue }
    }

    var quarantinedEditSnapshots: [QuarantinedEditSnapshot] {
        get { documentState.quarantinedEditSnapshots }
        set { documentState.quarantinedEditSnapshots = newValue }
    }

    var snapshotLoadError: String? {
        get { documentState.snapshotLoadError }
        set { documentState.snapshotLoadError = newValue }
    }

    var snapshotActionError: String? {
        get { documentState.snapshotActionError }
        set { documentState.snapshotActionError = newValue }
    }

    var snapshotRendition: EditSnapshotRendition {
        settings.isHDREditing ? .hdr : .sdr
    }

    var canCreateEditSnapshot: Bool {
        file != nil && !exporting && !importing && !aiState.isRunning &&
            geometryDraft == nil && !missingFilm && !missingMasterRecipe
    }

    var canApplyEditSnapshot: Bool {
        file != nil && !exporting && !importing && !aiState.isRunning &&
            !lookLibraryBusy && !geometryDraftDeparturePending
    }

    func canonicalSnapshotPhotoKey(_ url: URL) -> String {
        url.resolvingSymlinksInPath().standardizedFileURL.path
    }

    func reloadEditSnapshots() {
        guard let file else {
            editSnapshots = []
            quarantinedEditSnapshots = []
            snapshotLoadError = nil
            return
        }
        do {
            if editStore == nil {
                editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
            }
            guard let store = editStore else { return }
            let list = try store.listSnapshots(for: canonicalSnapshotPhotoKey(file), rendition: snapshotRendition)
            editSnapshots = list.snapshots
            quarantinedEditSnapshots = list.quarantined
            snapshotLoadError = nil

            if case .snapshot(let refID, let refName) = referenceSource {
                if let matched = list.snapshots.first(where: { $0.snapshotID == refID }) {
                    if matched.name != refName {
                        referenceSource = .snapshot(id: refID, name: matched.name)
                    }
                } else {
                    clearReferenceView(evictCache: true)
                }
            }
        } catch {
            editSnapshots = []
            quarantinedEditSnapshots = []
            snapshotLoadError = snapshotErrorMessage(error)
        }
    }

    @discardableResult
    func createEditSnapshot(name: String) -> EditSnapshotEntry? {
        guard canCreateEditSnapshot, let file, ParameterValueField.resolvePendingInputs() else {
            return nil
        }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { return nil }

        do {
            if editStore == nil {
                editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
            }
            guard let store = editStore else { return nil }
            let rendition = snapshotRendition
            let captured = editState(settings: settings)
            let payloadData = try EditSnapshotEntry.encodeCanonicalPayload(captured, rendition: rendition)
            let created = try store.createSnapshot(
                for: canonicalSnapshotPhotoKey(file),
                rendition: rendition,
                name: name,
                schemaVersion: EditSnapshotEntry.recommendedSchemaVersion(for: captured, rendition: rendition, defaultVersion: 23),
                payloadData: payloadData
            )
            snapshotActionError = nil
            reloadEditSnapshots()
            saveStatusKey = "已保存调色快照"
            clearSaveStatusLater()
            return created
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return nil
        }
    }

    @discardableResult
    func renameEditSnapshot(_ snapshot: EditSnapshotEntry, to newName: String) -> EditSnapshotEntry? {
        do {
            if editStore == nil {
                editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
            }
            guard let store = editStore else { return nil }
            let updated = try store.renameSnapshot(id: snapshot.snapshotID, newName: newName)
            if case .snapshot(let refID, _) = referenceSource, refID == updated.snapshotID {
                referenceSource = .snapshot(id: refID, name: updated.name)
            }
            snapshotActionError = nil
            reloadEditSnapshots()
            return updated
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return nil
        }
    }

    @discardableResult
    func deleteEditSnapshot(_ snapshot: EditSnapshotEntry) -> Bool {
        do {
            if editStore == nil {
                editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
            }
            guard let store = editStore else { return false }
            let deleted = try store.deleteSnapshot(id: snapshot.snapshotID)
            if case .snapshot(let refID, _) = referenceSource, refID == snapshot.snapshotID {
                clearReferenceView(evictCache: true)
            }
            snapshotActionError = nil
            reloadEditSnapshots()
            return deleted
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return false
        }
    }

    @discardableResult
    func deleteQuarantinedEditSnapshot(_ snapshot: QuarantinedEditSnapshot) -> Bool {
        do {
            if editStore == nil {
                editStore = try MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics)
            }
            guard let store = editStore else { return false }
            let deleted = try store.deleteSnapshot(id: snapshot.snapshotID)
            snapshotActionError = nil
            reloadEditSnapshots()
            return deleted
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return false
        }
    }

    @discardableResult
    func applyEditSnapshot(_ snapshot: EditSnapshotEntry) -> Bool {
        guard canApplyEditSnapshot, file != nil, ParameterValueField.resolvePendingInputs() else {
            return false
        }
        if scheduler.interacting { setInteracting(false) }
        guard saveEdits() else { return false }
        if geometryDraft != nil {
            requestLeavingGeometryDraft { [weak self] in
                _ = self?.performApplyEditSnapshot(snapshot)
            }
            return true
        }
        return performApplyEditSnapshot(snapshot)
    }

    @discardableResult
    private func performApplyEditSnapshot(_ snapshot: EditSnapshotEntry) -> Bool {
        guard let file, geometryDraft == nil, !exporting, !importing, !aiState.isRunning else {
            return false
        }
        guard snapshot.rendition == snapshotRendition else {
            snapshotActionError = L10n.text("快照与当前编辑模式（SDR/HDR）不匹配。")
            return false
        }
        do {
            let session = try requireAdjustmentSession()
            guard let store = editStore else { return false }
            let canonicalPath = canonicalSnapshotPhotoKey(file)
            if committedEdit?.identity.path != canonicalPath {
                committedEdit = try store.readState(for: file)
            }
            guard let expected = committedEdit, try OriginalFileIdentity(file) == expected.identity else {
                throw AdjustmentCommitError.photoChanged
            }

            var targetState = try snapshot.decodeState(flavor: .mac)
                .withUpdatedAt(Date(timeIntervalSince1970: 0))

            if snapshot.rendition == .hdr {
                guard sourceIsHDR || sourceSupportsCameraHDR else {
                    throw HDRSettings.ModeError.unsupportedSource
                }
                if let raw = rawHDRSource {
                    try raw.validateEditDecodeVersion(targetState.settings.proRAWDecodeVersion)
                } else if targetState.settings.proRAWDecodeVersion != nil {
                    throw HDRSettings.ModeError.invalidSettings
                }
            } else {
                let dormantHDR = expected.state?.settings.hdr ?? settings.hdr
                targetState.settings.hdr = dormantHDR
                if sourceUsesSDRFallback {
                    targetState.settings.hdr?.mode = .sdr
                }
            }

            if !RenderEngine.isRasterInput(file) && !targetState.settings.isHDREditing {
                if targetState.settings.asShotWhiteBalance == nil {
                    targetState.settings.resolveWhiteBalance(settings.asShotWhiteBalance)
                }
                targetState.settings.resolveRawNoiseReductionSupport(settings.supportsRawNoiseReduction)
            }

            let outcome = session.applySnapshotOperation(
                expected: expected,
                state: targetState,
                displayName: snapshot.name
            )
            guard outcome.status == .applied || outcome.status == .unchanged else {
                throw outcome.error ?? AdjustmentCommitError.expired
            }

            acceptAdjustmentOutcomes([outcome], replacedWholeState: true)
            pendingExternalReload = nil
            deferredExternalReloadAccept = false
            snapshotActionError = nil
            if outcome.status == .applied {
                invalidateEditedThumbnail(for: file)
                saveStatusKey = "已应用调色快照"
                clearSaveStatusLater()
            }
            return true
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return false
        }
    }

    func snapshotErrorMessage(_ error: Error) -> String {
        if let snapshotError = error as? EditSnapshotError {
            return snapshotError.localizedDescription
        }
        if error is AdjustmentTransferError || error is AdjustmentCommitError {
            return adjustmentErrorMessage(error)
        }
        return error.localizedDescription
    }
}
