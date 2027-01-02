import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import UniformTypeIdentifiers

func check(_ condition: @autoclosure () throws -> Bool, _ label: String) rethrows {
    guard try condition() else {
        fputs("FAIL: \(label)\n", stderr)
        exit(1)
    }
    print("PASS: \(label)")
}

@MainActor
func waitUntil(_ timeout: TimeInterval = 20.0, _ condition: () -> Bool) async -> Bool {
    let deadline = Date().addingTimeInterval(timeout)
    while !condition() && Date() < deadline {
        try? await Task.sleep(nanoseconds: 25_000_000)
    }
    return condition()
}

func makeRichFixturePNG(at url: URL) throws {
    let width = 320
    let height = 240
    var pixels = [UInt8](repeating: 255, count: width * height * 4)
    for y in 0..<height {
        for x in 0..<width {
            let off = (y * width + x) * 4
            if x < width / 2 {
                pixels[off] = 212
                pixels[off + 1] = 152
                pixels[off + 2] = 122
            } else if y < height / 2 {
                pixels[off] = 238
                pixels[off + 1] = 242
                pixels[off + 2] = 250
            } else {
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
        model.agentController.autoTakeoverDecisionForTesting = true
        model.open(photoURL)
        _ = await waitUntil(20.0) { !model.busy && model.result != nil }
        model.agentController.settingsStore.ipcTakeoverEnabled = true
        model.startAgentIpcServerIfNeeded(directoryURL: ipcDir, windowID: model.agentController.windowID)
        print("READY \(ipcDir.path)")
        fflush(stdout)
        _ = store
        try await Task.sleep(for: .seconds(60))
    }

    @MainActor
    static func runAllTests() async throws {
        try await testAgentRasterWhiteBalanceRealRender()
        try await testAgentWaveletDenoiseCrossPlatformAndUndo(); try await testAgentToneCurveV30()
        try testAgentReplaceClearsActiveV6RecipeEffectsAndKeepsUserAnalog()
        try await testUnknownLookIsNamedAsLeftOut()
        try await testAgentEditsLandOnTheirPhoto()
        try await testPhotoSwitchedWhileThePromptWaits()
        try await testPlansOfAStoppedRunOrAnotherPhotoShowNothing()
        try await testAgentMaskEditsRespectWhatWasRead()
        try await testProposalKeepsTheUsersLaterMaskChanges()
        try await testSavesOfAnotherProcessAreNotLost()
        try await testAgentEditOutcomesAreShownInTheAppsLanguage()
        try await testRestoreGoesBackToTheStateBeforeTheLastTakeover()
        try await testRunningStrokeIsKeptAndNoneStartsDuringATakeover()
        try await testClosingTheSidebarEndsThePreview()
        try await testQuarterTurnsGoRound()
        try await test4dAppliedProposalStateAndPreviewConsistency()
        try await test4cProposalCachingTilesAppliedStatePercentHdrReplaceIntClampAndTakeoverLock()
        try await testRev2BrushOmitComponentsAndApprovalRace()
        try testRandomInterleavedAgentAndUserEditsInvariant()
        try testImageMaskRefusalsAreLocalizedInUiAndEnglishInProtocol()
        try await testAgentMaskEditsFixtureAndEndToEnd()
        try testMaskEditListRebuildsTheSameMasks()
        try await testAssistantMaskEditsOnMasksWithoutIDsAndInHDR()
        try testShorthandMaskAdjustmentsPreserveUnnamedSlidersAndToneCurve()
        testV25MapperAndGuardrails()
        try testDarkroomSkillAndV25AdvancedMapper()
        try testGeometryV25MapperAndCropDiffDisambiguation()
        testKeychainRedactionAndVlmPreconditions()
        try testSharedScopeMetricsFixture()
        try testScopeAnchorIndexSurvivesFailedProbe()
        try testScopeProbeMatchesCoreCanonicalRadiusAndLuma()
        try testAgentPolicyMatchesSharedSpec()
        try await testOfflineDarkroomReplayFixture()
        try await testComputeCurrentAgentScopesOffMainActorAndEpochFence()
        try await testEditorModelAgentTakeoverUndoBaselineAndIpc()
        try await testAgentsEditImageMasksWithoutTheirData()
        try testReplaceModePreservesUserWork()
        try await testDarkroomAssistantSkipsStaleMasksAndKeepsPreviewInSync()
        try await testAgentDetailTileInvalidationPreviewOverrideAndCanvasGuard()
        print("ALL MAC AGENT TESTS PASSED")
    }

    static func testV25MapperAndGuardrails() {
        let raw: [String: Any] = [
            "light.exposure": 12.0,
            "light.contrast": "NaN",
            "light.highlights": Double.infinity,
            "light.shadows": -150.0,
            "unknown.field": 1.0,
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

        var warmSettings = Adjustments()
        warmSettings.exposure = 1.8
        let diffJumpSafe = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.exposure": .number(0.5)],
            mode: "diff",
            currentSettings: warmSettings
        )
        check(!diffJumpSafe.requiresConfirmation, "diff mode checks |delta| (0.5 <= 2.0), not absolute target (2.3)")

        let diffJumpLarge = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.exposure": .number(-2.2)],
            mode: "diff",
            currentSettings: warmSettings
        )
        check(diffJumpLarge.requiresConfirmation, "diff mode flags |delta| > 2.0")

        let diffReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            ["light.exposure": -0.25, "color.white_balance.temperature_kelvin": 700.0],
            mode: "diff",
            currentUIState: [
                "light.exposure": .number(0.8),
                "color.white_balance.temperature_kelvin": .number(5400.0),
            ],
            isHDREditing: false
        )
        check(abs((diffReport.nextUIState["light.exposure"]?.numberValue ?? 0) - 0.55) < 1e-6,
              "diff mode adds exposure delta (0.8 - 0.25 = 0.55)")
        check(abs((diffReport.nextUIState["color.white_balance.temperature_kelvin"]?.numberValue ?? 0) - 6100.0) < 1e-6,
              "diff mode adds kelvin delta (5400 + 700 = 6100)")

        let targetReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            [
                "color.white_balance.temperature_kelvin": 6350.0,
                "effects.halation.threshold": 76.0,
                "effects.bloom.threshold": 72.0,
                "detail.sharpening.masking": 72.0,
            ],
            mode: "diff",
            currentUIState: [
                "color.white_balance.temperature_kelvin": .number(6046.0),
                "effects.halation.threshold": .number(75.0),
                "effects.bloom.threshold": .number(70.0),
                "detail.sharpening.masking": .number(72.0),
            ],
            isHDREditing: false
        )
        check(targetReport.clampedOrScrubbedFields.isEmpty, "diff mode disambiguates absolute Kelvin/threshold targets without clamping")
        check(abs((targetReport.nextUIState["color.white_balance.temperature_kelvin"]?.numberValue ?? 0) - 6350.0) < 1e-6,
              "diff mode treats >=2000K input as target Kelvin (6350, not 12396)")
        check(abs((targetReport.sanitizedChanges["color.white_balance.temperature_kelvin"]?.numberValue ?? 0) - 304.0) < 1e-6,
              "diff mode converts target Kelvin to signed delta (+304)")
        check(abs((targetReport.nextUIState["effects.halation.threshold"]?.numberValue ?? 0) - 76.0) < 1e-6
              && abs((targetReport.nextUIState["effects.bloom.threshold"]?.numberValue ?? 0) - 72.0) < 1e-6
              && abs((targetReport.nextUIState["detail.sharpening.masking"]?.numberValue ?? 0) - 72.0) < 1e-6,
              "diff mode treats overflowing 40..98 threshold/masking inputs as target values")

        let deltaClampReport = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            ["effects.halation.threshold": -8.0, "effects.bloom.threshold": 120.0],
            mode: "diff",
            currentUIState: ["effects.halation.threshold": .number(75.0), "effects.bloom.threshold": .number(70.0)],
            isHDREditing: false
        )
        check(abs((deltaClampReport.nextUIState["effects.halation.threshold"]?.numberValue ?? 0) - 67.0) < 1e-6,
              "diff mode preserves signed negative threshold delta (75 - 8 = 67)")
        check(deltaClampReport.clampedOrScrubbedFields.contains("effects.bloom.threshold"),
              "diff mode still clamps genuine out-of-range threshold values (>98)")

        let expSanitized = AgentV25ParameterMapper.sanitizeAndClampChanges(
            ["light.exposure_mode": "preview_display"],
            isHDREditing: false
        )
        check(expSanitized["light.exposure_mode"]?.stringValue == "preview_display",
              "accepts preview_display exposure mode without scrubbing")
        var agentExpSettings = Adjustments()
        var agentExpFilm = ""
        let initialSnap = AgentV25ParameterMapper.snapshotUIState(
            from: agentExpSettings, filmID: agentExpFilm, activePhotoPath: nil, windowID: "w", isRaw: true
        )
        check((initialSnap["state_ui"]?.objectValue?["light.exposure_mode"]?.stringValue) == "preview_display",
              "default Agent snapshot emits preview_display")
        _ = try? AgentV25ParameterMapper.applyChanges(
            ["light.exposure_mode": "preview"], to: &agentExpSettings, filmID: &agentExpFilm, films: []
        )
        check(agentExpSettings.exposureMode == .preview, "Agent applyChanges switches to legacy preview")
        _ = try? AgentV25ParameterMapper.applyChanges(
            ["light.exposure_mode": "preview_display"], to: &agentExpSettings, filmID: &agentExpFilm, films: []
        )
        check(agentExpSettings.exposureMode == .previewDisplay, "Agent applyChanges preserves preview_display")
    }

    static func testDarkroomSkillAndV25AdvancedMapper() throws {
        func cjk(_ hex: String) -> String {
            String(hex.split(separator: "-").compactMap { UInt32($0, radix: 16).flatMap(UnicodeScalar.init) }.map(Character.init))
        }
        check(DarkroomSkillProfile.allCases.count == 7, "DarkroomSkillProfile has 7 profiles")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: cjk("9ed1-767d-7985-610f"), anchors: []) == .monochromeZen, "infers monochromeZen from zh prompt")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: "Night neon street", anchors: []) == .nightCinema, "infers nightCinema from en prompt")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: cjk("65e5-7cfb-9752-7a7a"), anchors: []) == .japaneseAiry, "infers japaneseAiry from zh prompt")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: "Vintage Portra film", anchors: []) == .analogFilm, "infers analogFilm from en prompt")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: "Soft portrait skin", anchors: []) == .portraitSkin, "infers portraitSkin from en prompt")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: cjk("96ea-5c71-65e5-843d"), anchors: []) == .landscapeDepth, "infers landscapeDepth from zh prompt")
        let skinAnchor = AgentRegionAnchor(id: "a1", x: 0.5, y: 0.5, r: 210, g: 155, b: 125, luma: 0.65, hueDeg: 24, satPct: 30, kind: "skin")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .auto, intent: "fix lighting", anchors: [skinAnchor]) == .portraitSkin, "infers portraitSkin from skin anchor")
        check(DarkroomSkillGuide.inferEffectiveProfile(requested: .nightCinema, intent: "portrait", anchors: []) == .nightCinema, "explicit profile overrides auto inference")

        let md = "---\nname: mac-demo\n---\n\n# Keep Highlights Soft\nUse bloom 8."
        check(DarkroomSkillGuide.stripYAMLFrontmatter(md) == "# Keep Highlights Soft\nUse bloom 8.", "strips YAML frontmatter")
        let prompt = DarkroomSkillGuide.buildSystemPrompt(requestedProfile: .portraitSkin, intent: "portrait", anchors: [], customSkillMarkdown: md, isConvergence: true)
        check(prompt.contains("CORE B->S->H DARKROOM RULES"), "prompt includes core B->S->H rules")
        check(prompt.contains("SCENE PROFILE [portrait_skin]"), "prompt includes selected scene profile")
        check(prompt.contains("# Keep Highlights Soft") && !prompt.contains("name: mac-demo"), "prompt embeds custom markdown without frontmatter")
        check(prompt.contains("CONVERGENCE PASS"), "prompt includes convergence pass directive")

        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-skill-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }
        let nulURL = tempDir.appendingPathComponent("bad.md")
        try Data([0x23, 0x20, 0x00, 0x61]).write(to: nulURL)
        var rejectedNul = false
        do { _ = try DarkroomSkillGuide.loadCustomSkillMarkdown(from: nulURL.path) } catch { rejectedNul = true }
        check(rejectedNul, "loadCustomSkillMarkdown rejects NUL bytes")

        let goodURL = tempDir.appendingPathComponent("good.md")
        try md.write(to: goodURL, atomically: true, encoding: .utf8)
        let suiteName = "com.rawlab.agent.skill.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        let store = DarkroomAgentSettingsStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        store.skillProfile = .japaneseAiry
        store.customSkillPath = goodURL.path
        let reloaded = DarkroomAgentSettingsStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        check(reloaded.skillProfile == .japaneseAiry && reloaded.customSkillPath == goodURL.path, "DarkroomAgentSettingsStore persists skillProfile and customSkillPath")
        check(reloaded.loadActiveCustomSkillMarkdown()?.contains("Use bloom 8.") == true, "loadActiveCustomSkillMarkdown loads stripped markdown")

        var settings = Adjustments()
        var filmID = ""
        let changes: [String: Any] = [
            "color.calibration.red_hue": 12.0,
            "color.calibration.blue_saturation": 18.0,
            "color.grading.shadows": ["hue": 212.0, "saturation": 14.0, "luminance": -4.0],
            "color.grading.global": ["hue": 42.0, "saturation": 6.0, "luminance": 2.0],
            "color.grading.blending": 12.0,
            "color.grading.balance": -12.0,
            "light.curve.apply_to_luminosity": true,
            "light.curve.parametric": ["highlights": -18.0, "shadows": 16.0, "split_shadow": 0.22, "split_midtone": 0.50, "split_highlight": 0.78],
            "color.point_color": ["swatches": [["src_hue": 24.0, "src_saturation": 0.32, "src_luminance": 0.65, "variance": 22.0]]],
            "color.selective_color": ["method": "relative", "bands": ["whites": ["yellow": 4.0], "blacks": ["cyan": 3.0]]],
            "color.bw.enabled": true,
            "color.bw.mixer": ["blue": -45.0, "orange": 18.0],
            "effects.grain.tone_curve": "negative_asymmetric",
            "effects.grain.format_preset": "135",
            "effects.halation.amount": 16.0,
            "effects.bloom.amount": 10.0,
            "geometry.lens.defringe_purple_amount": 4.0,
            "local.masks": [[
                "id": "mist-1",
                "name": "Mist Band",
                "components": [
                    ["kind": "luminance_range", "low": 0.55, "high": 0.95],
                    ["kind": "low_sat_protect", "op": "subtract", "threshold": 0.3, "strength": 80.0],
                ],
                "adjustments": ["effects.dehaze": 12.0, "light.highlights": -20.0],
            ]],
        ]
        try AgentV25ParameterMapper.applyChanges(changes, to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui")
        check(settings.calibrationSettings.redHue == 12.0 && settings.calibrationSettings.blueSaturation == 18.0, "v25 calibration applied")
        check(settings.gradingSettings.shadows.hue == 212.0 && settings.gradingSettings.shadows.luminance == -4.0, "v25 grading shadows wheel applied")
        check(settings.gradingSettings.global.saturation == 6.0 && settings.gradingSettings.blending == 62.0 && settings.gradingSettings.balance == -12.0, "v25 grading global/blending/balance applied")
        check(settings.curveSettings.applyToLuminosity && settings.curveSettings.parametric.highlights == -18.0, "v25 curve luminosity + parametric applied")
        check(settings.pointColorSettings.swatches.count == 1 && settings.pointColorSettings.swatches[0].variance == 22.0, "v25 point_color applied")
        check(settings.selectiveColorSettings.bands.whites.yellow == 4.0 && settings.selectiveColorSettings.bands.blacks.cyan == 3.0, "v25 selective_color applied")
        check(settings.bwMixerSettings.enabled && settings.bwMixerSettings.mixer.blue == -45.0, "v25 bw enabled + mixer applied")
        check(settings.effectSettings.grainToneCurve == .negativeAsymmetric && settings.effectSettings.grainFormatPreset == .film135, "v25 grain tone_curve + format_preset applied")
        check(settings.filmOpticsSettings.halationAmount == 16.0 && settings.filmOpticsSettings.bloomAmount == 10.0, "v25 halation + bloom applied")
        check(settings.lensCorrection?.defringePurpleAmount == 4.0, "v25 defringe applied")
        check(settings.localMaskSettings.layers.count == 1 && settings.localMaskSettings.layers[0].components.count == 2, "v25 shorthand local.masks with 2 components applied")
        check(abs(settings.localMaskSettings.layers[0].adjustments.highlights - 0.20) < 1e-6, "v25 shorthand mask UI highlights -20 maps to +0.20 model")

        checkRasterMasks()
        let snap = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
        let ui = snap["state_ui"]?.objectValue ?? [:]
        check(ui["effects.grain.tone_curve"] == .string("negative_asymmetric"), "snapshot includes grain tone_curve")
        check(ui["effects.grain.format_preset"] == .string("135"), "snapshot includes grain format_preset")
        check(ui["light.curve.apply_to_luminosity"] == .bool(true), "snapshot includes curve apply_to_luminosity")
        check(ui["color.bw.enabled"] == .bool(true), "snapshot includes bw.enabled")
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

        check(HttpAgentVlmClient.normalizeOpenAIChatURL("https://api.deepseek.com") == "https://api.deepseek.com/v1/chat/completions",
              "normalizes bare DeepSeek host URL")
        check(HttpAgentVlmClient.normalizeOpenAIChatURL("https://api.deepseek.com/v1/") == "https://api.deepseek.com/v1/chat/completions",
              "normalizes DeepSeek /v1/ URL")
        check(HttpAgentVlmClient.normalizeOpenAIChatURL("https://api.deepseek.com/v1/chat/completions") == "https://api.deepseek.com/v1/chat/completions",
              "keeps full chat/completions URL")
        check(HttpAgentVlmClient.isReasoningOpenAIModel("deepseek-reasoner") && HttpAgentVlmClient.isReasoningOpenAIModel("DeepSeek-R1"),
              "detects DeepSeek reasoning models")
        check(!HttpAgentVlmClient.isReasoningOpenAIModel("deepseek-chat"),
              "deepseek-chat is not classified as reasoner")

        let reasonerClient = HttpAgentVlmClient(
            config: AgentVlmProviderConfig(
                providerKind: .openAICompatible,
                endpointURL: "https://api.deepseek.com/v1",
                model: "deepseek-reasoner",
                offlineOnly: false,
                cloudUploadConsentGranted: true
            ),
            apiKey: "sk-test-reasoner-123456"
        )
        if let req = try? reasonerClient.buildURLRequest(for: AgentVlmTurnInput(systemPrompt: "sys", telemetryJSON: "{}", previewJPEGBase64: "AAAA")),
           let body = req.httpBody,
           let json = (try? JSONSerialization.jsonObject(with: body)) as? [String: Any] {
            check(req.url?.absoluteString == "https://api.deepseek.com/v1/chat/completions",
                  "reasoner request targets normalized DeepSeek endpoint")
            check(json["temperature"] == nil && json["response_format"] == nil,
                  "deepseek-reasoner omits temperature and response_format")
        } else {
            check(false, "builds reasoner URLRequest")
        }

        if let parsed = try? AgentVlmPlannerResponse.parse(fromContent: "<THINK>ignore {\"bad\":1}</THINK>\nHere is JSON:\n```json\n{\"step_summary\":\"recover\",\"reasoning\":\"sky clipped\",\"mode\":\"diff\",\"changes\":{\"light.highlights\":-30},\"done\":true}\n```") {
            check(parsed.stepSummary == "recover" && parsed.changes["light.highlights"]?.numberValue == -30,
                  "strips <think> blocks, prose, and markdown fences before JSON parse")
        } else {
            check(false, "parses planner JSON after stripping <think> block")
        }
    }

    static func testSharedScopeMetricsFixture() throws {
        let cwd = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
        let data = try Data(contentsOf: cwd.appendingPathComponent("Shared/fixtures/agent-scope-metrics-v1.json"))
        let root = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        let cases = root["cases"] as! [[String: Any]]
        check(cases.count >= 9, "Loaded shared agent scope metric cases")

        func number(_ value: Any?) -> Double { (value as? NSNumber)?.doubleValue ?? 0 }
        func wire(_ value: Any?) -> JSONValue {
            switch value {
            case let n as NSNumber where CFGetTypeID(n) == CFBooleanGetTypeID(): return .bool(n.boolValue)
            case let n as NSNumber: return .number(n.doubleValue)
            case let str as String: return .string(str)
            default: return .null
            }
        }

        for item in cases {
            let id = item["id"] as! String
            let d = item["diagnosis"] as! [String: Any]
            var diag = sony2fuji_bsh_diagnosis()
            diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION
            diag.struct_size = UInt32(MemoryLayout<sony2fuji_bsh_diagnosis>.size)
            diag.white_blowout_pct = Float(number(d["white_blowout_pct"]))
            diag.channel_clip_high_any_pct = Float(number(d["channel_clip_high_any_pct"]))
            diag.shadow_crush_pct = Float(number(d["shadow_crush_pct"]))
            diag.melting_saturation_pct = Float(number(d["melting_saturation_pct"]))
            diag.mean_luma_0_1 = Float(number(d["mean_luma_0_1"]))
            let o = d["hsl_orange"] as! [String: Any]
            diag.hsl_channels.1 = sony2fuji_bsh_hsl_channel_stats(
                coverage_pct: Float(number(o["coverage_pct"])),
                mean_hue_deg: Float(number(o["mean_hue_deg"])),
                mean_sat_pct: Float(number(o["mean_sat_pct"])),
                mean_brightness_pct: Float(number(o["mean_brightness_pct"])),
                active: Int32(number(o["active"]))
            )
            let anchors = (item["anchors"] as! [[String: Any]]).map { a in
                AgentScopeAnchorSample(
                    hueDeg: number(a["hue_deg"]),
                    saturationPct: number(a["saturation_pct"]),
                    brightnessPct: number(a["brightness_pct"]),
                    luma: number(a["luma"]),
                    isSkin: (a["kind"] as? String) == "skin"
                )
            }
            var rgbBins: [UInt32]?
            if let sparse = item["rgb_bins"] as? [String: Any] {
                var bins = [UInt32](repeating: 0, count: 768)
                for (channel, key) in ["r", "g", "b"].enumerated() {
                    for (bin, count) in (sparse[key] as? [String: Any]) ?? [:] {
                        bins[channel * 256 + Int(bin)!] = UInt32(number(count))
                    }
                }
                rgbBins = bins
            }

            guard let metrics = AgentBshAnalyzer.deriveMetrics(diagnosis: diag, anchors: anchors, rgbBins: rgbBins) else {
                check(false, "\(id): core derivation succeeded")
                return
            }
            let out = metrics.toJSONObject()
            let expected = item["expected"] as! [String: Any]
            for key in ["highlight_clip_pct", "shadow_clip_pct", "oversat_pct", "luma_mean", "channel_clip_high_any_pct"] {
                check(out[key] == wire(expected[key]), "\(id): \(key) == \(expected[key]!) (got \(String(describing: out[key])))")
            }
            guard case .object(let skin)? = out["skin_anchor"] else {
                check(false, "\(id): skin_anchor object present")
                return
            }
            let expectedSkin = expected["skin_anchor"] as! [String: Any]
            for (key, value) in expectedSkin {
                check(skin[key] == wire(value), "\(id): skin_anchor.\(key) == \(value) (got \(String(describing: skin[key])))")
            }
            let hist = expected["histogram"] as! [String: Any]
            var expectedBins = [JSONValue](repeating: .number(0), count: Int(number(hist["bin_count"])))
            for (bin, count) in (hist["nonzero"] as? [String: Any]) ?? [:] {
                expectedBins[Int(bin)!] = .number(number(count))
            }
            check(out["histogram"] == .array(expectedBins), "\(id): histogram matches shared fixture")
        }
    }

    static func testScopeAnchorIndexSurvivesFailedProbe() throws {
        let width = 16
        let height = 16
        var pixels = [UInt8](repeating: 255, count: width * height * 4)
        for off in stride(from: 0, to: pixels.count, by: 4) {
            pixels[off] = 166
            pixels[off + 1] = 132
            pixels[off + 2] = 108
        }
        guard let provider = CGDataProvider(data: Data(pixels) as CFData),
              let image = CGImage(
                  width: width,
                  height: height,
                  bitsPerComponent: 8,
                  bitsPerPixel: 32,
                  bytesPerRow: width * 4,
                  space: CGColorSpace(name: CGColorSpace.sRGB)!,
                  bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue),
                  provider: provider,
                  decode: nil,
                  shouldInterpolate: false,
                  intent: .defaultIntent
              ) else {
            throw RenderError.failed("skin probe image creation failed")
        }
        var failed = AgentRegionAnchor(id: "anchor_1", x: 0.5, y: 0.5, r: 0, g: 0, b: 0, luma: 0, hueDeg: 0, satPct: 0)
        failed.x = .nan
        let skin = AgentRegionAnchor(id: "anchor_2", x: 0.5, y: 0.5, r: 0, g: 0, b: 0, luma: 0, hueDeg: 0, satPct: 0)
        let samples = EditorModel.agentScopeAnchorSamples([failed, skin], in: image)
        check(samples.count == 1 && samples.first?.probeIndex == 1, "failed probe is skipped and the surviving probe keeps caller index 1")

        var diag = sony2fuji_bsh_diagnosis()
        diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION
        diag.struct_size = UInt32(MemoryLayout<sony2fuji_bsh_diagnosis>.size)
        guard let metrics = AgentBshAnalyzer.deriveMetrics(diagnosis: diag, anchors: samples, rgbBins: nil) else {
            throw RenderError.failed("sony2fuji_derive_agent_scopes rejected the probe sample")
        }
        check(metrics.skinAnchor.source == "probe_sample" && metrics.skinAnchor.anchorIndex == 1,
              "skin anchor_index is the caller's probe index after a failed probe (got \(metrics.skinAnchor.source) \(metrics.skinAnchor.anchorIndex))")
    }

    static func testScopeProbeMatchesCoreCanonicalRadiusAndLuma() throws {
        let size = 401
        var pixels = [UInt8](repeating: 255, count: size * size * 4)
        for y in 0..<size {
            for x in 0..<size {
                let off = (y * size + x) * 4
                let inCenter3x3 = (199...201).contains(x) && (199...201).contains(y)
                pixels[off] = 0
                pixels[off + 1] = inCenter3x3 ? 255 : 0
                pixels[off + 2] = inCenter3x3 ? 0 : 255
            }
        }
        guard let provider = CGDataProvider(data: Data(pixels) as CFData),
              let image = CGImage(
                  width: size, height: size, bitsPerComponent: 8, bitsPerPixel: 32,
                  bytesPerRow: size * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                  bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue),
                  provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
              ),
              let buffer = ScopesPixelBuffer(cgImage: image) else {
            throw RenderError.failed("probe parity image creation failed")
        }

        let anchor = AgentRegionAnchor(id: "center_skin", x: 0.5, y: 0.5, r: 0, g: 0, b: 0, luma: 0, hueDeg: 0, satPct: 0, kind: "skin")
        let samples = AgentBshAnalyzer.sampleAgentProbes([anchor], in: buffer)
        check(samples.count == 1, "canonical core probe returns 1 sample")
        let expectedLuma = 0.7152 * (9.0 / 169.0) + 0.0722 * (160.0 / 169.0)
        check(abs(samples[0].luma - expectedLuma) < 1e-6, "canonical probe uses 0.015 long-edge box & core Rec.709 luma (got \(samples[0].luma), want \(expectedLuma))")
        check(samples[0].isSkin, "skin kind propagates to core anchor sample")

        var diag = sony2fuji_bsh_diagnosis()
        diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION
        diag.struct_size = UInt32(MemoryLayout<sony2fuji_bsh_diagnosis>.size)
        guard let metrics = AgentBshAnalyzer.deriveMetrics(diagnosis: diag, anchors: samples, rgbBins: nil) else {
            throw RenderError.failed("deriveMetrics rejected core probe sample")
        }
        check(metrics.skinAnchor.source == "explicit_anchor" && metrics.skinAnchor.anchorIndex == 0,
              "explicit skin anchor yields explicit_anchor on macOS (got \(metrics.skinAnchor.source) \(metrics.skinAnchor.anchorIndex))")

        let parsed = AgentBshAnalyzer.parseScopeAnchorRequests(from: [
            "anchors": [
                "not-an-object",
                ["id": "a1", "norm_x": 0.2, "norm_y": 0.3, "kind": "skin"],
                ["id": "a2", "norm_x": 1.5, "norm_y": -0.2],
            ]
        ])
        check(parsed.count == 2 && parsed[0].id == "a1" && parsed[0].kind == "skin", "parses request anchors with skin kind")
        check(parsed[1].x == 1.0 && parsed[1].y == 0.0 && parsed[1].kind == "sample", "clamps finite anchor coordinates and defaults kind")
    }

    static func testAgentPolicyMatchesSharedSpec() throws {
        let cwd = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
        let specURL = cwd.appendingPathComponent("Shared/specs/agent-policy-v1.json")
        let root = try JSONSerialization.jsonObject(with: Data(contentsOf: specURL)) as! [String: Any]
        let conv = root["convergence_policy"] as! [String: Any]
        let triggers = conv["triggers"] as! [String: Any]

        let expectedRadius = (root["probe_radius_norm"] as! NSNumber).floatValue
        let expectedMaxPlan = (conv["nominal_max_plan_steps"] as! NSNumber).intValue
        let expectedMaxConv = (conv["max_auto_convergence_steps"] as! NSNumber).intValue
        let expectedHi = (triggers["highlight_clip_pct_gt"] as! NSNumber).doubleValue
        let expectedSat = (triggers["oversat_pct_gt"] as! NSNumber).doubleValue

        check(AgentPolicy.probeRadiusNorm == expectedRadius, "AgentPolicy.probeRadiusNorm matches spec")
        check(DarkroomAgentOrchestrator.maxReasoningSteps == expectedMaxPlan, "maxReasoningSteps matches spec")
        check(DarkroomAgentOrchestrator.maxConvergenceSteps == expectedMaxConv, "maxConvergenceSteps matches spec")
        check(DarkroomAgentOrchestrator.highlightClipThresholdPct == expectedHi, "highlightClipThresholdPct matches spec")
        check(DarkroomAgentOrchestrator.oversatThresholdPct == expectedSat, "oversatThresholdPct matches spec")

        func makeScopes(hi: Double, sat: Double) -> AgentScopesMetrics {
            AgentScopesMetrics(
                highlightClipPct: hi, shadowClipPct: 0, oversatPct: sat, lumaMean: 0.5,
                dynamicSpread: 0.5, meanSatPct: 20, p95SatPct: 30, castHint: "balanced",
                skinAnchor: AgentSkinAnchorTelemetry(detected: false, inTargetWindow: true),
                histogramBins: []
            )
        }
        check(DarkroomAgentOrchestrator.convergenceIssues(for: makeScopes(hi: expectedHi, sat: expectedSat)).isEmpty,
              "no convergence at exact policy thresholds")
        check(!DarkroomAgentOrchestrator.convergenceIssues(for: makeScopes(hi: expectedHi + 0.01, sat: expectedSat)).isEmpty,
              "highlight convergence triggers above policy threshold")
        check(!DarkroomAgentOrchestrator.convergenceIssues(for: makeScopes(hi: expectedHi, sat: expectedSat + 0.01)).isEmpty,
              "oversat convergence triggers above policy threshold")
    }

    @MainActor
    static func testComputeCurrentAgentScopesOffMainActorAndEpochFence() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-agent-100mp-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("Looks"),
            editDirectory: root.appendingPathComponent("Edits"),
            batchDirectory: root.appendingPathComponent("Batch"),
            presetDirectory: root.appendingPathComponent("Presets")
        )

        let bigImage: CGImage = try autoreleasepool {
            let side = 10_000
            let bytesPerRow = side * 4
            let totalBytes = bytesPerRow * side
            guard let raw = calloc(1, totalBytes) else {
                throw RenderError.failed("100 MP allocation failed")
            }
            let data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, raw.assumingMemoryBound(to: UInt8.self), totalBytes, kCFAllocatorMalloc)!
            let provider = CGDataProvider(data: data)!
            return CGImage(
                width: side, height: side, bitsPerComponent: 8, bitsPerPixel: 32,
                bytesPerRow: bytesPerRow, space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGBitmapInfo(rawValue: CGBitmapInfo.byteOrder32Big.rawValue | CGImageAlphaInfo.noneSkipLast.rawValue),
                provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
            )!
        }
        model.canvasState.result = RenderedImage(
            image: bigImage, isFullResolution: true, clipping: nil, histogram: [],
            shadows: nil, highlights: nil, baselineEV: 0, metadataEV: 0,
            asShotWhiteBalance: nil, supportsRawNoiseReduction: false
        )
        defer { model.canvasState.result = nil }

        var finishedBeforeMainTick = true
        var scopesFinished = false
        let t0 = CFAbsoluteTimeGetCurrent()
        let scopesTask = Task { @MainActor in
            let m = try await model.computeCurrentAgentScopes()
            scopesFinished = true
            return m
        }
        var tickMs = 0.0
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            DispatchQueue.main.async {
                finishedBeforeMainTick = scopesFinished
                tickMs = (CFAbsoluteTimeGetCurrent() - t0) * 1000.0
                cont.resume()
            }
        }
        let metrics = try await scopesTask.value
        check(!finishedBeforeMainTick,
              "100 MP computeCurrentAgentScopes runs off MainActor without blocking main tick (tick=\(String(format: "%.1f", tickMs))ms)")
        check(metrics.lumaMean == 0.0 && metrics.shadowClipPct == 100.0,
              "100 MP off-main diagnosis returns valid metrics")

        let staleTask = Task { @MainActor in
            try await model.computeCurrentAgentScopes()
        }
        await Task.yield()
        model.sourceRevision = UUID()
        var caughtStale = false
        do {
            _ = try await staleTask.value
        } catch let err as AgentRpcError where err.code == .busy {
            caughtStale = true
        }
        check(caughtStale, "computeCurrentAgentScopes rejects stale sourceRevision epoch")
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
            var previewTurns: [[String: JSONValue]] = []

            let actionableTurns = turnsRaw.filter { turn in
                if let err = turn["expect_error"] as? [String: Any], !err.isEmpty {
                    return false
                }
                if (turn["action"] as? String) == "render_preview" {
                    if let ov = (turn["adjustments_override"] as? [String: Any])?["changes"] as? [String: Any] {
                        var ovJSON: [String: JSONValue] = [:]
                        for (k, v) in ov {
                            if let jv = JSONValue.from(foundation: v) { ovJSON[k] = jv }
                        }
                        previewTurns.append(ovJSON)
                    }
                    return false
                }
                return true
            }

            for (idx, turn) in actionableTurns.enumerated() {
                if let c = turn["confirm_large_jump"] as? Bool, c {
                    confirmJump = true
                }
                var changesDict = (turn["changes"] as? [String: Any])
                    ?? ((turn["adjustments_override"] as? [String: Any])?["changes"] as? [String: Any])
                    ?? [:]
                if let maskArr = turn["mask_stack"] {
                    changesDict["local.masks"] = maskArr
                }
                var changesJSON: [String: JSONValue] = [:]
                for (k, v) in changesDict {
                    if let jv = JSONValue.from(foundation: v) {
                        changesJSON[k] = jv
                    }
                }
                let turnMode = (turn["mode"] as? String) ?? "diff"
                let nextIsConv = actionableTurns.indices.contains(idx + 1)
                    && (actionableTurns[idx + 1]["is_convergence_step"] as? Bool == true)
                let isDone = (idx == actionableTurns.count - 1) || nextIsConv
                scriptedTurns.append(AgentVlmPlannerResponse(
                    stepSummary: (turn["action"] as? String) ?? "step",
                    reasoning: (turn["convergence_reason"] as? String) ?? id,
                    mode: turnMode,
                    changes: changesJSON,
                    done: isDone,
                    confirmLargeJump: (turn["confirm_large_jump"] as? Bool) ?? false
                ))
                if let post = turn["post_scopes"] as? [String: Any] {
                    stepScopes.append(parseFixtureScopes(post))
                } else {
                    stepScopes.append(parseFixtureScopes(initialScopesDict))
                }
            }

            let initialMetrics = parseFixtureScopes(initialScopesDict)
            var initialUIJSON: [String: JSONValue] = [:]
            for (k, v) in initialUI {
                if let jv = JSONValue.from(foundation: v) { initialUIJSON[k] = jv }
            }
            let frozenInitialUIJSON = initialUIJSON
            final class ReplayBox: @unchecked Sendable {
                var idx = 0
                var settings = Adjustments()
                let scopes: [AgentScopesMetrics]
                init(scopes: [AgentScopesMetrics]) { self.scopes = scopes }
            }
            let box = ReplayBox(scopes: stepScopes)
            var dummyFilm = ""
            try AgentV25ParameterMapper.applyChanges(initialUI, to: &box.settings, filmID: &dummyFilm, films: [], mode: "absolute")

            let adapter = DarkroomEnvironmentAdapter(
                isHDREditing: { false },
                currentSettings: { box.settings },
                currentStateUI: { ["state_ui": .object(frozenInitialUIJSON), "parameters": .object(frozenInitialUIJSON)] },
                currentScopes: { initialMetrics },
                renderZeroWritePreview: { _ in
                    let i = min(box.idx, max(0, box.scopes.count - 1))
                    box.idx += 1
                    return (scopes: box.scopes[i], jpegBase64: nil)
                }
            )
            for ov in previewTurns {
                _ = try await adapter.renderZeroWritePreview(ov)
            }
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
            if let expFinalUI = expected["final_ui_state"] as? [String: Any] {
                for (fieldID, expRaw) in expFinalUI {
                    if let expNum = expRaw as? Double {
                        let actualNum = result.finalUIState[fieldID]?.numberValue
                        check(actualNum != nil && abs(actualNum! - expNum) < 1e-4,
                              "\(id): final_ui_state[\(fieldID)] == \(expNum) (got \(String(describing: actualNum)))")
                    }
                }
            }
            if let expClamped = expected["clamped_or_scrubbed_fields"] as? [String] {
                for f in expClamped {
                    check(result.clampedFields.contains(f), "\(id): clamped_or_scrubbed_fields contains \(f)")
                }
            }
            if id == "mask_stack_v1_and_large_jump_guardrail" {
                check(result.proposedChanges["local.masks"] != nil, "\(id): preserves mask_stack in local.masks")
                let unconfirmedMock = MockScriptedVlmClient(turns: [
                    AgentVlmPlannerResponse(
                        stepSummary: "apply_edits",
                        reasoning: "unconfirmed jump test",
                        mode: "diff",
                        changes: [
                            "light.exposure": .number(2.35),
                            "light.shadows": .number(62.0),
                        ],
                        done: true,
                        confirmLargeJump: false
                    )
                ])
                let unconfirmedOrchestrator = DarkroomAgentOrchestrator(vlmClient: unconfirmedMock)
                let unconfirmed = try await unconfirmedOrchestrator.run(
                    userPrompt: id,
                    anchors: [],
                    adapter: DarkroomEnvironmentAdapter(
                        isHDREditing: { false },
                        currentSettings: { box.settings },
                        currentStateUI: { ["state_ui": .object(frozenInitialUIJSON), "parameters": .object(frozenInitialUIJSON)] },
                        currentScopes: { initialMetrics },
                        renderZeroWritePreview: { _ in (scopes: initialMetrics, jpegBase64: nil) }
                    ),
                    confirmLargeJump: false
                )
                check(unconfirmed.requiresJumpConfirmation, "\(id): unconfirmed jump requires confirmation")
            }
            if id == "finite_and_schema_clamp_and_zero_write_preview" {
                check(result.finalUIState["light.exposure"]?.numberValue == 5.0, "\(id): exposure clamped to 5.0")
                check(result.proposedChanges["light.exposure"]?.numberValue == 4.0, "\(id): net diff from initial 1.0 is 4.0")
                check(result.proposedChanges["light.contrast"] == nil, "\(id): NaN contrast scrubbed")
            }
        }
    }

    private static func checkRasterMasks() {
        let data = "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q=="
        let raster: [String: Any] = ["width": 8, "height": 4, "encoding": "zlib-r8", "data": data, "source": "test/1"]
        let decode = { (component: [String: Any]) in
            AgentV25AdvancedMapper.resolveMaskEdit(
                in: ["local.masks": [["id": "m", "components": [component], "adjustments": ["light.exposure": 0.5]]]],
                stored: .init(), isHDREditing: false
            ).stack
        }
        let kept = decode(["kind": "raster", "inverted": true, "opacity": 40, "raster": raster])
        check(kept?.layers.first?.components.first.map { $0.kind == .raster && $0.inverted && $0.opacity == 40 } == true,
              "agent mask edits keep an image mask")
        var stripped = raster
        stripped["data"] = nil
        check(decode(["kind": "raster", "raster": stripped]) == nil && decode(["raster": stripped]) == nil,
              "an image mask without data is refused instead of becoming a radial mask")
        RawLabNativeBootstrap.registerAll()
        var damaged = raster
        damaged["data"] = data.replacingOccurrences(of: "XAB8Q==", with: "XAB8g==")
        check(decode(["kind": "raster", "raster": raster]) != nil && decode(["kind": "raster", "raster": damaged]) == nil,
              "an image mask that cannot be decoded is refused")

        var settings = Adjustments()
        settings.localMaskSettings = kept ?? .init()
        let snapshot = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
        let telemetry = DarkroomAgentOrchestrator.packTelemetryJSON(
            userPrompt: "", stepIndex: 1, phase: .reasoning, scopes: parseFixtureScopes([:]), anchors: [],
            currentParameters: snapshot["state_ui"]?.objectValue ?? [:])
        check(telemetry.contains("\"raster\"") && telemetry.contains("\"width\":8") && !telemetry.contains("eJxjYGRi"),
              "the model prompt describes an image mask without its data")
    }

    private static func parseFixtureScopes(_ dict: [String: Any]) -> AgentScopesMetrics {
        let skinDict = (dict["skin_anchor"] as? [String: Any]) ?? [:]
        let detected = (skinDict["detected"] as? Bool) ?? false
        let skin = AgentSkinAnchorTelemetry(
            detected: detected,
            luma: ((skinDict["lightness_pct"] as? Double) ?? 50.0) / 100.0,
            hueDeg: detected ? (skinDict["hue_deg"] as? Double) : nil,
            saturationPct: detected ? (skinDict["saturation_pct"] as? Double) : nil,
            lightnessPct: detected ? (skinDict["lightness_pct"] as? Double) : nil,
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

        _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.25, y: 0.5))
        _ = model.pinInspectionAnchor(atOutputPoint: CGPoint(x: 0.75, y: 0.25))
        check(model.collectAgentRegionAnchors().count == 2, "collects InspectionAnchor probes")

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
        check(baseline != nil && model.editSnapshots.contains(where: { $0.snapshotID == baseline?.snapshotID }), "Pre-session baseline snapshot created")

        let provenance = try model.editStore?.provenance(for: photo)
        check(provenance?.sourceKind == .agentAssistant, "Provenance records agent_assistant")

        let preset = try model.saveDarkroomProposalAsPreset(proposal, name: "Agent Portrait Lift")
        check(preset.name == "Agent Portrait Lift", "Saves Darkroom Assistant proposal as reusable preset")

        model.undoAdjustment()
        check(abs(model.settings.exposure - 0.0) < 1e-6 && model.settings.localMaskSettings.layers.isEmpty,
              "Single-step atomic Undo reverts exposure + Mask Stack v1")

        let shortIPC = URL(fileURLWithPath: "/tmp/rl-mac-ipc-\(getpid())", isDirectory: true)
        try FileManager.default.createDirectory(at: shortIPC, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: shortIPC) }

        model.startAgentIpcServerIfNeeded(directoryURL: shortIPC, windowID: "custom-win-99")
        defer { model.stopAgentIpcServer() }
        guard let server = model.agentIpcServer else {
            check(false, "IPC server started")
            return
        }
        check(model.agentController.windowID == "custom-win-99", "startAgentIpcServerIfNeeded honors passed windowID")

        model.agentController.settingsStore.offlineOnly = true
        model.agentController.settingsStore.providerKind = .openAICompatible
        model.agentController.settingsStore.endpointURL = "https://api.openai.com/v1"
        model.agentController.settingsStore.cloudUploadConsentGranted = false
        var offlineFailedBeforeConsent = false
        do {
            _ = try await model.runDarkroomAssistant(prompt: "Cloud blocked test")
        } catch AgentVlmClientError.offlineBlocked {
            offlineFailedBeforeConsent = true
        } catch {}
        check(offlineFailedBeforeConsent && model.agentController.pendingCloudUploadConsent == nil,
              "offlineOnly fails precondition before triggering cloud consent modal")
        model.agentController.settingsStore.endpointURL = "http://127.0.0.1:11434/v1"

        let discAttrs = try FileManager.default.attributesOfItem(atPath: server.discoveryURL.path)
        let sockAttrs = try FileManager.default.attributesOfItem(atPath: server.socketURL.path)
        check((discAttrs[.posixPermissions] as? Int) == 0o600, "Discovery file has 0600 permissions")
        check((sockAttrs[.posixPermissions] as? Int) == 0o600, "UDS socket has 0600 permissions")

        model.agentController.settingsStore.ipcTakeoverEnabled = false
        let deniedReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 1, "method": "get_state",
            "params": ["_auth": ["token": server.bearerToken], "window_id": "custom-win-99"],
        ])
        let deniedResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(deniedReq)) as! [String: Any]
        check(((deniedResp["error"] as? [String: Any])?["code"] as? Int) == -32011, "IPC returns permission_denied when disabled")
        model.agentController.settingsStore.ipcTakeoverEnabled = true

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

        let stateReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 21, "method": "get_state",
            "params": ["_auth": ["token": server.bearerToken], "window_id": "custom-win-99"],
        ])
        let stateResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(stateReq)) as! [String: Any]
        let stateResult = stateResp["result"] as? [String: Any]
        check(stateResult?["rendition"] as? String != nil && (stateResult?["state_ui"] as? [String: Any]) != nil,
              "get_state returns rendition and state_ui")

        let scopesReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 22, "method": "get_scopes",
            "params": ["_auth": ["token": server.bearerToken], "window_id": "custom-win-99"],
        ])
        let scopesResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(scopesReq)) as! [String: Any]
        let skinAnchor = (scopesResp["result"] as? [String: Any])?["skin_anchor"] as? [String: Any]
        check(skinAnchor != nil && skinAnchor!.keys.contains("saturation_pct") && skinAnchor!.keys.contains("lightness_pct"),
              "get_scopes skin_anchor includes saturation_pct & lightness_pct")

        let explicitAnchorReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 221, "method": "get_scopes",
            "params": [
                "_auth": ["token": server.bearerToken],
                "window_id": "custom-win-99",
                "anchors": [
                    ["id": "sky_explicit", "norm_x": 0.75, "norm_y": 0.25, "kind": "skin"],
                ],
            ],
        ])
        let explicitAnchorResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(explicitAnchorReq)) as! [String: Any]
        let explicitSkin = ((explicitAnchorResp["result"] as? [String: Any])?["skin_anchor"] as? [String: Any])
        check(explicitSkin?["source"] as? String == "explicit_anchor" && (explicitSkin?["anchor_index"] as? Int) == 0,
              "get_scopes honors request anchors and returns explicit_anchor on macOS (got \(String(describing: explicitSkin)))")

        let previewReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 23, "method": "render_preview",
            "params": [
                "_auth": ["token": server.bearerToken],
                "window_id": "custom-win-99",
                "max_edge_px": 128,
                "adjustments_override": [
                    "units": "ui",
                    "changes": ["light.exposure": 0.3],
                    "mask_stack": [[
                        "id": "ov-m1", "name": "Preview Radial", "kind": "radial", "enabled": true,
                        "adjustments": ["light.exposure": 0.25],
                    ]],
                ],
            ],
        ])
        let previewResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(previewReq)) as! [String: Any]
        let previewResult = previewResp["result"] as? [String: Any]
        check(((previewResult?["width"] as? Int) ?? 999) <= 128 && ((previewResult?["height"] as? Int) ?? 999) <= 128,
              "render_preview respects max_edge_px")

        model.agentController.autoTakeoverDecisionForTesting = true
        let allowReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 3, "method": "apply_edits",
            "params": [
                "_auth": ["token": server.bearerToken],
                "mode": "diff",
                "changes": ["light.exposure": 0.9, "light.highlights": -25.0],
                "mask_stack": [[
                    "id": "ipc-m1", "name": "IPC Radial", "kind": "radial", "enabled": true,
                    "adjustments": ["light.exposure": 0.2],
                ]],
                "provenance": ["source_kind": "agent_mcp", "source_note": "IPC highlight recovery"],
            ],
        ])
        let allowResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(allowReq)) as! [String: Any]
        let allowResult = allowResp["result"] as? [String: Any]
        check(allowResult?["applied"] as? Bool == true && (allowResult?["session_id"] as? String)?.isEmpty == false,
              "IPC apply_edits succeeds with omitted session_id + top-level mask_stack")
        check(model.settings.localMaskSettings.layers.contains(where: { $0.id == "ipc-m1" }),
              "IPC top-level mask_stack applied to settings")
        check(model.isAgentTakeoverLocked && model.isExternalTakeoverActive, "Window controls lock during active external takeover")
        check(!model.canApplySettings && !model.canExport && !model.canUndoAdjustment && !model.canRedoAdjustment && !model.canResetAllAdjustments && !model.canAutoAdjust,
              "canApplySettings, canExport, undo/redo, reset, and auto-adjust lock during takeover")

        model.open(photo)
        check(model.isAgentTakeoverLocked, "open(_:) is ignored during takeover")
        var assistantBlocked = false
        do {
            _ = try await model.runDarkroomAssistant(prompt: "Should fail during external takeover", vlmClient: mockVlm)
        } catch let err as AgentRpcError where err.code == .busy {
            assistantBlocked = true
        }
        check(assistantBlocked, "runDarkroomAssistant blocked with session_busy during external takeover")

        model.agentController.stopActiveTakeover()
        check(!model.isAgentTakeoverLocked, "Stop Takeover immediately unlocks controls")
        check(model.agentController.recentAgentEditBanner != nil, "Recent Agent Edit Banner shown after Stop/Release")

        let activeSessionID = (allowResult?["session_id"] as? String) ?? "sess-allowed"
        let afterStopReq = try JSONSerialization.data(withJSONObject: [
            "jsonrpc": "2.0", "id": 4, "method": "apply_edits",
            "params": [
                "_auth": ["token": server.bearerToken],
                "session_id": activeSessionID,
                "changes": ["light.exposure": 0.2],
                "provenance": ["source_kind": "agent_mcp", "source_note": "Should be revoked"],
            ],
        ])
        let afterStopResp = try JSONSerialization.jsonObject(with: await server.processJSONLine(afterStopReq)) as! [String: Any]
        check(((afterStopResp["error"] as? [String: Any])?["code"] as? Int) == -32010, "Revoked session returns user_revoked (-32010)")

        check(model.restoreBeforeAgentEdit(), "Restore before agent edit succeeds")
        check(abs(model.settings.exposure - 0.0) < 1e-6, "Restore before agent edit restores baseline exposure")
    }

    /// 照着提示词里的蒙版列表返回修改，和真实模型一样看不到蒙版数据。
    private final class EchoMasksVlmClient: AgentVlmClientProtocol, @unchecked Sendable {
        let edit: ([[String: Any]]) -> [[String: Any]]
        init(edit: @escaping ([[String: Any]]) -> [[String: Any]]) { self.edit = edit }

        func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
            let telemetry = try JSONSerialization.jsonObject(with: Data(input.telemetryJSON.utf8)) as! [String: Any]
            let masks = (telemetry["current_parameters"] as? [String: Any])?["local.masks"] as? [String: Any]
            let layers = edit(masks?["layers"] as? [[String: Any]] ?? [])
            return AgentVlmPlannerResponse(
                stepSummary: "Darken the sky", reasoning: "The sky is bright",
                changes: ["light.contrast": .number(3), "local.masks": JSONValue.from(foundation: ["layers": layers])!], done: true)
        }
    }

    private static func describeMasks(_ layers: some Sequence<LocalMaskLayer>) -> String {
        layers.map { layer in
            let components = layer.components.map { "\($0.id):\($0.kind.rawValue)" }.joined(separator: " ")
            return "\(layer.id)/\(layer.name)[\(components)] \(layer.adjustments.exposureEv),\(layer.adjustments.contrast),\(layer.adjustments.highlights)"
        }.joined(separator: "; ")
    }

    /// 规则 1–7 下不涉及图像蒙版的修改：合法形态按确定性首空闲 id 写入；空列表/null 为无害空操作；
    /// 未知类型、空组件列表、非法值统一跳过蒙版并在 clamped_fields + mask_edit 中拒绝。
    @MainActor
    private static func checkEditsWithoutImageMasks(
        _ model: EditorModel, apply: (_ masks: Any, _ changes: [String: Any]) async throws -> [String: Any]?
    ) async throws {
        let radial: [String: Any] = ["kind": "radial_gradient", "op": "add", "radial": ["center": ["x": 0.2, "y": 0.3], "radius_x": 0.1, "radius_y": 0.1]]
        let brush: [String: Any] = ["kind": "brush", "op": "add", "brush": ["strokes": [["radius": 0.05, "points": [["x": 0.2, "y": 0.3]]]]]]
        let linear: [String: Any] = ["id": "s", "kind": "linear", "adjustments": ["light.exposure": 0.3]]
        let full: [String: Any] = ["id": "a", "components": [radial], "adjustments": ["exposure_ev": 0.5, "contrast": 1, "highlights": 1]]
        let s = "s/Mask 2[s-c1:linear_gradient] 0.3,0.0,0.0"
        // expectedAppliedMasks: true 表示写入了新蒙版（local.masks 在 applied_fields）；false 且 refused==false 表示无害空操作；refused==true 表示跳过蒙版并报告 clamped_fields=["local.masks"]。
        let table: [(name: String, masks: Any, stored: String, appliedMask: Bool, refusedReason: String?)] = [
            ("shorthand without ids", [["kind": "radial"], ["kind": "linear"]],
             "mask-1/Mask 1[mask-1-c1:radial_gradient] 0.0,0.0,0.0; mask-2/Mask 2[mask-2-c1:linear_gradient] 0.0,0.0,0.0", true, nil),
            ("full layer", [full], "a/Mask 1[a-c1:radial_gradient] 0.5,1.0,1.0", true, nil),
            ("full layer without ids", [["components": [radial, brush]]], "mask-1/Mask 1[mask-1-c1:radial_gradient mask-1-c2:brush] 0.0,0.0,0.0", true, nil),
            ("full layer next to shorthand", [full, linear], "a/Mask 1[a-c1:radial_gradient] 0.5,1.0,1.0; \(s)", true, nil),
            ("brush next to shorthand", [["id": "a", "components": [brush]], linear], "a/Mask 1[a-c1:brush] 0.0,0.0,0.0; \(s)", true, nil),
            ("empty component list", [["id": "a", "components": [Any]()]], "", false, "missing_data"),
            ("empty component list and a shape", [["id": "a", "components": [Any](), "center": ["x": 0.2, "y": 0.2], "adjustments": ["light.exposure": 0.5]]],
             "", false, "missing_data"),
            ("unknown kind", [["id": "a", "kind": "subject"]], "", false, "unknown_kind"),
            ("position already named", [["id": "mask-2", "kind": "radial"], ["kind": "linear"], ["kind": "radial"]],
             "mask-2/Mask 1[mask-2-c1:radial_gradient] 0.0,0.0,0.0; mask-1/Mask 2[mask-1-c1:linear_gradient] 0.0,0.0,0.0; mask-3/Mask 3[mask-3-c1:radial_gradient] 0.0,0.0,0.0", true, nil),
            ("position named further down", [["components": [radial, radial.merging(["id": "mask-1-c1"]) { $1 }]]],
             "mask-1/Mask 1[mask-1-c2:radial_gradient mask-1-c1:radial_gradient] 0.0,0.0,0.0", true, nil),
            ("empty list", [Any](), "", false, nil),
            ("null", NSNull(), "", false, nil),
            ("text", "x", "", false, "malformed"),
        ]
        for (name, masks, stored, appliedMask, refusedReason) in table {
            model.settings = Adjustments()
            // 上一个用例写的图层被清掉了，等于用户删掉的；重新读过，这里才是一张没有蒙版的照片。
            _ = try await model.handleAgentRpc(method: "get_state", params: [:])
            let reply = try await apply(masks, ["light.contrast": 2])
            let expectedApplied = appliedMask ? ["light.contrast", "local.masks"] : ["light.contrast"]
            let expectedClamped = refusedReason != nil ? ["local.masks"] : []
            let me = reply?["mask_edit"] as? [String: Any]
            let expectedStatus = refusedReason != nil ? "refused" : "applied"
            let expectedReason = refusedReason ?? "ok"
            check(reply?["applied_fields"] as? [String] == expectedApplied
                    && reply?["clamped_fields"] as? [String] == expectedClamped
                    && me?["status"] as? String == expectedStatus
                    && me?["reason"] as? String == expectedReason
                    && describeMasks(model.settings.localMaskSettings.layers) == stored,
                  "without image masks, \(name): \(describeMasks(model.settings.localMaskSettings.layers)) me=\(me ?? [:])")
            check(model.agentController.steps.last?.status == .completed, "without image masks, \(name): the step shows as completed")
        }
        model.settings = Adjustments()
        let mixed = try await apply([Any](), ["light.contrast": 2, "light.shadows": "x", "nope.field": 1])
        check(mixed?["clamped_fields"] as? [String] == ["light.shadows"], "without image masks, only invalid fields are reported")

        var hdr = Adjustments()
        hdr.hdr = HDRSettings()
        model.settings = hdr
        let ignored = try await apply([linear], ["light.contrast": 2])
        let hdrME = ignored?["mask_edit"] as? [String: Any]
        check(ignored?["applied_fields"] as? [String] == ["light.contrast"]
                && ignored?["clamped_fields"] as? [String] == ["local.masks"]
                && hdrME?["status"] as? String == "refused"
                && hdrME?["reason"] as? String == "hdr_unsupported",
              "a shape mask on an HDR photo is refused with hdr_unsupported and keeps other fields")
        let hdrNoop = try await apply([Any](), ["light.contrast": 2])
        check(hdrNoop?["applied_fields"] as? [String] == ["light.contrast"]
                && hdrNoop?["clamped_fields"] as? [String] == []
                && (hdrNoop?["mask_edit"] as? [String: Any])?["status"] as? String == "applied",
              "empty mask list on HDR photo is a harmless no-op")
        model.settings = Adjustments()
        _ = model.saveEdits()

        let scopes = try await model.computeCurrentAgentScopes()
        for (settings, masks, expectedRefusal) in [
            (Adjustments(), JSONValue.null, nil as String?),
            (hdr, JSONValue.from(foundation: [linear])!, L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。")),
        ] {
            nonisolated(unsafe) var steps: [AgentStepRecord] = []
            let adapter = DarkroomEnvironmentAdapter(
                isHDREditing: { settings.isHDREditing }, currentSettings: { settings },
                currentStateUI: { AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: "", activePhotoPath: nil, windowID: "w", isRaw: false) },
                currentScopes: { scopes }, renderZeroWritePreview: { _ in (scopes: scopes, jpegBase64: nil) },
                onStepProgress: { if $0.status != .running { steps.append($0) } }, isCancelled: { false }
            )
            let run = try await DarkroomAgentOrchestrator(vlmClient: FixedVlmClient(changes: ["light.contrast": .number(3), "local.masks": masks]))
                .run(userPrompt: "darken the sky", anchors: [], adapter: adapter)
            if let expectedRefusal {
                check(!steps.isEmpty && steps.allSatisfy { $0.status == .failed && $0.detail == expectedRefusal }
                        && run.proposedChanges.keys.sorted() == ["light.contrast"]
                        && run.clampedFields.contains("local.masks"),
                      "without image masks, HDR mask refusal shows localized message while keeping light.contrast")
            } else {
                check(!steps.isEmpty && steps.allSatisfy { $0.status == .completed && $0.detail == "The sky is bright" }
                        && run.proposedChanges.keys.sorted() == ["light.contrast"],
                      "without image masks, null mask no-op step completes cleanly")
            }
        }
    }

    struct FixedVlmClient: AgentVlmClientProtocol {
        let changes: [String: JSONValue]
        func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
            AgentVlmPlannerResponse(stepSummary: "Darken the sky", reasoning: "The sky is bright", changes: changes, done: true)
        }
    }

    @MainActor
    static func testAgentsEditImageMasksWithoutTheirData() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-agent-masks-\(UUID().uuidString)")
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
        let opened = await waitUntil(20.0) { !model.busy && model.result != nil }
        check(opened, "image mask fixture opens")

        let ipc = URL(fileURLWithPath: "/tmp/rl-mac-masks-\(getpid())", isDirectory: true)
        try FileManager.default.createDirectory(at: ipc, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: ipc) }
        model.agentController.settingsStore.ipcTakeoverEnabled = true
        model.agentController.autoTakeoverDecisionForTesting = true
        model.startAgentIpcServerIfNeeded(directoryURL: ipc, windowID: "masks")
        defer { model.stopAgentIpcServer() }
        guard let server = model.agentIpcServer else { return check(false, "IPC server starts for image masks") }

        let blobs = ["eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==", "eNpjYOcTlVHWMpRX0zWxdvIMsHP1CY5KzMiPTckuqmxo7wMAZzgI4Q=="]
        func call(_ method: String, _ params: [String: Any] = [:]) async throws -> (result: [String: Any]?, error: String?, text: String) {
            var params = params
            params["_auth"] = ["token": server.bearerToken]
            let line = try JSONSerialization.data(withJSONObject: ["jsonrpc": "2.0", "id": 1, "method": method, "params": params])
            let reply = await server.processJSONLine(line)
            let object = try JSONSerialization.jsonObject(with: reply) as! [String: Any]
            return (object["result"] as? [String: Any], (object["error"] as? [String: Any])?["message"] as? String, String(decoding: reply, as: UTF8.self))
        }
        func apply(_ layers: Any, mode: String = "diff", changes: [String: Any] = [:]) async throws -> (result: [String: Any]?, error: String?, text: String) {
            try await call("apply_edits", [
                "session_id": "masks", "mode": mode, "changes": changes, "mask_stack": layers,
                "provenance": ["source_kind": "agent_mcp", "source_note": "Edit masks"],
            ])
        }
        try await checkEditsWithoutImageMasks(model) { try await apply($0, changes: $1).result }
        func component(_ id: String, _ blob: Int) -> [String: Any] {
            var raster: [String: Any] = ["width": 8, "height": 4, "encoding": "zlib-r8", "data": blobs[blob], "source": "test/\(blob)"]
            if blob == 0 { raster["rect"] = [0.1, 0.25, 0.7, 1] }
            return ["id": id, "kind": "raster", "op": "add", "raster": raster]
        }
        let brush: [String: Any] = ["id": "stroke", "kind": "brush", "op": "subtract", "brush": ["strokes": [["radius": 0.05, "points": [["x": 0.2, "y": 0.3]]]]]]
        let created = try await apply([
            ["id": "subject", "name": "Subject", "components": [component("person", 0), component("dog", 1), brush], "adjustments": ["exposure_ev": 0.5]],
            ["id": "sky", "name": "Sky", "components": [component("person", 1)], "adjustments": ["exposure_ev": -0.5]],
        ])
        let original = model.settings.localMaskSettings
        let carriesData = { (text: String) in blobs.contains { text.replacingOccurrences(of: "\\/", with: "/").contains($0) } }
        check(created.error == nil && original.layers.map { $0.components.map(\.kind) } == [[.raster, .raster, .brush], [.raster]],
              "an agent can add image masks with data (\(created.error ?? ""))")
        if case .raster(let mask) = original.layers.first?.components.first?.payload {
            check(mask.rect.edges == [0.1, 0.25, 0.7, 1], "an agent can add an image mask that covers a part of the photo")
        }
        check(!carriesData(created.text), "apply_edits describes image masks without their data")
        let state = try await call("get_state")
        check(!carriesData(state.text) && state.text.contains("\"width\":8"), "get_state describes image masks without their data")
        guard let listed = ((state.result?["state_ui"] as? [String: Any])?["local.masks"] as? [String: Any])?["layers"] as? [[String: Any]] else {
            return check(false, "get_state lists the mask layers")
        }

        func edited(_ layer: Int, _ index: Int? = nil, _ change: (inout [String: Any]) -> Void) -> [[String: Any]] {
            var layers = listed
            guard let index else { change(&layers[layer]); return layers }
            var components = layers[layer]["components"] as! [[String: Any]]
            change(&components[index])
            layers[layer]["components"] = components
            return layers
        }
        func raster(_ change: @escaping (inout [String: Any]) -> Void) -> (inout [String: Any]) -> Void {
            { var raster = $0["raster"] as! [String: Any]; change(&raster); $0["raster"] = raster }
        }

        let beforeNoopSnapshots = model.editSnapshots.count
        let beforeNoopUndo = model.canUndoAdjustment
        for mode in ["diff", "absolute", "replace"] {
            let reply = try await apply(listed, mode: mode)
            let me = reply.result?["mask_edit"] as? [String: Any]
            check(reply.error == nil && model.settings.localMaskSettings == original, "\(mode): the listed masks sent back unchanged stay the same")
            check(me?["status"] as? String == "applied" && me?["reason"] as? String == "ok"
                    && me?["added"] as? Int == 0 && me?["changed"] as? Int == 0 && me?["removed"] as? Int == 0,
                  "\(mode): get_state roundtrip reports mask_edit applied with 0/0/0 counts")
        }
        check(model.editSnapshots.count == beforeNoopSnapshots && model.canUndoAdjustment == beforeNoopUndo,
              "no-op mask roundtrip creates neither a baseline snapshot nor an Undo step")

        let haze: [String: Any] = ["id": "haze", "kind": "luminance_range", "low": 0.5, "high": 0.9, "adjustments": ["light.exposure": 0.2]]
        let addedReply = try await apply([haze])
        let addedME = addedReply.result?["mask_edit"] as? [String: Any]
        check(model.settings.localMaskSettings.layers.map(\.id) == ["subject", "sky", "haze"]
                && Array(model.settings.localMaskSettings.layers.prefix(2)) == original.layers
                && addedME?["added"] as? Int == 1 && addedME?["changed"] as? Int == 0 && addedME?["removed"] as? Int == 0,
              "Rule 1 & 4: sending only a new layer appends at end and keeps every image mask and brush")
        _ = try await apply([["id": "haze", "remove": true]])
        check(model.settings.localMaskSettings == original, "Rule 5: explicit remove deletes only haze")

        _ = try await apply([["id": "subject", "components": [["id": "person", "opacity": 40]]]])
        var expected = original
        expected.layers[0].components[0].opacity = 40
        check(model.settings.localMaskSettings == expected, "Rule 3: an agent changes only the opacity of an image mask")
        _ = try await apply([["id": "subject", "components": [["id": "person", "opacity": 100, "raster": ["feather": 20]]]]])
        expected = original
        if case .raster(let mask) = original.layers[0].components[0].payload { expected.layers[0].components[0].payload = .raster(mask.feathered(20)) }
        check(model.settings.localMaskSettings == expected, "an agent changes the feather of an image mask")
        _ = try await apply([["id": "subject", "components": [["id": "person"]]]])
        check(model.settings.localMaskSettings == expected, "an edit that does not mention the feather keeps it")
        _ = try await apply([["id": "subject", "components": [["id": "person", "raster": ["feather": 0]]]]])
        check(model.settings.localMaskSettings == original, "an agent removes the feather of an image mask")
        _ = try await apply([["id": "subject", "adjustments": ["light.exposure": 1.25]]])
        expected = original
        expected.layers[0].adjustments = LocalMaskAdjustments(exposureEv: 1.25)
        check(model.settings.localMaskSettings.layers.map(\.adjustments) == expected.layers.map(\.adjustments)
                && model.settings.localMaskSettings.layers[0].components == original.layers[0].components,
              "Rule 2: an agent changes a slider of an image mask layer without listing components")
        _ = try await apply([["id": "subject", "adjustments": ["light.exposure": 0.5]]])
        check(model.settings.localMaskSettings == original, "resetting exposure restores original masks")
        _ = try await apply(Array(listed.reversed()))
        check(model.settings.localMaskSettings.layers == original.layers, "Rule 7: sending layers in reversed order keeps stored order")

        // Rule 6: refused mask edits skip only the mask part, report mask_edit.status=refused + clamped_fields=["local.masks"], and show localized text.
        let snapshots = model.editSnapshots.count
        for (name, layers, expectedReason, expectedUI) in [
            ("unknown layer raster", edited(0) { $0["id"] = "other" }, "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("missing layer id raster", edited(0) { $0["id"] = nil }, "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("unknown component raster", edited(1, 0) { $0["id"] = "dog" }, "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("other size", edited(0, 0, raster { $0["width"] = 7 }), "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("other source", edited(0, 0, raster { $0["source"] = "test/1" }), "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("other area", edited(0, 0, raster { $0["rect"] = [0.1, 0.25, 0.7, 0.9] }), "raster_mismatch", L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。")),
            ("unknown kind", edited(0, 0) { $0["kind"] = "subject" }, "unknown_kind", L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")),
            ("component without a shape", [["id": "subject", "components": [["id": "new", "op": "add"]]]], "missing_data", L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。")),
        ] as [(String, [[String: Any]], String, String)] {
            let reply = try await apply(layers, mode: "diff")
            let me = reply.result?["mask_edit"] as? [String: Any]
            check(reply.error == nil && me?["status"] as? String == "refused" && me?["reason"] as? String == expectedReason,
                  "\(name): refused with mask_edit.reason=\(expectedReason) (got \(me ?? [:]))")
            check((reply.result?["clamped_fields"] as? [String])?.contains("local.masks") == true,
                  "\(name): refused reports local.masks in clamped_fields")
            check(model.settings.localMaskSettings == original && model.editSnapshots.count == snapshots,
                  "\(name): a refused mask-only edit changes nothing and creates no snapshot")
            check(model.agentController.steps.last?.status == .failed
                    && model.agentController.steps.last?.detail == expectedUI,
                  "\(name): the window shows consolidated localized reason")
        }
        let crowded = try await apply((0..<16).map { ["id": "m\($0)", "kind": "radial", "adjustments": ["light.exposure": 0.1]] })
        check((crowded.result?["clamped_fields"] as? [String])?.contains("local.masks") == true
                && (crowded.result?["mask_edit"] as? [String: Any])?["reason"] as? String == "limit_exceeded"
                && model.settings.localMaskSettings == original,
              "an edit that would exceed 16 layers is refused with limit_exceeded")

        // New shapes next to image masks keep exact canonical values and receive deterministic first-free ids.
        let exact: [String: Any] = ["id": "sun", "components": [["kind": "radial_gradient", "op": "add", "radial": [
            "center": ["x": 0.2, "y": 0.3], "radius_x": 0.1, "radius_y": 0.1]]], "adjustments": ["contrast": 1, "highlights": 1]]
        let autoLayer: [String: Any] = ["kind": "radial_gradient", "center": ["x": 0.2, "y": 0.2], "adjustments": ["light.exposure": 0.3]]
        _ = try await apply([exact, autoLayer])
        check(describeMasks(model.settings.localMaskSettings.layers.dropFirst(2)) ==
                "sun/Mask 3[sun-c1:radial_gradient] 0.0,1.0,1.0; mask-1/Mask 4[mask-1-c1:radial_gradient] 0.3,0.0,0.0"
                && Array(model.settings.localMaskSettings.layers.prefix(2)) == original.layers,
              "new shapes next to image masks keep their values and deterministic ids: \(describeMasks(model.settings.localMaskSettings.layers))")
        _ = try await apply([["id": "sun", "remove": true], ["id": "mask-1", "remove": true]])
        check(model.settings.localMaskSettings == original, "removing added shapes restores original masks")

        for mode in ["diff", "replace"] {
            let targetContrast = (mode == "diff") ? 2 : 4
            let damaged = try await apply(edited(0, 0, raster { $0["data"] = "AAAA" }), mode: mode, changes: ["light.contrast": targetContrast])
            let me = damaged.result?["mask_edit"] as? [String: Any]
            check(damaged.result?["applied_fields"] as? [String] == ["light.contrast"]
                    && damaged.result?["clamped_fields"] as? [String] == ["local.masks"]
                    && me?["status"] as? String == "refused" && me?["reason"] as? String == "raster_mismatch"
                    && abs(model.settings.contrast - (1.0 + Double(targetContrast) / 100.0)) < 1e-4
                    && model.settings.localMaskSettings == original,
                  "\(mode): a damaged image mask is reported and other fields still apply")
        }

        // 一次修改给了两份非 null 蒙版列表：整块蒙版拒绝（multiple_lists），其余字段继续应用。
        let shape: [[String: Any]] = [["id": "z", "kind": "radial"]]
        for (name, second) in [("damaged", edited(0, 0, raster { $0["data"] = "AAAA" })), ("listed", listed)] {
            for attempt in 1...4 {
                let two = try await call("apply_edits", [
                    "session_id": "masks", "changes": ["masks": shape, "local_masks": second, "light.contrast": 2],
                    "provenance": ["source_kind": "agent_mcp", "source_note": "Two lists"],
                ])
                let me = two.result?["mask_edit"] as? [String: Any]
                check(two.result?["applied_fields"] as? [String] == ["light.contrast"]
                        && two.result?["clamped_fields"] as? [String] == ["local.masks"]
                        && me?["reason"] as? String == "multiple_lists"
                        && model.settings.localMaskSettings == original,
                      "two mask lists, one \(name), attempt \(attempt): both are refused with multiple_lists")
            }
            let both = try await apply(shape, changes: ["local.masks": second, "light.contrast": 2])
            check(both.result?["applied_fields"] as? [String] == ["light.contrast"]
                    && both.result?["clamped_fields"] as? [String] == ["local.masks"]
                    && (both.result?["mask_edit"] as? [String: Any])?["reason"] as? String == "multiple_lists"
                    && model.settings.localMaskSettings == original,
                  "a \(name) list in changes next to mask_stack: both are refused and reported")
            let bothPreview = try await call("render_preview", ["adjustments_override": ["changes": ["local.masks": second], "mask_stack": shape]])
            check(bothPreview.error?.contains("multiple_lists") == true, "render_preview refuses a \(name) list in changes next to mask_stack")
            let sameKeyPreview = try await call("render_preview", ["adjustments_override": ["changes": ["mask_stack": second], "mask_stack": shape]])
            check(sameKeyPreview.error?.contains("multiple_lists") == true, "render_preview refuses a \(name) mask_stack in changes next to outer mask_stack")
        }

        // Duplicate layer/component id refused cleanly (Rule 6).
        let ring: [String: Any] = ["kind": "radial_gradient", "op": "add", "radial": ["center": ["x": 0.2, "y": 0.3], "radius_x": 0.1, "radius_y": 0.1]]
        for (name, layers) in [
            ("layers", listed + [["id": "subject", "kind": "radial"]]),
            ("components", edited(1) { $0["components"] = ($0["components"] as! [[String: Any]]) + [ring.merging(["id": "person"]) { $1 }] }),
        ] {
            let reply = try await apply(layers)
            let me = reply.result?["mask_edit"] as? [String: Any]
            check(me?["status"] as? String == "refused" && me?["reason"] as? String == "duplicate_id"
                    && (reply.result?["clamped_fields"] as? [String])?.contains("local.masks") == true
                    && model.settings.localMaskSettings == original,
                  "two \(name) with one id: refused with duplicate_id")
        }

        let preview = try await call("render_preview", ["max_edge_px": 64, "adjustments_override": ["changes": [String: Any](), "mask_stack": listed]])
        check(preview.error == nil && !carriesData(preview.text), "render_preview accepts the listed masks (\(preview.error ?? ""))")
        let wrongPreview = try await call("render_preview", ["adjustments_override": ["mask_stack": edited(0) { $0["id"] = "other" }]])
        check(wrongPreview.error?.contains("raster_mismatch") == true, "render_preview refuses an unknown image mask")
        for (name, masks) in [("damaged", edited(0, 0, raster { $0["data"] = "AAAA" }) as Any), ("text", "x")] {
            let reply = try await call("render_preview", ["adjustments_override": ["changes": ["light.contrast": 3], "mask_stack": masks]])
            check(reply.result == nil && reply.error != nil,
                  "render_preview reports a \(name) mask list instead of showing the photo without it")
        }
        // null mask_stack in render_preview is a no-op (Rule 5).
        let nullPreview = try await call("render_preview", ["max_edge_px": 64, "adjustments_override": ["changes": ["light.contrast": 3], "mask_stack": NSNull()]])
        check(nullPreview.error == nil, "render_preview accepts null mask_stack as no-op")

        // Rule 5: removing the last component of a layer is refused; removing a layer requires remove:true.
        let removeLastComp = try await apply([["id": "sky", "components": [["id": "person", "remove": true]]]])
        let removeLastME = removeLastComp.result?["mask_edit"] as? [String: Any]
        check(removeLastME?["status"] as? String == "refused" && removeLastME?["reason"] as? String == "missing_data"
                && (removeLastME?["detail"] as? String)?.contains("remove the layer instead") == true
                && model.settings.localMaskSettings == original,
              "removing the last component of a layer is refused with 'remove the layer instead'")
        let removeSky = try await apply([["id": "sky", "remove": true]])
        check((removeSky.result?["mask_edit"] as? [String: Any])?["removed"] as? Int == 1
                && model.settings.localMaskSettings.layers == [original.layers[0]],
              "Rule 5: an agent removes one image mask layer with remove:true and keeps the others")
        let oldList = try await apply(listed)
        check((oldList.result?["mask_edit"] as? [String: Any])?["reason"] as? String == "raster_mismatch"
                && model.settings.localMaskSettings.layers == [original.layers[0]],
              "a removed image mask is not invented again from its old listing")

        // 新图层和组件拿到空着的 id，按 id 删除时只少它自己；64 字节的 id 截短后也不能撞上。
        let longID = String(repeating: "x", count: 64), shortened = String(repeating: "x", count: 61)
        _ = try await apply([
            ["id": "mask-2", "components": [component("mask-2-c2", 0), ring]], ["components": [ring]],
            ["id": longID, "components": [component("person", 1), ring, ring]],
        ])
        let stored = model.settings.localMaskSettings
        check(stored.layers.dropFirst().map(\.id) == ["mask-2", "mask-1", longID]
                && stored.layers.dropFirst().map { $0.components.map(\.id) }
                    == [["mask-2-c2", "mask-2-c1"], ["mask-1-c1"], ["person", "\(shortened)-c1", "\(shortened)-c2"]],
              "new layers and components get ids nobody has: \(describeMasks(stored.layers))")
        for (index, layer) in stored.layers.enumerated() {
            model.deleteMaskLayer(id: layer.id)
            var left = stored
            left.layers.remove(at: index)
            check(model.settings.localMaskSettings == left, "deleting \(layer.id) removes only that layer")
            for (number, part) in layer.components.enumerated() {
                model.settings.localMaskSettings = stored
                model.deleteMaskComponent(layerID: layer.id, componentID: part.id)
                left = stored
                left.layers[index].components.remove(at: number)
                check(model.settings.localMaskSettings == left, "deleting \(part.id) removes only that component")
            }
            model.settings.localMaskSettings = stored
        }
        model.agentController.stopActiveTakeover()

        // Built-in assistant: Rule 1 (new layer only keeps stored) & Rule 8 (multi-step plan sees step 1 layer).
        model.settings.localMaskSettings = original
        _ = model.saveEdits()
        final class MultiStepMasksVlmClient: AgentVlmClientProtocol, @unchecked Sendable {
            var step = 0
            func planNextStep(input: AgentVlmTurnInput) async throws -> AgentVlmPlannerResponse {
                step += 1
                if step == 1 {
                    return AgentVlmPlannerResponse(
                        stepSummary: "Add sky mask",
                        reasoning: "Darken top sky",
                        mode: "diff",
                        changes: [
                            "local.masks": .array([.object([
                                "id": .string("darker"),
                                "name": .string("Sky"),
                                "kind": .string("linear_gradient"),
                                "linear": .object(["start": .object(["x": .number(0.5), "y": .number(0.05)]), "end": .object(["x": .number(0.5), "y": .number(0.55)]), "feather": .number(80)]),
                                "adjustments": .object(["light.exposure": .number(-1.0)]),
                            ])]),
                        ],
                        done: false
                    )
                }
                return AgentVlmPlannerResponse(
                    stepSummary: "Add contrast to sky mask",
                    reasoning: "Refine step 1 sky mask",
                    mode: "diff",
                    changes: [
                        "local.masks": .array([.object([
                            "id": .string("darker"),
                            "adjustments": .object(["light.contrast": .number(25)]),
                        ])]),
                    ],
                    done: true
                )
            }
        }
        let multiProposal = try await model.runDarkroomAssistant(prompt: "darken the sky", vlmClient: MultiStepMasksVlmClient())
        _ = try model.applyDarkroomProposal(multiProposal)
        check(model.settings.localMaskSettings.layers.map(\.id) == ["subject", "sky", "darker"]
                && Array(model.settings.localMaskSettings.layers.prefix(2)) == original.layers,
              "Rule 1 & 8: multi-step assistant appends new layer without erasing image masks")
        if let darker = model.settings.localMaskSettings.layers.last {
            check(abs(darker.adjustments.exposureEv - (-1.0)) < 1e-4 && abs(darker.adjustments.contrast - 0.25) < 1e-4,
                  "Rule 8: step 2 preserves step 1 exposure and merges step 2 contrast")
            check(abs((darker.components.first?.linear.start.y ?? -1) - 0.05) < 1e-4 && abs((darker.components.first?.linear.feather ?? -1) - 80.0) < 1e-4,
                  "Rule 8: step 2 preserves step 1 linear gradient geometry")
        }

        model.settings.localMaskSettings = original
        _ = model.saveEdits()
        let refused = try await model.runDarkroomAssistant(prompt: "darken the sky", vlmClient: EchoMasksVlmClient { layers in
            layers.enumerated().map { idx, layer in layer.merging(["id": "renamed-\(idx)"]) { $1 } }
        })
        check(refused.proposedChanges.keys.sorted() == ["light.contrast"] && refused.targetSettings.localMaskSettings == original,
              "the assistant keeps the image masks when the model names an unknown one")
        let shown = await waitUntil(5.0) { model.agentController.steps.contains { $0.status == .failed && $0.detail == L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。") } }
        check(shown, "the assistant shows localized message that the masks were not applied")
    }

    static func testReplaceModePreservesUserWork() throws {
        var settings = Adjustments()
        settings.exposure = 1.2
        settings.contrast = 1.35
        settings.saturation = 1.25
        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        let originalMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "subject", name: "Subject",
                components: [LocalMaskComponent(id: "person", payload: .raster(raster))],
                adjustments: LocalMaskAdjustments(exposureEv: 0.6, contrast: 0.25)
            ),
            LocalMaskLayer(
                id: "sky", name: "Sky",
                components: [LocalMaskComponent(id: "grad", payload: .linear(.init()))],
                adjustments: LocalMaskAdjustments(exposureEv: -0.4)
            ),
        ])
        settings.localMaskSettings = originalMasks
        let originalHeal = SpotHealSettings(items: [
            SpotHealItem(id: "dust-1", radius: 0.02, target: SpotHealPoint(x: 0.4, y: 0.3))
        ])
        settings.spotHealSettings = originalHeal
        var originalGeo = GeometrySettings()
        originalGeo.cropX = 0.1
        originalGeo.cropY = 0.15
        originalGeo.cropWidth = 0.75
        originalGeo.cropHeight = 0.70
        originalGeo.straightenDegrees = 4.5
        originalGeo.quarterTurns = 1
        originalGeo.flipHorizontal = true
        settings.setGeometrySettings(originalGeo)
        let originalLens = LensCorrectionSettings(
            distortion: true, tca: true, autoCrop: true, mode: .manual,
            profileID: "test-lens", vignetting: true, defringePurpleAmount: 3.0
        )
        settings.lensCorrection = originalLens
        settings.aiDenoiseEnabled = true
        settings.aiDenoiseStrength = 65.0

        // Unconfirmed replace without local.masks on a masked photo must ask for confirmation.
        let jump = AgentV25ParameterMapper.checkLargeJump(
            changes: ["light.exposure": .number(0.4)],
            mode: "replace",
            currentSettings: settings
        )
        check(!jump.requiresConfirmation && !jump.reasons.contains("mask_stack_replace"),
              "replace without local.masks on masked photo applies without confirmation when exposure/shadows stay in range")

        var filmID = ""
        _ = try AgentV25ParameterMapper.applyChanges(
            ["light.exposure": 0.4],
            to: &settings,
            filmID: &filmID,
            films: [],
            mode: "replace",
            units: "ui"
        )
        check(abs(settings.exposure - 0.4) < 1e-6, "replace applies named global exposure")
        check(abs(settings.contrast - 1.0) < 1e-6 && abs(settings.saturation - 1.0) < 1e-6,
              "replace resets unnamed global grading sliders")
        check(settings.localMaskSettings == originalMasks, "replace without local.masks preserves all masks")
        check(settings.spotHealSettings == originalHeal, "replace preserves spot heal spots")
        check(settings.geometrySettings == originalGeo, "replace without geometry fields preserves geometry")
        check(settings.lensCorrection == originalLens, "replace without lens fields preserves lens correction")
        check(settings.aiDenoiseEnabled && abs(settings.aiDenoiseStrength - 65.0) < 1e-6,
              "replace preserves AI denoise settings")
        var newRaw = Adjustments()
        newRaw.waveletNoiseReduction = WaveletDenoiseSettings.newRawDefault(waveletAvailable: true)
        newRaw.contrast = 1.3
        _ = try AgentV25ParameterMapper.applyChanges(["light.exposure": 0.4], to: &newRaw, filmID: &filmID, films: [], mode: "replace", units: "ui")
        check(newRaw.contrast == 1 && newRaw.waveletNoiseReduction == .newRawDefault(waveletAvailable: true),
              "replace keeps the default colour noise reduction of a new RAW")
        var picture = Adjustments()
        picture.exposureMode = .sensor
        _ = try AgentV25ParameterMapper.applyChanges(["light.exposure": 0.4], to: &picture, filmID: &filmID, films: [], mode: "replace", units: "ui", isRaster: true)
        check(picture.exposureMode == .sensor, "replace keeps the exposure basis of an ordinary picture")

        // Named geometry field updates only that field while preserving remaining geometry, masks, and heal spots.
        _ = try AgentV25ParameterMapper.applyChanges(
            ["geometry.straighten_degrees": 2.0],
            to: &settings,
            filmID: &filmID,
            films: [],
            mode: "replace",
            units: "ui"
        )
        check(abs(settings.geometrySettings.straightenDegrees - 2.0) < 1e-6,
              "replace updates explicitly named straighten_degrees")
        check(abs(settings.geometrySettings.cropX - 0.1) < 1e-6 && settings.geometrySettings.quarterTurns == 1,
              "replace keeps unnamed geometry fields intact")
        check(settings.localMaskSettings == originalMasks && settings.spotHealSettings == originalHeal,
              "replace with geometry field still preserves masks and spot heal")
    }

    @MainActor
    static func testDarkroomAssistantSkipsStaleMasksAndKeepsPreviewInSync() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-stale-masks-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let photo = root.appendingPathComponent("stale.png")
        try makeRichFixturePNG(at: photo)
        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("Looks"),
            editDirectory: root.appendingPathComponent("Edits"),
            batchDirectory: root.appendingPathComponent("Batch"),
            presetDirectory: root.appendingPathComponent("Presets")
        )
        model.open(photo)
        let opened = await waitUntil(20.0) { !model.busy && model.result != nil }
        check(opened, "stale mask fixture opens")

        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        let initialMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "subject", name: "Subject",
                components: [LocalMaskComponent(id: "person", payload: .raster(raster))],
                adjustments: LocalMaskAdjustments(exposureEv: 0.5)
            ),
        ])
        model.settings.localMaskSettings = initialMasks
        _ = model.saveEdits()

        let sky: [String: Any] = ["id": "darker", "kind": "linear", "adjustments": ["light.exposure": -1.0]]
        let proposal = try await model.runDarkroomAssistant(
            prompt: "darken sky and boost contrast",
            vlmClient: EchoMasksVlmClient { _ in [["id": "subject", "adjustments": ["light.exposure": 0.7]], sky] }
        )

        // User modifies masks AFTER the assistant produced the proposal.
        var userEditedMasks = initialMasks
        userEditedMasks.layers[0].adjustments.exposureEv = 1.4
        userEditedMasks.layers.append(LocalMaskLayer(
            id: "user-face", name: "Face",
            components: [LocalMaskComponent(id: "user-face-c1", payload: .radial(.init()))],
            adjustments: LocalMaskAdjustments(shadows: 0.3)
        ))
        model.settings.localMaskSettings = userEditedMasks
        _ = model.saveEdits()

        // Preview MUST reflect user's newer masks + proposal's non-mask edits (contrast +3%).
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        guard let previewBeforeApply = model.activeAgentPreviewSettings else {
            check(false, "zero-write preview is active before apply")
            return
        }
        check(previewBeforeApply.localMaskSettings == userEditedMasks,
              "assistant preview keeps user-edited masks instead of stale proposal masks")
        check(abs(previewBeforeApply.contrast - 1.03) < 1e-4,
              "assistant preview still shows non-mask contrast edit (+3%)")

        // Applying MUST skip the stale mask part, keep user's masks, apply contrast, and match preview.
        _ = try model.applyDarkroomProposal(proposal)
        check(model.settings.localMaskSettings == userEditedMasks,
              "applyDarkroomProposal preserves user-edited masks instead of overwriting with stale list")
        check(abs(model.settings.contrast - 1.03) < 1e-4,
              "applyDarkroomProposal applies non-mask adjustments when skipping stale masks")
        check(model.settings == previewBeforeApply,
              "applyDarkroomProposal result matches zero-write preview exactly")
        let expectedNotice = L10n.text("蒙版在生成建议后已被修改，已应用其他调整并保留当前蒙版。")
        check(model.agentController.statusMessage == expectedNotice,
              "applyDarkroomProposal reports localized notice when skipping stale masks (got: \(model.agentController.statusMessage ?? "nil"))")

        // Mask-only proposal when masks changed: skips without overwriting and reports notice.
        var maskOnlyProposal = proposal
        maskOnlyProposal.id = UUID()
        maskOnlyProposal.proposedChanges = proposal.proposedChanges.filter { $0.key == "local.masks" }
        model.settings.localMaskSettings = userEditedMasks
        let beforeMaskOnly = model.settings
        _ = try model.applyDarkroomProposal(maskOnlyProposal)
        check(model.settings == beforeMaskOnly,
              "mask-only stale proposal leaves photo settings untouched")
        check(model.agentController.statusMessage == L10n.text("蒙版在生成建议后已被修改，已保留当前蒙版。"),
              "mask-only stale proposal reports localized notice")

        // 其余修改也没有效果（滑块已到头）：不能说“已应用其他调整”，更不能落到界面默认的“已应用”。
        model.settings.contrast = 2
        model.edited()
        _ = model.saveEdits()
        let atLimit = model.settings
        var noEffect = proposal
        noEffect.id = UUID()
        _ = try model.applyDarkroomProposal(noEffect)
        check(model.settings == atLimit && model.agentController.statusMessage == L10n.text("蒙版在生成建议后已被修改，已保留当前蒙版。"),
              "a stale proposal whose other edits have no effect does not claim them (got: \(model.agentController.statusMessage ?? "nil"))")
        noEffect.id = UUID()
        noEffect.proposedChanges["local.masks"] = nil
        _ = try model.applyDarkroomProposal(noEffect)
        check(model.settings == atLimit && model.agentController.statusMessage == L10n.text("未变化"),
              "a proposal without effect is not reported as applied (got: \(model.agentController.statusMessage ?? "nil"))")
    }

    static func testShorthandMaskAdjustmentsPreserveUnnamedSlidersAndToneCurve() throws {
        let customCurve = ToneCurveShape(
            mode: .custom,
            points: [ToneCurvePoint(x: 0.0, y: 0.0), ToneCurvePoint(x: 0.5, y: 0.72), ToneCurvePoint(x: 1.0, y: 1.0)]
        )
        let richAdj = LocalMaskAdjustments(
            exposureEv: 0.5,
            contrast: 0.25,
            highlights: -0.35,
            shadows: 0.4,
            toneCurve: customCurve,
            saturation: 0.15,
            clarity: 0.3
        )
        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!

        // 1. 含图像蒙版的图层用简写 adjustments 只改 light.exposure 时，未点名的滑块、色调曲线和图层元数据都必须保留。
        var rasterSettings = Adjustments()
        rasterSettings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "subject", name: "My Subject", enabled: true, inverted: true, amount: 75,
                components: [LocalMaskComponent(id: "person", payload: .raster(raster))],
                adjustments: richAdj
            )
        ])
        var filmID = ""
        let rasterEdit: [[String: Any]] = [[
            "id": "subject",
            "components": [["id": "person", "kind": "raster"]],
            "adjustments": ["light.exposure": 1.25],
        ]]
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": rasterEdit],
            to: &rasterSettings,
            filmID: &filmID,
            films: [],
            mode: "diff",
            units: "ui"
        )
        let updatedRaster = rasterSettings.localMaskSettings.layers[0]
        check(abs(updatedRaster.adjustments.exposureEv - 1.25) < 1e-6, "shorthand updates named light.exposure on raster layer")
        check(abs(updatedRaster.adjustments.contrast - 0.25) < 1e-6, "shorthand preserves unnamed contrast on raster layer")
        check(abs(updatedRaster.adjustments.highlights - (-0.35)) < 1e-6, "shorthand preserves unnamed highlights on raster layer")
        check(abs(updatedRaster.adjustments.shadows - 0.4) < 1e-6, "shorthand preserves unnamed shadows on raster layer")
        check(abs(updatedRaster.adjustments.saturation - 0.15) < 1e-6, "shorthand preserves unnamed saturation on raster layer")
        check(abs(updatedRaster.adjustments.clarity - 0.3) < 1e-6, "shorthand preserves unnamed clarity on raster layer")
        check(updatedRaster.adjustments.toneCurve == customCurve, "shorthand preserves toneCurve on raster layer")
        check(updatedRaster.name == "My Subject" && updatedRaster.inverted && abs(updatedRaster.amount - 75) < 1e-6,
              "shorthand preserves omitted layer metadata on matching id")

        // 2. 纯参数化蒙版图层用简写 adjustments 只改 light.exposure 时，同样保留未点名滑块与色调曲线。
        var shapeSettings = Adjustments()
        shapeSettings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "sky", name: "Sky", enabled: true, inverted: false, amount: 85,
                components: [LocalMaskComponent(id: "grad", payload: .linear(.init()))],
                adjustments: richAdj
            )
        ])
        let shapeEdit: [[String: Any]] = [[
            "id": "sky",
            "components": [["id": "grad", "kind": "linear_gradient"]],
            "adjustments": ["light.exposure": -0.75],
        ]]
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": shapeEdit],
            to: &shapeSettings,
            filmID: &filmID,
            films: [],
            mode: "diff",
            units: "ui"
        )
        let updatedShape = shapeSettings.localMaskSettings.layers[0]
        check(abs(updatedShape.adjustments.exposureEv - (-0.75)) < 1e-6, "shorthand updates named light.exposure on shape layer")
        check(abs(updatedShape.adjustments.contrast - 0.25) < 1e-6, "shorthand preserves unnamed contrast on shape layer")
        check(updatedShape.adjustments.toneCurve == customCurve, "shorthand preserves toneCurve on shape layer")
        check(updatedShape.name == "Sky" && abs(updatedShape.amount - 85) < 1e-6, "shorthand preserves omitted layer metadata on shape layer")
    }

    @MainActor
    static func testRev2BrushOmitComponentsAndApprovalRace() async throws {
        let customCurve = ToneCurveShape(
            mode: .custom,
            points: [ToneCurvePoint(x: 0.0, y: 0.0), ToneCurvePoint(x: 0.5, y: 0.72), ToneCurvePoint(x: 1.0, y: 1.0)]
        )
        let strokes = [
            LocalMaskBrushStroke(radius: 0.05, points: [LocalMaskPoint(x: 0.2, y: 0.3), LocalMaskPoint(x: 0.4, y: 0.5)]),
            LocalMaskBrushStroke(radius: 0.08, points: [LocalMaskPoint(x: 0.6, y: 0.7)]),
        ]
        let brushComp = LocalMaskComponent(id: "b1", op: .add, payload: .brush(LocalMaskBrush(strokes: strokes)))
        let brushLayer = LocalMaskLayer(
            id: "face", name: "Face", enabled: true, inverted: false, amount: 80,
            components: [brushComp],
            adjustments: LocalMaskAdjustments(exposureEv: 0.4, contrast: 0.25, highlights: -0.35, shadows: 0.4, toneCurve: customCurve)
        )
        var settings = Adjustments()
        settings.localMaskSettings = LocalMaskStackSettings(layers: [brushLayer])
        var filmID = ""
        let snap = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
        let listed = ((snap["state_ui"]?.objectValue?["local.masks"]?.foundationObject as? [String: Any])?["layers"] as? [[String: Any]]) ?? []

        // Finding 1A: 无图像蒙版时，外部 Agent 对用户手绘画笔层用简写 adjustments 改曝光，必须保留画笔笔触、未点名滑块和曲线。
        var edit1A = listed
        edit1A[0]["adjustments"] = ["light.exposure": -0.5]
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": edit1A], to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        check(settings.localMaskSettings.layers[0].components == [brushComp],
              "Finding 1A: shorthand edit on non-raster brush layer preserves hand-painted brush strokes")
        check(abs(settings.localMaskSettings.layers[0].adjustments.exposureEv - (-0.5)) < 1e-6
                && abs(settings.localMaskSettings.layers[0].adjustments.shadows - 0.4) < 1e-6
                && settings.localMaskSettings.layers[0].adjustments.toneCurve == customCurve,
              "Finding 1A: shorthand edit on brush layer updates exposure and keeps unnamed sliders & curve")

        // Finding 1B: 暗房助手原样回传用户未动的画笔层并旁路追加简写图层，不得把画笔层降级为 radial_gradient。
        settings.localMaskSettings = LocalMaskStackSettings(layers: [brushLayer])
        let edit1B = listed + [["id": "sky", "kind": "linear", "adjustments": ["light.exposure": -1.0]]]
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": edit1B], to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        check(settings.localMaskSettings.layers.count == 2
                && settings.localMaskSettings.layers[0] == brushLayer,
              "Finding 1B: adding shorthand layer next to untouched brush layer preserves brush layer identically")

        // Finding 2: 按已有图层 id 传简写 adjustments（含未加前缀的 shadows: 30 / temperature: 25）且省略 components 时，
        // 保留原有组件（linear_gradient）与未点名滑块/曲线/元数据。
        let linearComp = LocalMaskComponent(id: "grad", op: .add, payload: .linear(.init()))
        let skyLayer = LocalMaskLayer(
            id: "sky", name: "Sky", enabled: true, inverted: false, amount: 85,
            components: [linearComp],
            adjustments: LocalMaskAdjustments(exposureEv: 0.5, contrast: 0.25, shadows: 0.4, toneCurve: customCurve)
        )
        settings.localMaskSettings = LocalMaskStackSettings(layers: [skyLayer])
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [["id": "sky", "adjustments": ["light.exposure": -0.75]]]],
            to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        check(settings.localMaskSettings.layers[0].components == [linearComp]
                && abs(settings.localMaskSettings.layers[0].adjustments.exposureEv - (-0.75)) < 1e-6
                && abs(settings.localMaskSettings.layers[0].adjustments.shadows - 0.4) < 1e-6
                && settings.localMaskSettings.layers[0].adjustments.toneCurve == customCurve
                && settings.localMaskSettings.layers[0].name == "Sky"
                && abs(settings.localMaskSettings.layers[0].amount - 85) < 1e-6,
              "Finding 2: omitting components on existing layer id keeps existing linear component, sliders, curve, and metadata")

        settings.localMaskSettings = LocalMaskStackSettings(layers: [skyLayer])
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [["id": "sky", "adjustments": ["light.shadows": 30]]]],
            to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        check(settings.localMaskSettings.layers[0].components == [linearComp]
                && abs(settings.localMaskSettings.layers[0].adjustments.shadows - 0.30) < 1e-6
                && abs(settings.localMaskSettings.layers[0].adjustments.exposureEv - 0.5) < 1e-6
                && settings.localMaskSettings.layers[0].adjustments.toneCurve == customCurve,
              "Finding 2 Probe 1: dotted percent light.shadows=30 merges without losing exposure, curve, or linear component")

        settings.localMaskSettings = LocalMaskStackSettings(layers: [skyLayer])
        let clampedPlain = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": [["id": "sky", "adjustments": ["shadows": 30]]]],
            stored: LocalMaskStackSettings(layers: [skyLayer]), isHDREditing: false
        )
        check(!clampedPlain.isRefused && abs((clampedPlain.stack?.layers.first?.adjustments.shadows ?? 0) - 1.0) < 1e-6
                && clampedPlain.detail.contains("shadows"),
              "Finding 2 Probe 1b: plain shadows=30 is canonical -1..1 and clamps to 1.0 with detail note")

        settings.localMaskSettings = LocalMaskStackSettings(layers: [skyLayer])
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [["id": "sky", "adjustments": ["temperature": 25]]]],
            to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        check(settings.localMaskSettings.layers[0].components == [linearComp]
                && abs(settings.localMaskSettings.layers[0].adjustments.temperature - 25.0) < 1e-6
                && abs(settings.localMaskSettings.layers[0].adjustments.exposureEv - 0.5) < 1e-6
                && abs(settings.localMaskSettings.layers[0].adjustments.shadows - 0.4) < 1e-6
                && settings.localMaskSettings.layers[0].adjustments.toneCurve == customCurve,
              "Finding 2 Probe 2: unprefixed temperature=25 merges without losing exposure, shadows, curve, or linear component")

        // Finding 3A & 3B: Mac 接管审批等待期新建图像蒙版 + !masksChanged 预览与实际应用一致。
        let scratch = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-rev2-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: scratch) }
        let photo = scratch.appendingPathComponent("scene.png")
        try makeLargeGridFixturePNG(at: photo, width: 1200, height: 800)
        let model = EditorModel(
            lookDirectory: scratch.appendingPathComponent("Looks"),
            editDirectory: scratch.appendingPathComponent("Edits"),
            batchDirectory: scratch.appendingPathComponent("Batch"),
            presetDirectory: scratch.appendingPathComponent("Presets")
        )
        model.updatePreviewLongEdge(400)
        model.open(photo)
        let opened = await waitUntil(15.0) { !model.busy && model.result != nil }
        check(opened, "Finding 3 fixture opens")
        model.agentController.settingsStore.ipcTakeoverEnabled = true
        model.agentController.autoTakeoverDecisionForTesting = nil
        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        let userRasterStack = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "subj", name: "Subject", components: [LocalMaskComponent(id: "p", payload: .raster(raster))])
        ])
        let rpcTask = Task { @MainActor in
            try await model.handleAgentRpc(method: "apply_edits", params: [
                "session_id": "rev2-race",
                "changes": ["local.masks": [["id": "a", "kind": "radial"]], "light.contrast": 2.0],
                "mask_stack": [["id": "b", "kind": "linear"]],
                "provenance": ["source_kind": "agent_mcp", "source_note": "Two lists race"],
            ])
        }
        let dialogShown = await waitUntil(5.0) { model.agentController.pendingTakeoverConfirmation != nil }
        check(dialogShown,
              "Finding 3A: takeover approval dialog appears before addMaskStack commits")
        model.settings.localMaskSettings = userRasterStack
        model.agentController.resolveTakeoverConfirmation(allowed: true)
        let rpcResult = try await rpcTask.value
        check((rpcResult["clamped_fields"] as? [String])?.contains("local.masks") == true
                && model.settings.localMaskSettings == userRasterStack,
              "Finding 3A: user raster mask created during approval dialog survives dual-list apply_edits")
        model.agentController.stopActiveTakeover()

        // Finding 3B: !masksChanged 时用户新增污点修复和调整饱和度，零写入预览必须与 applyDarkroomProposal 一致。
        let proposal = try await model.runDarkroomAssistant(
            prompt: "slight contrast",
            vlmClient: FixedVlmClient(changes: ["light.contrast": .number(3.0)])
        )
        let userSpot = SpotHealItem(id: "spot-after", radius: 0.03, target: SpotHealPoint(x: 0.5, y: 0.5))
        model.settings.spotHealSettings = SpotHealSettings(items: [userSpot])
        model.settings.saturation = 1.35
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        let previewSettings = model.activeAgentPreviewSettings!
        _ = try model.applyDarkroomProposal(proposal)
        check(previewSettings.spotHealSettings == model.settings.spotHealSettings
                && model.settings.spotHealSettings.items.count == 1
                && abs(previewSettings.saturation - model.settings.saturation) < 1e-6
                && abs(model.settings.saturation - 1.35) < 1e-6,
              "Finding 3B: zero-write preview matches applyDarkroomProposal even when user edited non-mask fields after planning")
    }

    @MainActor
    static func test4cProposalCachingTilesAppliedStatePercentHdrReplaceIntClampAndTakeoverLock() async throws {
        // No. 17: 带点号简写键始终按百分制解析（即使值在 -1..1 之间），纯名允许 -1..1，light.exposure 保持 EV。
        var pctSettings = Adjustments()
        var filmID = ""
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [[
                "id": "m1", "kind": "linear",
                "adjustments": [
                    "light.exposure": 0.5,
                    "light.contrast": 1.0,
                    "light.highlights": 1.0,
                    "light.shadows": -0.5,
                    "effects.clarity": 0.5,
                ],
            ]]],
            to: &pctSettings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        let dotAdj = pctSettings.localMaskSettings.layers[0].adjustments
        check(abs(dotAdj.exposureEv - 0.5) < 1e-6
                && abs(dotAdj.contrast - 0.01) < 1e-6
                && abs(dotAdj.highlights - (-0.01)) < 1e-6
                && abs(dotAdj.shadows - (-0.005)) < 1e-6
                && abs(dotAdj.clarity - 0.005) < 1e-6,
              "4c No. 17: dot-prefixed mask sliders are always percent even in -1..1 while light.exposure stays EV")

        var plainSettings = Adjustments()
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [[
                "id": "m2", "kind": "linear",
                "adjustments": ["contrast": 0.5, "highlights": 1.0],
            ]]],
            to: &plainSettings, filmID: &filmID, films: [], mode: "diff", units: "ui"
        )
        let plainAdj = plainSettings.localMaskSettings.layers[0].adjustments
        check(abs(plainAdj.contrast - 0.5) < 1e-6 && abs(plainAdj.highlights - 1.0) < 1e-6,
              "4c No. 17: plain mask slider names still accept canonical -1..1 values")

        // No. 9: HDR 下的 replace 必须复制原始 localMasks 字段，保留 SDR 侧蒙版。
        var hdrSettings = Adjustments()
        let savedSdrMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "sdr-1", name: "SDR 1", components: [LocalMaskComponent(id: "c1", payload: .radial(.init()))]),
            LocalMaskLayer(id: "sdr-2", name: "SDR 2", components: [LocalMaskComponent(id: "c2", payload: .linear(.init()))]),
        ])
        hdrSettings.localMasks = savedSdrMasks
        hdrSettings.hdr = HDRSettings()
        check(hdrSettings.isHDREditing, "4c No. 9 fixture is in HDR mode")
        _ = try AgentV25ParameterMapper.applyChanges(
            ["light.exposure": 0.3], to: &hdrSettings, filmID: &filmID, films: [], mode: "replace", units: "ui"
        )
        check(hdrSettings.localMasks == savedSdrMasks, "4c No. 9: replace in HDR preserves raw SDR localMasks")

        // No. 22: 超大数字在转 Int 前先限幅，任何 Agent 输入不得导致崩溃。
        var hugeSettings = Adjustments()
        check(JSONValue.number(1e30).intValue == nil && JSONValue.number(-1e30).intValue == nil,
              "4c No. 22: JSONValue.intValue safely returns nil for out-of-Int-range doubles")
        let clampedHuge = try AgentV25ParameterMapper.applyChanges(
            ["geometry.quarter_turns": 1e30, "detail.denoise.raw_level": 1e19],
            to: &hugeSettings, filmID: &filmID, films: [], mode: "absolute", units: "ui"
        )
        check((0...3).contains(hugeSettings.geometrySettings.quarterTurns)
                && clampedHuge.contains("detail.denoise.raw_level"),
              "4c No. 22: huge double inputs clamp cleanly without crashing Int conversion")
        _ = try AgentV25ParameterMapper.applyChanges(
            ["geometry.quarter_turns": -1e30],
            to: &hugeSettings, filmID: &filmID, films: [], mode: "absolute", units: "ui"
        )
        check((0...3).contains(hugeSettings.geometrySettings.quarterTurns),
              "4c No. 22: negative huge quarter_turns clamps cleanly")

        // No. 7 + No. 18 + No. 20 + Item 7 (canWriteDetectedMask during takeover)
        let scratch = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-4c-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: scratch) }
        let photo = scratch.appendingPathComponent("scene.png")
        try makeLargeGridFixturePNG(at: photo, width: 1200, height: 800)
        let model = EditorModel(
            lookDirectory: scratch.appendingPathComponent("Looks"),
            editDirectory: scratch.appendingPathComponent("Edits"),
            batchDirectory: scratch.appendingPathComponent("Batch"),
            presetDirectory: scratch.appendingPathComponent("Presets")
        )
        model.updatePreviewLongEdge(400)
        model.open(photo)
        let opened = await waitUntil(15.0) { !model.busy && model.result != nil }
        check(opened, "4c fixture opens")

        // Item 7: 外部接管期间 canWriteDetectedMask / canSelectSubject / canSelectObject 必须为 false，结束后恢复。
        check(model.canWriteDetectedMask && model.canSelectSubject, "4c Item 7: canWriteDetectedMask true before takeover")
        model.agentController.beginOrContinueTakeover(sessionID: "lock-4c", sourceKind: .agentMCP, label: "Lock")
        check(model.isAgentTakeoverLocked && !model.canWriteDetectedMask && !model.canSelectSubject && !model.canSelectObject,
              "4c Item 7: detected mask write & start blocked during agent takeover")
        model.agentController.stopActiveTakeover()
        check(!model.isAgentTakeoverLocked && model.canWriteDetectedMask && model.canSelectSubject,
              "4c Item 7: canWriteDetectedMask restored after takeover ends")

        // No. 7: 含图像蒙版的提案开启预览后，重复读取命中缓存（0 次解析），拖动 5 步滑块仅解析 5 次且图像蒙版 0 次重复解码。
        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        model.settings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "subj", name: "Subject", components: [LocalMaskComponent(id: "p", payload: .raster(raster))])
        ])
        _ = model.saveEdits()
        let listed = ((AgentV25ParameterMapper.snapshotUIState(
            from: model.settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: false
        )["state_ui"]?.objectValue?["local.masks"]?.foundationObject as? [String: Any])?["layers"] as? [[String: Any]]) ?? []
        var proposedLayers = listed
        proposedLayers.append(["id": "sky", "kind": "linear", "adjustments": ["light.exposure": -1.5]])
        let proposal = try await model.runDarkroomAssistant(
            prompt: "darken sky and lift exposure",
            vlmClient: FixedVlmClient(changes: [
                "light.exposure": .number(0.6),
                "local.masks": JSONValue.from(foundation: ["layers": proposedLayers])!,
            ])
        )
        model.resetDarkroomProposalMetricsForTesting()
        for _ in 0..<10 {
            _ = model.activeAgentPreviewSettings
            _ = model.activeAgentPreviewFilmID
            _ = model.resolveDarkroomProposal(proposal)
        }
        check(model.darkroomProposalResolutionCountForTesting == 0 && model.darkroomProposalMaskDecodeCountForTesting == 0,
              "4c No. 7: repeated preview reads with unchanged settings hit cache (res=\(model.darkroomProposalResolutionCountForTesting), masks=\(model.darkroomProposalMaskDecodeCountForTesting))")
        for step in 1...5 {
            let old = model.settings
            model.settings.contrast = 1.0 + Double(step) * 0.05
            model.renewEditRevision(from: old)
            _ = model.activeAgentPreviewSettings
            _ = model.activeAgentPreviewFilmID
            _ = model.resolveDarkroomProposal(proposal)
        }
        check(model.darkroomProposalResolutionCountForTesting == 5 && model.darkroomProposalMaskDecodeCountForTesting == 0,
              "4c No. 7: 5 slider steps resolve once per step and never re-decode unchanged image masks (res=\(model.darkroomProposalResolutionCountForTesting), masks=\(model.darkroomProposalMaskDecodeCountForTesting))")

        // 卡片只数提案自己的改动：用户随后改了蒙版，计数也不变。
        let cardBefore = model.agentController.assistantProposal?.maskSummary ?? ""
        let userMasks = model.settings.localMaskSettings
        model.settings.localMaskSettings = .init()
        let cardAfter = model.agentController.assistantProposal?.maskSummary ?? ""
        model.settings.localMaskSettings = userMasks
        check(cardBefore == L10n.text("新增 1 个蒙版") && cardAfter == cardBefore, "proposal card ignores the user's own mask changes (\(cardBefore) / \(cardAfter))")

        // No. 18: 缩放预览开启时，用户自己加了同编号的零调整蒙版层使提案蒙版被跳过，高清分块 renderID 必须刷新且像素同步更新。
        model.schedule(forceExact: true)
        let fittedReady = await waitUntil(15.0) { !model.busy && model.publishedResultTileRenderID == model.detailTileRenderID }
        check(fittedReady, "4c No. 18: fitted preview catches up after slider steps")
        let tileReq = PhotoDetailRequest(
            visibleRect: CGRect(x: 0.15, y: 0.15, width: 0.45, height: 0.45),
            overscanRect: CGRect(x: 0.10, y: 0.10, width: 0.65, height: 0.65),
            zoomScale: 1.0,
            baseScale: 400.0 / 1200.0,
            maxOutputLongEdge: ViewportNative.defaultTileSize
        )
        model.fullResolution = true
        model.updateDetailRequest(tileReq)
        let tilesBeforeIdle = await waitUntil(15.0) { !model.busy && !model.detailLoading && !model.detailTiles.isEmpty }
        check(tilesBeforeIdle, "4c No. 18: initial preview detail tiles load")
        let oldTileID = model.detailTileRenderID
        let oldTileBytes = model.detailTiles.first?.cgImage?.dataProvider?.data as Data?
        model.settings.localMaskSettings.layers.append(LocalMaskLayer(
            id: "sky", name: "Idle", components: [LocalMaskComponent(id: "idle", payload: .radial(.init()))]
        ))
        check(model.detailTileRenderID != oldTileID,
              "4c No. 18: adding zero-effect mask layer while proposal preview active renews detailTileRenderID")
        let tilesAfterIdle = await waitUntil(15.0) {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty
                && model.detailTiles.allSatisfy { $0.renderID == model.detailTileRenderID }
        }
        check(tilesAfterIdle, "4c No. 18: sharp tiles reload with renewed renderID after resolved preview changes")
        let newTileBytes = model.detailTiles.first?.cgImage?.dataProvider?.data as Data?
        check(oldTileBytes != nil && newTileBytes != nil && oldTileBytes != newTileBytes,
              "4c No. 18: reloaded sharp tile pixels actually update after proposal mask is skipped")
        model.fullResolution = false
        model.updateDetailRequest(nil)

        // No. 20: Apply 后提案标记为已应用：无误报警告、二次点击不重复叠加；Undo 后重新可应用。
        model.settings.exposure = 0.0
        model.settings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "subj", name: "Subject", components: [LocalMaskComponent(id: "p", payload: .raster(raster))])
        ])
        _ = model.saveEdits()
        let freshProposal = try await model.runDarkroomAssistant(
            prompt: "apply once",
            vlmClient: FixedVlmClient(changes: [
                "light.exposure": .number(0.6),
                "local.masks": JSONValue.from(foundation: ["layers": proposedLayers])!,
            ])
        )
        let expectedDelta = freshProposal.proposedChanges["light.exposure"]?.numberValue ?? 0.0
        check(expectedDelta > 0.1, "4c No. 20: proposal has positive exposure delta (\(expectedDelta))")
        _ = try model.applyDarkroomProposal(freshProposal)
        check(model.isDarkroomProposalApplied(freshProposal)
                && !model.resolveDarkroomProposal(freshProposal).masksSkippedBecauseChanged
                && abs(model.settings.exposure - expectedDelta) < 1e-4,
              "4c No. 20: after Apply proposal is marked applied with no false stale-mask warning (applied=\(model.isDarkroomProposalApplied(freshProposal)), skip=\(model.resolveDarkroomProposal(freshProposal).masksSkippedBecauseChanged), exp=\(model.settings.exposure), expected=\(expectedDelta))")
        let secondApply = try model.applyDarkroomProposal(freshProposal)
        check(secondApply == nil && abs(model.settings.exposure - expectedDelta) < 1e-4,
              "4c No. 20: second Apply press is a no-op and does not double-add exposure")
        model.undoAdjustment()
        check(!model.isDarkroomProposalApplied(freshProposal),
              "4c No. 20: Undo clears applied flag so proposal can be applied again")
    }

    /// 4d: 验证 "已应用" 代表提案确实在照片中，覆盖 9 条路径及预览清晰分块同步与确认大幅改动缓存复用。
    @MainActor
    static func test4dAppliedProposalStateAndPreviewConsistency() async throws {
        var failures: [String] = []
        func assert4d(_ condition: @autoclosure () -> Bool, _ label: String) {
            if condition() {
                print("PASS: \(label)")
            } else {
                fputs("FAIL: \(label)\n", stderr)
                failures.append(label)
            }
        }

        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-4d-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let photo = root.appendingPathComponent("grid-4d.png")
        try makeLargeGridFixturePNG(at: photo, width: 1200, height: 800)

        let lookDir = root.appendingPathComponent("Looks")
        let library = try LookLibrary(directory: lookDir)
        let cubeHeader = "#Gamma:F-Log2 to Model Test\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\n"
        let cubeA = root.appendingPathComponent("FilmA.cube")
        let cubeB = root.appendingPathComponent("FilmB.cube")
        try (cubeHeader + Array(repeating: "0.2 0.4 0.6\n", count: 8).joined()).write(to: cubeA, atomically: true, encoding: .utf8)
        try (cubeHeader + Array(repeating: "0.6 0.4 0.2\n", count: 8).joined()).write(to: cubeB, atomically: true, encoding: .utf8)
        _ = try library.importLook(from: cubeA)
        _ = try library.importLook(from: cubeB)

        let model = EditorModel(
            lookDirectory: lookDir,
            editDirectory: root.appendingPathComponent("Edits"),
            batchDirectory: root.appendingPathComponent("Batch"),
            presetDirectory: root.appendingPathComponent("Presets")
        )
        model.updatePreviewLongEdge(400)
        model.open(photo)
        let opened = await waitUntil(20.0) { !model.busy && model.result != nil }
        assert4d(opened, "4d setup: 1200x800 grid fixture opens")

        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        let baseMasks = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "subj", name: "Subject", components: [LocalMaskComponent(id: "p", payload: .raster(raster))])
        ])
        let scopes = try await model.computeCurrentAgentScopes()

        func makeMaskedProposal(exposureDelta: Double = 0.6, prompt: String = "4d masked") -> DarkroomAssistantProposal {
            let listed = ((AgentV25ParameterMapper.snapshotUIState(
                from: model.settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: false
            )["state_ui"]?.objectValue?["local.masks"]?.foundationObject as? [String: Any])?["layers"] as? [[String: Any]]) ?? []
            var proposedLayers = listed
            proposedLayers.append(["id": "sky", "kind": "linear", "adjustments": ["light.exposure": -1.5]])
            return DarkroomAssistantProposal(
                prompt: prompt,
                proposedChanges: [
                    "light.exposure": .number(exposureDelta),
                    "local.masks": JSONValue.from(foundation: ["layers": proposedLayers])!,
                ],
                targetSettings: model.settings,
                targetFilmID: model.selectedFilmID,
                steps: [],
                finalScopes: scopes,
                convergenceTriggered: false,
                jumpCheck: AgentJumpCheckResult(requiresConfirmation: false, reasons: [], exposureDeltaEV: exposureDelta, shadowsDeltaUI: 0),
                requiresJumpConfirmation: false,
                jumpConfirmed: true,
                previewJPEGBase64: nil,
                photoPath: model.canonicalSnapshotPhotoKey(model.file!),
                baseMasks: model.settings.localMaskSettings
            )
        }

        func resetToMaskedBaseline(exposure: Double = 0.0, contrast: Double = 1.0, filmID: String = "") {
            model.agentController.clearPreviewOverride()
            model.agentController.appliedProposalID = nil
            model.agentController.appliedProposalEdit = nil
            model.settings = Adjustments()
            model.settings.exposure = exposure
            model.settings.contrast = contrast
            model.settings.localMaskSettings = baseMasks
            model.selectedFilmID = filmID
            model.edited()
            _ = model.saveEdits()
        }

        let tileReq = PhotoDetailRequest(
            visibleRect: CGRect(x: 0.15, y: 0.15, width: 0.45, height: 0.45),
            overscanRect: CGRect(x: 0.10, y: 0.10, width: 0.65, height: 0.65),
            zoomScale: 1.0,
            baseScale: 400.0 / 1200.0,
            maxOutputLongEdge: ViewportNative.defaultTileSize
        )
        let refEngine = try RenderEngine()

        // 1. Cmd-Z 撤销 Apply（含 Apply 后开预览再按 Cmd-Z 时底图与清晰分块像素一致）
        resetToMaskedBaseline()
        let p1 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d cmd-z")
        _ = try model.applyDarkroomProposal(p1)
        assert4d(model.isDarkroomProposalApplied(p1)
                 && !model.resolveDarkroomProposal(p1).masksSkippedBecauseChanged
                 && abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[1] Cmd-Z setup: after Apply, applied=true, warning=false, exposure=0.6")

        model.toggleAssistantZeroWritePreview(p1, enabled: true)
        model.fullResolution = true
        model.updateDetailRequest(tileReq)
        let tilesReadyBeforeUndo = await waitUntil(15.0) {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty
                && model.publishedResultTileRenderID == model.detailTileRenderID
        }
        assert4d(tilesReadyBeforeUndo, "4d[1] Cmd-Z preview setup: fitted preview and sharp tiles settle with preview ON")

        model.undoAdjustment()
        let tilesReadyAfterUndo = await waitUntil(15.0) {
            !model.busy && !model.detailLoading && !model.detailTiles.isEmpty
                && model.publishedResultTileRenderID == model.detailTileRenderID
        }
        assert4d(tilesReadyAfterUndo, "4d[1] Cmd-Z with preview ON: fitted preview and sharp tiles settle after Cmd-Z")
        assert4d(!model.isDarkroomProposalApplied(p1), "4d[1] Cmd-Z: Apply is ON (applied=false)")
        assert4d(!model.resolveDarkroomProposal(p1).masksSkippedBecauseChanged, "4d[1] Cmd-Z: warning=false")
        assert4d(abs(model.settings.exposure - 0.0) < 1e-4, "4d[1] Cmd-Z: photo exposure reverted to 0.0")
        if let previewSettings = model.activeAgentPreviewSettings,
           let fittedImage = model.result?.image,
           let sampleTile = model.detailTiles.first,
           let tileImage = sampleTile.cgImage {
            let expectedFitted = try refEngine.render(photo, settings: previewSettings, lut: nil, edge: 400)!
            let expectedTile = try refEngine.renderViewportTile(
                photo, settings: previewSettings, lut: nil,
                normalizedRect: sampleTile.normalizedRect, maxOutputLongEdge: ViewportNative.defaultTileSize
            )
            let fittedBytes = fittedImage.dataProvider?.data as Data?
            let expectedFittedBytes = expectedFitted.image.dataProvider?.data as Data?
            let tileBytes = tileImage.dataProvider?.data as Data?
            let expectedTileBytes = expectedTile.image.dataProvider?.data as Data?
            assert4d(fittedBytes != nil && fittedBytes == expectedFittedBytes,
                     "4d[1] Point 3: fitted picture after Cmd-Z matches active proposal preview (+0.6 EV + sky mask)")
            assert4d(tileBytes != nil && tileBytes == expectedTileBytes && sampleTile.renderID == model.detailTileRenderID,
                     "4d[1] Point 3: sharp tile after Cmd-Z matches active proposal preview and renderID")
        } else {
            assert4d(false, "4d[1] Point 3: active preview image and sharp tile available after Cmd-Z")
        }
        model.fullResolution = false
        model.updateDetailRequest(nil)
        model.toggleAssistantZeroWritePreview(nil, enabled: false)
        _ = try model.applyDarkroomProposal(p1)
        assert4d(model.isDarkroomProposalApplied(p1)
                 && !model.resolveDarkroomProposal(p1).masksSkippedBecauseChanged
                 && abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[1] Cmd-Z: pressing Apply re-applies +0.6 EV cleanly")

        // 2. Apply 后动另一个滑块，再只撤销那个滑块（及连续动两个滑块仅撤销最后一个）
        resetToMaskedBaseline()
        let p2 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d later slider")
        _ = try model.applyDarkroomProposal(p2)
        model.settings.contrast = 1.25
        model.edited()
        _ = model.saveEdits()
        model.undoAdjustment()
        assert4d(model.isDarkroomProposalApplied(p2),
                 "4d[2] undo later slider: Apply stays OFF (applied=true)")
        assert4d(!model.resolveDarkroomProposal(p2).masksSkippedBecauseChanged,
                 "4d[2] undo later slider: no false stale-mask warning (warning=false)")
        _ = try model.applyDarkroomProposal(p2)
        assert4d(abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[2] undo later slider: pressing Apply stays at 0.6 EV (no double +0.6, got \(model.settings.exposure))")

        // 连续动两个滑块，只撤销最后一个（恢复后状态既非 before 也非 after，提案仍在照片里）
        model.settings.contrast = 1.2
        model.edited()
        _ = model.saveEdits()
        model.settings.saturation = 1.15
        model.edited()
        _ = model.saveEdits()
        model.undoAdjustment()
        assert4d(model.isDarkroomProposalApplied(p2)
                 && !model.resolveDarkroomProposal(p2).masksSkippedBecauseChanged,
                 "4d[2b] undo second of two later sliders: Apply stays OFF, warning=false")
        _ = try model.applyDarkroomProposal(p2)
        assert4d(abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[2b] undo second of two later sliders: pressing Apply stays at 0.6 EV")

        // 3. Undo 再 Redo
        resetToMaskedBaseline()
        let p3 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d undo redo")
        _ = try model.applyDarkroomProposal(p3)
        model.undoAdjustment()
        assert4d(!model.isDarkroomProposalApplied(p3) && abs(model.settings.exposure - 0.0) < 1e-4,
                 "4d[3] Undo+Redo: after Undo, applied=false, exposure=0.0")
        model.redoAdjustment()
        assert4d(model.isDarkroomProposalApplied(p3),
                 "4d[3] Undo+Redo: after Redo, Apply is OFF (applied=true)")
        assert4d(!model.resolveDarkroomProposal(p3).masksSkippedBecauseChanged,
                 "4d[3] Undo+Redo: after Redo, warning=false")
        _ = try model.applyDarkroomProposal(p3)
        assert4d(abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[3] Undo+Redo: pressing Apply after Redo stays at 0.6 EV (got \(model.settings.exposure))")

        // 4. History sheet（编辑历史弹窗回退与重做，及验证越序撤销被拒且不误清 applied）
        resetToMaskedBaseline()
        let p4 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d history sheet")
        _ = try model.applyDarkroomProposal(p4)
        let applyTxID = model.adjustmentSession?.photoHistoryID(photo, undo: true)
        assert4d(applyTxID != nil, "4d[4] History sheet: Apply recorded history transaction")
        model.settings.contrast = 1.15
        model.edited()
        _ = model.saveEdits()
        let laterTxID = model.adjustmentSession?.photoHistoryID(photo, undo: true)
        if let applyTxID, let laterTxID {
            // 尝试保留后续滑块而越序撤销 Apply 事务：账本按历史顺序拒绝，Apply 保持已应用。
            model.performAdjustmentHistory(.init(transactionID: applyTxID, photo: photo, undo: true))
            assert4d(model.adjustmentOutcomes.contains(where: { $0.status == .conflict })
                     && model.isDarkroomProposalApplied(p4)
                     && !model.resolveDarkroomProposal(p4).masksSkippedBecauseChanged
                     && abs(model.settings.exposure - 0.6) < 1e-4,
                     "4d[4] History sheet: out-of-order undo of Apply is rejected and keeps applied=true")
            // 在弹窗先撤销后续滑块：Apply 仍保持 OFF，无误报，再按不叠加。
            model.performAdjustmentHistory(.init(transactionID: laterTxID, photo: photo, undo: true))
            assert4d(model.isDarkroomProposalApplied(p4)
                     && !model.resolveDarkroomProposal(p4).masksSkippedBecauseChanged,
                     "4d[4] History sheet: undoing later slider keeps applied=true, warning=false")
            // 在弹窗撤销 Apply 事务：Apply 重新 ON，无警告，再按一次恢复 +0.6 EV。
            model.performAdjustmentHistory(.init(transactionID: applyTxID, photo: photo, undo: true))
            assert4d(!model.isDarkroomProposalApplied(p4),
                     "4d[4] History sheet: undoing Apply transaction turns Apply ON (applied=false)")
            assert4d(!model.resolveDarkroomProposal(p4).masksSkippedBecauseChanged,
                     "4d[4] History sheet: warning=false after undoing Apply")
            // 弹窗重做 Apply 事务后再撤销，验证重做回到 applied=true，撤销回到 applied=false。
            model.performAdjustmentHistory(.init(transactionID: applyTxID, photo: photo, undo: false))
            assert4d(model.isDarkroomProposalApplied(p4) && abs(model.settings.exposure - 0.6) < 1e-4,
                     "4d[4] History sheet: redoing Apply transaction restores applied=true")
            model.performAdjustmentHistory(.init(transactionID: applyTxID, photo: photo, undo: true))
            _ = try model.applyDarkroomProposal(p4)
            assert4d(abs(model.settings.exposure - 0.6) < 1e-4 && model.isDarkroomProposalApplied(p4),
                     "4d[4] History sheet: pressing Apply after history sheet undo gives 0.6 EV (got \(model.settings.exposure))")
        }

        // 5. Version history（快照恢复：既有基线快照也有既非 before 也非 after 的早期快照）
        resetToMaskedBaseline(exposure: -0.3)
        let olderSnap = model.createEditSnapshot(name: "4d-older")
        resetToMaskedBaseline(exposure: 0.0)
        let baselineSnap = model.createEditSnapshot(name: "4d-baseline")
        let p5 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d version history")
        _ = try model.applyDarkroomProposal(p5)
        if let baselineSnap, let olderSnap {
            assert4d(model.applyEditSnapshot(baselineSnap), "4d[5] Version history: apply baseline snapshot succeeds")
            assert4d(!model.isDarkroomProposalApplied(p5),
                     "4d[5] Version history (baseline): Apply is ON (applied=false)")
            assert4d(!model.resolveDarkroomProposal(p5).masksSkippedBecauseChanged,
                     "4d[5] Version history (baseline): warning=false")
            _ = try model.applyDarkroomProposal(p5)
            assert4d(abs(model.settings.exposure - 0.6) < 1e-4 && model.isDarkroomProposalApplied(p5),
                     "4d[5] Version history (baseline): pressing Apply gives 0.6 EV (got \(model.settings.exposure))")

            assert4d(model.applyEditSnapshot(olderSnap), "4d[5] Version history: apply older (-0.3 EV) snapshot succeeds")
            assert4d(!model.isDarkroomProposalApplied(p5),
                     "4d[5] Version history (older != before): Apply is ON (applied=false)")
            assert4d(!model.resolveDarkroomProposal(p5).masksSkippedBecauseChanged,
                     "4d[5] Version history (older != before): warning=false")
            _ = try model.applyDarkroomProposal(p5)
            assert4d(abs(model.settings.exposure - 0.3) < 1e-4 && model.isDarkroomProposalApplied(p5),
                     "4d[5] Version history (older != before): pressing Apply on -0.3 EV gives +0.3 EV (got \(model.settings.exposure))")
        } else {
            assert4d(false, "4d[5] Version history: snapshots created")
        }

        // 6. Banner（顶部恢复横幅 restoreBeforeAgentEdit）
        resetToMaskedBaseline()
        let p6 = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d banner")
        _ = try model.applyDarkroomProposal(p6)
        assert4d(model.restoreBeforeAgentEdit(), "4d[6] Banner: restoreBeforeAgentEdit succeeds")
        assert4d(!model.isDarkroomProposalApplied(p6), "4d[6] Banner: Apply is ON (applied=false)")
        assert4d(!model.resolveDarkroomProposal(p6).masksSkippedBecauseChanged, "4d[6] Banner: warning=false")
        _ = try model.applyDarkroomProposal(p6)
        assert4d(abs(model.settings.exposure - 0.6) < 1e-4 && model.isDarkroomProposalApplied(p6),
                 "4d[6] Banner: pressing Apply gives 0.6 EV (got \(model.settings.exposure))")

        // 7. Reset all（重置全部调整，含重置前底图已有非中性 contrast=1.1 的场景）
        model.agentController.clearPreviewOverride()
        model.agentController.appliedProposalID = nil
        model.agentController.appliedProposalEdit = nil
        model.settings = Adjustments()
        model.settings.contrast = 1.1
        model.selectedFilmID = ""
        model.edited()
        _ = model.saveEdits()
        let p7 = DarkroomAssistantProposal(
            prompt: "4d reset all",
            proposedChanges: ["light.exposure": .number(0.6)],
            targetSettings: model.settings,
            targetFilmID: "",
            steps: [],
            finalScopes: scopes,
            convergenceTriggered: false,
            jumpCheck: AgentJumpCheckResult(requiresConfirmation: false, reasons: [], exposureDeltaEV: 0.6, shadowsDeltaUI: 0),
            requiresJumpConfirmation: false,
            jumpConfirmed: true,
            previewJPEGBase64: nil,
            photoPath: model.canonicalSnapshotPhotoKey(model.file!),
            baseMasks: LocalMaskStackSettings()
        )
        _ = try model.applyDarkroomProposal(p7)
        assert4d(model.isDarkroomProposalApplied(p7) && abs(model.settings.exposure - 0.6) < 1e-4,
                 "4d[7] Reset all setup: applied=true, exposure=0.6")
        if case .prepared(let preparedAll) = model.prepareReset(scope: .all) {
            assert4d(model.commitReset(preparedAll), "4d[7] Reset all: commitReset(.all) succeeds")
            _ = model.saveEdits()
            assert4d(!model.isDarkroomProposalApplied(p7),
                     "4d[7] Reset all: Apply is ON (applied=false)")
            assert4d(!model.resolveDarkroomProposal(p7).masksSkippedBecauseChanged,
                     "4d[7] Reset all: warning=false")
            _ = try model.applyDarkroomProposal(p7)
            assert4d(abs(model.settings.exposure - 0.6) < 1e-4 && model.isDarkroomProposalApplied(p7),
                     "4d[7] Reset all: pressing Apply gives 0.6 EV (got \(model.settings.exposure))")
        } else {
            assert4d(false, "4d[7] Reset all: prepareReset(.all) prepared")
        }

        // 8. 被跳过的纯蒙版提案 & HDR 拒绝的纯蒙版提案（均未实际写入，绝不可标为已应用）
        resetToMaskedBaseline()
        let fullForMaskOnly = makeMaskedProposal(exposureDelta: 0.6, prompt: "4d skipped masks-only")
        var p8Skipped = fullForMaskOnly
        p8Skipped.id = UUID()
        p8Skipped.proposedChanges = fullForMaskOnly.proposedChanges.filter { $0.key == "local.masks" }
        var editedMasks = baseMasks
        editedMasks.layers[0].adjustments.exposureEv = 0.8
        model.settings.localMaskSettings = editedMasks
        model.edited()
        _ = model.saveEdits()
        let skippedResult = try model.applyDarkroomProposal(p8Skipped)
        assert4d(skippedResult == nil && !model.isDarkroomProposalApplied(p8Skipped),
                 "4d[8a] Skipped masks-only: Apply stays ON (applied=false)")
        assert4d(model.resolveDarkroomProposal(p8Skipped).masksSkippedBecauseChanged,
                 "4d[8a] Skipped masks-only: stale-mask warning stays ON (warning=true)")
        assert4d(abs(model.settings.exposure - 0.0) < 1e-4 && model.settings.localMaskSettings == editedMasks,
                 "4d[8a] Skipped masks-only: exposure=0.0 and user masks untouched")

        // 8b. HDR 拒绝的纯蒙版提案
        model.agentController.clearPreviewOverride()
        model.agentController.appliedProposalID = nil
        model.agentController.appliedProposalEdit = nil
        var hdrState = Adjustments()
        hdrState.hdr = HDRSettings()
        model.settings = hdrState
        model.selectedFilmID = ""
        model.edited()
        _ = model.saveEdits()
        let p8Hdr = DarkroomAssistantProposal(
            prompt: "4d hdr refused masks-only",
            proposedChanges: [
                "local.masks": JSONValue.from(foundation: [["id": "hdr-sky", "kind": "linear", "adjustments": ["light.exposure": -1.0]]])!,
            ],
            targetSettings: model.settings,
            targetFilmID: "",
            steps: [],
            finalScopes: scopes,
            convergenceTriggered: false,
            jumpCheck: AgentJumpCheckResult(requiresConfirmation: false, reasons: [], exposureDeltaEV: 0, shadowsDeltaUI: 0),
            requiresJumpConfirmation: false,
            jumpConfirmed: true,
            previewJPEGBase64: nil,
            photoPath: model.canonicalSnapshotPhotoKey(model.file!),
            baseMasks: model.settings.localMaskSettings
        )
        _ = try model.applyDarkroomProposal(p8Hdr)
        assert4d(!model.isDarkroomProposalApplied(p8Hdr),
                 "4d[8b] HDR-refused masks-only: Apply stays ON (applied=false)")
        assert4d(!model.resolveDarkroomProposal(p8Hdr).masksSkippedBecauseChanged,
                 "4d[8b] HDR-refused masks-only: warning=false")
        assert4d(abs((model.settings.hdr?.exposure ?? 0.0) - 0.0) < 1e-4 && model.settings.localMaskSettings.layers.isEmpty,
                 "4d[8b] HDR-refused masks-only: HDR exposure=0.0 and no masks written")
        assert4d(model.agentController.statusMessage == L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。"),
                 "4d[8b] HDR-refused masks-only: the window says why instead of 'applied'")

        // 9. 仅设置胶片的提案（含 Apply、动滑块再撤滑块、Undo、Redo、快照恢复、Reset film / Reset all）
        assert4d(!model.films.isEmpty, "4d[9] Film-only setup: built-in films available")
        if let filmA = model.films.first {
            let filmB = model.films.dropFirst().first
            model.agentController.clearPreviewOverride()
            model.agentController.appliedProposalID = nil
            model.agentController.appliedProposalEdit = nil
            model.settings = Adjustments()
            model.selectedFilmID = ""
            model.edited()
            _ = model.saveEdits()
            let filmBaselineSnap = model.createEditSnapshot(name: "4d-film-neutral")
            var otherFilmSnap: EditSnapshotEntry? = nil
            if let filmB {
                model.selectedFilmID = filmB.id
                model.edited()
                _ = model.saveEdits()
                otherFilmSnap = model.createEditSnapshot(name: "4d-film-other")
                model.selectedFilmID = ""
                model.edited()
                _ = model.saveEdits()
            }

            let p9 = DarkroomAssistantProposal(
                prompt: "4d film only",
                proposedChanges: ["looks.reference": .object(["kind": .string("managed"), "id": .string(filmA.id)])],
                targetSettings: model.settings,
                targetFilmID: filmA.id,
                steps: [],
                finalScopes: scopes,
                convergenceTriggered: false,
                jumpCheck: AgentJumpCheckResult(requiresConfirmation: false, reasons: [], exposureDeltaEV: 0, shadowsDeltaUI: 0),
                requiresJumpConfirmation: false,
                jumpConfirmed: true,
                previewJPEGBase64: nil,
                photoPath: model.canonicalSnapshotPhotoKey(model.file!),
                baseMasks: LocalMaskStackSettings()
            )
            _ = try model.applyDarkroomProposal(p9)
            assert4d(model.isDarkroomProposalApplied(p9)
                     && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                     && model.selectedFilmID == filmA.id && abs(model.settings.exposure) < 1e-4,
                     "4d[9] Film-only Apply: applied=true, warning=false, film=\(filmA.id), exposure=0.0")

            // 动另一个滑块再撤销该滑块：胶片提案仍为已应用。
            model.settings.contrast = 1.2
            model.edited()
            _ = model.saveEdits()
            model.undoAdjustment()
            assert4d(model.isDarkroomProposalApplied(p9)
                     && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                     && model.selectedFilmID == filmA.id,
                     "4d[9] Film-only undo later slider: applied=true, warning=false, film intact")

            // Undo 胶片提案 -> Redo 胶片提案
            model.undoAdjustment()
            assert4d(!model.isDarkroomProposalApplied(p9)
                     && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                     && model.selectedFilmID.isEmpty,
                     "4d[9] Film-only Undo: applied=false, warning=false, film cleared")
            model.redoAdjustment()
            assert4d(model.isDarkroomProposalApplied(p9)
                     && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                     && model.selectedFilmID == filmA.id,
                     "4d[9] Film-only Redo: applied=true, warning=false, film restored")

            // 快照恢复到无胶片或另一款胶片：Apply 重新 ON，再按一次 Apply 恢复 filmA。
            if let snap = otherFilmSnap ?? filmBaselineSnap {
                assert4d(model.applyEditSnapshot(snap), "4d[9] Film-only snapshot restore succeeds")
                assert4d(!model.isDarkroomProposalApplied(p9)
                         && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                         && model.selectedFilmID != filmA.id,
                         "4d[9] Film-only snapshot: applied=false, warning=false, film changed away from \(filmA.id)")
                _ = try model.applyDarkroomProposal(p9)
                assert4d(model.isDarkroomProposalApplied(p9)
                         && model.selectedFilmID == filmA.id && abs(model.settings.exposure) < 1e-4,
                         "4d[9] Film-only snapshot: pressing Apply restores \(filmA.id)")
            }

            // Reset film / Reset all：Apply 重新 ON，再按一次 Apply 恢复 filmA。
            if case .prepared(let prepFilm) = model.prepareReset(scope: .tool(.film)) {
                assert4d(model.commitReset(prepFilm), "4d[9] Film-only commitReset(.tool(.film)) succeeds")
                _ = model.saveEdits()
                assert4d(!model.isDarkroomProposalApplied(p9)
                         && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                         && model.selectedFilmID.isEmpty,
                         "4d[9] Film-only reset film: applied=false, warning=false, film cleared")
                _ = try model.applyDarkroomProposal(p9)
                assert4d(model.isDarkroomProposalApplied(p9) && model.selectedFilmID == filmA.id,
                         "4d[9] Film-only reset film: pressing Apply restores \(filmA.id)")
            }
            if case .prepared(let prepAll) = model.prepareReset(scope: .all) {
                assert4d(model.commitReset(prepAll), "4d[9] Film-only commitReset(.all) succeeds")
                _ = model.saveEdits()
                assert4d(!model.isDarkroomProposalApplied(p9)
                         && !model.resolveDarkroomProposal(p9).masksSkippedBecauseChanged
                         && model.selectedFilmID.isEmpty,
                         "4d[9] Film-only reset all: applied=false, warning=false, film cleared")
                _ = try model.applyDarkroomProposal(p9)
                assert4d(model.isDarkroomProposalApplied(p9) && model.selectedFilmID == filmA.id,
                         "4d[9] Film-only reset all: pressing Apply restores \(filmA.id)")
            }
        }

        // 10. Point 5: 确认大幅度调整后，卡片副本 (jumpConfirmed=true) 与预览副本 (jumpConfirmed=false) 不互踢缓存
        resetToMaskedBaseline()
        var p10 = makeMaskedProposal(exposureDelta: 2.4, prompt: "4d confirm jump cache")
        p10.requiresJumpConfirmation = true
        p10.jumpConfirmed = false
        model.toggleAssistantZeroWritePreview(p10, enabled: true)
        var p10Confirmed = p10
        p10Confirmed.jumpConfirmed = true
        model.resetDarkroomProposalMetricsForTesting()
        for step in 1...5 {
            let old = model.settings
            model.settings.contrast = 1.0 + Double(step) * 0.05
            model.renewEditRevision(from: old)
            _ = model.activeAgentPreviewSettings
            _ = model.resolveDarkroomProposal(p10Confirmed)
            _ = model.activeAgentPreviewFilmID
            _ = model.resolveDarkroomProposal(p10)
        }
        assert4d(model.darkroomProposalResolutionCountForTesting == 5 && model.darkroomProposalMaskDecodeCountForTesting == 0,
                 "4d[10] Point 5: alternating confirmed/unconfirmed proposal copies resolves once per slider step (res=\(model.darkroomProposalResolutionCountForTesting), masks=\(model.darkroomProposalMaskDecodeCountForTesting))")

        check(failures.isEmpty, "4d applied proposal & preview consistency suite (\(failures.count) failures)")
    }

    static func testImageMaskRefusalsAreLocalizedInUiAndEnglishInProtocol() throws {
        let raster = LocalMaskRaster(
            width: 8, height: 4,
            data: "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            source: "test/0"
        )!
        let stored = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "subject", name: "Subject",
                components: [LocalMaskComponent(id: "person", payload: .raster(raster))],
                adjustments: LocalMaskAdjustments(exposureEv: 0.5)
            )
        ])
        let listed: [[String: Any]] = [[
            "id": "subject",
            "components": [["id": "person", "kind": "raster"]],
        ]]

        // 1. Unknown image mask: refused with raster_mismatch, English detail, localized UI message.
        let unknownRaster = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": [["id": "other", "components": [["id": "person", "kind": "raster"]]]]],
            stored: stored,
            isHDREditing: false
        )
        check(unknownRaster.isRefused && unknownRaster.reason == .rasterMismatch, "unknown image mask refused with raster_mismatch")
        check(!unknownRaster.detail.isEmpty, "external RPC detail stays English for unknown image mask")
        check(unknownRaster.uiRefusal == L10n.text("找不到对应的图像蒙版，已保留当前照片中的蒙版。"),
              "in-app UI error uses Shared/strings localized text for unknown image mask")

        // 2. Duplicate mask id: refused with duplicate_id, English detail, general localized UI text.
        let dup = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": listed + [["id": "subject", "kind": "radial"]]],
            stored: stored,
            isHDREditing: false
        )
        check(dup.isRefused && dup.reason == .duplicateId, "duplicate mask id refused with duplicate_id")
        check(dup.uiRefusal == L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"),
              "in-app UI error uses consolidated localized text for duplicate mask id")

        // 3. HDR: unchanged get_state roundtrip is harmless; actual edit is refused with hdr_unsupported.
        let hdrNoop = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": listed], stored: stored, isHDREditing: true)
        check(!hdrNoop.isRefused && !hdrNoop.hasChanges, "get_state roundtrip in HDR is a harmless no-op")
        let hdrChange = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": [["id": "subject", "adjustments": ["light.exposure": 0.9]]]],
            stored: stored,
            isHDREditing: true
        )
        check(hdrChange.isRefused && hdrChange.reason == .hdrUnsupported, "actual mask change in HDR refused with hdr_unsupported")
        check(hdrChange.uiRefusal == L10n.text("HDR 模式下无法编辑蒙版，已保留原有蒙版。"), "HDR refusal UI uses Shared/strings localized text")

        // 4. Multiple non-null lists and malformed list.
        let multi = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": listed, "masks": [["id": "z", "kind": "radial"]]],
            stored: stored,
            isHDREditing: false
        )
        check(multi.isRefused && multi.reason == .multipleLists, "multi-list refused with multiple_lists")
        check(multi.uiRefusal == L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"), "multi-list refusal UI uses consolidated text")

        let nullNoop = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": NSNull()], stored: stored, isHDREditing: false)
        check(!nullNoop.isRefused && !nullNoop.hasChanges, "null mask edit is an accepted no-op (Rule 5)")

        let bad = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": "none"], stored: stored, isHDREditing: false)
        check(bad.isRefused && bad.reason == .malformed, "string mask list refused with malformed")
        check(bad.uiRefusal == L10n.text("AI 助手的蒙版修改无效或超出上限，已保留原有蒙版。"), "malformed refusal UI uses consolidated text")

        // 5. Whole-photo rect [0,0,1,1] omits rect when saved with data and roundtrips cleanly when sent back.
        var wholeSettings = Adjustments()
        var wholeFilm = ""
        _ = try AgentV25ParameterMapper.applyChanges(
            ["local.masks": [[
                "id": "subject",
                "components": [[
                    "id": "dog",
                    "kind": "raster",
                    "op": "add",
                    "raster": [
                        "width": 8, "height": 4, "encoding": "zlib-r8",
                        "data": "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
                        "source": "test/1", "rect": [0, 0, 1, 1],
                    ],
                ]],
            ]]],
            to: &wholeSettings,
            filmID: &wholeFilm,
            films: [],
            mode: "diff",
            units: "ui"
        )
        let wholeSnap = AgentV25ParameterMapper.snapshotUIState(from: wholeSettings, filmID: nil, activePhotoPath: nil, windowID: "w1", isRaw: true)
        let wholeLayers = wholeSnap["state_ui"]?.objectValue?["local.masks"]?.objectValue?["layers"]?.arrayValue
        let wholeRasterObj = wholeLayers?.first?.objectValue?["components"]?.arrayValue?.first?.objectValue?["raster"]?.objectValue
        check(wholeRasterObj != nil && wholeRasterObj?["rect"] == nil, "Mac omits whole-photo rect [0,0,1,1] in stored JSON to match Core store")
        let mismatchedRect = AgentV25AdvancedMapper.resolveMaskEdit(
            in: ["local.masks": [[
                "id": "subject",
                "components": [[
                    "id": "dog",
                    "kind": "raster",
                    "raster": ["width": 8, "height": 4, "source": "test/1", "rect": [0, 0, 0.5, 0.5]],
                ]],
            ]]],
            stored: wholeSettings.localMaskSettings,
            isHDREditing: false
        )
        check(mismatchedRect.isRefused && mismatchedRect.reason == .rasterMismatch, "Mac rejects mismatched raster rect with raster_mismatch")
    }

    @MainActor
    static func testAgentMaskEditsFixtureAndEndToEnd() async throws {
        // 1. Replay all client_smoke cases from Shared/fixtures/agent-mask-edits-v1.json through the window's apply_edits.
        let fixtureURL = URL(fileURLWithPath: FileManager.default.currentDirectoryPath)
            .appendingPathComponent("Shared/fixtures/agent-mask-edits-v1.json")
        let fixtureData = try Data(contentsOf: fixtureURL)
        guard let root = try JSONSerialization.jsonObject(with: fixtureData) as? [String: Any],
              let presets = root["stored_presets"] as? [String: Any],
              let cases = root["cases"] as? [[String: Any]] else {
            check(false, "Shared/fixtures/agent-mask-edits-v1.json failed to parse")
            return
        }
        let scratch = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-agent-mask-table-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: scratch) }
        let photo = scratch.appendingPathComponent("scene.png")
        try makeRichFixturePNG(at: photo)
        let model = EditorModel(
            lookDirectory: scratch.appendingPathComponent("Looks"),
            editDirectory: scratch.appendingPathComponent("Edits"),
            batchDirectory: scratch.appendingPathComponent("Batch"),
            presetDirectory: scratch.appendingPathComponent("Presets")
        )
        model.open(photo)
        let opened = await waitUntil(20.0) { !model.busy && model.result != nil }
        check(opened, "mask table photo opens")
        model.agentController.settingsStore.ipcTakeoverEnabled = true
        model.agentController.autoTakeoverDecisionForTesting = true
        let blank = model.settings

        var smokeCount = 0
        for tc in cases where (tc["client_smoke"] as? Bool) == true {
            guard let id = tc["id"] as? String,
                  let presetKey = tc["stored"] as? String,
                  let storedObj = presets[presetKey],
                  let expectedReason = tc["expected_reason"] as? String else { continue }
            smokeCount += 1
            let storedStack = try JSONDecoder().decode(LocalMaskStackSettings.self, from: JSONSerialization.data(withJSONObject: storedObj))
            model.settings = blank
            model.settings.localMaskSettings = storedStack
            model.edited()
            _ = model.saveEdits()
            _ = try await model.handleAgentRpc(method: "get_state", params: [:])
            let reply = try await model.handleAgentRpc(method: "apply_edits", params: [
                "session_id": "mask-table",
                "changes": ["local.masks": tc["edit"] ?? NSNull(), "light.contrast": 5.0],
                "provenance": ["source_kind": "agent_mcp", "source_note": "Mask table"],
            ])
            let maskEdit = reply["mask_edit"] as? [String: Any]
            check(maskEdit?["reason"] as? String == expectedReason, "Mac fixture \(id): reason \(expectedReason) (got \(maskEdit ?? [:]))")
            // Non-mask edits always apply regardless of mask acceptance/refusal (Rule 6).
            check(abs(model.settings.contrast - 1.05) < 1e-4, "Mac fixture \(id): non-mask edit applied")
            let refused = expectedReason != "ok"
            check(maskEdit?["status"] as? String == (refused ? "refused" : "applied")
                    && reply["clamped_fields"] as? [String] == (refused ? ["local.masks"] : []),
                  "Mac fixture \(id): reply says whether the masks were applied")
            if let counts = tc["expected_counts"] as? [String: Int] {
                check(counts.allSatisfy { maskEdit?[$0.key] as? Int == $0.value }, "Mac fixture \(id): counts \(counts) (got \(maskEdit ?? [:]))")
            }
            let expectedObj = refused || (tc["expected_unchanged"] as? Bool) == true ? storedObj : tc["expected_masks"]!
            let expectedStack = try JSONDecoder().decode(LocalMaskStackSettings.self, from: JSONSerialization.data(withJSONObject: expectedObj))
            check(model.settings.localMaskSettings == expectedStack, "Mac fixture \(id): resulting masks match canonical expectation")
        }
        model.agentController.stopActiveTakeover()
        check(smokeCount >= 10, "Mac replayed at least 10 client_smoke fixture cases (ran \(smokeCount))")

        // 2. Proposal card localized non-zero summary (singular & plural).
        let baseLayerA = LocalMaskLayer(id: "a", name: "A", components: [LocalMaskComponent(id: "a-c1", payload: .linear(.init()))], adjustments: .init())
        let baseLayerB = LocalMaskLayer(id: "b", name: "B", components: [LocalMaskComponent(id: "b-c1", payload: .radial(.init()))], adjustments: .init())
        var changedA = baseLayerA
        changedA.adjustments.exposureEv = 0.5
        let newC = LocalMaskLayer(id: "c", name: "C", components: [LocalMaskComponent(id: "c-c1", payload: .linear(.init()))], adjustments: .init())
        let newD = LocalMaskLayer(id: "d", name: "D", components: [LocalMaskComponent(id: "d-c1", payload: .radial(.init()))], adjustments: .init())
        let summary1 = AgentV25AdvancedMapper.summarizeMaskChanges(
            from: LocalMaskStackSettings(layers: [baseLayerA, baseLayerB]),
            to: LocalMaskStackSettings(layers: [changedA, newC, newD])
        )
        check(summary1.contains(L10n.format("新增 %@ 个蒙版", "2")), "proposal summary includes plural added count")
        check(summary1.contains(L10n.text("修改 1 个蒙版")), "proposal summary includes singular changed count")
        check(summary1.contains(L10n.text("删除 1 个蒙版")), "proposal summary includes singular removed count")
        let summaryOnlyAdded = AgentV25AdvancedMapper.summarizeMaskChanges(
            from: LocalMaskStackSettings(layers: [baseLayerA]),
            to: LocalMaskStackSettings(layers: [baseLayerA, newC])
        )
        check(summaryOnlyAdded == L10n.text("新增 1 个蒙版"), "proposal summary omits zero counts")
    }

    /// 助手把算好的蒙版写成差异列表，预览和应用再合并一次；两次的结果必须相同。
    static func testMaskEditListRebuildsTheSameMasks() throws {
        func raster(_ data: String, _ source: String?, _ feather: Double, _ edges: [Double]) -> LocalMaskComponentPayload {
            .raster(LocalMaskRaster(width: 8, height: 4, data: data, source: source, feather: feather, rect: LocalMaskRasterRect(edges: edges)!)!)
        }
        let first = "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==", second = "eJwLDQkPCwwIDoqNiY+LjIiOcnVxd3N0cHby9fH38/Tw9gIAqoAJ8Q=="
        let cropped = [0.1, 0.25, 0.7, 1.0], whole = [0.0, 0.0, 1.0, 1.0]
        let base = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "img", name: "Subject", components: [
                LocalMaskComponent(id: "i1", payload: raster(first, "test/0", 12, cropped)),
                LocalMaskComponent(id: "tiny", payload: .brush(LocalMaskBrush(strokes: [LocalMaskBrushStroke(radius: 0.0005, points: [.init(x: 0.2, y: 0.3)])]))),
            ], adjustments: LocalMaskAdjustments(exposureEv: 0.5, toneCurve: ToneCurveShape(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.72), .init(x: 1, y: 1)]))),
            LocalMaskLayer(id: "sky", name: "Sky", components: [LocalMaskComponent(id: "s1", payload: .linear(.init()))]),
            LocalMaskLayer(id: "twin", name: "Twin 1", components: [LocalMaskComponent(id: "t1", payload: .linear(.init()))]),
            LocalMaskLayer(id: "twin", name: "Twin 2", components: [LocalMaskComponent(id: "t1", payload: .radial(.init()))]),
        ])
        let edits: [(String, (inout LocalMaskStackSettings) -> Void)] = [
            ("slider beside a stroke of the smallest size", { $0.layers[0].adjustments.contrast = 0.2 }),
            ("sliders and curve back to zero", { $0.layers[0].adjustments = .init() }),
            ("feather off", { $0.layers[0].components[0].payload = raster(first, "test/0", 0, cropped) }),
            ("another image over the whole photo", { $0.layers[0].components[0].payload = raster(second, nil, 0, whole) }),
            ("new image layer with its data", { $0.layers.append(LocalMaskLayer(id: "own", name: "", components: [LocalMaskComponent(id: "o1", payload: raster(second, "test/9", 0, whole))])) }),
            ("name removed", { $0.layers[1].name = "" }),
            ("layer removed", { $0.layers.remove(at: 1) }),
        ]
        for (label, change) in edits {
            var target = base
            change(&target)
            let list = AgentV25AdvancedMapper.diffMaskEditList(from: base, to: target)
            let replay = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": list?.foundationObject ?? NSNull()], stored: base, isHDREditing: false)
            check(replay.stack == target, "mask edit list rebuilds the masks: \(label) (\(replay.reason.rawValue) \(replay.detail))")
            check(!AgentV25AdvancedMapper.summarizeMaskChanges(from: base, to: target).isEmpty, "summary with repeated ids: \(label)")
        }
    }

    static func testAssistantMaskEditsOnMasksWithoutIDsAndInHDR() async throws {
        let line = #"{"kind":"linear_gradient","linear":{"start":{"x":0.1,"y":0.2},"end":{"x":0.3,"y":0.9},"feather":60}}"#
        let layer = "{\"name\":\"One\",\"components\":[\(line),\(line)],\"adjustments\":{\"exposure_ev\":0.5}}"
        let stored = try JSONDecoder().decode(LocalMaskStackSettings.self, from: Data("{\"layers\":[\(layer),\(layer)]}".utf8))
        check(stored.layers.allSatisfy { $0.id.isEmpty && $0.components.allSatisfy(\.id.isEmpty) }, "fixture masks have no ids")

        // 列给代理的编号稳定且能点名，原样发回零变化。
        var settings = Adjustments()
        settings.localMaskSettings = stored
        let listed = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: false)["state_ui"]?.objectValue?["local.masks"]
        let layers = listed?.objectValue?["layers"]?.arrayValue ?? []
        check(layers.compactMap { $0.objectValue?["id"]?.stringValue } == ["mask-1", "mask-2"], "get_state lists ids for masks stored without them")
        let echo = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": layers.map(\.foundationObject)], stored: stored, isHDREditing: false)
        check(!echo.isRefused && !echo.hasChanges, "sending back masks stored without ids changes nothing")

        func run(_ settings: Adjustments, _ changes: [String: JSONValue]) async throws -> DarkroomAgentRunResult {
            let scopes = AgentScopesMetrics(
                highlightClipPct: 0, shadowClipPct: 0, oversatPct: 0, lumaMean: 0.4,
                dynamicSpread: 0.5, meanSatPct: 20, p95SatPct: 30, castHint: "balanced",
                skinAnchor: AgentSkinAnchorTelemetry(detected: false, inTargetWindow: true), histogramBins: []
            )
            let state = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: false)
            return try await DarkroomAgentOrchestrator(vlmClient: FixedVlmClient(changes: changes)).run(
                userPrompt: "x", anchors: [],
                adapter: DarkroomEnvironmentAdapter(
                    isHDREditing: { settings.isHDREditing }, currentSettings: { settings }, currentStateUI: { state },
                    currentScopes: { scopes }, renderZeroWritePreview: { _ in (scopes: scopes, jpegBase64: nil) }
                )
            )
        }
        let edit = JSONValue.from(foundation: [
            ["id": "mask-2", "adjustments": ["light.exposure": 0.2]], ["id": "sky", "kind": "linear"],
        ])!
        let proposed = try await run(settings, ["local.masks": edit]).proposedChanges["local.masks"]
        let merged = AgentV25AdvancedMapper.resolveMaskEdit(in: ["local.masks": proposed?.foundationObject ?? NSNull()], stored: stored, isHDREditing: false)
        check(merged.stack?.layers.map(\.components.count) == [2, 2, 1]
                && merged.stack?.layers.map(\.adjustments.exposureEv) == [0.5, 0.2, 0], "assistant edits masks without ids and doubles none of them")

        // HDR 照片带着 SDR 蒙版：没提蒙版的方案里不能出现蒙版。
        settings.hdr = HDRSettings()
        check(settings.isHDREditing && settings.localMasks == stored, "fixture is an HDR photo with SDR masks")
        let hdr = try await run(settings, ["light.contrast": .number(3)])
        check(hdr.proposedChanges.keys.sorted() == ["light.contrast"] && hdr.finalUIState["local.masks"] == nil,
              "HDR proposal without a mask edit has no mask part (\(hdr.proposedChanges.keys.sorted()))")
    }

    static func testRandomInterleavedAgentAndUserEditsInvariant() throws {
        struct SplitMix64 {
            var state: UInt64
            mutating func next() -> UInt64 {
                state &+= 0x9E3779B97F4A7C15
                var z = state
                z = (z ^ (z >> 30)) &* 0xBF58476D1CE4E5B9
                z = (z ^ (z >> 27)) &* 0x94D049BB133111EB
                return z ^ (z >> 31)
            }
            mutating func int(_ upper: Int) -> Int { Int(next() % UInt64(upper)) }
            mutating func signed(_ maxAbs: Double) -> Double {
                let unit = Double(next() % 2001) / 1000.0 - 1.0
                return (unit * maxAbs * 100.0).rounded() / 100.0
            }
        }

        let blobs = [
            "eJxjYGRiZmFlY+fg5OLm4eXjFxAUEhYRFROXkJSSlpGVkwcAFXAB8Q==",
            "eJwLDQkPCwwIDoqNiY+LjIiOcnVxd3N0cHby9fH38/Tw9gIAqoAJ8Q==",
        ]
        let curveA = ToneCurveShape(mode: .custom, points: [
            ToneCurvePoint(x: 0.0, y: 0.0), ToneCurvePoint(x: 0.5, y: 0.72), ToneCurvePoint(x: 1.0, y: 1.0),
        ])
        let curveB = ToneCurveShape(mode: .custom, points: [
            ToneCurvePoint(x: 0.0, y: 0.0), ToneCurvePoint(x: 0.45, y: 0.32), ToneCurvePoint(x: 1.0, y: 1.0),
        ])
        let croppedRaster = LocalMaskRaster(width: 8, height: 4, data: blobs[0], source: "test/0", rect: LocalMaskRasterRect(edges: [0.1, 0.25, 0.7, 1.0])!)!
        let wholeRaster = LocalMaskRaster(width: 8, height: 4, data: blobs[1], source: "test/1")!

        var settings = Adjustments()
        settings.exposure = 0.2
        settings.contrast = 1.15
        settings.saturation = 1.1
        settings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "subject", name: "Subject", enabled: true, inverted: false, amount: 80,
                components: [
                    LocalMaskComponent(id: "person", payload: .raster(croppedRaster)),
                    LocalMaskComponent(id: "dog", payload: .raster(wholeRaster)),
                ],
                adjustments: LocalMaskAdjustments(exposureEv: 0.5, contrast: 0.25, highlights: -0.3, shadows: 0.35, toneCurve: curveA, clarity: 0.2)
            ),
            LocalMaskLayer(
                id: "sky", name: "Sky", enabled: true, inverted: false, amount: 90,
                components: [LocalMaskComponent(id: "grad", payload: .linear(.init()))],
                adjustments: LocalMaskAdjustments(exposureEv: -0.4, contrast: 0.15, toneCurve: curveB, saturation: -0.1)
            ),
        ])
        settings.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "dust-1", radius: 0.02, target: SpotHealPoint(x: 0.4, y: 0.3))
        ])
        var geo = GeometrySettings()
        geo.cropX = 0.1; geo.cropY = 0.1; geo.cropWidth = 0.8; geo.cropHeight = 0.8
        geo.straightenDegrees = 3.0; geo.quarterTurns = 1
        settings.geometrySettings = geo
        settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: true, mode: .manual, profileID: "test-lens", vignetting: true, defringePurpleAmount: 2.0)

        var filmID = ""
        var rng = SplitMix64(state: 0x5241574C41423432)
        let modes = ["diff", "absolute", "replace"]

        func listedLayers(from s: Adjustments) -> [[String: Any]] {
            let snap = AgentV25ParameterMapper.snapshotUIState(from: s, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
            let obj = snap["state_ui"]?.objectValue?["local.masks"]?.foundationObject as? [String: Any]
            return (obj?["layers"] as? [[String: Any]]) ?? []
        }

        // Phase 1 (120 步，无图像蒙版)：覆盖画笔 + 线性渐变栈，检验 non-raster 路径下的简写、省略 components 与旁路追加不退化画笔。
        var nonRaster = Adjustments()
        nonRaster.exposure = 0.1
        nonRaster.contrast = 1.1
        nonRaster.saturation = 1.05
        let brushComp = LocalMaskComponent(id: "stroke-1", op: .add, payload: .brush(LocalMaskBrush(strokes: [
            LocalMaskBrushStroke(radius: 0.06, points: [LocalMaskPoint(x: 0.25, y: 0.35), LocalMaskPoint(x: 0.45, y: 0.55)])
        ])))
        nonRaster.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "face", name: "Face", enabled: true, inverted: false, amount: 85,
                components: [brushComp],
                adjustments: LocalMaskAdjustments(exposureEv: 0.3, contrast: 0.2, highlights: -0.25, shadows: 0.35, toneCurve: curveA)
            ),
            LocalMaskLayer(
                id: "sky", name: "Sky", enabled: true, inverted: false, amount: 90,
                components: [LocalMaskComponent(id: "grad", payload: .linear(.init()))],
                adjustments: LocalMaskAdjustments(exposureEv: -0.3, contrast: 0.1, toneCurve: curveB)
            ),
        ])
        nonRaster.spotHealSettings = settings.spotHealSettings
        nonRaster.geometrySettings = settings.geometrySettings
        for step in 0..<120 {
            if step % 4 == 0 {
                var masks = nonRaster.localMaskSettings
                let idx = rng.int(masks.layers.count)
                if rng.int(2) == 0 {
                    masks.layers[idx].adjustments.shadows = rng.signed(0.6)
                } else {
                    masks.layers[idx].inverted.toggle()
                }
                nonRaster.localMaskSettings = masks
            }
            let before = nonRaster
            let mode = modes[rng.int(modes.count)]
            let action = rng.int(5)
            switch action {
            case 0:
                let expVal = rng.signed(0.8)
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["light.exposure": expVal], to: &nonRaster, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(nonRaster.localMaskSettings == before.localMaskSettings, "nonRaster[\(step)] global \(mode) keeps brush/linear masks")
                check(nonRaster.spotHealSettings == before.spotHealSettings && nonRaster.geometrySettings == before.geometrySettings,
                      "nonRaster[\(step)] global \(mode) keeps heal & geometry")
            case 1:
                // 简写改已有图层的一个滑块（含 light.exposure / shadows: 百分制 / temperature），允许省略 components 与 name。
                var layers = listedLayers(from: before)
                let targetIdx = rng.int(layers.count)
                let keyKind = rng.int(3)
                var expectedMasks = before.localMaskSettings
                if keyKind == 0 {
                    let v = rng.signed(1.5)
                    layers[targetIdx]["adjustments"] = ["light.exposure": v]
                    expectedMasks.layers[targetIdx].adjustments.exposureEv = v
                } else if keyKind == 1 {
                    let pct = Double(rng.int(61) + 20) * (rng.int(2) == 0 ? 1.0 : -1.0)
                    layers[targetIdx]["adjustments"] = ["light.shadows": pct]
                    expectedMasks.layers[targetIdx].adjustments.shadows = pct / 100.0
                } else {
                    let temp = Double(rng.int(81) - 40)
                    layers[targetIdx]["adjustments"] = ["temperature": temp]
                    layers[targetIdx]["enabled"] = nil
                    layers[targetIdx]["inverted"] = nil
                    layers[targetIdx]["amount"] = nil
                    expectedMasks.layers[targetIdx].adjustments.temperature = temp
                }
                if rng.int(2) == 0 { layers[targetIdx]["components"] = nil }
                if rng.int(2) == 0 { layers[targetIdx]["name"] = nil }
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": [layers[targetIdx]]], to: &nonRaster, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(nonRaster.localMaskSettings == expectedMasks, "nonRaster[\(step)] shorthand \(mode) preserves brush strokes & unnamed fields")
            case 2:
                // 在未动的画笔层旁追加一个线性层，再用显式 remove:true 移除，验证画笔层始终零退化。
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": [["kind": "linear", "adjustments": ["light.exposure": -0.5]]]],
                    to: &nonRaster, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(Array(nonRaster.localMaskSettings.layers.prefix(before.localMaskSettings.layers.count)) == before.localMaskSettings.layers,
                      "nonRaster[\(step)] appending shorthand layer next to brush preserves brush layer verbatim")
                let addedID = nonRaster.localMaskSettings.layers.last!.id
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": [["id": addedID, "remove": true]]],
                    to: &nonRaster, filmID: &filmID, films: [], mode: "diff", units: "ui"
                )
                check(nonRaster.localMaskSettings == before.localMaskSettings, "nonRaster[\(step)] removing appended layer restores exact stack")
            case 3:
                // 规则 7：原样发回 get_state 零变化（顺序与内容完全不变）。
                let layers = listedLayers(from: before)
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": layers], to: &nonRaster, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(nonRaster.localMaskSettings == before.localMaskSettings, "nonRaster[\(step)] echo get_state preserves brush & linear layers")
            default:
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["geometry.straighten_degrees": rng.signed(8.0)], to: &nonRaster, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(nonRaster.localMaskSettings == before.localMaskSettings, "nonRaster[\(step)] geometry keeps brush masks")
            }
        }

        // Phase 2 (240 步，含图像蒙版)：覆盖含栅格蒙版栈。
        for step in 0..<240 {
            // 每 4 步穿插一次用户手动编辑，模拟用户与代理交替操作。
            if step % 4 == 0 {
                var masks = settings.localMaskSettings
                let op = rng.int(4)
                if op == 0, !masks.layers.isEmpty {
                    let idx = rng.int(masks.layers.count)
                    masks.layers[idx].adjustments.shadows = rng.signed(0.6)
                } else if op == 1, !masks.layers.isEmpty {
                    let idx = rng.int(masks.layers.count)
                    masks.layers[idx].inverted.toggle()
                } else if op == 2, !masks.layers.isEmpty {
                    let idx = rng.int(masks.layers.count)
                    let midY = 0.25 + Double(rng.int(50)) / 100.0
                    masks.layers[idx].adjustments.toneCurve = ToneCurveShape(mode: .custom, points: [
                        ToneCurvePoint(x: 0.0, y: 0.0), ToneCurvePoint(x: 0.5, y: midY), ToneCurvePoint(x: 1.0, y: 1.0),
                    ])
                } else {
                    settings.exposure = max(-2.0, min(2.0, rng.signed(1.5)))
                }
                settings.localMaskSettings = masks
            }

            let before = settings
            let mode = modes[rng.int(modes.count)]
            let action = rng.int(6)

            switch action {
            case 0:
                // 不带蒙版列表的全局编辑（含 replace）：无需蒙版确认，不得改动蒙版、污点修复、几何、镜头校正；非 replace 不得改动未点名滑块。
                let expVal = rng.signed(0.8)
                let jumpCheck = AgentV25ParameterMapper.checkLargeJump(
                    changes: ["light.exposure": .number(expVal)],
                    mode: mode,
                    currentSettings: before
                )
                check(!jumpCheck.reasons.contains("mask_stack_replace"), "random[\(step)] global \(mode) never asks mask_stack_replace")
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["light.exposure": expVal],
                    to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(settings.localMaskSettings == before.localMaskSettings, "random[\(step)] global \(mode) preserves masks")
                check(settings.spotHealSettings == before.spotHealSettings, "random[\(step)] global \(mode) preserves spot heal")
                check(settings.geometrySettings == before.geometrySettings, "random[\(step)] global \(mode) preserves geometry")
                check(settings.lensCorrection == before.lensCorrection, "random[\(step)] global \(mode) preserves lens")
                if mode != "replace" {
                    check(abs(settings.contrast - before.contrast) < 1e-6, "random[\(step)] global \(mode) leaves unnamed contrast")
                    check(abs(settings.saturation - before.saturation) < 1e-6, "random[\(step)] global \(mode) leaves unnamed saturation")
                }

            case 1:
                // 简写 adjustments 只点名一个滑块（命中已有唯一图层 id）：其余滑块、曲线、元数据和栅格数据全保留。
                var layers = listedLayers(from: before)
                let targetIdx = rng.int(layers.count)
                let newExp = rng.signed(1.5)
                layers[targetIdx]["adjustments"] = ["light.exposure": newExp]
                if rng.int(2) == 0 { layers[targetIdx]["name"] = nil }
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": layers],
                    to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                var expectedMasks = before.localMaskSettings
                expectedMasks.layers[targetIdx].adjustments.exposureEv = newExp
                check(settings.localMaskSettings == expectedMasks, "random[\(step)] shorthand \(mode) changes only named mask exposure")
                check(settings.spotHealSettings == before.spotHealSettings && settings.geometrySettings == before.geometrySettings,
                      "random[\(step)] shorthand \(mode) preserves heal & geometry")

            case 2:
                // 局部修改羽化、不透明度或原样回传 get_state，不丢失任何栅格或未点名属性。
                var layers = listedLayers(from: before)
                let sub = rng.int(3)
                var expectedMasks = before.localMaskSettings
                let subjectIdx = expectedMasks.layers.firstIndex(where: { $0.id == "subject" })!
                if sub == 0 {
                    let feather = Double(rng.int(40))
                    var comps = layers[subjectIdx]["components"] as! [[String: Any]]
                    var r = comps[0]["raster"] as! [String: Any]
                    r["feather"] = feather
                    comps[0]["raster"] = r
                    layers[subjectIdx]["components"] = comps
                    if case .raster(let rm) = expectedMasks.layers[subjectIdx].components[0].payload {
                        expectedMasks.layers[subjectIdx].components[0].payload = .raster(rm.feathered(feather))
                    }
                } else if sub == 1 {
                    let opacity = Double(20 + rng.int(80))
                    var comps = layers[subjectIdx]["components"] as! [[String: Any]]
                    comps[1]["opacity"] = opacity
                    layers[subjectIdx]["components"] = comps
                    expectedMasks.layers[subjectIdx].components[1].opacity = opacity
                }
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["local.masks": layers],
                    to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(settings.localMaskSettings == expectedMasks, "random[\(step)] long-form \(mode) preserves every unnamed field and raster")

            case 3:
                // 规则 6：被拒绝的蒙版修改保留全部蒙版，其余非蒙版字段照常应用。
                var layers = listedLayers(from: before)
                let badKind = rng.int(4)
                if badKind == 0 {
                    let subjectIdx = before.localMaskSettings.layers.firstIndex(where: { $0.id == "subject" })!
                    layers[subjectIdx]["id"] = "ghost-layer"
                    let clamped = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": layers, "light.exposure": 0.4],
                        to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                    )
                    check(clamped.contains("local.masks") && settings.localMaskSettings == before.localMaskSettings,
                          "random[\(step)] refused unknown raster mask keeps stored masks")
                } else if badKind == 1 {
                    let subjectIdx = before.localMaskSettings.layers.firstIndex(where: { $0.id == "subject" })!
                    var comps = layers[subjectIdx]["components"] as! [[String: Any]]
                    var r = comps[0]["raster"] as! [String: Any]
                    r["rect"] = [0, 0, 1, 1]
                    comps[0]["raster"] = r
                    layers[subjectIdx]["components"] = comps
                    let clamped = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": layers, "light.exposure": 0.4],
                        to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                    )
                    check(clamped.contains("local.masks") && settings.localMaskSettings == before.localMaskSettings,
                          "random[\(step)] refused [0,0,1,1] keeps stored masks")
                } else if badKind == 2 {
                    layers.append(["id": layers[0]["id"] as! String, "kind": "radial"])
                    let clamped = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": layers],
                        to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                    )
                    check(clamped.contains("local.masks") && settings.localMaskSettings == before.localMaskSettings,
                          "random[\(step)] refused duplicate id keeps stored masks")
                } else {
                    let clamped = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": layers, "masks": [["id": "z", "kind": "radial"]], "light.contrast": 5.0],
                        to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                    )
                    check(clamped.contains("local.masks") && settings.localMaskSettings == before.localMaskSettings,
                          "random[\(step)] multi-list refusal keeps masks")
                }

            case 4:
                // 仅点名一个几何字段：不得丢失裁剪、旋转或蒙版。
                let angle = rng.signed(10.0)
                _ = try AgentV25ParameterMapper.applyChanges(
                    ["geometry.straighten_degrees": angle],
                    to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                )
                check(settings.localMaskSettings == before.localMaskSettings, "random[\(step)] geometry \(mode) keeps masks")
                check(abs(settings.geometrySettings.cropX - before.geometrySettings.cropX) < 1e-6
                        && settings.geometrySettings.quarterTurns == before.geometrySettings.quarterTurns,
                      "random[\(step)] geometry \(mode) keeps unnamed crop and turns")
                check(settings.spotHealSettings == before.spotHealSettings, "random[\(step)] geometry \(mode) keeps spot heal")

            default:
                // 在已有图像蒙版旁只发 1 个无 id 新图层（规则 1+4），再用显式 remove:true 移除（规则 5）。
                if before.localMaskSettings.layers.count < LocalMaskLimits.maxLayers {
                    _ = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": [["kind": "radial", "adjustments": ["light.exposure": 0.2]]]],
                        to: &settings, filmID: &filmID, films: [], mode: mode, units: "ui"
                    )
                    check(Array(settings.localMaskSettings.layers.prefix(before.localMaskSettings.layers.count)) == before.localMaskSettings.layers,
                          "random[\(step)] appending unnamed layer keeps all existing layers byte-identical")
                    let addedID = settings.localMaskSettings.layers.last!.id
                    check(!addedID.isEmpty, "random[\(step)] appended layer gets free id")
                    _ = try AgentV25ParameterMapper.applyChanges(
                        ["local.masks": [["id": addedID, "remove": true]]],
                        to: &settings, filmID: &filmID, films: [], mode: "diff", units: "ui"
                    )
                    check(settings.localMaskSettings == before.localMaskSettings, "random[\(step)] removing appended layer restores exact masks")
                }
            }
        }
    }

    static func testGeometryV25MapperAndCropDiffDisambiguation() throws {
        var settings = Adjustments()
        var filmID = ""

        // Diff mode: LLM passes target width=72% alongside negative height=-10% and straighten/perspective.
        _ = try AgentV25ParameterMapper.applyChanges(
            [
                "geometry.straighten_degrees": 24.5,
                "geometry.perspective.horizontal": 15.0,
                "geometry.perspective.vertical": -25.0,
                "geometry.crop.x": 28.0,
                "geometry.crop.y": 5.0,
                "geometry.crop.width": 72.0,
                "geometry.crop.height": -10.0,
                "geometry.flip_horizontal": true,
            ],
            to: &settings,
            filmID: &filmID,
            films: [],
            mode: "diff",
            units: "ui"
        )
        check(settings.geometrySettings.isValid, "geometrySettings valid after diff crop+straighten+perspective")
        check(abs(settings.geometrySettings.straightenDegrees - 24.5) < 1e-4, "straightenDegrees applied")
        check(abs(settings.geometrySettings.perspectiveHorizontal - 0.15) < 1e-4, "perspectiveHorizontal scaled /100")
        check(abs(settings.geometrySettings.perspectiveVertical - (-0.25)) < 1e-4, "perspectiveVertical scaled /100")
        check(abs(settings.geometrySettings.cropX - 0.28) < 1e-4, "cropX scaled /100")
        check(abs(settings.geometrySettings.cropY - 0.05) < 1e-4, "cropY scaled /100")
        check(abs(settings.geometrySettings.cropWidth - 0.72) < 1e-4, "cropWidth target disambiguated in diff mode")
        check(abs(settings.geometrySettings.cropHeight - 0.90) < 1e-4, "cropHeight negative delta applied in diff mode")
        check(settings.geometrySettings.flipHorizontal, "flipHorizontal applied")

        let snap = AgentV25ParameterMapper.snapshotUIState(from: settings, filmID: nil, activePhotoPath: nil, windowID: "w1", isRaw: true)["state_ui"]?.objectValue ?? [:]
        check(abs((snap["geometry.straighten_degrees"]?.numberValue ?? 0) - 24.5) < 1e-3, "snapshot exposes geometry.straighten_degrees")
        check(abs((snap["geometry.crop.width"]?.numberValue ?? 0) - 72.0) < 1e-3, "snapshot exposes geometry.crop.width in %")
        check(abs((snap["geometry.perspective.vertical"]?.numberValue ?? 0) - (-25.0)) < 1e-3, "snapshot exposes geometry.perspective.vertical in UI units")

        // Reset crop back to full frame in absolute mode (must not be clamped by stale cropX=0.28).
        _ = try AgentV25ParameterMapper.applyChanges(
            ["geometry.crop.x": 0.0, "geometry.crop.y": 0.0, "geometry.crop.width": 100.0, "geometry.crop.height": 100.0],
            to: &settings,
            filmID: &filmID,
            films: [],
            mode: "absolute",
            units: "ui"
        )
        check(settings.geometrySettings.isValid && abs(settings.geometrySettings.cropX) < 1e-6 && abs(settings.geometrySettings.cropWidth - 1.0) < 1e-6,
              "absolute full-frame crop reset ignores stale cropX")

        // Protocol units round-trip.
        _ = try AgentV25ParameterMapper.applyChanges(
            ["geometry.crop.x": 0.10, "geometry.crop.width": 0.85, "geometry.perspective.vertical": -0.30],
            to: &settings,
            filmID: &filmID,
            films: [],
            mode: "absolute",
            units: "protocol"
        )
        check(settings.geometrySettings.isValid && abs(settings.geometrySettings.cropX - 0.10) < 1e-4 && abs(settings.geometrySettings.cropWidth - 0.85) < 1e-4 && abs(settings.geometrySettings.perspectiveVertical - (-0.30)) < 1e-4,
              "protocol units geometry applied cleanly")

        let prompt = DarkroomSkillGuide.buildSystemPrompt(requestedProfile: .auto, intent: "level horizon and crop clutter")
        check(prompt.contains("geometry.straighten_degrees") && prompt.contains("POSITIVE +deg rotates CLOCKWISE"),
              "DarkroomSkillGuide includes composition/geometry rules")

        // Large positive Kelvin warming (> +2000K) must not be double-disambiguated when applying already-sanitized netDiff.
        var wbSettings = Adjustments()
        wbSettings.temperature = 5332.0
        wbSettings.whiteBalanceMode = .custom
        let firstPass = AgentV25ParameterMapper.sanitizeAndClampChangesWithReport(
            ["color.white_balance.temperature_kelvin": 9750.0],
            mode: "diff",
            currentUIState: ["color.white_balance.temperature_kelvin": .number(5332.0)],
            isHDREditing: false
        )
        check(abs((firstPass.sanitizedChanges["color.white_balance.temperature_kelvin"]?.numberValue ?? 0) - 4418.0) < 1e-4,
              "first pass converts 9750K target to +4418K delta")
        var wbFilm = ""
        _ = try AgentV25ParameterMapper.applyChanges(
            firstPass.sanitizedChanges.mapValues(\.foundationObject),
            to: &wbSettings,
            filmID: &wbFilm,
            films: [],
            mode: "diff",
            units: "ui",
            disambiguateDiffTargets: false
        )
        check(abs(wbSettings.temperature - 9750.0) < 1e-3,
              "applying sanitized +4418K delta with disambiguateDiffTargets=false warms 5332K -> 9750K (not 4418K)")
    }

    private static func makeLargeGridFixturePNG(at url: URL, width: Int = 2400, height: Int = 1600) throws {
        var pixels = [UInt8](repeating: 255, count: width * height * 4)
        for y in 0..<height {
            for x in 0..<width {
                let off = (y * width + x) * 4
                let cellX = (x / 128) & 1
                let cellY = (y / 128) & 1
                let bright: UInt8 = (cellX ^ cellY) == 0 ? 196 : 84
                pixels[off] = UInt8((x * 255) / max(1, width - 1))
                pixels[off + 1] = UInt8((y * 255) / max(1, height - 1))
                pixels[off + 2] = bright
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

    @MainActor
    static func testAgentDetailTileInvalidationPreviewOverrideAndCanvasGuard() async throws {
        let scratch = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-mac-agent-tiles-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: scratch) }

        let photo = scratch.appendingPathComponent("grid-2400x1600.png")
        try makeLargeGridFixturePNG(at: photo, width: 2400, height: 1600)

        let model = EditorModel(
            lookDirectory: scratch.appendingPathComponent("Looks"),
            editDirectory: scratch.appendingPathComponent("Edits"),
            batchDirectory: scratch.appendingPathComponent("Batch"),
            presetDirectory: scratch.appendingPathComponent("Presets")
        )
        model.updatePreviewLongEdge(800)
        model.open(photo)
        let openedLargeGrid = await waitUntil(20.0) { !model.busy && model.result?.nativeWidth == 2400 && model.result?.nativeHeight == 1600 }
        check(openedLargeGrid, "large grid fixture opens with 2400x1600 native dimensions")

        let rightHalfRequest = PhotoDetailRequest(
            visibleRect: CGRect(x: 0.35, y: 0.20, width: 0.45, height: 0.45),
            overscanRect: CGRect(x: 0.25, y: 0.15, width: 0.65, height: 0.65),
            zoomScale: 1.0,
            baseScale: 800.0 / 2400.0,
            maxOutputLongEdge: ViewportNative.defaultTileSize
        )
        model.fullResolution = true
        model.updateDetailRequest(rightHalfRequest)
        let initialTilesLoaded = await waitUntil(20.0) { !model.busy && !model.detailLoading && !model.detailTiles.isEmpty && model.detailTileCacheCount > 0 }
        check(initialTilesLoaded, "initial 1:1 inspection populates uncropped detail tiles")
        let initialEditRev = model.editRevision, initialPhotoRev = model.photoRevision
        check(
            model.detailTiles.allSatisfy {
                abs($0.fullNativeSize.width - 2400) <= 1 &&
                abs($0.fullNativeSize.height - 1600) <= 1 &&
                $0.renderID == initialPhotoRev
            },
            "initial detail tiles match 2400x1600 native geometry and initial photo revision"
        )

        // Scenario A: Darkroom Assistant zero-write preview override with vertical crop (~2400x1280) and active film LUT.
        var previewSettings = model.settings
        previewSettings.exposure = 0.5
        var croppedPreviewGeo = previewSettings.geometrySettings
        croppedPreviewGeo.cropHeight = 0.80
        previewSettings.setGeometrySettings(croppedPreviewGeo)
        let previewFilm = model.films.first
        let previewFilmID = previewFilm?.id ?? model.selectedFilmID
        let currentScopes = try await model.computeCurrentAgentScopes()
        let proposal = DarkroomAssistantProposal(
            prompt: "Crop and brighten",
            proposedChanges: ["light.exposure": .number(0.5), "geometry.crop.height": .number(-20.0)],
            targetSettings: previewSettings,
            targetFilmID: previewFilmID,
            steps: [],
            finalScopes: currentScopes,
            convergenceTriggered: false,
            jumpCheck: AgentJumpCheckResult(requiresConfirmation: false, reasons: [], exposureDeltaEV: 0.5, shadowsDeltaUI: 0),
            requiresJumpConfirmation: false,
            jumpConfirmed: true,
            previewJPEGBase64: nil,
            photoPath: model.canonicalSnapshotPhotoKey(model.file!)
        )
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0,
            "activating zero-write preview override immediately evicts stale detail tiles"
        )
        // Panning before the cropped base preview finishes must not render mismatched tiles.
        model.updateDetailRequest(rightHalfRequest)
        check(
            model.detailTiles.isEmpty,
            "detail tile request waits until cropped preview result matches active tileRenderID"
        )
        let previewCroppedLoaded = await waitUntil(20.0) {
            !model.busy &&
            !model.detailLoading &&
            abs((model.result?.nativeHeight ?? 0) - 1280) <= 2 &&
            !model.detailTiles.isEmpty
        }
        check(
            previewCroppedLoaded,
            "zero-write preview override renders cropped ~2400x1280 base preview and detail tiles"
        )
        let overrideRev = model.agentController.previewOverrideRevision
        let expectedPreviewNativeH = CGFloat(model.result?.nativeHeight ?? 0)
        check(
            model.detailTiles.allSatisfy {
                abs($0.fullNativeSize.width - 2400) <= 1 &&
                abs($0.fullNativeSize.height - expectedPreviewNativeH) <= 1 &&
                $0.renderID == overrideRev &&
                PhotoCanvas.detailTileMatchesFrame($0, frame: model.result!)
            },
            "zero-write preview detail tiles use preview override crop geometry and override revision"
        )
        let refEngine = try RenderEngine()
        let previewSampleTile = model.detailTiles[0]
        let expectedPreviewTile = try refEngine.renderViewportTile(
            photo,
            settings: previewSettings,
            lut: previewFilm?.url,
            normalizedRect: previewSampleTile.normalizedRect,
            maxOutputLongEdge: ViewportNative.defaultTileSize
        )
        let previewTileBytes = previewSampleTile.cgImage!.dataProvider!.data! as Data
        let expectedPreviewTileBytes = expectedPreviewTile.image.dataProvider!.data! as Data
        check(
            previewTileBytes == expectedPreviewTileBytes,
            "zero-write preview detail tile pixels match preview override settings and activeAgentPreviewFilmID LUT"
        )

        // Stopping active takeover while zero-write preview is active must clear preview, re-render baseline, and unblock tiles.
        model.agentController.beginOrContinueTakeover(sessionID: "stop-preview-sess", sourceKind: .agentAssistant, label: "Preview")
        model.agentController.stopActiveTakeover()
        check(!model.agentController.isAssistantPreviewActive, "stopActiveTakeover clears active preview override")
        let restoredAfterStop = await waitUntil(20.0) {
            !model.busy &&
            !model.detailLoading &&
            model.result?.nativeHeight == 1600 &&
            !model.detailTiles.isEmpty
        }
        check(restoredAfterStop, "stopActiveTakeover re-renders committed 2400x1600 baseline and restores detail tiles")
        check(
            model.detailTiles.allSatisfy { abs($0.fullNativeSize.height - 1600) <= 1 && $0.renderID == initialPhotoRev },
            "restored uncropped tiles after stopActiveTakeover match 2400x1600 geometry"
        )

        // Toggle preview ON then OFF explicitly as well.
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        let toggledOnAgain = await waitUntil(20.0) {
            !model.busy && !model.detailLoading && abs((model.result?.nativeHeight ?? 0) - 1280) <= 2 && !model.detailTiles.isEmpty
        }
        check(toggledOnAgain, "re-enabling zero-write preview renders cropped detail tiles")
        model.toggleAssistantZeroWritePreview(proposal, enabled: false)
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0,
            "disabling zero-write preview override immediately evicts preview detail tiles"
        )
        let restoredUncroppedLoaded = await waitUntil(20.0) {
            !model.busy &&
            !model.detailLoading &&
            model.result?.nativeHeight == 1600 &&
            !model.detailTiles.isEmpty
        }
        check(restoredUncroppedLoaded, "disabling zero-write preview restores uncropped 2400x1600 detail tiles")
        check(
            model.detailTiles.allSatisfy { abs($0.fullNativeSize.height - 1600) <= 1 && $0.renderID == initialPhotoRev },
            "restored uncropped tiles match 2400x1600 geometry"
        )

        // Scenario B: applyAgentMutation applies cropHeight=0.86 (~2400x1376) while uncropped tiles are cached.
        let agentApplied = try model.applyAgentMutation(
            sessionID: "tile-repro-session",
            changes: ["light.exposure": 0.4, "geometry.crop.height": 86.0],
            mode: "absolute",
            units: "ui",
            confirmLargeJump: false,
            sourceKind: .agentMCP,
            sourceNote: "Crop to 86% height",
            knownMasks: nil
        )
        model.agentController.showRecentEditBanner(
            baselineSnapshot: agentApplied.baselineSnapshot!,
            photoPath: agentApplied.baselineSnapshot!.photoKey,
            sourceKind: .agentMCP,
            summary: "Crop to 86% height"
        )
        let postAgentEditRev = model.editRevision, postAgentPhotoRev = model.photoRevision
        check(postAgentEditRev != initialEditRev, "applyAgentMutation bumps editRevision")
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0,
            "applyAgentMutation immediately clears and evicts stale detail tiles"
        )
        let postAgentLoaded = await waitUntil(20.0) {
            !model.busy &&
            !model.detailLoading &&
            model.result?.nativeWidth == 2400 &&
            abs((model.result?.nativeHeight ?? 0) - 1376) <= 2 &&
            !model.detailTiles.isEmpty
        }
        check(postAgentLoaded, "post-agent cropped preview and detail tiles finish at ~2400x1376")
        let expectedPostAgentNativeH = CGFloat(model.result?.nativeHeight ?? 0)
        let widePanRequest = PhotoDetailRequest(
            visibleRect: CGRect(x: 0.05, y: 0.10, width: 0.85, height: 0.70),
            overscanRect: CGRect(x: 0.0, y: 0.0, width: 1.0, height: 1.0),
            zoomScale: 1.0,
            baseScale: 800.0 / 2400.0,
            maxOutputLongEdge: ViewportNative.defaultTileSize
        )
        model.updateDetailRequest(widePanRequest)
        let multiTileLoaded = await waitUntil(20.0) { !model.detailLoading && model.detailTiles.count >= 4 }
        check(multiTileLoaded, "panning across tile boundaries after agent crop loads multi-tile grid")
        check(
            model.detailTiles.allSatisfy {
                abs($0.fullNativeSize.width - 2400) <= 1 &&
                abs($0.fullNativeSize.height - expectedPostAgentNativeH) <= 1 &&
                $0.renderID == postAgentPhotoRev &&
                PhotoCanvas.detailTileMatchesFrame($0, frame: model.result!)
            },
            "every detail tile across boundaries matches post-agent crop and revision"
        )

        // Scenario C: cancelAdjustmentInteraction bumps editRevision and clears stale detail tiles.
        model.setInteracting(true)
        model.settings.exposure += 0.35
        let midInteractRev = model.editRevision
        check(midInteractRev != postAgentEditRev, "interactive edit advances editRevision")
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0,
            "interactive edit clears and evicts detail tiles so stale overlays do not linger"
        )
        model.cancelAdjustmentInteraction()
        let postCancelRev = model.editRevision, postCancelPhotoRev = model.photoRevision
        check(
            postCancelRev != midInteractRev && postCancelRev != postAgentEditRev,
            "cancelAdjustmentInteraction bumps editRevision"
        )
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0,
            "cancelAdjustmentInteraction clears and evicts detail tiles"
        )
        let postCancelLoaded = await waitUntil(20.0) { !model.busy && !model.detailLoading && !model.detailTiles.isEmpty }
        check(postCancelLoaded, "cancelling interaction re-renders detail tiles for restored adjustments")
        check(
            model.detailTiles.allSatisfy { $0.renderID == postCancelPhotoRev },
            "post-cancel detail tiles carry the post-cancel photo revision"
        )

        // Scenario D: PhotoCanvas native-dimension alignment guard & comparison-pane tile gating.
        let goodTile = model.detailTiles[0]
        check(
            PhotoCanvas.detailTileMatchesFrame(goodTile, frame: model.result!),
            "PhotoCanvas accepts detail tiles matching frame native dimensions"
        )
        let mismatchedTile = PhotoDetailOverlay(
            cgImage: goodTile.cgImage,
            beforeCGImage: nil,
            hdr: nil,
            beforeHDR: nil,
            normalizedRect: goodTile.normalizedRect,
            pixelSize: goodTile.pixelSize,
            fullNativeSize: CGSize(width: 2400, height: 1600),
            renderID: goodTile.renderID,
            tileKey: goodTile.tileKey
        )
        check(
            !PhotoCanvas.detailTileMatchesFrame(mismatchedTile, frame: model.result!),
            "PhotoCanvas rejects detail tiles whose fullNativeSize disagrees with frame native dimensions"
        )
        check(
            EditorView.shouldShowResultDetailTiles(geometryDraftActive: false, isResultFrame: true, holdingBefore: false),
            "result pane shows detail tiles when not holding before or editing geometry"
        )
        check(
            !EditorView.shouldShowResultDetailTiles(geometryDraftActive: false, isResultFrame: false, holdingBefore: false),
            "side-by-side before pane suppresses after-edit detail tiles"
        )
        check(
            !EditorView.shouldShowResultDetailTiles(geometryDraftActive: false, isResultFrame: true, holdingBefore: true),
            "holding before suppresses after-edit detail tiles"
        )
        check(
            !EditorView.shouldShowResultDetailTiles(geometryDraftActive: true, isResultFrame: true, holdingBefore: false),
            "geometry draft suppresses detail tiles"
        )

        // Scenario E: restoreBeforeAgentEdit while a zero-write preview override is active clears override,
        // restores baseline 2400x1600 geometry, and reloads detail tiles without deadlocking publishedResultTileRenderID.
        // Live cropHeight is 86% after Scenario B; applying proposal's -20% diff yields 66% (~1056px), matching applyDarkroomProposal.
        model.toggleAssistantZeroWritePreview(proposal, enabled: true)
        let overrideBeforeRestoreLoaded = await waitUntil(20.0) {
            !model.busy && !model.detailLoading && abs((model.result?.nativeHeight ?? 0) - 1056) <= 2 && !model.detailTiles.isEmpty
        }
        check(overrideBeforeRestoreLoaded, "preview override active prior to restoreBeforeAgentEdit")
        check(model.restoreBeforeAgentEdit(), "restoreBeforeAgentEdit succeeds while preview override is active")
        check(!model.agentController.isAssistantPreviewActive, "restoreBeforeAgentEdit clears preview override")
        let baselineRestoredLoaded = await waitUntil(20.0) {
            !model.busy && !model.detailLoading && model.result?.nativeHeight == 1600 && !model.detailTiles.isEmpty
        }
        check(baselineRestoredLoaded, "restoreBeforeAgentEdit restores 2400x1600 baseline and reloads detail tiles")
        check(
            model.detailTiles.allSatisfy {
                abs($0.fullNativeSize.height - 1600) <= 1 &&
                $0.renderID == model.photoRevision &&
                PhotoCanvas.detailTileMatchesFrame($0, frame: model.result!)
            },
            "detail tiles after restoreBeforeAgentEdit match restored 2400x1600 baseline"
        )
        model.reclaimPreviewCaches()
        check(
            model.detailTiles.isEmpty && model.detailTileCacheCount == 0 && model.detailTileCacheBytes == 0,
            "reclaimPreviewCaches clears detail tiles and evicts MacViewportTileEngine cache"
        )
    }
}
