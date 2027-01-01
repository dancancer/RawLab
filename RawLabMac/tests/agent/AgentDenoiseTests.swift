import Foundation
import RawLabKit
import RawLabNative

/// 任务单 227：Mac 端助手小波降噪四字段读写、边界、三端一致性表、不可用条件与单步撤销测试。
extension MacAgentTests {
    private struct DenoiseTableCase {
        let name: String
        let initial: WaveletDenoiseSettings
        let mode: String
        let units: String
        let changes: [String: Any]
        let expectedEnabled: Bool
        let expectedLuma: Double
        let expectedChroma: Double
        let expectedCoarse: Double
        let expectedClamped: [String]
        let expectedPreset: DenoiseDisplayPreset
    }

    @MainActor
    static func testAgentWaveletDenoiseCrossPlatformAndUndo() async throws {
        // 1. 与 Linux / Windows 完全一致的 12 组表格化用例（一位小数精度）。
        let cases: [DenoiseTableCase] = [
            .init(
                name: "abs_luma_auto_enables",
                initial: WaveletDenoiseSettings(enabled: false, luma: 0, chroma: 46, coarse: 50),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.luma": 12.5],
                expectedEnabled: true, expectedLuma: 12.5, expectedChroma: 46.0, expectedCoarse: 50.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "diff_three_sliders",
                initial: WaveletDenoiseSettings(enabled: true, luma: 12.5, chroma: 46.0, coarse: 50.0),
                mode: "diff", units: "ui",
                changes: ["detail.denoise.luma": 7.5, "detail.denoise.chroma": -6.0, "detail.denoise.coarse": 10.5],
                expectedEnabled: true, expectedLuma: 20.0, expectedChroma: 40.0, expectedCoarse: 60.5,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "protocol_units_clean_preset",
                initial: WaveletDenoiseSettings(enabled: true, luma: 20.0, chroma: 40.0, coarse: 60.5),
                mode: "absolute", units: "protocol",
                changes: ["detail.denoise.luma": 10.0, "detail.denoise.chroma": 72.0, "detail.denoise.coarse": 100.0],
                expectedEnabled: true, expectedLuma: 10.0, expectedChroma: 72.0, expectedCoarse: 100.0,
                expectedClamped: [], expectedPreset: .clean
            ),
            .init(
                name: "light_preset",
                initial: WaveletDenoiseSettings(enabled: true, luma: 10.0, chroma: 72.0, coarse: 100.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.luma": 0.0, "detail.denoise.chroma": 10.0, "detail.denoise.coarse": 0.0],
                expectedEnabled: true, expectedLuma: 0.0, expectedChroma: 10.0, expectedCoarse: 0.0,
                expectedClamped: [], expectedPreset: .light
            ),
            .init(
                name: "detail_preset",
                initial: WaveletDenoiseSettings(enabled: true, luma: 0.0, chroma: 10.0, coarse: 0.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.luma": 0.0, "detail.denoise.chroma": 46.0, "detail.denoise.coarse": 50.0],
                expectedEnabled: true, expectedLuma: 0.0, expectedChroma: 46.0, expectedCoarse: 50.0,
                expectedClamped: [], expectedPreset: .detail
            ),
            .init(
                name: "clamp_out_of_range",
                initial: WaveletDenoiseSettings(enabled: false, luma: 0.0, chroma: 46.0, coarse: 50.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.luma": 135.0, "detail.denoise.chroma": -12.5, "detail.denoise.coarse": 101.0],
                expectedEnabled: true, expectedLuma: 100.0, expectedChroma: 0.0, expectedCoarse: 100.0,
                expectedClamped: ["detail.denoise.chroma", "detail.denoise.coarse", "detail.denoise.luma"],
                expectedPreset: .custom
            ),
            .init(
                name: "explicit_false_and_luma_order_1",
                initial: WaveletDenoiseSettings(enabled: false, luma: 0.0, chroma: 46.0, coarse: 50.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.enabled": false, "detail.denoise.luma": 30.5],
                expectedEnabled: false, expectedLuma: 30.5, expectedChroma: 46.0, expectedCoarse: 50.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "explicit_false_and_luma_order_2",
                initial: WaveletDenoiseSettings(enabled: false, luma: 0.0, chroma: 46.0, coarse: 50.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.luma": 30.5, "detail.denoise.enabled": false],
                expectedEnabled: false, expectedLuma: 30.5, expectedChroma: 46.0, expectedCoarse: 50.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "explicit_true_and_luma",
                initial: WaveletDenoiseSettings(enabled: false, luma: 0.0, chroma: 46.0, coarse: 50.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.enabled": true, "detail.denoise.luma": 18.5],
                expectedEnabled: true, expectedLuma: 18.5, expectedChroma: 46.0, expectedCoarse: 50.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "replace_preserves_denoise",
                initial: WaveletDenoiseSettings(enabled: true, luma: 15.0, chroma: 60.0, coarse: 40.0),
                mode: "replace", units: "ui",
                changes: ["light.exposure": 0.5],
                expectedEnabled: true, expectedLuma: 15.0, expectedChroma: 60.0, expectedCoarse: 40.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "replace_preserves_then_overrides_luma",
                initial: WaveletDenoiseSettings(enabled: true, luma: 15.0, chroma: 60.0, coarse: 40.0),
                mode: "replace", units: "ui",
                changes: ["light.exposure": 0.5, "detail.denoise.luma": 28.5],
                expectedEnabled: true, expectedLuma: 28.5, expectedChroma: 60.0, expectedCoarse: 40.0,
                expectedClamped: [], expectedPreset: .custom
            ),
            .init(
                name: "disable_preserves_sliders",
                initial: WaveletDenoiseSettings(enabled: true, luma: 15.0, chroma: 60.0, coarse: 40.0),
                mode: "absolute", units: "ui",
                changes: ["detail.denoise.enabled": false],
                expectedEnabled: false, expectedLuma: 15.0, expectedChroma: 60.0, expectedCoarse: 40.0,
                expectedClamped: [], expectedPreset: .custom
            ),
        ]

        for tc in cases {
            var s = Adjustments()
            s.waveletNoiseReduction = tc.initial
            var filmID = ""
            var leftOut: [String] = []
            let clamped = try AgentV25ParameterMapper.applyChanges(
                tc.changes, to: &s, filmID: &filmID, films: [],
                mode: tc.mode, units: tc.units, leftOut: &leftOut, waveletAvailable: true
            )
            check(s.waveletNoiseReduction.enabled == tc.expectedEnabled, "mac denoise[\(tc.name)] enabled")
            check(abs(s.waveletNoiseReduction.luma - tc.expectedLuma) < 1e-4, "mac denoise[\(tc.name)] luma")
            check(abs(s.waveletNoiseReduction.chroma - tc.expectedChroma) < 1e-4, "mac denoise[\(tc.name)] chroma")
            check(abs(s.waveletNoiseReduction.coarse - tc.expectedCoarse) < 1e-4, "mac denoise[\(tc.name)] coarse")
            check(clamped == tc.expectedClamped, "mac denoise[\(tc.name)] clamped=\(clamped)")
            check(leftOut.isEmpty, "mac denoise[\(tc.name)] leftOut empty")
            check(s.waveletNoiseReduction.displayPreset == tc.expectedPreset, "mac denoise[\(tc.name)] preset")

            let snap = AgentV25ParameterMapper.snapshotUIState(from: s, filmID: nil, activePhotoPath: nil, windowID: "w", isRaw: true)
            let ui = snap["state_ui"]?.objectValue ?? [:]
            check(ui["detail.denoise.enabled"]?.boolValue == tc.expectedEnabled, "mac denoise[\(tc.name)] snap enabled")
            check(abs((ui["detail.denoise.luma"]?.numberValue ?? -1) - tc.expectedLuma) < 1e-4, "mac denoise[\(tc.name)] snap luma")
            check(abs((ui["detail.denoise.chroma"]?.numberValue ?? -1) - tc.expectedChroma) < 1e-4, "mac denoise[\(tc.name)] snap chroma")
            check(abs((ui["detail.denoise.coarse"]?.numberValue ?? -1) - tc.expectedCoarse) < 1e-4, "mac denoise[\(tc.name)] snap coarse")
        }

        // 2. Mac 界面旧降噪参数清零：开小波时必须清空 rawNoiseReduction 与 chromaNoiseReduction，不叠加。
        do {
            var legacy = Adjustments()
            legacy.rawNoiseReduction = 2
            legacy.chromaNoiseReduction = 1
            var filmID = ""
            _ = try AgentV25ParameterMapper.applyChanges(
                ["detail.denoise.luma": 15.0], to: &legacy, filmID: &filmID, films: [],
                mode: "absolute", units: "ui", waveletAvailable: true
            )
            check(legacy.waveletNoiseReduction.enabled && legacy.waveletNoiseReduction.luma == 15.0, "mac legacy upgrade enables wavelet")
            check(legacy.rawNoiseReduction == 0 && legacy.chromaNoiseReduction == 0, "mac legacy FBDD & chroma cleared on wavelet edit")
        }

        // 3. 普通图片、X3F、旧处理版本允许调小波降噪。
        for (label, isRaster, processing, x3fMode) in [
            ("raster", true, ProcessingIdentity.current, X3fMode.normal),
            ("x3f", false, ProcessingIdentity.current, X3fMode.normal),
            ("legacy_v1", false, ProcessingIdentity.legacy, X3fMode.legacy),
        ] {
            var s = Adjustments()
            s.processing = processing
            s.x3fMode = x3fMode
            var filmID = ""
            var leftOut: [String] = []
            _ = try AgentV25ParameterMapper.applyChanges(
                ["detail.denoise.luma": 22.0], to: &s, filmID: &filmID, films: [],
                mode: "absolute", units: "ui", isRaster: isRaster, leftOut: &leftOut, waveletAvailable: true
            )
            check(s.waveletNoiseReduction.enabled && s.waveletNoiseReduction.luma == 22.0 && leftOut.isEmpty,
                  "mac denoise allowed on \(label)")
        }

        // 4. 不能调的四种情形（HDR、AI 降噪开启、AI 降噪准备中、机器不支持小波）：降噪跳过并报 leftOut，其余字段生效。
        let blockedCases: [(String, (inout Adjustments) -> Void, Bool, Bool)] = [
            ("hdr", { $0.hdr = HDRSettings() }, true, false),
            ("ai_enabled", { $0.aiDenoiseEnabled = true }, true, false),
            ("ai_preparing", { _ in }, true, true),
            ("wavelet_unavailable", { _ in }, false, false),
        ]
        for (label, setup, waveletAvail, aiPrep) in blockedCases {
            var s = Adjustments()
            s.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 5.0, chroma: 20.0, coarse: 30.0)
            s.rawNoiseReduction = 1
            setup(&s)
            let beforeWavelet = s.waveletNoiseReduction
            var filmID = ""
            var leftOut: [String] = []
            let clamped = try AgentV25ParameterMapper.applyChanges(
                ["light.exposure": 0.4, "detail.denoise.luma": 55.0, "detail.denoise.enabled": false],
                to: &s, filmID: &filmID, films: [], mode: "absolute", units: "ui",
                leftOut: &leftOut, waveletAvailable: waveletAvail, aiDenoisePreparing: aiPrep
            )
            let effExp = s.isHDREditing ? (s.hdr?.exposure ?? 0) : s.exposure
            check(abs(effExp - 0.4) < 1e-4, "mac denoise blocked[\(label)] other field still applies")
            check(s.waveletNoiseReduction == beforeWavelet, "mac denoise blocked[\(label)] wavelet preserved")
            check(s.rawNoiseReduction == 1, "mac denoise blocked[\(label)] legacy preserved")
            check(leftOut.contains("detail.denoise.luma") && leftOut.contains("detail.denoise.enabled"),
                  "mac denoise blocked[\(label)] reported in leftOut=\(leftOut)")
            check(clamped.contains("detail.denoise.luma") && clamped.contains("detail.denoise.enabled"),
                  "mac denoise blocked[\(label)] reported in clamped=\(clamped)")
        }

        // 5. 端到端 IPC + 预设显示更新 + 单步撤销。
        let bench = try RightPhotoBench()
        await bench.open(bench.photoA)
        let beforeDenoise = bench.model.settings.waveletNoiseReduction
        let stateBefore = try await bench.getState()
        let uiBefore = (stateBefore["state_ui"] as? [String: Any]) ?? [:]
        check(uiBefore["detail.denoise.enabled"] as? Bool == beforeDenoise.enabled, "mac ipc get_state exposes denoise.enabled")
        check(uiBefore["detail.denoise.luma"] != nil && uiBefore["detail.denoise.chroma"] != nil && uiBefore["detail.denoise.coarse"] != nil,
              "mac ipc get_state exposes luma/chroma/coarse")

        let reply = try await bench.edit(
            ["detail.denoise.luma": 10.0, "detail.denoise.chroma": 72.0, "detail.denoise.coarse": 100.0],
            session: "denoise-e2e", note: "Apply clean denoise", extra: ["mode": "absolute"]
        )
        let appliedFields = (reply["applied_fields"] as? [String]) ?? []
        check(appliedFields.contains("detail.denoise.luma") && appliedFields.contains("detail.denoise.chroma") && appliedFields.contains("detail.denoise.coarse"),
              "mac ipc apply_edits lists denoise applied_fields")
        check(bench.model.settings.waveletSettings.enabled, "mac ipc enables wavelet")
        check(bench.model.settings.waveletSettings.displayPreset == .clean, "mac ipc updates preset to clean")

        try await bench.undoOnce("denoise-e2e")
        check(bench.model.settings.waveletNoiseReduction == beforeDenoise, "mac ipc single-step undo restores denoise")
    }
}
