import RawLabKit
import AppKit
import Foundation
import ImageIO

func mixedSettings() -> Adjustments {
    var settings = Adjustments()
    settings.exposureMode = .sensor
    settings.exposure = 0.27
    settings.contrast = 1.235
    settings.highlights = -0.31
    settings.shadows = -0.24
    settings.toneCurve = 0.35
    settings.saturation = 0.83
    settings.sharpening = 0.78
    settings.setHSL(.hue, channel: 0, value: 18)
    settings.setHSL(.saturation, channel: 5, value: -43)
    settings.setHSL(.lightness, channel: 3, value: 21)
    settings.setEffect(.vignetteAmount, to: -38)
    settings.setEffect(.vignetteMidpoint, to: 63)
    settings.setEffect(.vignetteRoundness, to: 22)
    settings.setEffect(.vignetteFeather, to: 71)
    settings.setEffect(.vignetteHighlights, to: 54)
    settings.setEffect(.grainAmount, to: 42)
    settings.setEffect(.grainSize, to: 57)
    settings.setEffect(.grainRoughness, to: 34)
    settings.applyDenoisePreset(.clean)
    settings.setDenoiseParameter(.luma, to: 23)
    settings.setDenoiseParameter(.chroma, to: 68)
    settings.setDenoiseParameter(.coarse, to: 81)
    var geometry = GeometrySettings()
    geometry.cropX = 0.08
    geometry.cropY = 0.06
    geometry.cropWidth = 0.84
    geometry.cropHeight = 0.87
    geometry.quarterTurns = 1
    geometry.flipHorizontal = true
    geometry.straightenDegrees = 3.5
    geometry.perspectiveHorizontal = 0.30
    geometry.perspectiveVertical = -0.20
    settings.geometry = geometry
    return settings
}

func chromaSettings(from source: Adjustments) -> Adjustments {
    var result = source
    result.waveletNoiseReduction = WaveletDenoiseSettings()
    result.chromaNoiseReduction = 2
    result.rawNoiseReduction = 0
    return result
}

func renderReference(_ engine: RenderEngine, input: URL, settings: Adjustments,
                            output: URL, edge: Int, lut: URL? = nil) throws {
    _ = try engine.render(input, settings: settings, lut: lut, edge: nil,
                          output: output, exportLongEdge: edge)
    try check(FileManager.default.fileExists(atPath: output.path),
              "GUI FINAL writes raster reference")
}


func runRasterCase(_ context: RasterContext, fixture: RasterFixture,
                           engine: RenderEngine, settings: Adjustments, lut: URL? = nil,
                           expectedSchemaVersion: Int = 5,
                           expectedWhiteBalanceMode: String = "none") throws -> URL {
    let label = fixture.label
    let edge = 48
    let info = try invokeCLI(context.cli, arguments: ["--info", fixture.url.path, "--json"])
    let metadata = info["result"] as? [String: Any] ?? [:]
    try check(metadata["input_type"] as? String == "raster" &&
              metadata["color_space"] as? String == "srgb" &&
              metadata["bits_per_component"] as? Int == 8,
              "\(label): Agent info reports display raster semantics")
    for key in ["camera", "lens", "capture", "as_shot_white_balance"] {
        try check(metadata[key] is NSNull, "\(label): Agent info does not invent RAW \(key)")
    }
    let guiOutput = context.root.appendingPathComponent("\(label)-gui.png")
    let cliOutput = context.root.appendingPathComponent("\(label)-cli.png")
    let recipeURL = context.root.appendingPathComponent("\(label).json")
    let agentData = try engine.agentRecipe(fixture.url, settings: settings, lut: lut,
                                           output: guiOutput, exportLongEdge: edge)
    let recipe = try inspectRasterRecipe(agentData, input: fixture.url, label: label,
                                         expectedSchemaVersion: expectedSchemaVersion,
                                         expectedWhiteBalanceMode: expectedWhiteBalanceMode)
    try check(!FileManager.default.fileExists(atPath: guiOutput.path),
              "\(label): agent recipe Data API has no output side effect")
    try renderReference(engine, input: fixture.url, settings: settings, output: guiOutput, edge: edge, lut: lut)
    let cliRecipe = try rewriteOutput(recipe, output: cliOutput)
    try writeJSON(cliRecipe, to: recipeURL)
    let _ = try runCLI(context.cli, recipe: recipeURL)
    try comparePNGClose(guiOutput, cliOutput, "\(label) GUI/Agent CLI")

    let directOutput = context.root.appendingPathComponent("\(label)-direct.png")
    let direct = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    try renderReference(direct, input: fixture.url, settings: settings, output: directOutput, edge: edge, lut: lut)
    try comparePNG(guiOutput, directOutput, "\(label) GUI/CPU")

    let autoOutput = context.root.appendingPathComponent("\(label)-auto.png")
    let auto = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
    try renderReference(auto, input: fixture.url, settings: settings, output: autoOutput, edge: edge, lut: lut)
    try comparePNGClose(guiOutput, autoOutput, "\(label) GUI/Auto")
    try check(auto.lastBackend == SONY2FUJI_BACKEND_METAL,
              "\(label): Auto executes display raster on Metal GPU")

    let preview = context.root.appendingPathComponent("\(label)-preview.png")
    let envelope = try runCLI(context.cli, recipe: recipeURL, preview: preview, edge: edge)
    let result = try dictionary(envelope["result"], "CLI result")
    try check((result["quality"] as? String) == "exact" &&
              (result["long_edge"] as? NSNumber)?.intValue == edge,
              "\(label): exact preview reports the requested size")
    try comparePNGClose(guiOutput, preview, "\(label) exact preview")

    let forceOutput = context.root.appendingPathComponent("\(label)-force.png")
    let force = try RenderEngine(gpuMode: SONY2FUJI_GPU_FORCE)
    try renderReference(force, input: fixture.url, settings: settings, output: forceOutput, edge: edge, lut: lut)
    try check(force.lastBackend == SONY2FUJI_BACKEND_METAL,
              "\(label): forced GPU executes display raster on Metal backend")
    try comparePNGClose(guiOutput, forceOutput, "\(label) GUI/Force Metal")

    try assertMetadataAndThumbnail(fixture.url, output: guiOutput, label: label)
    return guiOutput
}

