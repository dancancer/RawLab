import Darwin
import Foundation
import Security

public protocol AgentWindowRpcHandler: AnyObject {
    func handleAgentRpc(method: String, params: [String: Any]) async throws -> [String: Any]
}

public final class AgentIpcServer: @unchecked Sendable {
    public static let maxFrameBytes = 16_777_216

    public let windowID: String
    public let directoryURL: URL
    public let socketURL: URL
    public let discoveryURL: URL
    public let activeURL: URL
    public let bearerToken: String
    public let startedAtMs: Int64

    private weak var handler: AgentWindowRpcHandler?
    private let acceptQueue = DispatchQueue(label: "com.rawlab.agent.ipc.accept", qos: .utility)
    private let clientQueue = DispatchQueue(label: "com.rawlab.agent.ipc.client", qos: .userInitiated, attributes: .concurrent)
    private let stateLock = NSLock()
    private var listenFD: Int32 = -1
    private var isRunning = false
    private var currentPhotoPath: String?

    public static func defaultDirectoryURL() -> URL {
        if let env = ProcessInfo.processInfo.environment["RAWLAB_AGENT_IPC_DIR"], !env.isEmpty {
            return URL(fileURLWithPath: env, isDirectory: true)
        }
        return FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Agent", isDirectory: true)
    }

    public init(
        windowID: String = "win-01",
        directoryURL: URL = AgentIpcServer.defaultDirectoryURL(),
        handler: AgentWindowRpcHandler? = nil
    ) throws {
        self.windowID = windowID
        self.directoryURL = directoryURL
        self.handler = handler
        self.startedAtMs = Int64(Date().timeIntervalSince1970 * 1000)
        self.bearerToken = try Self.generateToken()

        let pid = getpid()
        let preferredSockName = "rawlab-agent-v1-\(pid)-\(windowID).sock"
        let preferredSock = directoryURL.appendingPathComponent(preferredSockName)
        if preferredSock.path.utf8.count >= 103 {
            self.socketURL = directoryURL.appendingPathComponent("rl-\(pid)-\(windowID).sock")
        } else {
            self.socketURL = preferredSock
        }
        self.discoveryURL = directoryURL.appendingPathComponent("window-\(windowID).json")
        self.activeURL = directoryURL.appendingPathComponent("active.json")
    }

    public func setHandler(_ handler: AgentWindowRpcHandler?) {
        stateLock.lock()
        self.handler = handler
        stateLock.unlock()
    }

