import RawLabKit
import RawLabNativeTypes
import Observation
import Photos
import PhotosUI
import SwiftUI
import UIKit

struct IOSCollectionBatchHandoff {
    private var pending: (model: BatchExportModel, automaticallyStart: Bool)?
    var hasPending: Bool { pending != nil }

    mutating func enqueue(_ model: BatchExportModel, automaticallyStart: Bool) {
        pending = (model, automaticallyStart)
    }

    mutating func cancelAutomaticStart() { pending?.automaticallyStart = false }

    mutating func promote(sceneIsActive: Bool, configure: (BatchExportModel) -> Void,
                          start: (BatchExportModel) -> Bool = { $0.start() }) -> BatchExportModel? {
        guard let entry = pending else { return nil }
        pending = nil
        configure(entry.model)
        if entry.automaticallyStart && sceneIsActive { _ = start(entry.model) }
        return entry.model
    }
}

@Observable
final class BatchExportModel {
    typealias JPEGWriter = (Data, String, BatchTarget, (String) throws -> Void) throws -> Void

    private(set) var job: BatchExportJob
    private(set) var isRunning = false
    private(set) var isPreparing = false
    private(set) var isStopping = false
    private(set) var isReady = false
    private(set) var fileExportURLs: [URL]?
    private(set) var fileExportStatus: FileExportStatus = .none
    var shouldPresentFileExport = false
    var validationMessage: String?
    private(set) var batchSizeEstimateState: JpegSizeEstimateState = .idle
    @ObservationIgnored private var batchEstimateGeneration = UUID()
    @ObservationIgnored private var batchEstimateTask: DispatchWorkItem?
    @ObservationIgnored private var batchTargetNativeSizes: [String: (width: Int, height: Int)] = [:]
    @ObservationIgnored var onDiscard: () -> Void = { }
    @ObservationIgnored var onUsage: (UsageEvent) -> Void = { _ in }
    @ObservationIgnored var onStart: ((UUID) -> Void)?

    @ObservationIgnored private let journalStore: BatchJournalStore?
    @ObservationIgnored private let jpegWriter: JPEGWriter?
    @ObservationIgnored let editPersistence: EditPersistence?
    @ObservationIgnored let queue = DispatchQueue(label: "com.rawlab.batch", qos: .userInitiated)
    @ObservationIgnored private let cancellation = NSLock()
    @ObservationIgnored private var didCancel = false
    @ObservationIgnored private var backgroundInterruption = false
    @ObservationIgnored private(set) var hdrPreparation: IOSHDRBatchPreparation?

    enum FileExportStatus: Equatable {
        case none
        case pending
        case exported
        case cancelled
    }

    init(source: BatchSourceSnapshot, editor: RawEditorViewModel) {
        var source = source
        source.lookName = source.settings.masterRecipe?.name ?? editor.availableLUTs.first { $0.id == source.settings.lutID }?.name ?? "中性"
        job = BatchExportJob(source: source, targets: [])
        jpegWriter = nil
        editPersistence = editor.editPersistence
        do { journalStore = try BatchJournalStore.appStore() }
        catch { journalStore = nil; validationMessage = L10n.format("任务未保存：%@", String(describing: error.localizedDescription)) }
        if source.settings.isHDREditing {
            job.outputFormat = .hdrJPEG
            hdrPreparation=IOSHDRBatchPreparation(source:source,editor:editor)
        }
        guard let journalStore else { return }
        let look = editor.lutURL(for: source.settings)
        var snapshot = job
        isPreparing = true
        queue.async { [weak self] in
            do {
                try BatchInputStore.prepare(&snapshot, look: look, root: journalStore.directory)
                try journalStore.save(snapshot)
                let prepared = snapshot
                DispatchQueue.main.async { self?.job = prepared; self?.isPreparing = false; self?.isReady = true; self?.scheduleBatchSizeEstimate() }
            } catch {
                let message = error.localizedDescription
                DispatchQueue.main.async { self?.validationMessage = message; self?.isPreparing = false }
            }
        }
    }

