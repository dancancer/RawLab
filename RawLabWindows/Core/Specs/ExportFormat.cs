using System.IO;

namespace RawLab.Windows;

public enum OutputSharpening
{
    Off = 0,
    Low = 1,
    Standard = 2,
    High = 3
}

public static class OutputSharpeningExtensions
{
    public static string WireValue(this OutputSharpening sharpening) => sharpening switch
    {
        OutputSharpening.Off => "off",
        OutputSharpening.Low => "low",
        OutputSharpening.Standard => "standard",
        OutputSharpening.High => "high",
        _ => throw new ArgumentOutOfRangeException(nameof(sharpening))
    };

    public static string Title(this OutputSharpening sharpening) => sharpening switch
    {
        OutputSharpening.Off => Loc.Text("关"),
        OutputSharpening.Low => Loc.Text("低"),
        OutputSharpening.Standard => Loc.Text("标准"),
        OutputSharpening.High => Loc.Text("高"),
        _ => throw new ArgumentOutOfRangeException(nameof(sharpening))
    };
}

public enum ExportFormat
{
    Jpeg = 0,
    Png = 1,
    RenderedDng = 2,
    HdrJpeg = 3,
    SdrJpeg = 4,
    Tiff = 5
}

public enum TiffCompression
{
    Deflate = 0,
    Lzw = 1
}

public enum ExportColorSpace
{
    Srgb = 0,
    DisplayP3 = 1,
    AdobeRgb = 2,
    ProPhotoRgb = 3
}

public static class ExportFormatExtensions
{
    public static string Suffix(this ExportFormat format) => format switch
    {
        ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => "jpg",
        ExportFormat.Png => "png",
        ExportFormat.Tiff => "tif",
        ExportFormat.RenderedDng => "dng",
        _ => throw new ArgumentOutOfRangeException(nameof(format))
    };

    public static int NativeValue(this ExportFormat format) => format switch
    {
        ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => 0,
        ExportFormat.Png => 1,
        ExportFormat.RenderedDng => 4,
        ExportFormat.Tiff => 5,
        _ => throw new ArgumentOutOfRangeException(nameof(format))
    };

    public static ExportFormat FromPath(string path) => Path.GetExtension(path).ToLowerInvariant() switch
    {
        ".png" => ExportFormat.Png,
        ".tif" or ".tiff" => ExportFormat.Tiff,
        ".dng" => ExportFormat.RenderedDng,
        _ => ExportFormat.Jpeg
    };

    public static bool AcceptsPath(this ExportFormat format, string path) => format switch
    {
        ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => Path.GetExtension(path).Equals(".jpg", StringComparison.OrdinalIgnoreCase) ||
            Path.GetExtension(path).Equals(".jpeg", StringComparison.OrdinalIgnoreCase),
        ExportFormat.Png => Path.GetExtension(path).Equals(".png", StringComparison.OrdinalIgnoreCase),
        ExportFormat.Tiff => Path.GetExtension(path).Equals(".tif", StringComparison.OrdinalIgnoreCase) ||
            Path.GetExtension(path).Equals(".tiff", StringComparison.OrdinalIgnoreCase),
        ExportFormat.RenderedDng => Path.GetExtension(path).Equals(".dng", StringComparison.OrdinalIgnoreCase),
        _ => throw new ArgumentOutOfRangeException(nameof(format))
    };

    public static string Title(this ExportFormat format) => format switch
    {
        ExportFormat.Jpeg => "JPEG",
        ExportFormat.HdrJpeg => Loc.Text("HDR JPEG"),
        ExportFormat.SdrJpeg => Loc.Text("保存 SDR JPEG"),
        ExportFormat.Png => Loc.Text("16-bit PNG"),
        ExportFormat.Tiff => Loc.Text("16-bit TIFF"),
        ExportFormat.RenderedDng => Loc.Text("DNG · 渲染型"),
        _ => throw new ArgumentOutOfRangeException(nameof(format))
    };

    public static bool SupportsTiffCompression(this ExportFormat format) => format == ExportFormat.Tiff;

    public static bool SupportsExportColorSpace(this ExportFormat format) =>
        format is ExportFormat.Jpeg or ExportFormat.Png or ExportFormat.Tiff or ExportFormat.SdrJpeg;

    public static bool SupportsJpegQuality(this ExportFormat format) =>
        format is ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg;

    public static bool SupportsJpegSizeEstimation(this ExportFormat format) =>
        format is ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg;

    public static bool UsesHdrJpegSizeEstimation(this ExportFormat format) => format == ExportFormat.HdrJpeg;

    public static (bool IsHdr, ExportColorSpace ColorSpace) ResolveJpegSizeEstimateInput(
        this ExportFormat format,
        bool isHdrEditing,
        ExportColorSpace selectedColorSpace) => (
            IsHdr: format.UsesHdrJpegSizeEstimation(),
            ColorSpace: !isHdrEditing && format.SupportsExportColorSpace() ? selectedColorSpace : ExportColorSpace.Srgb);

