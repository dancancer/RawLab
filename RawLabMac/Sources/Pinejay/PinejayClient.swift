import Foundation

/// 松鸦 HTTP API v1 客户端：支持局域网 http/https、Bearer 令牌鉴权、分页查询、小图拉取与原图断点续传。
final class PinejayClient: @unchecked Sendable {
    typealias CredentialsProvider = @Sendable () -> (baseURL: URL, token: String)?
    typealias UnauthorizedHandler = @Sendable () -> Void

    private let session: URLSession
    private let credentials: CredentialsProvider
    private let onUnauthorized: UnauthorizedHandler
    private let acceptLanguage: String

    init(
        session: URLSession = PinejayClient.makeDefaultSession(),
        acceptLanguage: String = "zh-CN",
        credentials: @escaping CredentialsProvider,
        onUnauthorized: @escaping UnauthorizedHandler = {}
    ) {
        self.session = session
        self.acceptLanguage = acceptLanguage
        self.credentials = credentials
        self.onUnauthorized = onUnauthorized
    }

    static func makeDefaultSession() -> URLSession {
        let config = URLSessionConfiguration.default
        config.timeoutIntervalForRequest = 30
        config.timeoutIntervalForResource = 600
        config.httpShouldSetCookies = false
        config.httpCookieAcceptPolicy = .never
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        return URLSession(configuration: config)
    }

    // MARK: - 认证与连接

    func fetchSession(baseURL: URL) async throws -> PinejaySessionInfo {
        let req = makeRequest(baseURL: baseURL, path: "/api/v1/session", method: "GET", token: nil)
        return try await decodeJSON(PinejaySessionInfo.self, for: req, notifyUnauthorized: false)
    }

    func loginDevice(baseURL: URL, password: String, deviceName: String) async throws -> String {
        let trimmedDevice = String(deviceName.trimmingCharacters(in: .whitespacesAndNewlines).prefix(100))
        let name = trimmedDevice.isEmpty ? "RawLab Mac" : trimmedDevice
        var req = makeRequest(baseURL: baseURL, path: "/api/v1/session", method: "POST", token: nil)
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        req.httpBody = try JSONSerialization.data(withJSONObject: ["password": password, "device": name])
        let resp = try await decodeJSON(PinejayLoginResponse.self, for: req, notifyUnauthorized: false)
        guard resp.authenticated, let token = resp.token, !token.isEmpty else {
            throw PinejayAPIError.invalidResponse
        }
        return token
    }

    func fetchLibrary(baseURL: URL, token: String) async throws -> PinejayLibraryInfo {
        let req = makeRequest(baseURL: baseURL, path: "/api/v1/library", method: "GET", token: token)
        return try await decodeJSON(PinejayLibraryInfo.self, for: req, notifyUnauthorized: false)
    }

    // MARK: - 浏览接口

    func fetchFolders() async throws -> [PinejayFolder] {
        let req = try authenticatedRequest(path: "/api/v1/folders")
        return try await decodeJSON(PinejayFoldersResponse.self, for: req).folders
    }

    func fetchFolderChildren(folderID: Int, dir: String) async throws -> PinejayFolderChildrenResponse {
        var query: [URLQueryItem] = []
        if !dir.isEmpty {
            query.append(URLQueryItem(name: "dir", value: dir))
        }
        let req = try authenticatedRequest(path: "/api/v1/folders/\(folderID)/children", queryItems: query)
        return try await decodeJSON(PinejayFolderChildrenResponse.self, for: req)
    }

    func fetchAlbums() async throws -> [PinejayAlbum] {
        let req = try authenticatedRequest(path: "/api/v1/albums")
        return try await decodeJSON(PinejayAlbumsResponse.self, for: req).albums
    }

    func fetchTrips() async throws -> [PinejayTrip] {
        let req = try authenticatedRequest(path: "/api/v1/trips")
        return try await decodeJSON(PinejayTripsResponse.self, for: req).trips
    }

    func fetchPhotos(queryItems: [URLQueryItem], cursor: String? = nil, limit: Int = 100) async throws -> PinejayPhotosPage {
        var items = queryItems
        items.append(URLQueryItem(name: "limit", value: String(limit)))
        if let cursor, !cursor.isEmpty {
            items.append(URLQueryItem(name: "cursor", value: cursor))
        }
        let req = try authenticatedRequest(path: "/api/v1/photos", queryItems: items)
        return try await decodeJSON(PinejayPhotosPage.self, for: req)
    }

    func fetchPhotoDetail(id: Int) async throws -> PinejayPhotoDetail {
        let req = try authenticatedRequest(path: "/api/v1/photos/\(id)")
        return try await decodeJSON(PinejayPhotoDetail.self, for: req)
    }

