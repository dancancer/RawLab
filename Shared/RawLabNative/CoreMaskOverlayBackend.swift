@_exported import CSony2Fuji
@_exported import RawLabInspectionNative
@_exported import RawLabNativeTypes
import CoreGraphics
import Foundation
import RawLabKit

// MARK: - Mask Overlay FFI Wrapper

public struct MaskOverlayRenderOptions: Equatable, Sendable {
    public var layerIndex: Int32
    public var layerID: String?
    public var opacity: Float
    public var tintR: Float
    public var tintG: Float
    public var tintB: Float
    public var applyGeometry: Bool

    public init(
        layerIndex: Int32 = -1,
        layerID: String? = nil,
        opacity: Float = 0.55,
        tintR: Float = 1.0,
        tintG: Float = 0.15,
        tintB: Float = 0.75,
        applyGeometry: Bool = true
    ) {
        self.layerIndex = layerIndex
        self.layerID = layerID
        self.opacity = opacity
        self.tintR = tintR
        self.tintG = tintG
        self.tintB = tintB
        self.applyGeometry = applyGeometry
    }
}

public struct MaskOverlayRenderResult: @unchecked Sendable {
    public let image: CGImage
    public let width: Int
    public let height: Int
    public let bytesPerRow: Int
    public let rgbaBytes: Data
}

public enum CoreMaskOverlayBackend {
    public static func stage4NeutralSettings(from settings: Adjustments) -> Adjustments {
        settings.stage4NeutralSettings()
    }

    public static func renderOverlay(
        session: OpaquePointer,
        renderOptions: sony2fuji_render_options_v1,
        overlayOptions: MaskOverlayRenderOptions = .init(),
        viewportROI: sony2fuji_viewport_roi? = nil
    ) throws -> MaskOverlayRenderResult {
        try Task.checkCancellation()

        var ro = renderOptions
        var outBuffer = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&outBuffer) }

        func invokeRender(
            roPtr: UnsafePointer<sony2fuji_render_options_v1>,
            layerIDPtr: UnsafePointer<CChar>?
        ) -> sony2fuji_status {
            var oo = sony2fuji_mask_overlay_options_v1()
            oo.version = UInt32(SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION)
            oo.struct_size = UInt32(MemoryLayout<sony2fuji_mask_overlay_options_v1>.size)
            oo.layer_index = overlayOptions.layerIndex
            oo.layer_id = layerIDPtr
            oo.opacity = min(1.0, max(0.0, overlayOptions.opacity.isFinite ? overlayOptions.opacity : 0.55))
            oo.tint_r = min(1.0, max(0.0, overlayOptions.tintR.isFinite ? overlayOptions.tintR : 1.0))
            oo.tint_g = min(1.0, max(0.0, overlayOptions.tintG.isFinite ? overlayOptions.tintG : 0.15))
            oo.tint_b = min(1.0, max(0.0, overlayOptions.tintB.isFinite ? overlayOptions.tintB : 0.75))
            oo.apply_geometry = overlayOptions.applyGeometry ? 1 : 0
            oo.reserved0 = 0
            return sony2fuji_session_render_mask_overlay(session, roPtr, &oo, nil, &outBuffer)
        }

        let status: sony2fuji_status
        if var roi = viewportROI {
            status = withUnsafePointer(to: &roi) { roiPtr in
                ro.viewport_roi = roiPtr
                return withUnsafePointer(to: &ro) { roPtr in
                    if let layerID = overlayOptions.layerID, !layerID.isEmpty {
                        return layerID.withCString { invokeRender(roPtr: roPtr, layerIDPtr: $0) }
                    }
                    return invokeRender(roPtr: roPtr, layerIDPtr: nil)
                }
            }
        } else {
            status = withUnsafePointer(to: &ro) { roPtr in
                if let layerID = overlayOptions.layerID, !layerID.isEmpty {
                    return layerID.withCString { invokeRender(roPtr: roPtr, layerIDPtr: $0) }
                }
                return invokeRender(roPtr: roPtr, layerIDPtr: nil)
            }
        }

        if status == SONY2FUJI_STATUS_CANCELLED {
            throw CancellationError()
        }
        guard status == SONY2FUJI_STATUS_OK,
              let basePtr = outBuffer.data,
              outBuffer.width > 0,
              outBuffer.height > 0,
              outBuffer.size_bytes > 0 else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "mask_overlay",
                message: String(cString: sony2fuji_status_message(status))
            )
        }

        try Task.checkCancellation()

        let width = Int(outBuffer.width)
        let height = Int(outBuffer.height)
        let stride = outBuffer.stride_bytes > 0 ? Int(outBuffer.stride_bytes) : width * 4
        let rgbaBytes = Data(bytes: basePtr, count: outBuffer.size_bytes)
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let provider = CGDataProvider(data: rgbaBytes as CFData),
              let cgImage = CGImage(
                  width: width,
                  height: height,
                  bitsPerComponent: 8,
                  bitsPerPixel: 32,
                  bytesPerRow: stride,
                  space: space,
                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue | CGBitmapInfo.byteOrder32Big.rawValue),
                  provider: provider,
                  decode: nil,
                  shouldInterpolate: true,
                  intent: .defaultIntent
              ) else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_PROCESSING_ERROR.rawValue),
                reason: "mask_overlay_cgimage",
                message: "Failed to construct mask overlay CGImage"
            )
        }

        return MaskOverlayRenderResult(
            image: cgImage,
            width: width,
            height: height,
            bytesPerRow: stride,
            rgbaBytes: rgbaBytes
        )
    }
}

