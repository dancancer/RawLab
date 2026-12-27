import Foundation
import RawLabKit

extension PinejayRedoOldController {

    /// 用于在渲染与写回松鸦前后检测本机是否又产生了新修改，避免盖掉用户改动。
    struct LocalMutationSnapshot {
        let outboxGeneration: UInt64?
        let isOpen: Bool
        let editRevision: UUID?
    }

    // MARK: - 第三步：整批重修（复用 PinejayBatchJobRunner，正在打开的那张放最后）

    @discardableResult
    func startBatch() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在导出“%@”，请等它完成或停止后再使用老照片重修。", conflictTitle)
            return false
        }
        guard canStartBatch else { return false }
        cancelTrial()
        releaseTrialProtection()
        trialEngineBox.reset()

        undoOutcome = nil
        step = .batch
        let ordered = orderMovingActiveOpenPhotoLast(selectedCatalogItems)
        items = ordered.map { item in
            var copy = item
            copy.status = .waiting
            return copy
        }
        let newBatch = PinejayRedoOldBatchRecord(
            batchID: UUID(),
            libraryID: jobLibraryID,
            createdAt: Date().timeIntervalSince1970,
            strength: strength,
            entries: []
        )
        // 上一批的记录还在盘上，等这一批写进第一张才替换；内存里先放下，
        // 否则这一批全失败时，“撤销这一批”和重试都会动到上一批
        lastBatchRecord = nil
        return launchBatchWorker(indicesToRun: Array(items.indices), batchRecord: newBatch)
    }

    @discardableResult
    func retryFailed() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在导出“%@”，请等它完成或停止后再使用老照片重修。", conflictTitle)
            return false
        }
        guard !isRunning else { return false }
        let failedIndices = items.indices.filter {
            if case .failed = items[$0].status { return true }
            return false
        }
        guard !failedIndices.isEmpty else { return false }
        for idx in failedIndices { items[idx].status = .waiting }
        let ordered = orderIndicesMovingActiveOpenPhotoLast(failedIndices)
        let batch = activeOrNewBatchRecord()
        return launchBatchWorker(indicesToRun: ordered, batchRecord: batch)
    }

    @discardableResult
    func resumeRemaining() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在导出“%@”，请等它完成或停止后再使用老照片重修。", conflictTitle)
            return false
        }
        guard !isRunning else { return false }
        guard connection.isConnected, connection.libraryID == jobLibraryID else {
            runner.setPhase(.pausedAuthRequired(
                reason: L10n.text("请先重新登录原来的松鸦图库后再继续。"),
                canResume: false
            ))
            return false
        }
        let remaining = items.indices.filter { idx in
            switch items[idx].status {
            case .waiting, .notDone: return true
            default: return false
            }
        }
        guard !remaining.isEmpty else {
            runner.setPhase(.completed)
            return false
        }
        for idx in remaining { items[idx].status = .waiting }
        let ordered = orderIndicesMovingActiveOpenPhotoLast(remaining)
        let batch = activeOrNewBatchRecord()
        return launchBatchWorker(indicesToRun: ordered, batchRecord: batch)
    }

    func stopBatch() {
        runner.stop()
    }

    private func activeOrNewBatchRecord() -> PinejayRedoOldBatchRecord {
        if let existing = lastBatchRecord, existing.libraryID == jobLibraryID {
            return existing
        }
        return PinejayRedoOldBatchRecord(
            batchID: UUID(),
            libraryID: jobLibraryID,
            createdAt: Date().timeIntervalSince1970,
            strength: strength,
            entries: []
        )
    }

    private func orderMovingActiveOpenPhotoLast(_ list: [PinejayRedoOldItem]) -> [PinejayRedoOldItem] {
        guard let activePhotoID = model?.activeRemotePhoto?.photoID,
              let idx = list.firstIndex(where: { $0.id == activePhotoID }) else {
            return list
        }
        var copy = list
        let openItem = copy.remove(at: idx)
        copy.append(openItem)
        return copy
    }

    private func orderIndicesMovingActiveOpenPhotoLast(_ indices: [Int]) -> [Int] {
        guard let activePhotoID = model?.activeRemotePhoto?.photoID,
              let pos = indices.firstIndex(where: { items[$0].id == activePhotoID }) else {
            return indices
        }
        var copy = indices
        let openIdx = copy.remove(at: pos)
        copy.append(openIdx)
        return copy
    }

    private func launchBatchWorker(indicesToRun: [Int], batchRecord: PinejayRedoOldBatchRecord) -> Bool {
        if let blocker = aiReadinessBlocker {
            for idx in indicesToRun {
                items[idx].status = .failed(reason: blocker)
            }
            runner.setPhase(.completed)
            return false
        }
        try? FileManager.default.createDirectory(at: temporaryDirectory, withIntermediateDirectories: true)
        removeLeftoverTempRenders()

        let lib = jobLibraryID
        let frozenStrength = strength
        var mutableBatch = batchRecord

        return runner.launchLoop(
            libraryID: lib,
            indices: indicesToRun,
            extraDiskCheckDirectories: [temporaryDirectory],
            diskFullReason: PinejayBatchJobError.diskFull.localizedDescription,
            isItemCompletedWork: { [weak self] idx in
                guard let self, idx < self.items.count else { return false }
                return self.items[idx].status.isCompletedWork
            },
            markWaiting: { [weak self] idx in
                guard let self, idx < self.items.count else { return }
                self.items[idx].status = .waiting
            },
            markRemainingNotDone: { [weak self] remaining in
                self?.markRemainingNotDone(remaining)
            },
            processItem: { [weak self] idx, nextPhotoID in
                guard let self else { return .stoppedByUser }
                return await self.processOneBatchItem(
                    at: idx,
                    nextPhotoID: nextPhotoID,
                    strength: frozenStrength,
                    libraryID: lib,
                    batch: &mutableBatch
                )
            },
            photoIDForIndex: { [weak self] idx in
                self?.items[idx].id ?? 0
            },
            shouldDefer: { [weak self] idx in
                guard let self, idx < self.items.count else { return false }
                return self.model?.activeRemotePhoto?.photoID == self.items[idx].id
            }
        )
    }

    private func processOneBatchItem(
        at idx: Int,
        nextPhotoID: Int?,
        strength: Double,
        libraryID: String,
        batch: inout PinejayRedoOldBatchRecord
    ) async -> PinejayBatchItemFlow {
        let photo = items[idx].photo
        items[idx].status = .downloading(received: 0, total: 0)
        var protectedFingerprint: String?
        defer {
            if let fp = protectedFingerprint {
                runner.releaseOriginalProtection(libraryID: libraryID, fingerprint: fp)
            }
        }

        do {
            let detail = try await runner.fetchDetailCached(photoID: photo.id, libraryID: libraryID)
            if runner.stopRequested { return .stoppedByUser }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let rawFile = detail.preferredRawFile() else { throw PinejayBatchJobError.notRawForAI }
            items[idx].fileName = rawFile.name
            items[idx].iso = detail.camera?.iso
            items[idx].cameraName = detail.camera?.name

            let cached = try await runner.downloadProtectedOriginal(
                file: rawFile,
                libraryID: libraryID,
                nextPhotoID: nextPhotoID,
                nextFileSelector: { $0.preferredRawFile() ?? $0.preferredFile() },
                onProgress: { [weak self] received, total in
                    Task { @MainActor [weak self] in
                        guard let self, idx < self.items.count, self.items[idx].id == photo.id else { return }
                        if case .downloading = self.items[idx].status {
                            self.items[idx].status = .downloading(received: received, total: total)
                        }
                    }
                }
            )
            protectedFingerprint = cached.fingerprint
            if runner.stopRequested { return .stoppedByUser }

            let notice = try await renderSaveAndUpload(
                photoID: photo.id,
                file: rawFile,
                cached: cached,
                strength: strength,
                libraryID: libraryID,
                itemIndex: idx,
                batch: &batch
            )
            items[idx].status = .succeeded(notice: notice)
            return .continued
        } catch {
            return runner.classifyItemError(
                error,
                libraryID: libraryID,
                onItemFailed: { [weak self] reason in
                    self?.items[idx].status = .failed(reason: reason)
                },
                onItemNotDone: { [weak self] in
                    self?.items[idx].status = .notDone
                }
            )
        }
    }

    private func renderSaveAndUpload(
        photoID: Int,
        file: PinejayPhotoFile,
        cached: PinejayCachedOriginal,
        strength: Double,
        libraryID: String,
        itemIndex: Int,
        batch: inout PinejayRedoOldBatchRecord
    ) async throws -> String? {
        guard let model, let store = model.editStore else {
            throw RenderError.failed(L10n.text("编辑环境尚未就绪。"))
        }

        // 渲染途中用户可能打开或修改了同一张照片；检测到本机状态变化就重取最新编辑重算，绝不拿旧版覆盖
        for _ in 0..<2 {
            if isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: cached.fingerprint) {
                await runner.waitUntilEditorQuiet()
                if runner.stopRequested || runner.authLostRequested { throw CancellationError() }
                _ = ParameterValueField.resolvePendingInputs()
                _ = model.saveEdits()
                _ = model.editStore?.flushPendingCommits()
            }

            let resolved = try await runner.resolveLatestEdit(
                libraryID: libraryID,
                file: file,
                fingerprint: cached.fingerprint
            )
            if runner.stopRequested { throw CancellationError() }

            // 拍下解析编辑这一刻的本机状态（无论此刻是否开着）
            let snapshotBeforeRender = captureMutationSnapshot(libraryID: libraryID, fingerprint: cached.fingerprint)
            // 向松鸦取编辑的途中用户又改了：手上这份已经旧了，重新取
            guard snapshotBeforeRender.outboxGeneration == resolved.outboxGeneration else { continue }

            let updatedState = try buildDenoiseState(
                existing: resolved.state,
                originalURL: cached.url,
                strength: strength
            )
            let encodedStateJSON = try PinejayEditCodec.encodeStateJSON(
                updatedState,
                preservingUnknownFrom: resolved.rawStateJSON
            )
            let lookDisplay = resolveLookDisplayName(for: updatedState)
            let summary = PinejayEditCodec.extractSummary(from: updatedState, lookDisplayName: lookDisplay)

            let full = connection.sendsFullSizeRender
            let tempURL = temporaryDirectory.appendingPathComponent(".rawlab-redo-\(UUID().uuidString).jpg")
            defer { try? FileManager.default.removeItem(at: tempURL) }

            let op = batchRenderOperation
            let request = PinejayRenderRequest(
                original: cached.url,
                state: updatedState,
                store: store,
                films: model.films,
                gpuMode: model.desiredEngineGPUMode,
                longEdge: full ? nil : PinejayRenderJob.previewLongEdge,
                output: tempURL,
                usesDefaultSettings: false,
                exportFormat: .jpeg,
                jpegQuality: PinejayRenderJob.jpegQuality,
                exportColorSpace: .sRGB,
                outputSharpening: .off,
                includeLocation: true,
                includeSerialNumbers: false,
                adaptiveJPEG: false,
                stageOutput: false
            )

            _ = try await runner.runRenderWithYield(
                checkDiskDirectory: temporaryDirectory,
                beforeAttempt: { [weak self] in
                    self?.items[itemIndex].status = .rendering
                    try? FileManager.default.removeItem(at: tempURL)
                },
                execute: { token in
                    try op(request, token)
                },
                cleanupOnFailure: {
                    try? FileManager.default.removeItem(at: tempURL)
                }
            )

            // 渲染完、写编辑前重新核对本机状态（待发队列、是否中途打开、editRevision、草稿和未落盘提交）
            if hasLocalMutation(
                since: snapshotBeforeRender,
                libraryID: libraryID,
                fingerprint: cached.fingerprint,
                treatNewlyOpenedWithoutChangesAsChanged: true
            ) {
                continue
            }

            // 拍下写编辑前的状态，用于检测 putEdit 等网络期间用户是否又改了
            let snapshotBeforePut = captureMutationSnapshot(libraryID: libraryID, fingerprint: cached.fingerprint)

            // 渲染成功了，带版本号写编辑进松鸦（超时丢回包重试 409 按内容语义判等，不误报冲突）
            items[itemIndex].status = .saving
            let savedRecord = try await putEditIdempotent(
                fingerprint: cached.fingerprint,
                expectedVersion: resolved.baseVersion,
                expectedEpoch: resolved.baseEpoch,
                stateJSON: encodedStateJSON,
                unknownSlicesJSON: resolved.unknownSlicesJSON,
                summary: summary,
                libraryID: libraryID
            )

            // putEdit 成功后立刻落盘撤销记录，避免后续上传大成片中途退出导致无法撤销
            recordUndoEntryImmediately(
                photoID: photoID, file: file, fingerprint: cached.fingerprint,
                resolved: resolved, savedRecord: savedRecord, batch: &batch
            )

            // 若 putEdit 等网络时用户又改了，只记远端版本和基线，不盖本机 edits.db 与编辑器
            let changedDuringPut = hasLocalMutation(
                since: snapshotBeforePut,
                libraryID: libraryID,
                fingerprint: cached.fingerprint,
                treatNewlyOpenedWithoutChangesAsChanged: false
            )
            applySavedBatchEditLocally(
                libraryID: libraryID, photoID: photoID, fingerprint: cached.fingerprint,
                cacheURL: cached.url, updatedState: updatedState, resolved: resolved,
                savedRecord: savedRecord, preserveLocalModifications: changedDuringPut
            )

            let notice = await uploadRenderedFile(
                tempURL: tempURL, fingerprint: cached.fingerprint,
                version: savedRecord.version, full: full, libraryID: libraryID
            )
            onPhotoUpdated(photoID, cached.fingerprint, savedRecord)
            return notice
        }

        throw PinejayBatchJobError.editChangedElsewhere
    }

    private func recordUndoEntryImmediately(
        photoID: Int,
        file: PinejayPhotoFile,
        fingerprint: String,
        resolved: PinejayResolvedEdit,
        savedRecord: PinejayRemoteEditRecord,
        batch: inout PinejayRedoOldBatchRecord
    ) {
        let undoEntry = PinejayRedoOldUndoEntry(
            photoID: photoID,
            fileID: file.id,
            fileName: file.name,
            fingerprint: fingerprint,
            writtenVersion: savedRecord.version,
            writtenEpoch: savedRecord.epoch,
            wasUneditedBefore: resolved.wasUnedited,
            priorStateJSON: resolved.rawStateJSON,
            priorUnknownSlicesJSON: resolved.unknownSlicesJSON,
            priorSummary: resolved.summary,
            undone: false
        )
        batch.entries.removeAll { $0.fingerprint == fingerprint }
        batch.entries.append(undoEntry)
        batchStore.save(batch)
        lastBatchRecord = batch
    }

    // MARK: - 幂等写回（防超时丢回包重试误报 409）与本机状态检测

    func putEditIdempotent(
        fingerprint: String,
        expectedVersion: Int,
        expectedEpoch: String?,
        stateJSON: String,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?,
        libraryID: String
    ) async throws -> PinejayRemoteEditRecord {
        do {
            return try await runner.withSingleNetworkRetry {
                try await self.client.putEdit(
                    fingerprint: fingerprint,
                    expectedVersion: expectedVersion,
                    expectedEpoch: expectedEpoch,
                    stateJSON: stateJSON,
                    unknownSlicesJSON: unknownSlicesJSON,
                    summary: summary,
                    saveSnapshot: false,
                    expectedLibraryID: libraryID
                )
            }
        } catch let conflict as PinejayEditConflict {
            let epochMatches = (expectedEpoch == nil || expectedEpoch == conflict.epoch)
            let probe = PinejayOutboxEntry(
                fingerprint: fingerprint.lowercased(),
                op: .put,
                stateJSON: stateJSON,
                unknownSlicesJSON: unknownSlicesJSON,
                summary: summary,
                baseVersion: expectedVersion,
                baseEpoch: expectedEpoch,
                updatedAtMs: 0,
                generation: 0,
                lastError: nil,
                photoID: nil
            )
            if conflict.current.version == expectedVersion + 1,
               epochMatches,
               !conflict.current.cleared,
               PinejayEditCodec.areSemanticallyEqual(outbox: probe, remote: conflict.current) {
                return conflict.current
            }
            throw conflict
        }
    }

    func deleteEditIdempotent(
        fingerprint: String,
        expectedVersion: Int,
        expectedEpoch: String?,
        libraryID: String
    ) async throws -> PinejayRemoteEditRecord {
        do {
            return try await runner.withSingleNetworkRetry {
                try await self.client.deleteEdit(
                    fingerprint: fingerprint,
                    expectedVersion: expectedVersion,
                    expectedEpoch: expectedEpoch,
                    saveSnapshot: false,
                    expectedLibraryID: libraryID
                )
            }
        } catch let conflict as PinejayEditConflict {
            let epochMatches = (expectedEpoch == nil || expectedEpoch == conflict.epoch)
            if conflict.current.version == expectedVersion + 1,
               epochMatches,
               conflict.current.cleared {
                return conflict.current
            }
            throw conflict
        }
    }

    func captureMutationSnapshot(libraryID: String, fingerprint: String) -> LocalMutationSnapshot {
        let outboxGen = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fingerprint)?.generation
        let open = isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: fingerprint)
        let rev = open ? model?.editRevision : nil
        return LocalMutationSnapshot(outboxGeneration: outboxGen, isOpen: open, editRevision: rev)
    }

    func hasLocalMutation(
        since snapshot: LocalMutationSnapshot,
        libraryID: String,
        fingerprint: String,
        treatNewlyOpenedWithoutChangesAsChanged: Bool
    ) -> Bool {
        let currentOutboxGen = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fingerprint)?.generation
        if currentOutboxGen != snapshot.outboxGeneration {
            return true
        }
        guard let model, isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: fingerprint) else {
            return false
        }
        if !snapshot.isOpen {
            if treatNewlyOpenedWithoutChangesAsChanged { return true }
            return model.dirty || model.hasUnsavedManualDraft || model.hasPendingEditCommits
        }
        return model.editRevision != snapshot.editRevision
            || model.hasUnsavedManualDraft
            || model.hasPendingEditCommits
    }

    private func applySavedBatchEditLocally(
        libraryID: String,
        photoID: Int,
        fingerprint: String,
        cacheURL: URL,
        updatedState: PhotoEditState,
        resolved: PinejayResolvedEdit,
        savedRecord: PinejayRemoteEditRecord,
        preserveLocalModifications: Bool
    ) {
        syncCoordinator.recordExternalSelfWrite(libraryID: libraryID, record: savedRecord)
        if resolved.fromOutbox, let gen = resolved.outboxGeneration {
            _ = syncStore.completeOutboxIfUnchanged(
                libraryID: libraryID,
                fingerprint: fingerprint,
                expectedGeneration: gen,
                serverRecord: savedRecord
            )
        } else {
            syncStore.recordRemoteEdit(libraryID: libraryID, record: savedRecord)
            syncStore.recordAppliedBase(
                libraryID: libraryID,
                fingerprint: fingerprint,
                version: savedRecord.version,
                epoch: savedRecord.epoch,
                stateJSON: savedRecord.stateJSON,
                unknownSlicesJSON: savedRecord.unknownSlicesJSON
            )
            if preserveLocalModifications, syncStore.outboxEntry(libraryID: libraryID, fingerprint: fingerprint) != nil {
                syncStore.updateOutboxBase(
                    libraryID: libraryID,
                    fingerprint: fingerprint,
                    baseVersion: savedRecord.version,
                    baseEpoch: savedRecord.epoch
                )
            }
        }
        syncStore.updatePendingRenders(for: libraryID) { $0[fingerprint] = savedRecord.version }

        // putEdit 等网络时用户又改了：不盖本机 edits.db、不刷新编辑器，保留用户新改走待发队列
        if preserveLocalModifications {
            runner.detailCache.removeValue(forKey: photoID)
            return
        }

        if let model, let editStore = model.editStore {
            let writeBlock: () -> Void = {
                _ = try? editStore.save(cacheURL, state: updatedState)
            }
            if let pathRegistry {
                pathRegistry.withSuppressedNotifications(for: cacheURL, writeBlock)
            } else {
                writeBlock()
            }
            if isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: fingerprint),
               let diskRecord = try? editStore.readState(for: cacheURL) {
                model.applyRemoteSyncedRecord(diskRecord)
            }
        }
        runner.detailCache.removeValue(forKey: photoID)
    }

    func uploadRenderedFile(
        tempURL: URL,
        fingerprint: String,
        version: Int,
        full: Bool,
        libraryID: String
    ) async -> String? {
        let bytes = (try? tempURL.resourceValues(forKeys: [.fileSizeKey]).fileSize).map(Int64.init) ?? 0
        if bytes > PinejayClient.renderUploadLimitBytes {
            return L10n.text("编辑已写入，成片超过 80 MB 未传回松鸦。")
        }
        do {
            let outcome: PinejayRenderUploadOutcome = try await runner.withSingleNetworkRetry {
                try await self.client.putRender(
                    fingerprint: fingerprint,
                    version: version,
                    full: full,
                    file: tempURL,
                    expectedLibraryID: libraryID
                )
            }
            switch outcome {
            case .stored:
                syncStore.updatePendingRenders(for: libraryID) {
                    if $0[fingerprint] == version { $0[fingerprint] = nil }
                }
                return nil
            case .versionChanged:
                return L10n.text("编辑已写入，传成片时别处已改动。")
            case .editMissing:
                return nil
            case .refused(let reason):
                return reason
            }
        } catch {
            return L10n.text("编辑已写入，成片将在网络恢复后自动补传。")
        }
    }

    // MARK: - 辅助

    func isCurrentlyOpenPhoto(libraryID: String, fingerprint: String) -> Bool {
        guard let active = model?.activeRemotePhoto else { return false }
        return active.libraryID == libraryID && active.fingerprint.lowercased() == fingerprint.lowercased()
    }

    private func resolveLookDisplayName(for state: PhotoEditState) -> String? {
        if let recipeID = state.settings.masterRecipeID, !recipeID.isEmpty {
            return MasterRecipe.recipe(for: recipeID)?.title
        }
        if let filmID = state.filmID, !filmID.isEmpty, let model {
            return model.films.first(where: { $0.id == filmID || "builtin:\($0.url.lastPathComponent)" == filmID })?.name
        }
        return nil
    }

    private func markRemainingNotDone(_ indices: [Int]) {
        for idx in indices where idx < items.count {
            if !items[idx].status.isCompletedWork {
                if case .failed = items[idx].status { continue }
                items[idx].status = .notDone
            }
        }
    }

    private func removeLeftoverTempRenders() {
        let fm = FileManager.default
        let files = (try? fm.contentsOfDirectory(at: temporaryDirectory, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
        for file in files where file.lastPathComponent.hasPrefix(".rawlab-redo-") {
            let modified = (try? file.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? Date()
            if Date().timeIntervalSince(modified) > 3600 { try? fm.removeItem(at: file) }
        }
    }
}
