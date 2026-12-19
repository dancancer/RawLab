import RawLabKit
import CryptoKit
import CoreGraphics
import Foundation
import ImageIO
import UIKit

enum HDRCameraProfileAssetStore {
    static var directory: URL = FileManager.default.temporaryDirectory
    static func url(for profile: HDRCameraProfile, in dir: URL = directory) throws -> URL {
        dir.appendingPathComponent("\(profile.sha256).dcp")
    }
}

extension HDRSettings {
    func previewSettings() -> HDRSettings { self }
}

enum HDRPresentation {
    static func makeSDRImage(_ image: HDRImage) throws -> CGImage { image.cgImage }
}

struct HDRImage {
    let cgImage: CGImage
}

struct Sony2FujiProcessor {
    final class SessionToken {
        private static let lock = NSLock()
        private static var _liveCount = 0
        private static var _createdCount = 0
        static var liveCount: Int { lock.lock(); defer { lock.unlock() }; return _liveCount }
        static var createdCount: Int { lock.lock(); defer { lock.unlock() }; return _createdCount }
        static func reset() { lock.lock(); _createdCount = 0; lock.unlock() }
        init() {
            Self.lock.lock()
            Self._liveCount += 1
            Self._createdCount += 1
            Self.lock.unlock()
        }
        deinit {
            Self.lock.lock()
            Self._liveCount -= 1
            Self.lock.unlock()
        }
    }

    private static let hookLock = NSLock()
    private static var _onBeforeRender: (@Sendable (URL) -> Void)?
    static var onBeforeRender: (@Sendable (URL) -> Void)? {
        get { hookLock.lock(); defer { hookLock.unlock() }; return _onBeforeRender }
        set { hookLock.lock(); _onBeforeRender = newValue; hookLock.unlock() }
    }

    private let sessionToken = SessionToken()

    struct Frame {
        let buffer: Buffer
        let orientation: UIImage.Orientation
    }
    struct Buffer {}
    struct RasterInput {
        let buffer: Buffer
    }
    func defaultSettings(for url: URL, isRaw: Bool) throws -> RawSettings { .default }
    func processHDR(url: URL, settings: HDRSettings, previewLongEdge: Int?, exportLongEdge: Int? = nil,
                    processing: ProcessingIdentity = .current, rawDetail: Bool = true, proRAWDecodeVersion: Int? = nil,
                    cancelled: () -> Bool = { false }) throws -> HDRImage {
        _ = sessionToken
        Self.onBeforeRender?(url)
        return HDRImage(cgImage: try Self.solidCGImage())
    }
    func processRaw(url: URL, settings: RawSettings, previewLongEdge: CGFloat, lutURL: URL?, viewportPreview: Bool) throws -> Frame {
        _ = sessionToken
        Self.onBeforeRender?(url)
        return Frame(buffer: Buffer(), orientation: .up)
    }
    func loadRasterBuffer(url: URL, previewLongEdge: Int) throws -> RasterInput { RasterInput(buffer: Buffer()) }
    func processBuffer(buffer: Buffer, settings: RawSettings, previewLongEdge: CGFloat, lutURL: URL?, viewportPreview: Bool) throws -> Buffer {
        _ = sessionToken
        return Buffer()
    }
    func makeUIImage(from buffer: Buffer, orientation: UIImage.Orientation) -> UIImage? {
        guard let cg = try? Self.solidCGImage() else { return nil }
        return UIImage(cgImage: cg)
    }
    private static func solidCGImage() throws -> CGImage {
        let cs = CGColorSpaceCreateDeviceRGB()
        var px: [UInt8] = [200, 120, 60, 255]
        let ctx = CGContext(data: &px, width: 1, height: 1, bitsPerComponent: 8, bytesPerRow: 4,
                            space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        return ctx.makeImage()!
    }
}

@main struct IOSPhotoPreviewTests {
    static func check(_ condition: Bool, _ message: String) throws {
        if !condition { throw NSError(domain: message, code: 1) }
        print("PASS: \(message)")
    }

    static func main() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        try await verifyHundredPhotoReloadAndPartialCorruption(in: root)
        try await verifyPreviewHashDeduplicationAndCurrency(in: root)
        try await verifyLegacyNormalX3fPreviewRepair(in: root)
        try await verifyCameraInputProfilePreviewInvalidation(in: root)
        try await verifyProcessorReuseAndLifecycleReclamation(in: root)
    }

