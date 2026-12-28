import Foundation

public enum SubjectMaskFailure: Error, Equatable, Sendable {
    case noSubject
    case unsupportedDevice
    case maskTooLarge
    case stackFull
    case outdated
    case outOfMemory
    case failed

    /// 各端只有“本机不支持”的说法不同，由调用方给出。
    public func message(unsupportedDevice: String) -> String {
        switch self {
        case .noSubject: return L10n.text("没有找到明显的主体。")
        case .unsupportedDevice: return unsupportedDevice
        case .maskTooLarge: return L10n.text("主体轮廓太复杂，蒙版超出大小上限。")
        case .stackFull: return L10n.text("蒙版数据已达上限，请先删除不用的蒙版。")
        case .outdated: return L10n.text("照片设置已变化，请重新选择主体。")
        case .outOfMemory: return L10n.text("可用内存不够。请关掉一些应用后再试。")
        case .failed: return L10n.text("选择主体失败，请重试。")
        }
    }
}

public enum SubjectMaskState {
    case idle
    case running(SubjectMaskRequest)
    case failed(SubjectMaskFailure)
}

/// 一次识别的身份，也是取消开关。界面在主线程取消，识别在后台线程检查。
public final class SubjectMaskRequest: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    private var cancelRunning: (() -> Void)?

    public init() {}

    public var isCancelled: Bool { lock.withLock { cancelled } }

    public func cancel() {
        lock.withLock {
            cancelled = true
            cancelRunning?()
        }
    }

    public func checkCancellation() throws {
        if isCancelled { throw CancellationError() }
    }

    /// 登记怎样中断正在跑的识别；已经取消时直接抛错，不再开始。
    public func onCancel(_ action: @escaping () -> Void) throws {
        try lock.withLock {
            if cancelled { throw CancellationError() }
            cancelRunning = action
        }
    }
}

public extension Adjustments {
    /// 局部蒙版的坐标在镜头校正之后、裁剪旋转透视之前，识别用的图也必须停在这一步。
    func subjectMaskInputSettings() -> Adjustments {
        var neutral = stage4NeutralSettings()
        neutral.geometry = nil
        return neutral
    }
}
