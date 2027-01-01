using System.Globalization;
using System.IO;
using System.Text.Json;
using Xunit;
using F = RawLab.Windows.AdjustmentField;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class DisplayV5RelativeWhiteBalanceTests
{
    [Fact]
    public void SharedFixtureScaleAndConversionsMatch()
    {
        var fixturePath = Path.Combine(TestInputs.Repo(), "Shared", "fixtures", "display-v5-wb-scale-v1.json");
        using var doc = JsonDocument.Parse(File.ReadAllText(fixturePath));
        var scale = doc.RootElement.GetProperty("scale");
        Assert.Equal(DisplayV5RelativeWhiteBalance.ZeroKelvin, scale.GetProperty("zero_kelvin").GetDouble());
        Assert.Equal(DisplayV5RelativeWhiteBalance.MiredPerUnit, scale.GetProperty("mired_per_unit").GetDouble());
        Assert.Equal(DisplayV5RelativeWhiteBalance.SliderMin, scale.GetProperty("min_slider").GetDouble());
        Assert.Equal(DisplayV5RelativeWhiteBalance.SliderMax, scale.GetProperty("max_slider").GetDouble());

        foreach (var item in doc.RootElement.GetProperty("roundtrip_cases").EnumerateArray())
        {
            var u = item.GetProperty("slider").GetInt32();
            var expK = item.GetProperty("kelvin").GetDouble();
            var exact = item.GetProperty("exact").GetBoolean();
            var k = DisplayV5RelativeWhiteBalance.KelvinFromSlider(u);
            var uBack = DisplayV5RelativeWhiteBalance.SliderFromKelvin(k);
            if (exact)
            {
                Assert.Equal(expK, k);
                Assert.Equal(0.0, uBack);
            }
            else
            {
                Assert.InRange(Math.Abs(k - expK), 0.0, 1e-6);
                Assert.Equal(u, (int)Math.Round(uBack, MidpointRounding.AwayFromZero));
            }
        }

        foreach (var item in doc.RootElement.GetProperty("out_of_range_cases").EnumerateArray())
        {
            Assert.Equal(
                item.GetProperty("expected_slider").GetDouble(),
                DisplayV5RelativeWhiteBalance.SliderFromKelvin(item.GetProperty("kelvin").GetDouble()));
        }
    }

    [Fact]
    public void All201IntegersRoundTripWithoutKelvinRoundingAndZeroIsExact6500()
    {
        Loc.Initialize("en");
        Assert.Equal(6500.0, DisplayV5RelativeWhiteBalance.KelvinFromSlider(0.0));
        Assert.Equal(0.0, DisplayV5RelativeWhiteBalance.SliderFromKelvin(6500.0));

        var settings = new Adjustments { Processing = ProcessingIdentity.V5 };
        for (var u = -100; u <= 100; u++)
        {
            var k = DisplayV5RelativeWhiteBalance.KelvinFromSlider(u);
            settings.SetRasterWhiteBalance(Parameter.Temperature, k);
            var readBack = DisplayV5RelativeWhiteBalance.SliderFromKelvin(settings[Parameter.Temperature]);
            Assert.Equal(u, (int)Math.Round(readBack, MidpointRounding.AwayFromZero));
            var expected = u > 0 ? $"+{u}" : u.ToString(CultureInfo.InvariantCulture);
            Assert.Equal(expected, DisplayV5RelativeWhiteBalance.TemperatureRange.Format(readBack));
            Assert.Equal(expected, DisplayV5RelativeWhiteBalance.FormattedSlider(readBack, CultureInfo.InvariantCulture));
            Assert.Equal((double)u, DisplayV5RelativeWhiteBalance.TemperatureRange.Parse(expected));
        }

        Assert.Equal("1", DisplayV5RelativeWhiteBalance.TemperatureRange.StepText(1));
        Assert.Equal(23.41, DisplayV5RelativeWhiteBalance.TemperatureRange.Parse("+23", 23.41));
        Assert.Null(DisplayV5RelativeWhiteBalance.TemperatureRange.Parse("101"));
        Assert.Null(DisplayV5RelativeWhiteBalance.TemperatureRange.Parse("12.5"));
    }

    [Fact]
    public void GatingPreservesRawV5RasterV4AndHdr()
    {
        Assert.True(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(isRaw: false, isHdrEditing: false, processingVersion: 5));
        Assert.False(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(isRaw: false, isHdrEditing: false, processingVersion: 4));
        Assert.False(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(isRaw: true, isHdrEditing: false, processingVersion: 5));
        Assert.False(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(isRaw: false, isHdrEditing: true, processingVersion: 5));
    }

    [Fact]
    public void OutOfRangeOldValuesPreserveStorageAndResetClearsModified()
    {
        var settings = new Adjustments { Processing = ProcessingIdentity.V5 };
        settings.SetRasterWhiteBalance(Parameter.Temperature, 2000.0);
        settings.SetRasterWhiteBalance(Parameter.Tint, 130.0);

        Assert.Equal(-100.0, DisplayV5RelativeWhiteBalance.SliderFromKelvin(settings[Parameter.Temperature]));
        Assert.Equal(100.0, DisplayV5RelativeWhiteBalance.ClampedTint(settings[Parameter.Tint]));
        Assert.Equal(2000.0, settings[Parameter.Temperature]);
        Assert.Equal(130.0, settings[Parameter.Tint]);

        settings.SetRasterWhiteBalance(Parameter.Temperature, DisplayV5RelativeWhiteBalance.KelvinFromSlider(0.0));
        settings.SetRasterWhiteBalance(Parameter.Tint, 0.0);
        Assert.Equal(6500.0, settings[Parameter.Temperature]);
        var edit = new SavedEdit(new OriginalIdentity("sample.jpg", 1, 2, 3), settings.Capture(), null);
        Assert.False(EditorAdjustmentRules.IsModified(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.WhiteBalance), edit));
    }

    [Fact]
    public void SummariesFormatV5RelativeRasterWithoutKelvinAndKeepRawAndV4InKelvin()
    {
        Loc.Initialize("en");
        var k37 = DisplayV5RelativeWhiteBalance.KelvinFromSlider(37);
        var v5RasterPayload = new AdjustmentPayload(
            new AdjustmentSource("a.jpg", IsRaw: false, ProcessingVersion: 5),
            new Dictionary<F, JsonElement>
            {
                [F.WhiteBalanceMode] = AdjustmentPayload.Value("relative"),
                [F.Temperature] = AdjustmentPayload.Value(k37),
                [F.Tint] = AdjustmentPayload.Value(-25.0),
            });
        var sV5 = new AdjustmentSummary(v5RasterPayload, CultureInfo.InvariantCulture, k => k);
        Assert.Equal("+37", sV5.ValueText(F.Temperature));
        Assert.Equal("-25", sV5.ValueText(F.Tint));

        var v4RasterPayload = new AdjustmentPayload(
            new AdjustmentSource("b.jpg", IsRaw: false, ProcessingVersion: 4),
            new Dictionary<F, JsonElement>
            {
                [F.WhiteBalanceMode] = AdjustmentPayload.Value("relative"),
                [F.Temperature] = AdjustmentPayload.Value(k37),
                [F.Tint] = AdjustmentPayload.Value(-25.0),
            });
        var sV4 = new AdjustmentSummary(v4RasterPayload, CultureInfo.InvariantCulture, k => k);
        Assert.EndsWith(" K", sV4.ValueText(F.Temperature));

        var v5RawPayload = new AdjustmentPayload(
            new AdjustmentSource("c.arw", IsRaw: true, ProcessingVersion: 5),
            new Dictionary<F, JsonElement>
            {
                [F.WhiteBalanceMode] = AdjustmentPayload.Value("temperature"),
                [F.Temperature] = AdjustmentPayload.Value(5200.0),
                [F.Tint] = AdjustmentPayload.Value(0.0),
            });
        var sRaw = new AdjustmentSummary(v5RawPayload, CultureInfo.InvariantCulture, k => k);
        Assert.Equal("5200 K", sRaw.ValueText(F.Temperature));

        var adjV5 = new Adjustments { Processing = ProcessingIdentity.V5 };
        adjV5.SetRasterWhiteBalance(Parameter.Temperature, k37);
        adjV5.SetRasterWhiteBalance(Parameter.Tint, -25.0);
        Assert.Equal("+37 · -25", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.WhiteBalance, adjV5, isRaw: false));
        Assert.Contains(" K", EditorAdjustmentRules.CollapsedSummary(EditorAdjustmentTool.WhiteBalance, adjV5, isRaw: true));
        var batchV5 = BatchSettingsText.Describe(adjV5.Capture(), "Neutral", "photo.jpg");
        Assert.Contains("+37", batchV5);
    }

    [Fact]
    public void ShowsProcessingVersionPickerAllowsRasterSdrWhileKeepingRawOnlyControlsHidden()
    {
        var v4 = new Adjustments { Processing = ProcessingIdentity.V4 };
        var v3 = new Adjustments { Processing = ProcessingIdentity.V3 };
        var hdr = v4.Clone();
        hdr.HDR = new HDRSettings { Mode = HDRMode.Hdr };

        // 普通照片 SDR 显示处理版本选择，但 RAW 专属控件全部保持隐藏
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: false, isX3fSource: false, v4));
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: false, isX3fSource: false, v3));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: false, isX3fSource: false, v4));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: false, isX3fSource: false, v4));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningSwitchToV4(isRawSource: false, isX3fSource: false, v3));
        Assert.False(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: false, isX3fSource: false, v4));

        // 普通照片 HDR（无论 isCameraRawHDR 传何值）不显示
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: false, isX3fSource: false, hdr));
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: false, isX3fSource: false, hdr, isCameraRawHDR: true));

        // RAW SDR、相机 RAW HDR 显示；非相机 RAW HDR 与 X3F 保持原规则
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, v4));
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, hdr, isCameraRawHDR: true));
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, hdr, isCameraRawHDR: false));
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: true, v4));
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: true, hdr, isCameraRawHDR: true));
    }

    [Fact]
    public void EditedRasterSwitchesV4ToV5PersistsReopensAndUndoes()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-raster-v5-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var jpegPath = Path.Combine(root, "edited.jpg");
            File.WriteAllText(jpegPath, "jpeg-fixture-bytes");
            var storeDir = Path.Combine(root, "edits");
            var store = new EditStore(storeDir);
            var initial = store.ReadState(jpegPath);

            var v4 = new Adjustments { Processing = ProcessingIdentity.V4, ExposureMode = 2 };
            v4.Set(Parameter.Exposure, 0.6);
            v4.Set(Parameter.Highlights, -0.25);
            v4.Set(Parameter.Shadows, 0.35);
            v4.SetRasterWhiteBalance(Parameter.Temperature, 7200.0);
            v4.SetRasterWhiteBalance(Parameter.Tint, 120.0);
            var savedV4 = store.SaveState(initial.Identity, new SavedEdit(initial.Identity, v4.Capture(), null));
            Assert.Equal(ProcessingIdentity.V4, savedV4.Edit!.Settings.Processing);
            Assert.False(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(v4, isRaw: false));

            var session = new AdjustmentTransferSession(store);
            var v5 = v4.Clone();
            v5.Processing = ProcessingIdentity.V5;
            Assert.Equal(0.6, v5[Parameter.Exposure], 6);
            Assert.Equal(-0.25, v5[Parameter.Highlights], 6);
            Assert.Equal(0.35, v5[Parameter.Shadows], 6);
            Assert.Equal(7200.0, v5[Parameter.Temperature], 6);
            Assert.Equal(120.0, v5[Parameter.Tint], 6);
            Assert.True(DisplayV5RelativeWhiteBalance.UsesRelativeSlider(v5, isRaw: false));
            Assert.Equal(100.0, DisplayV5RelativeWhiteBalance.ClampedTint(v5[Parameter.Tint]), 6);

            // 确认传给核心与复制粘贴的版本号均为 v5
            var tlv = ParamsBinaryTlv.SdrSnapshot.FromSdr(v5, isRaster: true);
            Assert.Equal(5u, tlv.ProcessingVersion);
            var payload = AdjustmentTransfer.Capture(
                AdjustmentScope.All,
                new SavedEdit(initial.Identity, v5.Capture(), null),
                new AdjustmentTransferContext(jpegPath, IsRaw: false));
            Assert.Equal(5, payload.Source.ProcessingVersion);

            var commit = session.CommitEdit(savedV4, new SavedEdit(initial.Identity, v5.Capture(), null));
            Assert.Equal(AdjustmentStatus.Applied, commit.Status);

            var reopened = new EditStore(storeDir).ReadState(jpegPath).Edit!.Settings.Restore();
            Assert.Equal(ProcessingIdentity.V5, reopened.Processing);
            Assert.Equal(7200.0, reopened[Parameter.Temperature], 6);
            Assert.Equal(120.0, reopened[Parameter.Tint], 6);
            Assert.Equal(0.6, reopened[Parameter.Exposure], 6);

            // 撤销一步回到切换前的 v4，所有参数完全一致
            var undone = session.UndoPhoto(jpegPath).Single();
            Assert.Equal(AdjustmentStatus.Applied, undone.Status);
            var restored = undone.Saved!.Edit!.Settings.Restore();
            Assert.Equal(ProcessingIdentity.V4, restored.Processing);
            Assert.Equal(7200.0, restored[Parameter.Temperature], 6);
            Assert.Equal(120.0, restored[Parameter.Tint], 6);
            Assert.Equal(0.6, restored[Parameter.Exposure], 6);
            Assert.Equal(ProcessingIdentity.V4, new EditStore(storeDir).ReadState(jpegPath).Edit!.Settings.Processing);

            // 切回 v4 也保留原有数值
            var backToV4 = v5.Clone();
            backToV4.Processing = ProcessingIdentity.V4;
            Assert.Equal(7200.0, backToV4[Parameter.Temperature], 6);
            Assert.Equal(120.0, backToV4[Parameter.Tint], 6);
        }
        finally
        {
            if (Directory.Exists(root))
                try { Directory.Delete(root, recursive: true); } catch { }
        }
    }
}
