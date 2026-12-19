import Darwin
import Foundation
import RawLabKit

enum StepAction: CustomStringConvertible {
    case commitWhileIOBlocked(succeed: Bool)
    case releaseIOIntoPreLockWindow
    case enqueueChainedStoreSaveInPreLockWindow(succeed: Bool)
    case syncSaveStateWithProvenanceInWindow(succeed: Bool)
    case commitWithReentrantFollowUp(outerSucceed: Bool, innerSucceed: Bool)
    case drainAndDeliver
    case externalHotReload
    case undo
    case redo

    var description: String {
        switch self {
        case .commitWhileIOBlocked(let s):
            return "CommitEditAsync(io=\(s ? "succeed" : "FAIL"), ioGate=held)"
        case .releaseIOIntoPreLockWindow:
            return "ReleaseIO_WithoutMainDelivery(preLockWindow)"
        case .enqueueChainedStoreSaveInPreLockWindow(let s):
            return "EnqueueChainedStoreSave(io=\(s ? "succeed" : "FAIL"), whileUndeliveredIOCompleted)"
        case .syncSaveStateWithProvenanceInWindow(let s):
            return "SyncSaveStateWithProvenance(io=\(s ? "succeed" : "FAIL"), performSync)"
        case .commitWithReentrantFollowUp(let outer, let inner):
            return "CommitEditAsync_WithReentrantCompletionCommit(outer=\(outer ? "succeed" : "FAIL"), inner=\(inner ? "succeed" : "FAIL"))"
        case .drainAndDeliver:
            return "DrainIO_And_FlushPendingCommits()"
        case .externalHotReload:
            return "ExternalWrite_And_AdoptExternalReload()"
        case .undo:
            return "UndoPhoto()"
        case .redo:
            return "RedoPhoto()"
        }
    }
}

struct Counterexample {
    let invariant: String
    let schedule: [StepAction]
    let detail: String
}

final class GateController: @unchecked Sendable {
    private let lock = NSLock()
    private var gateHeld = false
    private var faultyEVKeys: Set<Int> = []
    private var writeCallIndex = 0
    private var waiters: [DispatchSemaphore] = []

    static func evKey(_ ev: Double) -> Int {
        Int((ev * 10000.0).rounded())
    }

    static func extractEVKey(from data: Data) -> Int? {
        guard let root = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
              let records = root["records"] as? [String: Any],
              let firstRec = records.values.first as? [String: Any],
              let state = firstRec["state"] as? [String: Any],
              let settings = state["settings"] as? [String: Any],
              let ev = settings["exposure"] as? Double else {
            return nil
        }
        return evKey(ev)
    }

    func holdGate() {
        lock.lock()
        gateHeld = true
        lock.unlock()
    }

    func releaseGate() {
        lock.lock()
        gateHeld = false
        let pending = waiters
        waiters.removeAll()
        lock.unlock()
        for sem in pending {
            sem.signal()
        }
    }

    func injectFault(forEV ev: Double) {
        let key = Self.evKey(ev)
        lock.lock()
        faultyEVKeys.insert(key)
        lock.unlock()
    }

    func clearFaults() {
        lock.lock()
        faultyEVKeys.removeAll()
        lock.unlock()
    }

    var writeAttemptsCount: Int {
        lock.lock()
        defer { lock.unlock() }
        return writeCallIndex
    }

    func interceptWrite(data: Data, url: URL) throws {
        var semToWait: DispatchSemaphore?
        lock.lock()
        if gateHeld {
            let sem = DispatchSemaphore(value: 0)
            waiters.append(sem)
            semToWait = sem
        }
        lock.unlock()

        semToWait?.wait()

        let writtenEVKey = Self.extractEVKey(from: data)
        lock.lock()
        writeCallIndex += 1
        let shouldFail = writtenEVKey.map { faultyEVKeys.contains($0) } ?? false
        lock.unlock()

        if shouldFail {
            throw CocoaError(.fileWriteOutOfSpace)
        }
        try data.write(to: url, options: .atomic)
    }
}

func makeState(ev: Double) -> PhotoEditState {
    var adj = Adjustments()
    adj.exposureMode = .sensor
    adj.exposure = ev
    return PhotoEditState(settings: adj, filmID: "")
}

func formatEV(_ state: PhotoEditState?) -> String {
    guard let state else { return "nil (unmodified)" }
    return String(format: "EV=%.2f", state.settings.exposure)
}

