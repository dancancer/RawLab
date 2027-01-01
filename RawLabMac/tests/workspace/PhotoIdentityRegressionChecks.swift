import AppKit
import Foundation
import RawLabKit
import RawLabNative
import SwiftUI

// 任务单 218b 回归测试：保存后自动补算指纹、重开对齐账本、云盘下载中旧图改动不丢/失败可续编、弹窗中止返回值与真实 AdjustmentTransferView 同步路径。
@MainActor
enum PhotoIdentityRegressionChecks {
    private static func check(_ condition: Bool, _ message: String) throws {
        try PhotoIdentityChecks.check(condition, message)
    }

    private static func waitUntil(timeout: TimeInterval = 10, _ condition: () -> Bool) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while !condition() && Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        return condition()
    }

    private static func makeAutoBackfillModel(base: URL) -> EditorModel {
        EditorModel(
            lookDirectory: base.appendingPathComponent("Looks", isDirectory: true),
            editDirectory: base.appendingPathComponent("Edits", isDirectory: true),
            batchDirectory: base.appendingPathComponent("Batch", isDirectory: true),
            presetDirectory: base.appendingPathComponent("Presets", isDirectory: true),
            backfillInitialDelay: 0.02,
            backfillWriteDebounceDelay: 0.05
        )
    }

    private static func waitForAutoBackfillIdle(_ store: MacEditPersistence, settle: TimeInterval = 0.25) throws {
        // 先等防抖窗口走完，再等活跃批次跑完。
        let start = Date().addingTimeInterval(settle)
        while Date() < start {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        try check(waitUntil(timeout: 10) { !store.isPhotoIdentityBackfillActive },
                  "automatic backfill did not reach idle within timeout")
        MacEditPersistence.drainPhotoIdentityBackfillCurrentStep()
    }

    static func run(root: URL) throws {
        RawLabNativeBootstrap.registerAll()
        try testAutomaticBackfillAfterSaveSnapshotCopyAndSync(root: root)
        try testReopenAlignsLedgerWithoutBreakingUndo(root: root)
        try testCloudDownloadPreservesOldPhotoEditsAndFailureKeepsEditing(root: root)
        try testAlertAbortResponseAndRealAdjustmentTransferViewSyncPath(root: root)
        print("PASS: Mac photo identity 218b regression checks (auto-backfill, ledger align, cloud safety, sync view)")
    }

    // 1. 不手工调用补算：启动首轮跑完后，再编辑保存/建快照/复制/同步，依赖写后 2 秒防抖自动补算再改文件名。
    private static func testAutomaticBackfillAfterSaveSnapshotCopyAndSync(root: URL) throws {
        let base = root.appendingPathComponent("id-218b-autobackfill", isDirectory: true)
        let photoA = base.appendingPathComponent("auto-edit-orig.png")
        let photoSnapOnly = base.appendingPathComponent("snap-only-orig.png")
        let syncSrc = base.appendingPathComponent("sync-source.png")
        let syncDst = base.appendingPathComponent("sync-unopened-dst.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: photoA, seed: 121)
        try PhotoIdentityChecks.writeSyntheticPNG(to: photoSnapOnly, seed: 122)
        try PhotoIdentityChecks.writeSyntheticPNG(to: syncSrc, seed: 123)
        try PhotoIdentityChecks.writeSyntheticPNG(to: syncDst, seed: 124)

        do {
            let editor = makeAutoBackfillModel(base: base)
            guard let store = editor.editStore else {
                throw NSError(domain: "PhotoIdentityRegressionChecks", code: 2, userInfo: [NSLocalizedDescriptionKey: "missing editStore"])
            }
            // 等启动首轮补算自然跑完进入空闲，确保后续完全靠写库唤醒。
            try waitForAutoBackfillIdle(store, settle: 0.12)

            // 1a. 打开 -> 调整 -> 保存 + 建命名快照
            editor.open(photoA)
            editor.settings.exposure = 0.85
            try check(editor.saveEdits(), "auto-backfill initial edit save should succeed")
            try check(editor.createEditSnapshot(name: "Auto Backfill Snap") != nil, "creating snapshot should succeed")

            // 1c. 只建快照、没有调整的照片
            editor.open(photoSnapOnly)
            try check(editor.committedEdit?.state == nil, "snap-only photo should start unmodified")
            try check(editor.createEditSnapshot(name: "Only Snapshot") != nil, "snapshot-only photo should save snapshot")

            // 1d. 同步到一张从未打开过的照片
            editor.open(syncSrc)
            editor.settings.exposure = 1.15
            try check(editor.saveEdits(), "sync source save should succeed")
            let payload = try editor.copyAdjustments(scope: .custom([.exposure]))
            let prepared = try editor.prepareAdjustmentPaste(payload: payload, targets: [syncDst], action: .synchronize)
            editor.applyAdjustmentPaste(prepared)
            try check(editor.adjustmentOutcomes.first?.status == .applied, "sync to unopened photo should apply")

            // 不手工调补算，只等写后防抖自己跑完。
            try waitForAutoBackfillIdle(store, settle: 0.28)
        }

        // 1a 改文件名 + 1b 复制副本
        let photoARenamed = base.appendingPathComponent("auto-edit-completely-new-name.png")
        let photoACopy = base.appendingPathComponent("auto-edit-copied-variant.png")
        try FileManager.default.moveItem(at: photoA, to: photoARenamed)
        try FileManager.default.copyItem(at: photoARenamed, to: photoACopy)
        // 1c 只建快照照片改文件名
        let photoSnapRenamed = base.appendingPathComponent("snap-only-renamed.png")
        try FileManager.default.moveItem(at: photoSnapOnly, to: photoSnapRenamed)
        // 1d 同步目标改文件名
        let syncDstRenamed = base.appendingPathComponent("sync-dst-renamed.png")
        try FileManager.default.moveItem(at: syncDst, to: syncDstRenamed)

        // 换全新的 EditorModel（相当于退出重开应用）验证四条路径全部自动认出。
        do {
            let reopened = PhotoIdentityChecks.makeModel(base: base)

            reopened.open(photoARenamed)
            try check(abs(reopened.settings.exposure - 0.85) < 1e-6,
                      "renamed photo after automatic post-save backfill must keep exposure 0.85, got \(reopened.settings.exposure)")
            try check(reopened.editSnapshots.contains(where: { $0.name == "Auto Backfill Snap" }),
                      "renamed photo after automatic post-save backfill must keep named snapshot")

            reopened.open(photoACopy)
            try check(abs(reopened.settings.exposure - 0.85) < 1e-6,
                      "copied photo after automatic post-save backfill must inherit exposure 0.85, got \(reopened.settings.exposure)")
            try check(reopened.editSnapshots.contains(where: { $0.name == "Auto Backfill Snap" }),
                      "copied photo after automatic post-save backfill must inherit named snapshot")

            reopened.open(photoSnapRenamed)
            try check(reopened.committedEdit?.state == nil, "snapshot-only photo should stay unmodified")
            try check(reopened.editSnapshots.contains(where: { $0.name == "Only Snapshot" }),
                      "renamed snapshot-only photo must preserve named snapshot after auto backfill")

            reopened.open(syncDstRenamed)
            try check(abs(reopened.settings.exposure - 1.15) < 1e-6,
                      "renamed photo after sync must keep synchronized exposure 1.15, got \(reopened.settings.exposure)")
        }
    }

    // 2. 同一次运行内重开照片对齐账本：外部改动后能拉回旧值保存、继续改再撤销回到外部值、无外部改动保留原撤销栈。
    private static func testReopenAlignsLedgerWithoutBreakingUndo(root: URL) throws {
        let base = root.appendingPathComponent("id-218b-ledger", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let photoA = base.appendingPathComponent("ledger-a.png")
        let photoB = base.appendingPathComponent("ledger-b.png")
        let photoC = base.appendingPathComponent("ledger-c.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: photoA, seed: 131)
        try PhotoIdentityChecks.writeSyntheticPNG(to: photoB, seed: 132)
        try PhotoIdentityChecks.writeSyntheticPNG(to: photoC, seed: 133)

        let editor = PhotoIdentityChecks.makeModel(base: base)

        // 2a. 甲 +0.5 -> 看乙 -> 外部把甲改成 +1.2 -> 重开甲 -> 拉回 +0.5 保存：库里必须是 +0.5。
        editor.open(photoA)
        editor.settings.exposure = 0.5
        try check(editor.saveEdits(), "initial +0.5 save on A should succeed")
        editor.open(photoB)

        do {
            let ext = try MacEditPersistence(directory: editsDir)
            var extAdj = Adjustments(); extAdj.exposure = 1.2
            try ext.save(photoA, state: MacPhotoEditState(settings: extAdj, filmID: ""))
        }

        editor.open(photoA)
        try check(abs(editor.settings.exposure - 1.2) < 1e-6, "reopening A must display external +1.2")
        editor.settings.exposure = 0.5
        try check(editor.saveEditsAsync(), "async save pulling A back to +0.5 should succeed")
        try check(editor.editStore?.flushPendingCommits() == true, "flush after pulling back to +0.5 should succeed")
        let diskAfterPullBack = try MacEditPersistence(directory: editsDir).readState(for: photoA)
        try check(abs((diskAfterPullBack.state?.settings.exposure ?? 0) - 0.5) < 1e-6,
                  "disk must persist +0.5 after pulling back from external +1.2, got \(diskAfterPullBack.state?.settings.exposure ?? -99)")

        // 2b. 看乙 -> 外部再改成 +1.2 -> 重开甲 -> 改成 +2.0 保存 -> 撤销：应回到 +1.2，不能抹掉 +1.2 退回 +0.5。
        editor.open(photoB)
        do {
            let ext = try MacEditPersistence(directory: editsDir)
            var extAdj = Adjustments(); extAdj.exposure = 1.2
            try ext.save(photoA, state: MacPhotoEditState(settings: extAdj, filmID: ""))
        }
        editor.open(photoA)
        try check(abs(editor.settings.exposure - 1.2) < 1e-6, "second reopen of A must show +1.2")
        editor.settings.exposure = 2.0
        try check(editor.saveEdits(), "saving +2.0 on A should succeed")
        editor.undoAdjustment()
        try check(abs(editor.settings.exposure - 1.2) < 1e-6,
                  "undo after editing +1.2 -> +2.0 must return to +1.2, got \(editor.settings.exposure)")
        let diskAfterUndo = try MacEditPersistence(directory: editsDir).readState(for: photoA)
        try check(abs((diskAfterUndo.state?.settings.exposure ?? 0) - 1.2) < 1e-6,
                  "disk after undo must hold +1.2")

        // 2c. 没有外部改动时重开丙：原有撤销栈仍然可用。
        editor.open(photoC)
        editor.settings.exposure = 0.6
        try check(editor.saveEdits(), "saving +0.6 on C should succeed")
        editor.open(photoB)
        editor.open(photoC)
        try check(editor.canUndoAdjustment, "reopening unchanged photo C must preserve undo history")
        editor.undoAdjustment()
        try check(abs(editor.settings.exposure) < 1e-6,
                  "undo on unchanged reopened photo C must revert to 0.0, got \(editor.settings.exposure)")
    }

    // 3. 等云盘照片下载途中改旧照片不丢；下载失败留在旧照片并可继续编辑保存。
    private static func testCloudDownloadPreservesOldPhotoEditsAndFailureKeepsEditing(root: URL) throws {
        let base = root.appendingPathComponent("id-218b-cloud-old", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let oldPhoto = base.appendingPathComponent("old-open.png")
        let cloudPhoto = base.appendingPathComponent("cloud-next.png")
        let cloudFailPhoto = base.appendingPathComponent("cloud-fail.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: oldPhoto, seed: 141)
        try PhotoIdentityChecks.writeSyntheticPNG(to: cloudPhoto, seed: 142)
        try PhotoIdentityChecks.writeSyntheticPNG(to: cloudFailPhoto, seed: 143)

        let editor = PhotoIdentityChecks.makeModel(base: base)
        editor.open(oldPhoto)
        editor.settings.exposure = 0.3
        try check(editor.saveEdits(), "oldPhoto initial save should succeed")

        final class CloudGate: @unchecked Sendable {
            let lock = NSLock()
            var started = DispatchSemaphore(value: 0)
            var release = DispatchSemaphore(value: 0)
            var shouldFail = false
        }
        let gate = CloudGate()
        editor.isCloudOnlyPhoto = { url in
            url.lastPathComponent == "cloud-next.png" || url.lastPathComponent == "cloud-fail.png"
        }
        editor.materializeCloudOnlyPhoto = { _ in
            let (s, r, fail) = gate.lock.withLock { (gate.started, gate.release, gate.shouldFail) }
            s.signal()
            _ = r.wait(timeout: .now() + 5)
            if fail {
                throw NSError(domain: "CloudTest", code: 503, userInfo: [NSLocalizedDescriptionKey: "simulated cloud download failure"])
            }
        }

        // 3a. 下载途中拖滑杆改旧照片（scheduler.interacting == true，未落盘）-> 下载完成后旧照片的 1.45 必须先落盘，再切到云盘新照片。
        editor.open(cloudPhoto)
        try check(editor.importing, "cloud download should set importing=true")
        try check(gate.started.wait(timeout: .now() + 5) == .success, "cloud download should start")
        editor.setInteracting(true)
        editor.settings.exposure = 1.45
        try check(editor.dirty && editor.scheduler.interacting, "dragging slider on old photo during cloud download should keep dirty unsaved state")
        gate.release.signal()
        try check(waitUntil(timeout: 10) { editor.file == cloudPhoto && !editor.importing },
                  "should switch to cloud photo after download finishes")
        let savedOld = try MacEditPersistence(directory: editsDir).readState(for: oldPhoto)
        try check(abs((savedOld.state?.settings.exposure ?? 0) - 1.45) < 1e-6,
                  "edits made to old photo during cloud download must be persisted (1.45), got \(savedOld.state?.settings.exposure ?? -99)")

        // 3b. 切回旧照片，模拟云盘下载失败：必须留在旧照片且能继续修改并保存。
        editor.open(oldPhoto)
        try check(editor.file == oldPhoto, "should reopen oldPhoto")
        gate.lock.withLock {
            gate.started = DispatchSemaphore(value: 0)
            gate.release = DispatchSemaphore(value: 0)
            gate.shouldFail = true
        }
        editor.open(cloudFailPhoto)
        try check(editor.importing, "failing cloud open should enter importing state")
        try check(gate.started.wait(timeout: .now() + 5) == .success, "failing cloud open should start materialize")
        gate.release.signal()
        try check(waitUntil(timeout: 10) { !editor.importing && editor.error != nil },
                  "cloud failure should stop importing and report error")
        try check(editor.file == oldPhoto, "cloud download failure must keep old photo open")
        editor.settings.exposure = 1.85
        try check(editor.saveEdits() && editor.saveError == nil,
                  "old photo must remain editable and saveable after cloud download failure")
        let savedOldAfterFail = try MacEditPersistence(directory: editsDir).readState(for: oldPhoto)
        try check(abs((savedOldAfterFail.state?.settings.exposure ?? 0) - 1.85) < 1e-6,
                  "old photo edit after cloud failure must persist 1.85")
    }

    // 4. 询问框中止返回值 + 真实托管 AdjustmentTransferView(.synchronize) 触发一次批量询问并清除 needsDecision。
    private static func testAlertAbortResponseAndRealAdjustmentTransferViewSyncPath(root: URL) throws {
        try check(EditorModel.parseContentChangedAlertResponse(.alertFirstButtonReturn) == true, "first button must adopt")
        try check(EditorModel.parseContentChangedAlertResponse(.alertSecondButtonReturn) == false, "second button must reject")
        try check(EditorModel.parseContentChangedAlertResponse(.abort) == nil, "aborted alert must return nil")
        try check(EditorModel.parseContentChangedAlertResponse(.cancel) == nil, "cancelled alert must return nil")
        try check(EditorModel.parseContentChangedAlertResponse(.stop) == nil, "stopped alert must return nil")

        _ = NSApplication.shared
        let base = root.appendingPathComponent("id-218b-sync-view", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let src = base.appendingPathComponent("src.png")
        let t1 = base.appendingPathComponent("t1.png")
        let t2 = base.appendingPathComponent("t2.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: src, seed: 151)
        for (url, oldSeed, newSeed, exp) in [(t1, UInt8(152), UInt8(202), 0.5), (t2, UInt8(153), UInt8(203), 0.7)] {
            try PhotoIdentityChecks.writeSyntheticPNG(to: url, seed: oldSeed, width: 32, height: 32)
            let st = try MacEditPersistence(directory: editsDir)
            var a = Adjustments(); a.exposure = exp
            try st.save(url, state: MacPhotoEditState(settings: a, filmID: ""))
            try PhotoIdentityChecks.writeSyntheticPNG(to: url, seed: newSeed, width: 40, height: 40)
            let attrs = try FileManager.default.attributesOfItem(atPath: url.path)
            let mtime = (attrs[.modificationDate] as? Date) ?? Date()
            try FileManager.default.setAttributes([.modificationDate: mtime.addingTimeInterval(120)], ofItemAtPath: url.path)
        }

        let editor = PhotoIdentityChecks.makeModel(base: base)
        editor.open(src)
        editor.settings.exposure = 0.9
        try check(editor.saveEdits(), "sync view source save should succeed")
        let payload = try editor.copyAdjustments(scope: .custom([.exposure]))
        editor.adjustmentSheetPayload = payload
        editor.adjustmentSheetTargets = [t1, t2]
        editor.adjustmentSheetExcludedSource = src.resolvingSymlinksInPath().standardizedFileURL.path
        editor.adjustmentSheetInCollection = true

        var promptCalls = 0
        var promptedCount = 0
        var promptedOnMain = false
        editor.confirmBatchContentChangedDecision = { count, _ in
            promptCalls += 1
            promptedCount = count
            promptedOnMain = Thread.isMainThread
            return false
        }

        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 640, height: 480),
            styleMask: [.borderless],
            backing: .buffered,
            defer: false
        )
        window.isReleasedWhenClosed = false
        let hosting = NSHostingView(rootView: AdjustmentTransferView(model: editor, kind: .synchronize))
        window.contentView = hosting
        hosting.layoutSubtreeIfNeeded()
        defer {
            window.contentView = nil
            window.close()
        }

        let checkStore = try MacEditPersistence(directory: editsDir)
        let settled = waitUntil(timeout: 10) {
            promptCalls > 0 &&
            (try? checkStore.inspectPhotoIdentity(for: t1, allowCloudDownload: true).needsDecision) == false &&
            (try? checkStore.inspectPhotoIdentity(for: t2, allowCloudDownload: true).needsDecision) == false
        }
        try check(settled, "AdjustmentTransferView(.synchronize) must invoke batch content-change prompt and clear needsDecision")
        try check(promptCalls == 1 && promptedCount == 2 && promptedOnMain,
                  "AdjustmentTransferView(.synchronize) must prompt once on main thread with count=2, got calls=\(promptCalls) count=\(promptedCount)")
        let r1 = try checkStore.inspectPhotoIdentity(for: t1, allowCloudDownload: true)
        let r2 = try checkStore.inspectPhotoIdentity(for: t2, allowCloudDownload: true)
        try check(!r1.needsDecision && r1.record.state == nil && !r2.needsDecision && r2.record.state == nil,
                  "both sync targets must have needsDecision=false and cleared state after rejecting")
    }
}
