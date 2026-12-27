import Foundation
import RawLabKit

extension PinejayLibraryController {

    // MARK: - 点开照片、拉取最新编辑、previous 与松鸦冲突快照

    func openPhoto(_ item: PinejayPhotoItem, in model: EditorModel) {
        openPhoto(
            item,
            in: model,
            preserveViewport: nil,
            preserveFullResolution: false,
            previousOrientation: nil,
            burstTargetPosition: nil
        )
    }

    func prepareForegroundOpen(in model: EditorModel, photoID: Int?) {
        attach(to: model)
        // 原则三：先落盘输入框与未保存修改、等异步提交进队列，再冲刷防抖，确保本机新改不会丢失
        if let prev = model.activeRemotePhoto {
            _ = ParameterValueField.resolvePendingInputs()
            _ = model.saveEdits()
            syncCoordinator.flushDebounce(for: prev.libraryID, fingerprint: prev.fingerprint)
        }
        cancelActiveDownload()
        cancelPrefetch(exceptPhotoID: photoID)
        cancelBatchPreparation()
        renderUploader.yieldToForeground()
        openError = nil
    }

    func openPhoto(
        _ item: PinejayPhotoItem,
        in model: EditorModel,
        preserveViewport: PhotoViewport?,
        preserveFullResolution: Bool,
        previousOrientation: PinejayPhotoOrientation?,
        burstTargetPosition: Int?
    ) {
        guard !model.exporting, !model.isAgentTakeoverLocked else { return }
        prepareForegroundOpen(in: model, photoID: item.id)
        if category == .todo { todo.opened.insert(item.id) } else { todo.opened.remove(item.id) }

        if !item.available {
            openError = PinejayAPIError.folderOffline.localizedDescription
            return
        }
        let libraryID = connection.libraryID
        guard !libraryID.isEmpty else {
            openError = PinejayAPIError.unauthorized.localizedDescription
            return
        }
        let token = UUID()
        activeOpenToken = token
        if let preserveViewport {
            burstZoom.steppingAnchorPosition = burstTargetPosition
            burstZoom.pendingPreservation = PinejayBurstViewportPreservation(
                openToken: token,
                libraryID: libraryID,
                photoID: item.id,
                cacheURL: nil,
                viewport: preserveViewport,
                fullResolution: preserveFullResolution,
                previousOrientation: previousOrientation
            )
        }
        activeOpenTask = Task { @MainActor [weak self, weak model] in
            guard let self, let model else { return }
            await self.performOpenPhoto(item, token: token, libraryID: libraryID, in: model)
        }
    }

