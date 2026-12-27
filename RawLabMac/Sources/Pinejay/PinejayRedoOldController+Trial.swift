import CoreGraphics
import Foundation
import RawLabKit

extension PinejayRedoOldController {

    // MARK: - 第二步：默认挑 ISO 最高的一张 & 100% 局部卷帘试修（全程只读不写编辑）

    func prepareDefaultTrialSelectionIfNeeded() {
        let selected = selectedCatalogItems
        guard !selected.isEmpty else { return }
        if let current = trialPhotoID, selected.contains(where: { $0.id == current }) {
            if trialState == .idle || trialState == .cancelled {
                startTrial(for: current)
            }
            return
        }

        defaultPickTask?.cancel()
        selectingDefaultTrialPhoto = true
        let expectedLib = jobLibraryID
        let candidates = selected
        defaultPickTask = Task { @MainActor [weak self] in
            guard let self else { return }
            let pickedID = await self.resolveHighestISOPhotoID(candidates: candidates, libraryID: expectedLib)
            guard !Task.isCancelled else { return }
            self.selectingDefaultTrialPhoto = false
            if let pickedID {
                self.selectTrialPhoto(pickedID)
            }
        }
    }

    /// 找出入选列表中感光度（`camera.iso`）最高的那张，同时回填 ISO 与相机名供候选条展示。
    func resolveHighestISOPhotoID(candidates: [PinejayRedoOldItem], libraryID: String) async -> Int? {
        guard !candidates.isEmpty else { return nil }

        // 列表较大时先用高档 iso_min 探测缩小范围，避免几千张照片逐个查详情
        var probeIDs: [Int]
        if candidates.count <= 60 {
            probeIDs = candidates.map(\.id)
        } else {
            probeIDs = await narrowHighISOCandidates(candidates: candidates, libraryID: libraryID)
        }

        var bestID = candidates[0].id
        var bestISO = -1
        var indexByID: [Int: Int] = [:]
        for (idx, item) in catalogItems.enumerated() { indexByID[item.id] = idx }

        // 分小批（最多 6 并发）真正并发查详情并写入 runner.detailCache
        let batchSize = 6
        var offset = 0
        while offset < probeIDs.count {
            guard !Task.isCancelled, connection.isConnected, connection.libraryID == libraryID else { break }
            let slice = Array(probeIDs[offset..<min(probeIDs.count, offset + batchSize)])
            offset += batchSize

            var fetchedBatch: [(Int, PinejayPhotoDetail)] = []
            var toFetch: [Int] = []
            for photoID in slice {
                if let cached = runner.detailCache[photoID] {
                    fetchedBatch.append((photoID, cached))
                } else {
                    toFetch.append(photoID)
                }
            }
            if !toFetch.isEmpty {
                let apiClient = client
                let remoteResults = await withTaskGroup(of: (Int, PinejayPhotoDetail?).self) { group in
                    for photoID in toFetch {
                        group.addTask {
                            let detail = try? await apiClient.fetchPhotoDetail(id: photoID, expectedLibraryID: libraryID)
                            return (photoID, detail)
                        }
                    }
                    var list: [(Int, PinejayPhotoDetail)] = []
                    for await (pid, detail) in group {
                        if let detail { list.append((pid, detail)) }
                    }
                    return list
                }
                for (pid, detail) in remoteResults {
                    runner.detailCache[pid] = detail
                    fetchedBatch.append((pid, detail))
                }
            }

            // 按 slice 原顺序比对，确保 ISO 相同时稳定选中排在前面的那张
            let byID = Dictionary(uniqueKeysWithValues: fetchedBatch)
            for photoID in slice {
                guard let detail = byID[photoID] else { continue }
                let iso = detail.camera?.iso
                if let idx = indexByID[photoID], idx < catalogItems.count {
                    catalogItems[idx].iso = iso
                    catalogItems[idx].cameraName = detail.camera?.name
                    if let raw = detail.preferredRawFile() ?? detail.preferredFile() {
                        catalogItems[idx].fileName = raw.name
                    }
                }
                if let iso, iso > bestISO {
                    bestISO = iso
                    bestID = photoID
                }
            }
        }
        return bestID
    }

    private func narrowHighISOCandidates(candidates: [PinejayRedoOldItem], libraryID: String) async -> [Int] {
        let allowed = Set(candidates.map(\.id))
        for threshold in [12800, 6400, 3200] where threshold > filter.isoMin.rawValue {
            var q = filter.queryItems().filter { $0.name != "iso_min" }
            q.append(URLQueryItem(name: "iso_min", value: String(threshold)))
            if let page = try? await client.fetchPhotos(queryItems: q, cursor: nil, limit: 40) {
                let hits = page.photos.map(\.id).filter { allowed.contains($0) }
                if !hits.isEmpty { return hits }
            }
        }
        return Array(candidates.prefix(40).map(\.id))
    }

