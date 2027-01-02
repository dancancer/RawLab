using System.Globalization;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public static class LocalMaskLimits
{
    public const int MaxLayers = 16;
    public const int MaxComponentsPerLayer = 16;
    public const int MaxBrushStrokesPerComponent = 128;
    public const int MaxBrushPointsPerStroke = 512;
    public const int MaxBrushPointsPerLayer = 32768;
    public const int MaxIdUtf8Bytes = 64;
    public const int MaxNameUtf8Bytes = 128;
}

public enum LocalMaskComponentKind
{
    LinearGradient = 0,
    RadialGradient = 1,
    Brush = 2,
    LuminanceRange = 3,
    ColorRange = 4,
    LowSatProtect = 5,
    Raster = 6
}

public enum LocalMaskOp
{
    Add = 0,
    Subtract = 1,
    Intersect = 2
}

public readonly record struct LocalMaskPoint(double X, double Y)
{
    internal static bool IsFiniteInRange(double value, double min, double max) =>
        double.IsFinite(value) && value >= min && value <= max;

    internal bool IsValidNormalized(double min = -2.0, double max = 3.0) =>
        IsFiniteInRange(X, min, max) && IsFiniteInRange(Y, min, max);

    internal static LocalMaskPoint Canonicalize(double x, double y) =>
        new(NormalizeZero(x), NormalizeZero(y));

    internal static double NormalizeZero(double value) => value == 0.0 ? 0.0 : value;
}

public sealed record LocalMaskLinearParams(
    LocalMaskPoint Start,
    LocalMaskPoint End,
    double Feather = 50.0)
{
    public LocalMaskLinearParams()
        : this(new LocalMaskPoint(0.25, 0.5), new LocalMaskPoint(0.75, 0.5), 50.0)
    {
    }

    public bool IsValid =>
        Start.IsValidNormalized(-2.0, 3.0) &&
        End.IsValidNormalized(-2.0, 3.0) &&
        LocalMaskPoint.IsFiniteInRange(Feather, 0.0, 100.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask linear gradient parameters.");
    }
}

