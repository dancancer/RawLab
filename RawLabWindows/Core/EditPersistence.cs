using System.Collections.Concurrent;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Microsoft.Win32.SafeHandles;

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
    public static readonly ProcessingIdentity Legacy = new("rawlab", 1, "standard");
    public static readonly ProcessingIdentity C5 = new("rawlab", 2, "standard");
    public static readonly ProcessingIdentity V3 = new("rawlab", 3, "standard");
    public static readonly ProcessingIdentity V4 = new("rawlab", 4, "standard");
    public static readonly ProcessingIdentity Current = V4;

    public static ProcessingIdentity Require(ProcessingIdentity? value)
    {
        if (value is not { Family: "rawlab", Version: 1 or 2 or 3 or 4, Quality: "standard" })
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
    public bool? RawDetail { get => rawDetail; init => rawDetail = value == false ? false : null; }
    [JsonIgnore]
    internal bool EffectiveRawDetail => Processing.Version == 4 ? (RawDetail ?? true) : true;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public CameraInputProfileSettings? InputProfile { get; init; }
    [JsonIgnore]
    internal CameraInputProfileSettings? EffectiveInputProfile => Processing.Version == 4 ? InputProfile : null;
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
    public bool SameAs(AdjustmentSnapshot other) => SettingsVersion == other.SettingsVersion && Processing == other.Processing && EffectiveRawDetail == other.EffectiveRawDetail && EffectiveInputProfile == other.EffectiveInputProfile && X3fMode == other.X3fMode &&
        AIDenoiseEnabled == other.AIDenoiseEnabled && MasterRecipeID == other.MasterRecipeID && MasterRecipeSettingsVersion == other.MasterRecipeSettingsVersion && ExposureMode == other.ExposureMode && CameraWhiteBalance == other.CameraWhiteBalance &&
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
    [JsonIgnore] public string StableKey => FileID ?? System.IO.Path.GetFullPath(Path).ToUpperInvariant();
    public bool SameFile(OriginalIdentity other) => StringComparer.OrdinalIgnoreCase.Equals(Path, other.Path) && SameContent(other);
    public bool SameContent(OriginalIdentity other) => Length == other.Length && Modified == other.Modified && Created == other.Created &&
        (FileID==null || other.FileID==null || FileID==other.FileID);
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
    public bool SameAs(PhotoEditState? other) => other!=null && Identity.SameFile(other.Identity) && SavedEdit.Same(Edit,other.Edit);
    public PhotoEditState Copy() => this with {Edit=Edit?.Copy()};
}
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

public sealed class EditStore : IDisposable
{
    private sealed class SafeStoreHandle : SafeHandleZeroOrMinusOneIsInvalid
    {
        public SafeStoreHandle() : base(true) { }
        public void Set(IntPtr value) => SetHandle(value);
        protected override bool ReleaseHandle()
        {
            if (handle != IntPtr.Zero)
                Native.sony2fuji_store_close(handle);
            return true;
        }
    }

    private sealed class UnsupportedFutureRegistryException(string message) : Exception(message);
    private sealed record Registry(int Version, Dictionary<string, JsonElement> Records,
        [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
        Dictionary<string, JsonElement>? MigrationReceipts = null)
    {
        [JsonExtensionData]
        public Dictionary<string, JsonElement>? UnknownProperties { get; init; }
    }
    private sealed record CachedRegistry(PathStatStamp Stamp, long Epoch, OriginalIdentity Identity, Registry Registry);
    private sealed record NativeStoreStamp(
        PathStatStamp Notify,
        PathStatStamp Db,
        PathStatStamp Wal,
        PathStatStamp LegacyJson,
        PathStatStamp LegacyProps,
        long Epoch)
    {
        internal bool Reliable =>
            Notify.StatReliable && Db.StatReliable && Wal.StatReliable &&
            LegacyJson.StatReliable && LegacyProps.StatReliable;
    }
    private sealed class CachedNativeIndex(NativeStoreStamp stamp, HashSet<string> activeKeys)
    {
        private readonly Dictionary<string, string?> entries = new(StringComparer.Ordinal);
        internal NativeStoreStamp Stamp { get; } = stamp;
        internal HashSet<string> ActiveKeys { get; } = activeKeys;
        internal bool TryGetEntry(string lookupKey, out string? json)
        {
            lock (entries) return entries.TryGetValue(lookupKey, out json);
        }
        internal void SetEntry(string lookupKey, string? json)
        {
            lock (entries) entries[lookupKey] = json;
        }
    }
    private static readonly ConcurrentDictionary<string, long> PathEpochs = new(StringComparer.OrdinalIgnoreCase);
    private static readonly ConcurrentDictionary<string, object> NativeProcessGates = new(StringComparer.OrdinalIgnoreCase);
    public static string DefaultDirectory => AppPaths.Default.EditsDirectory;
    private readonly string directory;
    private readonly string path;
    internal string RegistryPath => nativeDataDir != null ? notifyPath! : path;
    private readonly string canonicalPath;
    private readonly Action<string,object> write;
    private readonly Action<string,object>? customWrite;
    private readonly Func<string, OriginalIdentity>? customReadIdentity;
    private readonly Func<string, PathStatStamp> captureStamp;
    private readonly string? nativeDataDir;
    private readonly object? nativeProcessGate;
    private readonly string? notifyPath;
    private readonly object cacheGate = new();
    private readonly object writeStampGate = new();
    private PathStatStamp? lastWriteStamp;
    private ulong lastNotifySequence;
    private CachedRegistry? cachedRegistry;
    private CachedNativeIndex? cachedNativeIndex;
    private long diskReadCount;
    private long nativeStoreOpenCount;
    internal long DiskReadCount => Interlocked.Read(ref diskReadCount);
    internal long NativeStoreOpenCount => Interlocked.Read(ref nativeStoreOpenCount);
    internal PathStatStamp? LastWriteStamp { get { lock (writeStampGate) return lastWriteStamp; } }
    internal ulong LastNotifySequence { get { lock (writeStampGate) return lastNotifySequence; } }
    internal bool IsNativeSqliteBacked => nativeDataDir != null;
    public string? LastQuarantinedPath { get; private set; }
    public event Action<PhotoEditState>? Changed;
    private void NotifyChanged(PhotoEditState state)
    {
        if (Changed is not {} handlers) return;
        foreach (Action<PhotoEditState> handler in handlers.GetInvocationList()) {
            try { handler(state.Copy()); }
            catch { /* 观察者失败不把已成功写盘的调整报告为保存失败。 */ }
        }
    }

    public EditStore(string directory,Action<string,object>? write = null)
        : this(directory, write, null, null) { }

    internal EditStore(
        string directory,
        Action<string, object>? write,
        Func<string, OriginalIdentity>? readRegistryIdentity,
        Func<string, PathStatStamp>? captureStamp = null)
    {
        this.directory = directory;
        path = Path.Combine(directory, "edits.json");
        canonicalPath = Path.GetFullPath(path);
        this.write=write ?? AtomicJson.Write;
        customWrite = write;
        customReadIdentity = readRegistryIdentity;
        this.captureStamp = captureStamp ?? (canonical => PathStatStamp.Capture(canonical, customReadIdentity));
        if (ShouldUseNativeStore(directory, readRegistryIdentity, captureStamp))
        {
            var fullDir = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            nativeDataDir = Path.GetDirectoryName(fullDir)
                ?? throw new IOException($"Cannot resolve parent store directory for '{fullDir}'.");
            nativeProcessGate = NativeProcessGates.GetOrAdd(fullDir, static _ => new object());
            notifyPath = Path.Combine(directory, ".edits.notify");
            lock (nativeProcessGate)
            {
                using var initialHandle = OpenNativeStoreWithRecovery(directory);
                UpdateWriteMarkersFromNative(initialHandle);
            }
        }
        else
        {
            _=ReadRegistry();
        }
    }

    public void Dispose() { }

    private SafeStoreHandle OpenNativeHandle()
    {
        Interlocked.Increment(ref nativeStoreOpenCount);
        if (TryOpenNativeStore(nativeDataDir!, out var handle, out var errorMessage))
            return handle;
        throw new IOException(string.IsNullOrWhiteSpace(errorMessage) ? Loc.Text("本地记录损坏。") : errorMessage);
    }

    private void InvalidateNativeCache()
    {
        lock (cacheGate) cachedNativeIndex = null;
    }

    private NativeStoreStamp CaptureNativeStoreStamp()
    {
        var dbFile = Path.Combine(directory, "edits.db");
        return new(
            Notify: notifyPath != null ? captureStamp(Path.GetFullPath(notifyPath)) : default,
            Db: captureStamp(Path.GetFullPath(dbFile)),
            Wal: captureStamp(Path.GetFullPath(dbFile + "-wal")),
            LegacyJson: captureStamp(canonicalPath),
            LegacyProps: captureStamp(Path.GetFullPath(Path.Combine(directory, "edits.properties"))),
            Epoch: CurrentPathEpoch(canonicalPath));
    }

    private static string AsciiLower(string value)
    {
        for (var i = 0; i < value.Length; i++)
        {
            if ((uint)(value[i] - 'A') <= ('Z' - 'A'))
            {
                return string.Create(value.Length, value, static (span, src) =>
                {
                    for (var j = 0; j < src.Length; j++)
                    {
                        var c = src[j];
                        span[j] = (uint)(c - 'A') <= ('Z' - 'A') ? (char)(c + 32) : c;
                    }
                });
            }
        }
        return value;
    }

    private HashSet<string> ReadNativeActiveKeysLocked(SafeStoreHandle handle)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_list(handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != 0) throw new IOException(NativeStoreError(handle));
        var keys = new HashSet<string>(StringComparer.Ordinal);
        if (string.IsNullOrWhiteSpace(json)) return keys;
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        foreach (var bucket in new[] { "keys", "unusable" })
        {
            if (!root.TryGetProperty(bucket, out var arr) || arr.ValueKind != JsonValueKind.Array) continue;
            foreach (var item in arr.EnumerateArray())
            {
                if (item.ValueKind == JsonValueKind.String && item.GetString() is { Length: > 0 } key)
                    keys.Add(AsciiLower(key));
            }
        }
        return keys;
    }

