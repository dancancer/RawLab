import RawLabKit
import RawLabNativeTypes
import AppKit
import Foundation

struct BenchStats: Codable {
    let n: Int
    let min_ms: Double
    let median_ms: Double
    let p95_ms: Double
    let max_ms: Double
    let mean_ms: Double
    let samples_ms: [Double]

    static func from(_ samples: [Double]) -> BenchStats {
        guard !samples.isEmpty else {
            return BenchStats(n: 0, min_ms: 0, median_ms: 0, p95_ms: 0, max_ms: 0, mean_ms: 0, samples_ms: [])
        }
        let sorted = samples.sorted()
        let n = sorted.count
        let median = n % 2 == 1 ? sorted[n / 2] : 0.5 * (sorted[n / 2 - 1] + sorted[n / 2])
        let p95Idx = min(n - 1, max(0, Int(ceil(0.95 * Double(n))) - 1))
        let mean = sorted.reduce(0, +) / Double(n)
        return BenchStats(
            n: n,
            min_ms: sorted.first!,
            median_ms: median,
            p95_ms: sorted[p95Idx],
            max_ms: sorted.last!,
            mean_ms: mean,
            samples_ms: samples
        )
    }
}

func currentMaxRssMiB() -> Double {
    var ru = rusage()
    if getrusage(RUSAGE_SELF, &ru) == 0 {
        return Double(ru.ru_maxrss) / (1024.0 * 1024.0)
    }
    return 0.0
}

func nowSeconds() -> Double {
    Double(DispatchTime.now().uptimeNanoseconds) / 1_000_000_000.0
}

struct RenderBenchReport: Codable {
    let scenario: String
    let width: Int
    let height: Int
    let clipping_present_count: Int
    let clipping_nil_count: Int
    let backend: String
    let max_rss_mib: Double
    let render_with_stats: BenchStats
    let stats_analyze_only: BenchStats
    let render_no_stats: BenchStats
    let render_fullres_with_stats: BenchStats
    let fullres_stats_only: BenchStats
}

struct BatchBenchReport: Codable {
    let scenario: String
    let photo_count: Int
    let format: String
    let max_rss_mib: Double
    let stats: BenchStats
}

enum BenchError: Error, CustomStringConvertible {
    case usage(String)
    case runtime(String)

