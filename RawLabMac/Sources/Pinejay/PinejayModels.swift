import Foundation
import RawLabKit

enum PinejayCacheLimitGB: Int, CaseIterable, Identifiable, Sendable {
    case gb5 = 5
    case gb10 = 10
    case gb20 = 20
    case gb50 = 50

    var id: Int { rawValue }
    var bytes: Int64 { Int64(rawValue) * 1_073_741_824 }
    var label: String { "\(rawValue) GB" }

    static func parse(_ raw: Int) -> Self {
        Self(rawValue: raw) ?? .gb10
    }
}

enum PinejayAPIError: Error, LocalizedError, Equatable, Sendable {
    case invalidServerURL
    case desktopTokenModeUnsupported
    case serverTooOld
    case externalHTTPBlocked
    case crossOriginRejected
    case diskFull
    case unauthorized
    case forbidden
    case libraryChanged
    case wrongPassword
    case tooManyAttempts(retryAfter: Int?)
    case folderOffline
    case fileMissing
    case fileChanged
    case semanticUnavailable(reason: String?)
    case photoNotReady
    case fingerprintMismatch(expected: String, actual: String)
    case noSupportedFile
    case serverError(status: Int, code: String?, message: String)
    case network(String)
    case invalidResponse

    var errorDescription: String? {
        switch self {
        case .invalidServerURL:
            return L10n.text("请输入正确的松鸦地址（http:// 或 https://）。")
        case .desktopTokenModeUnsupported:
            return L10n.text("桌面版松鸦暂不支持连接，请连接设置了密码的松鸦服务。")
        case .serverTooOld:
            return L10n.text("当前松鸦版本过旧，请先更新松鸦后再试。")
        case .externalHTTPBlocked:
            return L10n.text("无法通过明文 HTTP 连接外网域名，请改用 https:// 或局域网 IP 地址。")
        case .crossOriginRejected:
            return L10n.text("松鸦返回了跨站点或降级跳转地址，为保护令牌已拦截。")
        case .diskFull:
            return L10n.text("本机磁盘空间不足，无法下载原图，请先清理空间。")
        case .unauthorized:
            return L10n.text("松鸦登录已失效，请在设置或侧栏重新连接。")
        case .forbidden:
            return L10n.text("没有权限访问这张照片。")
        case .libraryChanged:
            return L10n.text("当前连接的松鸦图库已切换，已停止发送旧图库的请求。")
        case .wrongPassword:
            return L10n.text("密码不正确，请重新输入。")
        case .tooManyAttempts(let retry):
            if let retry, retry > 0 {
                return L10n.format("密码尝试次数过多，请 %@ 秒后再试。", String(retry))
            }
            return L10n.text("密码尝试次数过多，请稍后再试。")
        case .folderOffline:
            return L10n.text("这个文件夹现在没有连上，只能看缩略图，无法下载原图编辑。")
        case .fileMissing:
            return L10n.text("松鸦磁盘上找不到这张照片的原文件。")
        case .fileChanged:
            return L10n.text("这张照片在磁盘上已被改动，松鸦尚未重新索引，请稍后再试。")
        case .semanticUnavailable(let reason):
            if reason == "preparing" {
                return L10n.text("松鸦正在准备“用一句话找图”，请稍后再试。")
            }
            return L10n.text("请在松鸦设置里开启“用一句话找图”。")
        case .photoNotReady:
            return L10n.text("松鸦还没有分析完这张照片，请稍后再试。")
        case .fingerprintMismatch:
            return L10n.text("下载的原图指纹核对不通过，文件可能已变动或下载不完整，请重试。")
        case .noSupportedFile:
            return L10n.text("这张照片没有可供下载的原文件。")
        case .serverError(_, _, let message):
            return message
        case .network(let detail):
            return L10n.format("无法连接到松鸦：%@", detail)
        case .invalidResponse:
            return L10n.text("松鸦返回了无法识别的数据。")
        }
    }
}

