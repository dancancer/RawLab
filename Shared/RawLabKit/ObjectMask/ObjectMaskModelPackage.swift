import Combine
import Foundation

/// 「选择物体」要下载的识别模型。
public final class ObjectMaskModelPackage: @unchecked Sendable {
    public static var defaultStorageRoot: URL {
        AIModelPackageStore.defaultStorageRoot
            .deletingLastPathComponent()
            .appendingPathComponent("ObjectMask", isDirectory: true)
    }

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

    public static func makeConfigured(
        storageRoot: URL = defaultStorageRoot,
        descriptor: AIModelPackageDescriptor?,
        allowLoopbackHTTP: Bool = false,
        isRuntimeSupported: @escaping () -> Bool = { true },
        postInstallWarmup: (@Sendable (URL, AIModelInstallCancellation) throws -> Void)? = nil
    ) -> ObjectMaskModelPackage {
        let store = AIModelPackageStore(
            storageRoot: storageRoot,
            descriptor: descriptor,
            allowLoopbackHTTP: allowLoopbackHTTP,
            resumePartialDownloads: true,
            excludeFromBackup: true
        )
        let manager = AIModelPackageManager(
            store: store,
            isRuntimeSupported: isRuntimeSupported,
            postInstallWarmup: postInstallWarmup
        )
        return ObjectMaskModelPackage(manager: manager)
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

public extension ObjectSelectState.Hint {
    func text(modelState: AIModelPackageState) -> String {
        switch self {
        case .modelMissing: return modelState.objectMaskText
        case .preparing: return L10n.text("正在准备照片…可以先画框。")
        case .draw: return L10n.text("贴着物体拖一个框，把它整个圈进去。也可以直接点物体。")
        case .finding: return L10n.text("正在识别物体…")
        case .correct: return L10n.text("点没选上的地方会加上，点多选的地方会去掉。")
        case .stillWrong: return L10n.text("还是不对？可以重新画框，或者退回到开头，直接点物体。")
        case .refining: return L10n.text("正在处理边缘…")
        case .notice(let notice): return notice.text
        }
    }
}

public extension ObjectSelectState.Notice {
    var text: String {
        switch self {
        case .nothingFound: return L10n.text("这里没有找到清楚的物体。换个地方点，或拖一个框把它圈进去。")
        case .edgesNotRefined: return L10n.text("这次的边缘没有修细，可以用画笔修整。")
        case .photoChanged: return L10n.text("照片设置已变化，请重新选择物体。")
        case .tooManyPoints: return L10n.text("点已经够多了。先按「完成」，再用画笔修改。")
        case .failed: return L10n.text("选择物体失败，请重试。")
        case .unsupported: return L10n.text("此设备不支持选择物体。")
        case .maskTooLarge: return L10n.text("物体轮廓太复杂，蒙版超出大小上限。")
        case .outOfMemory: return L10n.text("可用内存不够。请关掉一些应用后再试。")
        case .stackFull: return L10n.text("蒙版数据已达上限，请先删除不用的蒙版。")
        }
    }
}

public extension AIModelPackageState {
    var objectMaskText: String {
        switch self {
        case .downloading(let done, let total):
            return L10n.format("正在下载识别模型… %@ / %@ MB", AIModelPackageError.formatProgressMegabytes(done),
                               AIModelPackageError.formatMegabytes(total))
        case .verifying, .installing: return L10n.text("正在检查并安装识别模型…")
        // 装好以后文件坏了也走这里。
        case .failed(.memberVerificationFailed, _, _): return L10n.text("下载的文件不完整，已删除。请重新下载。")
        case .failed(let error, _, _): return error.localizedMessage
        case .notInstalled(let bytes, _), .cancelled(let bytes, _):
            return L10n.format("使用「%@」要先下载识别模型，约 %@ MB，只需下载一次。", L10n.text("选择物体"),
                               AIModelPackageError.formatMegabytes(bytes))
        case .installed(_, _, let removeError?): return removeError.localizedMessage
        case .installed(_, let bytes, _): return "\(AIModelPackageError.formatMegabytes(bytes)) MB"
        case .unavailable: return L10n.text("选择物体失败，请重试。")
        }
    }
}

public extension AIModelPackageError {
    var localizedMessage: String {
        switch self {
        case .networkUnavailable:
            return L10n.text("无法连接网络，请检查网络后重试。")
        case .expensiveNetworkUnavailable:
            return L10n.text("当前网络可能按流量计费。")
        case .networkTimeout:
            return L10n.text("下载超时，请检查网络后重试。")
        case .httpNotFound:
            return L10n.text("服务器上暂未找到模型文件（HTTP 404），请稍后重试或更新应用。")
        case .httpStatus(let code):
            return L10n.format("下载失败（HTTP %@），请稍后重试。", String(code))
        case .insufficientDiskSpace(let requiredBytes, _):
            return L10n.format("磁盘可用空间不足，至少需要约 %@ MB。", Self.formatMegabytes(requiredBytes))
        case .diskFull:
            return L10n.text("磁盘可用空间不足，请清理空间后重试。")
        case .archiveSizeMismatch:
            return L10n.text("下载的模型文件大小与校验信息不符，已清除临时文件，请重试。")
        case .archiveDigestMismatch:
            return L10n.text("下载的模型文件校验失败，已清除临时文件，请重试。")
        case .memberVerificationFailed, .archiveExtractionFailed:
            return L10n.text("模型压缩包校验失败，已清除临时文件，请重试。")
        case .insecureURL:
            return L10n.text("模型下载地址不安全，已阻止下载。")
        case .cancelled:
            return L10n.text("已取消下载 AI 降噪模型。")
        case .removeFailed:
            return L10n.text("无法删除已下载的模型文件，请重试。")
        case .invalidCatalog, .networkError, .fileSystemError:
            return L10n.text("下载或安装模型失败，请重试。")
        }
    }

    var macLocalizedMessage: String { localizedMessage }
}