    func performOpenPhoto(
        _ item: PinejayPhotoItem,
        token: UUID,
        libraryID: String,
        in model: EditorModel
    ) async {
        do {
            let detail = try await fetchDetailCached(photoID: item.id)
            guard activeOpenToken == token, !Task.isCancelled else { return }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let targetFile = detail.preferredFile() else { throw PinejayAPIError.noSupportedFile }

            let knownFP = (targetFile.fingerprint?.trimmingCharacters(in: .whitespacesAndNewlines)).flatMap {
                $0.isEmpty ? nil : $0.lowercased()
            }
            let isAlreadyCached: Bool
            if let knownFP {
                isAlreadyCached = (await originalCache.cachedURLIfPresent(
                    libraryID: libraryID,
                    fingerprint: knownFP,
                    fileName: targetFile.name
                )) != nil
            } else {
                isAlreadyCached = false
            }
            if !isAlreadyCached {
                downloading = PinejayDownloadProgress(photoID: item.id, fileName: targetFile.name, receivedBytes: 0, totalBytes: targetFile.size)
            }

            let cached = try await originalCache.ensureCached(
                libraryID: libraryID, file: targetFile, client: client, isPrefetch: false,
                onProgress: { [weak self] received, total in
                    Task { @MainActor [weak self] in
                        guard let self, self.activeOpenToken == token else { return }
                        self.downloading = PinejayDownloadProgress(photoID: item.id, fileName: targetFile.name, receivedBytes: received, totalBytes: total)
                    }
                }
            )
            guard activeOpenToken == token, !Task.isCancelled else { return }
            downloading = nil

            autoRecipePrompt = nil
            let (readOnlyReason, prevPrompt, shouldFlushOutbox) = await prepareLocalEditsBeforeOpen(
                libraryID: libraryID, item: item, file: targetFile, cached: cached, in: model
            )
            guard activeOpenToken == token, !Task.isCancelled else { return }

            pendingPreviousPrompt = prevPrompt
            model.remoteReadOnlyReason = readOnlyReason
            if let readOnlyReason {
                noticeBanner = PinejaySyncNoticeBanner(fingerprint: cached.fingerprint, kind: .readOnlyUnsupported, message: readOnlyReason)
            } else if noticeBanner?.fingerprint != cached.fingerprint {
                noticeBanner = nil
            }
            remoteSnapshots = []

            let activePhoto = ActivePinejayPhoto(
                libraryID: libraryID, photoID: item.id, fileID: targetFile.id, fileName: targetFile.name,
                fileKind: targetFile.kind, fileSize: targetFile.size, fingerprint: cached.fingerprint,
                downloadURL: targetFile.downloadURL, cacheURL: cached.url
            )
            recordCachedDisplayName(targetFile.name, for: cached.url)
            pathRegistry.register(url: cached.url, libraryID: libraryID, fingerprint: cached.fingerprint, photoID: item.id)
            pathRegistry.setActive(libraryID: libraryID, fingerprint: cached.fingerprint, photoID: item.id)
            await originalCache.setActive(libraryID: libraryID, fingerprint: cached.fingerprint)
            let nextGeometry = (try? model.editStore?.readState(for: cached.url).state)?.settings.geometrySettings
            recordOpenedDetailForBurst(detail, libraryID: libraryID)
            armBurstViewportPreservationIfMatching(
                token: token,
                libraryID: libraryID,
                item: item,
                cachedURL: cached.url,
                geometry: nextGeometry,
                model: model
            )
            let revisionBefore = model.sourceRevision
            model.openPinejayPhoto(activePhoto)
            if model.sourceRevision == revisionBefore && !model.importing {
                burstZoom.armedPreservation = nil
                burstZoom.transitionSnapshot = nil
            }
            await refreshCacheStats()
            if shouldFlushOutbox {
                Task { await self.syncCoordinator.uploadOutboxEntry(libraryID: libraryID, fingerprint: cached.fingerprint) }
            }
            renderUploader.enqueueIfOutdated(libraryID: libraryID, fingerprint: cached.fingerprint, detail: detail)
            refreshSyncFooter()
            scheduleAdjacentPrefetch(aroundPhotoID: item.id)
        } catch is CancellationError {
            if activeOpenToken == token {
                downloading = nil
                burstZoom.clearPreservation()
            }
        } catch {
            detailCache.removeValue(forKey: item.id)
            if activeOpenToken == token {
                downloading = nil
                burstZoom.clearPreservation()
                openError = error.localizedDescription
            }
        }
    }

    private func prepareLocalEditsBeforeOpen(
        libraryID: String,
        item: PinejayPhotoItem,
        file: PinejayPhotoFile,
        cached: PinejayCachedOriginal,
        in model: EditorModel
    ) async -> (readOnlyReason: String?, previousPrompt: PinejayPendingPreviousPrompt?, shouldFlushOutbox: Bool) {
        await syncLocalEditsWithRemote(
            libraryID: libraryID,
            item: item,
            file: file,
            cached: cached,
            in: model,
            offerInteractivePrompts: true
        )
    }

    func syncLocalEditsWithRemote(
        libraryID: String,
        item: PinejayPhotoItem,
        file: PinejayPhotoFile,
        cached: PinejayCachedOriginal,
        in model: EditorModel,
        offerInteractivePrompts: Bool
    ) async -> (readOnlyReason: String?, previousPrompt: PinejayPendingPreviousPrompt?, shouldFlushOutbox: Bool) {
        let fp = cached.fingerprint
        // 原则三：先等所有在途异步落盘完成并投递通知进入 outbox，再取松鸦版本，取回后再复核队列
        _ = model.editStore?.flushPendingCommits()
        var remoteResp: PinejayFileEditResponse?
        var fetchError: Error = PinejayAPIError.unauthorized
        if connection.isConnected && connection.libraryID == libraryID {
            do { remoteResp = try await client.fetchFileEdit(fileID: file.id, expectedLibraryID: libraryID) } catch { fetchError = error }
        }
        // 批量改时用户看不到每张的样子；读不到松鸦上最新的编辑就改，会把别处修好的盖掉，这张先跳过
        if remoteResp == nil, !offerInteractivePrompts {
            return (fetchError.localizedDescription, nil, false)
        }
        _ = model.editStore?.flushPendingCommits()
        let hasOutbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) != nil

