import RawLabKit
import RawLabNativeTypes
import Foundation
import CoreGraphics
import ImageIO
#if canImport(IOSurface)
import IOSurface
#endif

final class HDRSourceCache {
    static let shared=HDRSourceCache()
    private struct Key: Hashable {
        let url: URL
        let fingerprint: Data
        let cameraStamp: HDRSourceInfo.CameraStamp?
        let cameraProcessingVersion: UInt32
        let captureSharpening: CaptureSharpeningSettings
        let container: UInt32
        let camera: HDRCameraDevelopmentSettings
        let cameraAIKey: String?
        let lensDatabase: URL?
        let edge: Int
    }
    private struct Entry { let image: HDRImage; var accountedBytes: Int; var use: UInt64 }
    private var entries=[Key:Entry]()
    private var clock: UInt64=0
    private let lock=NSLock()
    let limit: Int
    private(set) var bytes=0
    init(limit: Int = 128*1024*1024) { self.limit=max(0,limit) }

    func didMaterializeSDR(of image: HDRImage) {
        lock.lock(); defer { lock.unlock() }
        guard let key = entries.first(where: { $0.value.image === image })?.key,
              var entry = entries[key] else { return }
        let current = image.byteCount
        let delta = current - entry.accountedBytes
        guard delta > 0 else { return }
        entry.accountedBytes = current
        entries[key] = entry
        bytes += delta
        while bytes > limit, let oldest = entries.min(by: { $0.value.use < $1.value.use }) {
            bytes -= oldest.value.accountedBytes
            let removed = entries.removeValue(forKey: oldest.key)
            removed?.image.unregisterCache(self)
        }
    }

    func preview(_ url: URL, info: HDRSourceInfo, longEdge: Int, session: OpaquePointer? = nil,
                 camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(), lensDatabase: URL? = nil,
                 cameraAIKey: String? = nil,
                 rawDetail: Bool = true,
                 captureSharpening: CaptureSharpeningSettings? = nil,
                 cancelled: () -> Bool = { false }) throws -> HDRImage {
        let longEdge = info.isProRAW ? min(longEdge, HDRSourceInfo.proRAWPreviewLimit) : longEdge
        lock.lock(); defer { lock.unlock() }
        if entries.keys.contains(where:{ $0.url != url.standardizedFileURL || $0.fingerprint != info.fingerprint || $0.cameraStamp != info.cameraStamp || $0.container != info.native.container }) {
            for entry in entries.values { entry.image.unregisterCache(self) }
            entries.removeAll(); bytes=0
        }
        clock &+= 1
        let effectiveCaptureSharpening: CaptureSharpeningSettings = info.cameraProcessingVersion == SONY2FUJI_PROCESSING_FRONTEND_V4
            ? (captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail))
            : .v4LegacyDefault
        let key=Key(url:url.standardizedFileURL,fingerprint:info.fingerprint,cameraStamp:info.cameraStamp,
                    cameraProcessingVersion:info.cameraProcessingVersion.rawValue,captureSharpening:effectiveCaptureSharpening,container:info.native.container,
                    camera:camera,cameraAIKey:cameraAIKey,
                    lensDatabase:camera.lensActive ? lensDatabase?.standardizedFileURL : nil,edge:longEdge)
        if var cached=entries[key] {
            if let profile = camera.cameraProfile { try HDRCameraProfileAssetStore.url(for: profile) }
            cached.use=clock; entries[key]=cached; return cached.image
        }
        let image=try HDRImage.decode(url,info:info,intent:SONY2FUJI_INTENT_PREVIEW,longEdge:longEdge,session:session,
                                      camera:camera,cameraAIKey:cameraAIKey,rawDetail:effectiveCaptureSharpening.enabled,
                                      captureSharpening:effectiveCaptureSharpening,
                                      deferSdr:info.isCameraRAW && !info.isProRAW,cancelled:cancelled)
        if image.byteCount<=limit {
            let accounted = image.registerCacheAndByteCount(self)
            if accounted<=limit {
                while bytes+accounted>limit, let oldest=entries.min(by:{ $0.value.use<$1.value.use }) {
                    bytes-=oldest.value.accountedBytes
                    let removed=entries.removeValue(forKey:oldest.key)
                    removed?.image.unregisterCache(self)
                }
                entries[key]=Entry(image:image,accountedBytes:accounted,use:clock); bytes+=accounted
            } else {
                image.unregisterCache(self)
            }
        }
        return image
    }

    func autoExposure(_ url: URL, settings: HDRSettings, proRAWDecodeVersion: Int?,
                      session: OpaquePointer?, lensDatabase: URL? = nil, cameraAIKey: String? = nil,
                      processing: sony2fuji_processing_version = SONY2FUJI_PROCESSING_BASIC_V3,
                      rawDetail: Bool = true,
                      captureSharpening: CaptureSharpeningSettings? = nil) throws -> Double {
        guard let info = try HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing) else {
            throw HDRSettings.ModeError.unsupportedSource
        }
        if info.isProRAW { try HDRSourceInfo.validatedProRAWDecodeVersion(proRAWDecodeVersion) }
        let source = try preview(url, info: info, longEdge: 1280, session: info.isCameraRAW ? session : nil,
                                 camera:settings.cameraDevelopmentSettings,lensDatabase:lensDatabase,cameraAIKey:cameraAIKey,
                                 rawDetail:rawDetail,captureSharpening:captureSharpening)
        var exposure: Float = 0
        var diagnostic = sony2fuji_hdr_diagnostic_v1()
        diagnostic.version = SONY2FUJI_HDR_VERSION
        diagnostic.struct_size = UInt32(MemoryLayout<sony2fuji_hdr_diagnostic_v1>.size)
        let status = source.withPair {
            sony2fuji_hdr_estimate_auto_exposure($0, Float(settings.temperature), Float(settings.tint), &exposure, &diagnostic)
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw HDRSourceInfo.nativeError(status: status, diagnostic: diagnostic)
        }
        return Double(exposure)
    }

    func clear() {
        lock.lock()
        for entry in entries.values { entry.image.unregisterCache(self) }
        entries.removeAll(); bytes=0
        lock.unlock()
    }
}