func extractBalancedBraceBody(in source: String, fromOpenBrace openIdx: String.Index) -> String? {
    guard openIdx < source.endIndex, source[openIdx] == "{" else { return nil }
    var depth = 0
    var idx = openIdx
    while idx < source.endIndex {
        let ch = source[idx]
        if ch == "{" {
            depth += 1
        } else if ch == "}" {
            depth -= 1
            if depth == 0 {
                let bodyStart = source.index(after: openIdx)
                return String(source[bodyStart..<idx])
            }
        }
        idx = source.index(after: idx)
    }
    return nil
}

func detectEditorModelAppendBeforeDeliverOrder(repoRoot: URL) -> Bool {
    let path = repoRoot.appendingPathComponent("RawLabMac/Sources/Editor/Model/EditorModel+AdjustmentHistory.swift")
    guard let src = try? String(contentsOf: path, encoding: .utf8),
          let fnAnchor = src.range(of: "func commitAdjustmentAsync("),
          let fnBrace = src[fnAnchor.upperBound...].firstIndex(of: "{"),
          let fnBody = extractBalancedBraceBody(in: src, fromOpenBrace: fnBrace),
          let callRange = fnBody.range(of: "session.commitEditAsync(") else {
        return true
    }

    let prefixBeforeCall = fnBody[..<callRange.lowerBound]
    if prefixBeforeCall.contains("unsettledAsyncCommitTokens.append(commitToken)") ||
       prefixBeforeCall.contains("pendingMigrationClearToken = clearToken") {
        return true
    }

    let callTail = fnBody[callRange.upperBound...]
    let completionIdx = callTail.range(of: "completion:")?.lowerBound ?? callTail.endIndex
    let preCompletionArgs = callTail[..<completionIdx]
    guard let onWillRange = preCompletionArgs.range(of: "onWillEnqueue:"),
          let onWillBrace = preCompletionArgs[onWillRange.upperBound...].firstIndex(of: "{"),
          let onWillBody = extractBalancedBraceBody(in: fnBody, fromOpenBrace: onWillBrace) else {
        return true
    }

    return !(onWillBody.contains("unsettledAsyncCommitTokens.append(commitToken)") &&
             onWillBody.contains("pendingMigrationClearToken = clearToken"))
}

final class ScheduleHarness {
    private let schedule: [StepAction]
    private let runDir: URL
    private let storeDir: URL
    private let photoURL: URL
    private let identity: OriginalFileIdentity
    private let photoPath: String
    private let gate: GateController
    private let store: MacEditPersistence
    private let session: AdjustmentTransferSession
    private let editorAppendsTokenBeforeDeliver: Bool

    private var clientTracked: MacPhotoEditRecord
    private var unsettledAsyncCommitTokens: [UUID] = []
    private var nextEV = 0.25
    private var ioCurrentlyBlocked = false
    private var undeliveredFailedInCurrentBatch = false
    private var undeliveredFailureOccurredBeforeChainedSave = false
    private var writesBeforeChainedSave = 0
    private var checkingChainedSave = false
    private var chainedSaveResult: Result<MacPhotoEditRecord, Error>?
    private var anyFailureExpectedInNextFlush = false
    private var hasUnrecordedExternalSave = false

    init(schedule: [StepAction], scratchRoot: URL, index: Int, editorAppendsTokenBeforeDeliver: Bool) throws {
        self.schedule = schedule
        self.editorAppendsTokenBeforeDeliver = editorAppendsTokenBeforeDeliver
        self.runDir = scratchRoot.appendingPathComponent("s-\(index)", isDirectory: true)
        self.storeDir = runDir.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: storeDir, withIntermediateDirectories: true)

        self.photoURL = runDir.appendingPathComponent("sample.png")
        try Data([0x89, 0x50, 0x4E, 0x47]).write(to: photoURL)
        self.identity = try OriginalFileIdentity(photoURL)
        self.photoPath = photoURL.standardizedFileURL.resolvingSymlinksInPath().path

