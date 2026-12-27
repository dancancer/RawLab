import Darwin
import Foundation
import Observation

struct PinejaySessionCredentials: Equatable, Sendable {
    let libraryID: String
    let baseURL: URL
    let token: String
}

/// 松鸦连接状态与配置存储：令牌只放钥匙串（或测试内存 store），密码绝不落盘。
/// 内存中保留一份加锁的 `(libraryID, baseURL, token)` 原子快照，避免后台网络请求阻塞主线程或跨库串发。
@MainActor
@Observable
final class PinejayConnectionStore {
    enum Keys {
        static let serverURL = "pinejay.serverURL"
        static let libraryID = "pinejay.libraryID"
        static let cacheLimitGB = "pinejay.cacheLimitGB"
        static let lastPhotoCount = "pinejay.lastPhotoCount"
        static let sendsFullSizeRender = "pinejay.sendsFullSizeRender"
    }

    nonisolated static let keychainService = "com.rawlab.mac.pinejay"

    private final class CredentialBox: @unchecked Sendable {
        private let lock = NSLock()
        private var value: PinejaySessionCredentials?

        func get() -> PinejaySessionCredentials? {
            lock.withLock { value }
        }

        func set(_ next: PinejaySessionCredentials?) {
            lock.withLock { value = next }
        }
    }

    private let defaults: UserDefaults
    private let secretStore: AgentSecretStoring
    private nonisolated let credentialBox = CredentialBox()

    var serverURLString: String {
        didSet {
            defaults.set(serverURLString, forKey: Keys.serverURL)
            refreshCachedCredentials()
        }
    }
    private(set) var libraryID: String {
        didSet { defaults.set(libraryID, forKey: Keys.libraryID) }
    }
    var cacheLimitGB: PinejayCacheLimitGB {
        didSet { defaults.set(cacheLimitGB.rawValue, forKey: Keys.cacheLimitGB) }
    }
    var lastPhotoCount: Int {
        didSet { defaults.set(lastPhotoCount, forKey: Keys.lastPhotoCount) }
    }
    /// 关掉时只传长边 2048 的，让松鸦里至少看得到修好的样子。
    var sendsFullSizeRender: Bool {
        didSet { defaults.set(sendsFullSizeRender, forKey: Keys.sendsFullSizeRender) }
    }
    private(set) var hasToken: Bool = false
    var sessionExpired: Bool = false
    @ObservationIgnored var onSessionExpired: (() -> Void)?

    var isConnected: Bool {
        !libraryID.isEmpty && baseURL != nil && hasToken && !sessionExpired
    }

    var hasSavedConnection: Bool {
        !libraryID.isEmpty && baseURL != nil && hasToken
    }

    var baseURL: URL? {
        Self.normalizeServerURL(serverURLString)
    }

    init(
        defaults: UserDefaults = .standard,
        secretStore: AgentSecretStoring = MacKeychainSecretStore(service: PinejayConnectionStore.keychainService)
    ) {
        self.defaults = defaults
        self.secretStore = secretStore
        let rawStoredURL = defaults.string(forKey: Keys.serverURL) ?? ""
        if let sanitized = Self.normalizeServerURL(rawStoredURL)?.absoluteString {
            self.serverURLString = sanitized
            if sanitized != rawStoredURL {
                defaults.set(sanitized, forKey: Keys.serverURL)
            }
        } else {
            self.serverURLString = rawStoredURL
        }
        self.libraryID = defaults.string(forKey: Keys.libraryID) ?? ""
        let storedGB = defaults.integer(forKey: Keys.cacheLimitGB)
        self.cacheLimitGB = storedGB > 0 ? PinejayCacheLimitGB.parse(storedGB) : .gb10
        self.lastPhotoCount = defaults.integer(forKey: Keys.lastPhotoCount)
        self.sendsFullSizeRender = defaults.object(forKey: Keys.sendsFullSizeRender) as? Bool ?? true
        let loadedToken = (try? loadToken()).flatMap { $0.isEmpty ? nil : $0 }
        self.hasToken = loadedToken != nil
        updateCachedCredentials(libraryID: self.libraryID, baseURL: Self.normalizeServerURL(self.serverURLString), token: loadedToken)
    }

