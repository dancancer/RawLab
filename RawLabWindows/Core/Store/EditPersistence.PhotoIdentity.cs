using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

public enum PhotoIdentityResolutionKind
{
    Exact,
    Relinked,
    Copied,
    NeedsDecision,
    None
}

public sealed record PhotoIdentityResolution(
    PhotoEditState State,
    PhotoIdentityResolutionKind Resolution,
    string MatchedFromKey = "",
    int CopiedSnapshotCount = 0,
    string CurrentFingerprint = "")
{
    public bool NeedsDecision => Resolution == PhotoIdentityResolutionKind.NeedsDecision;
}

public sealed record EditBackfillStepResult(
    int Processed,
    int Updated,
    int SkippedMissing,
    int SkippedCloudOnly,
    int RemainingEstimate,
    bool DoneForSession);

public sealed record EditIndexEntrySummary(
    string PhotoKey,
    string LookupKey,
    long FileSize,
    long MtimeNs,
    bool HasEdit,
    bool HasSnapshots);

public sealed record EditIndexSummary(
    IReadOnlyDictionary<string, EditIndexEntrySummary> EntriesByLookupKey,
    IReadOnlySet<long> CandidateSizes);

// 整个进程同时只跑一条后台指纹补算循环：一把锁、一个“有新东西”标记、低优先级后台线程。
internal sealed class EditStoreBackfillWorker
{
    internal static readonly EditStoreBackfillWorker Shared = new();

    private readonly object gate = new();
    private EditStore? activeStore;
    private string? activeDirectory;
    private long sessionId;
    private bool running;
    private bool hasPendingWork;
    private bool stoppedByError;
    private readonly HashSet<object> pauseOwners = [];
    private TimeSpan stepInterval = TimeSpan.FromMilliseconds(200);
    private TimeSpan writeDebounce = TimeSpan.FromSeconds(2);
    private uint maxItemsPerStep = 16;
    private long nextWakeTimestamp;
    private Action<EditBackfillStepResult, bool>? onStep;
    private Action<bool>? onFinished;
    private Action<Exception>? onDiagnostic;
    private Task? loopTask;

    internal void Start(
        EditStore store,
        TimeSpan? initialDelay = null,
        TimeSpan? stepInterval = null,
        TimeSpan? writeDebounce = null,
        uint maxItemsPerStep = 16,
        Action<EditBackfillStepResult, bool>? onStep = null,
        Action<bool>? onFinished = null,
        Action<Exception>? onDiagnostic = null)
    {
        if (!store.IsNativeSqliteBacked) return;
        var effectiveInitial = initialDelay ?? TimeSpan.FromSeconds(5);
        var effectiveStep = stepInterval ?? TimeSpan.FromMilliseconds(200);
        var effectiveDebounce = writeDebounce ?? TimeSpan.FromSeconds(2);
        if (effectiveInitial < TimeSpan.Zero) effectiveInitial = TimeSpan.Zero;
        if (effectiveStep < TimeSpan.Zero) effectiveStep = TimeSpan.Zero;
        if (effectiveDebounce < TimeSpan.Zero) effectiveDebounce = TimeSpan.Zero;

        Task? previousLoop;
        long currentSession;
        lock (gate)
        {
            previousLoop = loopTask;
            currentSession = ++sessionId;
            activeStore = store;
            activeDirectory = store.NormalizedDirectory;
            this.stepInterval = effectiveStep;
            this.writeDebounce = effectiveDebounce;
            this.maxItemsPerStep = Math.Max(1u, maxItemsPerStep);
            this.onStep = onStep;
            this.onFinished = onFinished;
            this.onDiagnostic = onDiagnostic;
            stoppedByError = false;
            hasPendingWork = false;
            nextWakeTimestamp = AddDuration(Stopwatch.GetTimestamp(), effectiveInitial);
            Monitor.PulseAll(gate);
        }

        if (previousLoop != null && !previousLoop.IsCompleted)
        {
            try { previousLoop.Wait(); } catch { }
        }

        lock (gate)
        {
            if (sessionId != currentSession || activeStore != store) return;
            running = true;
            loopTask = StartWorkerLoop(currentSession);
        }
    }

