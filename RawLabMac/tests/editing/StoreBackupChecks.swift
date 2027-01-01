import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative

// 验证 Mac 端后台每日备份、跨天保存触发、失败静默记诊断与损坏恢复提示。
@MainActor
enum StoreBackupChecks {
    private static func check(_ condition: Bool, _ message: String) throws {
        guard condition else {
            throw NSError(domain: "StoreBackupChecks", code: 1, userInfo: [NSLocalizedDescriptionKey: message])
        }
    }

    private final class MutableClock: @unchecked Sendable {
        private let lock = NSLock()
        private var current: Date
        init(_ date: Date) { self.current = date }
        func now() -> Date { lock.lock(); defer { lock.unlock() }; return current }
        func set(_ date: Date) { lock.lock(); current = date; lock.unlock() }
    }

    private final class RecordedEvents: @unchecked Sendable {
        private let lock = NSLock()
        var callCount = 0
        var anyOnMainThread = false
        var lastResult: CoreEditStoreBackupResult?
        var diagnostics: [String] = []

        func recordExecution(_ result: CoreEditStoreBackupResult?, ranOnMain: Bool) {
            lock.lock()
            callCount += 1
            if ranOnMain { anyOnMainThread = true }
            lastResult = result
            lock.unlock()
        }

        func recordDiagnostic(_ msg: String) {
            lock.lock()
            diagnostics.append(msg)
            lock.unlock()
        }

        func snapshot() -> (Int, Bool, CoreEditStoreBackupResult?, [String]) {
            lock.lock()
            defer { lock.unlock() }
            return (callCount, anyOnMainThread, lastResult, diagnostics)
        }
    }

    static func run(root: URL) throws {
        RawLabNativeBootstrap.registerAll()
        try testBackgroundStartupAndDayRolloverBackup(root: root)
        try testUnwritableBackupsLogsDiagnosticWithoutBlockingSave(root: root)
        try testEditorModelRecoveryNoticeWithAndWithoutBackup(root: root)
        print("PASS: Mac daily backup scheduling, diagnostics, and recovery notice checks")
    }

    private static func testBackgroundStartupAndDayRolloverBackup(root: URL) throws {
        let base = root.appendingPathComponent("mac-backup-schedule", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)

        let photo = base.appendingPathComponent("sample.jpg")
        try Data("photo-bytes-1".utf8).write(to: photo)

        let store = try MacEditPersistence(directory: editsDir)
        var s1 = Adjustments(); s1.exposure = 0.65
        try store.save(photo, state: MacPhotoEditState(settings: s1, filmID: ""))

        let day1 = Date(timeIntervalSince1970: 1_798_761_600) // 2027-01-01 UTC
        let day2 = day1.addingTimeInterval(86_400)
        let clock = MutableClock(day1)
        let events = RecordedEvents()

        store.startDailyBackup(dateProvider: { clock.now() }) { res, ranOnMain in
            events.recordExecution(res, ranOnMain: ranOnMain)
        }
        store.waitForPendingBackup()

        let snap1 = events.snapshot()
        try check(snap1.0 == 1, "startup should trigger one background backup")
        try check(!snap1.1, "daily backup must never run on main thread")
        try check(snap1.2?.edits.status == "created", "first backup should be created")
        let backupsDir = editsDir.appendingPathComponent("Backups", isDirectory: true)
        let bakFiles = (try? FileManager.default.contentsOfDirectory(atPath: backupsDir.path)) ?? []
        try check(bakFiles.contains(where: { $0.hasPrefix("edits-") && $0.hasSuffix(".db") }),
                  "daily backup file should exist in Edits/Backups")

        // 同一天再次保存不应重复调度后台备份。
        var s2 = s1; s2.exposure = 0.9
        try store.save(photo, state: MacPhotoEditState(settings: s2, filmID: ""))
        store.waitForPendingBackup()
        try check(events.snapshot().0 == 1, "same-day save must not trigger duplicate backup")

        // 跨天后的首次保存应触发后台备份（不在主线程）。
        clock.set(day2)
        var s3 = s2; s3.exposure = 1.1
        try store.save(photo, state: MacPhotoEditState(settings: s3, filmID: ""))
        store.waitForPendingBackup()
        let snap3 = events.snapshot()
        try check(snap3.0 == 2, "first save after day rollover must trigger backup")
        try check(!snap3.1, "rollover backup must run off main thread")
    }

