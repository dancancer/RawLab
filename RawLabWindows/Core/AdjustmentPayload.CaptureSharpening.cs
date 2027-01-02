using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

public sealed partial class AdjustmentPayload
{
    /// 离开应用写进导出文件时，只保留照片文件名，去掉本机目录、用户名和盘符。
    public static string ExportSourceFileName(string identifier)
    {
        var trimmed = identifier.TrimEnd('/', '\\');
        var sep = trimmed.LastIndexOfAny(['/', '\\']);
        var name = sep >= 0 ? trimmed[(sep + 1)..] : trimmed;
        if (name.Length >= 2 && char.IsAsciiLetter(name[0]) && name[1] == ':')
            name = name[2..];
        return string.IsNullOrEmpty(name) || name is "." or ".." ? "photo" : name;
    }

    internal bool HasNativeValidatableFields => Values.Count > 0 || LocalMasks != null || SpotHeal != null;

    internal string ToNativeTransferJson()
    {
        if (CaptureSharpening == null) return ToJson();
        var source = new Dictionary<string, object?>
        {
            ["identifier"] = Source.Identifier,
            ["is_raw"] = Source.IsRaw,
            ["processing_version"] = Source.ProcessingVersion,
            ["recipe"] = Source.Recipe is { } recipe ? SerializeRecipeContext(recipe) : null
        };
        if (Source.HdrProcessingVersion is { } hdrVersion) source["hdr_processing_version"] = hdrVersion;
        var root = new Dictionary<string, object?>
        {
            ["payload_version"] = PayloadVersion,
            ["scope_version"] = ScopeVersion,
            ["source"] = source,
            ["values"] = Values.ToDictionary(p => p.Key.ID(), p => p.Value)
        };
        if (LocalMasks != null) root["local_masks"] = LocalMasks;
        if (SpotHeal != null) root["spot_heal"] = SpotHeal;
        return JsonSerializer.Serialize(root);
    }

    internal AdjustmentPayload WithCaptureSharpening(CaptureSharpeningSettings? captureSharpening) =>
        captureSharpening == null && CaptureSharpening == null
            ? this
            : new AdjustmentPayload(
                Source,
                Values.ToDictionary(p => p.Key, p => p.Value),
                PayloadVersion,
                ScopeVersion,
                LocalMasks,
                SpotHeal,
                captureSharpening);

    private void ValidateCaptureSharpeningSection()
    {
        if (CaptureSharpening == null) return;
        if (!Source.IsRaw || !ProcessingIdentity.HasRawFrontEndV4(Source.ProcessingVersion))
            throw Invalid("capture_sharpening");
        try { CaptureSharpening.Validate(); }
        catch (InvalidDataException) { throw Invalid("capture_sharpening"); }
    }

    private static CaptureSharpeningSettings? TryReadOptionalCaptureSharpening(JsonElement root)
    {
        if (!root.TryGetProperty("capture_sharpening", out var csEl))
            return null;
        if (csEl.ValueKind != JsonValueKind.Object)
            throw Invalid("capture_sharpening");
        return CaptureSharpeningSettings.FromCanonicalJson(csEl);
    }

    private static AdjustmentPayload ParseWithCaptureSharpeningSupport(string json)
    {
        if (!Native.IsNativeLibraryAvailable())
            return ParseCore(json, skipNativeValidation: false);

        var hasCaptureSharpening = false;
        try
        {
            using var doc = JsonDocument.Parse(json);
            hasCaptureSharpening = doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("capture_sharpening", out _);
        }
        catch (JsonException)
        {
            // Forward malformed JSON to native validation below to preserve exact error mapping.
        }

        if (!hasCaptureSharpening)
        {
            Native.DcpBlob normBlob = default, errBlob = default;
            var status = Native.sony2fuji_transfer_validate_json(json, ref normBlob, ref errBlob);
            _ = Native.ConsumeBlobUtf8(ref normBlob);
            if (status != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapTransferException(reason, message);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
            return ParseCore(json, skipNativeValidation: true);
        }

        var parsed = ParseCore(json, skipNativeValidation: true);
        if (parsed.HasNativeValidatableFields)
        {
            Native.DcpBlob normBlob = default, errBlob = default;
            var status = Native.sony2fuji_transfer_validate_json(parsed.ToNativeTransferJson(), ref normBlob, ref errBlob);
            _ = Native.ConsumeBlobUtf8(ref normBlob);
            if (status != 0)
            {
                var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
                throw NativeDomainHelpers.MapTransferException(reason, message);
            }
            _ = Native.ConsumeBlobUtf8(ref errBlob);
        }
        return parsed;
    }
}
