import RawLabKit
import Foundation

extension RawEditorViewModel {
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

    func snapshotRendition(for settings: RawSettings? = nil) -> EditSnapshotRendition {
        (settings ?? currentPreviewSettings).isHDREditing ? .hdr : .sdr
    }

    func canCreateEditSnapshot(settings: RawSettings) -> Bool {
        hasImage &&
            sourceIdentity != nil &&
            !isBusy &&
            !hasAdjustmentDraft &&
            isLookAvailable(for: settings)
    }

    var canApplyEditSnapshot: Bool {
        hasImage &&
            sourceIdentity != nil &&
            !isBusy &&
            !isLookLibraryBusy &&
            !hasAdjustmentDraft
    }

    func reloadEditSnapshots(isHDREditing: Bool? = nil) {
        guard let identity = sourceIdentity else {
            editSnapshots = []
            quarantinedEditSnapshots = []
            snapshotLoadError = nil
            return
        }
        let rendition: EditSnapshotRendition = (isHDREditing ?? currentPreviewSettings.isHDREditing) ? .hdr : .sdr
        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return }
            let list = try store.listSnapshots(for: identity, rendition: rendition)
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
    func createEditSnapshot(name: String, settings: RawSettings) -> EditSnapshotEntry? {
        guard canCreateEditSnapshot(settings: settings), let identity = sourceIdentity else {
            return nil
        }
        if adjustmentInteraction != nil {
            guard endAdjustmentInteraction(settings: settings) else { return nil }
        }
        guard saveCurrentSettings(settings) else { return nil }

        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return nil }
            let rendition: EditSnapshotRendition = settings.isHDREditing ? .hdr : .sdr
            let captured = currentEditState(settings: settings)
            let payloadData = try EditSnapshotEntry.encodeCanonicalPayload(captured, rendition: rendition)
            let created = try store.createSnapshot(
                for: identity,
                rendition: rendition,
                name: name,
                schemaVersion: 23,
                payloadData: payloadData
            )
            snapshotActionError = nil
            reloadEditSnapshots(isHDREditing: settings.isHDREditing)
            setEditNotice(.saved)
            return created
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return nil
        }
    }

    @discardableResult
    func renameEditSnapshot(_ snapshot: EditSnapshotEntry, to newName: String, isHDREditing: Bool? = nil) -> EditSnapshotEntry? {
        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return nil }
            let updated = try store.renameSnapshot(id: snapshot.snapshotID, newName: newName)
            if case .snapshot(let refID, _) = referenceSource, refID == updated.snapshotID {
                referenceSource = .snapshot(id: refID, name: updated.name)
            }
            snapshotActionError = nil
            reloadEditSnapshots(isHDREditing: isHDREditing ?? (snapshot.rendition == .hdr))
            return updated
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return nil
        }
    }

    @discardableResult
    func deleteEditSnapshot(_ snapshot: EditSnapshotEntry, isHDREditing: Bool? = nil) -> Bool {
        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return false }
            let deleted = try store.deleteSnapshot(id: snapshot.snapshotID)
            if case .snapshot(let refID, _) = referenceSource, refID == snapshot.snapshotID {
                clearReferenceView(evictCache: true)
            }
            snapshotActionError = nil
            reloadEditSnapshots(isHDREditing: isHDREditing ?? (snapshot.rendition == .hdr))
            return deleted
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return false
        }
    }

    @discardableResult
    func deleteQuarantinedEditSnapshot(_ snapshot: QuarantinedEditSnapshot, isHDREditing: Bool? = nil) -> Bool {
        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return false }
            let deleted = try store.deleteSnapshot(id: snapshot.snapshotID)
            snapshotActionError = nil
            reloadEditSnapshots(isHDREditing: isHDREditing)
            return deleted
        } catch {
            snapshotActionError = snapshotErrorMessage(error)
            return false
        }
    }

    @discardableResult
    func applyEditSnapshot(_ snapshot: EditSnapshotEntry, settings: RawSettings) -> Bool {
        guard canApplyEditSnapshot, let identity = sourceIdentity else {
            return false
        }
        if adjustmentInteraction != nil {
            guard endAdjustmentInteraction(settings: settings) else { return false }
        }
        guard saveCurrentSettings(settings) else { return false }

        let activeRendition: EditSnapshotRendition = settings.isHDREditing ? .hdr : .sdr
        guard snapshot.rendition == activeRendition else {
            snapshotActionError = L10n.text("快照与当前编辑模式（SDR/HDR）不匹配。")
            return false
        }

        do {
            if editPersistence == nil {
                editPersistence = try openEditPersistence()
            }
            guard let store = editPersistence else { return false }
            if adjustmentSession == nil {
                adjustmentSession = IOSAdjustmentTransferSession(store: store)
            }
            guard let session = adjustmentSession else { return false }

            if loadedEditRecord?.identity != identity {
                loadedEditRecord = try store.readState(for: identity, isX3f: sourceIsX3f)
            }
            guard let expected = loadedEditRecord, expected.identity == identity else {
                throw AdjustmentCommitError.photoChanged
            }

            var targetState = try snapshot.decodeState(flavor: .ios)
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
                // Dormant HDR preservation (G5): SDR snapshot apply never clobbers dormant HDR settings.
                let dormantHDR = expected.state?.settings.hdr ?? settings.hdr
                targetState.settings.hdr = dormantHDR
                if targetState.settings.hdr != nil {
                    targetState.settings.hdr?.mode = .sdr
                }
            }

            let sourceSnapshot = editorEditSource
            let outcome = session.applySnapshotOperation(
                expected: expected,
                state: targetState,
                displayName: snapshot.name,
                isCurrent: { [weak self] in
                    guard let self else { return false }
                    return self.editorEditSource == sourceSnapshot && self.adjustmentTargetIsCurrent(identity.key)
                },
                validateSource: adjustmentSourceValidator
            )
            guard outcome.status == .applied || outcome.status == .unchanged else {
                throw outcome.error ?? AdjustmentCommitError.expired
            }

            acceptAdjustmentOutcomes([outcome])
            snapshotActionError = nil
            if outcome.status == .applied {
                setEditNotice(.saved)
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
