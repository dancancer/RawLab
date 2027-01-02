using System.Collections.ObjectModel;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

public enum AdjustmentField
{
    Look,
    Strength,
    Exposure,
    ExposureMode,
    Contrast,
    Highlights,
    Shadows,
    SCurve,
    WhiteBalanceMode,
    Temperature,
    Tint,
    Saturation,
    HslHueRed,
    HslHueOrange,
    HslHueYellow,
    HslHueGreen,
    HslHueAqua,
    HslHueBlue,
    HslHuePurple,
    HslHueMagenta,
    HslSaturationRed,
    HslSaturationOrange,
    HslSaturationYellow,
    HslSaturationGreen,
    HslSaturationAqua,
    HslSaturationBlue,
    HslSaturationPurple,
    HslSaturationMagenta,
    HslLightnessRed,
    HslLightnessOrange,
    HslLightnessYellow,
    HslLightnessGreen,
    HslLightnessAqua,
    HslLightnessBlue,
    HslLightnessPurple,
    HslLightnessMagenta,
    VignetteAmount,
    VignetteMidpoint,
    VignetteRoundness,
    VignetteFeather,
    VignetteHighlights,
    GrainAmount,
    GrainSize,
    GrainRoughness,
    Sharpening,
    RawDenoise,
    PostRGBDenoise,
    ChromaDenoise,
    WaveletDenoise,
    CropX,
    CropY,
    CropWidth,
    CropHeight,
    QuarterTurns,
    FlipHorizontal,
    FlipVertical,
    Straighten,
    PerspectiveHorizontal,
    PerspectiveVertical,
    LensDistortion,
    LensTCA,
    LensVignetting,
    LensAutoCrop,
    LensProfile,
    BlackPoint,
    WhitePoint,
    Vibrance,
    GradingShadows, GradingMidtones, GradingHighlights,
    Curve, Clarity, Dehaze, HdrTemperature, HdrTint,
    HdrPeakLimit, HdrSDRExposure, HdrSDRContrast, HdrSDRSaturation, HdrLook, HdrCameraDevelopment,
    CurveApplyToLuminosity, CurveParametric, GradingGlobal, GradingBlending, GradingBalance,
    CalibrationShadowTint, CalibrationRedHue, CalibrationRedSaturation,
    CalibrationGreenHue, CalibrationGreenSaturation, CalibrationBlueHue, CalibrationBlueSaturation,
    PointColor, SelectiveColor, BwEnabled, BwMixer, Texture,
    SharpeningLuminanceV2, SharpeningRadius, SharpeningDetail, SharpeningMasking,
    LensDefringePurpleAmount, LensDefringePurpleHue, LensDefringeGreenAmount, LensDefringeGreenHue,
    HalationAmount, HalationThreshold, HalationRadius, HalationHue,
    BloomAmount, BloomThreshold, BloomRadius, GrainToneCurve, GrainFormatPreset,
    OpticalDiffusion, FilmEmulsion
}

