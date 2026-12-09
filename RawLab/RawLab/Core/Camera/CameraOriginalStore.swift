import RawLabKit
import Foundation
import CryptoKit
import Darwin

enum CameraTransferPhase: String, Codable { case queued, downloading, prepared, saved, interrupted, failed }
enum CameraTransferFailureKind: String, Codable {
    case transient
    case headerInvalid
    case ptpObjectError
    case jpegProcessing
    case jpegGainMapAdjustment
    case importRecoveryRequired
    case other

    var requiresNewImport: Bool {
        switch self {
        case .jpegProcessing, .jpegGainMapAdjustment, .importRecoveryRequired:
            return true
        case .transient, .headerInvalid, .ptpObjectError, .other:
            return false
        }
    }
}
enum CameraOriginalAvailability: String, Codable { case prepared, available, missing, changed, unavailable }
struct CameraTransferItem: Codable, Identifiable {
    let id: UUID
    let asset: CameraAssetSnapshot
    var phase: CameraTransferPhase = .queued
    var sourceID: UUID?
    var digest: String?
    var sourceDigest: String?
    var failure: String?
    var failureKind: CameraTransferFailureKind?
    var reused: Bool?
}
struct CameraTransferJob: Codable, Identifiable {
    typealias BoundItem = (item: CameraTransferItem, asset: CameraRemoteAsset)
    let id: UUID
    let camera: CameraDeviceIdentity
    let connectionKey: String
    let createdAt: Date
    var items: [CameraTransferItem]
    var incremental: CameraIncrementalPlan?
    var dismissed: Bool?
    var listingOwner: UUID?
    var jpeg: CameraJPEGOptions? = nil
    var originalListingOwner: UUID? { listingOwner ?? incremental?.owner }
    var complete: Bool { items.allSatisfy { $0.phase == .saved } }
    var savedCount: Int { items.filter { $0.phase == .saved }.count }
    var failedItems: [CameraTransferItem] { items.filter { $0.phase == .failed } }
    var pendingItems: [CameraTransferItem] { items.filter { $0.phase != .saved && $0.phase != .failed } }
    var itemLimit: Int { incremental == nil ? 64 : CameraIncrementalScan.maximumAssets }
    var effectiveJPEGOptions: CameraJPEGOptions? {
        let options = jpeg ?? incremental?.jpeg
        return options?.adjust == true ? options : nil
    }
    func jpegOptions(for asset: CameraAssetSnapshot) -> CameraJPEGOptions? {
        asset.kind == "JPEG" ? effectiveJPEGOptions : nil
    }

    func matches(camera device: CameraDeviceIdentity, connectionKey: String, allowAlternateConnection: Bool = true) -> Bool {
        let serial = camera.serial.trimmingCharacters(in: .whitespacesAndNewlines)
        let verifiedSerial = !serial.isEmpty && serial.contains { $0 != "0" }
        return camera.manufacturer == device.manufacturer && camera.model == device.model &&
            serial == device.serial.trimmingCharacters(in: .whitespacesAndNewlines) &&
            (self.connectionKey == connectionKey || (allowAlternateConnection && verifiedSerial))
    }

    func pendingAssets(device: CameraDeviceIdentity, connectionKey: String, assets: [CameraRemoteAsset],
                       allowAlternateConnection: Bool) throws -> [BoundItem] {
        let recoveryError: CameraProtocolError = allowAlternateConnection ? .importRecoveryRequired : .tetherRecoveryRequired
        guard matches(camera: device, connectionKey: connectionKey, allowAlternateConnection: allowAlternateConnection)
        else { throw recoveryError }
        let bound = bindToListing(assets)
        return try pendingItems.map { item in
            guard let asset = bound[item.id] else { throw recoveryError }
            return (item, asset)
        }
    }

    func requiresNewImport(connected: Bool, listingComplete: Bool = true, assets: [CameraRemoteAsset]) -> Bool {
        let bound = (connected && listingComplete) ? bindToListing(assets) : [:]
        return pendingItems.contains { item in
            if connected {
                if listingComplete && bound[item.id] == nil {
                    return true
                }
            } else if item.sourceDigest == nil {
                return true
            }
            if let kind = item.failureKind {
                return kind.requiresNewImport
            }
            // Legacy persisted-manifest fallback when failureKind is absent on pre-I-N5 jobs.
            return item.failure == CameraProtocolError.jpegProcessing.errorDescription ||
                item.failure == CameraProtocolError.jpegGainMapAdjustment.errorDescription ||
                item.failure == CameraProtocolError.importRecoveryRequired.errorDescription
        }
    }
}
struct CameraStoredOriginal: Codable, Identifiable {
    let id: UUID
    let name: String
    let size: UInt64
    let digest: String
    let savedAt: Date
    var availability: CameraOriginalAvailability = .prepared
    var jpegSource: CameraJPEGSource?
    var photoLibraryAssetID: String? = nil
}
struct CameraTetherRecord: Codable, Identifiable {
    static let maximumFilesPerTransfer = 64
    static let maximumBytesPerTransfer: UInt64 = 2 << 30

    let id: UUID
    let camera: CameraDeviceIdentity
    let connectionKey: String
    var baseline: Set<String>
    // 重连后的句柄可能变化，保留其与旧任务条目的对应关系。没有摘要的离线文件不记录对应项。
    var reboundItems: [String: UUID]?
    var jobIDs: [UUID] = []
    var shutterRequestedAt: Date?
    var shutterOwner: UUID?
    var shutterAcknowledged = false
    var shutterJobs: [UUID] = []
}
struct CameraOriginalManifest: Codable {
    var version = 1
    var jobs: [CameraTransferJob] = []
    var originals: [CameraStoredOriginal] = []
    var tether: CameraTetherRecord?
    var skippedAssets: [String: [CameraAssetSnapshot]]?
    var canResumeTether: Bool { tetherRecoveryInputs != nil }

    static func cameraBucket(device: CameraDeviceIdentity, connectionKey: String) -> String {
        let serial = device.serial.trimmingCharacters(in: .whitespacesAndNewlines)
        let verifiedSerial = !serial.isEmpty && serial.contains { $0 != "0" }
        return device.stableKey + (verifiedSerial ? "" : "|" + connectionKey)
    }

    func skippedAssets(for device: CameraDeviceIdentity, connectionKey: String) -> [CameraAssetSnapshot] {
        skippedAssets?[Self.cameraBucket(device: device, connectionKey: connectionKey)] ?? []
    }

