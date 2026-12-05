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
    private static let fallbackDefaultsKey = "com.rawlab.analog.offline_ticket_v1"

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
        clearPersistedToken()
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
        guard isAvailable, let token = loadPersistedToken(), !token.isEmpty else { return }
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
            savePersistedToken(trimmed)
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

    // MARK: - Secure Offline Token Storage (Keychain with UserDefaults fallback for unsigned CLI/test hosts)

    private static func savePersistedToken(_ token: String) {
        let data = Data(token.utf8)
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: keychainService,
            kSecAttrAccount as String: keychainAccount,
        ]
        SecItemDelete(query as CFDictionary)
        var attrs = query
        attrs[kSecValueData as String] = data
        attrs[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        let status = SecItemAdd(attrs as CFDictionary, nil)
        if status == errSecSuccess {
            UserDefaults.standard.removeObject(forKey: fallbackDefaultsKey)
        } else if allowsDefaultsFallback(for: status) {
            UserDefaults.standard.set(token, forKey: fallbackDefaultsKey)
        }
    }

    private static func allowsDefaultsFallback(for status: OSStatus) -> Bool {
        // Only fall back to UserDefaults when the host lacks Keychain entitlements
        // (e.g. ad-hoc/unsigned CLI or test binaries), not on arbitrary Keychain I/O errors.
        status == errSecMissingEntitlement || status == errSecNoSuchKeychain
    }

    private static func loadPersistedToken() -> String? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: keychainService,
            kSecAttrAccount as String: keychainAccount,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        var result: AnyObject?
        if SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess,
           let data = result as? Data,
           let token = String(data: data, encoding: .utf8), !token.isEmpty {
            return token
        }
        return UserDefaults.standard.string(forKey: fallbackDefaultsKey)
    }

    private static func clearPersistedToken() {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: keychainService,
            kSecAttrAccount as String: keychainAccount,
        ]
        SecItemDelete(query as CFDictionary)
        UserDefaults.standard.removeObject(forKey: fallbackDefaultsKey)
    }
}