struct PinejayErrorEnvelope: Decodable, Sendable {
    struct Body: Decodable, Sendable {
        let code: String
        let message: String
        let details: Details?
    }
    struct Details: Decodable, Sendable {
        let retryAfter: Int?
        let parameter: String?
        let reason: String?
        enum CodingKeys: String, CodingKey {
            case retryAfter = "retry_after"
            case parameter
            case reason
        }
    }
    let error: Body

    /// 松鸦对不存在的接口只回这句原文（code 和“照片不存在”是同一个），说明它的版本太旧。只用来比对，不显示。
    static func isUnknownAddress(code: String?, message: String?) -> Bool {
        code == "not_found" && message == "没有这个地址"
    }
}

struct PinejaySessionInfo: Decodable, Equatable, Sendable {
    let authenticated: Bool
    let mode: String
}

struct PinejayLoginResponse: Decodable, Equatable, Sendable {
    let authenticated: Bool
    let token: String?
}

struct PinejayLibraryFeatures: Decodable, Equatable, Sendable {
    let semanticSearch: String?
    let people: String?

    enum CodingKeys: String, CodingKey {
        case semanticSearch = "semantic_search"
        case people
    }

    init(semanticSearch: String? = nil, people: String? = nil) {
        self.semanticSearch = semanticSearch
        self.people = people
    }
}

struct PinejayLibraryInfo: Decodable, Equatable, Sendable {
    let version: String
    let platform: String
    let libraryID: String
    let photos: Int
    let starred: Int
    let albums: Int
    var todoAlbumID: Int?
    var features: PinejayLibraryFeatures? = nil

    enum CodingKeys: String, CodingKey {
        case version, platform, photos, starred, albums, features
        case libraryID = "library_id"
        case todoAlbumID = "todo_album_id"
    }
}

struct PinejayFolder: Decodable, Identifiable, Hashable, Sendable {
    let id: Int
    let path: String
    let rawName: String?
    let photos: Int
    let coverPhotoID: Int?
    let coverThumbURL: String?
    let status: String
    let message: String?

    var name: String {
        if let rawName, !rawName.isEmpty { return rawName }
        let last = URL(fileURLWithPath: path).lastPathComponent
        return last.isEmpty ? path : last
    }

    var isOffline: Bool { status == "offline" }

    enum CodingKeys: String, CodingKey {
        case id, path, photos, status, message
        case rawName = "name"
        case coverPhotoID = "cover_photo_id"
        case coverThumbURL = "cover_thumb_url"
    }
}

struct PinejayFoldersResponse: Decodable, Sendable {
    let folders: [PinejayFolder]
}

struct PinejayFolderChild: Decodable, Identifiable, Hashable, Sendable {
    let name: String
    let dir: String
    let photos: Int
    let directPhotos: Int
    let hasChildren: Bool
    let coverPhotoID: Int?
    let coverThumbURL: String?

    var id: String { dir }

    enum CodingKeys: String, CodingKey {
        case name, dir, photos
        case directPhotos = "direct_photos"
        case hasChildren = "has_children"
        case coverPhotoID = "cover_photo_id"
        case coverThumbURL = "cover_thumb_url"
    }
}

struct PinejayFolderChildrenResponse: Decodable, Equatable, Sendable {
    let folderID: Int
    let dir: String
    let status: String
    let photos: Int
    let directPhotos: Int
    let children: [PinejayFolderChild]

    var isOffline: Bool { status == "offline" }

    enum CodingKeys: String, CodingKey {
        case dir, status, photos, children
        case folderID = "folder_id"
        case directPhotos = "direct_photos"
    }
}

struct PinejayAlbum: Decodable, Identifiable, Hashable, Sendable {
    let id: Int
    let title: String
    var photos: Int
    let notFound: Int?
    let coverPhotoID: Int?
    var isAuto: Bool = false

    enum CodingKeys: String, CodingKey {
        case id, title, photos, filters
        case notFound = "not_found"
        case coverPhotoID = "cover_photo_id"
    }

