import Darwin
import Foundation
import RawLabKit

/// 松鸦 HTTP API v1 客户端：
/// - 局域网 `http://` 与公网 `https://`；
/// - 严格同源校验 + 重定向守卫，绝不将 Bearer 令牌泄露给其他主机/端口或 https→http 降级；
/// - 按 `Data` 块流式写盘下载（`URLSessionDataDelegate`），支持 `Range`/`If-Range` 断点续传与磁盘满识别。
final class PinejayClient: @unchecked Sendable {
    typealias CredentialsProvider = @Sendable () -> (baseURL: URL, token: String)?
    typealias SessionCredentialsProvider = @Sendable () -> PinejaySessionCredentials?
    typealias UnauthorizedHandler = @Sendable () -> Void
    typealias ChunkWriter = @Sendable (FileHandle, Data) throws -> Void

    private let session: URLSession
    private let delegate: PinejaySessionDelegate
    private let sessionCredentials: SessionCredentialsProvider
    private let onUnauthorized: UnauthorizedHandler
    let acceptLanguageHeader: String
    private var acceptLanguage: String { acceptLanguageHeader }
    private let chunkWriter: ChunkWriter

    init(
        configuration: URLSessionConfiguration = PinejayClient.makeDefaultConfiguration(),
        acceptLanguage: String = "zh-CN",
        sessionCredentials: @escaping SessionCredentialsProvider,
        onUnauthorized: @escaping UnauthorizedHandler = {},
        chunkWriter: @escaping ChunkWriter = { handle, data in try handle.write(contentsOf: data) }
    ) {
        self.acceptLanguageHeader = acceptLanguage
        self.sessionCredentials = sessionCredentials
        self.onUnauthorized = onUnauthorized
        self.chunkWriter = chunkWriter
        let sessionDelegate = PinejaySessionDelegate()
        self.delegate = sessionDelegate
        self.session = URLSession(configuration: configuration, delegate: sessionDelegate, delegateQueue: nil)
    }

    convenience init(
        configuration: URLSessionConfiguration = PinejayClient.makeDefaultConfiguration(),
        acceptLanguage: String = "zh-CN",
        credentials: @escaping CredentialsProvider,
        onUnauthorized: @escaping UnauthorizedHandler = {},
        chunkWriter: @escaping ChunkWriter = { handle, data in try handle.write(contentsOf: data) }
    ) {
        self.init(
            configuration: configuration,
            acceptLanguage: acceptLanguage,
            sessionCredentials: {
                guard let pair = credentials() else { return nil }
                return PinejaySessionCredentials(libraryID: "", baseURL: pair.baseURL, token: pair.token)
            },
            onUnauthorized: onUnauthorized,
            chunkWriter: chunkWriter
        )
    }

    deinit {
        session.finishTasksAndInvalidate()
    }

    static func makeDefaultConfiguration() -> URLSessionConfiguration {
        let config = URLSessionConfiguration.default
        config.timeoutIntervalForRequest = 30
        config.timeoutIntervalForResource = 600
        config.httpShouldSetCookies = false
        config.httpCookieAcceptPolicy = .never
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        config.urlCache = nil
        return config
    }

    static func isSameOrigin(_ a: URL, _ b: URL) -> Bool {
        guard let sa = a.scheme?.lowercased(), let sb = b.scheme?.lowercased(), sa == sb,
              let ha = a.host?.lowercased(), let hb = b.host?.lowercased(), ha == hb else {
            return false
        }
        let pa = a.port ?? (sa == "https" ? 443 : 80)
        let pb = b.port ?? (sb == "https" ? 443 : 80)
        return pa == pb
    }

