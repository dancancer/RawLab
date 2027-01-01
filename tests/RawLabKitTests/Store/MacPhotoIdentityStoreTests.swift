import Foundation
import XCTest
@testable import RawLabKit

final class MacPhotoIdentityStoreTests: XCTestCase {
    private var temporaryRoot: URL!

    override func setUpWithError() throws {
        temporaryRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabKitPhotoIdentity-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: temporaryRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        EditStoreBackfillCoordinator.shared.stop()
        EditStoreBackfillCoordinator.shared.drainCurrentStep()
        if let temporaryRoot {
            MacEditPersistence.setSessionContentChangedDecision(nil, forDirectory: temporaryRoot.appendingPathComponent("Edits"))
            try? FileManager.default.removeItem(at: temporaryRoot)
        }
    }

    private final class MockPhotoIdentityCoreStore: CoreEditStoreInstance, @unchecked Sendable {
        let lock = NSLock()
        var notifySeq: UInt64 = 1
        var records: [String: CoreEditStoreEntry] = [:]
        var resolveHandler: ((String, String?, Bool) throws -> CoreEditResolveResult?)?
        var decisionHandler: ((String, String?, String?, Bool) throws -> CoreEditResolveResult?)?
        var backfillHandler: ((UInt32, (() -> Bool)?) throws -> CoreEditBackfillStepResult?)?
        var backfillCallCount = 0
        var backfillCalledOnMain = false
        var lastAllowCloudDownload: Bool?

        func notifySequence() throws -> UInt64 {
            lock.lock(); defer { lock.unlock() }; return notifySeq
        }

        func getEdit(photoKey: String, includeTombstone: Bool) throws -> CoreEditStoreEntry? {
            lock.lock(); defer { lock.unlock() }; return records[photoKey]
        }

        func upsertEdit(photoKey: String, recordJSON: String) throws {
            lock.lock(); defer { lock.unlock() }; notifySeq += 1
        }

        func deleteEdit(photoKey: String, writeTombstone: Bool, clearMigration: Bool) throws {
            lock.lock(); defer { lock.unlock() }; records.removeValue(forKey: photoKey); notifySeq += 1
        }

        func listEdits() throws -> CoreEditStoreList {
            lock.lock(); defer { lock.unlock() }; return CoreEditStoreList(keys: Array(records.keys), deleted: [], unusable: [])
        }

        func exportSnapshot() throws -> Data { Data("{}".utf8) }
        func getMigration(photoKey: String) throws -> Data? { nil }
        func upsertMigration(photoKey: String, migrationJSON: String) throws {}
        func listSnapshots(photoKey: String, rendition: String) throws -> CoreEditSnapshotList {
            CoreEditSnapshotList(photoKey: photoKey, rendition: rendition, snapshots: [], quarantined: [])
        }
        func createSnapshot(requestJSON: String) throws -> CoreEditSnapshotRecord {
            throw CoreBackendError(status: 3, message: "unsupported")
        }
        func getSnapshot(snapshotID: String) throws -> CoreEditSnapshotRecord? { nil }
        func renameSnapshot(snapshotID: String, newName: String) throws -> CoreEditSnapshotRecord {
            throw CoreBackendError(status: 3, message: "unsupported")
        }
        func deleteSnapshot(snapshotID: String) throws -> Bool { false }

        func resolveEdit(photoKey: String, currentIdentityJSON: String?, allowCloudDownload: Bool) throws -> CoreEditResolveResult? {
            lock.lock()
            lastAllowCloudDownload = allowCloudDownload
            let handler = resolveHandler
            lock.unlock()
            return try handler?(photoKey, currentIdentityJSON, allowCloudDownload)
        }

        func resolveEditDecision(photoKey: String, currentIdentityJSON: String?, currentFingerprint: String?, adoptPrevious: Bool) throws -> CoreEditResolveResult? {
            lock.lock()
            let handler = decisionHandler
            lock.unlock()
            return try handler?(photoKey, currentIdentityJSON, currentFingerprint, adoptPrevious)
        }

        func backfillStep(maxItems: UInt32, shouldCancel: (() -> Bool)?) throws -> CoreEditBackfillStepResult? {
            lock.lock()
            backfillCallCount += 1
            if Thread.isMainThread { backfillCalledOnMain = true }
            let handler = backfillHandler
            lock.unlock()
            return try handler?(maxItems, shouldCancel)
        }
    }

    private final class MockEditStoreFactory: CoreEditStoreFactory, @unchecked Sendable {
        let store: MockPhotoIdentityCoreStore
        var openCount = 0
        init(_ store: MockPhotoIdentityCoreStore) { self.store = store }
        func open(directory: URL, isMac: Bool) throws -> CoreEditStoreInstance? {
            openCount += 1
            return store
        }
    }

