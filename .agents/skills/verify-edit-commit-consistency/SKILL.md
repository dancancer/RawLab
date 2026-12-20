---
name: verify-edit-commit-consistency
description: "Exhaustively model-check bounded thread/queue schedules of RawLabKit's async edit persistence and optimistic history ledger (EditRegistryStore, AdjustmentHistoryLedger, EditTransferSession). Use whenever modifying Shared/RawLabKit/Store/EditRegistryStore.swift, Shared/RawLabKit/Store/AdjustmentHistoryLedger.swift, Shared/RawLabKit/Transfer/AdjustmentTransferSession.swift, Shared/RawLabKit/Store/EditPersistence.swift, Shared/RawLabKit/Store/MacEditPersistence.swift, or RawLabMac/Sources/Editor/Model/EditorModel+ExternalReload.swift."
---

# Verify Async Edit Commit & Ledger Consistency

## Property and Harm

- **Property:** Across every bounded interleaving of optimistic async edits (`commitEditAsync` / `enqueueSaveState`), background `ioQueue` successes and failures (including failures completing in the pre-lock TOCTOU window before main-thread delivery and re-entrant edits inside completion callbacks), external store hot-reloads (`adoptExternalReload`), and undo/redo transitions, draining pending commits always leaves the optimistic ledger (`AdjustmentHistoryLedger.knownRecord`), client-tracked committed state, undo/redo history, and on-disk `edits.json` identical, without writing dependent edits over an undelivered failed base or masking flush failures.
- **Harm if broken:** Silent split-brain between the editor's in-memory state and persisted `Edits/` storage — either clobbering disk with an adjustment delta built on a failed base while the UI rolls back (ghost edits on reopen), or showing an adjustment as saved in the UI when disk never recorded it (silent user data loss).

## Tool Choice

No standalone formal model checker natively verifies Swift 6 + Grand Central Dispatch (`DispatchQueue` / `NSLock`). Instead of checking only a hand-transcribed shadow model that can silently drift from Swift edits, this skill compiles and runs an **exhaustive breadth-first bounded schedule explorer (`ScheduleVerifier.swift`) directly against the real `RawLabKit` module** using deterministic `writeData` I/O gates and main-queue delivery boundaries. Because BFS explores schedules in increasing step length (`1..K`), any violation returns a **shortest counterexample trace** in repo terms.

## Coverage Record & Sync Commit

- **Last verified sync commit:** `5ca2b5b76` (PR-4 base + `INV-5` `onWillEnqueue` fix)
- **Covered files and entry points:**
  - [`Shared/RawLabKit/Store/EditRegistryStore.swift`](../../../Shared/RawLabKit/Store/EditRegistryStore.swift) — `enqueueCommit` (`chainIfUndeliveredFailure`, `failedPathsInQueue`, `QueuedPathFailure.blockThroughSequence`, pre-lock `ioCompleted && !delivered` scan), `deliverCompletedCommits` (`activeDeliveryFailureStates`), `deliverReadyCompletedCommits`, `flushPendingCommits`, `performSync` (`clearingFailedKeys`).
  - [`Shared/RawLabKit/Store/AdjustmentHistoryLedger.swift`](../../../Shared/RawLabKit/Store/AdjustmentHistoryLedger.swift) — `beginOptimisticEdit`, `confirmInFlightCommit`, `rollbackInFlightCommitsLIFO`, `record`, `applyHistory`.
  - [`Shared/RawLabKit/Transfer/AdjustmentTransferSession.swift`](../../../Shared/RawLabKit/Transfer/AdjustmentTransferSession.swift) — `EditTransferSession.commitEditAsync` (`onWillEnqueue` hook invoked after `deliverReadyCompletedCommits()` + `.enqueued`), `adoptExternalReload`, `undoPhoto`, `redoPhoto`, `flushPendingCommits`.
  - [`Shared/RawLabKit/Store/EditPersistence.swift`](../../../Shared/RawLabKit/Store/EditPersistence.swift) / [`Shared/RawLabKit/Store/MacEditPersistence.swift`](../../../Shared/RawLabKit/Store/MacEditPersistence.swift) — `MacEditPersistence.enqueueSaveState`, `saveState(..., provenance:)`, `performSaveStateCore`, `EditRecordCodec.mergingUnknownFields`, `readState`, `save`.
  - [`RawLabMac/Sources/Editor/Model/EditorModel+AdjustmentHistory.swift`](../../../RawLabMac/Sources/Editor/Model/EditorModel+AdjustmentHistory.swift) — `commitAdjustmentAsync` (`onWillEnqueue` registration of `unsettledAsyncCommitTokens` and `pendingMigrationClearToken`), LIFO tail truncation, and `committedEdit` rollback protocol.

When `git diff 5ca2b5b76 -- Shared/RawLabKit/Store/EditRegistryStore.swift Shared/RawLabKit/Store/AdjustmentHistoryLedger.swift Shared/RawLabKit/Transfer/AdjustmentTransferSession.swift Shared/RawLabKit/Store/EditPersistence.swift Shared/RawLabKit/Store/MacEditPersistence.swift` is non-empty, you MUST run this verifier. Move the sync commit hash above forward **only** after confirming that `ScheduleVerifier.swift` still faithfully exercises every commit/delivery/reload branch in the modified code and passes.

## Run the Check

Run one command from the repository root:

```bash
.agents/skills/verify-edit-commit-consistency/scripts/check-edit-commit-schedules
```

Optional flags:

