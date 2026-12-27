import Foundation
import RawLabKit

/// 松鸦相册/旅行批量导出的目标（普通相册、自动相册、待修、旅行）。
enum PinejayAlbumExportTarget: Equatable, Hashable, Sendable, Identifiable {
    case album(id: Int, title: String, totalHint: Int, isTodo: Bool, isAuto: Bool)
    case trip(title: String, from: String, to: String, totalHint: Int)

    var id: String {
        switch self {
        case .album(let id, _, _, _, _): return "album:\(id)"
        case .trip(_, let from, let to, _): return "trip:\(from)..\(to)"
        }
    }

    var title: String {
        switch self {
        case .album(_, let title, _, let isTodo, _):
            return isTodo ? PinejayBrowseCategory.todo.title : title
        case .trip(let title, _, _, _):
            return title
        }
    }

    var totalHint: Int {
        switch self {
        case .album(_, _, let hint, _, _): return hint
        case .trip(_, _, _, let hint): return hint
        }
    }

    var queryItems: [URLQueryItem] {
        switch self {
        case .album(let id, _, _, _, _):
            return [
                URLQueryItem(name: "album_id", value: String(id)),
                URLQueryItem(name: "sort", value: "album")
            ]
        case .trip(_, let from, let to, _):
            return [
                URLQueryItem(name: "date_from", value: from),
                URLQueryItem(name: "date_to", value: to)
            ]
        }
    }

    var isTodo: Bool {
        if case .album(_, _, _, let isTodo, _) = self { return isTodo }
        return false
    }
}

/// 持久化到 `UserDefaults` 的松鸦相册批量导出选项（记住上次选的）。
struct PinejayAlbumExportOptions: Codable, Equatable, Sendable {
    var format: ExportFormat = .jpeg
    var adaptiveJPEG: Bool = false
    var longEdge: Int? = nil
    var jpegQuality: Int = ExportJPEGQuality.defaultQuality
    var outputSharpening: OutputSharpening = .off
    var tiffCompression: TiffCompression = .deflate
    var exportColorSpace: ExportColorSpace = .sRGB
    var includeLocation: Bool = false
    var includeSerialNumbers: Bool = false
    var editedOnly: Bool = true
    var outputDirectoryPath: String? = nil

    var outputDirectory: URL? {
        get {
            guard let outputDirectoryPath, !outputDirectoryPath.isEmpty else { return nil }
            return URL(fileURLWithPath: outputDirectoryPath, isDirectory: true)
        }
        set {
            outputDirectoryPath = newValue?.path
        }
    }

    static let defaultsKey = "pinejay.albumExport.options.v1"

    static func load(from defaults: UserDefaults = .standard) -> PinejayAlbumExportOptions {
        guard let data = defaults.data(forKey: defaultsKey),
              let decoded = try? JSONDecoder().decode(PinejayAlbumExportOptions.self, from: data) else {
            return PinejayAlbumExportOptions()
        }
        return decoded
    }

    func save(to defaults: UserDefaults = .standard) {
        if let data = try? JSONEncoder().encode(self) {
            defaults.set(data, forKey: Self.defaultsKey)
        }
    }
}

/// 相册导出任务里的单张条目状态。
struct PinejayAlbumExportItem: Identifiable, Equatable, Sendable {
    enum Status: Equatable, Sendable {
        case waiting
        case downloading(received: Int64, total: Int64)
        case exporting
        case succeeded(outputURL: URL, notice: String?)
        case skippedVideo
        case failed(reason: String)
        case notDone

        var isFinished: Bool {
            switch self {
            case .succeeded, .skippedVideo, .failed, .notDone: return true
            case .waiting, .downloading, .exporting: return false
            }
        }

        var isCompletedWork: Bool {
            switch self {
            case .succeeded, .skippedVideo: return true
            default: return false
            }
        }

        var title: String {
            switch self {
            case .waiting: return L10n.text("等待")
            case .downloading(let received, let total):
                if total > 0 {
                    let pct = Int((Double(min(received, total)) / Double(total) * 100).rounded(.down))
                    return L10n.format("下载中 %@%%", String(pct))
                }
                return L10n.text("下载中")
            case .exporting: return L10n.text("导出中")
            case .succeeded: return L10n.text("完成")
            case .skippedVideo: return L10n.text("视频，已跳过")
            case .failed: return L10n.text("失败")
            case .notDone: return L10n.text("没做")
            }
        }
    }

    let id: Int
    let photo: PinejayPhotoItem
    var fileName: String
    var isVideo: Bool
    var isEdited: Bool
    var status: Status = .waiting

    var displayName: String {
        if !fileName.isEmpty { return fileName }
        if let taken = photo.takenDateString, !taken.isEmpty {
            return "\(taken) (#\(id))"
        }
        return "#\(id)"
    }
}

/// 相册导出任务的总体阶段（复用共用批量任务阶段）。
typealias PinejayAlbumExportPhase = PinejayBatchJobPhase

/// 相册批量导出的领域错误与人话映射（委托共用批量任务错误映射）。
enum PinejayAlbumExportError: Error, LocalizedError, Equatable, Sendable {
    case unsupportedNewerEdit
    case destinationNotWritable
    case diskFull

    var errorDescription: String? {
        switch self {
        case .unsupportedNewerEdit:
            return L10n.text("这份编辑来自更新版本的 RawLab，当前版本无法导出。")
        case .destinationNotWritable:
            return L10n.text("写不进目标文件夹，请检查文件夹权限或重新选择。")
        case .diskFull:
            return L10n.text("磁盘空间不够，已停止导出。请清理空间后再试。")
        }
    }

    static func humanReadableReason(for error: Error) -> String {
        if let exportErr = error as? PinejayAlbumExportError {
            return exportErr.localizedDescription
        }
        if case PinejayBatchJobError.unsupportedNewerEdit = error {
            return PinejayAlbumExportError.unsupportedNewerEdit.localizedDescription
        }
        if case PinejayAPIError.noSupportedFile = error {
            return L10n.text("这张照片没有可导出的原图。")
        }
        if PinejayBatchJobError.isDiskFull(error) {
            return PinejayAlbumExportError.diskFull.localizedDescription
        }
        return PinejayBatchJobError.humanReadableReason(for: error)
    }

    static func isTransientNetworkError(_ error: Error) -> Bool {
        PinejayBatchJobError.isTransientNetworkError(error)
    }

    static func isAuthOrLibraryError(_ error: Error) -> Bool {
        PinejayBatchJobError.isAuthOrLibraryError(error)
    }

    static func isDiskFull(_ error: Error) -> Bool {
        PinejayBatchJobError.isDiskFull(error)
    }
}
