import Foundation

public enum AppLanguage: String, CaseIterable, Identifiable {
    case system, zhHans = "zh-Hans", en, de, fr, ja, es

    public var id: String { rawValue }
    public var nativeName: String {
        switch self {
        case .system: return L10n.text("跟随系统")
        case .zhHans: return "简体中文"
        case .en: return "English"
        case .de: return "Deutsch"
        case .fr: return "Français"
        case .ja: return "日本語"
        case .es: return "Español"
        }
    }

    public static func resolve(preference: String, preferredLanguages: [String]) -> Self {
        if let explicit = Self(rawValue: preference), explicit != .system { return explicit }
        for identifier in preferredLanguages {
            let parts = identifier.replacingOccurrences(of: "_", with: "-").lowercased().split(separator: "-")
            guard let code = parts.first else { continue }
            if code == "zh" {
                if parts.contains("hant") || parts.contains("tw") || parts.contains("hk") || parts.contains("mo") { continue }
                return .zhHans
            }
            if let language = Self(rawValue: String(code)), language != .system { return language }
        }
        return .en
    }
}

public enum L10n {
    public static let preferenceKey = "RawLab.language"

    private final class Cache: @unchecked Sendable {
        struct BundleKey: Hashable {
            let bundlePath: String
            let identifier: String
        }
        struct TextKey: Hashable {
            let bundlePath: String
            let language: String
            let key: String
        }

        private let lock = NSLock()
        private var cachedPreferredLanguages: [String]?
        private var bundleCache: [BundleKey: Bundle?] = [:]
        private var textCache: [TextKey: String] = [:]
        private var observer: NSObjectProtocol?

        init() {
            observer = NotificationCenter.default.addObserver(
                forName: NSLocale.currentLocaleDidChangeNotification,
                object: nil,
                queue: nil
            ) { [weak self] _ in
                self?.invalidateLocale()
            }
        }

        func invalidateLocale() {
            lock.lock()
            cachedPreferredLanguages = nil
            lock.unlock()
        }

        func preferredLanguages() -> [String] {
            lock.lock()
            if let cached = cachedPreferredLanguages {
                lock.unlock()
                return cached
            }
            lock.unlock()
            let fresh = Locale.preferredLanguages
            lock.lock()
            cachedPreferredLanguages = fresh
            lock.unlock()
            return fresh
        }

        func localizedBundle(in bundle: Bundle, identifier: String) -> Bundle? {
            let key = BundleKey(bundlePath: bundle.bundlePath, identifier: identifier)
            lock.lock()
            if let existing = bundleCache[key] {
                lock.unlock()
                return existing
            }
            lock.unlock()
            let resolved: Bundle? = bundle.path(forResource: identifier, ofType: "lproj").flatMap(Bundle.init(path:))
            lock.lock()
            if bundleCache.count >= 64 { bundleCache.removeAll(keepingCapacity: true) }
            bundleCache[key] = resolved
            lock.unlock()
            return resolved
        }

        func text(key: String, language: String, bundle: Bundle) -> String {
            let cacheKey = TextKey(bundlePath: bundle.bundlePath, language: language, key: key)
            lock.lock()
            if let cached = textCache[cacheKey] {
                lock.unlock()
                return cached
            }
            lock.unlock()
            let missing = "\u{0}RawLab.missing\u{0}"
            var resolved = key
            for identifier in [language, "en"] {
                guard let localized = localizedBundle(in: bundle, identifier: identifier) else { continue }
                let value = localized.localizedString(forKey: key, value: missing, table: nil)
                if value != missing {
                    resolved = value
                    break
                }
            }
            lock.lock()
            if textCache.count >= 4096 { textCache.removeAll(keepingCapacity: true) }
            textCache[cacheKey] = resolved
            lock.unlock()
            return resolved
        }
    }

    private static let cache = Cache()

    public static var language: AppLanguage {
        AppLanguage.resolve(preference: UserDefaults.standard.string(forKey: preferenceKey) ?? "system",
                            preferredLanguages: cache.preferredLanguages())
    }
    public static var locale: Locale { Locale(identifier: language.rawValue) }

    public static func text(_ key: String, bundle: Bundle = .main) -> String {
        cache.text(key: key, language: language.rawValue, bundle: bundle)
    }

    public static func format(_ key: String, _ arguments: CVarArg...) -> String {
        String(format: text(key), locale: locale, arguments: arguments)
    }

    public static func format(_ key: String, bundle: Bundle, _ arguments: CVarArg...) -> String {
        String(format: text(key, bundle: bundle), locale: locale, arguments: arguments)
    }
}