        if let remoteResp {
            let (knownEpoch, _) = syncStore.syncCursor(for: libraryID)
            let remoteRec = remoteResp.asRemoteRecord(resolvedFingerprint: fp)
            if let knownEpoch, knownEpoch != remoteResp.epoch {
                Task { await self.syncCoordinator.pullChanges(libraryID: libraryID) }
            } else {
                syncStore.recordRemoteEdit(libraryID: libraryID, record: remoteRec)
                syncRevision &+= 1
            }

            if hasOutbox {
                if let editStore = model.editStore {
                    pathRegistry.withSuppressedNotifications(for: cached.url) {
                        _ = syncStore.reconnectLocalEditIfNeeded(libraryID: libraryID, fingerprint: fp, cacheURL: cached.url, editStore: editStore)
                    }
                }
                return (syncStore.readOnlyReason(libraryID: libraryID, fingerprint: fp), nil, true)
            }

            if remoteResp.version > 0 {
                if remoteResp.cleared {
                    syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: nil)
                    writeSuppressedEdit(nil, to: cached.url, in: model)
                    syncStore.recordAppliedBase(
                        libraryID: libraryID,
                        fingerprint: fp,
                        version: remoteResp.version,
                        epoch: remoteResp.epoch,
                        stateJSON: nil,
                        unknownSlicesJSON: nil
                    )
                    return (nil, nil, false)
                }
                if let stateJSON = remoteResp.stateJSON {
                    switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: remoteResp.unknownSlicesJSON) {
                    case .decoded(let state):
                        syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: nil)
                        writeSuppressedEdit(state, to: cached.url, in: model)
                        syncStore.recordAppliedBase(
                            libraryID: libraryID,
                            fingerprint: fp,
                            version: remoteResp.version,
                            epoch: remoteResp.epoch,
                            stateJSON: stateJSON,
                            unknownSlicesJSON: remoteResp.unknownSlicesJSON
                        )
                        return (nil, nil, false)
                    case .unsupportedReadOnly(let reason):
                        // 原则四：只读打开绝不清空本机 edits.db 记录，并按 (libraryID, fp) 持久化只读标记
                        syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: reason)
                        return (reason, nil, false)
                    }
                }
            } else if offerInteractivePrompts, !remoteResp.cleared, let prev = remoteResp.previous {
                syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: nil)
                syncStore.recordAppliedBase(
                    libraryID: libraryID,
                    fingerprint: fp,
                    version: 0,
                    epoch: remoteResp.epoch,
                    stateJSON: nil,
                    unknownSlicesJSON: nil
                )
                let prompt = PinejayPendingPreviousPrompt(
                    libraryID: libraryID, photoID: item.id, fileID: file.id, fileName: file.name,
                    fingerprint: fp, epoch: remoteResp.epoch, previous: prev
                )
                return (nil, prompt, false)
            }
            syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: nil)
            syncStore.recordAppliedBase(
                libraryID: libraryID,
                fingerprint: fp,
                version: remoteResp.version,
                epoch: remoteResp.epoch,
                stateJSON: nil,
                unknownSlicesJSON: remoteResp.cleared ? nil : remoteResp.unknownSlicesJSON
            )
            if offerInteractivePrompts {
                offerAutoRecipe(remoteResp, libraryID: libraryID, fingerprint: fp, cacheURL: cached.url, in: model)
            }
            return (nil, nil, false)
        }

        // 离线回退：使用本机 syncStore 保存的最后一份编辑（outbox 优先，其次 remoteEdits）
        if let ro = syncStore.readOnlyReason(libraryID: libraryID, fingerprint: fp) {
            return (ro, nil, false)
        }
        if let snap = syncStore.localSnapshotForReopen(libraryID: libraryID, fingerprint: fp) {
            if snap.cleared {
                writeSuppressedEdit(nil, to: cached.url, in: model)
            } else if let stateJSON = snap.stateJSON {
                switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: snap.unknownSlicesJSON) {
                case .decoded(let state):
                    writeSuppressedEdit(state, to: cached.url, in: model)
                case .unsupportedReadOnly(let reason):
                    syncStore.setReadOnly(libraryID: libraryID, fingerprint: fp, reason: reason)
                    return (reason, nil, false)
                }
            }
        }
        return (nil, nil, hasOutbox)
    }

    func writeSuppressedEdit(_ state: PhotoEditState?, to cacheURL: URL, in model: EditorModel) {
        guard let editStore = model.editStore else { return }
        pathRegistry.withSuppressedNotifications(for: cacheURL) {
            if let state {
                try? editStore.save(cacheURL, state: state)
            } else {
                _ = try? editStore.resetToUnmodified(cacheURL)
            }
        }
    }

    func applyIncomingRemoteEditIfOpen(
        libraryID: String,
        fingerprint: String,
        record: PinejayRemoteEditRecord
    ) {
        guard let model = attachedModel,
              let active = model.activeRemotePhoto,
              active.libraryID == libraryID,
              active.fingerprint == fingerprint.lowercased(),
              let cacheURL = model.file,
              let editStore = model.editStore else {
            return
        }
        // 不打断正在拖动的滑块、未保存草稿或尚未落盘的异步提交，且绝不推进 appliedBase
        guard !model.hasUnsavedManualDraft, !model.hasPendingEditCommits else { return }
        autoRecipePrompt = nil

        if record.cleared || record.stateJSON == nil {
            syncStore.setReadOnly(libraryID: libraryID, fingerprint: fingerprint, reason: nil)
            model.remoteReadOnlyReason = nil
            writeSuppressedEdit(nil, to: cacheURL, in: model)
            if let diskRecord = try? editStore.readState(for: cacheURL) {
                model.applyRemoteSyncedRecord(diskRecord)
            }
            syncStore.recordAppliedBase(
                libraryID: libraryID,
                fingerprint: fingerprint,
                version: record.version,
                epoch: record.epoch,
                stateJSON: nil,
                unknownSlicesJSON: nil
            )
            return
        }
        guard let stateJSON = record.stateJSON else { return }
        switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: record.unknownSlicesJSON) {
        case .decoded(let state):
            syncStore.setReadOnly(libraryID: libraryID, fingerprint: fingerprint, reason: nil)
            model.remoteReadOnlyReason = nil
            writeSuppressedEdit(state, to: cacheURL, in: model)
            if let diskRecord = try? editStore.readState(for: cacheURL) {
                model.applyRemoteSyncedRecord(diskRecord)
            }
            syncStore.recordAppliedBase(
                libraryID: libraryID,
                fingerprint: fingerprint,
                version: record.version,
                epoch: record.epoch,
                stateJSON: stateJSON,
                unknownSlicesJSON: record.unknownSlicesJSON
            )
        case .unsupportedReadOnly(let reason):
            syncStore.setReadOnly(libraryID: libraryID, fingerprint: fingerprint, reason: reason)
            model.remoteReadOnlyReason = reason
            noticeBanner = PinejaySyncNoticeBanner(fingerprint: fingerprint, kind: .readOnlyUnsupported, message: reason)
        }
    }

    // MARK: - previous 操作与松鸦冲突快照（全部走原则一统一写回队列）

    func acceptPendingPreviousEdit(in model: EditorModel) async {
        guard let prompt = pendingPreviousPrompt,
              let active = model.activeRemotePhoto,
              active.fingerprint == prompt.fingerprint,
              active.libraryID == prompt.libraryID,
              active.libraryID == connection.libraryID,
              !syncStore.isReadOnly(libraryID: prompt.libraryID, fingerprint: prompt.fingerprint),
              let cacheURL = model.file,
              let editStore = model.editStore else { return }

        switch PinejayEditCodec.decodeStateJSON(prompt.previous.stateJSON, unknownSlicesJSON: prompt.previous.unknownSlicesJSON) {
        case .unsupportedReadOnly(let reason):
            syncStore.setReadOnly(libraryID: prompt.libraryID, fingerprint: prompt.fingerprint, reason: reason)
            model.remoteReadOnlyReason = reason
            noticeBanner = PinejaySyncNoticeBanner(fingerprint: prompt.fingerprint, kind: .readOnlyUnsupported, message: reason)
            pendingPreviousPrompt = nil
            return
        case .decoded(let state):
            pendingPreviousPrompt = nil
            _ = ParameterValueField.resolvePendingInputs()
            writeSuppressedEdit(state, to: cacheURL, in: model)
            if let diskRecord = try? editStore.readState(for: cacheURL) {
                model.applyRemoteSyncedRecord(diskRecord)
            }
            await syncCoordinator.enqueueAndUploadImmediate(
                libraryID: prompt.libraryID,
                fingerprint: prompt.fingerprint,
                op: .put,
                stateJSON: prompt.previous.stateJSON,
                unknownSlicesJSON: prompt.previous.unknownSlicesJSON,
                summary: prompt.previous.summary,
                photoID: prompt.photoID,
                overrideBaseVersion: 0,
                overrideBaseEpoch: prompt.epoch
            )
        }
    }

    func dismissPendingPreviousEdit() async {
        guard let prompt = pendingPreviousPrompt,
              prompt.libraryID == connection.libraryID,
              !syncStore.isReadOnly(libraryID: prompt.libraryID, fingerprint: prompt.fingerprint) else { return }
        pendingPreviousPrompt = nil
        await syncCoordinator.enqueueAndUploadImmediate(
            libraryID: prompt.libraryID,
            fingerprint: prompt.fingerprint,
            op: .delete,
            stateJSON: nil,
            unknownSlicesJSON: nil,
            summary: nil,
            photoID: prompt.photoID,
            overrideBaseVersion: 0,
            overrideBaseEpoch: prompt.epoch
        )
    }

    func reloadRemoteSnapshots(for model: EditorModel) async {
        guard connection.isConnected,
              let active = model.activeRemotePhoto,
              active.libraryID == connection.libraryID else {
            remoteSnapshots = []
            remoteSnapshotsError = nil
            return
        }
        loadingRemoteSnapshots = true
        remoteSnapshotsError = nil
        do {
            remoteSnapshots = try await syncCoordinator.listRemoteSnapshots(
                libraryID: active.libraryID,
                fingerprint: active.fingerprint
            )
            loadingRemoteSnapshots = false
        } catch {
            loadingRemoteSnapshots = false
            remoteSnapshotsError = error.localizedDescription
        }
    }

    @discardableResult
    func restoreRemoteSnapshot(_ meta: PinejayRemoteSnapshotMeta, in model: EditorModel) async -> Bool {
        guard !restoringRemoteSnapshot,
              connection.isConnected,
              let active = model.activeRemotePhoto,
              active.libraryID == connection.libraryID,
              !syncStore.isReadOnly(libraryID: active.libraryID, fingerprint: active.fingerprint),
              model.remoteReadOnlyReason == nil,
              model.geometryDraft == nil,
              let cacheURL = model.file,
              let editStore = model.editStore else { return false }

        guard ParameterValueField.resolvePendingInputs() else { return false }
        guard model.saveEdits() else { return false }

        restoringRemoteSnapshot = true
        defer { restoringRemoteSnapshot = false }
        do {
            let detail = try await syncCoordinator.fetchRemoteSnapshot(
                libraryID: active.libraryID,
                fingerprint: active.fingerprint,
                snapshotID: meta.id
            )
            // 拉取返回后严格核对画布仍停在同一张照片且无未保存草稿，防止切图/拖滑块串改
            guard let currentActive = model.activeRemotePhoto,
                  currentActive.fingerprint == active.fingerprint,
                  currentActive.libraryID == active.libraryID,
                  currentActive.libraryID == connection.libraryID,
                  model.file == cacheURL,
                  !model.hasUnsavedManualDraft,
                  !model.hasPendingEditCommits,
                  !syncStore.isReadOnly(libraryID: active.libraryID, fingerprint: active.fingerprint) else {
                return false
            }
            switch PinejayEditCodec.decodeStateJSON(detail.stateJSON, unknownSlicesJSON: detail.unknownSlicesJSON) {
            case .unsupportedReadOnly(let reason):
                syncStore.setReadOnly(libraryID: active.libraryID, fingerprint: active.fingerprint, reason: reason)
                model.remoteReadOnlyReason = reason
                noticeBanner = PinejaySyncNoticeBanner(fingerprint: active.fingerprint, kind: .readOnlyUnsupported, message: reason)
                return false
            case .decoded(let state):
                writeSuppressedEdit(state, to: cacheURL, in: model)
                if let diskRecord = try? editStore.readState(for: cacheURL) {
                    model.applyRemoteSyncedRecord(diskRecord)
                }
                let summary = detail.summary ?? PinejayEditCodec.extractSummary(from: state, lookDisplayName: resolveLookDisplayName(for: state))
                await syncCoordinator.enqueueAndUploadImmediate(
                    libraryID: active.libraryID,
                    fingerprint: active.fingerprint,
                    op: .put,
                    stateJSON: detail.stateJSON,
                    unknownSlicesJSON: detail.unknownSlicesJSON,
                    summary: summary,
                    photoID: active.photoID
                )
                return true
            }
        } catch {
            remoteSnapshotsError = error.localizedDescription
            return false
        }
    }

    // MARK: - 取消、翻页、预取

    func cancelActiveDownload() {
        activeOpenToken = UUID()
        activeOpenTask?.cancel()
        activeOpenTask = nil
        downloading = nil
        burstZoom.clearPreservation()
    }

    func cancelPrefetch(exceptPhotoID keepPhotoID: Int? = nil) {
        if let keepPhotoID, prefetchingPhotoID == keepPhotoID { return }
        prefetchTask?.cancel()
        prefetchTask = nil
        prefetchingPhotoID = nil
    }

    @discardableResult
    func stepPhoto(
        delta: Int,
        in model: EditorModel,
        viewport: PhotoViewport? = nil,
        actualToFitRatio: CGFloat = 1
    ) -> Bool {
        guard delta != 0,
              !model.exporting,
              !model.importing,
              !model.isAgentTakeoverLocked,
              model.geometryDraft == nil,
              let currentID = model.activeRemotePhoto?.photoID else { return false }
        if let viewport, isBurstZoomLocked(for: model, viewport: viewport, actualToFitRatio: actualToFitRatio) {
            return stepBurstPhoto(delta: delta, in: model, viewport: viewport, actualToFitRatio: actualToFitRatio)
        }
        guard let idx = listAnchorIndex(for: currentID) else { return false }
        let targetIdx = idx + delta
        guard photos.indices.contains(targetIdx) else { return false }
        loadMorePhotosIfNeeded(currentIndex: targetIdx)
        openPhoto(photos[targetIdx], in: model)
        return true
    }

    func scheduleAdjacentPrefetch(aroundPhotoID photoID: Int) {
        cancelPrefetch()
        let libraryID = connection.libraryID
        guard !libraryID.isEmpty else { return }
        let neighbors = preferredPrefetchNeighbors(aroundPhotoID: photoID, libraryID: libraryID)
        guard !neighbors.isEmpty else { return }

        prefetchTask = Task(priority: .background) { [weak self] in
            try? await Task.sleep(nanoseconds: 350_000_000)
            guard !Task.isCancelled, let self else { return }
            for neighbor in neighbors {
                guard !Task.isCancelled else { return }
                if await self.originalCache.isForegroundBusy() { return }
                await MainActor.run { self.prefetchingPhotoID = neighbor.id }
                do {
                    let detail = try await self.fetchDetailCached(photoID: neighbor.id)
                    guard !Task.isCancelled, detail.available, let file = detail.preferredFile() else { continue }
                    _ = try await self.originalCache.ensureCached(libraryID: libraryID, file: file, client: self.client, isPrefetch: true)
                } catch {}
            }
            await MainActor.run { self.prefetchingPhotoID = nil }
            await self.refreshCacheStats()
        }
    }
}
