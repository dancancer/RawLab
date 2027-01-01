using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public enum HDRMode { Sdr, Hdr }

internal sealed record HDRToneSettings
{
    internal double BlackPoint { get; init; }
    internal double WhitePoint { get; init; }
    internal double CurveStrength { get; init; }
    internal ToneCurveSettings Curve { get; init; } = new();

    internal bool IsDefault => BlackPoint == 0 && WhitePoint == 0 && CurveStrength == 0 && Curve.IsDefault;
    internal bool IsIdentity => BlackPoint == 0 && WhitePoint == 0 && (Curve.IsDefault ? CurveStrength == 0 : Curve.IsIdentity);
    internal bool IsValid => BlackPoint is >= -100 and <= 100 && WhitePoint is >= -100 and <= 100 &&
        CurveStrength is >= -100 and <= 100;
}

internal sealed record HDRColorSettings
{
    internal double Vibrance { get; init; }
    internal HslSettings Hsl { get; init; } = new();
    internal ColorGradingSettings Grading { get; init; } = new();
    internal bool IsDefault => Vibrance == 0 && Hsl.IsIdentity && Grading.IsDefault;
    internal bool IsIdentity => Vibrance == 0 && Hsl.IsIdentity && Grading.IsIdentity;
    internal bool IsValid => Vibrance is >= -100 and <= 100 && Grading.IsValid;
}

public enum HDRRenditionParameter { PeakLimitEV, SdrExposureEV, SdrContrast, SdrSaturation }
public sealed record HDRRenditionSpec(HDRRenditionParameter Id, string Title, double Min, double Max, double Grid, string Unit)
{
    public static readonly HDRRenditionSpec[] All = [
        new(HDRRenditionParameter.PeakLimitEV, "HDR 亮度上限", AdjustmentFieldSpec.Fields.HdrPeakLimitEv.WindowsModel.Min!.Value, AdjustmentFieldSpec.Fields.HdrPeakLimitEv.WindowsModel.Max!.Value, .1, "EV"),
        new(HDRRenditionParameter.SdrExposureEV, "SDR 底图曝光", AdjustmentFieldSpec.Fields.HdrSdrExposureEv.WindowsModel.Min!.Value, AdjustmentFieldSpec.Fields.HdrSdrExposureEv.WindowsModel.Max!.Value, .1, "EV"),
        new(HDRRenditionParameter.SdrContrast, "SDR 底图对比度", AdjustmentFieldSpec.Fields.HdrSdrContrast.WindowsModel.Min!.Value, AdjustmentFieldSpec.Fields.HdrSdrContrast.WindowsModel.Max!.Value, 1, "%"),
        new(HDRRenditionParameter.SdrSaturation, "SDR 底图饱和度", AdjustmentFieldSpec.Fields.HdrSdrSaturation.WindowsModel.Min!.Value, AdjustmentFieldSpec.Fields.HdrSdrSaturation.WindowsModel.Max!.Value, 1, "%")
    ];
    public static HDRRenditionSpec For(HDRRenditionParameter id) => All[(int)id];
}

internal sealed record HDRRenditionSettings
{
    internal double PeakLimitEV { get; init; }
    internal double SdrExposureEV { get; init; }
    internal double SdrContrast { get; init; }
    internal double SdrSaturation { get; init; }
    internal bool IsDefault => PeakLimitEV == 0 && SdrExposureEV == 0 && SdrContrast == 0 && SdrSaturation == 0;
    internal bool IsValid => PeakLimitEV is >= 0 and <= 6 && SdrExposureEV is >= -4 and <= 4 &&
        SdrContrast is >= -100 and <= 100 && SdrSaturation is >= -100 and <= 100;
    internal double this[HDRRenditionParameter id] => id switch {
        HDRRenditionParameter.PeakLimitEV => PeakLimitEV,
        HDRRenditionParameter.SdrExposureEV => SdrExposureEV,
        HDRRenditionParameter.SdrContrast => SdrContrast,
        HDRRenditionParameter.SdrSaturation => SdrSaturation,
        _ => throw new ArgumentOutOfRangeException(nameof(id))
    };
    internal HDRRenditionSettings With(HDRRenditionParameter id, double value) => id switch {
        HDRRenditionParameter.PeakLimitEV => this with { PeakLimitEV = value },
        HDRRenditionParameter.SdrExposureEV => this with { SdrExposureEV = value },
        HDRRenditionParameter.SdrContrast => this with { SdrContrast = value },
        HDRRenditionParameter.SdrSaturation => this with { SdrSaturation = value },
        _ => throw new ArgumentOutOfRangeException(nameof(id))
    };
}

internal sealed record HDRDetailSettings(double Sharpening = 0, double Clarity = 0, double Dehaze = 0, double Denoise = 0)
{
    internal bool IsDefault => Sharpening == 0 && Clarity == 0 && Dehaze == 0 && Denoise == 0;
    internal bool IsValid => Sharpening is >= 0 and <= 2 && Clarity is >= -1 and <= 1 &&
        Dehaze is >= -1 and <= 1 && Denoise is >= 0 and <= 1;
}

internal sealed record HDRLookSettings(string? Sha256 = null, string? Name = null, double Strength = 0)
{
    internal const long MaximumBytes = 32 * 1024 * 1024;
    internal static string Directory => AppPaths.Default.HdrLooksDirectory;
    internal static bool IsFingerprint(string? value) => value is { Length: 64 } && value.All(c => c is >= '0' and <= '9' or >= 'a' and <= 'f');
    internal bool IsDefault => Sha256 == null && Name == null && Strength == 0;
    internal bool IsValid => IsDefault || IsFingerprint(Sha256) && Name is { Length: > 0 } &&
        Encoding.UTF8.GetByteCount(Name) <= 512 && !Name.Any(char.IsControl) && Strength is >= 0 and <= 2;
    internal string? AssetPath(string? directory = null) => IsFingerprint(Sha256) ? Path.Combine(directory ?? Directory, Sha256 + ".cube") : null;

