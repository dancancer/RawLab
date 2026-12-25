#if os(macOS)
import Combine
import Foundation

/// 「选择物体」要下载的识别模型。
public final class ObjectMaskModelPackage: @unchecked Sendable {
    public let manager: AIModelPackageManager
    private let lock = NSLock()
    private var isIntact = false
    private var stateObserver: AnyCancellable?

    public init(manager: AIModelPackageManager) {
        self.manager = manager
        stateObserver = manager.$state.dropFirst().sink { [weak self] state in
            if !state.isInstalled {
                self?.lock.withLock { self?.isIntact = false }
            }
        }
    }

    /// 每次启动后第一次使用前核对全部内容：权重坏掉时 Core ML 会让整个应用退出，核心拦不住。在后台线程上调用。
    public func directory() throws -> URL {
        guard let directory = manager.store.installedPackageURL(), let entries = manager.store.descriptor?.entries else {
            lock.withLock { isIntact = false }
            throw ObjectMaskFailure.modelMissing
        }
        return try lock.withLock {
            if isIntact { return directory }
            for entry in entries where entry.kind == .file {
                let file = directory.appendingPathComponent(entry.path)
                guard try AIModelPackageStore.sha256File(at: file, cancellation: AIModelInstallCancellation()) == entry.sha256 else {
                    DispatchQueue.main.async { [manager] in manager.discardDamagedPackage() }
                    throw ObjectMaskFailure.modelMissing
                }
            }
            isIntact = true
            return directory
        }
    }
}
#endif
