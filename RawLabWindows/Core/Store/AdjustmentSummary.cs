using System.Globalization;
using System.Text.Json;
using F = RawLab.Windows.AdjustmentField;
using static RawLab.Windows.AdjustmentPayload;

namespace RawLab.Windows;

internal sealed class AdjustmentSummary
{
    internal sealed record Group(string ID, IReadOnlyList<F> Fields);
    private readonly AdjustmentPayload payload;
    private readonly bool hideAnalog;
    private readonly CultureInfo culture;
    private readonly Func<string, string> text;
    private static readonly IReadOnlyList<F> fieldOrder = FieldOrder();

    internal AdjustmentSummary(AdjustmentPayload payload, CultureInfo? culture = null, Func<string, string>? text = null, bool? analogAvailable = null)
    {
        this.payload = payload; hideAnalog = !(analogAvailable ?? AnalogBridge.IsAvailable); this.culture = culture ?? CultureInfo.GetCultureInfo(Loc.Language); this.text = text ?? Loc.Text;
    }

    internal IReadOnlyList<Group> Groups => new[] { "looks", "light", "color", "effects", "detail", "geometry" }
        .Select(id => new Group(id, fieldOrder.Where(field => field.Group() == id && VisibleFields.Contains(field)).ToArray()))
        .Where(group => group.Fields.Count > 0).ToArray();
    private IReadOnlySet<F> VisibleFields => hideAnalog ? payload.Fields.Where(field => !AdjustmentFields.Analog.Contains(field)).ToHashSet() : payload.Fields;
    internal int FieldCount => VisibleFields.Count;
    internal int Count => FieldCount + (payload.LocalMasks != null ? 1 : 0) + (payload.SpotHeal != null ? 1 : 0) + (payload.CaptureSharpening != null ? 1 : 0);
    internal bool IncludesGeometry => VisibleFields.Any(field => field.Group() == "geometry");
    internal bool IncludesMasks => payload.LocalMasks != null;
    internal bool IncludesHeal => payload.SpotHeal != null;
    internal bool IncludesCaptureSharpening => payload.CaptureSharpening != null;
    internal string MasksText => Format("{0} 个图层", payload.LocalMasks?.Layers.Count ?? 0);
    internal string HealText => Format("{0} 处", payload.SpotHeal?.Items.Count ?? 0);
    internal string? CaptureSharpeningText => FormatCaptureSharpeningText(payload.CaptureSharpening);
    internal string? RecipeNote => payload.Source.Recipe is { } recipe
        ? Format("以下为配方逻辑值；强度为 {0}。部分范围会按此强度换算。", NumberText(recipe.Strength * 100) + "%") : null;

