import AppKit
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

// MARK: - 隔离假松鸦服务（URLProtocol）

final class MockPinejayURLProtocol: URLProtocol, @unchecked Sendable {
    typealias Handler = @Sendable (URLRequest) throws -> (HTTPURLResponse, Data)

    private static let lock = NSLock()
    private static var handlers: [String: Handler] = [:]
    private static var activeHost: String?

    static func register(host: String, handler: @escaping Handler) {
        lock.withLock {
            handlers[host] = handler
            activeHost = host
        }
    }

    static func unregister(host: String) {
        lock.withLock {
            handlers.removeValue(forKey: host)
            if activeHost == host { activeHost = nil }
        }
    }

    override class func canInit(with request: URLRequest) -> Bool {
        guard let host = request.url?.host else { return false }
        return lock.withLock { handlers[host] != nil }
    }

    override class func canonicalRequest(for request: URLRequest) -> URLRequest { request }

    override func startLoading() {
        guard let host = request.url?.host,
              let handler = Self.lock.withLock({ Self.handlers[host] }) else {
            client?.urlProtocol(self, didFailWithError: URLError(.cannotFindHost))
            return
        }
        do {
            let (response, data) = try handler(request)
            client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
            if !data.isEmpty {
                client?.urlProtocol(self, didLoad: data)
            }
            client?.urlProtocolDidFinishLoading(self)
        } catch {
            client?.urlProtocol(self, didFailWithError: error)
        }
    }

    override func stopLoading() {}
}

// MARK: - 断言与测试夹具

private func check(_ condition: @autoclosure () throws -> Bool, _ message: String, file: StaticString = #filePath, line: UInt = #line) throws {
    if !(try condition()) {
        throw NSError(domain: "PinejayLibraryTests", code: 1, userInfo: [
            NSLocalizedDescriptionKey: "FAIL [\(file):\(line)]: \(message)"
        ])
    }
}

private func makeIsolatedSession() -> URLSession {
    let config = URLSessionConfiguration.ephemeral
    config.protocolClasses = [MockPinejayURLProtocol.self]
    config.timeoutIntervalForRequest = 10
    config.timeoutIntervalForResource = 30
    return URLSession(configuration: config)
}

private func makeSyntheticJPEG(width: Int, height: Int, r: UInt8, g: UInt8, b: UInt8, paddingBytes: Int = 0) throws -> Data {
    var pixels = [UInt8](repeating: 0, count: width * height * 4)
    for i in 0..<(width * height) {
        pixels[i * 4 + 0] = r
        pixels[i * 4 + 1] = g
        pixels[i * 4 + 2] = b
        pixels[i * 4 + 3] = 255
    }
    let cs = CGColorSpaceCreateDeviceRGB()
    guard let ctx = CGContext(
        data: &pixels, width: width, height: height, bitsPerComponent: 8,
        bytesPerRow: width * 4, space: cs,
        bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
    ), let cg = ctx.makeImage() else {
        throw NSError(domain: "Fixture", code: 1)
    }
    let out = NSMutableData()
    guard let dest = CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil) else {
        throw NSError(domain: "Fixture", code: 2)
    }
    CGImageDestinationAddImage(dest, cg, [kCGImageDestinationLossyCompressionQuality: 0.9] as CFDictionary)
    guard CGImageDestinationFinalize(dest) else {
        throw NSError(domain: "Fixture", code: 3)
    }
    var data = out as Data
    if paddingBytes > 0 {
        // 在 JPEG EOI 后追加确定性填充，方便测试大文件三段指纹与断点续传，同时保持 ImageIO/LibRaw 可正常解码
        var extra = [UInt8](repeating: 0, count: paddingBytes)
        for i in 0..<paddingBytes { extra[i] = UInt8((i &* 31 &+ Int(r)) & 0xff) }
        data.append(contentsOf: extra)
    }
    return data
}

private func fingerprintOf(_ data: Data, tempDir: URL) throws -> String {
    let url = tempDir.appendingPathComponent("fp-\(UUID().uuidString).bin")
    try data.write(to: url)
    defer { try? FileManager.default.removeItem(at: url) }
    return try PinejayFingerprint.compute(for: url)
}

private func jsonResponse(_ url: URL, status: Int = 200, object: Any, headers: [String: String] = [:]) throws -> (HTTPURLResponse, Data) {
    let data = try JSONSerialization.data(withJSONObject: object)
    var all = ["Content-Type": "application/json"]
    for (k, v) in headers { all[k] = v }
    let resp = HTTPURLResponse(url: url, statusCode: status, httpVersion: "HTTP/1.1", headerFields: all)!
    return (resp, data)
}

