using System.IO;
using System.Runtime.InteropServices;
using System.Text.Json;
using Microsoft.Win32.SafeHandles;

namespace RawLab.Windows;

public sealed partial class EditStore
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
                        expMode = emEl.GetString() switch { "preview" => 1, "sensor" => 2, "preview_display" => 3, _ => 0 };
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
                    CopyExtraNativeSettings(sEl, winSettings);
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

    private static void CopyExtraNativeSettings(JsonElement sEl, Dictionary<string, object?> winSettings)
    {
        if (sEl.TryGetProperty("localMasks", out var lm) || sEl.TryGetProperty("local_masks", out lm))
            winSettings["LocalMasks"] = lm.Clone();
        if (sEl.TryGetProperty("spotHeal", out var sh) || sEl.TryGetProperty("spot_heal", out sh))
            winSettings["SpotHeal"] = sh.Clone();
        if ((sEl.TryGetProperty("captureSharpening", out var cs) || sEl.TryGetProperty("capture_sharpening", out cs)) &&
            cs.ValueKind == JsonValueKind.Object)
            winSettings["CaptureSharpening"] = CaptureSharpeningSettings.FromStoredJson(cs);
        if (sEl.TryGetProperty("recipeOverlay", out var ro) && ro.ValueKind == JsonValueKind.Object &&
            RecipeOverlay.TryParseCanonical(ro) is { } parsedOverlay)
            winSettings["RecipeOverlay"] = parsedOverlay.ToWindowsJsonObject();
    }

    private PhotoEditState SaveStateNative(
        OriginalIdentity identity,
        SavedEdit? edit,
        bool clearMigrationReceipt,
        PhotoEditState? expectedCurrent,
        EditProvenance? provenance = null,
        PreAgentAutoSnapshotOptions? autoSnapshot = null)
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
            if (recordUnchanged && !shouldClearReceipt && provenance == null)
                return current;

            if (edit != null && autoSnapshot != null && provenance is { SourceKind: var sk } && sk.IsAgent())
            {
                EnsurePreAgentBaselineSnapshotLocked(storeHandle, identity, current.Edit, edit, autoSnapshot);
            }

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
                var recordJson = SerializeNativeUpsertPayload(edit.Copy(), provenance);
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

    private EditProvenance ReadNativeProvenance(string photoPath)
    {
        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var json = ReadNativeEntryJson(storeHandle, photoPath);
            if (string.IsNullOrWhiteSpace(json))
                return EditProvenance.Default;
            using var doc = JsonDocument.Parse(json);
            return doc.RootElement.ValueKind == JsonValueKind.Object
                ? ParseProvenanceFromJsonElement(doc.RootElement)
                : EditProvenance.Default;
        }
    }

    internal static string SerializeNativeUpsertPayload(SavedEdit edit, EditProvenance? provenance)
    {
        if (provenance == null)
            return JsonSerializer.Serialize(edit);
        var normalized = provenance.Normalized();
        var rootNode = JsonSerializer.SerializeToNode(edit) as System.Text.Json.Nodes.JsonObject
            ?? throw new InvalidOperationException("Failed to serialize edit payload.");
        rootNode["source_kind"] = normalized.SourceKind.ToProtocolString();
        rootNode["source_note"] = normalized.SourceNote;
        rootNode["source_timestamp_ms"] = normalized.SourceTimestampMs;
        return rootNode.ToJsonString();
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
}