public static class AdjustmentFields
{
    private static readonly string[] ids = [
        "looks.reference",
        "looks.strength",
        "light.exposure",
        "light.exposure_mode",
        "light.contrast",
        "light.highlights",
        "light.shadows",
        "light.s_curve",
        "color.white_balance.mode",
        "color.white_balance.temperature_kelvin",
        "color.white_balance.tint",
        "color.saturation",
        "color.hsl.hue.red",
        "color.hsl.hue.orange",
        "color.hsl.hue.yellow",
        "color.hsl.hue.green",
        "color.hsl.hue.aqua",
        "color.hsl.hue.blue",
        "color.hsl.hue.purple",
        "color.hsl.hue.magenta",
        "color.hsl.saturation.red",
        "color.hsl.saturation.orange",
        "color.hsl.saturation.yellow",
        "color.hsl.saturation.green",
        "color.hsl.saturation.aqua",
        "color.hsl.saturation.blue",
        "color.hsl.saturation.purple",
        "color.hsl.saturation.magenta",
        "color.hsl.lightness.red",
        "color.hsl.lightness.orange",
        "color.hsl.lightness.yellow",
        "color.hsl.lightness.green",
        "color.hsl.lightness.aqua",
        "color.hsl.lightness.blue",
        "color.hsl.lightness.purple",
        "color.hsl.lightness.magenta",
        "effects.vignette.amount",
        "effects.vignette.midpoint",
        "effects.vignette.roundness",
        "effects.vignette.feather",
        "effects.vignette.highlights",
        "effects.grain.amount",
        "effects.grain.size",
        "effects.grain.roughness",
        "detail.sharpening",
        "detail.denoise.raw_level",
        "detail.denoise.post_rgb",
        "detail.denoise.chroma_mode",
        "detail.denoise.wavelet",
        "geometry.crop.x",
        "geometry.crop.y",
        "geometry.crop.width",
        "geometry.crop.height",
        "geometry.quarter_turns",
        "geometry.flip_horizontal",
        "geometry.flip_vertical",
        "geometry.straighten_degrees",
        "geometry.perspective.horizontal",
        "geometry.perspective.vertical",
        "geometry.lens.distortion",
        "geometry.lens.tca",
        "geometry.lens.vignetting",
        "geometry.lens.auto_crop",
        "geometry.lens.profile_id",
        "tone.black_point",
        "tone.white_point",
        "color.vibrance",
        "color.grading.shadows", "color.grading.midtones", "color.grading.highlights",
        "light.curve", "effects.clarity", "effects.dehaze", "hdr.relative_temperature", "hdr.relative_tint",
        "hdr.peak_limit_ev", "hdr.sdr_exposure_ev", "hdr.sdr_contrast", "hdr.sdr_saturation", "hdr.look", "hdr.camera_development",
        "light.curve.apply_to_luminosity", "light.curve.parametric",
        "color.grading.global", "color.grading.blending", "color.grading.balance",
        "color.calibration.shadow_tint", "color.calibration.red_hue", "color.calibration.red_saturation",
        "color.calibration.green_hue", "color.calibration.green_saturation",
        "color.calibration.blue_hue", "color.calibration.blue_saturation",
        "color.point_color", "color.selective_color", "color.bw.enabled", "color.bw.mixer", "effects.texture",
        "detail.sharpening.luminance_v2", "detail.sharpening.radius", "detail.sharpening.detail", "detail.sharpening.masking",
        "geometry.lens.defringe_purple_amount", "geometry.lens.defringe_purple_hue",
        "geometry.lens.defringe_green_amount", "geometry.lens.defringe_green_hue",
        "effects.halation.amount", "effects.halation.threshold", "effects.halation.radius", "effects.halation.hue",
        "effects.bloom.amount", "effects.bloom.threshold", "effects.bloom.radius",
        "effects.grain.tone_curve", "effects.grain.format_preset",
        "looks.optical_diffusion", "looks.film_emulsion"
    ];
    public static readonly IReadOnlyList<AdjustmentField> All = Array.AsReadOnly(
        Enum.GetValues<AdjustmentField>().Where(field => !field.IsHDROnly()).ToArray());
    public static AdjustmentFieldDefinition Spec(this AdjustmentField field) => AdjustmentFieldSpec.RequireById(field.ID());
    public static string ID(this AdjustmentField field) => ids[(int)field];
    public static string Group(this AdjustmentField field) => field.Spec().Group;
    public static ColorGradingZone? GradingZone(this AdjustmentField field) => field switch {
        AdjustmentField.GradingShadows => ColorGradingZone.Shadows, AdjustmentField.GradingMidtones => ColorGradingZone.Midtones,
        AdjustmentField.GradingHighlights => ColorGradingZone.Highlights, _ => null
    };
    public static int? HslIndex(this AdjustmentField field) => field is >= AdjustmentField.HslHueRed and <= AdjustmentField.HslLightnessMagenta
        ? (int)field - (int)AdjustmentField.HslHueRed : null;
    public static AdjustmentField Parse(string id) => Array.IndexOf(ids, id) is var index && index >= 0
        ? (AdjustmentField)index : throw new AdjustmentTransferException(AdjustmentFailure.InvalidPayload, id);
    public static bool IsHDRRelative(this AdjustmentField field) => field.Spec().Protocol.IsHdrRelative;
    public static bool IsHDRRendition(this AdjustmentField field) => field.Spec().Protocol.IsHdrRendition;
    public static bool IsHDROnly(this AdjustmentField field) => field.Spec().Protocol.IsHdrOnly;
    public static readonly IReadOnlySet<AdjustmentField> Common = All.Where(f => f.Group() != "geometry").ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> Analog = new HashSet<AdjustmentField> {
        AdjustmentField.OpticalDiffusion, AdjustmentField.FilmEmulsion
    };
    public static IReadOnlySet<AdjustmentField> Visible(IReadOnlySet<AdjustmentField> fields, bool analogAvailable) =>
        analogAvailable || !fields.Overlaps(Analog) ? fields : fields.Where(f => !Analog.Contains(f)).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRCommon = new HashSet<AdjustmentField> {
        AdjustmentField.Exposure, AdjustmentField.Contrast, AdjustmentField.Highlights, AdjustmentField.Shadows,
        AdjustmentField.Saturation, AdjustmentField.HdrTemperature, AdjustmentField.HdrTint
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRGeometry = new HashSet<AdjustmentField> {
        AdjustmentField.CropX, AdjustmentField.CropY, AdjustmentField.CropWidth, AdjustmentField.CropHeight,
        AdjustmentField.QuarterTurns, AdjustmentField.FlipHorizontal, AdjustmentField.FlipVertical,
        AdjustmentField.Straighten, AdjustmentField.PerspectiveHorizontal, AdjustmentField.PerspectiveVertical
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRTone = new HashSet<AdjustmentField> {
        AdjustmentField.BlackPoint, AdjustmentField.WhitePoint, AdjustmentField.SCurve, AdjustmentField.Curve
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRV1Supported = HDRCommon.Concat(HDRGeometry).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRV2Supported = HDRV1Supported.Concat(HDRTone).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRColor = All.Where(field =>
        field == AdjustmentField.Vibrance || field.HslIndex() != null || field.GradingZone() != null).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRV3Supported = HDRV2Supported.Concat(HDRColor).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRRendition = Enum.GetValues<AdjustmentField>()
        .Where(field => field.IsHDRRendition()).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDREffects = All
        .Where(field => field is >= AdjustmentField.VignetteAmount and <= AdjustmentField.GrainRoughness).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRDetail = new HashSet<AdjustmentField> {
        AdjustmentField.Sharpening, AdjustmentField.Clarity, AdjustmentField.Dehaze, AdjustmentField.PostRGBDenoise
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRV4Supported = HDRV3Supported.Concat(HDRRendition).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRV5Supported = HDRV4Supported.Concat(HDREffects).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRV6Supported = HDRV5Supported.Concat(HDRDetail).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRSupported = HDRV6Supported.Append(AdjustmentField.HdrLook).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> HDRV9ToneExtensions = new HashSet<AdjustmentField> {
        AdjustmentField.CurveApplyToLuminosity, AdjustmentField.CurveParametric
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRV9ColorExtensions = new HashSet<AdjustmentField> {
        AdjustmentField.GradingGlobal, AdjustmentField.GradingBlending, AdjustmentField.GradingBalance
    };
    public static readonly IReadOnlySet<AdjustmentField> HDRV9Supported = HDRSupported
        .Concat(HDRV9ToneExtensions).Concat(HDRV9ColorExtensions).ToHashSet();
    internal static IReadOnlySet<AdjustmentField> HDRTransferFields(bool cameraRaw) =>
        cameraRaw ? HDRV9Supported.Append(AdjustmentField.HdrCameraDevelopment).ToHashSet() : HDRV9Supported;
    public static IReadOnlySet<AdjustmentField> HDRSupportedFor(int version) => version switch {
        1 => HDRV1Supported, 2 => HDRV2Supported, 3 => HDRV3Supported, 4 => HDRV4Supported,
        5 => HDRV5Supported, 6 => HDRV6Supported, 7 or 8 => HDRSupported, 9 or 10 => HDRV9Supported,
        _ => throw new ArgumentOutOfRangeException(nameof(version))
    };
    public static readonly IReadOnlySet<AdjustmentField> WhiteBalance = new HashSet<AdjustmentField> { AdjustmentField.WhiteBalanceMode, AdjustmentField.Temperature, AdjustmentField.Tint };
    public static readonly IReadOnlySet<AdjustmentField> Lens = new HashSet<AdjustmentField> { AdjustmentField.LensDistortion, AdjustmentField.LensTCA, AdjustmentField.LensVignetting, AdjustmentField.LensAutoCrop, AdjustmentField.LensProfile };
    public static readonly IReadOnlySet<AdjustmentField> Defringe = new HashSet<AdjustmentField> {
        AdjustmentField.LensDefringePurpleAmount, AdjustmentField.LensDefringePurpleHue,
        AdjustmentField.LensDefringeGreenAmount, AdjustmentField.LensDefringeGreenHue
    };
    public static readonly IReadOnlySet<AdjustmentField> Denoise = new HashSet<AdjustmentField> { AdjustmentField.RawDenoise, AdjustmentField.PostRGBDenoise, AdjustmentField.ChromaDenoise, AdjustmentField.WaveletDenoise };
    public static readonly IReadOnlySet<AdjustmentField> RecipeDependencies = new[] { AdjustmentField.Look, AdjustmentField.Strength, AdjustmentField.Exposure,
        AdjustmentField.Contrast, AdjustmentField.Highlights, AdjustmentField.Shadows, AdjustmentField.Saturation }
        .Concat(WhiteBalance).Concat(All.Where(f => f.HslIndex() != null)).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> RefinementScalars = new HashSet<AdjustmentField> {
        AdjustmentField.SCurve, AdjustmentField.BlackPoint, AdjustmentField.WhitePoint, AdjustmentField.Vibrance, AdjustmentField.Clarity, AdjustmentField.Dehaze };
    public static readonly IReadOnlySet<AdjustmentField> RefinementObjects = new HashSet<AdjustmentField> {
        AdjustmentField.Curve, AdjustmentField.GradingShadows, AdjustmentField.GradingMidtones, AdjustmentField.GradingHighlights };
    public static readonly IReadOnlySet<AdjustmentField> V5SignedScalars = new HashSet<AdjustmentField> {
        AdjustmentField.Texture, AdjustmentField.CalibrationShadowTint, AdjustmentField.CalibrationRedHue,
        AdjustmentField.CalibrationRedSaturation, AdjustmentField.CalibrationGreenHue, AdjustmentField.CalibrationGreenSaturation,
        AdjustmentField.CalibrationBlueHue, AdjustmentField.CalibrationBlueSaturation
    };
    public static readonly IReadOnlySet<AdjustmentField> V5UnsignedScalars = new HashSet<AdjustmentField> {
        AdjustmentField.HalationAmount, AdjustmentField.BloomAmount, AdjustmentField.GrainAmount
    };
    public static readonly IReadOnlySet<AdjustmentField> V5RefinementScalars = V5SignedScalars.Concat(V5UnsignedScalars).ToHashSet();
    public static readonly IReadOnlySet<AdjustmentField> V5ConfigFields = new HashSet<AdjustmentField> {
        AdjustmentField.CurveApplyToLuminosity, AdjustmentField.GradingBlending, AdjustmentField.GradingBalance,
        AdjustmentField.HalationThreshold, AdjustmentField.HalationRadius, AdjustmentField.HalationHue,
        AdjustmentField.BloomThreshold, AdjustmentField.BloomRadius,
        AdjustmentField.GrainSize, AdjustmentField.GrainRoughness, AdjustmentField.GrainToneCurve, AdjustmentField.GrainFormatPreset
    };
    public static readonly IReadOnlySet<AdjustmentField> V6BaseRecipeDependencies = new[] { AdjustmentField.Look, AdjustmentField.Strength,
        AdjustmentField.Contrast, AdjustmentField.Saturation }
        .Concat(All.Where(f => f.HslIndex() != null)).ToHashSet();
    public static IReadOnlySet<AdjustmentField> DependenciesForRecipe(int version)
    {
        var deps = (version >= 6 ? V6BaseRecipeDependencies : RecipeDependencies).ToHashSet();
        if (version >= 4) { deps.UnionWith(RefinementScalars); deps.UnionWith(RefinementObjects); }
        if (version >= 5) { deps.UnionWith(V5RefinementScalars); deps.UnionWith(V5ConfigFields); deps.Add(AdjustmentField.SelectiveColor); }
        return deps;
    }
    public static (double Min, double Max)? Range(this AdjustmentField field)
    {
        var proto = field.Spec().Protocol;
        if (proto.Nullable || (proto.ValueType != AdjustmentProtocolValueType.Number && field != AdjustmentField.QuarterTurns))
            return null;
        return proto.Range;
    }
}

public enum AdjustmentFailure { InvalidPayload, UnsupportedVersion, EmptyScope, Draft, Incompatible, MissingLook, Unrepresentable }
public sealed class AdjustmentTransferException(AdjustmentFailure failure, string detail = "") : IOException($"{failure}: {detail}")
{ public AdjustmentFailure Failure { get; } = failure; public string Detail { get; } = detail; }
public sealed record AdjustmentRecipeContext(string ID, double Strength, int SettingsVersion = 3, RecipeOverlay? RecipeOverlay = null)
{
    public bool StacksBase => SettingsVersion >= 6 && RecipeOverlay is { } ov && string.Equals(ov.Id, ID, StringComparison.Ordinal);
}
public sealed record AdjustmentSource(string Identifier, bool IsRaw, int ProcessingVersion, AdjustmentRecipeContext? Recipe = null,
    int? HdrProcessingVersion = null)
{
    public bool IsHDR => HdrProcessingVersion is not null;
}
public sealed record AdjustmentScope(
    string Kind,
    IReadOnlySet<AdjustmentField>? Fields = null,
    bool IncludeMasks = false,
    bool IncludeHeal = false, bool IncludeCaptureSharpening = false)
{
    public static AdjustmentScope All => new("all");
    public static AdjustmentScope Modified => new("modified");
    public static AdjustmentScope Custom(
        IEnumerable<AdjustmentField> fields,
        bool includeMasks = false,
        bool includeHeal = false, bool includeCaptureSharpening = false) =>
        new("custom", fields.ToHashSet(), includeMasks, includeHeal, includeCaptureSharpening);
    public static AdjustmentScope Standard => Custom(AdjustmentFields.Common);
}

public sealed partial class AdjustmentPayload
{
    public int PayloadVersion { get; }
    public int ScopeVersion { get; }
    public AdjustmentSource Source { get; }
    public IReadOnlyDictionary<AdjustmentField, JsonElement> Values { get; }
    public IReadOnlySet<AdjustmentField> Fields => Values.Keys.ToHashSet();
    public LocalMaskStackSettings? LocalMasks { get; }
    public SpotHealSettings? SpotHeal { get; }
    public CaptureSharpeningSettings? CaptureSharpening { get; }
    public JsonElement? this[AdjustmentField field] => Values.TryGetValue(field, out var value) ? value : null;
    public AdjustmentPayload(
        AdjustmentSource source,
        IDictionary<AdjustmentField, JsonElement> values,
        int payloadVersion = 1,
        int scopeVersion = 1,
        LocalMaskStackSettings? localMasks = null,
        SpotHealSettings? spotHeal = null, CaptureSharpeningSettings? captureSharpening = null)
    {
        if (source.IsHDR && payloadVersion == 1 && scopeVersion == 1) { payloadVersion = 2; scopeVersion = 2; }
        Source = source; PayloadVersion = payloadVersion; ScopeVersion = scopeVersion;
        Values = new ReadOnlyDictionary<AdjustmentField, JsonElement>(values.ToDictionary(p => p.Key, p => p.Value.Clone()));
        LocalMasks = localMasks?.Copy();
        SpotHeal = spotHeal?.Copy(); CaptureSharpening = captureSharpening;
        Validate();
    }
    internal AdjustmentPayload WithoutAnalog() => !Values.Keys.Any(AdjustmentFields.Analog.Contains) ? this :
        new(Source, Values.Where(p => !AdjustmentFields.Analog.Contains(p.Key)).ToDictionary(p => p.Key, p => p.Value),
            PayloadVersion, ScopeVersion, LocalMasks, SpotHeal, CaptureSharpening);
    internal AdjustmentPayload WithoutField(AdjustmentField field) => !Values.ContainsKey(field) ? this :
        new(Source, Values.Where(p => p.Key != field).ToDictionary(p => p.Key, p => p.Value),
            PayloadVersion, ScopeVersion, LocalMasks, SpotHeal, CaptureSharpening);
    internal AdjustmentPayload WithField(AdjustmentField field, JsonElement value)
    {
        var next = Values.ToDictionary(p => p.Key, p => p.Value);
        next[field] = value;
        return new(Source, next, PayloadVersion, ScopeVersion, LocalMasks, SpotHeal, CaptureSharpening);
    }
    public static JsonElement Value<T>(T value) => JsonSerializer.SerializeToElement(value);
    public static double? Number(JsonElement? value) => value is { ValueKind: JsonValueKind.Number } v && v.TryGetDouble(out var number) ? number : null;
    public static string? Text(JsonElement? value) => value is { ValueKind: JsonValueKind.String } v ? v.GetString() : null;
    public static bool? Boolean(JsonElement? value) => value is { ValueKind: JsonValueKind.True } ? true : value is { ValueKind: JsonValueKind.False } ? false : null;
    public static bool Null(JsonElement? value) => value is { ValueKind: JsonValueKind.Null };
    internal static HDRLookSettings? HDRLookValue(JsonElement? value)
    {
        if (Null(value)) return new();
        if (value is not { } obj || !ObjectKeys(obj, AdjustmentFieldSpec.Fields.HdrLook.Protocol.ObjectKeys.ToArray()) ||
            Text(obj.GetProperty("name")) is not { } name || Text(obj.GetProperty("sha256")) is not { } sha ||
            Number(obj.GetProperty("strength")) is not { } strength ||
            strength < AdjustmentFieldSpec.SubFields.HDRLook.StrengthMin ||
            strength > AdjustmentFieldSpec.SubFields.HDRLook.StrengthMax) return null;
        var look = new HDRLookSettings(sha, name, strength);
        return look.IsValid ? look : null;
    }
    internal static HDRCameraDevelopmentSettings? HDRCameraValue(JsonElement? value)
    {
        if (value is not { } obj || !ObjectKeys(obj, AdjustmentFieldSpec.Fields.HdrCameraDevelopment.Protocol.ObjectKeys.ToArray()) ||
            Number(obj.GetProperty("version")) is not { } ver || ver != Math.Truncate(ver) ||
            !AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.AllowedVersions.Contains((int)ver)) return null;
        var mode = Text(obj.GetProperty("white_balance_mode"));
        var exposure = Text(obj.GetProperty("exposure_reference"));
        if (mode is null || !AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.AllowedWhiteBalanceModes.Contains(mode) ||
            exposure is null || !AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.AllowedExposureReferences.Contains(exposure) ||
            Number(obj.GetProperty("temperature")) is not { } temperature || Number(obj.GetProperty("tint")) is not { } tint ||
            Number(obj.GetProperty("fbdd_level")) is not { } fbdd || fbdd != Math.Truncate(fbdd) ||
            !AdjustmentFieldSpec.SubFields.HDRCameraDevelopment.AllowedFbddLevels.Contains((int)fbdd)) return null;
        var camera = new HDRCameraDevelopmentSettings(mode == "temperature",temperature,tint,exposure == "sensor",(int)fbdd);
        return camera.IsValid ? camera : null;
    }
    internal static PointColorSettings? PointColorValue(JsonElement? value)
    {
        if (value is not { ValueKind: JsonValueKind.Object } obj) return null;
        if (!ObjectKeys(obj, AdjustmentFieldSpec.Fields.ColorPointColor.Protocol.ObjectKeys.ToArray())) return null;
        if (!obj.TryGetProperty("swatches", out var swatchesElem) || swatchesElem.ValueKind != JsonValueKind.Array ||
            swatchesElem.GetArrayLength() > AdjustmentFieldSpec.SubFields.PointColor.MaxSwatches)
            return null;
        var swatches = new List<PointColorSwatch>();
        string[] swatchKeys = [
            "src_hue", "src_saturation", "src_luminance", "hue_shift", "saturation_shift", "luminance_shift",
            "range", "hue_range", "sat_range", "lum_range", "variance", "enabled"
        ];
        foreach (var item in swatchesElem.EnumerateArray())
        {
            if (!ObjectKeys(item, swatchKeys)) return null;
            if (Number(item.GetProperty("src_hue")) is not { } sh ||
                Number(item.GetProperty("src_saturation")) is not { } ss ||
                Number(item.GetProperty("src_luminance")) is not { } sl ||
                Number(item.GetProperty("hue_shift")) is not { } hs ||
                Number(item.GetProperty("saturation_shift")) is not { } ssf ||
                Number(item.GetProperty("luminance_shift")) is not { } ls ||
                Number(item.GetProperty("range")) is not { } rng ||
                Number(item.GetProperty("hue_range")) is not { } hr ||
                Number(item.GetProperty("sat_range")) is not { } sr ||
                Number(item.GetProperty("lum_range")) is not { } lr ||
                Number(item.GetProperty("variance")) is not { } vr ||
                Boolean(item.GetProperty("enabled")) is not { } en)
                return null;
            var sw = new PointColorSwatch(sh, ss, sl, hs, ssf, ls, rng, hr, sr, lr, vr, en);
            try { sw.Validate(); } catch (ArgumentOutOfRangeException) { return null; }
            swatches.Add(sw);
        }
        return new PointColorSettings(swatches);
    }

    internal static SelectiveColorSettings? SelectiveColorValue(JsonElement? value)
    {
        if (value is not { ValueKind: JsonValueKind.Object } obj) return null;
        if (!ObjectKeys(obj, AdjustmentFieldSpec.Fields.ColorSelectiveColor.Protocol.ObjectKeys.ToArray())) return null;
        if (Text(obj.GetProperty("method")) is not { } methodStr ||
            !AdjustmentFieldSpec.SubFields.SelectiveColor.AllowedMethods.Contains(methodStr))
            return null;
        var bandsElem = obj.GetProperty("bands");
        var bandNames = AdjustmentFieldSpec.SubFields.SelectiveColor.AllowedBands.ToArray();
        if (!ObjectKeys(bandsElem, bandNames)) return null;
        var compNames = AdjustmentFieldSpec.SubFields.SelectiveColor.AllowedComponents.ToArray();
        var map = new Dictionary<string, SelectiveColorBand>();
        foreach (var bName in bandNames)
        {
            var bElem = bandsElem.GetProperty(bName);
            if (!ObjectKeys(bElem, compNames)) return null;
            if (Number(bElem.GetProperty("cyan")) is not { } c ||
                Number(bElem.GetProperty("magenta")) is not { } m ||
                Number(bElem.GetProperty("yellow")) is not { } y ||
                Number(bElem.GetProperty("black")) is not { } k)
                return null;
            var band = new SelectiveColorBand(c, m, y, k);
            try { band.Validate(); } catch (ArgumentOutOfRangeException) { return null; }
            map[bName] = band;
        }
        return new SelectiveColorSettings(
            SelectiveColorMethodExtensions.ParseSelectiveColorMethod(methodStr),
            new SelectiveColorBands {
                Reds = map["reds"], Yellows = map["yellows"], Greens = map["greens"],
                Cyans = map["cyans"], Blues = map["blues"], Magentas = map["magentas"],
                Whites = map["whites"], Neutrals = map["neutrals"], Blacks = map["blacks"]
            });
    }

    internal static BwMixerWeights? BwMixerValue(JsonElement? value)
    {
        if (value is not { ValueKind: JsonValueKind.Object } obj) return null;
        var channels = AdjustmentFieldSpec.SubFields.BwMixer.AllowedChannels.ToArray();
        if (!ObjectKeys(obj, channels)) return null;
        var map = new Dictionary<string, double>();
        foreach (var ch in channels)
        {
            if (Number(obj.GetProperty(ch)) is not { } v) return null;
            map[ch] = v;
        }
        var weights = new BwMixerWeights(
            map["red"], map["orange"], map["yellow"], map["green"],
            map["aqua"], map["blue"], map["purple"], map["magenta"]);
        try { weights.Validate(); } catch (ArgumentOutOfRangeException) { return null; }
        return weights;
    }
    public static bool Same(JsonElement? a, JsonElement? b) => a == null || b == null ? a == null && b == null : SameValue(a.Value,b.Value);
    private static bool SameValue(JsonElement a, JsonElement b)
    {
        if (a.ValueKind != b.ValueKind) return false;
        return a.ValueKind switch {
            JsonValueKind.Number => a.GetDouble() == b.GetDouble(), JsonValueKind.String => a.GetString() == b.GetString(),
            JsonValueKind.Object => a.EnumerateObject().Count() == b.EnumerateObject().Count() && a.EnumerateObject().All(p => b.TryGetProperty(p.Name,out var v) && SameValue(p.Value,v)),
            JsonValueKind.Array => a.GetArrayLength() == b.GetArrayLength() && a.EnumerateArray().Zip(b.EnumerateArray()).All(pair => SameValue(pair.First, pair.Second)),
            JsonValueKind.Null or JsonValueKind.True or JsonValueKind.False => true, _ => false
        };
    }
    public string ToJson() => SerializeJson(indented: false);
    public string ToIndentedJson() => SerializeJson(indented: true, sanitizeSourceForExport: true);

    private string SerializeJson(bool indented, bool sanitizeSourceForExport = false)
    {
        var source = new Dictionary<string, object?> {
            ["identifier"] = sanitizeSourceForExport ? ExportSourceFileName(Source.Identifier) : Source.Identifier, ["is_raw"] = Source.IsRaw,
            ["processing_version"] = Source.ProcessingVersion,
            ["recipe"] = Source.Recipe is { } recipe ? SerializeRecipeContext(recipe) : null
        };
        if (Source.HdrProcessingVersion is { } hdrVersion) source["hdr_processing_version"] = hdrVersion;
        var root = new Dictionary<string, object?> {
            ["payload_version"] = PayloadVersion,
            ["scope_version"] = ScopeVersion,
            ["source"] = source,
            ["values"] = Values.ToDictionary(p => p.Key.ID(), p => p.Value)
        };
        if (LocalMasks != null) root["local_masks"] = LocalMasks;
        if (SpotHeal != null) root["spot_heal"] = SpotHeal;
        if (CaptureSharpening != null) root["capture_sharpening"] = CaptureSharpening.ToCanonicalPayloadObject();
        return JsonSerializer.Serialize(root, indented ? new JsonSerializerOptions { WriteIndented = true } : null);
    }
    public static AdjustmentPayload Parse(string json) => ParseWithCaptureSharpeningSupport(json);

    private AdjustmentPayload(
        AdjustmentSource source,
        IDictionary<AdjustmentField, JsonElement> values,
        int payloadVersion,
        int scopeVersion,
        LocalMaskStackSettings? localMasks,
        SpotHealSettings? spotHeal,
        bool validateLocallyOnly, CaptureSharpeningSettings? captureSharpening = null)
    {
        if (source.IsHDR && payloadVersion == 1 && scopeVersion == 1) { payloadVersion = 2; scopeVersion = 2; }
        Source = source; PayloadVersion = payloadVersion; ScopeVersion = scopeVersion;
        Values = new ReadOnlyDictionary<AdjustmentField, JsonElement>(values.ToDictionary(p => p.Key, p => p.Value.Clone()));
        LocalMasks = localMasks?.Copy();
        SpotHeal = spotHeal?.Copy(); CaptureSharpening = captureSharpening;
        ValidateLocally();
    }

    internal static AdjustmentPayload ParseCore(string json, bool skipNativeValidation)
    {
        try {
            using var document = JsonDocument.Parse(json);
            var root = document.RootElement; Keys(root, "payload_version", "scope_version", "source", "values", "local_masks", "spot_heal", "capture_sharpening");
            var source = root.GetProperty("source"); Keys(source, "identifier", "is_raw", "processing_version", "recipe", "hdr_processing_version");
            AdjustmentRecipeContext? recipe = null;
            if (source.TryGetProperty("recipe", out var r) && r.ValueKind != JsonValueKind.Null) {
                recipe = ParseRecipeContext(r);
            }
            var values = new Dictionary<AdjustmentField, JsonElement>();
            foreach (var property in root.GetProperty("values").EnumerateObject())
                if (!values.TryAdd(AdjustmentFields.Parse(property.Name), property.Value)) throw Invalid("duplicate field");
            LocalMaskStackSettings? localMasks = null;
            if (root.TryGetProperty("local_masks", out var lmEl))
            {
                if (lmEl.ValueKind != JsonValueKind.Object) throw Invalid("local_masks");
                localMasks = LocalMaskValidation.ReadJson(lmEl);
            }
            SpotHealSettings? spotHeal = null;
            if (root.TryGetProperty("spot_heal", out var shEl))
            {
                if (shEl.ValueKind != JsonValueKind.Object) throw Invalid("spot_heal");
                spotHeal = SpotHealValidation.ReadJson(shEl);
            }
            var captureSharpening = TryReadOptionalCaptureSharpening(root);
            var hdrVersion = source.TryGetProperty("hdr_processing_version", out var hv) && hv.ValueKind != JsonValueKind.Null ? hv.GetInt32() : (int?)null;
            var payload = new AdjustmentSource(source.GetProperty("identifier").GetString()!, source.GetProperty("is_raw").GetBoolean(),
                source.GetProperty("processing_version").GetInt32(), recipe, hdrVersion);
            return skipNativeValidation
                ? new AdjustmentPayload(payload, values, root.GetProperty("payload_version").GetInt32(), root.GetProperty("scope_version").GetInt32(), localMasks, spotHeal, true, captureSharpening)
                : new AdjustmentPayload(payload, values, root.GetProperty("payload_version").GetInt32(), root.GetProperty("scope_version").GetInt32(), localMasks, spotHeal, captureSharpening);
        } catch (AdjustmentTransferException) { throw; }
          catch (Exception error) when (error is JsonException or InvalidDataException or InvalidOperationException or KeyNotFoundException or FormatException) { throw Invalid("JSON"); }
    }
    private static void Keys(JsonElement value, params string[] allowed)
    {
        if (value.ValueKind != JsonValueKind.Object) throw Invalid("object");
        var keys = value.EnumerateObject().Select(p => p.Name).ToArray();
        if (keys.Distinct().Count()!=keys.Length || keys.Any(k => !allowed.Contains(k))) throw Invalid("unknown/duplicate field");
    }
    public void Validate()
    {
        ValidateLocally();
        if (Native.IsNativeLibraryAvailable() && HasNativeValidatableFields)
        {
            Native.DcpBlob normBlob = default, errBlob = default;
            var status = Native.sony2fuji_transfer_validate_json(ToNativeTransferJson(), ref normBlob, ref errBlob);
            _ = Native.ConsumeBlobUtf8(ref normBlob);
            if (status != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapTransferException(reason, message);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
        }
    }

    private void ValidateLocally()
    {
        if (Source.IsHDR ? PayloadVersion != 2 || ScopeVersion != 2 || Source.HdrProcessingVersion is not (>= 1 and <= 10)
            : PayloadVersion != 1 || ScopeVersion != 1)
            throw new AdjustmentTransferException(AdjustmentFailure.UnsupportedVersion);
        if (Values.Count == 0 && LocalMasks == null && SpotHeal == null && CaptureSharpening == null)
            throw new AdjustmentTransferException(AdjustmentFailure.EmptyScope);
        if (string.IsNullOrEmpty(Source.Identifier) || !ProcessingIdentity.IsSupportedVersion(Source.ProcessingVersion) ||
            Source.IsHDR && (Source.IsRaw || Source.Recipe != null)) throw Invalid("source");
        if (!Source.IsHDR && Values.Keys.Any(field => field.IsHDROnly())) throw Invalid("hdr context");
        if (Source.IsHDR && (LocalMasks != null || SpotHeal != null || CaptureSharpening != null)) throw Invalid("hdr context");
        try { LocalMasks?.Validate(); } catch (InvalidDataException) { throw Invalid("local_masks"); }
        try { SpotHeal?.Validate(); } catch (InvalidDataException) { throw Invalid("spot_heal"); }
        ValidateCaptureSharpeningSection();
        if (Source.HdrProcessingVersion is { } hdrVersion) {
            var supported = AdjustmentFields.HDRSupportedFor(hdrVersion);
            if (Values.Keys.Any(field => field != AdjustmentField.HdrCameraDevelopment && !supported.Contains(field))) throw Invalid("hdr context");
        }
        if (Source.Recipe is {} recipe) {
            ValidateRecipeContext(recipe);
        }
        foreach (var (field,value) in Values) if (!Enum.IsDefined(field) || !Valid(field,value)) throw Invalid(field.ToString());
        if (this[AdjustmentField.Look] is {} look && Text(look.GetProperty("kind"))=="recipe" && Text(look.GetProperty("id"))!=Source.Recipe?.ID) throw Invalid("recipe.look");
        var mode = Text(this[AdjustmentField.WhiteBalanceMode]);
        if (mode!=null && (Source.IsRaw ? mode is "none" or "relative" : mode is not ("none" or "relative"))) throw Invalid("white_balance.mode");
        var temperature=this[AdjustmentField.Temperature]; var tint=this[AdjustmentField.Tint];
        var legacyRecipeWb = Source.Recipe != null && !Source.Recipe.StacksBase;
        if (!Source.IsRaw) {
            if (mode == "relative") {
                if (Null(temperature) || Null(tint)) throw Invalid("white_balance values conflict with mode");
            } else if (Number(temperature)!=null || !legacyRecipeWb && Number(tint)!=null) {
                throw Invalid("raster.white_balance");
            }
        }
        if (legacyRecipeWb && Null(tint)) throw Invalid("recipe.white_balance.tint");
        if (mode=="camera" && (Number(temperature)!=null || !legacyRecipeWb && Number(tint)!=null) ||
            mode=="temperature" && (Null(temperature) || Null(tint))) throw Invalid("white_balance values conflict with mode");
        if (!Source.IsRaw && (modeValueInvalid(AdjustmentField.ExposureMode,"sensor") || numberInvalid(AdjustmentField.RawDenoise) ||
            !Source.IsHDR && numberInvalid(AdjustmentField.PostRGBDenoise))) throw Invalid("raster request");
        bool modeValueInvalid(AdjustmentField f,string expected) => this[f]!=null && Text(this[f])!=expected;
        bool numberInvalid(AdjustmentField f) => this[f]!=null && Number(this[f])!=0;
    }
    private static bool Valid(AdjustmentField field, JsonElement value)
    {
        var proto = field.Spec().Protocol;
        if (Null(value)) return proto.Nullable;
        if (field == AdjustmentField.HdrLook) return HDRLookValue(value) != null;
        if (field == AdjustmentField.HdrCameraDevelopment) return HDRCameraValue(value) != null;
        if (field == AdjustmentField.PointColor) return PointColorValue(value) != null;
        if (field == AdjustmentField.SelectiveColor) return SelectiveColorValue(value) != null;
        if (field == AdjustmentField.BwMixer) return BwMixerValue(value) != null;
        if (field == AdjustmentField.OpticalDiffusion) return ValidOpticalDiffusion(value);
        if (field == AdjustmentField.FilmEmulsion) return ValidFilmEmulsion(value);
        if (field == AdjustmentField.Curve) {
            try { _ = ToneCurveSettings.Parse(value, allowV2Fields: false); return true; } catch (JsonException) { return false; }
        }
        if (field == AdjustmentField.CurveParametric) {
            try { _ = ToneCurveParametric.Parse(value); return true; } catch (JsonException) { return false; }
        }
        if (field.GradingZone() != null || field == AdjustmentField.GradingGlobal) {
            if (value.ValueKind != JsonValueKind.Object) return false;
            var keys = value.EnumerateObject().Select(p => p.Name).ToArray();
            if (keys.Distinct(StringComparer.Ordinal).Count() != keys.Length ||
                !proto.ObjectKeys.All(keys.Contains) ||
                keys.Any(k => !proto.ObjectKeys.Contains(k) && !proto.OptionalKeys.Contains(k)))
                return false;
            var lum = 0.0;
            if (value.TryGetProperty("luminance", out var lumElem)) {
                if (Number(lumElem) is not {} lv) return false;
                lum = lv;
            }
            return Number(value.GetProperty("hue")) is {} hue && Number(value.GetProperty("saturation")) is {} saturation
                && new ColorGradingWheel(hue, saturation, lum).IsValid;
        }
        if (field == AdjustmentField.Look) {
            if (!ObjectKeys(value, proto.ObjectKeys.ToArray())) return false;
            var kind = Text(value.GetProperty("kind")); var id = Text(value.GetProperty("id"));
            if (kind is null || !AdjustmentFieldSpec.SubFields.LookReference.AllowedKinds.Contains(kind)) return false;
            return kind == AdjustmentFieldSpec.SubFields.LookReference.IdNullableWhenKind ? Null(value.GetProperty("id")) :
                id is {Length:>0} && id is not ("." or "..") && !id.Contains('/') && !id.Contains('\\');
        }
        if (field == AdjustmentField.WaveletDenoise) {
            return ObjectKeys(value, proto.ObjectKeys.ToArray()) && Boolean(value.GetProperty("enabled")) != null &&
                Text(value.GetProperty("preset")) is {} preset && AdjustmentFieldSpec.SubFields.WaveletDenoise.AllowedPresets.Contains(preset) &&
                Number(value.GetProperty("luma")) is >= AdjustmentFieldSpec.SubFields.WaveletDenoise.LumaMin and <= AdjustmentFieldSpec.SubFields.WaveletDenoise.LumaMax &&
                Number(value.GetProperty("chroma")) is >= AdjustmentFieldSpec.SubFields.WaveletDenoise.ChromaMin and <= AdjustmentFieldSpec.SubFields.WaveletDenoise.ChromaMax &&
                Number(value.GetProperty("coarse")) is >= AdjustmentFieldSpec.SubFields.WaveletDenoise.CoarseMin and <= AdjustmentFieldSpec.SubFields.WaveletDenoise.CoarseMax;
        }
        switch (proto.ValueType) {
            case AdjustmentProtocolValueType.Boolean:
                return Boolean(value) != null;
            case AdjustmentProtocolValueType.String:
                if (Text(value) is not {} text) return false;
                if (proto.NonEmpty && text.Length == 0) return false;
                return proto.AllowedStringValues.Count == 0 || proto.AllowedStringValues.Contains(text);
            case AdjustmentProtocolValueType.Integer:
                if (Number(value) is not {} iv || !double.IsFinite(iv) || iv != Math.Truncate(iv)) return false;
                if (proto.Range is {} ir && (iv < ir.Min || iv > ir.Max)) return false;
                return proto.AllowedIntValues.Count == 0 || proto.AllowedIntValues.Contains((int)iv);
            case AdjustmentProtocolValueType.Number:
                if (Number(value) is not {} nv || !double.IsFinite(nv)) return false;
                if (proto.Min is {} lo && (proto.ExclusiveMin ? nv <= lo : nv < lo)) return false;
                if (proto.Max is {} hi && nv > hi) return false;
                return true;
            default:
                return false;
        }
    }
    private static readonly HashSet<string> AnalogDiffusionKeys = new(StringComparer.Ordinal) {
        "enabled", "family", "preset", "intensity", "focal_mm",
        "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery"
    };
    private static readonly HashSet<string> AnalogDiffusionHrKeys = new(StringComparer.Ordinal) {
        "enabled", "radius", "saturation", "clip_start"
    };
    private static readonly HashSet<string> AnalogDiffusionEdgeModes = new(StringComparer.Ordinal) {
        "mirrored", "repeated", "vignette"
    };
    private static readonly HashSet<string> AnalogFilmKeys = new(StringComparer.Ordinal) {
        "enabled", "stock", "print_profile", "format", "strength",
        "exposure_ev", "halation", "grain", "lab", "acutance",
        "output_mode", "negative_scan"
    };
    private static readonly HashSet<string> AnalogHalationKeys = new(StringComparer.Ordinal) {
        "enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio"
    };
    private static readonly HashSet<string> AnalogGrainKeys = new(StringComparer.Ordinal) {
        "enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed"
    };
    private static readonly HashSet<string> AnalogLabKeys = new(StringComparer.Ordinal) {
        "vibrance", "density", "separation"
    };
    private static readonly HashSet<string> AnalogAcutanceKeys = new(StringComparer.Ordinal) {
        "enabled", "amount", "radius", "ringing"
    };
    private static readonly HashSet<string> AnalogNegativeScanKeys = new(StringComparer.Ordinal) {
        "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
        "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow"
    };

    private static bool ValidOptBool(JsonElement obj, string key) =>
        !obj.TryGetProperty(key, out var p) || Boolean(p) != null;

    private static bool ValidOptNonEmptyStr(JsonElement obj, string key) =>
        !obj.TryGetProperty(key, out var p) || (Text(p) is { Length: > 0 });

    private static bool ValidOptNum(JsonElement obj, string key, double min, double max, bool allowNull = false)
    {
        if (!obj.TryGetProperty(key, out var p)) return true;
        if (allowNull && Null(p)) return true;
        return Number(p) is { } n && double.IsFinite(n) && n >= min && n <= max;
    }

    private static bool KeysInSet(JsonElement obj, HashSet<string> allowed)
    {
        if (obj.ValueKind != JsonValueKind.Object) return false;
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var prop in obj.EnumerateObject())
        {
            if (!allowed.Contains(prop.Name) || !seen.Add(prop.Name)) return false;
        }
        return true;
    }

    private static bool ValidOpticalDiffusion(JsonElement value)
    {
        if (Null(value)) return true;
        if (!KeysInSet(value, AnalogDiffusionKeys)) return false;
        if (!value.TryGetProperty("enabled", out var en) || Boolean(en) == null) return false;
        if (!ValidOptNonEmptyStr(value, "family") || !ValidOptNonEmptyStr(value, "preset")) return false;
        if (!ValidOptNum(value, "intensity", 0.0, 3.0)) return false;
        if (!ValidOptNum(value, "focal_mm", 12.0, 300.0, allowNull: true)) return false;
        if (value.TryGetProperty("edge_mode", out var em) && (Text(em) is not { } emStr || !AnalogDiffusionEdgeModes.Contains(emStr))) return false;
        if (!ValidOptNum(value, "edge_gain", 0.0, 3.0)) return false;
        if (!ValidOptNum(value, "highlight_boost_ev", 0.0, 4.0)) return false;
        if (value.TryGetProperty("highlight_recovery", out var hr))
        {
            if (!KeysInSet(hr, AnalogDiffusionHrKeys)) return false;
            if (!ValidOptBool(hr, "enabled")) return false;
            if (!ValidOptNum(hr, "radius", 1.0, 32.0)) return false;
            if (!ValidOptNum(hr, "saturation", 0.0, 3.0)) return false;
            if (!ValidOptNum(hr, "clip_start", 0.5, 8.0)) return false;
        }
        return true;
    }

    private static bool ValidFilmEmulsion(JsonElement value)
    {
        if (Null(value)) return true;
        if (!KeysInSet(value, AnalogFilmKeys)) return false;
        if (!value.TryGetProperty("enabled", out var en) || Boolean(en) == null) return false;
        if (!ValidOptNonEmptyStr(value, "stock") || !ValidOptNonEmptyStr(value, "print_profile")) return false;
        if (value.TryGetProperty("format", out var fmt) && (Text(fmt) is not { } fmtStr || !FilmEmulsionSettings.ValidFormats.Contains(fmtStr))) return false;
        if (!ValidOptNum(value, "strength", 0.0, 1.0)) return false;
        if (!ValidOptNum(value, "exposure_ev", -4.0, 4.0)) return false;
        if (value.TryGetProperty("halation", out var hal))
        {
            if (!KeysInSet(hal, AnalogHalationKeys)) return false;
            if (!ValidOptBool(hal, "enabled")) return false;
            if (!ValidOptNum(hal, "amount", 0.0, 2.5)) return false;
            if (!ValidOptNum(hal, "threshold_ev", -1.0, 5.0)) return false;
            if (!ValidOptNum(hal, "radius_scale", 0.25, 4.0)) return false;
            if (!ValidOptNum(hal, "amber_ratio", 0.0, 1.0)) return false;
        }
        if (value.TryGetProperty("grain", out var gr))
        {
            if (!KeysInSet(gr, AnalogGrainKeys)) return false;
            if (!ValidOptBool(gr, "enabled")) return false;
            if (!ValidOptNum(gr, "amount", 0.0, 2.5)) return false;
            if (!ValidOptNum(gr, "iso", 0.0, 6400.0, allowNull: true)) return false;
            if (!ValidOptNum(gr, "chroma_coupling", 0.0, 1.0, allowNull: true)) return false;
            if (!ValidOptNum(gr, "exposure_coupling", 0.0, 2.0)) return false;
            if (gr.TryGetProperty("seed", out var seed) && !Null(seed))
            {
                if (Number(seed) is not { } sn || !double.IsFinite(sn) || sn != Math.Truncate(sn) || sn < 0 || sn > uint.MaxValue) return false;
            }
        }
        if (value.TryGetProperty("lab", out var lab))
        {
            if (!KeysInSet(lab, AnalogLabKeys)) return false;
            if (!ValidOptNum(lab, "vibrance", -1.0, 1.0)) return false;
            if (!ValidOptNum(lab, "density", -1.0, 1.0)) return false;
            if (!ValidOptNum(lab, "separation", -1.0, 1.0)) return false;
        }
        if (value.TryGetProperty("acutance", out var acu))
        {
            if (!KeysInSet(acu, AnalogAcutanceKeys)) return false;
            if (!ValidOptBool(acu, "enabled")) return false;
            if (!ValidOptNum(acu, "amount", 0.0, 1.5)) return false;
            if (!ValidOptNum(acu, "radius", 0.4, 6.0)) return false;
            if (!ValidOptNum(acu, "ringing", 0.0, 1.0)) return false;
        }
        if (value.TryGetProperty("output_mode", out var om) &&
            (Text(om) is not { } omStr || !FilmEmulsionSettings.ValidOutputModes.Contains(omStr)))
        {
            return false;
        }
        if (value.TryGetProperty("negative_scan", out var ns))
        {
            if (!KeysInSet(ns, AnalogNegativeScanKeys)) return false;
            if (!ValidOptNum(ns, "red_nm", 590.0, 700.0)) return false;
            if (!ValidOptNum(ns, "green_nm", 500.0, 590.0)) return false;
            if (!ValidOptNum(ns, "blue_nm", 410.0, 495.0)) return false;
            if (!ValidOptNum(ns, "bandwidth_nm", 10.0, 100.0)) return false;
            if (ns.TryGetProperty("auto_wb", out var awb) &&
                (Text(awb) is not { } awbStr || !FilmEmulsionSettings.ValidScanAutoWbModes.Contains(awbStr)))
            {
                return false;
            }
            if (!ValidOptNum(ns, "exposure_ev", -4.0, 4.0)) return false;
            if (!ValidOptNum(ns, "contrast", 0.5, 2.0)) return false;
            if (!ValidOptNum(ns, "cyan", -1.0, 1.0)) return false;
            if (!ValidOptNum(ns, "magenta", -1.0, 1.0)) return false;
            if (!ValidOptNum(ns, "yellow", -1.0, 1.0)) return false;
        }
        return true;
    }

    private static bool ObjectKeys(JsonElement value, params string[] keys) => value.ValueKind==JsonValueKind.Object &&
        value.EnumerateObject().Select(p=>p.Name).Order().SequenceEqual(keys.Order());
    private static AdjustmentTransferException Invalid(string detail) => new(AdjustmentFailure.InvalidPayload,detail);
}
