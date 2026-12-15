import Foundation

/// 授权码的系统凭据库后端（Apple 上是钥匙串）。接口很小，方便测试注入。
public protocol AnalogCredentialBackend {
    /// 返回 false 表示没有保存成功。
    func saveToken(_ token: String) -> Bool
    func loadToken() -> String?
    func deleteToken()
    /// 删除早期版本可能留在 UserDefaults 等明文位置的授权码。
    func removeLegacyPlaintext()
}

/// 授权码只允许存在系统凭据库里；凭据库失败时不降级写明文。
public struct AnalogTokenStore {
    public static let credentialStoreUnavailableReason = "credential_store_unavailable"

    private let backend: AnalogCredentialBackend

    public init(backend: AnalogCredentialBackend) { self.backend = backend }

    public func read() -> String? {
        backend.removeLegacyPlaintext()
        guard let token = backend.loadToken()?.trimmingCharacters(in: .whitespacesAndNewlines), !token.isEmpty else { return nil }
        return token
    }

    public func write(_ token: String) -> Bool {
        backend.removeLegacyPlaintext()
        if backend.saveToken(token) { return true }
        backend.deleteToken()
        return false
    }

    /// 原生授权已通过后保存授权码；保存失败时撤销原生授权并返回 false。
    public func persistActivated(_ token: String, revokeNativeLicense: () -> Void) -> Bool {
        if write(token) { return true }
        revokeNativeLicense()
        return false
    }

    public func clear() {
        backend.deleteToken()
        backend.removeLegacyPlaintext()
    }
}