    func fetchImageData(relativeOrAbsoluteURL: String) async throws -> Data {
        guard let (baseURL, token) = credentials() else { throw PinejayAPIError.unauthorized }
        guard let url = resolveURL(relativeOrAbsoluteURL, relativeTo: baseURL) else {
            throw PinejayAPIError.invalidResponse
        }
        var req = URLRequest(url: url)
        req.httpMethod = "GET"
        req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        req.setValue(acceptLanguage, forHTTPHeaderField: "Accept-Language")
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        try validateStatus(http, body: data, notifyUnauthorized: true)
        return data
    }

    /// 流式下载原图到目标缓存路径：用 `.part` + `.etag` 支持 `Range`/`If-Range` 断点续传，
    /// 下完校验松鸦指纹通过后再原子落盘。取消时保留 `.part` 以便续传。
    func downloadOriginal(
        downloadPath: String,
        to destination: URL,
        expectedSize: Int64,
        expectedFingerprint: String,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws {
        guard let (baseURL, token) = credentials() else { throw PinejayAPIError.unauthorized }
        guard let url = resolveURL(downloadPath, relativeTo: baseURL) else {
            throw PinejayAPIError.invalidResponse
        }
        let fm = FileManager.default
        try fm.createDirectory(at: destination.deletingLastPathComponent(), withIntermediateDirectories: true)

        let partURL = destination.appendingPathExtension("part")
        let etagURL = destination.appendingPathExtension("etag")

        var attempt = 0
        while true {
            try Task.checkCancellation()
            attempt += 1
            let existingBytes = Self.fileSize(at: partURL)
            let savedETag = (try? String(contentsOf: etagURL, encoding: .utf8))?
                .trimmingCharacters(in: .whitespacesAndNewlines)

            var req = URLRequest(url: url)
            req.httpMethod = "GET"
            req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
            req.setValue(acceptLanguage, forHTTPHeaderField: "Accept-Language")
            if existingBytes > 0 {
                req.setValue("bytes=\(existingBytes)-", forHTTPHeaderField: "Range")
                if let savedETag, !savedETag.isEmpty {
                    req.setValue(savedETag, forHTTPHeaderField: "If-Range")
                }
            }

            let asyncBytes: URLSession.AsyncBytes
            let response: URLResponse
            do {
                (asyncBytes, response) = try await session.bytes(for: req)
            } catch is CancellationError {
                throw CancellationError()
            } catch let urlError as URLError where urlError.code == .cancelled {
                throw CancellationError()
            } catch {
                throw PinejayAPIError.network(error.localizedDescription)
            }

            guard let http = response as? HTTPURLResponse else {
                throw PinejayAPIError.invalidResponse
            }

            if http.statusCode == 416 && existingBytes > 0 && attempt == 1 {
                try? fm.removeItem(at: partURL)
                try? fm.removeItem(at: etagURL)
                continue
            }

            if http.statusCode != 200 && http.statusCode != 206 {
                var errData = Data()
                for try await byte in asyncBytes {
                    errData.append(byte)
                    if errData.count >= 16384 { break }
                }
                try validateStatus(http, body: errData, notifyUnauthorized: true)
                throw PinejayAPIError.invalidResponse
            }

            if let responseETag = http.value(forHTTPHeaderField: "ETag"), !responseETag.isEmpty {
                try? responseETag.write(to: etagURL, atomically: true, encoding: .utf8)
            }

            let isResume = (http.statusCode == 206 && existingBytes > 0)
            let startOffset: Int64 = isResume ? existingBytes : 0
            let totalBytes = Self.resolveTotalBytes(http: http, startOffset: startOffset, fallback: expectedSize)

            if !isResume {
                try? fm.removeItem(at: partURL)
                fm.createFile(atPath: partURL.path, contents: nil)
            } else if !fm.fileExists(atPath: partURL.path) {
                fm.createFile(atPath: partURL.path, contents: nil)
            }

            let handle = try FileHandle(forWritingTo: partURL)
            var closeError: Error?
            do {
                if isResume {
                    try handle.seekToEnd()
                } else {
                    try handle.truncate(atOffset: 0)
                }
                var received = startOffset
                onProgress(received, totalBytes)

                var buffer = Data()
                buffer.reserveCapacity(64 * 1024)
                var lastReport = received

                for try await byte in asyncBytes {
                    try Task.checkCancellation()
                    buffer.append(byte)
                    if buffer.count >= 64 * 1024 {
                        try handle.write(contentsOf: buffer)
                        received += Int64(buffer.count)
                        buffer.removeAll(keepingCapacity: true)
                        if received - lastReport >= 128 * 1024 {
                            onProgress(received, totalBytes)
                            lastReport = received
                        }
                    }
                }
                if !buffer.isEmpty {
                    try handle.write(contentsOf: buffer)
                    received += Int64(buffer.count)
                    buffer.removeAll(keepingCapacity: false)
                }
                try handle.synchronize()
                onProgress(received, max(totalBytes, received))
            } catch {
                closeError = error
            }
            try? handle.close()

            if let closeError {
                if closeError is CancellationError { throw CancellationError() }
                if let urlErr = closeError as? URLError, urlErr.code == .cancelled { throw CancellationError() }
                throw PinejayAPIError.network(closeError.localizedDescription)
            }

            try Task.checkCancellation()

            // 下载完毕后核对松鸦三段内容指纹，不符则丢弃 .part 并报错
            if !expectedFingerprint.isEmpty {
                let actual = try PinejayFingerprint.compute(for: partURL)
                guard actual.caseInsensitiveCompare(expectedFingerprint) == .orderedSame else {
                    try? fm.removeItem(at: partURL)
                    try? fm.removeItem(at: etagURL)
                    throw PinejayAPIError.fingerprintMismatch(expected: expectedFingerprint, actual: actual)
                }
            }

            if fm.fileExists(atPath: destination.path) {
                try? fm.removeItem(at: destination)
            }
            try fm.moveItem(at: partURL, to: destination)
            try? fm.removeItem(at: etagURL)
            return
        }
    }

    // MARK: - 内部辅助

    private func authenticatedRequest(path: String, method: String = "GET", queryItems: [URLQueryItem] = []) throws -> URLRequest {
        guard let (baseURL, token) = credentials() else { throw PinejayAPIError.unauthorized }
        return makeRequest(baseURL: baseURL, path: path, method: method, token: token, queryItems: queryItems)
    }

    private func makeRequest(
        baseURL: URL,
        path: String,
        method: String,
        token: String?,
        queryItems: [URLQueryItem] = []
    ) -> URLRequest {
        var components = URLComponents(url: baseURL, resolvingAgainstBaseURL: false)!
        let basePath = components.path.hasSuffix("/") ? String(components.path.dropLast()) : components.path
        components.path = basePath + path
        if !queryItems.isEmpty {
            components.queryItems = queryItems
        }
        var req = URLRequest(url: components.url!)
        req.httpMethod = method
        req.setValue(acceptLanguage, forHTTPHeaderField: "Accept-Language")
        if let token, !token.isEmpty {
            req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        }
        return req
    }

    private func resolveURL(_ raw: String, relativeTo baseURL: URL) -> URL? {
        if raw.hasPrefix("http://") || raw.hasPrefix("https://") {
            return URL(string: raw)
        }
        return URL(string: raw, relativeTo: baseURL)?.absoluteURL
    }

    private func performData(_ req: URLRequest) async throws -> (Data, URLResponse) {
        do {
            return try await session.data(for: req)
        } catch is CancellationError {
            throw CancellationError()
        } catch let err as URLError where err.code == .cancelled {
            throw CancellationError()
        } catch {
            throw PinejayAPIError.network(error.localizedDescription)
        }
    }

    private func decodeJSON<T: Decodable>(_ type: T.Type, for req: URLRequest, notifyUnauthorized: Bool = true) async throws -> T {
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        try validateStatus(http, body: data, notifyUnauthorized: notifyUnauthorized)
        do {
            return try JSONDecoder().decode(T.self, from: data)
        } catch {
            throw PinejayAPIError.invalidResponse
        }
    }

    private func validateStatus(_ http: HTTPURLResponse, body: Data, notifyUnauthorized: Bool) throws {
        guard !(200...299).contains(http.statusCode) else { return }
        let envelope = try? JSONDecoder().decode(PinejayErrorEnvelope.self, from: body)
        let code = envelope?.error.code
        let message = envelope?.error.message ?? "请求失败（HTTP \(http.statusCode)）"

        if code == "wrong_password" {
            throw PinejayAPIError.wrongPassword
        }
        if http.statusCode == 401 || code == "not_authenticated" {
            if notifyUnauthorized { onUnauthorized() }
            throw PinejayAPIError.unauthorized
        }
        if http.statusCode == 429 || code == "too_many_attempts" {
            let headerRetry = http.value(forHTTPHeaderField: "Retry-After").flatMap(Int.init)
            throw PinejayAPIError.tooManyAttempts(retryAfter: envelope?.error.details?.retryAfter ?? headerRetry)
        }
        if http.statusCode == 503 || code == "folder_offline" {
            throw PinejayAPIError.folderOffline
        }
        if code == "file_missing" {
            throw PinejayAPIError.fileMissing
        }
        if http.statusCode == 409 && code == "file_changed" {
            throw PinejayAPIError.fileChanged
        }
        throw PinejayAPIError.serverError(status: http.statusCode, code: code, message: message)
    }

    private static func fileSize(at url: URL) -> Int64 {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let num = attrs[.size] as? NSNumber else {
            return 0
        }
        return num.int64Value
    }

    private static func resolveTotalBytes(http: HTTPURLResponse, startOffset: Int64, fallback: Int64) -> Int64 {
        if let contentRange = http.value(forHTTPHeaderField: "Content-Range"),
           let slash = contentRange.lastIndex(of: "/"),
           let total = Int64(contentRange[contentRange.index(after: slash)...]),
           total > 0 {
            return total
        }
        let expected = http.expectedContentLength
        if expected > 0 {
            return startOffset + expected
        }
        return fallback
    }
}
