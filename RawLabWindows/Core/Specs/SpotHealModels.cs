using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public static class SpotHealLimits
{
    public const int MaxItems = 128;
    public const int MaxStrokePointsPerItem = 256;
    public const int MaxTotalStrokePoints = 8192;
    public const int MaxIdUtf8Bytes = 64;
}

public enum SpotHealMode
{
    Heal = 0,
    Clone = 1
}

public enum SpotHealShape
{
    Circle = 0,
    Stroke = 1
}

public enum SpotHealSourceMode
{
    Auto = 0,
    Manual = 1
}

public readonly record struct SpotHealPoint(double X, double Y)
{
    public bool IsValid =>
        LocalMaskPoint.IsFiniteInRange(X, 0.0, 1.0) &&
        LocalMaskPoint.IsFiniteInRange(Y, 0.0, 1.0);
}

public sealed class SpotHealItem : IEquatable<SpotHealItem>
{
    public string Id { get; }
    public SpotHealMode Mode { get; }
    public SpotHealShape Shape { get; }
    public SpotHealSourceMode SourceMode { get; }
    public bool Enabled { get; }
    public double Radius { get; }
    public double Feather { get; }
    public double Opacity { get; }
    public SpotHealPoint Target { get; }
    public SpotHealPoint? Source { get; }
    public IReadOnlyList<SpotHealPoint>? Points { get; }

    public SpotHealItem(
        string? id = null,
        SpotHealMode mode = SpotHealMode.Heal,
        SpotHealShape shape = SpotHealShape.Circle,
        SpotHealSourceMode sourceMode = SpotHealSourceMode.Auto,
        bool enabled = true,
        double radius = 0.02,
        double feather = 50.0,
        double opacity = 100.0,
        SpotHealPoint? target = null,
        SpotHealPoint? source = null,
        IEnumerable<SpotHealPoint>? points = null)
    {
        Id = string.IsNullOrEmpty(id) ? "" : id;
        Mode = mode;
        Shape = shape;
        SourceMode = sourceMode;
        Enabled = enabled;
        Radius = LocalMaskPoint.NormalizeZero(radius);
        Feather = LocalMaskPoint.NormalizeZero(feather);
        Opacity = LocalMaskPoint.NormalizeZero(opacity);
        Target = target ?? new SpotHealPoint(0.5, 0.5);
        Source = sourceMode == SpotHealSourceMode.Manual ? (source ?? new SpotHealPoint(0.5, 0.5)) : null;
        Points = shape == SpotHealShape.Stroke
            ? Array.AsReadOnly((points ?? []).ToArray())
            : null;
    }

    public SpotHealItem With(
        string? id = null,
        SpotHealMode? mode = null,
        SpotHealShape? shape = null,
        SpotHealSourceMode? sourceMode = null,
        bool? enabled = null,
        double? radius = null,
        double? feather = null,
        double? opacity = null,
        SpotHealPoint? target = null,
        SpotHealPoint? source = null,
        IEnumerable<SpotHealPoint>? points = null)
    {
        var nextSourceMode = sourceMode ?? SourceMode;
        var nextShape = shape ?? Shape;
        return new SpotHealItem(
            id ?? Id,
            mode ?? Mode,
            nextShape,
            nextSourceMode,
            enabled ?? Enabled,
            radius ?? Radius,
            feather ?? Feather,
            opacity ?? Opacity,
            target ?? Target,
            nextSourceMode == SpotHealSourceMode.Manual ? (source ?? Source ?? new SpotHealPoint(0.5, 0.5)) : null,
            nextShape == SpotHealShape.Stroke ? (points ?? Points) : null);
    }

    public bool IsValid
    {
        get
        {
            if (!Enum.IsDefined(Mode) || !Enum.IsDefined(Shape) || !Enum.IsDefined(SourceMode)) return false;
            if (!LocalMaskValidation.IsValidUtf8Label(Id, SpotHealLimits.MaxIdUtf8Bytes)) return false;
            if (!LocalMaskPoint.IsFiniteInRange(Radius, 0.0005, 0.25)) return false;
            if (!LocalMaskPoint.IsFiniteInRange(Feather, 0.0, 100.0)) return false;
            if (!LocalMaskPoint.IsFiniteInRange(Opacity, 0.0, 100.0)) return false;
            if (!Target.IsValid) return false;
            if (SourceMode == SpotHealSourceMode.Manual && Source is not { IsValid: true }) return false;
            if (SourceMode == SpotHealSourceMode.Auto && Source != null) return false;
            if (Shape == SpotHealShape.Stroke)
            {
                if (Points == null || Points.Count is < 2 or > SpotHealLimits.MaxStrokePointsPerItem) return false;
                if (!Points.All(p => p.IsValid)) return false;
            }
            else if (Points != null && Points.Count > 0)
            {
                return false;
            }
            return true;
        }
    }

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid spot heal item.");
    }

    public bool Equals(SpotHealItem? other)
    {
        if (other == null) return false;
        if (Id != other.Id || Mode != other.Mode || Shape != other.Shape || SourceMode != other.SourceMode ||
            Enabled != other.Enabled || Radius != other.Radius || Feather != other.Feather ||
            Opacity != other.Opacity || Target != other.Target || Source != other.Source)
            return false;
        if (Points == null && other.Points == null) return true;
        if (Points == null || other.Points == null) return false;
        return Points.SequenceEqual(other.Points);
    }

    public override bool Equals(object? obj) => obj is SpotHealItem other && Equals(other);

    public override int GetHashCode()
    {
        var hash = HashCode.Combine(Id, Mode, Shape, SourceMode, Enabled, Radius, Feather, Opacity);
        hash = HashCode.Combine(hash, Target, Source, Points?.Count ?? 0);
        if (Points != null)
        {
            foreach (var p in Points) hash = HashCode.Combine(hash, p);
        }
        return hash;
    }
}

