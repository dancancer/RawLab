import RawLabKit
import RawLabNative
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
            case "w2-2-review":
                try await runW22ReviewScreenshots(root: stateRoot.appendingPathComponent("w2-2-review"), output: output)
            case "w2-3-review":
                try await runW23ReviewScreenshots(root: stateRoot.appendingPathComponent("w2-3-review"), output: output)
            case "recipes-v6-review":
                try await runRecipesV6ReviewScreenshots(root: stateRoot.appendingPathComponent("recipes-v6-review"), output: output)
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

            model.moveScopeCard(.vectorscope, before: .lumaWaveform)
            model.toggleScopeCardCollapsed(.rgbParade)
            model.selectAdjustmentTool(.toneCurve)
            try await waitForScopes(model) { $0.side == .after && $0.anchors.count == 4 && $0.vectorscopeSize > 0 }
            try await Task.sleep(for: .milliseconds(100))

            let shot2 = try MacUITestRobot.png(host)
            try shot2.write(to: output.appendingPathComponent("02-scopes-reordered-tonecurve-en.png"))
            print("SAVED: 02-scopes-reordered-tonecurve-en.png (\(shot2.count) bytes)")
        }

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

    @MainActor
    private static func runW22ReviewScreenshots(root: URL, output: URL) async throws {
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        let photo = try makeRichSceneFixture(in: root.appendingPathComponent("scene", isDirectory: true))

        for lang in ["en", "zh-Hans"] {
            let suffix = lang == "en" ? "en" : "zh"
            UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: lang, "photoFolders": [String]()], forName: UserDefaults.argumentDomain)
            let locale = Locale(identifier: lang)
            let langRoot = root.appendingPathComponent(suffix, isDirectory: true)
            let suiteName = "rawlab.w22.review.\(suffix).\(UUID().uuidString)"
            let isolatedDefaults = UserDefaults(suiteName: suiteName)!
            defer { isolatedDefaults.removePersistentDomain(forName: suiteName) }

            let model = MacUITestRobot.isolatedModel(root: langRoot)
            model.setGPUModePreference(.cpuOnly, persist: false)
            model.configureScopesPreferencesDefaults(isolatedDefaults)

            do {
                let runtime = MacUpdateRuntime()
                let viewCommands = MacViewCommandState()
                model.agentController.settingsStore.ipcTakeoverEnabled = true
                model.agentController.settingsStore.switchProvider(.openAICompatible)
                model.agentController.settingsStore.offlineOnly = false
                let settingsView = MacSettingsView(
                    runtime: runtime,
                    viewCommands: viewCommands,
                    selectedTab: .constant(.smartAssistant),
                    initialModelForPreview: model
                )
                .environment(\.locale, locale)
                .preferredColorScheme(.dark)
                let (sWin, sHost) = MacUITestRobot.window(settingsView, width: 640, height: 520, title: "Settings (\(suffix))")
                defer { sWin.contentView = nil; sWin.close() }
                try await Task.sleep(for: .milliseconds(80))
                let data = try MacUITestRobot.png(sHost)
                try data.write(to: output.appendingPathComponent("01-settings-agent-\(suffix).png"))
                print("SAVED: 01-settings-agent-\(suffix).png (\(data.count) bytes)")
                model.agentController.settingsStore.switchProvider(.localVLM)
            }

            do {
                let modal = AgentTakeoverConfirmationSheet(
                    prompt: PendingTakeoverConfirmation(
                        sessionID: "takeover-win-01-a1",
                        sourceKind: .agentMCP,
                        sourceNote: lang == "en"
                            ? "Recover clipped sky highlights and lift backlit portrait shadows (+0.65 EV)"
                            : "压回过曝天空高光并提亮逆光人像暗部（+0.65 EV）",
                        windowID: "win-01"
                    ),
                    onDecision: { _ in }
                )
                .environment(\.locale, locale)
                .preferredColorScheme(.dark)
                let (mWin, mHost) = MacUITestRobot.window(modal, width: 420, height: 240, title: "Takeover Modal (\(suffix))")
                mWin.appearance = NSAppearance(named: .darkAqua)
                defer { mWin.contentView = nil; mWin.close() }
                try await Task.sleep(for: .milliseconds(80))
                let data = try MacUITestRobot.png(mHost)
                try data.write(to: output.appendingPathComponent("02-takeover-modal-\(suffix).png"))
                print("SAVED: 02-takeover-modal-\(suffix).png (\(data.count) bytes)")
            }

            model.open(photo)
            try await MacUITestRobot.settle(model)
            model.setScopesPanelExpanded(true)
            model.inspection.monitorEnabled = true
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.48, y: 0.62))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.72, y: 0.18))
            _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.66, y: 0.66))
            for _ in 0..<40 {
                if model.scopesSnapshot?.anchors.count == 3 { break }
                try? await Task.sleep(for: .milliseconds(50))
            }

            let seededScopes = (try? await model.computeCurrentAgentScopes()) ?? AgentScopesMetrics(
                highlightClipPct: 0.4, shadowClipPct: 0.2, oversatPct: 0.8,
                lumaMean: 0.48, dynamicSpread: 0.62, meanSatPct: 32.0, p95SatPct: 58.0,
                castHint: "balanced",
                skinAnchor: AgentSkinAnchorTelemetry(detected: true, luma: 0.56, hueDeg: 23.0, inTargetWindow: true),
                histogramBins: []
            )
            let seededProposal = DarkroomAssistantProposal(
                prompt: lang == "en" ? "Recover highlights & preserve natural skin" : "压回高光并保留自然肤色",
                proposedChanges: [
                    "light.exposure": .number(0.55),
                    "light.highlights": .number(-28.0),
                    "light.shadows": .number(22.0),
                    "color.vibrance": .number(10.0),
                ],
                targetSettings: model.settings,
                targetFilmID: model.selectedFilmID,
                steps: [
                    DarkroomStepTrace(
                        stepIndex: 1,
                        phase: "reasoning",
                        summary: lang == "en" ? "Analyze sky highlights & skin anchor" : "分析天空高光与肤色锚点",
                        reasoning: lang == "en" ? "Sky highlight near clip; skin anchor #1 at 56% luma" : "天空接近裁切，1 号肤色锚点明度 56%",
                        proposedChanges: ["light.highlights": .number(-28.0)],
                        scopesAfter: seededScopes
                    ),
                    DarkroomStepTrace(
                        stepIndex: 2,
                        phase: "convergence",
                        summary: lang == "en" ? "Converged within highlight/gamut guardrails" : "已收敛至高光与色域安全阈值内",
                        reasoning: "highlight_clip_pct=0.4%, oversat_pct=0.8%",
                        proposedChanges: ["light.exposure": .number(0.55), "light.shadows": .number(22.0)],
                        scopesAfter: seededScopes
                    ),
                ],
                finalScopes: seededScopes,
                convergenceTriggered: true,
                jumpCheck: .none,
                requiresJumpConfirmation: false,
                jumpConfirmed: true,
                previewJPEGBase64: nil,
                photoPath: model.canonicalSnapshotPhotoKey(photo)
            )

            let (win, host) = MacUITestRobot.window(
                EditorView(model: model, seededAssistantProposal: seededProposal)
                    .environment(\.locale, locale)
                    .preferredColorScheme(.dark),
                width: 1440,
                height: 900,
                title: "W2-2 Review (\(suffix))"
            )
            defer { win.contentView = nil; win.close() }
            try await Task.sleep(for: .milliseconds(120))

            model.agentController.assistantSidebarOpen = false
            model.agentController.beginOrContinueTakeover(
                sessionID: "takeover-win-01-a1",
                sourceKind: .agentMCP,
                label: lang == "en" ? "Balancing exposure & skin tone" : "平衡曝光与自然肤色"
            )
            model.agentController.appendOrUpdateStep(AgentStepRecord(
                stepIndex: 1,
                title: lang == "en" ? "Inspect Scopes & skin anchor" : "分析示波器与肤色锚点",
                detail: "luma_mean=0.48, clip=0.4%",
                status: .completed
            ))
            model.agentController.appendOrUpdateStep(AgentStepRecord(
                stepIndex: 2,
                title: lang == "en" ? "Apply exposure & highlight recovery" : "应用曝光与高光压回",
                detail: "light.exposure=+0.55, light.highlights=-28",
                status: .running
            ))
            try await Task.sleep(for: .milliseconds(120))
            let shot3 = try MacUITestRobot.png(host)
            try shot3.write(to: output.appendingPathComponent("03-active-takeover-scopes-\(suffix).png"))
            print("SAVED: 03-active-takeover-scopes-\(suffix).png (\(shot3.count) bytes)")

            model.agentController.stopActiveTakeover()
            let nowMs = Int64(Date().timeIntervalSince1970 * 1000)
            let dummySnap = EditSnapshotEntry(
                snapshotID: "snap-baseline-01",
                photoKey: model.canonicalSnapshotPhotoKey(photo),
                rendition: .sdr,
                name: lang == "en" ? "Before agent edit" : "接管前基准",
                schemaVersion: 23,
                payloadJSON: Data("{}".utf8),
                createdAtMs: nowMs,
                updatedAtMs: nowMs
            )
            model.agentController.showRecentEditBanner(
                baselineSnapshot: dummySnap,
                photoPath: model.canonicalSnapshotPhotoKey(photo),
                sourceKind: .agentMCP,
                summary: lang == "en" ? "MCP: Sky highlight recovery & portrait lift" : "MCP：压回天空高光并提亮暗部"
            )
            try await Task.sleep(for: .milliseconds(120))
            let shot4 = try MacUITestRobot.png(host)
            try shot4.write(to: output.appendingPathComponent("04-recent-banner-\(suffix).png"))
            print("SAVED: 04-recent-banner-\(suffix).png (\(shot4.count) bytes)")

            model.agentController.dismissRecentEditBanner()
            model.agentController.assistantSidebarOpen = true
            model.toggleAssistantZeroWritePreview(seededProposal, enabled: true)
            model.agentController.steps = [
                AgentStepRecord(
                    stepIndex: 1,
                    title: lang == "en" ? "Analyze Scopes & 3 anchors" : "分析示波器与 3 个色彩锚点",
                    detail: "highlight_clip_pct=0.4%",
                    status: .completed
                ),
                AgentStepRecord(
                    stepIndex: 2,
                    title: lang == "en" ? "Auto-convergence pass" : "自动收敛校色",
                    detail: "skin_anchor in_target_window=true",
                    status: .completed
                ),
            ]
            try await Task.sleep(for: .milliseconds(150))
            let shot5 = try MacUITestRobot.png(host)
            try shot5.write(to: output.appendingPathComponent("05-darkroom-assistant-\(suffix).png"))
            print("SAVED: 05-darkroom-assistant-\(suffix).png (\(shot5.count) bytes)")
        }
    }

    @MainActor
    private static func runW23ReviewScreenshots(root: URL, output: URL) async throws {
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        try MacUITestRobot.check(AnalogBridge.isAvailable, "W2-3 Mac smoke requires AnalogBridge.isAvailable == true")
        let catalog = AnalogBridge.catalog()
        try MacUITestRobot.check(catalog?.stockItem(named: "CineStill 800T")?.displayName == "800T Halation-Free",
                                 "W2-3 Mac catalog must expose 800T Halation-Free display_name")
        try MacUITestRobot.check(!MacThirdPartyNoticesSheet.loadNotices().isEmpty,
                                 "W2-3 Mac bundle must expose ThirdPartyNotices.md")

        let photo = try makeRichSceneFixture(in: root)
        let model = MacUITestRobot.isolatedModel(root: root.appendingPathComponent("model"))
        model.open(photo)
        try await MacUITestRobot.settle(model)

        var film = FilmEmulsionSettings(
            enabled: true,
            stock: "CineStill 800T",
            outputMode: .negativeScan,
            negativeScan: AnalogNegativeScanPreset.cyan050AutoWbOn.settings
        )
        film.grain.amount = 0.25
        model.settings.filmEmulsionSettings = film
        try await MacUITestRobot.settle(model)

        let previewImage = model.result?.image
        let dockAndPreview = HStack(spacing: 0) {
            ZStack {
                Color(nsColor: .underPageBackgroundColor)
                if let cgImage = previewImage {
                    Image(decorative: cgImage, scale: 1.0)
                        .resizable()
                        .aspectRatio(contentMode: .fit)
                        .padding(20)
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            Divider()
            ScrollView {
                MacAnalogDarkroomControls(model: model)
                    .padding(14)
            }
            .frame(width: 340)
            .background(Color(nsColor: .windowBackgroundColor))
        }
        .preferredColorScheme(.dark)

        let (eWin, eHost) = MacUITestRobot.window(dockAndPreview, width: 1080, height: 820, title: "RawLab · Analog Darkroom")
        eWin.appearance = NSAppearance(named: .darkAqua)
        defer { eWin.contentView = nil; eWin.close() }
        try await Task.sleep(for: .milliseconds(160))
        let analogPng = try MacUITestRobot.png(eHost)
        try analogPng.write(to: output.appendingPathComponent("mac-analog-presets.png"))
        print("SAVED: mac-analog-presets.png (\(analogPng.count) bytes)")

        let noticesView = MacThirdPartyNoticesSheet()
            .preferredColorScheme(.dark)
        let (nWin, nHost) = MacUITestRobot.window(noticesView, width: 640, height: 520, title: "Third-Party Notices")
        nWin.appearance = NSAppearance(named: .darkAqua)
        defer { nWin.contentView = nil; nWin.close() }
        try await Task.sleep(for: .milliseconds(120))
        let noticesPng = try MacUITestRobot.png(nHost)
        try noticesPng.write(to: output.appendingPathComponent("mac-notices.png"))
        print("SAVED: mac-notices.png (\(noticesPng.count) bytes)")
    }

    @MainActor
    private static func runRecipesV6ReviewScreenshots(root: URL, output: URL) async throws {
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        UserDefaults.standard.setVolatileDomain([L10n.preferenceKey: "zh-Hans", "photoFolders": [String]()], forName: UserDefaults.argumentDomain)
        let locale = Locale(identifier: "zh-Hans")
        let photo = try makeRichSceneFixture(in: root.appendingPathComponent("scene", isDirectory: true))
        let model = MacUITestRobot.isolatedModel(root: root.appendingPathComponent("model", isDirectory: true))
        model.setGPUModePreference(.cpuOnly, persist: false)
        let (win, host) = MacUITestRobot.window(
            EditorView(model: model)
                .environment(\.locale, locale)
                .preferredColorScheme(.dark),
            width: 1380,
            height: 920,
            title: "RawLab · Master Recipes v6"
        )
        win.appearance = NSAppearance(named: .darkAqua)
        defer { win.contentView = nil; win.close() }

        model.open(photo)
        try await MacUITestRobot.settle(model)
        model.selectAdjustmentTool(.recipe)
        model.setMasterRecipePreviewPanelVisible(true)
        model.scheduleMasterRecipePreviews(immediate: true)
        for _ in 0..<200 {
            if model.masterRecipePreviews.count >= MasterRecipe.selectableRecipes.count { break }
            try await Task.sleep(for: .milliseconds(30))
        }
        try MacUITestRobot.check(MasterRecipe.selectableRecipes.count == 13 &&
                                 model.masterRecipePreviews.count == 13 &&
                                 !model.canApplyRecipeFromOriginal,
                                 "recipes-v6-review state 1: 13 selectable recipes, no recipe selected, applyFromOriginal disabled")
        try await Task.sleep(for: .milliseconds(120))
        let shot1 = try MacUITestRobot.png(host)
        try shot1.write(to: output.appendingPathComponent("01-no-recipe.png"))
        print("SAVED: 01-no-recipe.png (\(shot1.count) bytes)")

        model.settings.exposure = 0.55
        model.settings.highlights = -0.25
        model.settings.shadows = 0.20
        model.settings.temperature = 5800
        model.settings.tint = 8
        model.settings.whiteBalanceMode = .asShot
        model.selectMasterRecipe(.hamadaDaylightV2)
        try await MacUITestRobot.settle(model)
        try MacUITestRobot.check(model.settings.masterRecipeID == MasterRecipe.hamadaDaylightV2.id &&
                                 model.settings.hasActiveRecipeOverlay &&
                                 abs(model.settings.exposure - 0.55) < 1e-6 &&
                                 abs(model.settings.temperature - 5800) < 1e-6 &&
                                 model.canApplyRecipeFromOriginal,
                                 "recipes-v6-review state 2: v6 recipe active with preserved non-zero base values and applyFromOriginal enabled")
        try await Task.sleep(for: .milliseconds(120))
        let shot2 = try MacUITestRobot.png(host)
        try shot2.write(to: output.appendingPathComponent("02-v6-recipe-with-base.png"))
        print("SAVED: 02-v6-recipe-with-base.png (\(shot2.count) bytes)")

        model.applyCurrentRecipeFromOriginal()
        try await MacUITestRobot.settle(model)
        try MacUITestRobot.check(model.settings.masterRecipeID == MasterRecipe.hamadaDaylightV2.id &&
                                 model.settings.exposure == 0 && model.settings.highlights == 0 &&
                                 model.settings.shadows == 0 && model.settings.temperature == 6500 &&
                                 model.settings.tint == 0 && !model.canApplyRecipeFromOriginal,
                                 "recipes-v6-review state 3: after applyFromOriginal, five base values reset and button disabled")
        try await Task.sleep(for: .milliseconds(120))
        let shot3 = try MacUITestRobot.png(host)
        try shot3.write(to: output.appendingPathComponent("03-after-apply-from-original.png"))
        print("SAVED: 03-after-apply-from-original.png (\(shot3.count) bytes)")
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
                    let t = ny / 0.42
                    let sunDist = hypot(nx - 0.72, ny - 0.16)
                    let glow = max(0.0, 1.0 - sunDist / 0.25)
                    r = 45 + 145 * t + 65 * glow * glow
                    g = 95 + 85 * t + 45 * glow * glow
                    b = 205 - 75 * t + 20 * glow
                } else if nx < 0.34 {
                    let shade = 0.7 + 0.3 * sin(nx * 24) * 0.15 + (1 - ny) * 0.25
                    r = 198 * shade
                    g = 78 * shade
                    b = 62 * shade
                } else if nx < 0.58 {
                    let luma = 0.45 + 0.42 * (1 - (ny - 0.42) / 0.58)
                    r = 232 * luma
                    g = 170 * luma
                    b = 136 * luma
                } else if nx < 0.80 {
                    let wave = 0.75 + 0.25 * sin(nx * 35 + ny * 22)
                    r = 68 * wave
                    g = 172 * wave
                    b = 82 * wave
                } else {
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
