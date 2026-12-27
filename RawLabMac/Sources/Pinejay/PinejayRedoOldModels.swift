import Foundation
import RawLabKit

/// 老照片重修面板的三步流程。
enum PinejayRedoOldStep: Int, CaseIterable, Equatable, Sendable {
    case pick = 0
    case trial = 1
    case batch = 2

    var title: String {
        switch self {
        case .pick: return L10n.text("挑照片")
        case .trial: return L10n.text("试一张")
        case .batch: return L10n.text("整批重修")
        }
    }
}

/// 感光度下限档位（400 / 800 / 1600 / 3200，默认 1600）。
enum PinejayRedoOldISOMin: Int, CaseIterable, Identifiable, Codable, Sendable {
    case iso400 = 400
    case iso800 = 800
    case iso1600 = 1600
    case iso3200 = 3200

    var id: Int { rawValue }
    var label: String { "ISO \(rawValue)+" }
}

/// 老照片筛选条件（默认：五年前为止、ISO 1600 以上、不限星标、只要还没修过的、只要 RAW）。
struct PinejayRedoOldFilter: Equatable, Sendable {
    var maxYear: Int
    var isoMin: PinejayRedoOldISOMin = .iso1600
    var starredOnly: Bool = false
    var uneditedOnly: Bool = true

    init(
        maxYear: Int = PinejayRedoOldFilter.defaultMaxYear(),
        isoMin: PinejayRedoOldISOMin = .iso1600,
        starredOnly: Bool = false,
        uneditedOnly: Bool = true
    ) {
        self.maxYear = maxYear
        self.isoMin = isoMin
        self.starredOnly = starredOnly
        self.uneditedOnly = uneditedOnly
    }

    static func defaultMaxYear(now: Date = Date(), calendar: Calendar = .current) -> Int {
        calendar.component(.year, from: now) - 5
    }

    static func availableYears(now: Date = Date(), calendar: Calendar = .current) -> [Int] {
        let current = calendar.component(.year, from: now)
        let floor = min(1995, current - 30)
        return Array((floor...current).reversed())
    }

    func queryItems() -> [URLQueryItem] {
        var items = [
            URLQueryItem(name: "has_raw", value: "true"),
            URLQueryItem(name: "date_to", value: "\(maxYear)-12-31"),
            URLQueryItem(name: "iso_min", value: String(isoMin.rawValue))
        ]
        if starredOnly {
            items.append(URLQueryItem(name: "starred", value: "true"))
        }
        if uneditedOnly {
            items.append(URLQueryItem(name: "edited", value: "false"))
        }
        return items
    }
}

/// 老照片重修列表里的单张条目。
struct PinejayRedoOldItem: Identifiable, Equatable, Sendable {
    enum Status: Equatable, Sendable {
        case waiting
        case downloading(received: Int64, total: Int64)
        case rendering
        case saving
        case succeeded(notice: String?)
        case failed(reason: String)
        case notDone

        var isFinished: Bool {
            switch self {
            case .succeeded, .failed, .notDone: return true
            case .waiting, .downloading, .rendering, .saving: return false
            }
        }

        var isCompletedWork: Bool {
            if case .succeeded = self { return true }
            return false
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
            case .rendering: return L10n.text("AI 降噪渲染中")
            case .saving: return L10n.text("正在写回松鸦")
            case .succeeded: return L10n.text("完成")
            case .failed: return L10n.text("失败")
            case .notDone: return L10n.text("没做")
            }
        }
    }

    let id: Int
    let photo: PinejayPhotoItem
    var fileName: String
    var iso: Int?
    var cameraName: String?
    var status: Status = .waiting

    var displayName: String {
        if !fileName.isEmpty { return fileName }
        if let taken = photo.takenDateString, !taken.isEmpty {
            return "\(taken) (#\(id))"
        }
        return "#\(id)"
    }
}

/// “试一张”阶段的状态机。
enum PinejayRedoOldTrialState: Equatable, Sendable {
    case idle
    case downloading(received: Int64, total: Int64)
    case preparingAI(phase: Int, completed: UInt64, total: UInt64)
    case renderingCrop
    case ready
    case cancelled
    case failed(String)

    var isBusy: Bool {
        switch self {
        case .downloading, .preparingAI, .renderingCrop: return true
        default: return false
        }
    }

    var statusText: String {
        switch self {
        case .idle:
            return L10n.text("选择一张照片试用 AI 降噪并对比局部效果。")
        case .downloading(let received, let total):
            if total > 0 {
                let pct = Int((Double(min(received, total)) / Double(total) * 100).rounded(.down))
                return L10n.format("正在下载原图 %@%%…", String(pct))
            }
            return L10n.text("正在下载原图…")
        case .preparingAI(let phase, let completed, let total):
            let base: String
            switch phase {
            case 2: base = L10n.text("正在处理 RAW 噪声")
            case 3: base = L10n.text("正在处理颜色噪声")
            case 4: base = L10n.text("正在保存 AI 结果")
            default: base = L10n.text("正在准备 AI 降噪")
            }
            return total > 0 ? "\(base) · \(completed)/\(total)" : base
        case .renderingCrop:
            return L10n.text("正在生成 100% 局部对比…")
        case .ready:
            return L10n.text("拖动中间分割线对比降噪前后，在小图上点选或拖动可查看其他区域。")
        case .cancelled:
            return L10n.text("已取消试用。")
        case .failed(let reason):
            return reason
        }
    }
}

