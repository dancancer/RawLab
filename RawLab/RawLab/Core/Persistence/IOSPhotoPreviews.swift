import RawLabKit
import Combine
import CryptoKit
import ImageIO
import UIKit

struct IOSPhotoPreviewSource {
    let identity: PhotoIdentity
    let file: PhotoSourceFile
    let displayName: String
    let isRaw: Bool
    var isX3f: Bool {
        isRaw && (file.withReadAccess { $0.pathExtension.lowercased() == "x3f" } ||
                  URL(fileURLWithPath: displayName).pathExtension.lowercased() == "x3f")
    }
}

struct IOSPhotoPreviewPlan {
    static let edge = 320

    let source: IOSPhotoPreviewSource
    let record: PhotoEditRecord
    let look: URL?
    let settings: RawSettings
    private let isX3f: Bool
    private let sourceDigest: String
    private let core: PhotoPreviewPlan
    var key: PhotoPreviewCacheKey { core.key }

    static var analogAvailable = true

    static func isEdited(_ record: PhotoEditRecord, isRaw: Bool, isX3f: Bool) -> Bool {
        guard let state = record.repairingLegacyNormalX3f(isX3f: isX3f).record.state else { return false }
        let baselineWavelet = WaveletDenoiseSettings.resolveOpenBaseline(
            isRaw: isRaw, isX3f: isX3f, isHDREditing: state.settings.isHDREditing, restored: state.settings.waveletNoiseReduction
        )
        return EditorAdjustmentRules.isModified(.all, snapshot: state,
            context: .init(isRaw: isRaw, defaultExposureMode: isRaw ? RawSettings.default.exposureMode : .sensor,
                          analogAvailable: analogAvailable, isX3f: isX3f, defaultWaveletDenoise: baselineWavelet))
    }

    init(source: IOSPhotoPreviewSource, record: PhotoEditRecord, look: URL?,
         inputProfileDirectory: URL = CameraInputProfileLibrary.directory,
         digestCache: FileDigestCache = .shared) throws {
        let isX3f = source.isX3f
        let repairedRecord = record.repairingLegacyNormalX3f(isX3f: isX3f).record
        self.source = source; self.record = repairedRecord; self.look = look; self.isX3f = isX3f
        let state = try repairedRecord.state ?? source.file.withReadAccess {
            PhotoEditState(settings: try Sony2FujiProcessor().defaultSettings(for: $0, isRaw: source.isRaw), updatedAt: Date(timeIntervalSince1970: 0))
        }
        settings = state.settings
        guard !state.settings.requiresLUTFile || state.settings.isHDREditing || look != nil else { throw CocoaError(.fileNoSuchFile) }
        let measured = try source.file.withReadAccess { try digestCache.digest(for: $0) }
        guard source.identity.contentIdentifier == nil || measured == source.identity.contentIdentifier else {
            throw RecentPhotoError.originalChanged
        }
        sourceDigest = measured
        let stable = PhotoIdentity(resourceIdentifier: source.identity.resourceIdentifier, contentIdentifier: measured)
        var specs: [PhotoPreviewResourceSpec] = []
        if let look {
            specs.append(PhotoPreviewResourceSpec(url: look))
        }
        if state.settings.isHDREditing, let hdr = state.settings.hdr {
            specs.append(contentsOf: try PhotoPreviewPlan.resolveHDRResourceSpecs(
                hdr: hdr,
                profileURLProvider: { try HDRCameraProfileAssetStore.url(for: $0) }
            ))
        } else if state.settings.processing.supportsRawFrontEndV4,
                  let inputProfile = state.settings.inputProfile,
                  inputProfile.source == .dcpFile,
                  let profileURL = CameraInputProfileLibrary.resolveURLIfValid(for: inputProfile, in: inputProfileDirectory) {
            specs.append(PhotoPreviewResourceSpec(url: profileURL))
        }
        let (requirements, encodedResources) = try PhotoPreviewPlan.evaluateResources(
            specs,
            includeFileIdentity: false,
            digestCache: digestCache
        )
        let encoder = JSONEncoder(); encoder.outputFormatting = .sortedKeys
        let cacheKey = PhotoPreviewCacheKey(
            identity: try encoder.encode(stable),
            adjustments: state.settings.previewCacheAdjustments(
                try encoder.encode(state.withUpdatedAt(Date(timeIntervalSince1970: 0))), analogAvailable: Self.analogAvailable),
            resources: encodedResources,
            edge: Self.edge
        )
        core = PhotoPreviewPlan(key: cacheKey, resourceRequirements: requirements)
    }

