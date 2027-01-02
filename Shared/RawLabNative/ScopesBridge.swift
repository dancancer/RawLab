@_exported import CSony2Fuji
@_exported import RawLabNativeTypes
import CoreGraphics
import Foundation
import RawLabKit

public enum ScopeToneCurveSampleMode: Sendable {
    case sampleIsOutput
    case sampleIsInput

    var nativeMode: sony2fuji_scope_tone_curve_sample_mode {
        switch self {
        case .sampleIsOutput: return SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_OUTPUT
        case .sampleIsInput: return SONY2FUJI_SCOPE_TONE_CURVE_SAMPLE_IS_INPUT
        }
    }
}

public struct ScopeProbeQuery: Equatable, Sendable {
    public let normX: Float
    public let normY: Float
    public let radiusPx: UInt32
    public let active: Bool

    public init(normX: Double, normY: Double, radiusPx: UInt32 = 1, active: Bool = true) {
        let cx = normX.isFinite ? min(1.0, max(0.0, normX)) : 0.5
        let cy = normY.isFinite ? min(1.0, max(0.0, normY)) : 0.5
        self.normX = Float(cx)
        self.normY = Float(cy)
        self.radiusPx = radiusPx
        self.active = active
    }

    public init(point: CGPoint, radiusPx: UInt32 = 1, active: Bool = true) {
        self.init(normX: Double(point.x), normY: Double(point.y), radiusPx: radiusPx, active: active)
    }

    var nativeQuery: sony2fuji_scope_probe_query_v1 {
        sony2fuji_scope_probe_query_v1(
            norm_x: normX,
            norm_y: normY,
            radius_px: radiusPx,
            active: active ? 1 : 0
        )
    }
}

public struct ScopesComputeOptions: Equatable, Sendable {
    public var includeLumaWaveform: Bool
    public var includeWaveformStats: Bool
    public var includeRGBParade: Bool
    public var includeVectorscope: Bool
    public var waveformCols: Int
    public var waveformRows: Int
    public var paradeCols: Int
    public var paradeRows: Int
    public var vectorscopeSize: Int
    public var sampleStride: UInt32
    public var side: ScopeComparisonSide

    public init(
        includeLumaWaveform: Bool = true,
        includeWaveformStats: Bool = true,
        includeRGBParade: Bool = true,
        includeVectorscope: Bool = true,
        waveformCols: Int = 256,
        waveformRows: Int = 128,
        paradeCols: Int = 160,
        paradeRows: Int = 128,
        vectorscopeSize: Int = 192,
        sampleStride: UInt32 = 0,
        side: ScopeComparisonSide = .after
    ) {
        self.includeLumaWaveform = includeLumaWaveform
        self.includeWaveformStats = includeWaveformStats
        self.includeRGBParade = includeRGBParade
        self.includeVectorscope = includeVectorscope
        self.waveformCols = max(1, min(512, waveformCols))
        self.waveformRows = max(1, min(512, waveformRows))
        self.paradeCols = max(1, min(512, paradeCols))
        self.paradeRows = max(1, min(512, paradeRows))
        self.vectorscopeSize = max(1, min(512, vectorscopeSize))
        self.sampleStride = sampleStride
        self.side = side
    }

    var nativeFlags: UInt32 {
        var flags: UInt32 = 0
        if includeLumaWaveform { flags |= SONY2FUJI_SCOPES_LUMA_WAVEFORM.rawValue }
        if includeWaveformStats { flags |= SONY2FUJI_SCOPES_WAVEFORM_STATS.rawValue }
        if includeRGBParade { flags |= SONY2FUJI_SCOPES_RGB_PARADE.rawValue }
        if includeVectorscope { flags |= SONY2FUJI_SCOPES_VECTORSCOPE.rawValue }
        return flags
    }
}

public struct ScopesPixelBuffer: Sendable {
    public let width: Int
    public let height: Int
    public let bytesPerRow: Int
    public let pixelFormat: sony2fuji_pixel_format
    public let data: Data

