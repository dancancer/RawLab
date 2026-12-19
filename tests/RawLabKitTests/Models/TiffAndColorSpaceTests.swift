import Foundation
import ImageIO
import UniformTypeIdentifiers
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class TiffAndColorSpaceTests: XCTestCase {
    private static let tiffCompressionTag: UInt16 = 0x000C
    private static let exportColorSpaceTag: UInt16 = 0x000D
    private static let schemaVersionTag: UInt16 = 0x0001

    private func decodeRecords(_ frame: Data) -> [(tag: UInt16, value: UInt32?)] {
        func u16(_ o: Int) -> UInt16 { UInt16(frame[o]) | (UInt16(frame[o + 1]) << 8) }
        func u32(_ o: Int) -> UInt32 { (0..<4).reduce(UInt32(0)) { $0 | (UInt32(frame[o + $1]) << (8 * UInt32($1))) } }
        let count = Int(u32(8))
        var offset = 16
        var out: [(UInt16, UInt32?)] = []
        for _ in 0..<count {
            let tag = u16(offset)
            let type = frame[offset + 2]
            let length = Int(u32(offset + 4))
            out.append((tag, type == 1 && length == 4 ? u32(offset + 8) : nil))
            offset += 8 + length
        }
        return out
    }

    private func u32Value(_ frame: Data, _ tag: UInt16) -> UInt32? {
        decodeRecords(frame).first { $0.tag == tag }?.value
    }

    func testExportTypesForTiffAndWideGamut() {
        XCTAssertEqual(ExportFormat.tiff.rawValue, "tiff")
        XCTAssertEqual(ExportFormat.tiff.suffix, "tif")
        XCTAssertEqual(ExportFormat.tiff.contentType, .tiff)
        XCTAssertTrue(ExportFormat.tiff.publishesToPhotos)
        XCTAssertFalse(ExportFormat.tiff.requiresHDR)
        XCTAssertTrue(ExportFormat.tiff.supportsTIFFCompression)
        XCTAssertTrue(ExportFormat.tiff.supportsExportColorSpace)
        XCTAssertEqual(ExportFormat.forOutput(URL(fileURLWithPath: "/tmp/a.tif")), .tiff)
        XCTAssertEqual(ExportFormat.forOutput(URL(fileURLWithPath: "/tmp/a.TIFF")), .tiff)

        XCTAssertEqual(TiffCompression.deflate.rawValue, "deflate")
        XCTAssertEqual(TiffCompression.lzw.rawValue, "lzw")
        XCTAssertEqual(TiffCompression.deflate.coreCode, 0)
        XCTAssertEqual(TiffCompression.lzw.coreCode, 1)
        XCTAssertEqual(TiffCompression(coreCode: 0), .deflate)
        XCTAssertEqual(TiffCompression(coreCode: 1), .lzw)
        XCTAssertEqual(TiffCompression.deflate.title, L10n.text("默认"))
        XCTAssertEqual(TiffCompression.lzw.title, L10n.text("旧版"))

        let resourceRoot = RawLabKitTestSupport.repoRoot.appendingPathComponent("RawLabMac/Resources")
        let expectedLabels: [(String, String, String)] = [
            ("zh-Hans", "默认", "旧版"),
            ("en", "Default", "Legacy"),
            ("de", "Standard", "Legacy"),
            ("fr", "Par défaut", "Ancien"),
            ("ja", "デフォルト", "旧版"),
            ("es", "Predeterminado", "Heredado"),
        ]
        for (lang, expectedDeflate, expectedLzw) in expectedLabels {
            let stringsURL = resourceRoot.appendingPathComponent("\(lang).lproj/Localizable.strings")
            let dict = NSDictionary(contentsOf: stringsURL) as? [String: String]
            XCTAssertEqual(dict?["默认"], expectedDeflate, "\(lang) deflate display label")
            XCTAssertEqual(dict?["旧版"], expectedLzw, "\(lang) lzw display label")
        }

        XCTAssertEqual(ExportColorSpace.sRGB.coreCode, 0)
        XCTAssertEqual(ExportColorSpace.displayP3.coreCode, 1)
        XCTAssertEqual(ExportColorSpace.adobeRGB.coreCode, 2)
        XCTAssertEqual(ExportColorSpace.proPhotoRGB.coreCode, 3)
        XCTAssertEqual(ExportColorSpace.sRGB.exifColorSpaceTag, 1)
        XCTAssertEqual(ExportColorSpace.displayP3.exifColorSpaceTag, 65535)
        XCTAssertEqual(ExportColorSpace.adobeRGB.exifColorSpaceTag, 65535)
        XCTAssertEqual(ExportColorSpace.proPhotoRGB.exifColorSpaceTag, 65535)

        XCTAssertEqual(ExportColorSpace.available(isHDR: false), ExportColorSpace.allCases)
        XCTAssertEqual(ExportColorSpace.available(isHDR: true), [.sRGB])
        XCTAssertEqual(ExportColorSpace.available(isHDR: false, format: .renderedDNG), [.sRGB])
        XCTAssertEqual(ExportColorSpace.available(isHDR: false, format: .hdrJPEG), [.sRGB])
        XCTAssertEqual(ExportColorSpace.available(isHDR: false, format: .tiff), ExportColorSpace.allCases)
    }

    func testCanonicalEditRecipeSchema24ForTiffAndColorSpace() throws {
        var settings = Adjustments()
        settings.processing = .v4
        settings.exposure = 0.25

        let defaultJSON = try settings.sdrSessionStateJSON()
        let defaultRoot = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(defaultJSON.utf8)) as? [String: Any])
        XCTAssertLessThan(defaultRoot["schema_version"] as? Int ?? 0, 24)
        XCTAssertNil(defaultRoot["output"])

        let tiffJSON = try settings.sdrSessionStateJSON(
            outputFormat: .tiff,
            tiffCompression: .lzw,
            exportColorSpace: .displayP3
        )
        let tiffRoot = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(tiffJSON.utf8)) as? [String: Any])
        XCTAssertEqual(tiffRoot["schema_version"] as? Int, 24)
        let output = try XCTUnwrap(tiffRoot["output"] as? [String: Any])
        XCTAssertEqual(output["format"] as? String, "tiff")
        XCTAssertEqual(output["tiff_compression"] as? String, "lzw")
        XCTAssertEqual(output["color_space"] as? String, "display_p3")

        let jpegP3JSON = try settings.sdrSessionStateJSON(
            outputFormat: .jpeg,
            tiffCompression: .deflate,
            exportColorSpace: .proPhotoRGB
        )
        let jpegRoot = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(jpegP3JSON.utf8)) as? [String: Any])
        XCTAssertEqual(jpegRoot["schema_version"] as? Int, 24)
        let jpegOutput = try XCTUnwrap(jpegRoot["output"] as? [String: Any])
        XCTAssertEqual(jpegOutput["format"] as? String, "jpeg")
        XCTAssertNil(jpegOutput["tiff_compression"])
        XCTAssertEqual(jpegOutput["color_space"] as? String, "prophoto_rgb")
    }

    func testRFB1ParamEncoderTiffCompressionAndColorSpaceTags() throws {
        var settings = Adjustments()
        settings.processing = .v4

        let baseline = try RFB1Snapshot.sdr(settings)
        let baselineFrame = RFB1ParamEncoder.encodeFullSnapshot(baseline)
        XCTAssertNil(u32Value(baselineFrame, Self.tiffCompressionTag))
        XCTAssertNil(u32Value(baselineFrame, Self.exportColorSpaceTag))

        let tiffSnap = try RFB1Snapshot.sdr(
            settings,
            outputFormat: .tiff,
            tiffCompression: .lzw,
            exportColorSpace: .adobeRGB
        )
        XCTAssertEqual(tiffSnap.schemaVersion, 24)
        let tiffFrame = RFB1ParamEncoder.encodeFullSnapshot(tiffSnap)
        XCTAssertEqual(u32Value(tiffFrame, Self.schemaVersionTag), 24)
        XCTAssertEqual(u32Value(tiffFrame, Self.tiffCompressionTag), 1)
        XCTAssertEqual(u32Value(tiffFrame, Self.exportColorSpaceTag), 2)

        let patchBack = try XCTUnwrap(RFB1ParamEncoder.encodePatch(from: tiffSnap, to: baseline))
        XCTAssertEqual(u32Value(patchBack, Self.tiffCompressionTag), 0)
        XCTAssertEqual(u32Value(patchBack, Self.exportColorSpaceTag), 0)
    }

    func testExportMetadataSkipsTiffAndRespectsWideGamutColorSpace() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-meta-v24-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let p3Space = try XCTUnwrap(CGColorSpace(name: CGColorSpace.displayP3))
        let bytes = Data(repeating: 180, count: 16)
        let p3Image = try XCTUnwrap(CGImage(
            width: 2, height: 2, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 8,
            space: p3Space, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
            provider: CGDataProvider(data: bytes as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent
        ))

        let sourceURL = dir.appendingPathComponent("src.jpg")
        let dest = try XCTUnwrap(CGImageDestinationCreateWithURL(sourceURL as CFURL, "public.jpeg" as CFString, 1, nil))
        CGImageDestinationAddImage(dest, p3Image, [
            kCGImagePropertyExifDictionary: [kCGImagePropertyExifDateTimeOriginal: "2024:06:01 12:00:00"]
        ] as CFDictionary)
        XCTAssertTrue(CGImageDestinationFinalize(dest))

        let p3Props = try ExportMetadata.properties(from: sourceURL, width: 2, height: 2, orientation: .up, exportColorSpace: .displayP3)
        let exif = try XCTUnwrap(p3Props[kCGImagePropertyExifDictionary] as? [CFString: Any])
        XCTAssertEqual(exif[kCGImagePropertyExifColorSpace] as? Int, 65535)

        let renderedJPG = dir.appendingPathComponent("out.jpg")
        let destOut = try XCTUnwrap(CGImageDestinationCreateWithURL(renderedJPG as CFURL, "public.jpeg" as CFString, 1, nil))
        CGImageDestinationAddImage(destOut, p3Image, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destOut))

        try ExportMetadata.preserve(from: sourceURL, in: renderedJPG, exportColorSpace: .displayP3)
        let imgSrc = try XCTUnwrap(CGImageSourceCreateWithURL(renderedJPG as CFURL, nil))
        let outProps = try XCTUnwrap(CGImageSourceCopyPropertiesAtIndex(imgSrc, 0, nil) as? [CFString: Any])
        let outExif = try XCTUnwrap(outProps[kCGImagePropertyExifDictionary] as? [CFString: Any])
        XCTAssertEqual(outExif[kCGImagePropertyExifColorSpace] as? Int, 65535)
        XCTAssertEqual(outProps[kCGImagePropertyProfileName] as? String, "Display P3")

        // Wide-gamut PNG preserves wide-gamut ICC profile & eXIf capture date without falsely marking ColorSpace=1 (sRGB)
        let renderedPNG = dir.appendingPathComponent("out.png")
        let destPNG = try XCTUnwrap(CGImageDestinationCreateWithURL(renderedPNG as CFURL, "public.png" as CFString, 1, nil))
        CGImageDestinationAddImage(destPNG, p3Image, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destPNG))
        try ExportMetadata.preserve(from: sourceURL, in: renderedPNG, exportColorSpace: .displayP3)
        let pngSrc = try XCTUnwrap(CGImageSourceCreateWithURL(renderedPNG as CFURL, nil))
        let pngProps = try XCTUnwrap(CGImageSourceCopyPropertiesAtIndex(pngSrc, 0, nil) as? [CFString: Any])
        let pngExif = try XCTUnwrap(pngProps[kCGImagePropertyExifDictionary] as? [CFString: Any])
        XCTAssertEqual(pngExif[kCGImagePropertyExifDateTimeOriginal] as? String, "2024:06:01 12:00:00")
        XCTAssertNotEqual(pngExif[kCGImagePropertyExifColorSpace] as? Int, 1)
        XCTAssertEqual(pngProps[kCGImagePropertyProfileName] as? String, "Display P3")

        // TIFF must be skipped without rewriting bytes
        let tiffSentinel = dir.appendingPathComponent("sentinel.tif")
        let sentinelBytes = Data("II*\0rawlab-tiff-untouched".utf8)
        try sentinelBytes.write(to: tiffSentinel)
        try ExportMetadata.preserve(from: sourceURL, in: tiffSentinel, exportColorSpace: .proPhotoRGB)
        XCTAssertEqual(try Data(contentsOf: tiffSentinel), sentinelBytes)
    }

    func testBatchExportSerializationAndValidationForTiffAndColorSpace() throws {
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-batch-v24-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let src = dir.appendingPathComponent("sample.jpg")
        try Data("sample".utf8).write(to: src)

        var job = MacBatchExportJob(source: src, settings: Adjustments(), look: nil, lookName: "Neutral")
        job.outputDirectory = dir
        job.outputFormat = .tiff
        job.tiffCompression = .lzw
        job.exportColorSpace = .proPhotoRGB
        let item = try MacBatchExportItem(url: src)
        job.items = [item]
        job.items[0].selected = true

        let encoded = try JSONEncoder().encode(job)
        let decoded = try JSONDecoder().decode(MacBatchExportJob.self, from: encoded)
        XCTAssertEqual(decoded.format, .tiff)
        XCTAssertEqual(decoded.effectiveTiffCompression, .lzw)
        XCTAssertEqual(decoded.effectiveExportColorSpace, .proPhotoRGB)
        XCTAssertEqual(decoded.suffix, "tif")
        try decoded.validate()

        let snap = try decoded.snapshot(for: decoded.items[0])
        XCTAssertEqual(snap.effectiveTiffCompression, .lzw)
        XCTAssertEqual(snap.effectiveExportColorSpace, .proPhotoRGB)

        // DNG clamps color space to sRGB & TIFF compression to deflate
        var dngJob = job
        dngJob.outputFormat = .renderedDNG
        XCTAssertEqual(dngJob.effectiveExportColorSpace, .sRGB)
        XCTAssertEqual(dngJob.effectiveTiffCompression, .deflate)
    }

    func testJpegQualityNormalizationValidationAndEstimateFormatting() throws {
        XCTAssertEqual(ExportJPEGQuality.defaultQuality, 95)
        XCTAssertEqual(ExportJPEGQuality.presets, [80, 90, 95, 100])
        XCTAssertEqual(ExportJPEGQuality.clamped(0), 1)
        XCTAssertEqual(ExportJPEGQuality.clamped(140), 100)
        XCTAssertTrue(ExportJPEGQuality.isValid(nil))
        XCTAssertTrue(ExportJPEGQuality.isValid(80))
        XCTAssertFalse(ExportJPEGQuality.isValid(0))
        XCTAssertFalse(ExportJPEGQuality.isValid(101))

        XCTAssertTrue(ExportFormat.jpeg.supportsJpegQuality)
        XCTAssertTrue(ExportFormat.hdrJPEG.supportsJpegQuality)
        XCTAssertTrue(ExportFormat.hdrHEIF.supportsJpegQuality)
        XCTAssertFalse(ExportFormat.png.supportsJpegQuality)
        XCTAssertFalse(ExportFormat.tiff.supportsJpegQuality)
        XCTAssertFalse(ExportFormat.renderedDNG.supportsJpegQuality)

        XCTAssertTrue(ExportFormat.jpeg.supportsJpegSizeEstimation)
        XCTAssertTrue(ExportFormat.hdrJPEG.supportsJpegSizeEstimation)
        XCTAssertFalse(ExportFormat.hdrHEIF.supportsJpegSizeEstimation)
        XCTAssertFalse(ExportFormat.png.supportsJpegSizeEstimation)
        XCTAssertFalse(ExportFormat.tiff.supportsJpegSizeEstimation)
        XCTAssertFalse(ExportFormat.renderedDNG.supportsJpegSizeEstimation)

        XCTAssertEqual(JpegSizeEstimateState.formatApproximateBytes(512_000), "约 ~500 KB")
        XCTAssertEqual(JpegSizeEstimateState.formatApproximateBatchBytes(50_960_794), "预估总计 ~48.6 MB")
        XCTAssertEqual(JpegSizeEstimateState.estimating.displayText, "估算中…")
        XCTAssertEqual(JpegSizeEstimateState.unavailable.displayText, "—")

        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-batch-jq-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let src = dir.appendingPathComponent("sample.jpg")
        try Data("sample".utf8).write(to: src)

        var macJob = MacBatchExportJob(source: src, settings: Adjustments(), look: nil, lookName: "Neutral")
        macJob.outputFormat = .jpeg
        macJob.jpegQuality = 88
        macJob.items = [try MacBatchExportItem(url: src)]
        let encoded = try JSONEncoder().encode(macJob)
        let decoded = try JSONDecoder().decode(MacBatchExportJob.self, from: encoded)
        XCTAssertEqual(decoded.effectiveJpegQuality, 88)
        let snap = try decoded.snapshot(for: decoded.items[0])
        XCTAssertEqual(snap.effectiveJpegQuality, 88)

        var pngJob = macJob
        pngJob.outputFormat = .png
        XCTAssertEqual(pngJob.effectiveJpegQuality, 95)

        var invalidJob = macJob
        invalidJob.jpegQuality = 101
        XCTAssertThrowsError(try invalidJob.validate())
    }
}
