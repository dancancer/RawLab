import Foundation
import Security

public enum AgentVlmProviderKind: String, CaseIterable, Codable, Identifiable, Sendable {
    case localVLM = "local_vlm"
    case openAICompatible = "openai_compatible"
    case anthropic = "anthropic"
    case gemini = "gemini"

    public var id: String { rawValue }

    public var isCloud: Bool { self != .localVLM }

    public var defaultEndpoint: String {
        switch self {
        case .localVLM: return "http://127.0.0.1:11434/v1"
        case .openAICompatible: return "https://api.openai.com/v1"
        case .anthropic: return "https://api.anthropic.com/v1"
        case .gemini: return "https://generativelanguage.googleapis.com/v1beta"
        }
    }

    public var defaultModel: String {
        switch self {
        case .localVLM: return "qwen2.5vl:7b"
        case .openAICompatible: return "gpt-4o"
        case .anthropic: return "claude-3-7-sonnet-latest"
        case .gemini: return "gemini-2.5-flash"
        }
    }
}

public protocol AgentSecretStoring: AnyObject, Sendable {
    func saveSecret(_ secret: String, for account: String) throws
    func loadSecret(for account: String) throws -> String?
    func deleteSecret(for account: String) throws
}

public final class MacKeychainSecretStore: AgentSecretStoring, @unchecked Sendable {
    public static let defaultService = "com.rawlab.mac.agent.vlm"
    private let service: String

    public init(service: String = MacKeychainSecretStore.defaultService) {
        self.service = service
    }

    public func saveSecret(_ secret: String, for account: String) throws {
        let trimmed = secret.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty {
            try deleteSecret(for: account)
            return
        }
        guard let data = trimmed.data(using: .utf8) else {
            throw AgentRpcError(code: .invalidParams, message: "API key must be valid UTF-8")
        }

        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
        ]
        SecItemDelete(query as CFDictionary)

        var addQuery = query
        addQuery[kSecValueData as String] = data
        addQuery[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        let status = SecItemAdd(addQuery as CFDictionary, nil)
        guard status == errSecSuccess else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }

    public func loadSecret(for account: String) throws -> String? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        var result: AnyObject?
        let status = SecItemCopyMatching(query as CFDictionary, &result)
        if status == errSecItemNotFound {
            return nil
        }
        guard status == errSecSuccess, let data = result as? Data else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
        return String(data: data, encoding: .utf8)
    }

    public func deleteSecret(for account: String) throws {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
        ]
        let status = SecItemDelete(query as CFDictionary)
        guard status == errSecSuccess || status == errSecItemNotFound else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status))
        }
    }
}

public final class InMemoryAgentSecretStore: AgentSecretStoring, @unchecked Sendable {
    private let lock = NSLock()
    private var storage: [String: String] = [:]

    public init() {}

    public func saveSecret(_ secret: String, for account: String) throws {
        lock.lock()
        defer { lock.unlock() }
        let trimmed = secret.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.isEmpty {
            storage.removeValue(forKey: account)
        } else {
            storage[account] = trimmed
        }
    }

    public func loadSecret(for account: String) throws -> String? {
        lock.lock()
        defer { lock.unlock() }
        return storage[account]
    }

    public func deleteSecret(for account: String) throws {
        lock.lock()
        defer { lock.unlock() }
        storage.removeValue(forKey: account)
    }
}

