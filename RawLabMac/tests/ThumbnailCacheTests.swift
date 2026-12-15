import RawLabKit
import AppKit
import Combine
import CryptoKit
import Darwin
import Foundation
import ImageIO

// Standalone model stub for RenderEngine / AIPreparation so MacEditedPhotoPreviews
// can be tested deterministically without linking the C++ ISP static libraries.
final class AIPreparation: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    let progress: (Int, UInt64, UInt64) -> Void
    init(progress: @escaping (Int, UInt64, UInt64) -> Void) { self.progress = progress }
    func cancel() { lock.lock(); cancelled = true; lock.unlock() }
    var isCancelled: Bool { lock.lock(); defer { lock.unlock() }; return cancelled }
    @discardableResult func report(phase: Int, completed: UInt64, total: UInt64) -> Int32 {
        guard !isCancelled else { return 0 }
        progress(phase, completed, total)
        return isCancelled ? 0 : 1
    }
}

enum HDRCameraProfileAssetStore {
    static var directory: URL { FileManager.default.temporaryDirectory }
    static func url(for profile: HDRCameraProfile) throws -> URL {
        directory.appendingPathComponent(String(describing: profile))
    }
}

enum MacGPUModePreference: String, Sendable {
    case auto
    case cpuOnly
    case forceGPU

    static let preferenceKey = "rendering.gpuMode"

    static func current(defaults: UserDefaults = .standard) -> Self {
        switch defaults.string(forKey: preferenceKey) {
        case "cpuOnly", "cpu", "off": return .cpuOnly
        case "forceGPU", "force": return .forceGPU
        default: return .auto
        }
    }

    var coreMode: sony2fuji_gpu_mode {
        switch self {
        case .auto: return SONY2FUJI_GPU_AUTO
        case .cpuOnly: return SONY2FUJI_GPU_OFF
        case .forceGPU: return SONY2FUJI_GPU_FORCE
        }
    }
}

final class RenderEngine {
    struct Frame {
        let image: CGImage
    }

    private static let lock = NSLock()
    private static var _renderCalls = 0
    private static var _failNextRender = false
    static var renderCalls: Int {
        lock.lock(); defer { lock.unlock() }
        return _renderCalls
    }
    static var failNextRender: Bool {
        get { lock.lock(); defer { lock.unlock() }; return _failNextRender }
        set { lock.lock(); _failNextRender = newValue; lock.unlock() }
    }
    static func resetCounts() {
        lock.lock(); _renderCalls = 0; _failNextRender = false; lock.unlock()
    }

    private static var _resolvedAIModelDirectory: URL? = nil
    static var bundledAIModel: URL? { nil }
    static let aiModelAvailabilityDidChangeNotification = Notification.Name("RawLabMac.RenderEngine.aiModelAvailabilityDidChange")
    static var resolvedAIModelDirectory: URL? {
        get { lock.lock(); defer { lock.unlock() }; return _resolvedAIModelDirectory }
        set { lock.lock(); _resolvedAIModelDirectory = newValue; lock.unlock() }
    }

    static func isRasterInput(_ url: URL) -> Bool {
        !DirectoryContents.rawExtensions.contains(url.pathExtension.lowercased())
    }

    static func isX3fInput(_ url: URL?) -> Bool { url?.pathExtension.lowercased() == "x3f" }

    static func validateAIInput(_ url: URL, settings: Adjustments) throws {}

    let currentGPUMode: sony2fuji_gpu_mode
    let currentAIModelDirectory: URL?

    init(gpuMode: sony2fuji_gpu_mode = SONY2FUJI_GPU_AUTO, aiModelDirectory: URL? = RenderEngine.resolvedAIModelDirectory) throws {
        currentGPUMode = gpuMode
        currentAIModelDirectory = aiModelDirectory
    }

    func prepareAI(_ url: URL, settings: Adjustments, progress: AIPreparation) throws {}

    func render(_ url: URL, settings: Adjustments, lut: URL?, edge: Int, viewportPreview: Bool = false, includeStatistics: Bool = true) throws -> Frame? {
        Self.lock.lock()
        let shouldFail = Self._failNextRender
        Self._failNextRender = false
        Self.lock.unlock()
        if shouldFail {
            throw CocoaError(.coderInvalidValue)
        }
        if let lut, !FileManager.default.fileExists(atPath: lut.path) {
            throw CocoaError(.fileNoSuchFile)
        }
        Self.lock.lock()
        Self._renderCalls += 1
        Self.lock.unlock()
        let width = max(16, min(edge, 240))
        let height = max(16, width * 2 / 3)
        let context = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        let normalized = max(0, min(1, (settings.exposure + 4) / 8))
        context.setFillColor(red: CGFloat(normalized), green: 0.35, blue: 0.2, alpha: 1)
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        return Frame(image: context.makeImage()!)
    }
}

@main
struct ThumbnailCacheTests {
    static func check(_ condition: @autoclosure () -> Bool, _ message: String, line: UInt = #line) {
        if !condition() {
            fputs("FAIL (line \(line)): \(message)\n", stderr)
            exit(1)
        }
    }

    private static func writePNG(to url: URL, width: Int = 360, height: Int = 240, red: CGFloat = 0.25) throws {
        let context = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        context.setFillColor(red: red, green: 0.45, blue: 0.65, alpha: 1)
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let rep = NSBitmapImageRep(cgImage: context.makeImage()!)
        try rep.representation(using: .png, properties: [:])!.write(to: url, options: .atomic)
    }

