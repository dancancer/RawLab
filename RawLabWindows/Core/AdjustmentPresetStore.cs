using System.Collections.Concurrent;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;
using Microsoft.Win32.SafeHandles;

namespace RawLab.Windows;

public enum PresetFailure { EmptyName, DuplicateName, Changed, CorruptLibrary, UnsupportedVersion, IdentityCollision }
public sealed class AdjustmentPresetException(PresetFailure reason, AdjustmentPreset? existing = null) : IOException(reason.ToString())
{
    public PresetFailure Reason { get; } = reason;
    public AdjustmentPreset? Existing { get; } = existing;
}

public sealed record AdjustmentPreset(string ID, string Name, long CreatedAt, long UpdatedAt, AdjustmentPayload Payload)
{
    public bool SameAs(AdjustmentPreset other) => ID == other.ID && Name == other.Name && CreatedAt == other.CreatedAt &&
        UpdatedAt == other.UpdatedAt && Payload.PayloadVersion == other.Payload.PayloadVersion && Payload.ScopeVersion == other.Payload.ScopeVersion &&
        Payload.Source == other.Payload.Source && Payload.Values.Count == other.Payload.Values.Count &&
        Payload.Values.All(pair => AdjustmentPayload.Same(pair.Value, other.Payload[pair.Key]));

    public void Validate()
    {
        if (!CanonicalID(ID) || Name.Length == 0 || Name != NormalizeName(Name) || CreatedAt < 0 || UpdatedAt < CreatedAt ||
            Payload.Source.Identifier != "preset:" + ID) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        Payload.Validate();
    }
    public static string NormalizeName(string name) => name.Trim(TrimCharacters).Normalize(NormalizationForm.FormC);
    internal static bool CanonicalID(string id) => Guid.TryParseExact(id, "D", out var value) && value.ToString("D") == id;
    private static readonly char[] TrimCharacters = Enumerable.Range(9, 5).Concat(Enumerable.Range(0x2000, 12))
        .Concat(new[] { 0x20, 0x85, 0xA0, 0x1680, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000 }).Select(value => (char)value).ToArray();
}

// 本版本读不懂的条目（通常由更新版本写入）：其余预设照常可用，供界面标为需要更新版本；
// 原文 Json 在任何写回中逐字节透传，ID/名称只用于避免新预设与它冲突。
public sealed record UnreadablePreset(string? ID, string? Name, string Json);

public sealed record PresetDialogItem(
    string? ID,
    string DisplayName,
    bool IsCorrupt,
    AdjustmentPreset? Preset,
    UnreadablePreset? Unreadable)
{
    public bool CanApply => !IsCorrupt;
}

public static class PresetLibraryDataSource
{
    public static IReadOnlyList<PresetDialogItem> Load(AdjustmentPresetStore store)
    {
        // 单次解析同时取有效与读不懂的条目，避免两次读取之间库被并发修改造成视图不一致。
        var (presets, unreadable) = store.LoadSnapshot();
        var items = new List<PresetDialogItem>();
        foreach (var preset in presets)
        {
            items.Add(new(preset.ID, preset.Name, IsCorrupt: false, Preset: preset, Unreadable: null));
        }
        foreach (var bad in unreadable)
        {
            var name = !string.IsNullOrWhiteSpace(bad.Name)
                ? Loc.Format("{0}（损坏）", bad.Name)
                : Loc.Text("损坏的预设");
            items.Add(new(bad.ID, name, IsCorrupt: true, Preset: null, Unreadable: bad));
        }
        return items.AsReadOnly();
    }
}

