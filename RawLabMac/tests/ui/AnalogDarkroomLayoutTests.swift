import AppKit
import RawLabKit
import RawLabNative
import SwiftUI

@main
struct AnalogDarkroomLayoutTests {
    static let languages: [(code: String, short: String)] = [
        ("zh-Hans", "zh"),
        ("en", "en"),
        ("ja", "ja"),
        ("de", "de"),
        ("fr", "fr"),
        ("es", "es"),
    ]

    struct CaseSpec {
        let name: String
        let outputMode: AnalogFilmOutputMode
        let format: AnalogFilmFormat
        let expandAdvanced: Bool
    }

    static let cases: [CaseSpec] = [
        CaseSpec(name: "print-standard", outputMode: .print, format: .f35mm, expandAdvanced: false),
        CaseSpec(name: "scan-standard", outputMode: .negativeScan, format: .f35mm, expandAdvanced: false),
        CaseSpec(name: "print-extra-format", outputMode: .print, format: .f4x5, expandAdvanced: false),
        CaseSpec(name: "scan-extra-format", outputMode: .negativeScan, format: .f4x5, expandAdvanced: false),
        CaseSpec(name: "print-advanced-expanded", outputMode: .print, format: .f4x5, expandAdvanced: true),
        CaseSpec(name: "scan-advanced-expanded", outputMode: .negativeScan, format: .f4x5, expandAdvanced: true),
    ]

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
    private static func collectViews(in root: NSView) -> [NSView] {
        var out: [NSView] = [root]
        for sub in root.subviews {
            out.append(contentsOf: collectViews(in: sub))
        }
        return out
    }

    @MainActor
    private static func expandAllDisclosures(in host: NSView) async {
        for _ in 0..<3 {
            var clicked = false
            for view in collectViews(in: host) {
                guard let btn = view as? NSButton, !btn.isHiddenOrHasHiddenAncestor else { continue }
                let role = btn.accessibilityRole()
                if role == .disclosureTriangle || btn.bezelStyle == .disclosure {
                    if btn.state != .on {
                        btn.performClick(nil)
                        clicked = true
                    }
                }
            }
            host.layoutSubtreeIfNeeded()
            if !clicked { break }
            try? await Task.sleep(for: .milliseconds(80))
            host.layoutSubtreeIfNeeded()
        }
    }

    @MainActor
    private static func renderPNG(_ host: NSView, to url: URL) throws {
        host.layoutSubtreeIfNeeded()
        host.displayIfNeeded()
        guard let bitmap = host.bitmapImageRepForCachingDisplay(in: host.bounds) else {
            throw NSError(domain: "AnalogDarkroomLayoutTests", code: 1, userInfo: [NSLocalizedDescriptionKey: "bitmap unavailable"])
        }
        host.cacheDisplay(in: host.bounds, to: bitmap)
        guard let png = bitmap.representation(using: .png, properties: [:]) else {
            throw NSError(domain: "AnalogDarkroomLayoutTests", code: 2, userInfo: [NSLocalizedDescriptionKey: "png encoding failed"])
        }
        try png.write(to: url)
    }