    init(
        id: Int,
        title: String,
        photos: Int,
        notFound: Int? = nil,
        coverPhotoID: Int? = nil,
        isAuto: Bool = false
    ) {
        self.id = id
        self.title = title
        self.photos = photos
        self.notFound = notFound
        self.coverPhotoID = coverPhotoID
        self.isAuto = isAuto
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(Int.self, forKey: .id)
        title = try c.decode(String.self, forKey: .title)
        photos = try c.decode(Int.self, forKey: .photos)
        notFound = try c.decodeIfPresent(Int.self, forKey: .notFound)
        coverPhotoID = try c.decodeIfPresent(Int.self, forKey: .coverPhotoID)
        isAuto = c.contains(.filters) && ((try? c.decodeNil(forKey: .filters)) == false)
    }
}

struct PinejayAlbumsResponse: Decodable, Sendable {
    let albums: [PinejayAlbum]
}

struct PinejayTrip: Decodable, Identifiable, Hashable, Sendable {
    let title: String
    let from: String
    let to: String
    let photos: Int
    let coverPhotoID: Int?

    var id: String { "\(from)..\(to)" }

    enum CodingKeys: String, CodingKey {
        case title, from, to, photos
        case coverPhotoID = "cover_photo_id"
    }
}

struct PinejayTripsResponse: Decodable, Sendable {
    let trips: [PinejayTrip]
}

struct PinejayPhotoTaken: Decodable, Hashable, Sendable {
    let at: String?
    let source: String?
    let inferred: Bool?
}

struct PinejayPhotoItem: Decodable, Identifiable, Hashable, Sendable {
    let id: Int
    let taken: PinejayPhotoTaken?
    let width: Int?
    let height: Int?
    let adjusted: Bool
    let edited: Bool
    let starred: Bool
    let available: Bool
    let hasRaw: Bool
    let burst: Int
    let description: String?
    let smallURL: String?
    let thumbURL: String?
    let previewURL: String?
    let placeName: String?
    var isVideo: Bool = false

    var gridThumbURL: String? { smallURL ?? thumbURL }

    /// 列表项的缩略图或预览地址带 `view=edited` 说明松鸦已收到修好的成片。
    var hasUploadedEditedRender: Bool {
        [smallURL, thumbURL, previewURL].compactMap { $0 }.contains { $0.contains("view=edited") }
    }

    var takenDateString: String? {
        guard let at = taken?.at, at.count >= 10 else { return nil }
        return String(at.prefix(10))
    }

    enum CodingKeys: String, CodingKey {
        case id, taken, width, height, adjusted, edited, starred, available, burst, description, video
        case hasRaw = "has_raw"
        case smallURL = "small_url"
        case thumbURL = "thumb_url"
        case previewURL = "preview_url"
        case placeName = "place_name"
    }

    init(
        id: Int,
        taken: PinejayPhotoTaken? = nil,
        width: Int? = nil,
        height: Int? = nil,
        adjusted: Bool = false,
        edited: Bool = false,
        starred: Bool = false,
        available: Bool = true,
        hasRaw: Bool = false,
        burst: Int = 0,
        description: String? = nil,
        smallURL: String? = nil,
        thumbURL: String? = nil,
        previewURL: String? = nil,
        placeName: String? = nil,
        isVideo: Bool = false
    ) {
        self.id = id
        self.taken = taken
        self.width = width
        self.height = height
        self.adjusted = adjusted
        self.edited = edited
        self.starred = starred
        self.available = available
        self.hasRaw = hasRaw
        self.burst = burst
        self.description = description
        self.smallURL = smallURL
        self.thumbURL = thumbURL
        self.previewURL = previewURL
        self.placeName = placeName
        self.isVideo = isVideo
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(Int.self, forKey: .id)
        taken = try c.decodeIfPresent(PinejayPhotoTaken.self, forKey: .taken)
        width = try c.decodeIfPresent(Int.self, forKey: .width)
        height = try c.decodeIfPresent(Int.self, forKey: .height)
        adjusted = try c.decodeIfPresent(Bool.self, forKey: .adjusted) ?? false
        edited = try c.decodeIfPresent(Bool.self, forKey: .edited) ?? false
        starred = try c.decodeIfPresent(Bool.self, forKey: .starred) ?? false
        available = try c.decodeIfPresent(Bool.self, forKey: .available) ?? true
        hasRaw = try c.decodeIfPresent(Bool.self, forKey: .hasRaw) ?? false
        burst = try c.decodeIfPresent(Int.self, forKey: .burst) ?? 0
        description = try c.decodeIfPresent(String.self, forKey: .description)
        smallURL = try c.decodeIfPresent(String.self, forKey: .smallURL)
        thumbURL = try c.decodeIfPresent(String.self, forKey: .thumbURL)
        previewURL = try c.decodeIfPresent(String.self, forKey: .previewURL)
        placeName = try c.decodeIfPresent(String.self, forKey: .placeName)
        isVideo = c.contains(.video) && ((try? c.decodeNil(forKey: .video)) == false)
    }
}

