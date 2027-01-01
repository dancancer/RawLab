import Foundation
import os

// 协调 Mac 端编辑库的后台每日备份：启动后低优先级队列执行一次，跨天后的首次保存再执行一次。
final class EditStoreBackupCoordinator: @unchecked Sendable {
    private let queue = DispatchQueue(label: "com.rawlab.mac.edit-store-backup", qos: .background)
    private let lock = NSLock()
    private var enabled = false
    private var inFlight = false
    private var settledDay: String?
    private var dateProvider: @Sendable () -> Date = { Date() }
    private var onBackupExecuted: (@Sendable (CoreEditStoreBackupResult?, Bool) -> Void)?
    private var onPossibleRecovery: (@Sendable () -> Void)?

    func setOnPossibleRecovery(_ handler: (@Sendable () -> Void)?) {
        lock.lock()
        onPossibleRecovery = handler
        lock.unlock()
    }

    func notifyPossibleRecovery() {
        lock.lock()
        let handler = onPossibleRecovery
        lock.unlock()
        handler?()
    }

    private static func localDayString(from date: Date) -> String {
        let comps = Calendar.current.dateComponents([.year, .month, .day], from: date)
        return String(format: "%04d-%02d-%02d", comps.year ?? 0, comps.month ?? 0, comps.day ?? 0)
    }

    func start(
        store: CoreEditStoreInstance,
        diagnostics: ErrorDiagnostics?,
        onDiagnostic: ((String) -> Void)?,
        logger: Logger,
        dateProvider: @escaping @Sendable () -> Date = { Date() },
        onExecuted: (@Sendable (CoreEditStoreBackupResult?, Bool) -> Void)? = nil
    ) {
        lock.lock()
        enabled = true
        self.dateProvider = dateProvider
        self.onBackupExecuted = onExecuted
        let day = Self.localDayString(from: dateProvider())
        guard !inFlight else {
            lock.unlock()
            return
        }
        inFlight = true
        lock.unlock()

        dispatchBackup(
            store: store,
            day: day,
            diagnostics: diagnostics,
            onDiagnostic: onDiagnostic,
            logger: logger
        )
    }

    func notifySaveSucceeded(
        store: CoreEditStoreInstance,
        diagnostics: ErrorDiagnostics?,
        onDiagnostic: ((String) -> Void)?,
        logger: Logger
    ) {
        lock.lock()
        guard enabled, !inFlight else {
            lock.unlock()
            return
        }
        let day = Self.localDayString(from: dateProvider())
        guard settledDay != day else {
            lock.unlock()
            return
        }
        inFlight = true
        lock.unlock()

        dispatchBackup(
            store: store,
            day: day,
            diagnostics: diagnostics,
            onDiagnostic: onDiagnostic,
            logger: logger
        )
    }

    func waitForPendingBackup() {
        queue.sync {}
    }

    private func dispatchBackup(
        store: CoreEditStoreInstance,
        day: String,
        diagnostics: ErrorDiagnostics?,
        onDiagnostic: ((String) -> Void)?,
        logger: Logger
    ) {
        queue.async { [weak self] in
            guard let self else { return }
            let ranOnMain = Thread.isMainThread
            var outcome: CoreEditStoreBackupResult?
            do {
                outcome = try store.backupIfDue()
            } catch {
                let message = "Edit store daily backup failed: \(error.localizedDescription)"
                logger.warning("\(message, privacy: .public)")
                diagnostics?.record(error as NSError, operation: .editPersistence, stage: "dailyBackup")
                onDiagnostic?(message)
            }

            if let outcome {
                if outcome.edits.status == "failed" {
                    let message = "Edits daily backup failed: \(outcome.edits.error)"
                    logger.warning("\(message, privacy: .public)")
                    let err = NSError(
                        domain: "com.rawlab.mac.store.backup",
                        code: 1,
                        userInfo: [NSLocalizedDescriptionKey: outcome.edits.error]
                    )
                    diagnostics?.record(err, operation: .editPersistence, stage: "dailyBackup.edits")
                    onDiagnostic?(message)
                }
                if outcome.presets.status == "failed" {
                    let message = "Presets daily backup failed: \(outcome.presets.error)"
                    logger.warning("\(message, privacy: .public)")
                    let err = NSError(
                        domain: "com.rawlab.mac.store.backup",
                        code: 2,
                        userInfo: [NSLocalizedDescriptionKey: outcome.presets.error]
                    )
                    diagnostics?.record(err, operation: .editPersistence, stage: "dailyBackup.presets")
                    onDiagnostic?(message)
                }
            }

            self.lock.lock()
            let callback = self.onBackupExecuted
            // 仅在当天已成功备份、已存在或失败时标记当天结束；空库或未改动则等待后续保存再试。
            if let status = outcome?.edits.status {
                if status == "created" || status == "already_exists" || status == "failed" {
                    self.settledDay = day
                }
            } else {
                self.settledDay = day
            }
            self.inFlight = false
            self.lock.unlock()

            callback?(outcome, ranOnMain)
        }
    }
}

public extension MacEditPersistence {
    func takeRecoveryNotice() -> CoreEditStoreRecoveryNotice? {
        try? sqlStore?.takeRecoveryNotice()
    }

    // 后台线程取出恢复提示，避免通知序号跳变时在主线程等待跨进程文件锁。
    func takeRecoveryNoticeAsync(
        completion: @escaping @Sendable (CoreEditStoreRecoveryNotice?, Bool) -> Void
    ) {
        guard let sqlStore else {
            completion(nil, Thread.isMainThread)
            return
        }
        DispatchQueue.global(qos: .utility).async {
            let ranOnMain = Thread.isMainThread
            let notice = try? sqlStore.takeRecoveryNotice()
            completion(notice, ranOnMain)
        }
    }

    func startDailyBackup(
        dateProvider: @escaping @Sendable () -> Date = { Date() },
        onExecuted: (@Sendable (CoreEditStoreBackupResult?, Bool) -> Void)? = nil
    ) {
        guard let sqlStore else { return }
        backupCoordinator.start(
            store: sqlStore,
            diagnostics: diagnostics,
            onDiagnostic: onDiagnostic,
            logger: Self.logger,
            dateProvider: dateProvider,
            onExecuted: onExecuted
        )
    }

    func waitForPendingBackup() {
        backupCoordinator.waitForPendingBackup()
    }

    func setOnPossibleRecovery(_ handler: (@Sendable () -> Void)?) {
        backupCoordinator.setOnPossibleRecovery(handler)
    }

    internal func notifyPossibleRecovery() {
        backupCoordinator.notifyPossibleRecovery()
    }

    internal func notifySuccessfulSaveForDailyBackup(_ sqlStore: CoreEditStoreInstance) {
        backupCoordinator.notifySaveSucceeded(
            store: sqlStore,
            diagnostics: diagnostics,
            onDiagnostic: onDiagnostic,
            logger: Self.logger
        )
    }
}
