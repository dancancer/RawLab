import RawLabKit
import Foundation
import ImageIO
import UIKit

@main
struct ProcessorExportTests {
    static func main() throws {
        let root = URL(fileURLWithPath: CommandLine.arguments[1])
        let output = URL(fileURLWithPath: CommandLine.arguments[2])
        try checkAtmosphere()
        try checkToneControls()
        try checkColorGrading()
        try checkRasterRelativeWB()
        try checkToneCurve()
        try checkHSLTarget()
        try checkNativeBufferOwnership()
        checkRGBHistogram()
        try checkRasterLensDatabase(root: root, output: output)
        try checkCameraInputProfileExport(root: root, output: output)
        let lensDatabase = root.appendingPathComponent("lutools/third_party/lensfun/version_1")
        let processor = Sony2FujiProcessor(lensDatabaseURL: lensDatabase)
        checkProcessorErrorMapping(processor)
        let cpuProcessor = Sony2FujiProcessor(gpuMode: SONY2FUJI_GPU_OFF, lensDatabaseURL: lensDatabase)
        let forcedProcessor = Sony2FujiProcessor(gpuMode: SONY2FUJI_GPU_FORCE, lensDatabaseURL: lensDatabase)
        var random: UInt32 = 8171
        var noisy = Data(count: 256 * 256 * 4)
        for i in 0..<(256 * 256) {
            for c in 0..<3 {
                random = random &* 1664525 &+ 1013904223
                noisy[i * 4 + c] = UInt8(108 + Int(random >> 24) % 40)
            }
            noisy[i * 4 + 3] = 255
        }
        let noiseBuffer = Sony2FujiProcessor.Buffer(data: noisy, width: 256, height: 256, stride: 1024,
                                                   pixelFormat: SONY2FUJI_PIXEL_RGBA8, semantic: .legacy)
        let limited = try processor.processBuffer(buffer: noiseBuffer, settings: .default,
                                                   previewLongEdge: nil, lutURL: nil,
                                                   exportLongEdge: 64)
        check(limited.width == 64 && limited.height == 64,
              "iOS final buffer export applies the requested long-edge cap")
        let capped = try processor.processBuffer(buffer: noiseBuffer, settings: .default,
                                                  previewLongEdge: nil, lutURL: nil,
                                                  exportLongEdge: 512)
        check(capped.width == noiseBuffer.width && capped.height == noiseBuffer.height,
              "iOS final export never enlarges a small buffer")
        let finalWinsOverPreview = try processor.processBuffer(buffer: noiseBuffer, settings: .default,
                                                                previewLongEdge: 128, lutURL: nil,
                                                                interactive: true, exportLongEdge: 64)
        check(finalWinsOverPreview.width == 64 && finalWinsOverPreview.height == 64,
              "iOS export size stays FINAL and separate from the preview edge")
        let dngURL = output.appendingPathComponent("buffer.dng")
        try processor.exportDNG(buffer: noiseBuffer, settings: .default, lutURL: nil,
                                outputURL: dngURL, exportLongEdge: 64)
        check(FileManager.default.fileExists(atPath: dngURL.path),
              "iOS DNG export writes directly to the requested file")
        check(CGImageSourceCreateWithURL(dngURL as CFURL, nil) != nil,
              "iOS DNG export is a readable TIFF/DNG file")
        let unwritableDNGURL = output.appendingPathComponent("missing-directory/fail.dng")
        do {
            try processor.exportDNG(buffer: noiseBuffer, settings: .default, lutURL: nil,
                                    outputURL: unwritableDNGURL, exportLongEdge: 64)
            check(false, "DNG output failure is surfaced as a storage error")
        } catch let error as Sony2FujiProcessor.ProcessorError {
            if case .outputIO = error {
                check(true, "DNG output failure is surfaced as a storage error")
            } else {
                check(false, "DNG output failure is surfaced as a storage error")
            }
        }
        let missingRawURL = output.appendingPathComponent("missing-source.ARW")
        do {
            try processor.exportDNG(url: missingRawURL, settings: .default, lutURL: nil,
                                    outputURL: output.appendingPathComponent("missing-source.dng"), exportLongEdge: 64)
            check(false, "missing RAW is not classified as a global output failure")
        } catch {
            let sourceError = error as NSError
            check(sourceError.domain == NSCocoaErrorDomain && sourceError.code == NSFileReadNoSuchFileError,
                  "missing RAW is a file-not-found source error, not a global output failure")
        }
        let rasterURL = output.appendingPathComponent("oriented.jpg")
        try writeOrientedRaster(to: rasterURL)
        let raster = try processor.loadRasterBuffer(url: rasterURL)
        let oriented = try processor.loadRasterBuffer(url: rasterURL, applyingOrientation: true)
        check(raster.orientation == .up && raster.buffer.width == 3 && raster.buffer.height == 2,
              "raster import applies source EXIF orientation in the shared decoder")
        check(oriented.orientation == .up && oriented.buffer.width == raster.buffer.width &&
                  oriented.buffer.height == raster.buffer.height && oriented.buffer.data == raster.buffer.data,
              "raster preview and FINAL load apply EXIF orientation exactly once")
        let invalidRasterURL = output.appendingPathComponent("invalid-raster.bin")
        try Data("not an image".utf8).write(to: invalidRasterURL)
        do {
            _ = try processor.loadRasterBuffer(url: invalidRasterURL)
            check(false, "raster loader rejects unsupported file contents")
        } catch { check(true, "raster loader rejects unsupported file contents") }
        let noiseOff = try processor.processBuffer(buffer: noiseBuffer, settings: .default, previewLongEdge: 128, lutURL: nil)
        var denoised = RawSettings.default
        denoised.denoise.apply(.clean)
        let noiseOn = try processor.processBuffer(buffer: noiseBuffer, settings: denoised, previewLongEdge: 128, lutURL: nil)
        check(noiseOff.data != noiseOn.data, "iOS settings reach native wavelet processing")
        let noiseProxy = try processor.processBuffer(buffer: noiseBuffer, settings: denoised, previewLongEdge: 96, lutURL: nil, interactive: true)
        let noiseExact = try processor.processBuffer(buffer: noiseBuffer, settings: denoised, previewLongEdge: 128, lutURL: nil)
        check(noiseExact.data == noiseOn.data, "iOS interactive approximation never changes exact output")
        denoised.denoise.enabled = false
        check(try processor.processBuffer(buffer: noiseBuffer, settings: denoised, previewLongEdge: 128, lutURL: nil).data == noiseOff.data,
              "iOS disabling denoise restores the original output")
        var effects = RawSettings.default
        effects.effectSettings.vignetteAmount = -65
        effects.effectSettings.vignetteMidpoint = 52
        effects.effectSettings.vignetteRoundness = -35
        effects.effectSettings.vignetteFeather = 70
        effects.effectSettings.vignetteHighlights = 75
        effects.effectSettings.grainAmount = 70
        effects.effectSettings.grainSize = 60
        effects.effectSettings.grainRoughness = 80
        let effectsOn = try processor.processBuffer(buffer: noiseBuffer, settings: effects,
                                                     previewLongEdge: 128, lutURL: nil)
        check(effectsOn.data != noiseOff.data, "iOS photo effects reach native vignette and grain processing")
        let effectsCPU = try cpuProcessor.processBuffer(buffer: noiseBuffer, settings: effects,
                                                         previewLongEdge: 128, lutURL: nil)
        check(Self.maximumDifference(effectsOn.data, effectsCPU.data) <= 2,
              "iOS Auto/CPU photo effects remain within two code values")
        let effectsExport = try processor.processBuffer(buffer: noiseBuffer, settings: effects,
                                                        previewLongEdge: nil, lutURL: nil,
                                                        exportLongEdge: 64)
        check(effectsExport.width == 64 && effectsExport.height == 64,
              "iOS photo effects survive final export resizing")
        var chroma = RawSettings.default
        chroma.displayChromaDenoise = 1
        let chromaOn = try processor.processBuffer(buffer: noiseBuffer, settings: chroma,
                                                   previewLongEdge: 128, lutURL: nil)
        check(chromaOn.data != noiseOff.data, "iOS display chroma mode reaches native processing")
        var combined = effects
        combined.denoise.apply(.clean)
        combined.displayChromaDenoise = 2
        combined.sharpening = 0.5
        let combinedCPU = try cpuProcessor.processBuffer(buffer: noiseBuffer, settings: combined,
                                                           previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        let combinedGPU = try processor.processBuffer(buffer: noiseBuffer, settings: combined,
                                                              previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        check(Self.maximumDifference(combinedCPU.data, combinedGPU.data) <= 2,
              "iOS Auto combined effects, C5, chroma and detail match CPU")
        let combinedForced = try forcedProcessor.processBuffer(buffer: noiseBuffer, settings: combined,
                                                               previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        check(Self.maximumDifference(combinedCPU.data, combinedForced.data) <= 2,
              "iOS Force executes admitted active C5 on Metal within CPU tolerance")
        var unsupportedCombined = combined
        unsupportedCombined.curveSettings = .identity.inserting(x: 0.05, y: 0.5)
        do {
            _ = try forcedProcessor.processBuffer(buffer: noiseBuffer, settings: unsupportedCombined,
                                                   previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
            check(false, "Force must reject unsupported steep curve")
        } catch {
            check(error.localizedDescription == "当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。",
                  "Force rejects unsupported steep curve with Force GPU fallback prompt: \(error.localizedDescription)")
        }
        let combinedAgain = try processor.processBuffer(buffer: noiseBuffer, settings: combined,
                                                                previewLongEdge: nil, lutURL: nil, exportLongEdge: 64)
        check(combinedAgain.data == combinedGPU.data, "iOS GPU grain is deterministic")
        let scroll = PhotoScrollView()
        scroll.frame = CGRect(x: 0, y: 0, width: 390, height: 500)
        scroll.pixels = CGSize(width: 2400, height: 1600)
        scroll.displayScale = 2
        scroll.imageView.image = UIImage(cgImage: processor.makeCGImage(from: noiseOff)!)
        scroll.layoutIfNeeded()
        check(abs(scroll.imageView.bounds.width - 1200) < 0.01, "iOS geometry starts in display points")
        scroll.displayScale = 3
        scroll.setNeedsLayout()
        scroll.layoutIfNeeded()
        check(abs(scroll.imageView.bounds.width - 800) < 0.01,
              "iOS display density change rebuilds geometry without a bounds change")
        scroll.setZoomScale(1, animated: false)
        scroll.setContentOffset(CGPoint(x: 100, y: 80), animated: false)
        let originalOffset = scroll.contentOffset
        for frame in [noiseProxy, noiseExact] {
            scroll.imageView.image = UIImage(cgImage: processor.makeCGImage(from: frame)!)
            scroll.setNeedsLayout()
            scroll.layoutIfNeeded()
            check(scroll.zoomScale == 1 && scroll.contentOffset == originalOffset,
                  "iOS denoise frame replacement preserves native zoom and pan")
        }
        let bytes = Data([45, 110, 180, 255, 170, 110, 60, 255, 85, 145, 75, 255,
                          80, 70, 65, 255, 180, 185, 190, 255, 210, 65, 115, 255])
        let buffer = Sony2FujiProcessor.Buffer(data: bytes, width: 3, height: 2, stride: 12,
                                              pixelFormat: SONY2FUJI_PIXEL_RGBA8, semantic: .legacy)
        let displayBuffer = buffer.withSemantic(.display)
        let original = output.appendingPathComponent("source.jpg")
        let destination = CGImageDestinationCreateWithURL(original as CFURL, "public.jpeg" as CFString, 1, nil)!
        let originalProperties: [CFString: Any] = [
            kCGImagePropertyOrientation: 6,
            kCGImagePropertyTIFFDictionary: [kCGImagePropertyTIFFMake: "Fixture Camera"],
            kCGImagePropertyExifDictionary: [kCGImagePropertyExifDateTimeOriginal: "2021:03:04 05:06:07",
                kCGImagePropertyExifExposureTime: 0.008, kCGImagePropertyExifFNumber: 2.8,
                kCGImagePropertyExifISOSpeedRatings: [400], kCGImagePropertyExifLensModel: "Fixture 50mm",
                kCGImagePropertyExifBodySerialNumber: "IOS-BODY-SN",
                kCGImagePropertyExifLensSerialNumber: "IOS-LENS-SN",
                kCGImagePropertyExifCameraOwnerName: "IOS-OWNER"],
            kCGImagePropertyGPSDictionary: [kCGImagePropertyGPSLatitude: 12.3, kCGImagePropertyGPSLatitudeRef: "N",
                kCGImagePropertyGPSLongitude: 45.6, kCGImagePropertyGPSLongitudeRef: "E"]
        ]
        CGImageDestinationAddImage(destination, processor.makeCGImage(from: buffer)!, originalProperties as CFDictionary)
        check(CGImageDestinationFinalize(destination), "Create simulator metadata fixture")
        let lut = root.appendingPathComponent("lutools/flog-2-new/FLog2_to_PROVIA_65grid_V.1.00.cube")
        let normal = try processor.processBuffer(buffer: buffer, settings: .default, previewLongEdge: nil, lutURL: lut)
        var stronger = RawSettings.default
        stronger.lutStrength = 2
        let doubled = try processor.processBuffer(buffer: buffer, settings: stronger, previewLongEdge: nil, lutURL: lut)
        check(normal.data != doubled.data, "iOS buffer processing actually renders 200 percent differently from 100")
        var hsl = RawSettings.default
        for channel in 0..<8 { hsl.hslSettings.set(.saturation, channel: channel, value: -100) }
        let neutral = try processor.processBuffer(buffer: buffer, settings: .default, previewLongEdge: nil, lutURL: nil)
        let displayNeutral = try processor.processBuffer(buffer: displayBuffer, settings: .default,
                                                         previewLongEdge: nil, lutURL: nil)
        check(displayNeutral.data == displayBuffer.data,
              "iOS display-sRGB neutral rendering round-trips RGB8 pixels")
        let firstImage = processor.makeUIImage(from: displayNeutral, orientation: .up)!
        check(visibleRGBA(firstImage.cgImage!) == bytes,
              "iOS first UIImage interprets asymmetric RGB anchors without swapping channels")
        var displaySettings = RawSettings.default
        displaySettings.exposure = 0.35
        displaySettings.contrast = 1.12
        displaySettings.saturation = 0.88
        displaySettings.hslSettings.set(.saturation, channel: 2, value: -35)
        displaySettings.denoise.apply(.detail)
        displaySettings.effectSettings.vignetteAmount = -35
        displaySettings.effectSettings.grainAmount = 18
        displaySettings.geometrySettings.quarterTurns = 1
        displaySettings.geometrySettings.cropX = 0.1
        displaySettings.geometrySettings.cropWidth = 0.8
        let displayFinal = try processor.processBuffer(buffer: raster.buffer, settings: displaySettings,
                                                       previewLongEdge: nil, lutURL: nil)
        let displayCPU = try cpuProcessor.processBuffer(buffer: raster.buffer, settings: displaySettings,
                                                        previewLongEdge: nil, lutURL: nil)
        let displayRepeat = try processor.processBuffer(buffer: raster.buffer, settings: displaySettings,
                                                        previewLongEdge: nil, lutURL: nil)
        check(Self.maximumDifference(displayFinal.data, displayCPU.data) <= 2,
              "iOS display Auto matches the CPU reference for full edits")
        check(displayFinal.data == displayRepeat.data && displayFinal.width > 0 && displayFinal.height > 0,
              "iOS display FINAL is deterministic and applies geometry after source decode")
        let displayForced = try forcedProcessor.processBuffer(buffer: displayBuffer, settings: .default,
                                                              previewLongEdge: nil, lutURL: nil)
        check(Self.maximumDifference(displayForced.data, displayNeutral.data) <= 2,
              "iOS display input Force GPU succeeds on Metal and matches display-sRGB reference")
        let displayFullForced = try forcedProcessor.processBuffer(buffer: raster.buffer, settings: displaySettings,
                                                                  previewLongEdge: nil, lutURL: nil)
        check(Self.maximumDifference(displayFullForced.data, displayCPU.data) <= 2,
              "iOS display input with active geometry/wavelet Force GPU succeeds on Metal within CPU tolerance")
        var unsupportedDisplay = displaySettings
        unsupportedDisplay.curveSettings = .identity.inserting(x: 0.05, y: 0.5)
        do {
            _ = try forcedProcessor.processBuffer(buffer: raster.buffer, settings: unsupportedDisplay,
                                                  previewLongEdge: nil, lutURL: nil)
            check(false, "iOS display input with unsupported steep curve rejects Force GPU")
        } catch {
            check(error.localizedDescription == "当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。",
                  "iOS display input with unsupported steep curve rejects Force GPU: \(error.localizedDescription)")
        }
        let hslPreview = try processor.processBuffer(buffer: buffer, settings: hsl, previewLongEdge: 3, lutURL: nil)
        let hslExport = try processor.processBuffer(buffer: buffer, settings: hsl, previewLongEdge: nil, lutURL: nil)
        check(hslPreview.data == hslExport.data && hslExport.data != neutral.data,
              "iOS HSL reaches native processing with preview/export parity")
        let previewRGB = processor.computeRGBHistogram(from: hslPreview)
        let exportRGB = processor.computeRGBHistogram(from: hslExport)
        check(previewRGB != nil && previewRGB == exportRGB,
              "same settings and dimensions produce identical preview/FINAL RGB counts")
        let hslCPU = try cpuProcessor.processBuffer(buffer: buffer, settings: hsl, previewLongEdge: nil, lutURL: nil)
        let hslGPU = try forcedProcessor.processBuffer(buffer: buffer, settings: hsl, previewLongEdge: nil, lutURL: nil)
        check(Self.maximumDifference(hslGPU.data, hslCPU.data) <= 2,
              "iOS HSL Force succeeds on Metal and matches the CPU reference")
        let rasterEV = try processor.autoExposure(url: nil, buffer: displayBuffer, settings: .default)
        hsl.exposure = 3
        check(try processor.autoExposure(url: nil, buffer: displayBuffer, settings: hsl) == rasterEV && (-4...4).contains(rasterEV),
              "iOS raster Auto returns absolute EV independent of HSL and current exposure")
        let jpeg = try processor.makeJPEGData(from: doubled, sourceURL: original, orientation: .right, quality: 0.92)
        let fields = properties(jpeg)
        let exif = fields[kCGImagePropertyExifDictionary] as! [CFString: Any]
        check(exif[kCGImagePropertyExifDateTimeOriginal] as? String == "2021:03:04 05:06:07" &&
              abs((exif[kCGImagePropertyExifExposureTime] as! Double) - 0.008) < 1e-8 &&
              exif[kCGImagePropertyExifISOSpeedRatings] as? [Int] == [400], "iOS JPEG retains date, shutter and ISO")
        check(exif[kCGImagePropertyExifLensModel] as? String == "Fixture 50mm" &&
              fields[kCGImagePropertyGPSDictionary] == nil &&
              exif[kCGImagePropertyExifBodySerialNumber] == nil &&
              exif[kCGImagePropertyExifLensSerialNumber] == nil &&
              exif[kCGImagePropertyExifCameraOwnerName] == nil,
              "iOS JPEG retains lens and strips GPS + serial/owner by default")
        let jpegOptIn = try processor.makeJPEGData(
            from: doubled, sourceURL: original, orientation: .right, quality: 0.92,
            includeLocation: true, includeSerialNumbers: true)
        let optInFields = properties(jpegOptIn)
        let optInExif = optInFields[kCGImagePropertyExifDictionary] as? [CFString: Any]
        let optInGPS = optInFields[kCGImagePropertyGPSDictionary] as? [CFString: Any]
        check(abs((optInGPS?[kCGImagePropertyGPSLatitude] as? Double ?? 0) - 12.3) < 1e-6 &&
              optInExif?[kCGImagePropertyExifBodySerialNumber] as? String == "IOS-BODY-SN" &&
              optInExif?[kCGImagePropertyExifLensSerialNumber] as? String == "IOS-LENS-SN" &&
              optInExif?[kCGImagePropertyExifCameraOwnerName] as? String == "IOS-OWNER",
              "iOS JPEG retains GPS and serial/owner when explicitly opted in")
        check(fields[kCGImagePropertyOrientation] as? Int == 6 &&
              exif[kCGImagePropertyExifPixelXDimension] as? Int == 3 &&
              exif[kCGImagePropertyExifPixelYDimension] as? Int == 2,
              "Raster export keeps the orientation of unrotated buffer pixels")
        try jpeg.write(to: output.appendingPathComponent("ios-raster-exif.jpg"))

        let raw = ProcessInfo.processInfo.environment["RAWLAB_TEST_RAW"].map { URL(fileURLWithPath: $0) }
            ?? root.appendingPathComponent("lutools/examples/DSC06251.ARW")
        let tiffTestRaw = FileManager.default.fileExists(atPath: raw.path)
            ? raw
            : root.appendingPathComponent("lutools/tests/fixtures/bayer-demosaic.dng")
        let tiffTestRawExif: [CFString: Any] = CGImageSourceCreateWithURL(tiffTestRaw as CFURL, nil)
            .flatMap { CGImageSourceCopyPropertiesAtIndex($0, 0, nil) as? [CFString: Any] }
            .flatMap { $0[kCGImagePropertyExifDictionary] as? [CFString: Any] } ?? [:]
        try checkTiffAndWideGamutExport(
            processor: processor,
            cpuProcessor: cpuProcessor,
            raw: tiffTestRaw,
            sourceEXIF: tiffTestRawExif,
            rasterSource: original,
            rasterBuffer: raster.buffer,
            output: output
        )

        guard FileManager.default.fileExists(atPath: raw.path) else {
            print("SKIP: RAW sample unavailable; buffer export checks above passed")
            return
        }
        try checkOriginalProtection(processor, raw: raw, output: output)
        let standardRaw = try processor.processRaw(url: raw, settings: .default, previewLongEdge: 128, lutURL: lut)
        let lensOff = try cpuProcessor.processRaw(url: raw, settings: .default, previewLongEdge: 180, lutURL: nil)
        var unselectedLens = RawSettings.default
        unselectedLens.lensCorrection = LensCorrectionSettings(distortion: true, mode: .manual)
        let unselected = try cpuProcessor.processRaw(url: raw, settings: unselectedLens, previewLongEdge: 180, lutURL: nil)
        check(unselected.lensInfo?.state == .unmatched && unselected.buffer.data == lensOff.buffer.data,
              "iOS manual mode without selection reports a skipped correction, never auto")
        guard let candidate = lensOff.lensInfo?.candidates.first(where: { $0.isMatch && $0.hasDistortion }) else {
            fatalError("Lens regression requires a RAW with a matching distortion calibration")
        }
        var lensSettings = RawSettings.default
        lensSettings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, mode: .manual, profileID: candidate.id)
        let lensOn = try cpuProcessor.processRaw(url: raw, settings: lensSettings, previewLongEdge: 180, lutURL: nil)
        check(lensOn.lensInfo?.appliedDistortion == true && lensOn.lensInfo?.appliedTCA == candidate.hasTCA,
              "iOS manual lens calibration reaches camera-channel processing")
        check(lensOn.buffer.width == lensOff.buffer.width && lensOn.buffer.height == lensOff.buffer.height && lensOn.buffer.data != lensOff.buffer.data,
              "iOS lens auto crop changes geometry while preserving output dimensions")
        let lensGpu = try forcedProcessor.processRaw(url: raw, settings: lensSettings, previewLongEdge: 180, lutURL: nil)
        check(maximumDifference(lensOn.buffer.data, lensGpu.buffer.data) <= 2, "iOS corrected RAW CPU/Force Metal parity")
        var lensAuto = lensSettings; lensAuto.lensCorrection?.mode = .automatic
        let autoLens = try cpuProcessor.processRaw(url: raw, settings: lensAuto, previewLongEdge: 180, lutURL: nil)
        if lensOff.lensInfo!.candidates.filter(\.isMatch).count == 1 {
            check(autoLens.buffer.data == lensOn.buffer.data, "iOS automatic and manual unique matching agree")
        } else { check(autoLens.lensInfo?.state == .ambiguous, "iOS automatic matching never guesses") }
        check(try cpuProcessor.processRaw(url: raw, settings: .default, previewLongEdge: 180, lutURL: nil).buffer.data == lensOff.buffer.data,
              "iOS lens reset restores exact baseline")
        let lensRecipe = MasterRecipe.selectableRecipes[0]
        lensSettings.applyMasterRecipe(lensRecipe)
        lensSettings.temperature = lensOff.rawWhiteBalance!.temperature
        lensSettings.tint = lensOff.rawWhiteBalance!.tint + 20
        lensSettings.whiteBalanceMode = .custom
        var manualRecipe = lensSettings
        manualRecipe.masterRecipeID = nil; manualRecipe.recipeOverlay = nil
        manualRecipe.exposure += lensRecipe.exposureDelta
        manualRecipe.highlights += -lensRecipe.highlightsDelta / 100
        manualRecipe.shadows += lensRecipe.shadowsDelta / 100
        manualRecipe.tint = min(150, max(-150, manualRecipe.tint + lensRecipe.tintDelta))
        check(try cpuProcessor.autoExposure(url: raw, buffer: nil, settings: lensSettings) ==
              cpuProcessor.autoExposure(url: raw, buffer: nil, settings: manualRecipe),
              "iOS automatic exposure restores lens correction after recipe neutral processing")
        if ProcessInfo.processInfo.environment["RAWLAB_TEST_MASTER_RECIPES"] == "1" {
            let neutral = try cpuProcessor.processRaw(url: raw, settings: .default, previewLongEdge: 128, lutURL: nil)
            let camera = neutral.rawWhiteBalance!
            for recipe in MasterRecipe.selectableRecipes {
                let recipeLut = recipe.lutFileName.map { root.appendingPathComponent("RawLabMac/Resources/MasterRecipes/\($0)") }
                for strength in [0.0, 0.5, 1.0, 2.0] {
                    var current = RawSettings.default
                    current.applyMasterRecipe(recipe); current.lutStrength = strength
                    current.hslSettings.set(.hue, channel: 7, value: 37)
                    var manual = current
                    manual.masterRecipeID = nil; manual.recipeOverlay = nil
                    if recipe.version >= 6 {
                        manual.exposure = recipe.exposureDelta * strength
                        manual.highlights = -recipe.highlightsDelta * strength / 100
                        manual.shadows = recipe.shadowsDelta * strength / 100
                    } else {
                        manual.exposure *= strength; manual.highlights *= strength; manual.shadows *= strength
                    }
                    manual.contrast = 1 + (current.contrast - 1) * strength
                    manual.saturation = 1 + (current.saturation - 1) * strength
                    manual.hslSettings = current.hslSettings.scaled(by: strength)
                    if recipe.version >= 4 {
                        let tone = current.toneSettings.scaled(by: strength)
                        let atmosphere = current.atmosphereSettings.scaled(by: strength, scaleTexture: recipe.version >= 5)
                        manual.toneControls = tone.isIdentity ? nil : tone
                        manual.atmosphere = atmosphere.isIdentity ? nil : atmosphere
                        manual.gradingSettings = current.gradingSettings.scaled(by: strength)
                        manual.curveSettings = current.curveSettings.scaled(by: strength)
                        manual.toneCurve = min(1, max(-1, current.toneCurve * strength))
                    }
                    if recipe.version >= 5 {
                        let cal = current.calibrationSettings.scaled(by: strength)
                        manual.cameraCalibration = cal.isDefault ? nil : cal
                        let sel = current.selectiveColorSettings.scaled(by: strength)
                        manual.selectiveColor = sel.isDefault ? nil : sel
                        let optics = current.filmOpticsSettings.scaled(by: strength)
                        manual.filmOptics = optics.isDefault ? nil : optics
                        let fx = current.effectSettings.scaledGrain(by: strength)
                        manual.photoEffects = fx.isDefault ? nil : fx
                    }
                    if recipe.version >= 6 {
                        let od = current.opticalDiffusionSettings.scaled(by: strength)
                        manual.opticalDiffusion = od.isDefault ? nil : od
                        let fe = current.filmEmulsionSettings.scaled(by: strength)
                        manual.filmEmulsion = fe.isDefault ? nil : fe
                    }
                    let tintDelta = recipe.version >= 6 ? recipe.tintDelta : current.tint
                    manual.temperature = camera.temperature; manual.tint = min(150, max(-150, camera.tint + tintDelta * strength))
                    manual.whiteBalanceMode = (strength == 0 || tintDelta == 0) ? .camera : .custom
                    let actual = try cpuProcessor.processRaw(url: raw, settings: current, previewLongEdge: 128, lutURL: recipeLut)
                    let expected = try cpuProcessor.processRaw(url: raw, settings: manual, previewLongEdge: 128, lutURL: recipeLut)
                    check(actual.buffer.data == expected.buffer.data, "\(recipe.id) \(strength): explicit manual RAW parity")
                    let gpu = try forcedProcessor.processRaw(url: raw, settings: current, previewLongEdge: 128, lutURL: recipeLut)
                    check(maximumDifference(actual.buffer.data, gpu.buffer.data) <= 2, "\(recipe.id): CPU/Force Metal parity")
                    if strength == 0 { check(actual.buffer.data == neutral.buffer.data, "\(recipe.id): zero is neutral") }
                    let frozen = try JSONDecoder().decode(RawSettings.self, from: JSONEncoder().encode(current))
                    let final = try cpuProcessor.processRaw(url: raw, settings: frozen, previewLongEdge: nil, lutURL: recipeLut, exportLongEdge: 128)
                    let single = try cpuProcessor.processRaw(url: raw, settings: current, previewLongEdge: nil, lutURL: recipeLut, exportLongEdge: 128)
                    check(final.buffer.data == single.buffer.data, "\(recipe.id): frozen settings match single final export")
                }
            }
        }
        let rawEV = try processor.autoExposure(url: raw, buffer: nil, settings: .default)
        var autoSettings = RawSettings.default
        autoSettings.exposure = rawEV
        check(try processor.autoExposure(url: raw, buffer: nil, settings: autoSettings) == rawEV && (-4...4).contains(rawEV),
              "iOS RAW Auto returns a bounded idempotent exposure")
        hsl.exposure = 0
        let hslRaw = try processor.processRaw(url: raw, settings: hsl, previewLongEdge: nil, lutURL: lut, exportLongEdge: 128)
        check(max(hslRaw.buffer.width, hslRaw.buffer.height) <= 128,
              "iOS HSL final RAW export honors the requested size")
        let strongRaw = try processor.processRaw(url: raw, settings: stronger, previewLongEdge: 128, lutURL: lut)
        check(standardRaw.buffer.data != strongRaw.buffer.data, "iOS RAW processing also passes through 200 percent")
        var rawDNGSettings = combined
        rawDNGSettings.whiteBalanceMode = .custom
        rawDNGSettings.temperature = 5300
        rawDNGSettings.tint = 12
        rawDNGSettings.exposure = -0.25
        rawDNGSettings.contrast = 1.18
        rawDNGSettings.highlights = -0.18
        rawDNGSettings.shadows = 0.2
        rawDNGSettings.toneCurve = 0.2
        rawDNGSettings.saturation = 1.12
        rawDNGSettings.lutStrength = 0.65
        rawDNGSettings.hslSettings.set(.hue, channel: 3, value: 18)
        let rawDNGURL = output.appendingPathComponent("ios-raw-rendered.dng")
        try cpuProcessor.exportDNG(url: raw, settings: rawDNGSettings, lutURL: lut,
                                   outputURL: rawDNGURL, exportLongEdge: 128)
        try processor.exportDNG(url: raw, settings: rawDNGSettings, lutURL: lut,
                                      outputURL: output.appendingPathComponent("ios-raw-metal.dng"), exportLongEdge: 128)
        if let dngSource = CGImageSourceCreateWithURL(rawDNGURL as CFURL, nil),
           let dngProperties = CGImageSourceCopyPropertiesAtIndex(dngSource, 0, nil) as? [CFString: Any] {
            let dngHeader = try Data(contentsOf: rawDNGURL).prefix(4)
            check(dngHeader == Data([0x49, 0x49, 0x2a, 0]),
                  "iOS actual RAW DNG export writes the requested classic TIFF DNG file")
            let dng = dngProperties[kCGImagePropertyDNGDictionary] as? [CFString: Any]
            let crop = dng?[kCGImagePropertyDNGDefaultCropSize] as? [NSNumber]
            // ImageIO on newer Apple SDKs may omit {DNG} DefaultCropSize on tiny (128px) rendered DNGs and expose PixelWidth/PixelHeight directly.
            let dngWidth = (crop?.count ?? 0) >= 2 ? crop![0].intValue : (dngProperties[kCGImagePropertyPixelWidth] as? NSNumber)?.intValue ?? 0
            let dngHeight = (crop?.count ?? 0) >= 2 ? crop![1].intValue : (dngProperties[kCGImagePropertyPixelHeight] as? NSNumber)?.intValue ?? 0
            check(max(dngWidth, dngHeight) == 128 && min(dngWidth, dngHeight) > 0,
                  "iOS actual RAW DNG export honors the final long-edge size")
            check((dngProperties[kCGImagePropertyOrientation] as? NSNumber)?.intValue == 1,
                  "iOS actual RAW DNG export is physically upright")
        } else {
            check(false, "iOS actual RAW DNG export is readable by ImageIO")
        }
        let rawFinalCPU = try cpuProcessor.processRaw(url: raw, settings: rawDNGSettings,
                                                       previewLongEdge: nil, lutURL: lut,
                                                       exportLongEdge: 128)
        try rawFinalCPU.buffer.data.write(to: output.appendingPathComponent("ios-raw-reference.rgba"))
        let rawFinalAuto = try processor.processRaw(url: raw, settings: rawDNGSettings,
                                                            previewLongEdge: nil, lutURL: lut,
                                                            exportLongEdge: 128)
        check(Self.maximumDifference(rawFinalCPU.buffer.data, rawFinalAuto.buffer.data) <= 2,
              "iOS actual RAW final CPU and Auto output stay within two code values")
        var cameraTemperature = RawSettings.default
        cameraTemperature.temperature = 3000
        cameraTemperature.tint = 80
        let camera = try processor.processRaw(url: raw, settings: cameraTemperature, previewLongEdge: 128, lutURL: lut)
        var customTemperature = cameraTemperature
        customTemperature.whiteBalanceMode = .custom
        let custom = try processor.processRaw(url: raw, settings: customTemperature, previewLongEdge: 128, lutURL: lut)
        let cameraNeutral = try processor.processRaw(url: raw, settings: .default, previewLongEdge: 128, lutURL: lut)
        check(camera.buffer.data == cameraNeutral.buffer.data,
              "Camera RAW keeps neutral post-demosaic WB values")
        check(custom.buffer.data != cameraNeutral.buffer.data,
              "Custom RAW temperature uses the pre-demosaic Kelvin request")
        check(camera.rawWhiteBalance?.isCalibrated == true && (camera.rawWhiteBalance?.temperature ?? 0) > 0,
              "iOS RAW processing returns calibrated as-shot WB metadata")
        let limitedRaw = try processor.processRaw(url: raw, settings: .default, previewLongEdge: nil,
                                                  lutURL: lut, exportLongEdge: 128)
        check(max(limitedRaw.buffer.width, limitedRaw.buffer.height) <= 128,
              "iOS RAW final export honors the long-edge cap")
        check(hslRaw.buffer.data != limitedRaw.buffer.data,
              "iOS HSL changes actual final RAW export pixels")
        let hslRawCPU = try cpuProcessor.processRaw(url: raw, settings: hsl, previewLongEdge: nil, lutURL: lut, exportLongEdge: 128)
        let hslRawGPU = try forcedProcessor.processRaw(url: raw, settings: hsl, previewLongEdge: nil, lutURL: lut, exportLongEdge: 128)
        check(Self.maximumDifference(hslRawGPU.buffer.data, hslRawCPU.buffer.data) <= 2,
              "iOS HSL final RAW export uses Force Metal with CPU parity")
        try checkNativeDenoiseExport(processor, raw: raw, lut: lut, output: output)
        let rawJPEG = try processor.makeJPEGData(from: strongRaw.buffer, sourceURL: raw,
                                                orientation: strongRaw.orientation, quality: 0.92)
        let rawFields = properties(rawJPEG)
        let rawEXIF = rawFields[kCGImagePropertyExifDictionary] as! [CFString: Any]
        let originalRaw = CGImageSourceCreateWithURL(raw as CFURL, nil)!
        let rawSourceFields = CGImageSourceCopyPropertiesAtIndex(originalRaw, 0, nil)! as! [CFString: Any]
        let sourceEXIF = rawSourceFields[kCGImagePropertyExifDictionary] as! [CFString: Any]
        check(rawEXIF[kCGImagePropertyExifDateTimeOriginal] as? String == sourceEXIF[kCGImagePropertyExifDateTimeOriginal] as? String,
              "Actual iOS RAW export retains its source capture date")
        check(rawFields[kCGImagePropertyOrientation] as? Int == 1 &&
              rawEXIF[kCGImagePropertyExifPixelXDimension] as? Int == strongRaw.buffer.width &&
              rawEXIF[kCGImagePropertyExifPixelYDimension] as? Int == strongRaw.buffer.height,
              "iOS RAW export is upright and reports rendered dimensions")
        try rawJPEG.write(to: output.appendingPathComponent("ios-raw-exif.jpg"))
        check(rawJPEG.range(of: Data("ICC_PROFILE\0".utf8)) != nil,
              "iOS RAW JPEG export embeds APP2 ICC_PROFILE")

        let pngUnsharpened = output.appendingPathComponent("ios-raw-off.png")
        let pngSharpened = output.appendingPathComponent("ios-raw-high.png")
        try processor.exportPNG(url: raw, settings: rawDNGSettings, lutURL: lut, outputURL: pngUnsharpened,
                                exportLongEdge: 128, outputSharpening: .off)
        try processor.exportPNG(url: raw, settings: rawDNGSettings, lutURL: lut, outputURL: pngSharpened,
                                exportLongEdge: 128, outputSharpening: .high)
        if let srcOff = CGImageSourceCreateWithURL(pngUnsharpened as CFURL, nil),
           let imgOff = CGImageSourceCreateImageAtIndex(srcOff, 0, nil),
           let srcHigh = CGImageSourceCreateWithURL(pngSharpened as CFURL, nil),
           let imgHigh = CGImageSourceCreateImageAtIndex(srcHigh, 0, nil),
           let pxOff = imgOff.dataProvider?.data as Data?,
           let pxHigh = imgHigh.dataProvider?.data as Data? {
            check(imgOff.bitsPerComponent == 16 && imgHigh.bitsPerComponent == 16,
                  "iOS RAW PNG export produces 16-bit PNG images")
            check(pxOff != pxHigh,
                  "iOS RAW PNG export applies post-resize output sharpening")
        } else {
            check(false, "iOS RAW PNG export produces readable PNG images")
        }

    }

    static func checkTiffAndWideGamutExport(
        processor: Sony2FujiProcessor,
        cpuProcessor: Sony2FujiProcessor,
        raw: URL,
        sourceEXIF: [CFString: Any],
        rasterSource: URL,
        rasterBuffer: Sony2FujiProcessor.Buffer,
        output: URL
    ) throws {
        let splicesBefore = ExportMetadata.pngExifSpliceCount
        let reencodesBefore = ExportMetadata.pngPixelReencodeCount

        for (compression, space, label) in [
            (TiffCompression.deflate, ExportColorSpace.sRGB, "raw-deflate-srgb"),
            (TiffCompression.deflate, ExportColorSpace.displayP3, "raw-deflate-p3"),
            (TiffCompression.lzw, ExportColorSpace.adobeRGB, "raw-lzw-adobe"),
            (TiffCompression.lzw, ExportColorSpace.proPhotoRGB, "raw-lzw-prophoto")
        ] {
            let tifURL = output.appendingPathComponent("ios-\(label).tif")
            try cpuProcessor.exportTIFF(
                url: raw, settings: .default, lutURL: nil, outputURL: tifURL,
                exportLongEdge: 128, outputSharpening: .low,
                tiffCompression: compression, exportColorSpace: space
            )
            guard let src = CGImageSourceCreateWithURL(tifURL as CFURL, nil) else {
                check(false, "\(label): CGImageSourceCreateWithURL failed")
                continue
            }
            check(CGImageSourceGetType(src) as String? == "public.tiff",
                  "\(label): output has public.tiff UTI")
            guard let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else {
                check(false, "\(label): CGImageSourceCreateImageAtIndex failed")
                continue
            }
            check(img.bitsPerComponent == 16 && img.width > 0 && img.height > 0 && max(img.width, img.height) <= 128,
                  "\(label): 16-bit TIFF honors long-edge cap")
            let props = (CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any]) ?? [:]
            let exif = props[kCGImagePropertyExifDictionary] as? [CFString: Any]
            check(props[kCGImagePropertyOrientation] as? Int == 1,
                  "\(label): 16-bit TIFF orientation is upright")
            if let expectedDate = sourceEXIF[kCGImagePropertyExifDateTimeOriginal] as? String {
                check(exif?[kCGImagePropertyExifDateTimeOriginal] as? String == expectedDate,
                      "\(label): 16-bit TIFF embeds RAW capture DateTimeOriginal via lutools")
            }
            check(exif?[kCGImagePropertyExifColorSpace] as? Int == space.exifColorSpaceTag,
                  "\(label): 16-bit TIFF marks ExifIFD ColorSpace=\(space.exifColorSpaceTag)")
            if space == .sRGB {
                check(img.colorSpace?.name == CGColorSpace.sRGB,
                      "\(label): sRGB 16-bit TIFF embeds sRGB ICC profile")
            } else {
                check(img.colorSpace?.name != CGColorSpace.sRGB,
                      "\(label): wide-gamut 16-bit TIFF embeds non-sRGB ICC profile")
            }
        }

        let rasterTifURL = output.appendingPathComponent("ios-raster-lzw-p3.tif")
        try processor.exportTIFF(
            buffer: rasterBuffer, settings: .default, lutURL: nil,
            sourceURL: rasterSource, outputURL: rasterTifURL,
            exportLongEdge: nil, outputSharpening: .off,
            tiffCompression: .lzw, exportColorSpace: .displayP3
        )
        let rasterSrc = CGImageSourceCreateWithURL(rasterTifURL as CFURL, nil)!
        let rasterImg = CGImageSourceCreateImageAtIndex(rasterSrc, 0, nil)!
        let rasterProps = (CGImageSourceCopyPropertiesAtIndex(rasterSrc, 0, nil) as? [CFString: Any]) ?? [:]
        let rasterExif = rasterProps[kCGImagePropertyExifDictionary] as? [CFString: Any]
        check(rasterImg.bitsPerComponent == 16 &&
              rasterExif?[kCGImagePropertyExifDateTimeOriginal] as? String == "2021:03:04 05:06:07" &&
              rasterExif?[kCGImagePropertyExifColorSpace] as? Int == 65535 &&
              rasterProps[kCGImagePropertyGPSDictionary] == nil,
              "iOS raster 16-bit TIFF preserves capture EXIF and wide-gamut ColorSpace while stripping GPS by default")
        let rasterTifOptInURL = output.appendingPathComponent("ios-raster-lzw-p3-gps.tif")
        try processor.exportTIFF(
            buffer: rasterBuffer, settings: .default, lutURL: nil,
            sourceURL: rasterSource, outputURL: rasterTifOptInURL,
            exportLongEdge: nil, outputSharpening: .off,
            tiffCompression: .lzw, exportColorSpace: .displayP3,
            includeLocation: true, includeSerialNumbers: true
        )
        let rasterOptInSrc = CGImageSourceCreateWithURL(rasterTifOptInURL as CFURL, nil)!
        let rasterOptInProps = (CGImageSourceCopyPropertiesAtIndex(rasterOptInSrc, 0, nil) as? [CFString: Any]) ?? [:]
        let rasterOptInGPS = rasterOptInProps[kCGImagePropertyGPSDictionary] as? [CFString: Any]
        check(rasterOptInGPS?[kCGImagePropertyGPSLatitudeRef] as? String == "N",
              "iOS raster 16-bit TIFF retains GPS when includeLocation=true")
        check(ExportMetadata.pngExifSpliceCount == splicesBefore &&
              ExportMetadata.pngPixelReencodeCount == reencodesBefore,
              "16-bit TIFF export does not touch Swift ExportMetadata PNG/JPEG pathways")

        var rasterAliasRejected = false
        do {
            try processor.exportTIFF(
                buffer: rasterBuffer, settings: .default, lutURL: nil,
                sourceURL: rasterSource, outputURL: rasterSource
            )
        } catch {
            rasterAliasRejected = true
        }
        check(rasterAliasRejected, "iOS raster exportTIFF rejects overwriting source file")

        for (space, expectedName, tag) in [
            (ExportColorSpace.displayP3, CGColorSpace.displayP3, "p3"),
            (ExportColorSpace.adobeRGB, CGColorSpace.adobeRGB1998, "adobe"),
            (ExportColorSpace.proPhotoRGB, CGColorSpace.rommrgb, "prophoto")
        ] {
            let jpegResult = try cpuProcessor.processRaw(
                url: raw, settings: .default, previewLongEdge: nil, lutURL: nil,
                exportLongEdge: 128, outputSharpening: .off, exportColorSpace: space
            )
            let jpegData = try cpuProcessor.makeJPEGData(
                from: jpegResult.buffer, sourceURL: raw, orientation: jpegResult.orientation,
                quality: 0.92, sourceIsRaw: true, exportColorSpace: space
            )
            let jpegSrc = CGImageSourceCreateWithData(jpegData as CFData, nil)!
            let jpegImg = CGImageSourceCreateImageAtIndex(jpegSrc, 0, nil)!
            let jpegProps = (CGImageSourceCopyPropertiesAtIndex(jpegSrc, 0, nil) as? [CFString: Any]) ?? [:]
            let jpegExif = jpegProps[kCGImagePropertyExifDictionary] as? [CFString: Any]
            let expectedExifDate = sourceEXIF[kCGImagePropertyExifDateTimeOriginal] as? String
            check(jpegImg.colorSpace?.name == expectedName &&
                  jpegExif?[kCGImagePropertyExifColorSpace] as? Int != 1 &&
                  (expectedExifDate == nil || jpegExif?[kCGImagePropertyExifDateTimeOriginal] as? String == expectedExifDate),
                  "iOS wide-gamut JPEG (\(tag)) embeds exact \(expectedName) ICC, does not mislabel ColorSpace=1, and retains EXIF")

            let pngURL = output.appendingPathComponent("ios-wide-\(tag).png")
            try cpuProcessor.exportPNG(
                url: raw, settings: .default, lutURL: nil, outputURL: pngURL,
                exportLongEdge: 128, outputSharpening: .off, exportColorSpace: space
            )
            let pngSrc = CGImageSourceCreateWithURL(pngURL as CFURL, nil)!
            let pngImg = CGImageSourceCreateImageAtIndex(pngSrc, 0, nil)!
            let pngProps = (CGImageSourceCopyPropertiesAtIndex(pngSrc, 0, nil) as? [CFString: Any]) ?? [:]
            let pngExif = pngProps[kCGImagePropertyExifDictionary] as? [CFString: Any]
            check(pngImg.bitsPerComponent == 16 &&
                  pngImg.colorSpace?.name == expectedName &&
                  pngExif?[kCGImagePropertyExifColorSpace] as? Int != 1 &&
                  (expectedExifDate == nil || pngExif?[kCGImagePropertyExifDateTimeOriginal] as? String == expectedExifDate),
                  "iOS wide-gamut 16-bit PNG (\(tag)) embeds exact \(expectedName) ICC, does not mislabel ColorSpace=1, and retains EXIF")
        }

        var hdrRejectionCaught = false
        do {
            try processor.exportHDR(
                url: raw, settings: HDRSettings(),
                output: output.appendingPathComponent("hdr-rejected.tif"),
                longEdge: 128, format: .sdrTIFF
            )
        } catch {
            hdrRejectionCaught = error.localizedDescription == L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。")
        }
        check(hdrRejectionCaught, "Sony2FujiProcessor.exportHDR rejects .sdrTIFF with dedicated localized message")
    }
}