    func isCurrent(in store: EditPersistence, digestCache: FileDigestCache = .shared) throws -> Bool {
        guard record.hasSameAdjustments(as: try store.readState(for: record.identity, isX3f: isX3f)) else { return false }
        let measured = try source.file.withReadAccess { try digestCache.digest(for: $0) }
        guard source.identity.contentIdentifier == nil || measured == source.identity.contentIdentifier else {
            throw RecentPhotoError.originalChanged
        }
        guard measured == sourceDigest else { return false }
        return try core.areResourcesCurrent(digestCache: digestCache)
    }

    static func thumbnailData(_ image: UIImage) throws -> Data {
        if image.imageOrientation == .up, let cgImage = image.cgImage {
            return try PhotoPreviewThumbnailCodec.encodeThumbnail(cgImage, maxEdge: edge, format: .jpeg(quality: 0.86))
        }
        let format = UIGraphicsImageRendererFormat(); format.scale = 1; format.opaque = true
        let normalized = UIGraphicsImageRenderer(size: image.size, format: format).image { _ in
            image.draw(in: CGRect(origin: .zero, size: image.size))
        }
        guard let cgImage = normalized.cgImage else { throw CocoaError(.fileWriteUnknown) }
        return try PhotoPreviewThumbnailCodec.encodeThumbnail(cgImage, maxEdge: edge, format: .jpeg(quality: 0.86))
    }
}

@MainActor final class IOSPhotoPreviewLibrary: ObservableObject {
    @Published private(set) var photos: [RecentPhoto] = []
    @Published private(set) var edited: [String: Bool] = [:]
    @Published private(set) var revision = 0
    @Published var error: String?
    @Published var isEditorBusy = false {
        didSet {
            worker.setEditorBusy(isEditorBusy)
            if isEditorBusy, !oldValue {
                reclaimProcessor()
            }
        }
    }
    let recentStore: RecentPhotoStore?
    let editedPreviewCacheDirectory: URL
    private let worker: IOSPhotoPreviewWorker
    private var memoryWarningObserver: NSObjectProtocol?

