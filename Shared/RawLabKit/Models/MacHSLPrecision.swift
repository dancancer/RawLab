import Foundation

/// Desktop editing uses tenths while the shared mobile setter keeps its integer contract.
public enum MacHSLPrecision {
    public static func setting(_ value: Double, axis: HSLAxis, channel: Int, in settings: HSLSettings) -> HSLSettings {
        guard settings.isValid, (0..<8).contains(channel), value.isFinite else { return settings }
        let rounded = (min(100, max(-100, value)) * 10).rounded() / 10
        let normalized = rounded == 0 ? 0 : rounded
        var updated = settings
        guard updated.setExact(axis, channel: channel, value: normalized) else { return settings }
        return updated
    }
}
