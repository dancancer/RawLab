using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public enum CaptureSharpeningRadiusMode
{
    V4Legacy = 0,
    Auto = 1,
    Manual = 2
}

public enum CaptureSharpeningThresholdMode
{
    Auto = 0,
    Manual = 1
}

public enum CaptureSharpeningAutoSource
{
    None = 0,
    ExifAndImage = 1,
    ExifOnly = 2,
    ImageOnly = 3,
    Fallback = 4
}

[JsonConverter(typeof(CaptureSharpeningSettingsJsonConverter))]
public sealed record CaptureSharpeningSettings(
    bool Enabled = true,
    CaptureSharpeningRadiusMode RadiusMode = CaptureSharpeningRadiusMode.V4Legacy,
    double Radius = CaptureSharpeningSettings.DefaultRadius,
    CaptureSharpeningThresholdMode ThresholdMode = CaptureSharpeningThresholdMode.Auto,
    double Threshold = CaptureSharpeningSettings.DefaultThreshold,
    int Iterations = CaptureSharpeningSettings.DefaultIterations,
    bool AntiRinging = true,
    double CornerBoost = CaptureSharpeningSettings.DefaultCornerBoost)
{
    public const double RadiusMin = 0.40;
    public const double RadiusMax = 1.50;
    public const double DefaultRadius = 0.80;
    public const double ThresholdMin = 0.0;
    public const double ThresholdMax = 100.0;
    public const double DefaultThreshold = 50.0;
    public const int IterationsMin = 1;
    public const int IterationsMax = 10;
    public const int DefaultIterations = 3;
    public const double CornerBoostMin = 0.0;
    public const double CornerBoostMax = 0.50;
    public const double DefaultCornerBoost = 0.0;

    internal const uint FlagPresent = 1u << 0;
    internal const uint FlagEnabled = 1u << 1;
    internal const uint FlagRadiusAuto = 1u << 2;
    internal const uint FlagRadiusManual = 1u << 3;
    internal const uint FlagThresholdManual = 1u << 4;
    internal const uint FlagAntiRinging = 1u << 5;
    internal const uint FlagAllowedMask = 0x3Fu;

    public static readonly CaptureSharpeningSettings Default = new();
    public static readonly CaptureSharpeningSettings AutoDefault = new(
        Enabled: true,
        RadiusMode: CaptureSharpeningRadiusMode.Auto);

    public bool IsValid =>
        Enum.IsDefined(RadiusMode) &&
        Enum.IsDefined(ThresholdMode) &&
        double.IsFinite(Radius) && Radius is >= RadiusMin and <= RadiusMax &&
        double.IsFinite(Threshold) && Threshold is >= ThresholdMin and <= ThresholdMax &&
        Iterations is >= IterationsMin and <= IterationsMax &&
        double.IsFinite(CornerBoost) && CornerBoost is >= CornerBoostMin and <= CornerBoostMax;

    public void Validate()
    {
        if (!IsValid)
            throw new InvalidDataException("Invalid capture sharpening settings.");
    }

    public bool IsLegacyV4Default =>
        Enabled &&
        RadiusMode == CaptureSharpeningRadiusMode.V4Legacy &&
        Math.Abs(Radius - DefaultRadius) <= 1e-5 &&
        ThresholdMode == CaptureSharpeningThresholdMode.Auto &&
        Math.Abs(Threshold - DefaultThreshold) <= 1e-5 &&
        Iterations == DefaultIterations &&
        AntiRinging &&
        Math.Abs(CornerBoost) <= 1e-6;

    public bool IsLegacyV4SimpleOff =>
        !Enabled &&
        RadiusMode == CaptureSharpeningRadiusMode.V4Legacy &&
        Math.Abs(Radius - DefaultRadius) <= 1e-5 &&
        ThresholdMode == CaptureSharpeningThresholdMode.Auto &&
        Math.Abs(Threshold - DefaultThreshold) <= 1e-5 &&
        Iterations == DefaultIterations &&
        AntiRinging &&
        Math.Abs(CornerBoost) <= 1e-6;

    public bool IsNewRawAutoDefault =>
        Enabled &&
        RadiusMode == CaptureSharpeningRadiusMode.Auto &&
        Math.Abs(Radius - DefaultRadius) <= 1e-5 &&
        ThresholdMode == CaptureSharpeningThresholdMode.Auto &&
        Math.Abs(Threshold - DefaultThreshold) <= 1e-5 &&
        Iterations == DefaultIterations &&
        AntiRinging &&
        Math.Abs(CornerBoost) <= 1e-6;

    public bool RequiresSchemaV27 => !IsLegacyV4Default && !IsLegacyV4SimpleOff;

    public bool HasFineAdjustmentsModified =>
        Iterations != DefaultIterations ||
        !AntiRinging ||
        Math.Abs(CornerBoost) > 1e-6;

    public static CaptureSharpeningSettings ResolveEffective(bool rawDetail, CaptureSharpeningSettings? configured)
    {
        var current = configured ?? Default;
        if (!rawDetail && current.IsLegacyV4Default)
            return current with { Enabled = false };
        return current;
    }

    public uint EncodeFlags()
    {
        uint flags = FlagPresent;
        if (Enabled) flags |= FlagEnabled;
        if (RadiusMode == CaptureSharpeningRadiusMode.Auto) flags |= FlagRadiusAuto;
        else if (RadiusMode == CaptureSharpeningRadiusMode.Manual) flags |= FlagRadiusManual;
        if (ThresholdMode == CaptureSharpeningThresholdMode.Manual) flags |= FlagThresholdManual;
        if (AntiRinging) flags |= FlagAntiRinging;
        return flags;
    }

    public bool TryApplyFlags(uint flags, out CaptureSharpeningSettings updated)
    {
        updated = this;
        if ((flags & ~FlagAllowedMask) != 0u || (flags & FlagPresent) == 0u)
            return false;
        var radiusAuto = (flags & FlagRadiusAuto) != 0u;
        var radiusManual = (flags & FlagRadiusManual) != 0u;
        if (radiusAuto && radiusManual)
            return false;
        updated = this with
        {
            Enabled = (flags & FlagEnabled) != 0u,
            RadiusMode = radiusAuto
                ? CaptureSharpeningRadiusMode.Auto
                : (radiusManual ? CaptureSharpeningRadiusMode.Manual : CaptureSharpeningRadiusMode.V4Legacy),
            ThresholdMode = (flags & FlagThresholdManual) != 0u
                ? CaptureSharpeningThresholdMode.Manual
                : CaptureSharpeningThresholdMode.Auto,
            AntiRinging = (flags & FlagAntiRinging) != 0u
        };
        return true;
    }

    public string RadiusModeWireValue() => RadiusMode switch
    {
        CaptureSharpeningRadiusMode.Auto => "auto",
        CaptureSharpeningRadiusMode.Manual => "manual",
        _ => "v4_legacy"
    };

    public string ThresholdModeWireValue() =>
        ThresholdMode == CaptureSharpeningThresholdMode.Manual ? "manual" : "auto";

    public static CaptureSharpeningRadiusMode ParseRadiusMode(string value) => value switch
    {
        "v4_legacy" or "v4Legacy" or "V4Legacy" => CaptureSharpeningRadiusMode.V4Legacy,
        "auto" or "Auto" => CaptureSharpeningRadiusMode.Auto,
        "manual" or "Manual" => CaptureSharpeningRadiusMode.Manual,
        _ => throw new JsonException($"Invalid capture sharpening radius_mode '{value}'.")
    };

    public static CaptureSharpeningThresholdMode ParseThresholdMode(string value) => value switch
    {
        "auto" or "Auto" => CaptureSharpeningThresholdMode.Auto,
        "manual" or "Manual" => CaptureSharpeningThresholdMode.Manual,
        _ => throw new JsonException($"Invalid capture sharpening threshold_mode '{value}'.")
    };

    public JsonElement ToCanonicalJsonElement() => JsonSerializer.SerializeToElement(new
    {
        enabled = Enabled,
        radius_mode = RadiusModeWireValue(),
        radius = NormalizeZero(Radius),
        threshold_mode = ThresholdModeWireValue(),
        threshold = NormalizeZero(Threshold),
        iterations = Iterations,
        anti_ringing = AntiRinging,
        corner_boost = NormalizeZero(CornerBoost)
    });

    internal object ToCanonicalPayloadObject() => new
    {
        enabled = Enabled,
        radius_mode = RadiusModeWireValue(),
        radius = NormalizeZero(Radius),
        threshold_mode = ThresholdModeWireValue(),
        threshold = NormalizeZero(Threshold),
        iterations = Iterations,
        anti_ringing = AntiRinging,
        corner_boost = NormalizeZero(CornerBoost)
    };

    public static CaptureSharpeningSettings FromCanonicalJson(JsonElement element) =>
        ParseJsonObject(element, strictCanonicalKeys: true);

    public static CaptureSharpeningSettings FromStoredJson(JsonElement element) =>
        ParseJsonObject(element, strictCanonicalKeys: false);

    private static double NormalizeZero(double v) => v == 0.0 ? 0.0 : v;

    private static CaptureSharpeningSettings ParseJsonObject(JsonElement obj, bool strictCanonicalKeys)
    {
        if (obj.ValueKind != JsonValueKind.Object)
            throw new JsonException("capture_sharpening must be a JSON object.");

        var enabled = true;
        var radiusMode = CaptureSharpeningRadiusMode.V4Legacy;
        var radius = DefaultRadius;
        var thresholdMode = CaptureSharpeningThresholdMode.Auto;
        var threshold = DefaultThreshold;
        var iterations = DefaultIterations;
        var antiRinging = true;
        var cornerBoost = DefaultCornerBoost;

        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var prop in obj.EnumerateObject())
        {
            var canonicalKey = strictCanonicalKeys
                ? prop.Name
                : prop.Name switch
                {
                    "enabled" or "Enabled" => "enabled",
                    "radius_mode" or "radiusMode" or "RadiusMode" => "radius_mode",
                    "radius" or "Radius" => "radius",
                    "threshold_mode" or "thresholdMode" or "ThresholdMode" => "threshold_mode",
                    "threshold" or "Threshold" => "threshold",
                    "iterations" or "Iterations" => "iterations",
                    "anti_ringing" or "antiRinging" or "AntiRinging" => "anti_ringing",
                    "corner_boost" or "cornerBoost" or "CornerBoost" => "corner_boost",
                    _ => prop.Name
                };
            if (!seen.Add(canonicalKey))
                throw new JsonException($"Duplicate capture_sharpening property '{prop.Name}'.");

            switch (canonicalKey)
            {
                case "enabled":
                    enabled = ReadStrictBool(prop.Value, "enabled");
                    break;
                case "radius_mode":
                    radiusMode = ReadRadiusMode(prop.Value, strictCanonicalKeys);
                    break;
                case "radius":
                    radius = ReadBoundedDouble(prop.Value, "radius", RadiusMin, RadiusMax);
                    break;
                case "threshold_mode":
                    thresholdMode = ReadThresholdMode(prop.Value, strictCanonicalKeys);
                    break;
                case "threshold":
                    threshold = ReadBoundedDouble(prop.Value, "threshold", ThresholdMin, ThresholdMax);
                    break;
                case "iterations":
                    iterations = ReadBoundedInt(prop.Value, "iterations", IterationsMin, IterationsMax);
                    break;
                case "anti_ringing":
                    antiRinging = ReadStrictBool(prop.Value, "anti_ringing");
                    break;
                case "corner_boost":
                    cornerBoost = ReadBoundedDouble(prop.Value, "corner_boost", CornerBoostMin, CornerBoostMax);
                    break;
                default:
                    throw new JsonException($"Unknown capture_sharpening property '{prop.Name}'.");
            }
        }

        var result = new CaptureSharpeningSettings(
            Enabled: enabled,
            RadiusMode: radiusMode,
            Radius: NormalizeZero(radius),
            ThresholdMode: thresholdMode,
            Threshold: NormalizeZero(threshold),
            Iterations: iterations,
            AntiRinging: antiRinging,
            CornerBoost: NormalizeZero(cornerBoost));
        if (!result.IsValid)
            throw new JsonException("capture_sharpening configuration is invalid.");
        return result;
    }

    private static bool ReadStrictBool(JsonElement value, string key) => value.ValueKind switch
    {
        JsonValueKind.True => true,
        JsonValueKind.False => false,
        _ => throw new JsonException($"capture_sharpening.{key} must be a boolean.")
    };

    private static double ReadBoundedDouble(JsonElement value, string key, double min, double max)
    {
        if (value.ValueKind != JsonValueKind.Number || !value.TryGetDouble(out var d) || !double.IsFinite(d))
            throw new JsonException($"capture_sharpening.{key} must be a finite number.");
        if (d < min || d > max)
            throw new JsonException($"capture_sharpening.{key} is out of range.");
        return d;
    }

    private static int ReadBoundedInt(JsonElement value, string key, int min, int max)
    {
        if (value.ValueKind != JsonValueKind.Number || !value.TryGetInt32(out var iv))
            throw new JsonException($"capture_sharpening.{key} must be an integer.");
        if (iv < min || iv > max)
            throw new JsonException($"capture_sharpening.{key} is out of range.");
        return iv;
    }

    private static CaptureSharpeningRadiusMode ReadRadiusMode(JsonElement value, bool strict)
    {
        if (value.ValueKind == JsonValueKind.String)
        {
            var text = value.GetString() ?? "";
            if (strict && text is not ("v4_legacy" or "auto" or "manual"))
                throw new JsonException($"Invalid capture_sharpening.radius_mode '{text}'.");
            return ParseRadiusMode(text);
        }
        if (!strict && value.ValueKind == JsonValueKind.Number && value.TryGetInt32(out var iv) &&
            Enum.IsDefined((CaptureSharpeningRadiusMode)iv))
            return (CaptureSharpeningRadiusMode)iv;
        throw new JsonException("capture_sharpening.radius_mode must be a string.");
    }

    private static CaptureSharpeningThresholdMode ReadThresholdMode(JsonElement value, bool strict)
    {
        if (value.ValueKind == JsonValueKind.String)
        {
            var text = value.GetString() ?? "";
            if (strict && text is not ("auto" or "manual"))
                throw new JsonException($"Invalid capture_sharpening.threshold_mode '{text}'.");
            return ParseThresholdMode(text);
        }
        if (!strict && value.ValueKind == JsonValueKind.Number && value.TryGetInt32(out var iv) &&
            Enum.IsDefined((CaptureSharpeningThresholdMode)iv))
            return (CaptureSharpeningThresholdMode)iv;
        throw new JsonException("capture_sharpening.threshold_mode must be a string.");
    }
}