    init(recentStore: RecentPhotoStore? = nil,
         cacheDirectory: URL? = nil,
         digestCache: FileDigestCache = .shared) {
        var store = recentStore
        do { if store == nil { store = try RecentPhotoStore.appStore() } }
        catch { self.error = error.localizedDescription }
        self.recentStore = store
        let resolvedCacheDirectory = cacheDirectory ??
            FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0].appendingPathComponent("RawLab/EditedPhotoPreviews", isDirectory: true)
        self.editedPreviewCacheDirectory = resolvedCacheDirectory
        worker = IOSPhotoPreviewWorker(
            cacheDirectory: resolvedCacheDirectory,
            digestCache: digestCache)
        let workerRef = worker
        memoryWarningObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.didReceiveMemoryWarningNotification,
            object: nil,
            queue: nil
        ) { _ in
            let generation = workerRef.requestReclaim()
            Task { await workerRef.releaseProcessor(forGeneration: generation) }
        }
    }

    deinit {
        if let memoryWarningObserver {
            NotificationCenter.default.removeObserver(memoryWarningObserver)
        }
    }

    func reload(editDirectory: URL?) async {
        guard let recentStore else { return }
        do {
            let result = try await worker.recentStates(store: recentStore, editDirectory: editDirectory)
            try Task.checkCancellation()
            photos = result.0; edited = result.1
            error = result.2
            revision &+= 1
        } catch is CancellationError { }
        catch { self.error = error.localizedDescription }
    }

    func recordOpened(_ source: IOSPhotoPreviewSource, preview: UIImage?, editDirectory: URL?) async {
        guard let recentStore else { return }
        do {
            try await worker.recordOpened(source, preview: preview, store: recentStore)
            await reload(editDirectory: editDirectory)
        } catch { self.error = L10n.format("无法加入最近打开：%@", error.localizedDescription) }
    }

    func remove(_ photo: RecentPhoto, editDirectory: URL?) async {
        guard let recentStore else { return }
        do { try await worker.remove(photo, store: recentStore); await reload(editDirectory: editDirectory) }
        catch { self.error = error.localizedDescription }
    }

    func source(for photo: RecentPhoto) async throws -> IOSPhotoPreviewSource {
        guard let recentStore else { throw RecentPhotoError.unavailable }
        return try await worker.source(for: photo, store: recentStore)
    }

    func lastPreview(for photo: RecentPhoto) async -> UIImage? {
        guard let recentStore, let data = try? await worker.lastPreview(photo, store: recentStore) else { return nil }
        return UIImage(data: data)
    }

    func record(for identity: PhotoIdentity, isX3f: Bool, editDirectory: URL) async throws -> PhotoEditRecord {
        try await worker.record(for: identity, isX3f: isX3f, editDirectory: editDirectory)
    }
    func reclaimProcessor() {
        let generation = worker.requestReclaim()
        Task { [worker] in await worker.releaseProcessor(forGeneration: generation) }
    }

    func reclaimProcessorNow() async {
        _ = worker.requestReclaim()
        await worker.releaseProcessor(forGeneration: nil)
    }

    func processorBuildCount() async -> Int {
        await worker.processorBuildCount()
    }

    func hasCachedProcessor() async -> Bool {
        await worker.hasCachedProcessor()
    }

    var pendingImageRequestCount: Int {
        worker.pendingRequestCount()
    }

    func original(_ source: IOSPhotoPreviewSource) async -> UIImage? { await worker.original(source) }
    func image(_ source: IOSPhotoPreviewSource, record: PhotoEditRecord, look: URL?, editDirectory: URL) async throws -> UIImage {
        worker.beginRequest()
        let data = try await worker.image(source, record: record, look: look, editDirectory: editDirectory, recentStore: recentStore)
        try Task.checkCancellation()
        guard let result = UIImage(data: data) else { throw CocoaError(.fileReadCorruptFile) }
        return result
    }
    func accept(_ source: IOSPhotoPreviewSource, record: PhotoEditRecord, image: UIImage, look: URL?, editDirectory: URL) async {
        guard IOSPhotoPreviewPlan.isEdited(record, isRaw: source.isRaw, isX3f: source.isX3f) else { return }
        do {
            try await worker.accept(source, record: record, image: image, look: look, editDirectory: editDirectory, recentStore: recentStore)
            revision &+= 1
        } catch { }
    }

    nonisolated static func directoryByteCount(at directory: URL) -> Int64 {
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles]
        ) else {
            return 0
        }
        var total: Int64 = 0
        for case let fileURL as URL in enumerator {
            guard let values = try? fileURL.resourceValues(forKeys: keys),
                  values.isRegularFile == true else { continue }
            total += Int64(values.fileSize ?? 0)
        }
        return total
    }

    func editedPreviewCacheBytes() async -> Int64 {
        await worker.editedPreviewCacheBytes(recentStoreDirectory: recentStore?.directory)
    }

    func clearEditedPreviewCache() async {
        await worker.clearEditedPreviewCache(recentStoreDirectory: recentStore?.directory)
        revision &+= 1
    }

    func localCopiesCacheBytes(
        preservingIdentityKeys: Set<String> = [],
        extraStagingDirectory: URL? = nil,
        cleanExtraStaging: Bool = false
    ) async -> Int64 {
        await worker.localCopiesCacheBytes(
            store: recentStore,
            preservingIdentityKeys: preservingIdentityKeys,
            extraStagingDirectory: extraStagingDirectory,
            cleanExtraStaging: cleanExtraStaging
        )
    }

    func clearLocalCopiesCache(
        preservingIdentityKeys: Set<String> = [],
        extraStagingDirectory: URL? = nil,
        cleanExtraStaging: Bool = false,
        editDirectory: URL?
    ) async {
        await worker.clearLocalCopiesCache(
            store: recentStore,
            preservingIdentityKeys: preservingIdentityKeys,
            extraStagingDirectory: extraStagingDirectory,
            cleanExtraStaging: cleanExtraStaging
        )
        await reload(editDirectory: editDirectory)
        revision &+= 1
    }
}

