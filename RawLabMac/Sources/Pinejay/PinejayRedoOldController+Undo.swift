import Foundation
import RawLabKit

extension PinejayRedoOldController {

    // MARK: - 整批撤销（退回写之前的样子，成片跟着退，之后又改过的不动并列出）

    @discardableResult
    func undoLastBatch() -> Bool {
        guard canUndoLastBatch, let record = lastBatchRecord else { return false }
        let lib = record.libraryID
        // 清掉上一批可能残留的停止/鉴权标记，避免 waitUntilEditorQuiet 与断网重试直接失效
        runner.stopRequested = false
        runner.authLostRequested = false
        undoRunning = true
        undoOutcome = nil
        undoCompletedCount = 0
        undoTotalCount = record.pendingUndoCount
        onActivityChanged(true)

        undoTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.performUndoBatch(record: record, libraryID: lib)
        }
        return true
    }

    private func performUndoBatch(record initialRecord: PinejayRedoOldBatchRecord, libraryID: String) async {
        defer {
            undoRunning = false
            onActivityChanged(false)
        }

        var record = initialRecord
        var revertedCount = 0
        var skippedModified: [PinejayRedoOldUndoSkippedItem] = []
        var failedItems: [PinejayRedoOldUndoSkippedItem] = []
        var interruptedReason: String? = nil

        for idx in record.entries.indices where !record.entries[idx].undone {
            let entry = record.entries[idx]

            // 若这张正好在编辑器里打开着，先等用户停手并把草稿落盘进 outbox，再判断是否之后又改过
            if isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: entry.fingerprint), let model {
                await runner.waitUntilEditorQuiet()
                _ = ParameterValueField.resolvePendingInputs()
                _ = model.saveEdits()
                _ = model.editStore?.flushPendingCommits()
            }

            if syncStore.outboxEntry(libraryID: libraryID, fingerprint: entry.fingerprint) != nil {
                skippedModified.append(PinejayRedoOldUndoSkippedItem(
                    id: entry.fingerprint,
                    photoID: entry.photoID,
                    fileName: entry.fileName,
                    reason: L10n.text("之后又被改过，已保留最新编辑。")
                ))
                record.entries[idx].undone = true
                batchStore.save(record)
                undoCompletedCount += 1
                continue
            }

            let snapshotBeforeUndo = captureMutationSnapshot(libraryID: libraryID, fingerprint: entry.fingerprint)

            do {
                guard let (revertedRecord, restoredState) = try await sendUndoRequest(for: entry, libraryID: libraryID) else {
                    record.entries[idx].undone = true
                    batchStore.save(record)
                    undoCompletedCount += 1
                    continue
                }

                // 发请求期间用户又改了的话，只记远端版本与基线，绝不盖掉本机 edits.db 和编辑器
                let changedDuringUndo = hasLocalMutation(
                    since: snapshotBeforeUndo, libraryID: libraryID,
                    fingerprint: entry.fingerprint, treatNewlyOpenedWithoutChangesAsChanged: false
                )
                applyUndoLocally(
                    entry: entry, restoredState: restoredState, serverRecord: revertedRecord,
                    libraryID: libraryID, preserveLocalModifications: changedDuringUndo
                )
                if !entry.wasUneditedBefore, let restoredState {
                    await reuploadRevertedRender(
                        entry: entry, restoredState: restoredState, version: revertedRecord.version,
                        libraryID: libraryID, preserveLocalModifications: changedDuringUndo
                    )
                }

                revertedCount += 1
                record.entries[idx].undone = true
                batchStore.save(record)
                undoCompletedCount += 1
                onPhotoUpdated(entry.photoID, entry.fingerprint, revertedRecord)
            } catch is PinejayEditConflict {
                // 之后又在别处或本机同步改过，绝不覆盖，列出来告诉用户
                skippedModified.append(PinejayRedoOldUndoSkippedItem(
                    id: entry.fingerprint,
                    photoID: entry.photoID,
                    fileName: entry.fileName,
                    reason: L10n.text("之后又被改过，已保留最新编辑。")
                ))
                record.entries[idx].undone = true
                batchStore.save(record)
                undoCompletedCount += 1
            } catch {
                let reason = PinejayBatchJobError.humanReadableReason(for: error)
                failedItems.append(PinejayRedoOldUndoSkippedItem(
                    id: entry.fingerprint,
                    photoID: entry.photoID,
                    fileName: entry.fileName,
                    reason: reason
                ))
                // 遇到断网、登录过期或换库：立即停下来，剩下的留着，恢复后可再点“撤销这一批”
                if PinejayBatchJobError.isAuthOrLibraryError(error)
                    || PinejayBatchJobError.isTransientNetworkError(error)
                    || !connection.isConnected
                    || connection.libraryID != libraryID {
                    interruptedReason = reason
                    break
                }
                undoCompletedCount += 1
            }
        }

        if failedItems.isEmpty && !record.hasUndoableEntries {
            batchStore.clear(libraryID: libraryID)
            lastBatchRecord = nil
        } else {
            batchStore.save(record)
            lastBatchRecord = record.hasUndoableEntries ? record : nil
        }
        undoOutcome = PinejayRedoOldUndoOutcome(
            revertedCount: revertedCount,
            skippedModified: skippedModified,
            failedItems: failedItems,
            interruptedReason: interruptedReason
        )
        // 在第一步点“撤销上一批”后重新查一遍照片，刷新张数和缩略图列表
        if phase == .configuring && connection.isConnected && connection.libraryID == libraryID {
            reloadCatalog()
        }
    }

    private func sendUndoRequest(
        for entry: PinejayRedoOldUndoEntry,
        libraryID: String
    ) async throws -> (PinejayRemoteEditRecord, PhotoEditState?)? {
        if entry.wasUneditedBefore {
            let record = try await deleteEditIdempotent(
                fingerprint: entry.fingerprint,
                expectedVersion: entry.writtenVersion,
                expectedEpoch: entry.writtenEpoch,
                libraryID: libraryID
            )
            return (record, nil)
        }
        guard let priorJSON = entry.priorStateJSON else { return nil }
        let record = try await putEditIdempotent(
            fingerprint: entry.fingerprint,
            expectedVersion: entry.writtenVersion,
            expectedEpoch: entry.writtenEpoch,
            stateJSON: priorJSON,
            unknownSlicesJSON: entry.priorUnknownSlicesJSON,
            summary: entry.priorSummary,
            libraryID: libraryID
        )
        var restored: PhotoEditState? = nil
        if case .decoded(let decoded) = PinejayEditCodec.decodeStateJSON(
            priorJSON,
            unknownSlicesJSON: entry.priorUnknownSlicesJSON
        ) {
            restored = decoded
        }
        return (record, restored)
    }

    private func applyUndoLocally(
        entry: PinejayRedoOldUndoEntry,
        restoredState: PhotoEditState?,
        serverRecord: PinejayRemoteEditRecord,
        libraryID: String,
        preserveLocalModifications: Bool
    ) {
        syncCoordinator.recordExternalSelfWrite(libraryID: libraryID, record: serverRecord)
        syncStore.recordRemoteEdit(libraryID: libraryID, record: serverRecord)
        syncStore.recordAppliedBase(
            libraryID: libraryID,
            fingerprint: entry.fingerprint,
            version: serverRecord.version,
            epoch: serverRecord.epoch,
            stateJSON: serverRecord.cleared ? nil : serverRecord.stateJSON,
            unknownSlicesJSON: serverRecord.cleared ? nil : serverRecord.unknownSlicesJSON
        )
        if preserveLocalModifications {
            // 用户在撤销请求期间又改了：保留新改走待发队列，只把队列基线推进到新版本
            if syncStore.outboxEntry(libraryID: libraryID, fingerprint: entry.fingerprint) != nil {
                syncStore.updateOutboxBase(
                    libraryID: libraryID,
                    fingerprint: entry.fingerprint,
                    baseVersion: serverRecord.version,
                    baseEpoch: serverRecord.epoch
                )
            }
            runner.detailCache.removeValue(forKey: entry.photoID)
            return
        }

        syncStore.updatePendingRenders(for: libraryID) {
            $0[entry.fingerprint] = serverRecord.cleared ? nil : serverRecord.version
        }

        // 只看 serverRecord.cleared 判断清除；既不是清除又解不开旧编辑的，绝不把本机 edits.db 清空
        if let model, let editStore = model.editStore {
            let cacheURL = originalCache.cacheURL(libraryID: libraryID, fingerprint: entry.fingerprint, fileName: entry.fileName)
            var didWriteLocal = false
            if serverRecord.cleared {
                let writeBlock: () -> Void = {
                    if (try? editStore.resetToUnmodified(cacheURL)) != nil { didWriteLocal = true }
                }
                if let pathRegistry { pathRegistry.withSuppressedNotifications(for: cacheURL, writeBlock) }
                else { writeBlock() }
            } else if let restoredState {
                let writeBlock: () -> Void = {
                    if (try? editStore.save(cacheURL, state: restoredState)) != nil { didWriteLocal = true }
                }
                if let pathRegistry { pathRegistry.withSuppressedNotifications(for: cacheURL, writeBlock) }
                else { writeBlock() }
            }
            if didWriteLocal,
               isCurrentlyOpenPhoto(libraryID: libraryID, fingerprint: entry.fingerprint),
               let diskRecord = try? editStore.readState(for: cacheURL) {
                model.applyRemoteSyncedRecord(diskRecord)
            }
        }
        runner.detailCache.removeValue(forKey: entry.photoID)
    }

    private func reuploadRevertedRender(
        entry: PinejayRedoOldUndoEntry,
        restoredState: PhotoEditState,
        version: Int,
        libraryID: String,
        preserveLocalModifications: Bool
    ) async {
        guard let model, let store = model.editStore else { return }
        let originalURL: URL
        var redownloadedFromCacheMiss = false
        if let existing = await originalCache.cachedURLIfPresent(
            libraryID: libraryID,
            fingerprint: entry.fingerprint,
            fileName: entry.fileName
        ) {
            originalURL = existing
        } else if let detail = try? await runner.fetchDetailCached(photoID: entry.photoID, libraryID: libraryID),
                  let file = detail.files.first(where: { $0.id == entry.fileID }) ?? detail.preferredRawFile(),
                  let downloaded = try? await originalCache.ensureCached(
                      libraryID: libraryID,
                      file: file,
                      client: client,
                      isPrefetch: false
                  ) {
            originalURL = downloaded.url
            redownloadedFromCacheMiss = true
        } else {
            return
        }

        // 若撤销时原图缓存已被清掉、这里刚重下回原图，顺手补写本机 edits.db 防止残留旧降噪版
        if redownloadedFromCacheMiss && !preserveLocalModifications &&
            syncStore.outboxEntry(libraryID: libraryID, fingerprint: entry.fingerprint) == nil {
            let writeBlock: () -> Void = { _ = try? store.save(originalURL, state: restoredState) }
            if let pathRegistry { pathRegistry.withSuppressedNotifications(for: originalURL, writeBlock) }
            else { writeBlock() }
        }

        try? FileManager.default.createDirectory(at: temporaryDirectory, withIntermediateDirectories: true)
        let tempURL = temporaryDirectory.appendingPathComponent(".rawlab-redo-undo-\(UUID().uuidString).jpg")
        defer { try? FileManager.default.removeItem(at: tempURL) }
        let full = connection.sendsFullSizeRender
        let op = batchRenderOperation
        let request = PinejayRenderRequest(
            original: originalURL,
            state: restoredState,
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
        let token = AIPreparation { _, _, _ in }
        let lease = model.aiModelAccessTracker.beginReader()
        let queue = runner.renderQueue
        let rendered: Result<PinejayRenderOutcome, Error> = await withCheckedContinuation { continuation in
            queue.async {
                continuation.resume(returning: Result { try autoreleasepool { try op(request, token) } })
            }
        }
        lease.end()
        guard case .success = rendered else { return }
        _ = await uploadRenderedFile(
            tempURL: tempURL,
            fingerprint: entry.fingerprint,
            version: version,
            full: full,
            libraryID: libraryID
        )
    }
}
