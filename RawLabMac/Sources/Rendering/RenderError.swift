import RawLabKit
import Foundation

enum RenderError: LocalizedError, BatchRenderError {
    case failed(String)
    case outputIO
    case analogLicenseRequired
    case aiNotReady(String)
    case aiFailed(String)
    case aiCancelled
    case cancelled

    var isAICancelled: Bool { if case .aiCancelled = self { return true }; return false }
    var isCancelled: Bool { if case .cancelled = self { return true }; return false }
    var isOutputIO: Bool { if case .outputIO = self { return true }; return false }

    var errorDescription: String? {
        switch self {
        case .failed(let text): return text
        case .aiNotReady(let text): return text
        case .aiFailed(let text): return text
        case .aiCancelled: return L10n.text("AI 降噪已取消。")
        case .cancelled: return ""
        case .outputIO: return L10n.text("无法写入成片，请检查输出位置和剩余空间。")
        case .analogLicenseRequired:
            return L10n.text("当前配方暂时无法导出。")
        }
    }

    static func displayImage(_ status: sony2fuji_status) -> RenderError {
        switch status {
        case SONY2FUJI_STATUS_UNSUPPORTED:
            return .failed(L10n.text("请选择不透明的 SDR 图像：8 位 JPEG、PNG、TIFF、HEIF，或 16 位 RGB PNG、TIFF。"))
        case SONY2FUJI_STATUS_IO_ERROR:
            return .failed(L10n.text("无法读取照片，请检查文件和访问权限。"))
        case SONY2FUJI_STATUS_OUT_OF_MEMORY:
            return .failed(L10n.text("内存不足，无法解码普通图片。"))
        default:
            return .failed(L10n.format("无法解码普通图片：%@", String(cString: sony2fuji_status_message(status))))
        }
    }

    static func processing(
        _ status: sony2fuji_status,
        input: URL? = nil,
        look: URL? = nil,
        output: URL? = nil,
        session: OpaquePointer? = nil,
        unsupportedReason: sony2fuji_unsupported_reason? = nil
    ) -> RenderError {
        switch status {
        case SONY2FUJI_STATUS_CANCELLED:
            return .cancelled
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR:
            return .outputIO
        case SONY2FUJI_STATUS_LICENSE_REQUIRED:
            return .analogLicenseRequired
        case SONY2FUJI_STATUS_IO_ERROR:
            return .failed(L10n.text("无法读取或写入文件，请检查路径和访问权限。"))
        case SONY2FUJI_STATUS_OUT_OF_MEMORY:
            return .failed(L10n.text("内存不足，无法完成处理。请关闭其他照片或缩小导出尺寸后重试。"))
        case SONY2FUJI_STATUS_UNSUPPORTED:
            let resolvedReason = unsupportedReason ?? session.map { sony2fuji_session_get_unsupported_reason($0) }
            if resolvedReason == SONY2FUJI_UNSUPPORTED_FORCE_GPU {
                return .failed(L10n.text("当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。"))
            }
            return .failed(L10n.text("不支持此照片、外观或处理方式。请检查文件兼容性和处理设置。"))
        case SONY2FUJI_STATUS_INVALID_ARGUMENT:
            if let input, let output, aliases(input, output) || look.map({ aliases($0, output) }) == true {
                return .failed(L10n.text("不能覆盖原始文件。"))
            }
            return .failed(L10n.text("参数或输出路径无效。"))
        default:
            let detail = session.map { String(cString: sony2fuji_session_get_processing_error($0)) } ?? ""
            let reason = detail.isEmpty ? String(cString: sony2fuji_status_message(status)) : detail
            return .failed(L10n.format("处理失败：%@", reason))
        }
    }

    static func aliases(_ source: URL, _ destination: URL) -> Bool {
        if source.resolvingSymlinksInPath().standardizedFileURL == destination.resolvingSymlinksInPath().standardizedFileURL {
            return true
        }
        guard let sourceAttributes = try? FileManager.default.attributesOfItem(atPath: source.path),
              let destinationAttributes = try? FileManager.default.attributesOfItem(atPath: destination.path),
              let sourceDevice = sourceAttributes[.systemNumber] as? NSNumber,
              let destinationDevice = destinationAttributes[.systemNumber] as? NSNumber,
              let sourceFile = sourceAttributes[.systemFileNumber] as? NSNumber,
              let destinationFile = destinationAttributes[.systemFileNumber] as? NSNumber else { return false }
        return sourceDevice == destinationDevice && sourceFile == destinationFile
    }
}
