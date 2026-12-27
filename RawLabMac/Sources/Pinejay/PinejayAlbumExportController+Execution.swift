import Foundation
import RawLabKit

extension PinejayAlbumExportController {

    // MARK: - 逐张导出执行（复用 PinejayBatchJobRunner 共用循环）

    func launchWorker(outputDirectory: URL, indicesToRun: [Int]) -> Bool {
        guard connection.isConnected, !jobLibraryID.isEmpty else {
            runner.setPhase(.pausedAuthRequired(
                reason: L10n.text("松鸦登录已过期，请重新登录后继续。"),
                canResume: false
            ))
            return false
        }
        if let dirError = verifyDestinationWritable(outputDirectory) {
            if PinejayAlbumExportError.isDiskFull(dirError) {
                markRemainingNotDone(indicesToRun)
                runner.setPhase(.stoppedDiskFull(reason: PinejayAlbumExportError.diskFull.localizedDescription))
            } else {
                for idx in indicesToRun {
                    items[idx].status = .failed(reason: PinejayAlbumExportError.humanReadableReason(for: dirError))
                }
                runner.setPhase(.completed)
            }
            return false
        }

        removeLeftoverTemporaryFiles(in: outputDirectory)
        currentJobID = UUID()
        let frozenOptions = options
        let lib = jobLibraryID
        let jobID = currentJobID

        return runner.launchLoop(
            libraryID: lib,
            indices: indicesToRun,
            extraDiskCheckDirectories: [outputDirectory],
            diskFullReason: PinejayAlbumExportError.diskFull.localizedDescription,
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
                return await self.processOneItem(
                    at: idx,
                    nextPhotoID: nextPhotoID,
                    outputDirectory: outputDirectory,
                    options: frozenOptions,
                    libraryID: lib,
                    jobID: jobID
                )
            },
            photoIDForIndex: { [weak self] idx in
                self?.items[idx].id ?? 0
            }
        )
    }

    private func processOneItem(
        at idx: Int,
        nextPhotoID: Int?,
        outputDirectory: URL,
        options: PinejayAlbumExportOptions,
        libraryID: String,
        jobID: UUID
    ) async -> PinejayBatchItemFlow {
        let photo = items[idx].photo
        if photo.isVideo {
            items[idx].status = .skippedVideo
            return .continued
        }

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
            if detail.isVideo {
                items[idx].isVideo = true
                items[idx].status = .skippedVideo
                return .continued
            }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let targetFile = detail.preferredFile() else { throw PinejayAPIError.noSupportedFile }
            items[idx].fileName = targetFile.name

            let cached = try await runner.downloadProtectedOriginal(
                file: targetFile,
                libraryID: libraryID,
                nextPhotoID: nextPhotoID,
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

            let resolvedEdit = try await runner.resolveLatestEdit(
                libraryID: libraryID,
                file: targetFile,
                fingerprint: cached.fingerprint
            )
            if runner.stopRequested { return .stoppedByUser }

            let (finalURL, notice) = try await renderAndPublish(
                photo: photo,
                detail: detail,
                file: targetFile,
                originalURL: cached.url,
                state: resolvedEdit.state,
                options: options,
                outputDirectory: outputDirectory,
                jobID: jobID,
                itemIndex: idx
            )
            items[idx].status = .succeeded(outputURL: finalURL, notice: notice)
            return .continued
        } catch {
            return runner.classifyItemError(
                error,
                libraryID: libraryID,
                onItemFailed: { [weak self] _ in
                    self?.items[idx].status = .failed(reason: PinejayAlbumExportError.humanReadableReason(for: error))
                },
                onItemNotDone: { [weak self] in
                    self?.items[idx].status = .notDone
                }
            )
        }
    }

    private func renderAndPublish(
        photo: PinejayPhotoItem,
        detail: PinejayPhotoDetail,
        file: PinejayPhotoFile,
        originalURL: URL,
        state: PhotoEditState?,
        options: PinejayAlbumExportOptions,
        outputDirectory: URL,
        jobID: UUID,
        itemIndex: Int
    ) async throws -> (URL, String?) {
        guard let model, let store = model.editStore else {
            throw RenderError.failed(L10n.text("编辑环境尚未就绪。"))
        }
        let tempSuffix = options.adaptiveJPEG ? ExportFormat.jpeg.suffix : options.format.suffix
        let tempURL = outputDirectory.appendingPathComponent(".rawlab-album-\(jobID.uuidString)-\(photo.id).\(tempSuffix)")
        let op = renderOperation
        let request = PinejayRenderRequest(
            original: originalURL,
            state: state ?? PhotoEditState(settings: Adjustments(), filmID: ""),
            store: store,
            films: model.films,
            gpuMode: model.desiredEngineGPUMode,
            longEdge: options.longEdge,
            output: tempURL,
            usesDefaultSettings: state == nil,
            exportFormat: options.format,
            jpegQuality: options.jpegQuality,
            exportColorSpace: options.exportColorSpace,
            outputSharpening: options.outputSharpening,
            tiffCompression: options.tiffCompression,
            includeLocation: options.includeLocation,
            includeSerialNumbers: options.includeSerialNumbers,
            adaptiveJPEG: options.adaptiveJPEG,
            stageOutput: false
        )

        let renderOutcome: PinejayRenderOutcome = try await runner.runRenderWithYield(
            checkDiskDirectory: outputDirectory,
            beforeAttempt: { [weak self] in
                self?.items[itemIndex].status = .exporting
                try? FileManager.default.removeItem(at: tempURL)
            },
            execute: { token in
                try op(request, token)
            },
            cleanupOnFailure: {
                try? FileManager.default.removeItem(at: tempURL)
            }
        )

        // 无损写入校正后的拍摄时间（仅在临时文件上操作，失败不硬写）
        var notice: String? = nil
        let effectiveTaken = detail.taken ?? photo.taken
        if let correctedTime = PinejayExifTimeWriter.correctedExifDateTime(from: effectiveTaken) {
            let timeOp = timeWriteOperation
            let queue = runner.renderQueue
            let timeResult: PinejayExifTimeWriter.Outcome = await withCheckedContinuation { continuation in
                queue.async {
                    continuation.resume(returning: timeOp(correctedTime, tempURL))
                }
            }
            if timeResult == .unsupportedFormat {
                notice = L10n.text("拍摄时间没有校正")
            }
        }

        // 按本地批量导出现有命名与重名规则生成最终路径并原子改名
        let finalURL = allocateOutputURL(
            directory: outputDirectory,
            originalFileName: file.name,
            lookName: renderOutcome.lookName,
            suffix: renderOutcome.actualFormat.suffix
        )
        do {
            try FileManager.default.moveItem(at: tempURL, to: finalURL)
        } catch {
            try? FileManager.default.removeItem(at: tempURL)
            if PinejayAlbumExportError.isDiskFull(error) {
                throw PinejayAlbumExportError.diskFull
            }
            throw PinejayAlbumExportError.destinationNotWritable
        }
        return (finalURL, notice)
    }

    // MARK: - 磁盘与命名辅助

    private func markRemainingNotDone(_ indices: [Int]) {
        for idx in indices where idx < items.count {
            if !items[idx].status.isCompletedWork {
                if case .failed = items[idx].status { continue }
                items[idx].status = .notDone
            }
        }
    }

    private func verifyDestinationWritable(_ directory: URL) -> Error? {
        if !runner.hasSufficientDiskSpace(at: directory) {
            return PinejayAlbumExportError.diskFull
        }
        let probe = directory.appendingPathComponent(".rawlab-album-write-\(UUID().uuidString)")
        do {
            try Data([0]).write(to: probe, options: .withoutOverwriting)
            try? FileManager.default.removeItem(at: probe)
            return nil
        } catch {
            if PinejayAlbumExportError.isDiskFull(error) {
                return PinejayAlbumExportError.diskFull
            }
            return PinejayAlbumExportError.destinationNotWritable
        }
    }

    /// 上次导出到一半就退出软件时，会在目标文件夹留下隐藏的临时文件。只清一小时以前的，别碰另一个正在导出的 RawLab。
    private func removeLeftoverTemporaryFiles(in directory: URL) {
        let fm = FileManager.default
        let files = (try? fm.contentsOfDirectory(at: directory, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
        for file in files where file.lastPathComponent.hasPrefix(".rawlab-album-") {
            let modified = (try? file.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? Date()
            if Date().timeIntervalSince(modified) > 3600 { try? fm.removeItem(at: file) }
        }
    }

    /// 复用本地批量导出的命名与重名规则（`stem-lookName[-N].ext`，不覆盖既有文件）。
    func allocateOutputURL(
        directory: URL,
        originalFileName: String,
        lookName: String,
        suffix: String
    ) -> URL {
        let stem = URL(fileURLWithPath: originalFileName).deletingPathExtension().lastPathComponent
        let cleanStem = Self.safeName(stem.isEmpty ? "photo" : stem)
        let cleanLook = Self.safeName(lookName)
        let base = cleanLook.isEmpty ? cleanStem : "\(cleanStem)-\(cleanLook)"
        var number = 0
        while true {
            let candidateName = base + (number == 0 ? "" : "-\(number)")
            let url = directory.appendingPathComponent(candidateName + "." + suffix)
            let canonical = url.standardizedFileURL
            if !reservedOutputs.contains(canonical) && !FileManager.default.fileExists(atPath: url.path) {
                reservedOutputs.insert(canonical)
                return url
            }
            number += 1
        }
    }

    private static func safeName(_ name: String) -> String {
        String(name.components(separatedBy: CharacterSet(charactersIn: "/\\:\n\r")).joined(separator: "-").prefix(80))
    }
}