public sealed class CaptureSharpeningSettingsJsonConverter : JsonConverter<CaptureSharpeningSettings>
{
    public override CaptureSharpeningSettings Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        using var doc = JsonDocument.ParseValue(ref reader);
        return CaptureSharpeningSettings.FromStoredJson(doc.RootElement);
    }

    public override void Write(Utf8JsonWriter writer, CaptureSharpeningSettings value, JsonSerializerOptions options)
    {
        writer.WriteStartObject();
        writer.WriteBoolean("Enabled", value.Enabled);
        writer.WriteString("RadiusMode", value.RadiusModeWireValue());
        writer.WriteNumber("Radius", value.Radius == 0.0 ? 0.0 : value.Radius);
        writer.WriteString("ThresholdMode", value.ThresholdModeWireValue());
        writer.WriteNumber("Threshold", value.Threshold == 0.0 ? 0.0 : value.Threshold);
        writer.WriteNumber("Iterations", value.Iterations);
        writer.WriteBoolean("AntiRinging", value.AntiRinging);
        writer.WriteNumber("CornerBoost", value.CornerBoost == 0.0 ? 0.0 : value.CornerBoost);
        writer.WriteEndObject();
    }
}

public sealed record CaptureSharpeningReport(
    bool Requested,
    bool Eligible,
    bool Applied,
    CaptureSharpeningAutoSource AutoSource,
    int NoiseTiles,
    int Iterations,
    ulong ClippedPixels,
    float AppliedSigma,
    float EstimatedAutoSigma,
    float DiffractionSigma,
    float ImageSigma,
    float PixelPitchUm,
    float Aperture,
    float CornerBoost,
    float MeanMask)
{
    internal static CaptureSharpeningReport FromNative(Native.CaptureSharpeningReportV1 raw) => new(
        Requested: raw.Requested != 0u,
        Eligible: raw.Eligible != 0u,
        Applied: raw.Applied != 0u,
        AutoSource: Enum.IsDefined(raw.AutoSource) ? raw.AutoSource : CaptureSharpeningAutoSource.None,
        NoiseTiles: raw.NoiseTiles,
        Iterations: raw.Iterations,
        ClippedPixels: raw.ClippedPixels,
        AppliedSigma: raw.AppliedSigma,
        EstimatedAutoSigma: raw.EstimatedAutoSigma,
        DiffractionSigma: raw.DiffractionSigma,
        ImageSigma: raw.ImageSigma,
        PixelPitchUm: raw.PixelPitchUm,
        Aperture: raw.Aperture,
        CornerBoost: raw.CornerBoost,
        MeanMask: raw.MeanMask);
}

