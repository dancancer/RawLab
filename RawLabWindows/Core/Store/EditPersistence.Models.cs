using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

[JsonConverter(typeof(X3fModeConverter))]
public enum X3fMode { Legacy = 0, Normal = 1 }

public sealed class X3fModeConverter : JsonConverter<X3fMode>
{
    public override X3fMode Read(ref Utf8JsonReader reader, Type type, JsonSerializerOptions options) =>
        reader.TokenType == JsonTokenType.String ? reader.GetString() switch {
            "legacy" => X3fMode.Legacy, "normal-v1" => X3fMode.Normal,
            _ => throw new JsonException("Unsupported X3F rendering mode")
        } : throw new JsonException("Invalid X3F rendering mode");
    public override void Write(Utf8JsonWriter writer, X3fMode value, JsonSerializerOptions options) =>
        writer.WriteStringValue(value switch {
            X3fMode.Legacy => "legacy", X3fMode.Normal => "normal-v1",
            _ => throw new JsonException("Unsupported X3F rendering mode")
        });
}

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
public sealed record ProcessingIdentity(
    [property: JsonPropertyName("family"), JsonRequired] string Family,
    [property: JsonPropertyName("version"), JsonRequired] int Version,
    [property: JsonPropertyName("quality"), JsonRequired] string Quality)
{
    public const int MaxSupportedVersion = 5;
    public static readonly ProcessingIdentity Legacy = new("rawlab", 1, "standard");
    public static readonly ProcessingIdentity C5 = new("rawlab", 2, "standard");
    public static readonly ProcessingIdentity V3 = new("rawlab", 3, "standard");
    public static readonly ProcessingIdentity V4 = new("rawlab", 4, "standard");
    public static readonly ProcessingIdentity V5 = new("rawlab", 5, "standard");
    public static readonly ProcessingIdentity Current = V5;

    public static bool IsSupportedVersion(int version) => version is >= 1 and <= MaxSupportedVersion;
    public static bool HasRawFrontEndV4(int version) => version is >= 4 and <= MaxSupportedVersion;
    [JsonIgnore]
    public bool SupportsRawFrontEndV4 => HasRawFrontEndV4(Version);

    public static ProcessingIdentity Require(ProcessingIdentity? value)
    {
        if (value is not { Family: "rawlab", Quality: "standard" } || !IsSupportedVersion(value.Version))
            throw new InvalidDataException(Loc.Text("不支持此处理版本，原有记录未被覆盖。"));
        return value;
    }
}