    func testOriginalFileIdentityMatchesSameFileToleranceAndFileNumberRules() throws {
        let baseDate = Date(timeIntervalSinceReferenceDate: 820_000_000.123456)
        let a = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: baseDate, fileNumber: 12345)
        // 500 纳秒舍入差应视为同一文件
        let roundingDiff = OriginalFileIdentity(
            path: "/tmp/a.dng",
            size: 4096,
            modified: Date(timeIntervalSinceReferenceDate: baseDate.timeIntervalSinceReferenceDate + 500e-9),
            fileNumber: 12345
        )
        XCTAssertTrue(a.matchesSameFile(as: roundingDiff))

        // CLI 写入的记录 fileNumber 为 0 时，只比路径、大小与 1 微秒时间差
        let cliRecord = OriginalFileIdentity(
            path: "/tmp/a.dng",
            size: 4096,
            modified: Date(timeIntervalSinceReferenceDate: baseDate.timeIntervalSinceReferenceDate - 300e-9),
            fileNumber: 0
        )
        XCTAssertTrue(cliRecord.matchesSameFile(as: a))
        XCTAssertTrue(a.matchesSameFile(as: cliRecord))

        // 超过 1 微秒差视为不同
        let older = OriginalFileIdentity(
            path: "/tmp/a.dng",
            size: 4096,
            modified: Date(timeIntervalSinceReferenceDate: baseDate.timeIntervalSinceReferenceDate + 5e-6),
            fileNumber: 12345
        )
        XCTAssertFalse(a.matchesSameFile(as: older))

