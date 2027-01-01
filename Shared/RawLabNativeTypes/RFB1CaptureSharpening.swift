import Foundation
import RawLabKit

internal enum RFB1CaptureSharpening {
    static func resolveEffective(
        rawDetail: Bool,
        settings: CaptureSharpeningSettings
    ) -> CaptureSharpeningSettings {
        var out = settings
        if !rawDetail && out.isLegacyV4Default {
            out.enabled = false
        }
        return out
    }

    static func resolveHdrCamDev(
        cameraPresent: Bool,
        processingVersion: Int?,
        rawDetail: Bool,
        captureSharpening: CaptureSharpeningSettings?
    ) -> CaptureSharpeningSettings {
        let clampedVersion = min(ProcessingIdentity.maxSupportedVersion, max(1, processingVersion ?? 3))
        guard cameraPresent, ProcessingIdentity.supportsRawFrontEndV4(clampedVersion) else {
            return .v4LegacyDefault
        }
        return captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
    }

    static func resolveHdrCamDevRawDetail(
        cameraPresent: Bool,
        processingVersion: Int?,
        rawDetail: Bool,
        captureSharpening: CaptureSharpeningSettings?
    ) -> UInt32 {
        resolveHdrCamDev(
            cameraPresent: cameraPresent,
            processingVersion: processingVersion,
            rawDetail: rawDetail,
            captureSharpening: captureSharpening
        ).enabled ? 1 : 0
    }

    private static func isLegacyPair(_ settings: CaptureSharpeningSettings) -> Bool {
        settings.isLegacyV4Default || settings.isLegacyV4SimpleOff
    }

    private static func f32Bits(_ value: Double) -> UInt32 {
        let f = Float(value)
        return (f == 0 ? 0 : f).bitPattern
    }

    static func appendFull(
        to writer: inout FrameWriter,
        rawDetail: Bool,
        settings: CaptureSharpeningSettings,
        hdrCamDev: Bool
    ) {
        let effective = resolveEffective(rawDetail: rawDetail, settings: settings)
        if effective.isLegacyV4Default { return }
        if effective.isLegacyV4SimpleOff {
            writer.addU32(hdrCamDev ? .hdrCamDevRawDetail : .rawDetail, 0)
            return
        }
        if hdrCamDev {
            writer.addU32(.hdrCamDevCaptureSharpeningFlags, effective.flagBitmask)
            writer.addF32(.hdrCamDevCaptureSharpeningRadius, Float(effective.radius))
            writer.addF32(.hdrCamDevCaptureSharpeningThreshold, Float(effective.threshold))
            writer.addU32(.hdrCamDevCaptureSharpeningIterations, UInt32(effective.iterations))
            writer.addF32(.hdrCamDevCaptureSharpeningCornerBoost, Float(effective.cornerBoost))
        } else {
            writer.addU32(.captureSharpeningFlags, effective.flagBitmask)
            writer.addF32(.captureSharpeningRadius, Float(effective.radius))
            writer.addF32(.captureSharpeningThreshold, Float(effective.threshold))
            writer.addU32(.captureSharpeningIterations, UInt32(effective.iterations))
            writer.addF32(.captureSharpeningCornerBoost, Float(effective.cornerBoost))
        }
    }

    static func appendPatch(
        to writer: inout FrameWriter,
        prevRawDetail: Bool,
        prev: CaptureSharpeningSettings,
        nextRawDetail: Bool,
        next: CaptureSharpeningSettings,
        hdrCamDev: Bool
    ) {
        let prevEff = resolveEffective(rawDetail: prevRawDetail, settings: prev)
        let nextEff = resolveEffective(rawDetail: nextRawDetail, settings: next)
        if prevEff == nextEff { return }
        if isLegacyPair(prevEff) && isLegacyPair(nextEff) {
            writer.addU32(hdrCamDev ? .hdrCamDevRawDetail : .rawDetail, nextEff.enabled ? 1 : 0)
            return
        }
        let flagsTag: RFB1Tag = hdrCamDev ? .hdrCamDevCaptureSharpeningFlags : .captureSharpeningFlags
        let radiusTag: RFB1Tag = hdrCamDev ? .hdrCamDevCaptureSharpeningRadius : .captureSharpeningRadius
        let thresholdTag: RFB1Tag = hdrCamDev ? .hdrCamDevCaptureSharpeningThreshold : .captureSharpeningThreshold
        let iterTag: RFB1Tag = hdrCamDev ? .hdrCamDevCaptureSharpeningIterations : .captureSharpeningIterations
        let cornerTag: RFB1Tag = hdrCamDev ? .hdrCamDevCaptureSharpeningCornerBoost : .captureSharpeningCornerBoost
        if prevEff.flagBitmask != nextEff.flagBitmask {
            writer.addU32(flagsTag, nextEff.flagBitmask)
        }
        if f32Bits(prevEff.radius) != f32Bits(nextEff.radius) {
            writer.addF32(radiusTag, Float(nextEff.radius))
        }
        if f32Bits(prevEff.threshold) != f32Bits(nextEff.threshold) {
            writer.addF32(thresholdTag, Float(nextEff.threshold))
        }
        if prevEff.iterations != nextEff.iterations {
            writer.addU32(iterTag, UInt32(nextEff.iterations))
        }
        if f32Bits(prevEff.cornerBoost) != f32Bits(nextEff.cornerBoost) {
            writer.addF32(cornerTag, Float(nextEff.cornerBoost))
        }
    }

    static func appendAfterHdrCamDevEnable(
        to writer: inout FrameWriter,
        prevRawDetail: Bool,
        prev: CaptureSharpeningSettings,
        nextRawDetail: Bool,
        next: CaptureSharpeningSettings
    ) {
        let nextEff = resolveEffective(rawDetail: nextRawDetail, settings: next)
        guard nextEff.isLegacyV4Default else { return }
        appendPatch(
            to: &writer,
            prevRawDetail: prevRawDetail,
            prev: prev,
            nextRawDetail: nextRawDetail,
            next: next,
            hdrCamDev: true
        )
    }
}
