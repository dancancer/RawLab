import CoreGraphics
import Foundation
import ImageIO

public enum X3FEmbeddedPreview {
    private static func fourCCLE(_ code: StaticString) -> UInt32 {
        precondition(code.utf8CodeUnitCount == 4, "FourCC must be 4 ASCII bytes")
        return code.withUTF8Buffer { bytes in
            UInt32(bytes[0]) |
            (UInt32(bytes[1]) << 8) |
            (UInt32(bytes[2]) << 16) |
            (UInt32(bytes[3]) << 24)
        }
    }

    private static let fovbMagic: UInt32 = fourCCLE("FOVb")
    private static let secdMagic: UInt32 = fourCCLE("SECd")
    private static let seciMagic: UInt32 = fourCCLE("SECi")
    private static let version21: UInt32 = (2 << 16) + 1
    private static let version23: UInt32 = (2 << 16) + 3
    private static let version30: UInt32 = 3 << 16
    private static let version40: UInt32 = 4 << 16
    private static let thumbPlainTypeFormat: UInt32 = 0x0002_0003
    private static let thumbJpegTypeFormat: UInt32 = 0x0002_0012
    private static let maxSectionPayloadBytes = 32 * 1024 * 1024
    private static let maxThumbPixels: UInt64 = 64_000_000

    private struct Candidate {
        let typeFormat: UInt32
        let columns: Int
        let rows: Int
        let rowStride: Int
        let payloadOffset: UInt64
        let payloadSize: Int
        var longEdge: Int { max(columns, rows) }
    }