    public init(
        width: Int,
        height: Int,
        bytesPerRow: Int,
        pixelFormat: sony2fuji_pixel_format = SONY2FUJI_PIXEL_RGBA8,
        data: Data
    ) {
        self.width = width
        self.height = height
        self.bytesPerRow = bytesPerRow
        self.pixelFormat = pixelFormat
        self.data = data
    }

    public init?(cgImage: CGImage) {
        let width = cgImage.width
        let height = cgImage.height
        guard width > 0, height > 0 else { return nil }

        let isSRGB = cgImage.colorSpace?.name == CGColorSpace.sRGB
        let alpha = cgImage.alphaInfo
        let order = cgImage.bitmapInfo.intersection(.byteOrderMask)
        let isDefaultOr32Big = order == .byteOrderDefault || order == .byteOrder32Big
        if isSRGB,
           cgImage.bitsPerComponent == 8,
           cgImage.bitsPerPixel == 32,
           isDefaultOr32Big,
           alpha == .last || alpha == .noneSkipLast,
           let providerData = cgImage.dataProvider?.data {
            let data = providerData as Data
            let rowStride = cgImage.bytesPerRow
            if rowStride >= width * 4, data.count >= rowStride * (height - 1) + width * 4 {
                self.width = width
                self.height = height
                self.bytesPerRow = rowStride
                self.pixelFormat = SONY2FUJI_PIXEL_RGBA8
                self.data = data
                return
            }
        }

        guard let space = CGColorSpace(name: CGColorSpace.sRGB) else { return nil }
        let rowStride = width * 4
        var buffer = Data(count: rowStride * height)
        let drawn: Bool = buffer.withUnsafeMutableBytes { rawPtr in
            guard let base = rawPtr.baseAddress else { return false }
            let info = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue
            guard let ctx = CGContext(
                data: base,
                width: width,
                height: height,
                bitsPerComponent: 8,
                bytesPerRow: rowStride,
                space: space,
                bitmapInfo: info
            ) else { return false }
            ctx.interpolationQuality = .none
            ctx.draw(cgImage, in: CGRect(x: 0, y: 0, width: width, height: height))
            return true
        }
        guard drawn else { return nil }
        self.width = width
        self.height = height
        self.bytesPerRow = rowStride
        self.pixelFormat = SONY2FUJI_PIXEL_RGBA8
        self.data = buffer
    }
}

public struct ScopesTraceImages: Sendable {
    public let lumaWaveform: CGImage?
    public let rgbParade: CGImage?
    public let vectorscope: CGImage?

    public init(
        lumaWaveform: CGImage? = nil,
        rgbParade: CGImage? = nil,
        vectorscope: CGImage? = nil
    ) {
        self.lumaWaveform = lumaWaveform
        self.rgbParade = rgbParade
        self.vectorscope = vectorscope
    }
}

public enum ScopesBridge {
    private static func convertProbe(_ native: sony2fuji_scope_probe_result_v1) -> ScopeProbeLocus? {
        guard native.valid != 0 else { return nil }
        let points: [ToneCurvePoint] = [
            ToneCurvePoint(x: Double(native.tone_curve_x.0), y: Double(native.tone_curve_y.0)),
            ToneCurvePoint(x: Double(native.tone_curve_x.1), y: Double(native.tone_curve_y.1)),
            ToneCurvePoint(x: Double(native.tone_curve_x.2), y: Double(native.tone_curve_y.2)),
            ToneCurvePoint(x: Double(native.tone_curve_x.3), y: Double(native.tone_curve_y.3)),
        ]
        return ScopeProbeLocus(
            valid: true,
            sampleCount: native.sample_count,
            r: native.rgb.0,
            g: native.rgb.1,
            b: native.rgb.2,
            luma: native.luma,
            cb: native.cb,
            cr: native.cr,
            waveformX: native.waveform_x,
            waveformY: native.waveform_y,
            paradeX: native.parade_x,
            paradeR: native.parade_y.0,
            paradeG: native.parade_y.1,
            paradeB: native.parade_y.2,
            vectorscopeX: native.vectorscope_x,
            vectorscopeY: native.vectorscope_y,
            toneCurvePoints: points
        )
    }

