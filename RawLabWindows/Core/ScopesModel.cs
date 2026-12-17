using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

internal enum ScopeCardKind
{
    LumaWaveform,
    RgbParade,
    Vectorscope,
}

internal enum ScopeComparisonSide
{
    After,
    Before,
}

internal sealed record ScopeCardPreferences
{
    internal static IReadOnlyList<ScopeCardKind> DefaultOrder { get; } =
    [
        ScopeCardKind.LumaWaveform,
        ScopeCardKind.RgbParade,
        ScopeCardKind.Vectorscope,
    ];

    internal bool IsPanelExpanded { get; init; }
    internal ScopeComparisonSide ComparisonSide { get; init; } = ScopeComparisonSide.After;
    internal IReadOnlyList<ScopeCardKind> Order { get; init; } = DefaultOrder;
    internal IReadOnlySet<ScopeCardKind> CollapsedCards { get; init; } = new HashSet<ScopeCardKind>();

    internal static ScopeCardPreferences Normalized(
        bool isPanelExpanded,
        ScopeComparisonSide comparisonSide,
        IEnumerable<ScopeCardKind>? order,
        IEnumerable<ScopeCardKind>? collapsedCards)
    {
        var seen = new HashSet<ScopeCardKind>();
        var normalizedOrder = new List<ScopeCardKind>(DefaultOrder.Count);
        if (order != null)
        {
            foreach (var card in order)
            {
                if (Enum.IsDefined(card) && seen.Add(card))
                {
                    normalizedOrder.Add(card);
                }
            }
        }
        foreach (var card in DefaultOrder)
        {
            if (seen.Add(card))
            {
                normalizedOrder.Add(card);
            }
        }
        var collapsed = new HashSet<ScopeCardKind>();
        if (collapsedCards != null)
        {
            foreach (var card in collapsedCards)
            {
                if (Enum.IsDefined(card))
                {
                    collapsed.Add(card);
                }
            }
        }
        return new ScopeCardPreferences
        {
            IsPanelExpanded = isPanelExpanded,
            ComparisonSide = Enum.IsDefined(comparisonSide) ? comparisonSide : ScopeComparisonSide.After,
            Order = normalizedOrder,
            CollapsedCards = collapsed,
        };
    }

    internal ScopeCardPreferences WithPanelExpanded(bool expanded) =>
        this with { IsPanelExpanded = expanded };

    internal ScopeCardPreferences WithComparisonSide(ScopeComparisonSide side) =>
        this with { ComparisonSide = Enum.IsDefined(side) ? side : ScopeComparisonSide.After };

    internal ScopeCardPreferences ToggleCardCollapsed(ScopeCardKind kind)
    {
        var next = new HashSet<ScopeCardKind>(CollapsedCards);
        if (!next.Add(kind))
        {
            next.Remove(kind);
        }
        return this with { CollapsedCards = next };
    }

    internal ScopeCardPreferences MoveCard(ScopeCardKind kind, int offset)
    {
        var list = Order.ToList();
        var from = list.IndexOf(kind);
        if (from < 0)
        {
            return this;
        }
        var to = Math.Clamp(from + offset, 0, list.Count - 1);
        if (from == to)
        {
            return this;
        }
        list.RemoveAt(from);
        list.Insert(to, kind);
        return this with { Order = list };
    }
}

internal sealed record ScopesPreferenceDto(
    [property: JsonPropertyName("isPanelExpanded")] bool IsPanelExpanded = false,
    [property: JsonPropertyName("comparisonSide")] string? ComparisonSide = "after",
    [property: JsonPropertyName("order")] string[]? Order = null,
    [property: JsonPropertyName("collapsedCards")] string[]? CollapsedCards = null);

internal sealed class ScopesPreferenceStore(string path)
{
    private const int MaxFileBytes = 16384;
    private static readonly JsonSerializerOptions ReadOptions = new() { PropertyNameCaseInsensitive = true };

