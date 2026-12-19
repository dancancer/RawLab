import RawLabKit
import RawLabNative
import AppKit
import ImageIO
import Observation
import SwiftUI
import UniformTypeIdentifiers

private final class BatchCancellation {
    private let lock = NSLock()
    private var value = false
    var cancelled: Bool { lock.lock(); defer { lock.unlock() }; return value }
    private var progress: AIPreparation?
    func attach(_ progress: AIPreparation?) {
        lock.lock(); self.progress = progress; let cancelled = value; lock.unlock()
        if cancelled { progress?.cancel() }
    }
    func cancel() { lock.lock(); value = true; let progress = progress; lock.unlock(); progress?.cancel() }
}

/// Bounded engine pool coordinating Stage 1 RAW decode handoff into Stage 2 develop/encode.
/// Enforcing `budget.maxInFlight <= capacity` prevents resource-ordering deadlocks with
/// `MacBatchExportRunner`'s ordered Stage 1 -> Stage 2 handoff gates while capping peak RSS.
private final class BatchPipelineEnginePool: @unchecked Sendable {
    private let lock = NSLock()
    private let permit: DispatchSemaphore
    private var available: [RenderEngine]
    private var prepared: [(input: URL, engine: RenderEngine)] = []
    private let makeEngine: () throws -> RenderEngine
    let capacity: Int
    let usesPredecode: Bool

    init(seeded: [RenderEngine], makeEngine: @escaping () throws -> RenderEngine) {
        self.available = seeded
        self.makeEngine = makeEngine
        self.capacity = max(1, seeded.count)
        self.usesPredecode = seeded.count > 1
        self.permit = DispatchSemaphore(value: max(1, seeded.count))
    }

    func acquire() throws -> RenderEngine {
        permit.wait()
        let existing: RenderEngine? = lock.withLock {
            available.isEmpty ? nil : available.removeLast()
        }
        if let existing { return existing }
        do {
            return try makeEngine()
        } catch {
            permit.signal()
            throw error
        }
    }

    func handOff(_ engine: RenderEngine, for input: URL) {
        lock.withLock {
            prepared.append((input: input, engine: engine))
        }
    }

    func takePrepared(for input: URL) -> RenderEngine? {
        lock.withLock {
            guard let index = prepared.firstIndex(where: { $0.input == input }) else { return nil }
            return prepared.remove(at: index).engine
        }
    }

    func release(_ engine: RenderEngine) {
        lock.withLock {
            available.append(engine)
        }
        permit.signal()
    }

    func drain(keeping primary: RenderEngine?) -> RenderEngine? {
        let (kept, stranded): (RenderEngine?, Int) = lock.withLock {
            let kept = primary ?? available.first ?? prepared.first?.engine
            let stranded = prepared.count
            available.removeAll()
            prepared.removeAll()
            kept?.releaseSurfaceCaches()
            return (kept, stranded)
        }
        // Release permits still held by handed-off Stage 1 engines skipped on cancel/failure,
        // otherwise DispatchSemaphore traps in _dispatch_semaphore_dispose on deinit.
        for _ in 0..<stranded {
            permit.signal()
        }
        return kept
    }
}

final class MacHDRBatchPreparation {
    private let source: URL
    private let settings: Adjustments
    private let store: MacEditPersistence
    private let films: [Film]
    private let probeHDRSource: HDRSourceInfo.Probe
    init(source: URL,settings: Adjustments,store: MacEditPersistence,films: [Film],
         probeHDRSource: @escaping HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) }) {
        self.source=source; self.settings=settings; self.store=store; self.films=films
        self.probeHDRSource=probeHDRSource
    }
    func prepare(_ item: MacBatchExportItem,ordinal: Int,format: ExportFormat,longEdge: Int?,outputSharpening: OutputSharpening? = nil,jpegQuality: Int? = nil,sourceIsHDR: Bool? = nil,sdrFallback: Bool = false) throws -> MacBatchFrozenSettings {
        guard try OriginalFileIdentity(item.input)==item.identity else { throw BatchExportFailure.changedInput }
        let record=try store.readState(for:item.input)
        let raster=RenderEngine.isRasterInput(item.input)
        var fallback=sdrFallback
        let sourceIsHDR=try sourceIsHDR ?? (probeHDRSource(item.input,{ fallback=true }) != nil)
        var target=try record.state ?? MacPhotoEditState(settings:RenderEngine.defaultSettings(for:item.input,sourceIsHDR:sourceIsHDR),filmID:"")
        if fallback { target.settings.hdr?.mode = .sdr }
        let rawInfo = !raster && target.settings.isHDREditing ? try HDRSourceInfo.probeRAW(item.input, processing: target.settings.processing.core) : nil
        if target.settings.isHDREditing {
            guard sourceIsHDR || rawInfo != nil else { throw HDRSettings.ModeError.unsupportedSource }
            if let rawInfo { try rawInfo.validateEditDecodeVersion(target.settings.proRAWDecodeVersion) }
            else if target.settings.proRAWDecodeVersion != nil { throw HDRSettings.ModeError.invalidSettings }
        }
        let payload=try HDRAdjustmentTransfer.batchPayload(settings:settings.hdr!,identifier:source.path,
            processingVersion:settings.processing.version,targetIsHDR:target.settings.isHDREditing)
        let context=MacAdjustmentTransferContext(identifier:item.identity.path,isRaw:!raster,
            sourceIsHDR:sourceIsHDR, sourceSupportsCameraHDR: rawInfo != nil, sourceIsBayerHDR: rawInfo?.isCameraRAW == true)
        let prepared=try MacAdjustmentTransfer.prepare(payload:payload,target:target,context:context)
        if format.requiresHDR && !prepared.settings.isHDREditing {
            throw RenderError.failed(format.hdrRequiredMessage)
        }
        let look: URL?,name: String
        if prepared.settings.isHDREditing { look=nil; name="HDR" }
        else if let recipe=prepared.settings.masterRecipe {
            guard recipe.isLookAvailable(forSettingsVersion: prepared.settings.recipeSettingsVersion) else {
                throw BatchExportFailure.missingLook
            }
            look=recipe.lutURL(forSettingsVersion: prepared.settings.recipeSettingsVersion); name=recipe.title
        } else if prepared.settings.masterRecipeID != nil {
            throw BatchExportFailure.missingLook
        } else if let filmID = prepared.filmID, !filmID.isEmpty {
            guard let film=Film.independentRecipe(filmID) ?? films.first(where:{ $0.id==filmID || "builtin:\($0.url.lastPathComponent)"==filmID }) else {
                throw BatchExportFailure.missingLook
            }
            look=film.url; name=film.name
        } else { look=nil; name="neutral" }
        return MacBatchFrozenSettings(ordinal:ordinal,settings:prepared.settings,look:look,
            lookSHA256:try look.map(MacBatchFrozenSettings.checksum),lookName:name,outputFormat:format,longEdge:longEdge,
            outputSharpening:format == .renderedDNG ? nil : outputSharpening,
            jpegQuality: format.supportsJpegQuality ? ExportJPEGQuality.normalized(jpegQuality) : nil)
    }
}

