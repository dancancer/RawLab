using System.Collections.Concurrent;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public sealed partial class EditStore : IDisposable
{
    private sealed class UnsupportedFutureRegistryException(string message) : Exception(message);
    private sealed record Registry(int Version, Dictionary<string, JsonElement> Records,
        [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
        Dictionary<string, JsonElement>? MigrationReceipts = null)
    {
        [JsonExtensionData]
        public Dictionary<string, JsonElement>? UnknownProperties { get; init; }
    }
    private sealed record CachedRegistry(PathStatStamp Stamp, long Epoch, OriginalIdentity Identity, Registry Registry);

    private static readonly ConcurrentDictionary<string, long> PathEpochs = new(StringComparer.OrdinalIgnoreCase);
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
    private readonly SharedNativeStore? sharedNativeStore;
    private readonly object? nativeProcessGate;
    private readonly string? notifyPath;
    private readonly object cacheGate = new();
    private readonly object writeStampGate = new();
    private PathStatStamp? lastWriteStamp;
    private ulong lastNotifySequence;
    private CachedRegistry? cachedRegistry;
    private CachedNativeIndex? cachedNativeIndex;
    private long diskReadCount;
    private int disposed;
    internal long DiskReadCount => Interlocked.Read(ref diskReadCount);
    internal long NativeStoreOpenCount => sharedNativeStore?.OpenCount ?? 0;
    internal PathStatStamp? LastWriteStamp { get { lock (writeStampGate) return lastWriteStamp; } }
    internal ulong LastNotifySequence { get { lock (writeStampGate) return lastNotifySequence; } }
    internal bool IsNativeSqliteBacked => nativeDataDir != null;
    internal bool IsDisposed => Volatile.Read(ref disposed) != 0;
    public string? LastQuarantinedPath { get; private set; }
    public event Action<PhotoEditState>? Changed;
    private void NotifyChanged(PhotoEditState state)
    {
        if (Changed is not {} handlers) return;
        foreach (Action<PhotoEditState> handler in handlers.GetInvocationList()) {
            try { handler(state.Copy()); }
            catch { }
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
            var fullDir = NormalizeDirectoryKey(directory);
            nativeDataDir = Path.GetDirectoryName(fullDir)
                ?? throw new IOException($"Cannot resolve parent store directory for '{fullDir}'.");
            sharedNativeStore = GetOrCreateSharedNativeStore(fullDir, nativeDataDir);
            nativeProcessGate = sharedNativeStore.ProcessGate;
            notifyPath = Path.Combine(directory, ".edits.notify");
            sharedNativeStore.AttachInstance(this);
            using var initialLease = AcquireNativeLease();
            UpdateWriteMarkersFromNative(initialLease.Handle);
        }
        else
        {
            _=ReadRegistry();
        }
    }

    public void Dispose()
    {
        if (Interlocked.Exchange(ref disposed, 1) != 0) return;
        dailyBackupCoordinator?.StopAndWait();
        sharedNativeStore?.DetachInstance(this);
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

    public SavedEdit? Find(string input, bool allowCloudDownload = false)
    {
        return ReadState(input, allowCloudDownload).Edit;
    }

    public PhotoEditState ReadState(string input, bool allowCloudDownload = false) =>
        ReadState(OriginalIdentity.Read(input), allowCloudDownload);

    public PhotoEditState ReadState(OriginalIdentity identity, bool allowCloudDownload = false)
    {
        ArgumentNullException.ThrowIfNull(identity);
        if (nativeDataDir != null)
            return ReadNativeStateCached(identity, allowCloudDownload);
        return ReadRecord(ReadRegistry(), identity);
    }

    public IReadOnlyList<PhotoEditState> ReadStates(IEnumerable<string> inputs, bool allowCloudDownload = false)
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
            var sharedIndex = GetOrLoadNativeIndex();
            for (var i = 0; i < identities.Length; i++)
                nativeStates[i] = ResolveNativeStateCached(identities[i], allowCloudDownload, sharedIndex).State;
            return nativeStates;
        }
        var registry = ReadRegistry();
        var states = new PhotoEditState[identities.Length];
        for (var i = 0; i < identities.Length; i++)
            states[i] = ReadRecord(registry, identities[i]);
        return states;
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
        PhotoEditState? expectedCurrent = null) =>
        SaveState(identity, edit, clearMigrationReceipt, expectedCurrent, provenance: null, autoSnapshot: null);

    public PhotoEditState SaveState(OriginalIdentity identity, SavedEdit? edit, bool clearMigrationReceipt,
        PhotoEditState? expectedCurrent, EditProvenance? provenance, PreAgentAutoSnapshotOptions? autoSnapshot = null)
    {
        provenance?.Validate();
        if(edit!=null) {_=edit.Settings.Restore();if(!edit.Identity.SameFile(identity))throw new PhotoChangedException();}
        if(expectedCurrent!=null && !expectedCurrent.Identity.SameFile(identity))throw new PhotoChangedException();
        if (nativeDataDir != null)
            return SaveStateNative(identity, edit, clearMigrationReceipt, expectedCurrent, provenance, autoSnapshot);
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
            if(recordUnchanged && !receiptRemoved && provenance == null)return current;
            if(!recordUnchanged || provenance != null)
            {
                if(edit==null)records.Remove(identity.Path);
                else
                {
                    var serialized = JsonSerializer.SerializeToElement(edit.Copy());
                    if (records.TryGetValue(identity.Path, out var previousRaw))
                        serialized = MergePreservedUnknownProperties(serialized, previousRaw);
                    if (provenance != null)
                        serialized = AttachProvenanceJson(serialized, provenance.Normalized());
                    records[identity.Path] = serialized;
                }
            }
            WriteAndCacheRegistry(new Registry(1, records, receipts) { UnknownProperties = registry.UnknownProperties });
            saved=new(identity,edit?.Copy());
        }
        NotifyChanged(saved);
        return saved;
    }

    public EditProvenance ReadProvenance(string photoPath)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(photoPath);
        if (nativeDataDir != null)
            return ReadNativeProvenance(photoPath);
        var registry = ReadRegistry();
        if (!registry.Records.TryGetValue(photoPath, out var raw) || raw.ValueKind != JsonValueKind.Object)
            return EditProvenance.Default;
        return ParseProvenanceFromJsonElement(raw);
    }

    private static JsonElement AttachProvenanceJson(JsonElement serialized, EditProvenance provenance)
    {
        if (System.Text.Json.Nodes.JsonNode.Parse(serialized.GetRawText()) is not System.Text.Json.Nodes.JsonObject node)
            return serialized;
        node["source_kind"] = provenance.SourceKind.ToProtocolString();
        node["source_note"] = provenance.SourceNote;
        node["source_timestamp_ms"] = provenance.SourceTimestampMs;
        return JsonSerializer.SerializeToElement(node);
    }

    private static EditProvenance ParseProvenanceFromJsonElement(JsonElement root)
    {
        var kind = EditSourceKind.User;
        if (root.TryGetProperty("source_kind", out var sk) && sk.ValueKind == JsonValueKind.String &&
            EditSourceKindExtensions.TryParse(sk.GetString()) is { } parsedKind)
        {
            kind = parsedKind;
        }
        var note = root.TryGetProperty("source_note", out var sn) && sn.ValueKind == JsonValueKind.String
            ? sn.GetString() ?? ""
            : "";
        var ts = root.TryGetProperty("source_timestamp_ms", out var st) && st.TryGetInt64(out var tsVal) && tsVal >= 0
            ? tsVal
            : 0L;
        return new EditProvenance(kind, note, ts);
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
                using var lease = AcquireNativeLease();
                var storeHandle = lease.Handle;
                identity.RequireCurrent();
                var current = ReadNativeState(storeHandle, identity);
                var hasMig = ReadProcessingMigrationNative(storeHandle, identity.Path) != null;
                changedNative = current.Edit != null || hasMig;
                if (changedNative)
                {
                    InvokeCustomWriteHook(identity.Path);
                    var st = Native.sony2fuji_edits_delete(storeHandle.DangerousGetHandle(), identity.Path, 0, 1);
                    if (st != 0) throw new IOException(NativeStoreError(storeHandle));
                    RecordNativeWriteCommitted(storeHandle, triggerMaintenance: true);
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
                using var lease = AcquireNativeLease();
                return ReadProcessingMigrationNative(lease.Handle, identity);
            }
        }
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
        if (nativeDataDir != null)
        {
            PhotoEditState savedNative;
            lock (nativeProcessGate!)
            {
                using var lease = AcquireNativeLease();
                var storeHandle = lease.Handle;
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
                RecordNativeWriteCommitted(storeHandle, triggerMaintenance: true);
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
                using var lease = AcquireNativeLease();
                var storeHandle = lease.Handle;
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
                RecordNativeWriteCommitted(storeHandle, triggerMaintenance: true);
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
                using var lease = AcquireNativeLease();
                var storeHandle = lease.Handle;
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
                    RecordNativeWriteCommitted(storeHandle, triggerMaintenance: true);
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
}
