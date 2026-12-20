import Foundation
import CoreGraphics
import IOSurface

public protocol HDRDisplayImage: AnyObject {
    var width: Int { get }
    var height: Int { get }
    var statistics: HDRStatistics { get }
    var sdrImage: CGImage { get }
    func rgba16F(_ parameters: HDRDisplayParameters) throws -> Data
}

public protocol HDRLinearDisplayImage: HDRDisplayImage {
    func withLinearPlanes<T>(
        _ body: (_ hdr: UnsafeBufferPointer<Float>, _ hdrStrideFloats: Int,
                 _ sdr: UnsafeBufferPointer<Float>, _ sdrStrideFloats: Int) throws -> T
    ) throws -> T
}

public protocol HDRSurfaceDisplayImage: HDRDisplayImage {
    func renderDisplaySurface(_ parameters: HDRDisplayParameters, toSurface surface: AnyObject) throws -> Bool
}

public final class IOSurfaceFrame: @unchecked Sendable {
    public let surface: AnyObject
    public let width: Int
    public let height: Int
    public let bytesPerRow: Int
    public let pixelFormat: UInt32

    public init(surface: AnyObject, width: Int, height: Int, bytesPerRow: Int, pixelFormat: UInt32) {
        self.surface = surface
        self.width = width
        self.height = height
        self.bytesPerRow = bytesPerRow
        self.pixelFormat = pixelFormat
    }

    public var byteCount: Int { bytesPerRow * height }
}

public enum HDRPreviewMode: String, CaseIterable { case automatic, sdr }
public enum HDRDisplayFailure: Error { case invalidBuffer, nonfinite, unrepresentable }

public struct HDRDisplayParameters: Equatable {
    public var headroom: Double
    public var mode=HDRPreviewMode.automatic
    public var falseColor=false
    public init(headroom: Double, mode: HDRPreviewMode = .automatic, falseColor: Bool = false) {
        self.headroom = headroom
        self.mode = mode
        self.falseColor = falseColor
    }
    public var safeHeadroom: Double { headroom.isFinite ? min(65504,max(1,headroom)) : 1 }
}

public struct HDRStatistics {
    public let bins: [Double]
    public let aboveWhite: Int
    public let headroom: Float
    public let pixels: Int
    public init(bins: [Double], aboveWhite: Int, headroom: Float, pixels: Int) {
        self.bins = bins; self.aboveWhite = aboveWhite; self.headroom = headroom; self.pixels = pixels
    }
    public static let minimumEV = -8.0
    public static let maximumEV = 8.0
    public static func position(headroom: Double) -> Double {
        min(1,max(0,(log2(max(1,headroom))-minimumEV)/(maximumEV-minimumEV)))
    }
}

public struct PhotoDetailTileKey: Hashable, Sendable {
    public let level: Int
    public let col: Int
    public let row: Int

    public init(level: Int, col: Int, row: Int) {
        self.level = level
        self.col = col
        self.row = row
    }
}

public struct PhotoDetailTileSpec: Equatable, Sendable {
    public let key: PhotoDetailTileKey
    public let normalizedRect: CGRect
    public let maxOutputLongEdge: Int

    public init(key: PhotoDetailTileKey, normalizedRect: CGRect, maxOutputLongEdge: Int) {
        self.key = key
        self.normalizedRect = normalizedRect
        self.maxOutputLongEdge = maxOutputLongEdge
    }
}

public struct PhotoDetailBacking {
    public let cgImage: CGImage
    public let beforeCGImage: CGImage?
    public let pixelSize: CGSize
    public let fullNativeSize: CGSize
    public let renderID: UUID

    public init(
        cgImage: CGImage,
        beforeCGImage: CGImage? = nil,
        pixelSize: CGSize,
        fullNativeSize: CGSize,
        renderID: UUID
    ) {
        self.cgImage = cgImage
        self.beforeCGImage = beforeCGImage
        self.pixelSize = pixelSize
        self.fullNativeSize = fullNativeSize
        self.renderID = renderID
    }
}

public struct PhotoDetailRequest: Equatable, Sendable {
    public let visibleRect: CGRect
    public let overscanRect: CGRect
    public let zoomScale: CGFloat
    public let baseScale: CGFloat
    public let maxOutputLongEdge: Int

    public init(visibleRect: CGRect, overscanRect: CGRect, zoomScale: CGFloat, baseScale: CGFloat, maxOutputLongEdge: Int) {
        self.visibleRect = visibleRect
        self.overscanRect = overscanRect
        self.zoomScale = zoomScale
        self.baseScale = baseScale
        self.maxOutputLongEdge = maxOutputLongEdge
    }
}

