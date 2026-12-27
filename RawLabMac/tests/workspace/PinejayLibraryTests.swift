import AppKit
import Darwin
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

// MARK: - 隔离假松鸦服务（URLProtocol，支持普通、分块慢速流式与重定向响应）

enum MockPinejayResult: Sendable {
    case simple(HTTPURLResponse, Data)
    case chunked(HTTPURLResponse, [Data], delayMs: Int)
    case redirect(HTTPURLResponse, URL)
}

final class MockPinejayURLProtocol: URLProtocol, @unchecked Sendable {
    typealias Handler = @Sendable (URLRequest) throws -> MockPinejayResult

    private static let lock = NSLock()
    private static var handlers: [String: Handler] = [:]
    private let stopLock = NSLock()
    private var stopped = false

    static func register(host: String, handler: @escaping Handler) {
        lock.withLock { handlers[host] = handler }
    }

    static func registerSimple(host: String, handler: @escaping @Sendable (URLRequest) throws -> (HTTPURLResponse, Data)) {
        register(host: host) { req in
            let (resp, data) = try handler(req)
            return .simple(resp, data)
        }
    }

    static func unregister(host: String) {
        _ = lock.withLock { handlers.removeValue(forKey: host) }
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
        let req = request
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self else { return }
            do {
                let result = try handler(req)
                if self.isStopped() { return }
                switch result {
                case .simple(let response, let data):
                    self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
                    if !data.isEmpty && !self.isStopped() {
                        self.client?.urlProtocol(self, didLoad: data)
                    }
                    if !self.isStopped() {
                        self.client?.urlProtocolDidFinishLoading(self)
                    }
                case .chunked(let response, let chunks, let delayMs):
                    self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
                    for chunk in chunks {
                        if self.isStopped() { return }
                        if delayMs > 0 {
                            Thread.sleep(forTimeInterval: Double(delayMs) / 1000.0)
                        }
                        if self.isStopped() { return }
                        if !chunk.isEmpty {
                            self.client?.urlProtocol(self, didLoad: chunk)
                        }
                    }
                    if !self.isStopped() {
                        self.client?.urlProtocolDidFinishLoading(self)
                    }
                case .redirect(let response, let nextURL):
                    var nextReq = req
                    nextReq.url = nextURL
                    self.client?.urlProtocol(self, wasRedirectedTo: nextReq, redirectResponse: response)
                    Thread.sleep(forTimeInterval: 0.02)
                    if !self.isStopped() {
                        self.client?.urlProtocol(self, didReceive: response, cacheStoragePolicy: .notAllowed)
                        self.client?.urlProtocolDidFinishLoading(self)
                    }
                }
            } catch {
                if !self.isStopped() {
                    self.client?.urlProtocol(self, didFailWithError: error)
                }
            }
        }
    }

    override func stopLoading() {
        stopLock.withLock { stopped = true }
    }

    private func isStopped() -> Bool {
        stopLock.withLock { stopped }
    }
}

/// 统计钥匙串访问次数的内存 store，用于验证常规请求不重复查钥匙串。
final class CountingSecretStore: AgentSecretStoring, @unchecked Sendable {
    private let lock = NSLock()
    private var values: [String: String] = [:]
    private(set) var loadCount = 0

    func loadSecret(for account: String) throws -> String? {
        lock.withLock {
            loadCount += 1
            return values[account]
        }
    }

    func saveSecret(_ value: String, for account: String) throws {
        lock.withLock { values[account] = value }
    }

    func deleteSecret(for account: String) throws {
        _ = lock.withLock { values.removeValue(forKey: account) }
    }
}

// MARK: - 断言与测试夹具

func check(_ condition: @autoclosure () throws -> Bool, _ message: String, file: StaticString = #filePath, line: UInt = #line) throws {
    if !(try condition()) {
        throw NSError(domain: "PinejayLibraryTests", code: 1, userInfo: [
            NSLocalizedDescriptionKey: "FAIL [\(file):\(line)]: \(message)"
        ])
    }
}

func makeIsolatedConfig() -> URLSessionConfiguration {
    let config = URLSessionConfiguration.ephemeral
    config.protocolClasses = [MockPinejayURLProtocol.self]
    config.timeoutIntervalForRequest = 10
    config.timeoutIntervalForResource = 30
    return config
}

func makeSyntheticJPEG(width: Int, height: Int, r: UInt8, g: UInt8, b: UInt8, paddingBytes: Int = 0) throws -> Data {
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
        var extra = [UInt8](repeating: 0, count: paddingBytes)
        for i in 0..<paddingBytes { extra[i] = UInt8((i &* 31 &+ Int(r)) & 0xff) }
        data.append(contentsOf: extra)
    }
    return data
}

func fingerprintOf(_ data: Data, tempDir: URL) throws -> String {
    let url = tempDir.appendingPathComponent("fp-\(UUID().uuidString).bin")
    try data.write(to: url)
    defer { try? FileManager.default.removeItem(at: url) }
    return try PinejayFingerprint.compute(for: url)
}

func jsonResponse(_ url: URL, status: Int = 200, object: Any, headers: [String: String] = [:]) throws -> (HTTPURLResponse, Data) {
    let data = try JSONSerialization.data(withJSONObject: object)
    var all = ["Content-Type": "application/json"]
    for (k, v) in headers { all[k] = v }
    let resp = HTTPURLResponse(url: url, statusCode: status, httpVersion: "HTTP/1.1", headerFields: all)!
    return (resp, data)
}

