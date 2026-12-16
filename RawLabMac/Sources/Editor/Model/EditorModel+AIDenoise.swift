import RawLabKit
import RawLabNative
import Foundation

extension EditorModel {
    enum AIDenoiseState: Equatable {
        case idle, running(Int, UInt64, UInt64), ready, cancelled, failed(String)
        var isRunning: Bool { if case .running = self { return true }; return false }
        var progressTitle: String {
            guard case .running(let phase, _, _) = self else { return "" }
            switch phase {
            case 2: return L10n.text("正在处理 RAW 噪声")
            case 3: return L10n.text("正在处理颜色噪声")
            case 4: return L10n.text("正在保存 AI 结果")
            default: return L10n.text("正在准备 AI 降噪")
            }
        }
    }

    struct AIWorkIdentity: Equatable {
        let source: RawWhiteBalanceCacheKey
        let isHDR: Bool
        let processing: ProcessingIdentity
        let x3fMode: X3fMode
        let whiteBalance: [Float]
        let lens: LensCorrectionSettings
        let mode: AIDenoiseMode
        init(_ file: URL, settings: Adjustments) throws {
            source = try RawWhiteBalanceCacheKey(file)
            isHDR = settings.isHDREditing
            processing = settings.processing
            x3fMode = settings.x3fMode
            whiteBalance = settings.aiWhiteBalanceSignature
            lens = settings.lensSettings
            mode = settings.aiDenoiseMode
        }
    }

    var aiModelDownloadVisible: Bool {
        aiModelPackageState != .unavailable
    }
    var hasAIModel: Bool {
        aiModelPackageState.isInstalled || RenderEngine.resolvedAIModelDirectory != nil
    }
    var aiControlsVisible: Bool {
        if settings.isHDREditing {
            return settings.hdrCameraAIEnabled || (RenderEngine.hdrCameraAIAvailable && (hasAIModel || aiModelDownloadVisible) &&
                RenderEngine.isHDRCameraAICandidate(info: rawHDRSource, settings: settings))
        }
        return RenderEngine.aiAvailable || settings.aiDenoiseEnabled
    }
    var canStartAI: Bool {
        if settings.isHDREditing {
            return RenderEngine.hdrCameraAIAvailable && hasAIModel &&
                RenderEngine.isHDRCameraAICandidate(info: rawHDRSource, settings: settings) &&
                !exporting && geometryDraft == nil && !aiModelPackageState.isBusy
        }
        return file != nil && !RenderEngine.isRasterInput(file) && RenderEngine.aiAvailable &&
            RenderEngine.aiHardwareAvailable &&
            !(RenderEngine.isX3fInput(file) && settings.x3fMode == .normal) &&
            hasAIModel && !exporting && geometryDraft == nil && !aiModelPackageState.isBusy
    }

    func downloadAIModel() {
        aiModelManager.startDownload()
    }

    func cancelAIModelDownload() {
        aiModelManager.cancelDownload()
    }

    var canRemoveDownloadedAIModel: Bool {
        _ = statusStateSlice.aiModelAccessRevision
        return !aiState.isRunning
            && !aiModelAccessTracker.hasActiveReaders
            && !busy
            && !exporting
            && !importing
            && !autoExposing
            && !matchingProcessing
            && !wbProbeSampling
            && !maskRangeEyedropperSampling
            && !hslTargetInteraction.isWaiting
            && !curveTargetInteraction.isWaiting
            && !collectionExportPreparing
            && !previewThumbnailAIRunning
            && batch?.running != true
            && batch?.previewing != true
            && batch?.validating != true
    }

    func removeDownloadedAIModel() {
        guard canRemoveDownloadedAIModel else { return }
        aiModelManager.removeDownloadedModel()
    }

    static func installedAIModelDirectory(for state: AIModelPackageState) -> URL? {
        if case .installed(let source, _, _) = state { return source.url }
        return nil
    }

    func handleAIModelAvailabilityChanged(installed: Bool) {
        queue.async { [weak self] in
            self?.invalidateManagedEngine()
        }
        // 通知缩略图协调器重刷可见瓦片，确保下载/替换/移除模型后侧栏与网格即时更新。
        NotificationCenter.default.post(name: RenderEngine.aiModelAvailabilityDidChangeNotification, object: nil)
        if installed {
            if settings.activeAIDenoise && file != nil && (aiRequiresExplicitRetry || aiState != .ready) && !aiState.isRunning {
                requestAIDenoise()
            }
            batch?.revalidateAfterAIModelInstall()
        } else {
            let hadActiveAI = settings.activeAIDenoise || aiManuallyRequested || aiState != .idle || aiIdentity != nil
            resetAITask()
            if hadActiveAI && settings.activeAIDenoise {
                // 保留已保存的 AI 开关，但移除模型后失效旧的就绪状态与导出可用态，防止假就绪和重装后漏校验。
                previewOutdated = true
                invalidateScheduledRenders()
                refreshBusy()
            }
        }
    }

    func handleAIFailure(_ failure: Error) {
        guard settings.activeAIDenoise else { return }
        if case RenderError.aiNotReady = failure {
            aiResultUnavailable()
        } else if case RenderError.aiFailed(let message) = failure {
            DiagnosticCenter.recordBreadcrumb(level: .error, category: "ai", stage: "aiDenoiseFailed", message: message)
            aiRequiresExplicitRetry = true
            aiState = .failed(message)
        } else { return }
        previewOutdated = true
        invalidateScheduledRenders()
        refreshBusy()
    }