    internal void NotifyWriteSucceeded(EditStore store)
    {
        var dir = store.NormalizedDirectory;
        lock (gate)
        {
            if (activeStore == null || stoppedByError) return;
            if (!ReferenceEquals(activeStore, store) &&
                !StringComparer.OrdinalIgnoreCase.Equals(activeDirectory, dir))
                return;

            var deadline = AddDuration(Stopwatch.GetTimestamp(), writeDebounce);
            hasPendingWork = true;
            nextWakeTimestamp = deadline;
            if (!running)
            {
                running = true;
                var currentSession = sessionId;
                loopTask = StartWorkerLoop(currentSession);
            }
            Monitor.PulseAll(gate);
        }
    }

    internal void SetPaused(object owner, bool paused)
    {
        lock (gate)
        {
            if (paused) pauseOwners.Add(owner);
            else pauseOwners.Remove(owner);
            Monitor.PulseAll(gate);
        }
    }

    internal void StopForStore(EditStore store)
    {
        Task? toWait = null;
        lock (gate)
        {
            pauseOwners.Remove(store);
            if (ReferenceEquals(activeStore, store))
            {
                sessionId++;
                activeStore = null;
                activeDirectory = null;
                running = false;
                hasPendingWork = false;
                toWait = loopTask;
                Monitor.PulseAll(gate);
            }
        }
        WaitQuietly(toWait);
    }