    internal string ValueText(F field, Func<string, string, string?>? lookName = null)
    {
        if (payload[field] is not { } value) return "";
        var number = Number(value) ?? 0;
        return field switch {
            F.Look => LookText(value, lookName),
            F.HdrLook => HDRLookValue(value) is { Name: { } name } look
                ? name + " · " + Percent(look.Strength, false) : text("中性"),
            F.HdrCameraDevelopment => HDRCameraValue(value) is { } camera ? CameraText(camera) : "",
            F.Strength => NumberText(number * 100) + "%",
            F.OpticalDiffusion => OpticalDiffusionText(value),
            F.FilmEmulsion => FilmEmulsionText(value),
            F.Exposure => NumberText(number, 2, true) + " EV",
            F.ExposureMode => text(Text(value) switch { "scene" => "场景", "preview_display" => "匹配内嵌预览", "preview" => "匹配内嵌预览（旧版）", _ => "传感器基准" }),
            F.Contrast or F.Saturation => Percent(number - 1, true),
            F.Highlights => Percent(-number, true),
            F.Shadows or F.SCurve => Percent(number, true),
            F.BlackPoint or F.WhitePoint or F.Vibrance or F.Clarity or F.Dehaze or F.Texture => NumberText(number, signed: true) + "%",
            F.HdrTemperature => NumberText(number) + " K（" + text("相对白平衡") + "）",
            F.HdrPeakLimit => number == 0 ? text("不限") : NumberText(number, signed: true) + " EV",
            F.HdrSDRExposure => NumberText(number, signed: true, minimum: 2) + " EV",
            F.HdrSDRContrast or F.HdrSDRSaturation => NumberText(number, signed: true) + "%",
            F.HdrTint => NumberText(number, signed: true) + "（" + text("相对白平衡") + "）",
            F.WhiteBalanceMode => text(Text(value) switch { "camera" => "相机白平衡（按目标照片）", "temperature" => "自定义", "relative" => "相对白平衡", _ => "不适用" }),
            F.Temperature or F.Tint => Null(value)
                ? text(Text(payload[F.WhiteBalanceMode]) == "camera" ? "相机白平衡（按目标照片）" : "不适用")
                : UsesDisplayV5RelativeWb
                    ? (field == F.Temperature
                        ? DisplayV5RelativeWhiteBalance.FormattedSlider(DisplayV5RelativeWhiteBalance.SliderFromKelvin(number), culture)
                        : NumberText(DisplayV5RelativeWhiteBalance.ClampedTint(number), signed: true))
                    : NumberText(number, signed: field == F.Tint) + (field == F.Temperature ? " K" : ""),
            F.Curve => CurveText(value),
            F.CurveApplyToLuminosity or F.BwEnabled or F.SharpeningLuminanceV2 => text(Boolean(value) == true ? "开启" : "停用"),
            F.CalibrationShadowTint or F.CalibrationRedHue or F.CalibrationRedSaturation or
            F.CalibrationGreenHue or F.CalibrationGreenSaturation or
            F.CalibrationBlueHue or F.CalibrationBlueSaturation or F.HalationHue => NumberText(number, signed: true),
            F.PointColor => PointColorValue(value) is { Swatches.Count: > 0 } pcVal
                ? NumberText(pcVal.Swatches.Count) + " " + text("色板") : text("停用"),
            F.SelectiveColor => text(SelectiveColorValue(value)?.Method == SelectiveColorMethod.Absolute ? "绝对" : "相对"),
            F.BwMixer => BwMixerValue(value) is { } mx && mx.AsMap().Values.Count(v => v != 0) > 0
                ? NumberText(mx.AsMap().Values.Count(v => v != 0)) : text("停用"),
            F.GrainToneCurve => text(Text(value) == "negative_asymmetric" ? "负片非对称" : "传统曲线"),
            F.GrainFormatPreset => text(Text(value) switch { "135" => "135 胶片", "120" => "120 中画幅", _ => "自定义" }),
            F.SharpeningRadius => NumberText(number) + " px",
            F.SharpeningDetail or F.SharpeningMasking or
            F.HalationAmount or F.HalationThreshold or F.HalationRadius or
            F.BloomAmount or F.BloomThreshold or F.BloomRadius => NumberText(number) + "%",
            F.LensDefringePurpleAmount or F.LensDefringePurpleHue or
            F.LensDefringeGreenAmount or F.LensDefringeGreenHue => NumberText(number),
            F.CurveParametric => ParametricText(value),
            F.GradingShadows or F.GradingMidtones or F.GradingHighlights or F.GradingGlobal => GradingText(value),
            F.GradingBlending => NumberText(number) + "%",
            F.GradingBalance => NumberText(number, signed: true),
            F.VignetteAmount or F.VignetteRoundness => NumberText(number, signed: true),
            F.PerspectiveHorizontal or F.PerspectiveVertical => NumberText(number * 100, signed: true),
            F.VignetteMidpoint or F.VignetteFeather or F.VignetteHighlights or F.GrainAmount or F.GrainSize or F.GrainRoughness or F.RawDenoise or F.PostRGBDenoise => NumberText(number),
            F.ChromaDenoise => Null(value) ? text("默认降噪设置") : text((int)number switch { 0 => "停用", 1 => "细节优先", _ => "去噪优先" }),
            F.WaveletDenoise => WaveletText(value),
            F.Sharpening => Percent(number, false),
            F.CropX or F.CropY or F.CropWidth or F.CropHeight => NumberText(number * 100) + "%",
            F.QuarterTurns => NumberText(number * 90) + "°",
            F.FlipHorizontal or F.FlipVertical or F.LensDistortion or F.LensTCA or F.LensVignetting or F.LensAutoCrop => text(Boolean(value) == true ? "开启" : "停用"),
            F.Straighten => NumberText(number, signed: true) + "°",
            F.LensProfile => Null(value) ? text("自动（按目标照片）") : Text(value) == "__rawlab_manual_selection_required__" ? text("待选择的镜头配置") : Text(value) ?? "",
            _ => NumberText(number, signed: true)
        };
    }