    init(job: BatchExportJob, journalStore: BatchJournalStore, jpegWriter: JPEGWriter? = nil,editor: RawEditorViewModel? = nil) {
        let recovered = job.outputFormat == .renderedDNG
            ? job.recovered()
            : job.recovered(assetExists: PhotoLibraryBatchWriter.assetExists)
        self.job = recovered
        self.journalStore = journalStore
        self.jpegWriter = jpegWriter
        self.editPersistence = editor?.editPersistence
        if job.source.settings.isHDREditing,let editor { hdrPreparation=IOSHDRBatchPreparation(source:job.source,editor:editor) }
        isReady = true
        validationMessage = recovered.globalError
        if recovered.outputFormat == .renderedDNG {
            let outputs = recovered.targets.compactMap(\.outputFileURL)
                .filter { FileManager.default.fileExists(atPath: $0.path) }
            fileExportURLs = outputs.isEmpty ? nil : outputs
            fileExportStatus = outputs.isEmpty ? .none : .pending
        }
        scheduleBatchSizeEstimate()
    }

    var selectedCount: Int { job.targets.count }
    var completedCount: Int { job.targets.filter { $0.status == .succeeded }.count }
    var failedCount: Int { job.targets.filter { $0.status == .failed }.count }
    var pendingCount: Int { job.targets.filter { [.pending, .cancelled, .processing].contains($0.status) }.count }
    var uncertainCount: Int { job.targets.filter { [.publishing, .needsConfirmation].contains($0.status) }.count }
    var canChangeTargets: Bool { job.settingsMode == .uniformFrozen && isReady && !isRunning && !isPreparing && job.status == .draft }
    var canStart: Bool { isReady && !isRunning && !isPreparing && journalStore != nil && pendingCount + failedCount > 0 }
    var stateTitle: String {
        if isPreparing { return L10n.text("正在准备照片…") }
        if isStopping { return L10n.text("正在停止…") }
        if isRunning { return L10n.text("正在导出") }
        switch job.status {
        case .cancelled: return L10n.text("导出已取消")
        case .interrupted: return L10n.text("导出已中断")
        case .completed: return L10n.text("导出完成")
        case .partialFailure: return L10n.text("部分照片导出失败")
        case .failed: return L10n.text("导出已停止")
        default: return L10n.text("批量导出")
        }
    }

