using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public static class CameraInputProfileSources
{
    public const string DcpFile = "dcp_file";
    public const string DngEmbedded = "dng_embedded";
}

public sealed record CameraInputProfileSettings
{
    public const int MaxDngProfileIndex = 1024;

    [JsonPropertyName("source")]
    public string Source { get; init; } = "";

    [JsonPropertyName("sha256"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? Sha256 { get; init; }

    [JsonPropertyName("dngProfileIndex"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public int? DngProfileIndex { get; init; }

    [JsonPropertyName("profileName"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? ProfileName { get; init; }

    [JsonPropertyName("uniqueCameraModel"), JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? UniqueCameraModel { get; init; }

    [JsonPropertyName("hueSatMap")]
    public bool HueSatMap { get; init; } = true;

    [JsonPropertyName("lookTable")]
    public bool LookTable { get; init; } = true;

    [JsonPropertyName("toneCurve")]
    public bool ToneCurve { get; init; } = false;

    [JsonIgnore]
    public bool IsDcpFile => string.Equals(Source, CameraInputProfileSources.DcpFile, StringComparison.Ordinal);

    [JsonIgnore]
    public bool IsDngEmbedded => string.Equals(Source, CameraInputProfileSources.DngEmbedded, StringComparison.Ordinal);

    [JsonIgnore]
    public bool IsValid => Source switch
    {
        CameraInputProfileSources.DcpFile =>
            DngProfileIndex == null && IsValidLowerHexSha256(Sha256),
        CameraInputProfileSources.DngEmbedded =>
            DngProfileIndex is >= 0 and <= MaxDngProfileIndex &&
            (string.IsNullOrEmpty(Sha256) || IsValidLowerHexSha256(Sha256)),
        _ => false,
    };

    [JsonIgnore]
    public uint FlagBitmask
    {
        get
        {
            uint flags = 0u;
            if (HueSatMap) flags |= 1u;
            if (LookTable) flags |= 2u;
            if (ToneCurve) flags |= 4u;
            return flags;
        }
    }

    [JsonIgnore]
    public string DisplayName
    {
        get
        {
            var trimmed = ProfileName?.Trim();
            if (!string.IsNullOrEmpty(trimmed)) return trimmed;
            if (IsDcpFile)
            {
                return !string.IsNullOrEmpty(Sha256) && Sha256.Length >= 8
                    ? $"DCP ({Sha256[..8]})"
                    : "DCP";
            }
            if (IsDngEmbedded && DngProfileIndex.HasValue)
            {
                return $"#{DngProfileIndex.Value + 1}";
            }
            return "DCP";
        }
    }

    public void Validate()
    {
        if (!IsValid)
            throw new InvalidDataException("Invalid camera input profile settings.");
    }

    public static bool IsValidLowerHexSha256(string? value)
    {
        if (string.IsNullOrEmpty(value) || value.Length != 64) return false;
        foreach (var ch in value)
        {
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
                return false;
        }
        return true;
    }
}

public sealed record DngEmbeddedProfileEntry(
    int DngProfileIndex,
    string ProfileName,
    string UniqueCameraModel,
    string Sha256,
    int CalibrationCount,
    int Illuminant1,
    int Illuminant2,
    bool HasForwardMatrix,
    bool HasHueSatMap,
    bool HasLookTable,
    bool HasToneCurve)
{
    public string DisplayName
    {
        get
        {
            var trimmed = ProfileName?.Trim();
            return !string.IsNullOrEmpty(trimmed) ? trimmed : $"#{DngProfileIndex + 1}";
        }
    }
}

public sealed record StoredCameraInputProfileRecord(
    [property: JsonPropertyName("sha256")] string Sha256,
    [property: JsonPropertyName("profileName")] string ProfileName,
    [property: JsonPropertyName("uniqueCameraModel")] string UniqueCameraModel,
    [property: JsonPropertyName("capabilities")] uint Capabilities,
    [property: JsonPropertyName("importedAtEpochMs")] long ImportedAtEpochMs)
{
    [JsonIgnore]
    public string DisplayName
    {
        get
        {
            var trimmed = ProfileName?.Trim();
            if (!string.IsNullOrEmpty(trimmed)) return trimmed;
            return !string.IsNullOrEmpty(Sha256) && Sha256.Length >= 8
                ? $"DCP ({Sha256[..8]})"
                : "DCP";
        }
    }
}

public sealed record CameraInputProfileProbeResult(
    int Status,
    uint ErrorCode,
    uint CalibrationCount,
    uint Illuminant1,
    uint Illuminant2,
    uint Flags,
    bool MatchesRaw,
    uint RawErrorCode,
    uint DefaultBlackRender,
    double BaselineExposureOffset,
    string Sha256,
    string UniqueCameraModel,
    string ProfileName);

public interface ICameraInputProfileGateway
{
    CameraInputProfileProbeResult Probe(string dcpPath, string? rawPath);
    IReadOnlyList<DngEmbeddedProfileEntry> ListDngEmbeddedProfiles(string dngPath);
}

public sealed class DefaultCameraInputProfileGateway : ICameraInputProfileGateway
{
    public static DefaultCameraInputProfileGateway Instance { get; } = new();

    public CameraInputProfileProbeResult Probe(string dcpPath, string? rawPath)
    {
        var info = Native.CameraInputProfileInfo.Create();
        var status = Native.ProbeCameraInputProfile(dcpPath, rawPath, ref info);
        return new CameraInputProfileProbeResult(
            Status: status,
            ErrorCode: info.ErrorCode,
            CalibrationCount: info.CalibrationCount,
            Illuminant1: info.Illuminant1,
            Illuminant2: info.Illuminant2,
            Flags: info.Flags,
            MatchesRaw: info.MatchesRaw != 0u,
            RawErrorCode: info.RawErrorCode,
            DefaultBlackRender: info.DefaultBlackRender,
            BaselineExposureOffset: info.BaselineExposureOffset,
            Sha256: Native.Text(info.Sha256Hex),
            UniqueCameraModel: Native.Text(info.UniqueCameraModel),
            ProfileName: Native.Text(info.ProfileName));
    }

    public IReadOnlyList<DngEmbeddedProfileEntry> ListDngEmbeddedProfiles(string dngPath)
    {
        Native.DcpBlob blob = default;
        var status = Native.ListDngEmbeddedProfiles(dngPath, ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (status != Native.StatusOk || string.IsNullOrWhiteSpace(json))
            return [];
        return ParseDngEmbeddedProfilesJson(json);
    }

    internal static IReadOnlyList<DngEmbeddedProfileEntry> ParseDngEmbeddedProfilesJson(string json)
    {
        using var doc = JsonDocument.Parse(json);
        if (doc.RootElement.ValueKind != JsonValueKind.Array)
            return [];
        var list = new List<DngEmbeddedProfileEntry>();
        foreach (var item in doc.RootElement.EnumerateArray())
        {
            if (item.ValueKind != JsonValueKind.Object) continue;
            var index = item.TryGetProperty("dng_profile_index", out var idxEl) && idxEl.TryGetInt32(out var idx)
                ? idx
                : list.Count;
            list.Add(new DngEmbeddedProfileEntry(
                DngProfileIndex: index,
                ProfileName: item.TryGetProperty("profile_name", out var nEl) && nEl.ValueKind == JsonValueKind.String ? nEl.GetString() ?? "" : "",
                UniqueCameraModel: item.TryGetProperty("unique_camera_model", out var mEl) && mEl.ValueKind == JsonValueKind.String ? mEl.GetString() ?? "" : "",
                Sha256: item.TryGetProperty("sha256", out var sEl) && sEl.ValueKind == JsonValueKind.String ? sEl.GetString() ?? "" : "",
                CalibrationCount: item.TryGetProperty("calibration_count", out var cEl) && cEl.TryGetInt32(out var cc) ? cc : 0,
                Illuminant1: item.TryGetProperty("illuminant_1", out var i1El) && i1El.TryGetInt32(out var i1) ? i1 : 0,
                Illuminant2: item.TryGetProperty("illuminant_2", out var i2El) && i2El.TryGetInt32(out var i2) ? i2 : 0,
                HasForwardMatrix: item.TryGetProperty("has_forward_matrix", out var fmEl) && fmEl.ValueKind == JsonValueKind.True,
                HasHueSatMap: item.TryGetProperty("has_hue_sat_map", out var hsmEl) && hsmEl.ValueKind == JsonValueKind.True,
                HasLookTable: item.TryGetProperty("has_look_table", out var ltEl) && ltEl.ValueKind == JsonValueKind.True,
                HasToneCurve: item.TryGetProperty("has_tone_curve", out var tcEl) && tcEl.ValueKind == JsonValueKind.True));
        }
        return list;
    }
}
