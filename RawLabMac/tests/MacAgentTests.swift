import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

private func check(_ condition: @autoclosure () -> Bool, _ label: String) {
    guard condition() else {
        fputs("FAIL: \(label)\n", stderr)
        exit(1)
    }
    print("PASS: \(label)")
}

@MainActor
private func waitUntil(_ timeout: TimeInterval = 20.0, _ condition: () -> Bool) async -> Bool {
    let deadline = Date().addingTimeInterval(timeout)
    while !condition() && Date() < deadline {
        try? await Task.sleep(nanoseconds: 25_000_000)
    }
    return condition()
}

private func makeRichFixturePNG(at url: URL) throws {
    let width = 320
    let height = 240
    var pixels = [UInt8](repeating: 255, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let off = (y * width + x) * 4
            if x < width / 2 {
                // Warm skin patch
                pixels[off] = 212
                pixels[off + 1] = 152
                pixels[off + 2] = 122
            } else if y < height / 2 {
                // Bright sky highlight
                pixels[off] = 238
                pixels[off + 1] = 242
                pixels[off + 2] = 250
            } else {
                // Foliage
                pixels[off] = 68
                pixels[off + 1] = 172
                pixels[off + 2] = 82
            }
            pixels[off + 3] = 255
        }
    }
    let space = CGColorSpace(name: CGColorSpace.sRGB)!
    let provider = CGDataProvider(data: Data(pixels) as CFData)!
    let img = CGImage(
        width: width,
        height: height,
        bitsPerComponent: 8,
        bitsPerPixel: 32,
        bytesPerRow: width * 4,
        space: space,
        bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue),
        provider: provider,
        decode: nil,
        shouldInterpolate: false,
        intent: .defaultIntent
    )!
    guard let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil) else {
        throw RenderError.failed("PNG destination failed")
    }
    CGImageDestinationAddImage(dest, img, nil)
    guard CGImageDestinationFinalize(dest) else {
        throw RenderError.failed("PNG finalize failed")
    }
}

@main
struct MacAgentTests {
    static func main() {
        setbuf(stdout, nil)
        setbuf(stderr, nil)
        let args = CommandLine.arguments
        if let serveIdx = args.firstIndex(of: "--serve-for-python-e2e"),
           args.indices.contains(serveIdx + 2) {
            let ipcDir = URL(fileURLWithPath: args[serveIdx + 1], isDirectory: true)
            let photoURL = URL(fileURLWithPath: args[serveIdx + 2])
            let app = NSApplication.shared
            app.setActivationPolicy(.prohibited)
            Task { @MainActor in
                do {
                    try await serveForPythonE2E(ipcDir: ipcDir, photoURL: photoURL)
                } catch {
                    fputs("E2E server error: \(error)\n", stderr)
                    exit(1)
                }
            }
            app.run()
            return
        }

        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        Task { @MainActor in
            do {
                try await runAllTests()
                exit(0)
            } catch {
                fputs("FAIL: \(error)\n", stderr)
                exit(1)
            }
        }
        app.run()
    }

