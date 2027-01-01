import RawLabKit
import AppKit
import Darwin
import Foundation

struct PhotoContentChangedDecision: Equatable, Sendable {
    let adoptPrevious: Bool
    let applyToRemaining: Bool
}

final class BatchContentCheckCancelFlag: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false

    var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return cancelled
    }

    func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }
}

extension EditorModel {
    static let cloudOpenQueue = DispatchQueue(
        label: "com.rawlab.mac.cloud-open",
        qos: .userInitiated,
        attributes: .concurrent
    )

    static func defaultIsCloudOnlyPhoto(_ url: URL) -> Bool {
        let resolved = url.resolvingSymlinksInPath().standardizedFileURL.path
        var st = stat()
        guard stat(resolved, &st) == 0 else { return false }
        return (st.st_flags & UInt32(SF_DATALESS)) != 0
    }

    static func defaultMaterializeCloudOnlyPhoto(_ url: URL) throws {
        // 先提示系统开始取回 iCloud 文件，再借协调读取触发各类云盘占位文件下载到本地。
        try? FileManager.default.startDownloadingUbiquitousItem(at: url)
        var coordinatorError: NSError?
        var readError: Error?
        let coordinator = NSFileCoordinator(filePresenter: nil)
        coordinator.coordinate(readingItemAt: url, options: [], error: &coordinatorError) { coordinatedURL in
            do {
                let handle = try FileHandle(forReadingFrom: coordinatedURL)
                defer { try? handle.close() }
                _ = try handle.read(upToCount: 1)
            } catch {
                readError = error
            }
        }
        if let readError { throw readError }
        if let coordinatorError { throw coordinatorError }
    }

    /// 仅按了“沿用”或“不沿用”才作数；对话框被系统中止等其他返回值按没选处理（不动旧记录）。
    static func parseContentChangedAlertResponse(_ response: NSApplication.ModalResponse) -> Bool? {
        switch response {
        case .alertFirstButtonReturn:
            return true
        case .alertSecondButtonReturn:
            return false
        default:
            return nil
        }
    }

    private func promptContentChangedOnOpen(_ url: URL) -> PhotoContentChangedDecision? {
        if let prompt = confirmContentChangedDecision {
            return prompt(url)
        }
        guard let app = NSApp, app.windows.contains(where: \.isVisible) else {
            return nil
        }
        let alert = NSAlert()
        alert.alertStyle = .informational
        alert.messageText = L10n.text("沿用之前的调整？")
        alert.informativeText = L10n.text("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。")
        alert.addButton(withTitle: L10n.text("沿用"))
        alert.addButton(withTitle: L10n.text("不沿用"))
        alert.showsSuppressionButton = true
        alert.suppressionButton?.title = L10n.text("其余照片也这样处理")
        guard let adopt = Self.parseContentChangedAlertResponse(alert.runModal()) else {
            return nil
        }
        return PhotoContentChangedDecision(
            adoptPrevious: adopt,
            applyToRemaining: alert.suppressionButton?.state == .on
        )
    }

    private func promptBatchContentChangedDecision(count: Int, urls: [URL]) -> Bool? {
        if let prompt = confirmBatchContentChangedDecision {
            return prompt(count, urls)
        }
        guard let app = NSApp, app.windows.contains(where: \.isVisible) else {
            return nil
        }
        let alert = NSAlert()
        alert.alertStyle = .informational
        alert.messageText = L10n.format("有 %@ 张照片的内容变了", String(count))
        alert.informativeText = L10n.text("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。")
        alert.addButton(withTitle: L10n.text("沿用"))
        alert.addButton(withTitle: L10n.text("不沿用"))
        return Self.parseContentChangedAlertResponse(alert.runModal())
    }

    /// 打开照片前处理“同位置照片内容已变”（`needs_decision`）。
    /// 返回 `true` 表示没有可见窗口未做选择，调用方应按没有调整打开且不动旧记录。
    func resolvePhotoIdentityBeforeOpen(
        _ url: URL,
        store: MacEditPersistence,
        preResolved: MacPhotoIdentityResolution? = nil
    ) throws -> Bool {
        let resolution = try preResolved ?? store.inspectPhotoIdentity(for: url, allowCloudDownload: true)
        guard resolution.needsDecision else { return false }
        guard let decision = promptContentChangedOnOpen(url) else {
            return true
        }
        if decision.applyToRemaining {
            store.setSessionContentChangedDecision(decision.adoptPrevious)
        }
        let fp = resolution.currentFingerprint.isEmpty ? nil : resolution.currentFingerprint
        _ = try store.applyContentChangedDecision(
            for: url,
            currentFingerprint: fp,
            adoptPrevious: decision.adoptPrevious
        )
        return false
    }

    /// 批量导出与同步到多张公用：先在后台查出哪些照片内容变了，若有则在主线程只问一次，再回后台写回决断。
    func resolveBatchContentChangedIfNeeded(
        urls: [URL],
        on queue: DispatchQueue,
        isCancelled: @escaping @Sendable () -> Bool = { false },
        completion: @escaping () -> Void
    ) {
        var seen = Set<String>()
        var uniqueURLs: [URL] = []
        for url in urls {
            let key = url.resolvingSymlinksInPath().standardizedFileURL.path
            if seen.insert(key).inserted {
                uniqueURLs.append(url)
            }
        }
        guard !uniqueURLs.isEmpty else {
            completion()
            return
        }
        let store: MacEditPersistence
        if let existing = editStore {
            store = existing
        } else if let opened = try? MacEditPersistence(directory: editDirectory, diagnostics: DiagnosticCenter.appErrorDiagnostics) {
            activateEditStore(opened)
            store = opened
        } else {
            completion()
            return
        }

        queue.async { [weak self] in
            var pending: [(url: URL, fingerprint: String)] = []
            for url in uniqueURLs {
                if isCancelled() { return }
                if let res = try? store.inspectPhotoIdentity(for: url, allowCloudDownload: true),
                   res.needsDecision {
                    pending.append((url: url, fingerprint: res.currentFingerprint))
                }
            }
            if isCancelled() { return }
            guard !pending.isEmpty else {
                DispatchQueue.main.async {
                    if !isCancelled() { completion() }
                }
                return
            }
            DispatchQueue.main.async { [weak self] in
                guard let self, !isCancelled() else { return }
                guard let adopt = self.promptBatchContentChangedDecision(
                    count: pending.count,
                    urls: pending.map(\.url)
                ) else {
                    completion()
                    return
                }
                queue.async {
                    for item in pending {
                        if isCancelled() { return }
                        let fp = item.fingerprint.isEmpty ? nil : item.fingerprint
                        _ = try? store.applyContentChangedDecision(
                            for: item.url,
                            currentFingerprint: fp,
                            adoptPrevious: adopt
                        )
                    }
                    DispatchQueue.main.async {
                        if !isCancelled() { completion() }
                    }
                }
            }
        }
    }
}
