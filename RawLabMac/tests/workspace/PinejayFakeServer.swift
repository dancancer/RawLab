import AppKit
import Foundation
import ImageIO
import RawLabKit
import UniformTypeIdentifiers

/// 内存里的假松鸦：编辑有版本、成品图按版本核对、相册有顺序，断网和各种错误码可以随时切。
final class FakePinejay: @unchecked Sendable {
    struct Photo {
        let id: Int
        let name: String
        let bytes: Data
        let fingerprint: String
    }
    struct Edit {
        var version: Int
        var seq: Int
        var state: Any
        var unknown: Any
        var summary: Any = NSNull()
        var cleared: Bool
    }
    struct Render: Equatable {
        let fingerprint: String
        let version: Int
        let full: Bool
    }

    let host: String
    let libraryID: String
    let root: URL
    private let lock = NSLock()
    private var storage = Storage()

    struct Storage {
        var photos: [Int: Photo] = [:]
        var edits: [String: Edit] = [:]
        var seq = 0
        var renders: [String: Render] = [:]
        var uploads: [Render] = []
        var delayLookup = false
        var importBatches: [(Int, Int)] = []
        var lastRenderBody = Data()
        var requests: [String] = []
        var offline = false
        /// 读这些文件的编辑时直接回错。
        var failingEditReads: Set<Int> = []
        var supportsRender = true
        /// 下几次上传成品图直接回这些状态码。
        var renderStatuses: [Int] = []
        /// 收到成品图、核对版本之前先做的事，用来模拟别的电脑抢先改了。
        var beforeRender: (() -> Void)?
        /// 指纹对应的自动修图参数。
        var autoRecipes: [String: [String: Any]] = [:]
        /// 相册编号对应的照片，按顺序排。
        var albums: [Int: [Int]] = [:]
        var todoAlbumID: Int?
        /// 改相册的请求按“add / remove / move”直接回错。
        var failingAlbumActions: Set<String> = []
    }

    init(host: String, libraryID: String, root: URL) {
        self.host = host
        self.libraryID = libraryID
        self.root = root
        MockPinejayURLProtocol.registerSimple(host: host) { [weak self] request in
            guard let self else { throw URLError(.cannotConnectToHost) }
            return try self.respond(request)
        }
    }

    func close() { MockPinejayURLProtocol.unregister(host: host) }

    func read<T>(_ body: (Storage) -> T) -> T { lock.withLock { body(storage) } }
    func write(_ body: (inout Storage) -> Void) { lock.withLock { body(&storage) } }

    var uploads: [Render] { read(\.uploads) }
    func version(of photo: Photo) -> Int { read { $0.edits[photo.fingerprint]?.version ?? 0 } }

    @discardableResult
    func addPhoto(_ id: Int, name: String? = nil, bytes: Data) throws -> Photo {
        let photo = Photo(id: id, name: name ?? "P\(id).JPG", bytes: bytes, fingerprint: try fingerprintOf(bytes, tempDir: root))
        write { $0.photos[id] = photo }
        return photo
    }

    /// 当作另一台电脑在松鸦上存了一版编辑。
    func editElsewhere(_ photo: Photo, exposure: Double, requiredFeatures: [String] = []) throws {
        var adjustments = Adjustments()
        adjustments.exposure = exposure
        var state = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adjustments, filmID: "")))!
        if !requiredFeatures.isEmpty { state["required_features"] = requiredFeatures }
        write { $0.saveEdit(photo.fingerprint, state: state, unknown: NSNull(), cleared: false) }
    }

    func item(_ photo: Photo) -> PinejayPhotoItem { PinejayPhotoItem(id: photo.id, width: 120, height: 80, available: true) }

    // MARK: - 接口

    private func respond(_ request: URLRequest) throws -> (HTTPURLResponse, Data) {
        let url = request.url!, method = request.httpMethod ?? "GET"
        let body = requestBodyData(request)
        let path = String(url.path.dropFirst("/api/v1".count))
        let query = Dictionary(uniqueKeysWithValues: (URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []).map { ($0.name, $0.value ?? "") })
        let beforeRender: (() -> Void)? = try lock.withLock {
            if storage.offline { throw URLError(.notConnectedToInternet) }
            storage.requests.append("\(method) \(path)")
            guard path.hasSuffix("/render") else { return nil }
            defer { storage.beforeRender = nil }
            return storage.beforeRender
        }
        if path == "/files/lookup", read(\.delayLookup) { Thread.sleep(forTimeInterval: 0.4) }
        beforeRender?()
        return try lock.withLock { try storage.respond(method: method, path: path, query: query, body: body, url: url, libraryID: libraryID) }
    }
}

extension FakePinejay.Storage {
    mutating func saveEdit(_ fp: String, state: Any, unknown: Any, cleared: Bool, summary: Any = NSNull()) {
        seq += 1
        edits[fp] = .init(version: (edits[fp]?.version ?? 0) + 1, seq: seq, state: state, unknown: unknown, summary: summary, cleared: cleared)
    }

