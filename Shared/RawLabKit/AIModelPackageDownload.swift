import Darwin
import Foundation

extension AIModelPackageStore {
    static let partialDownloadPrefix = "partial-"

    func partialArchiveURL(for descriptor: AIModelPackageDescriptor) -> URL {
        storageRoot.appendingPathComponent("\(Self.partialDownloadPrefix)\(descriptor.archiveSha256)", isDirectory: false)
    }

    /// 清理其他版本的断点续传临时文件。
    func removePartialDownloads(keeping keepName: String? = nil) {
        guard let items = try? FileManager.default.contentsOfDirectory(at: storageRoot, includingPropertiesForKeys: nil) else {
            return
        }
        for item in items where item.lastPathComponent.hasPrefix(Self.partialDownloadPrefix) {
            if item.lastPathComponent == keepName { continue }
            try? FileManager.default.removeItem(at: item)
        }
    }

    /// 上次的内容若是链接、目录或比整个包还大，不能接在后面写。
    func reusablePartialBytes(at partURL: URL, expectedBytes: UInt64) -> UInt64 {
        var st = stat()
        guard Darwin.lstat(partURL.path, &st) == 0 else { return 0 }
        let isRegular = (st.st_mode & S_IFMT) == S_IFREG
        let size = UInt64(max(0, st.st_size))
        if !isRegular || size > expectedBytes {
            try? FileManager.default.removeItem(at: partURL)
            return 0
        }
        return size
    }

    static func canResumeAfter(_ error: Error) -> Bool {
        if error is CancellationError { return true }
        guard let pkgError = error as? AIModelPackageError else { return false }
        switch pkgError {
        case .cancelled, .networkUnavailable, .expensiveNetworkUnavailable, .networkTimeout, .httpStatus, .networkError:
            return true
        default:
            return false
        }
    }

    /// 校验响应头并决定写入起点与打开方式（支持 206 断点续传与 200 回退）。
    static func resolveDownloadResponse(
        _ http: HTTPURLResponse,
        expectedBytes: UInt64,
        resume: Bool,
        initialBytes: UInt64
    ) -> Result<(startOffset: UInt64, openFlags: Int32), AIModelPackageError> {
        let resuming = initialBytes > 0
        if resuming && (http.statusCode == 206 || http.statusCode == 416) {
            let expectedRangePrefix = "bytes \(initialBytes)-"
            let contentRange = http.value(forHTTPHeaderField: "Content-Range") ?? ""
            guard http.statusCode == 206, contentRange.hasPrefix(expectedRangePrefix) else {
                return .failure(.archiveSizeMismatch(expected: expectedBytes, actual: initialBytes))
            }
            if http.expectedContentLength > 0 && initialBytes &+ UInt64(http.expectedContentLength) != expectedBytes {
                return .failure(.archiveSizeMismatch(expected: expectedBytes, actual: initialBytes &+ UInt64(http.expectedContentLength)))
            }
            return .success((initialBytes, O_CREAT | O_WRONLY | O_APPEND))
        }
        if http.statusCode == 200 {
            if http.expectedContentLength > 0 && UInt64(http.expectedContentLength) != expectedBytes {
                return .failure(.archiveSizeMismatch(expected: expectedBytes, actual: UInt64(http.expectedContentLength)))
            }
            return .success((0, O_CREAT | O_WRONLY | (resume ? O_TRUNC : O_EXCL)))
        }
        let error: AIModelPackageError = http.statusCode == 404 ? .httpNotFound : .httpStatus(http.statusCode)
        return .failure(error)
    }

    func streamDownload(
        from url: URL,
        to partURL: URL,
        expectedBytes: UInt64,
        resume: Bool = false,
        initialBytes: UInt64 = 0,
        allowsExpensiveNetworkAccess: Bool = true,
        cancellation: AIModelInstallCancellation,
        onBytesWritten: @escaping @Sendable (UInt64) -> Void
    ) async throws {
        let delegate = StreamingDownloadDelegate(
            partURL: partURL,
            expectedBytes: expectedBytes,
            resume: resume,
            initialBytes: initialBytes,
            allowLoopbackHTTP: allowLoopbackHTTP,
            cancellation: cancellation,
            onBytesWritten: onBytesWritten
        )
        let config = URLSessionConfiguration.ephemeral
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        config.urlCache = nil
        config.waitsForConnectivity = false
        config.allowsExpensiveNetworkAccess = allowsExpensiveNetworkAccess
        config.timeoutIntervalForRequest = 60
        config.timeoutIntervalForResource = 3600
        configureDownloadSession?(config)

        let queue = OperationQueue()
        queue.maxConcurrentOperationCount = 1
        queue.name = "rawlab.ai.model.download"
        let session = URLSession(configuration: config, delegate: delegate, delegateQueue: queue)
        defer {
            cancellation.attach(task: nil)
            session.invalidateAndCancel()
        }

        try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
            delegate.setContinuation(continuation)
            var request = URLRequest(url: url)
            request.httpMethod = "GET"
            request.cachePolicy = .reloadIgnoringLocalCacheData
            request.setValue("identity", forHTTPHeaderField: "Accept-Encoding")
            if initialBytes > 0 {
                request.setValue("bytes=\(initialBytes)-", forHTTPHeaderField: "Range")
            }
            let task = session.dataTask(with: request)
            cancellation.attach(task: task)
            if cancellation.isCancelled {
                delegate.finish(with: .failure(AIModelPackageError.cancelled))
                task.cancel()
                return
            }
            task.resume()
        }
    }
}
