import Foundation
import RawLabKit

/// 存放在 `Application Support/RawLab/Pinejay/local-edits/<library_id>/<fingerprint>.json` 的本机编辑镜像。
/// 作用有二：
/// 1) 标明哪些松鸦原图在本机有未写回的编辑，LRU 淘汰缓存时绝不删除；
/// 2) 即使系统清掉了 `Caches` 目录，重新下载原图后仍可按指纹自动接回本机编辑参数。
final class PinejayLocalEditMirror: @unchecked Sendable {
    static var defaultDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Pinejay/local-edits", isDirectory: true)
    }

    private let rootDirectory: URL
    private let lock = NSLock()
    private var editedIndex: [String: Set<String>] = [:] // libraryID -> fingerprints

    init(directory: URL = PinejayLocalEditMirror.defaultDirectory) {
        self.rootDirectory = directory
        rebuildIndex()
    }

    private func fileURL(libraryID: String, fingerprint: String) -> URL {
        let safeLib = Self.sanitize(libraryID)
        let safeFP = Self.sanitize(fingerprint.lowercased())
        return rootDirectory
            .appendingPathComponent(safeLib, isDirectory: true)
            .appendingPathComponent("\(safeFP).json")
    }

    private func rebuildIndex() {
        let fm = FileManager.default
        guard let libs = try? fm.contentsOfDirectory(at: rootDirectory, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) else {
            return
        }
        var next: [String: Set<String>] = [:]
        for libDir in libs {
            guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                  let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else {
                continue
            }
            var fps = Set<String>()
            for file in files where file.pathExtension == "json" {
                fps.insert(file.deletingPathExtension().lastPathComponent.lowercased())
            }
            if !fps.isEmpty {
                next[libDir.lastPathComponent] = fps
            }
        }
        lock.withLock { editedIndex = next }
    }

    func hasEdit(libraryID: String, fingerprint: String) -> Bool {
        let safeLib = Self.sanitize(libraryID)
        let safeFP = Self.sanitize(fingerprint.lowercased())
        return lock.withLock { editedIndex[safeLib]?.contains(safeFP) == true }
    }

    func protectedFingerprints(for libraryID: String) -> Set<String> {
        let safeLib = Self.sanitize(libraryID)
        return lock.withLock { editedIndex[safeLib] ?? [] }
    }

    func totalProtectedCount() -> Int {
        lock.withLock { editedIndex.values.reduce(0) { $0 + $1.count } }
    }

    func save(_ state: PhotoEditState?, libraryID: String, fingerprint: String) {
        let safeLib = Self.sanitize(libraryID)
        let safeFP = Self.sanitize(fingerprint.lowercased())
        let url = fileURL(libraryID: safeLib, fingerprint: safeFP)
        let fm = FileManager.default
        if let state {
            do {
                try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
                let encoder = JSONEncoder()
                encoder.outputFormatting = [.sortedKeys]
                let data = try encoder.encode(state)
                try data.write(to: url, options: .atomic)
                _ = lock.withLock { editedIndex[safeLib, default: []].insert(safeFP) }
            } catch {
                // 镜像写入失败不影响主编辑流程，但下一次提交会继续重试
            }
        } else {
            try? fm.removeItem(at: url)
            lock.withLock {
                editedIndex[safeLib]?.remove(safeFP)
                if editedIndex[safeLib]?.isEmpty == true {
                    editedIndex.removeValue(forKey: safeLib)
                }
            }
        }
    }

    func load(libraryID: String, fingerprint: String) -> PhotoEditState? {
        let url = fileURL(libraryID: libraryID, fingerprint: fingerprint)
        guard let data = try? Data(contentsOf: url) else { return nil }
        let decoder = JSONDecoder()
        decoder.userInfo[Adjustments.legacyFormatHintKey] = Adjustments.LegacyWireFlavor.mac
        return try? decoder.decode(PhotoEditState.self, from: data)
    }

    /// 当原图重新下载（系统清理 Caches 或手动清理后）时，若本机 `edits.db` 中该路径暂无匹配记录，
    /// 则按指纹将 `Application Support` 中镜像保存的编辑参数重新绑定到新的 `OriginalFileIdentity(cacheURL)`。
    @discardableResult
    func reconnectLocalEditIfNeeded(
        libraryID: String,
        fingerprint: String,
        cacheURL: URL,
        editStore: MacEditPersistence
    ) -> Bool {
        guard let mirrored = load(libraryID: libraryID, fingerprint: fingerprint) else { return false }
        if (try? editStore.state(for: cacheURL)) != nil {
            return false
        }
        do {
            try editStore.save(cacheURL, state: mirrored)
            return true
        } catch {
            return false
        }
    }

    private static func sanitize(_ raw: String) -> String {
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "-_"))
        let cleaned = raw.unicodeScalars.map { allowed.contains($0) ? Character($0) : "_" }
        let out = String(cleaned)
        return out.isEmpty ? "default" : out
    }
}

