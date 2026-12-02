using System.Collections.Concurrent;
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
    public static readonly ProcessingIdentity Legacy = new("rawlab", 1, "standard");
    public static readonly ProcessingIdentity C5 = new("rawlab", 2, "standard");
    public static readonly ProcessingIdentity Current = new("rawlab", 3, "standard");

    public static ProcessingIdentity Require(ProcessingIdentity? value)
    {
        if (value is not { Family: "rawlab", Version: 1 or 2 or 3, Quality: "standard" })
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
    public X3fMode X3fMode { get; init; } = X3fMode.Legacy;
    public bool AIDenoiseEnabled { get; init; }
    private readonly double? aiDenoiseBlend;
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public double? AIDenoiseBlend { get => aiDenoiseBlend; init => aiDenoiseBlend = value == 100.0 ? null : value; }
    [JsonIgnore]
    public double AIDenoiseStrength => AIDenoiseBlend ?? 100.0;
    [JsonPropertyName("hdrCameraAI")]
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingDefault)]
    public bool HDRCameraAIEnabled { get; init; }
    internal bool ActiveAIDenoise => HDR is { Mode: HDRMode.Hdr } ? HDRCameraAIEnabled : AIDenoiseEnabled;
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
    [JsonPropertyName("opticalDiffusion")]
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public JsonElement? OpticalDiffusion { get; init; }
    [JsonPropertyName("filmEmulsion")]
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public JsonElement? FilmEmulsion { get; init; }
    [JsonIgnore(Condition=JsonIgnoreCondition.WhenWritingNull)]
    public int? ProRAWDecodeVersion { get; init; }
    public Adjustments Restore() => Adjustments.FromSnapshot(this);
    public bool SameAs(AdjustmentSnapshot other) => SettingsVersion == other.SettingsVersion && Processing == other.Processing && X3fMode == other.X3fMode &&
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
        HDR == other.HDR && HDRCameraAIEnabled == other.HDRCameraAIEnabled && ProRAWDecodeVersion == other.ProRAWDecodeVersion &&
        AIDenoiseStrength == other.AIDenoiseStrength;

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
    public AdjustmentSnapshot Copy() => this with { Values = (double[])Values.Clone() };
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
    private static readonly TimeSpan TransientLimit = TimeSpan.FromSeconds(2);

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

