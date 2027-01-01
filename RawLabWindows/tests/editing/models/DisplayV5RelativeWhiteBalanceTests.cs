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
}