    internal void StopForDirectory(string fullDir)
    {
        Task? toWait = null;
        lock (gate)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(activeDirectory, fullDir))
            {
                sessionId++;
                activeStore = null;
                activeDirectory = null;
                running = false;
                hasPendingWork = false;
                toWait = loopTask;
                Monitor.PulseAll(gate);
            }
        }
        WaitQuietly(toWait);
    }

    internal void StopAll()
    {
        Task? toWait;
        lock (gate)
        {
            sessionId++;
            activeStore = null;
            activeDirectory = null;
            running = false;
            hasPendingWork = false;
            pauseOwners.Clear();
            toWait = loopTask;
            Monitor.PulseAll(gate);
        }
        WaitQuietly(toWait);
    }

    internal bool IsActiveFor(EditStore store)
    {
        lock (gate)
            return ReferenceEquals(activeStore, store) && running;
    }

    private Task StartWorkerLoop(long expectedSession) =>
        Task.Factory.StartNew(
            () => RunLoop(expectedSession),
            CancellationToken.None,
            TaskCreationOptions.LongRunning,
            TaskScheduler.Default);

    private void RunLoop(long expectedSession)
    {
        var previousPriority = Thread.CurrentThread.Priority;
        try
        {
            try { Thread.CurrentThread.Priority = ThreadPriority.BelowNormal; } catch { }
            while (true)
            {
                EditStore store;
                uint maxItems;
                Action<EditBackfillStepResult, bool>? stepCallback;
                Action<bool>? finishedCallback;
                Action<Exception>? diagnosticCallback;

                lock (gate)
                {
                    while (true)
                    {
                        if (sessionId != expectedSession || activeStore == null || stoppedByError)
                        {
                            if (sessionId == expectedSession) running = false;
                            return;
                        }
                        if (pauseOwners.Count > 0)
                        {
                            Monitor.Wait(gate);
                            continue;
                        }
                        var now = Stopwatch.GetTimestamp();
                        if (now < nextWakeTimestamp)
                        {
                            var remainingMs = (int)Math.Clamp(
                                (nextWakeTimestamp - now) * 1000.0 / Stopwatch.Frequency,
                                1,
                                int.MaxValue);
                            Monitor.Wait(gate, remainingMs);
                            continue;
                        }
                        store = activeStore;
                        maxItems = maxItemsPerStep;
                        stepCallback = onStep;
                        finishedCallback = onFinished;
                        diagnosticCallback = onDiagnostic;
                        hasPendingWork = false;
                        break;
                    }
                }

                bool ShouldCancel()
                {
                    lock (gate)
                        return sessionId != expectedSession || stoppedByError || pauseOwners.Count > 0;
                }

                try
                {
                    var result = store.RunBackfillStep(maxItems, ShouldCancel);
                    if (result == null)
                    {
                        // 取消（暂停或停止）：回循环顶部重新判断。
                        continue;
                    }
                    try { stepCallback?.Invoke(result, false); } catch { }

                    var finished = false;
                    lock (gate)
                    {
                        if (sessionId != expectedSession) return;
                        if (result.DoneForSession)
                        {
                            // 在同一把锁里检查收尾期间是否又来了新保存，绝不漏掉。
                            if (hasPendingWork && !stoppedByError)
                            {
                                var now = Stopwatch.GetTimestamp();
                                if (nextWakeTimestamp <= now)
                                    nextWakeTimestamp = AddDuration(now, writeDebounce);
                                continue;
                            }
                            running = false;
                            finished = true;
                        }
                        else
                        {
                            nextWakeTimestamp = AddDuration(Stopwatch.GetTimestamp(), stepInterval);
                        }
                    }
                    if (finished)
                    {
                        try { finishedCallback?.Invoke(false); } catch { }
                        return;
                    }
                }
                catch (Exception error)
                {
                    Trace.TraceWarning("RawLab photo identity backfill failed: {0}", error.Message);
                    try { diagnosticCallback?.Invoke(error); } catch { }

                    Action<bool>? notifyFinished = null;
                    lock (gate)
                    {
                        if (sessionId == expectedSession)
                        {
                            stoppedByError = true;
                            running = false;
                            hasPendingWork = false;
                            notifyFinished = onFinished;
                        }
                    }
                    try { notifyFinished?.Invoke(true); } catch { }
                    return;
                }
            }
        }
        finally
        {
            try { Thread.CurrentThread.Priority = previousPriority; } catch { }
        }
    }

    private static long AddDuration(long timestamp, TimeSpan duration) =>
        duration <= TimeSpan.Zero
            ? timestamp
            : timestamp + (long)(duration.TotalSeconds * Stopwatch.Frequency);

    private static void WaitQuietly(Task? task)
    {
        if (task == null || task.IsCompleted) return;
        try { task.Wait(); } catch { }
    }
}

public sealed partial class EditStore
{
    private sealed record CachedResolvedEntry(
        OriginalIdentity Identity,
        PhotoEditState State,
        bool WasCloudSkipped);

    internal string NormalizedDirectory => NormalizeDirectoryKey(directory);

    public bool? SessionContentChangedDecision => sharedNativeStore?.SessionContentChangedDecision;

    public void SetSessionContentChangedDecision(bool? adoptPrevious)
    {
        if (sharedNativeStore != null)
            sharedNativeStore.SessionContentChangedDecision = adoptPrevious;
    }

    public static bool? GetSessionContentChangedDecision(string directory)
    {
        if (string.IsNullOrWhiteSpace(directory)) return null;
        return SharedNativeStores.TryGetValue(NormalizeDirectoryKey(directory), out var slot)
            ? slot.SessionContentChangedDecision
            : null;
    }

    public static void SetSessionContentChangedDecision(string directory, bool? adoptPrevious)
    {
        if (string.IsNullOrWhiteSpace(directory)) return;
        if (SharedNativeStores.TryGetValue(NormalizeDirectoryKey(directory), out var slot))
            slot.SessionContentChangedDecision = adoptPrevious;
    }

    public PhotoIdentityResolution InspectPhotoIdentity(string input, bool allowCloudDownload = false) =>
        InspectPhotoIdentity(OriginalIdentity.Read(input), allowCloudDownload);