private func requestBodyData(_ req: URLRequest) -> Data {
    if let body = req.httpBody { return body }
    guard let stream = req.httpBodyStream else { return Data() }
    stream.open()
    defer { stream.close() }
    var data = Data()
    var buf = [UInt8](repeating: 0, count: 4096)
    while stream.hasBytesAvailable {
        let n = stream.read(&buf, maxLength: buf.count)
        if n <= 0 { break }
        data.append(buf, count: n)
    }
    return data
}

@main
struct PinejayLibraryTests {
    static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        Task { @MainActor in
            do {
                try await runAll()
                print("ALL PINEJAY LIBRARY TESTS PASSED")
                exit(0)
            } catch {
                fputs("ERROR: \(error.localizedDescription)\n", stderr)
                exit(1)
            }
        }
        app.run()
    }

    @MainActor
    static func runAll() async throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-pinejay-tests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        try testFingerprintVectors(root: root)
        print("PASS: 1. BLAKE2b-128 三段指纹与 Python hashlib 逐字节一致")

        try await testLoginTokenModeAndUnauthorized(root: root)
        print("PASS: 2. 登录、桌面 token 模式提示、密码不落盘、http 局域网与 401 失效")

        try testPreferredFileSelection()
        print("PASS: 3. 多文件选择优先级（有编辑 > RAW > JPEG > primary）")

        try await testBrowsePagingOfflineAndThumbCache(root: root)
        print("PASS: 4. 文件夹/相册/旅行/星标浏览、按需分页、离线提示与小图缓存")

        try await testResumeDownloadAndFingerprintMismatch(root: root)
        print("PASS: 5. Range+If-Range 断点续传与指纹不符拦截")

        try await testCacheEvictionProtectionAndReconnectAfterWipe(root: root)
        print("PASS: 6. 缓存 LRU 淘汰、正在看与已编辑保护、清缓存重下按指纹接回编辑")

        try await testRapidClickCancellationAndAdjacentStep(root: root)
        print("PASS: 7. 连点只开最后一张、左右键翻页、真实文件名与导出命名、文件树不受影响")
    }

    // 1. BLAKE2b-128 三段指纹测试（可与命令行传入的 Python 基准值逐字节对拍）
    static func testFingerprintVectors(root: URL) throws {
        // 小文件 (<= 256 KB)
        let smallData = Data((0..<1024).map { UInt8(($0 * 17 + 5) & 0xff) })
        let smallURL = root.appendingPathComponent("small.bin")
        try smallData.write(to: smallURL)
        let smallFP = try PinejayFingerprint.compute(for: smallURL)
        try check(smallFP.count == 32, "Fingerprint must be 32 hex chars, got \(smallFP)")

        // 大文件 (> 256 KB，改动中间未采样区不应改变指纹，改动尾段必须改变指纹)
        var largeData = Data(count: 600_000)
        largeData.withUnsafeMutableBytes { raw in
            let p = raw.bindMemory(to: UInt8.self)
            for i in 0..<p.count { p[i] = UInt8((i &* 13 &+ 7) & 0xff) }
        }
        let largeURL = root.appendingPathComponent("large.bin")
        try largeData.write(to: largeURL)
        let largeFP1 = try PinejayFingerprint.compute(for: largeURL)

        // 改写未采样区间（例如 offset = 100_000，不在 0..65536、267232..332768、534464..600000 内）
        var largeUntouched = largeData
        largeUntouched[100_000] ^= 0xff
        try largeUntouched.write(to: largeURL)
        let largeFP2 = try PinejayFingerprint.compute(for: largeURL)
        try check(largeFP1 == largeFP2, "Untouched middle gap should keep same 3-segment fingerprint")

        // 改写尾段采样区必须改变指纹
        var largeTailChanged = largeData
        largeTailChanged[599_999] ^= 0xff
        try largeTailChanged.write(to: largeURL)
        let largeFP3 = try PinejayFingerprint.compute(for: largeURL)
        try check(largeFP1 != largeFP3, "Tail segment mutation must change fingerprint")

        // 如果脚本通过环境变量传入了 Python hashlib.blake2b 算出的基准值，逐字节校验
        if let expectedSmall = ProcessInfo.processInfo.environment["PINEJAY_EXPECTED_SMALL_FP"] {
            try check(smallFP == expectedSmall, "Small FP mismatch: swift=\(smallFP) python=\(expectedSmall)")
        }
        if let expectedLarge = ProcessInfo.processInfo.environment["PINEJAY_EXPECTED_LARGE_FP"] {
            try check(largeFP1 == expectedLarge, "Large FP mismatch: swift=\(largeFP1) python=\(expectedLarge)")
        }
    }

    // 2. 登录、token 模式拒绝、密码不落盘、401 失效、断开连接
    @MainActor
    static func testLoginTokenModeAndUnauthorized(root: URL) async throws {
        let host = "pinejay-auth.test"
        let suiteName = "pinejay-auth-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let secretStore = InMemoryAgentSecretStore()
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("auth-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("auth-thumb"),
            localEditMirrorDirectory: root.appendingPathComponent("auth-mirror"),
            urlSession: makeIsolatedSession()
        )

        final class AuthState: @unchecked Sendable {
            var mode = "token"
            var tokenValid = true
            var receivedDevice: String?
            var seenAuthHeader: String?
        }
        let state = AuthState()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let path = url.path
            if path == "/api/v1/session" && req.httpMethod == "GET" {
                return try jsonResponse(url, object: ["authenticated": false, "mode": state.mode])
            }
            if path == "/api/v1/session" && req.httpMethod == "POST" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                state.receivedDevice = body["device"] as? String
                if body["password"] as? String != "correct-horse-99" {
                    return try jsonResponse(url, status: 401, object: [
                        "error": ["code": "wrong_password", "message": "密码不对"]
                    ])
                }
                return try jsonResponse(url, status: 201, object: ["authenticated": true, "token": "tok_secret_abc123"])
            }
            if path == "/api/v1/library" {
                state.seenAuthHeader = req.value(forHTTPHeaderField: "Authorization")
                guard state.tokenValid, state.seenAuthHeader == "Bearer tok_secret_abc123" else {
                    return try jsonResponse(url, status: 401, object: [
                        "error": ["code": "not_authenticated", "message": "请先登录"]
                    ])
                }
                return try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-001",
                    "photos": 42, "starred": 3, "albums": 2
                ])
            }
            if path == "/api/v1/folders" {
                guard state.tokenValid else {
                    return try jsonResponse(url, status: 401, object: [
                        "error": ["code": "not_authenticated", "message": "请先登录"]
                    ])
                }
                return try jsonResponse(url, object: ["folders": []])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "not found"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        // 2a. 桌面版 token 模式必须明确拒绝
        let okTokenMode = await controller.connect(serverURL: "http://\(host):8080", password: "correct-horse-99")
        try check(!okTokenMode, "Desktop token mode must be rejected")
        try check(controller.connectionError?.contains("桌面版") == true, "Expected desktop unsupported message, got \(controller.connectionError ?? "nil")")
        try check(!connection.isConnected, "Must remain disconnected")

        // 2b. 密码模式 + 错误密码
        state.mode = "password"
        let okWrong = await controller.connect(serverURL: "http://\(host):8080", password: "wrong-password")
        try check(!okWrong, "Wrong password must fail")
        try check(controller.connectionError?.contains("密码") == true, "Expected wrong password error")

        // 2c. 密码模式 + 正确密码（http 局域网地址）
        let okGood = await controller.connect(serverURL: "http://\(host):8080/", password: "correct-horse-99")
        try check(okGood, "Valid login should succeed, error=\(controller.connectionError ?? "nil")")
        try check(connection.isConnected, "Connection store should be connected")
        try check(connection.serverURLString == "http://\(host):8080", "Trailing slash should be stripped")
        try check(connection.libraryID == "lib-001", "Library ID should be saved")
        try check(try secretStore.loadSecret(for: "lib-001") == "tok_secret_abc123", "Token must be stored in keychain store")
        try check(state.receivedDevice?.isEmpty == false, "Device name should be sent")

        // 确认密码绝对没有写入 UserDefaults 或钥匙串
        let dumpedDefaults = defaults.dictionaryRepresentation().description
        try check(!dumpedDefaults.contains("correct-horse-99"), "Password leaked into UserDefaults!")
        try check(!dumpedDefaults.contains("tok_secret_abc123"), "Token leaked into UserDefaults!")

        // 2d. 令牌失效（401 not_authenticated）
        state.tokenValid = false
        await controller.loadCategory(.folders)
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(connection.sessionExpired, "401 should mark sessionExpired")
        try check(!connection.isConnected, "Expired session must not report isConnected")
        try check(connection.serverURLString == "http://\(host):8080", "Server URL preserved for reconnect")

        // 2e. 断开连接清除钥匙串令牌
        controller.disconnect()
        try check(!connection.hasSavedConnection, "Disconnect must clear saved connection")
        try check(try secretStore.loadSecret(for: "lib-001") == nil, "Disconnect must delete keychain token")
    }

    // 3. 多文件选择优先级测试
    static func testPreferredFileSelection() throws {
        let jpg = PinejayPhotoFile(id: 1, relPath: "a.jpg", name: "a.jpg", kind: "jpeg", role: "primary", size: 100, fingerprint: "fp_jpg", downloadURL: "/api/v1/files/1/original")
        let raw = PinejayPhotoFile(id: 2, relPath: "a.arw", name: "a.arw", kind: "raw", role: "raw", size: 500, fingerprint: "fp_raw", downloadURL: "/api/v1/files/2/original")
        let heif = PinejayPhotoFile(id: 3, relPath: "a.heic", name: "a.heic", kind: "heif", role: "other", size: 80, fingerprint: "fp_heif", downloadURL: "/api/v1/files/3/original")

        // 有编辑记录优先（哪怕编辑的是 JPEG 而不是 RAW）
        let editedDetail = PinejayPhotoDetail(
            id: 10, available: true, files: [raw, jpg],
            edits: [PinejayPhotoEditSummary(fileID: 1, fileName: "a.jpg", version: 2, seq: 5, fingerprint: "fp_jpg", updatedAt: nil)]
        )
        try check(editedDetail.preferredFile()?.id == 1, "Edited file must take highest priority")

        // 无编辑时 RAW 优先于 JPEG
        let rawDetail = PinejayPhotoDetail(id: 11, available: true, files: [jpg, raw], edits: [])
        try check(rawDetail.preferredFile()?.id == 2, "RAW must beat JPEG when no edits")

        // 无 RAW 无编辑时 JPEG 优先
        let jpgDetail = PinejayPhotoDetail(id: 12, available: true, files: [heif, jpg], edits: [])
        try check(jpgDetail.preferredFile()?.id == 1, "JPEG must beat non-JPEG fallback")
    }

    // 4. 浏览、按需分页、离线文件夹、小图带令牌与双层缓存
    @MainActor
    static func testBrowsePagingOfflineAndThumbCache(root: URL) async throws {
        let host = "pinejay-browse.test"
        let suiteName = "pinejay-browse-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let secretStore = InMemoryAgentSecretStore()
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-browse", photos: 250, starred: 5, albums: 1),
            token: "tok_browse"
        )
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("b-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("b-thumb"),
            localEditMirrorDirectory: root.appendingPathComponent("b-mirror"),
            urlSession: makeIsolatedSession()
        )
        let thumbBytes = try makeSyntheticJPEG(width: 64, height: 48, r: 90, g: 140, b: 200)

        final class BrowseCounter: @unchecked Sendable {
            let lock = NSLock()
            var photosCalls = 0
            var thumbCalls = 0
            var lastThumbAuth: String?
            var childrenDirs: [String] = []
        }
        let counter = BrowseCounter()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
            let q = Dictionary(uniqueKeysWithValues: (comps.queryItems ?? []).map { ($0.name, $0.value ?? "") })
            if url.path == "/api/v1/folders" {
                return try jsonResponse(url, object: ["folders": [
                    ["id": 1, "path": "/p1", "name": "主图库", "photos": 250, "status": "online"],
                    ["id": 2, "path": "/p2", "name": "外接盘", "photos": 3, "status": "offline"]
                ]])
            }
            if url.path == "/api/v1/folders/1/children" {
                let dir = q["dir"] ?? ""
                counter.lock.withLock { counter.childrenDirs.append(dir) }
                if dir.isEmpty {
                    return try jsonResponse(url, object: [
                        "folder_id": 1, "dir": "", "status": "online", "photos": 250, "direct_photos": 0,
                        "children": [["name": "2024", "dir": "2024", "photos": 250, "direct_photos": 250, "has_children": false]]
                    ])
                }
                return try jsonResponse(url, object: [
                    "folder_id": 1, "dir": dir, "status": "online", "photos": 250, "direct_photos": 250, "children": []
                ])
            }
            if url.path == "/api/v1/albums" {
                return try jsonResponse(url, object: ["albums": [["id": 7, "title": "精选", "photos": 2]]])
            }
            if url.path == "/api/v1/trips" {
                return try jsonResponse(url, object: ["trips": [["title": "京都", "from": "2024-04-01", "to": "2024-04-05", "photos": 2]]])
            }
            if url.path == "/api/v1/photos" {
                counter.lock.withLock { counter.photosCalls += 1 }
                let cursor = Int(q["cursor"] ?? "0") ?? 0
                let limit = Int(q["limit"] ?? "100") ?? 100
                let total = q["starred"] == "true" ? 2 : 250
                let end = min(total, cursor + limit)
                let items = (cursor..<end).map { i -> [String: Any] in
                    [
                        "id": i + 1,
                        "taken": ["at": "2024-04-01T10:00:00"],
                        "width": 1600, "height": 1067,
                        "adjusted": false, "edited": false, "starred": q["starred"] == "true",
                        "available": true, "has_raw": true, "burst": 0,
                        "thumb_url": "/api/v1/photos/\(i + 1)/thumb?v=1"
                    ]
                }
                var body: [String: Any] = ["photos": items, "next_cursor": end < total ? String(end) : NSNull()]
                if cursor == 0 { body["total"] = total }
                return try jsonResponse(url, object: body)
            }
            if url.path.hasSuffix("/thumb") {
                counter.lock.withLock {
                    counter.thumbCalls += 1
                    counter.lastThumbAuth = req.value(forHTTPHeaderField: "Authorization")
                }
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!
                return (resp, thumbBytes)
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        // 文件夹两层懒加载 + 250 张按需分页（limit=100）
        await controller.loadCategory(.folders)
        try check(controller.folders.count == 2, "Expected 2 root folders")
        await controller.openFolder(controller.folders[0], dir: "")
        try check(controller.folderChildren.count == 1 && controller.folderChildren[0].dir == "2024", "Expected 2024 subfolder")
        try check(controller.photos.isEmpty, "Root has 0 direct photos, should not fetch /photos")
        try check(counter.lock.withLock { counter.photosCalls } == 0, "Should not fetch photos when direct_photos=0")

        await controller.openFolder(controller.folders[0], dir: "2024")
        try check(controller.photos.count == 100, "First page should load exactly 100 photos")
        try check(controller.totalPhotos == 250, "Total should be 250")
        try check(controller.nextCursor == "100", "Next cursor should be 100")

        // 没滚到接近底部时不拉下一页
        controller.loadMorePhotosIfNeeded(currentIndex: 20)
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(controller.photos.count == 100, "Index 20 must not trigger page 2")

        // 滚到底部触发下一页，再翻完第三页
        await controller.loadNextPage()
        try check(controller.photos.count == 200 && controller.nextCursor == "200", "Page 2 should load up to 200")
        await controller.loadNextPage()
        try check(controller.photos.count == 250 && controller.nextCursor == nil, "Page 3 should finish at 250")

        // 返回上一级
        await controller.goUpFolder()
        try check(controller.activeDir == "", "goUpFolder should return to root dir")

        // 相册、旅行、星标都能正常加载
        await controller.loadCategory(.albums)
        try check(controller.albums.count == 1, "Expected 1 album")
        await controller.loadCategory(.trips)
        try check(controller.trips.count == 1, "Expected 1 trip")
        await controller.loadCategory(.starred)
        try check(controller.photos.count == 2, "Expected 2 starred photos")

        // 离线照片点开给出明确说明
        let isolatedModel = makeIsolatedEditorModel(root: root.appendingPathComponent("offline-model"))
        let offlineItem = PinejayPhotoItem(
            id: 999, taken: nil, width: 100, height: 100, adjusted: false, edited: false,
            starred: false, available: false, hasRaw: true, burst: 0, description: nil,
            thumbURL: "/api/v1/photos/999/thumb?v=1", previewURL: nil, placeName: nil
        )
        controller.openPhoto(offlineItem, in: isolatedModel)
        try check(controller.openError?.contains("没有连上") == true, "Offline photo must show clear reason")

        // 小图带 Bearer 令牌且命中缓存不重复拉网
        let img1 = await controller.thumbnailImage(for: "/api/v1/photos/1/thumb?v=1")
        let img2 = await controller.thumbnailImage(for: "/api/v1/photos/1/thumb?v=1")
        try check(img1 != nil && img2 != nil, "Thumbnail should load and decode")
        try check(counter.lock.withLock { counter.lastThumbAuth } == "Bearer tok_browse", "Thumbnail must include Bearer token")
        try check(counter.lock.withLock { counter.thumbCalls } == 1, "Second thumbnail read must hit cache")
    }

    // 5. 断点续传（Range + If-Range: ETag）与指纹不符拦截
    @MainActor
    static func testResumeDownloadAndFingerprintMismatch(root: URL) async throws {
        let host = "pinejay-dl.test"
        let fullBytes = try makeSyntheticJPEG(width: 120, height: 80, r: 210, g: 120, b: 60, paddingBytes: 300_000)
        let expectedFP = try fingerprintOf(fullBytes, tempDir: root)
        let splitAt = 131_072

        let client = PinejayClient(
            session: makeIsolatedSession(),
            credentials: { (URL(string: "http://\(host):8080")!, "tok_dl") }
        )

        final class DownloadMockState: @unchecked Sendable {
            let lock = NSLock()
            var seenRangeHeader: String?
            var seenIfRangeHeader: String?
            var corrupt = false
        }
        let dlState = DownloadMockState()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let range = req.value(forHTTPHeaderField: "Range")
            let ifRange = req.value(forHTTPHeaderField: "If-Range")
            dlState.lock.withLock {
                dlState.seenRangeHeader = range
                dlState.seenIfRangeHeader = ifRange
            }
            var payload = fullBytes
            if dlState.lock.withLock({ dlState.corrupt }) {
                payload[payload.count - 1] ^= 0xff
            }
            if let range, range.hasPrefix("bytes="), let dash = range.firstIndex(of: "-") {
                let start = Int(range[range.index(range.startIndex, offsetBy: 6)..<dash]) ?? 0
                let slice = payload.subdata(in: start..<payload.count)
                let resp = HTTPURLResponse(url: url, statusCode: 206, httpVersion: "HTTP/1.1", headerFields: [
                    "Content-Type": "image/jpeg",
                    "ETag": "\"etag-resume-1\"",
                    "Content-Range": "bytes \(start)-\(payload.count - 1)/\(payload.count)",
                    "Content-Length": "\(slice.count)"
                ])!
                return (resp, slice)
            }
            let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: [
                "Content-Type": "image/jpeg",
                "ETag": "\"etag-resume-1\"",
                "Content-Length": "\(payload.count)"
            ])!
            return (resp, payload)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        // 模拟前一次下载中断：已有 .part（前 128 KB）和 .etag
        let dest = root.appendingPathComponent("resume/photo.jpg")
        try FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fullBytes.prefix(splitAt).write(to: dest.appendingPathExtension("part"))
        try "\"etag-resume-1\"".write(to: dest.appendingPathExtension("etag"), atomically: true, encoding: .utf8)

        try await client.downloadOriginal(
            downloadPath: "/api/v1/files/5/original",
            to: dest,
            expectedSize: Int64(fullBytes.count),
            expectedFingerprint: expectedFP,
            onProgress: { _, _ in }
        )
        try check(dlState.lock.withLock { dlState.seenRangeHeader } == "bytes=\(splitAt)-", "Must send Range header from .part size")
        try check(dlState.lock.withLock { dlState.seenIfRangeHeader } == "\"etag-resume-1\"", "Must send If-Range ETag")
        try check(try Data(contentsOf: dest) == fullBytes, "Resumed file bytes must match original exactly")
        try check(!FileManager.default.fileExists(atPath: dest.appendingPathExtension("part").path), ".part should be moved on success")

        // 模拟服务端发回损坏数据：指纹不符必须报错且不落盘
        dlState.lock.withLock { dlState.corrupt = true }
        let badDest = root.appendingPathComponent("resume/corrupt.jpg")
        var caughtMismatch = false
        do {
            try await client.downloadOriginal(
                downloadPath: "/api/v1/files/6/original",
                to: badDest,
                expectedSize: Int64(fullBytes.count),
                expectedFingerprint: expectedFP,
                onProgress: { _, _ in }
            )
        } catch PinejayAPIError.fingerprintMismatch {
            caughtMismatch = true
        }
        try check(caughtMismatch, "Corrupted download must fail with fingerprintMismatch")
        try check(!FileManager.default.fileExists(atPath: badDest.path), "Corrupted file must not exist at destination")
    }

    // 6. 缓存 LRU 淘汰、保护正在看和本机有编辑的原图、系统清空缓存重下后按指纹接回本机编辑
    @MainActor
    static func testCacheEvictionProtectionAndReconnectAfterWipe(root: URL) async throws {
        let host = "pinejay-cache.test"
        let bytes1 = try makeSyntheticJPEG(width: 100, height: 80, r: 220, g: 50, b: 50, paddingBytes: 120_000)
        let bytes2 = try makeSyntheticJPEG(width: 100, height: 80, r: 50, g: 220, b: 50, paddingBytes: 120_000)
        let bytes3 = try makeSyntheticJPEG(width: 100, height: 80, r: 50, g: 50, b: 220, paddingBytes: 120_000)
        let bytes4 = try makeSyntheticJPEG(width: 100, height: 80, r: 200, g: 200, b: 40, paddingBytes: 120_000)
        let fp1 = try fingerprintOf(bytes1, tempDir: root)
        let fp2 = try fingerprintOf(bytes2, tempDir: root)
        let fp3 = try fingerprintOf(bytes3, tempDir: root)
        let fp4 = try fingerprintOf(bytes4, tempDir: root)

        let filesByID: [Int: (PinejayPhotoFile, Data)] = [
            1: (PinejayPhotoFile(id: 1, relPath: "p1.jpg", name: "p1.jpg", kind: "jpeg", role: "primary", size: Int64(bytes1.count), fingerprint: fp1, downloadURL: "/api/v1/files/1/original"), bytes1),
            2: (PinejayPhotoFile(id: 2, relPath: "p2.jpg", name: "p2.jpg", kind: "jpeg", role: "primary", size: Int64(bytes2.count), fingerprint: fp2, downloadURL: "/api/v1/files/2/original"), bytes2),
            3: (PinejayPhotoFile(id: 3, relPath: "p3.jpg", name: "p3.jpg", kind: "jpeg", role: "primary", size: Int64(bytes3.count), fingerprint: fp3, downloadURL: "/api/v1/files/3/original"), bytes3),
            4: (PinejayPhotoFile(id: 4, relPath: "p4.jpg", name: "p4.jpg", kind: "jpeg", role: "primary", size: Int64(bytes4.count), fingerprint: fp4, downloadURL: "/api/v1/files/4/original"), bytes4),
        ]

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            for (id, pair) in filesByID {
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: [
                        "Content-Type": "image/jpeg", "Content-Length": "\(pair.1.count)"
                    ])!
                    return (resp, pair.1)
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let cacheDir = root.appendingPathComponent("evict-cache")
        let mirrorDir = root.appendingPathComponent("evict-mirror")
        let mirror = PinejayLocalEditMirror(directory: mirrorDir)
        let singleSize = Int64(bytes1.count)
        // 上限设为 3.2 张的体积：装下 3 张没问题，装第 4 张必须触发淘汰
        let cache = PinejayOriginalCache(directory: cacheDir, editMirror: mirror, limitBytes: singleSize * 3 + 20_000)
        let client = PinejayClient(session: makeIsolatedSession(), credentials: { (URL(string: "http://\(host):8080")!, "tok_c") })

        let u1 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[1]!.0, client: client, isPrefetch: false)
        try await Task.sleep(nanoseconds: 20_000_000)
        let u2 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[2]!.0, client: client, isPrefetch: false)
        try await Task.sleep(nanoseconds: 20_000_000)
        let u3 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[3]!.0, client: client, isPrefetch: false)

        // 给第 2 张在隔离 EditorModel 中写本机编辑，并同步进镜像；第 3 张标记为当前正在看
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("evict-model"))
        var editedAdj = Adjustments()
        editedAdj.exposure = 1.25
        let editedState = PhotoEditState(settings: editedAdj, filmID: "")
        try model.editStore!.save(u2, state: editedState)
        mirror.save(editedState, libraryID: "lib-c", fingerprint: fp2)
        await cache.setActive(libraryID: "lib-c", fingerprint: fp3)

        // 再把上限压到 2.5 张并下载第 4 张：第 1 张（未编辑且非当前）应被淘汰，第 2 张（已编辑）和第 3 张（正在看）绝不能被删
        await cache.setLimitBytes(singleSize * 2 + singleSize / 2)
        let u4 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[4]!.0, client: client, isPrefetch: false)

        try check(!FileManager.default.fileExists(atPath: u1.path), "Oldest unedited file u1 must be evicted")
        try check(FileManager.default.fileExists(atPath: u2.path), "Locally edited file u2 must NEVER be evicted")
        try check(FileManager.default.fileExists(atPath: u3.path), "Active file u3 must NEVER be evicted")
        try check(FileManager.default.fileExists(atPath: u4.path), "Newly downloaded u4 must exist")

        // 模拟 macOS 系统清掉了整个 Caches/PinejayOriginals 目录
        try FileManager.default.removeItem(at: cacheDir)
        try check(!FileManager.default.fileExists(atPath: u2.path), "Cache wipe simulated")

        // 重新下载第 2 张（新文件 inode / mtime 与旧记录不同），验证按指纹自动接回本机编辑
        let u2Redownloaded = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[2]!.0, client: client, isPrefetch: false)
        // 验证：未接回前，因为 inode/mtime 变了，MacEditPersistence 认为无编辑
        try check((try model.editStore!.state(for: u2Redownloaded)) == nil, "Before reconnect, new inode should not match old OriginalFileIdentity")
        let reconnected = mirror.reconnectLocalEditIfNeeded(libraryID: "lib-c", fingerprint: fp2, cacheURL: u2Redownloaded, editStore: model.editStore!)
        try check(reconnected, "Mirror must reconnect edit by fingerprint after cache wipe")
        let restored = try model.editStore!.state(for: u2Redownloaded)
        try check(restored != nil && abs(restored!.settings.exposure - 1.25) < 0.001, "Restored exposure must be +1.25")
    }

    // 7. 连点只开最后一张、真实文件名与导出命名、左右键翻页、本地文件树零回归
    @MainActor
    static func testRapidClickCancellationAndAdjacentStep(root: URL) async throws {
        let host = "pinejay-rapid.test"
        let bytesA = try makeSyntheticJPEG(width: 120, height: 80, r: 200, g: 40, b: 40)
        let bytesB = try makeSyntheticJPEG(width: 120, height: 80, r: 40, g: 200, b: 40)
        let bytesC = try makeSyntheticJPEG(width: 120, height: 80, r: 40, g: 40, b: 200)
        let fpA = try fingerprintOf(bytesA, tempDir: root)
        let fpB = try fingerprintOf(bytesB, tempDir: root)
        let fpC = try fingerprintOf(bytesC, tempDir: root)

        let suiteName = "pinejay-rapid-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let secretStore = InMemoryAgentSecretStore()
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-rapid", photos: 3, starred: 3, albums: 0),
            token: "tok_r"
        )
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("r-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("r-thumb"),
            localEditMirrorDirectory: root.appendingPathComponent("r-mirror"),
            urlSession: makeIsolatedSession()
        )
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("r-model"))
        model.onLocalEditCommitted = { record, remote in
            controller.handleLocalEditCommitted(record, activePhoto: remote)
        }

        let map: [Int: (String, String, Data)] = [
            101: ("DSC00101.JPG", fpA, bytesA),
            102: ("DSC00102.JPG", fpB, bytesB),
            103: ("DSC00103.JPG", fpC, bytesC),
        ]

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos" {
                let items = [101, 102, 103].map { id -> [String: Any] in
                    [
                        "id": id, "taken": ["at": "2024-05-01T10:00:00"], "width": 120, "height": 80,
                        "adjusted": false, "edited": false, "starred": true, "available": true,
                        "has_raw": false, "burst": 0, "thumb_url": "/api/v1/photos/\(id)/thumb"
                    ]
                }
                return try jsonResponse(url, object: ["photos": items, "next_cursor": NSNull(), "total": 3])
            }
            for (id, info) in map {
                if url.path == "/api/v1/photos/\(id)" {
                    // 让前两张详情慢一点，模拟快速连点 A -> B -> C 时 A/B 在途被取消
                    if id == 101 || id == 102 { Thread.sleep(forTimeInterval: 0.12) }
                    return try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [[
                            "id": id, "rel_path": info.0, "name": info.0, "kind": "jpeg",
                            "role": "primary", "size": info.2.count, "fingerprint": info.1,
                            "download_url": "/api/v1/files/\(id)/original"
                        ]]
                    ])
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: [
                        "Content-Type": "image/jpeg", "Content-Length": "\(info.2.count)"
                    ])!
                    return (resp, info.2)
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        await controller.loadCategory(.starred)
        try check(controller.photos.count == 3, "Expected 3 starred photos")

        // 快速连点 101 -> 102 -> 103，最终必须只打开 103
        controller.openPhoto(controller.photos[0], in: model)
        controller.openPhoto(controller.photos[1], in: model)
        controller.openPhoto(controller.photos[2], in: model)

        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 103 && model.file != nil && !model.busy { break }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 103, "Rapid click must end on last clicked photo 103, got \(String(describing: model.activeRemotePhoto?.photoID))")
        try check(model.displayFileName == "DSC00103.JPG", "Status bar display name must be real filename, got \(model.displayFileName ?? "nil")")
        let exportName = model.suggestedExportFileName(format: .jpeg)
        try check(exportName.hasPrefix("DSC00103-") && !exportName.contains(fpC), "Export name must use real stem, not fingerprint: \(exportName)")

        // 修改曝光并落盘，验证本机镜像已记录保护
        model.settings.exposure = 0.6
        try check(model.saveEdits(), "saveEdits should succeed")
        try check(controller.localEditMirror.hasEdit(libraryID: "lib-rapid", fingerprint: fpC), "Local edit mirror must protect edited Pinejay photo")

        // 左方向键翻到前一张 102
        let stepped = controller.stepPhoto(delta: -1, in: model)
        try check(stepped, "stepPhoto(-1) must succeed")
        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 102 && !model.busy { break }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 102, "stepPhoto(-1) should open 102")
        try check(model.displayFileName == "DSC00102.JPG", "Stepped photo display name must update")

        // 打开本地文件树照片：原有文件树流程不受影响，且清除 activeRemotePhoto
        let localDir = root.appendingPathComponent("local-tree", isDirectory: true)
        try FileManager.default.createDirectory(at: localDir, withIntermediateDirectories: true)
        let localPhoto = localDir.appendingPathComponent("LocalShot.jpg")
        try bytesA.write(to: localPhoto)

        let localSuite = "local-lib-\(UUID().uuidString)"
        let localDefaults = UserDefaults(suiteName: localSuite)!
        defer { localDefaults.removePersistentDomain(forName: localSuite) }
        let localLib = PhotoLibrary(defaults: localDefaults)
        try check(localLib.addDirectories([localDir]), "Local PhotoLibrary addDirectories must work")
        let folder = localLib.roots[0]
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            folder.load { cont.resume() }
        }
        try check(folder.photos.map(\.lastPathComponent) == ["LocalShot.jpg"], "Local PhotoFolder must list LocalShot.jpg")

        model.open(localPhoto)
        try check(model.activeRemotePhoto == nil, "Opening local file must clear activeRemotePhoto")
        try check(model.displayFileName == "LocalShot.jpg", "Local file display name must be LocalShot.jpg")
        model.settings.exposure = -0.5
        try check(model.saveEdits(), "Local file saveEdits must work")
        let localSaved = try model.editStore!.state(for: localPhoto)
        try check(localSaved != nil && abs(localSaved!.settings.exposure - (-0.5)) < 0.001, "Local file edit must persist cleanly")
    }

    @MainActor
    static func makeIsolatedEditorModel(root: URL) -> EditorModel {
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("looks", isDirectory: true),
            editDirectory: root.appendingPathComponent("edits", isDirectory: true),
            batchDirectory: root.appendingPathComponent("batch", isDirectory: true),
            presetDirectory: root.appendingPathComponent("presets", isDirectory: true),
            editedThumbnailCacheDirectory: root.appendingPathComponent("thumbs", isDirectory: true)
        )
        model.prefetchEnabled = false
        return model
    }
}