    @MainActor
    static func main() async throws {
        let root = FileManager.default.temporaryDirectory
            .resolvingSymlinksInPath()
            .appendingPathComponent("rawlab-thumbnail-cache-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        try await verifyUneditedCacheHitAndDeduplication(in: root)
        try await verifyKeyIsolationAndCostLimit(in: root)
        try await verifyEditedPreviewHitAndInvalidation(in: root)
        try await verifyFirstEditRacesInFlightOriginalDecode(in: root)
        try await verifyUnwatchedReplacementRejectsInFlightOriginal(in: root)
        try await verifyResetIdempotentSingleInvalidation(in: root)
        try await verifyLookRemovalAndRenderFailureClearStaleTile(in: root)
        try await verifyOffMainThreadFilmScanAndCorruptRecordDiagnostics(in: root)
        try await verifyFolderRefreshInvalidation(in: root)
        try await verifyLUTResourceDigestCacheAndInvalidation(in: root)
        try await verifyCommitEditPersistenceReadBudget(in: root)
        try await verifyWatchReadDoesNotDropDecodeOrLivelock(in: root)
        try await verifyRecordNotBlockedBySlowEditedRender(in: root)
        try await verifyThumbnailDecodeTaskCancellation(in: root)
        try await verifyUnbundledDownloadedAIModelThumbnailResolution(in: root)

        print("PASS: thumbnail cache hit without re-decode, edited/unedited key isolation, byte-cost eviction, and edit/reset/refresh invalidation")
    }

    @MainActor
    private static func verifyUneditedCacheHitAndDeduplication(in root: URL) async throws {
        let dir = root.appendingPathComponent("unedited", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photo = dir.appendingPathComponent("sample.png")
        try writePNG(to: photo)

        let thumbnails = PhotoThumbnails()
        check(thumbnails.totalCostLimit == PhotoThumbnails.defaultTotalCostLimit, "Default totalCostLimit configured")
        check(thumbnails.decodeCount == 0, "Fresh cache starts at 0 decodes")

        let first = await thumbnails.image(for: photo)
        check(first != nil, "First fetch decodes thumbnail")
        check(thumbnails.decodeCount == 1, "First fetch performs 1 decode")

        let second = await thumbnails.image(for: photo)
        check(second === first, "Second fetch returns identical cached NSImage instance")
        check(thumbnails.decodeCount == 1, "Second fetch hits NSCache without re-decoding")

        // Concurrent requests for the same cold key coalesce into a single decode.
        let photo2 = dir.appendingPathComponent("concurrent.png")
        try writePNG(to: photo2, red: 0.6)
        async let concurrentA = thumbnails.image(for: photo2)
        async let concurrentB = thumbnails.image(for: photo2)
        let (resA, resB) = await (concurrentA, concurrentB)
        check(resA != nil && resA === resB, "Concurrent requests share decoded image")
        check(thumbnails.decodeCount == 2, "Concurrent requests decode cold photo only once")

        // Symlink to same file resolves to the same canonical cache key and hits without re-decoding.
        let symlink = dir.appendingPathComponent("alias.png")
        try FileManager.default.createSymbolicLink(at: symlink, withDestinationURL: photo)
        let viaSymlink = await thumbnails.image(for: symlink)
        check(viaSymlink === first && thumbnails.decodeCount == 2, "Symlink resolves to canonical cached entry")
    }

    @MainActor
    private static func verifyKeyIsolationAndCostLimit(in root: URL) async throws {
        let dir = root.appendingPathComponent("keys", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photo = dir.appendingPathComponent("photo.png")
        try writePNG(to: photo, width: 320, height: 240)

        let unedited180 = PhotoThumbnailCacheKey(uneditedFileAt: photo, maxPixelSize: 180)!
        let unedited256 = PhotoThumbnailCacheKey(uneditedFileAt: photo, maxPixelSize: 256)!
        check(unedited180 != unedited256, "Cache key distinguishes maxPixelSize")

        let editedV1 = PhotoThumbnailCacheKey(
            path: unedited180.path, fileSize: unedited180.fileSize,
            modified: unedited180.modified, fileNumber: unedited180.fileNumber,
            maxPixelSize: 256, appliesAdjustments: true, adjustmentRevision: "rev-1"
        )
        let editedV2 = PhotoThumbnailCacheKey(
            path: unedited180.path, fileSize: unedited180.fileSize,
            modified: unedited180.modified, fileNumber: unedited180.fileNumber,
            maxPixelSize: 256, appliesAdjustments: true, adjustmentRevision: "rev-2"
        )
        let uneditedSameEdge = PhotoThumbnailCacheKey(
            path: unedited180.path, fileSize: unedited180.fileSize,
            modified: unedited180.modified, fileNumber: unedited180.fileNumber,
            maxPixelSize: 256, appliesAdjustments: false, adjustmentRevision: nil
        )
        check(editedV1 != unedited180 && editedV1 != uneditedSameEdge, "Cache key distinguishes edited vs unedited for identical path and edge")
        check(editedV1 != editedV2, "Cache key distinguishes adjustment revisions")

        let thumbnails = PhotoThumbnails()
        let rawImage = await thumbnails.image(for: photo)!
        let editedImage = NSImage(size: NSSize(width: 256, height: 170), flipped: false) { rect in
            NSColor.orange.setFill(); rect.fill(); return true
        }
        thumbnails.store(editedImage, for: editedV1)
        check(thumbnails.cachedImage(for: unedited180) === rawImage, "Unedited entry preserved alongside edited entry")
        check(thumbnails.cachedImage(for: editedV1) === editedImage, "Edited entry stored under distinct key")
        check(thumbnails.cachedImage(for: editedV2) == nil, "Different adjustment revision misses cache")

        // Verify pixel-byte cost estimation and NSCache totalCostLimit eviction.
        let singleCost = PhotoThumbnails.imageCost(rawImage)
        check(singleCost >= 180 * 135 * 4, "Image cost reflects uncompressed RGBA pixel bytes (\(singleCost))")

        let bounded = PhotoThumbnails(totalCostLimit: singleCost * 2, countLimit: 100)
        var keys: [PhotoThumbnailCacheKey] = []
        for idx in 0..<6 {
            let file = dir.appendingPathComponent("item-\(idx).png")
            try writePNG(to: file, width: 320, height: 240, red: CGFloat(idx) / 10.0)
            keys.append(PhotoThumbnailCacheKey(uneditedFileAt: file)!)
            _ = await bounded.image(for: file)
        }
        let retainedCount = keys.filter { bounded.cachedImage(for: $0) != nil }.count
        check(retainedCount < keys.count && retainedCount <= 2,
              "NSCache totalCostLimit evicts older entries under memory budget (retained \(retainedCount)/\(keys.count))")
    }

    @MainActor
    private static func verifyEditedPreviewHitAndInvalidation(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("edited-flow", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let photo = dir.appendingPathComponent("frame.png")
        try writePNG(to: photo)

        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)

        // 1. Prime unedited thumbnail first (as WorkspacePhotoTile does before edits).
        let initialRecord = try await previews.record(for: photo)
        check(!MacPhotoPreviewPlan.isEdited(initialRecord), "Initially unedited")
        let uneditedImg = await previews.originalImage(for: photo, identity: initialRecord.identity)
        check(uneditedImg != nil && thumbnails.decodeCount == 1, "Unedited thumbnail decoded once")
        check(previews.cachedThumbnail(for: photo)?.isEdited == false, "Active presentation tracks unedited thumbnail")

        // 2. Commit edit v1 (exposure = +1.0): EditPersistence automatically invalidates without manual calls.
        let revisionBeforeV1 = previews.revision
        var settingsV1 = Adjustments(); settingsV1.exposureMode = .sensor; settingsV1.exposure = 1.0
        let outcomeV1 = session.commitEdit(expected: initialRecord, state: MacPhotoEditState(settings: settingsV1, filmID: ""))
        check(outcomeV1.status == .applied, "Edit v1 committed")
        check(previews.revision > revisionBeforeV1, "Edit v1 automatically advances preview revision")

        // Active unedited presentation must not masquerade as current after automatic edit invalidation.
        check(previews.cachedThumbnail(for: photo) == nil, "Edit invalidation clears stale unedited active presentation")

        // 3. Render edited preview v1 once; second fetch (simulating view rebuild) must hit memory NSCache.
        let recordV1 = try await previews.record(for: photo)
        check(MacPhotoPreviewPlan.isEdited(recordV1), "Record v1 is edited")
        let planV1 = try MacPhotoPreviewPlan(record: recordV1, films: [])
        let keyV1 = PhotoThumbnailCacheKey(identity: recordV1.identity, previewKey: planV1.key)

        let renderedV1First = try await previews.image(for: recordV1)
        let statsAfterFirst = await previews.renderStats()
        check(RenderEngine.renderCalls == 1 && statsAfterFirst.renders == 1 && statsAfterFirst.decodes == 1,
              "Cold edited preview renders and decodes once")
        check(renderedV1First !== uneditedImg, "Edited thumbnail is distinct from unedited thumbnail")

        // Delete disk preview cache to prove subsequent rebuild hits in-memory NSCache rather than disk.
        try? FileManager.default.removeItem(at: diskCacheDir)

        let rebuildPresentation = previews.cachedThumbnail(for: photo)
        check(rebuildPresentation?.image === renderedV1First && rebuildPresentation?.isEdited == true,
              "View rebuild synchronously hits cached edited presentation")
        let cachedHit = await previews.cachedImage(for: recordV1)
        check(cachedHit === renderedV1First, "cachedImage(for:) hits NSCache")
        let renderedV1Second = try await previews.image(for: recordV1)
        let statsAfterSecond = await previews.renderStats()
        check(renderedV1Second === renderedV1First, "Second image(for:) returns same NSImage instance")
        check(RenderEngine.renderCalls == 1 && statsAfterSecond.renders == 1 && statsAfterSecond.diskReads == 0 && statsAfterSecond.decodes == 1,
              "Second fetch performs zero RAW renders, zero disk reads, and zero PNG decodes")

        // 4. Edit again to v2 (exposure = +2.2): v1 must be automatically evicted from NSCache without manual calls.
        let revisionBeforeV2 = previews.revision
        var settingsV2 = settingsV1; settingsV2.exposure = 2.2
        let outcomeV2 = session.commitEdit(expected: recordV1, state: MacPhotoEditState(settings: settingsV2, filmID: ""))
        check(outcomeV2.status == .applied, "Edit v2 committed")
        check(previews.revision > revisionBeforeV2, "Edit v2 automatically advances preview revision")

        check(thumbnails.cachedImage(for: keyV1) == nil, "Edit v2 automatically evicts v1 edited entry from NSCache")
        check(previews.cachedThumbnail(for: photo) == nil, "Edit v2 automatically clears v1 active presentation")
        let staleV1 = await previews.cachedImage(for: recordV1)
        check(staleV1 == nil, "Stale record v1 no longer resolves cached image")

        let recordV2 = try await previews.record(for: photo)
        let planV2 = try MacPhotoPreviewPlan(record: recordV2, films: [])
        let keyV2 = PhotoThumbnailCacheKey(identity: recordV2.identity, previewKey: planV2.key)
        let renderedV2 = try await previews.image(for: recordV2)
        check(RenderEngine.renderCalls == 2, "Edit v2 renders updated preview once")
        check(thumbnails.cachedImage(for: keyV2) === renderedV2, "Edit v2 stored in NSCache")

        // 5. Reset to unmodified: v2 must be automatically evicted without manual calls; unedited entry stays valid.
        let revisionBeforeReset = previews.revision
        let cleared = try session.resetToUnmodified(photo)
        check(cleared.state == nil, "Reset cleared persisted state")
        check(previews.revision > revisionBeforeReset, "Reset automatically advances preview revision")

        check(thumbnails.cachedImage(for: keyV2) == nil, "Reset automatically evicts edited entry from NSCache")
        check(previews.cachedThumbnail(for: photo) == nil, "Reset automatically clears edited active presentation")

        let recordAfterReset = try await previews.record(for: photo)
        check(!MacPhotoPreviewPlan.isEdited(recordAfterReset), "Record is unedited after reset")
        let restoredOriginal = await previews.originalImage(for: photo, identity: recordAfterReset.identity)
        check(restoredOriginal === uneditedImg && thumbnails.decodeCount == 1,
              "After reset, unedited thumbnail is served from unedited cache entry without re-decoding")
    }

    @MainActor
    private static func verifyFirstEditRacesInFlightOriginalDecode(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("first-edit-race", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        final class DecodeGate: @unchecked Sendable {
            private let lock = NSLock()
            private var armedPath: String?
            private var onEnter: (@Sendable () -> Void)?
            private var releaseSemaphore: DispatchSemaphore?

            func arm(for url: URL, onEnter: @escaping @Sendable () -> Void) -> DispatchSemaphore {
                let sem = DispatchSemaphore(value: 0)
                lock.lock()
                armedPath = PhotoThumbnailCacheKey.canonicalPath(for: url)
                self.onEnter = onEnter
                releaseSemaphore = sem
                lock.unlock()
                return sem
            }

            func interceptIfNeeded(for url: URL) {
                let path = PhotoThumbnailCacheKey.canonicalPath(for: url)
                lock.lock()
                guard armedPath == path, let sem = releaseSemaphore else {
                    lock.unlock()
                    return
                }
                let callback = onEnter
                armedPath = nil
                onEnter = nil
                releaseSemaphore = nil
                lock.unlock()
                callback?()
                _ = sem.wait(timeout: .now() + 5)
            }
        }

        let gate = DecodeGate()
        // Enable observesEditPersistence to match PhotoThumbnails.shared alongside MacEditedPhotoPreviews.
        let thumbnails = PhotoThumbnails(observesEditPersistence: true) { url, maxPixelSize in
            gate.interceptIfNeeded(for: url)
            guard let source = CGImageSourceCreateWithURL(url as CFURL, nil),
                  let cgImage = CGImageSourceCreateThumbnailAtIndex(source, 0, [
                      kCGImageSourceCreateThumbnailFromImageAlways: true,
                      kCGImageSourceCreateThumbnailWithTransform: true,
                      kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
                      kCGImageSourceShouldCache: false
                  ] as CFDictionary) else { return nil }
            return NSImage(cgImage: cgImage, size: NSSize(width: cgImage.width, height: cgImage.height))
        }
        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)

        // Case A: First edit committed AND edited thumbnail stored while pre-edit originalImage decode is in flight.
        let photo1 = dir.appendingPathComponent("race-after-render.png")
        try writePNG(to: photo1, red: 0.15)
        let path1 = PhotoThumbnailCacheKey.canonicalPath(for: photo1)
        let initial1 = try await previews.record(for: photo1)
        check(!MacPhotoPreviewPlan.isEdited(initial1), "Photo 1 starts unedited")
        check(thumbnails.editGeneration(forPath: path1) == 0, "Unedited photo starts at editGeneration 0")

        let (enteredStream1, enteredCont1) = AsyncStream<Void>.makeStream()
        let release1 = gate.arm(for: photo1) { enteredCont1.yield() }
        let inFlightOriginal1 = Task { @MainActor in
            await previews.originalImage(for: photo1, identity: initial1.identity, recordAsActive: true)
        }
        var iter1 = enteredStream1.makeAsyncIterator()
        _ = await iter1.next()

        // Commit the very first edit (before beginEditedRender or store has ever run for path1).
        var settings1 = Adjustments(); settings1.exposureMode = .sensor; settings1.exposure = 1.4
        let state1 = MacPhotoEditState(settings: settings1, filmID: "")
        let commit1 = session.commitEdit(expected: initial1, state: state1)
        check(commit1.status == .applied, "First edit committed while unedited decode is in flight")
        check(thumbnails.editGeneration(forPath: path1) == 1,
              "First edit immediately advances editGeneration from 0 to 1 without waiting for render")
        check(thumbnails.editedInvalidationCount == 1 && previews.editedInvalidationCount == 1,
              "First edit advances invalidation counters once even with dual persistence observers")

        // Verify idempotency: duplicate notifications / reconcile calls for the same edit state must not re-advance.
        let editedRecord1 = commit1.saved!
        let rev1 = MacEditPersistence.editedRevision(for: state1, atPath: path1, analogAvailable: true)!
        let editedRev1 = PhotoThumbnails.EditedRevision(
            identity: editedRecord1.identity.thumbnailFileIdentity,
            revision: rev1
        )
        NotificationCenter.default.post(
            name: MacEditPersistence.didChangeRecordsNotification,
            object: nil,
            userInfo: [
                MacEditPersistence.directoryPathUserInfoKey: store.canonicalDirectoryPath,
                MacEditPersistence.changedRecordsUserInfoKey: [path1: editedRecord1],
                MacEditPersistence.invalidatedPathsUserInfoKey: Set([path1]),
                MacEditPersistence.editedRevisionsUserInfoKey: [path1: rev1],
                MacEditPersistence.fileIdentitiesUserInfoKey: [path1: (
                    editedRecord1.identity.size,
                    editedRecord1.identity.modified,
                    editedRecord1.identity.fileNumber
                )]
            ]
        )
        check(!thumbnails.reconcileEditedRevision(editedRev1, atPath: path1),
              "Duplicate reconcileEditedRevision for identical revision is a no-op")
        check(thumbnails.editGeneration(forPath: path1) == 1,
              "Duplicate notifications for same edit do not advance editGeneration again")
        check(thumbnails.editedInvalidationCount == 1 && previews.editedInvalidationCount == 1,
              "Duplicate notifications for same edit do not increment invalidation counts")

        // Render and store edited preview while unedited decode is still blocked in flight.
        let editedImg1 = try await previews.image(for: editedRecord1)
        check(previews.cachedThumbnail(for: photo1)?.image === editedImg1 && previews.cachedThumbnail(for: photo1)?.isEdited == true,
              "Edited thumbnail active at generation 1 before in-flight original decode finishes")

        // Release in-flight unedited decode captured at generation 0; it must NOT overwrite activeKeys.
        release1.signal()
        let lateOriginalImg1 = await inFlightOriginal1.value
        check(lateOriginalImg1 != nil && lateOriginalImg1 !== editedImg1, "In-flight unedited decode completed")
        check(previews.cachedThumbnail(for: photo1)?.image === editedImg1 && previews.cachedThumbnail(for: photo1)?.isEdited == true,
              "Late pre-edit originalImage decode rejected and did not overwrite edited active presentation")

        var tile1 = WorkspacePhotoTileState()
        tile1.appear(url: photo1, previews: previews)
        check(tile1.thumbnail === editedImg1 && tile1.edited && tile1.adjustedThumbnail,
              "Rebuilt tile onAppear displays edited image rather than late pre-edit original")
        await tile1.refresh(url: photo1, previews: previews)
        check(tile1.thumbnail === editedImg1 && tile1.edited && tile1.adjustedThumbnail && tile1.notice == nil,
              "Tile refresh keeps displaying edited image after late pre-edit decode")

        // Case B: Unedited WorkspacePhotoTileState.refresh starts decode, first edit commits, late decode finishes before edited render, then tile refreshes.
        let photo2 = dir.appendingPathComponent("race-before-render.png")
        try writePNG(to: photo2, red: 0.55)
        let path2 = PhotoThumbnailCacheKey.canonicalPath(for: photo2)

        let (enteredStream2, enteredCont2) = AsyncStream<Void>.makeStream()
        let release2 = gate.arm(for: photo2) { enteredCont2.yield() }
        var tile2 = WorkspacePhotoTileState()
        let staleTileTask = Task { @MainActor in
            var copy = tile2
            await copy.refresh(url: photo2, previews: previews)
            return copy
        }
        var iter2 = enteredStream2.makeAsyncIterator()
        _ = await iter2.next()

        let initial2 = try store.readState(for: photo2)
        let commit2 = session.commitEdit(expected: initial2, state: state1)
        check(commit2.status == .applied && thumbnails.editGeneration(forPath: path2) == 1,
              "First edit on photo 2 advances editGeneration from 0 to 1 while tile original decode is in flight")
        staleTileTask.cancel()
        release2.signal()
        _ = await staleTileTask.value

        check(previews.cachedThumbnail(for: photo2) == nil,
              "Late unedited decode from cancelled pre-edit tile refresh is rejected from activeKeys")
        await tile2.refresh(url: photo2, previews: previews)
        let uneditedKey2 = PhotoThumbnailCacheKey(uneditedFileAt: photo2)!
        let cachedUnedited2 = thumbnails.cachedImage(for: uneditedKey2)
        check(cachedUnedited2 != nil, "Unedited NSCache key remains intact without relaxing cache key dimensions")
        check(tile2.edited && tile2.adjustedThumbnail && tile2.thumbnail != nil && tile2.thumbnail !== cachedUnedited2 && tile2.notice == nil,
              "Tile ultimately displays edited image instead of pre-edit original")

        // Case C: Re-entering edited state after reset while a post-reset unedited decode is in flight.
        let cleared2 = try session.resetToUnmodified(photo2)
        check(cleared2.state == nil && thumbnails.editGeneration(forPath: path2) == 2,
              "Reset advances editGeneration to 2")
        thumbnails.invalidate(for: photo2)
        let genAfterFileInvalidate = thumbnails.editGeneration(forPath: path2)

        let (enteredStream3, enteredCont3) = AsyncStream<Void>.makeStream()
        let release3 = gate.arm(for: photo2) { enteredCont3.yield() }
        let inFlightPostReset = Task { @MainActor in
            await previews.originalImage(for: photo2, identity: cleared2.identity, recordAsActive: true)
        }
        var iter3 = enteredStream3.makeAsyncIterator()
        _ = await iter3.next()

        var settings3 = settings1; settings3.exposure = 2.1
        let commit3 = session.commitEdit(expected: cleared2, state: MacPhotoEditState(settings: settings3, filmID: ""))
        check(commit3.status == .applied && thumbnails.editGeneration(forPath: path2) == genAfterFileInvalidate + 1,
              "Re-editing after reset immediately advances editGeneration again")
        let editedImg3 = try await previews.image(for: commit3.saved!)
        release3.signal()
        _ = await inFlightPostReset.value
        check(previews.cachedThumbnail(for: photo2)?.image === editedImg3 && previews.cachedThumbnail(for: photo2)?.isEdited == true,
              "Post-reset in-flight unedited decode cannot overwrite newly re-edited presentation")

        // Case D: Same-name file replacement (idA -> idB) + invalidate(for:) (.invalidated) + recommitting identical edit parameters (R1).
        let photo3 = dir.appendingPathComponent("same-name-replaced.png")
        try writePNG(to: photo3, width: 360, height: 240, red: 0.25)
        let path3 = PhotoThumbnailCacheKey.canonicalPath(for: photo3)
        let initialA = try await previews.record(for: photo3)
        let idA = initialA.identity
        check(!MacPhotoPreviewPlan.isEdited(initialA) && thumbnails.editGeneration(forPath: path3) == 0,
              "Photo 3 (idA) starts unedited at editGeneration 0")

        let rev3 = MacEditPersistence.editedRevision(for: state1, atPath: path3, analogAvailable: true)!
        let commitA = session.commitEdit(expected: initialA, state: state1)
        check(commitA.status == .applied && thumbnails.editGeneration(forPath: path3) == 1,
              "Editing idA advances editGeneration from 0 to 1")
        let editedImgA = try await previews.image(for: commitA.saved!)
        check(previews.cachedThumbnail(for: photo3)?.image === editedImgA && previews.cachedThumbnail(for: photo3)?.isEdited == true,
              "idA edited thumbnail cached as active")

        // Replace photo3 on disk at the same path with new file identity idB != idA; watchedFileDidChange / invalidate(for:) marks old state invalidated.
        try writePNG(to: photo3, width: 420, height: 280, red: 0.75)
        let unmodifiedB = try store.readState(for: photo3)
        let idB = unmodifiedB.identity
        check(idB != idA && unmodifiedB.state == nil && !MacPhotoPreviewPlan.isEdited(unmodifiedB),
              "Replaced file has distinct identity idB != idA and is unedited in EditPersistence")
        previews.invalidate(for: photo3)
        let genAfterReplaceInvalidate = thumbnails.editGeneration(forPath: path3)
        check(genAfterReplaceInvalidate == 2 && previews.cachedThumbnail(for: photo3) == nil,
              "invalidate(for:) after file replacement advances editGeneration to 2 and clears activeKeys")

        let (enteredStreamB, enteredContB) = AsyncStream<Void>.makeStream()
        let releaseB = gate.arm(for: photo3) { enteredContB.yield() }
        let inFlightOriginalB = Task { @MainActor in
            await previews.originalImage(for: photo3, identity: idB, recordAsActive: true)
        }
        var iterB = enteredStreamB.makeAsyncIterator()
        _ = await iterB.next()

        let thumbInvBeforeB = thumbnails.editedInvalidationCount
        let previewInvBeforeB = previews.editedInvalidationCount
        let commitB = session.commitEdit(expected: unmodifiedB, state: state1)
        let savedB = commitB.saved!
        check(commitB.status == .applied && MacEditPersistence.editedRevision(for: savedB.state, atPath: path3, analogAvailable: true) == rev3,
              "Committed identical edit parameters (same revision R1) onto replacement file idB")
        check(thumbnails.editGeneration(forPath: path3) == genAfterReplaceInvalidate + 1,
              "Recommitting identical edit parameters onto replaced file idB advances editGeneration")
        check(thumbnails.editedInvalidationCount == thumbInvBeforeB + 1 && previews.editedInvalidationCount == previewInvBeforeB + 1,
              "Replacement edit advances invalidation counters once")

        // Duplicate notifications for (idB, R1) remain idempotent.
        let editedRevB = PhotoThumbnails.EditedRevision(identity: idB.thumbnailFileIdentity, revision: rev3)
        NotificationCenter.default.post(
            name: MacEditPersistence.didChangeRecordsNotification,
            object: nil,
            userInfo: [
                MacEditPersistence.directoryPathUserInfoKey: store.canonicalDirectoryPath,
                MacEditPersistence.changedRecordsUserInfoKey: [path3: savedB],
                MacEditPersistence.invalidatedPathsUserInfoKey: Set([path3]),
                MacEditPersistence.editedRevisionsUserInfoKey: [path3: rev3],
                MacEditPersistence.fileIdentitiesUserInfoKey: [path3: (idB.size, idB.modified, idB.fileNumber)]
            ]
        )
        check(!thumbnails.reconcileEditedRevision(editedRevB, atPath: path3),
              "Duplicate reconcileEditedRevision for same (idB, R1) is a no-op")
        check(thumbnails.editGeneration(forPath: path3) == genAfterReplaceInvalidate + 1 &&
              thumbnails.editedInvalidationCount == thumbInvBeforeB + 1 &&
              previews.editedInvalidationCount == previewInvBeforeB + 1,
              "Duplicate notifications for (idB, R1) keep editGeneration and editedInvalidationCount stable")

        let editedImgB = try await previews.image(for: savedB)
        releaseB.signal()
        let lateOriginalB = await inFlightOriginalB.value
        check(lateOriginalB != nil && lateOriginalB !== editedImgB,
              "In-flight originalImage(idB) decode completed")
        check(previews.cachedThumbnail(for: photo3)?.image === editedImgB && previews.cachedThumbnail(for: photo3)?.isEdited == true,
              "In-flight originalImage(idB) cannot overwrite edited active presentation after same-parameter recommit")
        let uneditedKeyB = PhotoThumbnailCacheKey(uneditedFileAt: photo3)!
        check(thumbnails.cachedImage(for: uneditedKeyB) === lateOriginalB,
              "Unedited NSCache key for idB remains intact alongside edited key")

        var tileB = WorkspacePhotoTileState()
        tileB.appear(url: photo3, previews: previews)
        check(tileB.thumbnail === editedImgB && tileB.edited && tileB.adjustedThumbnail,
              "Tile onAppear displays idB edited thumbnail rather than original")
        await tileB.refresh(url: photo3, previews: previews)
        check(tileB.thumbnail === editedImgB && tileB.edited && tileB.adjustedThumbnail && tileB.notice == nil,
              "Tile refresh keeps displaying idB edited thumbnail")

        // Case E: Unwatched same-name replacement (idB -> idC, no prior invalidate) + recommitting identical edit parameters (R1).
        try writePNG(to: photo3, width: 480, height: 320, red: 0.45)
        let unmodifiedC = try store.readState(for: photo3)
        let idC = unmodifiedC.identity
        check(idC != idB && unmodifiedC.state == nil,
              "Second same-name replacement produces distinct unedited identity idC != idB")
        let genBeforeC = thumbnails.editGeneration(forPath: path3)

        let (enteredStreamC, enteredContC) = AsyncStream<Void>.makeStream()
        let releaseC = gate.arm(for: photo3) { enteredContC.yield() }
        let inFlightOriginalC = Task { @MainActor in
            await previews.originalImage(for: photo3, identity: idC, recordAsActive: true)
        }
        var iterC = enteredStreamC.makeAsyncIterator()
        _ = await iterC.next()

        let previewInvBeforeC = previews.editedInvalidationCount
        let commitC = session.commitEdit(expected: unmodifiedC, state: state1)
        check(commitC.status == .applied && thumbnails.editGeneration(forPath: path3) == genBeforeC + 1,
              "Recommitting identical edit parameters onto unwatched replacement idC still advances editGeneration")
        check(thumbnails.cachedImage(for: uneditedKeyB) == nil,
              "Tracking idC drops the unedited thumbnail that was decoded from previous identity idB")
        releaseC.signal()
        let lateOriginalC = await inFlightOriginalC.value
        check(lateOriginalC != nil && previews.cachedThumbnail(for: photo3) == nil,
              "Late originalImage(idC) decode finishing before edited render is rejected from activeKeys")
        var tileC = WorkspacePhotoTileState()
        await tileC.refresh(url: photo3, previews: previews)
        check(tileC.edited && tileC.adjustedThumbnail && tileC.thumbnail != nil && tileC.thumbnail !== lateOriginalC && tileC.notice == nil,
              "Tile displays idC edited thumbnail rather than in-flight originalImage(idC)")
        check(previews.editedInvalidationCount == previewInvBeforeC + 1,
              "Tile refresh after the replacement does not count a second edited invalidation")
    }

    @MainActor
    private static func verifyUnwatchedReplacementRejectsInFlightOriginal(in root: URL) async throws {
        var failures: [String] = []
        for usesNotification in [true, false] {
            let route = usesNotification ? "records-notification" : "render-seed"
            let dir = root.appendingPathComponent("unwatched-replacement-\(route)", isDirectory: true)
            let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
            let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let photo = dir.appendingPathComponent("same-name.png")
            try writePNG(to: photo, width: 360, height: 240, red: 0.25)
            let keyB = PhotoThumbnailCacheKey(uneditedFileAt: photo)!
            let store = try MacEditPersistence(directory: editsDir)
            let idB = try store.readState(for: photo).identity

            let (entered, onEnter) = AsyncStream<Void>.makeStream()
            let release = DispatchSemaphore(value: 0)
            defer { release.signal(); onEnter.finish() }
            let thumbnails = PhotoThumbnails(observesEditPersistence: usesNotification) { url, maxPixelSize in
                // 先解码 idB 的实际像素，再阻塞交付，确保同名替换发生在解码完成之后。
                let source = CGImageSourceCreateWithURL(url as CFURL, nil)
                let cgImage = source.flatMap { CGImageSourceCreateThumbnailAtIndex($0, 0, [
                    kCGImageSourceCreateThumbnailFromImageAlways: true,
                    kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
                    kCGImageSourceShouldCacheImmediately: true
                ] as CFDictionary) }
                let image = cgImage.map { NSImage(cgImage: $0, size: NSSize(width: $0.width, height: $0.height)) }
                check(image != nil, "CASE_E_MN9 \(route): idB pixels decoded before replacement")
                onEnter.yield()
                _ = release.wait(timeout: .now() + 10)
                return image
            }
            let observingPreviews = usesNotification ? MacEditedPhotoPreviews(
                editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails
            ) : nil
            let inFlightOriginalB = Task { await thumbnails.image(for: photo) }
            var iterator = entered.makeAsyncIterator()
            _ = await iterator.next()

            // 不调用 record(for:) 或 invalidate(for:)，让通知或首次渲染先追踪新身份。
            try writePNG(to: photo, width: 480, height: 320, red: 0.75)
            let idC = try store.readState(for: photo).identity
            check(idC != idB, "CASE_E_MN9 \(route): same-name replacement changes file identity")
            var settings = Adjustments(); settings.exposureMode = .sensor; settings.exposure = 1.4
            try store.save(photo, state: MacPhotoEditState(settings: settings, filmID: ""))
            let savedC = try store.readState(for: photo)
            // render-seed 在保存之后才创建预览服务，确保它没有收到持久化通知。
            let previews = observingPreviews ?? MacEditedPhotoPreviews(
                editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails
            )
            let expectedBeforeRender = usesNotification ? 1 : 0
            check(thumbnails.editGeneration(forPath: keyB.path) == UInt64(expectedBeforeRender) &&
                  previews.editedInvalidationCount == expectedBeforeRender,
                  "CASE_E_MN9 \(route): tracking occurs at the intended entry point before render")
            let editedC = try await previews.image(for: savedC)
            check(previews.cachedThumbnail(for: photo)?.image === editedC,
                  "CASE_E_MN9 \(route): idC edited preview is active before idB completes")

            release.signal()
            let deliveredB = await inFlightOriginalB.value
            let cachedB = thumbnails.cachedImage(for: keyB)
            let current = try await previews.record(for: photo)
            let active = previews.cachedThumbnail(for: photo)
            print("CASE_E_MN9 \(route): deliveredBNil=\(deliveredB == nil) cachedBNil=\(cachedB == nil) activeAfterRecordNil=\(active == nil) invDelta=\(previews.editedInvalidationCount) thumbInvDelta=\(thumbnails.editedInvalidationCount)")
            if deliveredB != nil { failures.append("\(route): old idB pixels delivered") }
            if cachedB != nil { failures.append("\(route): old idB pixels cached") }
            if current != savedC || active?.image !== editedC || active?.identity != idC || active?.isEdited != true {
                failures.append("\(route): idC edited preview lost after record refresh")
            }
            if previews.editedInvalidationCount != 1 || thumbnails.editedInvalidationCount != 1 {
                failures.append("\(route): replacement counted more than one invalidation")
            }
        }
        check(failures.isEmpty, "CASE_E_MN9: \(failures.joined(separator: "; "))")
    }

    @MainActor
    private static func verifyResetIdempotentSingleInvalidation(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("reset-idempotency", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let photo = dir.appendingPathComponent("reset-photo.png")
        try writePNG(to: photo, red: 0.35)

        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)

        let initial = try await previews.record(for: photo)
        let uneditedImg = await previews.originalImage(for: photo, identity: initial.identity)!

        // Commit edited state and render edited tile.
        var editedSettings = Adjustments(); editedSettings.exposureMode = .sensor; editedSettings.exposure = 1.5
        let editOutcome = session.commitEdit(expected: initial, state: MacPhotoEditState(settings: editedSettings, filmID: ""))
        check(editOutcome.status == .applied, "Initial edit committed")

        var tile = WorkspacePhotoTileState()
        await tile.refresh(url: photo, previews: previews)
        check(tile.adjustedThumbnail && tile.edited && tile.thumbnail !== uneditedImg, "Tile shows edited thumbnail")

        let thumbInvalidationsBeforeReset = thumbnails.editedInvalidationCount
        let previewInvalidationsBeforeReset = previews.editedInvalidationCount

        // Reset by committing neutral Adjustments (same as EditorModel Reset All via commitAdjustment).
        var neutralSettings = Adjustments(); neutralSettings.exposureMode = .sensor
        let neutralOutcome = session.commitEdit(expected: editOutcome.saved!, state: MacPhotoEditState(settings: neutralSettings, filmID: ""))
        check(neutralOutcome.status == .applied, "Neutral reset state committed")
        check(thumbnails.editedInvalidationCount == thumbInvalidationsBeforeReset + 1,
              "Reset invalidates PhotoThumbnails edited state exactly once")
        check(previews.editedInvalidationCount == previewInvalidationsBeforeReset + 1,
              "Reset invalidates MacEditedPhotoPreviews edited presentation exactly once")

        // Tile refreshes immediately to unedited thumbnail and records activeKeys[path] with isEdited = false.
        await tile.refresh(url: photo, previews: previews)
        check(!tile.edited && !tile.adjustedThumbnail && tile.thumbnail === uneditedImg,
              "Tile refreshes back to cached unedited thumbnail")
        check(previews.cachedThumbnail(for: photo)?.image === uneditedImg && previews.cachedThumbnail(for: photo)?.isEdited == false,
              "Unedited active presentation registered before late exact-frame callback")

        // Simulate late debounced .exact frame completion and duplicate invalidation calls on the neutral record.
        let neutralFrame = try RenderEngine().render(photo, settings: neutralSettings, lut: nil, edge: 256)!.image
        previews.accept(record: neutralOutcome.saved!, image: neutralFrame)
        previews.invalidateEdited(for: photo)
        _ = thumbnails.invalidateEdited(for: photo)

        check(thumbnails.editedInvalidationCount == thumbInvalidationsBeforeReset + 1,
              "Late exact frame / duplicate invalidation does not re-invalidate PhotoThumbnails")
        check(previews.editedInvalidationCount == previewInvalidationsBeforeReset + 1,
              "Late exact frame / duplicate invalidation does not re-invalidate MacEditedPhotoPreviews")

        // View rebuild (WorkspacePhotoTile.onAppear) must synchronously hit unedited thumbnail without nil flash.
        var rebuiltTile = WorkspacePhotoTileState()
        rebuiltTile.appear(url: photo, previews: previews)
        check(rebuiltTile.thumbnail === uneditedImg && !rebuiltTile.edited && !rebuiltTile.adjustedThumbnail,
              "Rebuilt tile synchronously hits unedited thumbnail without placeholder miss")
        check(thumbnails.decodeCount == 1, "Unedited thumbnail never re-decoded across edit, reset, and rebuild")
    }

    @MainActor
    private static func verifyLookRemovalAndRenderFailureClearStaleTile(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("look-removal", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let photo = dir.appendingPathComponent("look-photo.png")
        try writePNG(to: photo, red: 0.2)
        let lut = dir.appendingPathComponent("custom.cube")
        try Data("LUT_3D_SIZE 2\n".utf8).write(to: lut)
        let film = Film(name: "Custom", url: lut, managedID: "managed-custom-look")

        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)
        previews.films = [film]

        let initial = try await previews.record(for: photo)
        let uneditedImg = await previews.originalImage(for: photo, identity: initial.identity)!

        // Apply custom look and render mounted tile.
        var lookSettings = Adjustments(); lookSettings.exposureMode = .sensor
        let lookCommit = session.commitEdit(expected: initial, state: MacPhotoEditState(settings: lookSettings, filmID: film.id))
        check(lookCommit.status == .applied, "Look edit committed")
        let lookPlan = try MacPhotoPreviewPlan(record: lookCommit.saved!, films: [film])
        let lookKey = PhotoThumbnailCacheKey(identity: lookCommit.saved!.identity, previewKey: lookPlan.key)

        var mountedTile = WorkspacePhotoTileState()
        await mountedTile.refresh(url: photo, previews: previews)
        let oldLookImg = mountedTile.thumbnail
        check(oldLookImg != nil && oldLookImg !== uneditedImg && mountedTile.adjustedThumbnail && mountedTile.notice == nil,
              "Mounted tile displays custom look edited thumbnail")
        check(thumbnails.cachedImage(for: lookKey) === oldLookImg, "Look edited thumbnail cached")

        // Remove the look (mirroring EditorModel.removeLook deleting LUT file and updating films).
        try FileManager.default.removeItem(at: lut)
        previews.films = []

        check(thumbnails.cachedImage(for: lookKey) == nil, "Removing look invalidates cached edited thumbnail")
        check(previews.cachedThumbnail(for: photo) == nil, "Removing look clears synchronous edited presentation")

        // Both a mounted tile and a freshly rebuilt tile must drop oldLookImg and fall back to original + notice.
        await mountedTile.refresh(url: photo, previews: previews)
        check(mountedTile.thumbnail !== oldLookImg && mountedTile.thumbnail === uneditedImg,
              "Mounted tile no longer displays removed look's stale thumbnail")
        check(mountedTile.edited && !mountedTile.adjustedThumbnail && mountedTile.notice == "预览未更新",
              "Mounted tile marks original fallback with outdated preview notice")

        var rebuiltTile = WorkspacePhotoTileState()
        rebuiltTile.appear(url: photo, previews: previews)
        check(rebuiltTile.thumbnail == nil, "Rebuilt tile onAppear does not resurrect removed look's stale thumbnail")
        await rebuiltTile.refresh(url: photo, previews: previews)
        check(rebuiltTile.thumbnail !== oldLookImg && rebuiltTile.thumbnail === uneditedImg && !rebuiltTile.adjustedThumbnail && rebuiltTile.notice == "预览未更新",
              "Rebuilt tile after look removal shows original fallback instead of stale look thumbnail")

        // Also verify render failure on an exposure-edited photo clears stale edited thumbnail.
        var expSettings = Adjustments(); expSettings.exposureMode = .sensor; expSettings.exposure = 1.0
        let expCommit = session.commitEdit(expected: lookCommit.saved!, state: MacPhotoEditState(settings: expSettings, filmID: ""))
        check(expCommit.status == .applied, "Exposure edit committed")
        await mountedTile.refresh(url: photo, previews: previews)
        let expEditedImg = mountedTile.thumbnail
        check(expEditedImg != nil && expEditedImg !== uneditedImg && mountedTile.adjustedThumbnail,
              "Mounted tile shows exposure-edited thumbnail")

        var expSettings2 = expSettings; expSettings2.exposure = 2.0
        let expCommit2 = session.commitEdit(expected: expCommit.saved!, state: MacPhotoEditState(settings: expSettings2, filmID: ""))
        check(expCommit2.status == .applied, "Second exposure edit committed")
        RenderEngine.failNextRender = true
        await mountedTile.refresh(url: photo, previews: previews)
        check(mountedTile.thumbnail !== expEditedImg && mountedTile.thumbnail === uneditedImg && !mountedTile.adjustedThumbnail && mountedTile.notice == "预览未更新",
              "Render failure clears stale prior edited thumbnail from mounted tile")
    }

    @MainActor
    private static func verifyOffMainThreadFilmScanAndCorruptRecordDiagnostics(in root: URL) async throws {
        let dir = root.appendingPathComponent("film-scan-corrupt", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let matchedPhoto = dir.appendingPathComponent("matched.png")
        let corruptPhoto = dir.appendingPathComponent("corrupt.png")
        try writePNG(to: matchedPhoto, red: 0.25)
        try writePNG(to: corruptPhoto, red: 0.75)

        let lut = dir.appendingPathComponent("scan.cube")
        try Data("LUT_3D_SIZE 2\n".utf8).write(to: lut)
        let film = Film(name: "ScanLook", url: lut, managedID: "managed-scan-look")

        let store = try MacEditPersistence(directory: editsDir)
        var lookSettings = Adjustments(); lookSettings.exposureMode = .sensor
        try store.save([matchedPhoto, corruptPhoto], state: MacPhotoEditState(settings: lookSettings, filmID: film.id))

        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)
        previews.films = [film]

        // Render both edited thumbnails (without registering resourceWatches for corruptPhoto).
        let matchedRec = try MacEditPersistence(directory: editsDir).readState(for: matchedPhoto)
        let corruptRec = try MacEditPersistence(directory: editsDir).readState(for: corruptPhoto)
        _ = try await previews.image(for: matchedRec)
        _ = try await previews.image(for: corruptRec)
        check(previews.cachedThumbnail(for: matchedPhoto) != nil && previews.cachedThumbnail(for: corruptPhoto) != nil,
              "#495 setup: both edited thumbnails are cached")

        // Corrupt corruptPhoto's record on disk in edits.json before changing films.
        let editsFile = editsDir.appendingPathComponent("edits.json")
        var doc = try JSONSerialization.jsonObject(with: try Data(contentsOf: editsFile)) as! [String: Any]
        var records = doc["records"] as! [String: Any]
        records[corruptRec.identity.path] = ["corrupt_payload": 123]
        doc["records"] = records
        try JSONSerialization.data(withJSONObject: doc, options: [.sortedKeys]).write(to: editsFile)

        try FileManager.default.removeItem(at: lut)
        previews.films = []

        // Wait for background Task.detached film scan to complete.
        for _ in 0..<200 where previews.isScanningFilmChanges {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        check(!previews.isScanningFilmChanges, "#495: off-main-thread film scan completes")
        check(!previews.lastFilmScanDiagnostics.isEmpty,
              "#495: corrupt record during film scan emits explicit diagnostic instead of silent try? skip")
        check(previews.cachedThumbnail(for: matchedPhoto) == nil && previews.cachedThumbnail(for: corruptPhoto) == nil,
              "#495: film change invalidates both matched and unreadable/unverified record thumbnails")

        let postDoc = try JSONSerialization.jsonObject(with: try Data(contentsOf: editsFile)) as! [String: Any]
        let postRecords = postDoc["records"] as! [String: Any]
        check(postRecords[corruptRec.identity.path] != nil,
              "#495: corrupt record in edits.json is preserved without deletion")
    }

    @MainActor
    private static func verifyFolderRefreshInvalidation(in root: URL) async throws {
        let dirA = root.appendingPathComponent("folder-a", isDirectory: true)
        let dirB = root.appendingPathComponent("folder-a-sibling", isDirectory: true)
        try FileManager.default.createDirectory(at: dirA, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: dirB, withIntermediateDirectories: true)
        let photoA = dirA.appendingPathComponent("a.png")
        let photoB = dirB.appendingPathComponent("b.png")
        try writePNG(to: photoA, red: 0.1)
        try writePNG(to: photoB, red: 0.9)

        let beforeCount = PhotoThumbnails.shared.decodeCount
        let imgA1 = await PhotoThumbnails.shared.image(for: photoA)
        let imgB1 = await PhotoThumbnails.shared.image(for: photoB)
        check(imgA1 != nil && imgB1 != nil, "Both folder thumbnails loaded")
        check(PhotoThumbnails.shared.decodeCount == beforeCount + 2, "Initial decodes recorded")

        let keyA = PhotoThumbnailCacheKey(uneditedFileAt: photoA)!
        let keyB = PhotoThumbnailCacheKey(uneditedFileAt: photoB)!
        check(PhotoThumbnails.shared.cachedImage(for: keyA) === imgA1, "Folder A entry cached")
        check(PhotoThumbnails.shared.cachedImage(for: keyB) === imgB1, "Sibling folder entry cached")

        // PhotoFolder.refresh() invalidates only entries under dirA, not dirA-sibling.
        let folder = PhotoFolder(dirA)
        await withCheckedContinuation { continuation in folder.load { continuation.resume() } }
        folder.refresh()
        await withCheckedContinuation { continuation in folder.load { continuation.resume() } }

        check(PhotoThumbnails.shared.cachedImage(for: keyA) == nil, "PhotoFolder.refresh() invalidates folder thumbnails")
        check(PhotoThumbnails.shared.cachedImage(for: keyB) === imgB1, "Sibling folder with shared prefix is not invalidated")

        let imgA2 = await PhotoThumbnails.shared.image(for: photoA)
        check(imgA2 != nil && PhotoThumbnails.shared.decodeCount == beforeCount + 3,
              "Fetching after folder refresh decodes fresh thumbnail once")

        // Verify directory invalidation during an in-flight decode isolates post-refresh callers and caches the fresh decode.
        let largePhoto = dirA.appendingPathComponent("inflight.png")
        try writePNG(to: largePhoto, width: 2400, height: 1600, red: 0.5)
        let isolated = PhotoThumbnails()
        async let preRefreshTask = isolated.image(for: largePhoto)
        isolated.invalidateDirectory(dirA)
        async let postRefreshTask = isolated.image(for: largePhoto)
        let (_, postRefreshImg) = await (preRefreshTask, postRefreshTask)
        let largeKey = PhotoThumbnailCacheKey(uneditedFileAt: largePhoto)!
        check(postRefreshImg != nil && isolated.cachedImage(for: largeKey) === postRefreshImg,
              "Post-refresh caller gets and caches fresh thumbnail even if invalidateDirectory fired mid-decode")

        PhotoThumbnails.shared.invalidateDirectory(root)
    }

    @MainActor
    private static func verifyCommitEditPersistenceReadBudget(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("commit-read-budget", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let visibleCount = 5
        var photos: [URL] = []
        for idx in 0..<visibleCount {
            let file = dir.appendingPathComponent("tile-\(idx).png")
            try writePNG(to: file, red: CGFloat(idx + 1) / 10.0)
            photos.append(file)
        }

        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)

        // Seed edits.json before the measured commit so reads traverse an existing registry file.
        let seedRecord = try await previews.record(for: photos[visibleCount - 1])
        var seedSettings = Adjustments(); seedSettings.exposureMode = .sensor; seedSettings.exposure = 0.25
        let seedOutcome = session.commitEdit(expected: seedRecord, state: MacPhotoEditState(settings: seedSettings, filmID: ""))
        check(seedOutcome.status == .applied, "Seed edit applied")

        var tiles = Array(repeating: WorkspacePhotoTileState(), count: visibleCount)
        for idx in 0..<visibleCount {
            await tiles[idx].refresh(url: photos[idx], previews: previews)
        }

        // Measure total readRegistry disk parses caused by one commit plus refreshing all N visible tiles.
        let targetBefore = try await previews.record(for: photos[0])
        let readsBeforeCommit = MacEditPersistence.registryDiskReadCount(forDirectory: editsDir)
        var editSettings = Adjustments(); editSettings.exposureMode = .sensor; editSettings.exposure = 1.1
        let outcome = session.commitEdit(expected: targetBefore, state: MacPhotoEditState(settings: editSettings, filmID: ""))
        check(outcome.status == .applied, "Target commit applied")

        for idx in 0..<visibleCount {
            await tiles[idx].refresh(url: photos[idx], previews: previews)
        }
        // Re-check cached thumbnail lookup (simulates SwiftUI tile rebuild checking isCurrent).
        if let updatedRecord = outcome.saved {
            let hit = await previews.cachedImage(for: updatedRecord)
            check(hit === tiles[0].thumbnail, "Cached thumbnail returned for edited tile")
        }
        let readsDelta = MacEditPersistence.registryDiskReadCount(forDirectory: editsDir) - readsBeforeCommit
        check(readsDelta <= visibleCount + 1,
              "Single commit plus refreshing \(visibleCount) visible tiles performed \(readsDelta) readRegistry disk parses (limit \(visibleCount + 1))")

        // Cross-instance consistency and external edits.json overwrite/corruption invalidation.
        let reopened = try MacEditPersistence(directory: editsDir)
        let reopenedState = try reopened.state(for: photos[0])
        check(reopenedState?.settings.exposure == 1.1, "Separate EditPersistence instance observes committed state")

        let editsFile = editsDir.appendingPathComponent("edits.json")
        var externalSettings = Adjustments(); externalSettings.exposureMode = .sensor; externalSettings.exposure = 1.75
        try store.save(photos[1], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
        let siblingState = try reopened.state(for: photos[1])
        check(siblingState?.settings.exposure == 1.75,
              "Second EditPersistence instance reflects state written by sibling instance")

        let externalDir = dir.appendingPathComponent("external-edits", isDirectory: true)
        let externalStore = try MacEditPersistence(directory: externalDir)
        var overwrittenSettings = Adjustments(); overwrittenSettings.exposureMode = .sensor; overwrittenSettings.exposure = 2.5
        try externalStore.save(photos[0], state: MacPhotoEditState(settings: overwrittenSettings, filmID: ""))
        let externalBytes = try Data(contentsOf: externalDir.appendingPathComponent("edits.json"))
        try externalBytes.write(to: editsFile)
        let overwrittenState = try reopened.state(for: photos[0])
        check(overwrittenState?.settings.exposure == 2.5,
              "Direct on-disk edits.json replacement invalidates registry cache")

        try Data("{\"version\":2,\"records\":{}}".utf8).write(to: editsFile)
        var threwFuture = false
        do {
            _ = try MacEditPersistence(directory: editsDir)
        } catch is CocoaError {
            threwFuture = true
        }
        check(threwFuture, "On-disk future-version edits.json invalidates cache and throws CocoaError")

        try Data("{\"version\":1,\"records\":{".utf8).write(to: editsFile)
        let healedAfterCorrupt = try MacEditPersistence(directory: editsDir)
        let reopenedAfterCorrupt = try reopened.state(for: photos[0])
        check(healedAfterCorrupt.lastQuarantinedURL != nil &&
              reopenedAfterCorrupt == nil,
              "On-disk corrupt edits.json invalidates cache, quarantines archive, and recovers empty")

        // External deletion of edits.json on an already-warmed instance must invalidate cache.
        let deleteDir = dir.appendingPathComponent("external-delete", isDirectory: true)
        let deleteStore = try MacEditPersistence(directory: deleteDir)
        try deleteStore.save(photos[0], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
        let deleteWarm = try deleteStore.state(for: photos[0])
        check(deleteWarm?.settings.exposure == 1.75,
              "Warmed instance returns saved state before external deletion")
        let deleteReadsBeforeHit = MacEditPersistence.registryDiskReadCount(forDirectory: deleteDir)
        _ = try deleteStore.state(for: photos[0])
        check(MacEditPersistence.registryDiskReadCount(forDirectory: deleteDir) == deleteReadsBeforeHit,
              "Second read before external deletion hits cache")
        try FileManager.default.removeItem(at: deleteDir.appendingPathComponent("edits.json"))
        let afterDelete = try deleteStore.state(for: photos[0])
        check(afterDelete == nil,
              "External edits.json deletion invalidates already-warmed instance")

        // Corrupt edits.json throwing in RegistryCache.load must invalidate & evict rather than promote/occupy an LRU slot.
        let corruptLruRoot = dir.appendingPathComponent("corrupt-lru", isDirectory: true)
        let capCount = MacEditPersistence.registryCacheCapacity
        let corruptDir = corruptLruRoot.appendingPathComponent("corrupt-slot", isDirectory: true)
        let corruptStore = try MacEditPersistence(directory: corruptDir)
        try corruptStore.save(photos[0], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
        _ = try corruptStore.state(for: photos[0])
        var healthyDirs: [URL] = []
        var healthyStores: [MacEditPersistence] = []
        for idx in 0..<(capCount - 1) {
            let hDir = corruptLruRoot.appendingPathComponent("healthy-\(idx)", isDirectory: true)
            let hStore = try MacEditPersistence(directory: hDir)
            try hStore.save(photos[0], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
            _ = try hStore.state(for: photos[0])
            healthyDirs.append(hDir)
            healthyStores.append(hStore)
        }
        // Corrupt corruptDir (oldest slot); must remove from cache without touching/promoting it.
        try Data("{\"version\":1,\"records\":{".utf8).write(to: corruptDir.appendingPathComponent("edits.json"))
        _ = try? corruptStore.state(for: photos[0])
        let extraHealthyDir = corruptLruRoot.appendingPathComponent("healthy-extra", isDirectory: true)
        let extraHealthyStore = try MacEditPersistence(directory: extraHealthyDir)
        try extraHealthyStore.save(photos[0], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
        _ = try extraHealthyStore.state(for: photos[0])
        let oldestHealthyReadsBefore = MacEditPersistence.registryDiskReadCount(forDirectory: healthyDirs[0])
        _ = try healthyStores[0].state(for: photos[0])
        let oldestHealthyReadsDelta = MacEditPersistence.registryDiskReadCount(forDirectory: healthyDirs[0]) - oldestHealthyReadsBefore
        check(oldestHealthyReadsDelta == 0,
              "Throwing on corrupt registry must evict corrupt entry instead of occupying/promoting LRU slot (healthy-0 disk reads delta=\(oldestHealthyReadsDelta))")

        // Symlink switching (dirA <-> dirB) when both targets exist and remain unchanged.
        let symRoot = dir.appendingPathComponent("symlink-switch", isDirectory: true)
        let symDirA = symRoot.appendingPathComponent("dirA", isDirectory: true)
        let symDirB = symRoot.appendingPathComponent("dirB", isDirectory: true)
        let symLink = symRoot.appendingPathComponent("current-edits", isDirectory: true)
        let storeA = try MacEditPersistence(directory: symDirA)
        let storeB = try MacEditPersistence(directory: symDirB)
        var settingsA = Adjustments(); settingsA.exposureMode = .sensor; settingsA.exposure = 1.2
        var settingsB = Adjustments(); settingsB.exposureMode = .sensor; settingsB.exposure = 2.4
        try storeA.save(photos[0], state: MacPhotoEditState(settings: settingsA, filmID: ""))
        try storeB.save(photos[0], state: MacPhotoEditState(settings: settingsB, filmID: ""))
        try FileManager.default.createSymbolicLink(at: symLink, withDestinationURL: symDirA)

        let symStore = try MacEditPersistence(directory: symLink)
        let symInitial = try symStore.state(for: photos[0])
        check(symInitial?.settings.exposure == 1.2,
              "Warmed symlink store initially observes dirA state")
        try FileManager.default.removeItem(at: symLink)
        try FileManager.default.createSymbolicLink(at: symLink, withDestinationURL: symDirB)
        let symAfterSwitchB = try symStore.state(for: photos[0])
        check(symAfterSwitchB?.settings.exposure == 2.4,
              "Symlink switch dirA -> dirB observes dirB without stale dirA cache hit (got \(String(describing: symAfterSwitchB?.settings.exposure)))")
        try FileManager.default.removeItem(at: symLink)
        try FileManager.default.createSymbolicLink(at: symLink, withDestinationURL: symDirA)
        let symAfterSwitchA = try symStore.state(for: photos[0])
        check(symAfterSwitchA?.settings.exposure == 1.2,
              "Symlink switch dirB -> dirA observes dirA without stale dirB cache hit")

        // Atomic write replacing an edits.json symlink must invalidate both old and new resolved paths.
        let atomicTargetDir = symRoot.appendingPathComponent("atomic-target", isDirectory: true)
        let atomicLinkDir = symRoot.appendingPathComponent("atomic-link", isDirectory: true)
        try FileManager.default.createDirectory(at: atomicLinkDir, withIntermediateDirectories: true)
        let atomicTargetStore = try MacEditPersistence(directory: atomicTargetDir)
        var atomicInitial = Adjustments(); atomicInitial.exposureMode = .sensor; atomicInitial.exposure = 1.3
        try atomicTargetStore.save(photos[0], state: MacPhotoEditState(settings: atomicInitial, filmID: ""))
        let atomicTargetFile = atomicTargetDir.appendingPathComponent("edits.json")
        let atomicLinkFile = atomicLinkDir.appendingPathComponent("edits.json")
        try FileManager.default.createSymbolicLink(at: atomicLinkFile, withDestinationURL: atomicTargetFile)
        let atomicLinkStore = try MacEditPersistence(directory: atomicLinkDir)
        let atomicWarm = try atomicLinkStore.state(for: photos[0])
        check(atomicWarm?.settings.exposure == 1.3,
              "Warmed symlink edits.json store reads target state")
        var atomicUpdated = Adjustments(); atomicUpdated.exposureMode = .sensor; atomicUpdated.exposure = 2.8
        try atomicLinkStore.save(photos[0], state: MacPhotoEditState(settings: atomicUpdated, filmID: ""))
        let atomicPostSave = try atomicLinkStore.state(for: photos[0])
        check(atomicPostSave?.settings.exposure == 2.8,
              "Store observes post-atomic-write state after edits.json symlink replacement")
        let atomicTargetAfter = try atomicTargetStore.state(for: photos[0])
        check(atomicTargetAfter?.settings.exposure == 1.3,
              "Old symlink target retains its own uncorrupted state")

        // Bounded LRU eviction for EditPersistence registry cache (capacity == 32).
        let cap = MacEditPersistence.registryCacheCapacity
        check(cap == 32, "EditPersistence registry cache cap is bounded (\(cap))")
        let lruDirsRoot = dir.appendingPathComponent("registry-lru", isDirectory: true)
        var lruStores: [MacEditPersistence] = []
        var lruDirs: [URL] = []
        for idx in 0...cap {
            let subDir = lruDirsRoot.appendingPathComponent("store-\(idx)", isDirectory: true)
            let subStore = try MacEditPersistence(directory: subDir)
            try subStore.save(photos[0], state: MacPhotoEditState(settings: externalSettings, filmID: ""))
            _ = try subStore.state(for: photos[0])
            lruDirs.append(subDir)
            lruStores.append(subStore)
        }
        let latestReadsBefore = MacEditPersistence.registryDiskReadCount(forDirectory: lruDirs[cap])
        _ = try lruStores[cap].state(for: photos[0])
        check(MacEditPersistence.registryDiskReadCount(forDirectory: lruDirs[cap]) == latestReadsBefore,
              "Most recently used directory stays cached inside EditPersistence LRU")
        let oldestReadsBefore = MacEditPersistence.registryDiskReadCount(forDirectory: lruDirs[0])
        _ = try lruStores[0].state(for: photos[0])
        check(MacEditPersistence.registryDiskReadCount(forDirectory: lruDirs[0]) == oldestReadsBefore + 1,
              "Oldest directory was evicted once EditPersistence registry cache reached capacity \(cap)")

        // isEditorBusy coalescing: settled previews trigger 0 refreshes; deferred busy refresh triggers 1.
        let busyRevBefore = previews.revision
        previews.isEditorBusy = true
        previews.isEditorBusy = false
        check(previews.revision == busyRevBefore,
              "Settled workspace does not refresh unnecessarily when isEditorBusy toggles")

        let deferredDir = dir.appendingPathComponent("busy-deferred", isDirectory: true)
        try FileManager.default.createDirectory(at: deferredDir, withIntermediateDirectories: true)
        let deferredPhoto = deferredDir.appendingPathComponent("busy.png")
        try writePNG(to: deferredPhoto, red: 0.7)
        let deferredEdits = deferredDir.appendingPathComponent("edits", isDirectory: true)
        let deferredStore = try MacEditPersistence(directory: deferredEdits)
        try deferredStore.save(deferredPhoto, state: MacPhotoEditState(settings: externalSettings, filmID: ""))
        let busyPreviews = MacEditedPhotoPreviews(editDirectory: deferredEdits, cacheDirectory: diskCacheDir, thumbnails: PhotoThumbnails())
        var busyTile = WorkspacePhotoTileState()
        busyPreviews.isEditorBusy = true
        let busyStartRev = busyPreviews.revision
        await busyTile.refresh(url: deferredPhoto, previews: busyPreviews)
        check(!busyTile.adjustedThumbnail, "Edited tile skips render while editor is busy")
        busyPreviews.isEditorBusy = false
        check(busyPreviews.revision == busyStartRev + 1,
              "Clearing isEditorBusy triggers one refresh for deferred edited tile")
        await busyTile.refresh(url: deferredPhoto, previews: busyPreviews)
        check(busyTile.adjustedThumbnail, "Deferred edited tile renders after editor becomes idle")

        PhotoThumbnails.shared.invalidateDirectory(root)
    }

    @MainActor
    private static func verifyLUTResourceDigestCacheAndInvalidation(in root: URL) async throws {
        RenderEngine.resetCounts()
        let dir = root.appendingPathComponent("lut-digest-cache", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let photo = dir.appendingPathComponent("shot.png")
        try writePNG(to: photo, red: 0.4)
        let lut = dir.appendingPathComponent("look-a.cube")
        try Data("#LUT v1\n0.0 0.0 0.0\n1.0 1.0 1.0\n".utf8).write(to: lut)
        let film = Film(name: "LookA", url: lut, managedID: "look-a")

        let store = try MacEditPersistence(directory: editsDir)
        let session = AdjustmentTransferSession(store: store)
        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)
        previews.films = [film]

        let initialRecord = try await previews.record(for: photo)
        let state = MacPhotoEditState(settings: Adjustments(), filmID: film.id)
        let outcome = session.commitEdit(expected: initialRecord, state: state)
        check(outcome.status == .applied, "LUT edit committed")
        let editedRecord = outcome.saved!

        // Warm once for the initial LUT file state.
        let plan1 = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        let hashesAfterWarm = MacPhotoPreviewPlan.resourceHashCount

        // Stat fingerprint hit must trigger 0 SHA256 calls across plan, isCurrent, record, cachedImage, and image.
        let plan2 = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        check(plan2.key == plan1.key, "Repeated preview plan produces identical key")
        let planCurrent = try plan2.isCurrent(in: store, films: [film])
        check(planCurrent, "Plan remains current")
        _ = try await previews.record(for: photo)
        _ = try await previews.image(for: editedRecord)
        _ = await previews.cachedImage(for: editedRecord)
        let hashesOnHit = MacPhotoPreviewPlan.resourceHashCount - hashesAfterWarm
        check(hashesOnHit == 0, "Stat fingerprint hit performed \(hashesOnHit) LUT SHA256 hashes (expected 0)")

        // Modifying LUT mtime only must invalidate and re-hash once.
        let futureDate = Date().addingTimeInterval(12)
        try FileManager.default.setAttributes([.modificationDate: futureDate], ofItemAtPath: lut.path)
        let hashesBeforeMtime = MacPhotoPreviewPlan.resourceHashCount
        let planAfterMtime = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        let hashesOnMtime = MacPhotoPreviewPlan.resourceHashCount - hashesBeforeMtime
        check(hashesOnMtime == 1 && planAfterMtime.key != plan1.key,
              "LUT mtime change re-hashes once (\(hashesOnMtime)) and updates plan key")
        let hashesBeforeMtimeHit = MacPhotoPreviewPlan.resourceHashCount
        _ = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        check(MacPhotoPreviewPlan.resourceHashCount - hashesBeforeMtimeHit == 0,
              "Subsequent plan after mtime update hits cache with 0 SHA256 calls")

        // Replacing LUT with same byte length must invalidate and re-hash once.
        let sameLenA = Data("LUT_CONTENT_0001\n".utf8)
        let sameLenB = Data("LUT_CONTENT_0002\n".utf8)
        try sameLenA.write(to: lut)
        let planSameLenA = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        try sameLenB.write(to: lut)
        let hashesBeforeSameLen = MacPhotoPreviewPlan.resourceHashCount
        let planSameLenB = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        check(MacPhotoPreviewPlan.resourceHashCount - hashesBeforeSameLen == 1 && planSameLenB.key != planSameLenA.key,
              "Same-size LUT content replacement invalidates cache and updates plan key")

        // Modifying LUT size must invalidate and re-hash once.
        try Data("LUT_CONTENT_LONGER_0003\n".utf8).write(to: lut)
        let hashesBeforeSize = MacPhotoPreviewPlan.resourceHashCount
        let planAfterSize = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        check(MacPhotoPreviewPlan.resourceHashCount - hashesBeforeSize == 1 && planAfterSize.key != planSameLenB.key,
              "LUT size change re-hashes once and updates plan key")

        // Deleting LUT invalidates and throws; recreating re-hashes cleanly.
        try FileManager.default.removeItem(at: lut)
        var missingThrew = false
        do { _ = try MacPhotoPreviewPlan(record: editedRecord, films: [film]) }
        catch { missingThrew = true }
        check(missingThrew, "Deleted LUT invalidates cached fingerprint and throws")
        try sameLenA.write(to: lut)
        let hashesBeforeRecreate = MacPhotoPreviewPlan.resourceHashCount
        _ = try MacPhotoPreviewPlan(record: editedRecord, films: [film])
        check(MacPhotoPreviewPlan.resourceHashCount - hashesBeforeRecreate == 1,
              "Recreated LUT re-hashes once")

        // Symlink swap to different target with identical byte count invalidates and re-hashes.
        let targetA = dir.appendingPathComponent("sym-a.cube")
        let targetB = dir.appendingPathComponent("sym-b.cube")
        let symlink = dir.appendingPathComponent("sym-link.cube")
        try Data("SYM_CONTENT_A01\n".utf8).write(to: targetA)
        try Data("SYM_CONTENT_B02\n".utf8).write(to: targetB)
        try FileManager.default.createSymbolicLink(at: symlink, withDestinationURL: targetA)
        let symFilm = Film(name: "Sym", url: symlink, managedID: "sym-look")
        let symRecord = MacPhotoEditRecord(identity: editedRecord.identity, state: MacPhotoEditState(settings: Adjustments(), filmID: symFilm.id))
        let symPlanA = try MacPhotoPreviewPlan(record: symRecord, films: [symFilm])
        try FileManager.default.removeItem(at: symlink)
        try FileManager.default.createSymbolicLink(at: symlink, withDestinationURL: targetB)
        let hashesBeforeSymSwap = MacPhotoPreviewPlan.resourceHashCount
        let symPlanB = try MacPhotoPreviewPlan(record: symRecord, films: [symFilm])
        check(MacPhotoPreviewPlan.resourceHashCount - hashesBeforeSymSwap == 1 && symPlanB.key != symPlanA.key,
              "Symlink target swap invalidates cache and changes plan key")

        // HDR look .cube verification + fingerprint share one hash miss and 0 hits afterward.
        let hdrLooksDir = dir.appendingPathComponent("hdr-looks", isDirectory: true)
        try FileManager.default.createDirectory(at: hdrLooksDir, withIntermediateDirectories: true)
        let hdrLUTData = Data("#HDR LUT\n0 0 0\n1 1 1\n".utf8)
        let hdrHex = SHA256.hash(data: hdrLUTData).map { String(format: "%02x", $0) }.joined()
        let hdrLUT = hdrLooksDir.appendingPathComponent("\(hdrHex).cube")
        try hdrLUTData.write(to: hdrLUT)
        var hdrAdjustments = Adjustments()
        var hdrSettings = HDRSettings()
        hdrSettings.mode = .hdr
        hdrSettings.lookSettings = HDRLookSettings(sha256: hdrHex, name: "HDRTest", strength: 1.0)
        hdrAdjustments.hdr = hdrSettings
        let hdrRecord = MacPhotoEditRecord(identity: editedRecord.identity, state: MacPhotoEditState(settings: hdrAdjustments, filmID: ""))
        let hdrHashBefore = MacPhotoPreviewPlan.resourceHashCount
        let hdrPlan1 = try MacPhotoPreviewPlan(record: hdrRecord, films: [], hdrLookDirectory: hdrLooksDir)
        check(MacPhotoPreviewPlan.resourceHashCount - hdrHashBefore == 1,
              "Cold HDR preview plan hashes HDR look .cube once (not twice)")
        let hdrHashHitBefore = MacPhotoPreviewPlan.resourceHashCount
        let hdrPlan2 = try MacPhotoPreviewPlan(record: hdrRecord, films: [], hdrLookDirectory: hdrLooksDir)
        check(MacPhotoPreviewPlan.resourceHashCount == hdrHashHitBefore && hdrPlan2.key == hdrPlan1.key,
              "Warm HDR preview plan hits cache with 0 SHA256 calls")
        try Data("#HDR TAMPERED\n".utf8).write(to: hdrLUT)
        var hdrTamperRejected = false
        do { _ = try MacPhotoPreviewPlan(record: hdrRecord, films: [], hdrLookDirectory: hdrLooksDir) }
        catch { hdrTamperRejected = true }
        check(hdrTamperRejected, "Modified HDR look .cube invalidates cache and rejects mismatched hash")

        // Bounded LRU eviction test (small unit instance with cap == 2).
        let smallCache = MacResourceDigestCache(maximumEntries: 2)
        let lru1 = dir.appendingPathComponent("lru-1.cube")
        let lru2 = dir.appendingPathComponent("lru-2.cube")
        let lru3 = dir.appendingPathComponent("lru-3.cube")
        try Data("LUT-1".utf8).write(to: lru1)
        try Data("LUT-2".utf8).write(to: lru2)
        try Data("LUT-3".utf8).write(to: lru3)
        _ = try smallCache.fingerprintDigest(for: lru1)
        _ = try smallCache.fingerprintDigest(for: lru2)
        _ = try smallCache.fingerprintDigest(for: lru1) // lru1 becomes MRU, lru2 becomes LRU
        _ = try smallCache.fingerprintDigest(for: lru3) // evicts lru2
        check(smallCache.entryCount == 2 && smallCache.sha256Count == 3, "Bounded LRU stays capped at maximumEntries == 2")
        _ = try smallCache.fingerprintDigest(for: lru1)
        check(smallCache.sha256Count == 3, "Recently used entry hits without re-hashing")
        _ = try smallCache.fingerprintDigest(for: lru2)
        check(smallCache.sha256Count == 4, "Evicted LRU entry re-hashes on next access")

        // #335 stat guard: concurrent modification during read must never cache stale bytes under old/mismatched stat.
        let unstableCache = MacResourceDigestCache(maximumEntries: 4)
        let racingLUT = dir.appendingPathComponent("racing.cube")
        try Data("V1_INITIAL".utf8).write(to: racingLUT)
        var simulatedAttempts = 0
        let settled = try unstableCache.fingerprintDigest(for: racingLUT, readData: { url in
            simulatedAttempts += 1
            let stale = try Data(contentsOf: url)
            if simulatedAttempts == 1 {
                try Data("V2_FINAL_FINISHED_WRITE".utf8).write(to: url)
            }
            return stale
        })
        check(simulatedAttempts == 2, "Stat mismatch after mid-read mutation triggers clean retry (\(simulatedAttempts))")
        check(settled.digest == Data(SHA256.hash(data: Data("V2_FINAL_FINISHED_WRITE".utf8))),
              "Retry computes digest of finished write instead of caching unfinished bytes")
        let shaBeforeStableHit = unstableCache.sha256Count
        _ = try unstableCache.fingerprintDigest(for: racingLUT)
        check(unstableCache.sha256Count == shaBeforeStableHit, "Only settled post-write digest is cached")

        let alwaysMutatingCache = MacResourceDigestCache(maximumEntries: 4)
        let noisyLUT = dir.appendingPathComponent("noisy.cube")
        var noiseStep = 0
        try Data("NOISE_0".utf8).write(to: noisyLUT)
        _ = try alwaysMutatingCache.fingerprintDigest(for: noisyLUT, readData: { url in
            let data = try Data(contentsOf: url)
            noiseStep += 1
            try Data("NOISE_\(noiseStep)_\(String(repeating: "x", count: noiseStep))".utf8).write(to: url)
            return data
        })
        check(alwaysMutatingCache.entryCount == 0, "Continuously mutating file is never cached with mismatched stat")

        // Production singleton capacity bound check (cap == 128).
        let sharedCap = MacResourceDigestCache.shared.maximumEntries
        check(sharedCap == 128, "Production resource digest cache has finite cap (\(sharedCap))")
        let capDir = dir.appendingPathComponent("shared-cap", isDirectory: true)
        try FileManager.default.createDirectory(at: capDir, withIntermediateDirectories: true)
        for idx in 0..<(sharedCap + 4) {
            let extraLUT = capDir.appendingPathComponent("extra-\(idx).cube")
            try Data("SHARED_LUT_\(idx)".utf8).write(to: extraLUT)
            let extraFilm = Film(name: "Extra\(idx)", url: extraLUT, managedID: "extra-\(idx)")
            let extraRecord = MacPhotoEditRecord(identity: editedRecord.identity, state: MacPhotoEditState(settings: Adjustments(), filmID: extraFilm.id))
            _ = try MacPhotoPreviewPlan(record: extraRecord, films: [extraFilm])
        }
        check(MacResourceDigestCache.shared.entryCount <= sharedCap,
              "Shared resource digest cache remains bounded at \(MacResourceDigestCache.shared.entryCount) <= \(sharedCap)")

        // M-N9: In-flight file generation change must discard stale decoded image for waiters too.
        final class DecodeGate: @unchecked Sendable {
            private let lock = NSLock()
            private var callCount = 0
            private var firstDecoded = false
            private let allowFinish = DispatchSemaphore(value: 0)

            func waitAfterDecodeIfFirst() {
                lock.lock()
                callCount += 1
                let isFirst = callCount == 1
                if isFirst { firstDecoded = true }
                lock.unlock()
                if isFirst { allowFinish.wait() }
            }

            func hasFirstDecoded() -> Bool {
                lock.lock(); defer { lock.unlock() }
                return firstDecoded
            }

            func releaseFirst() {
                allowFinish.signal()
            }
        }
        func srgbRedChannel(_ image: NSImage) -> CGFloat? {
            guard let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return nil }
            return NSBitmapImageRep(cgImage: cg).colorAt(x: 0, y: 0)?.usingColorSpace(.sRGB)?.redComponent
        }

        let racingFile = dir.appendingPathComponent("mn9-racing.png")
        try writePNG(to: racingFile, width: 120, height: 80, red: 0.1)
        let gate = DecodeGate()
        let racingThumbnails = PhotoThumbnails(decodeThumbnail: { url, _ in
            let decoded = NSImage(contentsOf: url)
            gate.waitAfterDecodeIfFirst()
            return decoded
        })
        let inFlightTask = Task { await racingThumbnails.image(for: racingFile) }
        while !gate.hasFirstDecoded() {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        try writePNG(to: racingFile, width: 120, height: 80, red: 0.9)
        racingThumbnails.invalidate(for: racingFile)
        gate.releaseFirst()
        let staleResult = await inFlightTask.value
        check(staleResult == nil, "M-N9: in-flight decode invalidated mid-flight returns nil to waiters instead of stale bytes")
        let freshResult = await racingThumbnails.image(for: racingFile)
        let freshRed = freshResult.flatMap(srgbRedChannel)
        check(freshResult != nil && racingThumbnails.decodeCount == 2 && freshRed.map { abs($0 - 0.9) < 0.05 } == true,
              "M-N9: subsequent request after invalidation decodes fresh file bytes (red=\(String(describing: freshRed)))")

        // M-N9 (B1): invalidateStaleEntries must also advance fileGenerations when only inFlight holds the old identity.
        let staleFile = dir.appendingPathComponent("mn9-stale-inflight.png")
        try writePNG(to: staleFile, width: 120, height: 80, red: 0.1)
        let oldKey = PhotoThumbnailCacheKey(uneditedFileAt: staleFile)!
        let staleGate = DecodeGate()
        let staleThumbnails = PhotoThumbnails(decodeThumbnail: { url, _ in
            let decoded = NSImage(contentsOf: url)
            staleGate.waitAfterDecodeIfFirst()
            return decoded
        })
        let staleInFlightTask = Task { await staleThumbnails.image(for: staleFile) }
        while !staleGate.hasFirstDecoded() {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        try writePNG(to: staleFile, width: 120, height: 80, red: 0.9)
        let newAttrs = try FileManager.default.attributesOfItem(atPath: oldKey.path)
        let newSize = (newAttrs[.size] as? NSNumber)?.uint64Value ?? 0
        let newMod = (newAttrs[.modificationDate] as? Date) ?? Date()
        let newInode = (newAttrs[.systemFileNumber] as? NSNumber)?.uint64Value ?? 0
        let invalidated = staleThumbnails.invalidateStaleEntries(
            atPath: oldKey.path,
            fileSize: newSize,
            modified: newMod,
            fileNumber: newInode,
            editedRevision: nil
        )
        check(invalidated, "M-N9: invalidateStaleEntries returns true when in-flight decode holds stale identity")
        staleGate.releaseFirst()
        let staleInFlightResult = await staleInFlightTask.value
        check(staleInFlightResult == nil, "M-N9: invalidateStaleEntries discards stale in-flight result for waiters")
        check(staleThumbnails.cachedImage(for: oldKey) == nil, "M-N9: invalidateStaleEntries prevents stale in-flight result from entering cache")
        let freshAfterStale = await staleThumbnails.image(for: staleFile)
        let freshAfterStaleRed = freshAfterStale.flatMap(srgbRedChannel)
        check(freshAfterStale != nil && staleThumbnails.decodeCount == 2 &&
              freshAfterStaleRed.map { abs($0 - 0.9) < 0.05 } == true,
              "M-N9: request after invalidateStaleEntries decodes new file bytes (red=\(String(describing: freshAfterStaleRed)))")
    }

    @MainActor
    private static func srgbRedComponent(_ image: NSImage) -> CGFloat? {
        guard let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return nil }
        return NSBitmapImageRep(cgImage: cg).colorAt(x: 0, y: 0)?.usingColorSpace(.sRGB)?.redComponent
    }

    @MainActor
    private static func verifyWatchReadDoesNotDropDecodeOrLivelock(in root: URL) async throws {
        let dir = root.appendingPathComponent("watch-atime-\(UUID().uuidString)", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let photo = dir.appendingPathComponent("sample.png")
        try writePNG(to: photo, width: 120, height: 80, red: 0.2)

        let thumbnails = PhotoThumbnails { url, maxPixelSize in
            let options: [CFString: Any] = [
                kCGImageSourceCreateThumbnailFromImageIfAbsent: false,
                kCGImageSourceCreateThumbnailFromImageAlways: true,
                kCGImageSourceCreateThumbnailWithTransform: true,
                kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
                kCGImageSourceShouldCache: false
            ]
            // Simulate macOS updating st_atimespec when reading the file during thumbnail decode.
            var times = [
                timespec(tv_sec: 0, tv_nsec: Int(UTIME_NOW)),
                timespec(tv_sec: 0, tv_nsec: Int(UTIME_OMIT))
            ]
            _ = utimensat(AT_FDCWD, url.path, &times, 0)
            guard let source = CGImageSourceCreateWithURL(url as CFURL, nil),
                  let cgImage = CGImageSourceCreateThumbnailAtIndex(source, 0, options as CFDictionary) else {
                return nil
            }
            return NSImage(cgImage: cgImage, size: NSSize(width: cgImage.width, height: cgImage.height))
        }
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: diskCacheDir, thumbnails: thumbnails)

        previews.watch(photo)
        defer { previews.unwatch(photo) }

        var tile = WorkspacePhotoTileState()
        var activeTask: Task<Void, Never>?
        var restartCount = 0
        func startRefreshTask() {
            activeTask?.cancel()
            activeTask = Task { @MainActor in
                await WorkspacePhotoTileState.refresh(url: photo, previews: previews, get: { tile }, set: { tile = $0 })
            }
        }
        startRefreshTask()
        let revSub = previews.$revision.dropFirst().sink { _ in
            restartCount += 1
            if restartCount < 20 {
                startRefreshTask()
            }
        }
        defer {
            revSub.cancel()
            activeTask?.cancel()
        }

        let settleDeadline = Date().addingTimeInterval(2.0)
        while (tile.thumbnail == nil || Date() < settleDeadline.addingTimeInterval(-1.7)) && Date() < settleDeadline {
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        try await Task.sleep(nanoseconds: 150_000_000)
        check(tile.thumbnail != nil, "Watched photo displays decoded thumbnail even when reading updates atime")
        check(previews.revision == 0 && restartCount == 0,
              "Reading watched photo does not trigger spurious refresh (rev=\(previews.revision), restarts=\(restartCount))")
        check(thumbnails.decodeCount == 1,
              "Watched photo decodes exactly once without self-cancellation (decodeCount=\(thumbnails.decodeCount))")

        // Writing an unrelated sibling file in the same directory must not trigger a refresh.
        let unrelated = dir.appendingPathComponent("unrelated.tmp")
        try Data("noise".utf8).write(to: unrelated)
        try await Task.sleep(nanoseconds: 150_000_000)
        check(previews.revision == 0,
              "Unrelated directory write does not trigger preview refresh (rev=\(previews.revision))")

        // Replacing the watched photo atomically must invalidate and render the updated bytes.
        let revBeforeReplace = previews.revision
        try writePNG(to: photo, width: 120, height: 80, red: 0.9)
        let replaceDeadline = Date().addingTimeInterval(2.0)
        while previews.revision == revBeforeReplace && Date() < replaceDeadline {
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        check(previews.revision > revBeforeReplace, "Atomic replacement of watched photo triggers refresh")
        await tile.refresh(url: photo, previews: previews)
        let updatedRed = tile.thumbnail.flatMap(srgbRedComponent)
        check(updatedRed.map { abs($0 - 0.9) < 0.05 } == true,
              "Replaced watched photo refreshes thumbnail to new bytes (red=\(String(describing: updatedRed)))")
    }

    @MainActor
    private static func verifyRecordNotBlockedBySlowEditedRender(in root: URL) async throws {
        let dir = root.appendingPathComponent("worker-hol-\(UUID().uuidString)", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let diskCacheDir = dir.appendingPathComponent("disk-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let editedPhoto = dir.appendingPathComponent("edited.png")
        let uneditedPhoto = dir.appendingPathComponent("unedited.png")
        try writePNG(to: editedPhoto, width: 120, height: 80, red: 0.3)
        try writePNG(to: uneditedPhoto, width: 120, height: 80, red: 0.7)

        let store = try MacEditPersistence(directory: editsDir)
        var settings = Adjustments(); settings.exposureMode = .sensor; settings.exposure = 1.0
        try store.save(editedPhoto, state: MacPhotoEditState(settings: settings, filmID: ""))

        final class RenderGate: @unchecked Sendable {
            private let lock = NSLock()
            private var entered = false
            let release = DispatchSemaphore(value: 0)
            func markEnteredAndWait() {
                lock.lock(); entered = true; lock.unlock()
                _ = release.wait(timeout: .now() + 5)
            }
            var hasEntered: Bool {
                lock.lock(); defer { lock.unlock() }
                return entered
            }
        }

        let gate = RenderGate()
        let previews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: diskCacheDir,
            thumbnails: PhotoThumbnails(),
            renderThumbnail: { url, _, _ in
                gate.markEnteredAndWait()
                let ctx = CGContext(data: nil, width: 64, height: 42, bitsPerComponent: 8, bytesPerRow: 0,
                                    space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
                ctx.setFillColor(red: 0.8, green: 0.4, blue: 0.2, alpha: 1)
                ctx.fill(CGRect(x: 0, y: 0, width: 64, height: 42))
                return ctx.makeImage()
            }
        )

        let editedRecord = try await previews.record(for: editedPhoto)
        let renderTask = Task { try await previews.image(for: editedRecord) }
        defer { gate.release.signal() }
        let enterDeadline = Date().addingTimeInterval(2.0)
        while !gate.hasEntered && Date() < enterDeadline {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(gate.hasEntered, "Edited render entered MacPhotoPreviewWorker")

        var uneditedTile = WorkspacePhotoTileState()
        let completedUnedited = await withTaskGroup(of: Bool.self) { group in
            group.addTask { @MainActor in
                await uneditedTile.refresh(url: uneditedPhoto, previews: previews)
                return uneditedTile.thumbnail != nil
            }
            group.addTask {
                try? await Task.sleep(nanoseconds: 1_500_000_000)
                return false
            }
            let first = await group.next() ?? false
            group.cancelAll()
            return first
        }
        check(completedUnedited && uneditedTile.thumbnail != nil,
              "Unedited tile record+thumbnail completes without waiting behind blocked edited render")

        gate.release.signal()
        _ = try await renderTask.value
    }

    @MainActor
    private static func verifyThumbnailDecodeTaskCancellation(in root: URL) async throws {
        let dir = root.appendingPathComponent("cancel-queue-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let photos = try (0..<4).map { idx -> URL in
            let url = dir.appendingPathComponent("p\(idx).png")
            try writePNG(to: url, width: 120, height: 80, red: CGFloat(idx + 1) * 0.2)
            return url
        }

        final class QueueGate: @unchecked Sendable {
            private let lock = NSLock()
            var entered: [String] = []
            let releaseSlot0 = DispatchSemaphore(value: 0)
            let releaseSlot1 = DispatchSemaphore(value: 0)

            func decode(_ url: URL) -> NSImage? {
                let name = url.lastPathComponent
                lock.lock()
                entered.append(name)
                lock.unlock()
                if name == "p0.png" { _ = releaseSlot0.wait(timeout: .now() + 5) }
                else if name == "p1.png" { _ = releaseSlot1.wait(timeout: .now() + 5) }
                return NSImage(contentsOf: url)
            }

            func recordedNames() -> [String] {
                lock.lock(); defer { lock.unlock() }
                return entered
            }
        }

        let gate = QueueGate()
        let thumbnails = PhotoThumbnails(decodeThumbnail: { url, _ in gate.decode(url) })
        defer {
            gate.releaseSlot0.signal()
            gate.releaseSlot1.signal()
        }

        let t0 = Task { await thumbnails.image(for: photos[0]) }
        let t1 = Task { await thumbnails.image(for: photos[1]) }
        let slotsDeadline = Date().addingTimeInterval(2.0)
        while gate.recordedNames().count < 2 && Date() < slotsDeadline {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(gate.recordedNames().count == 2, "First two thumbnail decodes saturate OperationQueue")

        let t2 = Task { await thumbnails.image(for: photos[2]) }
        let t3 = Task { await thumbnails.image(for: photos[3]) }
        try await Task.sleep(nanoseconds: 30_000_000)
        t2.cancel()

        let cancelledResult: NSImage? = await withTaskGroup(of: (Bool, NSImage?).self) { group in
            group.addTask { (true, await t2.value) }
            group.addTask {
                try? await Task.sleep(nanoseconds: 1_500_000_000)
                return (false, nil)
            }
            let first = await group.next() ?? (false, nil)
            group.cancelAll()
            check(first.0, "Cancelled queued thumbnail request resumes promptly before blocking slots finish")
            return first.1
        }
        check(cancelledResult == nil, "Cancelled queued thumbnail request returns nil")

        gate.releaseSlot0.signal()
        gate.releaseSlot1.signal()
        _ = await t0.value
        _ = await t1.value
        let img3 = await t3.value
        check(img3 != nil, "Non-cancelled queued thumbnail decodes normally")
        check(!gate.recordedNames().contains("p2.png") && thumbnails.decodeCount == 3,
              "Cancelled queued thumbnail never enters decodeThumbnail (entered=\(gate.recordedNames()), decodeCount=\(thumbnails.decodeCount))")
    }

    @MainActor
    private static func verifyUnbundledDownloadedAIModelThumbnailResolution(in root: URL) async throws {
        let dir = root.appendingPathComponent("ai-resolved-model-\(UUID().uuidString)", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let cacheDir = dir.appendingPathComponent("cache", isDirectory: true)
        let modelA = dir.appendingPathComponent("downloaded-A", isDirectory: true)
        let modelB = dir.appendingPathComponent("downloaded-B", isDirectory: true)
        try FileManager.default.createDirectory(at: modelA, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: modelB, withIntermediateDirectories: true)
        try Data("{\"package\":\"A\"}".utf8).write(to: modelA.appendingPathComponent("manifest.json"))
        try Data("{\"package\":\"B\"}".utf8).write(to: modelB.appendingPathComponent("manifest.json"))
        let photo = dir.appendingPathComponent("ai-photo.DNG")
        try Data("raw-ai-fixture".utf8).write(to: photo)

        let store = try MacEditPersistence(directory: editsDir)
        var settings = Adjustments()
        settings.aiDenoiseEnabled = true
        settings.exposure = 0.5
        try store.save(photo, state: MacPhotoEditState(settings: settings, filmID: ""))

        defer { RenderEngine.resolvedAIModelDirectory = nil }
        RenderEngine.resolvedAIModelDirectory = nil
        check(RenderEngine.bundledAIModel == nil, "Test exercises unbundled build with bundledAIModel == nil")

        final class RenderGate: @unchecked Sendable {
            let releaseRender = DispatchSemaphore(value: 0)
            private let lock = NSLock()
            private var shouldBlock = true
            private var entered = false
            var hasEntered: Bool {
                lock.lock(); defer { lock.unlock() }
                return entered
            }
            func markEnteredAndShouldBlock() -> Bool {
                lock.lock(); defer { lock.unlock() }
                let value = shouldBlock
                shouldBlock = false
                if value { entered = true }
                return value
            }
        }
        let renderGate = RenderGate()
        let sample = NSImage(size: NSSize(width: 64, height: 64), flipped: false) { rect in
            NSColor.systemBlue.setFill(); rect.fill(); return true
        }.cgImage(forProposedRect: nil, context: nil, hints: nil)!

        // Production wiring: no injected aiModelDirectory; resolver is consulted dynamically.
        let previews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: cacheDir,
            thumbnails: PhotoThumbnails(),
            prepareAI: { _, _, _ in },
            renderThumbnail: { _, _, _ in
                if renderGate.markEnteredAndShouldBlock() {
                    _ = renderGate.releaseRender.wait(timeout: .now() + 5)
                }
                return sample
            }
        )

        let record = try await previews.record(for: photo)
        var threwWithoutModel = false
        do { _ = try MacPhotoPreviewPlan(record: record, films: []) }
        catch { threwWithoutModel = true }
        check(threwWithoutModel, "AI preview plan fails closed when neither bundled nor downloaded model exists")

        // Installing a downloaded model notifies previews to refresh and lets plan/render succeed dynamically.
        let revBeforeInstall = previews.revision
        RenderEngine.resolvedAIModelDirectory = modelA
        NotificationCenter.default.post(name: RenderEngine.aiModelAvailabilityDidChangeNotification, object: nil)
        check(previews.revision > revBeforeInstall, "Model availability notification refreshes visible previews")

        let planA = try MacPhotoPreviewPlan(record: record, films: [])
        let renderTask = Task { try await previews.image(for: record) }
        for _ in 0..<200 where !renderGate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(renderGate.hasEntered, "AI thumbnail entered renderThumbnail after prepareAI")
        // Even after prepareAI finished and cleared aiPreparationProgress, isRunningAIThumbnail keeps removal guarded through render.
        check(previews.isRunningAIThumbnail, "isRunningAIThumbnail stays true through renderThumbnail after prepareAI completes")
        renderGate.releaseRender.signal()
        _ = try await renderTask.value
        check(!previews.isRunningAIThumbnail, "isRunningAIThumbnail clears after AI thumbnail render finishes")
        let statsA = await previews.renderStats()
        check(statsA.renders == 1, "First render with downloaded model A succeeded (renders=\(statsA.renders))")

        // Switching the resolved model package must change the cache key and avoid reusing model A's thumbnail.
        let revBeforeSwap = previews.revision
        RenderEngine.resolvedAIModelDirectory = modelB
        NotificationCenter.default.post(name: RenderEngine.aiModelAvailabilityDidChangeNotification, object: nil)
        check(previews.revision > revBeforeSwap, "Swapping installed model package refreshes visible previews")
        let planB = try MacPhotoPreviewPlan(record: record, films: [])
        check(planB.key != planA.key, "Preview cache key changes when resolved AI model package changes")
        let cachedB = await previews.cachedImage(for: record)
        check(cachedB == nil, "Thumbnail cached for model A is not reused for model B")
        _ = try await previews.image(for: record)
        let statsB = await previews.renderStats()
        check(statsB.renders == 2, "Model B rendered fresh thumbnail instead of reusing model A (renders=\(statsB.renders))")

        // Removing the model refreshes previews and causes subsequent plans to fail closed again.
        let revBeforeRemove = previews.revision
        RenderEngine.resolvedAIModelDirectory = nil
        NotificationCenter.default.post(name: RenderEngine.aiModelAvailabilityDidChangeNotification, object: nil)
        check(previews.revision > revBeforeRemove, "Removing model refreshes visible previews")
        var threwAfterRemove = false
        do { _ = try MacPhotoPreviewPlan(record: record, films: []) }
        catch { threwAfterRemove = true }
        check(threwAfterRemove, "AI preview plan fails closed again after model removal")

        // Verify PhotoThumbnails decodes embedded FOVb .x3f thumbnails when ImageIO returns nil
        let x3fFile = dir.appendingPathComponent("sigma-thumb.x3f")
        var x3fData = Data("FOVb".utf8)
        func appendLE32(_ v: UInt32) {
            var le = v.littleEndian
            withUnsafeBytes(of: &le) { x3fData.append(contentsOf: $0) }
        }
        appendLE32(0x0002_0000) // version 2.0 (40-byte header)
        x3fData.append(Data(repeating: 0, count: 16)) // unique ID
        appendLE32(0) // mark bits
        appendLE32(24) // columns
        appendLE32(16) // rows
        appendLE32(90) // 90 CW rotation -> decoded 16x24
        let seciOffset = UInt32(x3fData.count)
        x3fData.append(Data("SECi".utf8))
        appendLE32(0x0002_0000)
        appendLE32(2) // preview
        appendLE32(3) // uncompressed RGB24
        appendLE32(12) // width
        appendLE32(8) // height
        appendLE32(36) // rowSize
        x3fData.append(Data(repeating: 180, count: 12 * 8 * 3))
        let seciLength = UInt32(x3fData.count) - seciOffset
        let secdOffset = UInt32(x3fData.count)
        x3fData.append(Data("SECd".utf8))
        appendLE32(0x0002_0000)
        appendLE32(1)
        appendLE32(seciOffset)
        appendLE32(seciLength)
        x3fData.append(Data("IMA2".utf8))
        appendLE32(secdOffset)
        try x3fData.write(to: x3fFile)

        let x3fKey = PhotoThumbnailCacheKey(uneditedFileAt: x3fFile, maxPixelSize: 256)
        check(x3fKey != nil, "PhotoThumbnailCacheKey initializes for .x3f file")
        let decodedX3fThumb = await PhotoThumbnails().image(for: x3fFile, maxPixelSize: 256)
        check(decodedX3fThumb != nil && Int(decodedX3fThumb!.size.width) == 8 && Int(decodedX3fThumb!.size.height) == 12,
              "PhotoThumbnails falls back to X3FEmbeddedPreview and applies FOVb 90° rotation for .x3f files")

        // H7-macOS: MacEditedPhotoPreviews shares the exact EditedPhotoPreviewCache instance (and NSLock) with MacEditedPreviewCacheStore,
        // and awaited clearing purges disk + in-memory edited entries atomically before sizeBytes() is queried.
        let sharedCacheDir = dir.appendingPathComponent("shared-lock-cache")
        let sharedThumbs = PhotoThumbnails()
        let sharedPreviews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: sharedCacheDir,
            thumbnails: sharedThumbs,
            renderThumbnail: { _, _, _ in sample }
        )
        check(sharedPreviews.diskCache === MacEditedPreviewCacheStore.sharedCache(for: sharedCacheDir),
              "MacEditedPhotoPreviews and MacEditedPreviewCacheStore share one thread-safe EditedPhotoPreviewCache instance")
        var plainEdited = Adjustments()
        plainEdited.exposure = 0.75
        try store.save(photo, state: MacPhotoEditState(settings: plainEdited, filmID: ""))
        let plainRecord = try await sharedPreviews.record(for: photo)
        _ = try await sharedPreviews.image(for: plainRecord)
        let uneditedKey = PhotoThumbnailCacheKey(uneditedFileAt: photo)!
        sharedThumbs.store(NSImage(cgImage: sample, size: NSSize(width: 64, height: 64)), for: uneditedKey)
        check(MacEditedPreviewCacheStore.sizeBytes(at: sharedCacheDir) > 0 &&
              sharedPreviews.cachedThumbnail(for: photo) != nil,
              "Shared EditedPhotoPreviewCache records written thumbnail bytes before clear")
        await sharedPreviews.clearCache()
        check(MacEditedPreviewCacheStore.sizeBytes(at: sharedCacheDir) == 0 &&
              sharedPreviews.cachedThumbnail(for: photo) == nil &&
              sharedThumbs.cachedImage(for: uneditedKey) != nil,
              "Awaited clearCache() purges shared disk cache under its NSLock, reports 0 bytes immediately, and preserves unedited thumbnails")
    }
}