@Observable
final class BatchExportModel {
    private(set) var job: MacBatchExportJob
    private(set) var running = false
    private(set) var stopping = false
    var error: String?
    private(set) var preview: RenderedImage?
    private(set) var previewing = false
    private(set) var validating = false
    private(set) var aiProgress: (phase: Int, done: UInt64, total: UInt64)?
    var aiProgressTitle: String {
        switch aiProgress?.phase {
        case 2: return L10n.text("正在处理 RAW 噪声")
        case 3: return L10n.text("正在处理颜色噪声")
        case 4: return L10n.text("正在保存 AI 结果")
        default: return L10n.text("正在准备 AI 降噪")
        }
    }
    @ObservationIgnored private(set) var updateJournalFailed = false
    var previewFile: URL?
    var sourceEditingGeometry = false
    @ObservationIgnored var onActivity: (Bool) -> Void = { _ in }
    @ObservationIgnored var onDiscard: () -> Void = { }
    @ObservationIgnored var onQuarantineOnDiscard: (String) -> Void = { _ in }
    @ObservationIgnored private let journal: MacBatchJournal
    @ObservationIgnored private let queue = DispatchQueue(label: "rawlab.batch", qos: .userInitiated)
    @ObservationIgnored private let validationQueue = DispatchQueue(label: "rawlab.batch-validation", qos: .userInitiated)
    @ObservationIgnored private let engineLock = NSLock()
    @ObservationIgnored private var engine: RenderEngine?
    @ObservationIgnored private var cancellation = BatchCancellation()
    @ObservationIgnored private var previewCancellation = BatchCancellation()
    @ObservationIgnored private var previewRevision = UUID()
    private final class ProbeToken: @unchecked Sendable {
        private let lock = NSLock()
        private var value = false
        var cancelled: Bool { lock.lock(); defer { lock.unlock() }; return value }
        func cancel() { lock.lock(); value = true; lock.unlock() }
    }

    enum X3fProbeState: Equatable {
        case pending
        case resolved(X3fMode)
        case failed(String)
    }

    private final class GPUModeBox: @unchecked Sendable {
        private let lock = NSLock()
        private var value: sony2fuji_gpu_mode
        init(_ initial: sony2fuji_gpu_mode) { self.value = initial }
        var mode: sony2fuji_gpu_mode {
            get { lock.withLock { value } }
            set { lock.withLock { value = newValue } }
        }
    }

    @ObservationIgnored private let prepareAIOperation: (RenderEngine, URL, Adjustments, AIPreparation) throws -> Void
    @ObservationIgnored private let gpuModeBox: GPUModeBox
    @ObservationIgnored private let usesDefaultMakeEngine: Bool
    @ObservationIgnored private let makeEngine: () throws -> RenderEngine
    @ObservationIgnored private let aiModelAccessTracker: AIModelAccessTracker
    @ObservationIgnored private let onUsage: (UsageEvent) -> Void
    @ObservationIgnored private let hdrPreparation: MacHDRBatchPreparation?
    @ObservationIgnored private let probeHDRSource: HDRSourceInfo.Probe
    @ObservationIgnored private let resolveX3fMode: MacBatchExportJob.X3fModeResolver
    @ObservationIgnored private var pendingRevalidateAfterAIModelInstall = false
    private(set) var x3fProbeStates: [UUID: X3fProbeState] = [:]
    @ObservationIgnored private var activeProbeToken: ProbeToken?
    private(set) var batchSizeEstimateState: JpegSizeEstimateState = .idle
    @ObservationIgnored private var batchEstimateGeneration = UUID()
    @ObservationIgnored private var batchEstimateTask: DispatchWorkItem?
    @ObservationIgnored private var batchTargetNativeSizes: [UUID: (width: Int, height: Int)] = [:]
    var isProbingX3fNotices: Bool { x3fProbeStates.values.contains(.pending) }
    var currentGPUMode: sony2fuji_gpu_mode { gpuModeBox.mode }

