import Foundation
import RawLabKit

struct PinejayCacheStats: Equatable, Sendable {
    let totalBytes: Int64
    let fileCount: Int
    let protectedBytes: Int64
    let protectedCount: Int
}

struct PinejayCachedOriginal: Equatable, Sendable {
    let url: URL
    let fingerprint: String
}

/// 松鸦原图磁盘缓存（位于 `~/Library/Caches/RawLab/PinejayOriginals/<library_id>/<fingerprint>.<ext>`）：
/// - 严格执行容量上限，按最久未访问（LRU）淘汰；
/// - 正在打开编辑的照片和 `PinejaySyncStore` 待发队列中尚未同步到松鸦的照片永不淘汰；
/// - 支持预下载无缝升级为前台下载并共享进度，以及快速取消后干净重下续传；
/// - 将无在途任务的残留 `.part` 半截文件计入体积并在清理/淘汰时回收。
actor PinejayOriginalCache {
    struct Entry: Codable, Equatable, Sendable {
        let libraryID: String
        let fingerprint: String
        let relativePath: String
        var bytes: Int64
        var lastAccessedAt: TimeInterval
        var isReferenceRender: Bool?

        var isReference: Bool {
            isReferenceRender == true || relativePath.contains("/ref-") || relativePath.hasPrefix("ref-")
        }
    }

    private struct IndexFile: Codable {
        var entries: [String: Entry]
    }

    private final class ProgressBroadcaster: @unchecked Sendable {
        private let lock = NSLock()
        private var lastReceived: Int64 = 0
        private var lastTotal: Int64 = 0
        private var hasProgress = false
        private var observers: [UUID: @Sendable (Int64, Int64) -> Void] = [:]

        func addObserver(_ id: UUID, _ cb: @escaping @Sendable (Int64, Int64) -> Void) {
            let snapshot: (Int64, Int64)? = lock.withLock {
                observers[id] = cb
                return hasProgress ? (lastReceived, lastTotal) : nil
            }
            if let (r, t) = snapshot { cb(r, t) }
        }

        func removeObserver(_ id: UUID) {
            _ = lock.withLock { observers.removeValue(forKey: id) }
        }

        func publish(received: Int64, total: Int64) {
            let callbacks: [@Sendable (Int64, Int64) -> Void] = lock.withLock {
                lastReceived = received
                lastTotal = total
                hasProgress = true
                return Array(observers.values)
            }
            for cb in callbacks { cb(received, total) }
        }
    }

    private final class InFlightDownload {
        let id = UUID()
        let key: String
        let stagingPartURL: URL
        let broadcaster: ProgressBroadcaster
        let task: Task<PinejayCachedOriginal, Error>
        var foregroundWaiters: Set<UUID> = []
        var prefetchWaiters: Set<UUID> = []
        var cancelling = false

        init(key: String, stagingPartURL: URL, broadcaster: ProgressBroadcaster, task: Task<PinejayCachedOriginal, Error>) {
            self.key = key
            self.stagingPartURL = stagingPartURL
            self.broadcaster = broadcaster
            self.task = task
        }
    }

    static var defaultDirectory: URL {
        FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/PinejayOriginals", isDirectory: true)
    }

    nonisolated let rootDirectory: URL
    private let syncStore: PinejaySyncStore
    private let cachedKeysLock = NSLock()
    nonisolated(unsafe) private var cachedKeysMirror: Set<String> = []
    nonisolated(unsafe) private var cachedMappingsMirror: [(url: URL, libraryID: String, fingerprint: String)] = []
    private var limitBytes: Int64
    private var entries: [String: Entry] = [:]
    private var activeKeys: Set<String> = []
    private var exportProtectedKeys: Set<String> = []
    private var collectionProtectedKeys: Set<String> = []
    private var batchJobProtectedKeys: Set<String> = []
    private var batchTransferProtectedKeys: Set<String> = []
    private var activeReferenceKey: String?
    private var fallbackProtectedKeys: Set<String> = []
    private var inFlight: [String: InFlightDownload] = [:]
    private var foregroundDownloads = 0

    init(
        directory: URL = PinejayOriginalCache.defaultDirectory,
        syncStore: PinejaySyncStore,
        limitBytes: Int64 = PinejayCacheLimitGB.gb10.bytes
    ) {
        self.rootDirectory = directory
        self.syncStore = syncStore
        self.limitBytes = max(1, limitBytes)
        let loaded = Self.loadAndReconcileIndex(root: directory)
        self.entries = loaded
        self.cachedKeysMirror = Set(loaded.filter { !$0.value.isReference }.keys)
        self.cachedMappingsMirror = loaded.values.filter { !$0.isReference }.map {
            (directory.appendingPathComponent($0.relativePath), $0.libraryID, $0.fingerprint)
        }
    }

    /// 供 `PinejayLibraryController.init` 启动时预填 `RemotePathRegistry`，确保重启后未点开过的缓存原图也能被正确识别。
    nonisolated func allCachedPathMappings() -> [(url: URL, libraryID: String, fingerprint: String)] {
        cachedKeysLock.withLock { cachedMappingsMirror }
    }

    /// 供 `PinejaySyncStore` 同步 O(1) 查询某张照片在本机是否有原图缓存（零磁盘 I/O、零 actor 跳转）。
    nonisolated func hasCachedOriginal(libraryID: String, fingerprint: String) -> Bool {
        guard !libraryID.isEmpty, !fingerprint.isEmpty else { return false }
        let key = Self.entryKey(libraryID: libraryID, fingerprint: fingerprint)
        return cachedKeysLock.withLock { cachedKeysMirror.contains(key) }
    }

    /// 判断某个通知路径是否位于松鸦原图缓存目录内（按当前实时解析结果比对原始与符号链接两种路径前缀，绝不把普通本地照片误判为缓存内文件）。
    nonisolated func isInsideCacheDirectory(path: String) -> Bool {
        let rawRoot = Self.directoryPrefix(rootDirectory.standardizedFileURL.path)
        let resolvedRoot = Self.directoryPrefix(rootDirectory.resolvingSymlinksInPath().standardizedFileURL.path)
        let rawPath = URL(fileURLWithPath: path).standardizedFileURL.path
        let resolvedPath = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
        return rawPath.hasPrefix(rawRoot)
            || rawPath.hasPrefix(resolvedRoot)
            || resolvedPath.hasPrefix(rawRoot)
            || resolvedPath.hasPrefix(resolvedRoot)
    }

    private func syncCachedKeysMirror() {
        let originalEntries = entries.filter { !$0.value.isReference }
        let keys = Set(originalEntries.keys)
        let root = rootDirectory
        let mappings = originalEntries.values.map {
            (root.appendingPathComponent($0.relativePath), $0.libraryID, $0.fingerprint)
        }
        cachedKeysLock.withLock {
            cachedKeysMirror = keys
            cachedMappingsMirror = mappings
        }
    }

    func markFallbackProtected(libraryID: String, fingerprint: String) {
        guard !libraryID.isEmpty, !fingerprint.isEmpty else { return }
        fallbackProtectedKeys.insert(Self.entryKey(libraryID: libraryID, fingerprint: fingerprint))
    }

    func setLimitBytes(_ bytes: Int64) {
        limitBytes = max(1, bytes)
        evictIfNeeded(reserveBytes: 0)
    }

    func setActive(libraryID: String?, fingerprint: String?) {
        activeKeys.removeAll()
        if let libraryID, let fingerprint, !libraryID.isEmpty, !fingerprint.isEmpty {
            activeKeys.insert(Self.entryKey(libraryID: libraryID, fingerprint: fingerprint))
        }
    }

    func addExportProtection(libraryID: String, fingerprint: String) {
        guard !libraryID.isEmpty, !fingerprint.isEmpty else { return }
        exportProtectedKeys.insert(Self.entryKey(libraryID: libraryID, fingerprint: fingerprint))
    }

    func removeExportProtection(libraryID: String, fingerprint: String) {
        guard !libraryID.isEmpty, !fingerprint.isEmpty else { return }
        exportProtectedKeys.remove(Self.entryKey(libraryID: libraryID, fingerprint: fingerprint))
    }

    func clearExportProtection() {
        exportProtectedKeys.removeAll()
    }

    /// 选片集合里的松鸦照片缓存保护（独立于相册导出保护，移出集合即放开）。
    func setCollectionProtection(_ items: [(libraryID: String, fingerprint: String)]) {
        collectionProtectedKeys = Set(items.compactMap { item in
            guard !item.libraryID.isEmpty, !item.fingerprint.isEmpty else { return nil }
            return Self.entryKey(libraryID: item.libraryID, fingerprint: item.fingerprint)
        })
    }

    /// 未完成批量导出任务里的松鸦照片缓存保护（独立于相册导出保护，任务完成或结束即放开）。
    func setBatchJobProtection(_ items: [(libraryID: String, fingerprint: String)]) {
        batchJobProtectedKeys = Set(items.compactMap { item in
            guard !item.libraryID.isEmpty, !item.fingerprint.isEmpty else { return nil }
            return Self.entryKey(libraryID: item.libraryID, fingerprint: item.fingerprint)
        })
    }

    /// 批量准备原图与粘贴/应用面板期间的松鸦照片缓存保护（面板关闭或取消即放开）。
    func addBatchTransferProtection(libraryID: String, fingerprint: String) {
        guard !libraryID.isEmpty, !fingerprint.isEmpty else { return }
        batchTransferProtectedKeys.insert(Self.entryKey(libraryID: libraryID, fingerprint: fingerprint))
    }

    func setBatchTransferProtection(_ items: [(libraryID: String, fingerprint: String)]) {
        batchTransferProtectedKeys = Set(items.compactMap { item in
            guard !item.libraryID.isEmpty, !item.fingerprint.isEmpty else { return nil }
            return Self.entryKey(libraryID: item.libraryID, fingerprint: item.fingerprint)
        })
    }

    func clearBatchTransferProtection() {
        batchTransferProtectedKeys.removeAll()
    }

    func setActiveReference(libraryID: String?, cacheKey: String?) {
        if let libraryID, let cacheKey, !libraryID.isEmpty, !cacheKey.isEmpty {
            activeReferenceKey = Self.referenceEntryKey(libraryID: libraryID, cacheKey: cacheKey)
        } else {
            activeReferenceKey = nil
        }
    }

    nonisolated func referenceCacheURL(libraryID: String, cacheKey: String) -> URL {
        let safeLib = PinejaySyncStore.sanitize(libraryID)
        let safeKey = PinejaySyncStore.sanitize(cacheKey.lowercased())
        return rootDirectory
            .appendingPathComponent(safeLib, isDirectory: true)
            .appendingPathComponent("ref-\(safeKey).jpg")
    }

    /// 将松鸦修好的参考成片下载并纳入与原图相同的缓存目录与容量上限（按 LRU 淘汰，不视为正在编辑的原图）。
    func ensureReferenceRenderCached(
        libraryID: String,
        cacheKey: String,
        downloadPath: String,
        acceptHeader: String?,
        expectedSize: Int64,
        client: PinejayClient
    ) async throws -> URL {
        try Task.checkCancellation()
        let entryKey = Self.referenceEntryKey(libraryID: libraryID, cacheKey: cacheKey)
        let destination = referenceCacheURL(libraryID: libraryID, cacheKey: cacheKey)
        if FileManager.default.fileExists(atPath: destination.path), Self.fileSize(at: destination) > 0 {
            touchReference(libraryID: libraryID, cacheKey: cacheKey, url: destination)
            return destination
        }

        evictIfNeeded(reserveBytes: max(0, expectedSize))
        let partURL = destination.appendingPathExtension("part")
        let savedURL = try await client.downloadReferenceRender(
            downloadPath: downloadPath,
            stagingPartURL: partURL,
            destination: destination,
            acceptHeader: acceptHeader
        )
        touchReference(libraryID: libraryID, cacheKey: cacheKey, url: savedURL)
        evictIfNeeded(reserveBytes: 0, excludingKey: entryKey)
        return savedURL
    }

    nonisolated func cacheURL(libraryID: String, fingerprint: String, fileName: String) -> URL {
        let safeLib = PinejaySyncStore.sanitize(libraryID)
        let safeFP = PinejaySyncStore.sanitize(fingerprint.lowercased())
        let rawExt = URL(fileURLWithPath: fileName).pathExtension.lowercased()
        let safeExt = PinejaySyncStore.sanitize(rawExt.isEmpty ? "bin" : rawExt)
        return rootDirectory
            .appendingPathComponent(safeLib, isDirectory: true)
            .appendingPathComponent("\(safeFP).\(safeExt)")
    }

    private func stagingPartURL(libraryID: String, file: PinejayPhotoFile, knownFingerprint: String?) -> URL {
        if let knownFingerprint, !knownFingerprint.isEmpty {
            return cacheURL(libraryID: libraryID, fingerprint: knownFingerprint, fileName: file.name)
                .appendingPathExtension("part")
        }
        let safeLib = PinejaySyncStore.sanitize(libraryID)
        let rawExt = URL(fileURLWithPath: file.name).pathExtension.lowercased()
        let safeExt = PinejaySyncStore.sanitize(rawExt.isEmpty ? "bin" : rawExt)
        return rootDirectory
            .appendingPathComponent(safeLib, isDirectory: true)
            .appendingPathComponent(".pending_file_\(file.id).\(safeExt).part")
    }

    func cachedURLIfPresent(libraryID: String, fingerprint: String, fileName: String) -> URL? {
        guard !fingerprint.isEmpty else { return nil }
        let url = cacheURL(libraryID: libraryID, fingerprint: fingerprint, fileName: fileName)
        guard FileManager.default.fileExists(atPath: url.path) else { return nil }
        touch(libraryID: libraryID, fingerprint: fingerprint, url: url)
        return url
    }

    func isForegroundBusy() -> Bool {
        foregroundDownloads > 0
    }

    /// 确保原图已缓存在本机并返回真实指纹与固定缓存路径。
    /// - 若后台预下载正好在下载同一张，直接挂载进度观察者并无缝升级为前台下载，不中断、不丢进度；
    /// - 若同键旧任务正在取消收尾（如快速 A -> B -> A），等待其关闭 `.part` 句柄后立即续传重下。
    func ensureCached(
        libraryID: String,
        file: PinejayPhotoFile,
        client: PinejayClient,
        isPrefetch: Bool,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void = { _, _ in }
    ) async throws -> PinejayCachedOriginal {
        let knownFP = (file.fingerprint?.trimmingCharacters(in: .whitespacesAndNewlines)).flatMap {
            $0.isEmpty ? nil : $0.lowercased()
        }
        let key = knownFP.map { Self.entryKey(libraryID: libraryID, fingerprint: $0) }
            ?? Self.entryKey(libraryID: libraryID, fingerprint: "pending_file_\(file.id)")

        while true {
            try Task.checkCancellation()

            if let knownFP, let cached = cachedURLIfPresent(libraryID: libraryID, fingerprint: knownFP, fileName: file.name) {
                return PinejayCachedOriginal(url: cached, fingerprint: knownFP)
            }

            if let existing = inFlight[key] {
                if existing.cancelling || existing.task.isCancelled {
                    // 等旧任务收尾关闭 .part 文件句柄并从 inFlight 移除，再重新发起续传
                    _ = try? await existing.task.value
                    if inFlight[key]?.id == existing.id {
                        inFlight.removeValue(forKey: key)
                    }
                    continue
                }
                return try await joinDownload(existing, isPrefetch: isPrefetch, onProgress: onProgress)
            }

            if isPrefetch && foregroundDownloads > 0 {
                throw CancellationError()
            }

            evictIfNeeded(reserveBytes: max(0, file.size))
            if isPrefetch {
                let currentTotal = totalDiskBytes()
                if currentTotal + max(0, file.size) > limitBytes {
                    throw CancellationError()
                }
            }

            let partURL = stagingPartURL(libraryID: libraryID, file: file, knownFingerprint: knownFP)
            let broadcaster = ProgressBroadcaster()
            let downloadPath = file.downloadURL
            let expectedSize = file.size
            let expectedFP = knownFP ?? ""
            let fileName = file.name

            let downloadTask = Task<PinejayCachedOriginal, Error>(priority: isPrefetch ? .background : .userInitiated) {
                let result = try await client.downloadOriginal(
                    downloadPath: downloadPath,
                    stagingPartURL: partURL,
                    expectedSize: expectedSize,
                    expectedFingerprint: expectedFP,
                    destinationForFingerprint: { computedFP in
                        self.cacheURL(libraryID: libraryID, fingerprint: computedFP, fileName: fileName)
                    },
                    onProgress: { received, total in
                        broadcaster.publish(received: received, total: total)
                    }
                )
                return PinejayCachedOriginal(url: result.url, fingerprint: result.fingerprint)
            }

            let flight = InFlightDownload(key: key, stagingPartURL: partURL, broadcaster: broadcaster, task: downloadTask)
            inFlight[key] = flight
            return try await joinDownload(flight, isPrefetch: isPrefetch, onProgress: onProgress, ownerLibraryID: libraryID)
        }
    }

    private func joinDownload(
        _ flight: InFlightDownload,
        isPrefetch: Bool,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void,
        ownerLibraryID: String? = nil
    ) async throws -> PinejayCachedOriginal {
        let waiterID = UUID()
        if isPrefetch {
            flight.prefetchWaiters.insert(waiterID)
        } else {
            flight.foregroundWaiters.insert(waiterID)
            foregroundDownloads += 1
            flight.broadcaster.addObserver(waiterID, onProgress)
        }

        do {
            let result = try await withTaskCancellationHandler {
                try await flight.task.value
            } onCancel: {
                Task { await self.cancelWaiter(waiterID, on: flight, isPrefetch: isPrefetch) }
            }
            finishWaiter(waiterID, on: flight, isPrefetch: isPrefetch, succeededResult: result, libraryID: ownerLibraryID)
            return result
        } catch {
            finishWaiter(waiterID, on: flight, isPrefetch: isPrefetch, succeededResult: nil, libraryID: ownerLibraryID)
            throw error
        }
    }

    private func cancelWaiter(_ waiterID: UUID, on flight: InFlightDownload, isPrefetch: Bool) {
        flight.broadcaster.removeObserver(waiterID)
        if isPrefetch {
            flight.prefetchWaiters.remove(waiterID)
        } else if flight.foregroundWaiters.remove(waiterID) != nil {
            foregroundDownloads = max(0, foregroundDownloads - 1)
        }
        // 只要还有前台等待者，就绝不取消底层下载；无前台等待者时（用户主动取消/切图，或仅剩预取被取消）才停掉任务
        if flight.foregroundWaiters.isEmpty && (!isPrefetch || flight.prefetchWaiters.isEmpty) {
            flight.cancelling = true
            flight.task.cancel()
        }
    }

    private func finishWaiter(
        _ waiterID: UUID,
        on flight: InFlightDownload,
        isPrefetch: Bool,
        succeededResult: PinejayCachedOriginal?,
        libraryID: String?
    ) {
        flight.broadcaster.removeObserver(waiterID)
        if isPrefetch {
            flight.prefetchWaiters.remove(waiterID)
        } else if flight.foregroundWaiters.remove(waiterID) != nil {
            foregroundDownloads = max(0, foregroundDownloads - 1)
        }
        if inFlight[flight.key]?.id == flight.id && flight.foregroundWaiters.isEmpty && flight.prefetchWaiters.isEmpty {
            inFlight.removeValue(forKey: flight.key)
        }
        if let result = succeededResult {
            let lib = libraryID ?? flight.key.split(separator: "/", maxSplits: 1).first.map(String.init) ?? "default"
            let finalKey = Self.entryKey(libraryID: lib, fingerprint: result.fingerprint)
            touch(libraryID: lib, fingerprint: result.fingerprint, url: result.url)
            evictIfNeeded(reserveBytes: 0, excludingKey: finalKey)
        }
    }

    func stats() -> PinejayCacheStats {
        reconcileMissingFiles()
        var total: Int64 = 0
        var protectedBytes: Int64 = 0
        var protectedCount = 0
        for (key, entry) in entries {
            total += entry.bytes
            if isProtected(key: key, entry: entry) {
                protectedBytes += entry.bytes
                protectedCount += 1
            }
        }
        for partURL in orphanPartFiles() {
            total += Self.fileSize(at: partURL)
        }
        return PinejayCacheStats(
            totalBytes: total,
            fileCount: entries.count,
            protectedBytes: protectedBytes,
            protectedCount: protectedCount
        )
    }

    /// 清理所有未受保护（非当前打开、且本机无编辑）的缓存原图以及无在途任务的半截 `.part`/`.etag` 文件。
    @discardableResult
    func clearEvictable() -> Int {
        reconcileMissingFiles()
        let fm = FileManager.default
        var removed = 0
        for (key, entry) in entries {
            if isProtected(key: key, entry: entry) { continue }
            let url = rootDirectory.appendingPathComponent(entry.relativePath)
            try? fm.removeItem(at: url)
            try? fm.removeItem(at: url.appendingPathExtension("part"))
            try? fm.removeItem(at: url.appendingPathExtension("etag"))
            entries.removeValue(forKey: key)
            removed += 1
        }
        syncCachedKeysMirror()
        for partURL in orphanPartFiles() {
            let etagURL = partURL.deletingPathExtension().appendingPathExtension("etag")
            try? fm.removeItem(at: partURL)
            try? fm.removeItem(at: etagURL)
            removed += 1
        }
        persistIndex()
        return removed
    }

    /// 供测试或按需触发：淘汰超出上限的孤儿 `.part` 与最久未访问条目，绝不删正在查看或本机已有编辑的文件。
    @discardableResult
    func evictIfNeeded(reserveBytes: Int64, excludingKey: String? = nil) -> Int {
        reconcileMissingFiles()
        var total = totalDiskBytes()
        guard total + reserveBytes > limitBytes else { return 0 }

        let fm = FileManager.default
        var removed = 0

        // 先回收无在途任务的残留 .part 半截文件
        for partURL in orphanPartFiles() {
            guard total + reserveBytes > limitBytes else { break }
            let size = Self.fileSize(at: partURL)
            let etagURL = partURL.deletingPathExtension().appendingPathExtension("etag")
            try? fm.removeItem(at: partURL)
            try? fm.removeItem(at: etagURL)
            total = max(0, total - size)
            removed += 1
        }

        guard total + reserveBytes > limitBytes else { return removed }

        let candidates = entries
            .filter { $0.key != excludingKey && !isProtected(key: $0.key, entry: $0.value) }
            .sorted { $0.value.lastAccessedAt < $1.value.lastAccessedAt }

        for (key, entry) in candidates {
            guard total + reserveBytes > limitBytes else { break }
            let url = rootDirectory.appendingPathComponent(entry.relativePath)
            try? fm.removeItem(at: url)
            try? fm.removeItem(at: url.appendingPathExtension("part"))
            try? fm.removeItem(at: url.appendingPathExtension("etag"))
            entries.removeValue(forKey: key)
            total -= entry.bytes
            removed += 1
        }
        if removed > 0 {
            syncCachedKeysMirror()
            persistIndex()
        }
        return removed
    }

    private func totalDiskBytes() -> Int64 {
        let completed = entries.values.reduce(Int64(0)) { $0 + $1.bytes }
        let partials = orphanPartFiles().reduce(Int64(0)) { $0 + Self.fileSize(at: $1) }
        return completed + partials
    }

    private func orphanPartFiles() -> [URL] {
        let fm = FileManager.default
        let activeParts = Set(inFlight.values.map { $0.stagingPartURL.standardizedFileURL.path })
        guard let libDirs = try? fm.contentsOfDirectory(
            at: rootDirectory,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else {
            return []
        }
        var found: [URL] = []
        for libDir in libDirs {
            guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                  let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: nil, options: []) else {
                continue
            }
            for file in files where file.pathExtension == "part" {
                if !activeParts.contains(file.standardizedFileURL.path) {
                    found.append(file)
                }
            }
        }
        return found
    }

    private func isProtected(key: String, entry: Entry) -> Bool {
        if entry.isReference {
            return activeReferenceKey == key
        }
        if activeKeys.contains(key) { return true }
        if exportProtectedKeys.contains(key) { return true }
        if collectionProtectedKeys.contains(key) { return true }
        if batchJobProtectedKeys.contains(key) { return true }
        if batchTransferProtectedKeys.contains(key) { return true }
        if fallbackProtectedKeys.contains(key) { return true }
        if inFlight[key] != nil { return true }
        return syncStore.hasPendingUpload(libraryID: entry.libraryID, fingerprint: entry.fingerprint)
    }

    private func touchReference(libraryID: String, cacheKey: String, url: URL) {
        let key = Self.referenceEntryKey(libraryID: libraryID, cacheKey: cacheKey)
        let bytes = Self.fileSize(at: url)
        let rel = Self.relativePath(of: url, under: rootDirectory)
        entries[key] = Entry(
            libraryID: libraryID,
            fingerprint: "ref-\(PinejaySyncStore.sanitize(cacheKey.lowercased()))",
            relativePath: rel,
            bytes: bytes,
            lastAccessedAt: Date().timeIntervalSince1970,
            isReferenceRender: true
        )
        syncCachedKeysMirror()
        persistIndex()
    }

    private func touch(libraryID: String, fingerprint: String, url: URL) {
        let key = Self.entryKey(libraryID: libraryID, fingerprint: fingerprint)
        let bytes = Self.fileSize(at: url)
        let rel = Self.relativePath(of: url, under: rootDirectory)
        entries[key] = Entry(
            libraryID: libraryID,
            fingerprint: fingerprint.lowercased(),
            relativePath: rel,
            bytes: bytes,
            lastAccessedAt: Date().timeIntervalSince1970
        )
        syncCachedKeysMirror()
        persistIndex()
    }

    private func reconcileMissingFiles() {
        let fm = FileManager.default
        var changed = false
        for (key, entry) in entries {
            let url = rootDirectory.appendingPathComponent(entry.relativePath)
            if !fm.fileExists(atPath: url.path) {
                entries.removeValue(forKey: key)
                changed = true
            }
        }
        if changed {
            syncCachedKeysMirror()
            persistIndex()
        }
    }

    private func persistIndex() {
        let fm = FileManager.default
        try? fm.createDirectory(at: rootDirectory, withIntermediateDirectories: true)
        let indexURL = rootDirectory.appendingPathComponent("cache-index.json")
        if let data = try? JSONEncoder().encode(IndexFile(entries: entries)) {
            try? data.write(to: indexURL, options: .atomic)
        }
    }

    private static func loadAndReconcileIndex(root: URL) -> [String: Entry] {
        let fm = FileManager.default
        var map: [String: Entry] = [:]
        let indexURL = root.appendingPathComponent("cache-index.json")
        if let data = try? Data(contentsOf: indexURL),
           let decoded = try? JSONDecoder().decode(IndexFile.self, from: data) {
            for (k, entry) in decoded.entries {
                let full = root.appendingPathComponent(entry.relativePath)
                if fm.fileExists(atPath: full.path) {
                    map[k] = entry
                }
            }
        }
        guard let libDirs = try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) else {
            return map
        }
        for libDir in libDirs {
            guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                  let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: [.contentModificationDateKey, .fileSizeKey], options: [.skipsHiddenFiles]) else {
                continue
            }
            let libID = libDir.lastPathComponent
            for file in files {
                let ext = file.pathExtension.lowercased()
                if ext == "part" || ext == "etag" || ext == "json" { continue }
                let stem = file.deletingPathExtension().lastPathComponent.lowercased()
                let isRef = stem.hasPrefix("ref-")
                let key = entryKey(libraryID: libID, fingerprint: stem)
                if map[key] == nil {
                    let vals = try? file.resourceValues(forKeys: [.contentModificationDateKey, .fileSizeKey])
                    let size = Int64(vals?.fileSize ?? 0)
                    let mtime = vals?.contentModificationDate?.timeIntervalSince1970 ?? 0
                    map[key] = Entry(
                        libraryID: libID,
                        fingerprint: stem,
                        relativePath: relativePath(of: file, under: root),
                        bytes: size,
                        lastAccessedAt: mtime,
                        isReferenceRender: isRef ? true : nil
                    )
                }
            }
        }
        return map
    }

    private static func directoryPrefix(_ path: String) -> String {
        path.hasSuffix("/") ? path : path + "/"
    }

    private static func entryKey(libraryID: String, fingerprint: String) -> String {
        "\(PinejaySyncStore.sanitize(libraryID))/\(PinejaySyncStore.sanitize(fingerprint.lowercased()))"
    }

    private static func referenceEntryKey(libraryID: String, cacheKey: String) -> String {
        entryKey(libraryID: libraryID, fingerprint: "ref-\(cacheKey.lowercased())")
    }

    private static func relativePath(of url: URL, under root: URL) -> String {
        let rootPath = root.standardizedFileURL.path
        let filePath = url.standardizedFileURL.path
        if filePath.hasPrefix(rootPath + "/") {
            return String(filePath.dropFirst(rootPath.count + 1))
        }
        return url.lastPathComponent
    }

    private static func fileSize(at url: URL) -> Int64 {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let num = attrs[.size] as? NSNumber else {
            return 0
        }
        return num.int64Value
    }
}