// MARK: - Stage-4 Aligned Range Eyedropper

public struct Stage4RangeSample: Equatable, Sendable {
    public let r: Double
    public let g: Double
    public let b: Double
    public let luminance: Double
    public let hue: Double
    public let saturation: Double
    public let brightness: Double
    public let preview: Bool

    public init(
        r: Double,
        g: Double,
        b: Double,
        luminance: Double,
        hue: Double,
        saturation: Double,
        brightness: Double,
        preview: Bool
    ) {
        self.r = r
        self.g = g
        self.b = b
        self.luminance = luminance
        self.hue = hue
        self.saturation = saturation
        self.brightness = brightness
        self.preview = preview
    }

    public func colorRangeMask(
        range: Double = 50.0,
        hueRange: Double = 50.0,
        satRange: Double = 50.0,
        lumRange: Double = 50.0
    ) -> LocalMaskColorRange {
        LocalMaskColorRange(
            srcHue: hue,
            srcSaturation: saturation,
            srcLuminance: brightness,
            range: range,
            hueRange: hueRange,
            satRange: satRange,
            lumRange: lumRange
        ).canonicalClamped()
    }

    public func luminanceRangeMask(
        halfWidth: Double = 0.15,
        lowFeather: Double = 0.1,
        highFeather: Double = 0.1
    ) -> LocalMaskLuminanceRange {
        let clampedHalf = max(0.0, min(0.5, halfWidth.isFinite ? halfWidth : 0.15))
        return LocalMaskLuminanceRange(
            low: max(0.0, luminance - clampedHalf),
            high: min(1.0, luminance + clampedHalf),
            lowFeather: lowFeather,
            highFeather: highFeather
        ).canonicalClamped()
    }
}

public enum CoreLocalMaskRangeSampler {
    /// Strips Stage-5+ post-mask operators while preserving Stage 1-4 development (including BasicV3
    /// highlights/shadows, spot heal, camera calibration, defringe/lens correction, and geometry)
    /// so sampled values match local-mask range evaluation in `pipeline_probes.cpp`.
    public static func stage4NeutralSettings(from settings: Adjustments) -> Adjustments {
        settings.stage4NeutralSettings()
    }

    public static func stage4Sample(fromStage4RGB rgb: [Double], preview: Bool = true) -> Stage4RangeSample? {
        guard rgb.count == 3, rgb.allSatisfy(\.isFinite) else { return nil }
        let r = min(1.0, max(0.0, rgb[0]))
        let g = min(1.0, max(0.0, rgb[1]))
        let b = min(1.0, max(0.0, rgb[2]))
        let luminance = min(1.0, max(0.0, 0.2126 * r + 0.7152 * g + 0.0722 * b))

        let maxC = max(r, max(g, b))
        let minC = min(r, min(g, b))
        let delta = maxC - minC
        let saturation = maxC <= 0.0 ? 0.0 : (delta / maxC)
        var hue = 0.0
        if delta > 1.0e-6 {
            let seg: Double
            if maxC == r {
                seg = (g - b) / delta + (g < b ? 6.0 : 0.0)
            } else if maxC == g {
                seg = (b - r) / delta + 2.0
            } else {
                seg = (r - g) / delta + 4.0
            }
            var wrapped = (seg * 60.0).truncatingRemainder(dividingBy: 360.0)
            if wrapped < 0.0 { wrapped += 360.0 }
            if Float(wrapped) >= 360.0 { wrapped = 0.0 }
            hue = wrapped
        }
        return Stage4RangeSample(
            r: r,
            g: g,
            b: b,
            luminance: luminance,
            hue: hue,
            saturation: saturation,
            brightness: maxC,
            preview: preview
        )
    }