- `--max-steps 3` (default `3`, exploring all `1..3`-step schedules across in-flight queuing, pre-lock failure windows, re-entrant completion commits, external reloads, drain boundaries, and undo/redo reversibility in ~1–2s once `RawLabKit` is warm; pass `--max-steps 4` for deeper exhaustive sweeps).
- `--json` to emit machine-readable verification telemetry.

## Checked Invariants

1. **`INV-1 LedgerDiskAgreement`:** After `flushPendingCommits()`, `store.hasPendingCommits == false`, `session.hasPendingCommits == false`, `store.pendingCommitCount == 0`, and a fresh cold disk reader (`MacEditPersistence(directory:).state(for:)`) matches both the warm cache (`store.state(for:)`) and `session.knownRecord(forPath:)?.state`.
2. **`INV-2 DependentFailureChaining`:** Whenever an async commit fails I/O before main-thread delivery, any subsequent commit enqueued with `chainIfUndeliveredFailure: true` (whether while I/O is still running or during the `ioCompleted && !delivered` TOCTOU window) is blocked before calling `writeData` and rolled back LIFO.
3. **`INV-3 HonestFlushFailureSignal`:** `flushPendingCommits()` returns `false` if and only if at least one commit delivered during its dynamic extent (including commits drained inside a re-entrant completion callback) failed.
4. **`INV-4 UndoRedoSoundness`:** On every drained schedule where `canUndoPhoto` holds without an unrecorded external write superseding history head, `undoPhoto` followed by `redoPhoto` preserves exact ledger-to-disk equality at each transition and restores the pre-undo state.
5. **`INV-5 EditorModelTokenRollbackSync`:** `EditorModel+AdjustmentHistory.swift`'s `unsettledAsyncCommitTokens` / `committedEdit` callback protocol stays equal to persisted disk/ledger state across overlapping and pre-delivery failed commits.

### `INV-5` Fix Status (Resolved via `onWillEnqueue`)

At `64f720da4`, `INV-5` failed on a race in `RawLabMac/Sources/Editor/Model/EditorModel+AdjustmentHistory.swift`: `unsettledAsyncCommitTokens.append(commitToken)` and `pendingMigrationClearToken = clearToken` ran *before* `session.commitEditAsync(...)` called `backend.deliverReadyCompletedCommits()`, so an already-`ioCompleted` prior failure delivered inside `commitEditAsync` wiped out the newly appended `commitToken` and caused subsequent I/O failures to drop rollback.

This is now fixed: `EditTransferSession.commitEditAsync` in `Shared/RawLabKit/Transfer/AdjustmentTransferSession.swift` accepts `onWillEnqueue: (() -> Void)? = nil` and invokes it once right after `deliverReadyCompletedCommits()` and `beginOptimisticEdit` enter `.enqueued` (before `enqueueEdited` / `saveEdited`), and `EditorModel.commitAdjustmentAsync` registers `unsettledAsyncCommitTokens`, `pendingMigrationClearToken`, and baseline captures inside `onWillEnqueue`. `ScheduleVerifier.swift` structurally verifies this ordering via `detectEditorModelAppendBeforeDeliverOrder(repoRoot:)`, and `INV-1` through `INV-5` all pass across bounded schedules.

## Telling a Real Bug from a Verifier / Modeling Error

- **Real product bug:** `INV-1`, `INV-2`, `INV-3`, or `INV-4` fails after a change to `Shared/RawLabKit/`, and the printed shortest counterexample trace reproduces through public `AdjustmentTransferSession` / `MacEditPersistence` APIs without mocking internal private state. Do **not** weaken the invariant to make it pass.
- **Verifier drift / harness error:** Compilation fails because a public `RawLabKit` signature was intentionally renamed, or `clientTracked` in `ScheduleVerifier.swift` no longer mirrors how `EditorModel` consumes `(outcome, rollbackRecord)` from `commitEditAsync` after an intentional API contract redesign. Update `ScheduleVerifier.swift` to match the new public contract, prove it still catches a scratch break (for example disabling `chainIfUndeliveredFailure`), and then advance the sync commit.

## Scope, Bounds, and What Is Left Out

- **Verified scope:** Single-photo and re-entrant multi-step schedules up to bound `K = 3` (or user-supplied `--max-steps K`) over real `EditRegistryStore<MacEditSchema>`, `MacEditPersistence` JSON registry backend (`sqlStore == nil`, including synchronous `saveState(..., provenance:)` `performSync(clearingFailedKeys:)` and JSON-mode `EditRecordCodec.mergingUnknownFields` unknown-field/provenance preservation), `AdjustmentTransferSession`, and `AdjustmentHistoryLedger`.
- **Assumptions & exclusions:**
  - Exercises the pure-Swift `EditRegistryStore` async queue and atomic `writeData` closure directly (`RawLabCoreBackends.editStore == nil`); SQLite-backed `EditRecordCodec.provenanceDictionary` / `provenance(for:)` / `ensurePreAgentBaselineSnapshot` paths (`sqlStore != nil`) are covered separately by `EditRecordPersistenceTests` and `EditSnapshotsAndReferenceTests`, while C++ SQLite WAL file locking (`lutools/src/domain/store/edit_store_sqlite.cpp`) and OS `flock` cross-process contention are covered by CTest (`edit_store_sqlite_tests`).
  - Assumes `DispatchQueue.main` callbacks and `EditorModel` mutations run on the main actor (matching RawLabMac's `@MainActor` contract), while `EditRegistryStore.ioQueue` runs concurrently in the background.