    @MainActor
    static func serveForPythonE2E(ipcDir: URL, photoURL: URL) async throws {
        let scratch = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-e2e-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        let suiteName = "com.rawlab.agent.e2e.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        let store = DarkroomAgentSettingsStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        let model = EditorModel(
            lookDirectory: scratch.appendingPathComponent("Looks"),
            editDirectory: scratch.appendingPathComponent("Edits"),
            batchDirectory: scratch.appendingPathComponent("Batch"),
            presetDirectory: scratch.appendingPathComponent("Presets")
        )
        // Use isolated settings store on controller
        model.agentController.autoTakeoverDecisionForTesting = true
        model.open(photoURL)
        _ = await waitUntil(20.0) { !model.busy && model.result != nil }
        model.agentController.settingsStore.ipcTakeoverEnabled = true
        model.startAgentIpcServerIfNeeded(directoryURL: ipcDir, windowID: model.agentController.windowID)
        print("READY \(ipcDir.path)")
        fflush(stdout)
        _ = store
        // Keep running until SIGTERM/SIGINT from test harness
        try await Task.sleep(for: .seconds(60))
    }

    @MainActor
    static func runAllTests() async throws {
        testV25MapperAndGuardrails()
        testKeychainRedactionAndVlmPreconditions()
        try await testOfflineDarkroomReplayFixture()
        try await testEditorModelAgentTakeoverUndoBaselineAndIpc()
        print("ALL MAC AGENT TESTS PASSED")
    }

    static func testV25MapperAndGuardrails() {
        let raw: [String: Any] = [
            "light.exposure": 12.0, // > 5.0 -> clamped to 5.0
            "light.contrast": "NaN", // non-finite string -> scrubbed
            "light.highlights": Double.infinity, // Inf -> scrubbed
            "light.shadows": -150.0, // < -100.0 -> clamped to -100.0
            "unknown.field": 1.0, // unknown -> dropped
            "detail.denoise.post_rgb": 25.0,
        ]
        let cleaned = AgentV25ParameterMapper.sanitizeAndClampChanges(raw, isHDREditing: false)
        check(cleaned["light.exposure"]?.numberValue == 5.0, "clamps exposure to +5.0 EV")
        check(cleaned["light.contrast"] == nil, "scrubs NaN contrast")
        check(cleaned["light.highlights"] == nil, "scrubs Inf highlights")
        check(cleaned["light.shadows"]?.numberValue == -100.0, "clamps shadows to -100.0")
        check(cleaned["unknown.field"] == nil, "drops unknown parameter")

        let current = Adjustments()
        let jumpEV = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.exposure": .number(2.4)],
            currentSettings: current
        )
        check(jumpEV.requiresConfirmation, "flags |ΔEV| > 2.0 large jump")

        let jumpShadows = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.shadows": .number(60.0)],
            currentSettings: current
        )
        check(jumpShadows.requiresConfirmation, "flags |Δshadows| > 55 large jump")

        let safeJump = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.exposure": .number(0.8), "light.shadows": .number(25.0)],
            currentSettings: current
        )
        check(!safeJump.requiresConfirmation, "allows moderate adjustments without jump confirmation")
    }

    static func testKeychainRedactionAndVlmPreconditions() {
        let suiteName = "com.rawlab.agent.test.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        let memStore = InMemoryAgentSecretStore()
        let settings = DarkroomAgentSettingsStore(defaults: defaults, secretStore: memStore)
        check(settings.ipcTakeoverEnabled == true, "IPC takeover defaults ON")
        check(settings.offlineOnly == true, "local VLM defaults offlineOnly=true")

        try? settings.saveAPIKey("sk-secret-key-987654321", for: .openAICompatible)
        check((try? settings.loadAPIKey(for: .openAICompatible)) == "sk-secret-key-987654321", "API key saved in secret store")
        check(defaults.dictionaryRepresentation().values.allSatisfy { String(describing: $0).contains("sk-secret") == false },
              "API key never persisted in UserDefaults")

        let redacted = AgentSecretRedactor.redact(
            "Authorization: Bearer sk-secret-key-987654321 failed with x-goog-api-key=AIzaSyAbCdEf1234567890",
            extraSecrets: ["sk-secret-key-987654321"]
        )
        check(!redacted.contains("sk-secret-key-987654321") && !redacted.contains("AIzaSyAbCdEf"),
              "AgentSecretRedactor strips Bearer, sk-*, and AIza* tokens")

        let cloudBlockedConfig = AgentVlmProviderConfig(
            providerKind: .openAICompatible,
            endpointURL: "https://api.openai.com/v1",
            model: "gpt-4o",
            offlineOnly: true,
            cloudUploadConsentGranted: true
        )
        let blockedClient = HttpAgentVlmClient(config: cloudBlockedConfig, apiKey: "sk-test-key-123456")
        var hitOfflineError = false
        do {
            try blockedClient.validatePreconditions(willUploadImage: true)
        } catch AgentVlmClientError.offlineBlocked {
            hitOfflineError = true
        } catch {}
        check(hitOfflineError, "offlineOnly blocks cloud non-loopback endpoint")

        let consentMissingConfig = AgentVlmProviderConfig(
            providerKind: .anthropic,
            endpointURL: "https://api.anthropic.com/v1",
            model: "claude-3-7-sonnet-latest",
            offlineOnly: false,
            cloudUploadConsentGranted: false
        )
        let consentClient = HttpAgentVlmClient(config: consentMissingConfig, apiKey: "sk-ant-test-123456")
        var hitConsentError = false
        do {
            try consentClient.validatePreconditions(willUploadImage: true)
        } catch AgentVlmClientError.cloudConsentRequired {
            hitConsentError = true
        } catch {}
        check(hitConsentError, "cloud upload requires explicit user consent")
    }

    static func testOfflineDarkroomReplayFixture() async throws {
        let cwd = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
        let fixtureURL = cwd.appendingPathComponent("Shared/fixtures/agent-darkroom-replay-v1.json")
        let data = try Data(contentsOf: fixtureURL)
        let root = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        let cases = root["replay_cases"] as! [[String: Any]]
        check(cases.count == 5, "Loaded all 5 replay cases from agent-darkroom-replay-v1.json")

        for item in cases {
            let id = item["id"] as! String
            let photo = item["photo"] as! [String: Any]
            let initialUI = (photo["initial_ui_state"] as? [String: Any]) ?? [:]
            let initialScopesDict = (photo["initial_scopes"] as? [String: Any]) ?? [:]
            let turnsRaw = item["mock_vlm_turns"] as! [[String: Any]]
            let expected = item["expected"] as! [String: Any]

            var scriptedTurns: [AgentVlmPlannerResponse] = []
            var stepScopes: [AgentScopesMetrics] = []
            var confirmJump = false

            for (idx, turn) in turnsRaw.enumerated() {
                if let c = turn["confirm_large_jump"] as? Bool, c {
                    confirmJump = true
                }
                let changesDict = (turn["changes"] as? [String: Any])
                    ?? ((turn["adjustments_override"] as? [String: Any])?["changes"] as? [String: Any])
                    ?? [:]
                var changesJSON: [String: JSONValue] = [:]
                for (k, v) in changesDict {
                    if let jv = JSONValue.from(foundation: v) {
                        changesJSON[k] = jv
                    }
                }
                let isDone = (idx == turnsRaw.count - 1) || ((turnsRaw.indices.contains(idx + 1)) && (turnsRaw[idx + 1]["is_convergence_step"] as? Bool == true))
                scriptedTurns.append(AgentVlmPlannerResponse(
                    stepSummary: (turn["action"] as? String) ?? "step",
                    reasoning: (turn["convergence_reason"] as? String) ?? id,
                    changes: changesJSON,
                    done: isDone
                ))
                if let post = turn["post_scopes"] as? [String: Any] {
                    stepScopes.append(parseFixtureScopes(post))
                } else {
                    stepScopes.append(parseFixtureScopes(initialScopesDict))
                }
            }

            let initialMetrics = parseFixtureScopes(initialScopesDict)
            final class ReplayBox: @unchecked Sendable {
                var idx = 0
                var settings = Adjustments()
                let scopes: [AgentScopesMetrics]
                init(scopes: [AgentScopesMetrics]) { self.scopes = scopes }
            }
            let box = ReplayBox(scopes: stepScopes)
            var dummyFilm = ""
            try AgentV25ParameterMapper.applyChanges(initialUI, to: &box.settings, filmID: &dummyFilm, films: [])

            let adapter = DarkroomEnvironmentAdapter(
                isHDREditing: { false },
                currentSettings: { box.settings },
                currentStateUI: { ["parameters": .object([:])] },
                currentScopes: { initialMetrics },
                renderZeroWritePreview: { _ in
                    let i = min(box.idx, max(0, box.scopes.count - 1))
                    box.idx += 1
                    return (scopes: box.scopes[i], jpegBase64: nil)
                }
            )
            let mockClient = MockScriptedVlmClient(turns: scriptedTurns)
            let orchestrator = DarkroomAgentOrchestrator(vlmClient: mockClient)
            let result = try await orchestrator.run(
                userPrompt: id,
                anchors: [],
                adapter: adapter,
                confirmLargeJump: confirmJump
            )

            check(result.zeroWrite, "\(id): zero_write verified")
            if let expConv = expected["convergence_steps_executed"] as? Int {
                check((result.convergenceTriggered ? 1 : 0) == expConv, "\(id): convergence_steps_executed == \(expConv)")
            }
            if id == "mask_stack_v1_and_large_jump_guardrail" {
                let unconfirmed = try await orchestrator.run(
                    userPrompt: id,
                    anchors: [],
                    adapter: adapter,
                    confirmLargeJump: false
                )
                check(unconfirmed.requiresJumpConfirmation, "\(id): unconfirmed jump requires confirmation")
            }
            if id == "finite_and_schema_clamp_and_zero_write_preview" {
                check(result.proposedChanges["light.exposure"]?.numberValue == 5.0, "\(id): exposure clamped to 5.0")
                check(result.proposedChanges["light.contrast"] == nil, "\(id): NaN contrast scrubbed")
            }
        }
    }

    private static func parseFixtureScopes(_ dict: [String: Any]) -> AgentScopesMetrics {
        let skinDict = (dict["skin_anchor"] as? [String: Any]) ?? [:]
        let skin = AgentSkinAnchorTelemetry(
            detected: (skinDict["detected"] as? Bool) ?? false,
            luma: ((skinDict["lightness_pct"] as? Double) ?? 50.0) / 100.0,
            hueDeg: (skinDict["hue_deg"] as? Double) ?? 22.0,
            inTargetWindow: (skinDict["in_target_window"] as? Bool) ?? true
        )
        return AgentScopesMetrics(
            highlightClipPct: (dict["highlight_clip_pct"] as? Double) ?? 0.2,
            shadowClipPct: (dict["shadow_clip_pct"] as? Double) ?? 0.2,
            oversatPct: (dict["oversat_pct"] as? Double) ?? 0.2,
            lumaMean: (dict["luma_mean"] as? Double) ?? 0.5,
            dynamicSpread: 0.6,
            meanSatPct: 30.0,
            p95SatPct: 55.0,
            castHint: "balanced",
            skinAnchor: skin,
            histogramBins: []
        )
    }

    @MainActor
    static func testEditorModelAgentTakeoverUndoBaselineAndIpc() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-agent-test-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let photo = root.appendingPathComponent("scene.png")
        try makeRichFixturePNG(at: photo)

        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("Looks"),
            editDirectory: root.appendingPathComponent("Edits"),
            batchDirectory: root.appendingPathComponent("Batch"),
            presetDirectory: root.appendingPathComponent("Presets")
        )
        model.open(photo)
        let settled = await waitUntil(20.0) { !model.busy && model.result != nil }
        check(settled, "EditorModel opens and renders fixture (busy=\(model.busy), result=\(model.result != nil), error=\(model.error ?? "nil"))")

        // Pin up to 4 anchors
        _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.25, y: 0.5))
        _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.75, y: 0.25))
        check(model.collectAgentRegionAnchors().count == 2, "collects InspectionAnchor probes")

        // 1. Offline #784 Darkroom Assistant with zero-write preview + Mask Stack v1 + 1-step atomic Undo + Save Preset
        let maskLayer = LocalMaskLayer(
            id: "mask-1",
            name: "Subject Radial",
            enabled: true,
            inverted: false,
            components: [
                LocalMaskComponent(
                    id: "comp-1",
                    op: .add,
                    payload: .radial(LocalMaskRadial(center: .init(x: 0.25, y: 0.5), radiusX: 0.35, radiusY: 0.35, rotationDeg: 0, feather: 50))
                )
            ],
            adjustments: LocalMaskAdjustments(exposureEv: 0.45)
        )
        let maskStack = LocalMaskStackSettings(layers: [maskLayer])
        let maskJSONObj = try JSONSerialization.jsonObject(with: JSONEncoder().encode(maskStack))
        let maskJSONVal = JSONValue.from(foundation: maskJSONObj)!

        let mockVlm = MockScriptedVlmClient(turns: [
            AgentVlmPlannerResponse(
                stepSummary: "Lift shadows + subject radial",
                reasoning: "Recover underexposed face and lift subject locally",
                changes: [
                    "light.exposure": .number(0.65),
                    "light.shadows": .number(24.0),
                    "local.masks": maskJSONVal,
                ],
                done: true
            )
        ])

        let proposal = try await model.runDarkroomAssistant(prompt: "Brighten portrait subject", vlmClient: mockVlm)
        check(model.agentController.isAssistantPreviewActive, "Zero-write live preview activates without saving")
        check(abs(model.settings.exposure - 0.0) < 1e-6, "Zero-write preview does not mutate committed model.settings")
        check(model.editSnapshots.isEmpty, "Zero-write preview creates 0 snapshots before Apply")

        model.toggleAssistantZeroWritePreview(proposal, enabled: false)
        check(!model.agentController.isAssistantPreviewActive, "Zero-write preview toggles off cleanly")
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)

        let baseline = try model.applyDarkroomProposal(proposal)
        check(abs(model.settings.exposure - 0.65) < 1e-6, "Apply commits exposure delta")
        check(model.settings.localMaskSettings.layers.count == 1, "Apply commits Mask Stack v1")
        check(model.editSnapshots.contains(where: { $0.snapshotID == baseline.snapshotID }), "Pre-session baseline snapshot created")

        let provenance = try model.editStore?.provenance(for: photo)
        check(provenance?.sourceKind == .agentAssistant, "Provenance records agent_assistant")

        let preset = try model.saveDarkroomProposalAsPreset(proposal, name: "Agent Portrait Lift")
        check(preset.name == "Agent Portrait Lift", "Saves Darkroom Assistant proposal as reusable preset")

        // Single-step atomic Undo reverts both scalar exposure/shadows AND Mask Stack v1!
        model.undoAdjustment()
        check(abs(model.settings.exposure - 0.0) < 1e-6 && model.settings.localMaskSettings.layers.isEmpty,
              "Single-step atomic Undo reverts exposure + Mask Stack v1")

        // 2. Real UDS IPC server + permission_denied + user_revoked + apply_edits + restoreBeforeAgentEdit
        let shortIPC = URL(fileURLWithPath: "/tmp/rl-mac-ipc-\(getpid())", isDirectory: true)
        try FileManager.default.createDirectory(at: shortIPC, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: shortIPC) }

        model.startAgentIpcServerIfNeeded(directoryURL: shortIPC, windowID: "win-01")
        defer { model.stopAgentIpcServer() }
        guard let server = model.agentIpcServer else {
            check(false, "IPC server started")
            return
        }

        let discAttrs = try FileManager.default.attributesOfItem(atPath: server.discoveryURL.path)
        let sockAttrs = try FileManager.default.attributesOfItem(atPath: server.socketURL.path)
        check((discAttrs[.posixPermissions] as? Int) == 0o600, "Discovery file has 0600 permissions")
        check((sockAttrs[.posixPermissions] as? Int) == 0o600, "UDS socket has 0600 permissions")

        // Test toggle off -> permission_denied (-32011)
        model.agentController.settingsStore.ipcTakeoverEnabled = false
        let deniedReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 1, "method": "get_state",
            "params": ["_auth": ["token": server.bearerToken], "window_id": "win-01"],
        ])
        let deniedResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(deniedReq)) as! [String: Any]
        check(((deniedResp["error"] as? [String: Any])?["code"] as? Int) == -32011, "IPC returns permission_denied when disabled")
        model.agentController.settingsStore.ipcTakeoverEnabled = true

        // Test first takeover denied -> user_revoked (-32010)
        model.agentController.autoTakeoverDecisionForTesting = false
        let revokeReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 2, "method": "apply_edits",
            "params": [
                "_auth": ["token": server.bearerToken],
                "session_id": "sess-denied",
                "changes": ["light.exposure": 0.4],
                "provenance": ["source_kind": "agent_mcp", "source_note": "Test deny"],
            ],
        ])
        let revokeResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(revokeReq)) as! [String: Any]
        check(((revokeResp["error"] as? [String: Any])?["code"] as? Int) == -32010, "First takeover Deny returns user_revoked (-32010)")

        // Test takeover allowed -> locks controls, applies edit, then Stop revokes
        model.agentController.autoTakeoverDecisionForTesting = true
        let allowReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 3, "method": "apply_edits",
            "params": [
                "_auth": ["token": server.bearerToken],
                "session_id": "sess-allowed",
                "changes": ["light.exposure": 0.9, "light.highlights": -25.0],
                "provenance": ["source_kind": "agent_mcp", "source_note": "IPC highlight recovery"],
            ],
        ])
        let allowResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(allowReq)) as! [String: Any]
        check((allowResp["result"] as? [String: Any])?["applied"] as? Bool == true, "IPC apply_edits succeeds when allowed (resp=\(allowResp))")
        check(model.isAgentTakeoverLocked, "Window controls lock during active takeover")
        check(!model.canApplySettings && !model.canExport, "canApplySettings and canExport lock during takeover")

        // Stop button -> unlocks & populates Recent Agent Edit Banner -> Restore before agent edit!
        model.agentController.stopActiveTakeover()
        check(!model.isAgentTakeoverLocked, "Stop Takeover immediately unlocks controls")
        check(model.agentController.recentAgentEditBanner != nil, "Recent Agent Edit Banner shown after Stop/Release")

        let afterStopReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 4, "method": "apply_edits",
            "params": [
                "_auth": ["token": server.bearerToken],
                "session_id": "sess-allowed",
                "changes": ["light.exposure": 0.2],
                "provenance": ["source_kind": "agent_mcp", "source_note": "Should be revoked"],
            ],
        ])
        let afterStopResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(afterStopReq)) as! [String: Any]
        check(((afterStopResp["error"] as? [String: Any])?["code"] as? Int) == -32010, "Revoked session returns user_revoked (-32010)")

        check(model.restoreBeforeAgentEdit(), "Restore before agent edit succeeds")
        check(abs(model.settings.exposure - 0.0) < 1e-6, "Restore before agent edit restores baseline exposure")
    }
}