    internal bool AssetIsAvailable(string? directory = null) =>
        AssetIsAvailable(directory, FileDigestCache.Shared);

    internal bool AssetIsAvailable(string? directory, FileDigestCache digestCache)
    {
        if (IsDefault) return true;
        if (!IsValid || AssetPath(directory) is not { } path) return false;
        return digestCache.MatchesSha256(path, Sha256!, MaximumBytes);
    }
}

internal sealed record HDRCameraProfile(string Sha256, string Name)
{
    internal static string Directory => AppPaths.Default.HdrCameraProfilesDirectory;
    internal bool IsValid => HDRLookSettings.IsFingerprint(Sha256) && Name is { Length: > 0 } &&
        Encoding.UTF8.GetByteCount(Name) <= 512 && !Name.Any(char.IsControl);
    internal string AssetPath => AssetPathFor(null);
    internal string AssetPathFor(string? directory) => Path.Combine(directory ?? Directory, Sha256 + ".profile");
}

internal sealed record HDRCameraDevelopmentSettings(bool CustomWhiteBalance = false, double Temperature = 0, double Tint = 0,
    bool SensorExposure = false, int FbddLevel = 0, bool LensDistortion = false, bool LensTca = false,
    bool LensAutoCrop = true, string? LensProfile = null, HDRCameraProfile? CameraProfile = null, bool LensVignetting = false)
{
    internal bool LensActive => LensDistortion || LensTca || LensVignetting;
    internal bool AllowsAI => FbddLevel == 0 && CameraProfile == null;
    internal bool IsDefault => this == new HDRCameraDevelopmentSettings();
    internal bool IsValid => (CustomWhiteBalance ? Temperature is >= 2000 and <= 50000 && Tint is >= -150 and <= 150
        : Temperature == 0 && Tint == 0) && FbddLevel is >= 0 and <= 2 &&
        (LensProfile == null || LensActive && Encoding.UTF8.GetByteCount(LensProfile) is >= 1 and <= 1024 &&
            !LensProfile.Any(char.IsControl)) && (CameraProfile?.IsValid ?? true);
}

[JsonConverter(typeof(HDRSettingsJsonConverter))]
public sealed record HDRSettings
{
    public int RecordVersion => ProcessingVersion >= 9 ? ProcessingVersion + 1 : ProcessingVersion == 8 ? 9 : CameraDevelopment == null ? ProcessingVersion : 8;
    public int ProcessingVersion => Tone?.Curve.HasFreeEndpointX == true ? 10
        : (Tone?.Curve.HasV2Extensions == true || Color?.Grading.HasV2Extensions == true) ? 9
        : Tone?.Curve.HasChannelCurves == true ? 8 : Look != null ? 7 : Detail != null ? 6 : Effects != null ? 5 : Rendition != null ? 4 : Color != null ? 3 : Tone != null ? 2 : 1;
    public HDRMode Mode { get; init; } = HDRMode.Hdr;
    public double Exposure { get; init; }
    public double Temperature { get; init; } = 6500;
    public double Tint { get; init; }
    public double Contrast { get; init; }
    public double Highlights { get; init; }
    public double Shadows { get; init; }
    public double Saturation { get; init; }
    public GeometrySettings Geometry { get; init; } = new();
    internal HDRToneSettings? Tone { get; init; }
    internal HDRToneSettings ToneSettings => Tone ?? new();
    internal HDRColorSettings? Color { get; init; }
    internal HDRColorSettings ColorSettings => Color ?? new();
    internal HDRRenditionSettings? Rendition { get; init; }
    internal HDRRenditionSettings RenditionSettings => Rendition ?? new();
    internal PhotoEffectsSettings? Effects { get; init; }
    internal PhotoEffectsSettings EffectSettings => Effects ?? new();
    internal HDRDetailSettings? Detail { get; init; }
    internal HDRDetailSettings DetailSettings => Detail ?? new();
    internal HDRLookSettings? Look { get; init; }
    internal HDRLookSettings LookSettings => Look ?? new();
    internal HDRCameraDevelopmentSettings? CameraDevelopment { get; init; }
    internal HDRCameraDevelopmentSettings CameraSettings => CameraDevelopment ?? new();

    public bool IsValid => (Mode is HDRMode.Sdr or HDRMode.Hdr) &&
        new[] { Exposure, Temperature, Tint, Contrast, Highlights, Shadows, Saturation }.All(double.IsFinite) &&
        Exposure is >= -4 and <= 4 && Temperature is >= 2000 and <= 50000 && Tint is >= -150 and <= 150 &&
        Contrast is >= -100 and <= 100 && Highlights is >= -100 and <= 100 && Shadows is >= -100 and <= 100 &&
        Saturation is >= -100 and <= 100 && GeometryIsValid(Geometry) && (Tone?.IsValid ?? true) &&
        (Color == null || Tone != null && Color.IsValid) &&
        (Rendition == null || Color != null && Rendition.IsValid) &&
        (Effects == null || Rendition != null && PhotoEffectSpec.All.All(spec =>
            Effects[spec.Id] >= spec.Min && Effects[spec.Id] <= spec.Max)) &&
        (Detail == null || Effects != null && Detail.IsValid) && (Look == null || Detail != null && Look.IsValid) &&
        (CameraDevelopment?.IsValid ?? true) && ((Tone?.Curve.HasChannelCurves != true && Tone?.Curve.HasV2Extensions != true && Color?.Grading.HasV2Extensions != true) || Look != null);

