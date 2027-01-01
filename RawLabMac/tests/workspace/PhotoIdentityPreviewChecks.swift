import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

// 验证文件夹缩略图走 MacEditPersistence 认照片：改名/移动/复制/整夹改名/改时间均标“已编辑”，且绝不在主线程认照片、不弹窗。
@MainActor
enum PhotoIdentityPreviewChecks {
    private static func check(_ condition: Bool, _ message: String) throws {
        guard condition else {
            throw NSError(domain: "PhotoIdentityPreviewChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
        }
    }

    private static func writeSyntheticPNG(to url: URL, seed: UInt8, width: Int = 24, height: Int = 24) throws {
        var bytes = [UInt8](repeating: 0, count: width * height * 3)
        for y in 0..<height {
            for x in 0..<width {
                let idx = (y * width + x) * 3
                bytes[idx] = UInt8((Int(seed) &* 31 &+ x &* 5 &+ y &* 7) & 0xff)
                bytes[idx + 1] = UInt8((Int(seed) &* 43 &+ x &* 3 &+ y &* 11) & 0xff)
                bytes[idx + 2] = UInt8((Int(seed) &* 67 &+ x &* 9 &+ y &* 13) & 0xff)
            }
        }
        let cg = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: width * 3,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(bytes) as CFData)!,
            decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, cg, nil)
        try check(CGImageDestinationFinalize(dest), "failed to write synthetic PNG")
    }

    private final class ThreadRecordingStoreProxy: CoreEditStoreInstance, @unchecked Sendable {
        let wrapped: CoreEditStoreInstance
        let lock = NSLock()
        var resolveCallCount = 0
        var anyResolveOnMain = false

        init(_ wrapped: CoreEditStoreInstance) { self.wrapped = wrapped }

        func notifySequence() throws -> UInt64 { try wrapped.notifySequence() }
        func getEdit(photoKey: String, includeTombstone: Bool) throws -> CoreEditStoreEntry? {
            try wrapped.getEdit(photoKey: photoKey, includeTombstone: includeTombstone)
        }
        func upsertEdit(photoKey: String, recordJSON: String) throws { try wrapped.upsertEdit(photoKey: photoKey, recordJSON: recordJSON) }
        func deleteEdit(photoKey: String, writeTombstone: Bool, clearMigration: Bool) throws {
            try wrapped.deleteEdit(photoKey: photoKey, writeTombstone: writeTombstone, clearMigration: clearMigration)
        }
        func listEdits() throws -> CoreEditStoreList { try wrapped.listEdits() }
        func exportSnapshot() throws -> Data { try wrapped.exportSnapshot() }
        func getMigration(photoKey: String) throws -> Data? { try wrapped.getMigration(photoKey: photoKey) }
        func upsertMigration(photoKey: String, migrationJSON: String) throws { try wrapped.upsertMigration(photoKey: photoKey, migrationJSON: migrationJSON) }
        func listSnapshots(photoKey: String, rendition: String) throws -> CoreEditSnapshotList {
            try wrapped.listSnapshots(photoKey: photoKey, rendition: rendition)
        }
        func createSnapshot(requestJSON: String) throws -> CoreEditSnapshotRecord { try wrapped.createSnapshot(requestJSON: requestJSON) }
        func getSnapshot(snapshotID: String) throws -> CoreEditSnapshotRecord? { try wrapped.getSnapshot(snapshotID: snapshotID) }
        func renameSnapshot(snapshotID: String, newName: String) throws -> CoreEditSnapshotRecord {
            try wrapped.renameSnapshot(snapshotID: snapshotID, newName: newName)
        }
        func deleteSnapshot(snapshotID: String) throws -> Bool { try wrapped.deleteSnapshot(snapshotID: snapshotID) }
        func resolveEdit(photoKey: String, currentIdentityJSON: String?, allowCloudDownload: Bool) throws -> CoreEditResolveResult? {
            let onMain = Thread.isMainThread
            lock.withLock {
                resolveCallCount += 1
                if onMain { anyResolveOnMain = true }
            }
            return try wrapped.resolveEdit(photoKey: photoKey, currentIdentityJSON: currentIdentityJSON, allowCloudDownload: allowCloudDownload)
        }
        func resolveEditDecision(photoKey: String, currentIdentityJSON: String?, currentFingerprint: String?, adoptPrevious: Bool) throws -> CoreEditResolveResult? {
            try wrapped.resolveEditDecision(photoKey: photoKey, currentIdentityJSON: currentIdentityJSON, currentFingerprint: currentFingerprint, adoptPrevious: adoptPrevious)
        }
        func listEditIndex() throws -> CoreEditIndexList? { try wrapped.listEditIndex() }
        func backfillStep(maxItems: UInt32, shouldCancel: (() -> Bool)?) throws -> CoreEditBackfillStepResult? {
            try wrapped.backfillStep(maxItems: maxItems, shouldCancel: shouldCancel)
        }
    }

    private final class ThreadRecordingFactory: CoreEditStoreFactory, @unchecked Sendable {
        let base: CoreEditStoreFactory
        let lock = NSLock()
        var proxies: [ThreadRecordingStoreProxy] = []
        init(_ base: CoreEditStoreFactory) { self.base = base }
        func open(directory: URL, isMac: Bool) throws -> CoreEditStoreInstance? {
            guard let inner = try base.open(directory: directory, isMac: isMac) else { return nil }
            let proxy = ThreadRecordingStoreProxy(inner)
            lock.withLock { proxies.append(proxy) }
            return proxy
        }
        func stats() -> (calls: Int, anyOnMain: Bool) {
            lock.withLock {
                var calls = 0
                var onMain = false
                for p in proxies {
                    p.lock.withLock {
                        calls += p.resolveCallCount
                        if p.anyResolveOnMain { onMain = true }
                    }
                }
                return (calls, onMain)
            }
        }
    }

    static func run() async throws {
        RawLabNativeBootstrap.registerAll()
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-preview-identity-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer {
            MacEditPersistence.setSessionContentChangedDecision(nil, forDirectory: root.appendingPathComponent("Edits"))
            try? FileManager.default.removeItem(at: root)
        }

        let editsDir = root.appendingPathComponent("Edits", isDirectory: true)
        let cacheDir = root.appendingPathComponent("Cache", isDirectory: true)
        let folder1 = root.appendingPathComponent("Folder1", isDirectory: true)
        let folder2 = root.appendingPathComponent("Folder2", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: folder1, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: folder2, withIntermediateDirectories: true)

        let orig = folder1.appendingPathComponent("thumb-orig.png")
        try writeSyntheticPNG(to: orig, seed: 88)
        do {
            let store = try MacEditPersistence(directory: editsDir)
            var adj = Adjustments(); adj.exposure = 0.8
            try store.save(orig, state: MacPhotoEditState(settings: adj, filmID: ""))
            let done = DispatchSemaphore(value: 0)
            store.startPhotoIdentityBackfill(initialDelay: 0, stepInterval: 0, maxItemsPerStep: 16, onFinished: { _ in done.signal() })
            try check(done.wait(timeout: .now() + 10) == .success, "backfill timed out")
        }

        let originalFactory = RawLabCoreBackends.editStore!
        let recordingFactory = ThreadRecordingFactory(originalFactory)
        RawLabCoreBackends.editStore = recordingFactory
        defer { RawLabCoreBackends.editStore = originalFactory }

        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: cacheDir)

        // 1. 仅改时间
        let attrs = try FileManager.default.attributesOfItem(atPath: orig.path)
        let mtime = (attrs[.modificationDate] as? Date) ?? Date()
        try FileManager.default.setAttributes([.modificationDate: mtime.addingTimeInterval(90)], ofItemAtPath: orig.path)
        var tile = WorkspacePhotoTileState()
        await tile.refresh(url: orig, previews: previews)
        try check(tile.edited, "thumbnail tile must show edited after mtime change")

        // 2. 改名
        let renamed = folder1.appendingPathComponent("thumb-renamed.png")
        try FileManager.default.moveItem(at: orig, to: renamed)
        tile = WorkspacePhotoTileState()
        await tile.refresh(url: renamed, previews: previews)
        try check(tile.edited, "thumbnail tile must show edited after rename")

        // 3. 移动
        let moved = folder2.appendingPathComponent("thumb-moved.png")
        try FileManager.default.moveItem(at: renamed, to: moved)
        tile = WorkspacePhotoTileState()
        await tile.refresh(url: moved, previews: previews)
        try check(tile.edited, "thumbnail tile must show edited after move")

        // 4. 复制
        let copied = folder1.appendingPathComponent("thumb-copy.png")
        try FileManager.default.copyItem(at: moved, to: copied)
        tile = WorkspacePhotoTileState()
        await tile.refresh(url: copied, previews: previews)
        try check(tile.edited, "thumbnail tile must show edited after copy")

        // 5. 整夹改名
        let folder2Renamed = root.appendingPathComponent("Folder2-Renamed", isDirectory: true)
        try FileManager.default.moveItem(at: folder2, to: folder2Renamed)
        let insideRenamed = folder2Renamed.appendingPathComponent("thumb-moved.png")
        tile = WorkspacePhotoTileState()
        await tile.refresh(url: insideRenamed, previews: previews)
        try check(tile.edited, "thumbnail tile must show edited after folder rename")

        let stats = recordingFactory.stats()
        try check(stats.calls >= 5, "thumbnail refresh must resolve via CoreEditStoreInstance, got \(stats.calls)")
        try check(!stats.anyOnMain, "thumbnail photo identity resolution must NEVER run on main thread")
        print("PASS: Mac thumbnail photo identity badge and off-main-thread resolution checks")
    }
}