public sealed record LocalMaskRadialParams(
    LocalMaskPoint Center,
    double RadiusX = 0.25,
    double RadiusY = 0.25,
    double RotationDeg = 0.0,
    double Feather = 50.0,
    double Midpoint = 50.0)
{
    public LocalMaskRadialParams()
        : this(new LocalMaskPoint(0.5, 0.5), 0.25, 0.25, 0.0, 50.0, 50.0)
    {
    }

    public bool IsValid =>
        Center.IsValidNormalized(-2.0, 3.0) &&
        LocalMaskPoint.IsFiniteInRange(RadiusX, 0.0001, 4.0) &&
        LocalMaskPoint.IsFiniteInRange(RadiusY, 0.0001, 4.0) &&
        LocalMaskPoint.IsFiniteInRange(RotationDeg, -180.0, 180.0) &&
        LocalMaskPoint.IsFiniteInRange(Feather, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(Midpoint, 0.0, 100.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask radial gradient parameters.");
    }
}

public sealed class LocalMaskBrushStroke : IEquatable<LocalMaskBrushStroke>
{
    public double Radius { get; }
    public double Feather { get; }
    public double Flow { get; }
    public double Density { get; }
    public bool AutoMask { get; }
    public bool Erase { get; }
    public IReadOnlyList<LocalMaskPoint> Points { get; }

    public LocalMaskBrushStroke(
        IEnumerable<LocalMaskPoint> points,
        double radius = 0.05,
        double feather = 50.0,
        double flow = 100.0,
        double density = 100.0,
        bool autoMask = false,
        bool erase = false)
    {
        Points = Array.AsReadOnly((points ?? throw new ArgumentNullException(nameof(points))).ToArray());
        Radius = LocalMaskPoint.NormalizeZero(radius);
        Feather = LocalMaskPoint.NormalizeZero(feather);
        Flow = LocalMaskPoint.NormalizeZero(flow);
        Density = LocalMaskPoint.NormalizeZero(density);
        AutoMask = autoMask;
        Erase = erase;
    }

    public bool IsValid =>
        LocalMaskPoint.IsFiniteInRange(Radius, 0.0005, 0.5) &&
        LocalMaskPoint.IsFiniteInRange(Feather, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(Flow, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(Density, 0.0, 100.0) &&
        Points.Count is >= 1 and <= LocalMaskLimits.MaxBrushPointsPerStroke &&
        Points.All(p => p.IsValidNormalized(-1.0, 2.0));

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask brush stroke.");
    }

    public bool Equals(LocalMaskBrushStroke? other) =>
        other != null &&
        Radius == other.Radius &&
        Feather == other.Feather &&
        Flow == other.Flow &&
        Density == other.Density &&
        AutoMask == other.AutoMask &&
        Erase == other.Erase &&
        Points.SequenceEqual(other.Points);

    public override bool Equals(object? obj) => obj is LocalMaskBrushStroke other && Equals(other);

    public override int GetHashCode()
    {
        var hash = HashCode.Combine(Radius, Feather, Flow, Density, AutoMask, Erase, Points.Count);
        foreach (var p in Points) hash = HashCode.Combine(hash, p);
        return hash;
    }
}

public sealed class LocalMaskBrushParams : IEquatable<LocalMaskBrushParams>
{
    public IReadOnlyList<LocalMaskBrushStroke> Strokes { get; }

    public LocalMaskBrushParams(IEnumerable<LocalMaskBrushStroke>? strokes = null)
    {
        Strokes = Array.AsReadOnly((strokes ?? []).ToArray());
    }

    public bool IsValid =>
        Strokes.Count <= LocalMaskLimits.MaxBrushStrokesPerComponent &&
        Strokes.All(s => s != null && s.IsValid);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask brush parameters.");
    }

    public bool Equals(LocalMaskBrushParams? other) =>
        other != null && Strokes.SequenceEqual(other.Strokes);

    public override bool Equals(object? obj) => obj is LocalMaskBrushParams other && Equals(other);

    public override int GetHashCode()
    {
        var hash = Strokes.Count;
        foreach (var s in Strokes) hash = HashCode.Combine(hash, s);
        return hash;
    }
}

public sealed record LocalMaskLuminanceRangeParams(
    double Low = 0.0,
    double High = 1.0,
    double LowFeather = 0.1,
    double HighFeather = 0.1)
{
    public bool IsValid =>
        LocalMaskPoint.IsFiniteInRange(Low, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(High, 0.0, 1.0) &&
        Low <= High &&
        LocalMaskPoint.IsFiniteInRange(LowFeather, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(HighFeather, 0.0, 1.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid luminance range parameters.");
    }
}

public sealed record LocalMaskColorRangeParams(
    double SrcHue = 0.0,
    double SrcSaturation = 0.5,
    double SrcLuminance = 0.5,
    double Range = 50.0,
    double HueRange = 50.0,
    double SatRange = 50.0,
    double LumRange = 50.0)
{
    public bool IsValid =>
        double.IsFinite(SrcHue) && SrcHue >= 0.0 && SrcHue < 360.0 &&
        LocalMaskPoint.IsFiniteInRange(SrcSaturation, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(SrcLuminance, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Range, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(HueRange, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(SatRange, 0.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(LumRange, 0.0, 100.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid color range parameters.");
    }
}

public sealed record LocalMaskLowSatProtectParams(
    double Threshold = 0.12,
    double Feather = 0.1,
    double Strength = 50.0)
{
    public bool IsValid =>
        LocalMaskPoint.IsFiniteInRange(Threshold, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Feather, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Strength, 0.0, 100.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid low-saturation protect parameters.");
    }
}

public sealed class LocalMaskComponent : IEquatable<LocalMaskComponent>
{
    public string Id { get; }
    public LocalMaskComponentKind Kind { get; }
    public LocalMaskOp Op { get; }
    public bool Enabled { get; }
    public bool Inverted { get; }
    public double Opacity { get; }
    public LocalMaskLinearParams? Linear { get; }
    public LocalMaskRadialParams? Radial { get; }
    public LocalMaskBrushParams? Brush { get; }
    public LocalMaskLuminanceRangeParams? LuminanceRange { get; }
    public LocalMaskColorRangeParams? ColorRange { get; }
    public LocalMaskLowSatProtectParams? LowSatProtect { get; }
    public LocalMaskRasterParams? Raster { get; }

    public LocalMaskComponent(
        LocalMaskComponentKind kind,
        string? id = null,
        LocalMaskOp op = LocalMaskOp.Add,
        bool enabled = true,
        bool inverted = false,
        double opacity = 100.0,
        LocalMaskLinearParams? linear = null,
        LocalMaskRadialParams? radial = null,
        LocalMaskBrushParams? brush = null,
        LocalMaskLuminanceRangeParams? luminanceRange = null,
        LocalMaskColorRangeParams? colorRange = null,
        LocalMaskLowSatProtectParams? lowSatProtect = null,
        LocalMaskRasterParams? raster = null)
    {
        Id = string.IsNullOrEmpty(id) ? "" : id;
        Kind = kind;
        Op = op;
        Enabled = enabled;
        Inverted = inverted;
        Opacity = LocalMaskPoint.NormalizeZero(opacity);
        Linear = kind == LocalMaskComponentKind.LinearGradient ? (linear ?? new LocalMaskLinearParams()) : null;
        Radial = kind == LocalMaskComponentKind.RadialGradient ? (radial ?? new LocalMaskRadialParams()) : null;
        Brush = kind == LocalMaskComponentKind.Brush ? (brush ?? new LocalMaskBrushParams()) : null;
        LuminanceRange = kind == LocalMaskComponentKind.LuminanceRange ? (luminanceRange ?? new LocalMaskLuminanceRangeParams()) : null;
        ColorRange = kind == LocalMaskComponentKind.ColorRange ? (colorRange ?? new LocalMaskColorRangeParams()) : null;
        LowSatProtect = kind == LocalMaskComponentKind.LowSatProtect ? (lowSatProtect ?? new LocalMaskLowSatProtectParams()) : null;
        Raster = kind == LocalMaskComponentKind.Raster ? raster : null;
    }

    public static LocalMaskComponent CreateDefault(LocalMaskComponentKind kind, string? id = null) =>
        new(kind, id: string.IsNullOrEmpty(id) ? Guid.NewGuid().ToString("N")[..12] : id);

    public LocalMaskComponent With(
        string? id = null,
        LocalMaskOp? op = null,
        bool? enabled = null,
        bool? inverted = null,
        double? opacity = null,
        LocalMaskLinearParams? linear = null,
        LocalMaskRadialParams? radial = null,
        LocalMaskBrushParams? brush = null,
        LocalMaskLuminanceRangeParams? luminanceRange = null,
        LocalMaskColorRangeParams? colorRange = null,
        LocalMaskLowSatProtectParams? lowSatProtect = null,
        LocalMaskRasterParams? raster = null) =>
        new(
            Kind,
            id ?? Id,
            op ?? Op,
            enabled ?? Enabled,
            inverted ?? Inverted,
            opacity ?? Opacity,
            linear ?? Linear,
            radial ?? Radial,
            brush ?? Brush,
            luminanceRange ?? LuminanceRange,
            colorRange ?? ColorRange,
            lowSatProtect ?? LowSatProtect,
            raster ?? Raster);

    public bool IsValid
    {
        get
        {
            if (!Enum.IsDefined(Kind) || !Enum.IsDefined(Op)) return false;
            if (!LocalMaskValidation.IsValidUtf8Label(Id, LocalMaskLimits.MaxIdUtf8Bytes)) return false;
            if (!LocalMaskPoint.IsFiniteInRange(Opacity, 0.0, 100.0)) return false;
            return Kind switch
            {
                LocalMaskComponentKind.LinearGradient => Linear is { IsValid: true },
                LocalMaskComponentKind.RadialGradient => Radial is { IsValid: true },
                LocalMaskComponentKind.Brush => Brush is { IsValid: true },
                LocalMaskComponentKind.LuminanceRange => LuminanceRange is { IsValid: true },
                LocalMaskComponentKind.ColorRange => ColorRange is { IsValid: true },
                LocalMaskComponentKind.LowSatProtect => LowSatProtect is { IsValid: true },
                LocalMaskComponentKind.Raster => Raster is { IsValid: true },
                _ => false
            };
        }
    }

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask component.");
    }

    public bool Equals(LocalMaskComponent? other) =>
        other != null &&
        Id == other.Id &&
        Kind == other.Kind &&
        Op == other.Op &&
        Enabled == other.Enabled &&
        Inverted == other.Inverted &&
        Opacity == other.Opacity &&
        Equals(Linear, other.Linear) &&
        Equals(Radial, other.Radial) &&
        Equals(Brush, other.Brush) &&
        Equals(LuminanceRange, other.LuminanceRange) &&
        Equals(ColorRange, other.ColorRange) &&
        Equals(LowSatProtect, other.LowSatProtect) &&
        Equals(Raster, other.Raster);

    public override bool Equals(object? obj) => obj is LocalMaskComponent other && Equals(other);

    public override int GetHashCode() => HashCode.Combine(
        Id, Kind, Op, Enabled, Inverted, Opacity,
        HashCode.Combine(Linear, Radial, Brush, LuminanceRange, ColorRange, LowSatProtect, Raster));
}

public sealed record LocalMaskAdjustments(
    double ExposureEv = 0.0,
    double Contrast = 0.0,
    double Highlights = 0.0,
    double Shadows = 0.0,
    double BlackPoint = 0.0,
    double WhitePoint = 0.0,
    double Temperature = 0.0,
    double Tint = 0.0,
    double Saturation = 0.0,
    double HueShift = 0.0,
    double Texture = 0.0,
    double Clarity = 0.0,
    double Dehaze = 0.0,
    double Sharpening = 0.0,
    double Denoise = 0.0,
    ToneCurveShape? ToneCurve = null)
{
    public ToneCurveShape ToneCurve { get; init; } = ToneCurve ?? new ToneCurveShape();

    public bool IsDefault =>
        ExposureEv == 0.0 &&
        Contrast == 0.0 &&
        Highlights == 0.0 &&
        Shadows == 0.0 &&
        BlackPoint == 0.0 &&
        WhitePoint == 0.0 &&
        Temperature == 0.0 &&
        Tint == 0.0 &&
        Saturation == 0.0 &&
        HueShift == 0.0 &&
        Texture == 0.0 &&
        Clarity == 0.0 &&
        Dehaze == 0.0 &&
        Sharpening == 0.0 &&
        Denoise == 0.0 &&
        ToneCurve.IsDefault;

    internal bool IsActive => !(this with { ToneCurve = new() }).IsDefault || !ToneCurve.IsIdentity;

    public bool IsValid =>
        LocalMaskPoint.IsFiniteInRange(ExposureEv, -4.0, 4.0) &&
        LocalMaskPoint.IsFiniteInRange(Contrast, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Highlights, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Shadows, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(BlackPoint, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(WhitePoint, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Temperature, -100.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(Tint, -100.0, 100.0) &&
        LocalMaskPoint.IsFiniteInRange(Saturation, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(HueShift, -180.0, 180.0) &&
        LocalMaskPoint.IsFiniteInRange(Texture, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Clarity, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Dehaze, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Sharpening, -1.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Denoise, 0.0, 1.0);

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask adjustment parameters.");
    }
}

public sealed class LocalMaskLayer : IEquatable<LocalMaskLayer>
{
    public string Id { get; }
    public string Name { get; }
    public bool Enabled { get; }
    public bool Inverted { get; }
    public double Amount { get; }
    public IReadOnlyList<LocalMaskComponent> Components { get; }
    public LocalMaskAdjustments Adjustments { get; }

    public LocalMaskLayer(
        string? id = null,
        string? name = null,
        bool enabled = true,
        bool inverted = false,
        double amount = 100.0,
        IEnumerable<LocalMaskComponent>? components = null,
        LocalMaskAdjustments? adjustments = null)
    {
        Id = string.IsNullOrEmpty(id) ? "" : id;
        Name = string.IsNullOrEmpty(name) ? "" : name;
        Enabled = enabled;
        Inverted = inverted;
        Amount = LocalMaskPoint.NormalizeZero(amount);
        Components = Array.AsReadOnly((components ?? []).ToArray());
        Adjustments = adjustments ?? new LocalMaskAdjustments();
    }

    public LocalMaskLayer With(
        string? id = null,
        string? name = null,
        bool? enabled = null,
        bool? inverted = null,
        double? amount = null,
        IEnumerable<LocalMaskComponent>? components = null,
        LocalMaskAdjustments? adjustments = null) =>
        new(
            id ?? Id,
            name ?? Name,
            enabled ?? Enabled,
            inverted ?? Inverted,
            amount ?? Amount,
            components ?? Components,
            adjustments ?? Adjustments);

    /// <summary>与核心 LocalMaskLayer::active() 一致，不活动的图层在渲染时整层跳过。</summary>
    internal bool IsActive => Enabled && Amount > 0.0 &&
        (Inverted || Components.Any(c => c.Enabled && c.Opacity > 0.0)) && Adjustments.IsActive;

    public int TotalBrushPoints =>
        Components.Where(c => c.Kind == LocalMaskComponentKind.Brush && c.Brush != null)
            .Sum(c => c.Brush!.Strokes.Sum(s => s.Points.Count));

    public bool IsValid =>
        LocalMaskValidation.IsValidUtf8Label(Id, LocalMaskLimits.MaxIdUtf8Bytes) &&
        LocalMaskValidation.IsValidUtf8Label(Name, LocalMaskLimits.MaxNameUtf8Bytes) &&
        LocalMaskPoint.IsFiniteInRange(Amount, 0.0, 100.0) &&
        Components.Count <= LocalMaskLimits.MaxComponentsPerLayer &&
        Components.All(c => c != null && c.IsValid) &&
        TotalBrushPoints <= LocalMaskLimits.MaxBrushPointsPerLayer &&
        Adjustments.IsValid;

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask layer.");
    }

    public bool Equals(LocalMaskLayer? other) =>
        other != null &&
        Id == other.Id &&
        Name == other.Name &&
        Enabled == other.Enabled &&
        Inverted == other.Inverted &&
        Amount == other.Amount &&
        Components.SequenceEqual(other.Components) &&
        Equals(Adjustments, other.Adjustments);

    public override bool Equals(object? obj) => obj is LocalMaskLayer other && Equals(other);

    public override int GetHashCode()
    {
        var hash = HashCode.Combine(Id, Name, Enabled, Inverted, Amount, Adjustments, Components.Count);
        foreach (var c in Components) hash = HashCode.Combine(hash, c);
        return hash;
    }
}

[JsonConverter(typeof(LocalMaskStackSettingsJsonConverter))]
public sealed class LocalMaskStackSettings : IEquatable<LocalMaskStackSettings>
{
    public IReadOnlyList<LocalMaskLayer> Layers { get; }

    public LocalMaskStackSettings(IEnumerable<LocalMaskLayer>? layers = null)
    {
        Layers = Array.AsReadOnly((layers ?? []).ToArray());
    }

    public bool IsDefault => Layers.Count == 0;

    internal bool HasRaster => Layers.Any(l => l.Components.Any(c => c.Kind == LocalMaskComponentKind.Raster));

    public bool IsValid =>
        Layers.Count <= LocalMaskLimits.MaxLayers &&
        Layers.All(l => l != null && l.IsValid) &&
        LocalMaskRasterParams.FitsStackBudget(Layers) && Layers.Sum(l => (long)l.TotalBrushPoints) <= LocalMaskLimits.MaxBrushPointsPerLayer;

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local_masks payload.");
    }

    /// <summary>两叠蒙版渲染出的照片是否必然相同。任何一层的图像蒙版解不开，核心都会拒绝整张照片，所以不活动图层里的也要比。</summary>
    internal bool RendersSamePixels(LocalMaskStackSettings other) =>
        Layers.Where(l => l.IsActive).SequenceEqual(other.Layers.Where(l => l.IsActive)) &&
        Rasters(this).SequenceEqual(Rasters(other));

    private static IEnumerable<LocalMaskRasterParams> Rasters(LocalMaskStackSettings stack) =>
        stack.Layers.SelectMany(l => l.Components).Select(c => c.Raster).OfType<LocalMaskRasterParams>();

    public LocalMaskStackSettings Copy() => IsDefault ? new LocalMaskStackSettings() : new LocalMaskStackSettings(Layers);

    public LocalMaskStackSettings? NormalizedOrNull()
    {
        Validate();
        return IsDefault ? null : this;
    }

    public bool Equals(LocalMaskStackSettings? other) =>
        other != null && Layers.SequenceEqual(other.Layers);

    public override bool Equals(object? obj) => obj is LocalMaskStackSettings other && Equals(other);

    public override int GetHashCode()
    {
        var hash = Layers.Count;
        foreach (var layer in Layers) hash = HashCode.Combine(hash, layer);
        return hash;
    }
}

internal static partial class LocalMaskValidation
{
    internal static bool IsValidUtf8Label(string? text, int maxUtf8Bytes)
    {
        if (string.IsNullOrEmpty(text)) return true;
        if (Encoding.UTF8.GetByteCount(text) > maxUtf8Bytes) return false;
        foreach (var c in text)
        {
            if (char.IsControl(c)) return false;
        }
        return true;
    }

    internal static string TruncateUtf8Label(string text, int maxUtf8Bytes)
    {
        var clean = new StringBuilder(text.Length);
        foreach (var c in text)
        {
            if (!char.IsControl(c)) clean.Append(c);
        }
        var result = clean.ToString();
        while (Encoding.UTF8.GetByteCount(result) > maxUtf8Bytes && result.Length > 0)
        {
            var strip = result.Length >= 2 && char.IsLowSurrogate(result[^1]) && char.IsHighSurrogate(result[^2]) ? 2 : 1;
            result = result[..^strip];
        }
        return result;
    }

    internal static void RejectUnknownKeys(JsonElement obj, params string[] allowed)
    {
        foreach (var prop in obj.EnumerateObject())
        {
            if (!allowed.Contains(prop.Name, StringComparer.Ordinal))
                throw new InvalidDataException($"Unknown local_masks key '{prop.Name}'.");
        }
    }

    internal static string ReadRequiredString(JsonElement obj, string name)
    {
        if (!obj.TryGetProperty(name, out var prop) || prop.ValueKind != JsonValueKind.String)
            throw new InvalidDataException($"Missing or invalid string '{name}'.");
        return prop.GetString()!;
    }

    internal static string? ReadOptionalString(JsonElement obj, string name)
    {
        if (!obj.TryGetProperty(name, out var prop) || prop.ValueKind == JsonValueKind.Null) return null;
        if (prop.ValueKind != JsonValueKind.String)
            throw new InvalidDataException($"Invalid string '{name}'.");
        return prop.GetString();
    }

    internal static bool ReadBool(JsonElement obj, string name, bool defaultValue, bool required = false)
    {
        if (!obj.TryGetProperty(name, out var prop))
        {
            if (required) throw new InvalidDataException($"Missing bool '{name}'.");
            return defaultValue;
        }
        if (prop.ValueKind is not (JsonValueKind.True or JsonValueKind.False))
            throw new InvalidDataException($"Invalid bool '{name}'.");
        return prop.GetBoolean();
    }

    internal static double ReadDouble(JsonElement obj, string name, double defaultValue, bool required = false)
    {
        if (!obj.TryGetProperty(name, out var prop))
        {
            if (required) throw new InvalidDataException($"Missing number '{name}'.");
            return defaultValue;
        }
        if (prop.ValueKind != JsonValueKind.Number)
            throw new InvalidDataException($"Invalid number '{name}'.");
        var v = prop.GetDouble();
        if (!double.IsFinite(v)) throw new InvalidDataException($"Non-finite number '{name}'.");
        return v;
    }

    internal static JsonElement ReadRequiredObject(JsonElement obj, string name)
    {
        if (!obj.TryGetProperty(name, out var prop) || prop.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException($"Missing or invalid object '{name}'.");
        return prop;
    }

    internal static LocalMaskPoint ReadPoint(JsonElement obj)
    {
        if (obj.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("Expected point object.");
        RejectUnknownKeys(obj, "x", "y");
        return new LocalMaskPoint(
            ReadDouble(obj, "x", 0, required: true),
            ReadDouble(obj, "y", 0, required: true));
    }

    internal static void WritePoint(Utf8JsonWriter writer, string name, LocalMaskPoint point)
    {
        writer.WriteStartObject(name);
        writer.WriteNumber("x", LocalMaskPoint.NormalizeZero(point.X));
        writer.WriteNumber("y", LocalMaskPoint.NormalizeZero(point.Y));
        writer.WriteEndObject();
    }

    internal static void WritePoint(Utf8JsonWriter writer, LocalMaskPoint point)
    {
        writer.WriteStartObject();
        writer.WriteNumber("x", LocalMaskPoint.NormalizeZero(point.X));
        writer.WriteNumber("y", LocalMaskPoint.NormalizeZero(point.Y));
        writer.WriteEndObject();
    }

    internal static LocalMaskStackSettings ReadJson(JsonElement root)
    {
        if (root.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("local_masks must be a JSON object.");
        RejectUnknownKeys(root, "layers");
        if (!root.TryGetProperty("layers", out var layersProp) || layersProp.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("local_masks.layers must be an array.");

        var layers = new List<LocalMaskLayer>();
        foreach (var layerEl in layersProp.EnumerateArray())
        {
            if (layerEl.ValueKind != JsonValueKind.Object)
                throw new InvalidDataException("local_masks layer must be an object.");
            RejectUnknownKeys(layerEl, "id", "name", "enabled", "inverted", "amount", "components", "adjustments");
            var id = ReadOptionalString(layerEl, "id");
            var name = ReadOptionalString(layerEl, "name");
            var enabled = ReadBool(layerEl, "enabled", true, required: true);
            var inverted = ReadBool(layerEl, "inverted", false, required: true);
            var amount = ReadDouble(layerEl, "amount", 100.0, required: true);

            if (!layerEl.TryGetProperty("components", out var compsEl) || compsEl.ValueKind != JsonValueKind.Array)
                throw new InvalidDataException("layer.components must be an array.");
            var components = new List<LocalMaskComponent>();
            foreach (var compEl in compsEl.EnumerateArray())
                components.Add(ReadComponent(compEl));

            var adjEl = ReadRequiredObject(layerEl, "adjustments");
            var adjustments = ReadAdjustments(adjEl);

            var layer = new LocalMaskLayer(id, name, enabled, inverted, amount, components, adjustments);
            layer.Validate();
            layers.Add(layer);
        }

        var stack = new LocalMaskStackSettings(layers);
        stack.Validate();
        return stack;
    }

    internal static LocalMaskComponent ReadComponent(JsonElement el)
    {
        if (el.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("local_masks component must be an object.");
        RejectUnknownKeys(el, "id", "kind", "op", "enabled", "inverted", "opacity",
            "linear", "radial", "brush", "luminance_range", "color_range", "low_sat_protect", "raster");
        var id = ReadOptionalString(el, "id");
        var kind = ParseKind(ReadRequiredString(el, "kind"));
        var op = ParseOp(ReadRequiredString(el, "op"));
        var enabled = ReadBool(el, "enabled", true, required: true);
        var inverted = ReadBool(el, "inverted", false, required: true);
        var opacity = ReadDouble(el, "opacity", 100.0, required: true);

        LocalMaskLinearParams? linear = null;
        LocalMaskRadialParams? radial = null;
        LocalMaskBrushParams? brush = null;
        LocalMaskLuminanceRangeParams? lum = null;
        LocalMaskColorRangeParams? col = null;
        LocalMaskLowSatProtectParams? lsp = null;
        LocalMaskRasterParams? raster = null;

        switch (kind)
        {
            case LocalMaskComponentKind.LinearGradient:
            {
                var p = ReadRequiredObject(el, "linear");
                RejectUnknownKeys(p, "start", "end", "feather");
                linear = new LocalMaskLinearParams(
                    ReadPoint(ReadRequiredObject(p, "start")),
                    ReadPoint(ReadRequiredObject(p, "end")),
                    ReadDouble(p, "feather", 50.0, required: true));
                break;
            }
            case LocalMaskComponentKind.RadialGradient:
            {
                var p = ReadRequiredObject(el, "radial");
                RejectUnknownKeys(p, "center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint");
                radial = new LocalMaskRadialParams(
                    ReadPoint(ReadRequiredObject(p, "center")),
                    ReadDouble(p, "radius_x", 0.25, required: true),
                    ReadDouble(p, "radius_y", 0.25, required: true),
                    ReadDouble(p, "rotation_deg", 0.0, required: true),
                    ReadDouble(p, "feather", 50.0, required: true),
                    ReadDouble(p, "midpoint", 50.0, required: true));
                break;
            }
            case LocalMaskComponentKind.Brush:
            {
                var p = ReadRequiredObject(el, "brush");
                RejectUnknownKeys(p, "strokes");
                if (!p.TryGetProperty("strokes", out var strokesEl) || strokesEl.ValueKind != JsonValueKind.Array)
                    throw new InvalidDataException("brush.strokes must be an array.");
                var strokes = new List<LocalMaskBrushStroke>();
                foreach (var sEl in strokesEl.EnumerateArray())
                {
                    if (sEl.ValueKind != JsonValueKind.Object)
                        throw new InvalidDataException("brush stroke must be an object.");
                    RejectUnknownKeys(sEl, "radius", "feather", "flow", "density", "auto_mask", "erase", "points");
                    if (!sEl.TryGetProperty("points", out var ptsEl) || ptsEl.ValueKind != JsonValueKind.Array)
                        throw new InvalidDataException("stroke.points must be an array.");
                    var pts = new List<LocalMaskPoint>();
                    foreach (var ptEl in ptsEl.EnumerateArray())
                        pts.Add(ReadPoint(ptEl));
                    strokes.Add(new LocalMaskBrushStroke(
                        pts,
                        ReadDouble(sEl, "radius", 0.05, required: true),
                        ReadDouble(sEl, "feather", 50.0, required: true),
                        ReadDouble(sEl, "flow", 100.0, required: true),
                        ReadDouble(sEl, "density", 100.0, required: true),
                        ReadBool(sEl, "auto_mask", false, required: true),
                        ReadBool(sEl, "erase", false, required: true)));
                }
                brush = new LocalMaskBrushParams(strokes);
                break;
            }
            case LocalMaskComponentKind.LuminanceRange:
            {
                var p = ReadRequiredObject(el, "luminance_range");
                RejectUnknownKeys(p, "low", "high", "low_feather", "high_feather");
                lum = new LocalMaskLuminanceRangeParams(
                    ReadDouble(p, "low", 0.0, required: true),
                    ReadDouble(p, "high", 1.0, required: true),
                    ReadDouble(p, "low_feather", 0.1, required: true),
                    ReadDouble(p, "high_feather", 0.1, required: true));
                break;
            }
            case LocalMaskComponentKind.ColorRange:
            {
                var p = ReadRequiredObject(el, "color_range");
                RejectUnknownKeys(p, "src_hue", "src_saturation", "src_luminance", "range", "hue_range", "sat_range", "lum_range");
                col = new LocalMaskColorRangeParams(
                    ReadDouble(p, "src_hue", 0.0, required: true),
                    ReadDouble(p, "src_saturation", 0.5, required: true),
                    ReadDouble(p, "src_luminance", 0.5, required: true),
                    ReadDouble(p, "range", 50.0, required: true),
                    ReadDouble(p, "hue_range", 50.0, required: true),
                    ReadDouble(p, "sat_range", 50.0, required: true),
                    ReadDouble(p, "lum_range", 50.0, required: true));
                break;
            }
            case LocalMaskComponentKind.LowSatProtect:
            {
                var p = ReadRequiredObject(el, "low_sat_protect");
                RejectUnknownKeys(p, "threshold", "feather", "strength");
                lsp = new LocalMaskLowSatProtectParams(
                    ReadDouble(p, "threshold", 0.12, required: true),
                    ReadDouble(p, "feather", 0.1, required: true),
                    ReadDouble(p, "strength", 50.0, required: true));
                break;
            }
            case LocalMaskComponentKind.Raster:
                raster = LocalMaskRasterParams.ReadJson(ReadRequiredObject(el, "raster"));
                break;
        }

        var comp = new LocalMaskComponent(kind, id, op, enabled, inverted, opacity, linear, radial, brush, lum, col, lsp, raster);
        comp.Validate();
        return comp;
    }

    internal static LocalMaskAdjustments ReadAdjustments(JsonElement el)
    {
        RejectUnknownKeys(el,
            "exposure_ev", "contrast", "highlights", "shadows", "black_point", "white_point",
            "temperature", "tint", "saturation", "hue_shift", "texture", "clarity", "dehaze",
            "sharpening", "denoise", "tone_curve");

        var tc = el.TryGetProperty("tone_curve", out var tcEl)
            ? tcEl.Deserialize<ToneCurveShape>() ?? throw new InvalidDataException("Invalid local tone_curve.")
            : new ToneCurveShape();

        var adj = new LocalMaskAdjustments(
            ReadDouble(el, "exposure_ev", 0.0),
            ReadDouble(el, "contrast", 0.0),
            ReadDouble(el, "highlights", 0.0),
            ReadDouble(el, "shadows", 0.0),
            ReadDouble(el, "black_point", 0.0),
            ReadDouble(el, "white_point", 0.0),
            ReadDouble(el, "temperature", 0.0),
            ReadDouble(el, "tint", 0.0),
            ReadDouble(el, "saturation", 0.0),
            ReadDouble(el, "hue_shift", 0.0),
            ReadDouble(el, "texture", 0.0),
            ReadDouble(el, "clarity", 0.0),
            ReadDouble(el, "dehaze", 0.0),
            ReadDouble(el, "sharpening", 0.0),
            ReadDouble(el, "denoise", 0.0),
            tc);
        adj.Validate();
        return adj;
    }

    internal static void WriteJson(Utf8JsonWriter writer, LocalMaskStackSettings value, JsonSerializerOptions options)
    {
        value.Validate();
        writer.WriteStartObject();
        writer.WriteStartArray("layers");
        foreach (var layer in value.Layers)
        {
            writer.WriteStartObject();
            if (!string.IsNullOrEmpty(layer.Id)) writer.WriteString("id", layer.Id);
            if (!string.IsNullOrEmpty(layer.Name)) writer.WriteString("name", layer.Name);
            writer.WriteBoolean("enabled", layer.Enabled);
            writer.WriteBoolean("inverted", layer.Inverted);
            writer.WriteNumber("amount", LocalMaskPoint.NormalizeZero(layer.Amount));
            writer.WriteStartArray("components");
            foreach (var comp in layer.Components)
            {
                writer.WriteStartObject();
                if (!string.IsNullOrEmpty(comp.Id)) writer.WriteString("id", comp.Id);
                writer.WriteString("kind", WireKind(comp.Kind));
                writer.WriteString("op", WireOp(comp.Op));
                writer.WriteBoolean("enabled", comp.Enabled);
                writer.WriteBoolean("inverted", comp.Inverted);
                writer.WriteNumber("opacity", LocalMaskPoint.NormalizeZero(comp.Opacity));
                switch (comp.Kind)
                {
                    case LocalMaskComponentKind.LinearGradient:
                    {
                        var p = comp.Linear!;
                        writer.WriteStartObject("linear");
                        WritePoint(writer, "start", p.Start);
                        WritePoint(writer, "end", p.End);
                        writer.WriteNumber("feather", LocalMaskPoint.NormalizeZero(p.Feather));
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.RadialGradient:
                    {
                        var p = comp.Radial!;
                        writer.WriteStartObject("radial");
                        WritePoint(writer, "center", p.Center);
                        writer.WriteNumber("radius_x", LocalMaskPoint.NormalizeZero(p.RadiusX));
                        writer.WriteNumber("radius_y", LocalMaskPoint.NormalizeZero(p.RadiusY));
                        writer.WriteNumber("rotation_deg", LocalMaskPoint.NormalizeZero(p.RotationDeg));
                        writer.WriteNumber("feather", LocalMaskPoint.NormalizeZero(p.Feather));
                        writer.WriteNumber("midpoint", LocalMaskPoint.NormalizeZero(p.Midpoint));
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.Brush:
                    {
                        var p = comp.Brush!;
                        writer.WriteStartObject("brush");
                        writer.WriteStartArray("strokes");
                        foreach (var s in p.Strokes)
                        {
                            writer.WriteStartObject();
                            writer.WriteNumber("radius", LocalMaskPoint.NormalizeZero(s.Radius));
                            writer.WriteNumber("feather", LocalMaskPoint.NormalizeZero(s.Feather));
                            writer.WriteNumber("flow", LocalMaskPoint.NormalizeZero(s.Flow));
                            writer.WriteNumber("density", LocalMaskPoint.NormalizeZero(s.Density));
                            writer.WriteBoolean("auto_mask", s.AutoMask);
                            writer.WriteBoolean("erase", s.Erase);
                            writer.WriteStartArray("points");
                            foreach (var pt in s.Points) WritePoint(writer, pt);
                            writer.WriteEndArray();
                            writer.WriteEndObject();
                        }
                        writer.WriteEndArray();
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.LuminanceRange:
                    {
                        var p = comp.LuminanceRange!;
                        writer.WriteStartObject("luminance_range");
                        writer.WriteNumber("low", LocalMaskPoint.NormalizeZero(p.Low));
                        writer.WriteNumber("high", LocalMaskPoint.NormalizeZero(p.High));
                        writer.WriteNumber("low_feather", LocalMaskPoint.NormalizeZero(p.LowFeather));
                        writer.WriteNumber("high_feather", LocalMaskPoint.NormalizeZero(p.HighFeather));
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.ColorRange:
                    {
                        var p = comp.ColorRange!;
                        writer.WriteStartObject("color_range");
                        writer.WriteNumber("src_hue", LocalMaskPoint.NormalizeZero(p.SrcHue));
                        writer.WriteNumber("src_saturation", LocalMaskPoint.NormalizeZero(p.SrcSaturation));
                        writer.WriteNumber("src_luminance", LocalMaskPoint.NormalizeZero(p.SrcLuminance));
                        writer.WriteNumber("range", LocalMaskPoint.NormalizeZero(p.Range));
                        writer.WriteNumber("hue_range", LocalMaskPoint.NormalizeZero(p.HueRange));
                        writer.WriteNumber("sat_range", LocalMaskPoint.NormalizeZero(p.SatRange));
                        writer.WriteNumber("lum_range", LocalMaskPoint.NormalizeZero(p.LumRange));
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.LowSatProtect:
                    {
                        var p = comp.LowSatProtect!;
                        writer.WriteStartObject("low_sat_protect");
                        writer.WriteNumber("threshold", LocalMaskPoint.NormalizeZero(p.Threshold));
                        writer.WriteNumber("feather", LocalMaskPoint.NormalizeZero(p.Feather));
                        writer.WriteNumber("strength", LocalMaskPoint.NormalizeZero(p.Strength));
                        writer.WriteEndObject();
                        break;
                    }
                    case LocalMaskComponentKind.Raster:
                        writer.WritePropertyName("raster");
                        comp.Raster!.WriteJson(writer);
                        break;
                }
                writer.WriteEndObject();
            }
            writer.WriteEndArray();

            var a = layer.Adjustments;
            writer.WriteStartObject("adjustments");
            writer.WriteNumber("exposure_ev", LocalMaskPoint.NormalizeZero(a.ExposureEv));
            writer.WriteNumber("contrast", LocalMaskPoint.NormalizeZero(a.Contrast));
            writer.WriteNumber("highlights", LocalMaskPoint.NormalizeZero(a.Highlights));
            writer.WriteNumber("shadows", LocalMaskPoint.NormalizeZero(a.Shadows));
            writer.WriteNumber("black_point", LocalMaskPoint.NormalizeZero(a.BlackPoint));
            writer.WriteNumber("white_point", LocalMaskPoint.NormalizeZero(a.WhitePoint));
            writer.WriteNumber("temperature", LocalMaskPoint.NormalizeZero(a.Temperature));
            writer.WriteNumber("tint", LocalMaskPoint.NormalizeZero(a.Tint));
            writer.WriteNumber("saturation", LocalMaskPoint.NormalizeZero(a.Saturation));
            writer.WriteNumber("hue_shift", LocalMaskPoint.NormalizeZero(a.HueShift));
            writer.WriteNumber("texture", LocalMaskPoint.NormalizeZero(a.Texture));
            writer.WriteNumber("clarity", LocalMaskPoint.NormalizeZero(a.Clarity));
            writer.WriteNumber("dehaze", LocalMaskPoint.NormalizeZero(a.Dehaze));
            writer.WriteNumber("sharpening", LocalMaskPoint.NormalizeZero(a.Sharpening));
            writer.WriteNumber("denoise", LocalMaskPoint.NormalizeZero(a.Denoise));
            writer.WritePropertyName("tone_curve");
            JsonSerializer.Serialize(writer, a.ToneCurve, options);
            writer.WriteEndObject();

            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }
}

public sealed class LocalMaskStackSettingsJsonConverter : JsonConverter<LocalMaskStackSettings>
{
    public override LocalMaskStackSettings Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        using var doc = JsonDocument.ParseValue(ref reader);
        return LocalMaskValidation.ReadJson(doc.RootElement);
    }

    public override void Write(Utf8JsonWriter writer, LocalMaskStackSettings value, JsonSerializerOptions options) =>
        LocalMaskValidation.WriteJson(writer, value, options);
}
