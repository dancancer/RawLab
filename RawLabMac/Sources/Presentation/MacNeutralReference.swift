import RawLabKit
import Foundation

enum MacReferenceFramePolicy {
    static let longEdgeCap = 4096
}

struct MacReferenceSource: Equatable {
    let url: URL
    let modified: Date?
    let size: UInt64?
    let fileNumber: UInt64
    let raster: Bool
    let hdrFingerprint: Data?

    init(url: URL, modified: Date?, size: UInt64?, fileNumber: UInt64, raster: Bool, hdrFingerprint: Data? = nil) {
        self.url = url
        self.modified = modified
        self.size = size
        self.fileNumber = fileNumber
        self.raster = raster
        self.hdrFingerprint = hdrFingerprint
    }

    init(_ url: URL, raster: Bool, hdrFingerprint: Data? = nil) {
        self.url = url.standardizedFileURL
        let attributes = try? FileManager.default.attributesOfItem(atPath: self.url.path)
        modified = attributes?[.modificationDate] as? Date
        size = (attributes?[.size] as? NSNumber)?.uint64Value
        fileNumber = (attributes?[.systemFileNumber] as? NSNumber)?.uint64Value ?? 0
        self.raster = raster
        self.hdrFingerprint=hdrFingerprint
    }
}

struct MacNeutralReferenceKey: Equatable {
    let source: MacReferenceSource
    let processing: ProcessingIdentity
    let captureSharpening: CaptureSharpeningSettings
    let inputProfile: CameraInputProfileSettings?
    let x3fMode: X3fMode
    let exposureMode: ExposureMode
    let geometry: GeometrySettings
    let lens: LensCorrectionSettings
    let edge: Int?
    let hdrMode: HDRSettings.Mode?
    let hdrVersion: Int?
    let hdrCamera: HDRCameraDevelopmentSettings?
    let proRAWDecodeVersion: Int?

    init(source: MacReferenceSource, settings: Adjustments, edge: Int?) {
        self.source = source; processing = settings.processing; captureSharpening = settings.captureSharpening
        inputProfile = settings.inputProfile
        x3fMode = settings.x3fMode
        exposureMode = settings.exposureMode
        geometry = settings.geometrySettings; lens = settings.lensSettings; self.edge = edge
        hdrMode=settings.hdr?.mode; hdrVersion=settings.hdr?.processingVersion
        hdrCamera = settings.isHDREditing ? settings.hdr?.neutralGeometrySettings.cameraDevelopmentSettings : nil
        proRAWDecodeVersion = settings.proRAWDecodeVersion
    }
    func canServe(_ requested: MacNeutralReferenceKey, fullResolution: Bool) -> Bool {
        source == requested.source && processing == requested.processing && captureSharpening == requested.captureSharpening &&
            inputProfile == requested.inputProfile &&
            x3fMode == requested.x3fMode &&
            exposureMode == requested.exposureMode &&
            geometry == requested.geometry && lens == requested.lens &&
            hdrMode == requested.hdrMode && hdrVersion == requested.hdrVersion && hdrCamera == requested.hdrCamera && proRAWDecodeVersion == requested.proRAWDecodeVersion &&
            (edge == requested.edge || fullResolution)
    }
    var usesOriginal: Bool { geometry.isIdentity && lens == LensCorrectionSettings() }
}