        let gate = GateController()
        self.gate = gate
        self.store = try MacEditPersistence(directory: storeDir, writeData: { data, url in
            try gate.interceptWrite(data: data, url: url)
        })
        self.session = AdjustmentTransferSession(store: store)
        self.clientTracked = MacPhotoEditRecord(identity: identity, state: nil)
    }

    func cleanup() {
        try? FileManager.default.removeItem(at: runDir)
    }

    func run() throws -> [Counterexample] {
        var findings: [Counterexample] = []
        for step in schedule {
            if let ce = try applyStep(step) {
                findings.append(ce)
                return findings
            }
        }
        if let ce = drainAll() {
            findings.append(ce)
            return findings
        }
        gate.clearFaults()
        let (quiescentFindings, coldDiskState) = try checkQuiescentState()
        findings.append(contentsOf: quiescentFindings)
        findings.append(contentsOf: try checkUndoRedoInvariant(coldDiskState: coldDiskState))
        return findings
    }

    private func enqueueClientAsyncEdit(state: PhotoEditState, onAppliedHook: (() -> Void)? = nil) {
        let token = UUID()
        if editorAppendsTokenBeforeDeliver {
            unsettledAsyncCommitTokens.append(token)
        }
        let outcome = session.commitEditAsync(
            expected: clientTracked,
            state: state,
            onWillEnqueue: editorAppendsTokenBeforeDeliver ? nil : {
                self.unsettledAsyncCommitTokens.append(token)
            },
            completion: { finalOutcome, rolledBackRecord in
                switch finalOutcome.status {
                case .applied, .unchanged:
                    self.unsettledAsyncCommitTokens.removeAll { $0 == token }
                    if finalOutcome.status == .applied {
                        onAppliedHook?()
                    }
                case .failed, .blocked, .conflict, .skipped:
                    guard let idx = self.unsettledAsyncCommitTokens.firstIndex(of: token) else { return }
                    self.unsettledAsyncCommitTokens.removeSubrange(idx...)
                    if let rolledBackRecord {
                        self.clientTracked = rolledBackRecord
                    }
                }
            }
        )
        if let saved = outcome.saved {
            clientTracked = saved
        } else {
            unsettledAsyncCommitTokens.removeAll { $0 == token }
        }
    }

    private func applyStep(_ step: StepAction) throws -> Counterexample? {
        switch step {
        case .commitWhileIOBlocked(let succeed):
            if !ioCurrentlyBlocked {
                undeliveredFailedInCurrentBatch = false
                anyFailureExpectedInNextFlush = false
            }
            gate.holdGate()
            ioCurrentlyBlocked = true
            let ev = nextEV
            nextEV += 0.25
            if !succeed { gate.injectFault(forEV: ev) }
            if !succeed || undeliveredFailedInCurrentBatch {
                undeliveredFailedInCurrentBatch = true
                anyFailureExpectedInNextFlush = true
            }
            enqueueClientAsyncEdit(state: makeState(ev: ev))

        case .releaseIOIntoPreLockWindow:
            gate.releaseGate()
            ioCurrentlyBlocked = false
            store.waitForPendingIO()

        case .enqueueChainedStoreSaveInPreLockWindow(let succeed):
            let ev = nextEV
            nextEV += 0.25
            undeliveredFailureOccurredBeforeChainedSave = undeliveredFailedInCurrentBatch
            writesBeforeChainedSave = gate.writeAttemptsCount
            checkingChainedSave = true
            if !succeed { gate.injectFault(forEV: ev) }
            if !succeed || undeliveredFailedInCurrentBatch {
                undeliveredFailedInCurrentBatch = true
                anyFailureExpectedInNextFlush = true
            }
            try store.enqueueSaveState(identity: identity, state: makeState(ev: ev), chainIfUndeliveredFailure: true) { res in
                self.chainedSaveResult = res
                if case .success(let saved) = res {
                    self.session.rememberExternalSave(saved)
                    self.clientTracked = saved
                    self.hasUnrecordedExternalSave = true
                }
            }
            store.waitForPendingIO()
            if undeliveredFailureOccurredBeforeChainedSave && gate.writeAttemptsCount != writesBeforeChainedSave {
                return Counterexample(invariant: "INV-2 (DependentFailureChaining)", schedule: schedule, detail: "Chained save invoked writeData (\(gate.writeAttemptsCount) vs \(writesBeforeChainedSave)) despite prior undelivered failure on the same photo key.")
            }

        case .syncSaveStateWithProvenanceInWindow(let succeed):
            return try applySyncSaveStateWithProvenance(succeed: succeed)

        case .commitWithReentrantFollowUp(let outerSucceed, let innerSucceed):
            applyCommitWithReentrantFollowUp(outerSucceed: outerSucceed, innerSucceed: innerSucceed)

        case .drainAndDeliver:
            if let ce = drainAll() { return ce }

        case .externalHotReload:
            if store.hasPendingCommits || session.hasPendingCommits {
                if let ce = drainAll() { return ce }
            }
            let extEV = -nextEV
            nextEV += 0.25
            let externalWriter = try MacEditPersistence(directory: storeDir)
            try externalWriter.save(photoURL, state: makeState(ev: extEV))
            let reloaded = try store.readState(for: photoURL)
            let adoptOut = session.adoptExternalReload(expected: clientTracked, reloaded: reloaded)
            if adoptOut.status == .applied || adoptOut.status == .unchanged {
                clientTracked = adoptOut.saved ?? reloaded
            }

        case .undo, .redo:
            return try applyHistoryStep(isUndo: { if case .undo = step { return true }; return false }())
        }
        return nil
    }

    private func applySyncSaveStateWithProvenance(succeed: Bool) throws -> Counterexample? {
        if store.hasPendingCommits || session.hasPendingCommits {
            if let ce = drainAll() { return ce }
        }
        let ev = nextEV
        nextEV += 0.25
        let targetState = makeState(ev: ev)
        if !succeed { gate.injectFault(forEV: ev) }
        let prov = EditProvenance(sourceKind: .agentMCP, sourceNote: "schedule-prov", sourceTimestampMs: 1_000)
        do {
            let saved = try store.saveState(identity: identity, state: targetState, provenance: prov)
            if !succeed {
                return Counterexample(
                    invariant: "INV-1 (LedgerDiskAgreement)",
                    schedule: schedule,
                    detail: "store.saveState(..., provenance:) unexpectedly succeeded despite writeData fault injection."
                )
            }
            session.rememberExternalSave(saved)
            clientTracked = saved
            hasUnrecordedExternalSave = true
        } catch {
            if succeed {
                throw error
            }
        }
        return nil
    }

    private func applyCommitWithReentrantFollowUp(outerSucceed: Bool, innerSucceed: Bool) {
        if !ioCurrentlyBlocked {
            undeliveredFailedInCurrentBatch = false
            anyFailureExpectedInNextFlush = false
        }
        gate.holdGate()
        ioCurrentlyBlocked = true
        let evOuter = nextEV
        let evInner = nextEV + 0.1
        nextEV += 0.5
        if !outerSucceed { gate.injectFault(forEV: evOuter) }
        if !innerSucceed { gate.injectFault(forEV: evInner) }
        let outerWillRunAndSucceed = outerSucceed && !undeliveredFailedInCurrentBatch
        if !outerWillRunAndSucceed {
            undeliveredFailedInCurrentBatch = true
            anyFailureExpectedInNextFlush = true
        }
        enqueueClientAsyncEdit(state: makeState(ev: evOuter)) {
            if !innerSucceed || self.undeliveredFailedInCurrentBatch {
                self.undeliveredFailedInCurrentBatch = true
                self.anyFailureExpectedInNextFlush = true
            }
            self.enqueueClientAsyncEdit(state: makeState(ev: evInner))
        }
    }

    private func applyHistoryStep(isUndo: Bool) throws -> Counterexample? {
        if store.hasPendingCommits || session.hasPendingCommits {
            if let ce = drainAll() { return ce }
        }
        gate.clearFaults()
        let available = isUndo ? session.canUndoPhoto(photoURL) : session.canRedoPhoto(photoURL)
        if available {
            let outs = isUndo ? session.undoPhoto(photoURL) : session.redoPhoto(photoURL)
            if let first = outs.first, first.status == .applied, let saved = first.saved {
                clientTracked = saved
            }
        }
        return nil
    }

    private func drainAll() -> Counterexample? {
        gate.releaseGate()
        ioCurrentlyBlocked = false
        let actualFlushOK = session.flushPendingCommits()
        let expectedFlushOK = !anyFailureExpectedInNextFlush

        if checkingChainedSave {
            if undeliveredFailureOccurredBeforeChainedSave {
                if case .success = chainedSaveResult {
                    return Counterexample(invariant: "INV-2 (DependentFailureChaining)", schedule: schedule, detail: "A chained save enqueued after an undelivered failed commit unexpectedly succeeded instead of chain-failing.")
                }
            }
            checkingChainedSave = false
            undeliveredFailureOccurredBeforeChainedSave = false
            chainedSaveResult = nil
        }

        if actualFlushOK != expectedFlushOK {
            return Counterexample(invariant: "INV-3 (HonestFlushFailureSignal)", schedule: schedule, detail: "flushPendingCommits() returned \(actualFlushOK), expected \(expectedFlushOK) given commit failure outcomes in this batch.")
        }

        anyFailureExpectedInNextFlush = false
        undeliveredFailedInCurrentBatch = false

        if store.hasPendingCommits || session.hasPendingCommits || store.pendingCommitCount != 0 {
            return Counterexample(invariant: "INV-1 (LedgerDiskAgreement)", schedule: schedule, detail: "Pending commit flags remained true after flushPendingCommits() (store=\(store.hasPendingCommits), session=\(session.hasPendingCommits), count=\(store.pendingCommitCount)).")
        }
        return nil
    }

    private func checkQuiescentState() throws -> (findings: [Counterexample], coldDiskState: PhotoEditState?) {
        var findings: [Counterexample] = []
        let coldDiskState = try MacEditPersistence(directory: storeDir).state(for: photoURL)
        let warmDiskState = try store.state(for: photoURL)
        let ledgerState = session.knownRecord(forPath: photoPath)?.state
        let clientState = clientTracked.state

        if coldDiskState != warmDiskState {
            findings.append(Counterexample(invariant: "INV-1 (LedgerDiskAgreement)", schedule: schedule, detail: "Warm cache state (\(formatEV(warmDiskState))) != cold disk state (\(formatEV(coldDiskState)))."))
        }
        if ledgerState != coldDiskState {
            findings.append(Counterexample(invariant: "INV-1 (LedgerDiskAgreement)", schedule: schedule, detail: "Ledger knownRecord (\(formatEV(ledgerState))) != cold disk state (\(formatEV(coldDiskState)))."))
        }
        if clientState != coldDiskState {
            findings.append(Counterexample(invariant: "INV-5 (EditorModelTokenRollbackSync)", schedule: schedule, detail: "EditorModel committedEdit (\(formatEV(clientState))) != persisted disk/ledger state (\(formatEV(coldDiskState))) due to unsettledAsyncCommitTokens truncation before commitEditAsync drains ready failures."))
        }
        return (findings, coldDiskState)
    }

    private func checkUndoRedoInvariant(coldDiskState: PhotoEditState?) throws -> [Counterexample] {
        guard session.canUndoPhoto(photoURL), !hasUnrecordedExternalSave else { return [] }
        let undoOuts = session.undoPhoto(photoURL)
        guard let uFirst = undoOuts.first, uFirst.status == .applied else {
            return [Counterexample(invariant: "INV-4 (UndoRedoSoundness)", schedule: schedule, detail: "canUndoPhoto was true, yet undoPhoto returned \(String(describing: undoOuts.first?.status)).")]
        }
        let diskAfterUndo = try MacEditPersistence(directory: storeDir).state(for: photoURL)
        let ledgerAfterUndo = session.knownRecord(forPath: photoPath)?.state
        if diskAfterUndo != ledgerAfterUndo {
            return [Counterexample(invariant: "INV-4 (UndoRedoSoundness)", schedule: schedule, detail: "After undoPhoto, ledger (\(formatEV(ledgerAfterUndo))) != disk (\(formatEV(diskAfterUndo))).")]
        }
        if !session.canRedoPhoto(photoURL) {
            return [Counterexample(invariant: "INV-4 (UndoRedoSoundness)", schedule: schedule, detail: "canRedoPhoto was false immediately after a successful undoPhoto.")]
        }
        let redoOuts = session.redoPhoto(photoURL)
        guard let rFirst = redoOuts.first, rFirst.status == .applied else {
            return [Counterexample(invariant: "INV-4 (UndoRedoSoundness)", schedule: schedule, detail: "redoPhoto failed after undoPhoto: \(String(describing: redoOuts.first?.status)).")]
        }
        let diskAfterRedo = try MacEditPersistence(directory: storeDir).state(for: photoURL)
        let ledgerAfterRedo = session.knownRecord(forPath: photoPath)?.state
        if diskAfterRedo != coldDiskState || ledgerAfterRedo != coldDiskState {
            return [Counterexample(invariant: "INV-4 (UndoRedoSoundness)", schedule: schedule, detail: "Undo -> Redo did not restore \(formatEV(coldDiskState)) (ledger=\(formatEV(ledgerAfterRedo)), disk=\(formatEV(diskAfterRedo))).")]
        }
        return []
    }
}

