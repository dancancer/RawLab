using System.Diagnostics;

namespace RawLab.Windows;

/// <summary>单张实时小图渲染请求，大师配方与胶片外观统一通过同一会话渲染。</summary>
public sealed record LookPreviewRenderRequest(
    LookPreviewDomain Domain,
    string ItemId,
    string SourceId,
    Adjustments PreviewSettings,
    string? LutPath);

public interface ILookPreviewBatchSession<TImage> : IDisposable where TImage : class
{
    TImage? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken);
}

/// <summary>同步给统一小图协调器的当前面板、基线与可见项快照。</summary>
public sealed record LookPreviewSyncState(
    MasterRecipePreviewKey? MasterRecipeKey,
    Adjustments? BaseSettings,
    bool MasterPanelVisible,
    IReadOnlySet<string>? VisibleMasterRecipeIds,
    FilmLookPreviewKey? FilmKey,
    bool FilmPanelVisible,
    IReadOnlyList<string>? OrderedFilmIds,
    IReadOnlySet<string>? VisibleFilmIds,
    bool YieldForPriorityWork,
    bool IsRaw = true,
    Func<string, bool>? IsFilmEligible = null);

/// <summary>大师配方与胶片外观共用的后台单槽串行小图调度器：防抖、可视优先、同照片改参保留旧图、换照片/内存吃紧立刻清空。</summary>
public sealed class LookPreviewCoordinator<TImage> : IDisposable where TImage : class
{
    private sealed class DelegateBatchSession(
        Func<LookPreviewRenderRequest, CancellationToken, TImage?> render)
        : ILookPreviewBatchSession<TImage>
    {
        public TImage? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken) =>
            render(request, cancellationToken);