func runPersistence(_ context: RasterContext, input: URL, settings: Adjustments,
                            expected: URL, engine: RenderEngine) throws {
    let directory = context.root.appendingPathComponent("raster-edits")
    let store = try MacEditPersistence(directory: directory)
    try store.save(input, state: MacPhotoEditState(settings: settings, filmID: "raster", masterRecipeID: nil))
    let reopened = try MacEditPersistence(directory: directory)
    guard let restored = try reopened.state(for: input) else { throw fail("raster edit persistence returned no state") }
    try check(restored.settings == settings, "raster persistence restores all settings")
    let output = context.root.appendingPathComponent("raster-persisted.png")
    try renderReference(engine, input: input, settings: restored.settings, output: output, edge: 48)
    try comparePNG(expected, output, "raster persistence FINAL")
}

func runMixedBatch(_ context: RasterContext, raster: URL, expectedRaster: URL,
                           settings: Adjustments, engine: RenderEngine) throws {
    let directory = context.root.appendingPathComponent("raster-batch")
    let journal = MacBatchJournal(directory: context.root.appendingPathComponent("raster-batch-journal"))
    var job = MacBatchExportJob(source: context.raw, settings: settings, look: nil, lookName: "Raster")
    job.outputDirectory = directory
    job.format = .png
    job.longEdge = 48
    var rawItem = try MacBatchExportItem(url: context.raw)
    rawItem.selected = true
    var rasterItem = try MacBatchExportItem(url: raster)
    rasterItem.selected = true
    job.items = [rawItem, rasterItem]
    try journal.save(job)
    guard let frozen = try journal.load() else { throw fail("mixed batch journal did not reload") }
    try check(frozen.items.map(\.input) == [context.raw.standardizedFileURL, raster.standardizedFileURL] &&
              frozen.settings == settings && frozen.longEdge == 48,
              "mixed RAW+raster batch freezes both inputs and settings")
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    var calls = 0
    try MacBatchExportRunner.run(job: &job, journal: journal, scope: .unfinished, shouldCancel: { false }) {
        input, frozenSettings, _, output in
        calls += 1
        _ = try engine.render(input, settings: frozenSettings, lut: nil, edge: nil,
                              output: output, exportLongEdge: 48)
    }
    try check(calls == 2 && job.succeededCount == 2,
              "mixed RAW+raster batch publishes both frozen FINAL outputs")
    guard let rasterOutput = job.items.first(where: { $0.input == raster.standardizedFileURL })?.output else {
        throw fail("mixed batch did not publish a raster output")
    }
    try comparePNG(expectedRaster, rasterOutput, "mixed batch raster FINAL")
    try check(try OriginalFileIdentity(raster) == rasterItem.identity,
              "mixed batch leaves raster source identity unchanged")
}