struct PinejayPhotosPage: Decodable, Equatable, Sendable {
    let photos: [PinejayPhotoItem]
    let nextCursor: String?
    let total: Int?

    enum CodingKeys: String, CodingKey {
        case photos, total
        case nextCursor = "next_cursor"
    }
}

struct PinejayPhotoFile: Decodable, Identifiable, Equatable, Sendable {
    let id: Int
    let relPath: String
    let name: String
    let kind: String
    let role: String
    let size: Int64
    let fingerprint: String?
    let downloadURL: String

    enum CodingKeys: String, CodingKey {
        case id, name, kind, role, size, fingerprint
        case relPath = "rel_path"
        case downloadURL = "download_url"
    }
}

struct PinejayPhotoEditSummary: Decodable, Equatable, Sendable {
    let fileID: Int
    let fileName: String
    let version: Int
    let seq: Int
    let fingerprint: String
    let updatedAt: String?

    enum CodingKeys: String, CodingKey {
        case version, seq, fingerprint
        case fileID = "file_id"
        case fileName = "file_name"
        case updatedAt = "updated_at"
    }
}

/// 照片详情里认出的人物。
struct PinejayPhotoPerson: Decodable, Identifiable, Equatable, Hashable, Sendable {
    let id: Int
    let name: String?
}

/// 照片详情里的相机拍摄参数（用于老照片重修挑最高 ISO 及展示相机信息）。
struct PinejayPhotoCamera: Decodable, Equatable, Sendable {
    let name: String?
    let lens: String?
    let iso: Int?
    let width: Int?
    let height: Int?
}

/// 松鸦已经收到的成品图。
struct PinejayPhotoRender: Decodable, Equatable, Sendable {
    let version: Int
    let current: Bool
    let full: Bool
    var width: Int? = nil
    var height: Int? = nil
    var size: Int64? = nil
    var downloadURL: String? = nil

    enum CodingKeys: String, CodingKey {
        case version, current, full, width, height, size
        case downloadURL = "download_url"
    }
}

/// `GET /photos/{id}` 返回的连拍叠信息（按时间排序，含当前照片前后各 100 张）。
struct PinejayPhotoSimilar: Decodable, Equatable, Sendable {
    let burst: [PinejayPhotoItem]
    let burstStart: Int
    let burstTotal: Int
    let burstCover: Int?

    enum CodingKeys: String, CodingKey {
        case burst
        case burstStart = "burst_start"
        case burstTotal = "burst_total"
        case burstCover = "burst_cover"
    }

