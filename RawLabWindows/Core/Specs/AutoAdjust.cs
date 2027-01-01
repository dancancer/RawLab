namespace RawLab.Windows;

public enum AutoAdjustWhiteBalanceKind
{
    Unavailable = 0,
    AsShot = 1,
    Temperature = 2,
    Relative = 3,
}

public readonly record struct AutoAdjustWhiteBalanceEstimate(
    AutoAdjustWhiteBalanceKind Kind,
    double Temperature = 0,
    double Tint = 0)
{
    public static AutoAdjustWhiteBalanceEstimate Unavailable => new(AutoAdjustWhiteBalanceKind.Unavailable);
    public static AutoAdjustWhiteBalanceEstimate AsShot(double temperature, double tint) =>
        new(AutoAdjustWhiteBalanceKind.AsShot, temperature, tint);
    public static AutoAdjustWhiteBalanceEstimate CustomTemperature(double temperature, double tint) =>
        new(AutoAdjustWhiteBalanceKind.Temperature, temperature, tint);
    public static AutoAdjustWhiteBalanceEstimate Relative(double temperature, double tint) =>
        new(AutoAdjustWhiteBalanceKind.Relative, temperature, tint);
}

public sealed record AutoAdjustEstimate(
    double Exposure,
    AutoAdjustWhiteBalanceEstimate WhiteBalance,
    double Contrast,
    double Highlights,
    double Shadows,
    double BlackPoint,
    double WhitePoint,
    double Vibrance);

public sealed class AutoAdjustUnsupportedException(string message) : InvalidOperationException(message);

public sealed partial class Adjustments
{
    /// <summary>按自动调整给出的白平衡状态直接写入色温/色调与拍摄时标志，不触发普通 Set 的副作用。</summary>
    internal void ApplyAutoAdjustWhiteBalance(bool cameraWhiteBalance, double temperature, double? tint)
    {
        if (IsHDREditing) return;
        values[(int)Parameter.Temperature] = temperature;
        if (tint is { } nextTint)
            values[(int)Parameter.Tint] = nextTint;
        CameraWhiteBalance = cameraWhiteBalance;
    }
}

public static class AutoAdjustLogic
{
    /// <summary>当前照片不支持自动调整时的原因说明；返回 null 表示支持。</summary>
    public static string? DisabledReason(string? file, Adjustments settings)
    {
        if (string.IsNullOrEmpty(file)) return null;
        if (settings.IsHDREditing)
            return Loc.Text("HDR 模式暂不支持自动调整。");
        if (settings.Processing.Version < 3)
            return Loc.Text("自动调整仅支持处理版本 v3 及以上。");
        if (PhotoInput.IsX3f(file) && settings.X3fMode == X3fMode.Legacy)
            return Loc.Text("伪红外模式暂不支持自动调整。");
        return null;
    }

    internal static AutoAdjustEstimate FromNative(in Native.AutoAdjustResultV1 native)
    {
        static double RequireFinite(float value, string name)
        {
            if (!float.IsFinite(value))
                throw new InvalidOperationException($"Non-finite auto-adjust value: {name}");
            return value;
        }

        var exposure = RequireFinite(native.ExposureEv, nameof(native.ExposureEv));
        var temperature = RequireFinite(native.Temperature, nameof(native.Temperature));
        var tint = RequireFinite(native.Tint, nameof(native.Tint));
        var asShotTemp = RequireFinite(native.AsShotTemperature, nameof(native.AsShotTemperature));
        var asShotTint = RequireFinite(native.AsShotTint, nameof(native.AsShotTint));
        var contrast = RequireFinite(native.Contrast, nameof(native.Contrast));
        var highlights = RequireFinite(native.Highlights, nameof(native.Highlights));
        var shadows = RequireFinite(native.Shadows, nameof(native.Shadows));
        var blackPoint = RequireFinite(native.BlackPoint, nameof(native.BlackPoint));
        var whitePoint = RequireFinite(native.WhitePoint, nameof(native.WhitePoint));
        var vibrance = RequireFinite(native.Vibrance, nameof(native.Vibrance));

        var wb = native.WhiteBalance switch
        {
            Native.AutoAdjustWhiteBalance.AsShot => AutoAdjustWhiteBalanceEstimate.AsShot(asShotTemp, asShotTint),
            Native.AutoAdjustWhiteBalance.Temperature => AutoAdjustWhiteBalanceEstimate.CustomTemperature(temperature, tint),
            Native.AutoAdjustWhiteBalance.Relative => AutoAdjustWhiteBalanceEstimate.Relative(temperature, tint),
            _ => AutoAdjustWhiteBalanceEstimate.Unavailable,
        };

        return new AutoAdjustEstimate(
            exposure,
            wb,
            contrast,
            highlights,
            shadows,
            blackPoint,
            whitePoint,
            vibrance);
    }

