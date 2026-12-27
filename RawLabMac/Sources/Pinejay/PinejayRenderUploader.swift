import Foundation
import RawLabKit

/// 把修好的图传回松鸦：
/// - 编辑同步成功时 `PinejaySyncStore` 记下指纹和版本，这里一张一张渲染、上传；
/// - 切走的照片等画面静下来就做，正开着的那张要停手 10 秒；
/// - 用户拖滑块、导出、打开照片时立刻取消手上的渲染，静下来重做；
/// - 渲染哪一版以松鸦为准：先取松鸦当前的编辑，渲染它，再带着它的版本号上传。
@MainActor
final class PinejayRenderUploader {
    typealias RenderOperation = @Sendable (PinejayRenderRequest, AIPreparation) throws -> Void

    private enum Phase: Equatable {
        case idle
        case rendering(String)
        case uploading(String)
    }

    private static let maxVersionConflicts = 3

    private let client: PinejayClient
    private let connection: PinejayConnectionStore
    private let syncStore: PinejaySyncStore
    private let originalCache: PinejayOriginalCache
    private let temporaryDirectory: URL
    private let renderQueue = DispatchQueue(label: "rawlab.pinejay.render", qos: .utility)

    weak var model: EditorModel? { didSet { kick() } }
    var activeFingerprint: () -> String? = { nil }
    var isDownloadingOriginal: () -> Bool = { false }
    var isAlbumExportActive: () -> Bool = { false }
    var onStateChanged: () -> Void = {}
    var onUploaded: (_ photoID: Int) -> Void = { _ in }

    var idleDelay: TimeInterval = 10
    var quietDelay: TimeInterval = 1.5
    /// 内存紧张时等到这么久没人动再渲染。
    var lowMemoryDelay: TimeInterval = 60
    var renderOperation: RenderOperation = { try PinejayRenderJob.render($0, cancellation: $1) }

    private(set) var failure: String?
    private(set) var refusal: String?

    private var worker: Task<Void, Never>?
    private var workerID = UUID()
    private var phase = Phase.idle { didSet { if phase != oldValue { onStateChanged() } } }
    private var cancellation: AIPreparation?
    private var lastActivity = Date.distantPast
    private var deferred: Set<String> = []
    private var conflicts: [String: Int] = [:]
    /// 松鸦不收的“图库|指纹|版本”，这次运行里不再重试。
    private var refused: Set<String> = []

    init(
        client: PinejayClient,
        connection: PinejayConnectionStore,
        syncStore: PinejaySyncStore,
        originalCache: PinejayOriginalCache,
        temporaryDirectory: URL
    ) {
        self.client = client
        self.connection = connection
        self.syncStore = syncStore
        self.originalCache = originalCache
        self.temporaryDirectory = temporaryDirectory
        // 上次没来得及删的成品图
        try? FileManager.default.removeItem(at: temporaryDirectory)
    }

    // MARK: - 外部触发

    /// 底部显示的剩余张数。正开着的照片在等停手的 10 秒里不算，免得每次同步完都闪一下。
    var remainingCount: Int {
        let lib = connection.libraryID
        guard !lib.isEmpty else { return 0 }
        let active = activeFingerprint()
        return syncStore.pendingRenders(for: lib).keys.filter { fp in
            if phase == .rendering(fp) || phase == .uploading(fp) { return true }
            return fp != active && !deferred.contains(fp) && !syncStore.hasPendingUpload(libraryID: lib, fingerprint: fp)
        }.count
    }

    /// 用户正在操作，手上的渲染让路。
    func yieldToForeground() {
        lastActivity = Date()
        cancellation?.cancel()
    }

    func syncStateChanged() {
        if case .rendering(let fp) = phase, syncStore.hasPendingUpload(libraryID: connection.libraryID, fingerprint: fp) {
            cancellation?.cancel()
        }
        kick()
    }

    /// 一轮同步跑完（联网恢复、回到前台、点重试、重新连接都会走到）：失败过的再试。
    func resume() {
        failure = nil
        deferred.removeAll()
        kick()
        onStateChanged()
    }

    /// 断开或换了松鸦：停下手上的活，没传完的留在原来图库名下。
    func stop() {
        worker?.cancel()
        worker = nil
        workerID = UUID()
        cancellation?.cancel()
        failure = nil
        refusal = nil
        deferred.removeAll()
        conflicts.removeAll()
        phase = .idle
    }