    var description: String {
        switch self {
        case .usage(let m): return "Usage error: \(m)"
        case .runtime(let m): return "Runtime error: \(m)"
        }
    }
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

@main
struct MacPerfBench {
    static func main() throws {
        let args = Array(CommandLine.arguments.dropFirst())
        var scenario = ""
        var repoRoot = ""
        var outDir = ""
        var jsonOut = ""
        var format = "jpeg"
        var repeats = 0
        var inputs: [String] = []

        var i = 0
        while i < args.count {
            let k = args[i]
            func nextVal() throws -> String {
                i += 1
                guard i < args.count else { throw BenchError.usage("Missing value for \(k)") }
                return args[i]
            }
            switch k {
            case "--scenario": scenario = try nextVal()
            case "--repo-root": repoRoot = try nextVal()
            case "--out-dir": outDir = try nextVal()
            case "--json-out": jsonOut = try nextVal()
            case "--format": format = try nextVal()
            case "--repeats": repeats = Int(try nextVal()) ?? 0
            case "--input": inputs.append(try nextVal())
            default: throw BenchError.usage("Unknown flag: \(k)")
            }
            i += 1
        }

        let lensDb: URL? = repoRoot.isEmpty ? nil : URL(fileURLWithPath: repoRoot)
            .appendingPathComponent("lutools/third_party/lensfun/version_1", isDirectory: true)
        let validLensDb = (lensDb.map { FileManager.default.fileExists(atPath: $0.path) } ?? false) ? lensDb : nil

        let jsonData: Data
        if scenario == "b8_render_stats" {
            guard let first = inputs.first else { throw BenchError.usage("--input required") }
            let url = URL(fileURLWithPath: first)
            let iters = repeats > 0 ? repeats : 10
            var settings = Adjustments()
            settings.exposure = 0.2
            settings.highlights = -0.25
            settings.shadows = 0.25
            settings.contrast = 1.1

            var lastStatsMs = 0.0
            let engine = try RenderEngine(
                gpuMode: SONY2FUJI_GPU_AUTO,
                lensDatabaseURL: validLensDb,
                statisticsProvider: { buf in
                    let t0 = nowSeconds()
                    #if RAWLAB_HAS_CLIPPING_FLAG
                    let res = PreviewStatistics.analyze(&buf, includeClipping: false)
                    #else
                    let res = PreviewStatistics.analyze(&buf)
                    #endif
                    lastStatsMs = (nowSeconds() - t0) * 1000.0
                    return res
                }
            )
            #if RAWLAB_HAS_CLIPPING_FLAG
            let engineWithClip = try RenderEngine(
                gpuMode: SONY2FUJI_GPU_AUTO,
                lensDatabaseURL: validLensDb,
                statisticsProvider: { buf in
                    PreviewStatistics.analyze(&buf, includeClipping: true)
                }
            )
            if let clipImg = try engineWithClip.render(url, settings: settings, lut: nil, edge: 512, includeStatistics: true),
               clipImg.clipping == nil {
                throw BenchError.runtime("PreviewStatistics.analyze(..., includeClipping: true) returned nil clipping mask")
            }
            #endif

            // Warmup 3
            for idx in 0..<3 {
                settings.exposure = 0.1 * Double(idx)
                _ = try engine.render(url, settings: settings, lut: nil, edge: 2000, includeStatistics: true)
            }

            var withStatsSamples: [Double] = []
            var statsOnlySamples: [Double] = []
            var noStatsSamples: [Double] = []
            var clipPresent = 0
            var clipNil = 0
            var lastW = 0
            var lastH = 0

            for idx in 0..<iters {
                settings.exposure = -0.3 + 0.06 * Double(idx)
                let t0 = nowSeconds()
                guard let img = try engine.render(url, settings: settings, lut: nil, edge: 2000, includeStatistics: true) else {
                    throw BenchError.runtime("render returned nil")
                }
                let dt = (nowSeconds() - t0) * 1000.0
                withStatsSamples.append(dt)
                statsOnlySamples.append(lastStatsMs)
                if img.clipping != nil { clipPresent += 1 } else { clipNil += 1 }
                lastW = img.image.width
                lastH = img.image.height

                let t1 = nowSeconds()
                _ = try engine.render(url, settings: settings, lut: nil, edge: 2000, includeStatistics: false)
                let dtNo = (nowSeconds() - t1) * 1000.0
                noStatsSamples.append(dtNo)
            }

            // Full-res 1:1 render + stats (5 iterations)
            var fullResSamples: [Double] = []
            var fullResStatsOnly: [Double] = []
            var fullW = 0
            var fullH = 0
            for idx in 0..<5 {
                settings.exposure = -0.1 + 0.05 * Double(idx)
                let t0 = nowSeconds()
                guard let img = try engine.render(url, settings: settings, lut: nil, edge: nil, includeStatistics: true) else {
                    throw BenchError.runtime("fullres render returned nil")
                }
                let dt = (nowSeconds() - t0) * 1000.0
                fullResSamples.append(dt)
                fullResStatsOnly.append(lastStatsMs)
                fullW = img.image.width
                fullH = img.image.height
            }

            let report = RenderBenchReport(
                scenario: "b8_render_stats",
                width: fullW > 0 ? fullW : lastW,
                height: fullH > 0 ? fullH : lastH,
                clipping_present_count: clipPresent,
                clipping_nil_count: clipNil,
                backend: backendString(engine.lastBackend),
                max_rss_mib: currentMaxRssMiB(),
                render_with_stats: BenchStats.from(withStatsSamples),
                stats_analyze_only: BenchStats.from(statsOnlySamples),
                render_no_stats: BenchStats.from(noStatsSamples),
                render_fullres_with_stats: BenchStats.from(fullResSamples),
                fullres_stats_only: BenchStats.from(fullResStatsOnly)
            )
            let enc = JSONEncoder()
            enc.outputFormatting = [.prettyPrinted, .sortedKeys]
            jsonData = try enc.encode(report)

        } else if scenario == "b8_batch_export" {
            guard !inputs.isEmpty, !outDir.isEmpty else {
                throw BenchError.usage("--input (1+) and --out-dir required for b8_batch_export")
            }
            let iters = repeats > 0 ? repeats : 3
            let baseRoot = URL(fileURLWithPath: outDir, isDirectory: true)
            let urls = inputs.map { URL(fileURLWithPath: $0) }
            var settings = Adjustments()
            settings.exposure = 0.15
            settings.highlights = -0.2
            settings.shadows = 0.2
            settings.contrast = 1.08

            var samples: [Double] = []
            for r in 0..<iters {
                let runRoot = baseRoot.appendingPathComponent("mac_batch_\(r)_\(UUID().uuidString)", isDirectory: true)
                let journalDir = runRoot.appendingPathComponent("journal", isDirectory: true)
                let outFilesDir = runRoot.appendingPathComponent("out", isDirectory: true)
                try FileManager.default.createDirectory(at: outFilesDir, withIntermediateDirectories: true)
                defer { try? FileManager.default.removeItem(at: runRoot) }

                let journal = MacBatchJournal(directory: journalDir)
                var job = MacBatchExportJob(source: urls[0], settings: settings, look: nil, lookName: "Neutral")
                job.outputDirectory = outFilesDir
                job.format = (format == "png") ? .png : .jpeg
                job.outputSharpening = .standard
                job.items = try urls.map { u in
                    var item = try MacBatchExportItem(url: u)
                    item.selected = true
                    return item
                }

                let model = BatchExportModel(
                    job: job,
                    journal: journal,
                    resolveX3fMode: { try RenderEngine.x3fDefaultMode(for: $0) },
                    makeEngine: { try RenderEngine(gpuMode: SONY2FUJI_GPU_AUTO, lensDatabaseURL: validLensDb) }
                )

                let t0 = nowSeconds()
                guard model.start() else {
                    throw BenchError.runtime("BatchExportModel.start() failed: \(model.error ?? "unknown")")
                }
                let deadline = Date().addingTimeInterval(600)
                while model.running && Date() < deadline {
                    RunLoop.main.run(until: Date().addingTimeInterval(0.02))
                }
                let dt = (nowSeconds() - t0) * 1000.0
                guard !model.running, model.job.succeededCount == urls.count else {
                    throw BenchError.runtime("BatchExportModel incomplete: err=\(model.error ?? "nil") succeeded=\(model.job.succeededCount)/\(urls.count)")
                }
                samples.append(dt)
            }

            let report = BatchBenchReport(
                scenario: "b8_batch_export",
                photo_count: urls.count,
                format: format,
                max_rss_mib: currentMaxRssMiB(),
                stats: BenchStats.from(samples)
            )
            let enc = JSONEncoder()
            enc.outputFormatting = [.prettyPrinted, .sortedKeys]
            jsonData = try enc.encode(report)

        } else {
            throw BenchError.usage("Unsupported --scenario: \(scenario)")
        }

        if !jsonOut.isEmpty {
            let outUrl = URL(fileURLWithPath: jsonOut)
            try FileManager.default.createDirectory(at: outUrl.deletingLastPathComponent(), withIntermediateDirectories: true)
            try jsonData.write(to: outUrl)
        }
        print(String(data: jsonData, encoding: .utf8) ?? "{}")
    }
}