        public void Dispose() { }
    }

    private sealed record PendingWork(
        LookPreviewItemId Item,
        string SourceId,
        ulong Generation,
        MasterRecipePreviewKey? MasterKey,
        FilmLookPreviewKey? FilmKey,
        Adjustments PreviewSettings,
        string? LutPath,
        bool IsVisible);

    private readonly object gate = new();
    private readonly SemaphoreSlim renderGate = new(1, 1);
    private readonly LookPreviewCache<TImage> cache;
    private readonly Func<string, ILookPreviewBatchSession<TImage>> createSession;
    private readonly Action<LookPreviewItemId, TImage> onPreviewReady;
    private readonly Action<LookPreviewItemId> onPreviewCleared;
    private readonly Action<LookPreviewDomain> onDomainReset;
    private readonly Action<Action> dispatchUi;
    private readonly Func<bool> isUnderMemoryPressure;
    private readonly Action? onEvictResources;
    private readonly IReadOnlyList<MasterRecipe> recipes;
    private readonly Dictionary<string, MasterRecipe> recipeById;
    private readonly int debounceMs;
    private readonly int filmNeighborPadding;

    private Adjustments? latestBaseSettings;
    private bool latestIsRaw = true;
    private bool masterPanelVisible;
    private HashSet<string> visibleMasterRecipeIds = new(StringComparer.Ordinal);
    private bool filmPanelVisible;
    private string[] orderedFilmIds = Array.Empty<string>();
    private HashSet<string> visibleFilmIds = new(StringComparer.OrdinalIgnoreCase);
    private Func<string, bool>? isFilmEligible;
    private bool yieldForPriorityWork;

    private CancellationTokenSource? activeCts;
    private Task activeTask = Task.CompletedTask;
    private LookPreviewItemId? runningItem;
    private bool runningItemWasVisible;
    private bool disposed;

    public LookPreviewCoordinator(
        Func<string, ILookPreviewBatchSession<TImage>> createSession,
        Action<LookPreviewItemId, TImage> onPreviewReady,
        Action<LookPreviewItemId> onPreviewCleared,
        Action<LookPreviewDomain> onDomainReset,
        Action<Action> dispatchUi,
        Func<bool>? isUnderMemoryPressure = null,
        IReadOnlyList<MasterRecipe>? recipes = null,
        int debounceMs = LookPreviewPlanner.RefreshDebounceMs,
        int maxCachedEntries = LookPreviewPlanner.DefaultMaxCachedEntries,
        int filmNeighborPadding = LookPreviewPlanner.DefaultFilmNeighborPadding,
        Action? onEvictResources = null)
    {
        this.createSession = createSession ?? throw new ArgumentNullException(nameof(createSession));
        this.onPreviewReady = onPreviewReady ?? throw new ArgumentNullException(nameof(onPreviewReady));
        this.onPreviewCleared = onPreviewCleared ?? throw new ArgumentNullException(nameof(onPreviewCleared));
        this.onDomainReset = onDomainReset ?? throw new ArgumentNullException(nameof(onDomainReset));
        this.dispatchUi = dispatchUi ?? throw new ArgumentNullException(nameof(dispatchUi));
        this.isUnderMemoryPressure = isUnderMemoryPressure ?? (() => false);
        this.onEvictResources = onEvictResources;
        this.recipes = recipes ?? MasterRecipe.All;
        recipeById = new Dictionary<string, MasterRecipe>(this.recipes.Count, StringComparer.Ordinal);
        foreach (var recipe in this.recipes)
            recipeById[recipe.Id] = recipe;
        this.debounceMs = Math.Max(0, debounceMs);
        this.filmNeighborPadding = Math.Max(0, filmNeighborPadding);
        cache = new LookPreviewCache<TImage>(maxCachedEntries);
    }

    public LookPreviewCoordinator(
        Func<LookPreviewRenderRequest, CancellationToken, TImage?> renderItem,
        Action<LookPreviewItemId, TImage> onPreviewReady,
        Action<LookPreviewItemId> onPreviewCleared,
        Action<LookPreviewDomain> onDomainReset,
        Action<Action> dispatchUi,
        Func<bool>? isUnderMemoryPressure = null,
        IReadOnlyList<MasterRecipe>? recipes = null,
        int debounceMs = LookPreviewPlanner.RefreshDebounceMs,
        int maxCachedEntries = LookPreviewPlanner.DefaultMaxCachedEntries,
        int filmNeighborPadding = LookPreviewPlanner.DefaultFilmNeighborPadding,
        Action? onEvictResources = null)
        : this(
            _ => new DelegateBatchSession(renderItem ?? throw new ArgumentNullException(nameof(renderItem))),
            onPreviewReady,
            onPreviewCleared,
            onDomainReset,
            dispatchUi,
            isUnderMemoryPressure,
            recipes,
            debounceMs,
            maxCachedEntries,
            filmNeighborPadding,
            onEvictResources)
    {
    }

    public MasterRecipePreviewKey? MasterRecipeKey { get { lock (gate) return cache.MasterRecipeKey; } }
    public FilmLookPreviewKey? FilmKey { get { lock (gate) return cache.FilmKey; } }
    public ulong MasterRecipeGeneration { get { lock (gate) return cache.MasterRecipeGeneration; } }
    public ulong FilmGeneration { get { lock (gate) return cache.FilmGeneration; } }
    public int CachedCount { get { lock (gate) return cache.TotalCount; } }
    public int CachedCountFor(LookPreviewDomain domain) { lock (gate) return cache.CountFor(domain); }
    public Task CurrentRunTask { get { lock (gate) return activeTask; } }

    public bool TryGetCachedImage(LookPreviewItemId item, out TImage? image)
    {
        lock (gate) return cache.TryGetImage(item, out image);
    }

    public void Sync(LookPreviewSyncState state, bool immediate = false)
    {
        ArgumentNullException.ThrowIfNull(state);
        if (IsDisposed) return;

        if (isUnderMemoryPressure())
        {
            ClearInternal(resetUiOnlyIfHadState: true);
            return;
        }

        CancellationTokenSource? toCancel = null;
        var resetMaster = false;
        var resetFilm = false;
        var evictEngine = false;
        (CancellationTokenSource Cts, bool Immediate)? pendingRun = null;

        lock (gate)
        {
            if (disposed) return;

            latestBaseSettings = state.BaseSettings?.Clone();
            latestIsRaw = state.IsRaw;
            masterPanelVisible = state.MasterPanelVisible;
            visibleMasterRecipeIds = state.VisibleMasterRecipeIds != null
                ? new HashSet<string>(state.VisibleMasterRecipeIds, StringComparer.Ordinal)
                : new HashSet<string>(StringComparer.Ordinal);
            filmPanelVisible = state.FilmPanelVisible;
            orderedFilmIds = state.OrderedFilmIds != null ? state.OrderedFilmIds.ToArray() : Array.Empty<string>();
            visibleFilmIds = state.VisibleFilmIds != null
                ? new HashSet<string>(state.VisibleFilmIds, StringComparer.OrdinalIgnoreCase)
                : new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            isFilmEligible = state.IsFilmEligible;
            yieldForPriorityWork = state.YieldForPriorityWork;

            var masterChanged = SyncDomainKeyLocked(
                LookPreviewDomain.MasterRecipe,
                state.MasterPanelVisible,
                state.MasterRecipeKey,
                out resetMaster);
            var filmChanged = SyncDomainKeyLocked(
                LookPreviewDomain.Film,
                state.FilmPanelVisible,
                state.FilmKey,
                out resetFilm);

            cache.TouchVisible(BuildProtectedVisibleLocked());

            var anyActive = (masterPanelVisible && cache.MasterRecipeKey != null && latestBaseSettings != null)
                || (filmPanelVisible && cache.FilmKey != null);
            evictEngine = !masterPanelVisible && !filmPanelVisible;

            if (!anyActive || yieldForPriorityWork)
            {
                toCancel = DetachActiveCtsLocked();
                if (toCancel != null)
                    cache.CancelInFlight();
            }
            else
            {
                var nextItem = NextPendingLocked();
                if (nextItem == null)
                {
                    toCancel = DetachActiveCtsLocked();
                }
                else if (ShouldRestartRunLocked(nextItem.Value, masterChanged, filmChanged))
                {
                    toCancel = DetachActiveCtsLocked();
                    var cts = new CancellationTokenSource();
                    activeCts = cts;
                    pendingRun = (cts, immediate);
                }
            }
        }

        SafeCancel(toCancel);
        if (evictEngine)
            onEvictResources?.Invoke();
        if (resetMaster)
            DispatchDomainResetIfEmpty(LookPreviewDomain.MasterRecipe);
        if (resetFilm)
            DispatchDomainResetIfEmpty(LookPreviewDomain.Film);

        StartPendingRun(pendingRun);
    }

    public void InvalidateFilmItems(IEnumerable<string> filmIds)
    {
        ArgumentNullException.ThrowIfNull(filmIds);
        if (IsDisposed) return;

        CancellationTokenSource? toCancel = null;
        IReadOnlyList<LookPreviewItemId> removed;
        (CancellationTokenSource Cts, bool Immediate)? pendingRun = null;

        lock (gate)
        {
            if (disposed) return;
            removed = cache.InvalidateFilmItems(filmIds);
            if (runningItem is { Domain: LookPreviewDomain.Film })
                toCancel = DetachActiveCtsLocked();
            if (activeCts == null && !yieldForPriorityWork && NextPendingLocked() != null)
            {
                var cts = new CancellationTokenSource();
                activeCts = cts;
                pendingRun = (cts, true);
            }
        }

        SafeCancel(toCancel);
        foreach (var item in removed)
            DispatchItemClearedIfAbsent(item);
        StartPendingRun(pendingRun);
    }

    public void CancelInFlight()
    {
        CancellationTokenSource? toCancel;
        lock (gate)
        {
            if (disposed) return;
            toCancel = DetachActiveCtsLocked();
            if (toCancel != null)
                cache.CancelInFlight();
        }
        SafeCancel(toCancel);
    }

    public void Clear() => ClearInternal(resetUiOnlyIfHadState: false);

    public void ClearDomain(LookPreviewDomain domain)
    {
        CancellationTokenSource? toCancel = null;
        bool hadContent;
        lock (gate)
        {
            if (disposed) return;
            if (runningItem is { Domain: var runningDomain } && runningDomain == domain)
                toCancel = DetachActiveCtsLocked();
            hadContent = cache.ClearDomain(domain);
        }
        SafeCancel(toCancel);
        if (hadContent)
            DispatchDomainResetIfEmpty(domain);
    }

    public void HandleMemoryPressure() => Clear();

    public void ReapplyCachedPreviews(LookPreviewDomain? domain = null)
    {
        IReadOnlyList<KeyValuePair<LookPreviewItemId, TImage>> snapshot;
        string? masterSource;
        string? filmSource;
        lock (gate)
        {
            if (disposed || cache.TotalCount == 0)
                return;
            masterSource = cache.MasterRecipeKey?.SourceId;
            filmSource = cache.FilmKey?.SourceId;
            snapshot = cache.SnapshotImages(domain);
        }
        if (snapshot.Count == 0) return;

        dispatchUi(() =>
        {
            foreach (var (item, image) in snapshot)
            {
                var expectedSource = item.Domain == LookPreviewDomain.MasterRecipe ? masterSource : filmSource;
                if (expectedSource != null && IsImageStillCached(item, expectedSource, image))
                    onPreviewReady(item, image);
            }
        });
    }

    public void Dispose()
    {
        CancellationTokenSource? toCancel;
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            toCancel = DetachActiveCtsLocked();
            cache.Clear();
        }
        SafeCancel(toCancel);
        onEvictResources?.Invoke();
    }

    private bool IsDisposed { get { lock (gate) return disposed; } }

    private bool SyncDomainKeyLocked(
        LookPreviewDomain domain,
        bool panelVisible,
        object? nextKey,
        out bool resetUi)
    {
        resetUi = false;
        if (domain == LookPreviewDomain.MasterRecipe)
        {
            var typed = (MasterRecipePreviewKey?)nextKey;
            if (typed == null || (!panelVisible && cache.MasterRecipeKey != typed))
            {
                var had = cache.ClearDomain(LookPreviewDomain.MasterRecipe);
                resetUi = had;
                return had;
            }
            var sync = cache.SyncMasterRecipeKey(typed);
            resetUi = sync.ClearedUi;
            return sync.Changed;
        }
        else
        {
            var typed = (FilmLookPreviewKey?)nextKey;
            if (typed == null || (!panelVisible && cache.FilmKey != typed))
            {
                var had = cache.ClearDomain(LookPreviewDomain.Film);
                resetUi = had;
                return had;
            }
            var sync = cache.SyncFilmKey(typed);
            resetUi = sync.ClearedUi;
            return sync.Changed;
        }
    }

    private bool ShouldRestartRunLocked(LookPreviewItemId nextItem, bool masterChanged, bool filmChanged)
    {
        if (activeCts == null || activeCts.IsCancellationRequested)
            return true;
        if (masterChanged && runningItem is null or { Domain: LookPreviewDomain.MasterRecipe })
            return true;
        if (filmChanged && runningItem is null or { Domain: LookPreviewDomain.Film })
            return true;
        // 若当前正在算非可见项，而新滚入的可见项已等待渲染，则立刻让位给可见项。
        if (runningItem != null && !runningItemWasVisible && IsItemCurrentlyVisibleLocked(nextItem))
            return true;
        return false;
    }

    private void StartPendingRun((CancellationTokenSource Cts, bool Immediate)? pendingRun)
    {
        if (pendingRun is not { } run) return;
        bool shouldStart;
        lock (gate)
            shouldStart = !disposed && ReferenceEquals(activeCts, run.Cts);
        if (shouldStart)
        {
            var task = Task.Run(() => RunLoopAsync(run.Cts, run.Immediate));
            lock (gate)
            {
                if (ReferenceEquals(activeCts, run.Cts))
                    activeTask = task;
            }
        }
        else
        {
            run.Cts.Dispose();
        }
    }

    private void ClearInternal(bool resetUiOnlyIfHadState)
    {
        CancellationTokenSource? toCancel;
        bool shouldReset;
        lock (gate)
        {
            if (disposed) return;
            toCancel = DetachActiveCtsLocked();
            var hadContent = cache.Clear();
            shouldReset = !resetUiOnlyIfHadState || hadContent || toCancel != null;
        }
        SafeCancel(toCancel);
        onEvictResources?.Invoke();
        if (shouldReset)
        {
            DispatchDomainResetIfEmpty(LookPreviewDomain.MasterRecipe);
            DispatchDomainResetIfEmpty(LookPreviewDomain.Film);
        }
    }

    private async Task RunLoopAsync(CancellationTokenSource cts, bool immediate)
    {
        var token = cts.Token;
        var gateHeld = false;
        ILookPreviewBatchSession<TImage>? session = null;
        string? sessionSourceId = null;
        try
        {
            if (!immediate && debounceMs > 0)
                await Task.Delay(debounceMs, token).ConfigureAwait(false);

            token.ThrowIfCancellationRequested();
            await renderGate.WaitAsync(token).ConfigureAwait(false);
            gateHeld = true;

            while (!token.IsCancellationRequested)
            {
                if (isUnderMemoryPressure())
                {
                    ClearInternal(resetUiOnlyIfHadState: false);
                    return;
                }

                var work = TryClaimNextWork(token);
                if (work == null)
                    return;

                if (session == null || !string.Equals(sessionSourceId, work.SourceId, StringComparison.Ordinal))
                {
                    session?.Dispose();
                    session = createSession(work.SourceId);
                    sessionSourceId = work.SourceId;
                }

                TImage? rendered;
                try
                {
                    var request = new LookPreviewRenderRequest(
                        work.Item.Domain,
                        work.Item.ItemId,
                        work.SourceId,
                        work.PreviewSettings,
                        work.LutPath);
                    rendered = session.Render(request, token);
                }
                catch (OperationCanceledException)
                {
                    return;
                }
                catch (Exception ex)
                {
                    if (token.IsCancellationRequested)
                        return;
                    Trace.WriteLine($"Look preview skipped for {work.Item}: {ex.Message}");
                    HandleFailure(work);
                    continue;
                }

                if (token.IsCancellationRequested)
                    return;

                if (isUnderMemoryPressure())
                {
                    ClearInternal(resetUiOnlyIfHadState: false);
                    return;
                }

                if (rendered == null)
                {
                    HandleFailure(work);
                    continue;
                }

                HandleSuccess(work, rendered);
            }
        }
        catch (OperationCanceledException)
        {
        }
        catch (Exception ex)
        {
            Trace.WriteLine($"Look preview batch failed: {ex.Message}");
        }
        finally
        {
            try
            {
                session?.Dispose();
            }
            finally
            {
                if (gateHeld)
                    renderGate.Release();
                lock (gate)
                {
                    if (ReferenceEquals(activeCts, cts))
                    {
                        activeCts = null;
                        runningItem = null;
                        runningItemWasVisible = false;
                    }
                }
                cts.Dispose();
            }
        }
    }

    private PendingWork? TryClaimNextWork(CancellationToken token)
    {
        lock (gate)
        {
            if (disposed || token.IsCancellationRequested || yieldForPriorityWork)
                return null;

            var next = NextPendingLocked();
            if (next == null)
            {
                runningItem = null;
                runningItemWasVisible = false;
                return null;
            }

            var item = next.Value;
            if (item.Domain == LookPreviewDomain.MasterRecipe)
            {
                if (cache.MasterRecipeKey is not { } masterKey || latestBaseSettings == null ||
                    !recipeById.TryGetValue(item.ItemId, out var recipe))
                    return null;
                var previewSettings = LookPreviewPlanner.BuildMasterRecipePreviewSettings(
                    latestBaseSettings,
                    recipe,
                    isRaw: latestIsRaw);
                var visible = IsItemCurrentlyVisibleLocked(item);
                runningItem = item;
                runningItemWasVisible = visible;
                return new PendingWork(
                    item,
                    masterKey.SourceId,
                    cache.MasterRecipeGeneration,
                    masterKey,
                    null,
                    previewSettings,
                    recipe.LutPath,
                    visible);
            }
            else
            {
                if (cache.FilmKey is not { } filmKey)
                    return null;
                var lutPath = string.IsNullOrEmpty(item.ItemId) ? null : item.ItemId;
                var visible = IsItemCurrentlyVisibleLocked(item);
                runningItem = item;
                runningItemWasVisible = visible;
                return new PendingWork(
                    item,
                    filmKey.SourceId,
                    cache.FilmGeneration,
                    null,
                    filmKey,
                    filmKey.NormalizedSettings.Restore(),
                    lutPath,
                    visible);
            }
        }
    }

    private void HandleSuccess(PendingWork work, TImage rendered)
    {
        List<LookPreviewItemId>? evicted = null;
        bool accepted;
        lock (gate)
        {
            if (disposed) return;
            var protectedVisible = BuildProtectedVisibleLocked();
            accepted = work.Item.Domain == LookPreviewDomain.MasterRecipe
                ? cache.AcceptMasterRecipe(rendered, work.Item.ItemId, work.Generation, work.MasterKey!, protectedVisible, out evicted)
                : cache.AcceptFilm(rendered, work.Item.ItemId, work.Generation, work.FilmKey!, protectedVisible, out evicted);
        }

        if (evicted != null)
        {
            for (var i = 0; i < evicted.Count; i++)
                DispatchItemClearedIfAbsent(evicted[i]);
        }

        if (accepted)
        {
            var capturedItem = work.Item;
            var capturedSource = work.SourceId;
            var capturedImage = rendered;
            dispatchUi(() =>
            {
                if (IsImageStillCached(capturedItem, capturedSource, capturedImage))
                    onPreviewReady(capturedItem, capturedImage);
            });
        }
    }

    private void HandleFailure(PendingWork work)
    {
        bool marked;
        lock (gate)
        {
            if (disposed) return;
            marked = work.Item.Domain == LookPreviewDomain.MasterRecipe
                ? cache.MarkMasterRecipeFailed(work.Item.ItemId, work.Generation, work.MasterKey!)
                : cache.MarkFilmFailed(work.Item.ItemId, work.Generation, work.FilmKey!);
        }

        if (marked)
            DispatchItemClearedIfAbsent(work.Item);
    }

    private LookPreviewItemId? NextPendingLocked() =>
        cache.NextPendingItem(
            masterPanelVisible: masterPanelVisible && latestBaseSettings != null,
            masterRecipes: recipes,
            visibleMasterRecipeIds: visibleMasterRecipeIds,
            filmPanelVisible: filmPanelVisible,
            orderedFilmIds: orderedFilmIds,
            visibleFilmIds: visibleFilmIds,
            filmNeighborPadding: filmNeighborPadding,
            isFilmEligible: isFilmEligible);

    private bool IsItemCurrentlyVisibleLocked(LookPreviewItemId item) => item.Domain == LookPreviewDomain.MasterRecipe
        ? masterPanelVisible && visibleMasterRecipeIds.Contains(item.ItemId)
        : filmPanelVisible && visibleFilmIds.Contains(item.ItemId);

    private HashSet<LookPreviewItemId> BuildProtectedVisibleLocked()
    {
        var protectedSet = new HashSet<LookPreviewItemId>();
        if (masterPanelVisible)
        {
            foreach (var id in visibleMasterRecipeIds)
                protectedSet.Add(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, id));
        }
        if (filmPanelVisible)
        {
            foreach (var id in visibleFilmIds)
                protectedSet.Add(new LookPreviewItemId(LookPreviewDomain.Film, id));
        }
        return protectedSet;
    }

    private CancellationTokenSource? DetachActiveCtsLocked()
    {
        var existing = activeCts;
        activeCts = null;
        runningItem = null;
        runningItemWasVisible = false;
        return existing;
    }

    private static void SafeCancel(CancellationTokenSource? cts)
    {
        if (cts == null) return;
        try { cts.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    private bool IsImageStillCached(LookPreviewItemId item, string expectedSourceId, TImage image)
    {
        lock (gate)
        {
            if (disposed) return false;
            var currentSource = item.Domain == LookPreviewDomain.MasterRecipe
                ? cache.MasterRecipeKey?.SourceId
                : cache.FilmKey?.SourceId;
            return string.Equals(currentSource, expectedSourceId, StringComparison.Ordinal)
                && cache.TryGetImage(item, out var cached)
                && ReferenceEquals(cached, image);
        }
    }

    private bool HasCachedImage(LookPreviewItemId item)
    {
        lock (gate) return !disposed && cache.HasImage(item);
    }

    private bool HasAnyCachedImagesFor(LookPreviewDomain domain)
    {
        lock (gate) return !disposed && cache.CountFor(domain) > 0;
    }

    private void DispatchItemClearedIfAbsent(LookPreviewItemId item)
    {
        dispatchUi(() =>
        {
            if (!IsDisposed && !HasCachedImage(item))
                onPreviewCleared(item);
        });
    }

    private void DispatchDomainResetIfEmpty(LookPreviewDomain domain)
    {
        dispatchUi(() =>
        {
            if (!IsDisposed && !HasAnyCachedImagesFor(domain))
                onDomainReset(domain);
        });
    }
}