private final class IOSPreviewWorkerQueueState: @unchecked Sendable {
    private let lock = NSLock()
    private var pending = 0
    private var editorBusy = false
    private var reclaimGeneration: UInt64 = 0
    private var handledReclaimGeneration: UInt64 = 0

    var pendingCount: Int {
        lock.lock()
        defer { lock.unlock() }
        return pending
    }

    func beginRequest() {
        lock.lock()
        pending += 1
        lock.unlock()
    }

    func endRequest() -> Bool {
        lock.lock()
        pending = max(0, pending - 1)
        let hadReclaim = handledReclaimGeneration != reclaimGeneration
        if hadReclaim {
            handledReclaimGeneration = reclaimGeneration
        }
        let shouldRelease = pending == 0 || editorBusy || hadReclaim
        lock.unlock()
        return shouldRelease
    }

    func setEditorBusy(_ busy: Bool) {
        lock.lock()
        editorBusy = busy
        lock.unlock()
    }

    func requestReclaim() -> UInt64 {
        lock.lock()
        reclaimGeneration &+= 1
        let generation = reclaimGeneration
        lock.unlock()
        return generation
    }

    func consumeReclaim(upTo generation: UInt64?) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard let generation else {
            handledReclaimGeneration = reclaimGeneration
            return true
        }
        if generation != handledReclaimGeneration && Int64(bitPattern: generation &- handledReclaimGeneration) > 0 {
            handledReclaimGeneration = generation
            return true
        }
        return false
    }
}

