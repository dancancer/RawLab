import RawLabKit
import RawLabNative
import RawLabNativeTypes
import AppKit
import Foundation
import Observation

struct ProbeOutput: Encodable {
    var ok: Bool
    var command: String
    var message: String? = nil
    var width: Int? = nil
    var height: Int? = nil
    var backend: String? = nil
    var supports_include_clipping: Bool? = nil
    var clipping_nil_when_disabled: Bool? = nil
    var clipping_present_when_enabled: Bool? = nil
    var histogram_sum: Double? = nil
    var shadows: Double? = nil
    var highlights: Double? = nil
    var is_observable: Bool? = nil
    var is_observable_object: Bool? = nil
    var published_count: Int? = nil
    var unrelated_on_change_fired: Bool? = nil
    var exposure_on_change_fired: Bool? = nil
    var tile_cache_total_bytes: Int? = nil
    var tile_cache_count: Int? = nil
    var tile_cache_evicted_count: Int? = nil
    var batch_succeeded_count: Int? = nil
    var batch_failed_count: Int? = nil
    var batch_running: Bool? = nil
    var elapsed_ms: Double? = nil
    var max_rss_mib: Double? = nil
}

func nowMs() -> Double {
    Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000.0
}

func currentMaxRssMiB() -> Double {
    var ru = rusage()
    if getrusage(RUSAGE_SELF, &ru) == 0 {
        return Double(ru.ru_maxrss) / (1024.0 * 1024.0)
    }
    return 0.0
}

func backendString(_ b: sony2fuji_render_backend) -> String {
    switch b {
    case SONY2FUJI_BACKEND_CPU: return "cpu"
    case SONY2FUJI_BACKEND_METAL: return "metal"
    case SONY2FUJI_BACKEND_GLES: return "gles"
    case SONY2FUJI_BACKEND_D3D11: return "d3d11"
    default: return "unknown"
    }
}

func emit(_ payload: ProbeOutput) -> Never {
    let enc = JSONEncoder()
    enc.outputFormatting = [.prettyPrinted, .sortedKeys]
    if let data = try? enc.encode(payload), let s = String(data: data, encoding: .utf8) {
        print(s)
    } else {
        print("{\"ok\":false,\"command\":\"encode\",\"message\":\"JSON encode failed\"}")
    }
    exit(payload.ok ? 0 : 1)
}

func makeSyntheticCGImage(width: Int, height: Int) -> CGImage? {
    let bytesPerRow = width * 4
    var pixels = [UInt8](repeating: 128, count: bytesPerRow * height)
    guard let space = CGColorSpace(name: CGColorSpace.sRGB),
          let ctx = CGContext(
              data: &pixels,
              width: width,
              height: height,
              bitsPerComponent: 8,
              bytesPerRow: bytesPerRow,
              space: space,
              bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
          ) else { return nil }
    return ctx.makeImage()
}