    /// 规范化服务地址，明确移除 URL 中可能附带的用户名密码、query 与 fragment，防止口令落盘。
    nonisolated static func normalizeServerURL(_ raw: String) -> URL? {
        var trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        if !trimmed.contains("://") {
            trimmed = "http://" + trimmed
        }
        while trimmed.hasSuffix("/") {
            trimmed.removeLast()
        }
        guard var components = URLComponents(string: trimmed),
              let scheme = components.scheme?.lowercased(),
              (scheme == "http" || scheme == "https"),
              let host = components.host, !host.isEmpty else {
            return nil
        }
        components.scheme = scheme
        components.user = nil
        components.password = nil
        components.query = nil
        components.fragment = nil
        while components.path.hasSuffix("/") {
            components.path.removeLast()
        }
        return components.url
    }

    /// 判断某主机名是否属于 NSAllowsLocalNetworking 放行的本地/局域网目标（IP、localhost、单段主机名或 .local）。
    nonisolated static func isLocalHTTPHost(_ host: String) -> Bool {
        let lower = host.lowercased().trimmingCharacters(in: CharacterSet(charactersIn: "[]"))
        guard !lower.isEmpty else { return false }
        if lower == "localhost" || lower.hasSuffix(".local") || !lower.contains(".") {
            return true
        }
        var ipv4 = in_addr()
        if lower.withCString({ inet_pton(AF_INET, $0, &ipv4) }) == 1 { return true }
        var ipv6 = in6_addr()
        if lower.withCString({ inet_pton(AF_INET6, $0, &ipv6) }) == 1 { return true }
        return false
    }

    /// 后台网络线程无阻塞读取内存凭据快照（含原子绑定的 `libraryID`），无需信号量也不触碰钥匙串。
    nonisolated func snapshotSessionCredentials() -> PinejaySessionCredentials? {
        credentialBox.get()
    }

    nonisolated func snapshotCredentials() -> (baseURL: URL, token: String)? {
        guard let c = credentialBox.get() else { return nil }
        return (c.baseURL, c.token)
    }

    func loadToken() throws -> String? {
        guard !libraryID.isEmpty else { return nil }
        return try secretStore.loadSecret(for: libraryID)
    }

    func saveConnectedSession(baseURL: URL, library: PinejayLibraryInfo, token: String) throws {
        let sanitizedURL = Self.normalizeServerURL(baseURL.absoluteString) ?? baseURL
        try secretStore.saveSecret(token, for: library.libraryID)
        if !libraryID.isEmpty && libraryID != library.libraryID {
            try? secretStore.deleteSecret(for: libraryID)
        }
        serverURLString = sanitizedURL.absoluteString
        libraryID = library.libraryID
        lastPhotoCount = library.photos
        hasToken = true
        sessionExpired = false
        updateCachedCredentials(libraryID: library.libraryID, baseURL: sanitizedURL, token: token)
    }

    func takeImportHint() -> Bool {
        let key = "pinejay.didSuggestImport"
        guard !defaults.bool(forKey: key) else { return false }
        defaults.set(true, forKey: key)
        return true
    }

    func markSessionExpired() {
        sessionExpired = true
        updateCachedCredentials(libraryID: "", baseURL: nil, token: nil)
        onSessionExpired?()
    }

    func disconnect() {
        if !libraryID.isEmpty {
            try? secretStore.deleteSecret(for: libraryID)
        }
        libraryID = ""
        lastPhotoCount = 0
        hasToken = false
        sessionExpired = false
        updateCachedCredentials(libraryID: "", baseURL: nil, token: nil)
    }

    private func refreshCachedCredentials() {
        guard isConnected, let url = baseURL else {
            updateCachedCredentials(libraryID: "", baseURL: nil, token: nil)
            return
        }
        let existingToken = credentialBox.get()?.token
        updateCachedCredentials(libraryID: libraryID, baseURL: url, token: existingToken)
    }

    private func updateCachedCredentials(libraryID: String, baseURL: URL?, token: String?) {
        if let baseURL, let token, !token.isEmpty, !libraryID.isEmpty {
            credentialBox.set(PinejaySessionCredentials(libraryID: libraryID, baseURL: baseURL, token: token))
        } else {
            credentialBox.set(nil)
        }
    }
}