    private static func verifyHundredPhotoReloadAndPartialCorruption(in root: URL) async throws {
        let editsDir = root.appendingPathComponent("p2-04-edits")
        let recentsDir = root.appendingPathComponent("p2-04-recents")
        let cacheDir = root.appendingPathComponent("p2-04-cache")

        let editStore = try EditPersistence(directory: editsDir)
        let recentStore = try RecentPhotoStore(directory: recentsDir, maximumEntries: 100, maximumOriginalBytes: 256 * 1024 * 1024)
        var firstPhoto: RecentPhoto!
        var secondPhoto: RecentPhoto!
        for i in 0..<100 {
            let f = root.appendingPathComponent("p204-\(i).dng")
            try Data("photo-\(i)".utf8).write(to: f)
            let id = try PhotoIdentity.fallback(for: f, resourceIdentifier: "res-\(i)")
            let recent = try recentStore.recordOpened(url: f, identity: id, displayName: "p204-\(i).dng", isRaw: true, now: Date(timeIntervalSince1970: Double(i)))
            if i == 0 { firstPhoto = recent }
            if i == 1 { secondPhoto = recent }
            if i < 50 {
                var s = RawSettings.default
                s.exposure = 0.5
                try editStore.save(id, state: PhotoEditState(settings: s))
            }
        }

        let library = await MainActor.run { IOSPhotoPreviewLibrary(recentStore: recentStore, cacheDirectory: cacheDir) }
        let readsBefore = EditPersistence.registryDiskReadCount(forDirectory: editsDir)
        var updated = RawSettings.default
        updated.exposure = 1.5
        try editStore.save(firstPhoto.identity, state: PhotoEditState(settings: updated))
        await library.reload(editDirectory: editsDir)
        let readsDelta = EditPersistence.registryDiskReadCount(forDirectory: editsDir) - readsBefore
        try check(readsDelta <= 2, "P2-04 IOSPhotoPreviewLibrary save+reload of 100 photos performs \(readsDelta) <= 2 edits.json reads")
        let editedSnapshot = await MainActor.run { library.edited }
        let countSnapshot = await MainActor.run { library.photos.count }
        let errorSnapshot = await MainActor.run { library.error }
        try check(countSnapshot == 100 && errorSnapshot == nil, "P2-04 reload populated all 100 recent photos with nil error")
        try check(editedSnapshot[firstPhoto.id] == true, "P2-04 edited photo flagged true after commit+reload")

        // Corrupt a single photo's record inside edits.json without breaking JSON container.
        let editsFile = editsDir.appendingPathComponent("edits.json")
        var json = try JSONSerialization.jsonObject(with: Data(contentsOf: editsFile)) as! [String: Any]
        var records = json["records"] as! [String: Any]
        let corruptKey = "photo-content:\(secondPhoto.identity.resourceIdentifier!.utf8.count):\(secondPhoto.identity.resourceIdentifier!):\(secondPhoto.identity.contentIdentifier!)"
        records[corruptKey] = ["broken": true]
        json["records"] = records
        try JSONSerialization.data(withJSONObject: json, options: [.sortedKeys]).write(to: editsFile)

        await library.reload(editDirectory: editsDir)
        let partialEdited = await MainActor.run { library.edited }
        let partialError = await MainActor.run { library.error }
        try check(partialError == nil, "P2-04 partial corrupt edits.json reload preserves healthy list without store error")
        try check(partialEdited[firstPhoto.id] == true, "P2-04 healthy entry retains edited status beside corrupt sibling")
        try check(partialEdited[secondPhoto.id] == nil, "P2-04 corrupt sibling entry is isolated without crashing or false flag")
    }