    public static func projectRGB(
        r: Float,
        g: Float,
        b: Float,
        normX: Float = 0.5,
        toneCurve: ToneCurveSettings? = nil,
        legacySCurve: Float = 0,
        sampleMode: ScopeToneCurveSampleMode = .sampleIsOutput
    ) -> ScopeProbeLocus? {
        guard r.isFinite, g.isFinite, b.isFinite, normX.isFinite else { return nil }
        let clampedX = min(1.0, max(0.0, normX))
        var outProbe = sony2fuji_scope_probe_result_v1()
        let status: sony2fuji_status = (toneCurve?.isValid == true)
            ? toneCurve!.withNativeSetV3BasePointer(legacySCurve: legacySCurve) {
                sony2fuji_scopes_project_rgb(r, g, b, clampedX, $0, sampleMode.nativeMode, &outProbe)
            }
            : sony2fuji_scopes_project_rgb(r, g, b, clampedX, nil, sampleMode.nativeMode, &outProbe)
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return convertProbe(outProbe)
    }

    public static func computeScopes(
        from image: CGImage,
        options: ScopesComputeOptions = ScopesComputeOptions(),
        toneCurve: ToneCurveSettings? = nil,
        legacySCurve: Float = 0,
        toneCurveSampleMode: ScopeToneCurveSampleMode = .sampleIsOutput,
        anchors: [ScopeProbeQuery] = [],
        liveProbe: ScopeProbeQuery? = nil,
        generation: UInt64 = 0
    ) -> ScopesSnapshot? {
        guard let pixelBuffer = ScopesPixelBuffer(cgImage: image) else { return nil }
        return computeScopes(
            pixelBuffer: pixelBuffer,
            options: options,
            toneCurve: toneCurve,
            legacySCurve: legacySCurve,
            toneCurveSampleMode: toneCurveSampleMode,
            anchors: anchors,
            liveProbe: liveProbe,
            generation: generation
        )
    }