    public PhotoIdentityResolution InspectPhotoIdentity(OriginalIdentity identity, bool allowCloudDownload = false)
    {
        ArgumentNullException.ThrowIfNull(identity);
        if (nativeDataDir != null)
            return ResolveNativeStateCached(identity, allowCloudDownload, preloadedIndex: null);
        var state = ReadRecord(ReadRegistry(), identity);
        return new PhotoIdentityResolution(
            state,
            state.Edit != null ? PhotoIdentityResolutionKind.Exact : PhotoIdentityResolutionKind.None);
    }

    public PhotoEditState ApplyContentChangedDecision(
        string input,
        string? currentFingerprint,
        bool adoptPrevious) =>
        ApplyContentChangedDecision(OriginalIdentity.Read(input), currentFingerprint, adoptPrevious);

    public PhotoEditState ApplyContentChangedDecision(
        OriginalIdentity identity,
        string? currentFingerprint,
        bool adoptPrevious)
    {
        ArgumentNullException.ThrowIfNull(identity);
        if (nativeDataDir == null)
            return new PhotoEditState(identity, null);

        var resolution = ApplyContentChangedDecisionNative(identity, currentFingerprint, adoptPrevious);
        NotifyChanged(resolution.State);
        return resolution.State;
    }

    public EditIndexSummary? ListPhotoIdentityIndex()
    {
        if (nativeDataDir == null) return null;
        using var lease = AcquireNativeLease();
        var (entries, candidateSizes) = ReadNativeIndexSummary(lease.Handle);
        return new EditIndexSummary(entries, candidateSizes);
    }

    public void StartPhotoIdentityBackfill(
        TimeSpan? initialDelay = null,
        TimeSpan? stepInterval = null,
        TimeSpan? writeDebounce = null,
        uint maxItemsPerStep = 16,
        Action<EditBackfillStepResult, bool>? onStep = null,
        Action<bool>? onFinished = null,
        Action<Exception>? onDiagnostic = null)
    {
        if (nativeDataDir == null || IsDisposed) return;
        EditStoreBackfillWorker.Shared.Start(
            this,
            initialDelay,
            stepInterval,
            writeDebounce,
            maxItemsPerStep,
            onStep,
            onFinished,
            onDiagnostic);
    }

    public void SetPhotoIdentityBackfillPaused(bool paused)
    {
        EditStoreBackfillWorker.Shared.SetPaused(this, paused);
    }

    public void StopPhotoIdentityBackfill()
    {
        EditStoreBackfillWorker.Shared.StopForStore(this);
    }

    internal bool IsPhotoIdentityBackfillActive => EditStoreBackfillWorker.Shared.IsActiveFor(this);