    internal static string DefaultPath => AppPaths.Default.ScopesPreferencesPath;
    internal string PathName { get; } = path;

    internal ScopeCardPreferences Read()
    {
        try
        {
            if (!File.Exists(PathName) || new FileInfo(PathName).Length > MaxFileBytes)
            {
                return new ScopeCardPreferences();
            }
            var bytes = AtomicJson.ReadBytes(PathName);
            if (bytes.Length > MaxFileBytes)
            {
                return new ScopeCardPreferences();
            }
            var span = bytes.AsSpan();
            if (span.Length >= 3 && span[0] == 0xEF && span[1] == 0xBB && span[2] == 0xBF)
            {
                span = span[3..];
            }
            var dto = JsonSerializer.Deserialize<ScopesPreferenceDto>(span, ReadOptions);
            if (dto == null)
            {
                return new ScopeCardPreferences();
            }
            return ScopeCardPreferences.Normalized(
                dto.IsPanelExpanded,
                ParseSide(dto.ComparisonSide),
                ParseCards(dto.Order),
                ParseCards(dto.CollapsedCards));
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or JsonException)
        {
            return new ScopeCardPreferences();
        }
    }

    internal void Save(ScopeCardPreferences value)
    {
        ArgumentNullException.ThrowIfNull(value);
        var normalized = ScopeCardPreferences.Normalized(
            value.IsPanelExpanded,
            value.ComparisonSide,
            value.Order,
            value.CollapsedCards);
        var dto = new ScopesPreferenceDto(
            normalized.IsPanelExpanded,
            SerializeSide(normalized.ComparisonSide),
            normalized.Order.Select(SerializeCard).ToArray(),
            normalized.CollapsedCards.OrderBy(static c => c).Select(SerializeCard).ToArray());
        AtomicJson.Write(PathName, dto);
    }

    internal static string SerializeCard(ScopeCardKind card) => card switch
    {
        ScopeCardKind.LumaWaveform => "lumaWaveform",
        ScopeCardKind.RgbParade => "rgbParade",
        ScopeCardKind.Vectorscope => "vectorscope",
        _ => "lumaWaveform",
    };

    private static ScopeCardKind? ParseCard(string? raw) => raw?.Trim() switch
    {
        "lumaWaveform" => ScopeCardKind.LumaWaveform,
        "rgbParade" => ScopeCardKind.RgbParade,
        "vectorscope" => ScopeCardKind.Vectorscope,
        _ => null,
    };

    private static IEnumerable<ScopeCardKind> ParseCards(string[]? raw)
    {
        if (raw == null)
        {
            yield break;
        }
        foreach (var item in raw.Take(16))
        {
            if (ParseCard(item) is { } card)
            {
                yield return card;
            }
        }
    }

    private static string SerializeSide(ScopeComparisonSide side) =>
        side == ScopeComparisonSide.Before ? "before" : "after";

    private static ScopeComparisonSide ParseSide(string? raw) =>
        string.Equals(raw?.Trim(), "before", StringComparison.OrdinalIgnoreCase)
            ? ScopeComparisonSide.Before
            : ScopeComparisonSide.After;
}

internal readonly record struct ScopeProbeQuery(
    double NormX,
    double NormY,
    uint RadiusPx = 3,
    bool Active = true)
{
    internal static ScopeProbeQuery FromInspection(double normX, double normY, uint radiusPx = 3) =>
        new(Math.Clamp(normX, 0.0, 1.0), Math.Clamp(normY, 0.0, 1.0), radiusPx, true);
}

