using System.Diagnostics;
using System.IO;

namespace RawLab.Windows;

internal sealed record WarmPhotoSessionKey(
    OriginalIdentity Source,
    string? LutPath,
    OriginalIdentity? LutIdentity,
    AdjustmentSnapshot NormalizedSettings,
    int Edge,
    int GpuMode,
    string? AiModelDirectory,
    string AiDeviceID,
    bool IncludesCompare,
    CaptureSharpeningSettings? NeutralCaptureSharpening = null,
    DenoiseSettings? NeutralWaveletDenoise = null)
{
    internal static AdjustmentSnapshot NormalizeSettingsForWarmCache(string path, Adjustments settings)
    {
        var copy = settings.Clone();
        if (!PhotoInput.IsRaster(path))
            copy.ResolveWhiteBalance(null);
        else
            copy.ClearAsShotWhiteBalance();
        return copy.Capture();
    }

    internal static WarmPhotoSessionKey Create(
        string path,
        OriginalIdentity source,
        Adjustments settings,
        string? lutPath,
        OriginalIdentity? lutIdentity,
        int edge,
        int gpuMode,
        string? aiModelDirectory,
        string aiDeviceID,
        bool includesCompare,
        CaptureSharpeningSettings? baselineCaptureSharpening = null) =>
        new(
            source,
            lutPath == null ? null : Path.GetFullPath(lutPath),
            lutIdentity,
            NormalizeSettingsForWarmCache(path, settings),
            edge,
            gpuMode,
            aiModelDirectory,
            aiDeviceID,
            includesCompare,
            NeutralReference.ResolveNeutralCaptureSharpening(path, settings, baselineCaptureSharpening),
            NeutralReference.ResolveNeutralWaveletDenoise(path, settings));

    internal bool EngineMatches(OriginalIdentity currentSource, int gpuMode, string? aiModelDirectory) =>
        Source.SameFile(currentSource) &&
        GpuMode == gpuMode &&
        StringComparer.OrdinalIgnoreCase.Equals(AiModelDirectory, aiModelDirectory);

    internal bool MatchesExact(WarmPhotoSessionKey requested, bool requireCompare) =>
        EngineMatches(requested.Source, requested.GpuMode, requested.AiModelDirectory) &&
        StringComparer.OrdinalIgnoreCase.Equals(LutPath, requested.LutPath) &&
        ((LutIdentity == null && requested.LutIdentity == null) ||
         (LutIdentity != null && requested.LutIdentity != null && LutIdentity.SameFile(requested.LutIdentity))) &&
        Edge == requested.Edge &&
        StringComparer.Ordinal.Equals(AiDeviceID, requested.AiDeviceID) &&
        (!requireCompare || (IncludesCompare && NeutralCaptureSharpening == requested.NeutralCaptureSharpening && NeutralWaveletDenoise == requested.NeutralWaveletDenoise)) &&
        NormalizedSettings.SameAs(requested.NormalizedSettings);
}

internal sealed record WarmSessionEntry<TEngine, TFrame>(
    string CanonicalPath,
    OriginalIdentity Source,
    TEngine Engine,
    WarmPhotoSessionKey ExactKey,
    TFrame ExactFrame) where TEngine : class, IDisposable;

internal sealed class WarmPhotoSessionLru<TEngine, TFrame> : IDisposable where TEngine : class, IDisposable
{
    internal const int DefaultMaxStandby = 2;

    private readonly int maxStandby;
    private readonly List<WarmSessionEntry<TEngine, TFrame>> entries = new();

    internal WarmPhotoSessionLru(int maxStandby = DefaultMaxStandby)
    {
        this.maxStandby = Math.Max(1, maxStandby);
    }

    internal int Count => entries.Count;
    internal IReadOnlyList<string> OrderedPaths => entries.Select(e => e.CanonicalPath).ToArray();

    internal static string NormalizePath(string path) => Path.GetFullPath(path);

    internal WarmSessionEntry<TEngine, TFrame>? Take(
        string path,
        OriginalIdentity currentSource,
        int gpuMode,
        string? aiModelDirectory)
    {
        var canonical = NormalizePath(path);
        var index = FindIndex(canonical);
        if (index < 0) return null;
        var entry = entries[index];
        entries.RemoveAt(index);
        if (!entry.ExactKey.EngineMatches(currentSource, gpuMode, aiModelDirectory))
        {
            entry.Engine.Dispose();
            return null;
        }
        return entry;
    }

