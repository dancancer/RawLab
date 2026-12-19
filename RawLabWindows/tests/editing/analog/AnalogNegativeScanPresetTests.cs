using System.Text.Json;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class AnalogNegativeScanPresetTests
{
    [Fact]
    public void EightBuiltInPresetsMatchRoundTripAndOneE4Boundary()
    {
        Assert.Equal(8, AnalogNegativeScanPreset.All.Count);
        foreach (var preset in AnalogNegativeScanPreset.All)
        {
            Assert.Equal(preset.Id, AnalogNegativeScanPreset.SelectionId(preset.Settings));
        }

        // Within 1e-4 threshold still resolves to the matching preset
        var near = new AnalogNegativeScanSettings(ExposureEv: 0.7 + 5e-5);
        Assert.Equal("exposure_plus_07", AnalogNegativeScanPreset.SelectionId(near));

        // Beyond 1e-4 falls back to custom
        var custom = new AnalogNegativeScanSettings(ExposureEv: 0.7 + 5e-4);
        Assert.Equal(AnalogNegativeScanPreset.CustomId, AnalogNegativeScanPreset.SelectionId(custom));
    }

    [Fact]
    public void ParseCatalogDecodesDisplayNameAndHalationDefaults()
    {
        const string json = """
        {
          "diffusion": [],
          "stocks": [
            {
              "name": "CineStill 800T",
              "display_name": "800T Halation-Free",
              "system": "C-41",
              "default_print": "Vision3 2383",
              "monochrome": false,
              "reversal": false,
              "native_iso": 800,
              "grain_factor": 1.0,
              "tier": "pro",
              "unbacked_halation": true,
              "halation_default_amount": 0.42,
              "halation_default_amber": 0.31
            },
            {
              "name": "Portra 400",
              "system": "C-41",
              "default_print": "auto",
              "monochrome": false,
              "reversal": false,
              "native_iso": 400,
              "grain_factor": 0.85,
              "tier": "free"
            }
          ],
          "prints": ["auto"],
          "formats": ["35mm"]
        }
        """;
        var catalog = AnalogBridge.ParseCatalog(json);
        var s800 = catalog.FindStock("CineStill 800T");
        Assert.NotNull(s800);
        Assert.Equal("800T Halation-Free", s800!.EffectiveDisplayName);
        Assert.True(s800.UnbackedHalation);
        Assert.Equal(0.42, s800.HalationDefaultAmount, 4);
        Assert.Equal(0.31, s800.HalationDefaultAmber, 4);

        var p400 = catalog.FindStock("Portra 400");
        Assert.NotNull(p400);
        Assert.Equal("Portra 400", p400!.EffectiveDisplayName);
        Assert.False(p400.UnbackedHalation);
    }

    [Fact]
    public void FilmEmulsionJsonSerializesCanonicalStockAndNegativeScanWithoutDisplayName()
    {
        var scan = AnalogNegativeScanPreset.ById("cyan_050_auto_wb_on")!.Settings;
        var film = new FilmEmulsionSettings(
            Enabled: true,
            Stock: "CineStill 800T",
            OutputMode: "negative_scan",
            NegativeScan: scan);

        var elem = film.ToJsonElement();
        Assert.Equal("CineStill 800T", elem.GetProperty("stock").GetString());
        Assert.False(elem.TryGetProperty("display_name", out _));
        Assert.Equal("negative_scan", elem.GetProperty("output_mode").GetString());
        var nso = elem.GetProperty("negative_scan");
        Assert.Equal("smaller_cast", nso.GetProperty("auto_wb").GetString());
        Assert.Equal(0.50, nso.GetProperty("cyan").GetDouble(), 4);

        var roundTrip = FilmEmulsionSettings.FromJson(elem);
        Assert.Equal("CineStill 800T", roundTrip.Stock);
        Assert.Equal("negative_scan", roundTrip.OutputMode);
        Assert.Equal("cyan_050_auto_wb_on", AnalogNegativeScanPreset.SelectionId(roundTrip.EffectiveNegativeScan));
    }
}
