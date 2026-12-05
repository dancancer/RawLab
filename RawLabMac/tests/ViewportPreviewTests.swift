import RawLabKit
import AppKit
import ImageIO
import Combine
import Observation

@main
struct ViewportPreviewTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError("FAIL: \(message)") }
        print("PASS: \(message)")
    }

    static func pixels(_ image: CGImage) -> Data {
        image.dataProvider!.data! as Data
    }

    static func main() throws {
        let raw = URL(fileURLWithPath: CommandLine.arguments[1])
        let lut = URL(fileURLWithPath: CommandLine.arguments[2])
        let output = URL(fileURLWithPath: CommandLine.arguments[3])
        if CommandLine.arguments.contains("--model-only") {
            try modelChecks(raw: raw, lut: lut, output: output)
            if let index = CommandLine.arguments.firstIndex(of: "--hdr-reference"),
               CommandLine.arguments.indices.contains(index + 1) {
                hdrChecks(url: URL(fileURLWithPath: CommandLine.arguments[index + 1]), output: output)
            }
            return
        }
        try atmosphereChecks(raw: raw, output: output)
        if CommandLine.arguments.contains("--atmosphere-only") { return }
        let cpu = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let metal = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
        var detail = Adjustments()
        detail.exposure = 0.35; detail.sharpening = 1.0
        detail.setEffect(.vignetteAmount, to: -35)
        detail.setEffect(.grainAmount, to: 45)
        var wavelet = detail
        wavelet.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 65, chroma: 72, coarse: 100)
        var chroma = detail
        chroma.chromaNoiseReduction = 2

        for (name, settings) in [("detail-effects", detail), ("wavelet-effects", wavelet), ("chroma-effects", chroma)] {
            let exact = try cpu.render(raw, settings: settings, lut: lut, edge: 1200)!
            let proxy = try cpu.render(raw, settings: settings, lut: lut, edge: 1200, viewportPreview: true)!
            check(max(proxy.image.width, proxy.image.height) == 1200 && !proxy.isFullResolution,
                  "\(name): viewport dimensions are bounded")
            check(proxy.baselineEV == exact.baselineEV && proxy.asShotWhiteBalance == exact.asShotWhiteBalance,
                  "\(name): exposure and camera WB metadata survive reduction")
            let accelerated = try metal.render(raw, settings: settings, lut: lut, edge: 1200, viewportPreview: true)!
            check(metal.lastBackend == SONY2FUJI_BACKEND_METAL, "\(name): Auto completes display processing on Metal")
            let a = pixels(proxy.image), b = pixels(accelerated.image)
            let difference = zip(a, b).map { abs(Int($0) - Int($1)) }
            check(difference.max()! <= 4 && Double(difference.reduce(0, +)) / Double(difference.count) < 0.5,
                  "\(name): viewport CPU/Metal pixels agree")
            _ = try cpu.render(raw, settings: settings, lut: lut, edge: 768, viewportPreview: true)
            let restored = try cpu.render(raw, settings: settings, lut: lut, edge: 1200)!
            check(pixels(restored.image) == pixels(exact.image),
                  "\(name): smaller proxies cannot contaminate exact rendering")
            var times: [String: Double] = [:]
            for viewport in [false, true] {
                _ = try metal.render(raw, settings: settings, lut: lut, edge: 1200, viewportPreview: viewport)
                var samples: [Double] = []
                for ev in [0.1, 0.2, 0.3] {
                    var adjusted = settings; adjusted.exposure = ev
                    let start = ProcessInfo.processInfo.systemUptime
                    _ = try metal.render(raw, settings: adjusted, lut: lut, edge: 1200, viewportPreview: viewport)
                    samples.append((ProcessInfo.processInfo.systemUptime - start) * 1000)
                }
                times[viewport ? "viewport" : "exact"] = samples.sorted()[1]
            }
            print(String(format: "BENCH %@: exact %.1f ms, viewport %.1f ms, %.2fx", name,
                         times["exact"]!, times["viewport"]!, times["exact"]! / times["viewport"]!))
        }

        for ext in ["jpg", "png"] {
            let exact = output.appendingPathComponent("exact.\(ext)")
            let afterProxy = output.appendingPathComponent("after-proxy.\(ext)")
            _ = try metal.render(raw, settings: detail, lut: lut, edge: nil, output: exact, exportLongEdge: 1200)
            _ = try metal.render(raw, settings: detail, lut: lut, edge: 768, viewportPreview: true)
            _ = try metal.render(raw, settings: detail, lut: lut, edge: nil, output: afterProxy,
                                 exportLongEdge: 1200, viewportPreview: true)
            let before = CGImageSourceCreateWithURL(exact as CFURL, nil)!
            let after = CGImageSourceCreateWithURL(afterProxy as CFURL, nil)!
            let a = CGImageSourceCreateImageAtIndex(before, 0, nil)!
            let b = CGImageSourceCreateImageAtIndex(after, 0, nil)!
            check(pixels(a) == pixels(b), "\(ext): export pixels are unchanged after viewport previews")
            if ext == "png" { check(a.bitsPerComponent == 16, "PNG export remains sixteen-bit") }
        }
        try denoiseExportChecks(raw: raw, lut: lut, output: output, engine: metal)
        try interactiveWhiteBalanceChecks(raw: raw, lut: lut)
        try modelChecks(raw: raw, lut: lut, output: output)
    }

    private static func maxChannelDiff(_ a: CGImage, _ b: CGImage) -> Int {
        let pa = [UInt8](pixels(a)), pb = [UInt8](pixels(b))
        guard pa.count == pb.count else { return Int.max }
        return zip(pa, pb).reduce(0) { max($0, abs(Int($1.0) - Int($1.1))) }
    }

    static func atmosphereChecks(raw: URL, output: URL) throws {
        for clarity in [-100.0, 100.0] {
            let engine = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
            var settings = Adjustments()
            settings.atmosphere = AtmosphereSettings(clarity: clarity, dehaze: 60)
            settings.exposureMode = .scene
            settings.whiteBalanceMode = .custom
            settings.set(.temperature, to: 8000)
            let exact = try engine.render(raw, settings: settings, lut: nil, edge: 768)!
            let settled = try engine.render(raw, settings: settings, lut: nil, edge: 768, viewportPreview: true)!
            let interactive = try engine.render(raw, settings: settings, lut: nil, edge: 768,
                                                 interactive: true, viewportPreview: true)!
            check(engine.lastBackend == SONY2FUJI_BACKEND_METAL, "atmosphere Auto reports Metal")
            check(max(interactive.image.width, interactive.image.height) == 768,
                  "interactive atmosphere uses viewport dimensions")
            check(interactive.nativeWidth == exact.nativeWidth && interactive.nativeHeight == exact.nativeHeight &&
                  settled.nativeWidth == exact.nativeWidth && settled.nativeHeight == exact.nativeHeight,
                  "atmosphere viewport retains full RAW native metadata with custom WB")
            check(pixels(interactive.image) == pixels(settled.image), "interactive and settled atmosphere use the same reduced source")
            let restored = try engine.render(raw, settings: settings, lut: nil, edge: 768)!
            let exactDiff = maxChannelDiff(restored.image, exact.image)
            check((restored.gpuSurface != nil) == (exact.gpuSurface != nil) ? exactDiff == 0 : exactDiff <= 1,
                  "atmosphere viewport does not contaminate exact RAW")
            let a = output.appendingPathComponent("atmosphere-\(clarity)-fresh.png")
            let b = output.appendingPathComponent("atmosphere-\(clarity)-viewport.png")
            let fresh = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
            _ = try fresh.render(raw, settings: settings, lut: nil, edge: nil, output: a, exportLongEdge: 768)
            _ = try engine.render(raw, settings: settings, lut: nil, edge: 512, interactive: true, viewportPreview: true)
            _ = try engine.render(raw, settings: settings, lut: nil, edge: nil, output: b,
                                  interactive: true, exportLongEdge: 768, viewportPreview: true)
            let ia = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(a as CFURL, nil)!, 0, nil)!
            let ib = CGImageSourceCreateImageAtIndex(CGImageSourceCreateWithURL(b as CFURL, nil)!, 0, nil)!
            check(ia.bitsPerComponent == 16 && pixels(ia) == pixels(ib), "atmosphere FINAL PNG16 survives viewport history")
        }
    }

    static func denoiseExportChecks(raw: URL, lut: URL, output: URL, engine: RenderEngine) throws {
        var settings = Adjustments()
        settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 40, chroma: 46, coarse: 50)
        _ = try engine.render(raw, settings: settings, lut: lut, edge: 768, viewportPreview: true)
        _ = try engine.render(raw, settings: settings, lut: lut, edge: 1280, viewportPreview: true)
        settings.setDenoiseParameter(.chroma, to: 72)
        settings.setDenoiseParameter(.coarse, to: 100)
        settings.whiteBalanceMode = .custom
        settings.set(.temperature, to: 8000)
        settings.exposure = -0.25
        _ = try engine.render(raw, settings: settings, lut: lut, edge: 832,
                              interactive: true, viewportPreview: true)
        let reference = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
        let native = try reference.render(raw, settings: settings, lut: lut, edge: nil)!
        check(native.isFullResolution, "denoise reference uses native processing")
        let denoised = try reference.render(raw, settings: settings, lut: lut, edge: 512)!
        var off = settings; off.setDenoiseEnabled(false)
        let unfiltered = try reference.render(raw, settings: off, lut: lut, edge: 512)!
        check(pixels(denoised.image) != pixels(unfiltered.image), "export fixture exercises an applied denoise filter")
        for ext in ["jpg", "png"] {
            let expected = output.appendingPathComponent("denoise-native-reference.\(ext)")
            let actual = output.appendingPathComponent("denoise-native-after-proxy.\(ext)")
            _ = try reference.render(raw, settings: settings, lut: lut, edge: nil, output: expected)
            _ = try engine.render(raw, settings: settings, lut: lut, edge: nil, output: actual,
                                  interactive: true, viewportPreview: true)
            let before = CGImageSourceCreateWithURL(expected as CFURL, nil)!
            let after = CGImageSourceCreateWithURL(actual as CFURL, nil)!
            let a = CGImageSourceCreateImageAtIndex(before, 0, nil)!
            let b = CGImageSourceCreateImageAtIndex(after, 0, nil)!
            check(a.width == native.image.width && a.height == native.image.height &&
                  b.width == a.width && b.height == a.height,
                  "\(ext): denoise export retains native dimensions after viewport and WB changes")
            check(pixels(a) == pixels(b), "\(ext): denoise native export matches an independent exact session")
            if ext == "png" { check(b.bitsPerComponent == 16, "denoise native PNG remains sixteen-bit") }
            _ = try engine.render(raw, settings: settings, lut: lut, edge: 640, viewportPreview: true)
        }
    }

    static func interactiveWhiteBalanceChecks(raw: URL, lut: URL) throws {
        for exposureMode in [ExposureMode.scene, .preview] {
            let cpu = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
            let metal = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
            let reference = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
            var settings = Adjustments()
            settings.exposureMode = exposureMode
            settings.whiteBalanceMode = .custom
            settings.set(.temperature, to: 8000)
            settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 65, chroma: 72, coarse: 100)
            let proxy = try cpu.render(raw, settings: settings, lut: lut, edge: 1200,
                                       interactive: true, viewportPreview: true)!
            let accelerated = try metal.render(raw, settings: settings, lut: lut, edge: 1200,
                                             interactive: true, viewportPreview: true)!
            let differences = zip(pixels(proxy.image), pixels(accelerated.image)).map { abs(Int($0) - Int($1)) }
            check(differences.max()! <= 4, "\(exposureMode): half-size RAW + viewport CPU/Metal pixels agree")
            let released = try cpu.render(raw, settings: settings, lut: lut, edge: 1200)!
            let exact = try reference.render(raw, settings: settings, lut: lut, edge: 1200)!
            check(pixels(released.image) == pixels(exact.image), "\(exposureMode): half-size viewport cache cannot serve exact release")
        }
    }

    static func modelChecks(raw: URL, lut: URL, output: URL) throws {
        let model = EditorModel(lookDirectory: output.appendingPathComponent("looks"),
                                editDirectory: output.appendingPathComponent("edits"),
                                batchDirectory: output.appendingPathComponent("batch"))
        model.films = [Film(name: "PROVIA", url: lut)]
        model.updatePreviewLongEdge(832)
        model.open(raw)
        wait("initial viewport-sized model preview") { !model.busy && model.result?.image.width == 832 }
        model.selectedFilmID = lut.path
        let original = model.neutral!.image
        model.settings.sharpening = 1.0
        model.settings.setEffect(.grainAmount, to: 45)
        wait("numeric and effects changes use the viewport") { !model.busy && model.result?.image.width == 832 }
        let engine = try RenderEngine()
        let expected = try engine.render(raw, settings: model.settings, lut: lut, edge: 832, viewportPreview: true)!
        let modelDiff = maxChannelDiff(model.result!.image, expected.image)
        check((model.result!.gpuSurface != nil) == (expected.gpuSurface != nil) ? modelDiff == 0 : modelDiff <= 1,
              "model requests the reduced-source pipeline")
        model.updatePreviewLongEdge(1600)
        wait("viewport resizing refreshes the preview") { !model.busy && model.result?.image.width == 1600 }
        model.updatePreviewLongEdge(768)
        model.updatePreviewLongEdge(1280)
        model.updatePreviewLongEdge(960)
        wait("rapid window resizing settles at the latest dimensions") { !model.busy && model.result?.image.width == 960 }
        let resized = try engine.render(raw, settings: model.settings, lut: lut, edge: 960, viewportPreview: true)!
        let resizedDiff = maxChannelDiff(model.result!.image, resized.image)
        check((model.result!.gpuSurface != nil) == (resized.gpuSurface != nil) ? resizedDiff == 0 : resizedDiff <= 1,
              "resizing retains current settings and publishes the latest size")
        model.updatePreviewLongEdge(1600)
        wait("expanding the window rebuilds a larger preview") { !model.busy && model.result?.image.width == 1600 }
        final class ResizeBox: @unchecked Sendable { var frames: [Int] = []; var observing = true }
        let resizeBox = ResizeBox()
        func observeResultResize() {
            withObservationTracking {
                _ = model.result
            } onChange: {
                DispatchQueue.main.async {
                    guard resizeBox.observing else { return }
                    if let frame = model.result {
                        resizeBox.frames.append(max(frame.pixelWidth, frame.pixelHeight))
                    }
                    observeResultResize()
                }
            }
        }
        observeResultResize()
        model.setInteracting(true)
        model.updatePreviewLongEdge(1280)
        model.updatePreviewLongEdge(960)
        model.updatePreviewLongEdge(832)
        wait("window resizing during a drag publishes the latest viewport") {
            model.status.hasPrefix("交互预览") && model.result?.pixelWidth == 832
        }
        resizeBox.observing = false
        check(!resizeBox.frames.isEmpty && resizeBox.frames.allSatisfy { $0 == 832 },
              "in-flight interactive results at obsolete window sizes are discarded")
        model.setInteracting(false)
        wait("resized drag settles without extra full-image work") { !model.busy && model.result?.pixelWidth == 832 }
        model.updatePreviewLongEdge(1600)
        wait("viewport size can grow again after a drag") { !model.busy && model.result?.pixelWidth == 1600 }
        let fittedImage = model.result!.image
        model.fullResolution = true
        wait("100 percent renders tiled ROI detail while keeping base preview bounded") {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty && model.detailTileCacheCount > 0
        }
        check(model.result!.pixelWidth == 1600 && !model.result!.isFullResolution,
              "100 percent inspection keeps base canvas bounded rather than untiled full-res")
        let cachedTileBytes = model.detailTileCacheBytes
        check(cachedTileBytes > 0, "ViewportTileCache records non-zero cached tile bytes in 1:1 mode")
        model.fullResolution = false
        wait("returning to fit clears detail overlay and restores fitted preview") {
            !model.busy && model.detailTiles.isEmpty && model.result?.pixelWidth == 1600
        }
        check(model.result!.image === fittedImage, "fit reuses its completed pixels after 1:1 inspection")
        model.fullResolution = true
        wait("returning to 100 percent restores detail tiles from ViewportTileCache") {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty
        }
        model.setInteracting(true)
        model.settings.exposure = 0.75
        wait("pixel-mode adjustments publish a bounded proxy") {
            model.status.hasPrefix("交互预览") && model.result?.pixelWidth == 1600
        }
        model.setInteracting(false)
        wait("pixel-mode release refreshes detail tiles with exact settings") {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty
        }
        let tile = model.detailTiles[0]
        let expectedTile = try engine.renderViewportTile(raw, settings: model.settings, lut: lut,
                                                         normalizedRect: tile.normalizedRect,
                                                         maxOutputLongEdge: ViewportNative.defaultTileSize)
        check(pixels(tile.cgImage!) == pixels(expectedTile.image), "100 percent detail tile matches exact ROI render")
        check(model.neutral!.image === original, "original baseline stays immutable across viewport and settings changes")
        model.fullResolution = false
        wait("fit returns to the bounded preview") { !model.busy && model.result?.pixelWidth == 1600 && model.detailTiles.isEmpty }
        model.settings.setDenoiseEnabled(true)
        wait("denoise prepares a stable viewport proxy") { !model.busy && model.result?.pixelWidth == 1600 }
        model.updatePreviewLongEdge(832)
        model.updatePreviewLongEdge(1280)
        model.updatePreviewLongEdge(960)
        check(model.renderPreviewLongEdge == 1600 && model.previewLongEdge == 960 && model.busy,
              "a resize burst holds the denoised proxy edge and blocks export until settled")
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        check(model.renderPreviewLongEdge == 1600, "denoise does not rebuild for intermediate resize dimensions")
        model.updatePreviewLongEdge(1280)
        model.updatePreviewLongEdge(960)
        RunLoop.main.run(until: Date().addingTimeInterval(0.12))
        check(model.renderPreviewLongEdge == 1600 && model.busy && !model.canApplySettings,
              "cancelled resize timers cannot commit the latest edge before its quiet period")
        model.setInteracting(true)
        model.settings.exposure = -0.25
        wait("resize settles at the latest edge even while editing") { model.result?.pixelWidth == 960 }
        model.setInteracting(false)
        wait("resized denoise preview becomes export-ready") { !model.busy && model.result?.pixelWidth == 960 }
        let denoised = try engine.render(raw, settings: model.settings, lut: lut, edge: 960, viewportPreview: true)!
        let denoisedDiff = maxChannelDiff(model.result!.image, denoised.image)
        check((model.result!.gpuSurface != nil) == (denoised.gpuSurface != nil) ? denoisedDiff == 0 : denoisedDiff <= 1,
              "resize stabilization retains exact current settings at the committed proxy size")
        model.updatePreviewLongEdge(832)
        model.fullResolution = true
        wait("100 percent cancels pending proxy resize work") { !model.busy && !model.detailLoading && !model.detailTiles.isEmpty }
        model.reclaimPreviewCaches()
        check(model.detailTileCacheCount == 0 && model.detailTileCacheBytes == 0 && model.detailTiles.isEmpty,
              "memory pressure / reclaim clears Mac ViewportTileCache cleanly")
        check(model.error == nil, "editor finishes without rendering errors")
    }

    static func hdrChecks(url: URL, output: URL) {
        let model = EditorModel(lookDirectory: output.appendingPathComponent("hdr-looks"),
                                editDirectory: output.appendingPathComponent("hdr-edits"),
                                batchDirectory: output.appendingPathComponent("hdr-batch"))
        model.updatePreviewLongEdge(320)
        model.open(url)
        wait("initial HDR import publishes its fitted pair") {
            !model.importing && !model.busy && model.result?.hdr?.width == 320
        }
        let fit = model.result!.hdr
        model.fullResolution = true
        wait("first HDR native-size preview develops a larger pair") { !model.busy && (model.result?.hdr?.width ?? 0) > 320 }
        let native = model.result!.hdr
        model.fullResolution = false
        wait("return to HDR Fit completes") { !model.busy && model.result?.hdr?.width == 320 }
        check(model.result?.hdr === fit, "HDR Fit reuses the imported pair")
        model.fullResolution = true
        wait("return to HDR native size completes") { !model.busy && (model.result?.hdr?.width ?? 0) > 320 }
        check(model.result?.hdr === native, "HDR native size reuses the completed pair")
        let reference = model.neutral?.hdr
        model.settings.hdr?.exposure = 0.5
        wait("HDR exposure edit completes") { !model.busy && model.result?.hdr !== native }
        check(reference != nil && model.neutral?.hdr === reference, "HDR color edits reuse the unchanged neutral pair")
    }

    static func wait(_ name: String, condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(120)
        while Date() < deadline {
            if condition() { print("PASS: \(name)"); return }
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        fatalError("FAIL: timed out waiting for \(name)")
    }
}