func writeNonHDRJPEG(to url: URL, width: Int, height: Int) throws {
    var bytes = [UInt8](repeating: 0, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let idx = (y * width + x) * 4
            bytes[idx] = UInt8((x * 255) / max(1, width - 1))
            bytes[idx + 1] = UInt8((y * 255) / max(1, height - 1))
            bytes[idx + 2] = 128
            bytes[idx + 3] = 255
        }
    }
    let srgb = CGColorSpace(name: CGColorSpace.sRGB)!
    let bitmap = CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue).union(.byteOrder32Big)
    guard let ctx = CGContext(data: &bytes, width: width, height: height, bitsPerComponent: 8,
                              bytesPerRow: width * 4, space: srgb, bitmapInfo: bitmap),
          let cgImage = ctx.makeImage(),
          let dest = CGImageDestinationCreateWithURL(url as CFURL, "public.jpeg" as CFString, 1, nil) else {
        throw fail("Cannot create non-HDR JPEG fixture")
    }
    CGImageDestinationAddImage(dest, cgImage, [kCGImageDestinationLossyCompressionQuality: 0.9] as CFDictionary)
    guard CGImageDestinationFinalize(dest) else {
        throw fail("Cannot finalize non-HDR JPEG fixture")
    }
}

func testWBProbeFollowsDisplayedEdge(_ context: RasterContext, engine: RenderEngine) throws {
    let center = CGPoint(x: 0.5, y: 0.5)
    let fit = try engine.sampleWBProbe(context.raw, settings: Adjustments(), lut: nil, edge: 512,
                                       interactive: false, point: center)
    let actual = try engine.sampleWBProbe(context.raw, settings: Adjustments(), lut: nil, edge: 512, probeEdge: 65535,
                                          interactive: false, point: center)
    try check(fit.availability == SONY2FUJI_WB_PROBE_AVAILABLE && fit.validPixelCount > 9,
              "RAW WB probe on a fitted preview averages the block under the cursor (\(fit.validPixelCount) pixels)")
    try check(actual.availability == SONY2FUJI_WB_PROBE_AVAILABLE && (1...9).contains(actual.validPixelCount),
              "RAW WB probe at 100% samples the 3x3 source pixels under the cursor (\(actual.validPixelCount) pixels)")
}

func testNonHDRRasterPreviewDownsampling(in root: URL) throws {
    let jpeg = root.appendingPathComponent("sdr-2000x1500.jpg")
    try writeNonHDRJPEG(to: jpeg, width: 2000, height: 1500)

    let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
    let preview = try engine.render(jpeg, settings: Adjustments(), lut: nil, edge: 256)!
    try check(max(preview.image.width, preview.image.height) == 256,
              "non-HDR SDR preview output is bounded")
    try check(engine.cachedRasterBytes > 0 && engine.cachedRasterBytes <= 256 * 256 * 4,
              "non-HDR SDR preview does not retain full-resolution raster (\(engine.cachedRasterBytes) bytes)")
    try check(preview.nativeWidth == 2000 && preview.nativeHeight == 1500,
              "non-HDR SDR preview preserves native dimensions")

    var settings = Adjustments()
    settings.geometry = GeometrySettings()
    settings.geometry?.quarterTurns = 1
    settings.geometry?.cropWidth = 0.5
    let cropped = try engine.render(jpeg, settings: settings, lut: nil, edge: 256)!
    try check(cropped.nativeWidth == 1500 / 2 && cropped.nativeHeight == 2000,
              "non-HDR SDR proxy computes native crop bounds from original dimensions")

    let thumbPreview = try engine.render(jpeg, settings: Adjustments(), lut: nil,
                                         edge: MasterRecipePreviewPlan.thumbnailLongEdge)!
    try check(thumbPreview.nativeWidth == 2000 && thumbPreview.nativeHeight == 1500,
              "non-HDR SDR thumbnail preview preserves native dimensions")

    let final = try engine.render(jpeg, settings: Adjustments(), lut: nil, edge: nil)!
    try check(final.image.width == 2000 && final.image.height == 1500 && final.isFullResolution,
              "non-HDR FINAL rendering does not reuse SDR preview proxy")
    try check(engine.cachedRasterBytes == 2000 * 1500 * 4,
              "non-HDR FINAL rendering caches full-res buffer (\(engine.cachedRasterBytes) bytes)")

    let ev = try engine.autoExposure(jpeg, settings: Adjustments())
    try check(ev.isFinite && (-4...4).contains(ev),
              "non-HDR autoExposure returns valid value")
    try check(engine.cachedRasterBytes > 0 && engine.cachedRasterBytes <= 1280 * 1280 * 4,
              "non-HDR autoExposure after FINAL invalidates full-resolution raster cache (\(engine.cachedRasterBytes) bytes)")
    print("PASS Mac non-HDR SDR preview downsampling, cropped native bounds, and FINAL -> autoExposure cache invalidation")
}

