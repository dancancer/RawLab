import RawLabKit
import Foundation
import ImageIO

@main struct RenderedDNGExportTests {
    static func main() throws {
        let input = URL(fileURLWithPath: CommandLine.arguments[1])
        let output = URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true)
        let lut = CommandLine.arguments.count > 3 ? URL(fileURLWithPath: CommandLine.arguments[3]) : nil
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        let original = try OriginalFileIdentity(input)
        let longEdges: [Int?]
        if let value = ProcessInfo.processInfo.environment["RAWLAB_DNG_TEST_LONG_EDGE"] {
            guard let edge = Int(value), (1...65535).contains(edge) else {
                throw RenderError.failed("Invalid RAWLAB_DNG_TEST_LONG_EDGE")
            }
            longEdges = [edge]
        } else {
            longEdges = [nil, 1536]
        }
        var settings = Adjustments()
        settings.exposure = 0.35
        settings.whiteBalanceMode = .custom
        settings.temperature = 5400; settings.tint = 12
        settings.strength = 0.7
        settings.contrast = 1.17; settings.highlights = 0.15; settings.shadows = 0.20
        settings.toneCurve = 0.12; settings.saturation = 1.08; settings.sharpening = 0.25
        settings.setHSL(.hue, channel: 1, value: 12)
        settings.setHSL(.saturation, channel: 5, value: -20)
        settings.setEffect(.vignetteAmount, to: -35)
        settings.setEffect(.grainAmount, to: 25)
        settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 25, chroma: 46, coarse: 50)
        try JSONEncoder().encode(settings).write(to: output.appendingPathComponent("settings.json"))

        let modes: [(String, sony2fuji_gpu_mode, ProcessingIdentity)] = [
            ("cpu", SONY2FUJI_GPU_OFF, .current),
            ("auto", SONY2FUJI_GPU_AUTO, .current),
            ("metal", SONY2FUJI_GPU_FORCE, .legacy),
        ]
        for (name, mode, processing) in modes {
            let engine = try RenderEngine(gpuMode: mode)
            var modeSettings = settings
            modeSettings.processing = processing
            for longEdge in longEdges {
                let label = name + (longEdge.map { "-\($0)" } ?? "-native")
                let png = output.appendingPathComponent(label + ".png")
                let dng = output.appendingPathComponent(label + ".dng")
                _ = try engine.render(input, settings: modeSettings, lut: lut, edge: nil,
                                      output: png, exportLongEdge: longEdge)
                _ = try engine.render(input, settings: modeSettings, lut: lut, edge: nil,
                                      output: dng, exportLongEdge: longEdge)
                guard let dngSource = CGImageSourceCreateWithURL(dng as CFURL, nil),
                      let dngImage = CGImageSourceCreateImageAtIndex(dngSource, 0, nil),
                      let pngSource = CGImageSourceCreateWithURL(png as CFURL, nil),
                      let pngImage = CGImageSourceCreateImageAtIndex(pngSource, 0, nil),
                      dngImage.width == pngImage.width, dngImage.height == pngImage.height else {
                    throw RenderError.failed("System ImageIO cannot decode the rendered DNG at the PNG dimensions")
                }
                if mode == SONY2FUJI_GPU_FORCE, engine.lastBackend != SONY2FUJI_BACKEND_METAL {
                    throw RenderError.failed("DNG export did not execute Metal")
                }
                if mode == SONY2FUJI_GPU_AUTO {
                    guard engine.lastBackend == SONY2FUJI_BACKEND_METAL else {
                        throw RenderError.failed("DNG Auto export did not execute Metal")
                    }
                }
                var job = MacBatchExportJob(source: input, settings: modeSettings, look: lut, lookName: label)
                job.format = .renderedDNG; job.outputDirectory = output; job.longEdge = longEdge
                var item = try MacBatchExportItem(url: input); item.selected = true; job.items = [item]
                let journal = MacBatchJournal(directory: output.appendingPathComponent(label + "-journal"))
                try MacBatchExportRunner.run(job: &job, journal: journal, scope: .unfinished,
                                         shouldCancel: { false }) { source, frozen, look, destination in
                    _ = try engine.render(source, settings: frozen, lut: look, edge: nil,
                                          output: destination, exportLongEdge: longEdge)
                }
                guard job.succeededCount == 1, let batch = job.items[0].output,
                      try Data(contentsOf: dng) == Data(contentsOf: batch) else {
                    throw RenderError.failed("Single and batch DNG differ")
                }
                guard try OriginalFileIdentity(input) == original else {
                    throw RenderError.failed("Original RAW changed")
                }
                print("PASS: \(label), ImageIO decode, single/batch exact DNG match, original unchanged")
            }
        }
        // atmosphere（clarity/dehaze）已准入 Metal GPU；Auto DNG 导出走 Metal 并与 CPU 在显示容差内一致。
        var atmosphereSettings = settings
        atmosphereSettings.clarity = 15
        let cpuEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let autoEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
        let atmosphereCPU = output.appendingPathComponent("atmosphere-cpu-1536.dng")
        let atmosphereAuto = output.appendingPathComponent("atmosphere-auto-1536.dng")
        _ = try cpuEngine.render(input, settings: atmosphereSettings, lut: lut, edge: nil,
                                 output: atmosphereCPU, exportLongEdge: 1536)
        _ = try autoEngine.render(input, settings: atmosphereSettings, lut: lut, edge: nil,
                                  output: atmosphereAuto, exportLongEdge: 1536)
        func displayBytes(_ url: URL) throws -> (Int, Int, [UInt8]) {
            guard let source = CGImageSourceCreateWithURL(url as CFURL, nil),
                  let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else {
                throw RenderError.failed("Cannot decode rendered DNG: \(url.lastPathComponent)")
            }
            var pixels = [UInt8](repeating: 0, count: image.width * image.height * 4)
            pixels.withUnsafeMutableBytes { buffer in
                let context = CGContext(data: buffer.baseAddress, width: image.width, height: image.height,
                    bitsPerComponent: 8, bytesPerRow: image.width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
                context.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
            }
            return (image.width, image.height, pixels)
        }
        let (cw, ch, cPixels) = try displayBytes(atmosphereCPU)
        let (aw, ah, aPixels) = try displayBytes(atmosphereAuto)
        let atmosphereDelta = zip(aPixels, cPixels).map { abs(Int($0) - Int($1)) }.max() ?? 0
        guard autoEngine.lastBackend == SONY2FUJI_BACKEND_METAL,
              aw == cw, ah == ch, atmosphereDelta <= 2 else {
            throw RenderError.failed("DNG Auto atmosphere Metal export mismatch (backend=\(autoEngine.lastBackend), max=\(atmosphereDelta))")
        }
        print("PASS: atmosphere DNG Auto executes on Metal and matches CPU (max \(atmosphereDelta)/255)")
        // 陡峭自定义曲线（3 * dy / dx = 30 > 16）超出 GPU Bezier 导数上限，Auto 须诚实回退 CPU 且独立会话与 OFF 逐字节一致。
        var fallbackSettings = atmosphereSettings
        fallbackSettings.curveSettings = .identity.inserting(x: 0.05, y: 0.5)
        let fallbackCPU = output.appendingPathComponent("fallback-cpu-1536.dng")
        let fallbackAuto = output.appendingPathComponent("fallback-auto-1536.dng")
        let fallbackCpuEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_OFF)
        let fallbackAutoEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO)
        _ = try fallbackCpuEngine.render(input, settings: fallbackSettings, lut: lut, edge: nil,
                                         output: fallbackCPU, exportLongEdge: 1536)
        _ = try fallbackAutoEngine.render(input, settings: fallbackSettings, lut: lut, edge: nil,
                                          output: fallbackAuto, exportLongEdge: 1536)
        guard fallbackAutoEngine.lastBackend == SONY2FUJI_BACKEND_CPU,
              try Data(contentsOf: fallbackAuto) == Data(contentsOf: fallbackCPU) else {
            throw RenderError.failed("DNG Auto steep-curve fallback did not match CPU (backend=\(fallbackAutoEngine.lastBackend))")
        }
        print("PASS: steep-curve DNG Auto fallback matches CPU bytes exactly")
        let forceEngine = try RenderEngine(gpuMode: SONY2FUJI_GPU_FORCE)
        let forceRejected = output.appendingPathComponent("fallback-force-1536.dng")
        do {
            _ = try forceEngine.render(input, settings: fallbackSettings, lut: lut, edge: nil,
                                       output: forceRejected, exportLongEdge: 1536)
            throw RenderError.failed("DNG Force accepted unsupported steep curve")
        } catch RenderError.failed(let message) {
            guard message == "当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。",
                  !FileManager.default.fileExists(atPath: forceRejected.path) else {
                throw RenderError.failed("Unexpected DNG Force rejection: \(message)")
            }
        }
        print("PASS: steep-curve DNG Force rejected without publishing file")
    }
}