    func aiResultUnavailable() {
        // 已发布结果被删掉或淘汰后需重新准备；失败/取消则等待用户明确重试。
        if aiState == .ready { aiIdentity = nil; aiState = .idle }
        synchronizeAI()
    }

    func resetAITask() {
        aiGeneration = UUID()
        aiDebounce?.cancel(); aiDebounce = nil
        aiPreparation?.cancel(); aiPreparation = nil
        aiIdentity = nil; aiManuallyRequested = false; aiState = .idle
        aiRequiresExplicitRetry = false
    }

    func setAIEnabled(_ enabled: Bool) {
        if enabled { requestAIDenoise() }
        else {
            let wasEnabled = settings.activeAIDenoise
            resetAITask(); settings.activeAIDenoise = false
            if !wasEnabled { schedule() }
        }
    }

    func setAIDenoiseMode(_ mode: AIDenoiseMode) {
        guard settings.aiDenoiseMode != mode else { return }
        settings.aiDenoiseMode = mode
        if settings.activeAIDenoise || aiManuallyRequested {
            aiRequiresExplicitRetry = false
            scheduler.invalidatePending()
            previewOutdated = true
            refreshBusy()
            synchronizeAI(delay: 0)
        }
    }

    func cancelAIDenoise() {
        aiGeneration = UUID()
        aiDebounce?.cancel(); aiDebounce = nil
        aiPreparation?.cancel(); aiPreparation = nil
        aiManuallyRequested = false; aiState = .cancelled
        // 已保存的 AI 外观不静默关闭；取消重建后，导出继续报告结果未就绪。
        resumeOrdinaryPreviewAfterAI()
    }

    private func resumeOrdinaryPreviewAfterAI() {
        guard !settings.activeAIDenoise else { return }
        // 首次准备尚未改变外观；重绘当前普通参数，同时保留失败或取消提示。
        aiIdentity = nil
        schedule()
    }

    func requestAIDenoise() {
        aiManuallyRequested = !settings.activeAIDenoise
        aiRequiresExplicitRetry = false
        aiIdentity = nil
        // 旧预览不能在重试或取消后覆盖新的 AI 状态。
        invalidateScheduledRenders()
        previewOutdated = true
        refreshBusy()
        synchronizeAI(delay: 0)
    }

    func synchronizeAI(delay: Double = 0.6) {
        guard settings.activeAIDenoise || aiManuallyRequested else {
            if aiIdentity != nil || aiPreparation != nil || aiDebounce != nil { resetAITask() }
            return
        }
        guard !aiRequiresExplicitRetry, let file else { return }
        if !settings.isHDREditing && RenderEngine.isX3fInput(file) && settings.x3fMode == .normal {
            resetAITask()
            aiState = .failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
            return
        }
        do {
            let snapshot = geometryPreviewSettings
            let identity = try AIWorkIdentity(file, settings: snapshot)
            guard identity != aiIdentity else { return }
            aiGeneration = UUID()
            aiDebounce?.cancel(); aiPreparation?.cancel(); aiPreparation = nil
            aiIdentity = identity
            aiState = .running(1, 0, 0)
            let generation = aiGeneration, operation = prepareAIOperation
            let progress = AIPreparation { [weak self] phase, done, total in
                DispatchQueue.main.async {
                    guard let self, self.aiGeneration == generation else { return }
                    self.aiState = .running(phase, done, total)
                }
            }
            aiPreparation = progress
            let start = DispatchWorkItem { [weak self] in
                guard let self, self.aiGeneration == generation else { return }
                self.aiDebounce = nil
                let readerLease = self.aiModelAccessTracker.beginReader()
                Self.aiQueue.async { [weak self] in
                    defer { readerLease.end() }
                    let outcome = Result {
                        guard !progress.isCancelled else { throw RenderError.aiCancelled }
                        try operation(file, snapshot, progress)
                    }
                    DispatchQueue.main.async { [weak self] in
                        guard let self, self.aiGeneration == generation else { return }
                        self.aiPreparation = nil
                        guard self.file == file,
                              (try? AIWorkIdentity(file, settings: self.geometryPreviewSettings)) == identity else {
                            self.aiManuallyRequested = false
                            self.aiState = .failed(L10n.text("照片或白平衡已变化，请重新准备 AI 降噪。"))
                            self.resumeOrdinaryPreviewAfterAI()
                            return
                        }
                        self.aiManuallyRequested = false
                        switch outcome {
                        case .success:
                            self.aiState = .ready
                            if !self.settings.activeAIDenoise { self.settings.activeAIDenoise = true }
                            self.schedule()
                        case .failure(let failure):
                            self.aiState = progress.isCancelled ? .cancelled : .failed(failure.localizedDescription)
                            if !progress.isCancelled, case RenderError.aiFailed = failure {
                                self.aiRequiresExplicitRetry = true
                            }
                            self.resumeOrdinaryPreviewAfterAI()
                        }
                    }
                }
            }
            aiDebounce = start
            DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: start)
        } catch {
            aiGeneration = UUID()
            aiDebounce?.cancel(); aiDebounce = nil
            aiPreparation?.cancel(); aiPreparation = nil
            aiManuallyRequested = false
            aiState = .failed(error.localizedDescription)
            resumeOrdinaryPreviewAfterAI()
        }
    }
}