    /// 切换试用照片：立刻取消上一张，清空对比图并开始试修新选中的照片（不写任何编辑）。
    func selectTrialPhoto(_ photoID: Int) {
        guard selectedCatalogItems.contains(where: { $0.id == photoID }) else { return }
        cancelTrial()
        releaseTrialProtection()
        trialEngineBox.reset()
        trialPreparedContext = nil
        trialPhotoID = photoID
        trialOverviewImage = nil
        trialBeforeCrop = nil
        trialAfterCrop = nil
        trialCropCenter = CGPoint(x: 0.5, y: 0.5)
        trialWipeSplit = 0.5
        if let item = catalogItems.first(where: { $0.id == photoID }) {
            trialFileName = item.displayName
            trialISO = item.iso
            trialCameraName = item.cameraName
        }
        startTrial(for: photoID)
    }

    func retryTrial() {
        guard let photoID = trialPhotoID else { return }
        startTrial(for: photoID)
    }

    func cancelTrial() {
        trialGeneration = UUID()
        trialToken?.cancel()
        trialToken = nil
        trialTask?.cancel()
        trialTask = nil
        if trialState.isBusy {
            trialState = .cancelled
        }
    }

    func clearTrialState() {
        cancelTrial()
        releaseTrialProtection()
        trialEngineBox.reset()
        trialPreparedContext = nil
        trialPhotoID = nil
        trialFileName = ""
        trialISO = nil
        trialCameraName = nil
        trialOverviewImage = nil
        trialBeforeCrop = nil
        trialAfterCrop = nil
        trialState = .idle
    }

    /// 调整降噪强度：如果当前试用照片已完成 AI 准备，直接按新强度重渲局部，**绝不重算 AI**。
    func updateTrialStrength(_ next: Double) {
        let clamped = PinejayRedoOldEditBuilder.clampedStrength(next)
        guard abs(clamped - strength) > 0.0001 else { return }
        strength = clamped
        refreshTrialIfStale()
    }

    /// 拖动 100% 局部取景位置：只重渲 Before/After 100% 局部，**绝不重算 AI**。
    func updateTrialCropCenter(_ normalizedPoint: CGPoint) {
        let clamped = CGPoint(
            x: min(1.0, max(0.0, normalizedPoint.x)),
            y: min(1.0, max(0.0, normalizedPoint.y))
        )
        trialCropCenter = clamped
        refreshTrialIfStale()
    }

    /// 舞台尺寸变化时同步更新 100% 局部取景像素尺寸（不重算 AI）。
    func updateTrialCropPixelSize(_ size: CGSize) {
        let target = CGSize(width: max(120, round(size.width)), height: max(120, round(size.height)))
        guard target != trialCropPixelSize else { return }
        trialCropPixelSize = target
        refreshTrialIfStale()
    }

    /// 对比图和当前的强度、位置、取景大小对不上时补渲一次。
    /// 头一次计算要十来秒，途中改的也要算数，所以每次算完都会再来核对一遍。
    private func refreshTrialIfStale() {
        guard step == .trial, let ctx = trialPreparedContext, ctx.aiPrepared, ctx.photoID == trialPhotoID else { return }
        if ctx.rendered.cropCenter != trialCropCenter || ctx.rendered.cropPixels != trialCropPixelSize {
            rerenderTrialCropOnly(context: ctx, kind: .cropMoveOnly)
        } else if ctx.rendered.strength != strength {
            rerenderTrialCropOnly(context: ctx, kind: .strengthOnly)
        }
    }

    func releaseTrialProtection() {
        guard let prev = trialProtectedFingerprint else { return }
        trialProtectedFingerprint = nil
        runner.releaseOriginalProtection(libraryID: prev.libraryID, fingerprint: prev.fingerprint)
    }

    // MARK: - 试修执行（只读）