    init(job: MacBatchExportJob, journal: MacBatchJournal, hdrPreparation: MacHDRBatchPreparation? = nil,
         gpuMode: sony2fuji_gpu_mode = SONY2FUJI_GPU_AUTO,
         probeHDRSource: @escaping HDRSourceInfo.Probe = { try HDRSourceInfo.probe($0, onSDRFallback: $1) },
         resolveX3fMode: @escaping MacBatchExportJob.X3fModeResolver = {
             try MacBatchExportJob.x3fModeResolver(defaultMode: RenderEngine.x3fDefaultMode(for:))($0)
         },
         prepareAI: @escaping (RenderEngine, URL, Adjustments, AIPreparation) throws -> Void = {
             try $0.prepareAI($1, settings: $2, progress: $3)
         },
         makeEngine: (() throws -> RenderEngine)? = nil,
         aiModelAccessTracker: AIModelAccessTracker = .shared,
         onUsage: @escaping (UsageEvent) -> Void = { _ in }) {
        let box = GPUModeBox(gpuMode)
        self.job = job
        self.journal = journal
        self.gpuModeBox = box
        self.aiModelAccessTracker = aiModelAccessTracker
        self.onUsage = onUsage
        self.hdrPreparation=hdrPreparation
        self.probeHDRSource = probeHDRSource
        self.resolveX3fMode = resolveX3fMode
        self.prepareAIOperation = prepareAI
        if let makeEngine {
            self.makeEngine = makeEngine
            self.usesDefaultMakeEngine = false
        } else {
            self.makeEngine = { try RenderEngine(gpuMode: box.mode) }
            self.usesDefaultMakeEngine = true
        }
        error = job.failure
        probePendingX3fNotices()
        scheduleBatchSizeEstimate()
    }

    func setGPUMode(_ mode: sony2fuji_gpu_mode) {
        gpuModeBox.mode = mode
    }

    deinit {
        activeProbeToken?.cancel()
        cancelBatchSizeEstimate(clearSizeCache: true)
    }

    var canRun: Bool { !running && !validating && (job.mode == .perTargetFrozen || !sourceEditingGeometry) && job.selectedCount > 0 && job.outputDirectory != nil }
    var title: String {
        if stopping { return L10n.text("正在停止…") }
        if running { return L10n.text("正在导出") }
        if job.interrupted { return L10n.text("导出已中断") }
        if job.cancelled { return L10n.text("导出已取消") }
        return job.started ? L10n.text("导出完成") : L10n.text("批量导出")
    }
    var summary: String {
        if !job.started { return L10n.format("已选 %@ 张", String(describing: job.selectedCount)) }
        return L10n.format("成功 %@ 张 · 失败 %@ 张 · 未处理 %@ 张", String(describing: job.succeededCount), String(describing: job.failedCount), String(describing: job.remainingCount))
    }

    func hasX3fProbeFailure(for item: MacBatchExportItem) -> Bool {
        guard job.mode == .uniformFrozen, !job.settings.isHDREditing, job.settings.aiDenoiseEnabled,
              RenderEngine.isX3fInput(item.input), item.validationError == nil,
              case .failed = noticeX3fProbeState(for: item) else { return false }
        return true
    }