    public static func computeScopes(
        pixelBuffer: ScopesPixelBuffer,
        options: ScopesComputeOptions = ScopesComputeOptions(),
        toneCurve: ToneCurveSettings? = nil,
        legacySCurve: Float = 0,
        toneCurveSampleMode: ScopeToneCurveSampleMode = .sampleIsOutput,
        anchors: [ScopeProbeQuery] = [],
        liveProbe: ScopeProbeQuery? = nil,
        generation: UInt64 = 0
    ) -> ScopesSnapshot? {
        guard pixelBuffer.width > 0, pixelBuffer.height > 0, pixelBuffer.bytesPerRow > 0 else {
            return nil
        }

        let wfCols = options.waveformCols
        let wfRows = options.waveformRows
        let pdCols = options.paradeCols
        let pdRows = options.paradeRows
        let vecSize = options.vectorscopeSize

        var waveformBuf = options.includeLumaWaveform ? [Float](repeating: 0, count: wfCols * wfRows) : []
        var paradeRBuf = options.includeRGBParade ? [Float](repeating: 0, count: pdCols * pdRows) : []
        var paradeGBuf = options.includeRGBParade ? [Float](repeating: 0, count: pdCols * pdRows) : []
        var paradeBBuf = options.includeRGBParade ? [Float](repeating: 0, count: pdCols * pdRows) : []
        var vectorscopeBuf = options.includeVectorscope ? [Float](repeating: 0, count: vecSize * vecSize) : []
        var colStatsBuf = options.includeWaveformStats
            ? [sony2fuji_scope_waveform_col_stats_v1](repeating: sony2fuji_scope_waveform_col_stats_v1(), count: wfCols)
            : []

        var config = sony2fuji_scopes_config_v1()
        config.version = UInt32(SONY2FUJI_SCOPES_CONFIG_VERSION)
        config.struct_size = UInt32(MemoryLayout<sony2fuji_scopes_config_v1>.size)
        config.flags = options.nativeFlags
        config.sample_stride = options.sampleStride
        config.waveform_cols = UInt32(wfCols)
        config.waveform_rows = UInt32(wfRows)
        config.parade_cols = UInt32(pdCols)
        config.parade_rows = UInt32(pdRows)
        config.vectorscope_size = UInt32(vecSize)
        config.tone_curve_sample_mode = toneCurveSampleMode.nativeMode
        let clampedAnchors = Array(anchors.prefix(Int(SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS)))
        config.anchor_count = UInt32(clampedAnchors.count)
        config.reserved0 = 0

        withUnsafeMutableBytes(of: &config.anchors) { raw in
            let ptr = raw.bindMemory(to: sony2fuji_scope_probe_query_v1.self)
            for i in 0..<Int(SONY2FUJI_SCOPES_MAX_PINNED_ANCHORS) {
                ptr[i] = i < clampedAnchors.count ? clampedAnchors[i].nativeQuery : sony2fuji_scope_probe_query_v1()
            }
        }
        config.live_probe = liveProbe?.nativeQuery ?? sony2fuji_scope_probe_query_v1()

        var result = sony2fuji_scopes_result_v1()
        result.version = UInt32(SONY2FUJI_SCOPES_RESULT_VERSION)
        result.struct_size = UInt32(MemoryLayout<sony2fuji_scopes_result_v1>.size)
        result.reserved0 = 0
        result.reserved1 = 0
        result.reserved2 = 0

        let validCurve = (toneCurve?.isValid == true) ? toneCurve : nil

        let status: sony2fuji_status = pixelBuffer.data.withUnsafeBytes { rawData in
            guard let basePtr = rawData.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            var imageBuf = sony2fuji_buffer(
                data: UnsafeMutableRawPointer(mutating: basePtr),
                size_bytes: rawData.count,
                width: UInt32(pixelBuffer.width),
                height: UInt32(pixelBuffer.height),
                stride_bytes: UInt32(pixelBuffer.bytesPerRow),
                pixel_format: pixelBuffer.pixelFormat
            )

            return waveformBuf.withUnsafeMutableBufferPointer { wfPtr in
                paradeRBuf.withUnsafeMutableBufferPointer { prPtr in
                    paradeGBuf.withUnsafeMutableBufferPointer { pgPtr in
                        paradeBBuf.withUnsafeMutableBufferPointer { pbPtr in
                            vectorscopeBuf.withUnsafeMutableBufferPointer { vecPtr in
                                colStatsBuf.withUnsafeMutableBufferPointer { statsPtr in
                                    result.luma_waveform = options.includeLumaWaveform ? wfPtr.baseAddress : nil
                                    result.luma_waveform_capacity = UInt32(wfPtr.count)
                                    result.parade_r = options.includeRGBParade ? prPtr.baseAddress : nil
                                    result.parade_g = options.includeRGBParade ? pgPtr.baseAddress : nil
                                    result.parade_b = options.includeRGBParade ? pbPtr.baseAddress : nil
                                    result.parade_capacity = options.includeRGBParade ? UInt32(prPtr.count) : 0
                                    result.vectorscope = options.includeVectorscope ? vecPtr.baseAddress : nil
                                    result.vectorscope_capacity = UInt32(vecPtr.count)
                                    result.waveform_col_stats = options.includeWaveformStats ? statsPtr.baseAddress : nil
                                    result.waveform_col_stats_capacity = UInt32(statsPtr.count)

                                    if let validCurve {
                                        return validCurve.withNativeSetV3BasePointer(legacySCurve: legacySCurve) {
                                            config.tone_curve = $0
                                            return sony2fuji_compute_scopes(&imageBuf, &config, &result)
                                        }
                                    }
                                    config.tone_curve = nil
                                    return sony2fuji_compute_scopes(&imageBuf, &config, &result)
                                }
                            }
                        }
                    }
                }
            }
        }

        guard status == SONY2FUJI_STATUS_OK else { return nil }

        let stats = colStatsBuf.map {
            ScopeWaveformColumnStats(
                minLuma: $0.min_luma,
                p10Luma: $0.p10_luma,
                p50Luma: $0.p50_luma,
                p90Luma: $0.p90_luma,
                maxLuma: $0.max_luma,
                meanLuma: $0.mean_luma
            )
        }

        let rawTargets: [sony2fuji_scope_vectorscope_target_v1] = [
            result.vectorscope_targets.0,
            result.vectorscope_targets.1,
            result.vectorscope_targets.2,
            result.vectorscope_targets.3,
            result.vectorscope_targets.4,
            result.vectorscope_targets.5,
        ]
        let targets = zip(ScopeVectorscopeTarget.standardLabels, rawTargets).map { label, native in
            ScopeVectorscopeTarget(
                label: label,
                x75: native.x_75,
                y75: native.y_75,
                x100: native.x_100,
                y100: native.y_100
            )
        }

        let rawAnchors: [sony2fuji_scope_probe_result_v1] = [
            result.anchors.0,
            result.anchors.1,
            result.anchors.2,
            result.anchors.3,
        ]
        let anchorLoci: [ScopeProbeLocus] = (0..<clampedAnchors.count).compactMap { index in
            guard let locus = convertProbe(rawAnchors[index]) else {
                return ScopeProbeLocus(
                    valid: false,
                    sampleCount: 0,
                    r: 0, g: 0, b: 0,
                    luma: 0, cb: 0, cr: 0,
                    waveformX: 0, waveformY: 0,
                    paradeX: 0, paradeR: 0, paradeG: 0, paradeB: 0,
                    vectorscopeX: 0.5, vectorscopeY: 0.5,
                    toneCurvePoints: []
                )
            }
            return locus
        }

        let liveLocus = convertProbe(result.live_probe)

        return ScopesSnapshot(
            generation: generation,
            side: options.side,
            waveformCols: options.includeLumaWaveform ? wfCols : 0,
            waveformRows: options.includeLumaWaveform ? wfRows : 0,
            lumaWaveform: waveformBuf,
            paradeCols: options.includeRGBParade ? pdCols : 0,
            paradeRows: options.includeRGBParade ? pdRows : 0,
            paradeR: paradeRBuf,
            paradeG: paradeGBuf,
            paradeB: paradeBBuf,
            vectorscopeSize: options.includeVectorscope ? vecSize : 0,
            vectorscope: vectorscopeBuf,
            waveformColStats: stats,
            vectorscopeTargets: targets,
            skinLineStart: CGPoint(x: CGFloat(result.skin_line_x0), y: CGFloat(result.skin_line_y0)),
            skinLineEnd: CGPoint(x: CGFloat(result.skin_line_x1), y: CGFloat(result.skin_line_y1)),
            sampledWidth: Int(result.sampled_width),
            sampledHeight: Int(result.sampled_height),
            effectiveStride: Int(result.effective_stride),
            sampledPixels: result.sampled_pixels,
            anchors: anchorLoci,
            liveProbe: liveLocus
        )
    }

