import RawLabKit
import RawLabNative
import RawLabNativeTypes
import CoreGraphics
import Foundation
import ImageIO
import IOSurface
import UIKit
import UniformTypeIdentifiers

struct Sony2FujiProcessor {
    final class SurfaceSizeCache {
        struct DimensionKey: Hashable {
            let sourceID: String
            let geometrySignature: String
            let edge: Int?
            let viewportPreview: Bool
        }
        struct NativeKey: Hashable {
            let sourceID: String
            let geometrySignature: String
        }
        private let lock = NSLock()
        private var dims: [DimensionKey: (width: Int, height: Int)] = [:]
        private var natives: [NativeKey: (width: Int, height: Int)] = [:]

        func predict(dimKey: DimensionKey, nativeKey: NativeKey, isRaster: Bool, edge: Int?) -> (width: Int, height: Int)? {
            lock.withLock {
                if let exact = dims[dimKey] { return exact }
                guard !isRaster, let native = natives[nativeKey] else { return nil }
                let maxEdge = max(native.width, native.height)
                guard maxEdge > 0 else { return nil }
                guard let edge else { return native }
                let w = max(1, Int((UInt64(native.width) * UInt64(edge) + UInt64(maxEdge / 2)) / UInt64(maxEdge)))
                let h = max(1, Int((UInt64(native.height) * UInt64(edge) + UInt64(maxEdge / 2)) / UInt64(maxEdge)))
                return (w, h)
            }
        }

        func record(dimKey: DimensionKey, nativeKey: NativeKey, width: Int, height: Int, nativeSize: CGSize?, isRaster: Bool) {
            guard width > 0, height > 0 else { return }
            lock.withLock {
                if dims.count >= 64 { dims.removeAll(keepingCapacity: true) }
                dims[dimKey] = (width, height)
                if !isRaster, let nativeSize, nativeSize.width > 0, nativeSize.height > 0 {
                    if natives.count >= 64 { natives.removeAll(keepingCapacity: true) }
                    natives[nativeKey] = (Int(nativeSize.width.rounded()), Int(nativeSize.height.rounded()))
                }
            }
        }

        func invalidate(dimKey: DimensionKey) {
            lock.withLock { _ = dims.removeValue(forKey: dimKey) }
        }

        func clear() {
            lock.withLock {
                dims.removeAll()
                natives.removeAll()
            }
        }
    }

    let gpuMode: sony2fuji_gpu_mode
    let lensDatabaseURL: URL?
    let inputProfileDirectory: URL
    let lensCatalog = LensCatalogCache()

    let previewSession = PreviewSession()
    let surfaceSizes = SurfaceSizeCache()
    let hdrSources = HDRSourceCache.shared

    init(gpuMode: sony2fuji_gpu_mode = SONY2FUJI_GPU_AUTO,
         lensDatabaseURL: URL? = nil,
         inputProfileDirectory: URL = CameraInputProfileStore.directory) {
        self.gpuMode = gpuMode
        self.lensDatabaseURL = lensDatabaseURL
        self.inputProfileDirectory = inputProfileDirectory
    }

    func clearSurfaceCaches() {
        surfaceSizes.clear()
    }


    struct ImageMetadata {
        let width: UInt32
        let height: UInt32
        let orientation: CGImagePropertyOrientation?
    }

    struct Buffer {
        enum Semantic: Equatable {
            case legacy
            case display
        }

        let data: Data
        let width: Int
        let height: Int
        let stride: Int
        let pixelFormat: sony2fuji_pixel_format
        let semantic: Semantic
        var nativeSize: CGSize? = nil
        var isProxy: Bool = false
        var hasFullBitDepth: Bool = true
        var sourceLensMetadata: DisplayLensMetadata? = nil
        var lensInfo: LensInfo? = nil

        init(data: Data, width: Int, height: Int, stride: Int,
             pixelFormat: sony2fuji_pixel_format, semantic: Semantic = .legacy,
             nativeSize: CGSize? = nil, isProxy: Bool = false, hasFullBitDepth: Bool = true) {
            self.data = data
            self.width = width
            self.height = height
            self.stride = stride
            self.pixelFormat = pixelFormat
            self.semantic = semantic
            self.nativeSize = nativeSize
            self.isProxy = isProxy
            self.hasFullBitDepth = hasFullBitDepth
        }