func runSchedule(_ schedule: [StepAction], scratchRoot: URL, index: Int, editorAppendsTokenBeforeDeliver: Bool) throws -> [Counterexample] {
    let harness = try ScheduleHarness(schedule: schedule, scratchRoot: scratchRoot, index: index, editorAppendsTokenBeforeDeliver: editorAppendsTokenBeforeDeliver)
    defer { harness.cleanup() }
    return try harness.run()
}

func verifyPreLockPerformSyncAndUnknownFields(scratchRoot: URL) throws -> Counterexample? {
    let dir = scratchRoot.appendingPathComponent("sync-prov-unknown-fields", isDirectory: true)
    let storeDir = dir.appendingPathComponent("Edits", isDirectory: true)
    try FileManager.default.createDirectory(at: storeDir, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: dir) }

    let photoURL = dir.appendingPathComponent("sample.png")
    try Data([0x89, 0x50, 0x4E, 0x47]).write(to: photoURL)
    let identity = try OriginalFileIdentity(photoURL)
    let gate = GateController()
    let store = try MacEditPersistence(directory: storeDir, writeData: { data, url in
        try gate.interceptWrite(data: data, url: url)
    })

    // Seed record + inject unknown wrapper/provenance/state fields in JSON mode (sqlStore == nil).
    _ = try store.saveState(identity: identity, state: makeState(ev: 0.25))
    let editsURL = storeDir.appendingPathComponent("edits.json")
    var root = try JSONSerialization.jsonObject(with: Data(contentsOf: editsURL)) as! [String: Any]
    var records = root["records"] as! [String: Any]
    var rec = records[identity.path] as! [String: Any]
    rec["provenance"] = ["source_kind": "agent_mcp", "source_note": "keep-me", "source_timestamp_ms": 42]
    var stateObj = rec["state"] as! [String: Any]
    stateObj["futureStateMeta"] = "preserve-state"
    rec["state"] = stateObj
    records[identity.path] = rec
    root["records"] = records
    try JSONSerialization.data(withJSONObject: root, options: [.sortedKeys]).write(to: editsURL, options: .atomic)

    let reopened = try MacEditPersistence(directory: storeDir, writeData: { data, url in
        try gate.interceptWrite(data: data, url: url)
    })
    let prov = EditProvenance(sourceKind: .agentMCP, sourceNote: "sync", sourceTimestampMs: 99)
    _ = try reopened.saveState(identity: identity, state: makeState(ev: 0.5), provenance: prov)

    // Pre-lock failure followed by performSync(clearingFailedKeys:) and writeData fault propagation.
    gate.injectFault(forEV: 0.75)
    try reopened.enqueueSaveState(identity: identity, state: makeState(ev: 0.75), chainIfUndeliveredFailure: true)
    reopened.waitForPendingIO()
    gate.injectFault(forEV: 1.0)
    do {
        _ = try reopened.saveState(identity: identity, state: makeState(ev: 1.0), provenance: prov)
        return Counterexample(
            invariant: "INV-1 (LedgerDiskAgreement)",
            schedule: [.syncSaveStateWithProvenanceInWindow(succeed: false)],
            detail: "store.saveState failed to propagate writeData fault in pre-lock window."
        )
    } catch {}
    gate.clearFaults()
    _ = try reopened.saveState(identity: identity, state: makeState(ev: 1.0), provenance: prov)
    _ = reopened.deliverReadyCompletedCommits()
    try reopened.enqueueSaveState(identity: identity, state: makeState(ev: 1.25), chainIfUndeliveredFailure: true)
    guard reopened.flushPendingCommits() else {
        return Counterexample(
            invariant: "INV-3 (HonestFlushFailureSignal)",
            schedule: [.syncSaveStateWithProvenanceInWindow(succeed: true)],
            detail: "enqueueSaveState after performSync(clearingFailedKeys:) failed unexpectedly."
        )
    }

    let finalRoot = try JSONSerialization.jsonObject(with: Data(contentsOf: editsURL)) as? [String: Any]
    let finalRec = (finalRoot?["records"] as? [String: Any])?[identity.path] as? [String: Any]
    let preservedProv = (finalRec?["provenance"] as? [String: Any])?["source_note"] as? String
    let preservedMeta = (finalRec?["state"] as? [String: Any])?["futureStateMeta"] as? String
    guard preservedProv == "keep-me", preservedMeta == "preserve-state",
          try MacEditPersistence(directory: storeDir).state(for: photoURL)?.settings.exposure == 1.25 else {
        return Counterexample(
            invariant: "INV-1 (LedgerDiskAgreement)",
            schedule: [.syncSaveStateWithProvenanceInWindow(succeed: true)],
            detail: "JSON-mode saveState/enqueueSaveState failed to preserve pre-existing provenance/unknown fields or latest state."
        )
    }
    return nil
}