    internal EditBackfillStepResult? RunBackfillStep(uint maxItems, Func<bool> shouldCancel)
    {
        if (nativeDataDir == null) return null;
        using var lease = AcquireNativeLease();
        Native.StoreCancelCallback cancelCb = _ => shouldCancel() ? 1 : 0;
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_backfill_step(
            lease.Handle.DangerousGetHandle(),
            maxItems,
            cancelCb,
            IntPtr.Zero,
            ref blob);
        GC.KeepAlive(cancelCb);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st == Native.StatusCancelled)
            return null;
        if (st != Native.StatusOk)
            throw new IOException(NativeStoreError(lease.Handle, "Photo identity backfill step failed."));
        if (string.IsNullOrWhiteSpace(json))
            return new EditBackfillStepResult(0, 0, 0, 0, 0, true);

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        return new EditBackfillStepResult(
            Processed: root.TryGetProperty("processed", out var p) && p.TryGetInt32(out var pv) ? pv : 0,
            Updated: root.TryGetProperty("updated", out var u) && u.TryGetInt32(out var uv) ? uv : 0,
            SkippedMissing: root.TryGetProperty("skipped_missing", out var sm) && sm.TryGetInt32(out var smv) ? smv : 0,
            SkippedCloudOnly: root.TryGetProperty("skipped_cloud_only", out var sc) && sc.TryGetInt32(out var scv) ? scv : 0,
            RemainingEstimate: root.TryGetProperty("remaining_estimate", out var re) && re.TryGetInt32(out var rev) ? rev : 0,
            DoneForSession: root.TryGetProperty("done_for_session", out var d) && d.ValueKind == JsonValueKind.True);
    }

    private (Dictionary<string, EditIndexEntrySummary> Entries, HashSet<long> CandidateSizes) ReadNativeIndexSummary(SafeStoreHandle handle)
    {
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_list_index(handle.DangerousGetHandle(), ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);
        if (st != Native.StatusOk)
            throw new IOException(NativeStoreError(handle, "Failed to list edit identity index."));

        var entries = new Dictionary<string, EditIndexEntrySummary>(StringComparer.Ordinal);
        var sizes = new HashSet<long>();
        if (string.IsNullOrWhiteSpace(json))
            return (entries, sizes);

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        if (root.TryGetProperty("entries", out var entriesEl) && entriesEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in entriesEl.EnumerateArray())
            {
                if (item.ValueKind != JsonValueKind.Object) continue;
                var photoKey = item.TryGetProperty("photo_key", out var pk) && pk.ValueKind == JsonValueKind.String ? pk.GetString() ?? "" : "";
                var lookupKey = item.TryGetProperty("lookup_key", out var lk) && lk.ValueKind == JsonValueKind.String ? lk.GetString() ?? "" : AsciiLower(photoKey);
                if (string.IsNullOrEmpty(lookupKey)) continue;
                var fileSize = item.TryGetProperty("file_size", out var fs) && fs.TryGetInt64(out var fsv) ? fsv : 0L;
                var mtimeNs = item.TryGetProperty("mtime_ns", out var mt) && mt.TryGetInt64(out var mtv) ? mtv : 0L;
                var hasEdit = item.TryGetProperty("has_edit", out var he) && he.ValueKind == JsonValueKind.True;
                var hasSnapshots = item.TryGetProperty("has_snapshots", out var hs) && hs.ValueKind == JsonValueKind.True;
                entries[lookupKey] = new EditIndexEntrySummary(photoKey, lookupKey, fileSize, mtimeNs, hasEdit, hasSnapshots);
            }
        }
        if (root.TryGetProperty("candidate_sizes", out var sizesEl) && sizesEl.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in sizesEl.EnumerateArray())
            {
                if (item.TryGetInt64(out var sz) && sz >= 0)
                    sizes.Add(sz);
            }
        }
        return (entries, sizes);
    }

    private CachedNativeIndex GetOrLoadNativeIndex()
    {
        var stamp = CaptureNativeStoreStamp();
        if (stamp.Reliable)
        {
            lock (cacheGate)
            {
                if (cachedNativeIndex is { } existing && existing.Stamp == stamp)
                    return existing;
            }
        }

        using var lease = AcquireNativeLease();
        var beforeStamp = CaptureNativeStoreStamp();
        var hasSeqBefore = Native.sony2fuji_store_notify_sequence(
            lease.Handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seqBefore) == Native.StatusOk;

        if (beforeStamp.Reliable && hasSeqBefore)
        {
            lock (cacheGate)
            {
                if (cachedNativeIndex is { } existing &&
                    existing.Stamp == beforeStamp &&
                    existing.NotifySequence == seqBefore)
                    return existing;
            }
        }

        var (entries, candidateSizes) = ReadNativeIndexSummary(lease.Handle);
        var afterStamp = CaptureNativeStoreStamp();
        var hasSeqAfter = Native.sony2fuji_store_notify_sequence(
            lease.Handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seqAfter) == Native.StatusOk;
        var loaded = new CachedNativeIndex(afterStamp, hasSeqAfter ? seqAfter : seqBefore, entries, candidateSizes);

        if (beforeStamp.Reliable && afterStamp.Reliable && beforeStamp == afterStamp &&
            (!hasSeqBefore || !hasSeqAfter || seqBefore == seqAfter))
        {
            lock (cacheGate) cachedNativeIndex = loaded;
        }
        else
        {
            InvalidateNativeCache();
        }
        return loaded;
    }

    // 唯一一处按内容认照片入口：ReadState、ReadStates、InspectPhotoIdentity 均走此处。
    // 绝不持有 nativeProcessGate：核心内部会自己加锁，避免慢盘读图阻塞前台保存。
    private PhotoIdentityResolution ResolveNativeStateCached(
        OriginalIdentity identity,
        bool allowCloudDownload,
        CachedNativeIndex? preloadedIndex)
    {
        var lookupKey = AsciiLower(identity.Path);
        var index = preloadedIndex ?? GetOrLoadNativeIndex();

        // 位置不在索引里、文件大小也不在候选大小集合里：直接返回没有调整，不调核心不读照片。
        if (!index.Entries.ContainsKey(lookupKey) && !index.CandidateSizes.Contains(identity.Length))
            return new PhotoIdentityResolution(new PhotoEditState(identity, null), PhotoIdentityResolutionKind.None);

        if (index.TryGetResolved(lookupKey, out var cached) &&
            cached.Identity.SameFile(identity) &&
            !(cached.WasCloudSkipped && allowCloudDownload))
        {
            var kind = cached.State.Edit != null ? PhotoIdentityResolutionKind.Exact : PhotoIdentityResolutionKind.None;
            return new PhotoIdentityResolution(cached.State.Copy(), kind);
        }

        using var lease = AcquireNativeLease();
        var handle = lease.Handle;
        var hasKnownEntry = index.Entries.ContainsKey(lookupKey);
        var seqBefore = index.NotifySequence;
        var hasSeqBefore = true;
        if (hasKnownEntry)
        {
            hasSeqBefore = Native.sony2fuji_store_notify_sequence(
                handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out seqBefore) == Native.StatusOk;
        }

        var idJson = JsonSerializer.Serialize(identity);
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_resolve(
            handle.DangerousGetHandle(),
            identity.Path,
            idJson,
            allowCloudDownload ? 1 : 0,
            ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);

        if (st != Native.StatusOk)
        {
            var hasErrSeqAfter = Native.sony2fuji_store_notify_sequence(
                handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var errSeqAfter) == Native.StatusOk;
            if (hasErrSeqAfter && (!hasSeqBefore || errSeqAfter > seqBefore))
                RecordNativeWriteCommitted(handle, triggerMaintenance: false);
            throw new IOException(NativeStoreError(handle, "Failed to resolve photo identity."));
        }

        var resolved = ParseResolveResultJson(identity, json);
        var mayHaveMutated = hasKnownEntry ||
                             resolved.Resolution is PhotoIdentityResolutionKind.Relinked or PhotoIdentityResolutionKind.Copied;
        var mutated = false;
        if (mayHaveMutated)
        {
            var hasSeqAfter = Native.sony2fuji_store_notify_sequence(
                handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seqAfter) == Native.StatusOk;
            mutated = hasSeqAfter && (!hasSeqBefore || seqAfter > seqBefore);
            if (mutated)
            {
                // resolve 接回/复制/刷新身份会写库：更新己方写入标记，避免误判为外部改动、误报恢复或触发每日备份。
                RecordNativeWriteCommitted(handle, triggerMaintenance: false);
            }
        }
        if (resolved.NeedsDecision &&
            sharedNativeStore?.SessionContentChangedDecision is { } rememberedAdopt)
        {
            return ApplyContentChangedDecisionNative(
                identity,
                string.IsNullOrEmpty(resolved.CurrentFingerprint) ? null : resolved.CurrentFingerprint,
                rememberedAdopt);
        }

        if (!mutated && !resolved.NeedsDecision)
        {
            var cloudSkipped = !allowCloudDownload && string.IsNullOrEmpty(resolved.CurrentFingerprint) &&
                               resolved.Resolution == PhotoIdentityResolutionKind.None;
            index.SetResolved(lookupKey, new CachedResolvedEntry(identity, resolved.State.Copy(), cloudSkipped));
        }

        return resolved;
    }

    private PhotoIdentityResolution ApplyContentChangedDecisionNative(
        OriginalIdentity identity,
        string? currentFingerprint,
        bool adoptPrevious)
    {
        using var lease = AcquireNativeLease();
        var handle = lease.Handle;
        var hasSeqBefore = Native.sony2fuji_store_notify_sequence(
            handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seqBefore) == Native.StatusOk;

        var idJson = JsonSerializer.Serialize(identity);
        Native.DcpBlob blob = default;
        var st = Native.sony2fuji_edits_resolve_decision(
            handle.DangerousGetHandle(),
            identity.Path,
            idJson,
            string.IsNullOrEmpty(currentFingerprint) ? null : currentFingerprint,
            adoptPrevious ? 1 : 0,
            ref blob);
        var json = Native.ConsumeBlobUtf8(ref blob);

        var hasSeqAfter = Native.sony2fuji_store_notify_sequence(
            handle.DangerousGetHandle(), Native.StoreNotifyDomainEdits, out var seqAfter) == Native.StatusOk;
        if (hasSeqAfter && (!hasSeqBefore || seqAfter > seqBefore))
        {
            RecordNativeWriteCommitted(handle, triggerMaintenance: false);
        }

        if (st != Native.StatusOk)
            throw new IOException(NativeStoreError(handle, "Failed to apply photo content-changed decision."));

        return ParseResolveResultJson(identity, json);
    }

    private static PhotoIdentityResolution ParseResolveResultJson(OriginalIdentity currentIdentity, string json)
    {
        if (string.IsNullOrWhiteSpace(json))
            return new PhotoIdentityResolution(new PhotoEditState(currentIdentity, null), PhotoIdentityResolutionKind.None);

        using var doc = JsonDocument.Parse(json);
        var root = doc.RootElement;
        var resolutionText = root.TryGetProperty("resolution", out var rEl) && rEl.ValueKind == JsonValueKind.String
            ? rEl.GetString()
            : "none";
        var kind = resolutionText switch
        {
            "exact" => PhotoIdentityResolutionKind.Exact,
            "relinked" => PhotoIdentityResolutionKind.Relinked,
            "copied" => PhotoIdentityResolutionKind.Copied,
            "needs_decision" => PhotoIdentityResolutionKind.NeedsDecision,
            _ => PhotoIdentityResolutionKind.None
        };
        var found = root.TryGetProperty("found", out var fEl) && fEl.ValueKind == JsonValueKind.True;
        var matchedFromKey = root.TryGetProperty("matched_from_key", out var mEl) && mEl.ValueKind == JsonValueKind.String
            ? mEl.GetString() ?? ""
            : "";
        var copiedSnapshotCount = root.TryGetProperty("copied_snapshot_count", out var csEl) && csEl.TryGetInt32(out var csVal)
            ? csVal
            : 0;
        var currentFingerprint = root.TryGetProperty("current_fingerprint", out var fpEl) && fpEl.ValueKind == JsonValueKind.String
            ? fpEl.GetString() ?? ""
            : "";

        SavedEdit? savedEdit = null;
        if (found && root.TryGetProperty("record", out var recEl) && recEl.ValueKind == JsonValueKind.Object)
        {
            // 核心 resolve 返回 found == true 时直接采信，不再做第二次严格身份比对。
            var parsed = ParseNativeEntryToSavedEdit(recEl.GetRawText());
            if (parsed != null)
                savedEdit = parsed with { Identity = currentIdentity };
        }

        return new PhotoIdentityResolution(
            new PhotoEditState(currentIdentity, savedEdit),
            kind,
            matchedFromKey,
            copiedSnapshotCount,
            currentFingerprint);
    }
}