enum JpegSizeEstimatorNative {
    static func estimate(
        nativeWidth: Int,
        nativeHeight: Int,
        longEdge: Int?,
        jpegQuality: Int,
        colorSpace: ExportColorSpace,
        isHDR: Bool,
        previewSurface: IOSurfaceFrame? = nil,
        previewImage: CGImage? = nil
    ) -> JpegSizeEstimate? {
        guard nativeWidth > 0, nativeHeight > 0 else { return nil }
        var config = sony2fuji_jpeg_size_estimate_config_v1()
        config.version = 1
        config.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_config_v1>.size)
        config.native_width = UInt32(nativeWidth)
        config.native_height = UInt32(nativeHeight)
        config.long_edge = UInt32(max(0, longEdge ?? 0))
        config.jpeg_quality = UInt32(ExportJPEGQuality.clamped(jpegQuality))
        config.color_space = colorSpace.coreCode
        config.codec = UInt32(isHDR ? SONY2FUJI_ESTIMATE_HDR_JPEG.rawValue : SONY2FUJI_ESTIMATE_SDR_JPEG.rawValue)

        var result = sony2fuji_jpeg_size_estimate_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)

        #if canImport(IOSurface)
        if let previewSurface,
           let nativeFormat = nativePixelFormat(for: previewSurface.pixelFormat),
           previewSurface.width > 0,
           previewSurface.height > 0 {
            let ioSurface = unsafeBitCast(previewSurface.surface, to: IOSurfaceRef.self)
            if IOSurfaceLock(ioSurface, .readOnly, nil) == 0 {
                defer { IOSurfaceUnlock(ioSurface, .readOnly, nil) }
                let base = IOSurfaceGetBaseAddress(ioSurface)
                let stride = IOSurfaceGetBytesPerRow(ioSurface)
                let allocSize = IOSurfaceGetAllocSize(ioSurface)
                if stride >= previewSurface.width * bytesPerPixel(nativeFormat),
                   allocSize >= stride * previewSurface.height {
                    var buffer = sony2fuji_buffer(
                        data: base,
                        size_bytes: allocSize,
                        width: UInt32(previewSurface.width),
                        height: UInt32(previewSurface.height),
                        stride_bytes: UInt32(stride),
                        pixel_format: nativeFormat
                    )
                    if sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK {
                        return makeEstimate(result)
                    }
                }
            }
        }
        #endif

        if let previewImage, let sampleResult = estimateFromCGImage(previewImage, config: &config) {
            return sampleResult
        }

        guard sony2fuji_estimate_jpeg_file_size(nil, &config, &result) == SONY2FUJI_STATUS_OK else {
            return nil
        }
        return makeEstimate(result)
    }

    private static func nativePixelFormat(for rawValue: UInt32) -> sony2fuji_pixel_format? {
        switch rawValue {
        case UInt32(SONY2FUJI_PIXEL_RGB8.rawValue): return SONY2FUJI_PIXEL_RGB8
        case UInt32(SONY2FUJI_PIXEL_RGBA8.rawValue): return SONY2FUJI_PIXEL_RGBA8
        case UInt32(SONY2FUJI_PIXEL_BGRA8.rawValue): return SONY2FUJI_PIXEL_BGRA8
        default: return nil
        }
    }

    private static func bytesPerPixel(_ format: sony2fuji_pixel_format) -> Int {
        format == SONY2FUJI_PIXEL_RGB8 ? 3 : 4
    }

    private static func estimateFromCGImage(
        _ image: CGImage,
        config: inout sony2fuji_jpeg_size_estimate_config_v1
    ) -> JpegSizeEstimate? {
        let width = image.width
        let height = image.height
        guard width > 0, height > 0 else { return nil }
        if image.bitsPerComponent == 8,
           let rawFormat = cgImagePixelFormat(image),
           let data = image.dataProvider?.data {
            let length = CFDataGetLength(data)
            let stride = image.bytesPerRow
            if stride >= width * bytesPerPixel(rawFormat),
               length >= stride * height,
               let ptr = CFDataGetBytePtr(data) {
                var buffer = sony2fuji_buffer(
                    data: UnsafeMutableRawPointer(mutating: ptr),
                    size_bytes: length,
                    width: UInt32(width),
                    height: UInt32(height),
                    stride_bytes: UInt32(stride),
                    pixel_format: rawFormat
                )
                var result = sony2fuji_jpeg_size_estimate_result_v1()
                result.version = 1
                result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)
                if sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK {
                    return makeEstimate(result)
                }
            }
        }

        let maxDim = max(width, height)
        let scale = maxDim > 512 ? 512.0 / Double(maxDim) : 1.0
        let sampleWidth = max(1, Int((Double(width) * scale).rounded()))
        let sampleHeight = max(1, Int((Double(height) * scale).rounded()))
        let sampleStride = sampleWidth * 4
        var bytes = [UInt8](repeating: 0, count: sampleStride * sampleHeight)
        let colorSpace = image.colorSpace ?? CGColorSpaceCreateDeviceRGB()
        let bitmapInfo = CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.premultipliedLast.rawValue
        guard let ctx = CGContext(
            data: &bytes,
            width: sampleWidth,
            height: sampleHeight,
            bitsPerComponent: 8,
            bytesPerRow: sampleStride,
            space: colorSpace,
            bitmapInfo: bitmapInfo
        ) else {
            return nil
        }
        ctx.interpolationQuality = .none
        ctx.draw(image, in: CGRect(x: 0, y: 0, width: sampleWidth, height: sampleHeight))
        var result = sony2fuji_jpeg_size_estimate_result_v1()
        result.version = 1
        result.struct_size = UInt32(MemoryLayout<sony2fuji_jpeg_size_estimate_result_v1>.size)
        let ok = bytes.withUnsafeMutableBytes { raw -> Bool in
            var buffer = sony2fuji_buffer(
                data: raw.baseAddress,
                size_bytes: raw.count,
                width: UInt32(sampleWidth),
                height: UInt32(sampleHeight),
                stride_bytes: UInt32(sampleStride),
                pixel_format: SONY2FUJI_PIXEL_RGBA8
            )
            return sony2fuji_estimate_jpeg_file_size(&buffer, &config, &result) == SONY2FUJI_STATUS_OK
        }
        return ok ? makeEstimate(result) : nil
    }

    private static func cgImagePixelFormat(_ image: CGImage) -> sony2fuji_pixel_format? {
        let info = image.bitmapInfo
        let byteOrder = info.intersection(.byteOrderMask)
        let alpha = image.alphaInfo
        if image.bitsPerPixel == 24 {
            if byteOrder == .byteOrderDefault || byteOrder == .byteOrder32Big {
                return SONY2FUJI_PIXEL_RGB8
            }
            return nil
        }
        guard image.bitsPerPixel == 32 else { return nil }
        if byteOrder == .byteOrder32Little {
            if alpha == .first || alpha == .premultipliedFirst || alpha == .noneSkipFirst {
                return SONY2FUJI_PIXEL_BGRA8
            }
            return nil
        }
        if byteOrder == .byteOrderDefault || byteOrder == .byteOrder32Big {
            if alpha == .last || alpha == .premultipliedLast || alpha == .noneSkipLast {
                return SONY2FUJI_PIXEL_RGBA8
            }
        }
        return nil
    }

    private static func makeEstimate(_ result: sony2fuji_jpeg_size_estimate_result_v1) -> JpegSizeEstimate {
        JpegSizeEstimate(
            outputWidth: Int(result.output_width),
            outputHeight: Int(result.output_height),
            estimatedBytes: result.estimated_bytes,
            minBytes: result.min_bytes,
            maxBytes: result.max_bytes,
            usedImageSample: result.used_image_sample != 0
        )
    }

    static func probeNativeSize(url: URL, geometry: GeometrySettings, processing: sony2fuji_processing_version) -> (width: Int, height: Int)? {
        if let source = CGImageSourceCreateWithURL(url as CFURL, [kCGImageSourceShouldCache: false] as CFDictionary),
           let props = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any],
           let rawW = (props[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue,
           let rawH = (props[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue,
           rawW > 0, rawH > 0 {
            let orientation = (props[kCGImagePropertyOrientation] as? NSNumber)?.intValue ?? 1
            let oriented = (5...8).contains(orientation)
                ? CGSize(width: rawH, height: rawW)
                : CGSize(width: rawW, height: rawH)
            if let native = try? hdrNativeGeometrySize(oriented, geometry: geometry),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
            return (Int(oriented.width), Int(oriented.height))
        }
        if let info = try? HDRSourceInfo.probe(url) ?? HDRSourceInfo.probeRAW(url, processing: processing),
           info.native.width > 0, info.native.height > 0 {
            let oriented = CGSize(width: Int(info.native.width), height: Int(info.native.height))
            if let native = try? hdrNativeGeometrySize(oriented, geometry: geometry),
               native.width > 0, native.height > 0 {
                return (Int(native.width), Int(native.height))
            }
            return (Int(info.native.width), Int(info.native.height))
        }
        return nil
    }
}
