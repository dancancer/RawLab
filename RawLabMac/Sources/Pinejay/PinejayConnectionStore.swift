import Foundation
import Observation

/// 松鸦连接状态与配置存储：令牌只放钥匙串（或测试内存 store），密码绝不落盘。
@MainActor
@Observable
final class PinejayConnectionStore {
    enum Keys {
        static let serverURL = "pinejay.serverURL"
        static let libraryID = "pinejay.libraryID"
        static let cacheLimitGB = "pinejay.cacheLimitGB"
        static let lastPhotoCount = "pinejay.lastPhotoCount"
    }

    nonisolated static let keychainService = "com.rawlab.mac.pinejay"

    private let defaults: UserDefaults
    private let secretStore: AgentSecretStoring

    var serverURLString: String {
        didSet { defaults.set(serverURLString, forKey: Keys.serverURL) }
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
    private(set) var hasToken: Bool = false
    var sessionExpired: Bool = false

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
        self.serverURLString = defaults.string(forKey: Keys.serverURL) ?? ""
        self.libraryID = defaults.string(forKey: Keys.libraryID) ?? ""
        let storedGB = defaults.integer(forKey: Keys.cacheLimitGB)
        self.cacheLimitGB = storedGB > 0 ? PinejayCacheLimitGB.parse(storedGB) : .gb10
        self.lastPhotoCount = defaults.integer(forKey: Keys.lastPhotoCount)
        self.hasToken = (try? loadToken())?.isEmpty == false
    }

    static func normalizeServerURL(_ raw: String) -> URL? {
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
        components.query = nil
        components.fragment = nil
        return components.url
    }

    func loadToken() throws -> String? {
        guard !libraryID.isEmpty else { return nil }
        return try secretStore.loadSecret(for: libraryID)
    }

    func saveConnectedSession(baseURL: URL, library: PinejayLibraryInfo, token: String) throws {
        try secretStore.saveSecret(token, for: library.libraryID)
        if !libraryID.isEmpty && libraryID != library.libraryID {
            try? secretStore.deleteSecret(for: libraryID)
        }
        serverURLString = baseURL.absoluteString
        libraryID = library.libraryID
        lastPhotoCount = library.photos
        hasToken = true
        sessionExpired = false
    }

    func markSessionExpired() {
        sessionExpired = true
    }

    func disconnect() {
        if !libraryID.isEmpty {
            try? secretStore.deleteSecret(for: libraryID)
        }
        libraryID = ""
        lastPhotoCount = 0
        hasToken = false
        sessionExpired = false
    }
}
