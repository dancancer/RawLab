// Writes the chart-*.heic fixtures: swift generate-charts.swift <output folder>
// SDR base: eight flat linear-sRGB patches in a Display P3 file. HDR rendition: each patch times 1..4 from left to right.
import CoreImage
import Foundation
import ImageIO
import UniformTypeIdentifiers

let width = 128, height = 64, patch = 32, headroom: Float = 4
let patches: [[Float]] = [
    [0.05, 0.05, 0.05], [0.18, 0.18, 0.18], [0.6, 0.6, 0.6], [0.95, 0.95, 0.95],
    [0.6, 0.05, 0.05], [0.05, 0.5, 0.05], [0.05, 0.08, 0.6], [0.7, 0.5, 0.1],
]
let output = URL(fileURLWithPath: CommandLine.arguments[1])
let context = CIContext(options: [.useSoftwareRenderer: true])
let displayP3 = CGColorSpace(name: CGColorSpace.displayP3)!
let options: [CIImageRepresentationOption: Any] =
    [CIImageRepresentationOption(rawValue: kCGImageDestinationLossyCompressionQuality as String): 0.95]

func gain(_ x: Int) -> Float { 1 + (headroom - 1) * Float(x % patch) / Float(patch - 1) }

func image(_ scale: (Int) -> Float) -> CIImage {
    var pixels = [Float](repeating: 1, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            for channel in 0..<3 {
                pixels[(y * width + x) * 4 + channel] = patches[y / patch * 4 + x / patch][channel] * scale(x)
            }
        }
    }
    return CIImage(bitmapData: pixels.withUnsafeBufferPointer { Data(buffer: $0) }, bytesPerRow: width * 16,
                   size: CGSize(width: width, height: height), format: .RGBAf,
                   colorSpace: CGColorSpace(name: CGColorSpace.extendedLinearSRGB)!)
}

let sdr = image { _ in 1 }
let hdr = image(gain).settingContentHeadroom(headroom)
for (name, space) in [("chart-pq.heic", CGColorSpace.itur_2100_PQ), ("chart-hlg.heic", CGColorSpace.itur_2100_HLG)] {
    try context.writeHEIF10Representation(of: hdr, to: output.appendingPathComponent(name),
                                          colorSpace: CGColorSpace(name: space)!, options: options)
}
try context.writeHEIFRepresentation(of: sdr, to: output.appendingPathComponent("chart-iso-gainmap.heic"), format: .RGBX8,
                                    colorSpace: displayP3, options: options.merging([.hdrImage: hdr]) { $1 })

// iPhone layout: an auxiliary gray image with the headroom in Apple's XMP namespace.
let map = (0..<height / 2 * width / 2).map { UInt8((log2(gain($0 % (width / 2) * 2)) / log2(headroom) * 255).rounded()) }
let metadata = CGImageMetadataCreateMutable()
let namespace = "http://ns.apple.com/HDRGainMap/1.0/" as CFString
CGImageMetadataRegisterNamespaceForPrefix(metadata, namespace, "HDRGainMap" as CFString, nil)
for (key, value) in [("HDRGainMapVersion", "131072"), ("HDRGainMapHeadroom", "\(headroom)")] {
    let tag = CGImageMetadataTagCreate(namespace, "HDRGainMap" as CFString, key as CFString, .string, value as CFString)!
    CGImageMetadataSetTagWithPath(metadata, nil, "HDRGainMap:\(key)" as CFString, tag)
}
let auxiliary: [CFString: Any] = [
    kCGImageAuxiliaryDataInfoData: Data(map),
    kCGImageAuxiliaryDataInfoDataDescription: [
        kCGImagePropertyPixelFormat: 0x4C30_3038, kCGImagePropertyWidth: width / 2,
        kCGImagePropertyHeight: height / 2, kCGImagePropertyBytesPerRow: width / 2,
    ] as [CFString: Any],
    kCGImageAuxiliaryDataInfoMetadata: metadata,
]
let destination = CGImageDestinationCreateWithURL(output.appendingPathComponent("chart-apple-gainmap.heic") as CFURL,
                                                  UTType.heic.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(destination, context.createCGImage(sdr, from: sdr.extent, format: .RGBX8, colorSpace: displayP3)!,
                           [kCGImageDestinationLossyCompressionQuality: 0.95] as CFDictionary)
CGImageDestinationAddAuxiliaryDataInfo(destination, kCGImageAuxiliaryDataTypeHDRGainMap, auxiliary as CFDictionary)
precondition(CGImageDestinationFinalize(destination))