@main
struct MacProbe {
    static func main() {
        let args = Array(CommandLine.arguments.dropFirst())
        guard let cmd = args.first else {
            emit(ProbeOutput(ok: true, command: "help", message: "Commands: help, render-stats, observation, tile-cache, batch-export"))
        }
        if cmd == "--help" || cmd == "help" {
            emit(ProbeOutput(ok: true, command: "help", message: "Commands: help, render-stats, observation, tile-cache, batch-export"))
        }

        var inputPaths: [String] = []
        var workDir = NSTemporaryDirectory() + "rawlab_mac_probe_\(ProcessInfo.processInfo.processIdentifier)"
        var outDir = ""
        var format = "jpeg"
        var longEdge = 1280
        var includeClippingFlag = false
        var serialMode = false
        var warmupMode = false
        var aiDenoiseFlag = false
        var aiModelDir = ""
        var aiCacheDir = ""

        var i = 1
        while i < args.count {
            let k = args[i]
            func nextVal() -> String {
                i += 1
                return i < args.count ? args[i] : ""
            }
            switch k {
            case "--input": inputPaths.append(nextVal())
            case "--work-dir": workDir = nextVal()
            case "--out-dir": outDir = nextVal()
            case "--format": format = nextVal()
            case "--long-edge": longEdge = Int(nextVal()) ?? 1280
            case "--include-clipping": includeClippingFlag = (nextVal() == "true" || nextVal() == "1")
            case "--serial": serialMode = true
            case "--warmup": warmupMode = true
            case "--ai-denoise": aiDenoiseFlag = true
            case "--ai-model-dir": aiModelDir = nextVal()
            case "--ai-cache-dir": aiCacheDir = nextVal()
            default: break
            }
            i += 1
        }

        let workURL = URL(fileURLWithPath: workDir, isDirectory: true)
        try? FileManager.default.createDirectory(at: workURL, withIntermediateDirectories: true)

        switch cmd {
        case "render-stats":
            guard let first = inputPaths.first else {
                emit(ProbeOutput(ok: false, command: cmd, message: "--input required"))
            }
            let t0 = nowMs()
            var disabledClipIsNil = false
            var enabledClipPresent = false
            var supportsFlag = false
            var histSum = 0.0
            var sh: Double? = nil
            var hi: Double? = nil
            var w = 0
            var h = 0
            var backend = "unknown"

            do {
                let url = URL(fileURLWithPath: first)
                var settings = Adjustments()
                settings.exposure = 0.15

                // Probe 1: includeClipping = false (or baseline 1-arg analyze)
                let engineOff = try RenderEngine(
                    gpuMode: SONY2FUJI_GPU_AUTO,
                    statisticsProvider: { buf in
                        #if RAWLAB_HAS_CLIPPING_FLAG
                        supportsFlag = true
                        return PreviewStatistics.analyze(&buf, includeClipping: false)
                        #else
                        supportsFlag = false
                        return PreviewStatistics.analyze(&buf)
                        #endif
                    }
                )
                guard let imgOff = try engineOff.render(url, settings: settings, lut: nil, edge: longEdge, includeStatistics: true) else {
                    emit(ProbeOutput(ok: false, command: cmd, message: "render(includeStatistics:true) returned nil"))
                }
                disabledClipIsNil = (imgOff.clipping == nil)
                w = imgOff.image.width
                h = imgOff.image.height
                histSum = imgOff.histogram.first?.reduce(0, +) ?? 0.0
                sh = imgOff.shadows
                hi = imgOff.highlights
                backend = backendString(engineOff.lastBackend)

                // Probe 2: includeClipping = true
                let engineOn = try RenderEngine(
                    gpuMode: SONY2FUJI_GPU_AUTO,
                    statisticsProvider: { buf in
                        #if RAWLAB_HAS_CLIPPING_FLAG
                        return PreviewStatistics.analyze(&buf, includeClipping: true)
                        #else
                        return PreviewStatistics.analyze(&buf)
                        #endif
                    }
                )
                if let imgOn = try engineOn.render(url, settings: settings, lut: nil, edge: longEdge, includeStatistics: true) {
                    let clipOn: CGImage? = imgOn.clipping
                    enabledClipPresent = (clipOn != nil)
                }

                let ok = includeClippingFlag ? enabledClipPresent : true
                emit(ProbeOutput(
                    ok: ok,
                    command: cmd,
                    width: w,
                    height: h,
                    backend: backend,
                    supports_include_clipping: supportsFlag,
                    clipping_nil_when_disabled: disabledClipIsNil,
                    clipping_present_when_enabled: enabledClipPresent,
                    histogram_sum: histSum,
                    shadows: sh,
                    highlights: hi,
                    elapsed_ms: nowMs() - t0,
                    max_rss_mib: currentMaxRssMiB()
                ))
            } catch {
                emit(ProbeOutput(ok: false, command: cmd, message: "RenderEngine error: \(error)"))
            }

        case "observation":
            let lookDir = workURL.appendingPathComponent("looks", isDirectory: true)
            let editDir = workURL.appendingPathComponent("edits", isDirectory: true)
            let batchDir = workURL.appendingPathComponent("batch", isDirectory: true)
            let presetDir = workURL.appendingPathComponent("presets", isDirectory: true)
            for d in [lookDir, editDir, batchDir, presetDir] {
                try? FileManager.default.createDirectory(at: d, withIntermediateDirectories: true)
            }
            let model = EditorModel(
                lookDirectory: lookDir,
                editDirectory: editDir,
                batchDirectory: batchDir,
                presetDirectory: presetDir
            )
            let isObs = (model as Any) is any Observation.Observable
            let isObsObj = (model as Any) is any ObservableObject
            var pubCount = 0
            for child in Mirror(reflecting: model).children {
                let tName = String(describing: type(of: child.value))
                if tName.hasPrefix("Published<") {
                    pubCount += 1
                }
            }

            var unrelatedFired = false
            withObservationTracking {
                _ = model.batchSelection
            } onChange: {
                unrelatedFired = true
            }

            var exposureFired = false
            withObservationTracking {
                _ = model.settings.exposure
            } onChange: {
                exposureFired = true
            }

            model.settings.exposure += 0.25

            emit(ProbeOutput(
                ok: true,
                command: cmd,
                is_observable: isObs,
                is_observable_object: isObsObj,
                published_count: pubCount,
                unrelated_on_change_fired: unrelatedFired,
                exposure_on_change_fired: exposureFired,
                max_rss_mib: currentMaxRssMiB()
            ))

        case "tile-cache":
            let cache = ViewportTileCache(byteBudget: 2 * 1024 * 1024, maxCount: 8)
            let frameID = UUID()
            var evicted = 0
            for idx in 0..<12 {
                guard let cg = makeSyntheticCGImage(width: 512, height: 512) else {
                    emit(ProbeOutput(ok: false, command: cmd, message: "Failed creating synthetic CGImage"))
                }
                let key = PhotoDetailTileKey(level: 0, col: idx % 4, row: idx / 4)
                let overlay = PhotoDetailOverlay(
                    cgImage: cg,
                    beforeCGImage: nil,
                    hdr: nil,
                    beforeHDR: nil,
                    normalizedRect: CGRect(x: Double(idx % 4) * 0.25, y: Double(idx / 4) * 0.25, width: 0.25, height: 0.25),
                    pixelSize: CGSize(width: 512, height: 512),
                    fullNativeSize: CGSize(width: 2048, height: 2048),
                    renderID: frameID,
                    tileKey: key
                )
                evicted += cache.store(overlay).count
            }
            let totalBytes = cache.totalBytes
            let count = cache.tiles.count
            let ok = totalBytes <= cache.byteBudget && count <= cache.maxCount && evicted > 0
            cache.reclaimMemory()
            emit(ProbeOutput(
                ok: ok,
                command: cmd,
                tile_cache_total_bytes: totalBytes,
                tile_cache_count: count,
                tile_cache_evicted_count: evicted,
                max_rss_mib: currentMaxRssMiB()
            ))

        case "batch-export":
            guard !inputPaths.isEmpty, !outDir.isEmpty else {
                emit(ProbeOutput(ok: false, command: cmd, message: "--input (1+) and --out-dir required"))
            }
            do {
                let urls = inputPaths.map { URL(fileURLWithPath: $0) }
                let outURL = URL(fileURLWithPath: outDir, isDirectory: true)
                if !aiModelDir.isEmpty {
                    RenderEngine.aiModelOverrideDirectory = URL(fileURLWithPath: aiModelDir, isDirectory: true)
                }
                let aiCacheURL = aiCacheDir.isEmpty
                    ? workURL.appendingPathComponent("ai_cache", isDirectory: true)
                    : URL(fileURLWithPath: aiCacheDir, isDirectory: true)
                try FileManager.default.createDirectory(at: aiCacheURL, withIntermediateDirectories: true)

                var batchSettings = Adjustments()
                if aiDenoiseFlag {
                    batchSettings.aiDenoiseEnabled = true
                    batchSettings.aiDenoiseStrength = 100.0
                }

                let sharedSerialEngine: RenderEngine? = serialMode
                    ? try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO, aiCacheDirectory: aiCacheURL)
                    : nil

                func runBatch(_ batchURLs: [URL], outSubdir: URL, journalDir: URL) throws -> (succeeded: Int, failed: Int, running: Bool, message: String?) {
                    try FileManager.default.createDirectory(at: outSubdir, withIntermediateDirectories: true)
                    try FileManager.default.createDirectory(at: journalDir, withIntermediateDirectories: true)
                    let journal = MacBatchJournal(directory: journalDir)
                    var job = MacBatchExportJob(source: batchURLs[0], settings: batchSettings, look: nil, lookName: "Neutral")
                    job.outputDirectory = outSubdir
                    job.format = (format == "png") ? .png : .jpeg
                    job.items = try batchURLs.map { u in
                        var item = try MacBatchExportItem(url: u)
                        item.selected = true
                        return item
                    }
                    let model = BatchExportModel(
                        job: job,
                        journal: journal,
                        resolveX3fMode: { try RenderEngine.x3fDefaultMode(for: $0) },
                        makeEngine: {
                            if let eng = sharedSerialEngine { return eng }
                            return try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO, aiCacheDirectory: aiCacheURL)
                        }
                    )
                    guard model.start() else {
                        return (0, batchURLs.count, false, "BatchExportModel.start failed: \(model.error ?? "unknown")")
                    }
                    let deadline = Date().addingTimeInterval(300)
                    while model.running && Date() < deadline {
                        RunLoop.main.run(until: Date().addingTimeInterval(0.005))
                    }
                    return (model.job.succeededCount, model.job.failedCount, model.running, model.error)
                }

                if warmupMode {
                    let warmRes = try runBatch(
                        [urls[0]],
                        outSubdir: workURL.appendingPathComponent("warmup_out", isDirectory: true),
                        journalDir: workURL.appendingPathComponent("warmup_journal", isDirectory: true)
                    )
                    if warmRes.running || warmRes.succeeded != 1 {
                        emit(ProbeOutput(
                            ok: false,
                            command: cmd,
                            message: "Warmup batch export failed: \(warmRes.message ?? "unknown")",
                            batch_succeeded_count: warmRes.succeeded,
                            batch_failed_count: warmRes.failed,
                            batch_running: warmRes.running
                        ))
                    }
                }

                let t0 = nowMs()
                var totalSucceeded = 0
                var totalFailed = 0
                var anyRunning = false
                var firstError: String? = nil

                if serialMode {
                    for (idx, u) in urls.enumerated() {
                        let res = try runBatch(
                            [u],
                            outSubdir: outURL.appendingPathComponent("serial_\(idx)", isDirectory: true),
                            journalDir: workURL.appendingPathComponent("serial_journal_\(idx)", isDirectory: true)
                        )
                        totalSucceeded += res.succeeded
                        totalFailed += res.failed
                        anyRunning = anyRunning || res.running
                        if firstError == nil, let msg = res.message {
                            firstError = msg
                        }
                    }
                } else {
                    let res = try runBatch(
                        urls,
                        outSubdir: outURL,
                        journalDir: workURL.appendingPathComponent("journal", isDirectory: true)
                    )
                    totalSucceeded = res.succeeded
                    totalFailed = res.failed
                    anyRunning = res.running
                    firstError = res.message
                }

                emit(ProbeOutput(
                    ok: !anyRunning && totalSucceeded == urls.count,
                    command: cmd,
                    message: firstError,
                    batch_succeeded_count: totalSucceeded,
                    batch_failed_count: totalFailed,
                    batch_running: anyRunning,
                    elapsed_ms: nowMs() - t0,
                    max_rss_mib: currentMaxRssMiB()
                ))
            } catch {
                emit(ProbeOutput(ok: false, command: cmd, message: "Batch export error: \(error)"))
            }

        default:
            emit(ProbeOutput(ok: false, command: cmd, message: "Unknown command: \(cmd)"))
        }
    }
}
