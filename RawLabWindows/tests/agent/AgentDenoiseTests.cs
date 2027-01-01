using RawLab.Windows;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

/// 任务单 227：Windows 端助手小波降噪四字段白名单、顺序无关、三端一致性表与不可用条件测试。
[Trait("Category", "Model")]
public sealed class AgentDenoiseTests
{
    private sealed record DenoiseTableCase(
        string Name,
        DenoiseSettings Initial,
        string Mode,
        string Units,
        Dictionary<string, object?> Changes,
        bool ExpectedEnabled,
        double ExpectedLuma,
        double ExpectedChroma,
        double ExpectedCoarse,
        string[] ExpectedClamped,
        int ExpectedDisplayPresetIndex);

    [Fact]
    public void CrossPlatformTableMatchesMacAndLinux()
    {
        // 与 Mac / Linux 完全一致的 12 组表格化用例（一位小数精度）。
        DenoiseTableCase[] cases =
        [
            new("abs_luma_auto_enables", new(false, 0, 46, 50), "absolute", "ui",
                new() { ["detail.denoise.luma"] = 12.5 }, true, 12.5, 46.0, 50.0, [], 3),
            new("diff_three_sliders", new(true, 12.5, 46.0, 50.0), "diff", "ui",
                new() { ["detail.denoise.luma"] = 7.5, ["detail.denoise.chroma"] = -6.0, ["detail.denoise.coarse"] = 10.5 },
                true, 20.0, 40.0, 60.5, [], 3),
            new("protocol_units_clean_preset", new(true, 20.0, 40.0, 60.5), "absolute", "protocol",
                new() { ["detail.denoise.luma"] = 10.0, ["detail.denoise.chroma"] = 72.0, ["detail.denoise.coarse"] = 100.0 },
                true, 10.0, 72.0, 100.0, [], 2),
            new("light_preset", new(true, 10.0, 72.0, 100.0), "absolute", "ui",
                new() { ["detail.denoise.luma"] = 0.0, ["detail.denoise.chroma"] = 10.0, ["detail.denoise.coarse"] = 0.0 },
                true, 0.0, 10.0, 0.0, [], 0),
            new("detail_preset", new(true, 0.0, 10.0, 0.0), "absolute", "ui",
                new() { ["detail.denoise.luma"] = 0.0, ["detail.denoise.chroma"] = 46.0, ["detail.denoise.coarse"] = 50.0 },
                true, 0.0, 46.0, 50.0, [], 1),
            new("clamp_out_of_range", new(false, 0.0, 46.0, 50.0), "absolute", "ui",
                new() { ["detail.denoise.luma"] = 135.0, ["detail.denoise.chroma"] = -12.5, ["detail.denoise.coarse"] = 101.0 },
                true, 100.0, 0.0, 100.0,
                ["detail.denoise.chroma", "detail.denoise.coarse", "detail.denoise.luma"], 3),
            new("explicit_false_and_luma_order_1", new(false, 0.0, 46.0, 50.0), "absolute", "ui",
                new() { ["detail.denoise.enabled"] = false, ["detail.denoise.luma"] = 30.5 },
                false, 30.5, 46.0, 50.0, [], 3),
            new("explicit_false_and_luma_order_2", new(false, 0.0, 46.0, 50.0), "absolute", "ui",
                new() { ["detail.denoise.luma"] = 30.5, ["detail.denoise.enabled"] = false },
                false, 30.5, 46.0, 50.0, [], 3),
            new("explicit_true_and_luma", new(false, 0.0, 46.0, 50.0), "absolute", "ui",
                new() { ["detail.denoise.enabled"] = true, ["detail.denoise.luma"] = 18.5 },
                true, 18.5, 46.0, 50.0, [], 3),
            new("replace_preserves_denoise", new(true, 15.0, 60.0, 40.0), "replace", "ui",
                new() { ["light.exposure"] = 0.5 },
                true, 15.0, 60.0, 40.0, [], 3),
            new("replace_preserves_then_overrides_luma", new(true, 15.0, 60.0, 40.0), "replace", "ui",
                new() { ["light.exposure"] = 0.5, ["detail.denoise.luma"] = 28.5 },
                true, 28.5, 60.0, 40.0, [], 3),
            new("disable_preserves_sliders", new(true, 15.0, 60.0, 40.0), "absolute", "ui",
                new() { ["detail.denoise.enabled"] = false },
                false, 15.0, 60.0, 40.0, [], 3)
        ];

        foreach (var tc in cases)
        {
            var settings = new Adjustments { Denoise = tc.Initial };
            string? filmId = null;
            var currentUi = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
            var report = AgentV25ParameterMapper.SanitizeAndClampChangesWithReport(tc.Changes, tc.Mode, currentUi, isHdrEditing: false);
            var leftOut = new List<string>();
            _ = AgentV25ParameterMapper.ApplyChanges(
                tc.Changes, settings, ref filmId, mode: tc.Mode, units: tc.Units,
                leftOut: leftOut, waveletAvailable: true, aiDenoisePreparing: false);

            Assert.True(settings.Denoise.Enabled == tc.ExpectedEnabled, tc.Name);
            Assert.Equal(tc.ExpectedLuma, settings.Denoise.Luma, 3);
            Assert.Equal(tc.ExpectedChroma, settings.Denoise.Chroma, 3);
            Assert.Equal(tc.ExpectedCoarse, settings.Denoise.Coarse, 3);
            Assert.Equal(tc.ExpectedDisplayPresetIndex, settings.Denoise.DisplayPresetIndex);
            Assert.Equal(tc.ExpectedClamped, report.ClampedFields.OrderBy(x => x, StringComparer.Ordinal).ToArray());
            Assert.Empty(leftOut);

            var snap = AgentV25ParameterMapper.SnapshotUIState(settings, filmId);
            Assert.Equal(tc.ExpectedEnabled, snap["detail.denoise.enabled"]);
            Assert.Equal(tc.ExpectedLuma, Convert.ToDouble(snap["detail.denoise.luma"]), 3);
            Assert.Equal(tc.ExpectedChroma, Convert.ToDouble(snap["detail.denoise.chroma"]), 3);
            Assert.Equal(tc.ExpectedCoarse, Convert.ToDouble(snap["detail.denoise.coarse"]), 3);
        }
    }