    internal TEngine? Park(WarmSessionEntry<TEngine, TFrame> entry, out List<TEngine>? evicted)
    {
        evicted = null;
        var existingIndex = FindIndex(entry.CanonicalPath);
        if (existingIndex >= 0)
        {
            var existing = entries[existingIndex];
            entries.RemoveAt(existingIndex);
            if (!ReferenceEquals(existing.Engine, entry.Engine))
                (evicted ??= new List<TEngine>()).Add(existing.Engine);
        }
        entries.Add(entry);
        while (entries.Count > maxStandby)
        {
            var oldest = entries[0];
            entries.RemoveAt(0);
            if (!ReferenceEquals(oldest.Engine, entry.Engine))
                (evicted ??= new List<TEngine>()).Add(oldest.Engine);
        }
        return null;
    }

    internal void Park(WarmSessionEntry<TEngine, TFrame> entry)
    {
        Park(entry, out var evicted);
        if (evicted != null)
        {
            foreach (var engineToDispose in evicted)
                engineToDispose.Dispose();
        }
    }

    internal bool ContainsFresh(string path, OriginalIdentity currentSource, int gpuMode, string? aiModelDirectory)
    {
        var canonical = NormalizePath(path);
        var index = FindIndex(canonical);
        if (index < 0) return false;
        return entries[index].ExactKey.EngineMatches(currentSource, gpuMode, aiModelDirectory);
    }

    internal WarmSessionEntry<TEngine, TFrame>[] DetachAll()
    {
        if (entries.Count == 0) return [];
        var snapshot = entries.ToArray();
        entries.Clear();
        return snapshot;
    }

    internal void Clear()
    {
        foreach (var entry in DetachAll())
            entry.Engine.Dispose();
    }

    public void Dispose() => Clear();

    private int FindIndex(string canonical)
    {
        for (var i = 0; i < entries.Count; i++)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(entries[i].CanonicalPath, canonical))
                return i;
        }
        return -1;
    }
}

internal readonly record struct PreviewRenderExecutionResult(
    RenderedImage? Neutral,
    RenderedImage? Result,
    bool WorkerLookAvailable,
    bool UsedWarmExactHit,
    bool WasProgressiveStage1,
    bool InputProfileDegraded);

internal sealed partial class PreviewRenderCoordinator
{
    private sealed record ActiveWarmSession(
        string CanonicalPath,
        OriginalIdentity Source,
        WarmPhotoSessionKey? ExactKey,
        PreviewFrame? ExactFrame);

    internal const int MaxStandbyWarmSessions = WarmPhotoSessionLru<RenderEngine, PreviewFrame>.DefaultMaxStandby;
    internal const int AdjacentPrefetchDebounceMs = 250;

    private readonly object nativeRenderGate = new();
    private readonly object warmSessionGate = new();
    private readonly object prefetchGate = new();
    private readonly WarmPhotoSessionLru<RenderEngine, PreviewFrame> warmSessions = new(MaxStandbyWarmSessions);
    private ActiveWarmSession? activeWarmSession;
    private long warmSessionEpoch;
    private IReadOnlyList<string> browsingFolderOrder = [];
    private int browsingDirection = 1;
    private string? lastOpenedCanonicalPath;
    private CancellationTokenSource? prefetchCts;
    private string? prefetchTargetCanonicalPath;

    internal bool PrefetchEnabled { get; set; } = true;
    internal Func<string, OriginalIdentity, (Adjustments Settings, string? Lut)?>? ResolvePrefetchState { get; set; }

    internal int WarmStandbyCount
    {
        get
        {
            lock (warmSessionGate) return warmSessions.Count;
        }
    }

    internal static bool ShouldRunProgressiveStage1(RenderWork work, bool adoptedWarmEngine) =>
        work.Interactive &&
        work.Refine &&
        !adoptedWarmEngine &&
        work.Edge > 0 &&
        !PhotoInput.IsRaster(work.File) &&
        !PhotoInput.IsX3f(work.File) &&
        !work.Settings.IsHDREditing &&
        !work.Settings.ActiveAIDenoise &&
        work.Settings.Geometry.IsIdentity;