public sealed record CaptureSharpeningDefaults
{
    public const string EnabledPreferenceKey = "rawlab.defaultCaptureSharpeningEnabled";
    public const string RadiusModePreferenceKey = "rawlab.defaultCaptureSharpeningRadiusMode";
    public const string RadiusPxPreferenceKey = "rawlab.defaultCaptureSharpeningRadiusPx";
    public const string RadiusModeAuto = "auto";
    public const string RadiusModeFixed = "fixed";

    [JsonPropertyName(EnabledPreferenceKey)]
    public bool Enabled { get; init; } = true;

    [JsonPropertyName(RadiusModePreferenceKey)]
    public string RadiusMode { get; init; } = RadiusModeAuto;

    [JsonPropertyName(RadiusPxPreferenceKey)]
    public double RadiusPx { get; init; } = CaptureSharpeningSettings.DefaultRadius;

    public CaptureSharpeningDefaults Normalized()
    {
        var normalizedMode = string.Equals(RadiusMode, RadiusModeFixed, StringComparison.OrdinalIgnoreCase)
            ? RadiusModeFixed
            : RadiusModeAuto;
        var normalizedRadius = double.IsFinite(RadiusPx)
            ? Math.Clamp(RadiusPx, CaptureSharpeningSettings.RadiusMin, CaptureSharpeningSettings.RadiusMax)
            : CaptureSharpeningSettings.DefaultRadius;
        return new CaptureSharpeningDefaults
        {
            Enabled = Enabled,
            RadiusMode = normalizedMode,
            RadiusPx = Math.Round(normalizedRadius, 2, MidpointRounding.AwayFromZero)
        };
    }

    public CaptureSharpeningSettings ToNewRawSettings()
    {
        var norm = Normalized();
        return new CaptureSharpeningSettings(
            Enabled: norm.Enabled,
            RadiusMode: norm.RadiusMode == RadiusModeFixed
                ? CaptureSharpeningRadiusMode.Manual
                : CaptureSharpeningRadiusMode.Auto,
            Radius: norm.RadiusPx);
    }
}

internal sealed class CaptureSharpeningPreferenceStore(string path)
{
    internal static string DefaultPath => AppPaths.Default.CaptureSharpeningPreferencesPath;
    internal string PathName { get; } = path;

    internal CaptureSharpeningDefaults Read()
    {
        try
        {
            if (!File.Exists(PathName) || new FileInfo(PathName).Length > 16384)
                return new CaptureSharpeningDefaults();
            return AtomicJson.Read<CaptureSharpeningDefaults>(PathName).Normalized();
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or JsonException)
        {
            return new CaptureSharpeningDefaults();
        }
    }

    internal void Save(CaptureSharpeningDefaults value)
    {
        ArgumentNullException.ThrowIfNull(value);
        AtomicJson.Write(PathName, value.Normalized());
    }
}
