using System.Diagnostics;

namespace RawLab.Windows;

public interface IMasterRecipePreviewBatchSession<TImage> : IDisposable where TImage : class
{
    TImage? Render(MasterRecipe recipe, Adjustments previewSettings, CancellationToken cancellationToken);
}

/// <summary>
/// Coordinates debounced background generation, cooperative cancellation, caching,
/// and memory-pressure/source-switch invalidation for live master recipe thumbnails.
/// </summary>
public sealed class MasterRecipePreviewCoordinator<TImage> : IDisposable where TImage : class
{
    private sealed class DelegateBatchSession(
        MasterRecipePreviewKey key,
        Func<MasterRecipePreviewKey, MasterRecipe, Adjustments, CancellationToken, TImage?> render)
        : IMasterRecipePreviewBatchSession<TImage>
    {
        public TImage? Render(MasterRecipe recipe, Adjustments previewSettings, CancellationToken cancellationToken) =>
            render(key, recipe, previewSettings, cancellationToken);

        public void Dispose() { }
    }

    private readonly object gate = new();
    private readonly MasterRecipePreviewCache<TImage> cache = new();
    private readonly Func<MasterRecipePreviewKey, IMasterRecipePreviewBatchSession<TImage>> createSession;
    private readonly Action<string, TImage> onPreviewReady;
    private readonly Action onResetPreviews;
    private readonly Action? onEvictResources;
    private readonly Action<Action> dispatchUi;
    private readonly Func<bool> isUnderMemoryPressure;
    private readonly IReadOnlyList<MasterRecipe> recipes;
    private readonly int debounceMs;

    private CancellationTokenSource? activeCts;
    private MasterRecipePreviewKey? activeRunKey;
    private Task activeTask = Task.CompletedTask;
    private bool disposed;

    public MasterRecipePreviewCoordinator(
        Func<MasterRecipePreviewKey, IMasterRecipePreviewBatchSession<TImage>> createSession,
        Action<string, TImage> onPreviewReady,
        Action onResetPreviews,
        Action<Action> dispatchUi,
        Func<bool>? isUnderMemoryPressure = null,
        IReadOnlyList<MasterRecipe>? recipes = null,
        int debounceMs = MasterRecipePreviewPlanner.RefreshDebounceMs,
        Action? onEvictResources = null)
    {
        this.createSession = createSession ?? throw new ArgumentNullException(nameof(createSession));
        this.onPreviewReady = onPreviewReady ?? throw new ArgumentNullException(nameof(onPreviewReady));
        this.onResetPreviews = onResetPreviews ?? throw new ArgumentNullException(nameof(onResetPreviews));
        this.onEvictResources = onEvictResources;
        this.dispatchUi = dispatchUi ?? throw new ArgumentNullException(nameof(dispatchUi));
        this.isUnderMemoryPressure = isUnderMemoryPressure ?? (() => false);
        this.recipes = recipes ?? MasterRecipe.All;
        this.debounceMs = Math.Max(0, debounceMs);
    }

    public MasterRecipePreviewCoordinator(
        Func<MasterRecipePreviewKey, MasterRecipe, Adjustments, CancellationToken, TImage?> renderRecipe,
        Action<string, TImage> onPreviewReady,
        Action onResetPreviews,
        Action<Action> dispatchUi,
        Func<bool>? isUnderMemoryPressure = null,
        IReadOnlyList<MasterRecipe>? recipes = null,
        int debounceMs = MasterRecipePreviewPlanner.RefreshDebounceMs,
        Action? onEvictResources = null)
        : this(
            key => new DelegateBatchSession(key, renderRecipe ?? throw new ArgumentNullException(nameof(renderRecipe))),
            onPreviewReady,
            onResetPreviews,
            dispatchUi,
            isUnderMemoryPressure,
            recipes,
            debounceMs,
            onEvictResources)
    {
    }

    public MasterRecipePreviewKey? Key
    {
        get { lock (gate) return cache.Key; }
    }

    public ulong Generation
    {
        get { lock (gate) return cache.Generation; }
    }

    public int CachedCount
    {
        get { lock (gate) return cache.Count; }
    }

    public Task CurrentRunTask
    {
        get { lock (gate) return activeTask; }
    }

    public bool TryGetCachedImage(string recipeId, out TImage? image)
    {
        lock (gate) return cache.TryGetImage(recipeId, out image);
    }