func generateSchedules(maxSteps: Int) -> [[StepAction]] {
    let alphabet: [StepAction] = [
        .commitWhileIOBlocked(succeed: true),
        .commitWhileIOBlocked(succeed: false),
        .releaseIOIntoPreLockWindow,
        .enqueueChainedStoreSaveInPreLockWindow(succeed: true),
        .enqueueChainedStoreSaveInPreLockWindow(succeed: false),
        .syncSaveStateWithProvenanceInWindow(succeed: true),
        .syncSaveStateWithProvenanceInWindow(succeed: false),
        .commitWithReentrantFollowUp(outerSucceed: true, innerSucceed: true),
        .commitWithReentrantFollowUp(outerSucceed: true, innerSucceed: false),
        .drainAndDeliver,
        .externalHotReload,
        .undo,
        .redo,
    ]

    func isIOBlocked(_ prefix: [StepAction]) -> Bool {
        var blocked = false
        for action in prefix {
            switch action {
            case .commitWhileIOBlocked, .commitWithReentrantFollowUp:
                blocked = true
            case .releaseIOIntoPreLockWindow, .drainAndDeliver, .externalHotReload, .undo, .redo:
                blocked = false
            case .enqueueChainedStoreSaveInPreLockWindow, .syncSaveStateWithProvenanceInWindow:
                break
            }
        }
        return blocked
    }

    func isSensibleNext(_ prefix: [StepAction], _ next: StepAction) -> Bool {
        let last = prefix.last
        switch next {
        case .releaseIOIntoPreLockWindow:
            if case .commitWhileIOBlocked = last { return true }
            return false
        case .enqueueChainedStoreSaveInPreLockWindow:
            switch last {
            case .releaseIOIntoPreLockWindow?, .enqueueChainedStoreSaveInPreLockWindow?:
                return true
            default:
                return false
            }
        case .syncSaveStateWithProvenanceInWindow:
            guard !isIOBlocked(prefix) else { return false }
            switch last {
            case .releaseIOIntoPreLockWindow?, .drainAndDeliver?, .externalHotReload?, .undo?, .redo?:
                return true
            default:
                return false
            }
        case .drainAndDeliver:
            switch last {
            case nil, .drainAndDeliver?, .externalHotReload?, .undo?, .redo?:
                return false
            default:
                return true
            }
        case .undo, .redo:
            return !prefix.isEmpty
        default:
            return true
        }
    }

    var all: [[StepAction]] = []
    var frontier: [[StepAction]] = [[]]
    for _ in 1...max(1, maxSteps) {
        var nextFrontier: [[StepAction]] = []
        for prefix in frontier {
            for candidate in alphabet where isSensibleNext(prefix, candidate) {
                let extended = prefix + [candidate]
                nextFrontier.append(extended)
                all.append(extended)
            }
        }
        frontier = nextFrontier
    }
    return all
}