    /// 打开一张修过的照片，松鸦上却没有它的成品图、或者成品图是旧的，就补一张。
    func enqueueIfOutdated(libraryID: String, fingerprint: String, detail: PinejayPhotoDetail) {
        guard detail.supportsRender,
              !syncStore.isReadOnly(libraryID: libraryID, fingerprint: fingerprint),
              !syncStore.hasPendingUpload(libraryID: libraryID, fingerprint: fingerprint),
              let base = syncStore.appliedBase(libraryID: libraryID, fingerprint: fingerprint),
              base.version > 0, base.stateJSON != nil,
              !isUpToDate(detail.render) else { return }
        syncStore.updatePendingRenders(for: libraryID) { $0[fingerprint] = base.version }
        kick()
    }

    // MARK: - 逐张处理

    func kick() {
        let lib = connection.libraryID
        guard worker == nil, failure == nil, model != nil, connection.isConnected,
              !syncStore.pendingRenders(for: lib).isEmpty else { return }
        deferred.removeAll()
        conflicts.removeAll()
        let id = UUID()
        workerID = id
        worker = Task { @MainActor [weak self] in
            while !Task.isCancelled, let pause = await self?.step(libraryID: lib) {
                if pause > 0 { try? await Task.sleep(nanoseconds: UInt64(pause * 1_000_000_000)) }
            }
            guard let self, self.workerID == id else { return }
            self.worker = nil
            self.onStateChanged()
        }
    }

    /// 做一步，返回下一步之前要等多久；没有能做的返回 nil。
    private func step(libraryID lib: String) async -> TimeInterval? {
        guard model != nil, connection.isConnected, connection.libraryID == lib, failure == nil,
              let fp = nextFingerprint(libraryID: lib) else { return nil }
        guard isQuiet(for: fp) else { return min(0.25, max(0.02, quietDelay)) }
        let result: Result<Void, Error>
        do { result = .success(try await process(fp, libraryID: lib)) } catch { result = .failure(error) }
        // stop() 已经接管了状态，迟到的结果不能再写进去
        guard !Task.isCancelled else { return nil }
        switch result {
        case .success:
            break
        case .failure(is CancellationError):
            // 预下载给前台让路，或者缓存放不下
            deferred.insert(fp)
        case .failure(PinejayAPIError.libraryChanged):
            return nil
        case .failure(PinejayAPIError.serverTooOld):
            // 旧版松鸦没有收成品图的接口；升级后再打开照片会补传
            syncStore.updatePendingRenders(for: lib) { $0.removeAll() }
        case .failure(let error):
            failure = error.localizedDescription
        }
        phase = .idle
        return 0
    }

    private func nextFingerprint(libraryID lib: String) -> String? {
        let active = activeFingerprint()
        let ready = syncStore.pendingRenders(for: lib).keys.filter {
            !deferred.contains($0) && !syncStore.hasPendingUpload(libraryID: lib, fingerprint: $0)
        }.sorted()
        return ready.first { $0 != active } ?? ready.first
    }

    private func isQuiet(for fp: String) -> Bool {
        guard let model, !model.exporting, !model.importing, !model.busy, !model.autoExposing,
              !model.scheduler.interacting, !model.aiState.isRunning, !isDownloadingOriginal(),
              !isAlbumExportActive() else { return false }
        let still = Date().timeIntervalSince(lastActivity)
        guard still >= (fp == activeFingerprint() ? idleDelay : quietDelay) else { return false }
        return still >= lowMemoryDelay || MacWarmPhotoSessionCache.hasHeadroom(forPrefetch: true)
    }

    private func isUpToDate(_ render: PinejayPhotoRender?) -> Bool {
        guard let render, render.current else { return false }
        return render.full || !connection.sendsFullSizeRender
    }

    private func process(_ fp: String, libraryID lib: String) async throws {
        let match: PinejayFileMatch
        switch try await client.lookUpFile(fingerprint: fp, expectedLibraryID: lib) {
        case .found(let found): match = found
        case .indexing: deferred.insert(fp); return
        case .missing: return drop(fp, libraryID: lib)
        }
        let detail = try await client.fetchPhotoDetail(id: match.photoID, expectedLibraryID: lib)
        guard detail.supportsRender else { throw PinejayAPIError.serverTooOld }
        let edit = try await client.fetchFileEdit(fileID: match.fileID, expectedLibraryID: lib)
        guard let file = detail.files.first(where: { $0.id == match.fileID && $0.fingerprint?.lowercased() == fp }),
              edit.fingerprint == fp, edit.version > 0, !edit.cleared, let stateJSON = edit.stateJSON,
              !syncStore.isReadOnly(libraryID: lib, fingerprint: fp),
              case .decoded(let state) = PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: edit.unknownSlicesJSON) else {
            return drop(fp, libraryID: lib)
        }
        // 详情里的成品图只说主编辑文件的那一张
        if detail.preferredFile()?.id == file.id, isUpToDate(detail.render) { return drop(fp, libraryID: lib) }
        let refusedKey = "\(lib)|\(fp)|\(edit.version)"
        guard !refused.contains(refusedKey) else { return drop(fp, libraryID: lib) }
        syncStore.updatePendingRenders(for: lib) { $0[fp] = edit.version }