    public static IReadOnlyList<ExportFormat> Available(bool isHdr) => isHdr
        ? [ExportFormat.HdrJpeg, ExportFormat.SdrJpeg, ExportFormat.RenderedDng]
        : [ExportFormat.Jpeg, ExportFormat.Png, ExportFormat.Tiff, ExportFormat.RenderedDng];
}

public static class ExportJpegQuality
{
    public const int Default = 95;
    public const int Min = 1;
    public const int Max = 100;
    public static readonly int[] Presets = [80, 90, 95, 100];

    public static int Clamp(int value) => Math.Clamp(value, Min, Max);
    public static bool IsValid(int value) => value is >= Min and <= Max;

    public static string FormatByteCount(ulong bytes)
    {
        if (bytes >= 1024UL * 1024UL)
            return string.Format(System.Globalization.CultureInfo.InvariantCulture, "{0:0.0} MB", bytes / (1024.0 * 1024.0));
        var kb = Math.Max(1, (int)Math.Round(bytes / 1024.0, MidpointRounding.AwayFromZero));
        return $"{kb} KB";
    }

    public static string FormatApproximateBytes(ulong bytes) => Loc.Format("约 ~{0}", FormatByteCount(bytes));
    public static string FormatApproximateBatchBytes(ulong bytes) => Loc.Format("预估总计 ~{0}", FormatByteCount(bytes));
}

public sealed record JpegSizeEstimate(
    int OutputWidth,
    int OutputHeight,
    ulong EstimatedBytes,
    ulong MinBytes,
    ulong MaxBytes,
    bool UsedImageSample);

public static class TiffCompressionExtensions
{
    public static string WireValue(this TiffCompression compression) => compression switch
    {
        TiffCompression.Deflate => "deflate",
        TiffCompression.Lzw => "lzw",
        _ => throw new ArgumentOutOfRangeException(nameof(compression))
    };

    public static TiffCompression FromWireValue(string? value) => value?.Trim().ToLowerInvariant() switch
    {
        "lzw" => TiffCompression.Lzw,
        _ => TiffCompression.Deflate
    };

    public static int NativeValue(this TiffCompression compression) => (int)compression;

    public static string Title(this TiffCompression compression) => compression switch
    {
        TiffCompression.Deflate => Loc.Text("默认"),
        TiffCompression.Lzw => Loc.Text("旧版"),
        _ => throw new ArgumentOutOfRangeException(nameof(compression))
    };
}

public static class ExportColorSpaceExtensions
{
    public static string WireValue(this ExportColorSpace colorSpace) => colorSpace switch
    {
        ExportColorSpace.Srgb => "srgb",
        ExportColorSpace.DisplayP3 => "display_p3",
        ExportColorSpace.AdobeRgb => "adobe_rgb",
        ExportColorSpace.ProPhotoRgb => "prophoto_rgb",
        _ => throw new ArgumentOutOfRangeException(nameof(colorSpace))
    };

    public static ExportColorSpace FromWireValue(string? value) => value?.Trim().ToLowerInvariant() switch
    {
        "display_p3" or "displayp3" or "p3" => ExportColorSpace.DisplayP3,
        "adobe_rgb" or "adobergb" or "adobe_rgb_1998" => ExportColorSpace.AdobeRgb,
        "prophoto_rgb" or "prophotorgb" or "prophoto" => ExportColorSpace.ProPhotoRgb,
        _ => ExportColorSpace.Srgb
    };

    public static int NativeColorSpace(this ExportColorSpace colorSpace) => colorSpace switch
    {
        ExportColorSpace.Srgb => 0,
        ExportColorSpace.DisplayP3 => 5,
        ExportColorSpace.AdobeRgb => 4,
        ExportColorSpace.ProPhotoRgb => 6,
        _ => throw new ArgumentOutOfRangeException(nameof(colorSpace))
    };

    public static int ExifColorSpaceTag(this ExportColorSpace colorSpace) =>
        colorSpace == ExportColorSpace.Srgb ? 1 : 65535;

    public static string Title(this ExportColorSpace colorSpace) => colorSpace switch
    {
        ExportColorSpace.Srgb => Loc.Text("sRGB"),
        ExportColorSpace.DisplayP3 => Loc.Text("Display P3"),
        ExportColorSpace.AdobeRgb => Loc.Text("Adobe RGB (1998)"),
        ExportColorSpace.ProPhotoRgb => Loc.Text("ProPhoto RGB"),
        _ => throw new ArgumentOutOfRangeException(nameof(colorSpace))
    };

    public static IReadOnlyList<ExportColorSpace> Available(bool isHdr, ExportFormat? format = null)
    {
        if (isHdr)
            return [ExportColorSpace.Srgb];
        if (format != null && !format.Value.SupportsExportColorSpace())
            return [ExportColorSpace.Srgb];
        return
        [
            ExportColorSpace.Srgb,
            ExportColorSpace.DisplayP3,
            ExportColorSpace.AdobeRgb,
            ExportColorSpace.ProPhotoRgb
        ];
    }
}