    init(
        burst: [PinejayPhotoItem] = [],
        burstStart: Int = 0,
        burstTotal: Int = 0,
        burstCover: Int? = nil
    ) {
        self.burst = burst
        self.burstStart = burstStart
        self.burstTotal = burstTotal
        self.burstCover = burstCover
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        burst = try c.decodeIfPresent([PinejayPhotoItem].self, forKey: .burst) ?? []
        burstStart = try c.decodeIfPresent(Int.self, forKey: .burstStart) ?? 0
        burstTotal = try c.decodeIfPresent(Int.self, forKey: .burstTotal) ?? 0
        burstCover = try c.decodeIfPresent(Int.self, forKey: .burstCover)
    }
}

struct PinejayPhotoDetail: Equatable, Sendable {
    let id: Int
    let available: Bool
    let files: [PinejayPhotoFile]
    let edits: [PinejayPhotoEditSummary]
    var render: PinejayPhotoRender?
    /// 旧版松鸦的详情里没有 `render` 这一项，也收不了成品图。
    var supportsRender = false
    var thumbnail: String?
    var previewURL: String? = nil
    var taken: PinejayPhotoTaken? = nil
    var people: [PinejayPhotoPerson] = []
    var camera: PinejayPhotoCamera? = nil
    var isVideo = false
    var similar: PinejayPhotoSimilar? = nil

    /// 只选 RAW 原图文件（用于老照片 AI 降噪重修）：已有编辑记录的 RAW 优先，其次首个 RAW。
    func preferredRawFile() -> PinejayPhotoFile? {
        let raws = files.filter { $0.kind.lowercased() == "raw" }
        guard !raws.isEmpty else { return nil }
        for edit in edits {
            if let matched = raws.first(where: { $0.id == edit.fileID }) { return matched }
            if let matched = raws.first(where: { $0.fingerprint == edit.fingerprint }) { return matched }
        }
        return raws.first
    }

    /// 按既定优先级挑选编辑文件：已有编辑记录的文件优先，其次 RAW，再次 JPEG，最后回落 primary/首项。
    func preferredFile() -> PinejayPhotoFile? {
        guard !files.isEmpty else { return nil }
        for edit in edits {
            if let matched = files.first(where: { $0.id == edit.fileID }) {
                return matched
            }
            if let matched = files.first(where: { $0.fingerprint == edit.fingerprint }) {
                return matched
            }
        }
        if let raw = files.first(where: { $0.kind.lowercased() == "raw" }) {
            return raw
        }
        if let jpeg = files.first(where: {
            let k = $0.kind.lowercased()
            let ext = URL(fileURLWithPath: $0.name).pathExtension.lowercased()
            return k == "jpeg" || k == "jpg" || ext == "jpg" || ext == "jpeg"
        }) {
            return jpeg
        }
        if let primary = files.first(where: { $0.role.lowercased() == "primary" }) {
            return primary
        }
        return files.first
    }
}

extension PinejayPhotoDetail: Decodable {
    private enum CodingKeys: String, CodingKey {
        case id, available, files, edits, render, video, similar, taken, people, camera
        case smallURL = "small_url"
        case thumbURL = "thumb_url"
        case previewURL = "preview_url"
    }

    init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        id = try c.decode(Int.self, forKey: .id)
        available = try c.decode(Bool.self, forKey: .available)
        files = try c.decode([PinejayPhotoFile].self, forKey: .files)
        edits = try c.decode([PinejayPhotoEditSummary].self, forKey: .edits)
        render = try c.decodeIfPresent(PinejayPhotoRender.self, forKey: .render)
        supportsRender = c.contains(.render)
        thumbnail = try c.decodeIfPresent(String.self, forKey: .smallURL) ?? c.decodeIfPresent(String.self, forKey: .thumbURL)
        previewURL = try c.decodeIfPresent(String.self, forKey: .previewURL)
        taken = try c.decodeIfPresent(PinejayPhotoTaken.self, forKey: .taken)
        people = try c.decodeIfPresent([PinejayPhotoPerson].self, forKey: .people) ?? []
        camera = try c.decodeIfPresent(PinejayPhotoCamera.self, forKey: .camera)
        isVideo = c.contains(.video) && (try? c.decodeNil(forKey: .video)) == false
        similar = try c.decodeIfPresent(PinejayPhotoSimilar.self, forKey: .similar)
    }
}