    private bool UsesDisplayV5RelativeWb =>
        payload[F.WhiteBalanceMode] is { } mode && Text(mode) == "relative" &&
        DisplayV5RelativeWhiteBalance.UsesRelativeSlider(payload.Source.IsRaw, payload.Source.IsHDR, payload.Source.ProcessingVersion);

    private string CameraText(HDRCameraDevelopmentSettings camera)
    {
        var whiteBalance = camera.CustomWhiteBalance ? NumberText(camera.Temperature) + " K · " + text("色调") + " " +
            NumberText(camera.Tint,signed:true) : text("相机白平衡（按目标照片）");
        var exposure = text(camera.SensorExposure ? "传感器基准" : "场景");
        var denoise = camera.FbddLevel == 0 ? text("关闭") : $"FBDD {camera.FbddLevel}";
        return string.Join(" · ",whiteBalance,exposure,denoise);
    }

    private string OpticalDiffusionText(JsonElement value)
    {
        if (Null(value) || value.ValueKind != JsonValueKind.Object ||
            !value.TryGetProperty("enabled", out var en) || Boolean(en) != true)
            return text("停用");
        var family = value.TryGetProperty("family", out var f) ? (Text(f) ?? "Shadow-Retaining Mist") : "Shadow-Retaining Mist";
        var preset = value.TryGetProperty("preset", out var p) ? (Text(p) ?? "Light 1/4") : "Light 1/4";
        var intensity = value.TryGetProperty("intensity", out var i) ? (Number(i) ?? 1.0) : 1.0;
        return family + " · " + preset + " · " + Percent(intensity, false);
    }

    private string FilmEmulsionText(JsonElement value)
    {
        if (Null(value) || value.ValueKind != JsonValueKind.Object ||
            !value.TryGetProperty("enabled", out var en) || Boolean(en) != true)
            return text("停用");
        var stock = value.TryGetProperty("stock", out var s) ? (Text(s) ?? "Portra 160") : "Portra 160";
        var fmt = value.TryGetProperty("format", out var f) ? (Text(f) ?? "35mm") : "35mm";
        var strength = value.TryGetProperty("strength", out var st) ? (Number(st) ?? 1.0) : 1.0;
        return stock + " · " + fmt + " · " + Percent(strength, false);
    }

    private string LookText(JsonElement value, Func<string, string, string?>? lookName)
    {
        var kind = value.GetProperty("kind").GetString()!;
        if (kind == "neutral") return text("中性");
        var id = value.GetProperty("id").GetString()!;
        var type = text(kind switch { "builtin" => "内置", "managed" => "已保存", "recipe" => "配方", _ => "配方 LUT" });
        var name = lookName?.Invoke(kind, id);
        return type + " · " + (!string.IsNullOrEmpty(name) ? name : id + " · " + text("外观不可用。"));
    }

    private string CurveText(JsonElement value)
    {
        string Shape(JsonElement shape) {
            if (shape.GetProperty("mode").GetString() != "custom") return text("S 曲线");
            var points = shape.GetProperty("points").EnumerateArray().ToArray();
            return Format("多点曲线（{0} 个控制点）", points.Length) + "：" + string.Join(" · ",
                points.Select(point => NumberText(point[0].GetDouble(), 2) + " → " + NumberText(point[1].GetDouble(), 2)));
        }
        var parts = new List<string> { Shape(value) };
        if (value.TryGetProperty("channels", out var channels)) foreach (var name in new[] { "red", "green", "blue" }) {
            if (channels.TryGetProperty(name, out var shape) && shape.GetProperty("mode").GetString() == "custom")
                parts.Add(char.ToUpperInvariant(name[0]) + " · " + Shape(shape));
        }
        return string.Join("\n", parts);
    }

    private string ParametricText(JsonElement value) => string.Join(" · ",
        text("高光") + " " + NumberText(value.GetProperty("highlights").GetDouble(), signed: true),
        text("亮部") + " " + NumberText(value.GetProperty("lights").GetDouble(), signed: true),
        text("暗部") + " " + NumberText(value.GetProperty("darks").GetDouble(), signed: true),
        text("阴影") + " " + NumberText(value.GetProperty("shadows").GetDouble(), signed: true));

    private string GradingText(JsonElement value)
    {
        var summary = text("色相") + " " + NumberText(value.GetProperty("hue").GetDouble()) + "° · " +
            text("饱和度") + " " + NumberText(value.GetProperty("saturation").GetDouble()) + "%";
        if (value.TryGetProperty("luminance", out var lum) && Number(lum) is { } l && l != 0)
            summary += " · " + text("明亮度") + " " + NumberText(l, signed: true);
        return summary;
    }