public sealed record AdjustmentSnapshot(
    double[] Values,
    int ExposureMode,
    bool CameraWhiteBalance,
    double? AsShotTemperature,
    double? AsShotTint,
    DenoiseSettings? Denoise = null,
    PhotoEffectsSettings? Effects = null,
    int DisplayChromaDenoise = 0,
    HslSettings? Hsl = null,
    string? MasterRecipeID = null,
    LensSettings? Lens = null,
    GeometrySettings? Geometry = null,
    HDRSettings? HDR = null)
{
    public const int CurrentSettingsVersion = 2;
    public int SettingsVersion { get; init; }
    public ProcessingIdentity Processing { get; init; } = ProcessingIdentity.Legacy;
    private readonly bool? rawDetail;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public bool? RawDetail { get => rawDetail == false ? false : null; init => rawDetail = value; }
    [JsonIgnore]
    internal bool? RawDetailStored => rawDetail;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public CaptureSharpeningSettings? CaptureSharpening { get; init; }
    [JsonIgnore]
    internal CaptureSharpeningSettings EffectiveCaptureSharpening =>
        Processing.SupportsRawFrontEndV4
            ? CaptureSharpeningSettings.ResolveEffective(RawDetail ?? true, CaptureSharpening)
            : CaptureSharpeningSettings.Default;
    [JsonIgnore]
    internal bool EffectiveRawDetail => EffectiveCaptureSharpening.Enabled;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public CameraInputProfileSettings? InputProfile { get; init; }
    [JsonIgnore]
    internal CameraInputProfileSettings? EffectiveInputProfile => Processing.SupportsRawFrontEndV4 ? InputProfile : null;
    public X3fMode X3fMode { get; init; } = X3fMode.Legacy;
    public bool AIDenoiseEnabled { get; init; }
    private readonly double? aiDenoiseBlend;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public double? AIDenoiseBlend { get => aiDenoiseBlend; init => aiDenoiseBlend = value == 100.0 ? null : value; }
    [JsonIgnore]
    public double AIDenoiseStrength => AIDenoiseBlend ?? 100.0;
    private readonly string? aiDenoiseMode;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? AIDenoiseMode { get => aiDenoiseMode; init => aiDenoiseMode = value == "fast" ? null : value; }
    [JsonPropertyName("hdrCameraAI")]
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingDefault)]
    public bool HDRCameraAIEnabled { get; init; }
    internal bool ActiveAIDenoise => HDR is { Mode: HDRMode.Hdr } ? HDRCameraAIEnabled : AIDenoiseEnabled;
    internal bool HasLook => HDR?.Mode != HDRMode.Hdr && MasterRecipeID != null;
    internal bool RequiresLutFile => HDR?.Mode != HDRMode.Hdr && MasterRecipeID != null &&
        (MasterRecipe.Find(MasterRecipeID) is not { } recipe || recipe.LutFileNameForVersion(MasterRecipeSettingsVersion) != null);
    internal bool RequiresLutFileFor(string? look) => HDR?.Mode != HDRMode.Hdr &&
        (MasterRecipeID != null
            ? MasterRecipe.Find(MasterRecipeID) is not { } recipe || recipe.LutFileNameForVersion(MasterRecipeSettingsVersion) != null
            : look != null);
    public int MasterRecipeSettingsVersion { get; init; } = 3;
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public RecipeOverlay? RecipeOverlay { get; init; }
    [JsonIgnore]
    internal bool IsOverlayRecipeActive => HDR?.Mode != HDRMode.Hdr && MasterRecipeID != null &&
        RecipeOverlay is { } ov && string.Equals(ov.Id, MasterRecipeID, StringComparison.Ordinal);
    [JsonIgnore]
    internal bool IsLegacyMasterRecipeActive => HDR?.Mode != HDRMode.Hdr && MasterRecipeID != null && !IsOverlayRecipeActive;
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public ToneControlsSettings? ToneControls { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public AtmosphereSettings? Atmosphere { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public ColorGradingSettings? ColorGrading { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public ToneCurveSettings? Curve { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public CameraCalibrationSettings? CameraCalibration { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public PointColorSettings? PointColor { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public SelectiveColorSettings? SelectiveColor { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public BwMixerSettings? BwMixer { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public SharpenV2Settings? SharpenV2 { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public FilmOpticsSettings? FilmOptics { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public JsonElement? OpticalDiffusion { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public JsonElement? FilmEmulsion { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public LocalMaskStackSettings? LocalMasks { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public SpotHealSettings? SpotHeal { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public int? ProRAWDecodeVersion { get; init; }
    public Adjustments Restore() => Adjustments.FromSnapshot(this);
    public bool SameAs(AdjustmentSnapshot other) => SettingsVersion == other.SettingsVersion && Processing == other.Processing && EffectiveRawDetail == other.EffectiveRawDetail && EffectiveCaptureSharpening == other.EffectiveCaptureSharpening && EffectiveInputProfile == other.EffectiveInputProfile && X3fMode == other.X3fMode &&
        AIDenoiseEnabled == other.AIDenoiseEnabled && MasterRecipeID == other.MasterRecipeID && MasterRecipeSettingsVersion == other.MasterRecipeSettingsVersion && RecipeOverlay == other.RecipeOverlay && ExposureMode == other.ExposureMode && CameraWhiteBalance == other.CameraWhiteBalance &&
        AsShotTemperature == other.AsShotTemperature && AsShotTint == other.AsShotTint && Values.SequenceEqual(other.Values) &&
        (Denoise ?? new()) == (other.Denoise ?? new()) &&
        (Effects ?? new()) == (other.Effects ?? new()) && DisplayChromaDenoise == other.DisplayChromaDenoise &&
        (Hsl ?? new()).Equals(other.Hsl ?? new()) && (Lens ?? new()) == (other.Lens ?? new()) &&
        (Geometry ?? new()) == (other.Geometry ?? new()) && (ToneControls ?? new()) == (other.ToneControls ?? new()) &&
        (Atmosphere ?? new()) == (other.Atmosphere ?? new()) &&
        (ColorGrading ?? new()) == (other.ColorGrading ?? new()) && (Curve ?? new()) == (other.Curve ?? new()) &&
        (CameraCalibration ?? new()) == (other.CameraCalibration ?? new()) &&
        (PointColor ?? new()) == (other.PointColor ?? new()) &&
        (SelectiveColor ?? new()) == (other.SelectiveColor ?? new()) &&
        (BwMixer ?? new()) == (other.BwMixer ?? new()) &&
        (SharpenV2 ?? new()) == (other.SharpenV2 ?? new()) &&
        (FilmOptics ?? new()) == (other.FilmOptics ?? new()) &&
        JsonElementsEqual(OpticalDiffusion, other.OpticalDiffusion) &&
        JsonElementsEqual(FilmEmulsion, other.FilmEmulsion) &&
        Equals(LocalMasks ?? new(), other.LocalMasks ?? new()) &&
        Equals(SpotHeal ?? new(), other.SpotHeal ?? new()) &&
        HDR == other.HDR && HDRCameraAIEnabled == other.HDRCameraAIEnabled && ProRAWDecodeVersion == other.ProRAWDecodeVersion &&
        AIDenoiseStrength == other.AIDenoiseStrength && AIDenoiseMode == other.AIDenoiseMode;

    internal bool SameExceptLocalMasks(AdjustmentSnapshot other) => (this with { LocalMasks = other.LocalMasks }).SameAs(other);

    /// <summary>除了不影响画面的蒙版图层，其余都相同。</summary>
    internal bool RendersSamePixels(AdjustmentSnapshot other) =>
        SameExceptLocalMasks(other) && (LocalMasks ?? new()).RendersSamePixels(other.LocalMasks ?? new());

    private static bool JsonElementsEqual(JsonElement? left, JsonElement? right)
    {
        var lNull = !left.HasValue || left.Value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined;
        var rNull = !right.HasValue || right.Value.ValueKind is JsonValueKind.Null or JsonValueKind.Undefined;
        if (lNull || rNull) return lNull == rNull;
        return JsonElementDeepEquals(left!.Value, right!.Value);
    }

    private static bool JsonElementDeepEquals(JsonElement a, JsonElement b)
    {
        if (a.ValueKind != b.ValueKind) return false;
        switch (a.ValueKind)
        {
            case JsonValueKind.Object:
                var count = 0;
                foreach (var prop in a.EnumerateObject())
                {
                    count++;
                    if (!b.TryGetProperty(prop.Name, out var otherVal) || !JsonElementDeepEquals(prop.Value, otherVal))
                        return false;
                }
                var bCount = 0;
                foreach (var _ in b.EnumerateObject()) bCount++;
                return count == bCount;
            case JsonValueKind.Array:
                if (a.GetArrayLength() != b.GetArrayLength()) return false;
                using (var ea = a.EnumerateArray())
                using (var eb = b.EnumerateArray())
                {
                    while (ea.MoveNext() && eb.MoveNext())
                    {
                        if (!JsonElementDeepEquals(ea.Current, eb.Current)) return false;
                    }
                }
                return true;
            case JsonValueKind.String:
                return string.Equals(a.GetString(), b.GetString(), StringComparison.Ordinal);
            case JsonValueKind.Number:
                if (a.TryGetDecimal(out var da) && b.TryGetDecimal(out var db)) return da == db;
                return a.GetDouble().Equals(b.GetDouble());
            case JsonValueKind.True:
            case JsonValueKind.False:
            case JsonValueKind.Null:
            case JsonValueKind.Undefined:
                return true;
            default:
                return string.Equals(a.GetRawText(), b.GetRawText(), StringComparison.Ordinal);
        }
    }
    internal AdjustmentSnapshot Normalized() => SettingsVersion < CurrentSettingsVersion ? Restore().Capture() : this;
    internal AdjustmentSnapshot WithAsShotCalibration((double Temperature, double Tint)? calibration)
    {
        if (calibration is not { } wb || (AsShotTemperature != null && AsShotTint != null))
            return this;
        var restored = Restore();
        restored.ResolveWhiteBalance(wb);
        return restored.Capture();
    }
    public AdjustmentSnapshot Copy() => this with
    {
        Values = (double[])Values.Clone(),
        LocalMasks = LocalMasks?.Copy(),
        SpotHeal = SpotHeal?.Copy()
    };
}

public sealed record OriginalIdentity(string Path, long Length, long Modified, long Created)
{
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public string? FileID {get;init;}
    public static OriginalIdentity Read(string path)
    {
        if(OperatingSystem.IsWindows())return WindowsFileIdentity.ReadIdentity(path);
        var file = new FileInfo(System.IO.Path.GetFullPath(path));
        if (!file.Exists) throw new FileNotFoundException(Loc.Text("无法访问原始照片。"), path);
        return new(file.FullName, file.Length, file.LastWriteTimeUtc.Ticks, file.CreationTimeUtc.Ticks);
    }
    public void RequireCurrent()
    {
        if(!SameFile(Read(Path)))throw new PhotoChangedException();
    }
    private const ulong SameFileTimeToleranceTicks = 10UL; // 1 微秒（100ns/tick），与核心 edit_store_identity_types.h 一致
    private static bool TicksWithinTolerance(long a, long b)
    {
        var diff = a >= b ? unchecked((ulong)(a - b)) : unchecked((ulong)(b - a));
        return diff <= SameFileTimeToleranceTicks;
    }

    [JsonIgnore] public string StableKey => FileID ?? System.IO.Path.GetFullPath(Path).ToUpperInvariant();
    public bool SameFile(OriginalIdentity other) => StringComparer.OrdinalIgnoreCase.Equals(Path, other.Path) && SameContent(other);
    public bool SameContent(OriginalIdentity other) =>
        Length == other.Length &&
        TicksWithinTolerance(Modified, other.Modified) &&
        (Created <= 0 || other.Created <= 0 || Created == other.Created) &&
        (string.IsNullOrEmpty(FileID) || string.IsNullOrEmpty(other.FileID) || string.Equals(FileID, other.FileID, StringComparison.OrdinalIgnoreCase));
}

public static class AtomicJson
{
    // Windows 上替换正被打开的文件会短暂失败（访问被拒绝或共享冲突）；只在这个短窗口内重试。
    private static readonly TimeSpan TransientLimit = TimeSpan.FromSeconds(5);

    public static void Write<T>(string path, T value)
    {
        Directory.CreateDirectory(System.IO.Path.GetDirectoryName(path)!);
        var temporary = path + "." + Guid.NewGuid() + ".tmp";
        try
        {
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                JsonSerializer.Serialize(stream, value);
                stream.Flush(flushToDisk: true);
            }
            Retry(() => { File.Move(temporary, path, overwrite: true); return true; });
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    // 读取不持存储锁：允许删除共享，写入方仍能原子替换，本次读取得到替换前的完整内容。
    public static T Read<T>(string path) => Retry(() => {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        return JsonSerializer.Deserialize<T>(stream) ?? throw new InvalidDataException(Loc.Text("本地记录损坏。"));
    });

    internal static byte[] ReadBytes(string path) => Retry(() => {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var buffer = new MemoryStream();
        stream.CopyTo(buffer);
        return buffer.ToArray();
    });

    internal static void Move(string source, string destination) =>
        Retry(() => { File.Move(source, destination); return true; });

    private static TResult Retry<TResult>(Func<TResult> action)
    {
        var clock = System.Diagnostics.Stopwatch.StartNew();
        while (true)
        {
            try { return action(); }
            catch (Exception error) when (OperatingSystem.IsWindows() && Transient(error) && clock.Elapsed < TransientLimit) { Thread.Sleep(10); }
        }
    }

    private static bool Transient(Exception error) => error is UnauthorizedAccessException ||
        error is IOException and not FileNotFoundException and not DirectoryNotFoundException && (error.HResult & 0xffff) is 32 or 33;
}

public sealed record SavedEdit(OriginalIdentity Identity, AdjustmentSnapshot Settings, string? Look)
{
    public SavedEdit Copy() => this with {Settings=Settings.Copy()};
    public bool SameAs(SavedEdit? other) => other!=null && Identity.SameFile(other.Identity) && Look==other.Look && Settings.SameAs(other.Settings);
    public static bool Same(SavedEdit? a,SavedEdit? b) => a==null ? b==null : a.SameAs(b);
}

public sealed record PhotoEditState(OriginalIdentity Identity,SavedEdit? Edit)
{
    public static readonly EditProvenance DefaultProvenance = EditProvenance.Default;
    public bool SameAs(PhotoEditState? other) => other!=null && Identity.SameFile(other.Identity) && SavedEdit.Same(Edit,other.Edit);
    public PhotoEditState Copy() => this with {Edit=Edit?.Copy()};
}

public enum EditSourceKind
{
    User,
    AgentMcp,
    AgentCli,
    AgentAssistant
}

public static class EditSourceKindExtensions
{
    public static string ToProtocolString(this EditSourceKind kind) => kind switch
    {
        EditSourceKind.User => "user",
        EditSourceKind.AgentMcp => "agent_mcp",
        EditSourceKind.AgentCli => "agent_cli",
        EditSourceKind.AgentAssistant => "agent_assistant",
        _ => "user"
    };

    public static bool IsAgent(this EditSourceKind kind) => kind != EditSourceKind.User;

    public static EditSourceKind? TryParse(string? value) => value switch
    {
        "user" => EditSourceKind.User,
        "agent_mcp" => EditSourceKind.AgentMcp,
        "agent_cli" => EditSourceKind.AgentCli,
        "agent_assistant" => EditSourceKind.AgentAssistant,
        _ => null
    };
}

public sealed record EditProvenance(
    EditSourceKind SourceKind = EditSourceKind.User,
    string SourceNote = "",
    long SourceTimestampMs = 0)
{
    public static readonly EditProvenance Default = new();

    public void Validate()
    {
        if (SourceTimestampMs < 0)
            throw new ArgumentOutOfRangeException(nameof(SourceTimestampMs), "source_timestamp_ms must be a non-negative integer.");
        var note = SourceNote ?? "";
        if (note.IndexOf('\0') >= 0)
            throw new ArgumentException("source_note must not contain NUL bytes.", nameof(SourceNote));
        var runes = 0;
        foreach (var _ in note.EnumerateRunes())
        {
            runes++;
            if (runes > 512)
                throw new ArgumentException("source_note must not exceed 512 Unicode characters.", nameof(SourceNote));
        }
    }

    public EditProvenance Normalized()
    {
        Validate();
        return this with { SourceNote = SourceNote ?? "" };
    }
}

public sealed record PreAgentAutoSnapshotOptions(
    string SessionId,
    string SnapshotName,
    EditSnapshotRendition? Rendition = null);
public sealed class PhotoChangedException() : IOException("The original photo changed. Select it again.");
public sealed class AdjustmentOperationExpiredException() : InvalidOperationException("This adjustment operation is no longer current.");
public sealed class AdjustmentHistoryOrderException() : InvalidOperationException("Undo or redo the photo's edits in history order.");
public sealed class UnusableEditRecordException(string message, Exception? inner = null) : IOException(message, inner);

public enum EditSnapshotRendition { Sdr, Hdr }

public enum EditSnapshotFailure
{
    UnsupportedStore,
    InvalidArgument,
    DuplicateName,
    NotFound,
    Quarantined,
    RenditionMismatch,
    InvalidPayload,
    IoError
}

public sealed class EditSnapshotException(EditSnapshotFailure reason, string message, Exception? inner = null)
    : IOException(message, inner)
{
    public EditSnapshotFailure Reason { get; } = reason;
}

public sealed record EditSnapshotEntry(
    string SnapshotId,
    string PhotoKey,
    EditSnapshotRendition Rendition,
    string Name,
    int SchemaVersion,
    string PayloadJson,
    long CreatedAtMs,
    long UpdatedAtMs)
{
    public SavedEdit DecodeSavedEdit(OriginalIdentity identity)
    {
        ArgumentNullException.ThrowIfNull(identity);
        try
        {
            using var doc = JsonDocument.Parse(PayloadJson);
            if (doc.RootElement.ValueKind != JsonValueKind.Object)
                throw new EditSnapshotException(EditSnapshotFailure.InvalidPayload, Loc.Text("快照数据无效。"));
            var winRecord = EditStore.BuildWindowsSavedEditJsonFromNativeState(doc.RootElement, identity);
            var parsed = EditStore.ParseSavedEdit(winRecord);
            return parsed with { Identity = identity };
        }
        catch (EditSnapshotException) { throw; }
        catch (Exception error)
        {
            throw new EditSnapshotException(EditSnapshotFailure.InvalidPayload, Loc.Text("快照数据无效。"), error);
        }
    }
}

public sealed record QuarantinedSnapshot(
    string SnapshotId,
    string PhotoKey,
    string Rendition,
    string Name,
    string Reason,
    string RawUnusableBlob);

public sealed record EditSnapshotListResult(
    IReadOnlyList<EditSnapshotEntry> Snapshots,
    IReadOnlyList<QuarantinedSnapshot> Quarantined);