    private static func testUnwritableBackupsLogsDiagnosticWithoutBlockingSave(root: URL) throws {
        let base = root.appendingPathComponent("mac-backup-blocked", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)
        // 用同名普通文件占住 Backups 路径，模拟备份目录不可用。
        try Data("blocked".utf8).write(to: editsDir.appendingPathComponent("Backups"))

        let photo = base.appendingPathComponent("p.jpg")
        try Data("photo-bytes-blocked".utf8).write(to: photo)

        let events = RecordedEvents()
        let store = try MacEditPersistence(directory: editsDir, onDiagnostic: { events.recordDiagnostic($0) })
        var s = Adjustments(); s.exposure = 0.4
        try store.save(photo, state: MacPhotoEditState(settings: s, filmID: ""))

        store.startDailyBackup { res, ranOnMain in
            events.recordExecution(res, ranOnMain: ranOnMain)
        }
        store.waitForPendingBackup()

        let snap = events.snapshot()
        try check(snap.2?.edits.status == "failed", "blocked Backups path should report failed status")
        try check(!snap.3.isEmpty, "failed backup should record diagnostic message")

        // 后续读写必须照常可用。
        var s2 = s; s2.exposure = 0.8
        try store.save(photo, state: MacPhotoEditState(settings: s2, filmID: ""))
        let restored = try store.state(for: photo)
        try check(restored?.settings.exposure == 0.8, "save/read must keep working when backup fails")
    }

    private static func testEditorModelRecoveryNoticeWithAndWithoutBackup(root: URL) throws {
        // 1. 有可用备份：先由另一个连接（模拟缩略图/预设端）触发恢复且不消费提示，
        //    再打开 EditorModel：未开照片时就有独立恢复提示且不混入 error；
        //    随后调用 model.open(photo) 提示仍在；关闭后不再出现。
        let withBakRoot = root.appendingPathComponent("mac-recover-with-bak", isDirectory: true)
        let editsDir = withBakRoot.appendingPathComponent("Edits", isDirectory: true)
        let presetsDir = withBakRoot.appendingPathComponent("Presets", isDirectory: true)
        let looksDir = withBakRoot.appendingPathComponent("Looks", isDirectory: true)
        let batchDir = withBakRoot.appendingPathComponent("Batch", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)

        let photo = withBakRoot.appendingPathComponent("recover.png")
        let rgbBytes: [UInt8] = [255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255]
        let cgImage = CGImage(
            width: 2, height: 2, bitsPerComponent: 8, bitsPerPixel: 24, bytesPerRow: 6,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(rgbBytes) as CFData)!, decode: nil,
            shouldInterpolate: false, intent: .defaultIntent
        )!
        let dest = CGImageDestinationCreateWithURL(photo as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, cgImage, nil)
        try check(CGImageDestinationFinalize(dest), "failed to write test PNG fixture")

        var expectedDate = ""
        do {
            let store = try MacEditPersistence(directory: editsDir)
            var s = Adjustments(); s.exposure = 0.75
            try store.save(photo, state: MacPhotoEditState(settings: s, filmID: ""))
            let events = RecordedEvents()
            store.startDailyBackup { res, ranOnMain in
                events.recordExecution(res, ranOnMain: ranOnMain)
            }
            store.waitForPendingBackup()
            let res = events.snapshot().2
            try check(res?.edits.status == "created", "precondition backup should be created")
            expectedDate = res?.edits.date ?? ""
            try check(!expectedDate.isEmpty, "backup date should be non-empty")
        }

        // 破坏 edits.db，并先用独立连接触发恢复（不取提示），验证提示持久在库里。
        try Data("CORRUPT_MAC_DB".utf8).write(to: editsDir.appendingPathComponent("edits.db"))
        try? FileManager.default.removeItem(at: editsDir.appendingPathComponent("edits.db-wal"))
        try? FileManager.default.removeItem(at: editsDir.appendingPathComponent("edits.db-shm"))
        do {
            let backgroundStore = try MacEditPersistence(directory: editsDir)
            try check((try backgroundStore.state(for: photo))?.settings.exposure == 0.75,
                      "background handle should recover edit from backup")
        }

        let recoveredModel = EditorModel(
            lookDirectory: looksDir,
            editDirectory: editsDir,
            batchDirectory: batchDir,
            presetDirectory: presetsDir
        )
        recoveredModel.editStore?.waitForPendingBackup()
        let expectedMsg = L10n.format(
            "编辑库损坏，已用 %@ 的备份恢复。这之后的调整可能丢失；损坏的文件保留在同一文件夹。",
            expectedDate
        )
        try check(recoveredModel.error == nil,
                  "recovery notice must not reuse self.error, got: \(recoveredModel.error ?? "nil")")
        try check(recoveredModel.storeRecoveryNotice == expectedMsg,
                  "EditorModel should display dedicated recovery notice even with no photo open, got: \(recoveredModel.storeRecoveryNotice ?? "nil")")

        // 打开照片后（模拟带图启动或选片页打开首张图），恢复提示必须仍在、不被 error=nil 抹掉。
        recoveredModel.open(photo)
        try check(recoveredModel.storeRecoveryNotice == expectedMsg,
                  "opening a photo must not clear pending storeRecoveryNotice")