    func notice(for item: MacBatchExportItem) -> String? {
        var messages = item.noticeKey.map { [L10n.text($0)] } ?? []
        if job.mode == .uniformFrozen, !job.settings.isHDREditing, job.settings.aiDenoiseEnabled {
            if RenderEngine.isRasterInput(item.input) {
                messages.append(L10n.text("普通图片未使用 AI 降噪"))
            } else if RenderEngine.isX3fInput(item.input), item.validationError == nil {
                switch noticeX3fProbeState(for: item) {
                case .resolved(.normal):
                    messages.append(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
                case .failed(let detail):
                    messages.append(L10n.format("无法读取 X3F 显影模式：%@", detail))
                case .pending, .resolved(.legacy), nil:
                    break
                }
            }
        }
        return messages.isEmpty ? nil : messages.joined(separator: "\n")
    }

    private func noticeX3fProbeState(for item: MacBatchExportItem) -> X3fProbeState? {
        if let resolved = item.resolvedX3fMode { return .resolved(resolved) }
        return x3fProbeStates[item.id]
    }

    private func cancelPendingX3fProbes() {
        activeProbeToken?.cancel()
        activeProbeToken = nil
        for (id, state) in x3fProbeStates where state == .pending {
            x3fProbeStates.removeValue(forKey: id)
        }
    }

    private func probePendingX3fNotices() {
        guard job.mode == .uniformFrozen, !job.settings.isHDREditing, job.settings.aiDenoiseEnabled else { return }
        let candidates = job.items.filter { item in
            RenderEngine.isX3fInput(item.input) &&
            item.resolvedX3fMode == nil &&
            item.validationError == nil &&
            x3fProbeStates[item.id] == nil
        }
        guard !candidates.isEmpty else { return }
        cancelPendingX3fProbes()
        let token = ProbeToken()
        activeProbeToken = token
        for item in candidates {
            x3fProbeStates[item.id] = .pending
        }
        let resolver = resolveX3fMode
        validationQueue.async { [weak self] in
            for item in candidates {
                guard !token.cancelled else { break }
                let outcome = Result { try resolver(item.input) }
                DispatchQueue.main.async { [weak self] in
                    guard let self, self.activeProbeToken === token, !token.cancelled else { return }
                    guard let index = self.job.items.firstIndex(where: {
                        $0.id == item.id && $0.input == item.input && $0.identity == item.identity
                    }) else {
                        self.x3fProbeStates.removeValue(forKey: item.id)
                        return
                    }
                    switch outcome {
                    case .success(let mode):
                        self.x3fProbeStates[item.id] = .resolved(mode)
                        self.job.items[index].resolvedX3fMode = mode
                    case .failure(let failure):
                        self.x3fProbeStates[item.id] = .failed(failure.localizedDescription)
                    }
                }
            }
        }
    }

    func addFiles() {
        guard job.mode == .uniformFrozen, !running, !job.started, !validating else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("选择待导出的照片")
        panel.allowsMultipleSelection = true
        panel.canChooseDirectories = false
        panel.allowedContentTypes = DirectoryContents.supportedExtensions.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK { add(panel.urls) }
    }

    func add(_ urls: [URL]) {
        guard job.mode == .uniformFrozen, !running, !job.started, !validating else { return }
        var failures: [String] = []
        var added: [MacBatchExportItem] = []
        for url in urls {
            do {
                guard DirectoryContents.supportedExtensions.contains(url.pathExtension.lowercased()) else {
                    throw RenderError.failed(L10n.text("不是支持的图像文件"))
                }
                var item = try MacBatchExportItem(url: url)
                item.selected = true
                if let index = job.items.firstIndex(where: { $0.input == item.input }) {
                    job.items[index].selected = true
                    x3fProbeStates.removeValue(forKey: job.items[index].id)
                } else { job.items.append(item) }
                added.append(item)
            } catch { failures.append(L10n.format("%@：%@", url.lastPathComponent, error.localizedDescription)) }
        }
        saveDraft()
        if !failures.isEmpty { error = failures.joined(separator: "\n") }
        guard !added.isEmpty else { return }
        validateDraftItems(added)
    }

    func revalidateAfterAIModelInstall() {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        if validating {
            pendingRevalidateAfterAIModelInstall = true
            return
        }
        let failedItems = job.items.filter { $0.validationError != nil }
        guard !failedItems.isEmpty else { return }
        validateDraftItems(failedItems)
    }

    private func validateDraftItems(_ candidates: [MacBatchExportItem]) {
        validating = true
        let validationJob = job
        let readerLease = aiModelAccessTracker.beginReader()
        validationQueue.async { [self] in
            defer { readerLease.end() }
            var engine: RenderEngine?
            for item in candidates {
                var failure: String?
                var sdrFallback = false
                var resolvedX3fMode: X3fMode?
                do {
                    let info = try probeHDRSource(item.input, { sdrFallback = true })
                    let snapshot = try hdrPreparation?.prepare(item,ordinal:0,format:validationJob.format,longEdge:validationJob.longEdge,sourceIsHDR:info != nil,sdrFallback:sdrFallback) ?? validationJob.snapshot(for:item, resolveX3fMode: resolveX3fMode)
                    if validationJob.mode == .uniformFrozen, RenderEngine.isX3fInput(item.input) {
                        resolvedX3fMode = snapshot.settings.x3fMode
                    }
                    if snapshot.settings.activeAIDenoise {
                        try RenderEngine.validateAIInput(item.input, settings: snapshot.settings)
                    } else {
                        if engine == nil
                            || engine?.currentAIModelDirectory != RenderEngine.resolvedAIModelDirectory
                            || (usesDefaultMakeEngine && engine?.currentGPUMode != gpuModeBox.mode) {
                            engine = try makeEngine()
                        }
                        _ = try engine!.render(item.input, settings: snapshot.settings, lut: snapshot.look, edge: 180, interactive: true, includeStatistics: false)
                    }
                } catch { failure = error.localizedDescription }
                let message = failure
                let x3fMode = failure == nil ? resolvedX3fMode : nil
                let noticeKey = failure == nil && sdrFallback ? "此照片的 HDR 需 macOS 15 才能编辑，将按 SDR 导出。" : nil
                DispatchQueue.main.async {
                    if let index = self.job.items.firstIndex(where: { $0.input == item.input }) {
                        self.job.items[index].noticeKey = noticeKey
                        self.job.items[index].resolvedX3fMode = x3fMode
                        if let x3fMode {
                            self.x3fProbeStates[self.job.items[index].id] = .resolved(x3fMode)
                        }
                        if let message {
                            self.job.items[index].validationError = message
                            self.job.items[index].selected = false
                        } else {
                            self.job.items[index].validationError = nil
                            self.job.items[index].selected = true
                        }
                    }
                }
            }
            DispatchQueue.main.async {
                self.validating = false
                self.saveDraft(preserveNotice: true)
                self.scheduleBatchSizeEstimate()
                if self.pendingRevalidateAfterAIModelInstall {
                    self.pendingRevalidateAfterAIModelInstall = false
                    self.revalidateAfterAIModelInstall()
                }
            }
        }
    }

    func select(_ id: UUID, _ value: Bool) {
        guard job.mode == .uniformFrozen, !running, !job.started, let index = job.items.firstIndex(where: { $0.id == id }) else { return }
        guard !validating, job.items[index].validationError == nil else { return }
        job.items[index].selected = value
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func selectAll(_ selected: Bool) {
        guard job.mode == .uniformFrozen, !running, !job.started, !validating else { return }
        for index in job.items.indices { job.items[index].selected = selected && job.items[index].validationError == nil }
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func remove(_ id: UUID) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.items.removeAll { $0.id == id }
        x3fProbeStates.removeValue(forKey: id)
        batchTargetNativeSizes.removeValue(forKey: id)
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func chooseDirectory() {
        guard job.mode == .uniformFrozen, !running else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("选择输出文件夹")
        panel.canChooseFiles = false; panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.directoryURL = job.outputDirectory
        if panel.runModal() == .OK { job.outputDirectory = panel.url; saveDraft() }
    }

    func setFormat(_ value: ExportFormat) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.format = value
        if value == .renderedDNG {
            job.outputSharpening = nil
            job.exportColorSpace = nil
            job.includeLocation = nil
            job.includeSerialNumbers = nil
        }
        if value != .tiff {
            job.tiffCompression = nil
        }
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func setLongEdge(_ value: Int?) {
        guard job.mode == .uniformFrozen, !running, !job.started, value == nil || (1...65535).contains(value!) else { return }
        job.longEdge = value; saveDraft()
        scheduleBatchSizeEstimate()
    }

    func setOutputSharpening(_ value: OutputSharpening) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.outputSharpening = value == .off ? nil : value; saveDraft()
    }

    func setTiffCompression(_ value: TiffCompression) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.tiffCompression = value == .deflate ? nil : value
        saveDraft()
    }

    func setExportColorSpace(_ value: ExportColorSpace) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.exportColorSpace = value == .sRGB ? nil : value
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func setJpegQuality(_ value: Int) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        let clamped = ExportJPEGQuality.clamped(value)
        job.jpegQuality = clamped == ExportJPEGQuality.defaultQuality ? nil : clamped
        saveDraft()
        scheduleBatchSizeEstimate()
    }