        let original = try await originalCache.ensureCached(libraryID: lib, file: file, client: client, isPrefetch: true)
        // 等网络的工夫用户可能又动了，回到上一层重新等
        guard connection.libraryID == lib, isQuiet(for: fp), let model, let store = model.editStore,
              !syncStore.hasPendingUpload(libraryID: lib, fingerprint: fp) else { return }

        let full = connection.sendsFullSizeRender
        let output = temporaryDirectory.appendingPathComponent("\(UUID().uuidString).jpg")
        defer { try? FileManager.default.removeItem(at: output) }
        try FileManager.default.createDirectory(at: temporaryDirectory, withIntermediateDirectories: true)
        let request = PinejayRenderRequest(
            original: original.url, state: state, store: store, films: model.films, gpuMode: model.desiredEngineGPUMode,
            longEdge: full ? nil : PinejayRenderJob.previewLongEdge, output: output
        )
        switch await render(request, fingerprint: fp, tracker: model.aiModelAccessTracker) {
        case .success: break
        case .failure where cancellation?.isCancelled == true: return
        case .failure(let error):
            guard FileManager.default.fileExists(atPath: original.url.path) else { deferred.insert(fp); return }
            return giveUp(fp, libraryID: lib, fileName: file.name, reason: error.localizedDescription, error: error as NSError)
        }

        guard !Task.isCancelled, connection.libraryID == lib else { return }
        phase = .uploading(fp)
        let bytes = (try? output.resourceValues(forKeys: [.fileSizeKey]).fileSize).map(Int64.init) ?? 0
        let outcome: PinejayRenderUploadOutcome = bytes > PinejayClient.renderUploadLimitBytes
            ? .refused(L10n.text("图片超过松鸦能收的大小（80 MB）。"))
            : try await client.putRender(fingerprint: fp, version: edit.version, full: full, file: output, expectedLibraryID: lib)
        switch outcome {
        case .stored:
            refusal = nil
            // 上传时用户又改了、新版本也同步了，记录的版本就不是这一版，留着再传
            syncStore.updatePendingRenders(for: lib) { if $0[fp] == edit.version { $0[fp] = nil } }
            onUploaded(match.photoID)
        case .versionChanged:
            conflicts[fp, default: 0] += 1
            if conflicts[fp, default: 0] >= Self.maxVersionConflicts { deferred.insert(fp) }
        case .editMissing:
            drop(fp, libraryID: lib)
        case .refused(let reason):
            refused.insert(refusedKey)
            giveUp(fp, libraryID: lib, fileName: file.name, reason: reason, error: nil)
        }
    }

    private func render(
        _ request: PinejayRenderRequest,
        fingerprint: String,
        tracker: AIModelAccessTracker
    ) async -> Result<Void, Error> {
        let token = AIPreparation { _, _, _ in }
        cancellation = token
        phase = .rendering(fingerprint)
        let lease = tracker.beginReader()
        defer { lease.end() }
        let operation = renderOperation
        return await withCheckedContinuation { continuation in
            renderQueue.async {
                continuation.resume(returning: Result { try autoreleasepool { try operation(request, token) } })
            }
        }
    }

    private func drop(_ fp: String, libraryID: String) {
        syncStore.updatePendingRenders(for: libraryID) { $0[fp] = nil }
    }

    private func giveUp(_ fp: String, libraryID: String, fileName: String, reason: String, error: NSError?) {
        drop(fp, libraryID: libraryID)
        refusal = L10n.format("“%@”修好的图没能传回松鸦：%@", fileName, reason)
        let recorded = error ?? NSError(domain: "com.rawlab.mac.pinejay", code: 1002, userInfo: [NSLocalizedDescriptionKey: reason])
        DiagnosticCenter.appErrorDiagnostics.record(recorded, operation: .photoExport, stage: "pinejay.render")
    }
}