[JsonConverter(typeof(SpotHealSettingsJsonConverter))]
public sealed class SpotHealSettings : IEquatable<SpotHealSettings>
{
    public IReadOnlyList<SpotHealItem> Items { get; }

    public SpotHealSettings(IEnumerable<SpotHealItem>? items = null)
    {
        Items = Array.AsReadOnly((items ?? []).ToArray());
    }

    public bool IsDefault => Items.Count == 0;

    public int TotalStrokePoints =>
        Items.Where(i => i.Shape == SpotHealShape.Stroke && i.Points != null)
            .Sum(i => i.Points!.Count);

    public bool IsValid =>
        Items.Count <= SpotHealLimits.MaxItems &&
        Items.All(i => i != null && i.IsValid) &&
        TotalStrokePoints <= SpotHealLimits.MaxTotalStrokePoints;

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid spot_heal payload.");
    }

    public SpotHealSettings Copy() => IsDefault ? new SpotHealSettings() : new SpotHealSettings(Items);

    public SpotHealSettings? NormalizedOrNull()
    {
        Validate();
        return IsDefault ? null : this;
    }

    public bool Equals(SpotHealSettings? other) =>
        other != null && Items.SequenceEqual(other.Items);

    public override bool Equals(object? obj) => obj is SpotHealSettings other && Equals(other);

    public override int GetHashCode()
    {
        var hash = Items.Count;
        foreach (var item in Items) hash = HashCode.Combine(hash, item);
        return hash;
    }
}

internal static class SpotHealValidation
{
    internal static string WireMode(SpotHealMode mode) => mode switch
    {
        SpotHealMode.Heal => "heal",
        SpotHealMode.Clone => "clone",
        _ => throw new ArgumentOutOfRangeException(nameof(mode))
    };

    internal static SpotHealMode ParseMode(string value) => value switch
    {
        "heal" => SpotHealMode.Heal,
        "clone" => SpotHealMode.Clone,
        _ => throw new InvalidDataException($"Unknown spot heal mode: {value}")
    };

    internal static string WireShape(SpotHealShape shape) => shape switch
    {
        SpotHealShape.Circle => "circle",
        SpotHealShape.Stroke => "stroke",
        _ => throw new ArgumentOutOfRangeException(nameof(shape))
    };

    internal static SpotHealShape ParseShape(string value) => value switch
    {
        "circle" => SpotHealShape.Circle,
        "stroke" => SpotHealShape.Stroke,
        _ => throw new InvalidDataException($"Unknown spot heal shape: {value}")
    };

    internal static string WireSourceMode(SpotHealSourceMode sourceMode) => sourceMode switch
    {
        SpotHealSourceMode.Auto => "auto",
        SpotHealSourceMode.Manual => "manual",
        _ => throw new ArgumentOutOfRangeException(nameof(sourceMode))
    };

    internal static SpotHealSourceMode ParseSourceMode(string value) => value switch
    {
        "auto" => SpotHealSourceMode.Auto,
        "manual" => SpotHealSourceMode.Manual,
        _ => throw new InvalidDataException($"Unknown spot heal source_mode: {value}")
    };