private actor IOSPhotoPreviewWorker {
    private let cache: EditedPhotoPreviewCache
    private let digestCache: FileDigestCache
    private let queueState = IOSPreviewWorkerQueueState()
    private var cachedProcessor: Sony2FujiProcessor?
    private var processorBuilds = 0
    init(cacheDirectory: URL, digestCache: FileDigestCache = .shared) {
        cache = EditedPhotoPreviewCache(directory: cacheDirectory)
        self.digestCache = digestCache
    }

    nonisolated func beginRequest() { queueState.beginRequest() }
    nonisolated func pendingRequestCount() -> Int { queueState.pendingCount }
    nonisolated func setEditorBusy(_ busy: Bool) { queueState.setEditorBusy(busy) }
    nonisolated func requestReclaim() -> UInt64 { queueState.requestReclaim() }
    func processorBuildCount() -> Int { processorBuilds }
    func hasCachedProcessor() -> Bool { cachedProcessor != nil }

    func releaseProcessor(forGeneration generation: UInt64? = nil) {
        if queueState.consumeReclaim(upTo: generation) {
            cachedProcessor = nil
        }
    }

    func editedPreviewCacheBytes(recentStoreDirectory: URL?) -> Int64 {
        var total = cache.sizeBytes()
        if let previewsDir = recentStoreDirectory?.appendingPathComponent("Previews", isDirectory: true),
           let urls = try? FileManager.default.contentsOfDirectory(
               at: previewsDir,
               includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
               options: [.skipsHiddenFiles]
           ) {
            for url in urls where url.pathExtension.lowercased() == "preview" {
                if let values = try? url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey]),
                   values.isRegularFile == true {
                    total += Int64(values.fileSize ?? 0)
                }
            }
        }
        return total
    }

    func clearEditedPreviewCache(recentStoreDirectory: URL?) {
        cache.clear()
        if let recentDir = recentStoreDirectory,
           FileManager.default.fileExists(atPath: recentDir.path) {
            _ = try? EditStoreFileLock.withExclusiveLock(
                directory: recentDir,
                lockFileName: ".recent.lock",
                createDirectory: false
            ) {
                let previewsDir = recentDir.appendingPathComponent("Previews", isDirectory: true)
                guard let urls = try? FileManager.default.contentsOfDirectory(
                    at: previewsDir,
                    includingPropertiesForKeys: [.isSymbolicLinkKey],
                    options: [.skipsHiddenFiles]
                ) else { return }
                for url in urls {
                    let ext = url.pathExtension.lowercased()
                    guard ext == "preview" || ext == "tmp" else { continue }
                    if (try? url.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true { continue }
                    try? FileManager.default.removeItem(at: url)
                }
            }
        }
    }

    func localCopiesCacheBytes(
        store: RecentPhotoStore?,
        preservingIdentityKeys: Set<String>,
        extraStagingDirectory: URL?,
        cleanExtraStaging: Bool
    ) -> Int64 {
        var total: Int64 = 0
        if let store, FileManager.default.fileExists(atPath: store.directory.path) {
            let storeBytes = try? EditStoreFileLock.withExclusiveLock(
                directory: store.directory,
                lockFileName: ".recent.lock",
                createDirectory: false
            ) { () -> Int64 in
                let photos = try store.records()
                let keptOriginals = Set(photos.filter { preservingIdentityKeys.contains($0.id) }.map(\.originalFile))
                let originalsDir = store.directory.appendingPathComponent("Originals", isDirectory: true)
                let keys: Set<URLResourceKey> = [.isRegularFileKey, .fileSizeKey]
                guard let urls = try? FileManager.default.contentsOfDirectory(
                    at: originalsDir,
                    includingPropertiesForKeys: Array(keys),
                    options: [.skipsHiddenFiles]
                ) else { return 0 }
                var sum: Int64 = 0
                for url in urls where !keptOriginals.contains(url.lastPathComponent) {
                    if let values = try? url.resourceValues(forKeys: keys),
                       values.isRegularFile == true {
                        sum += Int64(values.fileSize ?? 0)
                    }
                }
                return sum
            }
            total += storeBytes ?? 0
        }
        if cleanExtraStaging, let extraStagingDirectory {
            total += IOSPhotoPreviewLibrary.directoryByteCount(at: extraStagingDirectory)
        }
        return total
    }

    func clearLocalCopiesCache(
        store: RecentPhotoStore?,
        preservingIdentityKeys: Set<String>,
        extraStagingDirectory: URL?,
        cleanExtraStaging: Bool
    ) {
        if let store, FileManager.default.fileExists(atPath: store.directory.path) {
            if let photos = try? store.records() {
                for photo in photos where !preservingIdentityKeys.contains(photo.id) {
                    try? store.remove(photo.id)
                }
            }
            _ = try? EditStoreFileLock.withExclusiveLock(
                directory: store.directory,
                lockFileName: ".recent.lock",
                createDirectory: false
            ) {
                let keptOriginals = Set(try store.records().map(\.originalFile))
                let originalsDir = store.directory.appendingPathComponent("Originals", isDirectory: true)
                guard let urls = try? FileManager.default.contentsOfDirectory(
                    at: originalsDir,
                    includingPropertiesForKeys: [.isSymbolicLinkKey],
                    options: [.skipsHiddenFiles]
                ) else { return }
                for url in urls where !keptOriginals.contains(url.lastPathComponent) {
                    if (try? url.resourceValues(forKeys: [.isSymbolicLinkKey]).isSymbolicLink) == true { continue }
                    try? FileManager.default.removeItem(at: url)
                }
            }
        }
        if cleanExtraStaging, let extraStagingDirectory,
           let entries = try? FileManager.default.contentsOfDirectory(at: extraStagingDirectory, includingPropertiesForKeys: nil) {
            for entry in entries {
                try? FileManager.default.removeItem(at: entry)
            }
        }
    }

    func recentStates(store: RecentPhotoStore, editDirectory: URL?) throws -> ([RecentPhoto], [String: Bool], String?) {
        let photos = try store.records()
        guard let editDirectory else {
            return (photos, [:], L10n.text("无法读取已保存的调整，原有记录未被覆盖。"))
        }
        do {
            let edits = try EditPersistence(directory: editDirectory)
            let states = try edits.readStates(for: photos.map(\.identity))
            var flags = [String: Bool]()
            for photo in photos {
                try Task.checkCancellation()
                switch states[photo.identity] {
                case .success(let record):
                    flags[photo.id] = IOSPhotoPreviewPlan.isEdited(record, isRaw: photo.isRaw, isX3f: photo.isX3f)
                case .failure(let error) where error is UnusableEditRecordError:
                    break
                case .failure(let error):
                    throw error
                case nil:
                    break
                }
            }
            return (photos, flags, nil)
        } catch is CancellationError { throw CancellationError() }
        catch { return (photos, [:], error.localizedDescription) }
    }
    func recordOpened(_ source: IOSPhotoPreviewSource, preview: UIImage?, store: RecentPhotoStore) throws {
        let photo = try source.file.withReadAccess {
            try store.recordOpened(url: $0, identity: source.identity, displayName: source.displayName, isRaw: source.isRaw)
        }
        if let preview, let bytes = try? IOSPhotoPreviewPlan.thumbnailData(preview) {
            let key = PhotoPreviewCacheKey(identity: Data(photo.id.utf8), adjustments: Data("last-opened".utf8), edge: IOSPhotoPreviewPlan.edge)
            try? store.savePreview(bytes, key: key, for: photo.identity)
        }
    }
    func remove(_ photo: RecentPhoto, store: RecentPhotoStore) throws { try store.remove(photo.id) }
    func source(for photo: RecentPhoto, store: RecentPhotoStore) throws -> IOSPhotoPreviewSource {
        try Task.checkCancellation()
        return .init(identity: photo.identity, file: .externallyManaged(try store.sourceURL(for: photo)), displayName: photo.displayName, isRaw: photo.isRaw)
    }
    func lastPreview(_ photo: RecentPhoto, store: RecentPhotoStore) throws -> Data? { try store.lastPreview(for: photo) }
    func record(for identity: PhotoIdentity, isX3f: Bool, editDirectory: URL) throws -> PhotoEditRecord {
        try Task.checkCancellation()
        return try EditPersistence(directory: editDirectory).readState(for: identity, isX3f: isX3f)
    }
    func original(_ source: IOSPhotoPreviewSource) -> UIImage? {
        guard !Task.isCancelled else { return nil }
        return source.file.withReadAccess { url in
            if let image = CGImageSourceCreateWithURL(url as CFURL, nil),
               let small = CGImageSourceCreateThumbnailAtIndex(image, 0, [
                kCGImageSourceCreateThumbnailFromImageIfAbsent: false,
                kCGImageSourceCreateThumbnailFromImageAlways: !source.isRaw,
                kCGImageSourceCreateThumbnailWithTransform: true,
                kCGImageSourceThumbnailMaxPixelSize: IOSPhotoPreviewPlan.edge
               ] as CFDictionary) {
                return UIImage(cgImage: small)
            }
            if source.isRaw,
               let x3fThumb = X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: IOSPhotoPreviewPlan.edge) {
                return UIImage(cgImage: x3fThumb)
            }
            return nil
        }
    }
    func image(_ source: IOSPhotoPreviewSource, record: PhotoEditRecord, look: URL?, editDirectory: URL,
               recentStore: RecentPhotoStore?) throws -> Data {
        defer {
            if queueState.endRequest() {
                cachedProcessor = nil
            }
        }
        let edits = try EditPersistence(directory: editDirectory)
        var renderedData: Data?
        let outcome = try EditedPhotoPreviewCoordinator.loadOrRenderThumbnail(
            cache: cache,
            makePlan: { try IOSPhotoPreviewPlan(source: source, record: record, look: look, digestCache: digestCache) },
            isCurrent: { try $0.isCurrent(in: edits, digestCache: digestCache) },
            key: { $0.key },
            render: { plan in
                let processor: Sony2FujiProcessor
                if let existing = self.cachedProcessor {
                    processor = existing
                } else {
                    let created = Sony2FujiProcessor()
                    self.processorBuilds += 1
                    self.cachedProcessor = created
                    processor = created
                }
                let settings = plan.settings
                let image: UIImage
                do {
                    image = try source.file.withReadAccess { url in
                        if settings.isHDREditing {
                            let frame = try processor.processHDR(url: url, settings: settings.hdr!.previewSettings(),
                                previewLongEdge: IOSPhotoPreviewPlan.edge, processing: settings.processing,
                                rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening,
                                proRAWDecodeVersion: settings.proRAWDecodeVersion,
                                cancelled: { Task.isCancelled })
                            return try UIImage(cgImage: HDRPresentation.makeSDRImage(frame))
                        }
                        if source.isRaw {
                            let frame = try processor.processRaw(url: url, settings: settings, previewLongEdge: CGFloat(IOSPhotoPreviewPlan.edge),
                                lutURL: look, viewportPreview: true)
                            guard let image = processor.makeUIImage(from: frame.buffer, orientation: frame.orientation) else { throw CocoaError(.fileReadCorruptFile) }
                            return image
                        }
                        let input = try processor.loadRasterBuffer(url: url, previewLongEdge: IOSPhotoPreviewPlan.edge)
                        let output = try processor.processBuffer(buffer: input.buffer, settings: settings, previewLongEdge: CGFloat(IOSPhotoPreviewPlan.edge),
                            lutURL: look, viewportPreview: true)
                        guard let image = processor.makeUIImage(from: output, orientation: .up) else { throw CocoaError(.fileReadCorruptFile) }
                        return image
                    }
                } catch {
                    if !(error is CancellationError) {
                        self.cachedProcessor = nil
                    }
                    throw error
                }
                renderedData = try IOSPhotoPreviewPlan.thumbnailData(image)
                guard let cg = image.cgImage else { throw CocoaError(.fileReadCorruptFile) }
                return cg
            },
            encode: { _ in
                guard let renderedData else { throw CocoaError(.fileWriteUnknown) }
                return renderedData
            },
            onCacheMissWrite: { plan, data in
                try? recentStore?.savePreview(data, key: plan.key, for: source.identity)
            }
        )
        return outcome.data
    }
    func accept(_ source: IOSPhotoPreviewSource, record: PhotoEditRecord, image: UIImage, look: URL?, editDirectory: URL,
                recentStore: RecentPhotoStore?) throws {
        let edits = try EditPersistence(directory: editDirectory)
        _ = try EditedPhotoPreviewCoordinator.acceptThumbnail(
            cache: cache,
            makePlan: { try IOSPhotoPreviewPlan(source: source, record: record, look: look, digestCache: digestCache) },
            isCurrent: { try $0.isCurrent(in: edits, digestCache: digestCache) },
            key: { $0.key },
            encode: { try IOSPhotoPreviewPlan.thumbnailData(image) },
            onAccepted: { plan, data in
                try? recentStore?.savePreview(data, key: plan.key, for: source.identity)
            }
        )
    }
}