    public static func sample(
        session: OpaquePointer,
        options: inout sony2fuji_render_options_v1,
        settings: Adjustments,
        isRaster: Bool = false,
        includeDenoise: Bool = true,
        sourceRevision: UInt64 = 1,
        requestRevision: UInt64 = 1,
        outputX: Double,
        outputY: Double
    ) throws -> Stage4RangeSample? {
        guard !settings.isHDREditing,
              outputX.isFinite, outputY.isFinite,
              (0.0...1.0).contains(outputX), (0.0...1.0).contains(outputY) else {
            return nil
        }

        let stage4 = stage4NeutralSettings(from: settings)
        let stage4JSON = try stage4.sdrSessionStateJSON(
            isRaster: isRaster,
            lutPath: nil,
            includeDenoise: includeDenoise,
            outputSharpening: .off
        )

        var probe: OpaquePointer?
        let createStatus = withUnsafePointer(to: &options) { optPtr in
            stage4JSON.withCString { jsonPtr in
                sony2fuji_session_create_hsl_probe_json(
                    session,
                    optPtr,
                    jsonPtr,
                    sourceRevision,
                    requestRevision,
                    &probe
                )
            }
        }
        if createStatus == SONY2FUJI_STATUS_CANCELLED {
            throw CancellationError()
        }
        guard createStatus == SONY2FUJI_STATUS_OK, let probe else {
            throw CoreBackendError(
                status: Int32(createStatus.rawValue),
                reason: "local_mask_range_probe",
                message: String(cString: sony2fuji_status_message(createStatus))
            )
        }
        defer { sony2fuji_hsl_probe_destroy(probe) }

        var query = sony2fuji_hsl_probe_query()
        query.version = UInt32(SONY2FUJI_HSL_PROBE_VERSION)
        query.struct_size = UInt32(MemoryLayout<sony2fuji_hsl_probe_query>.size)
        query.source_revision = sourceRevision
        query.request_revision = requestRevision
        query.x = Float(outputX)
        query.y = Float(outputY)

        var result = sony2fuji_hsl_probe_result()
        let sampleStatus = sony2fuji_hsl_probe_sample(probe, &query, &result)
        guard sampleStatus == SONY2FUJI_STATUS_OK else {
            return nil
        }
        guard result.availability == SONY2FUJI_HSL_PROBE_AVAILABLE ||
                result.availability == SONY2FUJI_HSL_PROBE_NEAR_GRAY else {
            return nil
        }
        let rgb = withUnsafeBytes(of: result.rgb) { $0.bindMemory(to: Float.self).map(Double.init) }
        return stage4Sample(
            fromStage4RGB: rgb,
            preview: result.quality == SONY2FUJI_HSL_PROBE_PREVIEW_CPU
        )
    }
}

// MARK: - Geometry Handle Projection Helpers (Local Masks & Spot Heal)

public struct ProjectedLinearMaskHandles: Equatable, Sendable {
    public let start: CGPoint?
    public let end: CGPoint?
}

public struct ProjectedRadialMaskHandles: Equatable, Sendable {
    public let center: CGPoint?
    public let positiveX: CGPoint?
    public let negativeX: CGPoint?
    public let positiveY: CGPoint?
    public let negativeY: CGPoint?
    public let outerContour: [CGPoint]
    public let innerContour: [CGPoint]
}

public extension GeometryCoordinateMapper {
    static func projectLinearMaskHandles(
        _ linear: LocalMaskLinear,
        sourceSize: CGSize,
        geometry: GeometrySettings
    ) -> ProjectedLinearMaskHandles {
        ProjectedLinearMaskHandles(
            start: sourceNormToOutputNorm(CGPoint(x: linear.start.x, y: linear.start.y), sourceSize: sourceSize, geometry: geometry),
            end: sourceNormToOutputNorm(CGPoint(x: linear.end.x, y: linear.end.y), sourceSize: sourceSize, geometry: geometry)
        )
    }