    private static func verifyPreviewHashDeduplicationAndCurrency(in root: URL) async throws {
        let editsDir = root.appendingPathComponent("p2-05-edits")
        let recentsDir = root.appendingPathComponent("p2-05-recents")
        let cacheDir = root.appendingPathComponent("p2-05-cache")
        let profileDir = root.appendingPathComponent("p2-05-profiles")
        try FileManager.default.createDirectory(at: profileDir, withIntermediateDirectories: true)
        HDRCameraProfileAssetStore.directory = profileDir

        let editStore = try EditPersistence(directory: editsDir)
        let recentStore = try RecentPhotoStore(directory: recentsDir, maximumEntries: 100, maximumOriginalBytes: 64 * 1024 * 1024)

        let rawFile = root.appendingPathComponent("hdr-sample.dng")
        try Data("raw-hdr-bytes".utf8).write(to: rawFile)
        let rawID = try PhotoIdentity.fallback(for: rawFile, resourceIdentifier: "hdr-asset")
        let recent = try recentStore.recordOpened(url: rawFile, identity: rawID, displayName: "hdr-sample.dng", isRaw: true)

        let lookData = Data("LUT_3D_SIZE 2\n0 0 0\n1 1 1\n".utf8)
        let lookSHA = SHA256.hash(data: lookData).map { String(format: "%02x", $0) }.joined()
        try FileManager.default.createDirectory(at: HDRLookSettings.directory, withIntermediateDirectories: true)
        let hdrLookURL = HDRLookSettings.directory.appendingPathComponent("\(lookSHA).cube")
        try lookData.write(to: hdrLookURL)
        defer { try? FileManager.default.removeItem(at: hdrLookURL) }

        let lutURL = root.appendingPathComponent("custom.cube")
        try Data("LUT_3D_SIZE 2\n0 0 0\n".utf8).write(to: lutURL)

        let profileData = Data("dcp-profile".utf8)
        let profileSHA = SHA256.hash(data: profileData).map { String(format: "%02x", $0) }.joined()
        let profileURL = profileDir.appendingPathComponent("\(profileSHA).dcp")
        try profileData.write(to: profileURL)

        var hdr = HDRSettings()
        hdr.mode = .hdr
        hdr.lookSettings = HDRLookSettings(sha256: lookSHA, name: "FilmHDR", strength: 1)
        hdr.cameraDevelopmentSettings.cameraProfile = HDRCameraProfile(sha256: profileSHA, name: "Sony")
        var hdrRaw = RawSettings.default
        hdrRaw.exposure = 0.75
        hdrRaw.hdr = hdr
        let hdrRecord = PhotoEditRecord(identity: rawID, state: PhotoEditState(settings: hdrRaw))
        try editStore.save(rawID, state: hdrRecord.state!)

        let digestCache = FileDigestCache(maximumEntries: 32)
        let library = await MainActor.run {
            IOSPhotoPreviewLibrary(recentStore: recentStore, cacheDirectory: cacheDir, digestCache: digestCache)
        }

        let retainedSource = try recentStore.sourceURL(for: recent)
        let previewSource = IOSPhotoPreviewSource(identity: rawID, file: .externallyManaged(retainedSource), displayName: recent.displayName, isRaw: true)

        // Cold render with 4 distinct uncached files: each file must be hashed at most once (total = 4).
        let hBeforeCold = digestCache.digestComputeCount
        let rBeforeCold = EditPersistence.registryDiskReadCount(forDirectory: editsDir)
        let coldImage = try await library.image(previewSource, record: hdrRecord, look: lutURL, editDirectory: editsDir)
        let coldHashes = digestCache.digestComputeCount - hBeforeCold
        let coldReads = EditPersistence.registryDiskReadCount(forDirectory: editsDir) - rBeforeCold
        try check(coldHashes == 4 &&
                  digestCache.digestComputeCount(for: retainedSource) == 1 &&
                  digestCache.digestComputeCount(for: lutURL) == 1 &&
                  digestCache.digestComputeCount(for: hdrLookURL) == 1 &&
                  digestCache.digestComputeCount(for: profileURL) == 1,
                  "P2-05 cold HDR+LUT+profile thumbnail hashes each file once (total \(coldHashes) == 4)")
        try check(coldReads <= 1, "P2-05 cold thumbnail render reads edits.json <= 1 time (actual \(coldReads))")

        // Warm render must perform 0 hashes and 0 reads.
        let hBeforeWarm = digestCache.digestComputeCount
        let rBeforeWarm = EditPersistence.registryDiskReadCount(forDirectory: editsDir)
        _ = try await library.image(previewSource, record: hdrRecord, look: lutURL, editDirectory: editsDir)
        try check(digestCache.digestComputeCount - hBeforeWarm == 0, "P2-05 warm thumbnail render performs 0 hashes")
        try check(EditPersistence.registryDiskReadCount(forDirectory: editsDir) - rBeforeWarm == 0, "P2-05 warm thumbnail render performs 0 edits.json reads")

        // Full tile load cycle (record + sourceURL + image) must perform 0 redundant hashes on warm cache (at most 1 initial source hash on shared cache).
        FileDigestCache.shared.invalidateAll()
        let sharedBeforeInitialTile = FileDigestCache.shared.digestComputeCount(for: retainedSource)
        let sharedWarmRec = try await library.record(for: rawID, isX3f: recent.isX3f, editDirectory: editsDir)
        let sharedWarmSrc = try await library.source(for: recent)
        try check(FileDigestCache.shared.digestComputeCount(for: retainedSource) == sharedBeforeInitialTile + 1, "P2-05 initial tile sourceURL hashes retained photo once")
        let sharedBeforeSecondTile = FileDigestCache.shared.digestComputeCount
        _ = try await library.record(for: rawID, isX3f: recent.isX3f, editDirectory: editsDir)
        _ = try await library.source(for: recent)
        _ = try await library.image(sharedWarmSrc, record: sharedWarmRec, look: lutURL, editDirectory: editsDir)
        try check(FileDigestCache.shared.digestComputeCount - sharedBeforeSecondTile == 0 &&
                  digestCache.digestComputeCount == coldHashes,
                  "P2-05 subsequent tile load performs 0 extra hashes")

        // accept() uses plan + two isCurrent() checks with 0 hashes.
        let hBeforeAccept = digestCache.digestComputeCount
        await library.accept(previewSource, record: hdrRecord, image: coldImage, look: lutURL, editDirectory: editsDir)
        try check(digestCache.digestComputeCount - hBeforeAccept == 0, "P2-05 library.accept performs 0 redundant hashes")

        // Cache invalidation on modified LUT / HDR look / source / adjustments.
        try Data("LUT_3D_SIZE 2\n1 1 1\n".utf8).write(to: lutURL)
        let plan = try IOSPhotoPreviewPlan(source: previewSource, record: hdrRecord, look: lutURL, digestCache: digestCache)
        try check(try plan.isCurrent(in: editStore, digestCache: digestCache), "Fresh plan is current")
        try Data("LUT_3D_SIZE 2\n2 2 2\n".utf8).write(to: lutURL)
        try check(try plan.isCurrent(in: editStore, digestCache: digestCache) == false, "P2-05 LUT rewrite invalidates FileDigestCache and marks plan non-current")

        var editedAfter = hdrRaw; editedAfter.exposure = 2.0
        try editStore.save(rawID, state: PhotoEditState(settings: editedAfter))
        try check(try plan.isCurrent(in: editStore, digestCache: digestCache) == false, "P2-04 adjustment commit marks plan non-current")

        // Tampered HDR look file must fail closed (CocoaError.fileNoSuchFile).
        try editStore.save(rawID, state: hdrRecord.state!)
        try Data("tampered-hdr-cube".utf8).write(to: hdrLookURL)
        do {
            _ = try await library.image(previewSource, record: hdrRecord, look: lutURL, editDirectory: editsDir)
            try check(false, "Expected missing/tampered HDR look error")
        } catch let err as CocoaError where err.code == .fileNoSuchFile {
            print("PASS: P2-05 tampered HDR look .cube invalidates cache and fails closed")
        }

        // Remove temporary profile & source tampering check via isCurrent.
        try Data("tampered-raw".utf8).write(to: retainedSource)
        do {
            _ = try plan.isCurrent(in: editStore, digestCache: digestCache)
            try check(false, "Expected RecentPhotoError.originalChanged")
        } catch RecentPhotoError.originalChanged {
            print("PASS: P2-05 tampered retained original invalidates digest cache and throws originalChanged")
        }
    }