    func setIncludeLocation(_ value: Bool) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.includeLocation = (job.format != .renderedDNG && value) ? true : nil
        saveDraft()
    }

    func setIncludeSerialNumbers(_ value: Bool) {
        guard job.mode == .uniformFrozen, !running, !job.started else { return }
        job.includeSerialNumbers = (job.format != .renderedDNG && value) ? true : nil
        saveDraft()
    }

    private static func quarantineNotice(for error: Error) -> String {
        L10n.format("无法读取上次批量任务：%@", String(describing: error.localizedDescription))
    }

    private func consumeQuarantinedNotice() -> String? {
        journal.consumeQuarantinedError().map(Self.quarantineNotice(for:))
    }

    private func saveDraft(preserveNotice: Bool = false) {
        do {
            try journal.save(job)
            if let notice = consumeQuarantinedNotice() {
                error = notice
            } else if !preserveNotice {
                error = nil
            }
            updateJournalFailed = false
        } catch {
            _ = journal.consumeQuarantinedError()
            updateJournalFailed = true
            self.error = L10n.format("任务未保存：%@", String(describing: error.localizedDescription))
        }
    }

    func prepareForUpdate() -> Bool {
        guard !running, !stopping, !validating, !previewing else { return false }
        saveDraft()
        return !updateJournalFailed
    }

    @discardableResult func start(_ scope: BatchRunScope = .unfinished) -> Bool {
        guard !running else { return false }
        guard !validating else { error = L10n.text("正在检查照片…"); return false }
        guard job.mode == .perTargetFrozen || !sourceEditingGeometry else {
            error = L10n.text("来源有未完成的调整，请先应用或放弃。")
            return false
        }
        guard job.selectedCount > 0 else { error = L10n.text("尚未选择照片"); return false }
        guard job.outputDirectory != nil else { error = L10n.text("选择输出文件夹"); return false }
        // 渲染队列先排空已取消的预览，避免同一引擎并发使用或 AI 预览挡住导出。
        closePreview()
        cancelPendingX3fProbes()
        let cancellation = BatchCancellation()
        self.cancellation = cancellation
        error = nil; running = true; stopping = false
        onActivity(true)
        let snapshot = job
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [self] in
            defer { readerLease.end() }
            var work = snapshot
            var failure: String?
            var quarantineNotice: String?
            let recordQuarantine: (Error) -> Void = { quarantined in
                if quarantineNotice == nil { quarantineNotice = Self.quarantineNotice(for: quarantined) }
            }
            var attempted = Set<UUID>()
            do {
                BatchPipelineBudget.recommendedConcurrencyProvider = { stage in
                    Int(sony2fuji_executor_recommended_concurrency(stage))
                }
                let runSnapshot=try freezeHDRJob(snapshot,shouldCancel:{ cancellation.cancelled },onQuarantine:recordQuarantine)
                work=runSnapshot
                let baseBudget = BatchPipelineBudget.fromCoreExecutor()
                let eligibleItems = work.items.filter { item in
                    item.selected && item.status != .succeeded && (scope != .failed || item.status == .failed)
                }
                let eligibleCount = eligibleItems.count
                let resolvedAIModelDir = RenderEngine.resolvedAIModelDirectory
                let existingPrimary: RenderEngine? = self.engineLock.withLock {
                    guard let current = self.engine, current.currentAIModelDirectory == resolvedAIModelDir else {
                        self.engine = nil
                        return nil
                    }
                    self.engine = nil
                    return current
                }
                var seededEngines: [RenderEngine] = existingPrimary.map { [$0] } ?? []
                if eligibleCount > 1, (try? work.validate()) != nil {
                    let maxPixels = Self.maxEstimatedBatchPixelCount(for: eligibleItems)
                    let targetPoolSize = BatchPipelineBudget.recommendedMacPoolSize(
                        eligibleCount: eligibleCount,
                        coreStage1Concurrency: baseBudget.stage1Concurrency,
                        maxPixelCount: maxPixels,
                        physicalMemoryBytes: ProcessInfo.processInfo.physicalMemory
                    )
                    if seededEngines.isEmpty, let first = try? self.makeEngine() {
                        seededEngines.append(first)
                    }
                    while seededEngines.count < targetPoolSize {
                        guard let extra = try? self.makeEngine() else { break }
                        if seededEngines.contains(where: { $0 === extra }) { break }
                        seededEngines.append(extra)
                    }
                }
                let primaryEngine = seededEngines.first
                let pool = BatchPipelineEnginePool(seeded: seededEngines, makeEngine: self.makeEngine)
                defer {
                    let kept = pool.drain(keeping: primaryEngine)
                    self.engineLock.withLock {
                        self.engine = kept
                    }
                }
                let stage1Workers = pool.usesPredecode ? max(1, min(baseBudget.stage1Concurrency, min(pool.capacity, 2))) : 1
                let budget = BatchPipelineBudget(
                    stage1Concurrency: stage1Workers,
                    stage2Concurrency: 1,
                    stage3Concurrency: baseBudget.stage3Concurrency,
                    maxInFlight: pool.capacity
                )
                let aiPrepareLock = NSLock()
                try MacBatchExportRunner.runSnapshots(job: &work, journal: journal, scope: scope,
                                                   resolveX3fMode: resolveX3fMode,
                                                   budget: budget,
                                                   prepare: { input, frozen in
                    if cancellation.cancelled { throw RenderError.aiCancelled }
                    let settings = frozen.settings
                    let workerEngine = try pool.acquire()
                    do {
                        if settings.activeAIDenoise {
                            try aiPrepareLock.withLock {
                                if cancellation.cancelled { throw RenderError.aiCancelled }
                                let progress = AIPreparation { phase, done, total in
                                    DispatchQueue.main.async { self.aiProgress = (phase, done, total) }
                                }
                                cancellation.attach(progress)
                                defer {
                                    cancellation.attach(nil)
                                    DispatchQueue.main.async { self.aiProgress = nil }
                                }
                                try self.prepareAIOperation(workerEngine, input, settings, progress)
                            }
                        }
                        if cancellation.cancelled { throw RenderError.aiCancelled }
                        if pool.usesPredecode {
                            try workerEngine.predecodeForBatch(
                                input,
                                settings: settings,
                                exportFormat: frozen.outputFormat,
                                shouldCancel: { cancellation.cancelled }
                            )
                        }
                        pool.handOff(workerEngine, for: input)
                    } catch {
                        pool.release(workerEngine)
                        throw error
                    }
                },
                                                   shouldCancel: { cancellation.cancelled }, didUpdate: { updated in
                    attempted.formUnion(updated.items.filter { $0.status == .running }.map(\.id))
                    DispatchQueue.main.async { self.job = updated }
                }, onQuarantine: recordQuarantine) { input, frozen, output in
                    let settings = frozen.settings
                    let look = frozen.look
                    let workerEngine = try pool.takePrepared(for: input) ?? pool.acquire()
                    defer {
                        workerEngine.releaseSurfaceCaches()
                        pool.release(workerEngine)
                    }
                    if cancellation.cancelled { throw RenderError.aiCancelled }
                    _ = try workerEngine.render(input, settings: settings, lut: look, edge: nil, output: output,
                        stageOutput: false,
                        exportLongEdge:frozen.longEdge,exportFormat:frozen.outputFormat,
                        outputSharpening: frozen.outputFormat == .renderedDNG ? .off : frozen.effectiveOutputSharpening,
                        tiffCompression: frozen.effectiveTiffCompression,
                        exportColorSpace: (!settings.isHDREditing && frozen.outputFormat.supportsExportColorSpace) ? frozen.effectiveExportColorSpace : .sRGB,
                        jpegQuality: frozen.effectiveJpegQuality,
                        includeLocation: frozen.outputFormat != .renderedDNG && frozen.effectiveIncludeLocation,
                        includeSerialNumbers: frozen.outputFormat != .renderedDNG && frozen.effectiveIncludeSerialNumbers)
                }
            } catch {
                failure = error.localizedDescription
                work.interrupted = true; work.failure = failure
                do {
                    try journal.save(work)
                    if let quarantined = journal.consumeQuarantinedError() { recordQuarantine(quarantined) }
                } catch {
                    if let quarantined = journal.consumeQuarantinedError() { recordQuarantine(quarantined) }
                    failure = L10n.format("任务未保存：%@", error.localizedDescription) + "\n" + (work.failure ?? "")
                }
            }
            let final = work
            let message: String?
            if let quarantineNotice, let failure { message = quarantineNotice + "\n" + failure }
            else { message = failure ?? quarantineNotice }
            let succeeded = max(0, final.succeededCount - snapshot.succeededCount)
            let failed = final.items.filter { attempted.contains($0.id) && $0.status == .failed }.count
            let outcome: UsageBatchOutcome = final.interrupted ? .interrupted : final.cancelled ? .cancelled : failed > 0 ? .partial : .completed
            DispatchQueue.main.async {
                self.job = final; self.error = message
                self.running = false; self.stopping = false; self.aiProgress = nil
                self.onActivity(false)
                self.onUsage(.batchExportCompleted(succeeded: succeeded, failed: failed, outcome: outcome))
            }
        }
        return true
    }

    private static func maxEstimatedBatchPixelCount(for items: [MacBatchExportItem]) -> UInt64? {
        // 每种扩展名只探测字节数最大的候选文件（最多 3 次头探测），避免大批量启动前逐张读取。
        var largestByExt: [String: (url: URL, size: UInt64)] = [:]
        for item in items {
            let ext = item.input.pathExtension.lowercased()
            let size = (try? item.input.resourceValues(forKeys: [.fileSizeKey]).fileSize).flatMap { $0 > 0 ? UInt64($0) : nil } ?? 0
            if let existing = largestByExt[ext], existing.size >= size { continue }
            largestByExt[ext] = (item.input, size)
        }
        let candidates = largestByExt.values.sorted { $0.size > $1.size }.prefix(3)
        var maxPixels: UInt64 = 0
        for candidate in candidates {
            if let src = CGImageSourceCreateWithURL(candidate.url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
               let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any],
               let w = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
               let h = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
               w > 0, h > 0 {
                let (pixels, overflow) = UInt64(w).multipliedReportingOverflow(by: UInt64(h))
                maxPixels = max(maxPixels, overflow ? UInt64.max : pixels)
            } else if candidate.size > 0 {
                // 无法读取头的 RAW（如部分 .iiq）按 ≥1 B/px 保守折算为像素数上界。
                maxPixels = max(maxPixels, candidate.size)
            }
        }
        return maxPixels > 0 ? maxPixels : nil
    }

    private func freezeHDRJob(_ draft: MacBatchExportJob,shouldCancel: () -> Bool,
                              onQuarantine: (Error) -> Void = { _ in }) throws -> MacBatchExportJob {
        guard draft.mode == .uniformFrozen,draft.settings.isHDREditing else { return draft }
        guard let hdrPreparation else { throw RenderError.failed(L10n.text("当前照片的设置尚不可用。")) }
        var result=draft; result.items=draft.items.filter(\.selected)
        var owned=[URL](),published=false
        defer { if !published { for url in owned { try? FileManager.default.removeItem(at:url) } } }
        for index in result.items.indices {
            if shouldCancel() { throw RenderError.aiCancelled }
            let draftSharpening = draft.format == .renderedDNG ? nil : draft.outputSharpening
            let draftQuality: Int? = draft.format.supportsJpegQuality ? draft.effectiveJpegQuality : nil
            let prepared=try hdrPreparation.prepare(result.items[index],ordinal:index,format:draft.format,longEdge:draft.longEdge,outputSharpening:draftSharpening,jpegQuality:draftQuality)
            let look=try journal.snapshotLook(prepared.look,jobID:result.id,contentIdentifier:prepared.lookSHA256)
            if let look { owned.append(look) }
            result.items[index].frozen=MacBatchFrozenSettings(ordinal:index,settings:prepared.settings,look:look,
                lookSHA256:prepared.lookSHA256,lookName:prepared.lookName,outputFormat:prepared.outputFormat,longEdge:prepared.longEdge,
                outputSharpening:prepared.outputSharpening,
                tiffCompression: draft.format == .tiff ? draft.effectiveTiffCompression : nil,
                exportColorSpace: draft.format.supportsExportColorSpace ? draft.effectiveExportColorSpace : nil,
                jpegQuality: prepared.jpegQuality,
                includeLocation: draft.effectiveIncludeLocation ? true : nil,
                includeSerialNumbers: draft.effectiveIncludeSerialNumbers ? true : nil)
        }
        result.settingsMode = .perTargetFrozen; result.version=3
        try result.validate()
        do {
            try journal.save(result)
            if let quarantined = journal.consumeQuarantinedError() { onQuarantine(quarantined) }
        } catch {
            if let quarantined = journal.consumeQuarantinedError() { onQuarantine(quarantined) }
            throw error
        }
        published=true
        return result
    }

    func cancel() {
        closePreview()
        cancelPendingX3fProbes()
        guard running else { return }
        stopping = true; cancellation.cancel()
    }

    func discardDraft() -> Bool {
        guard !job.started else { return false }
        return discardTask()
    }

    func cancelBatchSizeEstimate(clearSizeCache: Bool = false) {
        batchEstimateTask?.cancel()
        batchEstimateTask = nil
        batchEstimateGeneration = UUID()
        if clearSizeCache {
            batchTargetNativeSizes.removeAll()
        }
    }

    func scheduleBatchSizeEstimate() {
        cancelBatchSizeEstimate()
        let generation = UUID()
        batchEstimateGeneration = generation

        let selectedItems = job.items.filter { $0.selected && $0.validationError == nil }
        let anyEstimated = selectedItems.contains { ($0.frozen?.outputFormat ?? job.format).supportsJpegSizeEstimation }
        guard job.format.supportsJpegSizeEstimation || anyEstimated, !selectedItems.isEmpty else {
            batchSizeEstimateState = .idle
            return
        }

        batchSizeEstimateState = .estimating
        let snapshotJob = job
        let cachedSizes = batchTargetNativeSizes
        let resolveX3fMode = self.resolveX3fMode

        let work = DispatchWorkItem { [weak self] in
            var probedSizes: [UUID: (width: Int, height: Int)] = [:]
            var totalBytes: UInt64 = 0
            var totalMin: UInt64 = 0
            var totalMax: UInt64 = 0
            var estimatedCount = 0

            for item in selectedItems {
                let itemFormat = item.frozen?.outputFormat ?? snapshotJob.format
                guard itemFormat.supportsJpegSizeEstimation else { continue }
                let itemSettings = item.frozen?.settings ?? (try? snapshotJob.settings(for: item.input, resolveX3fMode: resolveX3fMode)) ?? snapshotJob.settings
                let size: (width: Int, height: Int)?
                if let existing = cachedSizes[item.id] {
                    size = existing
                } else if let probed = RenderEngine.probeExportNativeSize(for: item.input, settings: itemSettings) {
                    probedSizes[item.id] = probed
                    size = probed
                } else {
                    size = nil
                }
                guard let size else { continue }
                let itemQuality = item.frozen?.effectiveJpegQuality ?? snapshotJob.effectiveJpegQuality
                let itemLongEdge = item.frozen?.longEdge ?? snapshotJob.longEdge
                let itemColorSpace = (!itemSettings.isHDREditing && itemFormat.supportsExportColorSpace)
                    ? (item.frozen?.effectiveExportColorSpace ?? snapshotJob.effectiveExportColorSpace) : .sRGB
                if let estimate = JpegSizeEstimatorNative.estimate(
                    nativeWidth: size.width,
                    nativeHeight: size.height,
                    longEdge: itemLongEdge,
                    jpegQuality: itemQuality,
                    colorSpace: itemColorSpace,
                    isHDR: itemFormat == .hdrJPEG
                ) {
                    totalBytes += estimate.estimatedBytes
                    totalMin += estimate.minBytes
                    totalMax += estimate.maxBytes
                    estimatedCount += 1
                }
            }

            DispatchQueue.main.async {
                guard let self, self.batchEstimateGeneration == generation else { return }
                for (id, size) in probedSizes {
                    self.batchTargetNativeSizes[id] = size
                }
                if estimatedCount > 0 {
                    self.batchSizeEstimateState = .ready(JpegSizeEstimate(
                        outputWidth: 0,
                        outputHeight: 0,
                        estimatedBytes: totalBytes,
                        minBytes: totalMin,
                        maxBytes: totalMax,
                        usedImageSample: false
                    ))
                } else {
                    self.batchSizeEstimateState = .unavailable
                }
            }
        }
        batchEstimateTask = work
        validationQueue.asyncAfter(deadline: .now() + .milliseconds(80), execute: work)
    }

    func close() -> Bool {
        guard !running, !validating, !previewing else { return false }
        cancelBatchSizeEstimate(clearSizeCache: true)
        return job.started || job.mode == .perTargetFrozen || discardDraft()
    }

    func discardTask() -> Bool {
        guard !running, !validating, !previewing else { return false }
        cancelPendingX3fProbes()
        cancelBatchSizeEstimate(clearSizeCache: true)
        do {
            try journal.discard(job)
            let notice = consumeQuarantinedNotice()
            self.error = notice
            onDiscard()
            if let notice { onQuarantineOnDiscard(notice) }
            return true
        } catch {
            _ = journal.consumeQuarantinedError()
            self.error = error.localizedDescription
            return false
        }
    }

    func inspect(_ item: MacBatchExportItem) {
        guard !running else { return }
        closePreview()
        let cancellation = BatchCancellation()
        previewCancellation = cancellation
        let revision = UUID()
        previewRevision = revision; previewFile = item.input; preview = nil; previewing = true; error = nil
        let frozenJob = job
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [self] in
            defer { readerLease.end() }
            guard !cancellation.cancelled else { return }
            let result = Result { () -> RenderedImage? in
                try frozenJob.validate()
                guard try OriginalFileIdentity(item.input) == item.identity else { throw BatchExportFailure.changedInput }
                if frozenJob.mode == .perTargetFrozen {
                    guard try MacBatchExportItem.resourceKey(item.input) == item.resourceIdentifier else { throw BatchExportFailure.changedInput }
                }
                let snapshot: MacBatchFrozenSettings
                if frozenJob.mode == .uniformFrozen,let hdrPreparation {
                    snapshot=try hdrPreparation.prepare(item,ordinal:0,format:frozenJob.format,longEdge:frozenJob.longEdge)
                } else { snapshot=try frozenJob.snapshot(for:item, resolveX3fMode: resolveX3fMode) }
                if frozenJob.mode == .perTargetFrozen {
                    try snapshot.verifyLook()
                }
                if cancellation.cancelled { throw RenderError.aiCancelled }
                if engine == nil
                    || engine?.currentAIModelDirectory != RenderEngine.resolvedAIModelDirectory
                    || (usesDefaultMakeEngine && engine?.currentGPUMode != gpuModeBox.mode) {
                    engine = try makeEngine()
                }
                if snapshot.settings.activeAIDenoise {
                    let progress = AIPreparation { _, _, _ in }
                    cancellation.attach(progress)
                    defer { cancellation.attach(nil) }
                    try prepareAIOperation(engine!, item.input, snapshot.settings, progress)
                }
                if cancellation.cancelled { throw RenderError.aiCancelled }
                return try engine!.render(item.input, settings: snapshot.settings, lut: snapshot.look, edge: 1600)
            }
            DispatchQueue.main.async {
                guard self.previewRevision == revision, !cancellation.cancelled else { return }
                self.previewing = false
                switch result {
                case .success(let image): self.preview = image
                case .failure(let failure): self.error = failure.localizedDescription
                }
            }
        }
    }

    func closePreview() {
        previewCancellation.cancel()
        previewRevision=UUID(); previewing=false; preview=nil; previewFile=nil
    }

    func reveal(_ output: URL? = nil) {
        if let output { NSWorkspace.shared.activateFileViewerSelecting([output]) }
        else if let directory = job.outputDirectory { NSWorkspace.shared.open(directory) }
    }
}