    // 首页和恢复使用同一份本地证据。卡内清单及原件字节仍须重连后核对。
    fileprivate var tetherRecoveryInputs: (record: CameraTetherRecord, jobs: [CameraTransferJob], digests: [UUID: String])? {
        guard let tether, tether.camera.supportsMobileContents || tether.camera.supportsLegacyContents,
              !tether.camera.serial.isEmpty || tether.connectionKey.hasPrefix("BLE:") || tether.connectionKey.hasPrefix("SSID:"),
              !tether.baseline.isEmpty, !tether.jobIDs.isEmpty,
              tether.jobIDs.count <= CameraTetherRecord.maximumFilesPerTransfer else { return nil }

        let ids = Set(tether.jobIDs)
        guard ids.count == tether.jobIDs.count else { return nil }
        let byID = Dictionary(grouping: jobs.lazy.filter { ids.contains($0.id) }, by: \.id)
        var registeredJobs: [CameraTransferJob] = []
        for id in tether.jobIDs {
            guard let matches = byID[id], matches.count == 1, let job = matches.first,
                  job.incremental == nil, !job.items.isEmpty,
                  job.matches(camera: tether.camera, connectionKey: tether.connectionKey, allowAlternateConnection: false)
            else { return nil }
            registeredJobs.append(job)
        }
        let items = registeredJobs.flatMap(\.items)
        guard items.count <= CameraTetherRecord.maximumFilesPerTransfer,
              items.allSatisfy({ $0.asset.transferable }),
              items.reduce(0, { $0 + $1.asset.size }) <= CameraTetherRecord.maximumBytesPerTransfer,
              Set(items.map(\.asset.withoutLocator)).count == items.count
        else { return nil }

        var digests: [UUID: String] = [:]
        for item in items {
            // 旧联机任务保存的是原件，其已保存摘要也可用于校验源字节。
            guard let digest = item.sourceDigest ?? (item.phase == .saved ? item.digest : nil),
                  CameraOriginalStore.validDigest(digest), digests.updateValue(digest, forKey: item.id) == nil
            else { return nil }
        }
        let registered = Dictionary(grouping: items, by: \.asset.key)
        var covered = Set<UUID>()
        for key in tether.baseline {
            let original = registered[key]
            guard let id = tether.reboundItems?[key] ?? (original?.count == 1 ? original?.first?.id : nil),
                  digests[id] != nil, covered.insert(id).inserted else { return nil }
        }
        return (tether, registeredJobs, digests)
    }

    func pendingIncrementalJob(device: CameraDeviceIdentity, connectionKey: String) -> CameraTransferJob? {
        jobs.last {
            $0.incremental != nil && !$0.complete && $0.dismissed != true &&
                $0.matches(camera: device, connectionKey: connectionKey)
        }
    }

    func savedIncrementalKeys(owner: UUID, jpeg: CameraJPEGOptions) -> Set<String> {
        let targetJPEG = jpeg.adjust ? jpeg : nil
        return Set(jobs.lazy.filter { $0.incremental != nil && $0.originalListingOwner == owner }.flatMap { job in
            job.items.compactMap { item in
                guard item.phase == .saved, item.asset.kind == "RAW" || job.effectiveJPEGOptions == targetJPEG
                else { return nil }
                return item.asset.key
            }
        })
    }

    func incrementalBoundaries(device: CameraDeviceIdentity, connectionKey: String) -> [String: CameraImportBoundary] {
        var result: [String: CameraImportBoundary] = [:]
        for job in jobs.reversed() where job.complete && job.matches(camera: device, connectionKey: connectionKey) {
            guard let plan = job.incremental else { continue }
            if let boundaries = plan.boundaries {
                for (kind, boundary) in boundaries where result[kind] == nil {
                    result[kind] = boundary
                }
            } else if let legacy = plan.boundary {
                // 旧起点可能来自未导入的格式，只用实际保存的条目重建。
                let saved = job.items.filter { $0.phase == .saved && $0.sourceID != nil }.map(\.asset)
                for (kind, assets) in Dictionary(grouping: saved, by: \.kind) where result[kind] == nil {
                    result[kind] = CameraImportBoundary.latest(from: assets, storage: legacy.storage, owner: legacy.owner)
                }
            }
            if result.count == CameraImportFormat.rawAndJPEG.kinds.count { break }
        }
        return result
    }
}

/// 唯一持久原件 owner。下载临时文件与最终原件在同一文件系统，编辑器只取得再次校验后的 URL。
final class CameraOriginalStore {
    let directory: URL
    private let originalsDirectory: URL, partialDirectory: URL, manifestURL: URL
    private let directoryLock: FileHandle
    private let lock = NSRecursiveLock()
    private let onManifestWrite: (() -> Void)?
    private var state: CameraOriginalManifest
    private var batchDepth = 0
    private var batchDirty = false
    private var batchRollbackState: CameraOriginalManifest?
    private struct SamplingCandidateKey: Hashable {
        let kind: String
        let name: String
        let size: UInt64
        let captureDate: Date
    }
    private var jobIndexByID: [UUID: Int] = [:]
    private var itemIndexByJobID: [UUID: [UUID: Int]] = [:]
    private var originalIndexByID: [UUID: Int] = [:]
    private var originalIDsBySourceDigest: [String: [UUID]] = [:]
    private var samplingCandidateCountsByKey: [SamplingCandidateKey: [UUID: Int]] = [:]
    var snapshot: CameraOriginalManifest { locked { state } }