    internal static string? PickAdjacentPrefetchCandidate(IReadOnlyList<string> folderOrder, string currentPath, int direction)
    {
        if (folderOrder.Count < 2 || string.IsNullOrWhiteSpace(currentPath)) return null;
        var currentIndex = -1;
        for (var i = 0; i < folderOrder.Count; i++)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(folderOrder[i], currentPath))
            {
                currentIndex = i;
                break;
            }
        }
        if (currentIndex < 0) return null;
        var step = direction < 0 ? -1 : 1;
        for (var attempt = 0; attempt < 2; attempt++)
        {
            var offset = attempt == 0 ? step : -step;
            var candidateIndex = currentIndex + offset;
            if (candidateIndex < 0 || candidateIndex >= folderOrder.Count) continue;
            var candidate = folderOrder[candidateIndex];
            if (!StringComparer.OrdinalIgnoreCase.Equals(candidate, currentPath) && LibraryEntry.IsImage(candidate))
                return candidate;
        }
        return null;
    }

    internal void UpdateBrowsingFolderOrder(IReadOnlyList<string>? ordered)
    {
        lock (prefetchGate)
        {
            browsingFolderOrder = ordered == null || ordered.Count == 0 ? [] : ordered.ToArray();
        }
    }

    internal void NotifyPhotoOpened(string path, IReadOnlyList<string>? folderOrder = null)
    {
        var canonical = WarmPhotoSessionLru<RenderEngine, PreviewFrame>.NormalizePath(path);
        lock (prefetchGate)
        {
            if (folderOrder != null && folderOrder.Count > 0 && ContainsPath(folderOrder, canonical))
                browsingFolderOrder = folderOrder.ToArray();
            if (lastOpenedCanonicalPath != null && browsingFolderOrder.Count > 1)
            {
                var prevIdx = IndexOfPath(browsingFolderOrder, lastOpenedCanonicalPath);
                var currIdx = IndexOfPath(browsingFolderOrder, canonical);
                if (prevIdx >= 0 && currIdx >= 0 && currIdx != prevIdx)
                    browsingDirection = currIdx > prevIdx ? 1 : -1;
            }
            lastOpenedCanonicalPath = canonical;
        }
        CancelAdjacentPrefetch(unlessMatchingPath: canonical);
    }

    internal void CancelAdjacentPrefetch(string? unlessMatchingPath = null)
    {
        CancellationTokenSource? toCancel = null;
        var keepCanonical = unlessMatchingPath == null ? null : WarmPhotoSessionLru<RenderEngine, PreviewFrame>.NormalizePath(unlessMatchingPath);
        lock (prefetchGate)
        {
            if (prefetchCts == null) return;
            if (keepCanonical != null && prefetchTargetCanonicalPath != null &&
                StringComparer.OrdinalIgnoreCase.Equals(keepCanonical, prefetchTargetCanonicalPath))
                return;
            toCancel = prefetchCts;
            prefetchCts = null;
            prefetchTargetCanonicalPath = null;
        }
        try { toCancel.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    internal void ClearActiveWarmFrame()
    {
        lock (warmSessionGate)
        {
            if (activeWarmSession is { } active)
                activeWarmSession = active with { ExactKey = null, ExactFrame = null };
        }
    }

    internal void InvalidateWarmSessionsAndPrefetch()
    {
        CancelAdjacentPrefetch();
        WarmSessionEntry<RenderEngine, PreviewFrame>[] detached;
        lock (warmSessionGate)
        {
            Volatile.Write(ref warmSessionEpoch, warmSessionEpoch + 1);
            activeWarmSession = null;
            detached = warmSessions.DetachAll();
        }
        foreach (var entry in detached)
            entry.Engine.Dispose();
    }

    private PreviewRenderExecutionResult ExecutePreviewRenderWork(
        RenderWork w,
        OriginalIdentity? beforeRenderSource,
        string? effectiveLut,
        bool effectiveDegraded,
        bool initialWorkerLookAvailable,
        AppPaths appPaths,
        string? modelDirectory,
        AIDiagnosticStore aiDiagnostics,
        string aiDeviceID,
        Action? renderStarted,
        Func<bool> shouldCancel)
    {
        if (RenderPreviewHook != null)
        {
            var hookFrame = RenderPreviewHook(w.File, w.Settings, effectiveLut, w.Edge, w.Interactive, w.Compare, renderStarted);
            return new(hookFrame.Neutral, hookFrame.Result, initialWorkerLookAvailable, UsedWarmExactHit: false, WasProgressiveStage1: false, hookFrame.InputProfileDegraded);
        }

        lock (nativeRenderGate)
        {
            var canonicalPath = WarmPhotoSessionLru<RenderEngine, PreviewFrame>.NormalizePath(w.File);
            var lutIdentity = effectiveLut == null ? null : ViewSourceState.TryReadIdentity(effectiveLut);
            var requestedKey = !effectiveDegraded && beforeRenderSource != null && !w.Settings.IsHDREditing && !w.Settings.ActiveAIDenoise && string.IsNullOrEmpty(w.IsolatedMaskLayerId)
                ? WarmPhotoSessionKey.Create(w.File, beforeRenderSource, w.Settings, effectiveLut, lutIdentity, w.Edge, w.GpuMode, modelDirectory, aiDeviceID, w.Compare, w.BaselineCaptureSharpening)
                : null;

            long renderEpoch;
            lock (warmSessionGate) renderEpoch = warmSessionEpoch;

            if (TryAdoptWarmSessionLocked(canonicalPath, beforeRenderSource, requestedKey, w.GpuMode, modelDirectory, w.Compare, out var instantFrame, out var adoptedWarmEngine))
            {
                return new(instantFrame!.Neutral, instantFrame.Result, initialWorkerLookAvailable, UsedWarmExactHit: true, WasProgressiveStage1: false, instantFrame.InputProfileDegraded);
            }

            var isInitialPreview = w.Interactive && w.Refine;
            var promotedWarmExact = adoptedWarmEngine &&
                isInitialPreview &&
                w.Edge == (w.ReferenceEdge ?? w.Edge) &&
                !w.Settings.IsHDREditing &&
                !w.Settings.ActiveAIDenoise;
            var progressiveStage1 = !promotedWarmExact && ShouldRunProgressiveStage1(w, adoptedWarmEngine);
            var renderInteractive = promotedWarmExact ? false : (progressiveStage1 || w.Interactive);

            var activeEngine = EnsureRenderEngine(appPaths, modelDirectory, aiDiagnostics, w.GpuMode, aiDeviceID);
            lock (warmSessionGate)
            {
                if (warmSessionEpoch == renderEpoch)
                {
                    if (beforeRenderSource != null)
                        activeWarmSession = new(canonicalPath, beforeRenderSource, null, null);
                    else
                        activeWarmSession = null;
                }
            }

            var workerLookAvailable = initialWorkerLookAvailable;
            var usedLut = effectiveLut;
            PreviewFrame frame;
            try
            {
                frame = activeEngine.RenderPreview(
                    w.File, w.Settings, usedLut, w.Edge, renderInteractive, w.Compare,
                    clipping: false, renderStarted: renderStarted, shouldCancel: shouldCancel,
                    progressiveStage1: progressiveStage1,
                    baselineCaptureSharpening: w.BaselineCaptureSharpening);
            }
            catch (FileNotFoundException) when (!w.Settings.IsHDREditing && usedLut != null && !File.Exists(usedLut))
            {
                workerLookAvailable = false;
                usedLut = null;
                frame = activeEngine.RenderPreview(
                    w.File, w.Settings, null, w.Edge, renderInteractive, w.Compare,
                    clipping: false, renderStarted: renderStarted, shouldCancel: shouldCancel,
                    progressiveStage1: progressiveStage1,
                    baselineCaptureSharpening: w.BaselineCaptureSharpening);
            }

            RecordActiveWarmSessionLocked(
                renderEpoch, canonicalPath, beforeRenderSource, w, usedLut, workerLookAvailable, effectiveDegraded,
                renderInteractive, progressiveStage1, modelDirectory, aiDeviceID, frame);

            return new(frame.Neutral, frame.Result, workerLookAvailable, UsedWarmExactHit: promotedWarmExact, WasProgressiveStage1: progressiveStage1, frame.InputProfileDegraded);
        }
    }

    private bool TryAdoptWarmSessionLocked(
        string canonicalPath,
        OriginalIdentity? beforeRenderSource,
        WarmPhotoSessionKey? requestedKey,
        int gpuMode,
        string? modelDirectory,
        bool compare,
        out PreviewFrame? instantFrame,
        out bool adoptedWarmEngine)
    {
        instantFrame = null;
        adoptedWarmEngine = false;
        if (beforeRenderSource == null) return false;

        WarmSessionEntry<RenderEngine, PreviewFrame>? taken;
        List<RenderEngine>? evictedToDispose = null;
        RenderEngine? oldEngineToDispose = null;
        lock (warmSessionGate)
        {
            var isSamePhoto = activeWarmSession != null &&
                StringComparer.OrdinalIgnoreCase.Equals(activeWarmSession.CanonicalPath, canonicalPath);
            if (isSamePhoto)
                return false;

            // Take-before-park: pop target standby entry first so revisiting the oldest warm entry
            // cannot self-evict when the outgoing active session is parked.
            taken = warmSessions.Take(canonicalPath, beforeRenderSource, gpuMode, modelDirectory);
            if (engine != null)
            {
                if (activeWarmSession is { ExactKey: { } prevKey, ExactFrame: { } prevFrame })
                {
                    warmSessions.Park(new(activeWarmSession.CanonicalPath, activeWarmSession.Source, engine, prevKey, prevFrame), out evictedToDispose);
                    engine = null;
                    activeWarmSession = null;
                }
                else if (taken != null)
                {
                    oldEngineToDispose = engine;
                    engine = null;
                    activeWarmSession = null;
                }
                else
                {
                    activeWarmSession = null;
                }
            }

            if (taken != null)
            {
                engine = taken.Engine;
                activeWarmSession = new(taken.CanonicalPath, taken.Source, taken.ExactKey, taken.ExactFrame);
            }
        }

        oldEngineToDispose?.Dispose();
        if (evictedToDispose != null)
        {
            foreach (var evicted in evictedToDispose)
                evicted.Dispose();
        }

        if (taken == null) return false;

        adoptedWarmEngine = true;
        if (requestedKey != null && taken.ExactKey.MatchesExact(requestedKey, requireCompare: compare))
        {
            instantFrame = compare
                ? taken.ExactFrame
                : new PreviewFrame(taken.ExactFrame.Result, taken.ExactFrame.Result, taken.ExactFrame.InputProfileDegraded);
            return true;
        }
        return false;
    }

    private void RecordActiveWarmSessionLocked(
        long renderEpoch,
        string canonicalPath,
        OriginalIdentity? beforeRenderSource,
        RenderWork w,
        string? usedLut,
        bool workerLookAvailable,
        bool effectiveDegraded,
        bool renderInteractive,
        bool progressiveStage1,
        string? modelDirectory,
        string aiDeviceID,
        PreviewFrame frame)
    {
        if (beforeRenderSource == null)
        {
            lock (warmSessionGate)
            {
                if (warmSessionEpoch == renderEpoch)
                    activeWarmSession = null;
            }
            return;
        }
        var postSource = ViewSourceState.TryReadIdentity(w.File);
        var exactCompleted = !renderInteractive &&
            !progressiveStage1 &&
            workerLookAvailable &&
            !effectiveDegraded &&
            !frame.InputProfileDegraded &&
            !w.Settings.IsHDREditing &&
            !w.Settings.ActiveAIDenoise &&
            string.IsNullOrEmpty(w.IsolatedMaskLayerId) &&
            postSource != null &&
            postSource.SameFile(beforeRenderSource) &&
            frame.Result.Histogram.Length == 768 &&
            (!w.Compare || frame.Neutral.Histogram.Length == 768);
        if (!exactCompleted)
        {
            lock (warmSessionGate)
            {
                if (warmSessionEpoch == renderEpoch)
                    activeWarmSession = new(canonicalPath, postSource ?? beforeRenderSource, null, null);
            }
            return;
        }
        var lutIdentity = usedLut == null ? null : ViewSourceState.TryReadIdentity(usedLut);
        var exactKey = WarmPhotoSessionKey.Create(
            w.File, postSource!, w.Settings, usedLut, lutIdentity,
            w.Edge, w.GpuMode, modelDirectory, aiDeviceID, w.Compare, w.BaselineCaptureSharpening);
        lock (warmSessionGate)
        {
            if (warmSessionEpoch == renderEpoch)
                activeWarmSession = new(canonicalPath, postSource!, exactKey, frame);
        }
    }

    private void MaybeScheduleAdjacentPrefetch(
        RenderWork settledWork,
        Host host,
        AppPaths appPaths,
        string? modelDirectory,
        AIDiagnosticStore aiDiagnostics,
        string aiDeviceID)
    {
        if (!PrefetchEnabled || RenderPreviewHook != null || ResolvePrefetchState == null ||
            disposed || host.IsClosing() || host.IsExporting() || host.IsInteracting() ||
            host.IsTransformActive() || scheduler.Busy ||
            settledWork.Settings.IsHDREditing || settledWork.Settings.ActiveAIDenoise || settledWork.Edge <= 0)
            return;

        string? candidate;
        lock (prefetchGate)
        {
            candidate = PickAdjacentPrefetchCandidate(browsingFolderOrder, settledWork.File, browsingDirection);
        }
        if (candidate == null) return;

        var canonicalCandidate = WarmPhotoSessionLru<RenderEngine, PreviewFrame>.NormalizePath(candidate);
        lock (prefetchGate)
        {
            if (prefetchCts != null && prefetchTargetCanonicalPath != null &&
                StringComparer.OrdinalIgnoreCase.Equals(prefetchTargetCanonicalPath, canonicalCandidate))
                return;
        }

        CancelAdjacentPrefetch();
        var cts = new CancellationTokenSource();
        lock (prefetchGate)
        {
            if (disposed)
            {
                cts.Dispose();
                return;
            }
            prefetchCts = cts;
            prefetchTargetCanonicalPath = canonicalCandidate;
        }

        var edge = settledWork.Edge;
        var gpuMode = settledWork.GpuMode;
        var stateResolver = ResolvePrefetchState;
        _ = Task.Run(() => RunAdjacentPrefetchAsync(
            candidate, canonicalCandidate, edge, gpuMode, appPaths, modelDirectory,
            aiDiagnostics, aiDeviceID, stateResolver, host, cts));
    }

    private async Task RunAdjacentPrefetchAsync(
        string candidatePath,
        string canonicalCandidate,
        int edge,
        int gpuMode,
        AppPaths appPaths,
        string? modelDirectory,
        AIDiagnosticStore aiDiagnostics,
        string aiDeviceID,
        Func<string, OriginalIdentity, (Adjustments Settings, string? Lut)?> stateResolver,
        Host host,
        CancellationTokenSource cts)
    {
        var token = cts.Token;
        try
        {
            await Task.Delay(AdjacentPrefetchDebounceMs, token).ConfigureAwait(false);
            if (token.IsCancellationRequested || disposed || host.IsClosing() ||
                host.IsExporting() || host.IsInteracting() || scheduler.Busy)
                return;

            var candidateSource = ViewSourceState.TryReadIdentity(candidatePath);
            if (candidateSource == null) return;

            var resolved = stateResolver(candidatePath, candidateSource);
            if (resolved is not { } state) return;
            var (candidateSettings, candidateLut) = state;
            if (candidateSettings.IsHDREditing || candidateSettings.ActiveAIDenoise) return;
            var lookAvailable = (!candidateSettings.RequiresLutFile || candidateLut != null) &&
                LookAvailabilityTracker.ProbeExists(false, candidateLut);
            if (!lookAvailable) return;

            long startEpoch;
            lock (warmSessionGate)
            {
                if (token.IsCancellationRequested || disposed || host.IsClosing()) return;
                if (activeWarmSession != null &&
                    StringComparer.OrdinalIgnoreCase.Equals(activeWarmSession.CanonicalPath, canonicalCandidate))
                    return;
                if (warmSessions.ContainsFresh(canonicalCandidate, candidateSource, gpuMode, modelDirectory))
                    return;
                startEpoch = warmSessionEpoch;
            }

            // Render on an isolated prefetch RenderEngine without holding nativeRenderGate so
            // foreground photo navigation, slider drags, and UI-thread invalidation are never blocked.
            var prefetchEngine = CreateRenderEngine(appPaths, modelDirectory, aiDiagnostics, gpuMode: gpuMode, aiDeviceID: aiDeviceID);
            var parked = false;
            List<RenderEngine>? evictedToDispose = null;
            try
            {
                var frame = prefetchEngine.RenderPreview(
                    candidatePath,
                    candidateSettings,
                    candidateLut,
                    edge,
                    interactive: false,
                    compare: false,
                    clipping: false,
                    renderStarted: null,
                    shouldCancel: () => token.IsCancellationRequested || disposed || host.IsClosing() ||
                        Volatile.Read(ref warmSessionEpoch) != startEpoch,
                    progressiveStage1: false);
                var afterSource = ViewSourceState.TryReadIdentity(candidatePath);
                if (!token.IsCancellationRequested && !disposed && !host.IsClosing() &&
                    !frame.InputProfileDegraded &&
                    frame.Result.Histogram.Length == 768 &&
                    afterSource != null && afterSource.SameFile(candidateSource))
                {
                    var lutIdentity = candidateLut == null ? null : ViewSourceState.TryReadIdentity(candidateLut);
                    var exactKey = WarmPhotoSessionKey.Create(
                        candidatePath, afterSource, candidateSettings, candidateLut, lutIdentity,
                        edge, gpuMode, modelDirectory, aiDeviceID, includesCompare: false);
                    lock (warmSessionGate)
                    {
                        var alreadyActive = activeWarmSession != null &&
                            StringComparer.OrdinalIgnoreCase.Equals(activeWarmSession.CanonicalPath, canonicalCandidate);
                        if (!token.IsCancellationRequested && !disposed && !host.IsClosing() &&
                            warmSessionEpoch == startEpoch &&
                            !alreadyActive &&
                            !warmSessions.ContainsFresh(canonicalCandidate, afterSource, gpuMode, modelDirectory))
                        {
                            warmSessions.Park(new(canonicalCandidate, afterSource, prefetchEngine, exactKey, frame), out evictedToDispose);
                            parked = true;
                        }
                    }
                }
            }
            finally
            {
                if (!parked) prefetchEngine.Dispose();
                if (evictedToDispose != null)
                {
                    foreach (var evicted in evictedToDispose)
                        evicted.Dispose();
                }
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
        {
            Trace.WriteLine($"Adjacent prefetch skipped for {candidatePath}: {ex.Message}");
        }
        finally
        {
            lock (prefetchGate)
            {
                if (ReferenceEquals(prefetchCts, cts))
                {
                    prefetchCts = null;
                    prefetchTargetCanonicalPath = null;
                }
            }
            cts.Dispose();
        }
    }

    internal static RenderedImage NormalizePublishedFrame(
        RenderedImage rendered,
        RenderedImage? previousResult,
        NeutralReferenceKey? previousAcceptedAfter,
        OriginalIdentity frameSource,
        Adjustments workSettings,
        bool wasProgressiveStage1)
    {
        var normalized = rendered;
        if (normalized.Lens == null &&
            previousResult?.Lens != null &&
            previousAcceptedAfter != null &&
            previousAcceptedAfter.Source.SameFile(frameSource) &&
            previousAcceptedAfter.Processing == workSettings.Processing &&
            previousAcceptedAfter.Lens == workSettings.Lens &&
            previousAcceptedAfter.X3fMode == workSettings.X3fMode &&
            previousAcceptedAfter.HDR == workSettings.IsHDREditing)
        {
            normalized = normalized with { Lens = previousResult.Lens };
        }
        if (wasProgressiveStage1 && normalized.CaptureSharpeningReport != null)
        {
            normalized = normalized with { CaptureSharpeningReport = null };
        }
        return normalized;
    }

    private static bool ContainsPath(IReadOnlyList<string> ordered, string canonicalPath) =>
        IndexOfPath(ordered, canonicalPath) >= 0;

    private static int IndexOfPath(IReadOnlyList<string> ordered, string canonicalPath)
    {
        for (var i = 0; i < ordered.Count; i++)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(ordered[i], canonicalPath))
                return i;
        }
        return -1;
    }
}