    [Fact]
    public void AllowedInputsAndDisplayChromaPreserved()
    {
        // Windows 界面不动 DisplayChromaDenoise，助手保持一致；普通图片、X3F、旧处理版本允许调。
        var settings = new Adjustments
        {
            DisplayChromaDenoise = 2,
            Processing = ProcessingIdentity.Legacy,
            X3fMode = X3fMode.Normal
        };
        string? filmId = null;
        var leftOut = new List<string>();
        var applied = AgentV25ParameterMapper.ApplyChanges(
            new Dictionary<string, object?> { ["detail.denoise.luma"] = 22.0 },
            settings, ref filmId, mode: "absolute", units: "ui",
            leftOut: leftOut, isRaster: true, waveletAvailable: true);

        Assert.True(settings.Denoise.Enabled);
        Assert.Equal(22.0, settings.Denoise.Luma, 3);
        Assert.Equal(2, settings.DisplayChromaDenoise);
        Assert.Contains("detail.denoise.luma", applied);
        Assert.Empty(leftOut);
    }

    [Fact]
    public void BlockedWhenHdrAiActivePreparingOrWaveletUnavailable()
    {
        (string Name, Action<Adjustments> Setup, bool WaveletAvail, bool AiPrep)[] blocked =
        [
            ("hdr", s => s.HDR = new HDRSettings { Mode = HDRMode.Hdr }, true, false),
            ("ai_enabled", s => s.AIDenoiseEnabled = true, true, false),
            ("ai_preparing", _ => { }, true, true),
            ("wavelet_unavailable", _ => { }, false, false)
        ];

        foreach (var (name, setup, waveletAvail, aiPrep) in blocked)
        {
            var before = new DenoiseSettings(true, 5.0, 20.0, 30.0);
            var settings = new Adjustments { Denoise = before };
            setup(settings);
            string? filmId = null;
            var leftOut = new List<string>();
            var applied = AgentV25ParameterMapper.ApplyChanges(
                new Dictionary<string, object?>
                {
                    ["light.exposure"] = 0.4,
                    ["detail.denoise.luma"] = 55.0,
                    ["detail.denoise.enabled"] = false
                },
                settings, ref filmId, mode: "absolute", units: "ui",
                leftOut: leftOut, waveletAvailable: waveletAvail, aiDenoisePreparing: aiPrep);

            Assert.Equal(0.4, settings[Parameter.Exposure], 3);
            Assert.Equal(before, settings.Denoise);
            Assert.Contains("light.exposure", applied);
            Assert.DoesNotContain("detail.denoise.luma", applied);
            Assert.DoesNotContain("detail.denoise.enabled", applied);
            Assert.Contains("detail.denoise.luma", leftOut);
            Assert.Contains("detail.denoise.enabled", leftOut);
        }
    }
}
