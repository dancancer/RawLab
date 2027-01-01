using System.Globalization;

namespace RawLab.Windows;

/// <summary>
/// Single C# source of truth for BasicV5 display-input (-100..100) relative white balance UI scale.
/// Storage, recipes, TLV, and transfer protocols keep Kelvin; only UI display/input uses this scale when active.
/// </summary>
public static class DisplayV5RelativeWhiteBalance
{
    public const double ZeroKelvin = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.ZeroKelvin;
    public const double MiredPerUnit = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.MiredPerUnit;
    public const double SliderMin = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.SliderMin;
    public const double SliderMax = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.SliderMax;
    public const int MinProcessingVersion = 5;

    public static readonly NumericRange TemperatureRange = new(
        SliderMin, SliderMax, Grid: 1, Wheel: 1, FineWheel: 1, Reciprocal: false, FixedDecimals: 0, SignedPlus: true);

    public static readonly NumericRange TintRange = new(
        SliderMin, SliderMax, Grid: 0.1, Wheel: 1, FineWheel: 0.1, Reciprocal: false, FixedDecimals: -1);

    public static bool UsesRelativeSlider(bool isRaw, bool isHdrEditing, int processingVersion) =>
        !isRaw && !isHdrEditing && processingVersion >= MinProcessingVersion;

    public static bool UsesRelativeSlider(Adjustments settings, bool isRaw) =>
        UsesRelativeSlider(isRaw, settings.IsHDREditing, settings.Processing.Version);

    public static double SliderFromKelvin(double kelvin)
    {
        if (!double.IsFinite(kelvin) || kelvin <= 0.0) return 0.0;
        if (kelvin == ZeroKelvin) return 0.0;
        var u = (1_000_000.0 / ZeroKelvin - 1_000_000.0 / kelvin) / MiredPerUnit;
        var clamped = Math.Clamp(u, SliderMin, SliderMax);
        return Math.Abs(clamped) < 1e-9 ? 0.0 : clamped;
    }

    public static double KelvinFromSlider(double slider)
    {
        if (!double.IsFinite(slider) || slider == 0.0) return ZeroKelvin;
        var u = Math.Clamp(slider, SliderMin, SliderMax);
        if (u == 0.0) return ZeroKelvin;
        return 1_000_000.0 / (1_000_000.0 / ZeroKelvin - MiredPerUnit * u);
    }

    public static double ClampedTint(double tint)
    {
        if (!double.IsFinite(tint)) return 0.0;
        var clamped = Math.Clamp(tint, SliderMin, SliderMax);
        return Math.Abs(clamped) < 1e-9 ? 0.0 : clamped;
    }

    public static string FormattedSlider(double slider, CultureInfo? culture = null)
    {
        var clamped = double.IsFinite(slider) ? Math.Clamp(slider, SliderMin, SliderMax) : 0.0;
        var rounded = (int)Math.Round(clamped, MidpointRounding.AwayFromZero);
        var fmt = culture ?? CultureInfo.InvariantCulture;
        return rounded > 0 ? "+" + rounded.ToString("0", fmt) : rounded.ToString("0", fmt);
    }

    public static double RingProgress(Adjustments settings, bool isRaw)
    {
        double tempProgress;
        double tintProgress;
        if (UsesRelativeSlider(settings, isRaw))
        {
            tempProgress = SliderFromKelvin(settings[Parameter.Temperature]) / SliderMax;
            tintProgress = ClampedTint(settings[Parameter.Tint]) / SliderMax;
        }
        else
        {
            var temperatureSpec = ParameterSpec.All[(int)Parameter.Temperature];
            var temperatureOrigin = temperatureSpec.Position(settings.Default(Parameter.Temperature));
            var temperatureOffset = temperatureSpec.Position(settings[Parameter.Temperature]) - temperatureOrigin;
            tempProgress = temperatureOffset == 0 ? 0 : temperatureOffset / (temperatureOffset < 0 ? temperatureOrigin : 1 - temperatureOrigin);
            var tintSpec = ParameterSpec.All[(int)Parameter.Tint];
            var tintOrigin = tintSpec.Position(settings.Default(Parameter.Tint));
            var tintOffset = tintSpec.Position(settings[Parameter.Tint]) - tintOrigin;
            tintProgress = tintOffset == 0 ? 0 : tintOffset / (tintOffset < 0 ? tintOrigin : 1 - tintOrigin);
        }
        return Math.Abs(tempProgress) >= Math.Abs(tintProgress) ? tempProgress : tintProgress;
    }

    public static double ParameterToolRingProgress(Parameter id, Adjustments settings, bool isRaw)
    {
        if (UsesRelativeSlider(settings, isRaw))
        {
            if (id == Parameter.Temperature) return SliderFromKelvin(settings[Parameter.Temperature]) / SliderMax;
            if (id == Parameter.Tint) return ClampedTint(settings[Parameter.Tint]) / SliderMax;
        }
        var p = ParameterSpec.All[(int)id];
        var range = NumericRange.For(p);
        var origin = range.Position(p.ToDisplay(settings.Default(id)));
        var offset = range.Position(p.ToDisplay(settings[id])) - origin;
        return offset == 0 ? 0 : offset / (offset < 0 ? origin : 1 - origin);
    }
}
