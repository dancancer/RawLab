using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace RawLab.Windows;

/// <summary>蒙版盖住照片的哪一块：未裁切、已转正的源图坐标，左上原点。</summary>
public readonly record struct LocalMaskRasterRect(double X0, double Y0, double X1, double Y1)
{
    public static readonly LocalMaskRasterRect Whole = new(0, 0, 1, 1);
    private const float MinSide = 1f / 65_536;

    public double[] Edges => [X0, Y0, X1, Y1];

    // lutools 用单精度计算，所以宽高也按单精度检查。
    public bool IsValid => Edges.All(edge => edge is >= 0 and <= 1) &&
        (float)((float)X1 - (float)X0) >= MinSide && (float)((float)Y1 - (float)Y0) >= MinSide;
}

/// <summary>
/// 冻结的栅格蒙版（Edit JSON v28，zlib-r8）。Data 是不透明的 base64 文本：客户端只检查上限和字符集，
/// 解压、长度核对与规范性由 lutools 负责。坐标为未裁切、已转正的源图。
/// </summary>
public sealed class LocalMaskRasterParams : IEquatable<LocalMaskRasterParams>
{
    public const string Encoding = "zlib-r8";
    public const int MaxSide = 2048;
    public const int MaxDataChars = 262_144;
    public const int MaxSourceBytes = 64;
    public const int MaxStackDataChars = 655_360;
    public const long MaxStackPixels = 8_388_608;

    public int Width { get; }
    public int Height { get; }
    public string Data { get; }
    public string? Source { get; }
    /// <summary>0..100，渲染时柔化选区边缘；Data 始终是羽化前的蒙版。</summary>
    public double Feather { get; }
    /// <summary>Data 盖住的范围，之外都没选中。</summary>
    public LocalMaskRasterRect Rect { get; }
    // 每次编辑都会重新校验整个栈；数据不可变，字符集只扫描一次。
    public bool IsValid { get; }

    public LocalMaskRasterParams(int width, int height, string data, string? source = null, double feather = 0, LocalMaskRasterRect? rect = null)
    {
        Width = width;
        Height = height;
        Data = data ?? throw new ArgumentNullException(nameof(data));
        Source = source;
        Feather = feather;
        Rect = rect ?? LocalMaskRasterRect.Whole;
        IsValid = Rect.IsValid && width is >= 1 and <= MaxSide && height is >= 1 and <= MaxSide && IsBase64(data) && feather is >= 0 and <= 100 &&
            (source == null || (source.Length <= MaxSourceBytes && source.All(c => c is >= ' ' and <= '~')));
    }

    public void Validate()
    {
        if (!IsValid) throw new InvalidDataException("Invalid local mask raster parameters.");
    }

    public bool Equals(LocalMaskRasterParams? other) =>
        other != null && Width == other.Width && Height == other.Height && Source == other.Source && Feather == other.Feather && Rect == other.Rect && Data == other.Data;

    public override bool Equals(object? obj) => obj is LocalMaskRasterParams other && Equals(other);

    public override int GetHashCode() => HashCode.Combine(Width, Height, Data, Source, Feather, Rect);

    private static bool IsBase64(string data)
    {
        if (data.Length is < 4 or > MaxDataChars || data.Length % 4 != 0) return false;
        var body = data.Length - (data[^1] != '=' ? 0 : data[^2] != '=' ? 1 : 2);
        for (var i = 0; i < body; i++)
            if (!char.IsAsciiLetterOrDigit(data[i]) && data[i] is not ('+' or '/')) return false;
        return true;
    }

    internal static bool FitsStackBudget(IEnumerable<LocalMaskLayer> layers)
    {
        long chars = 0, pixels = 0;
        foreach (var raster in layers.SelectMany(l => l.Components).Select(c => c.Raster))
        {
            if (raster == null) continue;
            chars += raster.Data.Length;
            pixels += (long)raster.Width * raster.Height;
        }
        return chars <= MaxStackDataChars && pixels <= MaxStackPixels;
    }

    internal static LocalMaskRasterParams ReadJson(JsonElement el)
    {
        LocalMaskValidation.RejectUnknownKeys(el, "width", "height", "encoding", "data", "source", "feather", "rect");
        if (LocalMaskValidation.ReadRequiredString(el, "encoding") != Encoding)
            throw new InvalidDataException("Unsupported local mask raster encoding.");
        var raster = new LocalMaskRasterParams(
            ReadSide(el, "width"),
            ReadSide(el, "height"),
            LocalMaskValidation.ReadRequiredString(el, "data"),
            el.TryGetProperty("source", out _) ? LocalMaskValidation.ReadRequiredString(el, "source") : null,
            LocalMaskValidation.ReadDouble(el, "feather", 0.0),
            el.TryGetProperty("rect", out var rect) ? ReadRect(rect) : null);
        raster.Validate();
        return raster;
    }

    private static int ReadSide(JsonElement el, string name)
    {
        var value = LocalMaskValidation.ReadDouble(el, name, 0.0, required: true);
        if (value is < 1 or > MaxSide || value != Math.Floor(value))
            throw new InvalidDataException($"Invalid local mask raster {name}.");
        return (int)value;
    }

    private static LocalMaskRasterRect ReadRect(JsonElement el)
    {
        if (el.ValueKind != JsonValueKind.Array || el.GetArrayLength() != 4 || el.EnumerateArray().Any(edge => edge.ValueKind != JsonValueKind.Number))
            throw new InvalidDataException("Invalid local mask raster rect.");
        return new(el[0].GetDouble(), el[1].GetDouble(), el[2].GetDouble(), el[3].GetDouble());
    }

    internal void WriteJson(Utf8JsonWriter writer)
    {
        writer.WriteStartObject("raster");
        writer.WriteNumber("width", Width);
        writer.WriteNumber("height", Height);
        writer.WriteString("encoding", Encoding);
        // 默认编码器把每个 '+' 写成 6 个字符的 \u002B，会让大蒙版更早碰到文档大小上限；base64 字符集无需转义。
        writer.WriteString("data", JsonEncodedText.Encode(Data, JavaScriptEncoder.UnsafeRelaxedJsonEscaping));
        if (Source != null) writer.WriteString("source", Source);
        if (Feather != 0) writer.WriteNumber("feather", Feather);
        if (Rect != LocalMaskRasterRect.Whole)
        {
            writer.WriteStartArray("rect");
            foreach (var edge in Rect.Edges) writer.WriteNumberValue(edge);
            writer.WriteEndArray();
        }
        writer.WriteEndObject();
    }

    /// <summary>去掉 local_masks 中的栅格数据，供只需要看结构的视觉模型提示使用；结果不能写回编辑记录。</summary>
    internal static object? WithoutData(object? localMasks)
    {
        if (localMasks is not JsonElement { ValueKind: JsonValueKind.Object } element ||
            JsonNode.Parse(element.GetRawText()) is not JsonObject root || root["layers"] is not JsonArray layers)
            return localMasks;
        foreach (var layer in layers)
            foreach (var component in layer?["components"] as JsonArray ?? [])
                (component?["raster"] as JsonObject)?.Remove("data");
        return root;
    }
}