    public bool IsIdentity => Exposure == 0 && Temperature == 6500 && Tint == 0 && Contrast == 0 &&
        Highlights == 0 && Shadows == 0 && Saturation == 0 && GeometryIsValid(Geometry) && Geometry.IsIdentity &&
        (Tone?.IsIdentity ?? true) && (Color?.IsIdentity ?? true) && (Rendition?.IsDefault ?? true) &&
        (Effects == null || Effects.VignetteAmount == 0 && Effects.GrainAmount == 0) && (Detail?.IsDefault ?? true) &&
        LookSettings.IsDefault && CameraSettings.IsDefault;

    public HDRSettings Reset() => this with {
        Exposure = 0, Temperature = 6500, Tint = 0, Contrast = 0, Highlights = 0,
        Shadows = 0, Saturation = 0, Geometry = new(), Tone = Tone == null ? null : new(),
        Color = Color == null ? null : new(), Rendition = Rendition == null ? null : new(),
        Effects = Effects == null ? null : new(), Detail = Detail == null ? null : new(), Look = Look == null ? null : new(),
        CameraDevelopment = CameraDevelopment == null ? null : new()
    };

    internal HDRSettings WithTone(HDRToneSettings tone) => (tone.Curve.HasChannelCurves || tone.Curve.HasV2Extensions)
        ? this with { Tone = tone, Color = ColorSettings, Rendition = RenditionSettings, Effects = EffectSettings, Detail = DetailSettings, Look = LookSettings }
        : this with { Tone = Tone == null && tone.IsDefault ? null : tone };
    internal HDRSettings WithColor(HDRColorSettings color) => color.Grading.HasV2Extensions
        ? this with { Tone = ToneSettings, Color = color, Rendition = RenditionSettings, Effects = EffectSettings, Detail = DetailSettings, Look = LookSettings }
        : Color == null && color.IsDefault ? this : this with { Tone = ToneSettings, Color = color };
    internal HDRSettings WithRendition(HDRRenditionSettings rendition) =>
        Rendition == null && rendition.IsDefault ? this : this with { Tone = ToneSettings, Color = ColorSettings, Rendition = rendition };
    internal HDRSettings WithEffects(PhotoEffectsSettings effects) => Effects == null && effects == PhotoEffectsSettings.Default
        ? this : this with { Tone=ToneSettings, Color=ColorSettings, Rendition=RenditionSettings, Effects=effects };
    internal HDRSettings WithDetail(HDRDetailSettings detail) => Detail == null && detail.IsDefault ? this : this with {
        Tone = ToneSettings, Color = ColorSettings, Rendition = RenditionSettings, Effects = EffectSettings, Detail = detail
    };
    internal HDRSettings WithLook(HDRLookSettings look) => Look == null && look.IsDefault ? this : this with {
        Tone = ToneSettings, Color = ColorSettings, Rendition = RenditionSettings, Effects = EffectSettings, Detail = DetailSettings, Look = look
    };
    internal HDRSettings WithCameraDevelopment(HDRCameraDevelopmentSettings camera) =>
        CameraDevelopment == null && camera.IsDefault ? this : this with { CameraDevelopment = camera };
    internal static bool Supports(Parameter id) => id is Parameter.Exposure or Parameter.Temperature or Parameter.Tint or
        Parameter.Contrast or Parameter.Highlights or Parameter.Shadows or Parameter.Saturation or Parameter.ToneCurve or Parameter.Sharpening;
    internal static bool Supports(ToneControlParameter id) =>
        id is ToneControlParameter.BlackPoint or ToneControlParameter.WhitePoint or ToneControlParameter.Vibrance;

    internal double Get(Parameter id) => id switch {
        Parameter.Exposure => Exposure, Parameter.Temperature => Temperature, Parameter.Tint => Tint,
        Parameter.Contrast => 1.0 + Contrast / 100.0, Parameter.Highlights => -Highlights / 100.0,
        Parameter.Shadows => Shadows / 100.0, Parameter.Saturation => 1.0 + Saturation / 100.0,
        Parameter.ToneCurve => ToneSettings.CurveStrength / 100.0,
        Parameter.Sharpening => DetailSettings.Sharpening,
        _ => throw new ArgumentOutOfRangeException(nameof(id))
    };

    internal HDRSettings Set(Parameter id, double value) => id switch {
        Parameter.Exposure => this with { Exposure = Math.Clamp(value, -4, 4) },
        Parameter.Temperature => this with { Temperature = Math.Clamp(value, 2000, 50000) },
        Parameter.Tint => this with { Tint = Math.Clamp(value, -150, 150) },
        Parameter.Contrast => this with { Contrast = Percent((value - 1.0) * 100.0) },
        Parameter.Highlights => this with { Highlights = Percent(-value * 100.0) },
        Parameter.Shadows => this with { Shadows = Percent(value * 100.0) },
        Parameter.Saturation => this with { Saturation = Percent((value - 1.0) * 100.0) },
        Parameter.ToneCurve => WithTone(ToneSettings with { CurveStrength = Percent(value * 100.0) }),
        Parameter.Sharpening => WithDetail(DetailSettings with { Sharpening = Math.Clamp(value, 0, 2) }),
        _ => throw new ArgumentOutOfRangeException(nameof(id))
    };