    public func start(activePhotoPath: String? = nil, markAsActiveWindow: Bool = true) throws {
        stateLock.lock()
        defer { stateLock.unlock() }
        if isRunning { return }

        currentPhotoPath = activePhotoPath
        try ensureSecureDirectory(directoryURL)
        sweepStaleFiles()

        unlink(socketURL.path)
        let fd = Darwin.socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else {
            throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
        }

        // Prevent SIGPIPE when client disconnects mid-write
        var noSigPipe: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let pathBytes = Array(socketURL.path.utf8CString)
        guard pathBytes.count <= MemoryLayout.size(ofValue: addr.sun_path) else {
            Darwin.close(fd)
            throw AgentRpcError(
                code: .invalidParams,
                message: "UDS socket path exceeds macOS sun_path limit (\(socketURL.path.utf8.count) bytes)"
            )
        }
        withUnsafeMutableBytes(of: &addr.sun_path) { rawPtr in
            rawPtr.copyBytes(from: pathBytes.map { UInt8(bitPattern: $0) })
        }

        let bindResult = withUnsafePointer(to: &addr) { ptr in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sockPtr in
                Darwin.bind(fd, sockPtr, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        guard bindResult == 0 else {
            let err = Int(errno)
            Darwin.close(fd)
            throw NSError(domain: NSPOSIXErrorDomain, code: err)
        }
        chmod(socketURL.path, 0o600)

        guard Darwin.listen(fd, 16) == 0 else {
            let err = Int(errno)
            Darwin.close(fd)
            unlink(socketURL.path)
            throw NSError(domain: NSPOSIXErrorDomain, code: err)
        }

        listenFD = fd
        isRunning = true

        try writeDiscoveryFilesLocked(markActive: markAsActiveWindow)

        acceptQueue.async { [weak self] in
            self?.acceptLoop(listenFD: fd)
        }
    }

    public func updateActivePhotoPath(_ path: String?, markActive: Bool = false) {
        stateLock.lock()
        defer { stateLock.unlock() }
        currentPhotoPath = path
        guard isRunning else { return }
        try? writeDiscoveryFilesLocked(markActive: markActive)
    }

    public func markWindowActive() {
        stateLock.lock()
        defer { stateLock.unlock() }
        guard isRunning else { return }
        try? writeDiscoveryFilesLocked(markActive: true)
    }

    public func stop() {
        stateLock.lock()
        let fd = listenFD
        listenFD = -1
        isRunning = false
        stateLock.unlock()

        if fd >= 0 {
            Darwin.shutdown(fd, SHUT_RDWR)
            Darwin.close(fd)
        }
        unlink(socketURL.path)
        unlink(discoveryURL.path)

        // Only remove active.json if it points to this window_id and pid
        if let data = try? Data(contentsOf: activeURL),
           let record = try? JSONDecoder().decode(AgentDiscoveryRecord.self, from: data),
           record.windowID == windowID && record.pid == getpid() {
            unlink(activeURL.path)
        }
    }

    deinit {
        stop()
    }

    // MARK: - Discovery & Hygiene

    private func writeDiscoveryFilesLocked(markActive: Bool) throws {
        let record = AgentDiscoveryRecord(
            version: 1,
            pid: getpid(),
            endpoint: socketURL.path,
            token: bearerToken,
            windowID: windowID,
            activePhotoPath: currentPhotoPath,
            startedAtMs: startedAtMs
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let data = try encoder.encode(record)
        try writeAtomicSecureFile(data: data, destination: discoveryURL)
        if markActive {
            try writeAtomicSecureFile(data: data, destination: activeURL)
        }
    }

    private func ensureSecureDirectory(_ dir: URL) throws {
        let fm = FileManager.default
        if !fm.fileExists(atPath: dir.path) {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
        }
        chmod(dir.path, 0o700)
    }

    private func writeAtomicSecureFile(data: Data, destination: URL) throws {
        let tmp = destination.deletingLastPathComponent()
            .appendingPathComponent(".\(destination.lastPathComponent).tmp.\(UUID().uuidString)")
        let fd = tmp.path.withCString { cPath in
            Darwin.open(cPath, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode_t(0o600))
        }
        guard fd >= 0 else {
            throw NSError(domain: NSPOSIXErrorDomain, code: Int(errno))
        }
        var closed = false
        defer {
            if !closed { Darwin.close(fd) }
        }
        let written: Int = data.withUnsafeBytes { buf in
            guard let base = buf.baseAddress else { return 0 }
            var total = 0
            while total < buf.count {
                let n = Darwin.write(fd, base.advanced(by: total), buf.count - total)
                if n <= 0 { return -1 }
                total += n
            }
            return total
        }
        guard written == data.count else {
            let err = Int(errno)
            unlink(tmp.path)
            throw NSError(domain: NSPOSIXErrorDomain, code: err)
        }
        fchmod(fd, 0o600)
        Darwin.close(fd)
        closed = true

        guard Darwin.rename(tmp.path, destination.path) == 0 else {
            let err = Int(errno)
            unlink(tmp.path)
            throw NSError(domain: NSPOSIXErrorDomain, code: err)
        }
        chmod(destination.path, 0o600)
    }

    private func sweepStaleFiles() {
        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(at: directoryURL, includingPropertiesForKeys: nil) else {
            return
        }
        let decoder = JSONDecoder()
        for entry in entries {
            let name = entry.lastPathComponent
            if name.hasPrefix("window-") && name.hasSuffix(".json") || name == "active.json" || name == "ipc-active.json" {
                if let data = try? Data(contentsOf: entry),
                   let record = try? decoder.decode(AgentDiscoveryRecord.self, from: data),
                   record.pid > 0,
                   !isProcessAlive(record.pid) {
                    unlink(entry.path)
                    if !record.endpoint.isEmpty {
                        unlink(record.endpoint)
                    }
                }
            }
        }
    }

    private func isProcessAlive(_ pid: Int32) -> Bool {
        if Darwin.kill(pid, 0) == 0 { return true }
        return errno == EPERM
    }

    // MARK: - Socket Accept & Request Dispatch

    private func acceptLoop(listenFD: Int32) {
        while true {
            var clientAddr = sockaddr_un()
            var clientLen = socklen_t(MemoryLayout<sockaddr_un>.size)
            let clientFD = withUnsafeMutablePointer(to: &clientAddr) { ptr in
                ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sockPtr in
                    Darwin.accept(listenFD, sockPtr, &clientLen)
                }
            }
            if clientFD < 0 {
                let err = errno
                if err == EINTR { continue }
                break
            }
            var noSigPipe: Int32 = 1
            setsockopt(clientFD, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))
            clientQueue.async { [weak self] in
                self?.handleClient(fd: clientFD)
            }
        }
    }

    private func handleClient(fd: Int32) {
        defer { Darwin.close(fd) }
        var readBuffer = Data()
        var chunk = [UInt8](repeating: 0, count: 65_536)

        while true {
            let n = Darwin.read(fd, &chunk, chunk.count)
            if n < 0 {
                if errno == EINTR { continue }
                return
            }
            if n == 0 {
                break
            }
            readBuffer.append(chunk, count: n)
            if readBuffer.count > Self.maxFrameBytes {
                let errPayload = makeErrorResponse(
                    id: nil,
                    error: AgentRpcError(code: .invalidRequest, message: "Request frame exceeds max_frame_bytes")
                )
                sendLine(errPayload, to: fd)
                return
            }

            while let newlineIdx = readBuffer.firstIndex(of: 0x0A) {
                let lineData = readBuffer.subdata(in: 0..<newlineIdx)
                readBuffer.removeSubrange(0...newlineIdx)
                if lineData.isEmpty { continue }

                let semaphore = DispatchSemaphore(value: 0)
                var responseData = Data()
                Task.detached(priority: .userInitiated) { [weak self] in
                    guard let self else {
                        semaphore.signal()
                        return
                    }
                    responseData = await self.processJSONLine(lineData)
                    semaphore.signal()
                }
                semaphore.wait()
                if !sendLine(responseData, to: fd) {
                    return
                }
            }
        }
    }

    @discardableResult
    private func sendLine(_ data: Data, to fd: Int32) -> Bool {
        var framed = data
        if framed.last != 0x0A {
            framed.append(0x0A)
        }
        return framed.withUnsafeBytes { buf in
            guard let base = buf.baseAddress else { return true }
            var sent = 0
            while sent < buf.count {
                let n = Darwin.write(fd, base.advanced(by: sent), buf.count - sent)
                if n <= 0 {
                    if n < 0 && errno == EINTR { continue }
                    return false
                }
                sent += n
            }
            return true
        }
    }

    private func currentHandler() -> AgentWindowRpcHandler? {
        stateLock.lock()
        defer { stateLock.unlock() }
        return handler
    }

    public func processJSONLine(_ data: Data) async -> Data {
        guard let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return makeErrorResponse(
                id: nil,
                error: AgentRpcError(code: .invalidRequest, message: "Invalid JSON-RPC request")
            )
        }

        let reqID = root["id"]
        guard (root["jsonrpc"] as? String) == "2.0",
              let method = root["method"] as? String, !method.isEmpty else {
            return makeErrorResponse(
                id: reqID,
                error: AgentRpcError(code: .invalidRequest, message: "Malformed JSON-RPC 2.0 envelope")
            )
        }

        var params = (root["params"] as? [String: Any]) ?? [:]

        // Constant-time bearer token check
        let authDict = params["_auth"] as? [String: Any]
        let providedToken = (authDict?["token"] as? String) ?? ""
        guard Self.timingSafeEqual(providedToken, bearerToken) else {
            return makeErrorResponse(
                id: reqID,
                error: AgentRpcError(code: .permissionDenied, message: "Invalid or missing IPC bearer token")
            )
        }
        params.removeValue(forKey: "_auth")

        // Validate window_id if passed explicitly
        if let requestedWindow = params["window_id"] as? String,
           !requestedWindow.isEmpty,
           requestedWindow != windowID {
            return makeErrorResponse(
                id: reqID,
                error: AgentRpcError(
                    code: .windowNotFound,
                    message: "Window '\(requestedWindow)' not found",
                    data: ["window_id": .string(requestedWindow)]
                )
            )
        }

        let activeHandler = currentHandler()

        guard let activeHandler else {
            return makeErrorResponse(
                id: reqID,
                error: AgentRpcError(code: .internalError, message: "Window handler unavailable")
            )
        }

        do {
            let result = try await activeHandler.handleAgentRpc(method: method, params: params)
            return makeSuccessResponse(id: reqID, result: result)
        } catch let rpcError as AgentRpcError {
            return makeErrorResponse(id: reqID, error: rpcError)
        } catch {
            return makeErrorResponse(
                id: reqID,
                error: AgentRpcError(code: .internalError, message: error.localizedDescription)
            )
        }
    }

    private func makeSuccessResponse(id: Any?, result: [String: Any]) -> Data {
        var obj: [String: Any] = ["jsonrpc": "2.0", "result": result]
        obj["id"] = id ?? NSNull()
        return (try? JSONSerialization.data(withJSONObject: obj, options: [])) ?? Data("{}".utf8)
    }

    private func makeErrorResponse(id: Any?, error: AgentRpcError) -> Data {
        var obj: [String: Any] = ["jsonrpc": "2.0", "error": error.toJSONObject()]
        obj["id"] = id ?? NSNull()
        return (try? JSONSerialization.data(withJSONObject: obj, options: [])) ?? Data("{}".utf8)
    }

    private static func generateToken() throws -> String {
        var bytes = [UInt8](repeating: 0, count: 32)
        let status = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        guard status == errSecSuccess else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    public static func timingSafeEqual(_ a: String, _ b: String) -> Bool {
        let aBytes = Array(a.utf8)
        let bBytes = Array(b.utf8)
        guard aBytes.count == bBytes.count, !aBytes.isEmpty else {
            return false
        }
        var diff: UInt8 = 0
        for i in 0..<aBytes.count {
            diff |= aBytes[i] ^ bBytes[i]
        }
        return diff == 0
    }
}