@main
struct ScheduleVerifierMain {
    static func main() {
        var maxSteps = 3
        var jsonMode = false
        let args = Array(CommandLine.arguments.dropFirst())
        var idx = 0
        while idx < args.count {
            switch args[idx] {
            case "--max-steps":
                guard idx + 1 < args.count, let parsed = Int(args[idx + 1]), parsed >= 1, parsed <= 5 else {
                    fputs("error: --max-steps requires an integer in 1...5\n", stderr)
                    exit(2)
                }
                maxSteps = parsed
                idx += 2
            case "--json":
                jsonMode = true
                idx += 1
            case "-h", "--help":
                print("Usage: check-edit-commit-schedules [--max-steps 1..5] [--json]")
                exit(0)
            default:
                fputs("error: unknown argument '\(args[idx])'\n", stderr)
                exit(2)
            }
        }

        let repoRoot = URL(fileURLWithPath: ProcessInfo.processInfo.environment["ROOT"] ?? FileManager.default.currentDirectoryPath)
        let editorAppendsTokenBeforeDeliver = detectEditorModelAppendBeforeDeliverOrder(repoRoot: repoRoot)
        let schedules = generateSchedules(maxSteps: maxSteps)
        let scratch = URL(fileURLWithPath: NSTemporaryDirectory(), isDirectory: true)
            .appendingPathComponent("rawlab-formal-schedules-\(getpid())-\(UUID().uuidString)", isDirectory: true)

        let t0 = CFAbsoluteTimeGetCurrent()
        do {
            try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: scratch) }