        func withSemantic(_ semantic: Semantic) -> Buffer {
            var result = self
            result = Buffer(data: data, width: width, height: height, stride: stride,
                            pixelFormat: pixelFormat, semantic: semantic, nativeSize: nativeSize,
                            isProxy: isProxy, hasFullBitDepth: hasFullBitDepth)
            result.sourceLensMetadata = semantic == .display ? sourceLensMetadata : nil
            result.lensInfo = semantic == .display ? lensInfo : nil
            return result
        }

        func withCBuffer<T>(_ body: (inout sony2fuji_buffer) -> T) -> T? {
            data.withUnsafeBytes { bytes in
                guard let baseAddress = bytes.baseAddress else {
                    return nil
                }
                var buffer = sony2fuji_buffer()
                buffer.data = UnsafeMutableRawPointer(mutating: baseAddress)
                buffer.size_bytes = data.count
                buffer.width = UInt32(width)
                buffer.height = UInt32(height)
                buffer.stride_bytes = UInt32(stride)
                buffer.pixel_format = pixelFormat
                return body(&buffer)
            }
        }
    }

    struct ProcessResult {
        let buffer: Buffer
        let orientation: CGImagePropertyOrientation?
        let rawWhiteBalance: RawWhiteBalance?
        var lensInfo: LensInfo? = nil
        var supportsRawDetail: Bool = false
        var captureSharpeningReport: CaptureSharpeningReport? = nil
    }

    struct SurfacePreviewOutput {
        let surface: IOSurfaceFrame
        let histogram: RGBHistogram?
        let nativeSize: CGSize?
        let rawWhiteBalance: RawWhiteBalance?
        var lensInfo: LensInfo? = nil
        let orientation: CGImagePropertyOrientation?
        var supportsRawDetail: Bool = false
        var captureSharpeningReport: CaptureSharpeningReport? = nil
    }


    static func rawCacheDiffersFromNeutral(settings: RawSettings, neutral: RawSettings) -> Bool {
        if settings.isHDREditing { return false }
        let recipeTintOffset = settings.hasActiveRecipeOverlay
            ? ((settings.recipeOverlay?.tint ?? 0) * settings.recipeScale) != 0
            : (settings.masterRecipeID != nil && (settings.tint * settings.lutStrength) != 0)
        return settings.whiteBalanceMode != .camera ||
            recipeTintOffset ||
            settings.exposureMode != neutral.exposureMode ||
            settings.rawNoiseReduction != neutral.rawNoiseReduction ||
            settings.captureSharpening != neutral.captureSharpening ||
            settings.activeAIDenoise
    }