    static func isDiskFullError(_ error: Error) -> Bool {
        let ns = error as NSError
        if ns.domain == NSCocoaErrorDomain && ns.code == NSFileWriteOutOfSpaceError {
            return true
        }
        if ns.domain == NSPOSIXErrorDomain && (ns.code == Int(ENOSPC) || ns.code == Int(EDQUOT)) {
            return true
        }
        if let underlying = ns.userInfo[NSUnderlyingErrorKey] as? Error {
            return isDiskFullError(underlying)
        }
        return false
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
        do {
            return try await decodeJSON(PinejayFolderChildrenResponse.self, for: req)
        } catch PinejayAPIError.serverError(let status, let code, let message)
            where status == 404 && PinejayErrorEnvelope.isUnknownAddress(code: code, message: message) {
            throw PinejayAPIError.serverTooOld
        }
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

    func fetchPhotoDetail(id: Int, expectedLibraryID: String? = nil) async throws -> PinejayPhotoDetail {
        let req = try authenticatedRequest(path: "/api/v1/photos/\(id)", expectedLibraryID: expectedLibraryID)
        return try await decodeJSON(PinejayPhotoDetail.self, for: req)
    }

    func fetchImageData(relativeOrAbsoluteURL: String) async throws -> Data {
        guard let (baseURL, token) = credentials() else { throw PinejayAPIError.unauthorized }
        let url = try resolveSameOriginURL(relativeOrAbsoluteURL, relativeTo: baseURL)
        var req = URLRequest(url: url)
        req.httpMethod = "GET"
        req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        req.setValue(acceptLanguage, forHTTPHeaderField: "Accept-Language")
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        try validateStatus(http, body: data, notifyUnauthorized: true)
        return data
    }

    /// 按块流式下载原图：支持 `Range`/`If-Range` 断点续传、磁盘满提示与清理、指纹核对或现算。
    /// 返回校验/计算后的 32 位小写内容指纹与最终落盘 URL。
    @discardableResult
    func downloadOriginal(
        downloadPath: String,
        stagingPartURL: URL,
        expectedSize: Int64,
        expectedFingerprint: String,
        destinationForFingerprint: @Sendable (String) -> URL,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws -> (url: URL, fingerprint: String) {
        guard let (baseURL, token) = credentials() else { throw PinejayAPIError.unauthorized }
        let url = try resolveSameOriginURL(downloadPath, relativeTo: baseURL)
        let fm = FileManager.default
        try fm.createDirectory(at: stagingPartURL.deletingLastPathComponent(), withIntermediateDirectories: true)

        let etagURL = stagingPartURL.deletingPathExtension().appendingPathExtension("etag")
        var attempt = 0
        while true {
            try Task.checkCancellation()
            attempt += 1
            let existingBytes = Self.fileSize(at: stagingPartURL)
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

            let outcome = try await runChunkedDownload(
                request: req,
                partURL: stagingPartURL,
                etagURL: etagURL,
                existingBytes: existingBytes,
                expectedSize: expectedSize,
                onProgress: onProgress
            )
            if outcome == .retryFromScratch && existingBytes > 0 && attempt == 1 {
                try? fm.removeItem(at: stagingPartURL)
                try? fm.removeItem(at: etagURL)
                continue
            }
            return try finalizeDownloadedPart(
                partURL: stagingPartURL,
                etagURL: etagURL,
                expectedFingerprint: expectedFingerprint,
                destinationForFingerprint: destinationForFingerprint
            )
        }
    }

    /// 兼容调用方的便捷封装：已知最终目标路径时直接落盘到 `destination`。
    func downloadOriginal(
        downloadPath: String,
        to destination: URL,
        expectedSize: Int64,
        expectedFingerprint: String,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws {
        _ = try await downloadOriginal(
            downloadPath: downloadPath,
            stagingPartURL: destination.appendingPathExtension("part"),
            expectedSize: expectedSize,
            expectedFingerprint: expectedFingerprint,
            destinationForFingerprint: { _ in destination },
            onProgress: onProgress
        )
    }

    // MARK: - 内部辅助

    private enum DownloadOutcome: Equatable {
        case completed
        case retryFromScratch
    }

    private func runChunkedDownload(
        request: URLRequest,
        partURL: URL,
        etagURL: URL,
        existingBytes: Int64,
        expectedSize: Int64,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws -> DownloadOutcome {
        let task = session.dataTask(with: request)
        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                let transfer = PinejayChunkTransfer(
                    partURL: partURL,
                    etagURL: etagURL,
                    existingBytes: existingBytes,
                    expectedSize: expectedSize,
                    requestURL: request.url,
                    chunkWriter: chunkWriter,
                    onProgress: onProgress,
                    validateStatus: { [weak self] http, body in
                        guard let self else { throw PinejayAPIError.invalidResponse }
                        try self.validateStatus(http, body: body, notifyUnauthorized: true)
                    },
                    mapNetworkError: { [weak self] err, url in
                        self?.mapNetworkError(err, requestURL: url) ?? PinejayAPIError.network(err.localizedDescription)
                    },
                    finish: { result in
                        switch result {
                        case .success(let outcome): continuation.resume(returning: outcome)
                        case .failure(let error): continuation.resume(throwing: error)
                        }
                    }
                )
                delegate.register(transfer, for: task.taskIdentifier)
                task.resume()
            }
        } onCancel: {
            task.cancel()
        }
    }

    private func finalizeDownloadedPart(
        partURL: URL,
        etagURL: URL,
        expectedFingerprint: String,
        destinationForFingerprint: (String) -> URL
    ) throws -> (url: URL, fingerprint: String) {
        try Task.checkCancellation()
        let fm = FileManager.default
        let actual: String
        do {
            actual = try PinejayFingerprint.compute(for: partURL).lowercased()
        } catch {
            try? fm.removeItem(at: partURL)
            try? fm.removeItem(at: etagURL)
            throw Self.isDiskFullError(error) ? PinejayAPIError.diskFull : error
        }

        let trimmedExpected = expectedFingerprint.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        if !trimmedExpected.isEmpty && actual != trimmedExpected {
            try? fm.removeItem(at: partURL)
            try? fm.removeItem(at: etagURL)
            throw PinejayAPIError.fingerprintMismatch(expected: trimmedExpected, actual: actual)
        }

        let finalURL = destinationForFingerprint(actual)
        do {
            try fm.createDirectory(at: finalURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            if fm.fileExists(atPath: finalURL.path) {
                try? fm.removeItem(at: finalURL)
            }
            try fm.moveItem(at: partURL, to: finalURL)
            try? fm.removeItem(at: etagURL)
        } catch {
            if Self.isDiskFullError(error) {
                try? fm.removeItem(at: partURL)
                try? fm.removeItem(at: etagURL)
                throw PinejayAPIError.diskFull
            }
            throw error
        }
        return (finalURL, actual)
    }

    func currentCredentials() -> (baseURL: URL, token: String)? {
        guard let creds = sessionCredentials() else { return nil }
        return (creds.baseURL, creds.token)
    }

    private func credentials() -> (baseURL: URL, token: String)? {
        currentCredentials()
    }

    func authenticatedRequest(
        path: String,
        method: String = "GET",
        queryItems: [URLQueryItem] = [],
        expectedLibraryID: String? = nil
    ) throws -> URLRequest {
        guard let creds = sessionCredentials() else { throw PinejayAPIError.unauthorized }
        if let expectedLibraryID, !expectedLibraryID.isEmpty, !creds.libraryID.isEmpty, creds.libraryID != expectedLibraryID {
            throw PinejayAPIError.libraryChanged
        }
        return makeRequest(baseURL: creds.baseURL, path: path, method: method, token: creds.token, queryItems: queryItems)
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

    func resolveSameOriginURL(_ raw: String, relativeTo baseURL: URL) throws -> URL {
        let resolved: URL?
        if raw.hasPrefix("http://") || raw.hasPrefix("https://") {
            resolved = URL(string: raw)
        } else {
            resolved = URL(string: raw, relativeTo: baseURL)?.absoluteURL
        }
        guard let resolved else { throw PinejayAPIError.invalidResponse }
        guard Self.isSameOrigin(resolved, baseURL) else {
            throw PinejayAPIError.crossOriginRejected
        }
        return resolved
    }

    func performData(_ req: URLRequest) async throws -> (Data, URLResponse) {
        do {
            return try await session.data(for: req)
        } catch is CancellationError {
            throw CancellationError()
        } catch let err as URLError where err.code == .cancelled {
            throw CancellationError()
        } catch {
            throw mapNetworkError(error, requestURL: req.url)
        }
    }

    func performUpload(_ req: URLRequest, file: URL) async throws -> (Data, URLResponse) {
        do {
            return try await session.upload(for: req, fromFile: file)
        } catch {
            throw mapNetworkError(error, requestURL: req.url)
        }
    }

    private func mapNetworkError(_ error: Error, requestURL: URL?) -> Error {
        if error is CancellationError { return CancellationError() }
        if let apiErr = error as? PinejayAPIError { return apiErr }
        if let urlErr = error as? URLError {
            if urlErr.code == .cancelled { return CancellationError() }
            if urlErr.code == .appTransportSecurityRequiresSecureConnection {
                return PinejayAPIError.externalHTTPBlocked
            }
            if let reqURL = requestURL,
               reqURL.scheme?.lowercased() == "http",
               let host = reqURL.host,
               !PinejayConnectionStore.isLocalHTTPHost(host) {
                return PinejayAPIError.externalHTTPBlocked
            }
        }
        return PinejayAPIError.network(error.localizedDescription)
    }

    func decodeJSON<T: Decodable>(_ type: T.Type, for req: URLRequest, notifyUnauthorized: Bool = true) async throws -> T {
        let (data, response) = try await performData(req)
        guard let http = response as? HTTPURLResponse else { throw PinejayAPIError.invalidResponse }
        try validateStatus(http, body: data, notifyUnauthorized: notifyUnauthorized)
        do {
            return try JSONDecoder().decode(T.self, from: data)
        } catch DecodingError.keyNotFound(let key, _)
            where key.stringValue == "edits" || key.stringValue == "library_id" {
            throw PinejayAPIError.serverTooOld
        } catch {
            throw PinejayAPIError.invalidResponse
        }
    }

    func validateStatus(_ http: HTTPURLResponse, body: Data, notifyUnauthorized: Bool) throws {
        if (300...399).contains(http.statusCode) {
            throw PinejayAPIError.crossOriginRejected
        }
        guard !(200...299).contains(http.statusCode) else { return }
        let envelope = try? JSONDecoder().decode(PinejayErrorEnvelope.self, from: body)
        let code = envelope?.error.code
        let message = envelope?.error.message ?? L10n.format("请求失败（HTTP %@）", String(http.statusCode))

        if code == "wrong_password" {
            throw PinejayAPIError.wrongPassword
        }
        if http.statusCode == 401 || code == "not_authenticated" {
            if notifyUnauthorized { onUnauthorized() }
            throw PinejayAPIError.unauthorized
        }
        if http.statusCode == 403 || code == "forbidden" {
            throw PinejayAPIError.forbidden
        }
        if http.statusCode == 429 || code == "too_many_attempts" {
            let headerRetry = http.value(forHTTPHeaderField: "Retry-After").flatMap(Int.init)
            throw PinejayAPIError.tooManyAttempts(retryAfter: envelope?.error.details?.retryAfter ?? headerRetry)
        }
        if http.statusCode == 400 && code == "invalid_parameter"
            && (envelope?.error.details?.parameter == "sort" || message.contains("sort")) {
            throw PinejayAPIError.serverTooOld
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
        if http.statusCode == 409 && code == "semantic_unavailable" {
            throw PinejayAPIError.semanticUnavailable(reason: envelope?.error.details?.reason)
        }
        if http.statusCode == 409 && code == "photo_not_ready" {
            throw PinejayAPIError.photoNotReady
        }
        throw PinejayAPIError.serverError(status: http.statusCode, code: code, message: message)
    }

    fileprivate static func fileSize(at url: URL) -> Int64 {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: url.path),
              let num = attrs[.size] as? NSNumber else {
            return 0
        }
        return num.int64Value
    }

    fileprivate static func resolveTotalBytes(http: HTTPURLResponse, startOffset: Int64, fallback: Int64) -> Int64 {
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

    // MARK: - 分块下载状态机与同源重定向守卫

    private final class PinejayChunkTransfer: @unchecked Sendable {
        private let lock = NSLock()
        private let partURL: URL
        private let etagURL: URL
        private let existingBytes: Int64
        private let expectedSize: Int64
        private let requestURL: URL?
        private let chunkWriter: ChunkWriter
        private let onProgress: @Sendable (Int64, Int64) -> Void
        private let validateStatus: (HTTPURLResponse, Data) throws -> Void
        private let mapNetworkError: (Error, URL?) -> Error
        private let finish: (Result<DownloadOutcome, Error>) -> Void

        private var finished = false
        private var handle: FileHandle?
        private var httpResponse: HTTPURLResponse?
        private var errorBody = Data()
        private var received: Int64 = 0
        private var totalBytes: Int64 = 0
        private var lastReported: Int64 = -1

        init(
            partURL: URL,
            etagURL: URL,
            existingBytes: Int64,
            expectedSize: Int64,
            requestURL: URL?,
            chunkWriter: @escaping ChunkWriter,
            onProgress: @escaping @Sendable (Int64, Int64) -> Void,
            validateStatus: @escaping (HTTPURLResponse, Data) throws -> Void,
            mapNetworkError: @escaping (Error, URL?) -> Error,
            finish: @escaping (Result<DownloadOutcome, Error>) -> Void
        ) {
            self.partURL = partURL
            self.etagURL = etagURL
            self.existingBytes = existingBytes
            self.expectedSize = expectedSize
            self.requestURL = requestURL
            self.chunkWriter = chunkWriter
            self.onProgress = onProgress
            self.validateStatus = validateStatus
            self.mapNetworkError = mapNetworkError
            self.finish = finish
        }

        func handleResponse(_ response: URLResponse, task: URLSessionDataTask) -> URLSession.ResponseDisposition {
            guard let http = response as? HTTPURLResponse else {
                complete(.failure(PinejayAPIError.invalidResponse))
                return .cancel
            }
            lock.withLock { httpResponse = http }
            if (300...399).contains(http.statusCode) {
                complete(.failure(PinejayAPIError.crossOriginRejected))
                return .cancel
            }
            if http.statusCode == 416 && existingBytes > 0 {
                complete(.success(.retryFromScratch))
                return .cancel
            }
            guard http.statusCode == 200 || http.statusCode == 206 else {
                return .allow
            }
            if let etag = http.value(forHTTPHeaderField: "ETag"), !etag.isEmpty {
                try? etag.write(to: etagURL, atomically: true, encoding: .utf8)
            }
            let fm = FileManager.default
            let isResume = (http.statusCode == 206 && existingBytes > 0)
            let startOffset: Int64 = isResume ? existingBytes : 0
            let total = PinejayClient.resolveTotalBytes(http: http, startOffset: startOffset, fallback: expectedSize)
            do {
                if !isResume {
                    try? fm.removeItem(at: partURL)
                    fm.createFile(atPath: partURL.path, contents: nil)
                } else if !fm.fileExists(atPath: partURL.path) {
                    fm.createFile(atPath: partURL.path, contents: nil)
                }
                let fileHandle = try FileHandle(forWritingTo: partURL)
                if isResume {
                    try fileHandle.seekToEnd()
                } else {
                    try fileHandle.truncate(atOffset: 0)
                }
                lock.withLock {
                    handle = fileHandle
                    received = startOffset
                    totalBytes = total
                    lastReported = startOffset
                }
                onProgress(startOffset, total)
                return .allow
            } catch {
                handleWriteFailure(error, task: task)
                return .cancel
            }
        }

        func handleData(_ data: Data, task: URLSessionDataTask) {
            let (isDone, fileHandle, isErrorResponse) = lock.withLock { () -> (Bool, FileHandle?, Bool) in
                if finished { return (true, nil, false) }
                if let h = handle { return (false, h, false) }
                return (false, nil, true)
            }
            guard !isDone else { return }
            if isErrorResponse {
                lock.withLock {
                    if errorBody.count < 16384 {
                        errorBody.append(data.prefix(16384 - errorBody.count))
                    }
                }
                return
            }
            guard let fileHandle else { return }
            do {
                try chunkWriter(fileHandle, data)
            } catch {
                handleWriteFailure(error, task: task)
                return
            }
            let report: (Int64, Int64)? = lock.withLock {
                received += Int64(data.count)
                if received - lastReported >= 64 * 1024 || lastReported < 0 {
                    lastReported = received
                    return (received, max(totalBytes, received))
                }
                return nil
            }
            if let (rec, tot) = report {
                onProgress(rec, tot)
            }
        }

        func handleCompletion(error: Error?) {
            let (alreadyDone, fileHandle, http, errBody, rec, tot) = lock.withLock {
                () -> (Bool, FileHandle?, HTTPURLResponse?, Data, Int64, Int64) in
                let h = handle
                handle = nil
                return (finished, h, httpResponse, errorBody, received, totalBytes)
            }
            if let fileHandle {
                try? fileHandle.synchronize()
                try? fileHandle.close()
            }
            guard !alreadyDone else { return }
            if let error {
                complete(.failure(mapNetworkError(error, requestURL)))
                return
            }
            guard let http else {
                complete(.failure(PinejayAPIError.invalidResponse))
                return
            }
            if http.statusCode != 200 && http.statusCode != 206 {
                do {
                    try validateStatus(http, errBody)
                    complete(.failure(PinejayAPIError.invalidResponse))
                } catch {
                    complete(.failure(error))
                }
                return
            }
            onProgress(rec, max(tot, rec))
            complete(.success(.completed))
        }

        private func handleWriteFailure(_ error: Error, task: URLSessionDataTask) {
            let fileHandle: FileHandle? = lock.withLock {
                let h = handle
                handle = nil
                return h
            }
            try? fileHandle?.close()
            if PinejayClient.isDiskFullError(error) {
                try? FileManager.default.removeItem(at: partURL)
                try? FileManager.default.removeItem(at: etagURL)
                complete(.failure(PinejayAPIError.diskFull))
            } else {
                complete(.failure(error))
            }
            task.cancel()
        }

        private func complete(_ result: Result<DownloadOutcome, Error>) {
            let shouldInvoke = lock.withLock { () -> Bool in
                guard !finished else { return false }
                finished = true
                return true
            }
            if shouldInvoke {
                finish(result)
            }
        }
    }

    private final class PinejaySessionDelegate: NSObject, URLSessionTaskDelegate, URLSessionDataDelegate, @unchecked Sendable {
        private let lock = NSLock()
        private var transfers: [Int: PinejayChunkTransfer] = [:]

        func register(_ transfer: PinejayChunkTransfer, for taskID: Int) {
            lock.withLock { transfers[taskID] = transfer }
        }

        private func transfer(for taskID: Int) -> PinejayChunkTransfer? {
            lock.withLock { transfers[taskID] }
        }

        private func takeTransfer(for taskID: Int) -> PinejayChunkTransfer? {
            lock.withLock { transfers.removeValue(forKey: taskID) }
        }

        func urlSession(
            _ session: URLSession,
            task: URLSessionTask,
            willPerformHTTPRedirection response: HTTPURLResponse,
            newRequest request: URLRequest,
            completionHandler: @escaping (URLRequest?) -> Void
        ) {
            guard let originalURL = task.originalRequest?.url,
                  let targetURL = request.url,
                  PinejayClient.isSameOrigin(originalURL, targetURL) else {
                completionHandler(nil)
                return
            }
            completionHandler(request)
        }

        func urlSession(
            _ session: URLSession,
            dataTask: URLSessionDataTask,
            didReceive response: URLResponse,
            completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
        ) {
            guard let transfer = transfer(for: dataTask.taskIdentifier) else {
                completionHandler(.allow)
                return
            }
            completionHandler(transfer.handleResponse(response, task: dataTask))
        }

        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
            transfer(for: dataTask.taskIdentifier)?.handleData(data, task: dataTask)
        }

        func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
            takeTransfer(for: task.taskIdentifier)?.handleCompletion(error: error)
        }
    }
}
