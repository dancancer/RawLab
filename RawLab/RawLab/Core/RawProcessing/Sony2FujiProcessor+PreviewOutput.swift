import CoreGraphics
import Foundation
import ImageIO
import IOSurface
import RawLabKit
import RawLabNative
import RawLabNativeTypes
import UIKit

extension Sony2FujiProcessor {
    struct ViewportROI: Equatable, Sendable {
        let normalizedRect: CGRect
        let maxOutputLongEdge: Int
    }

    struct ViewportROIResult: Equatable, Sendable {
        let nativeX0: Int
        let nativeY0: Int
        let nativeX1: Int
        let nativeY1: Int
        let fullNativeWidth: Int
        let fullNativeHeight: Int

        var normalizedRect: CGRect {
            let w = CGFloat(max(1, fullNativeWidth))
            let h = CGFloat(max(1, fullNativeHeight))
            return CGRect(
                x: CGFloat(nativeX0) / w,
                y: CGFloat(nativeY0) / h,
                width: CGFloat(nativeX1 - nativeX0) / w,
                height: CGFloat(nativeY1 - nativeY0) / h
            )
        }
    }

    struct ViewportROIRenderOutput {
        let image: UIImage
        let roi: ViewportROIResult
    }

    struct HDRROIRenderOutput {
        let image: HDRImage
        let roi: HDRViewportROIResult
    }