    private static func verifyLegacyNormalX3fPreviewRepair(in root: URL) async throws {
        let editsDir = root.appendingPathComponent("x3f-preview-edits")
        let recentsDir = root.appendingPathComponent("x3f-preview-recents")
        let cacheDir = root.appendingPathComponent("x3f-preview-cache")
        let seedStore = try EditPersistence(directory: editsDir)
        let recentStore = try RecentPhotoStore(directory: recentsDir, maximumEntries: 100, maximumOriginalBytes: 64 * 1024 * 1024)

        let flagsOnlyFile = root.appendingPathComponent("flags-only.X3F")
        let editedFile = root.appendingPathComponent("edited.X3F")
        let arwFile = root.appendingPathComponent("sony.ARW")
        try Data("FOVb-flags-only".utf8).write(to: flagsOnlyFile)
        try Data("FOVb-edited".utf8).write(to: editedFile)
        try Data("II*\0sony".utf8).write(to: arwFile)

        let flagsID = try PhotoIdentity.fallback(for: flagsOnlyFile, resourceIdentifier: "x3f-flags")
        let editedID = try PhotoIdentity.fallback(for: editedFile, resourceIdentifier: "x3f-edited")
        let arwID = try PhotoIdentity.fallback(for: arwFile, resourceIdentifier: "arw-normal")

        let flagsRecent = try recentStore.recordOpened(url: flagsOnlyFile, identity: flagsID, displayName: "flags-only.X3F", isRaw: true)
        let editedRecent = try recentStore.recordOpened(url: editedFile, identity: editedID, displayName: "edited.X3F", isRaw: true)
        let arwRecent = try recentStore.recordOpened(url: arwFile, identity: arwID, displayName: "sony.ARW", isRaw: true)

        var flagsOnly = RawSettings.default
        flagsOnly.x3fMode = .normal
        flagsOnly.aiDenoiseEnabled = true
        flagsOnly.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, vignetting: true)
        try seedStore.save(flagsID, state: PhotoEditState(settings: flagsOnly))
        try seedStore.save(arwID, state: PhotoEditState(settings: flagsOnly))

