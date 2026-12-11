@_exported import CSony2Fuji
import Foundation
import RawLabKit
import Security

public enum AnalogBridge {
    private static let catalogLock = NSLock()
    private static let licenseLock = NSLock()
    private static var cachedCatalog: AnalogCatalog?
    private static var restoredOnce = false

    private static let keychainService = "com.rawlab.analog.license"
    private static let keychainAccount = "offline_ticket_v1"
    /// 早期版本的明文回退位置；只用于发现并删除，不再读取使用。
    private static let legacyDefaultsKey = "com.rawlab.analog.offline_ticket_v1"

    public static var capabilities: UInt32 {
        var caps: UInt32 = 0
        _ = sony2fuji_analog_available(&caps)
        return caps
    }

    public static var isAvailable: Bool {
        sony2fuji_analog_available(nil) == 1
    }

    public static var supportsMetal: Bool {
        (capabilities & 2) != 0
    }

    public static func catalog() -> AnalogCatalog? {
        catalogLock.lock()
        if let existing = cachedCatalog {
            catalogLock.unlock()
            return existing
        }
        catalogLock.unlock()

        var raw: UnsafeMutablePointer<CChar>? = nil
        guard sony2fuji_analog_copy_catalog_json(&raw) == 0, let raw else {
            return nil
        }
        defer { sony2fuji_analog_free_string(raw) }
        let data = Data(String(cString: raw).utf8)
        guard let decoded = try? JSONDecoder().decode(AnalogCatalog.self, from: data) else {
            return nil
        }
        catalogLock.lock()
        cachedCatalog = decoded
        catalogLock.unlock()
        return decoded
    }

    public static func licenseStatus() -> AnalogLicenseStatus {
        guard isAvailable else { return .unavailable }
        licenseLock.lock()
        defer { licenseLock.unlock() }
        restorePersistedLicenseLocked()
        return queryNativeLicenseStatusLocked()
    }

    @discardableResult
    public static func activateLicense(_ token: String, persist: Bool = true) -> (ok: Bool, status: AnalogLicenseStatus) {
        guard isAvailable else { return (false, .unavailable) }
        licenseLock.lock()
        defer { licenseLock.unlock() }
        restoredOnce = true
        return activateLicenseLocked(token, persist: persist)
    }

    public static func clearLicense() {
        licenseLock.lock()
        defer { licenseLock.unlock() }
        restoredOnce = true
        tokenStore.clear()
        if isAvailable {
            _ = sony2fuji_analog_clear_license()
        }
    }

    public static func restorePersistedLicenseIfNeeded() {
        licenseLock.lock()
        defer { licenseLock.unlock() }
        restorePersistedLicenseLocked()
    }

    private static func restorePersistedLicenseLocked() {
        guard !restoredOnce else { return }
        restoredOnce = true
        guard isAvailable, let token = tokenStore.read() else { return }
        _ = activateLicenseLocked(token, persist: false)
    }

    private static func queryNativeLicenseStatusLocked() -> AnalogLicenseStatus {
        var raw: UnsafeMutablePointer<CChar>? = nil
        guard sony2fuji_analog_copy_license_status_json(&raw) == 0, let raw else {
            return .unlicensed
        }
        defer { sony2fuji_analog_free_string(raw) }
        let data = Data(String(cString: raw).utf8)
        return (try? JSONDecoder().decode(AnalogLicenseStatus.self, from: data)) ?? .unlicensed
    }

    private static func activateLicenseLocked(_ token: String, persist: Bool) -> (ok: Bool, status: AnalogLicenseStatus) {
        let trimmed = token.trimmingCharacters(in: .whitespacesAndNewlines)
        var raw: UnsafeMutablePointer<CChar>? = nil
        let rc = trimmed.withCString { cStr in
            sony2fuji_analog_activate_license(cStr, &raw)
        }
        defer { if let raw { sony2fuji_analog_free_string(raw) } }
        let status: AnalogLicenseStatus
        if let raw, let decoded = try? JSONDecoder().decode(AnalogLicenseStatus.self, from: Data(String(cString: raw).utf8)) {
            status = decoded
        } else {
            status = queryNativeLicenseStatusLocked()
        }
        let ok = (rc == 0 && status.licensed)
        if ok && persist {
            let stored = tokenStore.persistActivated(trimmed) { _ = sony2fuji_analog_clear_license() }
            if !stored {
                return (false, status.failed(reason: AnalogTokenStore.credentialStoreUnavailableReason))
            }
        }
        return (ok, status)
    }

    public static func trimMemory() {
        if isAvailable {
            sony2fuji_analog_trim_memory()
        }
    }

    public static func requiresProLicenseForExport(
        diffusion: OpticalDiffusionSettings,
        film: FilmEmulsionSettings,
        catalog: AnalogCatalog? = Self.catalog(),
        status: AnalogLicenseStatus = Self.licenseStatus()
    ) -> Bool {
        if status.licensed { return false }
        if diffusion.isActive {
            if let item = catalog?.diffusionItem(family: diffusion.family, preset: diffusion.preset) {
                if item.tier != .free { return true }
            } else {
                return true
            }
        }
        if film.isActive {
            if film.usesProAdvanced { return true }
            if let item = catalog?.stockItem(named: film.stock) {
                if item.tier != .free { return true }
            } else {
                return true
            }
        }
        return false
    }

    // MARK: - Secure Offline Token Storage（只用钥匙串，失败不降级为明文）

    private static let tokenStore = AnalogTokenStore(backend: KeychainAnalogCredentialBackend())

    private struct KeychainAnalogCredentialBackend: AnalogCredentialBackend {
        private var query: [String: Any] {
            [kSecClass as String: kSecClassGenericPassword,
             kSecAttrService as String: AnalogBridge.keychainService,
             kSecAttrAccount as String: AnalogBridge.keychainAccount]
        }

        func saveToken(_ token: String) -> Bool {
            SecItemDelete(query as CFDictionary)
            var attrs = query
            attrs[kSecValueData as String] = Data(token.utf8)
            attrs[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
            return SecItemAdd(attrs as CFDictionary, nil) == errSecSuccess
        }

        func loadToken() -> String? {
            var q = query
            q[kSecReturnData as String] = true
            q[kSecMatchLimit as String] = kSecMatchLimitOne
            var result: AnyObject?
            guard SecItemCopyMatching(q as CFDictionary, &result) == errSecSuccess,
                  let data = result as? Data else { return nil }
            return String(data: data, encoding: .utf8)
        }

        func deleteToken() { SecItemDelete(query as CFDictionary) }

        func removeLegacyPlaintext() { UserDefaults.standard.removeObject(forKey: AnalogBridge.legacyDefaultsKey) }
    }
}