    internal static HDRSettings FromSdr(Adjustments settings)
    {
        var scale = settings.MasterRecipeID == null ? 1 : settings[Parameter.Strength];
        return new() {
            Exposure = Math.Clamp(settings[Parameter.Exposure] * scale, -4, 4),
            Contrast = Percent((settings[Parameter.Contrast] - 1.0) * 100.0 * scale),
            Highlights = Percent(-settings[Parameter.Highlights] * 100.0 * scale),
            Shadows = Percent(settings[Parameter.Shadows] * 100.0 * scale),
            Saturation = Percent((settings[Parameter.Saturation] - 1.0) * 100.0 * scale), Geometry = settings.Geometry
        };
    }

    private static double Percent(double value) =>
        Math.Round(Math.Clamp(value, -100, 100), 10, MidpointRounding.AwayFromZero);

    private static readonly JsonSerializerOptions CanonicalStateJsonOptions = new()
    {
        DefaultIgnoreCondition = JsonIgnoreCondition.WhenWritingNull
    };

    internal string ToCanonicalEditStateJson(string? lookDirectory = null, OutputSharpening outputSharpening = OutputSharpening.Off)
    {
        var effectiveVersion = Math.Max(ProcessingVersion, outputSharpening != OutputSharpening.Off ? 9 : ProcessingVersion);
        var schemaVersion = effectiveVersion switch
        {
            1 => 6,
            >= 2 and <= 7 => effectiveVersion + 6,
            8 => 15,
            9 => 16,
            _ => 19
        };
        var tone = ToneSettings;
        var color = ColorSettings;
        var rendition = RenditionSettings;
        var detail = DetailSettings;
        var look = LookSettings;
        var effects = EffectSettings;
        var hslValues = color.Hsl.Values;
        var allowV12 = effectiveVersion >= 9;

        object? toneCurveObj = effectiveVersion >= 2
            ? new
            {
                mode = tone.Curve.Mode == ToneCurveMode.Custom ? "custom" : "legacy",
                points = tone.Curve.Points.Select(p => new[] { p.X, p.Y }).ToArray(),
                channels = effectiveVersion >= 8 && !tone.Curve.Channels.IsDefault
                    ? new
                    {
                        red = new { mode = tone.Curve.Channels.Red.Mode == ToneCurveMode.Custom ? "custom" : "legacy", points = tone.Curve.Channels.Red.Points.Select(p => new[] { p.X, p.Y }).ToArray() },
                        green = new { mode = tone.Curve.Channels.Green.Mode == ToneCurveMode.Custom ? "custom" : "legacy", points = tone.Curve.Channels.Green.Points.Select(p => new[] { p.X, p.Y }).ToArray() },
                        blue = new { mode = tone.Curve.Channels.Blue.Mode == ToneCurveMode.Custom ? "custom" : "legacy", points = tone.Curve.Channels.Blue.Points.Select(p => new[] { p.X, p.Y }).ToArray() }
                    }
                    : null,
                apply_to_luminosity = allowV12 && tone.Curve.ApplyToLuminosity ? (bool?)true : null,
                parametric = allowV12 && !tone.Curve.Parametric.IsDefault
                    ? new
                    {
                        highlights = tone.Curve.Parametric.Highlights,
                        lights = tone.Curve.Parametric.Lights,
                        darks = tone.Curve.Parametric.Darks,
                        shadows = tone.Curve.Parametric.Shadows,
                        split_shadow = tone.Curve.Parametric.SplitShadow,
                        split_midtone = tone.Curve.Parametric.SplitMidtone,
                        split_highlight = tone.Curve.Parametric.SplitHighlight
                    }
                    : null
            }
            : null;

        object toneObj = effectiveVersion >= 2
            ? new
            {
                contrast = 1.0 + Contrast / 100.0,
                saturation = 1.0 + Saturation / 100.0,
                highlights = -Highlights / 100.0,
                shadows = Shadows / 100.0,
                s_curve = tone.Curve.Mode == ToneCurveMode.Custom ? 0.0 : tone.CurveStrength / 100.0,
                black_point = tone.BlackPoint / 100.0,
                white_point = tone.WhitePoint / 100.0,
                curve = toneCurveObj
            }
            : new
            {
                contrast = 1.0 + Contrast / 100.0,
                saturation = 1.0 + Saturation / 100.0,
                highlights = -Highlights / 100.0,
                shadows = Shadows / 100.0
            };

        object WheelObj(ColorGradingWheel w) => allowV12 && w.Luminance != 0.0
            ? new { hue = w.NativeHue, saturation = w.Saturation, luminance = (double?)w.Luminance }
            : new { hue = w.NativeHue, saturation = w.Saturation, luminance = (double?)null };

        var edits = new Dictionary<string, object?>
        {
            ["exposure"] = new { ev = Exposure },
            ["white_balance"] = new { mode = "relative", relative_temperature = Temperature, relative_tint = Tint },
            ["tone"] = toneObj,
            ["geometry"] = ToCanonicalGeometryObject(Geometry)
        };

        if (effectiveVersion >= 3)
        {
            edits["color"] = new { vibrance = color.Vibrance / 100.0 };
            edits["hsl"] = new
            {
                hue = hslValues[0..8],
                saturation = hslValues[8..16],
                lightness = hslValues[16..24]
            };
            edits["color_grading"] = allowV12
                ? (object)new
                {
                    shadows = WheelObj(color.Grading.Shadows),
                    midtones = WheelObj(color.Grading.Midtones),
                    highlights = WheelObj(color.Grading.Highlights),
                    global = color.Grading.Global.IsDefault ? null : WheelObj(color.Grading.Global),
                    blending = color.Grading.Blending == 50.0 ? null : (double?)color.Grading.Blending,
                    balance = color.Grading.Balance == 0.0 ? null : (double?)color.Grading.Balance
                }
                : new
                {
                    shadows = WheelObj(color.Grading.Shadows),
                    midtones = WheelObj(color.Grading.Midtones),
                    highlights = WheelObj(color.Grading.Highlights)
                };
        }

        if (effectiveVersion >= 4)
        {
            edits["rendition"] = new
            {
                peak_limit_ev = rendition.PeakLimitEV,
                sdr_exposure_ev = rendition.SdrExposureEV,
                sdr_contrast = rendition.SdrContrast / 100.0,
                sdr_saturation = rendition.SdrSaturation / 100.0
            };
        }

        if (effectiveVersion >= 5)
        {
            edits["effects"] = new
            {
                vignette_amount = effects.VignetteAmount,
                vignette_midpoint = effects.VignetteMidpoint,
                vignette_roundness = effects.VignetteRoundness,
                vignette_feather = effects.VignetteFeather,
                vignette_highlights = effects.VignetteHighlights,
                grain_amount = effects.GrainAmount,
                grain_size = effects.GrainSize,
                grain_roughness = effects.GrainRoughness
            };
        }

        if (effectiveVersion >= 6)
        {
            edits["detail"] = new
            {
                sharpening = detail.Sharpening,
                clarity = detail.Clarity,
                dehaze = detail.Dehaze,
                denoise = detail.Denoise
            };
        }

        if (effectiveVersion >= 7)
        {
            edits["look"] = new
            {
                path = look.AssetPath(lookDirectory),
                sha256 = HDRLookSettings.IsFingerprint(look.Sha256) ? look.Sha256 : null,
                strength = look.Strength
            };
        }

        var state = new
        {
            schema_version = schemaVersion,
            processing = new { family = "rawlab_hdr", version = effectiveVersion, quality = "standard" },
            edits,
            output = outputSharpening == OutputSharpening.Off
                ? null
                : new { output_sharpening = outputSharpening.WireValue() }
        };
        return JsonSerializer.Serialize(state, CanonicalStateJsonOptions);
    }