        // 关掉提示后不再出现；再次打开模型也不会再弹出。
        recoveredModel.dismissStoreRecoveryNotice()
        try check(recoveredModel.storeRecoveryNotice == nil,
                  "dismissing storeRecoveryNotice should clear it")
        try check(recoveredModel.editStore?.takeRecoveryNotice() == nil,
                  "recovery notice must be one-shot")
        let reopenedModel = EditorModel(
            lookDirectory: looksDir,
            editDirectory: editsDir,
            batchDirectory: batchDir,
            presetDirectory: presetsDir
        )
        reopenedModel.editStore?.waitForPendingBackup()
        try check(reopenedModel.storeRecoveryNotice == nil,
                  "dismissed recovery notice must not reappear on next open")

        // 2. 缺失 edits.db 但有完好备份：自动从备份恢复，提示使用“没有找到编辑库”文案且后台异步取提示不占主线程。
        let missingRoot = root.appendingPathComponent("mac-recover-missing-db", isDirectory: true)
        let missingEdits = missingRoot.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: missingEdits, withIntermediateDirectories: true)
        var missingBakDate = ""
        do {
            let store = try MacEditPersistence(directory: missingEdits)
            var s = Adjustments(); s.exposure = 0.65
            try store.save(photo, state: MacPhotoEditState(settings: s, filmID: ""))
            let events = RecordedEvents()
            store.startDailyBackup { res, ranOnMain in
                events.recordExecution(res, ranOnMain: ranOnMain)
            }
            store.waitForPendingBackup()
            missingBakDate = events.snapshot().2?.edits.date ?? ""
            try check(!missingBakDate.isEmpty, "missing-db test backup date should be non-empty")
        }
        try FileManager.default.removeItem(at: missingEdits.appendingPathComponent("edits.db"))
        try? FileManager.default.removeItem(at: missingEdits.appendingPathComponent("edits.db-wal"))
        try? FileManager.default.removeItem(at: missingEdits.appendingPathComponent("edits.db-shm"))

        let missingModel = EditorModel(
            lookDirectory: missingRoot.appendingPathComponent("Looks"),
            editDirectory: missingEdits,
            batchDirectory: missingRoot.appendingPathComponent("Batch"),
            presetDirectory: missingRoot.appendingPathComponent("Presets")
        )
        missingModel.editStore?.waitForPendingBackup()
        let expectedMissingMsg = L10n.format(
            "没有找到编辑库，已用 %@ 的备份恢复。这之后的调整可能丢失。",
            missingBakDate
        )
        try check(missingModel.error == nil, "missing-db recovery must not reuse self.error")
        try check(missingModel.storeRecoveryNotice == expectedMissingMsg,
                  "missing-db notice mismatch, got: \(missingModel.storeRecoveryNotice ?? "nil")")
        missingModel.open(photo)
        try check(missingModel.file == photo, "model.open(photo) should bind photo")
        try check(missingModel.storeRecoveryNotice == expectedMissingMsg,
                  "missing-db notice must survive model.open(photo)")
        missingModel.dismissStoreRecoveryNotice()

        // 验证 takeRecoveryNoticeAsync 在后台线程取提示（不阻塞主线程）。
        let asyncSem = DispatchSemaphore(value: 0)
        var asyncRanOnMain = true
        missingModel.editStore?.takeRecoveryNoticeAsync { _, ranOnMain in
            asyncRanOnMain = ranOnMain
            asyncSem.signal()
        }
        try check(asyncSem.wait(timeout: .now() + 5) == .success, "takeRecoveryNoticeAsync timed out")
        try check(!asyncRanOnMain, "takeRecoveryNoticeAsync must execute off main thread")

        // 3. 无可用备份：独立提示显示“没有可用的备份”，不写进 error，打开照片后仍在，关闭后消失。
        let noBakRoot = root.appendingPathComponent("mac-recover-no-bak", isDirectory: true)
        let noBakEdits = noBakRoot.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: noBakEdits, withIntermediateDirectories: true)
        try Data("CORRUPT_NO_BACKUP".utf8).write(to: noBakEdits.appendingPathComponent("edits.db"))

        let emptyModel = EditorModel(
            lookDirectory: noBakRoot.appendingPathComponent("Looks"),
            editDirectory: noBakEdits,
            batchDirectory: noBakRoot.appendingPathComponent("Batch"),
            presetDirectory: noBakRoot.appendingPathComponent("Presets")
        )
        emptyModel.editStore?.waitForPendingBackup()
        let expectedNoBakMsg = L10n.text("编辑库损坏，也没有可用的备份，已新建一个空库；损坏的文件保留在同一文件夹。")
        try check(emptyModel.error == nil, "no-backup recovery notice must not write to self.error")
        try check(emptyModel.storeRecoveryNotice == expectedNoBakMsg,
                  "EditorModel should display no-backup notice, got: \(emptyModel.storeRecoveryNotice ?? "nil")")
        emptyModel.open(photo)
        try check(emptyModel.storeRecoveryNotice == expectedNoBakMsg,
                  "no-backup recovery notice must survive model.open(photo)")
        emptyModel.dismissStoreRecoveryNotice()
        try check(emptyModel.storeRecoveryNotice == nil,
                  "dismissing no-backup notice should clear it")
    }
}