        var edited = flagsOnly
        edited.exposure = 0.6
        edited.lensCorrection?.profileID = "sigma-35"
        try seedStore.save(editedID, state: PhotoEditState(settings: edited))

        let editsJSON = editsDir.appendingPathComponent("edits.json")
        let rawBefore = try Data(contentsOf: editsJSON)

        let library = await MainActor.run {
            IOSPhotoPreviewLibrary(recentStore: recentStore, cacheDirectory: cacheDir)
        }
        await library.reload(editDirectory: editsDir)
        let editedMap = await MainActor.run { library.edited }
        try check(editedMap[flagsRecent.id] == false, "Flags-only legacy normal X3F recent photo must not be marked edited")
        try check(editedMap[editedRecent.id] == true, "Edited legacy normal X3F recent photo remains marked edited")
        try check(editedMap[arwRecent.id] == true, "Non-X3F normal photo with lens flags remains marked edited")

        let editedSource = try await library.source(for: editedRecent)
        try check(flagsRecent.isX3f && editedRecent.isX3f && editedSource.isX3f && !arwRecent.isX3f,
                  "RecentPhoto and IOSPhotoPreviewSource classify X3F purely by extension without file IO")
        let flagsRecord = try await library.record(for: flagsID, isX3f: flagsRecent.isX3f, editDirectory: editsDir)
        try check(!IOSPhotoPreviewPlan.isEdited(flagsRecord, isRaw: flagsRecent.isRaw, isX3f: flagsRecent.isX3f),
                  "Thumbnail load path for flags-only normal X3F must evaluate as unedited")
        var analogOnlySettings = RawSettings.default
        var diffusion = OpticalDiffusionSettings(); diffusion.enabled = true; diffusion.intensity = 1.25
        analogOnlySettings.opticalDiffusionSettings = diffusion
        let analogRecord = PhotoEditRecord(identity: flagsRecord.identity, state: PhotoEditState(settings: analogOnlySettings))
        IOSPhotoPreviewPlan.analogAvailable = false
        try check(!IOSPhotoPreviewPlan.isEdited(analogRecord, isRaw: false, isX3f: false), "Analog-only photo is unedited without an Analog engine")
        IOSPhotoPreviewPlan.analogAvailable = true
        try check(IOSPhotoPreviewPlan.isEdited(analogRecord, isRaw: false, isX3f: false), "Analog-only photo is edited with an Analog engine")
        let rawRecord = try await library.record(for: editedID, isX3f: editedRecent.isX3f, editDirectory: editsDir)
        let plan = try IOSPhotoPreviewPlan(source: editedSource, record: rawRecord, look: nil)
        let analogKeyRecord = PhotoEditRecord(identity: rawRecord.identity, state: PhotoEditState(settings: analogOnlySettings))
        IOSPhotoPreviewPlan.analogAvailable = true
        let analogKeyOn = try IOSPhotoPreviewPlan(source: editedSource, record: analogKeyRecord, look: nil).key
        let plainKeyOn = try IOSPhotoPreviewPlan(source: editedSource, record: rawRecord, look: nil).key
        IOSPhotoPreviewPlan.analogAvailable = false
        let analogKeyOff = try IOSPhotoPreviewPlan(source: editedSource, record: analogKeyRecord, look: nil).key
        let plainKeyOff = try IOSPhotoPreviewPlan(source: editedSource, record: rawRecord, look: nil).key
        IOSPhotoPreviewPlan.analogAvailable = true
        try check(analogKeyOn != analogKeyOff, "thumbnail cache key differs by engine availability when Analog is enabled")
        try check(plainKeyOn == plainKeyOff, "thumbnail cache key is unchanged by engine availability without enabled Analog")
        try check(plan.settings.aiDenoiseEnabled == false &&
                  plan.settings.lensSettings.isEnabled == false &&
                  plan.settings.lensCorrection?.profileID == "sigma-35" &&
                  plan.settings.exposure == 0.6,
                  "IOSPhotoPreviewPlan repairs legacy normal X3F in memory")
        try check(try plan.isCurrent(in: seedStore), "Repaired IOSPhotoPreviewPlan matches store in isCurrent without mutating disk")
        try check((try Data(contentsOf: editsJSON)) == rawBefore, "iOS preview read-only path must leave edits.json untouched on disk")
        print("PASS: iOS photo preview repairs legacy normal X3F in memory without mutating disk")
    }

    private static func verifyProcessorReuseAndLifecycleReclamation(in root: URL) async throws {
        let dir = root.appendingPathComponent("ios-worker-lifecycle", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let recentsDir = dir.appendingPathComponent("recents", isDirectory: true)
        let cacheDir = dir.appendingPathComponent("cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let editStore = try EditPersistence(directory: editsDir)
        let recentStore = try RecentPhotoStore(directory: recentsDir, maximumEntries: 64, maximumOriginalBytes: 64 * 1024 * 1024)
        var settings = RawSettings.default
        settings.exposure = 0.75

        func makePhoto(_ name: String) throws -> (IOSPhotoPreviewSource, PhotoEditRecord) {
            let file = dir.appendingPathComponent(name)
            try Data("raw-\(name)".utf8).write(to: file)
            let id = try PhotoIdentity.fallback(for: file, resourceIdentifier: "res-\(name)")
            let state = PhotoEditState(settings: settings)
            try editStore.save(id, state: state)
            let source = IOSPhotoPreviewSource(identity: id, file: .externallyManaged(file), displayName: name, isRaw: true)
            let record = PhotoEditRecord(identity: id, state: state)
            return (source, record)
        }

        final class RenderGate: @unchecked Sendable {
            private let lock = NSLock()
            private var pauseFile: String?
            private var entered = false
            private var observedLiveAtSecond: Int?
            private var secondFile: String?
            private var releaseSemaphore = DispatchSemaphore(value: 0)

            func arm(fileName: String, observeSecond: String? = nil) {
                lock.lock()
                pauseFile = fileName
                secondFile = observeSecond
                entered = false
                observedLiveAtSecond = nil
                releaseSemaphore = DispatchSemaphore(value: 0)
                lock.unlock()
            }

            func onBeforeRender(_ url: URL) {
                lock.lock()
                let name = url.lastPathComponent
                let shouldPause = pauseFile == name
                if secondFile == name {
                    observedLiveAtSecond = Sony2FujiProcessor.SessionToken.liveCount
                }
                let sem = releaseSemaphore
                if shouldPause { entered = true }
                lock.unlock()
                if shouldPause {
                    sem.wait()
                }
            }

            var hasEntered: Bool {
                lock.lock(); defer { lock.unlock() }
                return entered
            }

            var liveCountAtSecond: Int? {
                lock.lock(); defer { lock.unlock() }
                return observedLiveAtSecond
            }

            func release() {
                lock.lock()
                let sem = releaseSemaphore
                pauseFile = nil
                lock.unlock()
                sem.signal()
            }
        }

        let gate = RenderGate()
        Sony2FujiProcessor.onBeforeRender = { gate.onBeforeRender($0) }
        defer { Sony2FujiProcessor.onBeforeRender = nil }
        Sony2FujiProcessor.SessionToken.reset()

        let library = await MainActor.run {
            IOSPhotoPreviewLibrary(recentStore: recentStore, cacheDirectory: cacheDir)
        }

        // 1. Batch reuse across consecutive concurrent thumbnails + queue-drain idle release.
        let (s1, r1) = try makePhoto("batch-1.dng")
        let (s2, r2) = try makePhoto("batch-2.dng")
        gate.arm(fileName: "batch-1.dng")
        let t1 = Task { @MainActor in try await library.image(s1, record: r1, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        try check(gate.hasEntered && Sony2FujiProcessor.SessionToken.liveCount == 1,
                  "iOS Wave 1 first thumbnail entered worker with 1 live processor session")
        let t2 = Task { @MainActor in try await library.image(s2, record: r2, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where await MainActor.run(body: { library.pendingImageRequestCount }) < 2 {
            await Task.yield()
        }
        gate.release()
        _ = try await t1.value
        _ = try await t2.value
        try check(await library.processorBuildCount() == 1,
                  "IOSPhotoPreviewWorker reuses a single Sony2FujiProcessor across an active batch")
        try check(await library.hasCachedProcessor() == false && Sony2FujiProcessor.SessionToken.liveCount == 0,
                  "IOSPhotoPreviewWorker releases cachedProcessor and deallocates its session when the queue drains")

        // Wave 2 after queue drained builds a fresh processor and releases again when drained.
        let (s3, r3) = try makePhoto("wave2-1.dng")
        _ = try await library.image(s3, record: r3, look: nil, editDirectory: editsDir)
        try check(await library.processorBuildCount() == 2,
                  "New wave after queue-drain release builds a fresh Sony2FujiProcessor")
        try check(await library.hasCachedProcessor() == false && Sony2FujiProcessor.SessionToken.liveCount == 0,
                  "Wave 2 releases cachedProcessor on queue drain")

        // 2. Immediate processor release when isEditorBusy transitions to true mid-batch.
        let (s4, r4) = try makePhoto("busy-1.dng")
        let (s5, r5) = try makePhoto("busy-2.dng")
        let buildsBeforeBusy = await library.processorBuildCount()
        gate.arm(fileName: "busy-1.dng", observeSecond: "busy-2.dng")
        let t4 = Task { @MainActor in try await library.image(s4, record: r4, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t5 = Task { @MainActor in try await library.image(s5, record: r5, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where await MainActor.run(body: { library.pendingImageRequestCount }) < 2 {
            await Task.yield()
        }
        await MainActor.run { library.isEditorBusy = true }
        gate.release()
        _ = try await t4.value
        _ = try await t5.value
        await MainActor.run { library.isEditorBusy = false }
        try check(await library.processorBuildCount() == buildsBeforeBusy + 2,
                  "Transitioning isEditorBusy to true immediately releases cachedProcessor before the queued sibling runs")
        try check(gate.liveCountAtSecond == 1,
                  "First processor session was already deallocated before second sibling allocated its fresh session")
        try check(await library.hasCachedProcessor() == false && Sony2FujiProcessor.SessionToken.liveCount == 0,
                  "No processor session remains cached after editor-busy batch completes")

        // 3. Memory warning notification releases cachedProcessor mid-batch.
        let (s6, r6) = try makePhoto("memwarn-1.dng")
        let (s7, r7) = try makePhoto("memwarn-2.dng")
        let buildsBeforeWarn = await library.processorBuildCount()
        gate.arm(fileName: "memwarn-1.dng")
        let t6 = Task { @MainActor in try await library.image(s6, record: r6, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t7 = Task { @MainActor in try await library.image(s7, record: r7, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where await MainActor.run(body: { library.pendingImageRequestCount }) < 2 {
            await Task.yield()
        }
        NotificationCenter.default.post(name: UIApplication.didReceiveMemoryWarningNotification, object: nil)
        gate.release()
        _ = try await t6.value
        _ = try await t7.value
        try check(await library.processorBuildCount() == buildsBeforeWarn + 2,
                  "UIApplication.didReceiveMemoryWarningNotification reclaims cachedProcessor mid-batch")
        try check(await library.hasCachedProcessor() == false && Sony2FujiProcessor.SessionToken.liveCount == 0,
                  "No processor session remains cached after memory-warning batch completes")

        // 4. Explicit reclaimProcessor() reclaims cachedProcessor mid-batch.
        let (s8, r8) = try makePhoto("reclaim-1.dng")
        let (s9, r9) = try makePhoto("reclaim-2.dng")
        let buildsBeforeReclaim = await library.processorBuildCount()
        gate.arm(fileName: "reclaim-1.dng")
        let t8 = Task { @MainActor in try await library.image(s8, record: r8, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t9 = Task { @MainActor in try await library.image(s9, record: r9, look: nil, editDirectory: editsDir) }
        for _ in 0..<200 where await MainActor.run(body: { library.pendingImageRequestCount }) < 2 {
            await Task.yield()
        }
        await MainActor.run { library.reclaimProcessor() }
        gate.release()
        _ = try await t8.value
        _ = try await t9.value
        try check(await library.processorBuildCount() == buildsBeforeReclaim + 2,
                  "Explicit reclaimProcessor() releases cachedProcessor mid-batch so queued sibling rebuilds")
        try check(await library.hasCachedProcessor() == false && Sony2FujiProcessor.SessionToken.liveCount == 0,
                  "No processor session remains cached after explicit reclaim batch completes")
        print("PASS: iOS photo preview worker batch reuse, queue-drain release, editor-busy release, and memory-warning reclamation")
    }

    private static func verifyCameraInputProfilePreviewInvalidation(in root: URL) async throws {
        let editsDir = root.appendingPathComponent("dcp-preview-edits")
        let profileDir = root.appendingPathComponent("dcp-preview-profiles", isDirectory: true)
        try FileManager.default.createDirectory(at: profileDir, withIntermediateDirectories: true)
        let editStore = try EditPersistence(directory: editsDir)
        let digestCache = FileDigestCache()

        let rawFile = root.appendingPathComponent("dcp-preview.dng")
        try Data("II*\0dcp-preview".utf8).write(to: rawFile)
        let rawID = try PhotoIdentity.fallback(for: rawFile, resourceIdentifier: "dcp-preview-id")
        let source = IOSPhotoPreviewSource(identity: rawID, file: .externallyManaged(rawFile), displayName: "dcp-preview.dng", isRaw: true)

        let dcpBytes = Data("synthetic-ios-dcp-payload".utf8)
        let sha = SHA256.hash(data: dcpBytes).map { String(format: "%02x", $0) }.joined()
        let profile = CameraInputProfileSettings(source: .dcpFile, sha256: sha, profileName: "Preview DCP")
        var settings = RawSettings.default
        settings.processing = .v4
        settings.inputProfile = profile
        try editStore.save(rawID, state: PhotoEditState(settings: settings))
        let record = try editStore.readState(for: rawID, isX3f: false)

        // 1. Missing DCP produces a degraded cache key distinct from present DCP
        let missingPlan = try IOSPhotoPreviewPlan(
            source: source, record: record, look: nil,
            inputProfileDirectory: profileDir, digestCache: digestCache
        )

        // 2. Present DCP hashes the profile asset into resources
        let dcpURL = CameraInputProfileLibrary.assetURL(forSHA256: sha, in: profileDir)
        try dcpBytes.write(to: dcpURL)
        let presentPlan = try IOSPhotoPreviewPlan(
            source: source, record: record, look: nil,
            inputProfileDirectory: profileDir, digestCache: digestCache
        )
        try check(missingPlan.key != presentPlan.key,
                  "IOSPhotoPreviewPlan cache key differentiates missing DCP from present DCP")
        try check(try presentPlan.isCurrent(in: editStore, digestCache: digestCache),
                  "Present DCP preview plan is current while file is intact")

        // 3. Modifying or removing the DCP file invalidates isCurrent
        try Data("tampered-dcp-bytes".utf8).write(to: dcpURL)
        try check(try presentPlan.isCurrent(in: editStore, digestCache: digestCache) == false,
                  "Tampering with DCP file marks IOSPhotoPreviewPlan non-current")
        try FileManager.default.removeItem(at: dcpURL)
        let removedInvalidated: Bool
        do {
            removedInvalidated = (try presentPlan.isCurrent(in: editStore, digestCache: digestCache) == false)
        } catch let err as CocoaError where err.code == .fileNoSuchFile || err.code == .fileReadNoSuchFile {
            removedInvalidated = true
        }
        try check(removedInvalidated,
                  "Removing DCP file invalidates IOSPhotoPreviewPlan")
        print("PASS: iOS photo preview plan tracks DCP resource digest and invalidates on missing/modified DCP")
    }
}
