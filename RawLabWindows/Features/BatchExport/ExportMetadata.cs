using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record ExportPrivacyPreferences(
    [property: JsonPropertyName("includeLocation")] bool IncludeLocation = false,
    [property: JsonPropertyName("includeSerialNumbers")] bool IncludeSerialNumbers = false,
    [property: JsonPropertyName("jpegQuality")] int JpegQuality = ExportJpegQuality.Default);

internal sealed class ExportPreferenceStore
{
    private static readonly JsonSerializerOptions JsonOptions = new() { WriteIndented = true };
    private readonly string path;

    internal ExportPreferenceStore(string path) => this.path = path;

    internal ExportPrivacyPreferences Read()
    {
        try
        {
            if (!File.Exists(path)) return new ExportPrivacyPreferences();
            var parsed = JsonSerializer.Deserialize<ExportPrivacyPreferences>(File.ReadAllText(path));
            if (parsed == null) return new ExportPrivacyPreferences();
            var quality = parsed.JpegQuality <= 0 ? ExportJpegQuality.Default : ExportJpegQuality.Clamp(parsed.JpegQuality);
            return parsed with { JpegQuality = quality };
        }
        catch (IOException) { return new ExportPrivacyPreferences(); }
        catch (UnauthorizedAccessException) { return new ExportPrivacyPreferences(); }
        catch (JsonException) { return new ExportPrivacyPreferences(); }
    }

    internal void Write(ExportPrivacyPreferences preferences)
    {
        var normalized = preferences with { JpegQuality = ExportJpegQuality.Clamp(preferences.JpegQuality) };
        var directory = Path.GetDirectoryName(path);
        if (!string.IsNullOrEmpty(directory))
            Directory.CreateDirectory(directory);
        var tmp = path + ".tmp-" + Guid.NewGuid().ToString("N")[..8];
        try
        {
            File.WriteAllText(tmp, JsonSerializer.Serialize(normalized, JsonOptions) + Environment.NewLine);
            File.Move(tmp, path, overwrite: true);
        }
        finally
        {
            if (File.Exists(tmp))
            {
                try { File.Delete(tmp); } catch (IOException) { }
            }
        }
    }
}

internal static class ExportMetadata
{
    // 进程生命周期与常驻管道细节统一收敛在 ExifToolSession。
    internal static string VerifyAvailable() => ExifToolSession.ExecutablePath();
    // Copy capture information only. RAW layout, MakerNotes and thumbnails describe
    // the input sensor data and must not be attached to developed pixels.
    private static readonly string[] CaptureTags = [
        "Make", "Model", "Artist", "Copyright", "ImageDescription",
        "ModifyDate", "DateTimeOriginal", "CreateDate", "SubSecTime",
        "SubSecTimeOriginal", "SubSecTimeDigitized", "OffsetTime",
        "OffsetTimeOriginal", "OffsetTimeDigitized",
        "LensMake", "LensModel", "LensInfo",
        "ExposureTime", "FNumber", "ExposureProgram", "ISO", "SensitivityType",
        "StandardOutputSensitivity", "RecommendedExposureIndex", "ISOSpeed",
        "ShutterSpeedValue", "ApertureValue", "BrightnessValue", "ExposureCompensation",
        "MaxApertureValue", "SubjectDistance", "MeteringMode", "LightSource", "Flash",
        "FocalLength", "FocalLengthIn35mmFormat", "ExposureMode", "WhiteBalance",
        "DigitalZoomRatio", "SceneCaptureType", "GainControl", "Contrast", "Saturation",
        "Sharpness", "SubjectDistanceRange", "UserComment", "ImageUniqueID"
    ];

    private static readonly string[] SerialAndOwnerExifTags = [
        "OwnerName", "CameraOwnerName", "SerialNumber", "BodySerialNumber", "LensSerialNumber"
    ];

    private static readonly string[] SerialAndOwnerXmpTags = [
        "-XMP-aux:OwnerName", "-XMP-aux:SerialNumber", "-XMP-aux:LensSerialNumber",
        "-XMP-exifEX:CameraOwnerName", "-XMP-exifEX:BodySerialNumber", "-XMP-exifEX:LensSerialNumber"
    ];

    internal static bool ShouldSkipPreserve(string output) =>
        ExportFormatExtensions.FromPath(output) == ExportFormat.Tiff;

    internal static List<string> BuildPreserveArguments(
        string input,
        string output,
        int width,
        int height,
        ExportColorSpace exportColorSpace = ExportColorSpace.Srgb,
        bool includeLocation = false,
        bool includeSerialNumbers = false)
    {
        var arguments = new List<string> { "-overwrite_original", "-tagsFromFile", input };
        arguments.AddRange(CaptureTags.Select(tag => "-EXIF:" + tag));
        if (includeSerialNumbers)
        {
            arguments.AddRange(SerialAndOwnerExifTags.Select(tag => "-EXIF:" + tag));
            arguments.AddRange(SerialAndOwnerXmpTags);
        }
        if (includeLocation)
            arguments.Add("-GPS:all");
        arguments.AddRange([
            "-IFD0:Orientation#=1", "-IFD0:Software=RawLab 0.2",
            $"-IFD0:ImageWidth={width}", $"-IFD0:ImageHeight={height}",
            $"-ExifIFD:ExifImageWidth={width}", $"-ExifIFD:ExifImageHeight={height}",
            $"-ExifIFD:ColorSpace#={exportColorSpace.ExifColorSpaceTag()}", output
        ]);
        return arguments;
    }

    internal static void Preserve(
        string input,
        string output,
        ExportColorSpace exportColorSpace = ExportColorSpace.Srgb,
        bool includeLocation = false,
        bool includeSerialNumbers = false)
    {
        input = Path.GetFullPath(input);
        output = Path.GetFullPath(output);
        if (input.Equals(output, StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException(Loc.Text("不能覆盖原始文件。"));
        if (ShouldSkipPreserve(output))
            return;
        int width, height;
        using (var stream = File.OpenRead(output))
        {
            var frame = BitmapDecoder.Create(stream, BitmapCreateOptions.DelayCreation, BitmapCacheOption.None).Frames[0];
            width = frame.PixelWidth;
            height = frame.PixelHeight;
        }
        Run(BuildPreserveArguments(input, output, width, height, exportColorSpace, includeLocation, includeSerialNumbers));
    }

    // 整批复用常驻 ExifTool 进程；启动失败时 ExifToolSession 内部回退单次调用。
    internal static string Run(IEnumerable<string> arguments) => ExifToolSession.Run(arguments);
}