    private func record(_ fp: String) -> [String: Any] {
        let edit = edits[fp]
        let files = photos.values.filter { $0.fingerprint == fp }.map { ["file_id": $0.id, "photo_id": $0.id] }
        return [
            "epoch": "ep-fake", "fingerprint": fp, "files": files, "version": edit?.version ?? 0, "seq": edit?.seq ?? 0,
            "cleared": edit?.cleared ?? false, "state": edit.map { $0.cleared ? NSNull() : $0.state } ?? NSNull(),
            "unknown_slices": edit.map { $0.cleared ? NSNull() : $0.unknown } ?? NSNull(),
            "summary": edit.map { $0.cleared ? NSNull() : $0.summary } ?? NSNull(),
            "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
        ]
    }

    private func album(_ id: Int) -> [String: Any] {
        ["id": id, "title": "待修", "photos": albums[id]?.count ?? 0, "not_found": 0, "cover_photo_id": NSNull()]
    }

    private func detail(_ photo: FakePinejay.Photo) -> [String: Any] {
        let edit = edits[photo.fingerprint]
        var result: [String: Any] = [
            "id": photo.id, "available": true,
            "files": [[
                "id": photo.id, "rel_path": photo.name, "name": photo.name, "kind": "jpeg", "role": "primary",
                "size": photo.bytes.count, "fingerprint": photo.fingerprint, "download_url": "/api/v1/files/\(photo.id)/original"
            ]],
            "edits": edit.map { $0.cleared ? [] : [[
                "file_id": photo.id, "file_name": photo.name, "version": $0.version, "seq": $0.seq, "fingerprint": photo.fingerprint
            ]] } ?? []
        ]
        if supportsRender {
            result["render"] = renders[photo.fingerprint].map { [
                "version": $0.version, "current": $0.version == edit?.version, "full": $0.full
            ] as [String: Any] } ?? NSNull()
        }
        return result
    }