    public static func renderLumaWaveformRGBA(
        lumaWaveform: [Float],
        cols: Int,
        rows: Int
    ) -> Data? {
        guard cols > 0, rows > 0, cols <= 512, rows <= 512,
              lumaWaveform.count >= cols * rows else {
            return nil
        }
        var rgba = Data(count: cols * rows * 4)
        let status: sony2fuji_status = lumaWaveform.withUnsafeBufferPointer { srcPtr in
            guard let srcBase = srcPtr.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            return rgba.withUnsafeMutableBytes { dstRaw in
                guard let dstBase = dstRaw.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                    return SONY2FUJI_STATUS_INVALID_ARGUMENT
                }
                return sony2fuji_scopes_render_trace(
                    SONY2FUJI_SCOPE_TRACE_LUMA_WAVEFORM,
                    SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                    UInt32(cols),
                    UInt32(rows),
                    srcBase,
                    nil,
                    nil,
                    dstBase,
                    dstRaw.count
                )
            }
        }
        return status == SONY2FUJI_STATUS_OK ? rgba : nil
    }

    public static func renderRGBParadeRGBA(
        paradeR: [Float],
        paradeG: [Float],
        paradeB: [Float],
        cols: Int,
        rows: Int
    ) -> Data? {
        guard cols > 0, rows > 0, cols <= 512, rows <= 512,
              paradeR.count >= cols * rows,
              paradeG.count >= cols * rows,
              paradeB.count >= cols * rows else {
            return nil
        }
        var rgba = Data(count: cols * 3 * rows * 4)
        let status: sony2fuji_status = paradeR.withUnsafeBufferPointer { rPtr in
            paradeG.withUnsafeBufferPointer { gPtr in
                paradeB.withUnsafeBufferPointer { bPtr in
                    guard let rBase = rPtr.baseAddress,
                          let gBase = gPtr.baseAddress,
                          let bBase = bPtr.baseAddress else {
                        return SONY2FUJI_STATUS_INVALID_ARGUMENT
                    }
                    return rgba.withUnsafeMutableBytes { dstRaw in
                        guard let dstBase = dstRaw.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                            return SONY2FUJI_STATUS_INVALID_ARGUMENT
                        }
                        return sony2fuji_scopes_render_trace(
                            SONY2FUJI_SCOPE_TRACE_RGB_PARADE,
                            SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                            UInt32(cols),
                            UInt32(rows),
                            rBase,
                            gBase,
                            bBase,
                            dstBase,
                            dstRaw.count
                        )
                    }
                }
            }
        }
        return status == SONY2FUJI_STATUS_OK ? rgba : nil
    }

    public static func renderVectorscopeRGBA(
        vectorscope: [Float],
        size: Int
    ) -> Data? {
        guard size > 0, size <= 512, vectorscope.count >= size * size else {
            return nil
        }
        var rgba = Data(count: size * size * 4)
        let status: sony2fuji_status = vectorscope.withUnsafeBufferPointer { srcPtr in
            guard let srcBase = srcPtr.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            return rgba.withUnsafeMutableBytes { dstRaw in
                guard let dstBase = dstRaw.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                    return SONY2FUJI_STATUS_INVALID_ARGUMENT
                }
                return sony2fuji_scopes_render_trace(
                    SONY2FUJI_SCOPE_TRACE_VECTORSCOPE,
                    SONY2FUJI_SCOPE_TRACE_PIXEL_RGBA8,
                    UInt32(size),
                    UInt32(size),
                    srcBase,
                    nil,
                    nil,
                    dstBase,
                    dstRaw.count
                )
            }
        }
        return status == SONY2FUJI_STATUS_OK ? rgba : nil
    }

    public static func makeLumaWaveformImage(snapshot: ScopesSnapshot) -> CGImage? {
        guard let rgba = renderLumaWaveformRGBA(
            lumaWaveform: snapshot.lumaWaveform,
            cols: snapshot.waveformCols,
            rows: snapshot.waveformRows
        ) else {
            return nil
        }
        return makeTraceCGImage(rgba: rgba, width: snapshot.waveformCols, height: snapshot.waveformRows)
    }

    public static func makeRGBParadeImage(snapshot: ScopesSnapshot) -> CGImage? {
        guard let rgba = renderRGBParadeRGBA(
            paradeR: snapshot.paradeR,
            paradeG: snapshot.paradeG,
            paradeB: snapshot.paradeB,
            cols: snapshot.paradeCols,
            rows: snapshot.paradeRows
        ) else {
            return nil
        }
        return makeTraceCGImage(rgba: rgba, width: snapshot.paradeCols * 3, height: snapshot.paradeRows)
    }

    public static func makeVectorscopeImage(snapshot: ScopesSnapshot) -> CGImage? {
        guard let rgba = renderVectorscopeRGBA(
            vectorscope: snapshot.vectorscope,
            size: snapshot.vectorscopeSize
        ) else {
            return nil
        }
        return makeTraceCGImage(rgba: rgba, width: snapshot.vectorscopeSize, height: snapshot.vectorscopeSize)
    }

    public static func renderTraceImages(snapshot: ScopesSnapshot) -> ScopesTraceImages {
        ScopesTraceImages(
            lumaWaveform: makeLumaWaveformImage(snapshot: snapshot),
            rgbParade: makeRGBParadeImage(snapshot: snapshot),
            vectorscope: makeVectorscopeImage(snapshot: snapshot)
        )
    }

    private static func makeTraceCGImage(rgba: Data, width: Int, height: Int) -> CGImage? {
        guard width > 0, height > 0,
              let space = CGColorSpace(name: CGColorSpace.sRGB),
              let provider = CGDataProvider(data: rgba as CFData) else {
            return nil
        }
        let info = CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.last.rawValue)
        return CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: info,
            provider: provider,
            decode: nil,
            shouldInterpolate: true,
            intent: .defaultIntent
        )
    }
}