public sealed class EditStore
{
    private sealed class UnsupportedFutureRegistryException(string message) : Exception(message);
    private sealed record Registry(int Version, Dictionary<string, JsonElement> Records,
        [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
        Dictionary<string, JsonElement>? MigrationReceipts = null);
    private sealed record CachedRegistry(PathStatStamp Stamp, long Epoch, OriginalIdentity Identity, Registry Registry);
    private static readonly ConcurrentDictionary<string, long> PathEpochs = new(StringComparer.OrdinalIgnoreCase);
    public static string DefaultDirectory => AppPaths.Default.EditsDirectory;
    private readonly string path;
    internal string RegistryPath => path;
    private readonly string canonicalPath;
    private readonly Action<string,object> write;
    private readonly Func<string, OriginalIdentity>? customReadIdentity;
    private readonly Func<string, PathStatStamp> captureStamp;
    private readonly object cacheGate = new();
    private readonly object writeStampGate = new();
    private PathStatStamp? lastWriteStamp;
    private CachedRegistry? cachedRegistry;
    private long diskReadCount;
    internal long DiskReadCount => Interlocked.Read(ref diskReadCount);
    internal PathStatStamp? LastWriteStamp { get { lock (writeStampGate) return lastWriteStamp; } }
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
        path = Path.Combine(directory, "edits.json");
        canonicalPath = Path.GetFullPath(path);
        this.write=write ?? AtomicJson.Write;
        customReadIdentity = readRegistryIdentity;
        this.captureStamp = captureStamp ?? (canonical => PathStatStamp.Capture(canonical, customReadIdentity));
        _=ReadRegistry();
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
        return new(1,records,receipts);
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

    private static SavedEdit ParseSavedEdit(JsonElement element)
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

    public PhotoEditState ReadState(string input) => ReadRecord(ReadRegistry(),OriginalIdentity.Read(input));
    public IReadOnlyList<PhotoEditState> ReadStates(IEnumerable<string> inputs)
    {
        ArgumentNullException.ThrowIfNull(inputs);
        var paths = inputs as IReadOnlyList<string> ?? inputs.ToArray();
        if (paths.Count == 0) return [];
        var registry = ReadRegistry();
        var states = new PhotoEditState[paths.Count];
        for (var i = 0; i < paths.Count; i++)
            states[i] = ReadRecord(registry, OriginalIdentity.Read(paths[i]));
        return states;
    }
    private static PhotoEditState ReadRecord(Registry registry,OriginalIdentity identity) => new(identity,
        registry.Records.TryGetValue(identity.Path,out var raw) && ParseSavedEdit(raw) is var edit && edit.Identity.SameFile(identity) ? edit.Copy() : null);

    public PhotoEditState SaveState(OriginalIdentity identity,SavedEdit? edit,bool clearMigrationReceipt = false,
        PhotoEditState? expectedCurrent = null)
    {
        if(edit!=null) {_=edit.Settings.Restore();if(!edit.Identity.SameFile(identity))throw new PhotoChangedException();}
        if(expectedCurrent!=null && !expectedCurrent.Identity.SameFile(identity))throw new PhotoChangedException();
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
                else records[identity.Path]=JsonSerializer.SerializeToElement(edit.Copy());
            }
            WriteAndCacheRegistry(new Registry(1,records,receipts));
            saved=new(identity,edit?.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    public PhotoEditState ResetToUnmodified(string input)
    {
        var identity = OriginalIdentity.Read(input);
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
            if(changed)WriteAndCacheRegistry(new Registry(1,records,receipts));
            cleared=new(identity,null);
        }
        if(changed)NotifyChanged(cleared);
        return cleared;
    }

    public ProcessingMigrationReceipt? ReadProcessingMigration(string input)
    {
        var identity = OriginalIdentity.Read(input);
        var registry = ReadRegistry();
        return registry.MigrationReceipts != null && registry.MigrationReceipts.TryGetValue(identity.Path,out var raw)
            ? TryParseReceipt(raw,identity) : null;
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
        records[expectedIdentity.Path]=JsonSerializer.SerializeToElement(candidate.Copy());
        receipts[expectedIdentity.Path]=JsonSerializer.SerializeToElement(receipt);
        WriteAndCacheRegistry(new Registry(1,records,receipts));
        saved=new(expectedIdentity,candidate.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    public PhotoEditState RollbackProcessingMigration(OriginalIdentity identity, PhotoEditState expectedCurrent)
    {
        if (!identity.SameFile(expectedCurrent.Identity)) throw new PhotoChangedException();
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
        records[identity.Path]=JsonSerializer.SerializeToElement(receipt.Before.Copy());
        receipts[identity.Path]=JsonSerializer.SerializeToElement(receipt with { Status=ProcessingMigrationReceipt.RolledBack });
        WriteAndCacheRegistry(new Registry(1,records,receipts));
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
        using (AcquireLock()) {
            var updated = ReadRegistry(forceDisk:true, holdingLock:true);
            var records = new Dictionary<string,JsonElement>(updated.Records,StringComparer.OrdinalIgnoreCase);
            foreach (var input in inputs) {
                var identity = OriginalIdentity.Read(input);
                var edit=new SavedEdit(identity, settings.Copy(), look);
                if(records.TryGetValue(identity.Path,out var rawPrevious) && ParseSavedEdit(rawPrevious).SameAs(edit))continue;
                records[identity.Path]=JsonSerializer.SerializeToElement(edit);changed.Add(new(identity,edit));
            }
            if(changed.Count>0)WriteAndCacheRegistry(new Registry(1,records,updated.MigrationReceipts));
        }
        foreach(var state in changed)NotifyChanged(state);
    }
}