public sealed class AdjustmentPresetStore : IDisposable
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

    private sealed record Registry(List<AdjustmentPreset> Presets, List<string> RetiredIDs, List<UnreadablePreset> Unreadable);
    private static readonly ConcurrentDictionary<string, object> NativeProcessGates = new(StringComparer.OrdinalIgnoreCase);
    public static string DefaultDirectory => AppPaths.Default.PresetsDirectory;
    public string DirectoryPath { get; }
    private readonly string path;
    internal string RegistryPath => nativeDataDir != null ? notifyPath! : path;
    private readonly object writeStampGate = new();
    private PathStatStamp? lastWriteStamp;
    private ulong lastNotifySequence;
    internal PathStatStamp? LastWriteStamp { get { lock (writeStampGate) return lastWriteStamp; } }
    internal ulong LastNotifySequence { get { lock (writeStampGate) return lastNotifySequence; } }
    internal bool IsNativeSqliteBacked => nativeDataDir != null;
    private readonly string? nativeDataDir;
    private readonly object? nativeProcessGate;
    private readonly string? notifyPath;
    private readonly Action<string, object> write;
    private readonly Func<string> makeID;
    private readonly Func<long> clock;

    public AdjustmentPresetStore(string directory, Action<string, object>? write = null, Func<string>? makeID = null, Func<long>? clock = null)
    {
        DirectoryPath = directory; path = Path.Combine(directory, "presets.json");
        this.write = write ?? AtomicJson.Write;
        this.makeID = makeID ?? (() => Guid.NewGuid().ToString("D"));
        this.clock = clock ?? (() => DateTimeOffset.UtcNow.ToUnixTimeMilliseconds());
        if (ShouldUseNativeStore(directory, write))
        {
            var fullDir = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            nativeDataDir = Path.GetDirectoryName(fullDir)
                ?? throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
            nativeProcessGate = NativeProcessGates.GetOrAdd(fullDir, static _ => new object());
            notifyPath = Path.Combine(directory, ".presets.notify");
            lock (nativeProcessGate)
            {
                using var initialHandle = OpenNativeStore(directory);
                UpdateWriteMarkersFromNative(initialHandle);
            }
        }
    }

    public void Dispose() { }

    private static bool ShouldUseNativeStore(string directory, Action<string, object>? write)
    {
        if (!Native.IsNativeLibraryAvailable() || write != null)
            return false;
        var trimmed = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        var leaf = Path.GetFileName(trimmed);
        return string.Equals(leaf, "Presets", StringComparison.OrdinalIgnoreCase);
    }

    private SafeStoreHandle OpenNativeStore(string directory)
    {
        var fullDir = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
        var dataDir = Path.GetDirectoryName(fullDir)
            ?? throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        var dbPath = Path.Combine(fullDir, "presets.db");
        var handle = OpenAndMigrateNativeStore(dataDir);
        if (File.Exists(path) && !File.Exists(path + ".migrated") && IsNativePresetsDbEmpty(handle))
        {
            handle.Dispose();
            DeleteDbFilesIfPresent(dbPath);
            handle = OpenAndMigrateNativeStore(dataDir);
        }
        return handle;
    }

    private static SafeStoreHandle OpenAndMigrateNativeStore(string dataDir)
    {
        var handle = new SafeStoreHandle();
        var st = Native.sony2fuji_store_open(dataDir, Native.StorePlatformWindows, out var ptr);
        if (st != 0 || ptr == IntPtr.Zero)
        {
            if (ptr != IntPtr.Zero) Native.sony2fuji_store_close(ptr);
            handle.Dispose();
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        }
        handle.Set(ptr);
        Native.DcpBlob migBlob = default;
        _ = Native.sony2fuji_store_migrate_legacy(handle.DangerousGetHandle(), ref migBlob);
        _ = Native.ConsumeBlobUtf8(ref migBlob);
        return handle;
    }

    private bool IsNativePresetsDbEmpty(SafeStoreHandle handle)
    {
        var snap = ReadNativeRegistry(handle);
        return snap.Presets.Count == 0 && snap.RetiredIDs.Count == 0 && snap.Unreadable.Count == 0;
    }

    private static void DeleteDbFilesIfPresent(string dbPath)
    {
        foreach (var candidate in new[] { dbPath, dbPath + "-wal", dbPath + "-shm" })
        {
            if (File.Exists(candidate))
                File.Delete(candidate);
        }
    }

    private SafeStoreHandle OpenNativeHandle()
    {
        var handle = new SafeStoreHandle();
        var st = Native.sony2fuji_store_open(nativeDataDir!, Native.StorePlatformWindows, out var ptr);
        if (st != 0 || ptr == IntPtr.Zero)
        {
            if (ptr != IntPtr.Zero) Native.sony2fuji_store_close(ptr);
            handle.Dispose();
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        }
        handle.Set(ptr);
        return handle;
    }

    private void UpdateWriteMarkersFromNative(SafeStoreHandle handle)
    {
        var stamp = notifyPath != null && File.Exists(notifyPath)
            ? PathStatStamp.Capture(Path.GetFullPath(notifyPath))
            : PathStatStamp.Capture(Path.GetFullPath(path));
        ulong seq = 0;
        if (Native.sony2fuji_store_notify_sequence(handle.DangerousGetHandle(), Native.StoreNotifyDomainPresets, out var s) == 0)
            seq = s;
        lock (writeStampGate)
        {
            lastWriteStamp = stamp;
            lastNotifySequence = seq;
        }
    }

    internal bool HasExternalChangeSinceLastWrite()
    {
        var target = (nativeDataDir != null && notifyPath != null && File.Exists(notifyPath)) ? notifyPath : path;
        var currentStamp = PathStatStamp.Capture(Path.GetFullPath(target));
        lock (writeStampGate)
        {
            if (lastWriteStamp is not { } last || last != currentStamp)
                return true;
        }
        if (nativeDataDir != null && File.Exists(Path.Combine(DirectoryPath, "presets.db")))
        {
            using var handle = OpenNativeHandle();
            if (Native.sony2fuji_store_notify_sequence(handle.DangerousGetHandle(), Native.StoreNotifyDomainPresets, out var seq) == 0)
            {
                lock (writeStampGate)
                {
                    if (seq != lastNotifySequence) return true;
                }
            }
        }
        return false;
    }

    private Registry ReadNativeRegistry(SafeStoreHandle handle)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_presets_list(handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != 0 || string.IsNullOrWhiteSpace(json))
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        using var document = JsonDocument.Parse(json);
        var root = document.RootElement;
        var entries = new List<AdjustmentPreset>();
        var unreadable = new List<UnreadablePreset>();
        var retired = new List<string>();
        if (root.TryGetProperty("presets", out var presetsEl))
        {
            foreach (var item in presetsEl.EnumerateArray())
            {
                if (Entry(item) is { } preset) entries.Add(preset);
                else unreadable.Add(new(OptionalText(item, "id"), OptionalText(item, "name"), item.GetRawText()));
            }
        }
        if (root.TryGetProperty("unusable_raw", out var badEl))
        {
            foreach (var rawEl in badEl.EnumerateArray())
            {
                var rawStr = rawEl.ValueKind == JsonValueKind.String ? (rawEl.GetString() ?? "") : rawEl.GetRawText();
                string? badId = null, badName = null;
                try
                {
                    using var badDoc = JsonDocument.Parse(rawStr);
                    badId = OptionalText(badDoc.RootElement, "id");
                    badName = OptionalText(badDoc.RootElement, "name");
                }
                catch { }
                unreadable.Add(new(badId, badName, rawStr));
            }
        }
        if (root.TryGetProperty("retired_ids", out var retEl))
        {
            foreach (var r in retEl.EnumerateArray())
                retired.Add(Text(r));
        }
        return new(entries, retired, unreadable);
    }

    private Registry ReadNativeSnapshot()
    {
        using var handle = OpenNativeHandle();
        return ReadNativeRegistry(handle);
    }

    public IReadOnlyList<AdjustmentPreset> List() => (nativeDataDir != null ? ReadNativeSnapshot() : Read()).Presets.AsReadOnly();
    public IReadOnlyList<UnreadablePreset> ListUnreadable() => (nativeDataDir != null ? ReadNativeSnapshot() : Read()).Unreadable.AsReadOnly();
    internal (IReadOnlyList<AdjustmentPreset> Presets, IReadOnlyList<UnreadablePreset> Unreadable) LoadSnapshot()
    {
        var registry = nativeDataDir != null ? ReadNativeSnapshot() : Read();
        return (registry.Presets.AsReadOnly(), registry.Unreadable.AsReadOnly());
    }

    public AdjustmentPreset Create(string name, AdjustmentPayload payload)
    {
        name = ValidatedName(name); payload.Validate();
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var handle = OpenNativeHandle();
                var nativeReg = ReadNativeRegistry(handle);
                RequireAvailableName(name, nativeReg);
                string? pid = null;
                for (var attempt = 0; attempt < 8; attempt++)
                {
                    var candidate = makeID();
                    if (AdjustmentPreset.CanonicalID(candidate) && !nativeReg.RetiredIDs.Contains(candidate) &&
                        nativeReg.Presets.All(item => item.ID != candidate) &&
                        nativeReg.Unreadable.All(item => item.ID != candidate))
                    {
                        pid = candidate; break;
                    }
                }
                if (pid == null) throw new AdjustmentPresetException(PresetFailure.IdentityCollision);
                var nowMs = Math.Max(0, clock());
                var independent = IndependentPayload(payload, pid);
                var req = new
                {
                    id = pid,
                    name,
                    overwrite = false,
                    created_at = nowMs,
                    updated_at = nowMs,
                    payload = JsonSerializer.Deserialize<JsonElement>(independent.ToJson())
                };
                Native.DcpBlob outBlob = default;
                var st = Native.sony2fuji_presets_upsert(handle.DangerousGetHandle(), JsonSerializer.Serialize(req), ref outBlob);
                var outJson = Native.ConsumeBlobUtf8(ref outBlob);
                if (st != 0) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                UpdateWriteMarkersFromNative(handle);
                return ParseUpsertResultPreset(outJson, independent, pid, name, nowMs, nowMs);
            }
        }
        using var held = AcquireLock();
        var registry = Read(); RequireAvailableName(name, registry);
        string? id = null;
        for (var attempt = 0; attempt < 8; attempt++) {
            var candidate = makeID();
            if (AdjustmentPreset.CanonicalID(candidate) && !registry.RetiredIDs.Contains(candidate) && registry.Presets.All(item => item.ID != candidate) &&
                registry.Unreadable.All(item => item.ID != candidate)) {
                id = candidate; break;
            }
        }
        if (id == null) throw new AdjustmentPresetException(PresetFailure.IdentityCollision);
        var now = Math.Max(0, clock());
        var preset = new AdjustmentPreset(id, name, now, now, IndependentPayload(payload, id));
        registry.Presets.Add(preset); Write(registry); return preset;
    }
    public AdjustmentPreset Overwrite(AdjustmentPreset expected, AdjustmentPayload payload) => Update(expected, expected.Name, payload);
    public AdjustmentPreset Rename(AdjustmentPreset expected, string name) => Update(expected, ValidatedName(name), expected.Payload);
    public void Delete(AdjustmentPreset expected)
    {
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var handle = OpenNativeHandle();
                var nativeReg = ReadNativeRegistry(handle);
                _ = MatchingIndex(expected, nativeReg);
                var st = Native.sony2fuji_presets_delete(handle.DangerousGetHandle(), expected.ID, 1, out _);
                if (st != 0) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                UpdateWriteMarkersFromNative(handle);
                return;
            }
        }
        using var held = AcquireLock();
        var registry = Read();
        registry.Presets.RemoveAt(MatchingIndex(expected, registry)); registry.RetiredIDs.Add(expected.ID); Write(registry);
    }
    public void Delete(UnreadablePreset expected) => DeleteUnreadable(expected);
    public void DeleteUnreadable(UnreadablePreset expected)
    {
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var handle = OpenNativeHandle();
                var nativeReg = ReadNativeRegistry(handle);
                var idx = nativeReg.Unreadable.FindIndex(item => item.ID == expected.ID && item.Json == expected.Json);
                if (idx < 0) throw new AdjustmentPresetException(PresetFailure.Changed);
                var bad = nativeReg.Unreadable[idx];
                if (!string.IsNullOrEmpty(bad.ID))
                {
                    var retire = AdjustmentPreset.CanonicalID(bad.ID) &&
                        nativeReg.Presets.All(item => item.ID != bad.ID) &&
                        nativeReg.Unreadable.Where((_, i) => i != idx).All(item => item.ID != bad.ID) &&
                        !nativeReg.RetiredIDs.Contains(bad.ID);
                    var st = Native.sony2fuji_presets_delete(handle.DangerousGetHandle(), bad.ID, retire ? 1 : 0, out _);
                    if (st != 0) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                    UpdateWriteMarkersFromNative(handle);
                }
                return;
            }
        }
        using var held = AcquireLock();
        var registry = Read();
        // 只按身份定位这一条：多条坏预设共享非法 id 时按 id 匹配会误删首条，且内容被并发改动时必须报 Changed。
        var index = registry.Unreadable.FindIndex(item => item.ID == expected.ID && item.Json == expected.Json);
        if (index < 0) throw new AdjustmentPresetException(PresetFailure.Changed);
        var removed = registry.Unreadable[index];
        registry.Unreadable.RemoveAt(index);
        // 退场名单只记真正消失的身份：同 id 仍被有效或读不懂的条目占用时退休它，会让 Read() 把整库判为 CorruptLibrary。
        if (!string.IsNullOrEmpty(removed.ID) && AdjustmentPreset.CanonicalID(removed.ID) &&
            registry.Presets.All(item => item.ID != removed.ID) && registry.Unreadable.All(item => item.ID != removed.ID) &&
            !registry.RetiredIDs.Contains(removed.ID))
            registry.RetiredIDs.Add(removed.ID);
        Write(registry);
    }
    private AdjustmentPreset Update(AdjustmentPreset expected, string name, AdjustmentPayload payload)
    {
        var frozen = IndependentPayload(payload, expected.ID);
        if (nativeDataDir != null)
        {
            lock (nativeProcessGate!)
            {
                using var storeHandle = OpenNativeHandle();
                var nativeReg = ReadNativeRegistry(storeHandle);
                _ = MatchingIndex(expected, nativeReg);
                RequireAvailableName(name, nativeReg, expected.ID);
                var nativeCandidate = expected with { Name = name, Payload = frozen };
                if (nativeCandidate.SameAs(expected)) return expected;
                if (expected.UpdatedAt == long.MaxValue) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                var handle = storeHandle.DangerousGetHandle();
                var nextUpdated = Math.Max(clock(), expected.UpdatedAt + 1);
                var payloadEl = JsonSerializer.Deserialize<JsonElement>(frozen.ToJson());
                if (!string.Equals(expected.Name, name, StringComparison.Ordinal))
                {
                    var delSt = Native.sony2fuji_presets_delete(handle, expected.ID, 0, out _);
                    if (delSt != 0) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                    var reqRename = new
                    {
                        id = expected.ID,
                        name,
                        overwrite = false,
                        created_at = expected.CreatedAt,
                        updated_at = nextUpdated,
                        payload = payloadEl
                    };
                    Native.DcpBlob outBlob = default;
                    var upSt = Native.sony2fuji_presets_upsert(handle, JsonSerializer.Serialize(reqRename), ref outBlob);
                    var outJson = Native.ConsumeBlobUtf8(ref outBlob);
                    if (upSt != 0)
                    {
                        var rb = new
                        {
                            id = expected.ID,
                            name = expected.Name,
                            overwrite = false,
                            created_at = expected.CreatedAt,
                            updated_at = expected.UpdatedAt,
                            payload = JsonSerializer.Deserialize<JsonElement>(expected.Payload.ToJson())
                        };
                        Native.DcpBlob rbBlob = default;
                        _ = Native.sony2fuji_presets_upsert(handle, JsonSerializer.Serialize(rb), ref rbBlob);
                        _ = Native.ConsumeBlobUtf8(ref rbBlob);
                        throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                    }
                    UpdateWriteMarkersFromNative(storeHandle);
                    return ParseUpsertResultPreset(outJson, frozen, expected.ID, name, expected.CreatedAt, nextUpdated);
                }
                var reqOverwrite = new
                {
                    id = expected.ID,
                    name,
                    overwrite = true,
                    created_at = expected.CreatedAt,
                    updated_at = nextUpdated,
                    payload = payloadEl
                };
                Native.DcpBlob owBlob = default;
                var owSt = Native.sony2fuji_presets_upsert(handle, JsonSerializer.Serialize(reqOverwrite), ref owBlob);
                var owJson = Native.ConsumeBlobUtf8(ref owBlob);
                if (owSt != 0) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
                UpdateWriteMarkersFromNative(storeHandle);
                return ParseUpsertResultPreset(owJson, frozen, expected.ID, name, expected.CreatedAt, nextUpdated);
            }
        }
        using var held = AcquireLock();
        var registry = Read(); var index = MatchingIndex(expected, registry);
        RequireAvailableName(name, registry, expected.ID);
        var candidate = expected with { Name = name, Payload = frozen };
        if (candidate.SameAs(expected)) return expected;
        if (expected.UpdatedAt == long.MaxValue) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        candidate = candidate with { UpdatedAt = Math.Max(clock(), expected.UpdatedAt + 1) };
        registry.Presets[index] = candidate; Write(registry); return candidate;
    }

    private static AdjustmentPreset ParseUpsertResultPreset(
        string outJson,
        AdjustmentPayload independentPayload,
        string fallbackId,
        string fallbackName,
        long fallbackCreatedAt,
        long fallbackUpdatedAt)
    {
        if (!string.IsNullOrWhiteSpace(outJson))
        {
            using var doc = JsonDocument.Parse(outJson);
            var root = doc.RootElement;
            var id = root.TryGetProperty("id", out var idEl) && idEl.ValueKind == JsonValueKind.String ? idEl.GetString()! : fallbackId;
            var name = root.TryGetProperty("name", out var nmEl) && nmEl.ValueKind == JsonValueKind.String ? nmEl.GetString()! : fallbackName;
            var created = root.TryGetProperty("created_at", out var crEl) && crEl.TryGetInt64(out var cr) ? cr : fallbackCreatedAt;
            var updated = root.TryGetProperty("updated_at", out var upEl) && upEl.TryGetInt64(out var up) ? up : fallbackUpdatedAt;
            return new AdjustmentPreset(id, name, created, updated, independentPayload);
        }
        return new AdjustmentPreset(fallbackId, fallbackName, fallbackCreatedAt, fallbackUpdatedAt, independentPayload);
    }
    private static AdjustmentPayload IndependentPayload(AdjustmentPayload payload, string id)
    {
        payload.Validate();
        return new(payload.Source with { Identifier = "preset:" + id }, payload.Values.ToDictionary(pair => pair.Key, pair => pair.Value));
    }
    private static int MatchingIndex(AdjustmentPreset expected, Registry registry)
    {
        var index = registry.Presets.FindIndex(item => item.ID == expected.ID);
        if (index < 0 || !registry.Presets[index].SameAs(expected)) throw new AdjustmentPresetException(PresetFailure.Changed);
        return index;
    }
    private static string ValidatedName(string name)
    {
        var normalized = AdjustmentPreset.NormalizeName(name);
        return normalized.Length > 0 ? normalized : throw new AdjustmentPresetException(PresetFailure.EmptyName);
    }
    private static void RequireAvailableName(string name, Registry registry, string? excluding = null)
    {
        if (registry.Presets.FirstOrDefault(item => item.ID != excluding && item.Name == name) is { } duplicate)
            throw new AdjustmentPresetException(PresetFailure.DuplicateName, duplicate);
        if (registry.Unreadable.Any(item => item.Name == name)) throw new AdjustmentPresetException(PresetFailure.DuplicateName);
    }

    private Registry Read()
    {
        if (!File.Exists(path)) return new([], [], []);
        var rawBytes = AtomicJson.ReadBytes(path);
        var jsonBytes = rawBytes.Length >= 3 && rawBytes[0] == 0xEF && rawBytes[1] == 0xBB && rawBytes[2] == 0xBF
            ? rawBytes.AsSpan(3)
            : rawBytes.AsSpan();
        var text = Encoding.UTF8.GetString(jsonBytes);
        try {
            using var document = JsonDocument.Parse(text);
            var root = document.RootElement;
            Keys(root, ["registry_version", "presets"], ["retired_ids"]);
            if (Integer(root.GetProperty("registry_version")) != 1) throw new AdjustmentPresetException(PresetFailure.UnsupportedVersion);
            var entries = new List<AdjustmentPreset>(); var unreadable = new List<UnreadablePreset>();
            foreach (var item in root.GetProperty("presets").EnumerateArray()) {
                if (Entry(item) is { } preset) entries.Add(preset);
                else unreadable.Add(new(OptionalText(item, "id"), OptionalText(item, "name"), item.GetRawText()));
            }
            var retired = root.TryGetProperty("retired_ids", out var ids) ? ids.EnumerateArray().Select(Text).ToList() : [];
            if (retired.Any(id => !AdjustmentPreset.CanonicalID(id)) || retired.Distinct(StringComparer.Ordinal).Count() != retired.Count ||
                entries.Select(item => item.ID).Distinct(StringComparer.Ordinal).Count() != entries.Count ||
                entries.Select(item => item.Name).Distinct(StringComparer.Ordinal).Count() != entries.Count || entries.Any(item => retired.Contains(item.ID)))
                throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
            return new(entries, retired, unreadable);
        } catch (AdjustmentPresetException) { throw; }
          catch (AdjustmentTransferException error) {
            throw new AdjustmentPresetException(error.Failure == AdjustmentFailure.UnsupportedVersion ? PresetFailure.UnsupportedVersion : PresetFailure.CorruptLibrary);
        } catch (Exception error) when (error is JsonException or InvalidOperationException or KeyNotFoundException or FormatException or ArgumentException) {
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        }
    }
    // 单条预设读不懂只隔离这一条；注册表本身（版本、字段、重复身份）出错仍让整个库失败。
    private static AdjustmentPreset? Entry(JsonElement item)
    {
        try {
            Keys(item, ["id", "name", "created_at", "updated_at", "payload"]);
            var preset = new AdjustmentPreset(Text(item.GetProperty("id")), Text(item.GetProperty("name")),
                Integer(item.GetProperty("created_at")), Integer(item.GetProperty("updated_at")),
                AdjustmentPayload.Parse(item.GetProperty("payload").GetRawText()));
            preset.Validate(); return preset;
        } catch (Exception error) when (error is AdjustmentPresetException or AdjustmentTransferException or
            JsonException or InvalidOperationException or KeyNotFoundException or FormatException or ArgumentException) {
            return null;
        }
    }
    private static string? OptionalText(JsonElement item, string key) => item.ValueKind == JsonValueKind.Object &&
        item.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() : null;
    private static string Text(JsonElement value) => value.ValueKind == JsonValueKind.String && value.GetString() is { } text
        ? text : throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
    private static long Integer(JsonElement value)
    {
        if (value.ValueKind != JsonValueKind.Number || !value.TryGetInt64(out var number) ||
            value.GetRawText().Any(character => character != '-' && character is not (>= '0' and <= '9')))
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        return number;
    }
    private static void Keys(JsonElement value, string[] required, string[]? optional = null)
    {
        if (value.ValueKind != JsonValueKind.Object) throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
        var keys = value.EnumerateObject().Select(property => property.Name).ToArray();
        if (keys.Distinct(StringComparer.Ordinal).Count() != keys.Length || required.Any(key => !keys.Contains(key)) ||
            keys.Any(key => !required.Contains(key) && optional?.Contains(key) != true))
            throw new AdjustmentPresetException(PresetFailure.CorruptLibrary);
    }
    private void Write(Registry registry)
    {
        foreach (var item in registry.Presets) item.Validate();
        write(path, new { registry_version = 1, presets = registry.Presets.Select(item => (object)new {
            id = item.ID, name = item.Name, created_at = item.CreatedAt, updated_at = item.UpdatedAt,
            payload = JsonSerializer.Deserialize<JsonElement>(item.Payload.ToJson())
        }).Concat(registry.Unreadable.Select(item => (object)new RawEntry(item.Json))).ToArray(), retired_ids = registry.RetiredIDs });
        var stamp = PathStatStamp.Capture(Path.GetFullPath(path));
        lock (writeStampGate) lastWriteStamp = stamp;
    }
    // JsonElement 写回会重新转义字符串；读不懂的条目必须按原文写出。
    [JsonConverter(typeof(RawEntryConverter))]
    private sealed record RawEntry(string Json);
    private sealed class RawEntryConverter : JsonConverter<RawEntry>
    {
        public override RawEntry Read(ref Utf8JsonReader reader, Type typeToConvert, JsonSerializerOptions options) => throw new NotSupportedException();
        public override void Write(Utf8JsonWriter writer, RawEntry value, JsonSerializerOptions options) => writer.WriteRawValue(value.Json);
    }
    private FileStream AcquireLock()
    {
        Directory.CreateDirectory(DirectoryPath);
        var elapsed = System.Diagnostics.Stopwatch.StartNew();
        while (true) {
            try { return new FileStream(path + ".lock", FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None); }
            catch (IOException error) when (((error.HResult & 0xffff) is 32 or 11 || OperatingSystem.IsMacOS() && error.HResult == 35) &&
                elapsed.Elapsed < TimeSpan.FromSeconds(5)) { Thread.Sleep(10); }
        }
    }
}
