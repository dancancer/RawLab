import Foundation
import XCTest
@testable import RawLabKit

final class MacAdjustmentTransferSessionTests: XCTestCase {
    private var root: URL!
    private var photoA: URL!
    private var photoB: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        root = FileManager.default.temporaryDirectory.appendingPathComponent("RawLabTransferSession-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        photoA = root.appendingPathComponent("A.raw")
        photoB = root.appendingPathComponent("B.raw")
        try Data("original-A".utf8).write(to: photoA)
        try Data("original-B".utf8).write(to: photoB)
    }

    override func tearDownWithError() throws {
        if let root {
            try? FileManager.default.removeItem(at: root)
        }
        try super.tearDownWithError()
    }

    private func isExpired(_ error: Error?) -> Bool {
        guard let error = error as? AdjustmentCommitError else { return false }
        if case .expired = error { return true }
        return false
    }

    private func state(_ exposure: Double) -> MacPhotoEditState {
        var settings = Adjustments()
        settings.exposure = exposure
        return MacPhotoEditState(settings: settings, filmID: "")
    }

    private func context(_ url: URL) -> MacAdjustmentTransferContext {
        MacAdjustmentTransferContext(identifier: url.path, isRaw: true)
    }

    private func payload(_ exposure: Double) throws -> AdjustmentTransferPayload {
        try MacAdjustmentTransfer.capture(
            scope: .custom([.exposure]),
            snapshot: state(exposure),
            context: MacAdjustmentTransferContext(identifier: "source", isRaw: true)
        )
    }

    private func target(_ url: URL) -> AdjustmentTransferTarget {
        AdjustmentTransferTarget(url: url, defaultState: state(0), context: context(url))
    }

    private func drain(_ queue: DispatchQueue) {
        let drained = DispatchSemaphore(value: 0)
        queue.async { DispatchQueue.main.async { drained.signal() } }
        let deadline = Date().addingTimeInterval(5)
        while drained.wait(timeout: .now()) != .success {
            guard Date() < deadline else {
                XCTFail("Preflight queue did not drain")
                return
            }
            RunLoop.main.run(mode: .default, before: deadline)
        }
    }