/// “从松鸦找修过的参考”面板顶部的三个来源选项。
enum PinejayReferenceTab: String, CaseIterable, Identifiable, Sendable {
    case similar
    case samePerson
    case sameTrip

    var id: String { rawValue }

    var title: String {
        switch self {
        case .similar: return L10n.text("画面相似")
        case .samePerson: return L10n.text("同一个人")
        case .sameTrip: return L10n.text("同一次旅行")
        }
    }

    var symbol: String {
        switch self {
        case .similar: return "square.on.square"
        case .samePerson: return "person.2"
        case .sameTrip: return "airplane"
        }
    }
}

/// 当前正在参考对照中的松鸦修过照片上下文（只读参考，不参与本机编辑与回写）。
struct PinejayReferenceContext: Equatable, Sendable {
    let libraryID: String
    let photoID: Int
    let fileID: Int
    let fileName: String
    let isRaw: Bool
    let takenDate: String?
    let cachedURL: URL
    let cacheKey: String
    let fingerprint: String?
    let renderVersion: Int
    let isFullRender: Bool

    var displayLabel: String {
        if let takenDate, !takenDate.isEmpty {
            return L10n.format("参考 · %@ · %@", fileName, takenDate)
        }
        return L10n.format("参考 · %@", fileName)
    }
}

/// 当前正在画布中编辑的松鸦照片薄上下文（做法 B）。
struct ActivePinejayPhoto: Equatable, Sendable {
    let libraryID: String
    let photoID: Int
    let fileID: Int
    let fileName: String
    let fileKind: String
    let fileSize: Int64
    let fingerprint: String
    let downloadURL: String
    let cacheURL: URL

    var displayStem: String {
        let stem = URL(fileURLWithPath: fileName).deletingPathExtension().lastPathComponent
        return stem.isEmpty ? fileName : stem
    }
}

struct PinejayDownloadProgress: Equatable, Sendable {
    let photoID: Int
    let fileName: String
    let receivedBytes: Int64
    let totalBytes: Int64

    var fraction: Double? {
        guard totalBytes > 0 else { return nil }
        return min(1.0, max(0.0, Double(receivedBytes) / Double(totalBytes)))
    }
}

enum WorkspaceSource: String, CaseIterable, Identifiable, Sendable {
    case local
    case pinejay

    var id: String { rawValue }
    var title: String {
        switch self {
        case .local: return L10n.text("本地文件")
        case .pinejay: return L10n.text("松鸦图库")
        }
    }
    /// 侧栏顶部切换按钮上的短名；悬停和辅助功能仍用 `title`。
    var shortTitle: String {
        switch self {
        case .local: return L10n.text("本地文件")
        case .pinejay: return L10n.text("松鸦")
        }
    }
    var symbol: String {
        switch self {
        case .local: return "folder"
        case .pinejay: return "photo.on.rectangle.angled"
        }
    }
}

enum PinejayBrowseCategory: String, CaseIterable, Identifiable, Sendable {
    case folders
    case albums
    case trips
    case starred
    case todo
    case linked

    /// 分类栏里的几项；待修在最上方单独一行。
    static let allCases: [PinejayBrowseCategory] = [.folders, .albums, .trips, .starred]

    var hasNavigation: Bool { self != .starred && self != .todo && self != .linked }
    var id: String { rawValue }
    var title: String {
        switch self {
        case .folders: return L10n.text("文件夹")
        case .albums: return L10n.text("相册")
        case .trips: return L10n.text("旅行")
        case .starred: return L10n.text("星标")
        case .todo: return L10n.text("待修")
        case .linked: return L10n.text("从松鸦选的照片")
        }
    }
    var symbol: String {
        switch self {
        case .folders: return "folder"
        case .albums: return "rectangle.stack"
        case .trips: return "airplane"
        case .starred: return "star"
        case .todo: return "checklist"
        case .linked: return "photo.stack"
        }
    }
}