    private static object ToCanonicalGeometryObject(GeometrySettings geometry) => new
    {
        crop = new { x = geometry.CropX, y = geometry.CropY, width = geometry.CropWidth, height = geometry.CropHeight },
        quarter_turns = geometry.QuarterTurns,
        flip_horizontal = geometry.FlipHorizontal,
        flip_vertical = geometry.FlipVertical,
        straighten_degrees = geometry.StraightenDegrees,
        perspective = new { horizontal = geometry.PerspectiveHorizontal, vertical = geometry.PerspectiveVertical }
    };

    internal static string ToCameraDevelopmentEditStateJson(
        int processingVersion,
        HDRCameraDevelopmentSettings? development,
        bool useAi,
        string? cameraProfileDirectory = null,
        bool rawDetail = true,
        CaptureSharpeningSettings? captureSharpening = null,
        GeometrySettings? geometry = null)
    {
        var camera = development ?? new();
        var clampedVersion = Math.Clamp(processingVersion, 1, ProcessingIdentity.MaxSupportedVersion);
        var effectiveCs = ProcessingIdentity.HasRawFrontEndV4(clampedVersion)
            ? CaptureSharpeningSettings.ResolveEffective(rawDetail, captureSharpening)
            : CaptureSharpeningSettings.Default;
        effectiveCs.Validate();
        var cameraDev = new
        {
            version = 1,
            wb_mode = camera.CustomWhiteBalance ? "temperature" : "as_shot",
            temperature = camera.CustomWhiteBalance ? camera.Temperature : 0.0,
            tint = camera.CustomWhiteBalance ? camera.Tint : 0.0,
            exposure_reference = camera.SensorExposure ? "sensor" : "metadata",
            fbdd_level = camera.FbddLevel,
            lens_distortion = camera.LensDistortion,
            lens_tca = camera.LensTca,
            lens_vignetting = camera.LensVignetting,
            lens_auto_crop = camera.LensAutoCrop,
            lens_profile_id = camera.LensProfile,
            camera_profile = camera.CameraProfile is { } profile
                ? new { path = profile.RequireAsset(cameraProfileDirectory), sha256 = profile.Sha256 }
                : null,
            use_ai = useAi,
            processing_version = clampedVersion,
            raw_detail = ProcessingIdentity.HasRawFrontEndV4(clampedVersion) && effectiveCs.IsLegacyV4SimpleOff ? "off" : null,
            capture_sharpening = ProcessingIdentity.HasRawFrontEndV4(clampedVersion) && effectiveCs.RequiresSchemaV27 ? effectiveCs.ToCanonicalPayloadObject() : null
        };
        if (geometry == null)
            return JsonSerializer.Serialize(new { camera_development = cameraDev }, CanonicalStateJsonOptions);
        return JsonSerializer.Serialize(
            new { camera_development = cameraDev, edits = new { geometry = ToCanonicalGeometryObject(geometry) } },
            CanonicalStateJsonOptions);
    }

    public static HDRSettings Enabling(HDRSettings? stored, HDRSettings initial, bool sourceIsHDR)
    {
        if (!sourceIsHDR) throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        if (stored is { } existing)
        {
            if (!existing.IsValid) throw new HDRModeException(HDRModeFailure.InvalidSettings);
            return existing with { Mode = HDRMode.Hdr };
        }
        var result = initial with { Mode = HDRMode.Hdr, Temperature = 6500, Tint = 0 };
        if (!result.IsValid) throw new HDRModeException(HDRModeFailure.InvalidSettings);
        return result;
    }