    func addTargets(_ targets: [BatchTarget]) {
        guard canChangeTargets else { return }
        var existing = Set(job.targets.map(\.id))
        for target in targets where existing.insert(target.id).inserted { job.targets.append(target) }
        job.targets = OutputNameAllocator.assignUniqueNames(job.targets, suffix: job.outputFormat.suffix)
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func setFormat(_ format: BatchOutputFormat) {
        guard canChangeTargets else { return }
        let resolved = (job.source.settings.isHDREditing && format == .tiff) ? .hdrJPEG : format
        job.outputFormat = resolved
        if resolved == .renderedDNG {
            job.outputSharpening = nil
            job.exportColorSpace = nil
            job.includeLocation = nil
            job.includeSerialNumbers = nil
        }
        if resolved != .tiff {
            job.tiffCompression = nil
        }
        if !resolved.supportsExportColorSpace {
            job.exportColorSpace = nil
        }
        job.targets = OutputNameAllocator.assignUniqueNames(job.targets, suffix: resolved.suffix)
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func setOutputSharpening(_ level: OutputSharpening) {
        guard canChangeTargets, job.outputFormat != .renderedDNG else { return }
        job.outputSharpening = level == .off ? nil : level
        saveJournal()
    }

    func setTiffCompression(_ compression: TiffCompression) {
        guard canChangeTargets, job.outputFormat == .tiff else { return }
        job.tiffCompression = compression == .deflate ? nil : compression
        saveJournal()
    }

    func setExportColorSpace(_ colorSpace: ExportColorSpace) {
        guard canChangeTargets, !job.source.settings.isHDREditing, job.outputFormat.supportsExportColorSpace else { return }
        job.exportColorSpace = colorSpace == .sRGB ? nil : colorSpace
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func setJpegQuality(_ quality: Int) {
        guard canChangeTargets, job.outputFormat.supportsJpegQuality else { return }
        let clamped = ExportJPEGQuality.clamped(quality)
        job.jpegQuality = clamped == ExportJPEGQuality.defaultQuality ? nil : clamped
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func setIncludeLocation(_ value: Bool) {
        guard canChangeTargets, job.outputFormat != .renderedDNG else { return }
        job.includeLocation = value ? true : nil
        saveJournal()
    }

    func setIncludeSerialNumbers(_ value: Bool) {
        guard canChangeTargets, job.outputFormat != .renderedDNG else { return }
        job.includeSerialNumbers = value ? true : nil
        saveJournal()
    }

    func removeTarget(id: String) {
        guard canChangeTargets else { return }
        job.targets.removeAll { $0.id == id }
        batchTargetNativeSizes.removeValue(forKey: id)
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func setLongEdge(_ value: Int?) {
        guard canChangeTargets, ExportSize.isValid(value) else { return }
        job.longEdge = value
        saveJournal()
        scheduleBatchSizeEstimate()
    }

    func addPickerItems(_ items: [PhotosPickerItem]) async {
        guard canChangeTargets, let journalStore else { return }
        await MainActor.run { isPreparing = true; validationMessage = nil }
        let jobID = job.id
        var targets: [BatchTarget] = []
        var failures: [String] = []
        for item in items {
            let attemptID = UUID()
            var stage = "readPhotoLibrary"
            var context = ["entryPoint": "photos"]
            do {
                let file = try await PhotoImportFile.load(from: item)
                defer { PhotoImportFile.release(file.url) }
                context["sourceKind"] = file.isRaw ? "raw" : "raster"
                context["extension"] = ErrorDiagnostics.fileNameExtension(file.url)
                stage = "readIdentity"
                let resourceIdentifier = item.itemIdentifier
                let identity = try await perform {
                    try PhotoIdentity.cachedFallback(for: file.url, resourceIdentifier: resourceIdentifier)
                }
                stage = "prepareTarget"
                let target = try await prepareTarget(file, identity: identity, jobID: jobID,
                                                     journalStore: journalStore)
                targets.append(target)
            } catch {
                ErrorDiagnostics.log(error, operation: .batchExport, stage: stage, attemptID: attemptID, context: context)
                failures.append(L10n.format("所选照片：%@", error.localizedDescription))
            }
        }
        let loaded = targets, errors = failures
        await MainActor.run {
            isPreparing = false
            addTargets(loaded)
            if !errors.isEmpty { validationMessage = errors.joined(separator: "\n") }
        }
    }

    func addFiles(_ urls: [URL]) async {
        guard canChangeTargets, let journalStore else { return }
        await MainActor.run { isPreparing = true; validationMessage = nil }
        let jobID = job.id
        var targets: [BatchTarget] = []
        var failures: [String] = []
        for url in urls {
            let accessing = url.startAccessingSecurityScopedResource()
            defer { if accessing { url.stopAccessingSecurityScopedResource() } }
            let attemptID = UUID()
            var stage = "retainPickerSource"
            var context = ["entryPoint": "files", "securityScope": String(accessing)]
            context["extension"] = ErrorDiagnostics.fileNameExtension(url)
            do {
                let source = try await perform { try PhotoImportFile.retainSource(url) }
                defer { PhotoImportFile.release(source.url) }
                context["sourceKind"] = source.isRaw ? "raw" : "raster"
                stage = "readIdentity"
                let identity = try await perform { try PhotoIdentity.cachedFallback(for: source.url) }
                stage = "prepareTarget"
                targets.append(try await prepareTarget(source, identity: identity, jobID: jobID,
                                                       journalStore: journalStore))
            } catch {
                ErrorDiagnostics.log(error, operation: .batchExport, stage: stage, attemptID: attemptID, context: context)
                failures.append(L10n.format("所选照片：%@", error.localizedDescription))
            }
        }
        let loaded = targets, errors = failures
        await MainActor.run {
            isPreparing = false
            addTargets(loaded)
            if !errors.isEmpty { validationMessage = errors.joined(separator: "\n") }
        }
    }

    @discardableResult func start() -> Bool {
        onStart?(job.id)
        return run(failuresOnly: false)
    }
    @discardableResult func retryFailed() -> Bool { run(failuresOnly: true) }

    private func freezeHDRJob(_ draft: BatchExportJob,journal: BatchJournalStore) throws -> BatchExportJob {
        guard draft.settingsMode == .uniformFrozen,draft.source.settings.isHDREditing else { return draft }
        guard let hdrPreparation else { throw BatchExportError.global(L10n.text("当前照片的设置尚不可用。")) }
        var result=draft,owned=[URL](),published=false
        defer { if !published { for url in owned { try? FileManager.default.removeItem(at:url) } } }
        for index in result.targets.indices {
            if isCancellationRequested { throw CancellationError() }
            let prepared=try hdrPreparation.prepare(result.targets[index],ordinal:index,format:draft.outputFormat,longEdge:draft.longEdge,outputSharpening:draft.effectiveOutputSharpening,tiffCompression:draft.effectiveTiffCompression,exportColorSpace:.sRGB,jpegQuality:draft.effectiveJpegQuality,includeLocation:draft.effectiveIncludeLocation,includeSerialNumbers:draft.effectiveIncludeSerialNumbers)
            var frozen=prepared
            if let original=prepared.lookURL {
                let folder=try BatchInputStore.directory(for:draft.id,root:journal.directory).deletingLastPathComponent()
                let copy=folder.appendingPathComponent("hdr-look-\(prepared.lookSHA256 ?? UUID().uuidString).\(original.pathExtension)")
                if !FileManager.default.fileExists(atPath:copy.path){try FileManager.default.copyItem(at:original,to:copy)}
                owned.append(copy); frozen.lookURL=copy
            }
            try frozen.verifyFiles(input:result.targets[index].sourceURL)
            result.targets[index].frozen=frozen
        }
        result.version=2; result.settingsMode = .perTargetFrozen
        try result.validate(); try journal.save(result); published=true
        return result
    }

    private func run(failuresOnly: Bool) -> Bool {
        guard canStart, let journalStore else {
            if !isRunning && validationMessage == nil {
                validationMessage = L10n.text(selectedCount == 0 ? "尚未选择照片" : "正在准备照片…")
            }
            return false
        }
        var snapshot = job.outputFormat == .renderedDNG
            ? job.recovered()
            : job.recovered(assetExists: PhotoLibraryBatchWriter.assetExists)
        guard snapshot.settingsMode == .perTargetFrozen || !snapshot.source.settings.requiresLUTFile ||
                snapshot.source.lookURL.map({ FileManager.default.isReadableFile(atPath: $0.path) }) == true else {
            validationMessage = L10n.text("任务使用的外观文件不可用，请重新创建任务。")
            return false
        }
        if snapshot.settingsMode != .perTargetFrozen,
           snapshot.source.settings.isHDREditing,
           snapshot.outputFormat == .tiff {
            validationMessage = L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。")
            return false
        }
        if snapshot.settingsMode != .perTargetFrozen,
           !snapshot.source.settings.isHDREditing,
           snapshot.source.settings.processing.version == 4,
           let inputProfile = snapshot.source.settings.inputProfile,
           inputProfile.source == .dcpFile {
            do {
                _ = try CameraInputProfileLibrary.verifiedURL(for: inputProfile)
            } catch CameraInputProfileLibrary.LookupError.hashMismatch {
                validationMessage = L10n.text("相机输入配置文件内容已变更或校验失败，请重新导入。")
                return false
            } catch {
                validationMessage = L10n.text("找不到已导入的相机输入配置文件，请重新导入。")
                return false
            }
        }
        isRunning = true; isStopping = false; validationMessage = nil
        cancellation.lock(); didCancel = false; cancellation.unlock()
        backgroundInterruption = false
        let failedIDs = failuresOnly ? Set(snapshot.targets.filter { $0.status == .failed }.map(\.id)) : nil
        let succeededBefore = snapshot.targets.filter { $0.status == .succeeded }.count
        let attemptID = UUID()
        let diagnosticContext = ["outputFormat": snapshot.outputFormat.rawValue, "targetCount": String(snapshot.targets.count)]
        let logFailure: (Error, String) -> Void = { error, stage in
            ErrorDiagnostics.log(error, operation: .batchExport, stage: stage, attemptID: attemptID, context: diagnosticContext)
        }
        let resolveX3fMode = BatchExportJob.x3fModeResolver(store: editPersistence)
        queue.async { [self] in
            BatchPipelineBudget.recommendedConcurrencyProvider = { stage in
                Int(sony2fuji_executor_recommended_concurrency(stage))
            }
            let budget = BatchPipelineBudget.fromCoreExecutor()
            let attemptedLock = NSLock()
            var attempted = Set<String>()
            do {
                let runSnapshot = try freezeHDRJob(snapshot, journal: journalStore)
                let result: BatchExportJob
                if runSnapshot.outputFormat == .renderedDNG {
                    result = try BatchExportRunner.run(job: runSnapshot, journalStore: journalStore,
                        budget: budget,
                        render: { target, resolvedSettings in
                            return try self.renderDNG(target: target, settings: resolvedSettings,
                                                      look: runSnapshot.look(for: target),
                                                      longEdge: runSnapshot.longEdge(for: target), jobID: runSnapshot.id)
                        },
                        write: { file, name, _, checkpoint in
                            try BatchFileWriter.write(file: file, outputName: name,
                                                      jobID: runSnapshot.id, checkpoint: checkpoint)
                        },
                        cleanup: { file in try? FileManager.default.removeItem(at: file) },
                        shouldCancel: { self.isCancellationRequested },
                        didUpdate: { updated in
                            attemptedLock.withLock {
                                attempted.formUnion(updated.targets.filter { $0.status == .processing }.map(\.id))
                            }
                            DispatchQueue.main.async { self.job = updated }
                        },
                        onlyIDs: failedIDs, didFail: logFailure, resolveX3fMode: resolveX3fMode)
                } else if let jpegWriter {
                    result = try BatchExportRunner.run(job: runSnapshot, journalStore: journalStore,
                        budget: budget,
                        render: { target, resolvedSettings in
                            let itemFormat = target.frozen?.outputFormat ?? runSnapshot.outputFormat
                            let itemSharpening = target.frozen?.effectiveOutputSharpening ?? runSnapshot.effectiveOutputSharpening
                            let itemCompression = target.frozen?.effectiveTiffCompression ?? runSnapshot.effectiveTiffCompression
                            let itemColorSpace: ExportColorSpace = (!resolvedSettings.isHDREditing && itemFormat.supportsExportColorSpace)
                                ? (target.frozen?.effectiveExportColorSpace ?? runSnapshot.effectiveExportColorSpace) : .sRGB
                            let itemJpegQuality = target.frozen?.effectiveJpegQuality ?? runSnapshot.effectiveJpegQuality
                            let itemIncludeLocation = itemFormat != .renderedDNG && (target.frozen?.effectiveIncludeLocation ?? runSnapshot.effectiveIncludeLocation)
                            let itemIncludeSerials = itemFormat != .renderedDNG && (target.frozen?.effectiveIncludeSerialNumbers ?? runSnapshot.effectiveIncludeSerialNumbers)
                            return try self.renderDevelopPayload(target: target, settings: resolvedSettings,
                                                                 look: runSnapshot.look(for: target),
                                                                 longEdge: runSnapshot.longEdge(for: target), format: itemFormat,
                                                                 outputSharpening: itemSharpening,
                                                                 tiffCompression: itemCompression,
                                                                 exportColorSpace: itemColorSpace,
                                                                 jpegQuality: itemJpegQuality,
                                                                 includeLocation: itemIncludeLocation,
                                                                 includeSerialNumbers: itemIncludeSerials)
                        },
                        write: { payload, name, target, checkpoint in
                            let data = try self.encodeRenderPayload(payload)
                            try jpegWriter(data, name, target, checkpoint)
                        },
                        shouldCancel: { self.isCancellationRequested },
                        didUpdate: { updated in
                            attemptedLock.withLock {
                                attempted.formUnion(updated.targets.filter { $0.status == .processing }.map(\.id))
                            }
                            DispatchQueue.main.async { self.job = updated }
                        },
                        onlyIDs: failedIDs, didFail: logFailure, resolveX3fMode: resolveX3fMode)
                } else {
                    try PhotoLibraryBatchWriter.authorize()
                    result = try BatchExportRunner.run(job: runSnapshot, journalStore: journalStore,
                        budget: budget,
                        render: { target, resolvedSettings in
                            let itemFormat = target.frozen?.outputFormat ?? runSnapshot.outputFormat
                            let itemSharpening = target.frozen?.effectiveOutputSharpening ?? runSnapshot.effectiveOutputSharpening
                            let itemCompression = target.frozen?.effectiveTiffCompression ?? runSnapshot.effectiveTiffCompression
                            let itemColorSpace: ExportColorSpace = (!resolvedSettings.isHDREditing && itemFormat.supportsExportColorSpace)
                                ? (target.frozen?.effectiveExportColorSpace ?? runSnapshot.effectiveExportColorSpace) : .sRGB
                            let itemJpegQuality = target.frozen?.effectiveJpegQuality ?? runSnapshot.effectiveJpegQuality
                            let itemIncludeLocation = itemFormat != .renderedDNG && (target.frozen?.effectiveIncludeLocation ?? runSnapshot.effectiveIncludeLocation)
                            let itemIncludeSerials = itemFormat != .renderedDNG && (target.frozen?.effectiveIncludeSerialNumbers ?? runSnapshot.effectiveIncludeSerialNumbers)
                            return try self.renderDevelopPayload(target: target, settings: resolvedSettings,
                                                                 look: runSnapshot.look(for: target),
                                                                 longEdge: runSnapshot.longEdge(for: target), format: itemFormat,
                                                                 outputSharpening: itemSharpening,
                                                                 tiffCompression: itemCompression,
                                                                 exportColorSpace: itemColorSpace,
                                                                 jpegQuality: itemJpegQuality,
                                                                 includeLocation: itemIncludeLocation,
                                                                 includeSerialNumbers: itemIncludeSerials)
                        },
                        write: { payload, name, target, checkpoint in
                            let data = try self.encodeRenderPayload(payload)
                            try PhotoLibraryBatchWriter.write(data: data, outputName: name,
                                                              target: target, checkpoint: checkpoint)
                        },
                        shouldCancel: { self.isCancellationRequested },
                        didUpdate: { updated in
                            attemptedLock.withLock {
                                attempted.formUnion(updated.targets.filter { $0.status == .processing }.map(\.id))
                            }
                            DispatchQueue.main.async { self.job = updated }
                        },
                        onlyIDs: failedIDs, didFail: logFailure, resolveX3fMode: resolveX3fMode)
                }
                let failed = attemptedLock.withLock {
                    result.targets.filter { attempted.contains($0.id) && $0.status == .failed }.count
                }
                DispatchQueue.main.async {
                    self.job = result
                    if self.backgroundInterruption && result.status == .cancelled { self.job.status = .interrupted }
                    self.isRunning = false; self.isStopping = false
                    self.validationMessage = self.job.globalError
                    if result.outputFormat == .renderedDNG {
                        self.fileExportURLs = result.targets.compactMap(\.outputFileURL)
                            .filter { FileManager.default.fileExists(atPath: $0.path) }
                        if self.fileExportURLs?.isEmpty == false {
                            self.fileExportStatus = .pending
                            self.shouldPresentFileExport = result.status == .completed
                        }
                    }
                    self.saveJournal()
                    self.reportUsage(succeededBefore: succeededBefore, failed: failed)
                }
            } catch {
                let preparationFailed=snapshot.settingsMode == .uniformFrozen && snapshot.source.settings.isHDREditing && attempted.isEmpty
                logFailure(error, preparationFailed ? "prepare" : "run")
                let cancelled=error is CancellationError
                let recovered = snapshot.outputFormat == .renderedDNG
                    ? snapshot.recovered()
                    : snapshot.recovered(assetExists: PhotoLibraryBatchWriter.assetExists)
                let message = error.localizedDescription
                let failed = recovered.targets.filter { attempted.contains($0.id) && $0.status == .failed }.count
                DispatchQueue.main.async {
                    self.job = recovered
                    // 预检没有生成或发布任何目标，保留草稿可编辑，允许改格式/移除不兼容项。
                    self.job.status = preparationFailed ? (cancelled ? .cancelled : .draft) : .interrupted
                    self.job.globalError = message
                    self.validationMessage = message
                    self.isRunning = false; self.isStopping = false
                    self.saveJournal()
                    self.reportUsage(succeededBefore: succeededBefore, failed: failed)
                }
            }
        }
        return true
    }

    private func reportUsage(succeededBefore: Int, failed: Int) {
        let succeeded = max(0, job.targets.filter { $0.status == .succeeded }.count - succeededBefore)
        let outcome: UsageBatchOutcome
        switch job.status {
        case .completed: outcome = .completed
        case .partialFailure: outcome = .partial
        case .cancelled: outcome = .cancelled
        default: outcome = .interrupted
        }
        onUsage(.batchExportCompleted(succeeded: succeeded, failed: failed, outcome: outcome))
    }

    func cancel(forBackground: Bool = false) {
        guard isRunning else { return }
        isStopping = true
        backgroundInterruption = backgroundInterruption || forBackground
        cancellation.lock(); didCancel = true; cancellation.unlock()
    }

    var isCancellationRequested: Bool {
        cancellation.lock(); defer { cancellation.unlock() }
        return didCancel
    }

    func confirmPublication(id: String, saved: Bool) {
        guard !isRunning, !isPreparing else { return }
        if job.outputFormat == .renderedDNG {
            reconcileDNGFiles()
            return
        }
        guard let index = job.targets.firstIndex(where: { $0.id == id && $0.status == .needsConfirmation }) else { return }
        job.targets[index].status = saved ? .succeeded : .pending
        job.targets[index].errorMessage = nil
        if !saved { job.targets[index].outputAssetIdentifier = nil }
        if job.targets.allSatisfy({ $0.status == .succeeded }) { job.status = .completed }
        saveJournal()
    }

    func reconcilePublication() async {
        guard !isRunning, !isPreparing else { return }
        if job.outputFormat == .renderedDNG {
            await MainActor.run { reconcileDNGFiles() }
            return
        }
        let status = await PHPhotoLibrary.requestAuthorization(for: .readWrite)
        await MainActor.run {
            if status == .authorized || status == .limited {
                job = job.recovered(assetExists: PhotoLibraryBatchWriter.assetExists)
                saveJournal()
            } else { validationMessage = L10n.text("未获得相册读取权限，请手动核对保存结果，或在系统设置中授权。") }
        }
    }

    private func reconcileDNGFiles() {
        job = job.recovered()
        let outputs = job.targets.compactMap(\.outputFileURL)
            .filter { FileManager.default.fileExists(atPath: $0.path) }
        fileExportURLs = outputs.isEmpty ? nil : outputs
        fileExportStatus = outputs.isEmpty ? .none : .pending
        validationMessage = job.globalError
        saveJournal()
    }

    func presentFileExport() {
        guard fileExportURLs?.isEmpty == false else { return }
        shouldPresentFileExport = true
    }

    func finishFileExport(_ exported: Bool) {
        shouldPresentFileExport = false
        fileExportStatus = exported ? .exported : .cancelled
        // Q6（B1/B4）：渲染型 DNG 落沙盒不等于导出；用户在 picker 确认另存后才逐行
        // 登记证据（对齐单张 Files 导出 exported==true 口径），取消/未弹出不记账。
        guard job.outputFormat == .renderedDNG else { return }
        let exportedPaths = Set((fileExportURLs ?? []).map(\.path))
        ExportEvidenceStore.shared.record(contentIdentifiers: ExportEvidenceStore.renderedDNGEvidenceIdentifiers(
            exported: exported,
            candidates: job.targets.map { target in
                ExportEvidenceStore.EvidenceCandidate(contentIdentifier: target.identity.contentIdentifier,
                                                      succeeded: target.status == .succeeded,
                                                      outputFileURL: target.outputFileURL,
                                                      inPicker: target.outputFileURL.map { exportedPaths.contains($0.path) } == true)
            }))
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

        let targets = job.targets
        let anyEstimated = targets.contains { ($0.frozen?.outputFormat ?? job.outputFormat).supportsJpegSizeEstimation }
        guard job.outputFormat.supportsJpegSizeEstimation || anyEstimated, !targets.isEmpty else {
            batchSizeEstimateState = .idle
            return
        }

        batchSizeEstimateState = .estimating
        let snapshotJob = job
        let cachedSizes = batchTargetNativeSizes
        let resolveX3fMode = BatchExportJob.x3fModeResolver(store: editPersistence)

        let work = DispatchWorkItem { [weak self] in
            var probedSizes: [String: (width: Int, height: Int)] = [:]
            var totalBytes: UInt64 = 0
            var totalMin: UInt64 = 0
            var totalMax: UInt64 = 0
            var count = 0

            for target in targets {
                let itemFormat = target.frozen?.outputFormat ?? snapshotJob.outputFormat
                guard itemFormat.supportsJpegSizeEstimation else { continue }
                let itemSettings = target.frozen?.settings ?? (try? snapshotJob.settings(for: target, resolveX3fMode: resolveX3fMode)) ?? snapshotJob.source.settings
                let size: (width: Int, height: Int)?
                if let existing = cachedSizes[target.id] {
                    size = existing
                } else if let probed = JpegSizeEstimatorNative.probeNativeSize(
                    url: target.sourceURL,
                    geometry: itemSettings.geometrySettings,
                    processing: itemSettings.processing.core
                ) {
                    probedSizes[target.id] = probed
                    size = probed
                } else {
                    size = nil
                }
                guard let size else { continue }
                let itemQuality = target.frozen?.effectiveJpegQuality ?? snapshotJob.effectiveJpegQuality
                let itemLongEdge = target.frozen?.longEdge ?? snapshotJob.longEdge
                let itemColorSpace: ExportColorSpace = (!itemSettings.isHDREditing && itemFormat.supportsExportColorSpace)
                    ? (target.frozen?.effectiveExportColorSpace ?? snapshotJob.effectiveExportColorSpace) : .sRGB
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
                    count += 1
                }
            }

            DispatchQueue.main.async {
                guard let self, self.batchEstimateGeneration == generation else { return }
                for (id, size) in probedSizes {
                    self.batchTargetNativeSizes[id] = size
                }
                self.batchSizeEstimateState = count > 0
                    ? .ready(JpegSizeEstimate(outputWidth: 0, outputHeight: 0, estimatedBytes: totalBytes, minBytes: totalMin, maxBytes: totalMax, usedImageSample: false))
                    : .unavailable
            }
        }
        batchEstimateTask = work
        queue.asyncAfter(deadline: .now() + .milliseconds(80), execute: work)
    }

    @discardableResult func discard() -> Bool {
        guard !isRunning, !isPreparing, let journalStore else { return false }
        cancelBatchSizeEstimate(clearSizeCache: true)
        do { try journalStore.discard(id: job.id); onDiscard(); return true }
        catch { validationMessage = error.localizedDescription; return false }
    }

    struct Preview {
        let image: UIImage
        var hdr: HDRPresentation? = nil
    }
    func preview(target: BatchTarget) async throws -> Preview {
        guard !isRunning, !isPreparing else { throw BatchExportError.target(L10n.text("请等待当前任务完成。")) }
        let snapshot = job
        let resolveX3fMode = BatchExportJob.x3fModeResolver(store: editPersistence)
        return try await perform {
            try snapshot.validate()
            let prepared=snapshot.settingsMode == .uniformFrozen ? try self.hdrPreparation?.prepare(target,ordinal:0,format:snapshot.outputFormat,longEdge:snapshot.longEdge) : nil
            let targetSettings: RawSettings,look: URL?
            if let prepared { targetSettings=prepared.settings; look=prepared.lookURL }
            else { targetSettings=try snapshot.settings(for:target, resolveX3fMode: resolveX3fMode); look=try snapshot.look(for:target) }
            if snapshot.settingsMode == .perTargetFrozen { try target.frozen!.verifyFiles(input: target.sourceURL) }
            if targetSettings.requiresLUTFile && look.map({ FileManager.default.isReadableFile(atPath: $0.path) }) != true {
                throw BatchExportError.global(L10n.text("任务使用的外观文件不可用，请重新创建任务。"))
            }
            let processor = Sony2FujiProcessor()
            if targetSettings.isHDREditing,let hdr=targetSettings.hdr {
                let pair=try processor.processHDR(url:target.sourceURL,settings:hdr,previewLongEdge:1280,
                    processing:targetSettings.processing,rawDetail:targetSettings.rawDetail,proRAWDecodeVersion:targetSettings.proRAWDecodeVersion)
                let presentation=try HDRPresentation(pair)
                return Preview(image:UIImage(cgImage:presentation.sdrImage),hdr:presentation)
            }
            let result: Sony2FujiProcessor.ProcessResult
            if target.sourceKind == .raw {
                result = try processor.processRaw(url: target.sourceURL, settings: targetSettings,
                                                  previewLongEdge: 1280, lutURL: look)
            } else {
                let raster = try processor.loadRasterBuffer(url: target.sourceURL,previewLongEdge:1280)
                let buffer = try processor.processBuffer(buffer: raster.buffer, settings: targetSettings,
                                                         previewLongEdge: 1280, lutURL: look)
                result = Sony2FujiProcessor.ProcessResult(buffer: buffer, orientation: .up,
                                                          rawWhiteBalance: nil)
            }
            guard let image = processor.makeUIImage(from: result.buffer, orientation: result.orientation) else {
                throw BatchExportError.target(L10n.text("无法显示处理结果"))
            }
            return Preview(image:image)
        }
    }


    private func saveJournal() {
        // Q6（B1）：相册直出的批量导出成功逐条登记进导出证据账本（幂等，succeeded 才登记）；
        // 渲染型 DNG 落沙盒时不记账，改由 finishFileExport 在 picker 确认另存后登记。
        if job.outputFormat.publishesToPhotos {
            ExportEvidenceStore.shared.record(contentIdentifiers: job.targets
                .filter { $0.status == .succeeded }.compactMap(\.identity.contentIdentifier))
        }
        guard let journalStore else { return }
        do { try journalStore.save(job) }
        catch { validationMessage = L10n.format("任务未保存：%@", String(describing: error.localizedDescription)) }
    }
}