// MARK: - 最近一批撤销记录（按 libraryID 落盘，关掉软件再开也能撤销，只留最近一批）

struct PinejayRedoOldUndoEntry: Codable, Equatable, Sendable, Identifiable {
    var id: String { fingerprint }
    let photoID: Int
    let fileID: Int
    let fileName: String
    let fingerprint: String
    let writtenVersion: Int
    let writtenEpoch: String
    let wasUneditedBefore: Bool
    let priorStateJSON: String?
    let priorUnknownSlicesJSON: String?
    let priorSummary: PinejayEditSummary?
    var undone: Bool = false
}

struct PinejayRedoOldBatchRecord: Codable, Equatable, Sendable {
    let batchID: UUID
    let libraryID: String
    let createdAt: TimeInterval
    let strength: Double
    var entries: [PinejayRedoOldUndoEntry]

    var pendingUndoCount: Int {
        entries.filter { !$0.undone }.count
    }

    var hasUndoableEntries: Bool {
        pendingUndoCount > 0
    }
}

struct PinejayRedoOldUndoSkippedItem: Identifiable, Equatable, Sendable {
    let id: String
    let photoID: Int
    let fileName: String
    let reason: String
}

struct PinejayRedoOldUndoOutcome: Equatable, Sendable {
    var revertedCount: Int
    var skippedModified: [PinejayRedoOldUndoSkippedItem]
    var failedItems: [PinejayRedoOldUndoSkippedItem]
    var interruptedReason: String? = nil
}

/// 持久化最近一批老照片重修记录（与 `PinejaySyncStore` 共用根目录并按 `libraryID` 隔离）。
final class PinejayRedoOldBatchStore: @unchecked Sendable {
    private let rootDirectory: URL
    private let lock = NSLock()

    init(directory: URL = PinejaySyncStore.defaultDirectory) {
        self.rootDirectory = directory
    }

    func recordURL(for libraryID: String) -> URL {
        rootDirectory
            .appendingPathComponent(PinejaySyncStore.sanitize(libraryID), isDirectory: true)
            .appendingPathComponent("redo-old-last-batch.json")
    }

    func load(libraryID: String) -> PinejayRedoOldBatchRecord? {
        guard !libraryID.isEmpty else { return nil }
        let url = recordURL(for: libraryID)
        return lock.withLock {
            guard let data = try? Data(contentsOf: url),
                  let record = try? JSONDecoder().decode(PinejayRedoOldBatchRecord.self, from: data),
                  record.libraryID == libraryID else {
                return nil
            }
            return record
        }
    }

    func save(_ record: PinejayRedoOldBatchRecord) {
        guard !record.libraryID.isEmpty else { return }
        let url = recordURL(for: record.libraryID)
        lock.withLock {
            try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            if let data = try? encoder.encode(record) {
                try? data.write(to: url, options: .atomic)
            }
        }
    }

    func clear(libraryID: String) {
        guard !libraryID.isEmpty else { return }
        let url = recordURL(for: libraryID)
        lock.withLock {
            try? FileManager.default.removeItem(at: url)
        }
    }
}

// MARK: - 只打开 AI 降噪并设强度（别的参数一字不变）

enum PinejayRedoOldEditBuilder {
    static func clampedStrength(_ value: Double) -> Double {
        guard value.isFinite else { return 100.0 }
        return min(100.0, max(0.0, value))
    }

    /// 校验原图与编辑模式是否支持 AI 降噪。
    static func validateAISupport(originalURL: URL, settings: Adjustments) throws {
        if RenderEngine.isRasterInput(originalURL) {
            throw PinejayBatchJobError.notRawForAI
        }
        if settings.isHDREditing {
            let info = try? HDRSourceInfo.probeRAW(originalURL, processing: settings.processing.core)
            guard RenderEngine.isHDRCameraAICandidate(info: info, settings: settings) else {
                throw PinejayBatchJobError.unsupportedCameraFormatForAI
            }
            return
        }
        if RenderEngine.isNormalX3f(originalURL, settings: settings) {
            throw PinejayBatchJobError.unsupportedCameraFormatForAI
        }
    }

    /// 在现有编辑上仅打开 AI 降噪并设强度；未修过时用 RawLab 默认效果加 AI 降噪。
    static func applyingAIDenoise(
        to existingState: PhotoEditState?,
        originalURL: URL,
        strength: Double,
        defaults: UserDefaults = .standard
    ) throws -> PhotoEditState {
        let clamped = clampedStrength(strength)
        if var existing = existingState {
            try validateAISupport(originalURL: originalURL, settings: existing.settings)
            if existing.settings.isHDREditing {
                existing.settings.activeAIDenoise = true
            } else {
                existing.settings.aiDenoiseEnabled = true
                existing.settings.aiDenoiseStrength = clamped
            }
            return existing
        }

        if RenderEngine.isRasterInput(originalURL) {
            throw PinejayBatchJobError.notRawForAI
        }
        var settings = try RenderEngine.defaultSettings(for: originalURL, sourceIsHDR: false, defaults: defaults)
        try validateAISupport(originalURL: originalURL, settings: settings)
        settings.aiDenoiseEnabled = true
        settings.aiDenoiseStrength = clamped
        return PhotoEditState(settings: settings, filmID: "")
    }
}