    internal static bool GeometryIsValid(GeometrySettings value) =>
        new[] { value.CropX, value.CropY, value.CropWidth, value.CropHeight, value.StraightenDegrees,
         value.PerspectiveHorizontal, value.PerspectiveVertical }.All(double.IsFinite) &&
        value.CropX >= 0 && value.CropY >= 0 && value.CropWidth > 0 && value.CropHeight > 0 &&
        value.CropX + value.CropWidth <= 1 && value.CropY + value.CropHeight <= 1 && value.QuarterTurns is >= 0 and <= 3 &&
        value.StraightenDegrees is >= -45 and <= 45 && value.PerspectiveHorizontal is >= -1 and <= 1 &&
        value.PerspectiveVertical is >= -1 and <= 1;
}

public enum HDRIntent { Preview = 0, Final = 1 }
public enum HDRModeFailure { UnsupportedSource, InvalidSettings }
public sealed class HDRModeException(HDRModeFailure failure) : IOException(LocalizedMessage(failure))
{
    public HDRModeFailure Failure { get; } = failure;
    private static string LocalizedMessage(HDRModeFailure failure) => failure switch {
        HDRModeFailure.UnsupportedSource => Loc.Text("此照片没有可编辑的 HDR 增益图。"),
        _ => Loc.Text("HDR 调整记录无效，原有文件未被覆盖。")
    };
}

internal sealed class HDRSettingsJsonConverter : JsonConverter<HDRSettings>
{
    private static readonly HashSet<string> Keys = ["record_version", "hdr_processing_version", "mode", "exposure_ev",
        "relative_temperature", "relative_tint", "contrast", "highlights", "shadows", "saturation", "geometry"];
    private static readonly HashSet<string> GeometryKeys = ["cropX", "cropY", "cropWidth", "cropHeight", "quarterTurns",
        "flipHorizontal", "flipVertical", "straightenDegrees", "perspectiveHorizontal", "perspectiveVertical"];
    private static readonly JsonSerializerOptions CamelCaseOptions = new() {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase, IgnoreReadOnlyProperties = true
    };
    private static readonly JsonSerializerOptions EffectsOptions = new() {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower, IgnoreReadOnlyProperties = true
    };
    private static readonly string[] EffectsKeys = Enum.GetNames<PhotoEffectParameter>()
        .Select(JsonNamingPolicy.SnakeCaseLower.ConvertName).Order(StringComparer.Ordinal).ToArray();