    /// <summary>仅把自动调整结果写入八个基础普通滑杆，不动配方、外观、曲线、蒙版、裁切、降噪、锐化等其余项。</summary>
    public static Adjustments ApplyingAutoAdjust(AutoAdjustEstimate estimate, Adjustments current, bool isRaw)
    {
        static double CleanZero(double value) => value == 0.0 ? 0.0 : value;
        // 与 Mac Swift Double.rounded() 一致：向远离零方向四舍五入。
        static double RoundAway(double value) =>
            double.IsFinite(value) ? Math.Round(value, MidpointRounding.AwayFromZero) : 0.0;
        static double Round2(double value) => CleanZero(RoundAway(value * 100.0) / 100.0);

        var next = current.Clone();

        var expSpec = ParameterSpec.All[(int)Parameter.Exposure];
        next.Set(Parameter.Exposure, Math.Clamp(Round2(estimate.Exposure), expSpec.Min, expSpec.Max));

        // 对比度：核心输出界面增量（0 为不变），模型存 1 + 增量。
        var contrastSpec = ParameterSpec.All[(int)Parameter.Contrast];
        next.Set(Parameter.Contrast, Math.Clamp(Round2(1.0 + estimate.Contrast), contrastSpec.Min, contrastSpec.Max));

        // 高光：核心输出界面方向（负值压暗），模型取反存储。
        var highlightsSpec = ParameterSpec.All[(int)Parameter.Highlights];
        next.Set(Parameter.Highlights, Math.Clamp(Round2(-estimate.Highlights), highlightsSpec.Min, highlightsSpec.Max));

        var shadowsSpec = ParameterSpec.All[(int)Parameter.Shadows];
        next.Set(Parameter.Shadows, Math.Clamp(Round2(estimate.Shadows), shadowsSpec.Min, shadowsSpec.Max));

        // 黑场、白场、自然饱和度：核心输出 -1..1，ToneControlsSettings 存 -100..100。
        next.SetTone(ToneControlParameter.BlackPoint, Math.Clamp(CleanZero(RoundAway(estimate.BlackPoint * 100.0)), -100.0, 100.0));
        next.SetTone(ToneControlParameter.WhitePoint, Math.Clamp(CleanZero(RoundAway(estimate.WhitePoint * 100.0)), -100.0, 100.0));
        next.SetTone(ToneControlParameter.Vibrance, Math.Clamp(CleanZero(RoundAway(estimate.Vibrance * 100.0)), -100.0, 100.0));

        var tempSpec = ParameterSpec.All[(int)Parameter.Temperature];
        var tintSpec = ParameterSpec.All[(int)Parameter.Tint];

        switch (estimate.WhiteBalance.Kind)
        {
            case AutoAdjustWhiteBalanceKind.Unavailable:
                break;

            case AutoAdjustWhiteBalanceKind.AsShot:
                if (isRaw)
                {
                    if (next.AsShot is { } camera)
                    {
                        next.ApplyAutoAdjustWhiteBalance(
                            cameraWhiteBalance: true,
                            temperature: Math.Clamp(camera.Temperature, tempSpec.Min, tempSpec.Max),
                            tint: next.IsLegacyMasterRecipeActive
                                ? null
                                : Math.Clamp(camera.Tint, tintSpec.Min, tintSpec.Max));
                    }
                    else
                    {
                        var temp = estimate.WhiteBalance.Temperature > 0
                            ? Math.Clamp(RoundAway(estimate.WhiteBalance.Temperature), tempSpec.Min, tempSpec.Max)
                            : next[Parameter.Temperature];
                        double? tint = next.IsLegacyMasterRecipeActive
                            ? null
                            : Math.Clamp(CleanZero(RoundAway(estimate.WhiteBalance.Tint)), tintSpec.Min, tintSpec.Max);
                        next.ApplyAutoAdjustWhiteBalance(cameraWhiteBalance: true, temperature: temp, tint: tint);
                    }
                }
                break;

            case AutoAdjustWhiteBalanceKind.Temperature:
                if (isRaw)
                {
                    var clampedTemp = Math.Clamp(RoundAway(estimate.WhiteBalance.Temperature), tempSpec.Min, tempSpec.Max);
                    double? clampedTint = next.IsLegacyMasterRecipeActive
                        ? null
                        : Math.Clamp(CleanZero(RoundAway(estimate.WhiteBalance.Tint)), tintSpec.Min, tintSpec.Max);
                    next.ApplyAutoAdjustWhiteBalance(cameraWhiteBalance: false, temperature: clampedTemp, tint: clampedTint);
                }
                break;

            case AutoAdjustWhiteBalanceKind.Relative:
                if (!isRaw && !next.IsLegacyMasterRecipeActive)
                {
                    var (tintMin, tintMax) = DisplayV5RelativeWhiteBalance.UsesRelativeSlider(next, isRaw: false)
                        ? (DisplayV5RelativeWhiteBalance.SliderMin, DisplayV5RelativeWhiteBalance.SliderMax)
                        : (tintSpec.Min, tintSpec.Max);
                    var clampedTemp = Math.Clamp(RoundAway(estimate.WhiteBalance.Temperature), tempSpec.Min, tempSpec.Max);
                    var clampedTint = Math.Clamp(CleanZero(RoundAway(estimate.WhiteBalance.Tint)), tintMin, tintMax);
                    next.ApplyAutoAdjustWhiteBalance(cameraWhiteBalance: true, temperature: clampedTemp, tint: clampedTint);
                }
                break;
        }

        return next;
    }
}