struct PinejayCacheStats: Equatable, Sendable {
    let totalBytes: Int64
    let fileCount: Int
    let protectedBytes: Int64
    let protectedCount: Int
}

/// 松鸦原图磁盘缓存（位于 `~/Library/Caches/RawLab/PinejayOriginals/<library_id>/<fingerprint>.<ext>`）：
/// - 严格执行容量上限，按最久未访问（LRU）淘汰；
/// - 正在打开编辑的照片和本机存在未写回编辑（`PinejayLocalEditMirror`）的照片永不淘汰；
/// - 区分前台下载与低优先级前后预取，避免预取抢占当前查看的照片。
actor PinejayOriginalCache {
    struct Entry: Codable, Equatable, Sendable {
        let libraryID: String
        let fingerprint: String
        let relativePath: String
        var bytes: Int64
        var lastAccessedAt: TimeInterval
    }

    private struct IndexFile: Codable {
        var entries: [String: Entry] // key: "\(libraryID)/\(fingerprint)"
    }

    static var defaultDirectory: URL {
        FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/PinejayOriginals", isDirectory: true)
    }

    private let rootDirectory: URL
    private let editMirror: PinejayLocalEditMirror
    private var limitBytes: Int64
    private var entries: [String: Entry] = [:]
    private var activeKeys: Set<String> = []
    private var inFlight: [String: Task<URL, Error>] = [:]
    private var foregroundDownloads = 0

    init(
        directory: URL = PinejayOriginalCache.defaultDirectory,
        editMirror: PinejayLocalEditMirror,
        limitBytes: Int64 = PinejayCacheLimitGB.gb10.bytes
    ) {
        self.rootDirectory = directory
        self.editMirror = editMirror
        self.limitBytes = max(1, limitBytes)
        self.entries = Self.loadAndReconcileIndex(root: directory)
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

    func cacheURL(libraryID: String, fingerprint: String, fileName: String) -> URL {
        let safeLib = Self.sanitize(libraryID)
        let safeFP = Self.sanitize(fingerprint.lowercased())
        let rawExt = URL(fileURLWithPath: fileName).pathExtension.lowercased()
        let safeExt = Self.sanitize(rawExt.isEmpty ? "bin" : rawExt)
        return rootDirectory
            .appendingPathComponent(safeLib, isDirectory: true)
            .appendingPathComponent("\(safeFP).\(safeExt)")
    }

    func cachedURLIfPresent(libraryID: String, fingerprint: String, fileName: String) -> URL? {
        let url = cacheURL(libraryID: libraryID, fingerprint: fingerprint, fileName: fileName)
        guard FileManager.default.fileExists(atPath: url.path) else { return nil }
        touch(libraryID: libraryID, fingerprint: fingerprint, url: url)
        return url
    }

    func isForegroundBusy() -> Bool {
        foregroundDownloads > 0
    }

    /// 确保原图已缓存在本机并返回固定路径。前台下载会优先执行；同指纹并发下载会自动复用同一在途任务。
    func ensureCached(
        libraryID: String,
        file: PinejayPhotoFile,
        client: PinejayClient,
        isPrefetch: Bool,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void = { _, _ in }
    ) async throws -> URL {
        let fp = (file.fingerprint?.isEmpty == false ? file.fingerprint! : "file_\(file.id)").lowercased()
        let destination = cacheURL(libraryID: libraryID, fingerprint: fp, fileName: file.name)
        let key = Self.entryKey(libraryID: libraryID, fingerprint: fp)

        if FileManager.default.fileExists(atPath: destination.path) {
            touch(libraryID: libraryID, fingerprint: fp, url: destination)
            return destination
        }

        if isPrefetch && foregroundDownloads > 0 {
            throw CancellationError()
        }

        if let existingTask = inFlight[key] {
            return try await existingTask.value
        }

        evictIfNeeded(reserveBytes: max(0, file.size))
        if isPrefetch {
            let currentTotal = entries.values.reduce(Int64(0)) { $0 + $1.bytes }
            if currentTotal + max(0, file.size) > limitBytes {
                throw CancellationError()
            }
        }

        if !isPrefetch { foregroundDownloads += 1 }
        let expectedFP = file.fingerprint ?? ""
        let expectedSize = file.size
        let downloadPath = file.downloadURL

        let task = Task<URL, Error>(priority: isPrefetch ? .background : .userInitiated) {
            try await client.downloadOriginal(
                downloadPath: downloadPath,
                to: destination,
                expectedSize: expectedSize,
                expectedFingerprint: expectedFP,
                onProgress: onProgress
            )
            return destination
        }
        inFlight[key] = task

        do {
            let url = try await withTaskCancellationHandler {
                try await task.value
            } onCancel: {
                task.cancel()
            }
            inFlight.removeValue(forKey: key)
            if !isPrefetch { foregroundDownloads = max(0, foregroundDownloads - 1) }
            touch(libraryID: libraryID, fingerprint: fp, url: url)
            evictIfNeeded(reserveBytes: 0, excludingKey: key)
            return url
        } catch {
            inFlight.removeValue(forKey: key)
            if !isPrefetch { foregroundDownloads = max(0, foregroundDownloads - 1) }
            throw error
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
        return PinejayCacheStats(
            totalBytes: total,
            fileCount: entries.count,
            protectedBytes: protectedBytes,
            protectedCount: protectedCount
        )
    }

    /// 清理所有未受保护（非当前打开、且本机无编辑）的缓存原图。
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
        persistIndex()
        return removed
    }

    /// 供测试或按需触发：淘汰超出上限的最久未访问条目，绝不删正在查看或本机已有编辑的文件。
    @discardableResult
    func evictIfNeeded(reserveBytes: Int64, excludingKey: String? = nil) -> Int {
        reconcileMissingFiles()
        var total = entries.values.reduce(Int64(0)) { $0 + $1.bytes }
        guard total + reserveBytes > limitBytes else { return 0 }

        let candidates = entries
            .filter { $0.key != excludingKey && !isProtected(key: $0.key, entry: $0.value) }
            .sorted { $0.value.lastAccessedAt < $1.value.lastAccessedAt }

        let fm = FileManager.default
        var removed = 0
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
        if removed > 0 { persistIndex() }
        return removed
    }

    private func isProtected(key: String, entry: Entry) -> Bool {
        if activeKeys.contains(key) { return true }
        if inFlight[key] != nil { return true }
        return editMirror.hasEdit(libraryID: entry.libraryID, fingerprint: entry.fingerprint)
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
        if changed { persistIndex() }
    }

    private func persistIndex() {
        let fm = FileManager.default
        try? fm.createDirectory(at: rootDirectory, withIntermediateDirectories: true)
        let indexURL = rootDirectory.appendingPathComponent("index.json")
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        if let data = try? encoder.encode(IndexFile(entries: entries)) {
            try? data.write(to: indexURL, options: .atomic)
        }
    }

    private static func loadAndReconcileIndex(root: URL) -> [String: Entry] {
        let fm = FileManager.default
        let indexURL = root.appendingPathComponent("index.json")
        var loaded: [String: Entry] = [:]
        if let data = try? Data(contentsOf: indexURL),
           let decoded = try? JSONDecoder().decode(IndexFile.self, from: data) {
            for (k, v) in decoded.entries {
                let url = root.appendingPathComponent(v.relativePath)
                if fm.fileExists(atPath: url.path) {
                    loaded[k] = v
                }
            }
        }
        // 扫描磁盘补齐未记入 index.json 的缓存文件
        if let libs = try? fm.contentsOfDirectory(at: root, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) {
            for libDir in libs {
                guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                      let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: [.contentModificationDateKey, .fileSizeKey], options: [.skipsHiddenFiles]) else {
                    continue
                }
                let libID = libDir.lastPathComponent
                for file in files {
                    let ext = file.pathExtension.lowercased()
                    if ext == "part" || ext == "etag" { continue }
                    let fp = file.deletingPathExtension().lastPathComponent.lowercased()
                    let key = entryKey(libraryID: libID, fingerprint: fp)
                    if loaded[key] == nil {
                        let vals = try? file.resourceValues(forKeys: [.contentModificationDateKey, .fileSizeKey])
                        loaded[key] = Entry(
                            libraryID: libID,
                            fingerprint: fp,
                            relativePath: relativePath(of: file, under: root),
                            bytes: Int64(vals?.fileSize ?? 0),
                            lastAccessedAt: (vals?.contentModificationDate ?? Date()).timeIntervalSince1970
                        )
                    }
                }
            }
        }
        return loaded
    }

    private static func entryKey(libraryID: String, fingerprint: String) -> String {
        "\(sanitize(libraryID))/\(sanitize(fingerprint.lowercased()))"
    }

    private static func relativePath(of url: URL, under root: URL) -> String {
        let stdRoot = root.standardizedFileURL.path
        let stdURL = url.standardizedFileURL.path
        if stdURL.hasPrefix(stdRoot + "/") {
            return String(stdURL.dropFirst(stdRoot.count + 1))
        }
        return url.lastPathComponent
    }

    private static func fileSize(at url: URL) -> Int64 {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let num = attrs[.size] as? NSNumber else { return 0 }
        return num.int64Value
    }

    private static func sanitize(_ raw: String) -> String {
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "-_"))
        let out = String(raw.unicodeScalars.map { allowed.contains($0) ? Character($0) : "_" })
        return out.isEmpty ? "default" : out
    }
}
