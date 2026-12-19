import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers
import XCTest
@testable import RawLabKit

final class X3fEmbeddedPreviewTests: XCTestCase {
    private func appendU32LE(_ value: UInt32, to data: inout Data) {
        var le = value.littleEndian
        withUnsafeBytes(of: &le) { data.append(contentsOf: $0) }
    }

    private func makeSolidJpeg(width: Int, height: Int, exifOrientation: Int? = nil) throws -> Data {
        let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
        let ctx = CGContext(
            data: nil,
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: 0,
            space: colorSpace,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        ctx.setFillColor(red: 0.82, green: 0.28, blue: 0.14, alpha: 1.0)
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
        let cg = try XCTUnwrap(ctx.makeImage())
        let out = NSMutableData()
        let dest = try XCTUnwrap(CGImageDestinationCreateWithData(out, UTType.jpeg.identifier as CFString, 1, nil))
        var props: [CFString: Any] = [kCGImageDestinationLossyCompressionQuality: 0.9]
        if let exifOrientation {
            props[kCGImagePropertyOrientation] = exifOrientation
        }
        CGImageDestinationAddImage(dest, cg, props as CFDictionary)
        XCTAssertTrue(CGImageDestinationFinalize(dest))
        return out as Data
    }

    private func makeX3fContainer(
        version: UInt32,
        rotationDegrees: UInt32 = 0,
        sections: [(typeFormat: UInt32, columns: UInt32, rows: UInt32, stride: UInt32, payload: Data)]
    ) -> Data {
        var bytes = Data()
        bytes.append(contentsOf: "FOVb".utf8)
        appendU32LE(version, to: &bytes)
        bytes.append(Data(repeating: 0, count: 16)) // unique_identifier

        if version < (4 << 16) {
            appendU32LE(0, to: &bytes) // mark_bits
            appendU32LE(2640, to: &bytes) // columns
            appendU32LE(1760, to: &bytes) // rows
            appendU32LE(rotationDegrees, to: &bytes)
            if version >= ((2 << 16) + 1) {
                let extCount = version >= (3 << 16) ? 64 : 32
                var wb = Data("Auto".utf8)
                wb.append(Data(repeating: 0, count: 32 - wb.count))
                bytes.append(wb)
                if version >= ((2 << 16) + 3) {
                    var cm = Data("Standard".utf8)
                    cm.append(Data(repeating: 0, count: 32 - cm.count))
                    bytes.append(cm)
                }
                bytes.append(Data(repeating: 0, count: extCount))
                bytes.append(Data(repeating: 0, count: extCount * 4))
            }
        }

        var dirEntries: [(offset: UInt32, size: UInt32)] = []
        for sec in sections {
            let offset = UInt32(bytes.count)
            var secData = Data()
            secData.append(contentsOf: "SECi".utf8)
            appendU32LE(0x0002_0000, to: &secData)
            appendU32LE((sec.typeFormat >> 16) & 0xFFFF, to: &secData)
            appendU32LE(sec.typeFormat & 0xFFFF, to: &secData)
            appendU32LE(sec.columns, to: &secData)
            appendU32LE(sec.rows, to: &secData)
            appendU32LE(sec.stride, to: &secData)
            secData.append(sec.payload)
            dirEntries.append((offset, UInt32(secData.count)))
            bytes.append(secData)
        }

        let directoryOffset = UInt32(bytes.count)
        bytes.append(contentsOf: "SECd".utf8)
        appendU32LE(0x0002_0000, to: &bytes)
        appendU32LE(UInt32(dirEntries.count), to: &bytes)
        for entry in dirEntries {
            appendU32LE(entry.offset, to: &bytes)
            appendU32LE(entry.size, to: &bytes)
            bytes.append(contentsOf: "IMAG".utf8)
        }
        appendU32LE(directoryOffset, to: &bytes)
        return bytes
    }

    func testExtractsRotatedJpegThumbnailFromV23X3f() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("x3f-thumb-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let jpeg = try makeSolidJpeg(width: 320, height: 200)
        let container = makeX3fContainer(
            version: (2 << 16) + 3,
            rotationDegrees: 90,
            sections: [(typeFormat: 0x0002_0012, columns: 320, rows: 200, stride: 0, payload: jpeg)]
        )
        let url = dir.appendingPathComponent("DP2M_0001.X3F")
        try container.write(to: url)

        let thumb = try XCTUnwrap(X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: 180))
        // 320x200 rotated 90° CW -> portrait (width < height), long edge 180
        XCTAssertEqual(max(thumb.width, thumb.height), 180)
        XCTAssertLessThan(thumb.width, thumb.height)
    }

    func testQuattroV40ExifOrientationIsNotDoubleRotated() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("x3f-v40-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        // EXIF orientation 6 on 300x180 -> oriented portrait 180x300
        let jpeg = try makeSolidJpeg(width: 300, height: 180, exifOrientation: 6)
        let container = makeX3fContainer(
            version: 4 << 16,
            sections: [(typeFormat: 0x0002_0012, columns: 300, rows: 180, stride: 0, payload: jpeg)]
        )
        let url = dir.appendingPathComponent("SDQ_0002.x3f")
        try container.write(to: url)

        let thumb = try XCTUnwrap(X3FEmbeddedPreview.createThumbnail(at: url, maxPixelSize: 150))
        XCTAssertEqual(thumb.height, 150)
        XCTAssertEqual(thumb.width, 90)
    }

    func testPlainRgb24ThumbnailFallbackAndMalformedRejection() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("x3f-plain-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let cols = 60, rows = 40
        var rgb = Data(count: cols * rows * 3)
        for i in stride(from: 0, to: rgb.count, by: 3) {
            rgb[i] = 40
            rgb[i + 1] = 160
            rgb[i + 2] = 220
        }
        let container = makeX3fContainer(
            version: (2 << 16) + 2,
            rotationDegrees: 270,
            sections: [(typeFormat: 0x0002_0003, columns: UInt32(cols), rows: UInt32(rows), stride: UInt32(cols * 3), payload: rgb)]
        )
        let validURL = dir.appendingPathComponent("SD14_PLAIN.x3f")
        try container.write(to: validURL)

        let thumb = try XCTUnwrap(X3FEmbeddedPreview.createThumbnail(at: validURL, maxPixelSize: 180))
        XCTAssertEqual(thumb.width, 40)
        XCTAssertEqual(thumb.height, 60)

        let corruptURL = dir.appendingPathComponent("corrupt.x3f")
        try Data("FOVb\0\0".utf8).write(to: corruptURL)
        XCTAssertNil(X3FEmbeddedPreview.createThumbnail(at: corruptURL, maxPixelSize: 180))
    }
}