    private string WaveletText(JsonElement value)
    {
        if (Null(value)) return text("默认降噪设置");
        var luma = value.GetProperty("luma").GetDouble();
        var chroma = value.GetProperty("chroma").GetDouble();
        var coarse = value.GetProperty("coarse").GetDouble();
        var preset = text(DenoiseSettings.IsLightPreset(luma, chroma, coarse)
            ? "轻微"
            : value.GetProperty("preset").GetString() switch { "detail" => "细节优先", "clean" => "去噪优先", _ => "自定义" });
        return text(value.GetProperty("enabled").GetBoolean() ? "开启" : "停用") + " · " +
            text("亮度降噪") + " " + NumberText(luma) + " · " +
            text("色彩降噪") + " " + NumberText(chroma) + " · " +
            text("粗色斑抑制") + " " + NumberText(coarse) + " · " + preset;
    }

    private string? FormatCaptureSharpeningText(CaptureSharpeningSettings? settings)
    {
        if (settings == null) return null;
        if (!settings.Enabled) return text("停用");
        var radiusText = settings.RadiusMode == CaptureSharpeningRadiusMode.Auto
            ? text("自动")
            : NumberText(settings.Radius, minimum: 2) + " px";
        var parts = new List<string> { radiusText };
        if (settings.ThresholdMode == CaptureSharpeningThresholdMode.Manual)
            parts.Add(text("阈值") + " " + NumberText(settings.Threshold));
        if (settings.HasFineAdjustmentsModified)
            parts.Add($"{settings.Iterations}×");
        return string.Join(" · ", parts);
    }

    private string Percent(double value, bool signed) => NumberText(value * 100, signed: signed) + "%";
    private string Format(string key, params object[] arguments) => string.Format(culture, text(key), arguments);
    private string NumberText(double value, int minimum = 0, bool signed = false)
    {
        var threshold = minimum > 0 ? Math.Pow(10, -minimum - 1) : 0.0000001;
        var normalized = Math.Abs(value) < threshold ? 0 : value;
        var rounded = Math.Round(normalized, 2, MidpointRounding.AwayFromZero);
        return (signed && normalized > 0 ? "+" : "") + rounded.ToString(minimum == 2 ? "0.00" : "0.##", culture);
    }

    private static IReadOnlyList<F> FieldOrder()
    {
        var fields = Enum.GetValues<F>().ToList();
        void MoveAfter(F anchor, params F[] moved) {
            foreach (var field in moved) fields.Remove(field);
            fields.InsertRange(fields.IndexOf(anchor) + 1, moved);
        }
        MoveAfter(F.Strength, F.OpticalDiffusion, F.FilmEmulsion);
        MoveAfter(F.SCurve, F.Curve, F.CurveApplyToLuminosity, F.CurveParametric, F.BlackPoint, F.WhitePoint, F.Vibrance,
            F.GradingShadows, F.GradingMidtones, F.GradingHighlights, F.GradingGlobal, F.GradingBlending, F.GradingBalance,
            F.CalibrationShadowTint, F.CalibrationRedHue, F.CalibrationRedSaturation,
            F.CalibrationGreenHue, F.CalibrationGreenSaturation,
            F.CalibrationBlueHue, F.CalibrationBlueSaturation,
            F.PointColor, F.SelectiveColor, F.BwEnabled, F.BwMixer);
        MoveAfter(F.Saturation, F.HdrTemperature, F.HdrTint);
        MoveAfter(F.GrainAmount, F.Clarity, F.Dehaze, F.Texture);
        MoveAfter(F.GrainRoughness, F.GrainToneCurve, F.GrainFormatPreset,
            F.HalationAmount, F.HalationThreshold, F.HalationRadius, F.HalationHue,
            F.BloomAmount, F.BloomThreshold, F.BloomRadius);
        MoveAfter(F.Sharpening, F.SharpeningLuminanceV2, F.SharpeningRadius, F.SharpeningDetail, F.SharpeningMasking);
        MoveAfter(F.LensProfile, F.LensDefringePurpleAmount, F.LensDefringePurpleHue, F.LensDefringeGreenAmount, F.LensDefringeGreenHue);
        return fields;
    }
}