    static func projectRadialMaskHandles(
        _ radial: LocalMaskRadial,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        contourSteps: Int = 64
    ) -> ProjectedRadialMaskHandles {
        let rad = radial.rotationDeg * (.pi / 180.0)
        let cosA = cos(rad)
        let sinA = sin(rad)
        let cx = radial.center.x
        let cy = radial.center.y
        let rx = max(1.0e-4, radial.radiusX)
        let ry = max(1.0e-4, radial.radiusY)

        func project(_ srcX: Double, _ srcY: Double) -> CGPoint? {
            sourceNormToOutputNorm(CGPoint(x: srcX, y: srcY), sourceSize: sourceSize, geometry: geometry)
        }

        let posX = project(cx + rx * cosA, cy + rx * sinA)
        let negX = project(cx - rx * cosA, cy - rx * sinA)
        let posY = project(cx - ry * sinA, cy + ry * cosA)
        let negY = project(cx + ry * sinA, cy - ry * cosA)

        let steps = max(8, contourSteps)
        var outer: [CGPoint] = []
        outer.reserveCapacity(steps)
        var inner: [CGPoint] = []
        let innerScale = max(0.0, min(1.0, 1.0 - radial.feather * 0.01))
        if innerScale > 0.0 {
            inner.reserveCapacity(steps)
        }
        for i in 0..<steps {
            let theta = (Double(i) / Double(steps)) * (2.0 * .pi)
            let ux = cos(theta)
            let uy = sin(theta)
            let ox = rx * ux
            let oy = ry * uy
            if let pt = project(cx + ox * cosA - oy * sinA, cy + ox * sinA + oy * cosA) {
                outer.append(pt)
            }
            if innerScale > 0.0 {
                let ix = ox * innerScale
                let iy = oy * innerScale
                if let pt = project(cx + ix * cosA - iy * sinA, cy + ix * sinA + iy * cosA) {
                    inner.append(pt)
                }
            }
        }

        return ProjectedRadialMaskHandles(
            center: project(cx, cy),
            positiveX: posX,
            negativeX: negX,
            positiveY: posY,
            negativeY: negY,
            outerContour: outer,
            innerContour: inner
        )
    }

    /// Converts a brush/spot radius (normalized to uncropped source long edge) into display points in the output image view.
    static func sourceLongEdgeRadiusToOutputPoints(
        radius: Double,
        atSourceNorm point: CGPoint,
        sourceSize: CGSize,
        outputDisplaySize: CGSize,
        geometry: GeometrySettings
    ) -> CGFloat? {
        guard radius.isFinite, radius > 0,
              sourceSize.width >= 1, sourceSize.height >= 1,
              outputDisplaySize.width > 0, outputDisplaySize.height > 0,
              let centerOut = sourceNormToOutputNorm(point, sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let refDim = max(sourceSize.width, sourceSize.height)
        let radiusPx = radius * refDim
        let du = radiusPx / sourceSize.width
        let dv = radiusPx / sourceSize.height

        var sampleDistances: [CGFloat] = []
        for probe in [
            CGPoint(x: point.x + du, y: point.y),
            CGPoint(x: point.x - du, y: point.y),
            CGPoint(x: point.x, y: point.y + dv),
            CGPoint(x: point.x, y: point.y - dv)
        ] {
            if let edgeOut = sourceNormToOutputNorm(probe, sourceSize: sourceSize, geometry: geometry) {
                let dx = (edgeOut.x - centerOut.x) * outputDisplaySize.width
                let dy = (edgeOut.y - centerOut.y) * outputDisplaySize.height
                sampleDistances.append(hypot(dx, dy))
            }
        }
        guard !sampleDistances.isEmpty else { return nil }
        return sampleDistances.reduce(0, +) / CGFloat(sampleDistances.count)
    }

    /// Converts an output-normalized radius edge point around a source-normalized center back into a source long-edge radius.
    static func outputEdgePointToSourceLongEdgeRadius(
        centerSourceNorm: CGPoint,
        edgeOutputNorm: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings
    ) -> Double? {
        guard sourceSize.width >= 1, sourceSize.height >= 1,
              let edgeSource = outputNormToSourceNorm(edgeOutputNorm, sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let dxPx = (Double(edgeSource.x) - Double(centerSourceNorm.x)) * Double(sourceSize.width)
        let dyPx = (Double(edgeSource.y) - Double(centerSourceNorm.y)) * Double(sourceSize.height)
        let refDim = Double(max(sourceSize.width, sourceSize.height))
        guard refDim > 0 else { return nil }
        return hypot(dxPx, dyPx) / refDim
    }
}