public final class ScopesComputeCoordinator: @unchecked Sendable {
    public struct ComputationResult: Sendable {
        public let snapshot: ScopesSnapshot
        public let traceImages: ScopesTraceImages

        public init(snapshot: ScopesSnapshot, traceImages: ScopesTraceImages) {
            self.snapshot = snapshot
            self.traceImages = traceImages
        }
    }

    public struct Request: Sendable {
        public let image: CGImage
        public let options: ScopesComputeOptions
        public let toneCurve: ToneCurveSettings?
        public let legacySCurve: Float
        public let toneCurveSampleMode: ScopeToneCurveSampleMode
        public let anchors: [ScopeProbeQuery]
        public let liveProbe: ScopeProbeQuery?

        public init(
            image: CGImage,
            options: ScopesComputeOptions,
            toneCurve: ToneCurveSettings?,
            legacySCurve: Float = 0,
            toneCurveSampleMode: ScopeToneCurveSampleMode = .sampleIsOutput,
            anchors: [ScopeProbeQuery],
            liveProbe: ScopeProbeQuery?
        ) {
            self.image = image
            self.options = options
            self.toneCurve = toneCurve
            self.legacySCurve = legacySCurve
            self.toneCurveSampleMode = toneCurveSampleMode
            self.anchors = anchors
            self.liveProbe = liveProbe
        }
    }