public struct PhotoDetailOverlay {
    public let cgImage: CGImage?
    public let beforeCGImage: CGImage?
    public let hdr: HDRDisplayImage?
    public let beforeHDR: HDRDisplayImage?
    public let normalizedRect: CGRect
    public let pixelSize: CGSize
    public let fullNativeSize: CGSize
    public let renderID: UUID?
    public let tileKey: PhotoDetailTileKey?

    public init(
        cgImage: CGImage?,
        beforeCGImage: CGImage?,
        hdr: HDRDisplayImage?,
        beforeHDR: HDRDisplayImage?,
        normalizedRect: CGRect,
        pixelSize: CGSize,
        fullNativeSize: CGSize,
        renderID: UUID?,
        tileKey: PhotoDetailTileKey? = nil
    ) {
        self.cgImage = cgImage
        self.beforeCGImage = beforeCGImage
        self.hdr = hdr
        self.beforeHDR = beforeHDR
        self.normalizedRect = normalizedRect
        self.pixelSize = pixelSize
        self.fullNativeSize = fullNativeSize
        self.renderID = renderID
        self.tileKey = tileKey
    }
}

public enum IOSurfaceDisplaySupport {
    public static func fourCC(_ code: StaticString) -> Int32 {
        precondition(code.utf8CodeUnitCount == 4, "FourCC must be 4 ASCII bytes")
        return code.withUTF8Buffer { bytes in
            (Int32(bytes[0]) << 24) |
            (Int32(bytes[1]) << 16) |
            (Int32(bytes[2]) << 8) |
            Int32(bytes[3])
        }
    }

    public static let rgba16FPixelFormatCode: Int32 = fourCC("RGhA")
    public static let rgba8PixelFormatCode: Int32 = fourCC("RGBA")
    public static let bgra8PixelFormatCode: Int32 = fourCC("BGRA")

    public static func makeSurfaceFrame(width: Int, height: Int, pixelFormatCode: Int32 = rgba8PixelFormatCode, corePixelFormat: UInt32 = 1) -> IOSurfaceFrame? {
        guard width > 0, height > 0 else { return nil }
        let rawRow = width * 4
        let bytesPerRow = (rawRow + 63) & ~63
        let allocSize = bytesPerRow * height
        let props: [CFString: Any] = [
            kIOSurfaceWidth: width,
            kIOSurfaceHeight: height,
            kIOSurfaceBytesPerElement: 4,
            kIOSurfaceBytesPerRow: bytesPerRow,
            kIOSurfaceAllocSize: allocSize,
            kIOSurfacePixelFormat: Int(pixelFormatCode)
        ]
        guard let surface = IOSurfaceCreate(props as CFDictionary) else { return nil }
        return IOSurfaceFrame(
            surface: surface as AnyObject,
            width: width,
            height: height,
            bytesPerRow: IOSurfaceGetBytesPerRow(surface),
            pixelFormat: corePixelFormat
        )
    }

    public static func makeCGImage(from frame: IOSurfaceFrame) -> CGImage? {
        let ioSurface = unsafeBitCast(frame.surface, to: IOSurfaceRef.self)
        let width = frame.width
        let height = frame.height
        guard width > 0, height > 0 else { return nil }
        IOSurfaceLock(ioSurface, .readOnly, nil)
        defer { IOSurfaceUnlock(ioSurface, .readOnly, nil) }
        let srcStride = IOSurfaceGetBytesPerRow(ioSurface)
        let base = IOSurfaceGetBaseAddress(ioSurface)
        let dstStride = width * 4
        var data = Data(count: dstStride * height)
        data.withUnsafeMutableBytes { rawDst in
            guard let dst = rawDst.baseAddress else { return }
            let srcBytes = base.assumingMemoryBound(to: UInt8.self)
            let dstBytes = dst.assumingMemoryBound(to: UInt8.self)
            let isBGRA = frame.pixelFormat == 3
            if !isBGRA && srcStride == dstStride {
                memcpy(dstBytes, srcBytes, dstStride * height)
            } else if !isBGRA {
                for row in 0..<height {
                    memcpy(dstBytes + row * dstStride, srcBytes + row * srcStride, dstStride)
                }
            } else {
                for row in 0..<height {
                    let sRow = srcBytes + row * srcStride
                    let dRow = dstBytes + row * dstStride
                    for x in 0..<width {
                        let o = x * 4
                        dRow[o + 0] = sRow[o + 2]
                        dRow[o + 1] = sRow[o + 1]
                        dRow[o + 2] = sRow[o + 0]
                        dRow[o + 3] = sRow[o + 3]
                    }
                }
            }
        }
        guard let provider = CGDataProvider(data: data as CFData),
              let space = CGColorSpace(name: CGColorSpace.sRGB) else { return nil }
        return CGImage(
            width: width,
            height: height,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: dstStride,
            space: space,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: provider,
            decode: nil,
            shouldInterpolate: true,
            intent: .defaultIntent
        )
    }
}