    private func startTrial(for photoID: Int) {
        if let blocker = aiReadinessBlocker {
            trialState = .failed(blocker)
            return
        }
        guard connection.isConnected, !jobLibraryID.isEmpty else {
            trialState = .failed(PinejayAPIError.unauthorized.localizedDescription)
            return
        }

        let gen = UUID()
        trialGeneration = gen
        trialToken?.cancel()
        trialTask?.cancel()
        let token = AIPreparation { [weak self] phase, done, total in
            Task { @MainActor [weak self] in
                guard let self, self.trialGeneration == gen else { return }
                self.trialState = .preparingAI(phase: phase, completed: done, total: total)
            }
        }
        trialToken = token
        trialState = .downloading(received: 0, total: 0)

        let lib = jobLibraryID
        let currentStrength = strength
        let cropCenter = trialCropCenter
        let cropPixels = trialCropPixelSize

        trialTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.runFullTrial(
                photoID: photoID,
                libraryID: lib,
                strength: currentStrength,
                cropCenter: cropCenter,
                cropPixels: cropPixels,
                token: token,
                generation: gen
            )
        }
    }

    private func runFullTrial(
        photoID: Int,
        libraryID: String,
        strength: Double,
        cropCenter: CGPoint,
        cropPixels: CGSize,
        token: AIPreparation,
        generation: UUID
    ) async {
        do {
            let detail = try await runner.fetchDetailCached(photoID: photoID, libraryID: libraryID)
            guard trialGeneration == generation, !Task.isCancelled, !token.isCancelled else { return }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let rawFile = detail.preferredRawFile() else { throw PinejayBatchJobError.notRawForAI }

            trialFileName = rawFile.name
            trialISO = detail.camera?.iso
            trialCameraName = detail.camera?.name
            if let idx = catalogItems.firstIndex(where: { $0.id == photoID }) {
                catalogItems[idx].fileName = rawFile.name
                catalogItems[idx].iso = detail.camera?.iso
                catalogItems[idx].cameraName = detail.camera?.name
            }

            let cached = try await runner.downloadProtectedOriginal(
                file: rawFile,
                libraryID: libraryID,
                nextPhotoID: nil,
                onProgress: { [weak self] received, total in
                    Task { @MainActor [weak self] in
                        guard let self, self.trialGeneration == generation else { return }
                        self.trialState = .downloading(received: received, total: total)
                    }
                }
            )
            releaseTrialProtection()
            trialProtectedFingerprint = (libraryID, cached.fingerprint)
            guard trialGeneration == generation, !Task.isCancelled, !token.isCancelled else { return }

            // 只读解析现有编辑，不写入任何本地或远端记录
            let resolved = try await runner.resolveLatestEdit(
                libraryID: libraryID,
                file: rawFile,
                fingerprint: cached.fingerprint
            )
            guard trialGeneration == generation, !Task.isCancelled, !token.isCancelled else { return }

            let beforeState: PhotoEditState
            if let existing = resolved.state {
                beforeState = existing
            } else {
                let defaultSettings = try RenderEngine.defaultSettings(for: cached.url, sourceIsHDR: false, defaults: defaults)
                beforeState = PhotoEditState(settings: defaultSettings, filmID: "")
            }

            let afterState = try buildDenoiseState(
                existing: resolved.state,
                originalURL: cached.url,
                strength: strength
            )

            trialState = .preparingAI(phase: 1, completed: 0, total: 0)
            let input = TrialRenderInput(
                kind: .fullPrepare,
                photoID: photoID,
                fingerprint: cached.fingerprint,
                originalURL: cached.url,
                beforeState: beforeState,
                afterState: afterState,
                usesDefaultBefore: resolved.wasUnedited,
                cropCenter: cropCenter,
                cropPixelSize: cropPixels,
                knownNativeSize: .zero,
                previousNormalizedRect: nil
            )
            let output = try await executeTrialRender(input: input, token: token)
            guard trialGeneration == generation, !Task.isCancelled, !token.isCancelled else { return }

            trialPreparedContext = TrialPreparedContext(
                libraryID: libraryID,
                photoID: photoID,
                fingerprint: cached.fingerprint,
                originalURL: cached.url,
                beforeState: beforeState,
                usesDefaultBefore: resolved.wasUnedited,
                aiPrepared: true,
                nativeSize: output.nativeSize,
                lastNormalizedRect: output.actualNormalizedRect,
                rendered: TrialViewRequest(strength: strength, cropCenter: cropCenter, cropPixels: cropPixels)
            )
            if let overview = output.overviewImage { trialOverviewImage = overview }
            if let before = output.beforeCrop { trialBeforeCrop = before }
            if let after = output.afterCrop { trialAfterCrop = after }
            trialNativeSize = output.nativeSize
            trialActualNormalizedRect = output.actualNormalizedRect
            trialState = .ready
            refreshTrialIfStale()
        } catch is CancellationError {
            if trialGeneration == generation { trialState = .cancelled }
        } catch RenderError.aiCancelled, RenderError.cancelled {
            if trialGeneration == generation { trialState = .cancelled }
        } catch {
            if trialGeneration == generation {
                trialState = .failed(PinejayBatchJobError.humanReadableReason(for: error))
            }
        }
    }

    private func rerenderTrialCropOnly(context: TrialPreparedContext, kind: TrialRenderKind) {
        let gen = UUID()
        trialGeneration = gen
        trialToken?.cancel()
        trialTask?.cancel()
        let token = AIPreparation { _, _, _ in }
        trialToken = token
        trialState = .renderingCrop

        let currentStrength = strength
        let cropCenter = trialCropCenter
        let cropPixels = trialCropPixelSize

        trialTask = Task { @MainActor [weak self] in
            guard let self else { return }
            do {
                let afterState = try self.buildDenoiseState(
                    existing: context.usesDefaultBefore ? nil : context.beforeState,
                    originalURL: context.originalURL,
                    strength: currentStrength
                )
                let input = TrialRenderInput(
                    kind: kind,
                    photoID: context.photoID,
                    fingerprint: context.fingerprint,
                    originalURL: context.originalURL,
                    beforeState: context.beforeState,
                    afterState: afterState,
                    usesDefaultBefore: context.usesDefaultBefore,
                    cropCenter: cropCenter,
                    cropPixelSize: cropPixels,
                    knownNativeSize: context.nativeSize,
                    previousNormalizedRect: context.lastNormalizedRect
                )
                let output = try await self.executeTrialRender(input: input, token: token)
                guard self.trialGeneration == gen, !Task.isCancelled, !token.isCancelled else { return }
                if let before = output.beforeCrop { self.trialBeforeCrop = before }
                if let after = output.afterCrop { self.trialAfterCrop = after }
                if output.nativeSize.width > 0, output.nativeSize.height > 0 {
                    self.trialNativeSize = output.nativeSize
                    self.trialPreparedContext?.nativeSize = output.nativeSize
                }
                self.trialActualNormalizedRect = output.actualNormalizedRect
                self.trialPreparedContext?.lastNormalizedRect = output.actualNormalizedRect
                self.trialPreparedContext?.rendered = TrialViewRequest(
                    strength: currentStrength, cropCenter: cropCenter, cropPixels: cropPixels
                )
                self.trialState = .ready
                self.refreshTrialIfStale()
            } catch is CancellationError {
                if self.trialGeneration == gen { self.trialState = .cancelled }
            } catch RenderError.cancelled, RenderError.aiCancelled {
                if self.trialGeneration == gen { self.trialState = .cancelled }
            } catch {
                if self.trialGeneration == gen {
                    self.trialState = .failed(PinejayBatchJobError.humanReadableReason(for: error))
                }
            }
        }
    }

    func buildDenoiseState(existing: PhotoEditState?, originalURL: URL, strength: Double) throws -> PhotoEditState {
        if let customValidator = customAISupportValidator {
            let clamped = PinejayRedoOldEditBuilder.clampedStrength(strength)
            if var state = existing {
                try customValidator(originalURL, state.settings)
                if state.settings.isHDREditing {
                    state.settings.activeAIDenoise = true
                } else {
                    state.settings.aiDenoiseEnabled = true
                    state.settings.aiDenoiseStrength = clamped
                }
                return state
            }
            var settings = try RenderEngine.defaultSettings(for: originalURL, sourceIsHDR: false, defaults: defaults)
            try customValidator(originalURL, settings)
            settings.aiDenoiseEnabled = true
            settings.aiDenoiseStrength = clamped
            return PhotoEditState(settings: settings, filmID: "")
        }
        return try PinejayRedoOldEditBuilder.applyingAIDenoise(
            to: existing,
            originalURL: originalURL,
            strength: strength,
            defaults: defaults
        )
    }

    private func executeTrialRender(input: TrialRenderInput, token: AIPreparation) async throws -> TrialRenderOutput {
        guard let model, let store = model.editStore else {
            throw RenderError.failed(L10n.text("编辑环境尚未就绪。"))
        }
        let films = model.films
        let gpuMode = model.desiredEngineGPUMode
        let holder = trialEngineBox
        let customOp = trialOperation
        let lease = model.aiModelAccessTracker.beginReader()
        let queue = runner.renderQueue
        let result: Result<TrialRenderOutput, Error> = await withCheckedContinuation { continuation in
            queue.async {
                let res = Result {
                    try autoreleasepool {
                        if let customOp {
                            return try customOp(input, token)
                        }
                        return try holder.render(input: input, store: store, films: films, gpuMode: gpuMode, token: token)
                    }
                }
                continuation.resume(returning: res)
            }
        }
        lease.end()
        return try result.get()
    }
}