    public void Sync(
        MasterRecipePreviewKey? key,
        Adjustments? baseSettings,
        bool panelVisible,
        bool yieldForPriorityWork,
        bool immediate = false)
    {
        if (IsDisposed) return;

        if (key == null || baseSettings == null || isUnderMemoryPressure())
        {
            ClearInternal(resetUiOnlyIfHadState: true);
            return;
        }

        CancellationTokenSource? toCancel = null;
        var shouldResetUi = false;
        (MasterRecipePreviewKey Key, Adjustments Snapshot, ulong Generation, IReadOnlyList<MasterRecipe> Pending, CancellationTokenSource Cts, bool Immediate)? pendingRun = null;

        lock (gate)
        {
            if (disposed) return;

            if (!panelVisible || yieldForPriorityWork)
            {
                toCancel = DetachActiveCtsLocked();
                if (cache.Key != null && cache.Key != key)
                {
                    shouldResetUi = cache.Clear();
                }
                else if (toCancel != null)
                {
                    cache.CancelInFlight();
                }
            }
            else
            {
                if (activeCts != null && !activeCts.IsCancellationRequested && activeRunKey == key)
                    return;

                if (cache.Key == key && cache.IsComplete(recipes))
                    return;

                toCancel = DetachActiveCtsLocked();
                var prepared = cache.Prepare(key, recipes);
                if (prepared != null)
                {
                    var (generation, pending, resetPrevious) = prepared.Value;
                    shouldResetUi = resetPrevious;
                    var cts = new CancellationTokenSource();
                    activeCts = cts;
                    activeRunKey = key;
                    pendingRun = (key, baseSettings.Clone(), generation, pending, cts, immediate);
                }
            }
        }

        SafeCancel(toCancel);
        if (!panelVisible)
            onEvictResources?.Invoke();
        if (shouldResetUi)
            DispatchResetIfEmpty();

        if (pendingRun is { } run)
        {
            bool shouldStart;
            lock (gate)
                shouldStart = !disposed && ReferenceEquals(activeCts, run.Cts);
            if (shouldStart)
            {
                var task = Task.Run(() => RunBatchAsync(run.Key, run.Snapshot, run.Generation, run.Pending, run.Cts, run.Immediate));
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

    public void HandleMemoryPressure() => Clear();

    public void ReapplyCachedPreviews()
    {
        KeyValuePair<string, TImage>[] snapshot;
        MasterRecipePreviewKey? key;
        lock (gate)
        {
            if (disposed || cache.Key == null || cache.Count == 0)
                return;
            key = cache.Key;
            snapshot = cache.Images.ToArray();
        }
        dispatchUi(() =>
        {
            foreach (var (recipeId, image) in snapshot)
            {
                if (IsImageStillCached(key, recipeId, image))
                    onPreviewReady(recipeId, image);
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

    private bool IsDisposed
    {
        get { lock (gate) return disposed; }
    }

    private void ClearInternal(bool resetUiOnlyIfHadState)
    {
        CancellationTokenSource? toCancel;
        bool shouldResetUi;
        lock (gate)
        {
            if (disposed) return;
            toCancel = DetachActiveCtsLocked();
            var hadContent = cache.Clear();
            shouldResetUi = !resetUiOnlyIfHadState || hadContent || toCancel != null;
        }
        SafeCancel(toCancel);
        onEvictResources?.Invoke();
        if (shouldResetUi)
            DispatchResetIfEmpty();
    }

    private async Task RunBatchAsync(
        MasterRecipePreviewKey key,
        Adjustments baseSnapshot,
        ulong generation,
        IReadOnlyList<MasterRecipe> pending,
        CancellationTokenSource cts,
        bool immediate)
    {
        var token = cts.Token;
        try
        {
            if (!immediate && debounceMs > 0)
                await Task.Delay(debounceMs, token).ConfigureAwait(false);

            if (token.IsCancellationRequested || !IsGenerationCurrent(generation, key))
                return;

            if (isUnderMemoryPressure())
            {
                ClearInternal(resetUiOnlyIfHadState: false);
                return;
            }

            using var session = createSession(key);
            for (var i = 0; i < pending.Count; i++)
            {
                if (token.IsCancellationRequested || !IsGenerationCurrent(generation, key))
                    return;

                if (isUnderMemoryPressure())
                {
                    ClearInternal(resetUiOnlyIfHadState: false);
                    return;
                }

                var recipe = pending[i];
                var previewSettings = MasterRecipePreviewPlanner.BuildPreviewSettings(baseSnapshot, recipe);

                TImage? rendered;
                try
                {
                    rendered = session.Render(recipe, previewSettings, token);
                }
                catch (OperationCanceledException)
                {
                    return;
                }
                catch (Exception ex)
                {
                    Trace.WriteLine($"Master recipe preview skipped for {recipe.Id}: {ex.Message}");
                    continue;
                }

                if (token.IsCancellationRequested || !IsGenerationCurrent(generation, key))
                    return;

                if (isUnderMemoryPressure())
                {
                    ClearInternal(resetUiOnlyIfHadState: false);
                    return;
                }

                if (rendered == null)
                    continue;

                bool accepted;
                lock (gate)
                {
                    if (disposed) return;
                    accepted = cache.Accept(rendered, recipe.Id, generation, key);
                }

                if (accepted)
                {
                    var capturedRecipeId = recipe.Id;
                    var capturedImage = rendered;
                    dispatchUi(() =>
                    {
                        if (IsImageStillCached(key, capturedRecipeId, capturedImage))
                            onPreviewReady(capturedRecipeId, capturedImage);
                    });
                }
            }
        }
        catch (OperationCanceledException)
        {
            // Expected when yielding or switching photos/baselines/HDR/closing.
        }
        catch (Exception ex)
        {
            Trace.WriteLine($"Master recipe preview batch failed: {ex.Message}");
        }
        finally
        {
            lock (gate)
            {
                if (ReferenceEquals(activeCts, cts))
                {
                    activeCts = null;
                    activeRunKey = null;
                }
            }
            cts.Dispose();
        }
    }

    private CancellationTokenSource? DetachActiveCtsLocked()
    {
        var existing = activeCts;
        activeCts = null;
        activeRunKey = null;
        return existing;
    }

    private static void SafeCancel(CancellationTokenSource? cts)
    {
        if (cts == null) return;
        try { cts.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    private bool IsGenerationCurrent(ulong generation, MasterRecipePreviewKey key)
    {
        lock (gate)
            return !disposed && cache.Generation == generation && cache.Key == key;
    }

    private bool IsImageStillCached(MasterRecipePreviewKey key, string recipeId, TImage image)
    {
        lock (gate)
            return !disposed && cache.Key == key && cache.TryGetImage(recipeId, out var cached) && ReferenceEquals(cached, image);
    }

    private bool HasAnyCachedImages()
    {
        lock (gate)
            return cache.Count > 0;
    }

    private void DispatchResetIfEmpty()
    {
        dispatchUi(() =>
        {
            if (!IsDisposed && !HasAnyCachedImages())
                onResetPreviews();
        });
    }
}