    @MainActor
    private static func run() async throws {
        let inspectorWidth = MacWorkspaceLayout.defaultInspectorWidth
        let horizontalPadding: CGFloat = 10
        let usableWidth = inspectorWidth - horizontalPadding * 2
        let tolerance: CGFloat = 0.5

        let env = ProcessInfo.processInfo.environment
        let snapshotDir = env["RAWLAB_DARKROOM_SNAPSHOT_DIR"].flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
        let snapshotPrefix = env["RAWLAB_DARKROOM_SNAPSHOT_PREFIX"] ?? "panel"
        let measureOnly = env["RAWLAB_DARKROOM_MEASURE_ONLY"] == "1"
        if let snapshotDir {
            try FileManager.default.createDirectory(at: snapshotDir, withIntermediateDirectories: true)
        }

        let tmpRoot = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-darkroom-layout-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tmpRoot, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tmpRoot) }

        let originalArgs = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        defer { UserDefaults.standard.setVolatileDomain(originalArgs, forName: UserDefaults.argumentDomain) }

        var failures: [String] = []
        var checkedCases = 0

        for lang in languages {
            UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: lang.code, "photoFolders": [String]()], forName: UserDefaults.argumentDomain)
            guard let lproj = Bundle.main.path(forResource: lang.code, ofType: "lproj"),
                  let bundle = Bundle(path: lproj) else {
                failures.append("\(lang.code): missing .lproj bundle")
                continue
            }
            let expectedFormatTitle = bundle.localizedString(forKey: "画幅", value: "\u{0}", table: nil)
            guard expectedFormatTitle != "\u{0}", L10n.text("画幅") == expectedFormatTitle else {
                failures.append("\(lang.code): localization failed to load for 画幅")
                continue
            }

            let model = EditorModel(
                lookDirectory: tmpRoot.appendingPathComponent("looks-\(lang.code)"),
                editDirectory: tmpRoot.appendingPathComponent("edits-\(lang.code)"),
                batchDirectory: tmpRoot.appendingPathComponent("batch-\(lang.code)"),
                presetDirectory: tmpRoot.appendingPathComponent("presets-\(lang.code)")
            )

            for spec in cases {
                var diffusion = OpticalDiffusionSettings(enabled: true, intensity: 1.0)
                diffusion.focalMm = 50.0
                diffusion.highlightRecovery.enabled = true
                model.settings.opticalDiffusionSettings = diffusion

                var film = FilmEmulsionSettings(
                    enabled: true,
                    stock: "Portra 400",
                    format: spec.format,
                    strength: 1.0,
                    outputMode: spec.outputMode
                )
                film.halation.enabled = true
                film.grain.enabled = true
                film.acutance.enabled = true
                model.settings.filmEmulsionSettings = film

                let panelHeight: CGFloat = spec.expandAdvanced ? 1500 : 860
                let content = ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        VStack(spacing: 4) {
                            MacAnalogDarkroomControls(
                                model: model,
                                showDiffusionAdvanced: spec.expandAdvanced,
                                showFilmAdvanced: spec.expandAdvanced
                            )
                        }
                        .padding(.horizontal, horizontalPadding)
                        .padding(.bottom, 8)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
                .frame(width: inspectorWidth, height: panelHeight)
                .background(Color(nsColor: .windowBackgroundColor))
                .environment(\.locale, Locale(identifier: lang.code))
                .preferredColorScheme(.dark)

                let host = NSHostingView(rootView: content)
                host.appearance = NSAppearance(named: .darkAqua)
                host.frame = NSRect(x: 0, y: 0, width: inspectorWidth, height: panelHeight)
                let window = NSWindow(contentRect: host.frame, styleMask: [.borderless], backing: .buffered, defer: false)
                window.isReleasedWhenClosed = false
                window.contentView = host
                defer { window.contentView = nil; window.close() }

                host.layoutSubtreeIfNeeded()
                try await Task.sleep(for: .milliseconds(80))
                host.layoutSubtreeIfNeeded()
                if spec.expandAdvanced {
                    await expandAllDisclosures(in: host)
                }

                let allViews = collectViews(in: host)
                var caseIssues: [String] = []
                var maxContentWidth: CGFloat = 0
                var maxControlRight: CGFloat = 0

                for view in allViews {
                    if let sv = view as? NSScrollView, let doc = sv.documentView {
                        let docW = doc.frame.width
                        maxContentWidth = max(maxContentWidth, docW)
                        if docW > inspectorWidth + tolerance {
                            caseIssues.append(String(format: "scrollDoc width %.1f > %.1f", docW, inspectorWidth))
                        }
                    }
                    guard !view.isHiddenOrHasHiddenAncestor else { continue }
                    let isMeasuredControl = (view is NSSegmentedControl)
                        || (view is NSPopUpButton)
                        || (view is NSButton)
                        || (view is NSSlider)
                        || (view is NumericTextField)
                    guard isMeasuredControl else { continue }
                    let rectInHost = view.convert(view.bounds, to: host)
                    guard rectInHost.width > 0 && rectInHost.height > 0 else { continue }
                    maxControlRight = max(maxControlRight, rectInHost.maxX)
                    let id = view.accessibilityIdentifier()
                    let label = id.isEmpty ? String(describing: type(of: view)) : "\(type(of: view))[\(id)]"
                    if rectInHost.maxX > inspectorWidth - horizontalPadding + tolerance {
                        caseIssues.append(String(format: "%@ maxX=%.1f > %.1f (w=%.1f, fit=%.1f)",
                                                 label, rectInHost.maxX, inspectorWidth - horizontalPadding,
                                                 rectInHost.width, view.fittingSize.width))
                    }
                    if view is NSSegmentedControl {
                        if snapshotDir != nil, (spec.name == "print-standard" || spec.name == "print-advanced-expanded"), (lang.short == "zh" || lang.short == "en") {
                            print(String(format: "SEG [%@/%@] id=%@ minX=%.1f maxX=%.1f w=%.1f fit=%.1f",
                                         lang.code, spec.name, id, rectInHost.minX, rectInHost.maxX, rectInHost.width, view.fittingSize.width))
                        }
                        if view.fittingSize.width > usableWidth + tolerance {
                            caseIssues.append(String(format: "%@ fittingWidth=%.1f > %.1f",
                                                     label, view.fittingSize.width, usableWidth))
                        }
                        // Ensure stacked segmented pickers are leading-aligned rather than centered.
                        let maxExpectedMinX: CGFloat = spec.expandAdvanced ? 32.0 : (horizontalPadding + 4.0)
                        if rectInHost.minX > maxExpectedMinX {
                            caseIssues.append(String(format: "%@ minX=%.1f > %.1f (not leading-aligned)",
                                                     label, rectInHost.minX, maxExpectedMinX))
                        }
                    }
                }

                checkedCases += 1
                if !caseIssues.isEmpty {
                    let msg = "[\(lang.code)/\(spec.name)] docW=\(String(format: "%.1f", maxContentWidth)) maxRight=\(String(format: "%.1f", maxControlRight)): " + caseIssues.joined(separator: "; ")
                    failures.append(msg)
                    print("OVERFLOW: \(msg)")
                }

                if let snapshotDir, (lang.short == "zh" || lang.short == "en") {
                    if spec.name == "print-standard" {
                        let pngURL = snapshotDir.appendingPathComponent("\(snapshotPrefix)-\(lang.short).png")
                        try renderPNG(host, to: pngURL)
                        print("SNAPSHOT: \(pngURL.path)")
                    } else if spec.name == "print-advanced-expanded", lang.short == "zh" {
                        let pngURL = snapshotDir.appendingPathComponent("\(snapshotPrefix)-advanced-\(lang.short).png")
                        try renderPNG(host, to: pngURL)
                        print("SNAPSHOT: \(pngURL.path)")
                    }
                }
            }
        }

        if !failures.isEmpty {
            if measureOnly {
                print("MEASURE_ONLY: \(failures.count) overflow case(s) across \(checkedCases) checked combinations")
                return
            }
            for f in failures { fputs("FAIL: \(f)\n", stderr) }
            exit(1)
        }
        print("PASS: MacAnalogDarkroomControls fits default \(Int(inspectorWidth))pt inspector (\(Int(usableWidth))pt usable) across all \(checkedCases) combinations (6 languages x print/scan x standard/extra format x advanced)")

        // 验证曲线面板在目标调整开启时切换照片：目标工具保持开启，目标通道与参数标记跟随新照片默认分栏
        var curveSettings = ToneCurveSettings(
            mode: .custom,
            points: ToneCurveShape.identity.points,
            channels: ToneCurveChannels(red: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0.1), .init(x: 1, y: 1)]))
        )
        var curveLegacy = 0.0
        var targetOn = true
        var activeCh: ToneCurveChannel = .red
        var activeParam = false
        var sourceID = "photo-1"
        func makeCurveHost() -> NSHostingView<MacToneCurveControls> {
            NSHostingView(rootView: MacToneCurveControls(
                settings: Binding(get: { curveSettings }, set: { curveSettings = $0 }),
                legacy: Binding(get: { curveLegacy }, set: { curveLegacy = $0 }),
                source: sourceID,
                isCurrent: { true },
                onEditingChanged: { _ in },
                onCancelled: {},
                activeChannel: Binding(get: { activeCh }, set: { activeCh = $0 }),
                activeParametric: Binding(get: { activeParam }, set: { activeParam = $0 }),
                targetEnabled: Binding(get: { targetOn }, set: { targetOn = $0 })
            ))
        }
        let curveWindow = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 320, height: 480), styleMask: [.borderless], backing: .buffered, defer: false)
        curveWindow.isReleasedWhenClosed = false
        defer { curveWindow.contentView = nil; curveWindow.close() }
        let curveHost = makeCurveHost()
        curveWindow.contentView = curveHost
        curveHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.03))

        // 切到仅改过参数曲线的照片：targetOn 仍为 true，通道切为 rgb 且 activeParam == true
        activeCh = .red
        curveSettings = ToneCurveSettings(parametric: ToneCurveParametric(darks: -20))
        sourceID = "photo-2"
        curveHost.rootView = makeCurveHost().rootView
        curveHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.03))
        guard targetOn && activeCh == .rgb && activeParam else {
            fputs("FAIL: Switching to parametric-edited photo must keep targetOn and sync activeParametric=true\n", stderr)
            exit(1)
        }

        // 再切到未改曲线的新照片：targetOn 仍为 true，默认页回到白色点曲线（rgb, activeParam == false）
        curveSettings = ToneCurveSettings()
        sourceID = "photo-3"
        curveHost.rootView = makeCurveHost().rootView
        curveHost.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.03))
        guard targetOn && activeCh == .rgb && !activeParam else {
            fputs("FAIL: Switching to unedited photo must keep targetOn and sync activeChannel=.rgb, activeParametric=false\n", stderr)
            exit(1)
        }
        print("PASS: MacToneCurveControls preserves targetEnabled across photo switches and syncs channel/parametric to new photo default tab")
    }
}