    public override HDRSettings Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        using var document = JsonDocument.ParseValue(ref reader);
        var value = document.RootElement;
        if (value.ValueKind != JsonValueKind.Object) throw new JsonException("HDR settings must be an object");
        var properties = value.EnumerateObject().ToArray();
        var names = properties.Select(property => property.Name).ToArray();
        var extended = value.TryGetProperty("tone", out var toneValue);
        var color = value.TryGetProperty("color", out var colorValue);
        var rendition = value.TryGetProperty("rendition", out var renditionValue);
        var effects = value.TryGetProperty("effects", out var effectsValue);
        var detail = value.TryGetProperty("detail", out var detailValue);
        var look = value.TryGetProperty("look", out var lookValue);
        var camera = value.TryGetProperty("camera_development", out var cameraValue);
        if (properties.Length != Keys.Count + (extended ? 1 : 0) + (color ? 1 : 0) + (rendition ? 1 : 0) + (effects ? 1 : 0) + (detail ? 1 : 0) + (look ? 1 : 0) + (camera ? 1 : 0) ||
            names.Distinct(StringComparer.Ordinal).Count() != names.Length ||
            names.Any(name => name is not ("tone" or "color" or "rendition" or "effects" or "detail" or "look" or "camera_development") && !Keys.Contains(name)))
            throw new JsonException("Unsupported HDR settings field");
        int Integer(string name) => value.GetProperty(name).GetInt32();
        double Number(string name) => value.GetProperty(name).GetDouble();
        var parsedTone = extended ? ReadTone(toneValue) : null;
        var parsedColor = color ? ReadColor(colorValue) : null;
        var version = parsedTone?.Curve.HasFreeEndpointX == true ? 10
            : (parsedTone?.Curve.HasV2Extensions == true || parsedColor?.Grading.HasV2Extensions == true) ? 9
            : parsedTone?.Curve.HasChannelCurves == true ? 8 : look ? 7 : detail ? 6 : effects ? 5 : rendition ? 4 : color ? 3 : extended ? 2 : 1;
        if (look && !detail || detail && !effects || effects && !rendition || rendition && !color || color && !extended ||
            Integer("record_version") != (version >= 9 ? version + 1 : version == 8 ? 9 : camera ? 8 : version) || Integer("hdr_processing_version") != version)
            throw new JsonException("Unsupported HDR settings version");
        var mode = value.GetProperty("mode").GetString() switch {
            "sdr" => HDRMode.Sdr, "hdr" => HDRMode.Hdr, _ => throw new JsonException("Invalid HDR mode")
        };
        var geometryValue = value.GetProperty("geometry");
        if (geometryValue.ValueKind != JsonValueKind.Object || geometryValue.EnumerateObject().Any(p => !GeometryKeys.Contains(p.Name)))
            throw new JsonException("Invalid HDR geometry");
        var geometry = geometryValue.Deserialize<GeometrySettings>(CamelCaseOptions) ?? new();
        var result = new HDRSettings {
            Mode = mode,
            Exposure = Number("exposure_ev"), Temperature = Number("relative_temperature"), Tint = Number("relative_tint"),
            Contrast = Number("contrast"), Highlights = Number("highlights"), Shadows = Number("shadows"),
            Saturation = Number("saturation"), Geometry = geometry, Tone = parsedTone,
            Color = parsedColor,
            Rendition = rendition ? ReadRendition(renditionValue) : null,
            Effects = effects ? ReadEffects(effectsValue) : null,
            Detail = detail ? ReadDetail(detailValue) : null,
            Look = look ? ReadLook(lookValue) : null,
            CameraDevelopment = camera ? ReadCameraDevelopment(cameraValue) : null
        };
        if (!result.IsValid) throw new JsonException("Invalid HDR settings parameters");
        return result;
    }

    private static HDRCameraDevelopmentSettings ReadCameraDevelopment(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object) throw new JsonException("Invalid camera RAW HDR development");
        var keys = value.EnumerateObject().Select(p => p.Name).ToArray();
        if (keys.Count(key => key == "lens_vignetting") > 1 || keys.Count(key => key == "lens_profile") > 1 || keys.Count(key => key == "camera_profile") > 1 ||
            !keys.Where(key => key is not "lens_profile" and not "camera_profile" and not "lens_vignetting").Order(StringComparer.Ordinal)
            .SequenceEqual(new[] { "exposure_reference", "fbdd_level", "lens_auto_crop", "lens_distortion", "lens_tca",
                "temperature", "tint", "version", "white_balance_mode" }) || value.GetProperty("version").GetInt32() != 1)
            throw new JsonException("Unsupported camera RAW HDR development fields");
        HDRCameraProfile? cameraProfile = null;
        if (value.TryGetProperty("camera_profile", out var cameraProfileValue)) {
            if (cameraProfileValue.ValueKind != JsonValueKind.Object || !cameraProfileValue.EnumerateObject().Select(p => p.Name)
                .Order(StringComparer.Ordinal).SequenceEqual(new[] { "name", "sha256" }))
                throw new JsonException("Invalid HDR camera profile fields");
            cameraProfile = new(cameraProfileValue.GetProperty("sha256").GetString() ?? "", cameraProfileValue.GetProperty("name").GetString() ?? "");
        }
        return new(value.GetProperty("white_balance_mode").GetString() switch {
            "as_shot" => false, "temperature" => true, _ => throw new JsonException("Invalid camera white balance mode")
        }, value.GetProperty("temperature").GetDouble(), value.GetProperty("tint").GetDouble(),
            value.GetProperty("exposure_reference").GetString() switch {
                "metadata" => false, "sensor" => true, _ => throw new JsonException("Invalid RAW exposure reference")
            },
            value.GetProperty("fbdd_level").GetInt32(), value.GetProperty("lens_distortion").GetBoolean(),
            value.GetProperty("lens_tca").GetBoolean(), value.GetProperty("lens_auto_crop").GetBoolean(),
            value.TryGetProperty("lens_profile", out var profile) ? profile.GetString() : null, cameraProfile, value.TryGetProperty("lens_vignetting", out var vignette) && vignette.GetBoolean());
    }

    internal static HDRLookSettings ReadLook(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object || !value.EnumerateObject().Select(p => p.Name)
            .Order(StringComparer.Ordinal).SequenceEqual(new[] { "name", "sha256", "strength" }))
            throw new JsonException("Unsupported HDR look field");
        return new(value.GetProperty("sha256").GetString(), value.GetProperty("name").GetString(), value.GetProperty("strength").GetDouble());
    }

    private static HDRDetailSettings ReadDetail(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object || !value.EnumerateObject().Select(p => p.Name)
            .Order(StringComparer.Ordinal).SequenceEqual(new[] { "clarity", "dehaze", "denoise", "sharpening" }))
            throw new JsonException("Unsupported HDR detail field");
        return new(value.GetProperty("sharpening").GetDouble(), value.GetProperty("clarity").GetDouble(),
            value.GetProperty("dehaze").GetDouble(), value.GetProperty("denoise").GetDouble());
    }

    private static PhotoEffectsSettings ReadEffects(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object ||
            !value.EnumerateObject().Select(p => p.Name).Order(StringComparer.Ordinal).SequenceEqual(EffectsKeys))
            throw new JsonException("Unsupported HDR effects field");
        return value.Deserialize<PhotoEffectsSettings>(EffectsOptions)!;
    }

    private static HDRRenditionSettings ReadRendition(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object || !value.EnumerateObject().Select(p => p.Name)
            .Order(StringComparer.Ordinal).SequenceEqual(new[] { "peak_limit_ev", "sdr_contrast", "sdr_exposure_ev", "sdr_saturation" }))
            throw new JsonException("Unsupported HDR rendition field");
        return new() {
            PeakLimitEV = value.GetProperty("peak_limit_ev").GetDouble(), SdrExposureEV = value.GetProperty("sdr_exposure_ev").GetDouble(),
            SdrContrast = value.GetProperty("sdr_contrast").GetDouble(), SdrSaturation = value.GetProperty("sdr_saturation").GetDouble()
        };
    }

    private static HDRColorSettings ReadColor(JsonElement value)
    {
        static void RequireKeys(JsonElement objectValue, params string[] keys)
        {
            if (objectValue.ValueKind != JsonValueKind.Object ||
                !objectValue.EnumerateObject().Select(p => p.Name).Order(StringComparer.Ordinal).SequenceEqual(keys))
                throw new JsonException("Unsupported HDR color field");
        }
        RequireKeys(value, "grading", "hsl", "vibrance");
        var hsl = value.GetProperty("hsl");
        RequireKeys(hsl, "hue", "lightness", "saturation");
        var channels = new List<double>(24);
        foreach (var name in new[] { "hue", "saturation", "lightness" })
        {
            var axis = hsl.GetProperty(name);
            if (axis.ValueKind != JsonValueKind.Array || axis.GetArrayLength() != 8)
                throw new JsonException("Invalid HDR HSL channel count");
            foreach (var channel in axis.EnumerateArray())
            {
                if (channel.ValueKind != JsonValueKind.Number || !channel.TryGetDouble(out var number) ||
                    number is < -100 or > 100 || !double.IsFinite(number))
                    throw new JsonException("Invalid HDR HSL value");
                channels.Add(number);
            }
        }
        var grading = value.GetProperty("grading");
        return new() {
            Vibrance = value.GetProperty("vibrance").GetDouble(),
            Hsl = new(channels.ToArray()),
            Grading = grading.Deserialize<ColorGradingSettings>(CamelCaseOptions) ?? throw new JsonException("Null HDR grading")
        };
    }

    private static HDRToneSettings ReadTone(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Object || !value.EnumerateObject().Select(p => p.Name)
            .Order(StringComparer.Ordinal).SequenceEqual(new[] { "black_point", "curve", "curve_strength", "white_point" }))
            throw new JsonException("Unsupported HDR tone field");
        return new() {
            BlackPoint = value.GetProperty("black_point").GetDouble(), WhitePoint = value.GetProperty("white_point").GetDouble(),
            CurveStrength = value.GetProperty("curve_strength").GetDouble(), Curve = ToneCurveSettings.Parse(value.GetProperty("curve"))
        };
    }

    public override void Write(Utf8JsonWriter writer, HDRSettings value, JsonSerializerOptions options)
    {
        if (!value.IsValid) throw new JsonException("Invalid HDR settings parameters");
        writer.WriteStartObject();
        writer.WriteNumber("record_version", value.RecordVersion);
        writer.WriteNumber("hdr_processing_version", value.ProcessingVersion);
        if (value.CameraDevelopment is { } camera) {
            writer.WriteStartObject("camera_development");
            writer.WriteNumber("version",1);
            writer.WriteString("white_balance_mode",camera.CustomWhiteBalance ? "temperature" : "as_shot");
            writer.WriteNumber("temperature",camera.Temperature);
            writer.WriteNumber("tint",camera.Tint);
            writer.WriteString("exposure_reference",camera.SensorExposure ? "sensor" : "metadata");
            writer.WriteNumber("fbdd_level",camera.FbddLevel);
            writer.WriteBoolean("lens_distortion",camera.LensDistortion);
            writer.WriteBoolean("lens_tca",camera.LensTca);
            if (camera.LensVignetting) writer.WriteBoolean("lens_vignetting",true);
            writer.WriteBoolean("lens_auto_crop",camera.LensAutoCrop);
            if (camera.LensProfile != null) writer.WriteString("lens_profile",camera.LensProfile);
            if (camera.CameraProfile is { } profile) {
                writer.WriteStartObject("camera_profile");
                writer.WriteString("sha256",profile.Sha256);
                writer.WriteString("name",profile.Name);
                writer.WriteEndObject();
            }
            writer.WriteEndObject();
        }
        writer.WriteString("mode", value.Mode == HDRMode.Hdr ? "hdr" : "sdr");
        writer.WriteNumber("exposure_ev", value.Exposure);
        writer.WriteNumber("relative_temperature", value.Temperature);
        writer.WriteNumber("relative_tint", value.Tint);
        writer.WriteNumber("contrast", value.Contrast);
        writer.WriteNumber("highlights", value.Highlights);
        writer.WriteNumber("shadows", value.Shadows);
        writer.WriteNumber("saturation", value.Saturation);
        writer.WritePropertyName("geometry");
        JsonSerializer.Serialize(writer, value.Geometry, CamelCaseOptions);
        if (value.Tone is { } tone) {
            writer.WriteStartObject("tone");
            writer.WriteNumber("black_point", tone.BlackPoint);
            writer.WriteNumber("white_point", tone.WhitePoint);
            writer.WriteNumber("curve_strength", tone.CurveStrength);
            writer.WritePropertyName("curve");
            JsonSerializer.Serialize(writer, tone.Curve, options);
            writer.WriteEndObject();
        }
        if (value.Color is { } color) {
            writer.WriteStartObject("color");
            writer.WriteNumber("vibrance", color.Vibrance);
            writer.WritePropertyName("hsl");
            var values = color.Hsl.Values;
            JsonSerializer.Serialize(writer, new { hue = values[0..8], saturation = values[8..16], lightness = values[16..24] });
            writer.WritePropertyName("grading");
            JsonSerializer.Serialize(writer, color.Grading, CamelCaseOptions);
            writer.WriteEndObject();
        }
        if (value.Rendition is { } rendition) {
            writer.WriteStartObject("rendition");
            writer.WriteNumber("peak_limit_ev", rendition.PeakLimitEV);
            writer.WriteNumber("sdr_exposure_ev", rendition.SdrExposureEV);
            writer.WriteNumber("sdr_contrast", rendition.SdrContrast);
            writer.WriteNumber("sdr_saturation", rendition.SdrSaturation);
            writer.WriteEndObject();
        }
        if (value.Effects is { } effects) {
            writer.WritePropertyName("effects");
            JsonSerializer.Serialize(writer, effects, EffectsOptions);
        }
        if (value.Detail is { } detail) {
            writer.WriteStartObject("detail");
            writer.WriteNumber("sharpening", detail.Sharpening);
            writer.WriteNumber("clarity", detail.Clarity);
            writer.WriteNumber("dehaze", detail.Dehaze);
            writer.WriteNumber("denoise", detail.Denoise);
            writer.WriteEndObject();
        }
        if (value.Look is { } look) {
            writer.WriteStartObject("look");
            writer.WriteString("sha256", look.Sha256);
            writer.WriteString("name", look.Name);
            writer.WriteNumber("strength", look.Strength);
            writer.WriteEndObject();
        }
        writer.WriteEndObject();
    }
}