    func testAsyncCommitOrderingAndLIFORollback() throws {
        let a = photoA!
        let dir = root.appendingPathComponent("async-lifo-rollback")
        let lock = NSLock()
        var failFromWrite = Int.max
        var writeCount = 0
        var writeOnMain = false
        // Latch one numbered write on ioQueue until the test has asserted the optimistic state.
        let enteredBlocked = DispatchSemaphore(value: 0)
        let releaseBlocked = DispatchSemaphore(value: 0)
        var blockWrite = 1

        let store = try MacEditPersistence(directory: dir, writeData: { data, url in
            let isMain = Thread.isMainThread
            lock.lock()
            writeCount += 1
            let current = writeCount
            if isMain { writeOnMain = true }
            let shouldBlock = current == blockWrite
            let shouldFail = current >= failFromWrite
            lock.unlock()
            if shouldBlock {
                enteredBlocked.signal()
                releaseBlocked.wait()
            }
            if shouldFail {
                throw CocoaError(.fileWriteOutOfSpace)
            }
            try data.write(to: url, options: .atomic)
        })
        let session = AdjustmentTransferSession(store: store)
        let initial = try store.readState(for: a)

        let out1 = session.commitEditAsync(expected: initial, state: state(1))
        let out2 = session.commitEditAsync(expected: out1.saved!, state: state(2))
        XCTAssertTrue(
            out1.status == .applied && out2.status == .applied,
            "Async edit commits return optimistic applied outcomes immediately"
        )
        XCTAssertTrue(
            session.hasPendingCommits && session.transactions.count == 2,
            "Optimistic history transactions and pending commit state update immediately"
        )
        XCTAssertEqual(enteredBlocked.wait(timeout: .now() + 5), .success, "First async write started on ioQueue")
        releaseBlocked.signal()
        XCTAssertTrue(session.flushPendingCommits() && !session.hasPendingCommits, "Flush settles queued commits")
        lock.lock()
        let ranOnMain = writeOnMain
        blockWrite = 3 // hold E3's write until E4 is queued and the optimistic stack is checked
        failFromWrite = 3 // fail E3 (and chained E4)
        lock.unlock()
        XCTAssertFalse(ranOnMain, "Async edit commits write off the main thread")
        XCTAssertEqual(try MacEditPersistence(directory: dir).state(for: a), state(2), "Ordered writes persist latest revision")

        // Enqueue E3 and E4 where E3 fails -> LIFO rollback removes both E4 and E3 back to state(2).
        var callbacks: [(AdjustmentTransferStatus, Double?)] = []
        let out3 = session.commitEditAsync(expected: out2.saved!, state: state(3), completion: { outcome, rolledBack in
            callbacks.append((outcome.status, rolledBack?.state?.settings.exposure))
        })
        let out4 = session.commitEditAsync(expected: out3.saved!, state: state(4), completion: { outcome, rolledBack in
            callbacks.append((outcome.status, rolledBack?.state?.settings.exposure))
        })
        XCTAssertTrue(
            out3.status == .applied && out4.status == .applied && session.transactions.count == 4,
            "In-flight E3/E4 stack optimistically before failure"
        )
        XCTAssertEqual(enteredBlocked.wait(timeout: .now() + 5), .success, "E3 async write started on ioQueue")
        releaseBlocked.signal()
        XCTAssertFalse(session.flushPendingCommits(), "Flush reports failure when queued commits fail")
        XCTAssertTrue(
            session.transactions.count == 2 &&
                session.knownRecord(forPath: initial.identity.path)?.state == state(2) &&
                !session.hasPendingCommits,
            "LIFO rollback restores transactions and knownRecords to state(2)"
        )
        XCTAssertTrue(callbacks.count == 2 && callbacks.allSatisfy { $0.0 == .failed }, "Both failed commits invoke failure callbacks")
        XCTAssertEqual(
            try MacEditPersistence(directory: dir).state(for: a),
            state(2),
            "Disk retains last committed state(2) after LIFO rollback"
        )

        // E3 succeeds, E4 fails -> LIFO rollback pops only E4 back to state(3).
        lock.lock()
        failFromWrite = writeCount + 2 // allow next write (E3), fail following write (E4)
        lock.unlock()
        let out5 = session.commitEditAsync(expected: session.knownRecord(forPath: initial.identity.path)!, state: state(3))
        _ = session.commitEditAsync(expected: out5.saved!, state: state(4))
        XCTAssertFalse(session.flushPendingCommits(), "Flush reports failure when trailing E4 fails")
        XCTAssertTrue(
            session.transactions.count == 3 &&
                session.knownRecord(forPath: initial.identity.path)?.state == state(3),
            "Partial stack failure rolls back only E4 in LIFO order to state(3)"
        )
        XCTAssertEqual(
            try MacEditPersistence(directory: dir).state(for: a),
            state(3),
            "Disk preserves confirmed E3 state(3) after E4 rollback"
        )

        // First async commit failure on a photo with pre-existing persisted state & dormant HDR
        // (knownRecords[path] == nil at start of session) must restore pre-existing state, not nil.
        let preexistingPhoto = root.appendingPathComponent("preexisting-hdr.raw")
        try Data("preexisting".utf8).write(to: preexistingPhoto)
        let preexistingDir = root.appendingPathComponent("preexisting-first-async-fail")
        let setupStore = try MacEditPersistence(directory: preexistingDir)
        var dormantHDR = HDRSettings()
        dormantHDR.mode = .sdr
        dormantHDR.exposure = 0.42
        var preexistingSettings = Adjustments()
        preexistingSettings.exposure = 1.25
        preexistingSettings.hdr = dormantHDR
        let preexistingState = MacPhotoEditState(settings: preexistingSettings, filmID: "")
        try setupStore.save(preexistingPhoto, state: preexistingState)

        let failLock = NSLock()
        var failWrite = true
        let reopenStore = try MacEditPersistence(directory: preexistingDir, writeData: { data, url in
            failLock.lock()
            let shouldFail = failWrite
            failLock.unlock()
            if shouldFail { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        let reopenSession = AdjustmentTransferSession(store: reopenStore)
        let expectedExisting = try reopenStore.readState(for: preexistingPhoto)
        XCTAssertNil(
            reopenSession.knownRecord(forPath: expectedExisting.identity.path),
            "Fresh session starts with nil knownRecords for reopened photo"
        )
        var failedCallbackRecord: MacPhotoEditRecord?
        let firstFailOut = reopenSession.commitEditAsync(
            expected: expectedExisting,
            state: state(2.5),
            completion: { _, rolledBack in
                failedCallbackRecord = rolledBack
            }
        )
        XCTAssertEqual(firstFailOut.status, .applied, "First edit on reopened photo enqueues optimistically")
        XCTAssertFalse(reopenSession.flushPendingCommits(), "Flush reports failure when first write on reopened photo fails")
        XCTAssertTrue(
            failedCallbackRecord?.state == preexistingState &&
                failedCallbackRecord?.state?.settings.exposure == 1.25 &&
                failedCallbackRecord?.state?.settings.hdr == dormantHDR,
            "First-edit failure rollback preserves pre-existing persisted exposure and dormant HDR state"
        )
        XCTAssertEqual(
            reopenSession.knownRecord(forPath: expectedExisting.identity.path)?.state,
            preexistingState,
            "knownRecords restores pre-existing state instead of nil after first-edit failure"
        )
        XCTAssertTrue(reopenSession.transactions.isEmpty, "Failed first edit leaves history transactions empty")

        failLock.lock()
        failWrite = false
        failLock.unlock()
        let nextOut = reopenSession.commitEditAsync(
            expected: failedCallbackRecord!,
            state: state(3.0)
        )
        XCTAssertTrue(nextOut.status == .applied && reopenSession.flushPendingCommits(), "Subsequent edit succeeds after storage recovers")
        let undoneAfterFail = reopenSession.undoPhoto(preexistingPhoto)
        let diskAfterUndo = try reopenStore.state(for: preexistingPhoto)
        XCTAssertTrue(
            undoneAfterFail.first?.status == .applied &&
                undoneAfterFail.first?.saved?.state == preexistingState &&
                diskAfterUndo == preexistingState,
            "Undoing subsequent edit after first-commit failure restores pre-existing 1.25 state, not nil"
        )

        // 1B-i: A1 fails on ioQueue before RunLoop.main drains -> A2 enqueued on main -> no split-brain.
        let dir1Bi = root.appendingPathComponent("session-1bi")
        var attempts1Bi = 0
        let store1Bi = try MacEditPersistence(directory: dir1Bi, writeData: { data, url in
            lock.lock()
            attempts1Bi += 1
            let idx = attempts1Bi
            lock.unlock()
            if idx == 1 { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: url, options: .atomic)
        })
        let session1Bi = AdjustmentTransferSession(store: store1Bi)
        let init1Bi = try store1Bi.readState(for: a)
        let a1Out = session1Bi.commitEditAsync(expected: init1Bi, state: state(1))
        store1Bi.waitForPendingIO()
        _ = session1Bi.commitEditAsync(expected: a1Out.saved!, state: state(2))
        _ = session1Bi.flushPendingCommits()
        let mem1Bi = session1Bi.knownRecord(forPath: init1Bi.identity.path)?.state?.settings.exposure
        let disk1Bi = try MacEditPersistence(directory: dir1Bi).state(for: a)?.settings.exposure
        XCTAssertTrue(
            mem1Bi == 2 && disk1Bi == 2 && session1Bi.transactions.count == 1,
            "1B-i pre-drain async failure followed by new commit keeps memory, disk, and history consistent"
        )

        // 1B-ii: A1 fails + A2 chain-fails while B1 pauses ioQueue -> A3 enqueued before RunLoop.main drains -> no split-brain.
        let dir1Bii = root.appendingPathComponent("session-1bii")
        var attempts1Bii = 0
        let a1Entered1Bii = DispatchSemaphore(value: 0)
        let a1Release1Bii = DispatchSemaphore(value: 0)
        let b1Entered1Bii = DispatchSemaphore(value: 0)
        let b1Release1Bii = DispatchSemaphore(value: 0)
        let store1Bii = try MacEditPersistence(directory: dir1Bii, writeData: { data, url in
            lock.lock()
            attempts1Bii += 1
            let idx = attempts1Bii
            lock.unlock()
            if idx == 1 { a1Entered1Bii.signal(); a1Release1Bii.wait(); throw CocoaError(.fileWriteOutOfSpace) }
            if idx == 2 { b1Entered1Bii.signal(); b1Release1Bii.wait() }
            try data.write(to: url, options: .atomic)
        })
        let session1Bii = AdjustmentTransferSession(store: store1Bii)
        let b1Bii = root.appendingPathComponent("1bii-b.raw")
        try Data("original-B-1bii".utf8).write(to: b1Bii)
        let initA1Bii = try store1Bii.readState(for: a)
        let initB1Bii = try store1Bii.readState(for: b1Bii)
        let b1Out1 = session1Bii.commitEditAsync(expected: initA1Bii, state: state(1))
        XCTAssertEqual(a1Entered1Bii.wait(timeout: .now() + 5), .success, "1B-ii A1 entered ioQueue")
        let b1Out2 = session1Bii.commitEditAsync(expected: b1Out1.saved!, state: state(2))
        _ = session1Bii.commitEditAsync(expected: initB1Bii, state: state(1.5))
        a1Release1Bii.signal()
        XCTAssertEqual(b1Entered1Bii.wait(timeout: .now() + 5), .success, "1B-ii B1 paused ioQueue")
        _ = session1Bii.commitEditAsync(expected: b1Out2.saved!, state: state(3))
        b1Release1Bii.signal()
        _ = session1Bii.flushPendingCommits()
        let mem1Bii = session1Bii.knownRecord(forPath: initA1Bii.identity.path)?.state?.settings.exposure
        let disk1Bii = try MacEditPersistence(directory: dir1Bii).state(for: a)?.settings.exposure
        XCTAssertTrue(
            mem1Bii == 3 && disk1Bii == 3 && session1Bii.transactions.count == 2,
            "1B-ii blocked-queue failure expiry before main drain keeps memory, disk, and history consistent"
        )
    }

    func testCancelledPreflight() throws {
        let a = photoA!, b = photoB!
        let session = AdjustmentTransferSession(store: try MacEditPersistence(directory: root.appendingPathComponent("cancelled-preflight")))
        for fails in [false, true] {
            var cancelled = false
            var visits = 0
            var first = target(a)
            var second = target(b)
            first.resolveMetadata = { state in
                visits += 1
                cancelled = true
                if fails { throw CocoaError(.fileReadCorruptFile) }
                return state
            }
            second.resolveMetadata = { state in
                visits += 1
                return state
            }
            var rejected = false
            do {
                _ = try session.prepare(payload: payload(1), targets: [first, second], shouldCancel: { cancelled })
            } catch is CancellationError {
                rejected = true
            }
            XCTAssertEqual(
                visits,
                1,
                "Cancelled preflight stops after its active target, including failure (visits=\(visits), expected=1)"
            )
            XCTAssertTrue(rejected, "Cancelled preflight never returns an applicable partial result")
        }
        var visits = 0
        var first = target(a)
        first.resolveMetadata = { state in
            visits += 1
            return state
        }
        var rejected = false
        do {
            _ = try session.prepare(payload: payload(1), targets: [first], shouldCancel: { true })
        } catch is CancellationError {
            rejected = true
        }
        XCTAssertTrue(rejected && visits == 0, "Already cancelled preflight performs no target work")
    }

    func testReplacedPreflight() throws {
        let a = photoA!, b = photoB!
        for close in [false, true] {
            let queue = DispatchQueue(label: "preflight-replacement-test")
            let preflight = AdjustmentTransferPreflight(queue: queue)
            let session = AdjustmentTransferSession(
                store: try MacEditPersistence(directory: root.appendingPathComponent("replacement-\(close)"))
            )
            let entered = DispatchSemaphore(value: 0)
            let release = DispatchSemaphore(value: 0)
            var firstVisits = 0
            var skippedCalls = 0
            var latestCalls = 0
            var deliveries = [Double]()
            var first = target(a)
            var second = target(b)
            first.resolveMetadata = { state in
                firstVisits += 1
                entered.signal()
                release.wait()
                return state
            }
            second.resolveMetadata = { state in
                firstVisits += 1
                return state
            }
            let oldPayload = try payload(1)
            let newPayload = try payload(2)
            let receive: (Result<PreparedAdjustmentTransfer, Error>) -> Void = { result in
                deliveries.append((try? result.get().targets.first?.candidate?.settings.exposure) ?? -1)
            }
            preflight.start({ cancelled in
                try session.prepare(payload: oldPayload, targets: [first, second], shouldCancel: cancelled)
            }, completed: receive)
            XCTAssertTrue(preflight.isRunning, "Preflight sets isRunning while work is active")
            XCTAssertEqual(entered.wait(timeout: .now() + 5), .success, "First preflight entered its current target")
            preflight.start({ cancelled in
                skippedCalls += 1
                return try session.prepare(payload: oldPayload, targets: [self.target(a)], shouldCancel: cancelled)
            }, completed: receive)
            preflight.start({ cancelled in
                latestCalls += 1
                return try session.prepare(payload: newPayload, targets: [self.target(b)], shouldCancel: cancelled)
            }, completed: receive)
            if close {
                preflight.cancel()
                XCTAssertFalse(preflight.isRunning, "Preflight cancel immediately resets isRunning to false")
            }
            release.signal()
            drain(queue)
            XCTAssertFalse(preflight.isRunning, "Preflight isRunning is false after queue drains")
            XCTAssertTrue(
                firstVisits == 1 && skippedCalls == 0 && latestCalls == (close ? 0 : 1),
                "Replacement/close stops the active round and skips obsolete queued work (visits=\(firstVisits), skipped=\(skippedCalls), latest=\(latestCalls))"
            )
            XCTAssertEqual(deliveries, close ? [] : [2], "Only the latest open preflight generation delivers a result")
        }
    }

    func testLatePreflight() throws {
        let a = photoA!
        let queue = DispatchQueue(label: "preflight-late-test")
        let preflight = AdjustmentTransferPreflight(queue: queue)
        let session = AdjustmentTransferSession(store: try MacEditPersistence(directory: root.appendingPathComponent("late-preflight")))
        let value = try session.prepare(payload: payload(1), targets: [target(a)])
        var deliveries = 0
        preflight.start({ _ in value }, completed: { _ in deliveries += 1 })
        XCTAssertTrue(preflight.isRunning, "Late preflight starts in running state")
        let queued = DispatchSemaphore(value: 0)
        queue.async { queued.signal() }
        XCTAssertEqual(queued.wait(timeout: .now() + 5), .success, "Old completion is queued before cancellation")
        preflight.cancel()
        XCTAssertFalse(preflight.isRunning, "Late preflight cancel resets isRunning immediately")
        drain(queue)
        XCTAssertFalse(preflight.isRunning, "Late preflight stays not running after main queue drains")
        XCTAssertEqual(deliveries, 0, "A completion already queued on main cannot write after cancellation")
    }

    func testReleasedPreflight() throws {
        let queue = DispatchQueue(label: "preflight-release-test")
        var preflight: AdjustmentTransferPreflight? = AdjustmentTransferPreflight(queue: queue)
        let entered = DispatchSemaphore(value: 0)
        let release = DispatchSemaphore(value: 0)
        var cancellation: (() -> Bool)?
        preflight!.start({ cancelled in
            cancellation = cancelled
            entered.signal()
            release.wait()
            throw CancellationError()
        }, completed: { _ in XCTFail("Released preflight delivered a result") })
        XCTAssertEqual(entered.wait(timeout: .now() + 5), .success, "Released preflight entered its operation")
        preflight = nil
        let cancelled = cancellation?() == true
        release.signal()
        drain(queue)
        XCTAssertTrue(cancelled, "Releasing preflight cancels its active operation")
    }

    func testSourceDefaults() throws {
        let a = photoA!, b = photoB!
        let store = try MacEditPersistence(directory: root.appendingPathComponent("source-defaults"))
        let session = AdjustmentTransferSession(store: store)
        var legacy = state(0)
        legacy.settings.x3fMode = .legacy
        var good = target(a)
        var failed = target(b)
        good.resolveDefaultState = { legacy }
        failed.resolveDefaultState = { throw CocoaError(.fileReadNoPermission) }
        let prepared = try session.prepare(payload: payload(1), targets: [good, failed])
        XCTAssertTrue(
            prepared.targets[0].candidate?.settings.x3fMode == .legacy && prepared.targets[1].error != nil,
            "Per-source defaults retain Legacy while a failed probe stays attached to its own target"
        )
        XCTAssertTrue(try store.state(for: a) == nil && store.state(for: b) == nil, "Default preparation never creates edit records")
        try store.save(a, state: state(0))
        good.resolveDefaultState = { throw CocoaError(.fileReadNoPermission) }
        let saved = try session.prepare(payload: payload(1), targets: [good])
        XCTAssertTrue(
            saved.targets[0].error == nil && saved.targets[0].candidate?.settings.x3fMode == .normal,
            "Saved records skip the default probe and retain their selected mode"
        )
    }

    func testPartialFailureAndHistory() throws {
        let a = photoA!, b = photoB!
        let directory = root.appendingPathComponent("partial")
        var writes = 0
        let store = try MacEditPersistence(directory: directory, writeData: { data, file in
            writes += 1
            if writes == 2 { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: file, options: .atomic)
        })
        let session = AdjustmentTransferSession(store: store)
        let operation = try session.prepare(payload: payload(1), targets: [target(a), target(b), target(a)])
        let first = session.apply(operation)
        XCTAssertEqual(first.map(\.status), [.applied, .failed], "Multi-target commit reports partial save failure and deduplicates targets")
        XCTAssertTrue(try store.state(for: a) == state(1) && store.state(for: b) == nil, "Failure preserves target's original absence")
        XCTAssertTrue(session.transactions.count == 1 && session.transactions[0].parts.count == 1, "History contains only successful targets")
        let retried = session.apply(operation)
        XCTAssertTrue(
            retried.map(\.status) == [.applied, .applied] && session.transactions[0].parts.count == 2,
            "Retry appends only newly successful targets to the same transaction"
        )
        XCTAssertEqual(writes, 3, "Retry does not save an already successful target again")
        let undoneA = session.undoPhoto(a)
        XCTAssertTrue(try undoneA.map(\.status) == [.applied] && store.state(for: a) == nil, "Single photo undo restores no-record state")
        let undoneBatch = session.undoTransaction(operation.id)
        XCTAssertTrue(
            try undoneBatch.count == 1 && undoneBatch[0].targetID == b.resolvingSymlinksInPath().path && store.state(for: b) == nil,
            "Whole transaction undo skips the already undone photo"
        )
        _ = session.redoPhoto(a)
        XCTAssertEqual(try store.state(for: a), state(1), "Single photo redo restores its own successful value")
        _ = session.undoPhoto(a)
        let noChange = try session.prepare(payload: payload(0), targets: [target(a)])
        XCTAssertEqual(session.apply(noChange).map(\.status), [.unchanged], "Default-to-default paste is unchanged")
        XCTAssertEqual(session.redoPhoto(a).map(\.status), [.applied], "No-change paste preserves redo")
        _ = session.undoPhoto(a)
        let before = try store.readState(for: a)
        XCTAssertEqual(session.commitEdit(expected: before, state: state(2)).status, .applied, "Ordinary successful edit shares the commit ledger")
        XCTAssertTrue(session.redoPhoto(a).isEmpty, "New edit invalidates only that photo's redo")
        XCTAssertTrue(
            try session.redoPhoto(b).map(\.status) == [.applied] && store.state(for: b) == state(1),
            "Other photo redo survives an independent edit"
        )
        _ = session.undoPhoto(a)
        XCTAssertNil(try store.state(for: a), "Latest ordinary edit undo restores its previous state")
        let reopened = try MacEditPersistence(directory: directory)
        XCTAssertEqual(try reopened.state(for: b), state(1), "Saved changes survive reopening the real registry")
        XCTAssertTrue(
            try Data(contentsOf: a) == Data("original-A".utf8) && Data(contentsOf: b) == Data("original-B".utf8),
            "Original photos remain untouched"
        )
    }

    func testSaveAndLegacy() throws {
        let a = photoA!
        let directory = root.appendingPathComponent("versions")
        let store = try MacEditPersistence(directory: directory)
        let session = AdjustmentTransferSession(store: store)
        let old = try session.prepare(payload: payload(1), targets: [target(a)])
        let before = try store.readState(for: a)
        XCTAssertEqual(
            session.commitEdit(expected: before, state: state(2)).status,
            .applied,
            "A later local commit advances the in-memory edit generation"
        )
        let expired = session.apply(old)
        XCTAssertTrue(
            expired.map(\.status) == [.conflict] && isExpired(expired.first?.error),
            "A prepared candidate expires after a later local edit"
        )
        XCTAssertEqual(try store.state(for: a), state(2), "An expired candidate cannot overwrite the later local edit")
        let current = try session.prepare(payload: payload(3), targets: [target(a)])
        XCTAssertEqual(session.apply(current).map(\.status), [.applied], "A fresh operation applies after the stale one is rejected")
        let file = directory.appendingPathComponent("edits.json")
        var json = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: file)) as? [String: Any])
        json["revisions"] = [a.resolvingSymlinksInPath().path: "legacy-revision"]
        try JSONSerialization.data(withJSONObject: json).write(to: file, options: .atomic)
        let legacy = try MacEditPersistence(directory: directory)
        XCTAssertEqual(try legacy.state(for: a), state(3), "Legacy registry with removed revision metadata remains readable")
        let saved = try legacy.readState(for: a)
        _ = try legacy.saveState(identity: saved.identity, state: state(4))
        let rewritten = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: file)) as? [String: Any])
        let currentState = try legacy.state(for: a)
        XCTAssertTrue(rewritten["revisions"] == nil && currentState == state(4), "New writes omit the removed revision metadata")
    }

    func testPreflight() throws {
        let a = photoA!, b = photoB!
        let store = try MacEditPersistence(directory: root.appendingPathComponent("preflight"))
        let session = AdjustmentTransferSession(store: store)
        var blocked = target(b)
        blocked.context.hasUncommittedDraft = true
        let operation = try session.prepare(payload: payload(1), targets: [target(a), blocked])
        XCTAssertTrue(session.apply(operation).allSatisfy { $0.status == .blocked }, "Unresolved target preflight prevents all writes")
        XCTAssertNil(try store.state(for: a), "Preflight does not silently commit compatible targets")
        XCTAssertEqual(
            session.apply(operation, skipping: [b.resolvingSymlinksInPath().path]).map(\.status),
            [.applied, .skipped],
            "Explicitly skipping blocked target permits the confirmed subset"
        )
        var current = true
        var guarded = target(a)
        guarded.isCurrent = { current }
        let pending = try session.prepare(payload: payload(2), targets: [guarded])
        current = false
        XCTAssertEqual(session.apply(pending).map(\.status), [.blocked], "Active session changes after prepare block commit")
        XCTAssertEqual(try store.state(for: a), state(1), "Active session guard preserves committed edits")
    }

    func testHistoryOrder() throws {
        let a = photoA!
        let store = try MacEditPersistence(directory: root.appendingPathComponent("history-order"))
        let session = AdjustmentTransferSession(store: store)
        let first = try session.prepare(payload: payload(1), targets: [target(a)])
        _ = session.apply(first)
        _ = session.commitEdit(expected: try store.readState(for: a), state: state(2))
        _ = session.commitEdit(expected: try store.readState(for: a), state: state(1))
        XCTAssertEqual(
            session.undoTransaction(first.id).map(\.status),
            [.conflict],
            "Older transaction must not undo later independent edits that returned to the same value"
        )
        _ = session.undoPhoto(a)
        XCTAssertEqual(try store.state(for: a), state(2), "Undo latest same-value edit follows history order")
        _ = session.undoPhoto(a)
        XCTAssertEqual(try store.state(for: a), state(1), "Undo previous edit restores the earlier transaction head")
        XCTAssertEqual(
            session.undoTransaction(first.id).map(\.status),
            [.applied],
            "Older transaction becomes undoable after later edits are undone"
        )
        _ = session.redoPhoto(a)
        _ = session.redoPhoto(a)
        _ = session.redoPhoto(a)
        XCTAssertEqual(try store.state(for: a), state(1), "Three dependent edits redo in their original order")
    }

    func testHistoryFailureAndSkip() throws {
        let a = photoA!, b = photoB!
        var writes = 0
        var failAt = 0
        let directory = root.appendingPathComponent("history-failure")
        let store = try MacEditPersistence(directory: directory, writeData: { data, file in
            writes += 1
            if writes == failAt { throw CocoaError(.fileWriteOutOfSpace) }
            try data.write(to: file, options: .atomic)
        })
        let session = AdjustmentTransferSession(store: store)
        let operation = try session.prepare(payload: payload(1), targets: [target(a), target(b)])
        _ = session.apply(operation)
        failAt = writes + 2
        XCTAssertEqual(
            session.undoTransaction(operation.id).map(\.status),
            [.applied, .failed],
            "Partial history save failure moves only successful components"
        )
        XCTAssertEqual(session.transactions[0].parts.map(\.state), [.undone, .applied], "Failed undo remains applied and retryable")
        XCTAssertEqual(
            session.undoTransaction(operation.id).map(\.status),
            [.applied],
            "Whole undo retry only processes remaining applied photo"
        )
        _ = session.redoTransaction(operation.id)
        _ = session.commitEdit(expected: try store.readState(for: a), state: state(2))
        let blocked = session.undoTransaction(operation.id)
        XCTAssertEqual(blocked.map(\.status), [.conflict, .blocked], "Later photo edit blocks whole transaction before any write")
        XCTAssertEqual(
            blocked.map(\.requiresHistoryDecision),
            [true, false],
            "Conflict UI skips only rejected targets, not the compatible waiting targets"
        )
        XCTAssertEqual(try store.state(for: b), state(1), "Conflict preflight preserves other target until explicit skip")
        XCTAssertEqual(
            session.undoTransaction(operation.id, skipping: [a.resolvingSymlinksInPath().path]).map(\.status),
            [.skipped, .applied],
            "Explicit history skip undoes only conflict-free photo"
        )
        XCTAssertEqual(try store.state(for: a), state(2), "Skipped photo retains later edit")
    }

    func testStorageFailures() throws {
        let a = photoA!, b = photoB!
        let directory = root.appendingPathComponent("storage-failure")
        let store = try MacEditPersistence(directory: directory)
        try store.save(a, state: state(1))
        let expected = try store.readState(for: a)
        let failing = try MacEditPersistence(directory: directory, writeData: { _, _ in throw CocoaError(.fileWriteOutOfSpace) })
        let session = AdjustmentTransferSession(store: failing)
        XCTAssertEqual(session.commitEdit(expected: expected, state: state(2)).status, .failed, "Disk write failure is reported by ordinary commit")
        XCTAssertTrue(try store.readState(for: a) == expected && session.transactions.isEmpty, "Failed write preserves the existing record")

        let replacement = root.appendingPathComponent("replacement.raw")
        try Data("first".utf8).write(to: replacement)
        let replaceSession = AdjustmentTransferSession(store: store)
        let operation = try replaceSession.prepare(payload: payload(1), targets: [target(replacement)])
        try Data("replacement-with-other-size".utf8).write(to: replacement, options: .atomic)
        XCTAssertEqual(replaceSession.apply(operation).map(\.status), [.conflict], "Replacing original file after prepare prevents save")

        let file = directory.appendingPathComponent("edits.json")
        let bytes = try Data(contentsOf: file)
        var future = try XCTUnwrap(try JSONSerialization.jsonObject(with: bytes) as? [String: Any])
        future["version"] = 99
        let futureBytes = try JSONSerialization.data(withJSONObject: future)
        try futureBytes.write(to: file, options: .atomic)
        XCTAssertEqual(
            AdjustmentTransferSession(store: store).commitEdit(expected: expected, state: state(2)).status,
            .failed,
            "Future registry blocks existing store's write"
        )
        XCTAssertEqual(try Data(contentsOf: file), futureBytes, "Future registry is preserved unchanged")
        try bytes.write(to: file, options: .atomic)

        let other = try MacEditPersistence(directory: directory)
        let lock = NSLock()
        var errors = [Error]()
        DispatchQueue.concurrentPerform(iterations: 2) { index in
            do {
                for value in 1...20 {
                    try (index == 0 ? store : other).save(index == 0 ? a : b, state: self.state(Double(value) / 10))
                }
            } catch {
                lock.lock()
                errors.append(error)
                lock.unlock()
            }
        }
        XCTAssertTrue(errors.isEmpty, "Concurrent independent store writers finish without error")
        XCTAssertTrue(
            try store.state(for: a) == state(2) && store.state(for: b) == state(2),
            "Locked registry writes preserve both photos across instances"
        )
    }

    func testHistoryRace() throws {
        let a = photoA!
        let store = try MacEditPersistence(directory: root.appendingPathComponent("history-race"))
        let session = AdjustmentTransferSession(store: store)
        let pending = try session.prepare(payload: payload(1), targets: [target(a)])
        _ = session.commitEdit(expected: try store.readState(for: a), state: state(2))
        let results = session.apply(pending)
        XCTAssertTrue(
            results.first?.status == .conflict && isExpired(results.first?.error),
            "A later local edit keeps the stale operation expired at write time"
        )
    }

    func testClipboardAndEmptyTargets() throws {
        let a = photoA!
        let store = try MacEditPersistence(directory: root.appendingPathComponent("clipboard"))
        let session = AdjustmentTransferSession(store: store)
        let copy = try session.copy(scope: .custom([.exposure]), snapshot: state(1), context: context(a))
        var draft = context(a)
        draft.hasUncommittedDraft = true
        XCTAssertThrowsError(try session.copy(scope: .all, snapshot: state(2), context: draft)) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .draftRequiresPreflight)
        }
        XCTAssertEqual(session.clipboard, copy, "Failed copy preserves previous frozen clipboard")
        let empty = try session.prepare(payload: copy, targets: [])
        XCTAssertTrue(session.apply(empty).isEmpty && session.transactions.isEmpty, "Empty target operation creates no success or history")
        var invalid = state(1)
        invalid.settings.exposure = .nan
        XCTAssertEqual(
            session.commitEdit(expected: try store.readState(for: a), state: invalid).status,
            .failed,
            "Invalid ordinary candidate cannot enter saved history"
        )
    }

    func testProcessingMigrationReset() throws {
        let a = photoA!, b = photoB!
        let directory = root.appendingPathComponent("migration-reset")
        let store = try MacEditPersistence(directory: directory)
        let session = AdjustmentTransferSession(store: store)
        var oldSettings = Adjustments()
        oldSettings.processing = .c5
        oldSettings.exposure = 0.6
        oldSettings.highlights = 0.18
        let original = MacPhotoEditState(settings: oldSettings, filmID: "saved-look")
        try store.save(a, state: original)
        let initial = try store.readState(for: a)
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002, detailRMSE: 0.001, evaluations: 24)
        var migratedSettings = oldSettings
        migratedSettings.processing = .v3
        migratedSettings.highlights = 0.12
        let migrated = MacPhotoEditState(settings: migratedSettings, filmID: "saved-look")
        let accepted = try store.commitProcessingMigration(expected: initial, candidate: migrated, quality: quality)
        session.adoptProcessingMigration(accepted)
        XCTAssertEqual(try store.processingMigration(for: a)?.status, .migrated, "Migration receipt recorded before reset")

        var edited = migrated
        edited.settings.exposure = 0.9
        XCTAssertEqual(session.commitEdit(expected: accepted, state: edited).status, .applied, "Ordinary edit after migration succeeds")
        XCTAssertEqual(
            try store.processingMigration(for: a)?.status,
            .migrated,
            "Ordinary edit without reset intent preserves migration receipt"
        )

        var neutralSettings = Adjustments()
        neutralSettings.processing = .v3
        let neutralCandidate = MacPhotoEditState(settings: neutralSettings, filmID: "")
        let resetOutcome = session.commitEdit(
            expected: try store.readState(for: a),
            state: neutralCandidate,
            clearsProcessingMigration: true
        )
        XCTAssertTrue(
            resetOutcome.status == .applied && resetOutcome.saved?.state == neutralCandidate,
            "Reset-all commits neutral v3 candidate on real commitEdit path"
        )
        XCTAssertNil(try store.processingMigration(for: a), "Reset-all clears migrated receipt on disk")
        XCTAssertThrowsError(
            try store.rollbackProcessingMigration(expected: try store.readState(for: a)),
            "Rollback after reset must throw expired"
        ) { error in
            XCTAssertTrue(isExpired(error))
        }

        let reopened = try MacEditPersistence(directory: directory)
        XCTAssertNil(try reopened.processingMigration(for: a), "Cleared receipt stays nil after reopening store")
        XCTAssertThrowsError(
            try reopened.rollbackProcessingMigration(expected: try reopened.readState(for: a)),
            "Rollback after reopen must stay expired"
        ) { error in
            XCTAssertTrue(isExpired(error))
        }

        let undone = session.undoPhoto(a)
        let restoredAfterUndo = try store.state(for: a)
        XCTAssertTrue(
            undone.first?.status == .applied && restoredAfterUndo == edited,
            "Undoing reset-all restores pre-reset adjustments"
        )
        XCTAssertNil(try store.processingMigration(for: a), "Undoing reset-all keeps processing migration receipt nil")
        XCTAssertThrowsError(
            try store.rollbackProcessingMigration(expected: try store.readState(for: a)),
            "Rollback after undoing reset-all must stay expired"
        ) { error in
            XCTAssertTrue(isExpired(error))
        }

        // Also verify .kept and .rolledBack receipts are cleared by explicit reset intent.
        try store.save(b, state: original)
        let expectedB = try store.readState(for: b)
        let highError = ProcessingMigrationQuality(rgbRMSE: 0.1, p99Error: 0.2, worstTileRMSE: 0.2, detailRMSE: 0.02, evaluations: 80)
        _ = try store.commitProcessingMigration(expected: expectedB, candidate: nil, quality: highError)
        XCTAssertEqual(try store.processingMigration(for: b)?.status, .kept, "Kept receipt recorded")
        var neutralLegacy = Adjustments()
        neutralLegacy.processing = .c5
        _ = session.commitEdit(
            expected: try store.readState(for: b),
            state: MacPhotoEditState(settings: neutralLegacy, filmID: ""),
            clearsProcessingMigration: true
        )
        XCTAssertNil(try MacEditPersistence(directory: directory).processingMigration(for: b), "Reset-all clears kept receipt across reopen")

        try store.save(b, state: original)
        let remigrated = try store.commitProcessingMigration(expected: try store.readState(for: b), candidate: migrated, quality: quality)
        let rolledBack = try store.rollbackProcessingMigration(expected: remigrated)
        session.adoptProcessingMigration(rolledBack)
        XCTAssertEqual(try store.processingMigration(for: b)?.status, .rolledBack, "Rolled-back receipt recorded")
        _ = session.commitEdit(
            expected: rolledBack,
            state: MacPhotoEditState(settings: neutralLegacy, filmID: ""),
            clearsProcessingMigration: true
        )
        XCTAssertNil(try MacEditPersistence(directory: directory).processingMigration(for: b), "Reset-all clears rolled-back receipt across reopen")
    }

    func testPerRecordIsolationAndRecovery() throws {
        let directory = root.appendingPathComponent("per-record-isolation")
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let healthyA = directory.appendingPathComponent("healthy-a.raw")
        let healthyB = directory.appendingPathComponent("healthy-b.raw")
        let brokenVer = directory.appendingPathComponent("broken-ver.raw")
        let brokenSub = directory.appendingPathComponent("broken-sub.raw")
        for (index, url) in [healthyA, healthyB, brokenVer, brokenSub].enumerated() {
            try Data("fixture-\(index)".utf8).write(to: url)
        }
        let store = try MacEditPersistence(directory: directory)
        let session = AdjustmentTransferSession(store: store)
        var c5 = Adjustments()
        c5.processing = .c5
        c5.exposure = 0.5
        let c5State = MacPhotoEditState(settings: c5, filmID: "look-a")
        try store.save(healthyA, state: c5State)
        try store.save(healthyB, state: state(-0.25))
        try store.save(brokenVer, state: c5State)
        try store.save(brokenSub, state: state(0.1))
        let quality = ProcessingMigrationQuality(rgbRMSE: 0.001, p99Error: 0.002, worstTileRMSE: 0.002, detailRMSE: 0.001, evaluations: 24)
        var migrated = c5
        migrated.processing = .v3
        _ = try store.commitProcessingMigration(
            expected: store.readState(for: healthyA),
            candidate: MacPhotoEditState(settings: migrated, filmID: "look-a"),
            quality: quality
        )
        _ = try store.commitProcessingMigration(
            expected: store.readState(for: brokenVer),
            candidate: MacPhotoEditState(settings: migrated, filmID: "look-a"),
            quality: quality
        )

        let file = directory.appendingPathComponent("edits.json")
        let keyBrokenVer = try OriginalFileIdentity(brokenVer).path
        let keyBrokenSub = try OriginalFileIdentity(brokenSub).path
        let idVerJSON = String(data: try JSONEncoder().encode(try OriginalFileIdentity(brokenVer)), encoding: .utf8)!
        let idSubJSON = String(data: try JSONEncoder().encode(try OriginalFileIdentity(brokenSub)), encoding: .utf8)!
        let verbatimBrokenVerSlice = """
        { "identity" : \(idVerJSON), "state" : { "filmID" : "custom", "settings" : { "exposure" : 0.75, "processing" : { "family" : "rawlab", "quality" : "standard", "version" : 99 } } } }
        """
        let verbatimBrokenSubSlice = """
        {"state":{"filmID":"","settings":{"exposure":0,"toneControls":{"blackPoint":999,"whitePoint":0,"vibrance":0}}},"identity":\(idSubJSON)}
        """
        let baseObject = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: file)) as? [String: Any])
        let baseRecords = try XCTUnwrap(baseObject["records"] as? [String: Any])
        let healthyASlice = String(data: try JSONSerialization.data(withJSONObject: baseRecords[try OriginalFileIdentity(healthyA).path]!), encoding: .utf8)!
        let healthyBSlice = String(data: try JSONSerialization.data(withJSONObject: baseRecords[try OriginalFileIdentity(healthyB).path]!), encoding: .utf8)!
        let migrationsSlice = String(data: try JSONSerialization.data(withJSONObject: baseObject["processingMigrations"]!), encoding: .utf8)!
        let keyAJSON = String(data: try JSONEncoder().encode(try OriginalFileIdentity(healthyA).path), encoding: .utf8)!
        let keyBJSON = String(data: try JSONEncoder().encode(try OriginalFileIdentity(healthyB).path), encoding: .utf8)!
        let keyVerJSON = String(data: try JSONEncoder().encode(keyBrokenVer), encoding: .utf8)!
        let keySubJSON = String(data: try JSONEncoder().encode(keyBrokenSub), encoding: .utf8)!
        let injected = """
        {"version":1,"records":{\(keyAJSON):\(healthyASlice),\(keyBJSON):\(healthyBSlice),\(keyVerJSON):\(verbatimBrokenVerSlice),\(keySubJSON):\(verbatimBrokenSubSlice)},"processingMigrations":\(migrationsSlice)}
        """
        try Data(injected.utf8).write(to: file)

        let reopened = try MacEditPersistence(directory: directory)
        XCTAssertTrue(
            try reopened.state(for: healthyA)?.settings.exposure == 0.5 &&
                reopened.state(for: healthyB)?.settings.exposure == -0.25,
            "Healthy sibling records remain readable when other records are unusable"
        )
        for broken in [brokenVer, brokenSub] {
            XCTAssertThrowsError(try reopened.readState(for: broken), "Broken record must throw UnusableEditRecordError on readState") { error in
                XCTAssertTrue(error is UnusableEditRecordError)
            }
            XCTAssertThrowsError(try reopened.state(for: broken), "Broken record must throw UnusableEditRecordError on state") { error in
                XCTAssertTrue(error is UnusableEditRecordError)
            }
            XCTAssertThrowsError(try reopened.save(broken, state: state(0)), "Ordinary save must refuse to overwrite unusable record") { error in
                XCTAssertTrue(error is UnusableEditRecordError)
            }
        }

        // D1/b: Saving another photo preserves broken entries verbatim on disk.
        try reopened.save(healthyB, state: state(1.25))
        let diskTextAfterHealthySave = String(data: try Data(contentsOf: file), encoding: .utf8)!
        XCTAssertTrue(
            diskTextAfterHealthySave.contains("\(keyVerJSON):\(verbatimBrokenVerSlice)") &&
                diskTextAfterHealthySave.contains("\(keySubJSON):\(verbatimBrokenSubSlice)"),
            "Saving another photo preserves broken record JSON slices byte-for-byte verbatim"
        )
        XCTAssertEqual(
            try MacEditPersistence(directory: directory).state(for: healthyB)?.settings.exposure,
            1.25,
            "Updated sibling record persists cleanly alongside preserved broken entries"
        )

        // D3/c: resetToUnmodified clears ONLY the target photo's record and migration receipt.
        let cleared = try session.resetToUnmodified(brokenVer)
        let clearedAfter = try reopened.state(for: brokenVer)
        XCTAssertTrue(cleared.state == nil && clearedAfter == nil, "resetToUnmodified removes target photo's broken record")
        XCTAssertTrue(
            try reopened.processingMigration(for: brokenVer) == nil &&
                reopened.processingMigration(for: healthyA)?.status == .migrated,
            "resetToUnmodified clears target migration receipt while preserving sibling receipt"
        )
        let diskAfterReset = String(data: try Data(contentsOf: file), encoding: .utf8)!
        XCTAssertTrue(
            diskAfterReset.contains("\(keySubJSON):\(verbatimBrokenSubSlice)"),
            "resetToUnmodified on one broken photo leaves other broken photo verbatim"
        )
        try reopened.save(brokenVer, state: state(0.4))
        XCTAssertEqual(
            try MacEditPersistence(directory: directory).state(for: brokenVer)?.settings.exposure,
            0.4,
            "Recovered photo can save new adjustments normally"
        )

        // D2/d: Future version remains fail-closed, while root-level corruption self-heals via quarantine.
        let futureStoreDir = root.appendingPathComponent("future-whole-store")
        try FileManager.default.createDirectory(at: futureStoreDir, withIntermediateDirectories: true)
        let futureFile = futureStoreDir.appendingPathComponent("edits.json")
        let futureBytes = Data("{\"version\":2,\"records\":{}}".utf8)
        try futureBytes.write(to: futureFile)
        XCTAssertThrowsError(try MacEditPersistence(directory: futureStoreDir), "Future version must fail closed") { error in
            XCTAssertTrue(error is CocoaError)
        }
        XCTAssertEqual(try Data(contentsOf: futureFile), futureBytes, "Future registry version bytes remain untouched")

        let corruptStoreDir = root.appendingPathComponent("corrupt-whole-store")
        try FileManager.default.createDirectory(at: corruptStoreDir, withIntermediateDirectories: true)
        let corruptFile = corruptStoreDir.appendingPathComponent("edits.json")
        for badJSON in [
            "{\"version\":1,\"records\":{",
            "{\"records\":{}}",
            "{\"version\":1,\"records\":[]}",
            "{\"version\":1,\"records\":{},\"processingMigrations\":[]}",
            "{\"version\":1,\"version\":1,\"records\":{}}",
        ] {
            let badBytes = Data(badJSON.utf8)
            try badBytes.write(to: corruptFile)
            let healed = try MacEditPersistence(directory: corruptStoreDir)
            let archived = healed.lastQuarantinedURL
            XCTAssertTrue(
                archived != nil && archived!.lastPathComponent.hasPrefix("edits.json.corrupt-"),
                "Root corruption quarantines corrupt edits.json: \(badJSON)"
            )
            XCTAssertTrue(
                try Data(contentsOf: archived!) == badBytes && !FileManager.default.fileExists(atPath: corruptFile.path),
                "Quarantined file preserves exact bytes and clears active path: \(badJSON)"
            )
            XCTAssertTrue(
                healed.consumeQuarantinedError() != nil && healed.consumeQuarantinedError() == nil,
                "Quarantine error is surfaced once: \(badJSON)"
            )
        }
        let recoveryPhoto = root.appendingPathComponent("healed-photo.raw")
        try Data("healed-photo-bytes".utf8).write(to: recoveryPhoto)
        let recoveredStore = try MacEditPersistence(directory: corruptStoreDir)
        try recoveredStore.save(recoveryPhoto, state: state(0.75))
        XCTAssertEqual(
            try MacEditPersistence(directory: corruptStoreDir).state(for: recoveryPhoto)?.settings.exposure,
            0.75,
            "Recovered MacEditPersistence persists subsequent edits cleanly"
        )
    }

    // Q3/S1 seam：提示按实际应用结果过滤；跳过与预检失败目标不产生误报。
    func testEffectiveNoticesFilter() throws {
        let payload = try AdjustmentTransferPayload(
            source: .init(identifier: "src", isRaw: true, processingVersion: 2, recipe: nil, hdrProcessingVersion: nil),
            values: ["light.exposure": .number(0.5)]
        )
        func makeTarget(_ id: String, _ error: Error?, _ notices: [AdjustmentTransferNotice]) -> PreparedAdjustmentTransfer.Target {
            .init(id: id, original: nil, candidate: nil, unchanged: false, isCurrent: nil, error: error, notices: notices)
        }
        let prepared = PreparedAdjustmentTransfer(
            id: UUID(),
            payload: payload,
            targets: [
                makeTarget("a", nil, [.ignoredRawDenoise]),
                makeTarget("b", nil, [.ignoredPostRGBDenoise]),
                makeTarget("c", nil, [.retainedTargetProcessingVersion]),
                makeTarget("d", NSError(domain: "gone", code: 1), [.ignoredRawDenoise]),
            ],
            action: .paste,
            notices: [.ignoredRawDenoise]
        )
        let outcomes = [
            AdjustmentTransferOutcome(targetID: "a", status: .applied, saved: nil, error: nil),
            AdjustmentTransferOutcome(targetID: "b", status: .skipped, saved: nil, error: nil),
            AdjustmentTransferOutcome(targetID: "c", status: .failed, saved: nil, error: nil),
            AdjustmentTransferOutcome(targetID: "d", status: .applied, saved: nil, error: nil),
        ]
        XCTAssertEqual(
            prepared.effectiveNotices(outcomes),
            [.ignoredRawDenoise],
            "Paste notices surface only for targets that actually applied"
        )
        XCTAssertTrue(prepared.effectiveNotices([]).isEmpty, "Prepared notices stay hidden until apply outcomes exist")
    }

    func testCommitEditAsyncOnWillEnqueueRunsAfterPreDrainFailureAndBeforeEnqueue() throws {
        let a = photoA!
        let dir = root.appendingPathComponent("on-will-enqueue-order")
        let lock = NSLock()
        var events: [String] = []
        let c1Entered = DispatchSemaphore(value: 0)
        let c1Release = DispatchSemaphore(value: 0)
        let c2Hold = DispatchSemaphore(value: 0)
        var writeIndex = 0

        let store = try MacEditPersistence(directory: dir, writeData: { _, _ in
            lock.lock()
            writeIndex += 1
            let idx = writeIndex
            events.append("write:\(idx)")
            lock.unlock()
            if idx == 1 {
                c1Entered.signal()
                c1Release.wait()
            } else if idx == 2 {
                c2Hold.wait()
            }
            throw CocoaError(.fileWriteOutOfSpace)
        })
        let session = AdjustmentTransferSession(store: store)
        let initial = try store.readState(for: a)

        var c1CompletionRolledBack = false
        let out1 = session.commitEditAsync(
            expected: initial,
            state: state(1.0),
            onWillEnqueue: {
                lock.lock(); events.append("willEnqueue:1"); lock.unlock()
            },
            completion: { finalOutcome, rolledBack in
                lock.lock()
                c1CompletionRolledBack = rolledBack?.state == nil && session.knownRecord(forPath: initial.identity.path)?.state == nil
                events.append("completion:1:\(finalOutcome.status)")
                lock.unlock()
            }
        )
        XCTAssertEqual(out1.status, .applied)
        XCTAssertEqual(c1Entered.wait(timeout: .now() + 5), .success)
        c1Release.signal()
        store.waitForPendingIO()

        // C1 is now ioCompleted (.failed) and undelivered. Enqueue C2 and verify onWillEnqueue
        // runs AFTER C1's failure delivery (rolling C1 back) and BEFORE C2 dispatches write:2 to ioQueue.
        var c2WillEnqueueSawRolledBackBaseline = false
        let out2 = session.commitEditAsync(
            expected: out1.saved!,
            state: state(2.0),
            onWillEnqueue: {
                lock.lock()
                c2WillEnqueueSawRolledBackBaseline =
                    session.transactions.count == 1 &&
                    session.transactions.first?.parts.first?.before == nil &&
                    session.knownRecord(forPath: initial.identity.path)?.state == self.state(2.0)
                events.append("willEnqueue:2")
                lock.unlock()
            },
            completion: { finalOutcome, _ in
                lock.lock(); events.append("completion:2:\(finalOutcome.status)"); lock.unlock()
            }
        )
        XCTAssertEqual(out2.status, .applied)
        XCTAssertTrue(c1CompletionRolledBack, "C1 pre-drain failure rolls back ledger before C2 enqueues")
        XCTAssertTrue(c2WillEnqueueSawRolledBackBaseline, "C2 onWillEnqueue observes optimistic C2 built on rolled-back nil baseline")

        // Verify .unchanged, .blocked, and validation failures never invoke onWillEnqueue.
        var spuriousCalls = 0
        _ = session.commitEditAsync(expected: out2.saved!, state: state(2.0), onWillEnqueue: { spuriousCalls += 1 })
        _ = session.commitEditAsync(expected: out2.saved!, state: state(3.0), isCurrent: { false }, onWillEnqueue: { spuriousCalls += 1 })
        var invalid = state(1.0); invalid.settings.exposure = .nan
        _ = session.commitEditAsync(expected: out2.saved!, state: invalid, onWillEnqueue: { spuriousCalls += 1 })
        XCTAssertEqual(spuriousCalls, 0, "onWillEnqueue is skipped for unchanged, blocked, and invalid commits")

        c2Hold.signal()
        XCTAssertFalse(session.flushPendingCommits())
        XCTAssertNil(session.knownRecord(forPath: initial.identity.path)?.state)
        XCTAssertEqual(
            events,
            ["willEnqueue:1", "write:1", "completion:1:failed", "willEnqueue:2", "write:2", "completion:2:failed"],
            "onWillEnqueue executes strictly after pre-drained failures and before dispatching the new commit"
        )
    }
}