    public static func isLikelyX3F(_ url: URL) -> Bool {
        if url.pathExtension.lowercased() == "x3f" {
            return true
        }
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? handle.close() }
        guard let prefix = try? handle.read(upToCount: 4), prefix.count == 4 else { return false }
        return readU32LE(prefix, at: 0) == fovbMagic
    }

    public static func createThumbnail(at url: URL, maxPixelSize: Int) -> CGImage? {
        guard maxPixelSize > 0,
              let handle = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? handle.close() }

        guard let fileSize = try? handle.seekToEnd(), fileSize >= 44 else { return nil }
        guard (try? handle.seek(toOffset: 0)) != nil,
              let headerData = try? handle.read(upToCount: Int(min(fileSize, 640))),
              headerData.count >= 24,
              readU32LE(headerData, at: 0) == fovbMagic else {
            return nil
        }

        let version = readU32LE(headerData, at: 4)
        let headerEnd: UInt64
        let rotationDegrees: Int
        if version < version40 {
            guard headerData.count >= 40 else { return nil }
            let rawRotation = Int(readU32LE(headerData, at: 36))
            guard rawRotation == 0 || rawRotation == 90 || rawRotation == 180 || rawRotation == 270 else {
                return nil
            }
            rotationDegrees = rawRotation
            var end: UInt64 = 40
            if version >= version21 {
                let extCount: UInt64 = version >= version30 ? 64 : 32
                end += 32
                if version >= version23 {
                    end += 32
                }
                end += extCount + extCount * 4
            }
            headerEnd = end
        } else {
            headerEnd = 24
            rotationDegrees = 0
        }

        guard fileSize >= headerEnd + 16,
              (try? handle.seek(toOffset: fileSize - 4)) != nil,
              let tail = try? handle.read(upToCount: 4),
              tail.count == 4 else {
            return nil
        }

        let directoryOffset = UInt64(readU32LE(tail, at: 0))
        guard directoryOffset >= headerEnd,
              directoryOffset + 12 <= fileSize - 4,
              (try? handle.seek(toOffset: directoryOffset)) != nil,
              let dirHeader = try? handle.read(upToCount: 12),
              dirHeader.count == 12,
              readU32LE(dirHeader, at: 0) == secdMagic else {
            return nil
        }

        let entryCount = Int(readU32LE(dirHeader, at: 8))
        guard entryCount > 0, entryCount <= 4096 else { return nil }
        let entriesByteCount = entryCount * 12
        guard directoryOffset + 12 + UInt64(entriesByteCount) <= fileSize - 4,
              let entriesData = try? handle.read(upToCount: entriesByteCount),
              entriesData.count == entriesByteCount else {
            return nil
        }

        var jpegCandidates: [Candidate] = []
        var plainCandidates: [Candidate] = []

        for idx in 0..<entryCount {
            let base = idx * 12
            let secOffset = UInt64(readU32LE(entriesData, at: base))
            let secSize = UInt64(readU32LE(entriesData, at: base + 4))
            guard secSize >= 28,
                  secOffset >= headerEnd,
                  secOffset + secSize <= directoryOffset else {
                continue
            }
            let payloadSize = secSize - 28
            guard payloadSize > 0, payloadSize <= UInt64(maxSectionPayloadBytes),
                  (try? handle.seek(toOffset: secOffset)) != nil,
                  let secHeader = try? handle.read(upToCount: 28),
                  secHeader.count == 28,
                  readU32LE(secHeader, at: 0) == seciMagic else {
                continue
            }
            let imgType = readU32LE(secHeader, at: 8)
            let imgFormat = readU32LE(secHeader, at: 12)
            guard imgType <= 0xFFFF, imgFormat <= 0xFFFF else { continue }
            let typeFormat = (imgType << 16) | imgFormat
            guard typeFormat == thumbJpegTypeFormat || typeFormat == thumbPlainTypeFormat else {
                continue
            }
            let columns = Int(readU32LE(secHeader, at: 16))
            let rows = Int(readU32LE(secHeader, at: 20))
            let rowStride = Int(readU32LE(secHeader, at: 24))
            guard columns > 0, rows > 0,
                  UInt64(columns) * UInt64(rows) <= maxThumbPixels else {
                continue
            }
            let candidate = Candidate(
                typeFormat: typeFormat,
                columns: columns,
                rows: rows,
                rowStride: rowStride,
                payloadOffset: secOffset + 28,
                payloadSize: Int(payloadSize)
            )
            if typeFormat == thumbJpegTypeFormat {
                jpegCandidates.append(candidate)
            } else {
                plainCandidates.append(candidate)
            }
        }

        let orderedJpeg = prioritizedCandidates(jpegCandidates, targetMaxPixelSize: maxPixelSize)
        for candidate in orderedJpeg {
            guard (try? handle.seek(toOffset: candidate.payloadOffset)) != nil,
                  let payload = try? handle.read(upToCount: candidate.payloadSize),
                  payload.count == candidate.payloadSize else {
                continue
            }
            if let decoded = decodeJpegCandidate(payload, maxPixelSize: maxPixelSize, headerRotationDegrees: rotationDegrees) {
                return decoded
            }
        }

        let orderedPlain = prioritizedCandidates(plainCandidates, targetMaxPixelSize: maxPixelSize)
        for candidate in orderedPlain {
            guard (try? handle.seek(toOffset: candidate.payloadOffset)) != nil,
                  let payload = try? handle.read(upToCount: candidate.payloadSize),
                  payload.count == candidate.payloadSize else {
                continue
            }
            if let decoded = decodePlainRgb24Candidate(
                payload,
                columns: candidate.columns,
                rows: candidate.rows,
                rowStride: candidate.rowStride,
                maxPixelSize: maxPixelSize,
                rotationDegrees: rotationDegrees
            ) {
                return decoded
            }
        }

        return nil
    }

    private static func prioritizedCandidates(_ candidates: [Candidate], targetMaxPixelSize: Int) -> [Candidate] {
        let largeEnough = candidates
            .filter { $0.longEdge >= targetMaxPixelSize }
            .sorted { $0.longEdge < $1.longEdge }
        let smaller = candidates
            .filter { $0.longEdge < targetMaxPixelSize }
            .sorted { $0.longEdge > $1.longEdge }
        return largeEnough + smaller
    }

    private static func decodeJpegCandidate(_ data: Data, maxPixelSize: Int, headerRotationDegrees: Int) -> CGImage? {
        let sourceOptions: [CFString: Any] = [kCGImageSourceShouldCache: false]
        guard let source = CGImageSourceCreateWithData(data as CFData, sourceOptions as CFDictionary) else {
            return nil
        }
        let props = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [CFString: Any]
        let exifOrientation = (props?[kCGImagePropertyOrientation] as? NSNumber)?.intValue
        let hasEmbeddedOrientation = exifOrientation != nil && exifOrientation != 1

        let thumbOptions: [CFString: Any] = [
            kCGImageSourceCreateThumbnailFromImageAlways: true,
            kCGImageSourceCreateThumbnailWithTransform: true,
            kCGImageSourceThumbnailMaxPixelSize: maxPixelSize,
            kCGImageSourceShouldCache: false
        ]
        guard let cgImage = CGImageSourceCreateThumbnailAtIndex(source, 0, thumbOptions as CFDictionary) else {
            return nil
        }
        if !hasEmbeddedOrientation && headerRotationDegrees != 0 {
            return transformCGImage(cgImage, maxPixelSize: maxPixelSize, rotationDegrees: headerRotationDegrees)
        }
        return cgImage
    }

    private static func decodePlainRgb24Candidate(
        _ data: Data,
        columns: Int,
        rows: Int,
        rowStride: Int,
        maxPixelSize: Int,
        rotationDegrees: Int
    ) -> CGImage? {
        let minStride = columns * 3
        let stride = rowStride >= minStride ? rowStride : minStride
        guard rows > 0, stride > 0 else { return nil }
        let requiredBytes = (rows - 1) * stride + minStride
        guard data.count >= requiredBytes,
              let colorSpace = CGColorSpace(name: CGColorSpace.sRGB),
              let provider = CGDataProvider(data: data as CFData),
              let rawImage = CGImage(
                width: columns,
                height: rows,
                bitsPerComponent: 8,
                bitsPerPixel: 24,
                bytesPerRow: stride,
                space: colorSpace,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                provider: provider,
                decode: nil,
                shouldInterpolate: true,
                intent: .defaultIntent
              ) else {
            return nil
        }
        return transformCGImage(rawImage, maxPixelSize: maxPixelSize, rotationDegrees: rotationDegrees)
    }

    private static func transformCGImage(_ image: CGImage, maxPixelSize: Int, rotationDegrees: Int) -> CGImage? {
        let srcW = image.width
        let srcH = image.height
        guard srcW > 0, srcH > 0 else { return nil }
        let normRot = ((rotationDegrees % 360) + 360) % 360
        let srcLong = max(srcW, srcH)
        if normRot == 0 && srcLong <= maxPixelSize {
            return image
        }
        let scale = min(1.0, Double(maxPixelSize) / Double(srcLong))
        let scaledW = max(1, Int((Double(srcW) * scale).rounded()))
        let scaledH = max(1, Int((Double(srcH) * scale).rounded()))
        let swapped = normRot == 90 || normRot == 270
        let outW = swapped ? scaledH : scaledW
        let outH = swapped ? scaledW : scaledH

        guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB),
              let ctx = CGContext(
                data: nil,
                width: outW,
                height: outH,
                bitsPerComponent: 8,
                bytesPerRow: 0,
                space: colorSpace,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
              ) else {
            return nil
        }
        ctx.interpolationQuality = .high
        switch normRot {
        case 90:
            ctx.translateBy(x: 0, y: CGFloat(outH))
            ctx.rotate(by: -.pi / 2)
        case 180:
            ctx.translateBy(x: CGFloat(outW), y: CGFloat(outH))
            ctx.rotate(by: .pi)
        case 270:
            ctx.translateBy(x: CGFloat(outW), y: 0)
            ctx.rotate(by: .pi / 2)
        default:
            break
        }
        ctx.draw(image, in: CGRect(x: 0, y: 0, width: scaledW, height: scaledH))
        return ctx.makeImage()
    }

    private static func readU32LE(_ data: Data, at offset: Int) -> UInt32 {
        let b0 = UInt32(data[data.startIndex + offset])
        let b1 = UInt32(data[data.startIndex + offset + 1]) << 8
        let b2 = UInt32(data[data.startIndex + offset + 2]) << 16
        let b3 = UInt32(data[data.startIndex + offset + 3]) << 24
        return b0 | b1 | b2 | b3
    }
}