internal sealed record ScopesComputeOptions
{
    internal bool IncludeLumaWaveform { get; init; } = true;
    internal bool IncludeRgbParade { get; init; } = true;
    internal bool IncludeVectorscope { get; init; } = true;
    internal bool IncludeWaveformStats { get; init; } = true;
    internal uint SampleStride { get; init; } = 0;
    internal uint WaveformCols { get; init; } = 256;
    internal uint WaveformRows { get; init; } = 128;
    internal uint ParadeCols { get; init; } = 160;
    internal uint ParadeRows { get; init; } = 128;
    internal uint VectorscopeSize { get; init; } = 192;
    internal Native.ScopeToneCurveSampleMode ToneCurveSampleMode { get; init; } = Native.ScopeToneCurveSampleMode.IsOutput;
    internal ToneCurveSettings? ToneCurve { get; init; }
    internal IReadOnlyList<ScopeProbeQuery> Anchors { get; init; } = [];
    internal ScopeProbeQuery? LiveProbe { get; init; }
}

internal readonly record struct ScopeWaveformColumnStats(
    float MinLuma,
    float P10Luma,
    float P50Luma,
    float P90Luma,
    float MaxLuma,
    float MeanLuma);

internal readonly record struct ScopeVectorscopeTarget(
    string Label,
    float X75,
    float Y75,
    float X100,
    float Y100);

internal readonly record struct ScopePointF(float X, float Y);

internal sealed record ScopeProbeLocus
{
    internal required string Id { get; init; }
    internal required double NormX { get; init; }
    internal required double NormY { get; init; }
    internal required float R { get; init; }
    internal required float G { get; init; }
    internal required float B { get; init; }
    internal required float Luma { get; init; }
    internal required float Cb { get; init; }
    internal required float Cr { get; init; }
    internal required float WaveformX { get; init; }
    internal required float WaveformY { get; init; }
    internal required float ParadeX { get; init; }
    internal required float ParadeR { get; init; }
    internal required float ParadeG { get; init; }
    internal required float ParadeB { get; init; }
    internal required float VectorscopeX { get; init; }
    internal required float VectorscopeY { get; init; }
    internal required ScopePointF[] ToneCurvePoints { get; init; }

    internal ScopePointF ToneCurvePointFor(ToneCurveChannel channel) => channel switch
    {
        ToneCurveChannel.Rgb => ToneCurvePoints[0],
        ToneCurveChannel.Red => ToneCurvePoints[1],
        ToneCurveChannel.Green => ToneCurvePoints[2],
        ToneCurveChannel.Blue => ToneCurvePoints[3],
        _ => ToneCurvePoints[0],
    };
}

internal sealed record ToneCurveScopeLocus(
    string Id,
    bool IsLive,
    bool IsSelected,
    int? AnchorNumber,
    ScopeProbeLocus Probe);

internal sealed record ScopeAnchorDisplayInfo(
    Guid Id,
    int Number,
    float R,
    float G,
    float B,
    float Luma,
    bool IsSelected);

internal sealed record ScopesSnapshot
{
    internal static IReadOnlyList<string> TargetLabels { get; } = ["R", "Yl", "G", "Cy", "B", "Mg"];

    internal uint SampledWidth { get; init; }
    internal uint SampledHeight { get; init; }
    internal uint EffectiveStride { get; init; }
    internal ulong SampledPixels { get; init; }
    internal int WaveformCols { get; init; }
    internal int WaveformRows { get; init; }
    internal float[] LumaWaveform { get; init; } = [];
    internal ScopeWaveformColumnStats[] WaveformColStats { get; init; } = [];
    internal int ParadeCols { get; init; }
    internal int ParadeRows { get; init; }
    internal float[] ParadeR { get; init; } = [];
    internal float[] ParadeG { get; init; } = [];
    internal float[] ParadeB { get; init; } = [];
    internal int VectorscopeSize { get; init; }
    internal float[] Vectorscope { get; init; } = [];
    internal ScopeVectorscopeTarget[] VectorscopeTargets { get; init; } = [];
    internal (ScopePointF Start, ScopePointF End) SkinLine { get; init; }
    internal IReadOnlyList<ScopeProbeLocus?> Anchors { get; init; } = [];
    internal ScopeProbeLocus? LiveProbe { get; init; }
}