    private struct QueuedJob {
        let generation: UInt64
        let request: Request
        let renderTraces: Bool
        let onResult: @Sendable (ComputationResult?) -> Void
    }

    private struct CachedPixelEntry {
        let image: CGImage
        let buffer: ScopesPixelBuffer
    }

    private let lock = NSLock()
    private let queue = DispatchQueue(label: "rawlab.scopes.compute", qos: .userInitiated)
    private let traceRenderer: @Sendable (ScopesSnapshot) -> ScopesTraceImages
    private var generation: UInt64 = 0
    private var cacheEpoch: UInt64 = 0
    private var pendingJob: QueuedJob?
    private var workerRunning = false
    private var pixelCache: [CachedPixelEntry] = []
    private let maxCachedImages = 2

    public init(
        traceRenderer: @escaping @Sendable (ScopesSnapshot) -> ScopesTraceImages = { ScopesBridge.renderTraceImages(snapshot: $0) }
    ) {
        self.traceRenderer = traceRenderer
    }

    public var currentGeneration: UInt64 {
        lock.withLock { generation }
    }

    public var cachedBufferCount: Int {
        lock.withLock { pixelCache.count }
    }

    @discardableResult
    public func schedule(
        _ request: Request,
        onResult: @escaping @Sendable (ScopesSnapshot?) -> Void
    ) -> UInt64 {
        enqueue(request, renderTraces: false) { result in
            onResult(result?.snapshot)
        }
    }

    @discardableResult
    public func scheduleWithTraces(
        _ request: Request,
        onResult: @escaping @Sendable (ComputationResult?) -> Void
    ) -> UInt64 {
        enqueue(request, renderTraces: true, onResult: onResult)
    }