    static func applicationDirectory() throws -> URL {
        try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask,
            appropriateFor: nil, create: true).appendingPathComponent("RawLab/CameraOriginals", isDirectory: true)
    }
    static func stagingDirectory() throws -> URL {
        try applicationDirectory().appendingPathComponent("partial", isDirectory: true)
    }
    static func clearIdleStagingCache() {
        guard let root = try? applicationDirectory(),
              FileManager.default.fileExists(atPath: root.path) else { return }
        // Acquires non-blocking flock only when camera transfer is idle; init's recover() cleans partial files safely.
        _ = try? CameraOriginalStore(directory: root)
    }
    init(directory: URL, onManifestWrite: (() -> Void)? = nil) throws {
        self.directory = directory
        self.onManifestWrite = onManifestWrite
        originalsDirectory = directory.appendingPathComponent("originals", isDirectory: true)
        partialDirectory = directory.appendingPathComponent("partial", isDirectory: true)
        manifestURL = directory.appendingPathComponent("manifest.json")
        for path in [directory, originalsDirectory, partialDirectory] {
            try FileManager.default.createDirectory(at: path, withIntermediateDirectories: true)
        }
        let file = directory.appendingPathComponent(".lock")
        if !FileManager.default.fileExists(atPath: file.path) { FileManager.default.createFile(atPath: file.path, contents: Data()) }
        directoryLock = try FileHandle(forUpdating: file)
        guard flock(directoryLock.fileDescriptor, LOCK_EX | LOCK_NB) == 0 else { throw CameraProtocolError.invalid("Camera storage is already in use") }
        if FileManager.default.fileExists(atPath: manifestURL.path) {
            let size = try manifestURL.resourceValues(forKeys: [.fileSizeKey]).fileSize ?? 0
            guard size <= 32 << 20 else { throw CameraProtocolError.invalid("Camera manifest exceeds budget") }
            state = try JSONDecoder().decode(CameraOriginalManifest.self, from: Data(contentsOf: manifestURL))
            guard state.version == 1,
                  Set(state.jobs.map(\.id)).count == state.jobs.count,
                  Set(state.originals.map(\.id)).count == state.originals.count,
                  state.originals.allSatisfy({ CameraWire.validName($0.name) && CameraWire.photoName($0.name) && $0.size > 0 && $0.size <= 1 << 30 && Self.validDigest($0.digest) }),
                  state.jobs.allSatisfy({ $0.items.count <= $0.itemLimit && $0.incremental?.jpeg.isValid != false &&
                    Set($0.items.map(\.id)).count == $0.items.count &&
                    $0.items.allSatisfy { CameraWire.validName($0.asset.name) && CameraWire.photoName($0.asset.name) && $0.asset.transferable } }),
                  (state.skippedAssets?.values.allSatisfy { list in
                      list.count <= CameraIncrementalScan.maximumAssets &&
                      list.allSatisfy { CameraWire.validName($0.name) && CameraWire.photoName($0.name) && $0.transferable }
                  } ?? true) else {
                throw CameraProtocolError.invalid("Invalid camera storage manifest")
            }
        } else { state = CameraOriginalManifest() }
        rebuildIndices()
        try recover()
    }
    deinit { _ = flock(directoryLock.fileDescriptor, LOCK_UN); try? directoryLock.close() }

    private func locked<T>(_ body: () throws -> T) rethrows -> T {
        lock.lock(); defer { lock.unlock() }; return try body()
    }
    fileprivate static func validDigest(_ digest: String) -> Bool {
        digest.count == 64 && digest.utf8.allSatisfy { (48...57).contains($0) || (97...102).contains($0) }
    }
    /// Coalesces multiple manifest state transitions in an import/tether batch into one durable write at exit.
    func performBatch<T>(_ body: () throws -> T) throws -> T {
        try locked {
            let outermost = batchDepth == 0
            if outermost {
                batchRollbackState = state
            }
            batchDepth += 1
            defer {
                batchDepth -= 1
                if batchDepth == 0 {
                    batchRollbackState = nil
                }
            }
            var bodyError: Error?
            var result: T?
            do {
                result = try body()
            } catch {
                bodyError = error
            }
            if outermost, batchDirty {
                do {
                    try persist()
                    batchDirty = false
                } catch {
                    if let rollback = batchRollbackState {
                        state = rollback
                        rebuildIndices()
                    }
                    batchDirty = false
                    throw error
                }
            }
            if let bodyError {
                throw bodyError
            }
            return result!
        }
    }

    private func change<T>(_ body: () throws -> T) throws -> T {
        try locked {
            let previous = state
            do {
                let result = try body()
                if batchDepth > 0 {
                    batchDirty = true
                } else {
                    try persist()
                }
                return result
            } catch {
                state = previous
                rebuildIndices()
                throw error
            }
        }
    }
    private func persist() throws {
        let data = try JSONEncoder().encode(state)
        guard data.count <= 32 << 20 else { throw CameraProtocolError.invalid("Camera task history exceeds storage budget") }
        let temporary = directory.appendingPathComponent(".manifest-\(UUID().uuidString).tmp")
        defer { try? FileManager.default.removeItem(at: temporary) }
        try data.write(to: temporary, options: .withoutOverwriting)
        let handle = try FileHandle(forWritingTo: temporary)
        do { try handle.synchronize(); try handle.close() }
        catch { try? handle.close(); throw error }
        guard rename(temporary.path, manifestURL.path) == 0 else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
        syncDirectory(directory)
        onManifestWrite?()
    }
    private func syncDirectory(_ url: URL) {
        let descriptor = open(url.path, O_RDONLY)
        if descriptor >= 0 { _ = fsync(descriptor); _ = Darwin.close(descriptor) }
    }
    private func rebuildIndices() {
        jobIndexByID.removeAll(keepingCapacity: true)
        itemIndexByJobID.removeAll(keepingCapacity: true)
        originalIndexByID.removeAll(keepingCapacity: true)
        originalIDsBySourceDigest.removeAll(keepingCapacity: true)
        samplingCandidateCountsByKey.removeAll(keepingCapacity: true)
        for (j, job) in state.jobs.enumerated() {
            jobIndexByID[job.id] = j
            var itemMap: [UUID: Int] = Dictionary(minimumCapacity: job.items.count)
            for (i, item) in job.items.enumerated() {
                itemMap[item.id] = i
                indexSavedSamplingItem(item)
            }
            itemIndexByJobID[job.id] = itemMap
        }
        for (idx, source) in state.originals.enumerated() {
            indexOriginal(source, at: idx)
        }
    }
    private func indexOriginal(_ source: CameraStoredOriginal, at index: Int) {
        originalIndexByID[source.id] = index
        let key = source.jpegSource?.digest ?? source.digest
        originalIDsBySourceDigest[key, default: []].append(source.id)
    }
    private func indexSavedSamplingItem(_ item: CameraTransferItem) {
        guard item.phase == .saved,
              let sourceID = item.sourceID,
              Self.sampleOffsets(forSize: item.asset.size) != nil,
              let captureDate = item.asset.captureDate else { return }
        let key = SamplingCandidateKey(kind: item.asset.kind, name: item.asset.name, size: item.asset.size, captureDate: captureDate)
        samplingCandidateCountsByKey[key, default: [:]][sourceID, default: 0] += 1
    }
    private func indices(job: UUID, item: UUID) throws -> (Int, Int) {
        guard let j = jobIndexByID[job],
              let i = itemIndexByJobID[job]?[item] else { throw CameraProtocolError.invalid("Camera transfer item is missing") }
        return (j, i)
    }
    func originalURL(_ source: CameraStoredOriginal) -> URL {
        originalsDirectory.appendingPathComponent(source.id.uuidString.lowercased(), isDirectory: true).appendingPathComponent(source.name)
    }
    private func partialURL(_ item: UUID) -> URL { partialDirectory.appendingPathComponent(item.uuidString.lowercased() + ".partial") }
    private func adjustedURL(_ item: UUID) -> URL { partialURL(item).deletingPathExtension().appendingPathExtension("jpeg-partial") }
    static let sampleSegmentBytes = 64 << 10
    static func sampleOffsets(forSize size: UInt64) -> [UInt64]? {
        var offsets = [UInt64](repeating: 0, count: 3)
        var eligible: Int32 = 0
        let status = offsets.withUnsafeMutableBufferPointer { buf in
            sony2fuji_sony_import_sample_offsets(size, buf.baseAddress, &eligible)
        }
        guard status == SONY2FUJI_STATUS_OK, eligible != 0 else { return nil }
        return offsets
    }
    /// 整文件哈希账目挂在真实入口（直连 `Self.hash` 与恢复/复用等所有调用方都计数）；
    /// 与 FileDigestCache.digestComputeCount 一起构成「完整原片算了几次」的可观察账。
    static var fullFileHashCount = 0
    static func hash(_ url: URL) throws -> (size: UInt64, digest: String) {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        var digest = SHA256(), size: UInt64 = 0
        while let bytes = try handle.read(upToCount: 1 << 20), !bytes.isEmpty {
            digest.update(data: bytes); size += UInt64(bytes.count)
            guard size <= 1 << 30 else { throw CameraProtocolError.invalid("Camera original exceeds budget") }
        }
        fullFileHashCount += 1
        return (size, digest.finalize().map { String(format: "%02x", $0) }.joined())
    }
    private func availability(_ source: CameraStoredOriginal) -> CameraOriginalAvailability {
        let url = originalURL(source)
        var st = Darwin.stat()
        guard Darwin.lstat(url.path, &st) == 0 else {
            return errno == ENOENT ? .missing : .unavailable
        }
        guard (st.st_mode & S_IFMT) == S_IFREG,
              st.st_size >= 0,
              UInt64(st.st_size) == source.size else { return .changed }
        do {
            // #341 摘要缓存复用（同一 FileDigestCache.shared 权威）：stat 指纹（inode+size+ctime+mtime）
            // 未变时直接复用摘要，验证只余 stat 复查；采样→复用二次校验、重复打开不再整读整算，
            // 内容真实变化（指纹任一字段变化）自动重算，语义与整文件重算一致。
            return try FileDigestCache.shared.digest(for: url) == source.digest ? .available : .changed
        } catch {
            let code = (error as NSError).code
            return code == NSFileNoSuchFileError || code == NSFileReadNoSuchFileError ? .missing : .unavailable
        }
    }
    func verifiedURL(_ sourceID: UUID) throws -> URL {
        try locked {
            guard let index = originalIndexByID[sourceID],
                  state.originals[index].availability != .prepared else { throw CameraProtocolError.invalid("Original is not published") }
            let status = availability(state.originals[index])
            if status != state.originals[index].availability { try change { state.originals[index].availability = status } }
            guard status == .available else { throw CameraProtocolError.invalid("Saved camera original is missing or changed") }
            return originalURL(state.originals[index])
        }
    }
    /// Read-only thumbnail path lookup using POSIX lstat (no full-file SHA-256 or manifest mutation).
    func thumbnailURL(_ sourceID: UUID) throws -> URL {
        let (expectedSize, url) = try locked { () -> (UInt64, URL) in
            guard let index = originalIndexByID[sourceID] else { throw CameraProtocolError.invalid("Original is not published") }
            let source = state.originals[index]
            guard source.availability == .available else { throw CameraProtocolError.invalid("Original is not published") }
            return (source.size, originalURL(source))
        }
        var st = Darwin.stat()
        guard Darwin.lstat(url.path, &st) == 0,
              (st.st_mode & S_IFMT) == S_IFREG,
              st.st_size > 0,
              st.st_size <= 1 << 30,
              UInt64(st.st_size) == expectedSize else {
            throw CameraProtocolError.invalid("Saved camera original is missing or changed")
        }
        return url
    }
    func enqueue(device: CameraDeviceIdentity, connectionKey: String, assets: [CameraAssetSnapshot],
                 listingOwner: UUID? = nil, incremental: CameraIncrementalPlan? = nil,
                 jpeg: CameraJPEGOptions? = nil) throws -> CameraTransferJob {
        try change {
            try appendJob(device: device, connectionKey: connectionKey, assets: assets,
                          listingOwner: listingOwner, incremental: incremental, jpeg: jpeg)
        }
    }
    func dismissIncrementalJob(_ id: UUID) throws {
        try change {
            guard let index = state.jobs.firstIndex(where: { $0.id == id && $0.incremental != nil && !$0.complete })
            else { throw CameraProtocolError.invalid("Pending incremental import is missing") }
            state.jobs[index].dismissed = true
        }
    }
    func skipFailedIncrementalItems(_ id: UUID) throws {
        try change {
            guard let index = state.jobs.firstIndex(where: { $0.id == id && $0.incremental != nil && !$0.complete })
            else { throw CameraProtocolError.invalid("Pending incremental import is missing") }
            let job = state.jobs[index]
            let failed = job.failedItems
            if !failed.isEmpty {
                let bucket = CameraOriginalManifest.cameraBucket(device: job.camera, connectionKey: job.connectionKey)
                var list = state.skippedAssets?[bucket] ?? []
                var seen = Set(list.map(\.withoutLocator))
                for item in failed where seen.insert(item.asset.withoutLocator).inserted {
                    list.append(item.asset)
                }
                // Evict oldest skipped entries (FIFO) rather than rejecting new skips so the per-bucket cap in init() never trips.
                if list.count > CameraIncrementalScan.maximumAssets {
                    list.removeFirst(list.count - CameraIncrementalScan.maximumAssets)
                }
                var all = state.skippedAssets ?? [:]
                all[bucket] = list
                state.skippedAssets = all
            }
            state.jobs[index].dismissed = true
        }
    }
    // Q6：相机原件不自动删，这里是唯一的手动清理入口。「已导出」以真实外部出口在场为准：
    // exportedContentIdentifiers 传入 ExportEvidenceStore 账本内容（保存图库 / Files 另存 /
    // 渲染 DNG / 批量导出成功后登记的源内容标识；「在编辑器打开过」不算证据——RecentPhotoStore
    // 是有界 LRU，副本随时可能被淘汰或移除）。没有登记证据的完整任务宁漏删不误删。
    // 其余保护（全部与运行时读取方逐行同构）：最新任务保留；联机记录（tether.jobIDs /
    // shutterJobs）引用的任务保留；每个匹配分组内保留——①每台相机每个增量格式首次供给
    // 检查点的任务（incrementalBoundaries 逆序扫描）、②分组内最近的增量任务（读取方
    // savedIncrementalKeys 在当前活跃会话仍会查询它，空 boundaries 也不例外）。
    // 原件文件仅在其余任务不再以 sourceID 引用时删除（跨任务共享的原件保留）；
    // 最近打开的照片由 RecentPhotoStore 另存副本，清理不影响其继续打开。
    func pruneExportedOriginals(exportedContentIdentifiers: Set<String> = []) throws
        -> (originals: Int, freedBytes: UInt64) {
        try change {
            let newestJob = state.jobs.max(by: { ($0.createdAt, $0.id.uuidString) < ($1.createdAt, $1.id.uuidString) })?.id
            var tetherReferenced = Set(state.tether?.jobIDs ?? [])
            tetherReferenced.formUnion(state.tether?.shutterJobs ?? [])
            // 与 incrementalBoundaries 同构的逆序扫描。分组键复刻 matches(camera:connectionKey:)：
            // 有效序列号时跨连接匹配（stableKey），无有效序列号时按 connectionKey 隔离。
            var anchorIDs = Set<UUID>()
            var coveredKinds: [String: Set<String>] = [:]
            var seenBuckets = Set<String>()
            for job in state.jobs.reversed() where job.complete {
                guard let plan = job.incremental else { continue }
                let bucket = CameraOriginalManifest.cameraBucket(device: job.camera, connectionKey: job.connectionKey)
                let kinds: Set<String>
                if let boundaries = plan.boundaries {
                    kinds = Set(boundaries.keys)
                } else if plan.boundary != nil {
                    // 旧版读取方 CameraImportBoundary.latest 对无 captureDate 的条目返回 nil 并继续向
                    // 旧任务回溯；清理方不得提前遮蔽，只把带拍摄日期的已保存条目算作供给格式。
                    kinds = Set(job.items.filter { $0.phase == .saved && $0.sourceID != nil && $0.asset.captureDate != nil }
                        .map(\.asset.kind))
                } else { kinds = [] }
                var covered = coveredKinds[bucket] ?? []
                if !seenBuckets.contains(bucket) || !kinds.isSubset(of: covered) { anchorIDs.insert(job.id) }
                seenBuckets.insert(bucket)
                covered.formUnion(kinds)
                coveredKinds[bucket] = covered
            }
            let digestByID = Dictionary(state.originals.map { ($0.id, $0.digest) }, uniquingKeysWith: { first, _ in first })
            func fullyExported(_ job: CameraTransferJob) -> Bool {
                job.items.allSatisfy { item in
                    guard let source = item.sourceID else { return true }
                    guard let digest = digestByID[source] else { return false }  // 原件条目缺失：拿不准→不删
                    return exportedContentIdentifiers.contains(digest)
                }
            }
            let prunable = state.jobs.filter { job in
                job.complete && job.id != newestJob && !tetherReferenced.contains(job.id) &&
                    !anchorIDs.contains(job.id) && fullyExported(job)
            }
            let prunableIDs = Set(prunable.map(\.id))
            let allJobSourceIDs = Set(state.jobs.flatMap { $0.items.compactMap(\.sourceID) })
            let remainingSourceIDs = Set(state.jobs.filter { !prunableIDs.contains($0.id) }
                .flatMap { $0.items.compactMap(\.sourceID) })
            let prunedSourceIDs = Set(prunable.flatMap { $0.items.compactMap(\.sourceID) })
            let orphans = state.originals.filter { original in
                (prunedSourceIDs.contains(original.id) && !remainingSourceIDs.contains(original.id)) ||
                    (!allJobSourceIDs.contains(original.id) && exportedContentIdentifiers.contains(original.digest))
            }
            guard !prunable.isEmpty || !orphans.isEmpty else { return (0, 0) }
            for original in orphans {
                let file = originalURL(original)
                try? FileManager.default.removeItem(at: file)
                try? FileManager.default.removeItem(at: file.deletingLastPathComponent())
            }
            let orphanIDs = Set(orphans.map(\.id))
            state.jobs.removeAll { prunableIDs.contains($0.id) }
            state.originals.removeAll { orphanIDs.contains($0.id) }
            rebuildIndices()
            return (orphans.count, orphans.reduce(UInt64(0)) { $0 + $1.size })
        }
    }
    private func appendJob(device: CameraDeviceIdentity, connectionKey: String, assets: [CameraAssetSnapshot],
                           listingOwner: UUID?, incremental: CameraIncrementalPlan? = nil,
                           jpeg: CameraJPEGOptions? = nil) throws -> CameraTransferJob {
        let limit = incremental == nil ? 64 : CameraIncrementalScan.maximumAssets
        guard !assets.isEmpty, assets.count <= limit, Set(assets.map(\.key)).count == assets.count,
              assets.allSatisfy({ $0.transferable && CameraWire.validName($0.name) && CameraWire.photoName($0.name) })
        else { throw CameraProtocolError.invalid("Camera import queue contains invalid or excessive files") }
        if let jpeg {
            guard jpeg.isValid else { throw CameraProtocolError.invalid("Invalid JPEG import options") }
        }
        if let incremental {
            guard incremental.jpeg.isValid, assets.allSatisfy(incremental.format.includes) else {
                throw CameraProtocolError.invalid("Incremental import options do not match the queue")
            }
        } else if assets.reduce(UInt64(0), { $0 + $1.size }) > 2 << 30 {
            throw CameraProtocolError.invalid("Transfer exceeds 64 originals or 2 GiB")
        }
        let job = CameraTransferJob(id: UUID(), camera: device, connectionKey: connectionKey, createdAt: Date(),
            items: assets.map { CameraTransferItem(id: UUID(), asset: $0) }, incremental: incremental,
            listingOwner: listingOwner, jpeg: incremental == nil ? (jpeg?.adjust == true ? jpeg : nil) : nil)
        let jobIndex = state.jobs.count
        state.jobs.append(job)
        jobIndexByID[job.id] = jobIndex
        itemIndexByJobID[job.id] = Dictionary(uniqueKeysWithValues: job.items.enumerated().map { ($1.id, $0) })
        return job
    }
    func begin(job: UUID, item: UUID) throws -> (url: URL, handle: FileHandle) {
        try locked {
            let (j, i) = try indices(job: job, item: item)
            guard state.jobs[j].items[i].phase != .saved && state.jobs[j].items[i].phase != .prepared else {
                throw CameraProtocolError.invalid("Published original cannot restart downloading")
            }
            let url = partialURL(item)
            try? FileManager.default.removeItem(at: url)
            guard FileManager.default.createFile(atPath: url.path, contents: Data()) else { throw CameraProtocolError.invalid("Cannot create camera partial file") }
            do {
                try change {
                    state.jobs[j].items[i].phase = .downloading
                    state.jobs[j].items[i].failure = nil
                    state.jobs[j].items[i].failureKind = nil
                }
                return (url, try FileHandle(forWritingTo: url))
            } catch { try? FileManager.default.removeItem(at: url); throw error }
        }
    }
    func complete(job: UUID, item: UUID, digest: String) throws -> CameraStoredOriginal {
        try locked {
            let (j, i) = try indices(job: job, item: item)
            let transfer = state.jobs[j].items[i], partial = partialURL(item)
            guard transfer.phase == .downloading, Self.validDigest(digest) else { throw CameraProtocolError.invalid("Original transfer is not complete") }
            let attributes = try FileManager.default.attributesOfItem(atPath: partial.path)
            guard attributes[.type] as? FileAttributeType == .typeRegular,
                  let partialSize = (attributes[.size] as? NSNumber)?.uint64Value,
                  partialSize == transfer.asset.size else {
                throw CameraProtocolError.invalid("Original size or checksum mismatch")
            }
            let reader = try FileHandle(forReadingFrom: partial)
            let prefix = try reader.read(upToCount: 4) ?? Data(); try reader.close()
            try CameraWire.validateHeader(name: transfer.asset.name, data: prefix)
            if let expected = transfer.sourceDigest {
                guard expected == digest else { throw CameraProtocolError.importRecoveryRequired }
            } else {
                // 保存相机源字节的摘要，JPEG 调整或落盘失败后仍可核对重传来源。
                try change { state.jobs[j].items[i].sourceDigest = digest }
            }
            let jpegSource = state.jobs[j].jpegOptions(for: transfer.asset).map {
                CameraJPEGSource(digest: digest, options: $0)
            }
            let adjustableSource = try jpegSource.map { _ in try CameraJPEGProcessing.adjustableSource(partial) }
            let lookupDigest = jpegSource?.digest ?? digest
            var matchedExisting: CameraStoredOriginal?
            for candidateID in originalIDsBySourceDigest[lookupDigest] ?? [] {
                guard let idx = originalIndexByID[candidateID] else { continue }
                let source = state.originals[idx]
                guard source.availability != .prepared, source.jpegSource == jpegSource,
                      (jpegSource != nil || (source.digest == digest && source.size == transfer.asset.size)),
                      availability(source) == .available else { continue }
                matchedExisting = source
                break
            }
            if let existing = matchedExisting {
                try change {
                    state.jobs[j].items[i].sourceID = existing.id
                    state.jobs[j].items[i].digest = existing.digest
                    state.jobs[j].items[i].failure = nil
                    state.jobs[j].items[i].failureKind = nil
                    state.jobs[j].items[i].phase = .saved
                    state.jobs[j].items[i].reused = true
                    indexSavedSamplingItem(state.jobs[j].items[i])
                }
                try? FileManager.default.removeItem(at: partial)
                return existing
            }
            let staged = jpegSource == nil ? partial : adjustedURL(item)
            defer { if staged != partial { try? FileManager.default.removeItem(at: staged) } }
            let output: (size: UInt64, digest: String)
            if let jpegSource, let adjustableSource {
                try CameraJPEGProcessing.encode(source: adjustableSource, destinationURL: staged, options: jpegSource.options)
                output = try Self.hash(staged)
                guard output.size > 0 else { throw CameraProtocolError.jpegProcessing }
                let handle = try FileHandle(forUpdating: staged)
                defer { try? handle.close() }
                try handle.synchronize()
            } else { output = (size: transfer.asset.size, digest: digest) }
            let source = CameraStoredOriginal(id: UUID(), name: transfer.asset.name, size: output.size, digest: output.digest,
                                              savedAt: Date(), jpegSource: jpegSource)
            try change {
                let newIndex = state.originals.count
                state.originals.append(source)
                indexOriginal(source, at: newIndex)
                state.jobs[j].items[i].sourceID = source.id
                state.jobs[j].items[i].digest = output.digest; state.jobs[j].items[i].phase = .prepared
            }
            try FileManager.default.createDirectory(at: originalURL(source).deletingLastPathComponent(), withIntermediateDirectories: true)
            try FileManager.default.moveItem(at: staged, to: originalURL(source))
            syncDirectory(originalURL(source).deletingLastPathComponent())
            syncDirectory(originalsDirectory)
            try change {
                state.originals[state.originals.count - 1].availability = .available
                state.jobs[j].items[i].failure = nil
                state.jobs[j].items[i].failureKind = nil
                state.jobs[j].items[i].phase = .saved
                indexSavedSamplingItem(state.jobs[j].items[i])
            }
            if staged != partial { try? FileManager.default.removeItem(at: partial) }
            return state.originals.last!
        }
    }
    @discardableResult
    func markSavedToPhotoLibrary(originalID: UUID, assetID: String) throws -> CameraStoredOriginal? {
        try locked {
            guard let index = originalIndexByID[originalID] else { return nil }
            if state.originals[index].photoLibraryAssetID == assetID {
                return state.originals[index]
            }
            try change {
                state.originals[index].photoLibraryAssetID = assetID
            }
            return state.originals[index]
        }
    }
    /// Wireless transfer skip heuristic: reuses an existing verified local original when `(kind, name, size, captureDate)`
    /// and 3x64KiB head/mid/tail reads (`sampleOffsets`) match. Not an archival hash substitute — distinct files sharing
    /// metadata and differing strictly outside those three 64KiB windows can collide; see `docs/design/camera-transfer/`.
    func samplingCandidate(job: UUID, item: UUID) -> (source: CameraStoredOriginal, url: URL)? {
        locked {
            guard let (j, i) = try? indices(job: job, item: item) else { return nil }
            let currentJob = state.jobs[j], transfer = currentJob.items[i]
            guard transfer.phase != .saved, transfer.phase != .prepared else { return nil }
            if currentJob.jpegOptions(for: transfer.asset) != nil { return nil }
            let target = transfer.asset
            guard Self.sampleOffsets(forSize: target.size) != nil, let captureDate = target.captureDate else { return nil }
            let key = SamplingCandidateKey(kind: target.kind, name: target.name, size: target.size, captureDate: captureDate)
            guard let candidateCounts = samplingCandidateCountsByKey[key], !candidateCounts.isEmpty else { return nil }
            let candidateIndices = candidateCounts.keys.compactMap { originalIndexByID[$0] }.sorted()
            var validSources: [CameraStoredOriginal] = []
            for index in candidateIndices {
                let source = state.originals[index]
                guard source.jpegSource == nil, source.availability == .available, source.size == target.size,
                      transfer.sourceDigest == nil || transfer.sourceDigest == source.digest else { continue }
                let status = availability(source)
                if status != source.availability {
                    try? change { state.originals[index].availability = status }
                }
                if status == .available {
                    validSources.append(state.originals[index])
                }
            }
            guard Set(validSources.map(\.digest)).count == 1, let chosen = validSources.last else { return nil }
            return (chosen, originalURL(chosen))
        }
    }
    func reuseSampledOriginal(job: UUID, item: UUID, sourceID: UUID) throws -> CameraStoredOriginal {
        try locked {
            let (j, i) = try indices(job: job, item: item)
            let transfer = state.jobs[j].items[i]
            guard transfer.phase != .saved, transfer.phase != .prepared else {
                throw CameraProtocolError.invalid("Published original cannot be reused again")
            }
            guard state.jobs[j].jpegOptions(for: transfer.asset) == nil,
                  let sourceIndex = originalIndexByID[sourceID] else {
                throw CameraProtocolError.invalid("Sampled original is unavailable")
            }
            let existing = state.originals[sourceIndex]
            guard existing.jpegSource == nil, existing.availability == .available,
                  existing.size == transfer.asset.size,
                  transfer.sourceDigest == nil || transfer.sourceDigest == existing.digest else {
                throw CameraProtocolError.invalid("Sampled original metadata mismatch")
            }
            let status = availability(existing)
            if status != existing.availability {
                try change { state.originals[sourceIndex].availability = status }
            }
            guard status == .available else {
                throw CameraProtocolError.invalid("Sampled original is missing or changed")
            }
            try change {
                state.jobs[j].items[i].sourceDigest = existing.digest
                state.jobs[j].items[i].sourceID = existing.id
                state.jobs[j].items[i].digest = existing.digest
                state.jobs[j].items[i].failure = nil
                state.jobs[j].items[i].failureKind = nil
                state.jobs[j].items[i].phase = .saved
                state.jobs[j].items[i].reused = true
                indexSavedSamplingItem(state.jobs[j].items[i])
            }
            return state.originals[sourceIndex]
        }
    }
    func interrupt(job: UUID, item: UUID, error: String?, cancelled: Bool, failureKind: CameraTransferFailureKind? = nil) throws {
        try locked {
            let (j, i) = try indices(job: job, item: item)
            guard state.jobs[j].items[i].phase != .saved, state.jobs[j].items[i].phase != .prepared else { return }
            try change {
                state.jobs[j].items[i].phase = cancelled ? .interrupted : .failed
                state.jobs[j].items[i].failure = error
                state.jobs[j].items[i].failureKind = failureKind
            }
            try? FileManager.default.removeItem(at: partialURL(item))
        }
    }
    private enum OrphanRecovery {
        case original(CameraStoredOriginal)
        case empty
        case preserve
    }
    private func reAdoptOrphanOriginal(in directory: URL, id: UUID) throws -> OrphanRecovery {
        let children = try FileManager.default.contentsOfDirectory(
            at: directory,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey, .contentModificationDateKey]
        ).filter { $0.lastPathComponent != ".DS_Store" }
        if children.isEmpty { return .empty }
        // 最终目录只应有同卷原子移动的一个完整文件；非空异常目录可能包含唯一原件，不能当垃圾。
        guard children.count == 1, let file = children.first else { return .preserve }
        let name = file.lastPathComponent
        guard CameraWire.validName(name), CameraWire.photoName(name) else { return .preserve }
        let values = try file.resourceValues(forKeys: [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey, .contentModificationDateKey])
        guard values.isRegularFile == true, values.isSymbolicLink != true,
              let size = values.fileSize, size > 0, size <= 1 << 30 else { return .preserve }
        let reader = try FileHandle(forReadingFrom: file)
        defer { try? reader.close() }
        let prefix = try reader.read(upToCount: 4) ?? Data()
        try CameraWire.validateHeader(name: name, data: prefix)
        let hashed = try Self.hash(file)
        guard hashed.size == UInt64(size), Self.validDigest(hashed.digest) else { return .preserve }
        return .original(CameraStoredOriginal(
            id: id,
            name: name,
            size: hashed.size,
            digest: hashed.digest,
            savedAt: values.contentModificationDate ?? Date(),
            availability: .available,
            jpegSource: nil
        ))
    }
    func recover() throws {
        try performBatch {
            let needsStateRecovery = state.jobs.contains { job in
                job.items.contains { $0.phase == .prepared || $0.phase == .downloading }
            }
            if needsStateRecovery {
                try change {
                    var discardSources: Set<UUID> = []
                    for j in state.jobs.indices {
                        for i in state.jobs[j].items.indices {
                            let item = state.jobs[j].items[i]
                            if item.phase == .prepared, let id = item.sourceID,
                               let source = state.originals.firstIndex(where: { $0.id == id }) {
                                if item.sourceDigest == nil {
                                    let original = state.originals[source]
                                    state.jobs[j].items[i].sourceDigest = original.jpegSource?.digest ?? original.digest
                                }
                                let status = availability(state.originals[source])
                                if status == .available {
                                    state.originals[source].availability = .available; state.jobs[j].items[i].phase = .saved
                                } else if status == .missing {
                                    discardSources.insert(id); state.jobs[j].items[i].phase = .interrupted
                                    state.jobs[j].items[i].sourceID = nil
                                } else {
                                    state.originals[source].availability = status; state.jobs[j].items[i].phase = .failed
                                    state.jobs[j].items[i].failure = "Saved original checksum changed"
                                }
                            } else if item.phase == .downloading { state.jobs[j].items[i].phase = .interrupted }
                        }
                    }
                    state.originals.removeAll { discardSources.contains($0.id) }
                    rebuildIndices()
                }
            }
            // 仅清理该 Store 命名的未发布文件；最终原件及未知文件不属于垃圾。
            for file in try FileManager.default.contentsOfDirectory(at: partialDirectory, includingPropertiesForKeys: nil) {
                if ["partial", "jpeg-partial"].contains(file.pathExtension),
                   UUID(uuidString: file.deletingPathExtension().lastPathComponent) != nil {
                    try FileManager.default.removeItem(at: file)
                }
            }
            // 在 .prepared 恢复之后接管完整孤儿；仅删空目录，其余非空条目及读取失败均保留。
            var referencedIDs = Set(state.originals.map(\.id))
            var reAdopted: [CameraStoredOriginal] = []
            var removedOrphans = false
            let entries = (try? FileManager.default.contentsOfDirectory(
                at: originalsDirectory,
                includingPropertiesForKeys: [.isDirectoryKey, .isSymbolicLinkKey]
            )) ?? []
            for entry in entries {
                do {
                    let values = try entry.resourceValues(forKeys: [.isDirectoryKey, .isSymbolicLinkKey])
                    guard values.isSymbolicLink != true, values.isDirectory == true,
                          let entryID = UUID(uuidString: entry.lastPathComponent),
                          entry.lastPathComponent == entryID.uuidString.lowercased(),
                          !referencedIDs.contains(entryID) else { continue }
                    switch try reAdoptOrphanOriginal(in: entry, id: entryID) {
                    case .original(let adopted):
                        reAdopted.append(adopted)
                        referencedIDs.insert(entryID)
                    case .empty:
                        try FileManager.default.removeItem(at: entry)
                        removedOrphans = true
                    case .preserve:
                        continue
                    }
                } catch {
                    // 单目录的元数据、读取、哈希或删除失败不阻断启动，保留原件下次重试。
                    continue
                }
            }
            if !reAdopted.isEmpty {
                reAdopted.sort { ($0.savedAt, $0.name, $0.id.uuidString) < ($1.savedAt, $1.name, $1.id.uuidString) }
                try change {
                    let baseIndex = state.originals.count
                    state.originals.append(contentsOf: reAdopted)
                    for (offset, adopted) in reAdopted.enumerated() {
                        indexOriginal(adopted, at: baseIndex + offset)
                    }
                }
            }
            if removedOrphans {
                syncDirectory(originalsDirectory)
            }
        }
    }

    func beginTether(device: CameraDeviceIdentity, connectionKey: String, baseline: [CameraRemoteAsset],
                     hasUninspectedHandles: Bool = false) throws {
        var baselineKeys = Set(baseline.map { $0.snapshot.key })
        if hasUninspectedHandles, baselineKeys.isEmpty {
            baselineKeys.insert("legacy-uninspected-baseline")
        }
        try change { state.tether = CameraTetherRecord(id: UUID(), camera: device, connectionKey: connectionKey, baseline: baselineKeys) }
    }
    func resumeTether(device: CameraDeviceIdentity, connectionKey: String, assets: [CameraRemoteAsset],
                      verifySaved: (CameraTransferJob.BoundItem) throws -> String,
                      receivePending: (UUID, [CameraTransferJob.BoundItem]) throws -> Void,
                      checkCurrent: () throws -> Void = {}) throws {
        let (previous, jobs, matches) = try locked {
            try tetherRecoveryPlan(device: device, connectionKey: connectionKey, assets: assets)
        }
        do {
            // 核对已保存的原件后才开始发布待传项，避免混入换卡后的内容。
            for job in jobs {
                for item in job.items where item.phase == .saved {
                    try checkCurrent()
                    guard let match = matches[item.id], try verifySaved((item, match.asset)) == match.digest
                    else { throw CameraProtocolError.tetherRecoveryRequired }
                }
            }
            for job in jobs where !job.complete {
                try checkCurrent()
                let pending: [CameraTransferJob.BoundItem] = try job.pendingItems.map {
                    guard let match = matches[$0.id] else { throw CameraProtocolError.tetherRecoveryRequired }
                    return ($0, match.asset)
                }
                // 正常落盘流程比对待传项记录的源摘要。
                try receivePending(job.id, pending)
            }
        } catch CameraProtocolError.response(_, 0x2009) {
            // PTP InvalidObjectHandle：清单里的原件已不可读取，须由用户重新选片。
            throw CameraProtocolError.tetherRecoveryRequired
        }
        try checkCurrent()
        try change {
            guard state.tether?.id == previous.id, state.tether?.baseline == previous.baseline,
                  state.tether?.jobIDs == previous.jobIDs,
                  state.jobs.filter({ previous.jobIDs.contains($0.id) && $0.complete }).count == jobs.count
            else { throw CameraProtocolError.tetherRecoveryRequired }
            // 无可靠卡片 UUID 时，离线新增对象不能自动归因；只恢复已登记任务。
            state.tether?.baseline = Set(assets.map { $0.snapshot.key })
            state.tether?.reboundItems = Dictionary(uniqueKeysWithValues: matches.map { ($0.value.asset.snapshot.key, $0.key) })
        }
    }
    private typealias TetherMatch = (asset: CameraRemoteAsset, digest: String)

    private func tetherRecoveryPlan(device: CameraDeviceIdentity, connectionKey: String, assets: [CameraRemoteAsset]) throws
        -> (CameraTetherRecord, [CameraTransferJob], [UUID: TetherMatch]) {
        let unavailable = CameraProtocolError.tetherRecoveryRequired
        guard device.supportsMobileContents || device.supportsLegacyContents,
              let (tether, jobs, digests) = state.tetherRecoveryInputs,
              tether.camera.stableKey == device.stableKey, tether.connectionKey == connectionKey,
              let owner = assets.first?.owner, assets.allSatisfy({ $0.owner == owner }),
              Set(assets.map { $0.snapshot.key }).count == assets.count
        else { throw unavailable }

        let listed = Dictionary(grouping: assets, by: \.snapshot.withoutLocator)
        var matches: [UUID: TetherMatch] = [:]
        var keys = Set<String>()
        for item in jobs.flatMap(\.items) {
            guard let digest = digests[item.id],
                  let candidates = listed[item.asset.withoutLocator], candidates.count == 1,
                  keys.insert(candidates[0].snapshot.key).inserted
            else { throw unavailable }
            matches[item.id] = (candidates[0], digest)
        }
        return (tether, jobs, matches)
    }
    func registerTetherAssets(_ assets: [CameraAssetSnapshot], listingOwner: UUID) throws -> CameraTransferJob {
        try change {
            guard let tether = state.tether else { throw CameraProtocolError.invalid("Tether session is missing") }
            let job = try appendJob(device: tether.camera, connectionKey: tether.connectionKey, assets: assets,
                                    listingOwner: listingOwner)
            state.tether?.baseline.formUnion(assets.map(\.key)); state.tether?.jobIDs.append(job.id)
            if state.tether?.shutterRequestedAt != nil { state.tether?.shutterJobs.append(job.id) }
            return job
        }
    }
    func markShutterRequested(owner: UUID) throws {
        try change {
            guard state.tether != nil, state.tether?.shutterRequestedAt == nil else { throw CameraProtocolError.captureUnknown }
            state.tether?.shutterRequestedAt = Date(); state.tether?.shutterOwner = owner
            state.tether?.shutterAcknowledged = false; state.tether?.shutterJobs = []
        }
    }
    func acknowledgeShutter(owner: UUID) throws {
        try locked {
            guard state.tether?.shutterOwner == owner else { return }
            try change { state.tether?.shutterAcknowledged = true }
        }
    }
    func clearUnsentShutter(owner: UUID) throws {
        try locked {
            guard state.tether?.shutterOwner == owner, state.tether?.shutterAcknowledged == false else { return }
            try change {
                state.tether?.shutterRequestedAt = nil; state.tether?.shutterOwner = nil; state.tether?.shutterJobs = []
            }
        }
    }
    func finishConfirmedShutter(owner: UUID) throws {
        try locked {
            guard let tether = state.tether, tether.shutterOwner == owner, tether.shutterAcknowledged,
                  !tether.shutterJobs.isEmpty,
                  tether.shutterJobs.allSatisfy({ id in jobIndexByID[id].map { state.jobs[$0].complete } == true }) else { return }
            try change {
                state.tether?.shutterRequestedAt = nil; state.tether?.shutterOwner = nil
                state.tether?.shutterAcknowledged = false; state.tether?.shutterJobs = []
            }
        }
    }
}
