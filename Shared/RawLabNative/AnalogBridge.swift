@_exported import CSony2Fuji
import Foundation
import RawLabKit

public enum AnalogBridge {
    private static let catalogLock = NSLock()
    private static var cachedCatalog: AnalogCatalog?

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

    public static func trimMemory() {
        if isAvailable {
            sony2fuji_analog_trim_memory()
        }
    }
}