    private func enqueue(
        _ request: Request,
        renderTraces: Bool,
        onResult: @escaping @Sendable (ComputationResult?) -> Void
    ) -> UInt64 {
        let (targetGen, shouldDispatch) = lock.withLock { () -> (UInt64, Bool) in
            generation &+= 1
            let gen = generation
            pendingJob = QueuedJob(
                generation: gen,
                request: request,
                renderTraces: renderTraces,
                onResult: onResult
            )
            let dispatch = !workerRunning
            if dispatch {
                workerRunning = true
            }
            return (gen, dispatch)
        }
        if shouldDispatch {
            queue.async { [weak self] in
                self?.drainQueue()
            }
        }
        return targetGen
    }

    public func cancelAll(purgeCaches: Bool = false) {
        lock.withLock {
            generation &+= 1
            pendingJob = nil
            if purgeCaches {
                cacheEpoch &+= 1
                pixelCache.removeAll()
            }
        }
    }

    public func clearCaches() {
        lock.withLock {
            cacheEpoch &+= 1
            pixelCache.removeAll()
        }
    }

    private func drainQueue() {
        while true {
            let next: (job: QueuedJob, epoch: UInt64)? = lock.withLock {
                guard let job = pendingJob else {
                    workerRunning = false
                    return nil
                }
                pendingJob = nil
                return (job, cacheEpoch)
            }
            guard let next else { return }

            let job = next.job
            let epoch = next.epoch
            let activeGen = lock.withLock { generation }
            if activeGen != job.generation {
                continue
            }

            let pixelBuffer: ScopesPixelBuffer?
            if let cached = cachedBuffer(for: job.request.image) {
                pixelBuffer = cached
            } else if let extracted = ScopesPixelBuffer(cgImage: job.request.image) {
                storeCachedBuffer(extracted, for: job.request.image, expectedEpoch: epoch)
                pixelBuffer = extracted
            } else {
                pixelBuffer = nil
            }

            let stillCurrent = lock.withLock { generation == job.generation && cacheEpoch == epoch }
            guard stillCurrent else { continue }

            let snapshot: ScopesSnapshot?
            if let pixelBuffer {
                snapshot = ScopesBridge.computeScopes(
                    pixelBuffer: pixelBuffer,
                    options: job.request.options,
                    toneCurve: job.request.toneCurve,
                    legacySCurve: job.request.legacySCurve,
                    toneCurveSampleMode: job.request.toneCurveSampleMode,
                    anchors: job.request.anchors,
                    liveProbe: job.request.liveProbe,
                    generation: job.generation
                )
            } else {
                snapshot = nil
            }

            let stillCurrentBeforeTraces = lock.withLock { generation == job.generation && cacheEpoch == epoch }
            guard stillCurrentBeforeTraces else { continue }

            let computedResult: ComputationResult?
            if let snapshot {
                let traces = job.renderTraces ? traceRenderer(snapshot) : ScopesTraceImages()
                computedResult = ComputationResult(snapshot: snapshot, traceImages: traces)
            } else {
                computedResult = nil
            }

            let publishAllowed = lock.withLock { generation == job.generation && cacheEpoch == epoch }
            guard publishAllowed else { continue }

            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                let stillLatest = self.lock.withLock { self.generation == job.generation && self.cacheEpoch == epoch }
                guard stillLatest else { return }
                job.onResult(computedResult)
            }
        }
    }

    private func cachedBuffer(for image: CGImage) -> ScopesPixelBuffer? {
        lock.withLock {
            pixelCache.first(where: { $0.image === image })?.buffer
        }
    }

    private func storeCachedBuffer(_ buffer: ScopesPixelBuffer, for image: CGImage, expectedEpoch: UInt64) {
        lock.withLock {
            guard cacheEpoch == expectedEpoch else { return }
            pixelCache.removeAll { $0.image === image }
            pixelCache.append(CachedPixelEntry(image: image, buffer: buffer))
            if pixelCache.count > maxCachedImages {
                pixelCache.removeFirst(pixelCache.count - maxCachedImages)
            }
        }
    }
}