    mutating func respond(method: String, path: String, query: [String: String], body: Data, url: URL,
                          libraryID: String) throws -> (HTTPURLResponse, Data) {
        func reply(_ object: Any, _ status: Int = 200) throws -> (HTTPURLResponse, Data) { try jsonResponse(url, status: status, object: object) }
        func fail(_ status: Int, _ code: String, _ message: String, _ details: [String: Any] = [:]) throws -> (HTTPURLResponse, Data) {
            try reply(["error": ["code": code, "message": message, "details": details]], status)
        }
        let parts = path.split(separator: "/").map(String.init)
        let object = (try? JSONSerialization.jsonObject(with: body)) as? [String: Any] ?? [:]
        switch (method, parts.first, parts.count) {
        case ("GET", "session", 1): return try reply(["authenticated": false, "mode": "password"])
        case ("POST", "session", 1): return try reply(["authenticated": true, "token": "tok_\(libraryID)"])
        case ("GET", "library", 1):
            return try reply([
                "version": "0.1", "platform": "linux", "library_id": libraryID, "photos": photos.count, "starred": 0,
                "albums": albums.count, "todo_album_id": todoAlbumID.map { $0 as Any } ?? NSNull()
            ])
        case ("GET", "photos", 1):
            let ids = Int(query["album_id"] ?? "").flatMap { albums[$0] } ?? photos.keys.sorted()
            let start = Int(query["cursor"] ?? "0") ?? 0, end = min(ids.count, start + (Int(query["limit"] ?? "") ?? 100))
            let page = ids[min(start, end)..<end].map { [
                "id": $0, "width": 120, "height": 80, "adjusted": false, "edited": false, "starred": false, "available": true, "has_raw": false, "burst": 1
            ] as [String: Any] }
            return try reply(["photos": page, "total": ids.count, "next_cursor": end < ids.count ? String(end) as Any : NSNull()])
        case ("GET", "albums", 2):
            guard let id = Int(parts[1]), albums[id] != nil else { break }
            return try reply(album(id))
        case ("POST", "albums", 3), ("POST", "albums", 4):
            guard let id = Int(parts[1]), let old = albums[id] else { break }
            let moved = object["photo_ids"] as? [Int] ?? [], action = parts.count == 3 ? "add" : parts[3]
            if failingAlbumActions.contains(action) { return try fail(500, "internal", "松鸦出错了") }
            switch action {
            case "add": albums[id] = old + moved.filter { !old.contains($0) }
            case "remove": albums[id] = old.filter { !moved.contains($0) }
            default:
                var rest = old.filter { !moved.contains($0) }
                guard let before = object["before"] as? Int, let index = rest.firstIndex(of: before) else { return try fail(404, "not_found", "相册里没有这张") }
                rest.insert(contentsOf: moved, at: index)
                albums[id] = rest
            }
            return try reply(album(id))
        case ("GET", "folders", 1): return try reply(["folders": []])
        case ("GET", "photos", 2):
            guard let photo = Int(parts[1]).flatMap({ photos[$0] }) else { break }
            return try reply(detail(photo))
        case ("GET", "files", 3) where parts[2] == "original":
            guard let photo = Int(parts[1]).flatMap({ photos[$0] }) else { break }
            return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(photo.bytes.count)"])!, photo.bytes)
        case ("GET", "files", 3) where parts[2] == "edit":
            if let id = Int(parts[1]), failingEditReads.contains(id) { return try fail(500, "internal", "松鸦出错了") }
            guard let photo = Int(parts[1]).flatMap({ photos[$0] }) else { break }
            var result = record(photo.fingerprint)
            result.merge(["file_id": photo.id, "photo_id": photo.id, "file_name": photo.name, "previous": NSNull(),
                          "auto_recipe": autoRecipes[photo.fingerprint].map { $0 as Any } ?? NSNull()]) { $1 }
            return try reply(result)
        case ("POST", "files", 2) where parts[1] == "lookup" && supportsRender:
            var matches: [String: Any] = [:]
            for fp in object["fingerprints"] as? [String] ?? [] {
                matches[fp] = photos.values.filter { $0.fingerprint == fp }.map { ["photo_id": $0.id, "file_id": $0.id] }
            }
            return try reply(["matches": matches, "pending": 0])
        case ("GET", "edits", 2) where parts[1] == "changes":
            let after = Int(query["after"] ?? "0") ?? 0
            let changes = edits.filter { $0.value.seq > after }.sorted { $0.value.seq < $1.value.seq }.map { record($0.key) }
            return try reply(["epoch": "ep-fake", "changes": changes, "next_after": seq, "has_more": false, "latest_seq": seq])
        case ("POST", "edits", 2) where parts[1] == "import":
            let items = object["items"] as? [[String: Any]] ?? []
            importBatches.append((items.count, body.count))
            var imported: [[String: String]] = [], skipped: [[String: String]] = []
            for item in items {
                guard let fp = item["fingerprint"] as? String, let state = item["state"] else { return try fail(400, "invalid", "编辑不完整") }
                if edits[fp] != nil { skipped.append(["fingerprint": fp]); continue }
                saveEdit(fp, state: state, unknown: item["unknown_slices"] ?? NSNull(), cleared: false)
                imported.append(["fingerprint": fp])
            }
            return try reply(["imported": imported, "skipped": skipped])
        case ("PUT", "edits", 2), ("DELETE", "edits", 2):
            let expected = object["expected_version"] as? Int ?? Int(query["expected_version"] ?? "") ?? -1
            guard expected == edits[parts[1]]?.version ?? 0 else {
                return try fail(409, "conflict", "版本不对", ["reason": "version_mismatch", "epoch": "ep-fake", "current": record(parts[1])])
            }
            saveEdit(parts[1], state: object["state"] ?? NSNull(), unknown: object["unknown_slices"] ?? NSNull(), cleared: method == "DELETE", summary: object["summary"] ?? NSNull())
            return try reply(record(parts[1]))
        case ("PUT", "edits", 3) where parts[2] == "render":
            let render = FakePinejay.Render(fingerprint: parts[1], version: Int(query["version"] ?? "") ?? -1, full: query["full"] == "true")
            uploads.append(render)
            if !renderStatuses.isEmpty {
                let status = renderStatuses.removeFirst()
                return try fail(status, "refused", "松鸦不收 \(status)")
            }
            guard let edit = edits[parts[1]] else { return try fail(404, "not_found", "没有编辑") }
            guard edit.version == render.version, !edit.cleared else {
                return try fail(409, "conflict", "版本不对", ["reason": "version_mismatch", "version": edit.version])
            }
            renders[parts[1]] = render
            lastRenderBody = body
            return try reply(["fingerprint": parts[1], "version": render.version, "full": render.full])
        default: break
        }
        return try fail(404, "not_found", "没有这个地址")
    }
}

/// 带拍摄时间和地点的 JPEG，用来核对成品图有没有把它们带上。
func makeTaggedJPEG(width: Int, height: Int, shade: UInt8) throws -> Data {
    let plain = try makeSyntheticJPEG(width: width, height: height, r: shade, g: 130, b: 90)
    guard let source = CGImageSourceCreateWithData(plain as CFData, nil),
          let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else { throw CocoaError(.fileReadCorruptFile) }
    let data = NSMutableData()
    let destination = CGImageDestinationCreateWithData(data, UTType.jpeg.identifier as CFString, 1, nil)!
    CGImageDestinationAddImage(destination, image, [
        kCGImagePropertyExifDictionary: [kCGImagePropertyExifDateTimeOriginal: "2026:05:01 08:30:00", kCGImagePropertyExifISOSpeedRatings: [400]],
        kCGImagePropertyGPSDictionary: [
            kCGImagePropertyGPSLatitude: 31.2, kCGImagePropertyGPSLatitudeRef: "N",
            kCGImagePropertyGPSLongitude: 121.5, kCGImagePropertyGPSLongitudeRef: "E"
        ]
    ] as CFDictionary)
    guard CGImageDestinationFinalize(destination) else { throw CocoaError(.fileWriteUnknown) }
    return data as Data
}