        // 双方都有非零文件号且不同，视为不同
        let diffInode = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: baseDate, fileNumber: 99999)
        XCTAssertFalse(a.matchesSameFile(as: diffInode))

        // 大小不同视为不同
        let diffSize = OriginalFileIdentity(path: "/tmp/a.dng", size: 4097, modified: baseDate, fileNumber: 12345)
        XCTAssertFalse(a.matchesSameFile(as: diffSize))

        // 极端/离谱时间值绝不能溢出崩溃
        let distantPast = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: .distantPast, fileNumber: 12345)
        let distantFuture = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: .distantFuture, fileNumber: 12345)
        let hugeEpoch = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: Date(timeIntervalSinceReferenceDate: 1e20), fileNumber: 12345)
        let hugeNegEpoch = OriginalFileIdentity(path: "/tmp/a.dng", size: 4096, modified: Date(timeIntervalSinceReferenceDate: -1e20), fileNumber: 12345)
        XCTAssertFalse(a.matchesSameFile(as: distantPast))
        XCTAssertFalse(a.matchesSameFile(as: distantFuture))
        XCTAssertFalse(a.matchesSameFile(as: hugeEpoch))
        XCTAssertFalse(a.matchesSameFile(as: hugeNegEpoch))
        XCTAssertTrue(distantPast.matchesSameFile(as: distantPast))
        XCTAssertTrue(hugeEpoch.matchesSameFile(as: hugeEpoch))
    }

    func testBackfillUsesSingleHandlePausesOnExportStopsOnDoneAndError() throws {
        let prevFactory = RawLabCoreBackends.editStore
        defer { RawLabCoreBackends.editStore = prevFactory }

        let mockStore = MockPhotoIdentityCoreStore()
        let factory = MockEditStoreFactory(mockStore)
        RawLabCoreBackends.editStore = factory

        let editsDir = temporaryRoot.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)

        let diagLock = NSLock()
        var diagnostics: [String] = []
        let persistence = try MacEditPersistence(directory: editsDir, onDiagnostic: { msg in
            diagLock.lock(); diagnostics.append(msg); diagLock.unlock()
        })
        XCTAssertEqual(factory.openCount, 1)

        let firstStepStarted = DispatchSemaphore(value: 0)
        let allowFirstStepFinish = DispatchSemaphore(value: 0)
        let firstStepEnded = DispatchSemaphore(value: 0)
        let secondStepDone = DispatchSemaphore(value: 0)
        let finishedSem = DispatchSemaphore(value: 0)
        let stepLock = NSLock()
        var stepNum = 0
        var sawCancelWhilePaused = false
        var finishedWithError: Bool?

        mockStore.backfillHandler = { maxItems, shouldCancel in
            XCTAssertEqual(maxItems, 16)
            stepLock.lock()
            stepNum += 1
            let current = stepNum
            stepLock.unlock()
            if current == 1 {
                firstStepStarted.signal()
                _ = allowFirstStepFinish.wait(timeout: .now() + 5)
                defer { firstStepEnded.signal() }
                if shouldCancel?() == true {
                    stepLock.lock(); sawCancelWhilePaused = true; stepLock.unlock()
                    throw CoreBackendError(status: 7, reason: "cancelled", message: "cancelled")
                }
                return CoreEditBackfillStepResult(processed: 16, updated: 16, skippedMissing: 0, skippedCloudOnly: 0, remainingEstimate: 8, doneForSession: false)
            }
            secondStepDone.signal()
            return CoreEditBackfillStepResult(processed: 8, updated: 8, skippedMissing: 0, skippedCloudOnly: 0, remainingEstimate: 0, doneForSession: true)
        }

        persistence.startPhotoIdentityBackfill(
            initialDelay: 0.01,
            stepInterval: 0.01,
            maxItemsPerStep: 16,
            onFinished: { err in
                finishedWithError = err
                finishedSem.signal()
            }
        )

        XCTAssertEqual(firstStepStarted.wait(timeout: .now() + 5), .success)
        // 模拟导出开始：触发暂停并中断当前步骤，但不记错误也不终止会话。
        persistence.setPhotoIdentityBackfillPaused(true)
        allowFirstStepFinish.signal()
        XCTAssertEqual(firstStepEnded.wait(timeout: .now() + 5), .success)
        // 再等几个步长，确认暂停期间不会自己开始下一步。
        Thread.sleep(forTimeInterval: 0.05)

        stepLock.lock()
        let pausedCancelled = sawCancelWhilePaused
        stepLock.unlock()
        XCTAssertTrue(pausedCancelled)
        XCTAssertEqual(mockStore.backfillCallCount, 1, "backfill must remain paused while exporting")
        XCTAssertTrue(persistence.isPhotoIdentityBackfillActive)

        // 模拟导出结束：恢复并跑完剩余步骤直到 doneForSession。
        persistence.setPhotoIdentityBackfillPaused(false)
        XCTAssertEqual(secondStepDone.wait(timeout: .now() + 5), .success)
        XCTAssertEqual(finishedSem.wait(timeout: .now() + 5), .success)
        XCTAssertEqual(finishedWithError, false)
        XCTAssertFalse(persistence.isPhotoIdentityBackfillActive)
        XCTAssertFalse(mockStore.backfillCalledOnMain)
        XCTAssertEqual(factory.openCount, 1, "backfill must reuse the single store handle")
        diagLock.lock()
        XCTAssertTrue(diagnostics.isEmpty, "pause cancellation must not record diagnostic errors")
        diagLock.unlock()

        // 验证出错时记一次诊断就停、不重试，且后续新保存也不再重启。
        let errorFinished = DispatchSemaphore(value: 0)
        var errorCalls = 0
        mockStore.backfillHandler = { _, _ in
            errorCalls += 1
            throw CoreBackendError(status: 4, reason: "store", message: "simulated disk error")
        }
        persistence.startPhotoIdentityBackfill(
            initialDelay: 0.01,
            stepInterval: 0.01,
            writeDebounceDelay: 0.02,
            maxItemsPerStep: 16,
            onFinished: { err in
                finishedWithError = err
                errorFinished.signal()
            }
        )
        XCTAssertEqual(errorFinished.wait(timeout: .now() + 5), .success)
        let photoAfterErr = temporaryRoot.appendingPathComponent("after-err.png")
        try Data("after-err".utf8).write(to: photoAfterErr)
        var adjAfterErr = Adjustments(); adjAfterErr.exposure = 0.2
        try persistence.save(photoAfterErr, state: MacPhotoEditState(settings: adjAfterErr, filmID: ""))
        Thread.sleep(forTimeInterval: 0.08)
        XCTAssertEqual(errorCalls, 1, "backfill must stop permanently on error and not restart after later saves")
        XCTAssertEqual(finishedWithError, true)
        XCTAssertFalse(persistence.isPhotoIdentityBackfillActive)
        diagLock.lock()
        XCTAssertEqual(diagnostics.count, 1)
        diagLock.unlock()
    }

    func testBackfillWakesUpAfterSaveWithDebounceUsingSameHandle() throws {
        let prevFactory = RawLabCoreBackends.editStore
        defer { RawLabCoreBackends.editStore = prevFactory }

        let mockStore = MockPhotoIdentityCoreStore()
        let factory = MockEditStoreFactory(mockStore)
        RawLabCoreBackends.editStore = factory

        let editsDir = temporaryRoot.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)
        let photo = temporaryRoot.appendingPathComponent("debounce.png")
        try Data("debounce-bytes".utf8).write(to: photo)

        let persistence = try MacEditPersistence(directory: editsDir)
        let passSem = DispatchSemaphore(value: 0)
        mockStore.backfillHandler = { _, _ in
            CoreEditBackfillStepResult(processed: 0, updated: 0, skippedMissing: 0, skippedCloudOnly: 0, remainingEstimate: 0, doneForSession: true)
        }
        persistence.startPhotoIdentityBackfill(
            initialDelay: 0.01,
            stepInterval: 0.01,
            writeDebounceDelay: 0.05,
            maxItemsPerStep: 16,
            onFinished: { _ in passSem.signal() }
        )
        // 等启动后第一轮跑完进入空闲。
        XCTAssertEqual(passSem.wait(timeout: .now() + 5), .success)
        XCTAssertEqual(mockStore.backfillCallCount, 1)
        XCTAssertFalse(persistence.isPhotoIdentityBackfillActive)

        // 连续两次写库：防抖合并为 1 轮，复用同一个句柄。
        var a1 = Adjustments(); a1.exposure = 0.3
        try persistence.save(photo, state: MacPhotoEditState(settings: a1, filmID: ""))
        Thread.sleep(forTimeInterval: 0.01)
        var a2 = Adjustments(); a2.exposure = 0.6
        try persistence.save(photo, state: MacPhotoEditState(settings: a2, filmID: ""))

        XCTAssertEqual(passSem.wait(timeout: .now() + 5), .success)
        Thread.sleep(forTimeInterval: 0.08)
        XCTAssertEqual(mockStore.backfillCallCount, 2, "rapid consecutive saves should debounce into one backfill pass")
        XCTAssertEqual(factory.openCount, 1, "write-triggered backfill must reuse the same handle")
        XCTAssertFalse(mockStore.backfillCalledOnMain)
    }

    func testSessionContentChangedDecisionAppliesAcrossStoreInstancesAndRespectsAllowCloudDownload() throws {
        let prevFactory = RawLabCoreBackends.editStore
        defer { RawLabCoreBackends.editStore = prevFactory }

        let mockStore = MockPhotoIdentityCoreStore()
        let factory = MockEditStoreFactory(mockStore)
        RawLabCoreBackends.editStore = factory

        let editsDir = temporaryRoot.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)
        let photo = temporaryRoot.appendingPathComponent("p.png")
        try Data("sample".utf8).write(to: photo)

        var state = Adjustments()
        state.exposure = 0.75
        let id = try OriginalFileIdentity(photo)
        let enc = EditRecordCodec.encoder(legacyV1: false)
        let idData = try enc.encode(id)
        let stateData = try enc.encode(MacPhotoEditState(settings: state, filmID: ""))
        let entry = CoreEditStoreEntry(
            photoKey: id.path, platformKind: "macos",
            identityJSON: idData, stateJSON: stateData, unknownSlicesJSON: Data("{}".utf8),
            rawUnusableBlob: "", isUnusable: false, deletedTombstone: false, updatedAtMs: 100
        )

        var decisionCalls = 0
        mockStore.resolveHandler = { _, _, _ in
            CoreEditResolveResult(resolution: .needsDecision, found: false, currentFingerprint: "0123456789abcdef0123456789abcdef")
        }
        mockStore.decisionHandler = { _, _, fp, adopt in
            decisionCalls += 1
            XCTAssertEqual(fp, "0123456789abcdef0123456789abcdef")
            XCTAssertTrue(adopt)
            return CoreEditResolveResult(resolution: .relinked, found: true, record: entry, currentFingerprint: fp ?? "")
        }

        let storeA = try MacEditPersistence(directory: editsDir)
        // 默认 allowCloudDownload == false，未记决定时返回 nil
        XCTAssertNil(try storeA.readState(for: photo).state)
        XCTAssertEqual(mockStore.lastAllowCloudDownload, false)

        // 传入 allowCloudDownload: true 时直透核心
        _ = try storeA.readState(for: photo, allowCloudDownload: true)
        XCTAssertEqual(mockStore.lastAllowCloudDownload, true)

        // 勾选记住决定后，另一个实例（模拟缩略图/导出）自动照办
        storeA.setSessionContentChangedDecision(true)
        let storeB = try MacEditPersistence(directory: editsDir)
        let autoAdopted = try storeB.readState(for: photo)
        XCTAssertEqual(autoAdopted.state?.settings.exposure, 0.75)
        XCTAssertEqual(decisionCalls, 1)
    }
}