@main
struct RasterRenderTests {
    static func main() throws {
        let arguments = CommandLine.arguments
        guard arguments.count >= 3 else {
            throw fail("usage: RasterRenderTests INPUT_RAW CLI")
        }
        let contextRoot = URL(fileURLWithPath: FileManager.default.temporaryDirectory.path)
            .appendingPathComponent("rawlab-raster-\(UUID())")
        try FileManager.default.createDirectory(at: contextRoot, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: contextRoot) }
        let context = RasterContext(root: contextRoot,
                                    cli: URL(fileURLWithPath: arguments[2]).standardizedFileURL,
                                    raw: URL(fileURLWithPath: arguments[1]).standardizedFileURL)
        guard FileManager.default.isReadableFile(atPath: context.raw.path) else {
            throw fail("input RAW is unreadable")
        }
        guard FileManager.default.isExecutableFile(atPath: context.cli.path) else {
            throw fail("CLI is not executable")
        }
        let rawIdentity = try OriginalFileIdentity(context.raw)
        let fixtures = try makeFixtures(in: contextRoot)
        guard let primary = fixtures.first(where: { $0.label == "png" }) else {
            throw fail("PNG fixture was not generated")
        }
        let primaryIdentity = try OriginalFileIdentity(primary.url)
        let cpu = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        try assertMacFailureSemantics(context, raster: primary.url, engine: cpu)
        try assertNeutralNoDoubleGamma(primary.url, primary.label, engine: cpu, root: contextRoot)
        try runRejectedRasterCases(context, engine: cpu)
        try testNonHDRRasterPreviewDownsampling(in: contextRoot)
        try testWBProbeFollowsDisplayedEdge(context, engine: cpu)
        let settings = mixedSettings()
        var outputs: [String: URL] = [:]
        for fixture in fixtures {
            outputs[fixture.label] = try runRasterCase(context, fixture: fixture, engine: cpu, settings: settings)
        }
        var master = settings
        master.applyMasterRecipe(.hamadaDaylightV2)
        let masterLUT = MasterRecipe.hamadaDaylightV2.lutURL()
        for strength in [0.0, 0.5, 1.0, 2.0] {
            master.strength = strength
            let fixture = RasterFixture(url: primary.url, label: "png-master-\(Int(strength * 100))", oriented: primary.oriented)
            let expectedWBMode = (strength > 0 && abs(master.recipeOverlay?.tint ?? 0) > 1e-6) ? "relative" : "none"
            _ = try runRasterCase(context, fixture: fixture, engine: cpu, settings: master, lut: masterLUT,
                                  expectedSchemaVersion: 20, expectedWhiteBalanceMode: expectedWBMode)
        }
        if let primaryOutput = outputs[primary.label] {
            try expectProtectedAliases(context, input: primary.url, settings: settings, engine: cpu, label: primary.label)
            try runPersistence(context, input: primary.url, settings: settings,
                               expected: primaryOutput, engine: cpu)
            var chroma = chromaSettings(from: settings)
            chroma.geometry = nil
            let chromaFixture = RasterFixture(url: primary.url, label: "png-chroma", oriented: primary.oriented)
            let chromaOutput = try runRasterCase(context, fixture: chromaFixture, engine: cpu, settings: chroma)
            try check(pixelData(try image(chromaOutput)) != pixelData(try image(primaryOutput)),
                      "PNG: legacy display-chroma denoise changes the FINAL pixels")
            try runMixedBatch(context, raster: primary.url, expectedRaster: primaryOutput,
                              settings: settings, engine: cpu)
        }
        try check(try OriginalFileIdentity(context.raw) == rawIdentity,
                  "input RAW identity remains unchanged after raster runs")
        try check(try OriginalFileIdentity(primary.url) == primaryIdentity,
                  "primary raster identity remains unchanged after raster runs")
        print("PASS: raster GUI/Agent/Batch/Persist, metadata, thumbnails, geometry and source protection")
    }
}
