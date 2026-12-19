import CoreGraphics
import Foundation
import ImageIO
import XCTest
@testable import RawLabKit

final class ExportMetadataPrivacyTests: XCTestCase {
    private var temporaryRoot: URL!

    override func setUpWithError() throws {
        temporaryRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabKitPrivacyTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: temporaryRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let temporaryRoot {
            try? FileManager.default.removeItem(at: temporaryRoot)
        }
    }

    private func makeImage() -> CGImage {
        let data = Data([200, 120, 60, 255, 80, 160, 220, 255, 40, 80, 120, 255, 10, 20, 30, 255])
        return CGImage(
            width: 2,
            height: 2,
            bitsPerComponent: 8,
            bitsPerPixel: 32,
            bytesPerRow: 8,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue),
            provider: CGDataProvider(data: data as CFData)!,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
    }

    private func makeFixtureJPEG(at url: URL) throws {
        let props: [CFString: Any] = [
            kCGImagePropertyOrientation: 1,
            kCGImagePropertyTIFFDictionary: [
                kCGImagePropertyTIFFMake: "Sony",
                kCGImagePropertyTIFFModel: "ILCE-7CR",
            ],
            kCGImagePropertyExifDictionary: [
                kCGImagePropertyExifDateTimeOriginal: "2025:05:01 10:20:30",
                kCGImagePropertyExifLensModel: "FE 35mm F1.4 GM",
                kCGImagePropertyExifBodySerialNumber: "BODY-SN-789",
                kCGImagePropertyExifLensSerialNumber: "LENS-SN-012",
                kCGImagePropertyExifCameraOwnerName: "RawLab Tester",
            ],
            kCGImagePropertyExifAuxDictionary: [
                kCGImagePropertyExifAuxSerialNumber: "AUX-BODY-789",
                kCGImagePropertyExifAuxLensSerialNumber: "AUX-LENS-012",
                kCGImagePropertyExifAuxOwnerName: "Aux Owner",
            ],
            kCGImagePropertyGPSDictionary: [
                kCGImagePropertyGPSLatitude: 35.6812,
                kCGImagePropertyGPSLatitudeRef: "N",
                kCGImagePropertyGPSLongitude: 139.7671,
                kCGImagePropertyGPSLongitudeRef: "E",
            ],
        ]
        let dst = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil)!
        CGImageDestinationAddImage(dst, makeImage(), props as CFDictionary)
        XCTAssertTrue(CGImageDestinationFinalize(dst))
    }

    func testExportMetadataStripsGpsAndSerialsByDefaultAndRetainsIndependently() throws {
        let src = temporaryRoot.appendingPathComponent("src.jpg")
        try makeFixtureJPEG(at: src)

        for (incLoc, incSer) in [(false, false), (true, false), (false, true), (true, true)] {
            let jpegData = try ExportMetadata.jpegData(
                image: makeImage(),
                sourceURL: src,
                orientation: .up,
                quality: 0.92,
                includeLocation: incLoc,
                includeSerialNumbers: incSer
            )
            let imgSrc = CGImageSourceCreateWithData(jpegData as CFData, nil)!
            let props = CGImageSourceCopyPropertiesAtIndex(imgSrc, 0, nil) as! [CFString: Any]
            let exif = props[kCGImagePropertyExifDictionary] as? [CFString: Any] ?? [:]
            let aux = props[kCGImagePropertyExifAuxDictionary] as? [CFString: Any] ?? [:]
            let gps = props[kCGImagePropertyGPSDictionary] as? [CFString: Any]

            XCTAssertEqual(exif[kCGImagePropertyExifDateTimeOriginal] as? String, "2025:05:01 10:20:30")
            XCTAssertEqual(exif[kCGImagePropertyExifLensModel] as? String, "FE 35mm F1.4 GM")

            if incLoc {
                XCTAssertNotNil(gps)
                XCTAssertEqual(gps?[kCGImagePropertyGPSLatitudeRef] as? String, "N")
            } else {
                XCTAssertNil(gps, "GPS dictionary must be stripped when includeLocation is false")
            }

            if incSer {
                XCTAssertEqual(exif[kCGImagePropertyExifBodySerialNumber] as? String, "BODY-SN-789")
                XCTAssertEqual(exif[kCGImagePropertyExifLensSerialNumber] as? String, "LENS-SN-012")
                XCTAssertEqual(exif[kCGImagePropertyExifCameraOwnerName] as? String, "RawLab Tester")
            } else {
                XCTAssertNil(exif[kCGImagePropertyExifBodySerialNumber])
                XCTAssertNil(exif[kCGImagePropertyExifLensSerialNumber])
                XCTAssertNil(exif[kCGImagePropertyExifCameraOwnerName])
                XCTAssertNil(aux[kCGImagePropertyExifAuxSerialNumber])
                XCTAssertNil(aux[kCGImagePropertyExifAuxLensSerialNumber])
                XCTAssertNil(aux[kCGImagePropertyExifAuxOwnerName])
            }
        }
    }

    func testBatchJobsDefaultPrivacyOffRoundTripAndStripOnRenderedDNG() throws {
        let srcURL = temporaryRoot.appendingPathComponent("a.arw")
        try Data("raw".utf8).write(to: srcURL)

        let source = BatchSourceSnapshot(
            identity: PhotoIdentity(resourceIdentifier: "src"),
            sourceFile: .externallyManaged(srcURL),
            displayName: "a.arw",
            sourceKind: .raw,
            settings: RawSettings.default,
            lookName: "Neutral"
        )
        let target = BatchTarget(
            identity: PhotoIdentity(resourceIdentifier: "t-0"),
            sourceURL: srcURL,
            displayName: "a.arw",
            outputName: "a.jpg"
        )
        let defaultJob = BatchExportJob(source: source, targets: [target])
        XCTAssertNil(defaultJob.includeLocation)
        XCTAssertNil(defaultJob.includeSerialNumbers)
        XCTAssertFalse(defaultJob.effectiveIncludeLocation)
        XCTAssertFalse(defaultJob.effectiveIncludeSerialNumbers)
        let defaultData = try JSONEncoder().encode(defaultJob)
        let decodedDefault = try JSONDecoder().decode(BatchExportJob.self, from: defaultData)
        XCTAssertFalse(decodedDefault.effectiveIncludeLocation)
        XCTAssertFalse(decodedDefault.effectiveIncludeSerialNumbers)

        var optInJob = defaultJob
        optInJob.includeLocation = true
        optInJob.includeSerialNumbers = true
        let optInData = try JSONEncoder().encode(optInJob)
        let optInDecoded = try JSONDecoder().decode(BatchExportJob.self, from: optInData)
        XCTAssertEqual(optInDecoded.includeLocation, true)
        XCTAssertEqual(optInDecoded.includeSerialNumbers, true)
        XCTAssertTrue(optInDecoded.effectiveIncludeLocation)
        XCTAssertTrue(optInDecoded.effectiveIncludeSerialNumbers)

        optInJob.outputFormat = .renderedDNG
        XCTAssertFalse(optInJob.effectiveIncludeLocation)
        XCTAssertFalse(optInJob.effectiveIncludeSerialNumbers)

        var macJob = MacBatchExportJob(source: srcURL, settings: Adjustments(), look: nil, lookName: "Neutral")
        XCTAssertNil(macJob.includeLocation)
        XCTAssertNil(macJob.includeSerialNumbers)
        XCTAssertFalse(macJob.effectiveIncludeLocation)
        XCTAssertFalse(macJob.effectiveIncludeSerialNumbers)
        macJob.includeLocation = true
        macJob.includeSerialNumbers = true
        let macData = try JSONEncoder().encode(macJob)
        let macDecoded = try JSONDecoder().decode(MacBatchExportJob.self, from: macData)
        XCTAssertEqual(macDecoded.includeLocation, true)
        XCTAssertEqual(macDecoded.includeSerialNumbers, true)
        XCTAssertTrue(macDecoded.effectiveIncludeLocation)
        XCTAssertTrue(macDecoded.effectiveIncludeSerialNumbers)
        macJob.outputFormat = .renderedDNG
        XCTAssertFalse(macJob.effectiveIncludeLocation)
        XCTAssertFalse(macJob.effectiveIncludeSerialNumbers)
    }
}
