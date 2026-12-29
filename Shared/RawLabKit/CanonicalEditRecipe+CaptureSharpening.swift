import Foundation

internal struct CanonicalCaptureSharpeningPayload: Encodable {
    let enabled: Bool
    let radiusMode: String
    let radius: Double
    let thresholdMode: String
    let threshold: Double
    let iterations: Int
    let antiRinging: Bool
    let cornerBoost: Double

    init(_ settings: CaptureSharpeningSettings) {
        enabled = settings.enabled
        radiusMode = settings.radiusMode.rawValue
        radius = settings.radius == 0 ? 0 : settings.radius
        thresholdMode = settings.thresholdMode.rawValue
        threshold = settings.threshold == 0 ? 0 : settings.threshold
        iterations = settings.iterations
        antiRinging = settings.antiRinging
        cornerBoost = settings.cornerBoost == 0 ? 0 : settings.cornerBoost
    }

    enum CodingKeys: String, CodingKey {
        case enabled
        case radiusMode = "radius_mode"
        case radius
        case thresholdMode = "threshold_mode"
        case threshold
        case iterations
        case antiRinging = "anti_ringing"
        case cornerBoost = "corner_boost"
    }
}

internal extension CanonicalEditRecipe.State {
    var captureSharpeningPayload: CanonicalCaptureSharpeningPayload? {
        sendsCaptureSharpeningV27 ? CanonicalCaptureSharpeningPayload(captureSharpening) : nil
    }
}

internal extension CanonicalEditRecipe {
    static func applyCaptureSharpening(
        to object: inout [String: Any],
        processingVersion: Int,
        rawDetail: Bool,
        captureSharpening: CaptureSharpeningSettings?
    ) {
        guard ProcessingIdentity.supportsRawFrontEndV4(processingVersion) else { return }
        let effective = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
        if effective.isLegacyV4SimpleOff {
            object["raw_detail"] = "off"
        } else if !effective.isLegacyV4Default {
            object["capture_sharpening"] = [
                "enabled": effective.enabled,
                "radius_mode": effective.radiusMode.rawValue,
                "radius": effective.radius == 0 ? 0 : effective.radius,
                "threshold_mode": effective.thresholdMode.rawValue,
                "threshold": effective.threshold == 0 ? 0 : effective.threshold,
                "iterations": effective.iterations,
                "anti_ringing": effective.antiRinging,
                "corner_boost": effective.cornerBoost == 0 ? 0 : effective.cornerBoost,
            ]
        }
    }
}