            var shortestByInvariant: [String: Counterexample] = [:]
            if let syncFailure = try verifyPreLockPerformSyncAndUnknownFields(scratchRoot: scratch) {
                shortestByInvariant[syncFailure.invariant] = syncFailure
            }
            for (i, schedule) in schedules.enumerated() {
                let ces = try runSchedule(schedule, scratchRoot: scratch, index: i, editorAppendsTokenBeforeDeliver: editorAppendsTokenBeforeDeliver)
                for ce in ces where shortestByInvariant[ce.invariant] == nil {
                    shortestByInvariant[ce.invariant] = ce
                }
            }

            let elapsedMs = round((CFAbsoluteTimeGetCurrent() - t0) * 1000.0)
            let orderedInvariants = [
                "INV-1 (LedgerDiskAgreement)",
                "INV-2 (DependentFailureChaining)",
                "INV-3 (HonestFlushFailureSignal)",
                "INV-4 (UndoRedoSoundness)",
                "INV-5 (EditorModelTokenRollbackSync)",
            ]
            let failures = orderedInvariants.compactMap { shortestByInvariant[$0] }
            reportResult(failures: failures, orderedInvariants: orderedInvariants, maxSteps: maxSteps, checkedSchedules: schedules.count, elapsedMs: elapsedMs, jsonMode: jsonMode)
        } catch {
            fputs("ERROR: Verifier threw unexpected error: \(error)\n", stderr)
            exit(2)
        }
    }

    private static func reportResult(failures: [Counterexample], orderedInvariants: [String], maxSteps: Int, checkedSchedules: Int, elapsedMs: Double, jsonMode: Bool) {
        if !failures.isEmpty {
            if jsonMode {
                let violations: [[String: Any]] = failures.map { ["invariant": $0.invariant, "counterexample": $0.schedule.map(\.description), "detail": $0.detail] }
                let payload: [String: Any] = ["ok": false, "max_steps": maxSteps, "checked_schedules": checkedSchedules, "elapsed_ms": elapsedMs, "violations": violations]
                let data = (try? JSONSerialization.data(withJSONObject: payload, options: [.prettyPrinted, .sortedKeys])) ?? Data()
                print(String(decoding: data, as: UTF8.self))
            } else {
                fputs("FAIL: \(failures.count) invariant(s) violated across \(checkedSchedules) schedules (\(Int(elapsedMs)) ms):\n", stderr)
                for ce in failures {
                    fputs("\n[\(ce.invariant)] Shortest counterexample (\(ce.schedule.count) step(s)):\n", stderr)
                    for (stepIdx, step) in ce.schedule.enumerated() { fputs("  \(stepIdx + 1). \(step.description)\n", stderr) }
                    fputs("  Reason: \(ce.detail)\n", stderr)
                }
            }
            exit(1)
        }
        if jsonMode {
            let payload: [String: Any] = ["ok": true, "max_steps": maxSteps, "checked_schedules": checkedSchedules, "elapsed_ms": elapsedMs, "invariants": orderedInvariants]
            let data = (try? JSONSerialization.data(withJSONObject: payload, options: [.prettyPrinted, .sortedKeys])) ?? Data()
            print(String(decoding: data, as: UTF8.self))
        } else {
            print("PASS: Verified all \(checkedSchedules) bounded schedules (max_steps=\(maxSteps)) in \(Int(elapsedMs)) ms against INV-1..INV-5.")
        }
        exit(0)
    }
}
