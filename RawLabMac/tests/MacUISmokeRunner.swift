import RawLabKit
import AppKit
import Combine
import ImageIO
import SwiftUI
import UniformTypeIdentifiers

@main
struct MacUISmokeRunner {
    static func main() {
        setbuf(stdout, nil)
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        Task { @MainActor in
            do {
                try await run()
                exit(0)
            } catch {
                fputs("FAIL: \(error)\n", stderr)
                exit(1)
            }
        }
        app.run()
    }

    @MainActor
    static func run() async throws {
        let args = CommandLine.arguments
        let scenario = args.firstIndex(of: "--scenario").flatMap { idx in
            args.indices.contains(idx + 1) ? args[idx + 1] : nil
        } ?? "all"
        let output = URL(fileURLWithPath: args.firstIndex(of: "--output").flatMap { idx in
            args.indices.contains(idx + 1) ? args[idx + 1] : nil
        } ?? NSTemporaryDirectory())
        let stateRoot = output.appendingPathComponent("mac-ui-smoke-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: stateRoot, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: stateRoot) }

        let (jpg, png) = try MacUITestRobot.makeRasterFixtures(in: stateRoot.appendingPathComponent("fixtures"))
        UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: "en", "photoFolders": [String]()], forName: UserDefaults.argumentDomain)

        let selected = scenario == "all"
            ? ["workspace", "single-preview", "quick-preset", "edited-photo", "batch-flow"]
            : [scenario]