    func surfaceCapsSupported() -> Bool {
        guard gpuMode != SONY2FUJI_GPU_OFF else { return false }
        var caps = sony2fuji_gpu_surface_caps_v1()
        caps.version = UInt32(SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION)
        caps.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_surface_caps_v1>.size)
        guard sony2fuji_gpu_query_surface_caps(UInt32(gpuMode.rawValue), &caps) == SONY2FUJI_STATUS_OK else {
            return false
        }
        return (caps.supported_surface_kinds & (1 << SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE.rawValue)) != 0
    }

    func processRawSurfacePreview(
        url: URL,
        settings: RawSettings,
        previewLongEdge: CGFloat,
        lutURL: URL?,
        interactive: Bool,
        viewportPreview: Bool = true,
        includeHistogram: Bool,
        includeLensInfo: Bool = true,
        cancelled: () -> Bool = { false }
    ) throws -> SurfacePreviewOutput? {
        guard surfaceCapsSupported() else { return nil }
        let edgeVal = max(1, Int(previewLongEdge.rounded()))
        let sourceID = url.standardizedFileURL.path
        let geomSig = "\(settings.geometrySettings)|\(settings.lensSettings)|\(settings.x3fMode)"
        let dimKey = SurfaceSizeCache.DimensionKey(sourceID: sourceID, geometrySignature: geomSig, edge: edgeVal, viewportPreview: viewportPreview)
        let nativeKey = SurfaceSizeCache.NativeKey(sourceID: sourceID, geometrySignature: geomSig)
        guard let targetSize = surfaceSizes.predict(dimKey: dimKey, nativeKey: nativeKey, isRaster: false, edge: edgeVal),
              let surfaceFrame = IOSurfaceDisplaySupport.makeSurfaceFrame(
                  width: targetSize.width,
                  height: targetSize.height,
                  pixelFormatCode: IOSurfaceDisplaySupport.bgra8PixelFormatCode,
                  corePixelFormat: SONY2FUJI_PIXEL_BGRA8.rawValue
              ) else {
            return nil
        }
        if cancelled() { throw CancellationError() }
        _ = try url.checkResourceIsReachable()
        return try withRawSessionChannel(reuse: true) { session, paramChannel in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                let useBinary = interactive && !(settings.renderOpticalDiffusionSettings.enabled || settings.renderFilmEmulsionSettings.enabled)
                let editStateJSON = useBinary
                    ? ""
                    : try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path)
                let binarySnapshot = useBinary
                    ? try encodeSessionSnapshot(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path)
                    : nil
                var options = makeRenderOptions(
                    inputType: SONY2FUJI_INPUT_RAW,
                    previewLongEdge: previewLongEdge,
                    interactive: interactive,
                    viewportPreview: viewportPreview,
                    outputTarget: SONY2FUJI_TARGET_GPU_SURFACE
                )
                var surfaceDesc = sony2fuji_gpu_surface_desc_v1()
                surfaceDesc.version = UInt32(SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION)
                surfaceDesc.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_surface_desc_v1>.size)
                surfaceDesc.surface_kind = UInt32(SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE.rawValue)
                surfaceDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8.rawValue
                surfaceDesc.width = UInt32(surfaceFrame.width)
                surfaceDesc.height = UInt32(surfaceFrame.height)
                surfaceDesc.stride_bytes = UInt32(surfaceFrame.bytesPerRow)
                surfaceDesc.native_handle = Unmanaged.passUnretained(surfaceFrame.surface).toOpaque()

                var nativeStats = sony2fuji_image_stats_result_v1()
                nativeStats.version = UInt32(SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION)
                nativeStats.struct_size = UInt32(MemoryLayout<sony2fuji_image_stats_result_v1>.size)
                nativeStats.flags = includeHistogram ? UInt32(SONY2FUJI_STATS_HISTOGRAM.rawValue) : 0
                defer { sony2fuji_release_buffer(&nativeStats.clipping_mask) }

                let status: sony2fuji_status = url.path.withCString { inputPtr in
                    options.input_path = inputPtr
                    options.output_path = nil
                    if let binarySnapshot {
                        let applyStatus = paramChannel.apply(binarySnapshot) { ptr, count in
                            sony2fuji_apply_params_binary(session, ptr, count)
                        }
                        guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                        if includeHistogram {
                            return sony2fuji_session_render_surface_committed(session, &options, &surfaceDesc, &nativeStats, nil)
                        }
                        return sony2fuji_session_render_surface_committed(session, &options, &surfaceDesc, nil, nil)
                    }
                    paramChannel.invalidate()
                    return editStateJSON.withCString { jsonPtr in
                        if includeHistogram {
                            return sony2fuji_session_render_surface(session, &options, jsonPtr, &surfaceDesc, &nativeStats, nil)
                        }
                        return sony2fuji_session_render_surface(session, &options, jsonPtr, &surfaceDesc, nil, nil)
                    }
                }
                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                if status == SONY2FUJI_STATUS_UNSUPPORTED {
                    surfaceSizes.invalidate(dimKey: dimKey)
                    paramChannel.invalidate()
                    return nil
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                        throw failure
                    }
                    throw processingFailure(status, session: session)
                }
                let normalX3f = isNormalX3f(url, settings: settings)
                let nativeSize = geometrySize(session)
                surfaceSizes.record(dimKey: dimKey, nativeKey: nativeKey, width: surfaceFrame.width, height: surfaceFrame.height, nativeSize: nativeSize, isRaster: false)
                let histogram = includeHistogram ? histogramFromNativeStats(nativeStats) : nil
                let rawWhiteBalance = readRawWhiteBalance(from: session)
                let supportsRawDetail = readRawSourceSupportsDetail(from: session)
                let captureSharpeningReport = readCaptureSharpeningReport(from: session)
                let lensInfo = (normalX3f || !includeLensInfo) ? nil : try readLens(session, url: url)
                return SurfacePreviewOutput(
                    surface: surfaceFrame,
                    histogram: histogram,
                    nativeSize: nativeSize,
                    rawWhiteBalance: rawWhiteBalance,
                    lensInfo: lensInfo,
                    orientation: .up,
                    supportsRawDetail: supportsRawDetail,
                    captureSharpeningReport: captureSharpeningReport
                )
            }
        }
    }

    func supportsFastFullResGpu(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        nativeSize: CGSize,
        maxPixels: Int
    ) -> Bool {
        guard gpuMode != SONY2FUJI_GPU_OFF,
              !settings.isHDREditing,
              nativeSize.width > 0, nativeSize.height > 0,
              maxPixels >= 0 else {
            return false
        }
        let fullW = UInt32(max(0, Int(nativeSize.width.rounded())))
        let fullH = UInt32(max(0, Int(nativeSize.height.rounded())))
        guard fullW > 0, fullH > 0 else { return false }
        let cappedPixels = UInt32(min(Int(UInt32.max), maxPixels))
        do {
            let json = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path)
            return try withRawSession(reuse: true) { session in
                try configureGPU(session)
                return url.path.withCString { pathPtr in
                    var query = sony2fuji_fast_gpu_query_v1()
                    query.version = SONY2FUJI_FAST_GPU_QUERY_V1_VERSION
                    query.struct_size = UInt32(MemoryLayout<sony2fuji_fast_gpu_query_v1>.size)
                    query.input_type = SONY2FUJI_INPUT_RAW
                    query.input_width = fullW
                    query.input_height = fullH
                    query.max_pixels = cappedPixels
                    query.input_path = pathPtr
                    var supported: Int32 = 0
                    return json.withCString { jsonPtr in
                        let status = sony2fuji_session_supports_fast_full_res_gpu(session, &query, jsonPtr, &supported)
                        return status == SONY2FUJI_STATUS_OK && supported != 0
                    }
                }
            }
        } catch {
            return false
        }
    }

    func processRawDisplayBacking(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        longEdge: Int,
        viewportPreview: Bool,
        cancelled: () -> Bool = { false }
    ) throws -> (cgImage: CGImage, nativeSize: CGSize) {
        if cancelled() { throw CancellationError() }
        _ = try url.checkResourceIsReachable()
        return try withRawSession(reuse: true) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                let editStateJSON = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path)
                var options = makeRenderOptions(
                    inputType: SONY2FUJI_INPUT_RAW,
                    previewLongEdge: CGFloat(max(1, longEdge)),
                    interactive: false,
                    viewportPreview: viewportPreview
                )

                var buffer = sony2fuji_buffer()
                defer { sony2fuji_release_buffer(&buffer) }
                let status = renderSessionRaw(
                    session: session,
                    options: &options,
                    editStateJSON: editStateJSON,
                    inputPath: url.path,
                    outBuffer: &buffer
                )
                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                        throw failure
                    }
                    throw processingFailure(status, session: session)
                }
                let normalX3f = isNormalX3f(url, settings: settings)
                guard let cgImage = makeNativeBGRADisplayCGImage(consuming: &buffer, semantic: normalX3f ? .display : .legacy) else {
                    throw ProcessorError.bufferCopyFailed
                }
                let nativeSize = geometrySize(session) ?? CGSize(width: cgImage.width, height: cgImage.height)
                return (cgImage, nativeSize)
            }
        }
    }

    func processRawROI(
        url: URL,
        settings: RawSettings,
        lutURL: URL?,
        roi: ViewportROI,
        cancelled: () -> Bool = { false }
    ) throws -> ViewportROIRenderOutput {
        if cancelled() { throw CancellationError() }
        _ = try url.checkResourceIsReachable()
        return try withRawSession(reuse: true) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                let editStateJSON = try encodeSessionState(settings, inputType: SONY2FUJI_INPUT_RAW, lutPath: lutURL?.path)
                var options = makeRenderOptions(
                    inputType: SONY2FUJI_INPUT_RAW,
                    previewLongEdge: 1280,
                    interactive: false,
                    viewportPreview: true
                )
                var nativeRoi = makeNativeViewportROI(roi)
                var outRoiResult = sony2fuji_viewport_roi_result()
                outRoiResult.struct_size = UInt32(MemoryLayout<sony2fuji_viewport_roi_result>.size)

                var buffer = sony2fuji_buffer()
                defer { sony2fuji_release_buffer(&buffer) }
                let status = withUnsafePointer(to: &nativeRoi) { roiPtr in
                    options.viewport_roi = roiPtr
                    return renderSessionRaw(
                        session: session,
                        options: &options,
                        editStateJSON: editStateJSON,
                        inputPath: url.path,
                        outBuffer: &buffer,
                        outROI: &outRoiResult
                    )
                }
                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    if let failure = masterRecipeFailureIfNeeded(status, settings: settings, inputType: SONY2FUJI_INPUT_RAW, session: session) {
                        throw failure
                    }
                    throw processingFailure(status, session: session)
                }
                guard let result = makeViewportROIResult(outRoiResult) else {
                    throw ProcessorError.invalidDimensions
                }
                let normalX3f = isNormalX3f(url, settings: settings)
                guard let cgImage = makeNativeBGRADisplayCGImage(consuming: &buffer, semantic: normalX3f ? .display : .legacy) else {
                    throw ProcessorError.bufferCopyFailed
                }
                return ViewportROIRenderOutput(image: UIImage(cgImage: cgImage, scale: 1, orientation: .up), roi: result)
            }
        }
    }

    func processBufferSurfacePreview(
        buffer: Buffer,
        settings: RawSettings,
        previewLongEdge: CGFloat,
        lutURL: URL?,
        interactive: Bool,
        viewportPreview: Bool = true,
        includeHistogram: Bool,
        cancelled: () -> Bool = { false }
    ) throws -> SurfacePreviewOutput? {
        if cancelled() { throw CancellationError() }
        guard surfaceCapsSupported() else { return nil }
        let inputType = semanticInputType(for: buffer)
        let edgeVal = max(1, Int(previewLongEdge.rounded()))
        let sourceID = buffer.sourceLensMetadata?.sourceURL.standardizedFileURL.path ?? "buffer:\(buffer.width)x\(buffer.height)"
        let geomSig = "\(settings.geometrySettings)|\(settings.lensSettings)|\(settings.x3fMode)"
        let dimKey = SurfaceSizeCache.DimensionKey(sourceID: sourceID, geometrySignature: geomSig, edge: edgeVal, viewportPreview: viewportPreview)
        let nativeKey = SurfaceSizeCache.NativeKey(sourceID: sourceID, geometrySignature: geomSig)
        guard let targetSize = surfaceSizes.predict(dimKey: dimKey, nativeKey: nativeKey, isRaster: true, edge: edgeVal),
              let surfaceFrame = IOSurfaceDisplaySupport.makeSurfaceFrame(
                  width: targetSize.width,
                  height: targetSize.height,
                  pixelFormatCode: IOSurfaceDisplaySupport.bgra8PixelFormatCode,
                  corePixelFormat: SONY2FUJI_PIXEL_BGRA8.rawValue
              ) else {
            return nil
        }
        return try withRawSessionChannel(reuse: false, inputType: inputType) { session, paramChannel in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
            if isCancelled() { throw CancellationError() }
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
            let useBinary = interactive && !(settings.renderOpticalDiffusionSettings.enabled || settings.renderFilmEmulsionSettings.enabled)
            let editStateJSON = useBinary
                ? ""
                : try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
            let binarySnapshot = useBinary
                ? try encodeSessionSnapshot(settings, inputType: inputType, lutPath: lutURL?.path)
                : nil
            var options = makeRenderOptions(
                inputType: inputType,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                previewLongEdge: previewLongEdge,
                interactive: interactive,
                viewportPreview: viewportPreview,
                outputTarget: SONY2FUJI_TARGET_GPU_SURFACE
            )
            var surfaceDesc = sony2fuji_gpu_surface_desc_v1()
            surfaceDesc.version = UInt32(SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION)
            surfaceDesc.struct_size = UInt32(MemoryLayout<sony2fuji_gpu_surface_desc_v1>.size)
            surfaceDesc.surface_kind = UInt32(SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE.rawValue)
            surfaceDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8.rawValue
            surfaceDesc.width = UInt32(surfaceFrame.width)
            surfaceDesc.height = UInt32(surfaceFrame.height)
            surfaceDesc.stride_bytes = UInt32(surfaceFrame.bytesPerRow)
            surfaceDesc.native_handle = Unmanaged.passUnretained(surfaceFrame.surface).toOpaque()

            var nativeStats = sony2fuji_image_stats_result_v1()
            nativeStats.version = UInt32(SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION)
            nativeStats.struct_size = UInt32(MemoryLayout<sony2fuji_image_stats_result_v1>.size)
            nativeStats.flags = includeHistogram ? UInt32(SONY2FUJI_STATS_HISTOGRAM.rawValue) : 0
            defer { sony2fuji_release_buffer(&nativeStats.clipping_mask) }

            let status: sony2fuji_status = buffer.data.withUnsafeBytes { bytes in
                options.input_pixels = bytes.baseAddress
                options.input_width = UInt32(buffer.width)
                options.input_height = UInt32(buffer.height)
                options.input_pixel_format = buffer.pixelFormat
                options.input_color_space = SONY2FUJI_COLOR_SRGB
                options.input_is_linear = 0
                options.output_path = nil
                if let binarySnapshot {
                    let applyStatus = paramChannel.apply(binarySnapshot) { ptr, count in
                        sony2fuji_apply_params_binary(session, ptr, count)
                    }
                    guard applyStatus == SONY2FUJI_STATUS_OK else { return applyStatus }
                    if includeHistogram {
                        return sony2fuji_session_render_surface_committed(session, &options, &surfaceDesc, &nativeStats, nil)
                    }
                    return sony2fuji_session_render_surface_committed(session, &options, &surfaceDesc, nil, nil)
                }
                paramChannel.invalidate()
                return editStateJSON.withCString { jsonPtr in
                    if includeHistogram {
                        return sony2fuji_session_render_surface(session, &options, jsonPtr, &surfaceDesc, &nativeStats, nil)
                    }
                    return sony2fuji_session_render_surface(session, &options, jsonPtr, &surfaceDesc, nil, nil)
                }
            }
            if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                throw CancellationError()
            }
            if status == SONY2FUJI_STATUS_UNSUPPORTED {
                surfaceSizes.invalidate(dimKey: dimKey)
                paramChannel.invalidate()
                return nil
            }
            guard status == SONY2FUJI_STATUS_OK else {
                throw processingFailure(status, session: session)
            }
            let nativeSize: CGSize?
            if buffer.isProxy, let native = buffer.nativeSize {
                nativeSize = try hdrNativeGeometrySize(native, geometry: settings.geometrySettings)
            } else {
                nativeSize = geometrySize(session)
            }
            surfaceSizes.record(dimKey: dimKey, nativeKey: nativeKey, width: surfaceFrame.width, height: surfaceFrame.height, nativeSize: nativeSize, isRaster: true)
            let histogram = includeHistogram ? histogramFromNativeStats(nativeStats) : nil
            let lensInfo: LensInfo? = try buffer.sourceLensMetadata.map {
                try readLens(session, url: $0.sourceURL, metadata: $0.overriding(settings.lensSettings))
            }
            return SurfacePreviewOutput(
                surface: surfaceFrame,
                histogram: histogram,
                nativeSize: nativeSize,
                rawWhiteBalance: nil,
                lensInfo: lensInfo,
                orientation: .up
            )
            }
        }
    }

    func processBufferDisplayBacking(
        buffer: Buffer,
        settings: RawSettings,
        lutURL: URL?,
        longEdge: Int,
        cancelled: () -> Bool = { false }
    ) throws -> (cgImage: CGImage, nativeSize: CGSize) {
        guard !buffer.isProxy else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT,
                                 reason: UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE),
                                 field: UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        if cancelled() { throw CancellationError() }
        let inputType = semanticInputType(for: buffer)
        return try withRawSession(reuse: true, inputType: inputType) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
                let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
                var options = makeRenderOptions(
                    inputType: inputType,
                    width: UInt32(buffer.width),
                    height: UInt32(buffer.height),
                    previewLongEdge: CGFloat(max(1, longEdge)),
                    interactive: false,
                    viewportPreview: true
                )

                var outBuffer = sony2fuji_buffer()
                defer { sony2fuji_release_buffer(&outBuffer) }
                let status = renderSessionBuffer(
                    session: session,
                    options: &options,
                    editStateJSON: editStateJSON,
                    buffer: buffer,
                    outBuffer: &outBuffer
                )
                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    throw processingFailure(status, session: session)
                }
                guard let cgImage = makeNativeBGRADisplayCGImage(consuming: &outBuffer, semantic: buffer.semantic) else {
                    throw ProcessorError.bufferCopyFailed
                }
                let nativeSize = geometrySize(session) ?? CGSize(width: buffer.width, height: buffer.height)
                return (cgImage, nativeSize)
            }
        }
    }

    func processBufferROI(
        buffer: Buffer,
        settings: RawSettings,
        lutURL: URL?,
        roi: ViewportROI,
        cancelled: () -> Bool = { false }
    ) throws -> ViewportROIRenderOutput {
        guard !buffer.isProxy else {
            throw HDRNativeError(status: SONY2FUJI_STATUS_INVALID_ARGUMENT,
                                 reason: UInt32(SONY2FUJI_HDR_REASON_PREVIEW_SOURCE),
                                 field: UInt32(SONY2FUJI_HDR_FIELD_SOURCE))
        }
        if cancelled() { throw CancellationError() }
        let inputType = semanticInputType(for: buffer)
        return try withRawSession(reuse: true, inputType: inputType) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                try configureDisplayLens(session, metadata: buffer.sourceLensMetadata, settings: settings.lensSettings)
                let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
                var options = makeRenderOptions(
                    inputType: inputType,
                    width: UInt32(buffer.width),
                    height: UInt32(buffer.height),
                    previewLongEdge: 1280,
                    interactive: false,
                    viewportPreview: true
                )
                var nativeRoi = makeNativeViewportROI(roi)
                var outRoiResult = sony2fuji_viewport_roi_result()
                outRoiResult.struct_size = UInt32(MemoryLayout<sony2fuji_viewport_roi_result>.size)

                var outBuffer = sony2fuji_buffer()
                defer { sony2fuji_release_buffer(&outBuffer) }
                let status = withUnsafePointer(to: &nativeRoi) { roiPtr in
                    options.viewport_roi = roiPtr
                    return renderSessionBuffer(
                        session: session,
                        options: &options,
                        editStateJSON: editStateJSON,
                        buffer: buffer,
                        outBuffer: &outBuffer,
                        outROI: &outRoiResult
                    )
                }
                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    throw processingFailure(status, session: session)
                }
                guard let result = makeViewportROIResult(outRoiResult) else {
                    throw ProcessorError.invalidDimensions
                }
                guard let cgImage = makeNativeBGRADisplayCGImage(consuming: &outBuffer, semantic: buffer.semantic) else {
                    throw ProcessorError.bufferCopyFailed
                }
                return ViewportROIRenderOutput(image: UIImage(cgImage: cgImage, scale: 1, orientation: .up), roi: result)
            }
        }
    }

    func loadRasterBuffer(url: URL, applyingOrientation: Bool = true, previewLongEdge: Int? = nil) throws -> ProcessResult {
        guard previewLongEdge.map({ (1...65535).contains($0) }) ?? true else { throw HDRNativeError.invalidSettings }
        if let info=try HDRSourceInfo.probe(url) {
            let pair: HDRImage
            if let edge=previewLongEdge { pair=try hdrSources.preview(url,info:info,longEdge:edge) }
            else { hdrSources.clear(); pair=try HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_FINAL) }
            let image=try HDRPresentation.makeSDRImage(pair)
            guard let bytes=image.dataProvider?.data else { throw HDRDisplayFailure.invalidBuffer }
            return ProcessResult(buffer:Buffer(data:bytes as Data,width:image.width,height:image.height,
                stride:image.bytesPerRow,pixelFormat:SONY2FUJI_PIXEL_RGBA8,semantic:.display,
                nativeSize:CGSize(width:pair.nativeWidth,height:pair.nativeHeight),isProxy:pair.isProxy),orientation:.up,rawWhiteBalance:nil)
        }
        _ = applyingOrientation
        if let edge = previewLongEdge {
            var native = sony2fuji_buffer()
            defer { sony2fuji_release_buffer(&native) }
            var sourceWidth: UInt32 = 0
            var sourceHeight: UInt32 = 0
            let status = url.path.withCString { path in
                sony2fuji_load_display_preview(path, UInt32(edge), &native, &sourceWidth, &sourceHeight)
            }
            guard status == SONY2FUJI_STATUS_OK else {
                throw displayImageFailure(status)
            }
            let nativeSize = CGSize(width: Int(sourceWidth), height: Int(sourceHeight))
            let isProxy = max(Int(sourceWidth), Int(sourceHeight)) > edge
            var hasFullBitDepth = true
            if !isProxy,
               let imageSource = CGImageSourceCreateWithURL(url as CFURL, nil),
               let props = CGImageSourceCopyPropertiesAtIndex(imageSource, 0, nil) as? [CFString: Any],
               let depth = (props[kCGImagePropertyDepth] as? NSNumber)?.intValue,
               depth > 8 {
                hasFullBitDepth = false
            }
            var buffer = try takeBuffer(&native, semantic: .display)
            buffer.nativeSize = nativeSize
            buffer.isProxy = isProxy
            buffer.hasFullBitDepth = hasFullBitDepth
            buffer.sourceLensMetadata = DisplayLensMetadata.read(url)
            return ProcessResult(buffer: buffer, orientation: .up, rawWhiteBalance: nil)
        }
        var native = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&native) }
        let status = url.path.withCString { path in
            sony2fuji_load_display_image(path, &native)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw displayImageFailure(status)
        }
        var buffer = try takeBuffer(&native, semantic: .display)
        buffer.sourceLensMetadata = DisplayLensMetadata.read(url)
        return ProcessResult(buffer: buffer, orientation: .up, rawWhiteBalance: nil)
    }

    func makeUIImage(from buffer: Buffer, orientation: CGImagePropertyOrientation?) -> UIImage? {
        guard let cgImage = makeCGImage(from: buffer) else {
            return nil
        }
        let uiOrientation = orientation.map(UIImage.Orientation.init) ?? .up
        return UIImage(cgImage: cgImage, scale: 1, orientation: uiOrientation)
    }

    func makeJPEGData(
        from buffer: Buffer,
        sourceURL: URL,
        orientation: CGImagePropertyOrientation?,
        quality: CGFloat,
        sourceIsRaw: Bool = false,
        exportColorSpace: ExportColorSpace = .sRGB,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false
    ) throws -> Data {
        guard let cgImage = makeCGImage(from: buffer, colorSpace: exportColorSpace) else {
            throw ProcessorError.rasterDecodeFailed
        }
        return try ExportMetadata.jpegData(image: cgImage, sourceURL: sourceURL,
                                          orientation: orientation ?? .up, quality: quality,
                                          fallbackSourceProperties: sourceIsRaw || sourceURL.pathExtension.lowercased() == "x3f" ? [:] : nil,
                                          exportColorSpace: exportColorSpace,
                                          includeLocation: includeLocation,
                                          includeSerialNumbers: includeSerialNumbers)
    }
}
