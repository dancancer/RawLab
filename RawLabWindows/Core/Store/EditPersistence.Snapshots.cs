using System.Text.Json;

namespace RawLab.Windows;

public sealed partial class EditStore
{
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

    public EditSnapshotEntry EnsurePreAgentBaselineSnapshot(
        OriginalIdentity identity,
        PreAgentAutoSnapshotOptions options,
        SavedEdit? fallbackEdit = null)
    {
        ArgumentNullException.ThrowIfNull(identity);
        ArgumentNullException.ThrowIfNull(options);
        if (nativeDataDir == null)
            throw new EditSnapshotException(EditSnapshotFailure.UnsupportedStore, Loc.Text("当前存储不支持调色快照。"));

        lock (nativeProcessGate!)
        {
            using var storeHandle = OpenNativeHandle();
            var current = ReadNativeState(storeHandle, identity);
            return EnsurePreAgentBaselineSnapshotLocked(storeHandle, identity, current.Edit ?? fallbackEdit, fallbackEdit, options);
        }
    }

    private EditSnapshotEntry EnsurePreAgentBaselineSnapshotLocked(
        SafeStoreHandle storeHandle,
        OriginalIdentity identity,
        SavedEdit? currentEdit,
        SavedEdit? targetEdit,
        PreAgentAutoSnapshotOptions options)
    {
        var rendition = options.Rendition ??
            (currentEdit?.Settings.HDR is { Mode: HDRMode.Hdr } || targetEdit?.Settings.HDR is { Mode: HDRMode.Hdr }
                ? EditSnapshotRendition.Hdr
                : EditSnapshotRendition.Sdr);
        var renditionFilter = rendition == EditSnapshotRendition.Hdr ? "hdr" : "sdr";
        var handle = storeHandle.DangerousGetHandle();

        Native.DcpBlob listBlob = default;
        var listSt = Native.sony2fuji_edits_snapshots_list(handle, identity.Path, renditionFilter, ref listBlob);
        var listJson = Native.ConsumeBlobUtf8(ref listBlob);
        if (listSt != 0)
            throw CreateSnapshotNativeException(listSt, NativeStoreError(storeHandle, "Snapshot operation failed."));
        var existingList = ParseSnapshotListJson(listJson);
        var existingNames = existingList.Snapshots.Select(s => s.Name).ToHashSet(StringComparer.OrdinalIgnoreCase);

        var baseName = string.IsNullOrWhiteSpace(options.SnapshotName) ? "Before agent edit" : options.SnapshotName.Trim();
        var candidateName = baseName;
        if (existingNames.Contains(candidateName))
        {
            var counter = 2;
            while (existingNames.Contains($"{baseName} ({counter})"))
                counter++;
            candidateName = $"{baseName} ({counter})";
        }

        SavedEdit baselineEdit;
        if (currentEdit != null)
        {
            baselineEdit = currentEdit.Copy();
        }
        else
        {
            Adjustments defaults;
            try { defaults = PhotoInput.PrepareDefaultSettings(identity.Path); }
            catch { defaults = new Adjustments(); }
            if (rendition == EditSnapshotRendition.Hdr && defaults.HDR is not { Mode: HDRMode.Hdr })
            {
                defaults.HDR = new HDRSettings { Mode = HDRMode.Hdr };
            }
            baselineEdit = new SavedEdit(identity, defaults.Capture(), null);
        }

        var sanitizedEdit = rendition == EditSnapshotRendition.Sdr
            ? baselineEdit with { Settings = baselineEdit.Settings with { HDR = null } }
            : baselineEdit;

        var requestJson = JsonSerializer.Serialize(new
        {
            photo_key = identity.Path,
            rendition = renditionFilter,
            name = candidateName,
            schema_version = 23,
            payload = sanitizedEdit
        });

        var hadBeforeSeq = Native.sony2fuji_store_notify_sequence(handle, Native.StoreNotifyDomainEdits, out var beforeSeq) == Native.StatusOk;
        Native.DcpBlob createBlob = default;
        var status = Native.sony2fuji_edits_snapshots_create(handle, requestJson, ref createBlob);
        var json = Native.ConsumeBlobUtf8(ref createBlob);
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