public enum AgentSecretRedactor {
    private static let patterns: [(regex: NSRegularExpression, replacement: String)] = {
        let defs: [(String, String)] = [
            (#"(?i)(authorization\s*[:=]\s*bearer\s+)[A-Za-z0-9._~+/=-]+"#, "$1[REDACTED]"),
            (#"(?i)(x-api-key\s*[:=]\s*)[^\s,;\"']+"#, "$1[REDACTED]"),
            (#"(?i)(x-goog-api-key\s*[:=]\s*)[^\s,;\"']+"#, "$1[REDACTED]"),
            (#"(?i)([?&](?:api_?key|key|token)=)[^&\s\"']+"#, "$1[REDACTED]"),
            (#"\bsk-(?:proj-|ant-)?[A-Za-z0-9_-]{8,}\b"#, "[REDACTED]"),
            (#"\bAIza[0-9A-Za-z_-]{12,}\b"#, "[REDACTED]"),
        ]
        return defs.compactMap { pattern, replacement in
            guard let regex = try? NSRegularExpression(pattern: pattern) else { return nil }
            return (regex, replacement)
        }
    }()

    public static func redact(_ text: String, extraSecrets: [String] = []) -> String {
        var result = text
        for secret in extraSecrets where !secret.isEmpty {
            result = result.replacingOccurrences(of: secret, with: "[REDACTED]")
        }
        for (regex, replacement) in patterns {
            let range = NSRange(result.startIndex..., in: result)
            result = regex.stringByReplacingMatches(in: result, options: [], range: range, withTemplate: replacement)
        }
        return result
    }
}

public struct AgentVlmProviderConfig: Equatable, Sendable {
    public var providerKind: AgentVlmProviderKind
    public var endpointURL: String
    public var model: String
    public var offlineOnly: Bool
    public var cloudUploadConsentGranted: Bool

    public init(
        providerKind: AgentVlmProviderKind = .localVLM,
        endpointURL: String? = nil,
        model: String? = nil,
        offlineOnly: Bool = true,
        cloudUploadConsentGranted: Bool = false
    ) {
        self.providerKind = providerKind
        self.endpointURL = endpointURL ?? providerKind.defaultEndpoint
        self.model = model ?? providerKind.defaultModel
        self.offlineOnly = offlineOnly
        self.cloudUploadConsentGranted = cloudUploadConsentGranted
    }

    public static func isLoopbackURL(_ rawURL: String) -> Bool {
        guard let url = URL(string: rawURL), let host = url.host?.lowercased() else {
            return false
        }
        let clean = host.trimmingCharacters(in: CharacterSet(charactersIn: "[]"))
        return clean == "127.0.0.1" || clean == "localhost" || clean == "::1"
    }

    public var isEndpointLoopback: Bool {
        Self.isLoopbackURL(endpointURL)
    }
}

@Observable
public final class DarkroomAgentSettingsStore {
    public enum Keys {
        public static let ipcTakeoverEnabled = "agent.ipcTakeoverEnabled"
        public static let providerKind = "agent.vlm.providerKind"
        public static let endpointURL = "agent.vlm.endpointURL"
        public static let model = "agent.vlm.model"
        public static let offlineOnly = "agent.vlm.offlineOnly"
        public static let cloudUploadConsentGranted = "agent.vlm.cloudUploadConsentGranted"
        public static let skillProfile = "rawlab.agent.skillProfile"
        public static let customSkillPath = "rawlab.agent.customSkillPath"
    }

    private let defaults: UserDefaults
    private let secretStore: AgentSecretStoring

    public var ipcTakeoverEnabled: Bool {
        didSet { defaults.set(ipcTakeoverEnabled, forKey: Keys.ipcTakeoverEnabled) }
    }
    public var providerKind: AgentVlmProviderKind {
        didSet { defaults.set(providerKind.rawValue, forKey: Keys.providerKind) }
    }
    public var endpointURL: String {
        didSet { defaults.set(endpointURL, forKey: Keys.endpointURL) }
    }
    public var model: String {
        didSet { defaults.set(model, forKey: Keys.model) }
    }
    public var offlineOnly: Bool {
        didSet { defaults.set(offlineOnly, forKey: Keys.offlineOnly) }
    }
    public var cloudUploadConsentGranted: Bool {
        didSet { defaults.set(cloudUploadConsentGranted, forKey: Keys.cloudUploadConsentGranted) }
    }
    public var skillProfile: DarkroomSkillProfile {
        didSet { defaults.set(skillProfile.rawValue, forKey: Keys.skillProfile) }
    }
    public var customSkillPath: String {
        didSet { defaults.set(customSkillPath, forKey: Keys.customSkillPath) }
    }

    public init(
        defaults: UserDefaults = .standard,
        secretStore: AgentSecretStoring = MacKeychainSecretStore()
    ) {
        self.defaults = defaults
        self.secretStore = secretStore

        if defaults.object(forKey: Keys.ipcTakeoverEnabled) == nil {
            self.ipcTakeoverEnabled = true
        } else {
            self.ipcTakeoverEnabled = defaults.bool(forKey: Keys.ipcTakeoverEnabled)
        }

        let rawProvider = defaults.string(forKey: Keys.providerKind) ?? AgentVlmProviderKind.localVLM.rawValue
        let kind = AgentVlmProviderKind(rawValue: rawProvider) ?? .localVLM
        self.providerKind = kind
        self.endpointURL = defaults.string(forKey: Keys.endpointURL) ?? kind.defaultEndpoint
        self.model = defaults.string(forKey: Keys.model) ?? kind.defaultModel
        if defaults.object(forKey: Keys.offlineOnly) == nil {
            self.offlineOnly = !kind.isCloud
        } else {
            self.offlineOnly = defaults.bool(forKey: Keys.offlineOnly)
        }
        self.cloudUploadConsentGranted = defaults.bool(forKey: Keys.cloudUploadConsentGranted)
        let rawSkill = defaults.string(forKey: Keys.skillProfile) ?? DarkroomSkillProfile.auto.rawValue
        self.skillProfile = DarkroomSkillProfile(rawValue: rawSkill) ?? .auto
        self.customSkillPath = defaults.string(forKey: Keys.customSkillPath) ?? ""
    }

    public func loadActiveCustomSkillMarkdown() -> String? {
        let trimmed = customSkillPath.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        return try? DarkroomSkillGuide.loadCustomSkillMarkdown(from: trimmed)
    }

    public var vlmConfig: AgentVlmProviderConfig {
        AgentVlmProviderConfig(
            providerKind: providerKind,
            endpointURL: endpointURL,
            model: model,
            offlineOnly: offlineOnly,
            cloudUploadConsentGranted: cloudUploadConsentGranted
        )
    }

    public func switchProvider(_ nextKind: AgentVlmProviderKind) {
        providerKind = nextKind
        endpointURL = nextKind.defaultEndpoint
        model = nextKind.defaultModel
        if !nextKind.isCloud {
            offlineOnly = true
        }
    }

    public func saveAPIKey(_ key: String, for kind: AgentVlmProviderKind? = nil) throws {
        try secretStore.saveSecret(key, for: (kind ?? providerKind).rawValue)
    }

    public func loadAPIKey(for kind: AgentVlmProviderKind? = nil) throws -> String? {
        try secretStore.loadSecret(for: (kind ?? providerKind).rawValue)
    }

    public func deleteAPIKey(for kind: AgentVlmProviderKind? = nil) throws {
        try secretStore.deleteSecret(for: (kind ?? providerKind).rawValue)
    }

    public func hasAPIKey(for kind: AgentVlmProviderKind? = nil) -> Bool {
        guard let key = try? loadAPIKey(for: kind) else { return false }
        return !key.isEmpty
    }
}