func requestBodyData(_ req: URLRequest) -> Data {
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

private func splitIntoChunks(_ data: Data, chunkSize: Int) -> [Data] {
    var chunks: [Data] = []
    var offset = 0
    while offset < data.count {
        let end = min(data.count, offset + chunkSize)
        chunks.append(data.subdata(in: offset..<end))
        offset = end
    }
    return chunks
}

@main
struct PinejayLibraryTests {
    static func main() {
        setbuf(stdout, nil)
        RawLabNativeBootstrap.registerAll()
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

        if ProcessInfo.processInfo.environment["PINEJAY_ONLY_TESTS"] == "reference" {
            try await PinejayReferenceTests.runAll(root: root)
            return
        }
        if ProcessInfo.processInfo.environment["PINEJAY_ONLY_TESTS"] == "album-export" {
            try await PinejayAlbumExportTests.runAll(root: root)
            return
        }
        if ProcessInfo.processInfo.environment["PINEJAY_ONLY_TESTS"] == "folder-tree" {
            try await PinejayFolderTreeTests.runAll(root: root)
            return
        }
        if ProcessInfo.processInfo.environment["PINEJAY_ONLY_TESTS"] == "multi-select" {
            try await PinejayMultiSelectTests.runAll(root: root)
            return
        }
        try testFingerprintVectors(root: root)
        print("PASS: 1. BLAKE2b-128 三段指纹与 Python hashlib 逐字节一致")

        try await testAuthSecurityATSAndRedirects(root: root)
        print("PASS: 2. 登录、token 模式、ATS、跨源/降级拦截、URL 去口令与内存凭据快照")

        try testPreferredFileSelection()
        print("PASS: 3. 多文件选择优先级（有编辑 > RAW > JPEG > primary）")

        try await testBrowsePagingOfflineThumbAndLegacyServer(root: root)
        print("PASS: 4. 浏览、分页、离线提示、小图缓存与旧版松鸦升级提示")

        try await testResumeMismatchDiskFullDetailInvalidationAndUnknownFingerprint(root: root)
        print("PASS: 5. 分块断点续传、指纹校验、磁盘满、失败清详情缓存与未知指纹现算")

        try await testCacheEvictionPartAccountingDisconnectProtectionAndReconnect(root: root)
        print("PASS: 6. 缓存淘汰、.part 计入与清理、断开/切服保在看原图、清缓存按指纹接回")

        try await testRapidClicksABASteppingDisplayNamesAndLocalTree(root: root)
        print("PASS: 7. 连点 A->B->C 与 A->B->A、左右翻页、真实文件名无泄露、文件树零回归")

        try await testPrefetchInProgressClickHandoffAndCancel(root: root)
        print("PASS: 8. 预下载进行中点击同一张无缝接力（含进度与取消）")

        try await testAllLocalEditPathsViaPersistenceNotification(root: root)
        print("PASS: 9. 通知驱动全路径本机编辑镜像（滑块/预设/粘贴/快照/暗房助手/撤销/重做/重置）")

        try await testNonExistentAndSymlinkedCacheDirRegistrationAndUnrecognizedFallback(root: root)
        print("PASS: 10. 不存在缓存目录、符号链接上级目录登记识别与未识别路径兜底保护+诊断")

        try await PinejaySyncTests.runAll(root: root)
        try await PinejayRenderTests.runAll(root: root)
        try await PinejayTodoTests.runAll(root: root)
        try await PinejayAutoRecipeTests.runAll(root: root)
        try await PinejayOpenTests.runAll(root: root)
        try await PinejayImportTests.runAll(root: root)
        try await PinejaySidebarLayoutTests.runAll(root: root)
        try await PinejayBurstZoomTests.runAll(root: root)
        try await PinejayReferenceTests.runAll(root: root)
        try await PinejayAlbumExportTests.runAll(root: root)
        try await PinejayFolderTreeTests.runAll(root: root)
        try await PinejayMultiSelectTests.runAll(root: root)
    }

    // 1. BLAKE2b-128 三段指纹测试
    static func testFingerprintVectors(root: URL) throws {
        let smallData = Data((0..<1024).map { UInt8(($0 * 17 + 5) & 0xff) })
        let smallURL = root.appendingPathComponent("small.bin")
        try smallData.write(to: smallURL)
        let smallFP = try PinejayFingerprint.compute(for: smallURL)
        try check(smallFP.count == 32, "Fingerprint must be 32 hex chars, got \(smallFP)")

        var largeData = Data(count: 600_000)
        largeData.withUnsafeMutableBytes { raw in
            let p = raw.bindMemory(to: UInt8.self)
            for i in 0..<p.count { p[i] = UInt8((i &* 13 &+ 7) & 0xff) }
        }
        let largeURL = root.appendingPathComponent("large.bin")
        try largeData.write(to: largeURL)
        let largeFP1 = try PinejayFingerprint.compute(for: largeURL)

        var largeUntouched = largeData
        largeUntouched[100_000] ^= 0xff
        try largeUntouched.write(to: largeURL)
        let largeFP2 = try PinejayFingerprint.compute(for: largeURL)
        try check(largeFP1 == largeFP2, "Untouched middle gap should keep same 3-segment fingerprint")

        var largeTailChanged = largeData
        largeTailChanged[599_999] ^= 0xff
        try largeTailChanged.write(to: largeURL)
        let largeFP3 = try PinejayFingerprint.compute(for: largeURL)
        try check(largeFP1 != largeFP3, "Tail segment mutation must change fingerprint")

        if let expectedSmall = ProcessInfo.processInfo.environment["PINEJAY_EXPECTED_SMALL_FP"] {
            try check(smallFP == expectedSmall, "Small FP mismatch: swift=\(smallFP) python=\(expectedSmall)")
        }
        if let expectedLarge = ProcessInfo.processInfo.environment["PINEJAY_EXPECTED_LARGE_FP"] {
            try check(largeFP1 == expectedLarge, "Large FP mismatch: swift=\(largeFP1) python=\(expectedLarge)")
        }
    }

    // 2. 登录、token 模式、ATS、跨源/降级拦截、URL 去口令、无信号量/无重复查钥匙串
    @MainActor
    static func testAuthSecurityATSAndRedirects(root: URL) async throws {
        // 2.0 校验 Info.plist ATS 仅保留 NSAllowsLocalNetworking，不含 NSAllowsArbitraryLoads
        let repoRoot = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        let plistURL = repoRoot.appendingPathComponent("Info.plist")
        let plistData = try Data(contentsOf: plistURL)
        let plist = try PropertyListSerialization.propertyList(from: plistData, format: nil) as? [String: Any]
        let ats = plist?["NSAppTransportSecurity"] as? [String: Any]
        try check((ats?["NSAllowsLocalNetworking"] as? Bool) == true, "Info.plist must keep NSAllowsLocalNetworking = true")
        try check(ats?["NSAllowsArbitraryLoads"] == nil, "Info.plist must NOT set NSAllowsArbitraryLoads")

        // 2.1 URL 中附带的用户名密码必须剥离且不保存
        let stripped = PinejayConnectionStore.normalizeServerURL("http://alice:hunter2@192.168.1.10:8080/sub/?x=1#frag")
        try check(stripped?.absoluteString == "http://192.168.1.10:8080/sub", "Must strip userinfo/query/fragment, got \(stripped?.absoluteString ?? "nil")")
        try check(PinejayConnectionStore.isLocalHTTPHost("192.168.1.10"), "LAN IPv4 is local")
        try check(PinejayConnectionStore.isLocalHTTPHost("nas.local"), ".local is local")
        try check(!PinejayConnectionStore.isLocalHTTPHost("photos.example.com"), "External domain must NOT be local")

        let host = "127.0.0.1"
        let evilHost = "evil-redirect.test"
        let suiteName = "pinejay-auth-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let secretStore = CountingSecretStore()
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("auth-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("auth-thumb"),
            syncStoreDirectory: root.appendingPathComponent("auth-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )

        final class AuthState: @unchecked Sendable {
            let lock = NSLock()
            var mode = "token"
            var tokenValid = true
            var receivedDevice: String?
            var evilSawToken = false
        }
        let state = AuthState()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let path = url.path
            if path == "/api/v1/session" && req.httpMethod == "GET" {
                let m = state.lock.withLock { state.mode }
                return .simple(try jsonResponse(url, object: ["authenticated": false, "mode": m]).0,
                               try jsonResponse(url, object: ["authenticated": false, "mode": m]).1)
            }
            if path == "/api/v1/session" && req.httpMethod == "POST" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                state.lock.withLock { state.receivedDevice = body["device"] as? String }
                if body["password"] as? String != "correct-horse-99" {
                    let (r, d) = try jsonResponse(url, status: 401, object: ["error": ["code": "wrong_password", "message": "密码不对"]])
                    return .simple(r, d)
                }
                let (r, d) = try jsonResponse(url, status: 201, object: ["authenticated": true, "token": "tok_secret_abc123"])
                return .simple(r, d)
            }
            if path == "/api/v1/library" {
                let valid = state.lock.withLock { state.tokenValid }
                guard valid, req.value(forHTTPHeaderField: "Authorization") == "Bearer tok_secret_abc123" else {
                    let (r, d) = try jsonResponse(url, status: 401, object: ["error": ["code": "not_authenticated", "message": "请先登录"]])
                    return .simple(r, d)
                }
                let (r, d) = try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-001",
                    "photos": 42, "starred": 3, "albums": 2
                ])
                return .simple(r, d)
            }
            if path == "/api/v1/folders" {
                let valid = state.lock.withLock { state.tokenValid }
                guard valid else {
                    let (r, d) = try jsonResponse(url, status: 401, object: ["error": ["code": "not_authenticated", "message": "请先登录"]])
                    return .simple(r, d)
                }
                let (r, d) = try jsonResponse(url, object: ["folders": []])
                return .simple(r, d)
            }
            if path == "/api/v1/redirect-cross" {
                let resp = HTTPURLResponse(url: url, statusCode: 302, httpVersion: "HTTP/1.1",
                                           headerFields: ["Location": "http://\(evilHost):8080/steal"])!
                return .redirect(resp, URL(string: "http://\(evilHost):8080/steal")!)
            }
            if path == "/api/v1/redirect-port" {
                let resp = HTTPURLResponse(url: url, statusCode: 302, httpVersion: "HTTP/1.1",
                                           headerFields: ["Location": "http://\(host):9999/steal"])!
                return .redirect(resp, URL(string: "http://\(host):9999/steal")!)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "not found"]])
            return .simple(r, d)
        }
        MockPinejayURLProtocol.register(host: evilHost) { req in
            if req.value(forHTTPHeaderField: "Authorization") != nil {
                state.lock.withLock { state.evilSawToken = true }
            }
            let (r, d) = try jsonResponse(req.url!, object: ["oops": true])
            return .simple(r, d)
        }
        defer {
            MockPinejayURLProtocol.unregister(host: host)
            MockPinejayURLProtocol.unregister(host: evilHost)
        }

        // 2a. 桌面版 token 模式（即使不填密码）必须明确拒绝
        let okTokenMode = await controller.connect(serverURL: "http://\(host):8080", password: "")
        try check(!okTokenMode, "Desktop token mode must be rejected")
        try check(controller.connectionError?.contains("桌面版") == true, "Expected desktop unsupported message")

        // 2b. 外网 http 域名连接失败时提示改用 https 或 IP
        let extHost = "photos.example.com"
        MockPinejayURLProtocol.register(host: extHost) { _ in
            throw URLError(.appTransportSecurityRequiresSecureConnection)
        }
        defer { MockPinejayURLProtocol.unregister(host: extHost) }
        let okExt = await controller.connect(serverURL: "http://\(extHost)", password: "secret")
        try check(!okExt, "External HTTP must fail")
        try check(controller.connectionError?.contains("https://") == true, "Must suggest https:// or IP, got: \(controller.connectionError ?? "nil")")

        // 2c. 密码模式登录（带 user:pass@ 的 URL 必须剥离口令再保存）
        state.lock.withLock { state.mode = "password" }
        let okWrong = await controller.connect(serverURL: "http://\(host):8080", password: "wrong-password")
        try check(!okWrong, "Wrong password must fail")

        let okGood = await controller.connect(serverURL: "http://user:leakedpwd@\(host):8080/", password: "correct-horse-99")
        try check(okGood, "Valid login should succeed, error=\(controller.connectionError ?? "nil")")
        try check(connection.serverURLString == "http://\(host):8080", "Userinfo & trailing slash must be stripped")
        let dumpedDefaults = defaults.dictionaryRepresentation().description
        try check(!dumpedDefaults.contains("correct-horse-99"), "Password leaked into UserDefaults!")
        try check(!dumpedDefaults.contains("leakedpwd"), "URL password leaked into UserDefaults!")
        try check(!dumpedDefaults.contains("tok_secret_abc123"), "Token leaked into UserDefaults!")

        // 2d. 内存凭据快照：后续多次请求不应重复访问钥匙串
        let loadsAfterConnect = secretStore.loadCount
        _ = try await controller.client.fetchFolders()
        _ = try await controller.client.fetchFolders()
        try check(secretStore.loadCount == loadsAfterConnect, "Requests must use in-memory credential snapshot, not query keychain every time")

        // 2e. 跨主机 / 跨端口 / 跨协议 URL 与重定向均拦截，且绝不泄露令牌
        var crossRejected = false
        do { _ = try await controller.client.fetchImageData(relativeOrAbsoluteURL: "http://\(evilHost):8080/thumb") }
        catch PinejayAPIError.crossOriginRejected { crossRejected = true }
        try check(crossRejected, "Cross-origin absolute URL must be rejected")

        var redirectRejected = false
        do { _ = try await controller.client.fetchImageData(relativeOrAbsoluteURL: "/api/v1/redirect-cross") }
        catch PinejayAPIError.crossOriginRejected { redirectRejected = true }
        try check(redirectRejected, "Cross-origin redirect must be rejected")

        var portRedirectRejected = false
        do { _ = try await controller.client.fetchImageData(relativeOrAbsoluteURL: "/api/v1/redirect-port") }
        catch PinejayAPIError.crossOriginRejected { portRedirectRejected = true }
        try check(portRedirectRejected, "Different-port redirect must be rejected")
        try check(!state.lock.withLock { state.evilSawToken }, "Bearer token must NEVER be sent to redirected host")
        try check(!PinejayClient.isSameOrigin(URL(string: "https://nas.local/a")!, URL(string: "http://nas.local/a")!), "HTTPS->HTTP downgrade must fail same-origin check")

        // 2f. 401 令牌失效 & 断开连接
        state.lock.withLock { state.tokenValid = false }
        await controller.loadCategory(.folders)
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(connection.sessionExpired, "401 must mark sessionExpired")
        try check(connection.snapshotCredentials() == nil, "Expired session must clear credential snapshot")

        controller.disconnect()
        try check(!connection.hasSavedConnection, "Disconnect must clear saved connection")
        try check(try secretStore.loadSecret(for: "lib-001") == nil, "Disconnect must delete keychain token")
    }

    // 3. 多文件选择优先级测试
    static func testPreferredFileSelection() throws {
        let jpg = PinejayPhotoFile(id: 1, relPath: "a.jpg", name: "a.jpg", kind: "jpeg", role: "primary", size: 100, fingerprint: "fp_jpg", downloadURL: "/api/v1/files/1/original")
        let raw = PinejayPhotoFile(id: 2, relPath: "a.arw", name: "a.arw", kind: "raw", role: "raw", size: 500, fingerprint: "fp_raw", downloadURL: "/api/v1/files/2/original")
        let heif = PinejayPhotoFile(id: 3, relPath: "a.heic", name: "a.heic", kind: "heif", role: "other", size: 80, fingerprint: "fp_heif", downloadURL: "/api/v1/files/3/original")

        let editedDetail = PinejayPhotoDetail(
            id: 10, available: true, files: [raw, jpg],
            edits: [PinejayPhotoEditSummary(fileID: 1, fileName: "a.jpg", version: 2, seq: 5, fingerprint: "fp_jpg", updatedAt: nil)]
        )
        try check(editedDetail.preferredFile()?.id == 1, "Edited file must take highest priority")
        try check(PinejayPhotoDetail(id: 11, available: true, files: [jpg, raw], edits: []).preferredFile()?.id == 2, "RAW must beat JPEG")
        try check(PinejayPhotoDetail(id: 12, available: true, files: [heif, jpg], edits: []).preferredFile()?.id == 1, "JPEG must beat non-JPEG fallback")
    }

    // 4. 浏览、按需分页、离线提示、小图缓存 + 旧版松鸦提示“请先更新松鸦”
    @MainActor
    static func testBrowsePagingOfflineThumbAndLegacyServer(root: URL) async throws {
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
            syncStoreDirectory: root.appendingPathComponent("b-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let thumbBytes = try makeSyntheticJPEG(width: 64, height: 48, r: 90, g: 140, b: 200)

        final class BrowseCounter: @unchecked Sendable {
            let lock = NSLock()
            var childrenDirs: [String] = []
            var photosCalls = 0
            var thumbCalls = 0
            var lastThumbAuth: String?
        }
        let counter = BrowseCounter()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
            let q = Dictionary(uniqueKeysWithValues: (comps.queryItems ?? []).map { ($0.name, $0.value ?? "") })

            if url.path == "/api/v1/folders" {
                return try jsonResponse(url, object: ["folders": [
                    ["id": 1, "path": "/photos/main", "name": NSNull(), "photos": 250, "status": "online"],
                    ["id": 2, "path": "/photos/usb", "name": "外接硬盘", "photos": 10, "status": "offline", "message": "未挂载"]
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
                        "id": i + 1, "taken": ["at": "2024-04-01T10:00:00"],
                        "width": 1600, "height": 1067, "adjusted": false, "edited": false,
                        "starred": q["starred"] == "true", "available": true, "has_raw": true,
                        "burst": 0, "thumb_url": "/api/v1/photos/\(i + 1)/thumb?v=1"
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

        await controller.loadCategory(.folders)
        try check(controller.folders.count == 2, "Expected 2 folders")
        try check(controller.folders[0].name == "main", "Null folder name should fall back to path last component")
        try check(controller.folders[1].isOffline, "Second folder must be offline")
        try check(counter.lock.withLock { counter.childrenDirs } == [""], "Should only fetch root level lazily")

        await controller.openFolder(controller.folders[0], dir: "2024")
        try check(controller.photos.count == 100, "First page must fetch 100 items, not all 250")
        try check(controller.nextCursor == "100", "Expected next cursor 100")
        controller.loadMorePhotosIfNeeded(currentIndex: 10)
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(controller.photos.count == 100, "Must NOT fetch page 2 while viewing top items")
        await controller.loadNextPage()
        try check(controller.photos.count == 200, "Second page should bring count to 200")

        await controller.loadCategory(.albums)
        try check(controller.albums.count == 1, "Albums should load")
        await controller.loadCategory(.trips)
        try check(controller.trips.count == 1, "Trips should load")
        await controller.loadCategory(.starred)
        try check(controller.photos.count == 2, "Starred should load 2 photos")

        let img1 = await controller.thumbnailImage(for: "/api/v1/photos/1/thumb?v=1")
        try check(img1 != nil, "Thumbnail must decode")
        try check(counter.lock.withLock { counter.lastThumbAuth } == "Bearer tok_browse", "Thumbnail must carry Bearer token")
        let img2 = await controller.thumbnailImage(for: "/api/v1/photos/1/thumb?v=1")
        try check(img2 != nil && counter.lock.withLock { counter.thumbCalls } == 1, "Thumbnail cache must serve repeat request")

        let isolatedModel = makeIsolatedEditorModel(root: root.appendingPathComponent("offline-model"))
        let offlineItem = PinejayPhotoItem(id: 999, width: 100, height: 100, available: false, hasRaw: true, thumbURL: "/api/v1/photos/999/thumb?v=1")
        controller.openPhoto(offlineItem, in: isolatedModel)
        try check(controller.openError?.contains("没有连上") == true, "Offline photo click must explain reason")

        // 旧版松鸦（缺少 library_id、缺少 edits、不支持 sort=name）统一提示“请先更新松鸦”
        let legacyHost = "pinejay-legacy.test"
        MockPinejayURLProtocol.registerSimple(host: legacyHost) { req in
            let url = req.url!
            if url.path == "/api/v1/library" {
                return try jsonResponse(url, object: ["version": "0.0.1", "platform": "linux", "photos": 1, "starred": 0, "albums": 0])
            }
            if url.path == "/api/v1/photos" {
                return try jsonResponse(url, status: 400, object: ["error": ["code": "invalid_parameter", "message": "sort：没有这种排序", "details": ["parameter": "sort"]]])
            }
            if url.path == "/api/v1/photos/1" {
                return try jsonResponse(url, object: ["id": 1, "available": true, "files": []])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "没有这个地址"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: legacyHost) }

        let legacyClient = PinejayClient(configuration: makeIsolatedConfig(), credentials: { (URL(string: "http://\(legacyHost):8080")!, "tok") })
        var legacyLib = false
        do { _ = try await legacyClient.fetchLibrary(baseURL: URL(string: "http://\(legacyHost):8080")!, token: "tok") }
        catch PinejayAPIError.serverTooOld { legacyLib = true }
        try check(legacyLib, "Missing library_id must report serverTooOld")

        var legacySort = false
        do { _ = try await legacyClient.fetchPhotos(queryItems: [URLQueryItem(name: "sort", value: "name")]) }
        catch PinejayAPIError.serverTooOld { legacySort = true }
        try check(legacySort, "400 invalid_parameter sort must report serverTooOld")

        var legacyEdits = false
        do { _ = try await legacyClient.fetchPhotoDetail(id: 1) }
        catch PinejayAPIError.serverTooOld { legacyEdits = true }
        try check(legacyEdits, "Missing edits in detail must report serverTooOld")

        var legacyChildren = false
        do { _ = try await legacyClient.fetchFolderChildren(folderID: 1, dir: "") }
        catch PinejayAPIError.serverTooOld { legacyChildren = true }
        try check(legacyChildren, "Missing /folders/{id}/children route must report serverTooOld")
        try check(PinejayAPIError.serverTooOld.localizedDescription.contains("更新松鸦"), "Legacy error message must say update Pinejay")
    }

    // 5. 分块断点续传、指纹不符拦截、磁盘满处理、失败清详情缓存、未知指纹现算
    @MainActor
    static func testResumeMismatchDiskFullDetailInvalidationAndUnknownFingerprint(root: URL) async throws {
        let host = "pinejay-dl.test"
        let fullBytes = try makeSyntheticJPEG(width: 240, height: 160, r: 180, g: 90, b: 60, paddingBytes: 220_000)
        let expectedFP = try fingerprintOf(fullBytes, tempDir: root)
        let updatedBytes = try makeSyntheticJPEG(width: 240, height: 160, r: 60, g: 180, b: 90, paddingBytes: 220_000)
        let updatedFP = try fingerprintOf(updatedBytes, tempDir: root)
        let splitAt = fullBytes.count / 2

        final class DLState: @unchecked Sendable {
            let lock = NSLock()
            var seenRangeHeader: String?
            var seenIfRangeHeader: String?
            var detailCallsForPhoto20 = 0
        }
        let dlState = DLState()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/files/5/original" {
                let range = req.value(forHTTPHeaderField: "Range")
                let ifRange = req.value(forHTTPHeaderField: "If-Range")
                dlState.lock.withLock {
                    dlState.seenRangeHeader = range
                    dlState.seenIfRangeHeader = ifRange
                }
                if range == "bytes=\(splitAt)-" && ifRange == "\"etag-resume-1\"" {
                    let tail = fullBytes.subdata(in: splitAt..<fullBytes.count)
                    let resp = HTTPURLResponse(url: url, statusCode: 206, httpVersion: "HTTP/1.1", headerFields: [
                        "ETag": "\"etag-resume-1\"",
                        "Content-Range": "bytes \(splitAt)-\(fullBytes.count - 1)/\(fullBytes.count)",
                        "Content-Length": "\(tail.count)"
                    ])!
                    return .chunked(resp, splitIntoChunks(tail, chunkSize: 32_768), delayMs: 0)
                }
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: [
                    "ETag": "\"etag-resume-1\"", "Content-Length": "\(fullBytes.count)"
                ])!
                return .simple(resp, fullBytes)
            }
            if url.path == "/api/v1/files/6/original" {
                var corrupted = fullBytes
                corrupted[corrupted.count - 1] ^= 0xff
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(corrupted.count)"])!
                return .simple(resp, corrupted)
            }
            if url.path == "/api/v1/photos/20" {
                let n = dlState.lock.withLock { () -> Int in
                    dlState.detailCallsForPhoto20 += 1
                    return dlState.detailCallsForPhoto20
                }
                // 第 1 次返回旧指纹，第 2 次返回服务端重扫后的新指纹
                let fp = n == 1 ? expectedFP : updatedFP
                let (r, d) = try jsonResponse(url, object: [
                    "id": 20, "available": true, "edits": [],
                    "files": [[
                        "id": 20, "rel_path": "changed.jpg", "name": "changed.jpg", "kind": "jpeg",
                        "role": "primary", "size": updatedBytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/20/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/20/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(updatedBytes.count)"])!
                return .simple(resp, updatedBytes)
            }
            if url.path == "/api/v1/photos/21" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 21, "available": true, "edits": [],
                    "files": [[
                        "id": 21, "rel_path": "unindexed.jpg", "name": "unindexed.jpg", "kind": "jpeg",
                        "role": "primary", "size": fullBytes.count, "fingerprint": NSNull(),
                        "download_url": "/api/v1/files/21/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/21/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(fullBytes.count)"])!
                return .simple(resp, fullBytes)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let client = PinejayClient(configuration: makeIsolatedConfig(), credentials: { (URL(string: "http://\(host):8080")!, "tok_dl") })

        // 5a. 断点续传
        let dest = root.appendingPathComponent("resume/photo.jpg")
        try FileManager.default.createDirectory(at: dest.deletingLastPathComponent(), withIntermediateDirectories: true)
        try fullBytes.subdata(in: 0..<splitAt).write(to: dest.appendingPathExtension("part"))
        try "\"etag-resume-1\"".write(to: dest.appendingPathExtension("etag"), atomically: true, encoding: .utf8)

        try await client.downloadOriginal(
            downloadPath: "/api/v1/files/5/original", to: dest,
            expectedSize: Int64(fullBytes.count), expectedFingerprint: expectedFP, onProgress: { _, _ in }
        )
        try check(dlState.lock.withLock { dlState.seenRangeHeader } == "bytes=\(splitAt)-", "Must send Range header from .part")
        try check(dlState.lock.withLock { dlState.seenIfRangeHeader } == "\"etag-resume-1\"", "Must send If-Range ETag")
        try check(try Data(contentsOf: dest) == fullBytes, "Resumed file bytes must match original")
        try check(!FileManager.default.fileExists(atPath: dest.appendingPathExtension("part").path), ".part must be moved on success")

        // 5b. 指纹不符拦截
        let badDest = root.appendingPathComponent("resume/corrupted.jpg")
        var caughtMismatch = false
        do {
            try await client.downloadOriginal(
                downloadPath: "/api/v1/files/6/original", to: badDest,
                expectedSize: Int64(fullBytes.count), expectedFingerprint: expectedFP, onProgress: { _, _ in }
            )
        } catch PinejayAPIError.fingerprintMismatch { caughtMismatch = true }
        try check(caughtMismatch, "Corrupted download must fail with fingerprintMismatch")
        try check(!FileManager.default.fileExists(atPath: badDest.path), "Corrupted file must not exist at destination")

        // 5c. 磁盘满错误（ENOSPC）必须明确提示磁盘空间不足，且删除半截 .part
        let diskFullClient = PinejayClient(
            configuration: makeIsolatedConfig(),
            credentials: { (URL(string: "http://\(host):8080")!, "tok_dl") },
            chunkWriter: { _, _ in throw NSError(domain: NSPOSIXErrorDomain, code: Int(ENOSPC)) }
        )
        let fullDest = root.appendingPathComponent("resume/enospc.jpg")
        var caughtDiskFull = false
        do {
            try await diskFullClient.downloadOriginal(
                downloadPath: "/api/v1/files/5/original", to: fullDest,
                expectedSize: Int64(fullBytes.count), expectedFingerprint: expectedFP, onProgress: { _, _ in }
            )
        } catch PinejayAPIError.diskFull { caughtDiskFull = true }
        try check(caughtDiskFull, "ENOSPC must throw PinejayAPIError.diskFull")
        try check(PinejayAPIError.diskFull.localizedDescription.contains("磁盘空间不足"), "Disk full message must mention disk space")
        try check(!FileManager.default.fileExists(atPath: fullDest.appendingPathExtension("part").path), "Disk full must clean up .part")

        // 5d. 打开失败清 detailCache，重试能拿到新指纹并成功打开
        let suiteName = "pinejay-dl-ctrl-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-dl", photos: 2, starred: 0, albums: 0),
            token: "tok_dl"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("dl-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("dl-thumb"),
            syncStoreDirectory: root.appendingPathComponent("dl-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("dl-model"))
        let item20 = PinejayPhotoItem(id: 20, width: 240, height: 160, available: true)
        controller.openPhoto(item20, in: model)
        for _ in 0..<60 {
            if controller.openError != nil { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        try check(controller.openError != nil, "First open with stale fingerprint must fail")
        controller.openPhoto(item20, in: model)
        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 20 && !model.busy { break }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 20, "Retry must clear stale detailCache and open with new fingerprint")
        try check(model.activeRemotePhoto?.fingerprint == updatedFP, "Active fingerprint must match updated server fingerprint")

        // 5e. 服务端 fingerprint 为 null 时，下完现算真实 BLAKE2b 指纹作为文件名（不用 file_21）
        let item21 = PinejayPhotoItem(id: 21, width: 240, height: 160, available: true)
        controller.openPhoto(item21, in: model)
        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 21 && !model.busy { break }
            try await Task.sleep(nanoseconds: 50_000_000)
        }
        try check(model.activeRemotePhoto?.fingerprint == expectedFP, "Null server fingerprint must compute real BLAKE2b fingerprint")
        try check(model.activeRemotePhoto?.cacheURL.lastPathComponent == "\(expectedFP).jpg", "Cache file must be named by real fingerprint, never file_21")
        try check(!(model.activeRemotePhoto?.cacheURL.path.contains("file_21") ?? true), "Must never use file_21 in final cache path")
    }

    // 6. 缓存淘汰、孤儿 .part 计入与回收、断开/切服仍保护正在看的原图、清缓存重下接回编辑
    @MainActor
    static func testCacheEvictionPartAccountingDisconnectProtectionAndReconnect(root: URL) async throws {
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

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            for (id, pair) in filesByID {
                if url.path == "/api/v1/photos/\(id)" {
                    return try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [[
                            "id": id, "rel_path": pair.0.name, "name": pair.0.name, "kind": "jpeg",
                            "role": "primary", "size": pair.1.count, "fingerprint": pair.0.fingerprint!,
                            "download_url": pair.0.downloadURL
                        ]]
                    ])
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(pair.1.count)"])!
                    return (resp, pair.1)
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let cacheDir = root.appendingPathComponent("evict-cache")
        let syncDir = root.appendingPathComponent("evict-sync")
        let syncStore = PinejaySyncStore(directory: syncDir, legacyMirrorDirectory: nil)
        let singleSize = Int64(bytes1.count)
        let cache = PinejayOriginalCache(directory: cacheDir, syncStore: syncStore, limitBytes: singleSize * 3 + 20_000)
        let client = PinejayClient(configuration: makeIsolatedConfig(), credentials: { (URL(string: "http://\(host):8080")!, "tok_c") })

        let u1 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[1]!.0, client: client, isPrefetch: false).url
        try await Task.sleep(nanoseconds: 20_000_000)
        let u2 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[2]!.0, client: client, isPrefetch: false).url
        try await Task.sleep(nanoseconds: 20_000_000)
        let u3 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[3]!.0, client: client, isPrefetch: false).url

        // 写入孤儿 .part 文件并验证 stats() 计入占用且 clearEvictable() 能清理
        let orphanPart = cacheDir.appendingPathComponent("lib-c/orphan.arw.part")
        let orphanData = Data(repeating: 0xAB, count: 50_000)
        try orphanData.write(to: orphanPart)
        let statsWithPart = await cache.stats()
        try check(statsWithPart.totalBytes >= singleSize * 3 + 50_000, "Orphan .part bytes must be counted in stats()")

        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("evict-model"))
        var editedAdj = Adjustments()
        editedAdj.exposure = 1.25
        let editedState = PhotoEditState(settings: editedAdj, filmID: "")
        try model.editStore!.save(u2, state: editedState)
        let editedJSON = try PinejayEditCodec.encodeStateJSON(editedState)
        _ = syncStore.enqueueOutbox(libraryID: "lib-c", fingerprint: fp2, op: .put, stateJSON: editedJSON, unknownSlicesJSON: nil, summary: nil, photoID: 2)
        await cache.setActive(libraryID: "lib-c", fingerprint: fp3)

        await cache.setLimitBytes(singleSize * 2 + singleSize / 2)
        let u4 = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[4]!.0, client: client, isPrefetch: false).url

        try check(!FileManager.default.fileExists(atPath: orphanPart.path), "Orphan .part must be evicted first")
        try check(!FileManager.default.fileExists(atPath: u1.path), "Oldest unedited file u1 must be evicted")
        try check(FileManager.default.fileExists(atPath: u2.path), "Locally edited file u2 must NEVER be evicted")
        try check(FileManager.default.fileExists(atPath: u3.path), "Active file u3 must NEVER be evicted")
        try check(FileManager.default.fileExists(atPath: u4.path), "Newly downloaded u4 must exist")

        // 断开连接时画布仍开着第 3 张（无编辑），清理缓存绝不能把画布上正在看的文件删掉
        let suiteName = "pinejay-disc-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-c", photos: 4, starred: 0, albums: 0),
            token: "tok_c"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: cacheDir,
            thumbnailCacheDirectory: root.appendingPathComponent("evict-thumb"),
            syncStoreDirectory: syncDir,
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        controller.openPhoto(PinejayPhotoItem(id: 3, width: 100, height: 80, available: true), in: model)
        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 3 && !model.busy { break }
            try await Task.sleep(nanoseconds: 40_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 3, "Photo 3 should be active on canvas")
        controller.disconnect(clearingRemoteSelectionIn: model)
        _ = await controller.clearEvictableCache()
        try check(FileManager.default.fileExists(atPath: u3.path), "Disconnect + clearEvictable must NOT delete active photo still open on canvas")

        // 模拟 macOS 清空整个 Caches 目录后重下第 2 张，按指纹接回本机编辑
        try FileManager.default.removeItem(at: cacheDir)
        let u2Redownloaded = try await cache.ensureCached(libraryID: "lib-c", file: filesByID[2]!.0, client: client, isPrefetch: false).url
        try check((try model.editStore!.state(for: u2Redownloaded)) == nil, "Before reconnect, new inode must not match old record")
        let reconnected = syncStore.reconnectLocalEditIfNeeded(libraryID: "lib-c", fingerprint: fp2, cacheURL: u2Redownloaded, editStore: model.editStore!)
        try check(reconnected, "Sync store must reconnect edit by fingerprint after cache wipe")
        let restored = try model.editStore!.state(for: u2Redownloaded)
        try check(restored != nil && abs(restored!.settings.exposure - 1.25) < 0.001, "Restored exposure must be +1.25")
    }

    // 7. 连点 A->B->C 与 A->B->A、左右键翻页、真实文件名无泄露、文件树零回归
    @MainActor
    static func testRapidClicksABASteppingDisplayNamesAndLocalTree(root: URL) async throws {
        let host = "pinejay-rapid.test"
        let bytesA = try makeSyntheticJPEG(width: 120, height: 80, r: 200, g: 40, b: 40, paddingBytes: 60_000)
        let bytesB = try makeSyntheticJPEG(width: 120, height: 80, r: 40, g: 200, b: 40, paddingBytes: 60_000)
        let bytesC = try makeSyntheticJPEG(width: 120, height: 80, r: 40, g: 40, b: 200, paddingBytes: 60_000)
        let fpA = try fingerprintOf(bytesA, tempDir: root)
        let fpB = try fingerprintOf(bytesB, tempDir: root)
        let fpC = try fingerprintOf(bytesC, tempDir: root)

        let suiteName = "pinejay-rapid-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-rapid", photos: 3, starred: 3, albums: 0),
            token: "tok_r"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("r-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("r-thumb"),
            syncStoreDirectory: root.appendingPathComponent("r-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("r-model"))
        controller.attach(to: model)

        let map: [Int: (String, String, Data)] = [
            101: ("DSC00101.JPG", fpA, bytesA),
            102: ("DSC00102.JPG", fpB, bytesB),
            103: ("DSC00103.JPG", fpC, bytesC),
        ]

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos" {
                let items = [101, 102, 103].map { id -> [String: Any] in
                    ["id": id, "taken": ["at": "2024-05-01T10:00:00"], "width": 120, "height": 80,
                     "adjusted": false, "edited": false, "starred": true, "available": true, "has_raw": false, "burst": 0]
                }
                let (r, d) = try jsonResponse(url, object: ["photos": items, "next_cursor": NSNull(), "total": 3])
                return .simple(r, d)
            }
            for (id, info) in map {
                if url.path == "/api/v1/photos/\(id)" {
                    if id == 101 || id == 102 { Thread.sleep(forTimeInterval: 0.08) }
                    let (r, d) = try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [[
                            "id": id, "rel_path": info.0, "name": info.0, "kind": "jpeg",
                            "role": "primary", "size": info.2.count, "fingerprint": info.1,
                            "download_url": "/api/v1/files/\(id)/original"
                        ]]
                    ])
                    return .simple(r, d)
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(info.2.count)"])!
                    return .chunked(resp, splitIntoChunks(info.2, chunkSize: 16_384), delayMs: 12)
                }
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        await controller.loadCategory(.starred)
        try check(controller.photos.count == 3, "Expected 3 starred photos")

        // 7a. 连点 A -> B -> C，只开 C
        controller.openPhoto(controller.photos[0], in: model)
        controller.openPhoto(controller.photos[1], in: model)
        controller.openPhoto(controller.photos[2], in: model)
        for _ in 0..<100 {
            if model.activeRemotePhoto?.photoID == 103 && model.file != nil && !model.busy { break }
            try await Task.sleep(nanoseconds: 40_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 103, "Rapid A->B->C must open 103")
        try check(model.displayFileName == "DSC00103.JPG", "Status bar name must be DSC00103.JPG")
        try check(model.displayFileName(for: model.file!) == "DSC00103.JPG", "displayFileName(for:) must hide fingerprint")
        try check(model.isRemoteCachedURL(model.file!), "isRemoteCachedURL must recognize Pinejay cache URL")
        try check(model.activeFolderReferenceCandidates().isEmpty, "Reference candidates must NOT scan Pinejay Caches directory")
        let exportName = model.suggestedExportFileName(format: .jpeg)
        try check(exportName.hasPrefix("DSC00103-") && !exportName.contains(fpC), "Export name must use real stem: \(exportName)")

        // 7b. 快速点 A -> B -> A，必须最终打开 A（不吞 CancellationError）
        controller.openPhoto(controller.photos[0], in: model)
        try await Task.sleep(nanoseconds: 25_000_000)
        controller.openPhoto(controller.photos[1], in: model)
        try await Task.sleep(nanoseconds: 15_000_000)
        controller.openPhoto(controller.photos[0], in: model)
        for _ in 0..<120 {
            if model.activeRemotePhoto?.photoID == 101 && !model.busy { break }
            try await Task.sleep(nanoseconds: 40_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 101, "Rapid A->B->A must open 101, got \(String(describing: model.activeRemotePhoto?.photoID))")

        // 7c. 右方向键翻到 102
        try check(controller.stepPhoto(delta: 1, in: model), "stepPhoto(+1) must succeed")
        for _ in 0..<100 {
            if model.activeRemotePhoto?.photoID == 102 && !model.busy { break }
            try await Task.sleep(nanoseconds: 40_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 102, "stepPhoto(+1) must open 102")

        // 7d. 本地文件树零回归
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
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in folder.load { cont.resume() } }
        try check(folder.photos.map(\.lastPathComponent) == ["LocalShot.jpg"], "Local PhotoFolder must list LocalShot.jpg")

        model.open(localPhoto)
        try check(model.activeRemotePhoto == nil, "Opening local file must clear activeRemotePhoto")
        try check(model.displayFileName == "LocalShot.jpg", "Local display name must be LocalShot.jpg")
    }

    // 8. 复现并验证：预下载进行中点击同一张照片，无缝接着下、进度条跟着走、能打开、也能取消
    @MainActor
    static func testPrefetchInProgressClickHandoffAndCancel(root: URL) async throws {
        let host = "pinejay-prefetch-handoff.test"
        let bytes1 = try makeSyntheticJPEG(width: 120, height: 80, r: 100, g: 120, b: 140, paddingBytes: 40_000)
        let bytes2 = try makeSyntheticJPEG(width: 120, height: 80, r: 180, g: 110, b: 90, paddingBytes: 180_000)
        let bytes3 = try makeSyntheticJPEG(width: 120, height: 80, r: 90, g: 180, b: 120, paddingBytes: 180_000)
        let fp1 = try fingerprintOf(bytes1, tempDir: root)
        let fp2 = try fingerprintOf(bytes2, tempDir: root)
        let fp3 = try fingerprintOf(bytes3, tempDir: root)

        final class PrefetchState: @unchecked Sendable {
            let lock = NSLock()
            var file2Requests = 0
            var file2Started = false
            var file3Started = false
        }
        let pfState = PrefetchState()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos" {
                let items = [1, 2, 3].map { id -> [String: Any] in
                    ["id": id, "taken": ["at": "2024-06-01T10:00:00"], "width": 120, "height": 80,
                     "adjusted": false, "edited": false, "starred": true, "available": true, "has_raw": false, "burst": 0]
                }
                let (r, d) = try jsonResponse(url, object: ["photos": items, "next_cursor": NSNull(), "total": 3])
                return .simple(r, d)
            }
            let table: [Int: (String, String, Data)] = [
                1: ("P1.JPG", fp1, bytes1), 2: ("P2.JPG", fp2, bytes2), 3: ("P3.JPG", fp3, bytes3)
            ]
            for (id, info) in table {
                if url.path == "/api/v1/photos/\(id)" {
                    let (r, d) = try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [[
                            "id": id, "rel_path": info.0, "name": info.0, "kind": "jpeg",
                            "role": "primary", "size": info.2.count, "fingerprint": info.1,
                            "download_url": "/api/v1/files/\(id)/original"
                        ]]
                    ])
                    return .simple(r, d)
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(info.2.count)"])!
                    if id == 2 {
                        pfState.lock.withLock {
                            pfState.file2Requests += 1
                            pfState.file2Started = true
                        }
                        // 分 12 块慢速下发（约 360 ms），确保能在半途点击它
                        return .chunked(resp, splitIntoChunks(info.2, chunkSize: max(1, info.2.count / 12)), delayMs: 30)
                    }
                    if id == 3 {
                        pfState.lock.withLock { pfState.file3Started = true }
                        return .chunked(resp, splitIntoChunks(info.2, chunkSize: max(1, info.2.count / 16)), delayMs: 40)
                    }
                    return .simple(resp, info.2)
                }
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let suiteName = "pinejay-pf-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-pf", photos: 3, starred: 3, albums: 0),
            token: "tok_pf"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("pf-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("pf-thumb"),
            syncStoreDirectory: root.appendingPathComponent("pf-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("pf-model"))

        await controller.loadCategory(.starred)
        controller.openPhoto(controller.photos[0], in: model)
        for _ in 0..<80 {
            if model.activeRemotePhoto?.photoID == 1 && !model.busy { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 1, "Photo 1 must open first")

        // 等后台预下载开始下载第 2 张（350ms 延迟后启动），下载到一半时直接点击第 2 张
        for _ in 0..<80 {
            if pfState.lock.withLock({ pfState.file2Started }) { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(pfState.lock.withLock { pfState.file2Started }, "Background prefetch for Photo 2 must have started")
        try await Task.sleep(nanoseconds: 90_000_000) // 下到约 1/3 时点击

        controller.openPhoto(controller.photos[1], in: model)
        var sawProgress = false
        for _ in 0..<120 {
            if let dl = controller.downloading, dl.photoID == 2, dl.receivedBytes > 0 {
                sawProgress = true
            }
            if model.activeRemotePhoto?.photoID == 2 && !model.busy { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(model.activeRemotePhoto?.photoID == 2, "Clicking photo mid-prefetch MUST open Photo 2 cleanly")
        try check(sawProgress, "Upgraded prefetch download must update foreground progress bar")
        try check(pfState.lock.withLock { pfState.file2Requests } == 1, "Should seamlessly continue single in-flight download without restarting")

        // 验证升级后的前台下载也能随时取消
        for _ in 0..<80 {
            if pfState.lock.withLock({ pfState.file3Started }) { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        controller.openPhoto(controller.photos[2], in: model)
        try await Task.sleep(nanoseconds: 40_000_000)
        controller.cancelActiveDownload()
        try await Task.sleep(nanoseconds: 80_000_000)
        try check(controller.downloading == nil, "Cancel must clear downloading banner")
        try check(model.activeRemotePhoto?.photoID == 2, "Cancelling Photo 3 must keep Photo 2 active")
    }

    // 9. 通过单一 MacEditPersistence.didChangeRecordsNotification 验证所有本机编辑路径
    @MainActor
    static func testAllLocalEditPathsViaPersistenceNotification(root: URL) async throws {
        let host = "pinejay-edits.test"
        let bytes = try makeSyntheticJPEG(width: 140, height: 100, r: 160, g: 130, b: 110, paddingBytes: 40_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/50" {
                return try jsonResponse(url, object: [
                    "id": 50, "available": true, "edits": [],
                    "files": [[
                        "id": 50, "rel_path": "EDIT50.JPG", "name": "EDIT50.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/50/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/50/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!
                return (resp, bytes)
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let suiteName = "pinejay-edits-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-edit", photos: 1, starred: 0, albums: 0),
            token: "tok_e"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("e-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("e-thumb"),
            syncStoreDirectory: root.appendingPathComponent("e-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = makeIsolatedEditorModel(root: root.appendingPathComponent("e-model"))
        controller.attach(to: model)

        controller.openPhoto(PinejayPhotoItem(id: 50, width: 140, height: 100, available: true), in: model)
        for _ in 0..<100 {
            if model.activeRemotePhoto?.photoID == 50 && model.file != nil && !model.busy { break }
            try await Task.sleep(nanoseconds: 40_000_000)
        }
        guard let cacheURL = model.file else { throw NSError(domain: "Test", code: 9) }

        func queuedExposure() -> Double? {
            guard let entry = controller.syncStore.outboxEntry(libraryID: "lib-edit", fingerprint: fp),
                  entry.op == .put,
                  let json = entry.stateJSON,
                  case .decoded(let state) = PinejayEditCodec.decodeStateJSON(json) else { return nil }
            return state.settings.exposure
        }

        // 9a. 滑块保存
        model.settings.exposure = 1.1
        try check(model.saveEdits(), "Slider saveEdits must succeed")
        try check(abs((queuedExposure() ?? 0) - 1.1) < 0.001, "Slider edit must queue exposure 1.1")

        // 9b. 撤销回未修改：队列变为 .delete，重新打开不会复活旧编辑
        model.undoAdjustment()
        try check(controller.syncStore.outboxEntry(libraryID: "lib-edit", fingerprint: fp)?.op == .delete, "Undo back to unmodified MUST enqueue delete")
        let resurrected = controller.syncStore.reconnectLocalEditIfNeeded(libraryID: "lib-edit", fingerprint: fp, cacheURL: cacheURL, editStore: model.editStore!)
        try check(!resurrected, "Reopening after undo must NOT resurrect undone edit")

        // 9c. 重做：队列重新变为 .put (+1.1)
        model.redoAdjustment()
        try check(abs((queuedExposure() ?? 0) - 1.1) < 0.001, "Redo must restore queued exposure 1.1")

        // 9d. 快照：保存快照（+1.1）-> 改到 -0.6 -> 恢复快照（+1.1）
        let snap = model.createEditSnapshot(name: "Warm+1.1")
        try check(snap != nil, "Snapshot creation must succeed (canCreate=\(model.canCreateEditSnapshot), snapErr=\(model.snapshotActionError ?? "nil"), saveErr=\(model.saveError ?? "nil"))")
        model.settings.exposure = -0.6
        try check(model.saveEdits(), "Save before snapshot restore must succeed")
        try check(abs((queuedExposure() ?? 0) - (-0.6)) < 0.001, "Queue should reflect -0.6")
        try check(model.applyEditSnapshot(snap!), "applyEditSnapshot must succeed")
        try check(abs((queuedExposure() ?? 0) - 1.1) < 0.001, "Snapshot restore must queue +1.1")

        // 9e. 预设
        model.settings.exposure = 0.45
        try check(model.saveEdits(), "Save before preset capture must succeed")
        let presetPayload = try model.capturePresetAdjustments(scope: .all)
        model.settings.exposure = -0.2
        try check(model.saveEdits(), "Reset before preset apply must succeed")
        let presetPrepared = try model.prepareAdjustmentPaste(payload: presetPayload, targets: [cacheURL], action: .preset)
        model.applyAdjustmentPaste(presetPrepared, skipping: [])
        try check(abs((queuedExposure() ?? 0) - 0.45) < 0.001, "Preset application must queue 0.45")

        // 9f. 粘贴调整
        model.settings.exposure = -0.35
        try check(model.saveEdits(), "Save before copy must succeed")
        let pastePayload = try model.copyAdjustments(scope: .all)
        model.settings.exposure = 0.9
        try check(model.saveEdits(), "Change before paste must succeed")
        let pastePrepared = try model.prepareAdjustmentPaste(payload: pastePayload, targets: [cacheURL], action: .paste)
        model.applyAdjustmentPaste(pastePrepared, skipping: [])
        try check(abs((queuedExposure() ?? 0) - (-0.35)) < 0.001, "Paste adjustment must queue -0.35")

        // 9g. 暗房助手（Agent 路径）
        var agentAdj = model.settings
        agentAdj.exposure = 0.75
        let identity = try OriginalFileIdentity(cacheURL)
        _ = try model.editStore!.saveState(
            identity: identity,
            state: PhotoEditState(settings: agentAdj, filmID: ""),
            provenance: EditProvenance(sourceKind: .agentAssistant, sourceNote: "darkroom-assistant", sourceTimestampMs: Int64(Date().timeIntervalSince1970 * 1000))
        )
        try check(abs((queuedExposure() ?? 0) - 0.75) < 0.001, "Agent edit must queue 0.75")

        // 9h. 重置回未修改：队列变为 .delete
        _ = try model.editStore!.resetToUnmodified(cacheURL)
        try check(controller.syncStore.outboxEntry(libraryID: "lib-edit", fingerprint: fp)?.op == .delete, "resetToUnmodified must enqueue delete")
    }

    // 10. 缓存目录事先不存在 / 上级目录是符号链接时的登记识别，以及未识别通知路径的兜底保护与诊断
    @MainActor
    static func testNonExistentAndSymlinkedCacheDirRegistrationAndUnrecognizedFallback(root: URL) async throws {
        let host = "pinejay-symlink.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 130, g: 170, b: 210, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/77" {
                return try jsonResponse(url, object: [
                    "id": 77, "available": true, "edits": [],
                    "files": [[
                        "id": 77, "rel_path": "SYM77.JPG", "name": "SYM77.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/77/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/77/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!
                return (resp, bytes)
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        // 10a. 缓存目录事先不存在（且放在 /tmp 符号链接下，模拟 /tmp -> /private/tmp 未解析场景）
        let nonExistentDir = URL(fileURLWithPath: "/tmp/rawlab-pinejay-nonexistent-\(UUID().uuidString)/nested/orig", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: nonExistentDir.deletingLastPathComponent().deletingLastPathComponent()) }
        try check(!FileManager.default.fileExists(atPath: nonExistentDir.path), "Precondition: cache dir must not exist yet")

        let suiteA = "pinejay-sym-a-\(UUID().uuidString)"
        let defaultsA = UserDefaults(suiteName: suiteA)!
        defer { defaultsA.removePersistentDomain(forName: suiteA) }
        let connA = PinejayConnectionStore(defaults: defaultsA, secretStore: InMemoryAgentSecretStore())
        try connA.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-nonexist", photos: 1, starred: 0, albums: 0),
            token: "tok_a"
        )
        let ctrlA = PinejayLibraryController(
            connection: connA,
            originalCacheDirectory: nonExistentDir,
            thumbnailCacheDirectory: root.appendingPathComponent("sym-a-thumb"),
            syncStoreDirectory: root.appendingPathComponent("sym-a-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let modelA = makeIsolatedEditorModel(root: root.appendingPathComponent("sym-a-model"))
        ctrlA.attach(to: modelA)
        ctrlA.openPhoto(PinejayPhotoItem(id: 77, width: 120, height: 80, available: true), in: modelA)
        for _ in 0..<100 {
            if modelA.activeRemotePhoto?.photoID == 77 && !modelA.busy { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        try check(modelA.activeRemotePhoto?.photoID == 77, "Photo 77 must open with non-existent initial cache dir")
        modelA.settings.exposure = 0.85
        try check(modelA.saveEdits(), "saveEdits must succeed")
        try check(ctrlA.syncStore.hasPendingUpload(libraryID: "lib-nonexist", fingerprint: fp), "Non-existent initial cache dir edit MUST be recognized and queued")

        // 10b. 上级目录是符号链接（模拟 Caches 指向外接盘）且目标缓存子目录事先不存在
        let externalReal = root.appendingPathComponent("external-drive-target", isDirectory: true)
        try FileManager.default.createDirectory(at: externalReal, withIntermediateDirectories: true)
        let symlinkParent = root.appendingPathComponent("symlink-caches", isDirectory: true)
        try FileManager.default.createSymbolicLink(at: symlinkParent, withDestinationURL: externalReal)
        let symlinkedCacheDir = symlinkParent.appendingPathComponent("PinejayOriginals", isDirectory: true)

        let suiteB = "pinejay-sym-b-\(UUID().uuidString)"
        let defaultsB = UserDefaults(suiteName: suiteB)!
        defer { defaultsB.removePersistentDomain(forName: suiteB) }
        let connB = PinejayConnectionStore(defaults: defaultsB, secretStore: InMemoryAgentSecretStore())
        try connB.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-symlink", photos: 1, starred: 0, albums: 0),
            token: "tok_b"
        )
        let ctrlB = PinejayLibraryController(
            connection: connB,
            originalCacheDirectory: symlinkedCacheDir,
            thumbnailCacheDirectory: root.appendingPathComponent("sym-b-thumb"),
            syncStoreDirectory: root.appendingPathComponent("sym-b-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let modelB = makeIsolatedEditorModel(root: root.appendingPathComponent("sym-b-model"))
        ctrlB.attach(to: modelB)
        ctrlB.openPhoto(PinejayPhotoItem(id: 77, width: 120, height: 80, available: true), in: modelB)
        for _ in 0..<100 {
            if modelB.activeRemotePhoto?.photoID == 77 && !modelB.busy { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        try check(modelB.activeRemotePhoto?.photoID == 77, "Photo 77 must open under symlinked parent dir")
        modelB.settings.exposure = -0.7
        try check(modelB.saveEdits(), "saveEdits under symlink parent must succeed")
        try check(ctrlB.syncStore.hasPendingUpload(libraryID: "lib-symlink", fingerprint: fp), "Symlinked parent dir edit MUST be recognized and queued")

        // 10c. 松鸦原图缓存目录下收到未登记路径的编辑通知：保护当前松鸦原图并记录诊断，但绝不写回松鸦
        let bogusFile = symlinkedCacheDir
            .appendingPathComponent("lib-symlink", isDirectory: true)
            .appendingPathComponent("bogus-unregistered.jpg")
        try FileManager.default.createDirectory(at: bogusFile.deletingLastPathComponent(), withIntermediateDirectories: true)
        try bytes.write(to: bogusFile)
        let bogusIdentity = try OriginalFileIdentity(bogusFile)
        var bogusAdj = Adjustments()
        bogusAdj.exposure = 0.5
        let bogusRecord = MacPhotoEditRecord(identity: bogusIdentity, state: PhotoEditState(settings: bogusAdj, filmID: ""))
        let canonEditDir = modelB.editDirectory.resolvingSymlinksInPath().standardizedFileURL.path
        if let entry = ctrlB.syncStore.outboxEntry(libraryID: "lib-symlink", fingerprint: fp) {
            ctrlB.syncStore.removeOutboxIfUnchanged(libraryID: "lib-symlink", fingerprint: fp, expectedGeneration: entry.generation)
        }
        let beforeDiag = ctrlB.unrecognizedEditNotificationCount
        NotificationCenter.default.post(
            name: MacEditPersistence.didChangeRecordsNotification,
            object: nil,
            userInfo: [
                MacEditPersistence.directoryPathUserInfoKey: canonEditDir,
                MacEditPersistence.changedRecordsUserInfoKey: [bogusIdentity.path: bogusRecord],
                MacEditPersistence.editedRevisionsUserInfoKey: [bogusIdentity.path: "rev-unmatched"]
            ]
        )
        try await Task.sleep(nanoseconds: 60_000_000)
        try check(ctrlB.unrecognizedEditNotificationCount == beforeDiag + 1, "Unrecognized cache edit notification must record diagnostic")
        try check(!ctrlB.syncStore.hasPendingUpload(libraryID: "lib-symlink", fingerprint: fp), "Unrecognized cache edit must NOT enqueue write-back to active photo")
        // 即使解除 active，兜底保护仍应阻止清理删除该原图
        await ctrlB.originalCache.setActive(libraryID: nil, fingerprint: nil)
        let cachedPath = modelB.file!.path
        _ = await ctrlB.clearEvictableCache()
        try check(FileManager.default.fileExists(atPath: cachedPath), "Fallback protection must prevent evicting active Pinejay photo after unrecognized notification")
    }

    @MainActor
    static func makeIsolatedEditorModel(root: URL) -> EditorModel {
        try? FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("looks", isDirectory: true),
            editDirectory: root.appendingPathComponent("Edits", isDirectory: true),
            batchDirectory: root.appendingPathComponent("batch", isDirectory: true),
            presetDirectory: root.appendingPathComponent("Presets", isDirectory: true),
            editedThumbnailCacheDirectory: root.appendingPathComponent("thumbs", isDirectory: true)
        )
        model.prefetchEnabled = false
        return model
    }
}