    private static bool ShouldUseNativeStore(
        string directory,
        Func<string, OriginalIdentity>? readRegistryIdentity,
        Func<string, PathStatStamp>? captureStamp)
    {
        if (!Native.IsNativeLibraryAvailable() || readRegistryIdentity != null || captureStamp != null)
            return false;
        var trimmed = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        var leaf = Path.GetFileName(trimmed);
        return string.Equals(leaf, "Edits", StringComparison.OrdinalIgnoreCase);
    }

    private void InvokeCustomWriteHook(string photoPath, SavedEdit? edit = null, ProcessingMigrationReceipt? receipt = null)
    {
        if (customWrite == null) return;
        var records = new Dictionary<string, JsonElement>(StringComparer.OrdinalIgnoreCase);
        if (edit != null)
            records[photoPath] = JsonSerializer.SerializeToElement(edit.Copy());
        Dictionary<string, JsonElement>? receipts = null;
        if (receipt != null)
            receipts = new Dictionary<string, JsonElement>(StringComparer.OrdinalIgnoreCase) { [photoPath] = JsonSerializer.SerializeToElement(receipt) };
        try
        {
            customWrite(path, new Registry(1, records, receipts));
        }
        catch
        {
            InvalidateCache();
            BumpPathEpoch(canonicalPath);
            throw;
        }
    }

    private SafeStoreHandle OpenNativeStoreWithRecovery(string dir)
    {
        var fullDir = Path.GetFullPath(dir).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        var dataDir = Path.GetDirectoryName(fullDir)
            ?? throw new IOException($"Cannot resolve parent store directory for '{fullDir}'.");
        var dbPath = Path.Combine(fullDir, "edits.db");
        var dbExisted = File.Exists(dbPath);

        if (TryOpenNativeStore(dataDir, out var handle, out var errorMessage))
        {
            MigrateAndRecordQuarantine(handle);
            if (File.Exists(path) && !File.Exists(path + ".migrated") && IsNativeEditsDbEmpty(handle))
            {
                handle.Dispose();
                DeleteDbFilesIfPresent(dbPath);
                dbExisted = false;
                if (TryOpenNativeStore(dataDir, out handle, out errorMessage))
                {
                    MigrateAndRecordQuarantine(handle);
                    return handle;
                }
            }
            else
            {
                return handle;
            }
        }

        if (!dbExisted && File.Exists(path))
        {
            try
            {
                _ = ReadRegistryFromDisk();
            }
            catch (UnsupportedFutureRegistryException ex)
            {
                throw new InvalidDataException(ex.Message, ex);
            }
            catch (Exception error) when (error is JsonException or InvalidDataException)
            {
                _ = QuarantineCorruptRegistry(error);
                if (TryOpenNativeStore(dataDir, out handle, out errorMessage))
                {
                    MigrateAndRecordQuarantine(handle);
                    return handle;
                }
            }
        }

        throw new IOException(string.IsNullOrWhiteSpace(errorMessage) ? Loc.Text("本地记录损坏。") : errorMessage);
    }

    private static bool TryOpenNativeStore(string dataDir, out SafeStoreHandle handle, out string error)
    {
        handle = new SafeStoreHandle();
        var status = Native.sony2fuji_store_open(dataDir, Native.StorePlatformWindows, out var ptr);
        if (status == 0 && ptr != IntPtr.Zero)
        {
            handle.Set(ptr);
            error = string.Empty;
            return true;
        }
        error = ptr != IntPtr.Zero ? (Marshal.PtrToStringUTF8(Native.sony2fuji_store_last_error(ptr)) ?? string.Empty) : string.Empty;
        if (ptr != IntPtr.Zero) Native.sony2fuji_store_close(ptr);
        handle.Dispose();
        return false;
    }