    func processRaw(
        url: URL,
        settings: RawSettings,
        previewLongEdge: CGFloat?,
        lutURL: URL?,
        interactive: Bool = false,
        viewportPreview: Bool = false,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLensInfo: Bool = true,
        preferBinaryParams: Bool = true,
        cancelled: () -> Bool = { false }
    ) throws -> ProcessResult {
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        if cancelled() { throw CancellationError() }
        _ = try url.checkResourceIsReachable()
        let isInteractivePreview = interactive && previewLongEdge != nil && exportLongEdge == nil
        return try withRawSessionChannel(reuse: previewLongEdge != nil && exportLongEdge == nil) { session, paramChannel in
            try withoutActuallyEscaping(cancelled) { escapingCancelled in
                final class CancellationBox {
                    let check: () -> Bool
                    init(_ check: @escaping () -> Bool) { self.check = check }
                }
                let box = CancellationBox(escapingCancelled)
                return try withExtendedLifetime(box) {
                    let context = Unmanaged.passUnretained(box).toOpaque()
                    _ = sony2fuji_session_set_cancellation_callback(session, { pointer in
                        guard let pointer else { return 0 }
                        return Unmanaged<CancellationBox>.fromOpaque(pointer).takeUnretainedValue().check() ? 1 : 0
                    }, context)
                    defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }

                    if box.check() { throw CancellationError() }
                    try configureGPU(session)
                    let isExport = (previewLongEdge == nil || exportLongEdge != nil)
                    let effectiveSharpening: OutputSharpening = isExport ? outputSharpening : .off
                    let effectiveColorSpace: ExportColorSpace = isExport ? exportColorSpace : .sRGB
                    let useBinary = isInteractivePreview && preferBinaryParams && !(settings.renderOpticalDiffusionSettings.enabled || settings.renderFilmEmulsionSettings.enabled)
                    if !useBinary { paramChannel.invalidate() }
                    let editStateJSON = useBinary
                        ? ""
                        : try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path,
                                                 outputSharpening: effectiveSharpening,
                                                 outputFormat: isExport ? .jpeg : nil,
                                                 exportColorSpace: effectiveColorSpace,
                                                 isExport: isExport)
                    let binarySnapshot = useBinary
                        ? try encodeSessionSnapshot(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path,
                                                    outputSharpening: effectiveSharpening,
                                                    outputFormat: isExport ? .jpeg : nil,
                                                    exportColorSpace: effectiveColorSpace,
                                                    isExport: isExport)
                        : nil
                    var options = makeRenderOptions(
                        inputType: SONY2FUJI_INPUT_RAW,
                        previewLongEdge: previewLongEdge,
                        exportLongEdge: exportLongEdge,
                        interactive: isInteractivePreview,
                        viewportPreview: viewportPreview && previewLongEdge != nil && exportLongEdge == nil
                    )

                    var buffer = sony2fuji_buffer()
                    defer { sony2fuji_release_buffer(&buffer) }
                    let status = renderSessionRaw(
                        session: session,
                        options: &options,
                        editStateJSON: editStateJSON,
                        inputPath: url.path,
                        outBuffer: &buffer,
                        paramChannel: isInteractivePreview ? paramChannel : nil,
                        binarySnapshot: binarySnapshot
                    )
                    if status == SONY2FUJI_STATUS_CANCELLED || box.check() {
                        throw CancellationError()
                    }
                    guard status == SONY2FUJI_STATUS_OK else {
                        if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                            throw failure
                        }
                        throw processingFailure(status, session: session)
                    }

                    let normalX3f = isNormalX3f(url, settings: settings)
                    var output = try takeBuffer(&buffer, semantic: normalX3f ? .display : .legacy)
                    output.nativeSize = geometrySize(session)
                    if exportLongEdge == nil {
                        let edgeVal = previewLongEdge.map { max(1, Int($0.rounded())) }
                        let vp = viewportPreview && previewLongEdge != nil
                        let sourceID = url.standardizedFileURL.path
                        let geomSig = "\(settings.geometrySettings)|\(settings.lensSettings)|\(settings.x3fMode)"
                        surfaceSizes.record(
                            dimKey: SurfaceSizeCache.DimensionKey(sourceID: sourceID, geometrySignature: geomSig, edge: edgeVal, viewportPreview: vp),
                            nativeKey: SurfaceSizeCache.NativeKey(sourceID: sourceID, geometrySignature: geomSig),
                            width: output.width,
                            height: output.height,
                            nativeSize: output.nativeSize,
                            isRaster: false
                        )
                    }
                    let rawWhiteBalance = readRawWhiteBalance(from: session)
                    let supportsRawDetail = readRawSourceSupportsDetail(from: session)
                    let captureSharpeningReport = readCaptureSharpeningReport(from: session)
                    return ProcessResult(buffer: output, orientation: .up, rawWhiteBalance: rawWhiteBalance, lensInfo: (normalX3f || !includeLensInfo) ? nil : try readLens(session, url: url), supportsRawDetail: supportsRawDetail, captureSharpeningReport: captureSharpeningReport)
                }
            }
        }
    }

    func processBuffer(
        buffer: Buffer,
        settings: RawSettings,
        previewLongEdge: CGFloat?,
        lutURL: URL?,
        interactive: Bool = false,
        viewportPreview: Bool = false,
        exportLongEdge: Int? = nil,
        outputSharpening: OutputSharpening = .off,
        exportColorSpace: ExportColorSpace = .sRGB,
        cancelled: () -> Bool = { false }
    ) throws -> Buffer {
        if cancelled() { throw CancellationError() }
        if buffer.isProxy && (exportLongEdge != nil || (previewLongEdge.map({ $0 <= 0 }) ?? true)) {
            throw HDRNativeError(status:SONY2FUJI_STATUS_INVALID_ARGUMENT,
                reason:UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE),field:UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        guard ExportSize.isValid(exportLongEdge) else {
            throw ProcessorError.invalidExportSize
        }
        let inputType = semanticInputType(for: buffer)
        let isInteractivePreview = interactive && previewLongEdge != nil && exportLongEdge == nil
        return try withRawSessionChannel(reuse: false, inputType: inputType) { session, paramChannel in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
            if isCancelled() { throw CancellationError() }
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
            let isExport = (previewLongEdge == nil || exportLongEdge != nil)
            let effectiveSharpening: OutputSharpening = isExport ? outputSharpening : .off
            let effectiveColorSpace: ExportColorSpace = isExport ? exportColorSpace : .sRGB
            let useBinary = isInteractivePreview && !(settings.renderOpticalDiffusionSettings.enabled || settings.renderFilmEmulsionSettings.enabled)
            if !useBinary { paramChannel.invalidate() }
            let editStateJSON = useBinary
                ? ""
                : try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path,
                                         outputSharpening: effectiveSharpening,
                                         outputFormat: isExport ? .jpeg : nil,
                                         exportColorSpace: effectiveColorSpace,
                                         isExport: isExport)
            let binarySnapshot = useBinary
                ? try encodeSessionSnapshot(settings, inputType: inputType, lutPath: lutURL?.path,
                                            outputSharpening: effectiveSharpening,
                                            outputFormat: isExport ? .jpeg : nil,
                                            exportColorSpace: effectiveColorSpace,
                                            isExport: isExport)
                : nil
            var options = makeRenderOptions(
                inputType: inputType,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                previewLongEdge: previewLongEdge,
                exportLongEdge: exportLongEdge,
                interactive: isInteractivePreview,
                viewportPreview: viewportPreview && previewLongEdge != nil && exportLongEdge == nil
            )

            var outBuffer = sony2fuji_buffer()
            defer { sony2fuji_release_buffer(&outBuffer) }
            let status = renderSessionBuffer(
                session: session,
                options: &options,
                editStateJSON: editStateJSON,
                buffer: buffer,
                outBuffer: &outBuffer,
                paramChannel: isInteractivePreview ? paramChannel : nil,
                binarySnapshot: binarySnapshot
            )
            if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                throw CancellationError()
            }
            guard status == SONY2FUJI_STATUS_OK else {
                throw processingFailure(status, session: session)
            }

            var output = try takeBuffer(&outBuffer, semantic: buffer.semantic)
            if buffer.isProxy,let native=buffer.nativeSize {
                output.nativeSize=try hdrNativeGeometrySize(native,geometry:settings.geometrySettings)
            } else { output.nativeSize=geometrySize(session) }
            output.isProxy = buffer.isProxy
            if exportLongEdge == nil {
                let edgeVal = previewLongEdge.map { max(1, Int($0.rounded())) }
                let vp = viewportPreview && previewLongEdge != nil
                let sourceID = buffer.sourceLensMetadata?.sourceURL.standardizedFileURL.path ?? "buffer:\(buffer.width)x\(buffer.height)"
                let geomSig = "\(settings.geometrySettings)|\(settings.lensSettings)|\(settings.x3fMode)"
                surfaceSizes.record(
                    dimKey: SurfaceSizeCache.DimensionKey(sourceID: sourceID, geometrySignature: geomSig, edge: edgeVal, viewportPreview: vp),
                    nativeKey: SurfaceSizeCache.NativeKey(sourceID: sourceID, geometrySignature: geomSig),
                    width: output.width,
                    height: output.height,
                    nativeSize: output.nativeSize,
                    isRaster: true
                )
            }
            if let metadata = buffer.sourceLensMetadata {
                output.lensInfo = try readLens(session, url: metadata.sourceURL, metadata: metadata.overriding(settings.lensSettings))
            }
            return output
            }
        }
    }
}