        for item in selected {
            switch item {
            case "workspace":
                try await runWorkspaceSmoke(photo: jpg, root: stateRoot.appendingPathComponent("workspace"))
            case "single-preview":
                try await runSinglePreviewSmoke(photo: png, root: stateRoot.appendingPathComponent("single-preview"))
            case "quick-preset":
                try await runQuickPresetSmoke(photo: jpg, root: stateRoot.appendingPathComponent("quick-preset"))
            case "edited-photo":
                try await runEditedPhotoSmoke(photo: png, root: stateRoot.appendingPathComponent("edited-photo"))
            case "batch-flow":
                try await runBatchFlowSmoke(photos: [jpg, png], root: stateRoot.appendingPathComponent("batch-flow"))
            case "scopes-review":
                try await runScopesReviewScreenshots(root: stateRoot.appendingPathComponent("scopes-review"), output: output)
            default:
                throw RenderError.failed("Unknown scenario: \(item)")
            }
        }
    }

    @MainActor
    private static func runWorkspaceSmoke(photo: URL, root: URL) async throws {
        let model = MacUITestRobot.isolatedModel(root: root)
        let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 950, height: 620, title: "Workspace")
        defer { win.contentView = nil; win.close() }
        model.open(photo)
        try await MacUITestRobot.settle(model)
        model.selectAdjustmentTool(.exposure)
        host.layoutSubtreeIfNeeded()
        try MacUITestRobot.check(!MacUITestRobot.fields(host).isEmpty, "Workspace renders numeric parameter controls")
        try MacUITestRobot.check(model.beginGeometryDraft(tab: .perspective), "Workspace opens geometry draft")
        model.cancelGeometryDraft()
        try MacUITestRobot.check(!MacUITestRobot.png(host).isEmpty, "Workspace renders non-empty snapshot")
    }

    @MainActor
    private static func runSinglePreviewSmoke(photo: URL, root: URL) async throws {
        let model = MacUITestRobot.isolatedModel(root: root)
        let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 1320, height: 850, title: "SinglePreview")
        defer { win.contentView = nil; win.close() }
        model.open(photo)
        try await MacUITestRobot.settle(model)
        try MacUITestRobot.check(model.result != nil && model.neutral != nil, "Single preview renders result and neutral")
        model.selectAdjustmentTool(.exposure)
        model.settings.exposure = 0.75
        try await MacUITestRobot.settle(model)
        try MacUITestRobot.check(!MacUITestRobot.png(host).isEmpty, "Single preview snapshot succeeds")
    }

    @MainActor
    private static func runQuickPresetSmoke(photo: URL, root: URL) async throws {
        let model = MacUITestRobot.isolatedModel(root: root)
        let payload = try AdjustmentTransferPayload(
            source: .init(identifier: "quick-ui-fixture", isRaw: false, processingVersion: 2, recipe: nil),
            values: ["light.exposure": .number(0.7)]
        )
        _ = try model.presetStore.create(name: "Smoke Exposure +0.70", payload: payload)
        let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 950, height: 620, title: "QuickPreset")
        defer { win.contentView = nil; win.close() }
        model.open(photo)
        try await MacUITestRobot.settle(model)
        model.showQuickPresets()
        host.layoutSubtreeIfNeeded()
        try MacUITestRobot.check(!MacUITestRobot.png(host).isEmpty, "Quick presets host renders cleanly")
    }

    @MainActor
    private static func runEditedPhotoSmoke(photo: URL, root: URL) async throws {
        let editDir = root.appendingPathComponent("edits", isDirectory: true)
        let store = try MacEditPersistence(directory: editDir)
        var edits = Adjustments()
        edits.exposureMode = .sensor
        edits.exposure = 1.2
        try store.save(photo, state: .init(settings: edits, filmID: ""))
        let model = MacUITestRobot.isolatedModel(root: root)
        let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 1380, height: 900, title: "EditedPhoto")
        defer { win.contentView = nil; win.close() }
        model.open(photo)
        try await MacUITestRobot.settle(model)
        try MacUITestRobot.check(abs(model.settings.exposure - 1.2) < 0.001, "Edited photo restores persisted exposure")
        try MacUITestRobot.check(!MacUITestRobot.png(host).isEmpty, "Edited photo editor snapshot renders")
    }

    @MainActor
    private static func runBatchFlowSmoke(photos: [URL], root: URL) async throws {
        let model = MacUITestRobot.isolatedModel(root: root)
        model.addCollectionPhotos(photos)
        let (win, host) = MacUITestRobot.window(BatchSelectionView(model: model), width: 950, height: 620, title: "BatchFlow")
        defer { win.contentView = nil; win.close() }
        host.layoutSubtreeIfNeeded()
        try MacUITestRobot.check(!MacUITestRobot.png(host).isEmpty, "Batch selection view renders collection")
    }

    @MainActor
    private static func runScopesReviewScreenshots(root: URL, output: URL) async throws {
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        let photo = try makeRichSceneFixture(in: root.appendingPathComponent("scene", isDirectory: true))

        func waitForScopes(_ model: EditorModel, matching: (ScopesSnapshot) -> Bool) async throws {
            for _ in 0..<200 {
                if let snap = model.scopesSnapshot, matching(snap) { return }
                try await Task.sleep(for: .milliseconds(25))
            }
            throw RenderError.failed("Timed out waiting for scopes snapshot in scopes-review")
        }

        // 1 & 2: English screenshots at 1380x920
        do {
            UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: "en", "photoFolders": [String]()], forName: UserDefaults.argumentDomain)
            let suiteName = "rawlab.ui.review.en.\(UUID().uuidString)"
            let isolatedDefaults = UserDefaults(suiteName: suiteName)!
            defer { isolatedDefaults.removePersistentDomain(forName: suiteName) }

            let model = MacUITestRobot.isolatedModel(root: root.appendingPathComponent("en", isDirectory: true))
            model.setGPUModePreference(.cpuOnly, persist: false)
            model.configureScopesPreferencesDefaults(isolatedDefaults)
            let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 1380, height: 920, title: "RawLab Scopes Review (EN)")
            defer { win.contentView = nil; win.close() }

            model.open(photo)
            try await MacUITestRobot.settle(model)
            model.settings.exposure = 0.35
            model.settings.contrast = 1.12
            model.settings.saturation = 1.15
            model.settings.editingCurveSettings = ToneCurveSettings(
                mode: .custom,
                points: [
                    ToneCurvePoint(x: 0.0, y: 0.0),
                    ToneCurvePoint(x: 0.25, y: 0.22),
                    ToneCurvePoint(x: 0.72, y: 0.80),
                    ToneCurvePoint(x: 1.0, y: 1.0),
                ]
            )
            try await MacUITestRobot.settle(model)

            model.setScopesPanelExpanded(true)
            model.inspection.monitorEnabled = true
            model.inspection.pinModeEnabled = true
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.16, y: 0.28))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.42, y: 0.48))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.66, y: 0.62))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.85, y: 0.34))
            model.updateInspectionHover(CGPoint(x: 0.50, y: 0.52))
            try await waitForScopes(model) { $0.side == .after && $0.anchors.count == 4 && $0.liveProbe?.valid == true }
            try await Task.sleep(for: .milliseconds(100))

            let shot1 = try MacUITestRobot.png(host)
            try shot1.write(to: output.appendingPathComponent("01-scopes-expanded-en.png"))
            print("SAVED: 01-scopes-expanded-en.png (\(shot1.count) bytes)")

            // Shot 2: Reorder Vectorscope first, collapse RGB Parade, expand Tone Curve with plotted anchors
            model.moveScopeCard(.vectorscope, before: .lumaWaveform)
            model.toggleScopeCardCollapsed(.rgbParade)
            model.selectAdjustmentTool(.toneCurve)
            try await waitForScopes(model) { $0.side == .after && $0.anchors.count == 4 && $0.vectorscopeSize > 0 }
            try await Task.sleep(for: .milliseconds(100))

            let shot2 = try MacUITestRobot.png(host)
            try shot2.write(to: output.appendingPathComponent("02-scopes-reordered-tonecurve-en.png"))
            print("SAVED: 02-scopes-reordered-tonecurve-en.png (\(shot2.count) bytes)")
        }

        // 3 & 4: Chinese (zh-Hans) screenshots (A/B Before + 950x620 minimum layout)
        do {
            UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: "zh-Hans", "photoFolders": [String]()], forName: UserDefaults.argumentDomain)
            let suiteName = "rawlab.ui.review.zh.\(UUID().uuidString)"
            let isolatedDefaults = UserDefaults(suiteName: suiteName)!
            defer { isolatedDefaults.removePersistentDomain(forName: suiteName) }

            let model = MacUITestRobot.isolatedModel(root: root.appendingPathComponent("zh", isDirectory: true))
            model.setGPUModePreference(.cpuOnly, persist: false)
            model.configureScopesPreferencesDefaults(isolatedDefaults)
            let (win, host) = MacUITestRobot.window(EditorView(model: model), width: 1380, height: 920, title: "RawLab Scopes Review (ZH)")
            defer { win.contentView = nil; win.close() }

            model.open(photo)
            try await MacUITestRobot.settle(model)
            model.settings.exposure = 0.65
            try await MacUITestRobot.settle(model)

            model.setScopesPanelExpanded(true)
            model.setScopesComparisonSide(.before)
            model.inspection.monitorEnabled = true
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.22, y: 0.35))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.45, y: 0.50))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.72, y: 0.65))
            model.updateInspectionHover(CGPoint(x: 0.35, y: 0.42))
            try await waitForScopes(model) { $0.side == .before && $0.anchors.count == 3 && $0.liveProbe?.valid == true }
            try await Task.sleep(for: .milliseconds(100))

            let shot3 = try MacUITestRobot.png(host)
            try shot3.write(to: output.appendingPathComponent("03-scopes-before-zh.png"))
            print("SAVED: 03-scopes-before-zh.png (\(shot3.count) bytes)")

            // Shot 4: Minimum window size 950x620 with Chinese UI and Scopes expanded
            let minRect = NSRect(x: 0, y: 0, width: 950, height: 620)
            win.setFrame(win.frameRect(forContentRect: minRect), display: true)
            host.frame = minRect
            model.setScopesComparisonSide(.after)
            model.selectAdjustmentTool(.exposure)
            try await waitForScopes(model) { $0.side == .after && $0.anchors.count == 3 }
            try await Task.sleep(for: .milliseconds(100))

            let shot4 = try MacUITestRobot.png(host)
            try shot4.write(to: output.appendingPathComponent("04-scopes-compact-950x620-zh.png"))
            print("SAVED: 04-scopes-compact-950x620-zh.png (\(shot4.count) bytes)")
        }
    }

    private static func makeRichSceneFixture(in directory: URL) throws -> URL {
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let width = 768
        let height = 512
        var pixels = [UInt8](repeating: 255, count: width * height * 4)
        for y in 0..<height {
            let ny = Double(y) / Double(height - 1)
            for x in 0..<width {
                let nx = Double(x) / Double(width - 1)
                var r: Double
                var g: Double
                var b: Double
                if ny < 0.42 {
                    // Golden-hour to deep-blue sky gradient + sun glow
                    let t = ny / 0.42
                    let sunDist = hypot(nx - 0.72, ny - 0.16)
                    let glow = max(0.0, 1.0 - sunDist / 0.25)
                    r = 45 + 145 * t + 65 * glow * glow
                    g = 95 + 85 * t + 45 * glow * glow
                    b = 205 - 75 * t + 20 * glow
                } else if nx < 0.34 {
                    // Warm terracotta / crimson architectural wall
                    let shade = 0.7 + 0.3 * sin(nx * 24) * 0.15 + (1 - ny) * 0.25
                    r = 198 * shade
                    g = 78 * shade
                    b = 62 * shade
                } else if nx < 0.58 {
                    // Portrait skin-tone ramp (~123 deg vectorscope locus)
                    let luma = 0.45 + 0.42 * (1 - (ny - 0.42) / 0.58)
                    r = 232 * luma
                    g = 170 * luma
                    b = 136 * luma
                } else if nx < 0.80 {
                    // Foliage green & sunlit highlights
                    let wave = 0.75 + 0.25 * sin(nx * 35 + ny * 22)
                    r = 68 * wave
                    g = 172 * wave
                    b = 82 * wave
                } else {
                    // Neutral slate steps + cyan/magenta accents
                    let step = floor((ny - 0.42) / 0.58 * 5.0) / 4.0
                    let base = 28 + step * 195
                    r = base + (ny > 0.72 ? 45 : 0)
                    g = base + (ny < 0.65 ? 25 : -10)
                    b = base + 35
                }
                let off = (y * width + x) * 4
                pixels[off] = UInt8(min(255, max(0, Int(r.rounded()))))
                pixels[off + 1] = UInt8(min(255, max(0, Int(g.rounded()))))
                pixels[off + 2] = UInt8(min(255, max(0, Int(b.rounded()))))
                pixels[off + 3] = 255
            }
        }
        let data = Data(pixels) as CFData
        guard let provider = CGDataProvider(data: data),
              let image = CGImage(
                width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32,
                bytesPerRow: width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
              ) else {
            throw RenderError.failed("Cannot construct rich scene fixture")
        }
        let url = directory.appendingPathComponent("scopes-scene.png")
        guard let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else {
            throw RenderError.failed("Cannot create PNG destination")
        }
        CGImageDestinationAddImage(dest, image, nil)
        guard CGImageDestinationFinalize(dest) else {
            throw RenderError.failed("Cannot encode rich scene PNG")
        }
        return url
    }
}