    private static SpotHealPoint ReadPoint(JsonElement obj)
    {
        if (obj.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("Expected spot heal point object.");
        LocalMaskValidation.RejectUnknownKeys(obj, "x", "y");
        return new SpotHealPoint(
            LocalMaskValidation.ReadDouble(obj, "x", 0, required: true),
            LocalMaskValidation.ReadDouble(obj, "y", 0, required: true));
    }

    internal static SpotHealSettings ReadJson(JsonElement root)
    {
        if (root.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException("spot_heal must be a JSON object.");
        LocalMaskValidation.RejectUnknownKeys(root, "items");
        if (!root.TryGetProperty("items", out var itemsEl) || itemsEl.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("spot_heal.items must be an array.");

        var items = new List<SpotHealItem>();
        foreach (var el in itemsEl.EnumerateArray())
        {
            if (el.ValueKind != JsonValueKind.Object)
                throw new InvalidDataException("spot_heal item must be an object.");
            LocalMaskValidation.RejectUnknownKeys(el, "id", "mode", "shape", "source_mode", "enabled", "radius", "feather", "opacity", "target", "source", "points");

            var id = LocalMaskValidation.ReadOptionalString(el, "id");
            var mode = ParseMode(LocalMaskValidation.ReadRequiredString(el, "mode"));
            var shape = ParseShape(LocalMaskValidation.ReadRequiredString(el, "shape"));
            var sourceMode = ParseSourceMode(LocalMaskValidation.ReadRequiredString(el, "source_mode"));
            var enabled = LocalMaskValidation.ReadBool(el, "enabled", true, required: true);
            var radius = LocalMaskValidation.ReadDouble(el, "radius", 0.02, required: true);
            var feather = LocalMaskValidation.ReadDouble(el, "feather", 50.0, required: true);
            var opacity = LocalMaskValidation.ReadDouble(el, "opacity", 100.0, required: true);
            var target = ReadPoint(LocalMaskValidation.ReadRequiredObject(el, "target"));

            SpotHealPoint? source = null;
            if (el.TryGetProperty("source", out var sourceEl) && sourceEl.ValueKind != JsonValueKind.Null)
                source = ReadPoint(sourceEl);

            List<SpotHealPoint>? points = null;
            if (el.TryGetProperty("points", out var ptsEl) && ptsEl.ValueKind != JsonValueKind.Null)
            {
                if (ptsEl.ValueKind != JsonValueKind.Array)
                    throw new InvalidDataException("spot_heal item points must be an array or null.");
                points = new List<SpotHealPoint>();
                foreach (var ptEl in ptsEl.EnumerateArray())
                    points.Add(ReadPoint(ptEl));
            }

            if (sourceMode == SpotHealSourceMode.Auto && source != null)
                throw new InvalidDataException("spot_heal auto item must not set source.");
            if (sourceMode == SpotHealSourceMode.Manual && source == null)
                throw new InvalidDataException("spot_heal manual item requires source.");
            if (shape == SpotHealShape.Circle && points != null)
                throw new InvalidDataException("spot_heal circle item must not set points.");
            if (shape == SpotHealShape.Stroke && points == null)
                throw new InvalidDataException("spot_heal stroke item requires points.");

            var item = new SpotHealItem(id, mode, shape, sourceMode, enabled, radius, feather, opacity, target, source, points);
            item.Validate();
            items.Add(item);
        }

        var settings = new SpotHealSettings(items);
        settings.Validate();
        return settings;
    }

    internal static void WriteJson(Utf8JsonWriter writer, SpotHealSettings value)
    {
        value.Validate();
        writer.WriteStartObject();
        writer.WriteStartArray("items");
        foreach (var item in value.Items)
        {
            writer.WriteStartObject();
            if (!string.IsNullOrEmpty(item.Id)) writer.WriteString("id", item.Id);
            writer.WriteString("mode", WireMode(item.Mode));
            writer.WriteString("shape", WireShape(item.Shape));
            writer.WriteString("source_mode", WireSourceMode(item.SourceMode));
            writer.WriteBoolean("enabled", item.Enabled);
            writer.WriteNumber("radius", LocalMaskPoint.NormalizeZero(item.Radius));
            writer.WriteNumber("feather", LocalMaskPoint.NormalizeZero(item.Feather));
            writer.WriteNumber("opacity", LocalMaskPoint.NormalizeZero(item.Opacity));

            writer.WriteStartObject("target");
            writer.WriteNumber("x", LocalMaskPoint.NormalizeZero(item.Target.X));
            writer.WriteNumber("y", LocalMaskPoint.NormalizeZero(item.Target.Y));
            writer.WriteEndObject();

            if (item.SourceMode == SpotHealSourceMode.Manual && item.Source is { } src)
            {
                writer.WriteStartObject("source");
                writer.WriteNumber("x", LocalMaskPoint.NormalizeZero(src.X));
                writer.WriteNumber("y", LocalMaskPoint.NormalizeZero(src.Y));
                writer.WriteEndObject();
            }

            if (item.Shape == SpotHealShape.Stroke && item.Points != null)
            {
                writer.WriteStartArray("points");
                foreach (var pt in item.Points)
                {
                    writer.WriteStartObject();
                    writer.WriteNumber("x", LocalMaskPoint.NormalizeZero(pt.X));
                    writer.WriteNumber("y", LocalMaskPoint.NormalizeZero(pt.Y));
                    writer.WriteEndObject();
                }
                writer.WriteEndArray();
            }

            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }
}

public sealed class SpotHealSettingsJsonConverter : JsonConverter<SpotHealSettings>
{
    public override SpotHealSettings Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options)
    {
        using var doc = JsonDocument.ParseValue(ref reader);
        return SpotHealValidation.ReadJson(doc.RootElement);
    }

    public override void Write(Utf8JsonWriter writer, SpotHealSettings value, JsonSerializerOptions options) =>
        SpotHealValidation.WriteJson(writer, value);
}
