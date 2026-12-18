namespace RawLab.Windows;

public sealed record AnalogNegativeScanPreset(
    string Id,
    string TitleKey,
    AnalogNegativeScanSettings Settings)
{
    public const string CustomId = "custom";
    public const string CustomTitleKey = "自定义";
    public const double DefaultMatchTolerance = 1e-4;

    public static readonly IReadOnlyList<AnalogNegativeScanPreset> All =
    [
        new("neutral_direct", "标准中性直扫", new AnalogNegativeScanSettings()),
        new("auto_wb_direct", "自动白平衡直扫", new AnalogNegativeScanSettings(AutoWb: "smaller_cast")),
        new("exposure_plus_07", "曝光 +0.7 EV", new AnalogNegativeScanSettings(ExposureEv: 0.7)),
        new("contrast_125", "反差 1.25", new AnalogNegativeScanSettings(Contrast: 1.25)),
        new("cyan_050_auto_wb_off", "青色 +0.50（关自动白平衡）", new AnalogNegativeScanSettings(AutoWb: "off", Cyan: 0.50)),
        new("cyan_050_auto_wb_on", "青色 +0.50（开自动白平衡）", new AnalogNegativeScanSettings(AutoWb: "smaller_cast", Cyan: 0.50)),
        new("red_670nm", "红光 670nm", new AnalogNegativeScanSettings(RedNm: 670.0)),
        new("wideband_80nm", "宽带 80nm", new AnalogNegativeScanSettings(BandwidthNm: 80.0)),
    ];

    public bool Matches(AnalogNegativeScanSettings value, double tolerance = DefaultMatchTolerance) =>
        string.Equals(value.AutoWb, Settings.AutoWb, StringComparison.Ordinal) &&
        Math.Abs(value.RedNm - Settings.RedNm) <= tolerance &&
        Math.Abs(value.GreenNm - Settings.GreenNm) <= tolerance &&
        Math.Abs(value.BlueNm - Settings.BlueNm) <= tolerance &&
        Math.Abs(value.BandwidthNm - Settings.BandwidthNm) <= tolerance &&
        Math.Abs(value.ExposureEv - Settings.ExposureEv) <= tolerance &&
        Math.Abs(value.Contrast - Settings.Contrast) <= tolerance &&
        Math.Abs(value.Cyan - Settings.Cyan) <= tolerance &&
        Math.Abs(value.Magenta - Settings.Magenta) <= tolerance &&
        Math.Abs(value.Yellow - Settings.Yellow) <= tolerance;

    public static AnalogNegativeScanPreset? ById(string? id) =>
        string.IsNullOrEmpty(id) ? null : All.FirstOrDefault(p => string.Equals(p.Id, id, StringComparison.Ordinal));

    public static AnalogNegativeScanPreset? Matching(
        AnalogNegativeScanSettings value,
        double tolerance = DefaultMatchTolerance) =>
        All.FirstOrDefault(p => p.Matches(value, tolerance));

    public static string SelectionId(
        AnalogNegativeScanSettings value,
        double tolerance = DefaultMatchTolerance) =>
        Matching(value, tolerance)?.Id ?? CustomId;
}
