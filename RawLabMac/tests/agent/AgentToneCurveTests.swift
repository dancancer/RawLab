import Foundation
import RawLabKit
import RawLabNative

/// 任务单 262：Mac 端助手 IPC apply_edits 新曲线算法读写、旧 S 曲线兼容与明度转优化饱和度 notes 端到端测试。
extension MacAgentTests {
    @MainActor
    static func testAgentToneCurveV30() async throws {
        let bench = try RightPhotoBench()
        await bench.open(bench.photoA)

        let savedProvider = RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider
        RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider = { .huePreserving }
        defer { RawLabCoreBackends.defaultNewToneCurveAlgorithmProvider = savedProvider }
        do {
            // 1. 默认照片未传 algorithm 而只写非零 light.s_curve：按 per_channel 落盘，不报错
            let sReply = try await bench.edit(
                ["light.s_curve": 25.0],
                session: "curve-v30-e2e",
                note: "Legacy S-curve only",
                extra: ["mode": "absolute"]
            )
            check(sReply["applied"] as? Bool == true, "mac ipc s_curve-only succeeds when switch=1")
            check(abs(bench.model.settings.toneCurve - 0.25) < 1e-6 && bench.model.settings.curveSettings.algorithm == .perChannel,
                  "mac ipc s_curve-only stays per_channel")

            // 单步撤销回到默认曲线后，发送带 apply_to_luminosity: true（未传 algorithm）的新点曲线 -> 自动转 refine_saturation=0 并返回 notes
            try await bench.undoOnce("curve-v30-e2e")
            check(bench.model.settings.toneCurve == 0 && bench.model.settings.curveSettings.isDefault,
                  "mac ipc undo restores default curve block")

            let lumReply1 = try await bench.edit(
                ["tone_curve": [
                    "mode": "custom",
                    "points": [[0.0, 0.0], [0.35, 0.78], [0.65, 0.24], [1.0, 1.0]],
                    "apply_to_luminosity": true,
                ]],
                session: "curve-v30-e2e",
                note: "New curve with legacy luminosity flag",
                extra: ["mode": "absolute"]
            )
            let notes1 = (lumReply1["notes"] as? [String]) ?? []
            check(bench.model.settings.curveSettings.algorithm == .huePreserving, "mac ipc new curve uses hue_preserving")
            check(bench.model.settings.curveSettings.refineSaturation == 0 && !bench.model.settings.curveSettings.applyToLuminosity,
                  "mac ipc converts apply_to_luminosity=true to refine_saturation=0")
            check(notes1.contains(AgentV25AdvancedMapper.luminosityConvertedNote),
                  "mac ipc apply_edits surfaces notes on first conversion")

            // 已有 hue_preserving 曲线时再次发送未带 algorithm 的 apply_to_luminosity: true -> 同样转换并返回 notes
            let lumReply2 = try await bench.edit(
                ["tone_curve": [
                    "mode": "custom",
                    "points": [[0.0, 0.0], [0.45, 0.72], [1.0, 1.0]],
                    "apply_to_luminosity": true,
                ]],
                session: "curve-v30-e2e",
                note: "Second script call with luminosity flag",
                extra: ["mode": "absolute"]
            )
            let notes2 = (lumReply2["notes"] as? [String]) ?? []
            check(bench.model.settings.curveSettings.algorithm == .huePreserving &&
                  bench.model.settings.curveSettings.refineSaturation == 0 &&
                  notes2.contains(AgentV25AdvancedMapper.luminosityConvertedNote),
                  "mac ipc apply_edits surfaces notes on existing hue_preserving photo too")
        }
    }
}