    private void MigrateAndRecordQuarantine(SafeStoreHandle handle)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_store_migrate_legacy(handle.DangerousGetHandle(), ref blob);
        var reportJson = Native.ConsumeBlobUtf8(ref blob);
        if (st == 0 && !string.IsNullOrWhiteSpace(reportJson))
        {
            using var doc = JsonDocument.Parse(reportJson);
            if (doc.RootElement.TryGetProperty("quarantined_edits_path", out var q) && q.ValueKind == JsonValueKind.String)
                LastQuarantinedPath = q.GetString();
        }
    }

    private static bool IsNativeEditsDbEmpty(SafeStoreHandle handle)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_export_snapshot(handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != 0 || string.IsNullOrWhiteSpace(json))
            return false;
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var recordsEmpty = !root.TryGetProperty("records", out var r) || r.ValueKind != JsonValueKind.Object || !r.EnumerateObject().MoveNext();
        var deletedEmpty = !root.TryGetProperty("deleted", out var d) || d.ValueKind != JsonValueKind.Array || d.GetArrayLength() == 0;
        var unusableEmpty = !root.TryGetProperty("unusable", out var u) || u.ValueKind != JsonValueKind.Object || !u.EnumerateObject().MoveNext();
        var migEmpty = !root.TryGetProperty("processing_migrations", out var m) || m.ValueKind != JsonValueKind.Object || !m.EnumerateObject().MoveNext();
        var snapshotsEmpty = !root.TryGetProperty("snapshot_count", out var sc) || (sc.ValueKind == JsonValueKind.Number && sc.TryGetInt64(out var n) && n == 0);
        return recordsEmpty && deletedEmpty && unusableEmpty && migEmpty && snapshotsEmpty;
    }

    private static void DeleteDbFilesIfPresent(string dbPath)
    {
        foreach (var candidate in new[] { dbPath, dbPath + "-wal", dbPath + "-shm" })
        {
            if (File.Exists(candidate))
                File.Delete(candidate);
        }
    }

    private void UpdateWriteMarkersFromNative(SafeStoreHandle handle)
    {
        var stamp = notifyPath != null && File.Exists(notifyPath)
            ? captureStamp(Path.GetFullPath(notifyPath))
            : captureStamp(canonicalPath);
        ulong seq = 0;
        if (Native.sony2fuji_store_notify_sequence(handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var s) == 0)
            seq = s;
        lock (writeStampGate)
        {
            lastWriteStamp = stamp;
            lastNotifySequence = seq;
        }
    }

    internal bool HasExternalChangeSinceLastWrite(out PathStatStamp currentStamp)
    {
        var stampPath = (nativeDataDir != null && notifyPath != null && File.Exists(notifyPath))
            ? Path.GetFullPath(notifyPath)
            : canonicalPath;
        currentStamp = captureStamp(stampPath);
        lock (writeStampGate)
        {
            if (lastWriteStamp is not { } last || last != currentStamp)
                return true;
        }
        if (nativeDataDir != null && File.Exists(Path.Combine(directory, "edits.db")))
        {
            lock (nativeProcessGate!)
            {
                using var handle = OpenNativeHandle();
                if (Native.sony2fuji_store_notify_sequence(handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seq) == 0)
                {
                    lock (writeStampGate)
                    {
                        if (seq != lastNotifySequence) return true;
                    }
                }
            }
        }
        return false;
    }

    private string NativeStoreError(SafeStoreHandle handle, string fallback = "Native edit store operation failed.")
    {
        var msg = Marshal.PtrToStringUTF8(Native.sony2fuji_store_last_error(handle.DangerousGetHandle()));
        return string.IsNullOrWhiteSpace(msg) ? fallback : msg;
    }

    private OriginalIdentity? TryReadRegistryIdentity(string canonical)
    {
        try
        {
            if (customReadIdentity != null)
                return customReadIdentity(canonical);
            return OperatingSystem.IsWindows()
                ? WindowsFileIdentity.ReadCacheIdentity(canonical)
                : OriginalIdentity.Read(canonical);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or System.ComponentModel.Win32Exception)
        {
            return null;
        }
    }

    private static long CurrentPathEpoch(string canonical) => PathEpochs.GetValueOrDefault(canonical);

    private static long BumpPathEpoch(string canonical) =>
        PathEpochs.AddOrUpdate(canonical, 1, (_, previous) => previous + 1);

    private void InvalidateCache()
    {
        lock (cacheGate) cachedRegistry = null;
    }

    private void WriteAndCacheRegistry(Registry next)
    {
        var beforeStamp = captureStamp(canonicalPath);
        var beforeIdentity = beforeStamp.StatReliable && beforeStamp.Exists ? TryReadRegistryIdentity(canonicalPath) : null;
        try
        {
            write(path, next);
        }
        catch
        {
            InvalidateCache();
            BumpPathEpoch(canonicalPath);
            throw;
        }

        var nextEpoch = BumpPathEpoch(canonicalPath);
        var afterStamp = captureStamp(canonicalPath);
        lock (writeStampGate) lastWriteStamp = afterStamp;
        var afterIdentity = afterStamp.StatReliable && afterStamp.Exists ? TryReadRegistryIdentity(canonicalPath) : null;
        if (beforeStamp.StatReliable &&
            afterStamp.StatReliable &&
            afterStamp.Exists &&
            afterIdentity != null &&
            (afterStamp != beforeStamp || beforeIdentity == null || !afterIdentity.SameFile(beforeIdentity)))
        {
            lock (cacheGate) cachedRegistry = new(afterStamp, nextEpoch, afterIdentity, next);
        }
        else
        {
            InvalidateCache();
        }
    }

    private Registry ReadRegistry(bool forceDisk = false, bool holdingLock = false)
    {
        var currentStamp = captureStamp(canonicalPath);
        if (currentStamp.StatReliable && !currentStamp.Exists)
        {
            InvalidateCache();
            return new(1,new(StringComparer.OrdinalIgnoreCase));
        }

        var currentIdentity = currentStamp.StatReliable ? TryReadRegistryIdentity(canonicalPath) : null;
        var epoch = CurrentPathEpoch(canonicalPath);
        if (!forceDisk && currentStamp.StatReliable && currentIdentity != null)
        {
            lock (cacheGate)
            {
                if (cachedRegistry is {} cached &&
                    cached.Stamp == currentStamp &&
                    cached.Epoch == epoch &&
                    cached.Identity.SameFile(currentIdentity))
                    return cached.Registry;
            }
        }

        Interlocked.Increment(ref diskReadCount);
        Registry parsed;
        try
        {
            parsed = ReadRegistryFromDisk();
        }
        catch (UnsupportedFutureRegistryException ex)
        {
            InvalidateCache();
            throw new InvalidDataException(ex.Message, ex);
        }
        catch (Exception error) when (error is JsonException or InvalidDataException)
        {
            InvalidateCache();
            if (!holdingLock)
            {
                using (AcquireLock())
                {
                    return ReadRegistry(forceDisk: true, holdingLock: true);
                }
            }
            return QuarantineCorruptRegistry(error);
        }
        catch
        {
            InvalidateCache();
            throw;
        }

        var afterStamp = captureStamp(canonicalPath);
        var afterEpoch = CurrentPathEpoch(canonicalPath);
        var afterIdentity = afterStamp.StatReliable && afterStamp.Exists ? TryReadRegistryIdentity(canonicalPath) : null;
        if (currentStamp.StatReliable &&
            afterStamp.StatReliable &&
            afterStamp.Exists &&
            afterStamp == currentStamp &&
            afterEpoch == epoch &&
            currentIdentity != null &&
            afterIdentity != null &&
            afterIdentity.SameFile(currentIdentity))
        {
            lock (cacheGate) cachedRegistry = new(currentStamp, epoch, currentIdentity, parsed);
        }
        else
        {
            InvalidateCache();
        }
        return parsed;
    }

    private Registry QuarantineCorruptRegistry(Exception error)
    {
        if (!File.Exists(path))
        {
            InvalidateCache();
            BumpPathEpoch(canonicalPath);
            return new(1, new(StringComparer.OrdinalIgnoreCase));
        }
        var directory = Path.GetDirectoryName(path)!;
        var now = DateTime.UtcNow.ToString("yyyyMMdd-HHmmss");
        var baseName = $"edits.json.corrupt-{now}";
        var candidate = Path.Combine(directory, baseName);
        var suffix = 1;
        while (File.Exists(candidate) || Directory.Exists(candidate))
        {
            candidate = Path.Combine(directory, $"{baseName}-{suffix++}");
        }
        AtomicJson.Move(path, candidate);
        InvalidateCache();
        BumpPathEpoch(canonicalPath);
        LastQuarantinedPath = candidate;
        System.Diagnostics.Trace.TraceWarning(
            "RawLab edit store quarantined corrupt registry {0} ({1}: {2})", candidate, error.GetType().Name, error.Message);
        return new(1, new(StringComparer.OrdinalIgnoreCase));
    }

    private static bool HasDuplicateRootKeys(ReadOnlySpan<byte> utf8)
    {
        var reader = new Utf8JsonReader(utf8);
        if (!reader.Read() || reader.TokenType != JsonTokenType.StartObject) return false;
        var keys = new HashSet<string>(StringComparer.Ordinal);
        while (reader.Read())
        {
            if (reader.TokenType == JsonTokenType.EndObject) break;
            if (reader.TokenType == JsonTokenType.PropertyName)
            {
                var name = reader.GetString() ?? "";
                if (!keys.Add(name)) return true;
                reader.Skip();
            }
        }
        return false;
    }

    private Registry ReadRegistryFromDisk()
    {
        if (!File.Exists(path)) return new(1,new(StringComparer.OrdinalIgnoreCase));
        var bytes = AtomicJson.ReadBytes(path);
        var jsonMemory = bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF
            ? bytes.AsMemory(3)
            : bytes.AsMemory();
        using var document = JsonDocument.Parse(jsonMemory);
        var root = document.RootElement;
        if (root.ValueKind != JsonValueKind.Object || HasDuplicateRootKeys(jsonMemory.Span))
            throw new InvalidDataException(Loc.Text("本地记录损坏。"));
        if (!root.TryGetProperty("Version", out var versionElement) ||
            versionElement.ValueKind != JsonValueKind.Number ||
            !versionElement.TryGetInt64(out var version))
            throw new InvalidDataException(Loc.Text("本地记录损坏。"));
        if (version > 1) throw new UnsupportedFutureRegistryException(Loc.Text("无法读取此版本的调整记录。"));
        if (version != 1) throw new InvalidDataException(Loc.Text("本地记录损坏。"));
        if (!root.TryGetProperty("Records", out var recordsElement) || recordsElement.ValueKind != JsonValueKind.Object)
            throw new InvalidDataException(Loc.Text("本地记录损坏。"));
        var records = new Dictionary<string, JsonElement>(StringComparer.OrdinalIgnoreCase);
        foreach (var entry in recordsElement.EnumerateObject())
        {
            if (!records.TryAdd(entry.Name, entry.Value.Clone()))
                throw new InvalidDataException(Loc.Text("本地记录损坏。"));
        }
        Dictionary<string, JsonElement>? receipts = null;
        if (root.TryGetProperty("MigrationReceipts", out var receiptsElement) && receiptsElement.ValueKind != JsonValueKind.Null)
        {
            if (receiptsElement.ValueKind != JsonValueKind.Object)
                throw new InvalidDataException(Loc.Text("本地记录损坏。"));
            receipts = new(StringComparer.OrdinalIgnoreCase);
            foreach (var entry in receiptsElement.EnumerateObject())
            {
                if (!receipts.TryAdd(entry.Name, entry.Value.Clone()))
                    throw new InvalidDataException(Loc.Text("本地记录损坏。"));
            }
        }
        Dictionary<string, JsonElement>? unknownProperties = null;
        foreach (var entry in root.EnumerateObject())
        {
            if (entry.Name is "Version" or "Records" or "MigrationReceipts" or "Revisions") continue;
            unknownProperties ??= new(StringComparer.Ordinal);
            unknownProperties[entry.Name] = entry.Value.Clone();
        }
        return new(1, records, receipts) { UnknownProperties = unknownProperties };
    }

    private static bool IsCorruptEntryException(Exception error) => error is
        JsonException or
        InvalidDataException or
        ArgumentException or
        InvalidOperationException or
        IndexOutOfRangeException or
        KeyNotFoundException or
        NullReferenceException or
        FormatException or
        OverflowException or
        NotSupportedException;

    internal static SavedEdit ParseSavedEdit(JsonElement element)
    {
        try
        {
            var edit = element.Deserialize<SavedEdit>();
            if (edit?.Identity?.Path == null || edit.Settings == null)
                throw new UnusableEditRecordException(Loc.Text("调整记录无效，原有文件未被覆盖。"));
            _ = edit.Settings.Restore();
            return edit;
        }
        catch (UnusableEditRecordException) { throw; }
        catch (Exception error) when (IsCorruptEntryException(error))
        {
            var message = error is InvalidDataException ? error.Message : Loc.Text("调整记录无效，原有文件未被覆盖。");
            throw new UnusableEditRecordException(message, error);
        }
    }

    private static ProcessingMigrationReceipt? TryParseReceipt(JsonElement element, OriginalIdentity identity)
    {
        try
        {
            var receipt = element.Deserialize<ProcessingMigrationReceipt>();
            if (receipt?.Identity?.Path == null ||
                receipt.Before?.Identity?.Path == null || receipt.Before.Settings == null ||
                receipt.After?.Identity?.Path == null || receipt.After.Settings == null)
                return null;
            if (!receipt.IsKnownStatus || !receipt.IsValid || !receipt.Identity.SameFile(receipt.Before.Identity) ||
                !receipt.Identity.SameFile(receipt.After.Identity) || !receipt.Identity.SameFile(identity))
                return null;
            _ = receipt.Before.Settings.Restore();
            _ = receipt.After.Settings.Restore();
            return receipt.Copy();
        }
        catch (Exception error) when (IsCorruptEntryException(error))
        {
            return null;
        }
    }

    public SavedEdit? Find(string input)
    {
        return ReadState(input).Edit;
    }

    public PhotoEditState ReadState(string input) => ReadState(OriginalIdentity.Read(input));

    public PhotoEditState ReadState(OriginalIdentity identity)
    {
        ArgumentNullException.ThrowIfNull(identity);
        if (nativeDataDir != null)
            return ReadNativeStateCached(identity);
        return ReadRecord(ReadRegistry(), identity);
    }

    private PhotoEditState ParseNativeState(OriginalIdentity identity, string? json)
    {
        if (string.IsNullOrWhiteSpace(json))
            return new(identity, null);
        var edit = ParseNativeEntryToSavedEdit(json);
        return new(identity, edit != null && edit.Identity.SameFile(identity) ? edit.Copy() : null);
    }

    private string? ReadNativeEntryJson(SafeStoreHandle handle, string photoPath)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_get(handle.DangerousGetHandle(), photoPath, 0, out var found, ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != 0) throw new IOException(NativeStoreError(handle));
        return found == 0 || string.IsNullOrWhiteSpace(json) ? null : json;
    }

    private PhotoEditState ReadNativeStateCached(OriginalIdentity identity)
    {
        var lookupKey = AsciiLower(identity.Path);
        var stamp = CaptureNativeStoreStamp();
        if (stamp.Reliable)
        {
            CachedNativeIndex? snapshot;
            lock (cacheGate) snapshot = cachedNativeIndex;
            if (snapshot != null && snapshot.Stamp == stamp)
            {
                if (!snapshot.ActiveKeys.Contains(lookupKey))
                    return new(identity, null);
                if (snapshot.TryGetEntry(lookupKey, out var cachedJson))
                    return ParseNativeState(identity, cachedJson);
            }
        }

        string? fetchedJson = null;
        var hasMatchingKey = true;
        lock (nativeProcessGate!)
        {
            var beforeOpenStamp = CaptureNativeStoreStamp();
            CachedNativeIndex? activeIndex = null;
            if (beforeOpenStamp.Reliable)
            {
                lock (cacheGate)
                {
                    if (cachedNativeIndex != null && cachedNativeIndex.Stamp == beforeOpenStamp)
                        activeIndex = cachedNativeIndex;
                }
                if (activeIndex != null)
                {
                    if (!activeIndex.ActiveKeys.Contains(lookupKey))
                        return new(identity, null);
                    if (activeIndex.TryGetEntry(lookupKey, out var cachedJson))
                        return ParseNativeState(identity, cachedJson);
                }
            }

            HashSet<string>? loadedKeys = null;
            using (var handle = OpenNativeHandle())
            {
                if (activeIndex == null)
                {
                    loadedKeys = ReadNativeActiveKeysLocked(handle);
                    hasMatchingKey = loadedKeys.Contains(lookupKey);
                }
                if (hasMatchingKey)
                    fetchedJson = ReadNativeEntryJson(handle, identity.Path);
            }

            var afterCloseStamp = CaptureNativeStoreStamp();
            if (beforeOpenStamp.Reliable && afterCloseStamp.Reliable && beforeOpenStamp == afterCloseStamp)
            {
                if (activeIndex == null && loadedKeys != null)
                {
                    activeIndex = new CachedNativeIndex(afterCloseStamp, loadedKeys);
                    if (hasMatchingKey)
                        activeIndex.SetEntry(lookupKey, fetchedJson);
                    lock (cacheGate) cachedNativeIndex = activeIndex;
                }
                else if (activeIndex != null && afterCloseStamp == activeIndex.Stamp)
                {
                    activeIndex.SetEntry(lookupKey, fetchedJson);
                }
                else
                {
                    InvalidateNativeCache();
                }
            }
            else
            {
                InvalidateNativeCache();
            }
        }
        return hasMatchingKey ? ParseNativeState(identity, fetchedJson) : new(identity, null);
    }

    public IReadOnlyList<PhotoEditState> ReadStates(IEnumerable<string> inputs)
    {
        ArgumentNullException.ThrowIfNull(inputs);
        var paths = inputs as IReadOnlyList<string> ?? inputs.ToArray();
        if (paths.Count == 0) return [];
        var identities = new OriginalIdentity[paths.Count];
        for (var i = 0; i < paths.Count; i++)
            identities[i] = OriginalIdentity.Read(paths[i]);
        if (nativeDataDir != null)
        {
            var nativeStates = new PhotoEditState[identities.Length];
            for (var i = 0; i < identities.Length; i++)
                nativeStates[i] = ReadNativeStateCached(identities[i]);
            return nativeStates;
        }
        var registry = ReadRegistry();
        var states = new PhotoEditState[identities.Length];
        for (var i = 0; i < identities.Length; i++)
            states[i] = ReadRecord(registry, identities[i]);
        return states;
    }

    private PhotoEditState ReadNativeState(SafeStoreHandle handle, OriginalIdentity identity) =>
        ParseNativeState(identity, ReadNativeEntryJson(handle, identity.Path));

    internal static SavedEdit? ParseNativeEntryToSavedEdit(string entryJson)
    {
        using var doc = JsonDocument.Parse(entryJson);
        var root = doc.RootElement;
        if (root.TryGetProperty("is_unusable", out var unusable) && unusable.ValueKind == JsonValueKind.True)
            throw new UnusableEditRecordException(Loc.Text("调整记录无效，原有文件未被覆盖。"));
        if (root.TryGetProperty("deleted_tombstone", out var deleted) && deleted.ValueKind == JsonValueKind.True)
            return null;

        if (root.TryGetProperty("unknown_slices", out var unknown) && unknown.ValueKind == JsonValueKind.Object &&
            unknown.TryGetProperty("raw_bridge_slice", out var bridge) && bridge.ValueKind == JsonValueKind.String)
        {
            var rawSlice = bridge.GetString();
            if (!string.IsNullOrWhiteSpace(rawSlice))
            {
                using var sliceDoc = JsonDocument.Parse(rawSlice);
                return ParseSavedEdit(sliceDoc.RootElement);
            }
        }

        var winRecord = BuildWindowsSavedEditJsonFromNativeRow(root);
        return ParseSavedEdit(winRecord);
    }

    internal static JsonElement BuildWindowsSavedEditJsonFromNativeState(JsonElement stateEl, OriginalIdentity identity)
    {
        ArgumentNullException.ThrowIfNull(identity);
        var wrapped = new Dictionary<string, object?>
        {
            ["identity"] = identity,
            ["state"] = stateEl.Clone()
        };
        var row = JsonSerializer.SerializeToElement(wrapped);
        return BuildWindowsSavedEditJsonFromNativeRow(row);
    }

    private static JsonElement BuildWindowsSavedEditJsonFromNativeRow(JsonElement row)
    {
        var winId = new Dictionary<string, object?>();
        if (row.TryGetProperty("identity", out var idEl) && idEl.ValueKind == JsonValueKind.Object)
        {
            if (idEl.TryGetProperty("Path", out _) || idEl.TryGetProperty("Length", out _))
            {
                foreach (var prop in idEl.EnumerateObject())
                    winId[prop.Name] = prop.Value.Clone();
            }
            else
            {
                if (idEl.TryGetProperty("path", out var p)) winId["Path"] = p.Clone();
                if (idEl.TryGetProperty("size", out var s)) winId["Length"] = s.Clone();
                if (idEl.TryGetProperty("modified", out var m)) winId["Modified"] = m.Clone();
                if (idEl.TryGetProperty("created", out var c)) winId["Created"] = c.Clone();
                if (idEl.TryGetProperty("fileId", out var fid)) winId["FileID"] = fid.Clone();
            }
        }

        string? look = null;
        var winSettings = new Dictionary<string, object?>();
        if (row.TryGetProperty("state", out var stateEl) && stateEl.ValueKind == JsonValueKind.Object)
        {
            if (stateEl.TryGetProperty("filmID", out var film) && film.ValueKind == JsonValueKind.String)
            {
                var fv = film.GetString();
                if (!string.IsNullOrEmpty(fv)) look = fv;
            }
            if (stateEl.TryGetProperty("settings", out var sEl) && sEl.ValueKind == JsonValueKind.Object)
            {
                if (sEl.TryGetProperty("SettingsVersion", out _) || sEl.TryGetProperty("Values", out _))
                {
                    foreach (var prop in sEl.EnumerateObject())
                        winSettings[prop.Name] = prop.Value.Clone();
                }
                else
                {
                    double Num(string k, double fb) => sEl.TryGetProperty(k, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetDouble() : fb;
                    winSettings["SettingsVersion"] = 2;
                    winSettings["Values"] = new[]
                    {
                        Num("strength", 1.0), Num("exposure", 0.0), Num("temperature", 6500.0), Num("tint", 0.0),
                        Num("contrast", 1.0), Num("highlights", 0.0), Num("shadows", 0.0), Num("toneCurve", 0.0),
                        Num("saturation", 1.0), Num("sharpening", 0.0)
                    };
                    var expMode = 0;
                    if (sEl.TryGetProperty("exposureMode", out var emEl) && emEl.ValueKind == JsonValueKind.String)
                        expMode = emEl.GetString() switch { "preview" => 1, "sensor" => 2, _ => 0 };
                    winSettings["ExposureMode"] = expMode;
                    var camWb = true;
                    if (sEl.TryGetProperty("whiteBalanceMode", out var wbEl) && wbEl.ValueKind == JsonValueKind.String)
                        camWb = wbEl.GetString() != "custom";
                    winSettings["CameraWhiteBalance"] = camWb;

                    if (stateEl.TryGetProperty("masterRecipeID", out var mr)) winSettings["MasterRecipeID"] = mr.Clone();
                    else if (sEl.TryGetProperty("masterRecipeID", out var mr2)) winSettings["MasterRecipeID"] = mr2.Clone();
                    if (sEl.TryGetProperty("masterRecipeSettingsVersion", out var mrsv)) winSettings["MasterRecipeSettingsVersion"] = mrsv.Clone();
                    if (sEl.TryGetProperty("processing", out var pr)) winSettings["Processing"] = pr.Clone();
                    if (sEl.TryGetProperty("rawDetail", out var rd)) winSettings["RawDetail"] = rd.Clone();
                    if (sEl.TryGetProperty("inputProfile", out var ip) && ip.ValueKind == JsonValueKind.Object) winSettings["InputProfile"] = ip.Clone();
                    if (sEl.TryGetProperty("x3fMode", out var xm)) winSettings["X3fMode"] = xm.Clone();
                    if (sEl.TryGetProperty("aiDenoiseEnabled", out var ade)) winSettings["AIDenoiseEnabled"] = ade.Clone();
                    if (sEl.TryGetProperty("aiDenoiseBlend", out var adb)) winSettings["AIDenoiseBlend"] = adb.Clone();
                    if (sEl.TryGetProperty("aiDenoiseMode", out var adm)) winSettings["AIDenoiseMode"] = adm.Clone();
                    if (sEl.TryGetProperty("hdrCameraAI", out var hca)) winSettings["hdrCameraAI"] = hca.Clone();
                    if (sEl.TryGetProperty("chromaNoiseReduction", out var cnr)) winSettings["DisplayChromaDenoise"] = cnr.Clone();
                    if (sEl.TryGetProperty("proRAWDecodeVersion", out var pdv)) winSettings["ProRAWDecodeVersion"] = pdv.Clone();

                    if (sEl.TryGetProperty("asShotWhiteBalance", out var asw) && asw.ValueKind == JsonValueKind.Object)
                    {
                        if (asw.TryGetProperty("temperature", out var at)) winSettings["AsShotTemperature"] = at.Clone();
                        if (asw.TryGetProperty("tint", out var ati)) winSettings["AsShotTint"] = ati.Clone();
                    }
                    if (sEl.TryGetProperty("waveletNoiseReduction", out var wav) && wav.ValueKind == JsonValueKind.Object)
                    {
                        winSettings["Denoise"] = new
                        {
                            Enabled = wav.TryGetProperty("enabled", out var en) && en.ValueKind == JsonValueKind.True,
                            Luma = wav.TryGetProperty("luma", out var lu) ? lu.GetDouble() : 0.0,
                            Chroma = wav.TryGetProperty("chroma", out var ch) ? ch.GetDouble() : 46.0,
                            Coarse = wav.TryGetProperty("coarse", out var co) ? co.GetDouble() : 50.0
                        };
                    }
                    if (sEl.TryGetProperty("toneControls", out var tc) && tc.ValueKind == JsonValueKind.Object)
                    {
                        winSettings["ToneControls"] = new
                        {
                            BlackPoint = tc.TryGetProperty("blackPoint", out var bp) ? bp.GetDouble() : 0.0,
                            WhitePoint = tc.TryGetProperty("whitePoint", out var wp) ? wp.GetDouble() : 0.0,
                            Vibrance = tc.TryGetProperty("vibrance", out var vb) ? vb.GetDouble() : 0.0
                        };
                    }
                    if (sEl.TryGetProperty("atmosphere", out var atm) && atm.ValueKind == JsonValueKind.Object)
                    {
                        var atmDict = new Dictionary<string, object?>
                        {
                            ["Clarity"] = atm.TryGetProperty("clarity", out var cl) ? cl.GetDouble() : 0.0,
                            ["Dehaze"] = atm.TryGetProperty("dehaze", out var dh) ? dh.GetDouble() : 0.0
                        };
                        if (atm.TryGetProperty("texture", out var tx)) atmDict["Texture"] = tx.GetDouble();
                        winSettings["Atmosphere"] = atmDict;
                    }
                    if (sEl.TryGetProperty("photoEffects", out var fx) && fx.ValueKind == JsonValueKind.Object)
                    {
                        var fxDict = new Dictionary<string, object?>
                        {
                            ["VignetteAmount"] = fx.TryGetProperty("vignetteAmount", out var va) ? va.GetDouble() : 0.0,
                            ["VignetteMidpoint"] = fx.TryGetProperty("vignetteMidpoint", out var vm) ? vm.GetDouble() : 50.0,
                            ["VignetteRoundness"] = fx.TryGetProperty("vignetteRoundness", out var vr) ? vr.GetDouble() : 0.0,
                            ["VignetteFeather"] = fx.TryGetProperty("vignetteFeather", out var vf) ? vf.GetDouble() : 50.0,
                            ["VignetteHighlights"] = fx.TryGetProperty("vignetteHighlights", out var vh) ? vh.GetDouble() : 0.0,
                            ["GrainAmount"] = fx.TryGetProperty("grainAmount", out var ga) ? ga.GetDouble() : 0.0,
                            ["GrainSize"] = fx.TryGetProperty("grainSize", out var gs) ? gs.GetDouble() : 25.0,
                            ["GrainRoughness"] = fx.TryGetProperty("grainRoughness", out var gr) ? gr.GetDouble() : 50.0
                        };
                        if (fx.TryGetProperty("grainToneCurve", out var gtc)) fxDict["GrainToneCurve"] = gtc.Clone();
                        if (fx.TryGetProperty("grainFormatPreset", out var gfp)) fxDict["GrainFormatPreset"] = gfp.Clone();
                        winSettings["Effects"] = fxDict;
                    }
                    if (sEl.TryGetProperty("lensCorrection", out var lc) && lc.ValueKind == JsonValueKind.Object)
                    {
                        var lcDict = new Dictionary<string, object?>
                        {
                            ["Distortion"] = lc.TryGetProperty("distortion", out var d) && d.ValueKind == JsonValueKind.True,
                            ["Tca"] = lc.TryGetProperty("tca", out var t) && t.ValueKind == JsonValueKind.True,
                            ["Vignetting"] = lc.TryGetProperty("vignetting", out var v) && v.ValueKind == JsonValueKind.True,
                            ["AutoCrop"] = !lc.TryGetProperty("autoCrop", out var ac) || ac.ValueKind == JsonValueKind.True,
                            ["Manual"] = lc.TryGetProperty("mode", out var md) && md.GetString() == "manual",
                            ["ProfileId"] = lc.TryGetProperty("profileID", out var pid) ? pid.Clone()
                                : (lc.TryGetProperty("profileId", out var pid2) ? pid2.Clone() : null)
                        };
                        if (lc.TryGetProperty("defringePurpleAmount", out var dpa)) lcDict["DefringePurpleAmount"] = dpa.Clone();
                        if (lc.TryGetProperty("defringePurpleHue", out var dph)) lcDict["DefringePurpleHue"] = dph.Clone();
                        if (lc.TryGetProperty("defringeGreenAmount", out var dga)) lcDict["DefringeGreenAmount"] = dga.Clone();
                        if (lc.TryGetProperty("defringeGreenHue", out var dgh)) lcDict["DefringeGreenHue"] = dgh.Clone();
                        winSettings["Lens"] = lcDict;
                    }
                    if (sEl.TryGetProperty("geometry", out var g) && g.ValueKind == JsonValueKind.Object)
                    {
                        winSettings["Geometry"] = new
                        {
                            CropX = g.TryGetProperty("cropX", out var cx) ? cx.GetDouble() : 0.0,
                            CropY = g.TryGetProperty("cropY", out var cy) ? cy.GetDouble() : 0.0,
                            CropWidth = g.TryGetProperty("cropWidth", out var cw) ? cw.GetDouble() : 1.0,
                            CropHeight = g.TryGetProperty("cropHeight", out var ch) ? ch.GetDouble() : 1.0,
                            QuarterTurns = g.TryGetProperty("quarterTurns", out var qt) ? qt.GetInt32() : 0,
                            FlipHorizontal = g.TryGetProperty("flipHorizontal", out var fh) && fh.ValueKind == JsonValueKind.True,
                            FlipVertical = g.TryGetProperty("flipVertical", out var fv) && fv.ValueKind == JsonValueKind.True,
                            StraightenDegrees = g.TryGetProperty("straightenDegrees", out var sd) ? sd.GetDouble() : 0.0,
                            PerspectiveHorizontal = g.TryGetProperty("perspectiveHorizontal", out var ph) ? ph.GetDouble() : 0.0,
                            PerspectiveVertical = g.TryGetProperty("perspectiveVertical", out var pv) ? pv.GetDouble() : 0.0
                        };
                    }
                    if (sEl.TryGetProperty("hsl", out var h) && h.ValueKind == JsonValueKind.Object &&
                        h.TryGetProperty("hue", out var hh) && h.TryGetProperty("saturation", out var hs) && h.TryGetProperty("lightness", out var hl))
                    {
                        var arr = new List<double>(24);
                        foreach (var item in hh.EnumerateArray()) arr.Add(item.GetDouble());
                        foreach (var item in hs.EnumerateArray()) arr.Add(item.GetDouble());
                        foreach (var item in hl.EnumerateArray()) arr.Add(item.GetDouble());
                        winSettings["Hsl"] = new { Values = arr };
                    }
                    if (sEl.TryGetProperty("toneCurveConfig", out var tcc)) winSettings["Curve"] = tcc.Clone();
                    if (sEl.TryGetProperty("colorGrading", out var cg) && cg.ValueKind == JsonValueKind.Object)
                    {
                        object WheelDict(JsonElement w) => new
                        {
                            Hue = w.TryGetProperty("hue", out var wh) ? wh.GetDouble() : 0.0,
                            Saturation = w.TryGetProperty("saturation", out var ws) ? ws.GetDouble() : 0.0,
                            Luminance = w.TryGetProperty("luminance", out var wl) ? wl.GetDouble() : 0.0
                        };
                        var cgDict = new Dictionary<string, object?>();
                        if (cg.TryGetProperty("shadows", out var cgs)) cgDict["Shadows"] = WheelDict(cgs);
                        if (cg.TryGetProperty("midtones", out var cgm)) cgDict["Midtones"] = WheelDict(cgm);
                        if (cg.TryGetProperty("highlights", out var cgh)) cgDict["Highlights"] = WheelDict(cgh);
                        if (cg.TryGetProperty("global", out var cgg)) cgDict["Global"] = WheelDict(cgg);
                        if (cg.TryGetProperty("blending", out var cgb)) cgDict["Blending"] = cgb.Clone();
                        if (cg.TryGetProperty("balance", out var cgba)) cgDict["Balance"] = cgba.Clone();
                        winSettings["ColorGrading"] = cgDict;
                    }
                    if (sEl.TryGetProperty("cameraCalibration", out var cc)) winSettings["CameraCalibration"] = cc.Clone();
                    if (sEl.TryGetProperty("pointColor", out var pc)) winSettings["PointColor"] = pc.Clone();
                    if (sEl.TryGetProperty("selectiveColor", out var sc)) winSettings["SelectiveColor"] = sc.Clone();
                    if (sEl.TryGetProperty("bwMixer", out var bw)) winSettings["BwMixer"] = bw.Clone();
                    if (sEl.TryGetProperty("sharpenV2", out var sv2)) winSettings["SharpenV2"] = sv2.Clone();
                    if (sEl.TryGetProperty("filmOptics", out var fo)) winSettings["FilmOptics"] = fo.Clone();
                    if (sEl.TryGetProperty("opticalDiffusion", out var od)) winSettings["OpticalDiffusion"] = od.Clone();
                    if (sEl.TryGetProperty("filmEmulsion", out var fe)) winSettings["FilmEmulsion"] = fe.Clone();
                    if (sEl.TryGetProperty("localMasks", out var lm) || sEl.TryGetProperty("local_masks", out lm)) winSettings["LocalMasks"] = lm.Clone();
                    if (sEl.TryGetProperty("spotHeal", out var sh) || sEl.TryGetProperty("spot_heal", out sh)) winSettings["SpotHeal"] = sh.Clone();
                    if (sEl.TryGetProperty("hdr", out var hd)) winSettings["HDR"] = hd.Clone();
                }
            }
        }
        if (row.TryGetProperty("unknown_slices", out var unk) && unk.ValueKind == JsonValueKind.Object &&
            unk.TryGetProperty("settings", out var unkSet) && unkSet.ValueKind == JsonValueKind.Object)
        {
            foreach (var prop in unkSet.EnumerateObject())
                winSettings.TryAdd(prop.Name, prop.Value.Clone());
        }
        return JsonSerializer.SerializeToElement(new { Identity = winId, Settings = winSettings, Look = look });
    }
    private static readonly HashSet<string> KnownSavedEditKeys = new(StringComparer.Ordinal)
    {
        "Identity", "Settings", "Look"
    };

    internal static readonly HashSet<string> KnownSnapshotKeys = new(
        typeof(AdjustmentSnapshot).GetProperties().Select(p => p.Name)
            .Concat(["SchemaVersion", "schemaVersion", "schema_version"]),
        StringComparer.Ordinal);

    private static JsonElement MergePreservedUnknownProperties(JsonElement serialized, JsonElement previousRaw)
    {
        if (serialized.ValueKind != JsonValueKind.Object || previousRaw.ValueKind != JsonValueKind.Object)
            return serialized;
        var rootNode = System.Text.Json.Nodes.JsonNode.Parse(serialized.GetRawText())!.AsObject();
        var changed = false;
        foreach (var prop in previousRaw.EnumerateObject())
        {
            if (KnownSavedEditKeys.Contains(prop.Name) || rootNode.ContainsKey(prop.Name)) continue;
            rootNode[prop.Name] = System.Text.Json.Nodes.JsonNode.Parse(prop.Value.GetRawText());
            changed = true;
        }
        if (previousRaw.TryGetProperty("Settings", out var prevSettings) && prevSettings.ValueKind == JsonValueKind.Object &&
            rootNode["Settings"] is System.Text.Json.Nodes.JsonObject nextSettings)
        {
            foreach (var prop in prevSettings.EnumerateObject())
            {
                if (KnownSnapshotKeys.Contains(prop.Name) || nextSettings.ContainsKey(prop.Name)) continue;
                nextSettings[prop.Name] = System.Text.Json.Nodes.JsonNode.Parse(prop.Value.GetRawText());
                changed = true;
            }
        }
        return changed ? JsonSerializer.SerializeToElement(rootNode) : serialized;
    }

    private static PhotoEditState ReadRecord(Registry registry,OriginalIdentity identity) => new(identity,
        registry.Records.TryGetValue(identity.Path,out var raw) && ParseSavedEdit(raw) is var edit && edit.Identity.SameFile(identity) ? edit.Copy() : null);

    public PhotoEditState SaveState(OriginalIdentity identity,SavedEdit? edit,bool clearMigrationReceipt = false,
        PhotoEditState? expectedCurrent = null)
    {
        if(edit!=null) {_=edit.Settings.Restore();if(!edit.Identity.SameFile(identity))throw new PhotoChangedException();}
        if(expectedCurrent!=null && !expectedCurrent.Identity.SameFile(identity))throw new PhotoChangedException();
        if (nativeDataDir != null)
            return SaveStateNative(identity, edit, clearMigrationReceipt, expectedCurrent);
        PhotoEditState saved;
        using (AcquireLock()) {
            var registry=ReadRegistry(forceDisk:true, holdingLock:true);identity.RequireCurrent();
            var current=ReadRecord(registry,identity);
            if(expectedCurrent!=null && !current.SameAs(expectedCurrent))throw new AdjustmentOperationExpiredException();
            var recordUnchanged=SavedEdit.Same(current.Edit,edit);
            var records=new Dictionary<string,JsonElement>(registry.Records,StringComparer.OrdinalIgnoreCase);
            var receipts=registry.MigrationReceipts == null
                ? null : new Dictionary<string,JsonElement>(registry.MigrationReceipts,StringComparer.OrdinalIgnoreCase);
            var receiptRemoved=(clearMigrationReceipt || edit==null) && receipts?.Remove(identity.Path)==true;
            if(receipts is {Count:0})receipts=null;
            if(recordUnchanged && !receiptRemoved)return current;
            if(!recordUnchanged)
            {
                if(edit==null)records.Remove(identity.Path);
                else
                {
                    var serialized = JsonSerializer.SerializeToElement(edit.Copy());
                    if (records.TryGetValue(identity.Path, out var previousRaw))
                        serialized = MergePreservedUnknownProperties(serialized, previousRaw);
                    records[identity.Path] = serialized;
                }
            }
            WriteAndCacheRegistry(new Registry(1, records, receipts) { UnknownProperties = registry.UnknownProperties });
            saved=new(identity,edit?.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    private PhotoEditState SaveStateNative(OriginalIdentity identity, SavedEdit? edit, bool clearMigrationReceipt, PhotoEditState? expectedCurrent)
    {
        PhotoEditState saved;
        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            identity.RequireCurrent();
            var current = ReadNativeState(storeHandle, identity);
            if (expectedCurrent != null && !current.SameAs(expectedCurrent))
                throw new AdjustmentOperationExpiredException();
            var recordUnchanged = SavedEdit.Same(current.Edit, edit);
            var hasReceipt = ReadProcessingMigrationNative(storeHandle, identity.Path) != null;
            var shouldClearReceipt = (clearMigrationReceipt || edit == null) && hasReceipt;
            if (recordUnchanged && !shouldClearReceipt)
                return current;

            InvokeCustomWriteHook(identity.Path, edit);
            var handle = storeHandle.DangerousGetHandle();
            if (edit == null)
            {
                var st = Native.sony2fuji_edits_delete(handle, identity.Path, 0, 1);
                if (st != 0) throw new IOException(NativeStoreError(storeHandle));
            }
            else
            {
                if (clearMigrationReceipt && hasReceipt)
                {
                    var delSt = Native.sony2fuji_edits_delete(handle, identity.Path, 0, 1);
                    if (delSt != 0) throw new IOException(NativeStoreError(storeHandle));
                }
                var recordJson = JsonSerializer.Serialize(edit.Copy());
                var st = Native.sony2fuji_edits_upsert(handle, identity.Path, recordJson);
                if (st != 0) throw new IOException(NativeStoreError(storeHandle));
            }
            InvalidateNativeCache();
            BumpPathEpoch(canonicalPath);
            UpdateWriteMarkersFromNative(storeHandle);
            saved = new(identity, edit?.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    public PhotoEditState ResetToUnmodified(string input)
    {
        var identity = OriginalIdentity.Read(input);
        if (nativeDataDir != null)
        {
            PhotoEditState clearedNative;
            bool changedNative;
            lock (nativeProcessGate!)
            {
                using var storeHandle = OpenNativeHandle();
                identity.RequireCurrent();
                var current = ReadNativeState(storeHandle, identity);
                var hasMig = ReadProcessingMigrationNative(storeHandle, identity.Path) != null;
                changedNative = current.Edit != null || hasMig;
                if (changedNative)
                {
                    InvokeCustomWriteHook(identity.Path);
                    var st = Native.sony2fuji_edits_delete(storeHandle.DangerousGetHandle(), identity.Path, 0, 1);
                    if (st != 0) throw new IOException(NativeStoreError(storeHandle));
                    InvalidateNativeCache();
                    BumpPathEpoch(canonicalPath);
                    UpdateWriteMarkersFromNative(storeHandle);
                }
                clearedNative = new(identity, null);
            }
            if (changedNative) NotifyChanged(clearedNative);
            return clearedNative;
        }
        PhotoEditState cleared;
        var changed = false;
        using (AcquireLock()) {
            var registry=ReadRegistry(forceDisk:true, holdingLock:true);identity.RequireCurrent();
            var records=new Dictionary<string,JsonElement>(registry.Records,StringComparer.OrdinalIgnoreCase);
            var receipts=registry.MigrationReceipts == null
                ? null : new Dictionary<string,JsonElement>(registry.MigrationReceipts,StringComparer.OrdinalIgnoreCase);
            changed |= records.Remove(identity.Path);
            if(receipts != null)
            {
                changed |= receipts.Remove(identity.Path);
                if(receipts.Count == 0)receipts = null;
            }
            if(changed)WriteAndCacheRegistry(new Registry(1,records,receipts) { UnknownProperties = registry.UnknownProperties });
            cleared=new(identity,null);
        }
        if(changed)NotifyChanged(cleared);
        return cleared;
    }

    public ProcessingMigrationReceipt? ReadProcessingMigration(string input)
    {
        var identity = OriginalIdentity.Read(input);
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var handle = OpenNativeHandle();
                return ReadProcessingMigrationNative(handle, identity);
            }
        }
        var registry = ReadRegistry();
        return registry.MigrationReceipts != null && registry.MigrationReceipts.TryGetValue(identity.Path,out var raw)
            ? TryParseReceipt(raw,identity) : null;
    }

    private ProcessingMigrationReceipt? ReadProcessingMigrationNative(SafeStoreHandle storeHandle, string inputPath) =>
        ReadProcessingMigrationNative(storeHandle, OriginalIdentity.Read(inputPath));

    private ProcessingMigrationReceipt? ReadProcessingMigrationNative(SafeStoreHandle storeHandle, OriginalIdentity identity)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_get_migration(storeHandle.DangerousGetHandle(), identity.Path, out var found, ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != 0) throw new IOException(NativeStoreError(storeHandle));
        if (found == 0 || string.IsNullOrWhiteSpace(json)) return null;
        using var doc = JsonDocument.Parse(json);
        return TryParseReceipt(doc.RootElement, identity);
    }

    public PhotoEditState CommitProcessingMigration(OriginalIdentity expectedIdentity, SavedEdit expectedBefore,
        SavedEdit candidate, string status)
    {
        if (!expectedIdentity.SameFile(expectedBefore.Identity) || !expectedIdentity.SameFile(candidate.Identity) ||
            status is not (ProcessingMigrationReceipt.Migrated or ProcessingMigrationReceipt.Kept) ||
            expectedBefore.Settings.Processing.Version is not (1 or 2))
            throw new InvalidDataException(Loc.Text("调整记录无效，原有文件未被覆盖。"));
        if (status == ProcessingMigrationReceipt.Migrated &&
            candidate.Settings.Processing.Version != ProcessingMigrationReceipt.PolicyV1Target)
            throw new InvalidDataException(Loc.Text("调整记录无效，原有文件未被覆盖。"));
        if (status == ProcessingMigrationReceipt.Kept && !candidate.SameAs(expectedBefore))
            throw new InvalidDataException(Loc.Text("调整记录无效，原有文件未被覆盖。"));
        _ = expectedBefore.Settings.Restore(); _ = candidate.Settings.Restore();
        if (nativeDataDir != null)
        {
            PhotoEditState savedNative;
            lock (nativeProcessGate!)
            {
                using var storeHandle = OpenNativeHandle();
                expectedIdentity.RequireCurrent();
                var current = ReadNativeState(storeHandle, expectedIdentity);
                if (!current.SameAs(new PhotoEditState(expectedIdentity, expectedBefore)))
                    throw new AdjustmentOperationExpiredException();
                var previous = ReadProcessingMigrationNative(storeHandle, expectedIdentity);
                if (previous != null && !ProcessingMigration.ShouldAttempt(expectedBefore, previous))
                    throw new AdjustmentOperationExpiredException();
                var receipt = new ProcessingMigrationReceipt(expectedIdentity, expectedBefore.Copy(), candidate.Copy(), status);
                InvokeCustomWriteHook(expectedIdentity.Path, candidate, receipt);
                var handle = storeHandle.DangerousGetHandle();
                var upEdit = Native.sony2fuji_edits_upsert(handle, expectedIdentity.Path, JsonSerializer.Serialize(candidate.Copy()));
                if (upEdit != 0) throw new IOException(NativeStoreError(storeHandle));
                var upMig = Native.sony2fuji_edits_upsert_migration(handle, expectedIdentity.Path, JsonSerializer.Serialize(receipt));
                if (upMig != 0) throw new IOException(NativeStoreError(storeHandle));
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
                savedNative = new(expectedIdentity, candidate.Copy());
            }
            NotifyChanged(savedNative);
            return savedNative;
        }
        PhotoEditState saved;
        using (AcquireLock()) {
        var registry=ReadRegistry(forceDisk:true, holdingLock:true);expectedIdentity.RequireCurrent();
        var current=ReadRecord(registry,expectedIdentity);
        if (!current.SameAs(new PhotoEditState(expectedIdentity,expectedBefore)))
            throw new AdjustmentOperationExpiredException();
        if (registry.MigrationReceipts != null && registry.MigrationReceipts.TryGetValue(expectedIdentity.Path, out var rawPrevious) &&
            TryParseReceipt(rawPrevious, expectedIdentity) is { } previous && !ProcessingMigration.ShouldAttempt(expectedBefore, previous))
            throw new AdjustmentOperationExpiredException();
        var records=new Dictionary<string,JsonElement>(registry.Records,StringComparer.OrdinalIgnoreCase);
        var receipts=registry.MigrationReceipts == null
            ? new Dictionary<string,JsonElement>(StringComparer.OrdinalIgnoreCase)
            : new Dictionary<string,JsonElement>(registry.MigrationReceipts,StringComparer.OrdinalIgnoreCase);
        var receipt=new ProcessingMigrationReceipt(expectedIdentity,expectedBefore.Copy(),candidate.Copy(),status);
        var serializedMig = JsonSerializer.SerializeToElement(candidate.Copy());
        if (records.TryGetValue(expectedIdentity.Path, out var prevMigRaw))
            serializedMig = MergePreservedUnknownProperties(serializedMig, prevMigRaw);
        records[expectedIdentity.Path] = serializedMig;
        receipts[expectedIdentity.Path]=JsonSerializer.SerializeToElement(receipt);
        WriteAndCacheRegistry(new Registry(1,records,receipts) { UnknownProperties = registry.UnknownProperties });
        saved=new(expectedIdentity,candidate.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    public PhotoEditState RollbackProcessingMigration(OriginalIdentity identity, PhotoEditState expectedCurrent)
    {
        if (!identity.SameFile(expectedCurrent.Identity)) throw new PhotoChangedException();
        if (nativeDataDir != null)
        {
            PhotoEditState savedNative;
            lock (nativeProcessGate!)
            {
                using var storeHandle = OpenNativeHandle();
                identity.RequireCurrent();
                var receipt = ReadProcessingMigrationNative(storeHandle, identity);
                if (receipt is not { Status: ProcessingMigrationReceipt.Migrated })
                    throw new AdjustmentOperationExpiredException();
                var current = ReadNativeState(storeHandle, identity);
                if (!current.SameAs(expectedCurrent)) throw new AdjustmentOperationExpiredException();
                var handle = storeHandle.DangerousGetHandle();
                var rolled = receipt with { Status = ProcessingMigrationReceipt.RolledBack };
                InvokeCustomWriteHook(identity.Path, receipt.Before, rolled);
                var upEdit = Native.sony2fuji_edits_upsert(handle, identity.Path, JsonSerializer.Serialize(receipt.Before.Copy()));
                if (upEdit != 0) throw new IOException(NativeStoreError(storeHandle));
                var upMig = Native.sony2fuji_edits_upsert_migration(handle, identity.Path, JsonSerializer.Serialize(rolled));
                if (upMig != 0) throw new IOException(NativeStoreError(storeHandle));
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
                savedNative = new(identity, receipt.Before.Copy());
            }
            NotifyChanged(savedNative);
            return savedNative;
        }
        PhotoEditState saved;
        using (AcquireLock()) {
        var registry=ReadRegistry(forceDisk:true, holdingLock:true);identity.RequireCurrent();
        var storedReceipts=registry.MigrationReceipts;
        if (storedReceipts == null || !storedReceipts.TryGetValue(identity.Path,out var rawReceipt) ||
            TryParseReceipt(rawReceipt,identity) is not { Status: ProcessingMigrationReceipt.Migrated } receipt)
            throw new AdjustmentOperationExpiredException();
        var current=ReadRecord(registry,identity);
        if (!current.SameAs(expectedCurrent)) throw new AdjustmentOperationExpiredException();
        var records=new Dictionary<string,JsonElement>(registry.Records,StringComparer.OrdinalIgnoreCase);
        var receipts=new Dictionary<string,JsonElement>(storedReceipts,StringComparer.OrdinalIgnoreCase);
        var serializedRoll = JsonSerializer.SerializeToElement(receipt.Before.Copy());
        if (records.TryGetValue(identity.Path, out var prevRollRaw))
            serializedRoll = MergePreservedUnknownProperties(serializedRoll, prevRollRaw);
        records[identity.Path] = serializedRoll;
        receipts[identity.Path]=JsonSerializer.SerializeToElement(receipt with { Status=ProcessingMigrationReceipt.RolledBack });
        WriteAndCacheRegistry(new Registry(1,records,receipts) { UnknownProperties = registry.UnknownProperties });
        saved=new(identity,receipt.Before.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    private FileStream AcquireLock()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var start=System.Diagnostics.Stopwatch.StartNew();
        while(true) {
            try {return new FileStream(path+".lock",FileMode.OpenOrCreate,FileAccess.ReadWrite,FileShare.None);}
            catch(IOException error) when (((error.HResult & 0xffff) is 32 or 11 || OperatingSystem.IsMacOS() && error.HResult==35) &&
                start.Elapsed<TimeSpan.FromSeconds(5)) {Thread.Sleep(10);}
        }
    }

    public void Save(string input, AdjustmentSnapshot settings, string? look)
    {
        Save([input], settings, look);
    }

    public void Save(IEnumerable<string> inputs, AdjustmentSnapshot settings, string? look)
    {
        _ = settings.Restore();
        var changed = new List<PhotoEditState>();
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var storeHandle = OpenNativeHandle();
                var handle = storeHandle.DangerousGetHandle();
                var pending = new List<(OriginalIdentity Identity, SavedEdit Edit)>();
                foreach (var input in inputs)
                {
                    var identity = OriginalIdentity.Read(input);
                    var edit = new SavedEdit(identity, settings.Copy(), look);
                    var current = ReadNativeState(storeHandle, identity);
                    if (current.Edit != null && current.Edit.SameAs(edit)) continue;
                    pending.Add((identity, edit));
                }
                if (pending.Count > 0)
                {
                    InvokeCustomWriteHook(pending[0].Identity.Path, pending[0].Edit);
                    foreach (var (identity, edit) in pending)
                    {
                        var st = Native.sony2fuji_edits_upsert(handle, identity.Path, JsonSerializer.Serialize(edit));
                        if (st != 0) throw new IOException(NativeStoreError(storeHandle));
                        changed.Add(new(identity, edit));
                    }
                    InvalidateNativeCache();
                    BumpPathEpoch(canonicalPath);
                    UpdateWriteMarkersFromNative(storeHandle);
                }
            }
            foreach (var state in changed) NotifyChanged(state);
            return;
        }
        using (AcquireLock()) {
            var updated = ReadRegistry(forceDisk:true, holdingLock:true);
            var records = new Dictionary<string,JsonElement>(updated.Records,StringComparer.OrdinalIgnoreCase);
            foreach (var input in inputs) {
                var identity = OriginalIdentity.Read(input);
                var edit=new SavedEdit(identity, settings.Copy(), look);
                if(records.TryGetValue(identity.Path,out var rawPrevious) && ParseSavedEdit(rawPrevious).SameAs(edit))continue;
                var serialized = JsonSerializer.SerializeToElement(edit);
                if (records.TryGetValue(identity.Path, out var prevRaw))
                    serialized = MergePreservedUnknownProperties(serialized, prevRaw);
                records[identity.Path] = serialized;
                changed.Add(new(identity,edit));
            }
            if(changed.Count>0)WriteAndCacheRegistry(new Registry(1,records,updated.MigrationReceipts) { UnknownProperties = updated.UnknownProperties });
        }
        foreach(var state in changed)NotifyChanged(state);
    }

    public EditSnapshotListResult ListSnapshots(string photoPath, EditSnapshotRendition? rendition = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(photoPath);
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        var renditionFilter = rendition switch
        {
            EditSnapshotRendition.Sdr => "sdr",
            EditSnapshotRendition.Hdr => "hdr",
            _ => ""
        };

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var handle = storeHandle.DangerousGetHandle();
            var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;

            Native.DcpBlob blob = default;
            var status = Native.sony2fuji_edits_snapshots_list(handle, photoPath, renditionFilter, ref blob);
            var json = Native.ConsumeBlobUtf8(ref blob);
            var nativeError = status != Native.StatusOk ? NativeStoreError(storeHandle, "Snapshot operation failed.") : null;

            var hasAfterSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var afterSeq) == Native.StatusOk;
            if ((hasAfterSeq && (!hadBeforeSeq || afterSeq != beforeSeq)))
            {
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
            }

            if (status != Native.StatusOk)
                throw CreateSnapshotNativeException(status, nativeError);

            return ParseSnapshotListJson(json);
        }
    }

    public EditSnapshotEntry CreateSnapshot(
        string photoPath,
        EditSnapshotRendition rendition,
        string name,
        SavedEdit edit,
        int schemaVersion = 23)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(photoPath);
        ArgumentNullException.ThrowIfNull(edit);
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        var trimmedName = name?.Trim() ?? string.Empty;
        if (string.IsNullOrEmpty(trimmedName))
            throw new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("请输入快照名称。"));

        _ = edit.Settings.Restore();
        if (rendition == EditSnapshotRendition.Sdr && edit.Settings.HDR is { Mode: HDRMode.Hdr })
            throw new EditSnapshotException(EditSnapshotFailure.RenditionMismatch, Loc.Text("快照与当前编辑模式（SDR/HDR）不匹配。"));
        if (rendition == EditSnapshotRendition.Hdr && edit.Settings.HDR is not { Mode: HDRMode.Hdr })
            throw new EditSnapshotException(EditSnapshotFailure.RenditionMismatch, Loc.Text("快照与当前编辑模式（SDR/HDR）不匹配。"));

        var sanitizedEdit = rendition == EditSnapshotRendition.Sdr
            ? edit with { Settings = edit.Settings with { HDR = null } }
            : edit.Copy();

        var requestJson = JsonSerializer.Serialize(new
        {
            photo_key = photoPath,
            rendition = rendition == EditSnapshotRendition.Hdr ? "hdr" : "sdr",
            name = trimmedName,
            schema_version = schemaVersion,
            payload = sanitizedEdit
        });

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var handle = storeHandle.DangerousGetHandle();
            var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;

            Native.DcpBlob blob = default;
            var status = Native.sony2fuji_edits_snapshots_create(handle, requestJson, ref blob);
            var json = Native.ConsumeBlobUtf8(ref blob);
            var nativeError = status != Native.StatusOk ? NativeStoreError(storeHandle, "Snapshot operation failed.") : null;

            var hasAfterSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var afterSeq) == Native.StatusOk;
            if (status == Native.StatusOk || (hasAfterSeq && (!hadBeforeSeq || afterSeq != beforeSeq)))
            {
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
            }

            if (status != Native.StatusOk)
                throw CreateSnapshotNativeException(status, nativeError);

            using var doc = JsonDocument.Parse(json);
            return ParseSnapshotEntry(doc.RootElement);
        }
    }

    public EditSnapshotEntry? GetSnapshot(string snapshotId)
    {
        if (string.IsNullOrWhiteSpace(snapshotId))
            throw new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("快照操作失败，请重试。"));
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var handle = storeHandle.DangerousGetHandle();
            var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;

            Native.DcpBlob blob = default;
            var status = Native.sony2fuji_edits_snapshots_get(handle, snapshotId, out var found, ref blob);
            var json = Native.ConsumeBlobUtf8(ref blob);
            var nativeError = status != Native.StatusOk ? NativeStoreError(storeHandle, "Snapshot operation failed.") : null;

            var hasAfterSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var afterSeq) == Native.StatusOk;
            if (hasAfterSeq && (!hadBeforeSeq || afterSeq != beforeSeq))
            {
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
            }

            if (status != Native.StatusOk)
                throw CreateSnapshotNativeException(status, nativeError);

            if (found == 0 || string.IsNullOrWhiteSpace(json))
                return null;

            using var doc = JsonDocument.Parse(json);
            return ParseSnapshotEntry(doc.RootElement);
        }
    }

    public EditSnapshotEntry RenameSnapshot(string snapshotId, string newName)
    {
        if (string.IsNullOrWhiteSpace(snapshotId))
            throw new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("快照操作失败，请重试。"));
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        var trimmedName = newName?.Trim() ?? string.Empty;
        if (string.IsNullOrEmpty(trimmedName))
            throw new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("请输入快照名称。"));

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var handle = storeHandle.DangerousGetHandle();
            var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;

            Native.DcpBlob blob = default;
            var status = Native.sony2fuji_edits_snapshots_rename(handle, snapshotId, trimmedName, ref blob);
            var json = Native.ConsumeBlobUtf8(ref blob);
            var nativeError = status != Native.StatusOk ? NativeStoreError(storeHandle, "Snapshot operation failed.") : null;

            var hasAfterSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var afterSeq) == Native.StatusOk;
            if (status == Native.StatusOk || (hasAfterSeq && (!hadBeforeSeq || afterSeq != beforeSeq)))
            {
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
            }

            if (status != Native.StatusOk)
                throw CreateSnapshotNativeException(status, nativeError);

            using var doc = JsonDocument.Parse(json);
            return ParseSnapshotEntry(doc.RootElement);
        }
    }

    public bool DeleteSnapshot(string snapshotId)
    {
        if (string.IsNullOrWhiteSpace(snapshotId))
            throw new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("快照操作失败，请重试。"));
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var handle = storeHandle.DangerousGetHandle();
            var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;

            var status = Native.sony2fuji_edits_snapshots_delete(handle, snapshotId, out var deleted);
            var nativeError = status != Native.StatusOk ? NativeStoreError(storeHandle, "Snapshot operation failed.") : null;

            var hasAfterSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var afterSeq) == Native.StatusOk;
            if (deleted != 0 || (hasAfterSeq && (!hadBeforeSeq || afterSeq != beforeSeq)))
            {
                InvalidateNativeCache();
                BumpPathEpoch(canonicalPath);
                UpdateWriteMarkersFromNative(storeHandle);
            }

            if (status != Native.StatusOk)
                throw CreateSnapshotNativeException(status, nativeError);

            return deleted != 0;
        }
    }

    private static EditSnapshotException CreateSnapshotNativeException(int status, string? nativeError)
    {
        var raw = string.IsNullOrWhiteSpace(nativeError) ? "Snapshot operation failed." : nativeError;
        if (status == Native.StatusInvalidArgument)
        {
            if (raw.Contains("already exists", StringComparison.OrdinalIgnoreCase))
                return new EditSnapshotException(EditSnapshotFailure.DuplicateName, Loc.Text("同名快照已存在，请使用其他名称。"));
            if (raw.Contains("not found", StringComparison.OrdinalIgnoreCase))
                return new EditSnapshotException(EditSnapshotFailure.NotFound, Loc.Text("未找到此快照，可能已被删除。"));
            if (raw.Contains("name cannot be empty", StringComparison.OrdinalIgnoreCase) ||
                raw.Contains("control characters", StringComparison.OrdinalIgnoreCase))
                return new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("请输入快照名称。"));
            if (raw.Contains("rendition", StringComparison.OrdinalIgnoreCase) ||
                raw.Contains("hdr", StringComparison.OrdinalIgnoreCase))
                return new EditSnapshotException(EditSnapshotFailure.RenditionMismatch, Loc.Text("快照与当前编辑模式（SDR/HDR）不匹配。"));
            return new EditSnapshotException(EditSnapshotFailure.InvalidArgument, Loc.Text("快照数据无效。"));
        }
        if (status == Native.StatusIoError)
        {
            if (raw.Contains("quarantined", StringComparison.OrdinalIgnoreCase) ||
                raw.Contains("corrupt", StringComparison.OrdinalIgnoreCase))
                return new EditSnapshotException(EditSnapshotFailure.Quarantined, Loc.Text("此快照已损坏并被隔离，无法应用。"));
            return new EditSnapshotException(EditSnapshotFailure.IoError, Loc.Text("快照操作失败，请重试。"));
        }
        return new EditSnapshotException(EditSnapshotFailure.IoError, Loc.Text("快照操作失败，请重试。"));
    }

    private static EditSnapshotListResult ParseSnapshotListJson(string json)
    {
        if (string.IsNullOrWhiteSpace(json))
            return new EditSnapshotListResult([], []);
        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var snapshots = new List<EditSnapshotEntry>();
        if (root.TryGetProperty("snapshots", out var snapsEl) && snapsEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in snapsEl.EnumerateArray())
                snapshots.Add(ParseSnapshotEntry(item));
        }
        var quarantined = new List<QuarantinedSnapshot>();
        if (root.TryGetProperty("quarantined", out var qEl) && qEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in qEl.EnumerateArray())
            {
                quarantined.Add(new QuarantinedSnapshot(
                    SnapshotId: item.TryGetProperty("snapshot_id", out var sid) && sid.ValueKind == JsonValueKind.String ? sid.GetString() ?? "" : "",
                    PhotoKey: item.TryGetProperty("photo_key", out var pk) && pk.ValueKind == JsonValueKind.String ? pk.GetString() ?? "" : "",
                    Rendition: item.TryGetProperty("rendition", out var rend) && rend.ValueKind == JsonValueKind.String ? rend.GetString() ?? "" : "",
                    Name: item.TryGetProperty("name", out var nm) && nm.ValueKind == JsonValueKind.String ? nm.GetString() ?? "" : "",
                    Reason: item.TryGetProperty("reason", out var rsn) && rsn.ValueKind == JsonValueKind.String ? rsn.GetString() ?? "" : "",
                    RawUnusableBlob: item.TryGetProperty("raw_unusable_blob", out var blob) && blob.ValueKind == JsonValueKind.String ? blob.GetString() ?? "" : ""));
            }
        }
        return new EditSnapshotListResult(snapshots, quarantined);
    }

    private static EditSnapshotEntry ParseSnapshotEntry(JsonElement item)
    {
        var snapshotId = item.GetProperty("snapshot_id").GetString() ?? "";
        var photoKey = item.GetProperty("photo_key").GetString() ?? "";
        var renditionRaw = item.GetProperty("rendition").GetString() ?? "sdr";
        var rendition = renditionRaw == "hdr" ? EditSnapshotRendition.Hdr : EditSnapshotRendition.Sdr;
        var name = item.GetProperty("name").GetString() ?? "";
        var schemaVersion = item.GetProperty("schema_version").GetInt32();
        var payloadJson = item.GetProperty("payload").GetRawText();
        var createdAtMs = item.GetProperty("created_at").GetInt64();
        var updatedAtMs = item.GetProperty("updated_at").GetInt64();
        return new EditSnapshotEntry(snapshotId, photoKey, rendition, name, schemaVersion, payloadJson, createdAtMs, updatedAtMs);
    }
}
