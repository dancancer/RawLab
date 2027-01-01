using System.Collections.Concurrent;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class LookPreviewCoordinatorTests
{
    private static LookPreviewSyncState MakeFilmOnlyState(
        string sourceId,
        Adjustments settings,
        IReadOnlyList<string> orderedFilms,
        IReadOnlySet<string> visibleFilms,
        bool filmVisible = true,
        bool yield = false,
        bool isRaw = true) =>
        new(
            MasterRecipeKey: LookPreviewPlanner.MakeMasterRecipeKey(sourceId, settings, isRaw),
            BaseSettings: settings,
            MasterPanelVisible: false,
            VisibleMasterRecipeIds: null,
            FilmKey: LookPreviewPlanner.MakeFilmKey(sourceId, settings, isRaw),
            FilmPanelVisible: filmVisible,
            OrderedFilmIds: orderedFilms,
            VisibleFilmIds: visibleFilms,
            YieldForPriorityWork: yield,
            IsRaw: isRaw);

    [Fact]
    public async Task SamePhotoEdit_KeepsStalePreviewsUntilReplacedOneByOne_AndPhotoSwitchClearsImmediately()
    {
        var uiImages = new ConcurrentDictionary<LookPreviewItemId, string>();
        var resets = new ConcurrentBag<LookPreviewDomain>();
        var gateEditStart = new ManualResetEventSlim(false);
        var allowEditComplete = new ManualResetEventSlim(false);
        var editRenderStarted = false;

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, token) =>
            {
                var exp = req.PreviewSettings[Parameter.Exposure];
                if (exp > 0.1 && req.ItemId == "f0" && !editRenderStarted)
                {
                    editRenderStarted = true;
                    gateEditStart.Set();
                    allowEditComplete.Wait(TimeSpan.FromSeconds(5));
                    token.ThrowIfCancellationRequested();
                }
                return $"{req.SourceId}|{req.ItemId}|ev={exp:0.0}";
            },
            onPreviewReady: (item, img) => uiImages[item] = img,
            onPreviewCleared: item => uiImages.TryRemove(item, out _),
            onDomainReset: domain =>
            {
                resets.Add(domain);
                foreach (var k in uiImages.Keys.Where(k => k.Domain == domain).ToArray())
                    uiImages.TryRemove(k, out _);
            },
            dispatchUi: action => action(),
            debounceMs: 0);

        var s0 = new Adjustments();
        var films = new[] { "", "f0", "f1" };
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "", "f0", "f1" };
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s0, films, visible), immediate: true);
        await coordinator.CurrentRunTask;

        Assert.Equal(3, uiImages.Count);
        Assert.Equal("photoA.ARW|f0|ev=0.0", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);

        // 同一张照片改参数：旧图必须一直留在界面，不触发整栏清空。
        var s1 = s0.Clone();
        s1.Set(Parameter.Exposure, 0.8);
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s1, films, visible), immediate: true);
        var editTask = coordinator.CurrentRunTask;
        Assert.True(gateEditStart.Wait(TimeSpan.FromSeconds(5)));

        Assert.Empty(resets);
        Assert.Equal(3, uiImages.Count);
        Assert.Equal("photoA.ARW|f0|ev=0.0", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);
        Assert.Equal("photoA.ARW|f1|ev=0.0", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f1")]);

        allowEditComplete.Set();
        await editTask;
        Assert.Empty(resets);
        Assert.Equal("photoA.ARW|f0|ev=0.8", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);
        Assert.Equal("photoA.ARW|f1|ev=0.8", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f1")]);

        // 换照片：立刻清空旧图，绝不显示上一张照片的小图。
        coordinator.Sync(MakeFilmOnlyState("photoB.ARW", s1, films, visible, yield: true), immediate: true);
        Assert.Contains(LookPreviewDomain.Film, resets);
        Assert.Empty(uiImages);
        Assert.Equal(0, coordinator.CachedCountFor(LookPreviewDomain.Film));
    }

    [Fact]
    public async Task FailedItemFallsBackToIcon_CancelledItemKeepsOldPreview()
    {
        var uiImages = new ConcurrentDictionary<LookPreviewItemId, string>();
        var cleared = new ConcurrentBag<LookPreviewItemId>();
        var failF1 = false;
        var cancelEntered = new ManualResetEventSlim(false);
        var cancelRelease = new ManualResetEventSlim(false);
        var blockF0 = false;

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, token) =>
            {
                if (req.ItemId == "f1" && Volatile.Read(ref failF1))
                    throw new InvalidOperationException("broken lut");
                if (req.ItemId == "f0" && Volatile.Read(ref blockF0))
                {
                    cancelEntered.Set();
                    cancelRelease.Wait(TimeSpan.FromSeconds(5));
                    token.ThrowIfCancellationRequested();
                }
                return $"{req.SourceId}:{req.ItemId}:{req.PreviewSettings[Parameter.Exposure]:0.0}";
            },
            onPreviewReady: (item, img) => uiImages[item] = img,
            onPreviewCleared: item =>
            {
                cleared.Add(item);
                uiImages.TryRemove(item, out _);
            },
            onDomainReset: _ => uiImages.Clear(),
            dispatchUi: action => action(),
            debounceMs: 0);

        var films = new[] { "f0", "f1" };
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1" };
        var s0 = new Adjustments();
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s0, films, visible), immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(2, uiImages.Count);

        // 重算时 f0 被取消（主画面让路）-> 不算失败，旧图继续显示。
        Volatile.Write(ref blockF0, true);
        var s1 = s0.Clone();
        s1.Set(Parameter.Exposure, 0.5);
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s1, films, visible), immediate: true);
        var cancelledTask = coordinator.CurrentRunTask;
        Assert.True(cancelEntered.Wait(TimeSpan.FromSeconds(5)));

        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s1, films, visible, yield: true), immediate: true);
        cancelRelease.Set();
        await cancelledTask;

        Assert.Empty(cleared);
        Assert.Equal("photoA.ARW:f0:0.0", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);

        // 恢复后 f1 渲染失败 -> 仅 f1 退回图标，不弹错，f0 正常换成新图。
        Volatile.Write(ref blockF0, false);
        Volatile.Write(ref failF1, true);
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s1, films, visible, yield: false), immediate: true);
        await coordinator.CurrentRunTask;

        Assert.Equal("photoA.ARW:f0:0.5", uiImages[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);
        Assert.False(uiImages.ContainsKey(new LookPreviewItemId(LookPreviewDomain.Film, "f1")));
        Assert.Contains(new LookPreviewItemId(LookPreviewDomain.Film, "f1"), cleared);
    }

    [Fact]
    public async Task OffscreenFilmsAreSkipped_AndInvalidateFilmItemsClearsRenamedOrDeletedLookImmediately()
    {
        var renderedIds = new ConcurrentBag<string>();
        var uiImages = new ConcurrentDictionary<LookPreviewItemId, string>();

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                renderedIds.Add(req.ItemId);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (item, img) => uiImages[item] = img,
            onPreviewCleared: item => uiImages.TryRemove(item, out _),
            onDomainReset: _ => uiImages.Clear(),
            dispatchUi: action => action(),
            debounceMs: 0,
            filmNeighborPadding: 6);

        var ordered = Enumerable.Range(0, 30).Select(i => $"film-{i:D2}").ToArray();
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "film-00", "film-01", "film-02" };
        var settings = new Adjustments();

        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, ordered, visible), immediate: true);
        await coordinator.CurrentRunTask;

        // 仅渲染可见 3 项 + 后方 6 项 = 9 项，远端不可见项绝不算。
        Assert.Equal(9, renderedIds.Count);
        Assert.DoesNotContain("film-09", renderedIds);
        Assert.DoesNotContain("film-25", renderedIds);

        // 重命名或删除 film-01 时立即清掉其小图。
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, ordered, visible, yield: true), immediate: true);
        coordinator.InvalidateFilmItems(["film-01"]);
        Assert.False(uiImages.ContainsKey(new LookPreviewItemId(LookPreviewDomain.Film, "film-01")));
        Assert.False(coordinator.TryGetCachedImage(new LookPreviewItemId(LookPreviewDomain.Film, "film-01"), out _));
        Assert.True(uiImages.ContainsKey(new LookPreviewItemId(LookPreviewDomain.Film, "film-00")));
    }

    [Fact]
    public async Task BothPanelsOpen_ShareSingleConcurrentSlotAndBounded48EntryLruCache()
    {
        var activeCount = 0;
        var maxConcurrent = 0;
        var renderOrder = new ConcurrentQueue<LookPreviewItemId>();
        var sessionCreations = 0;

        using var coordinator = new LookPreviewCoordinator<string>(
            createSession: sourceId =>
            {
                Interlocked.Increment(ref sessionCreations);
                return new TrackingSession(
                    render: (req, _) =>
                    {
                        var now = Interlocked.Increment(ref activeCount);
                        try
                        {
                            int prev;
                            do
                            {
                                prev = Volatile.Read(ref maxConcurrent);
                                if (now <= prev) break;
                            } while (Interlocked.CompareExchange(ref maxConcurrent, now, prev) != prev);

                            Thread.Sleep(2);
                            renderOrder.Enqueue(new LookPreviewItemId(req.Domain, req.ItemId));
                            return $"{req.Domain}:{req.ItemId}";
                        }
                        finally
                        {
                            Interlocked.Decrement(ref activeCount);
                        }
                    });
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => { },
            dispatchUi: action => action(),
            debounceMs: 0,
            maxCachedEntries: 48,
            filmNeighborPadding: 6);

        var settings = new Adjustments();
        var orderedFilms = Enumerable.Range(0, 60).Select(i => $"film-{i:D2}").ToArray();
        var visibleFilms = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "film-00", "film-01", "film-02" };
        var visibleRecipes = new HashSet<string>(StringComparer.Ordinal) { MasterRecipe.All[0].Id, MasterRecipe.All[1].Id };

        coordinator.Sync(new LookPreviewSyncState(
            MasterRecipeKey: LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", settings, isRaw: true),
            BaseSettings: settings,
            MasterPanelVisible: true,
            VisibleMasterRecipeIds: visibleRecipes,
            FilmKey: LookPreviewPlanner.MakeFilmKey("photoA.ARW", settings, isRaw: true),
            FilmPanelVisible: true,
            OrderedFilmIds: orderedFilms,
            VisibleFilmIds: visibleFilms,
            YieldForPriorityWork: false,
            IsRaw: true), immediate: true);
        await coordinator.CurrentRunTask;

        // 两栏同开：同一时间只算一张、共享单一渲染会话，且先算可见项。
        Assert.Equal(1, Volatile.Read(ref maxConcurrent));
        Assert.Equal(1, Volatile.Read(ref sessionCreations));
        var order = renderOrder.ToArray();
        Assert.Equal(new LookPreviewItemId(LookPreviewDomain.Film, "film-00"), order[0]);
        Assert.Equal(new LookPreviewItemId(LookPreviewDomain.Film, "film-01"), order[1]);
        Assert.Equal(new LookPreviewItemId(LookPreviewDomain.Film, "film-02"), order[2]);
        Assert.Equal(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, MasterRecipe.All[0].Id), order[3]);
        Assert.Equal(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, MasterRecipe.All[1].Id), order[4]);

        // 连续滚动胶片面板产生超过 48 项后，两栏合计缓存绝不超过 48 张。
        for (var start = 6; start <= 54; start += 6)
        {
            var nextVisible = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            {
                $"film-{start:D2}",
                $"film-{start + 1:D2}",
                $"film-{start + 2:D2}"
            };
            coordinator.Sync(new LookPreviewSyncState(
                MasterRecipeKey: LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", settings, isRaw: true),
                BaseSettings: settings,
                MasterPanelVisible: true,
                VisibleMasterRecipeIds: visibleRecipes,
                FilmKey: LookPreviewPlanner.MakeFilmKey("photoA.ARW", settings, isRaw: true),
                FilmPanelVisible: true,
                OrderedFilmIds: orderedFilms,
                VisibleFilmIds: nextVisible,
                YieldForPriorityWork: false,
                IsRaw: true), immediate: true);
            await coordinator.CurrentRunTask;
            Assert.True(coordinator.CachedCount <= LookPreviewPlanner.DefaultMaxCachedEntries);
        }
        Assert.Equal(LookPreviewPlanner.DefaultMaxCachedEntries, coordinator.CachedCount);
        Assert.Equal(1, Volatile.Read(ref maxConcurrent));
    }

    [Fact]
    public async Task Coordinator_YieldsForPriorityWork_AndClearsOnMemoryPressureAndPanelClose()
    {
        var entered = new ManualResetEventSlim(false);
        var release = new ManualResetEventSlim(false);
        var underPressure = false;
        var evictions = 0;
        var renderCounts = new ConcurrentDictionary<string, int>(StringComparer.OrdinalIgnoreCase);

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, token) =>
            {
                if (req.ItemId == "f2" && !entered.IsSet)
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(5));
                    token.ThrowIfCancellationRequested();
                }
                renderCounts.AddOrUpdate(req.ItemId, 1, (_, c) => c + 1);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => { },
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref evictions));

        var films = new[] { "f0", "f1", "f2", "f3" };
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1", "f2", "f3" };
        var settings = new Adjustments();

        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible), immediate: true);
        var first = coordinator.CurrentRunTask;
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));

        // 主画面忙时让路，已算好的 f0/f1 保留。
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible, yield: true), immediate: true);
        release.Set();
        await first;
        Assert.Equal(2, coordinator.CachedCountFor(LookPreviewDomain.Film));

        // 恢复后只补算剩余的 f2/f3。
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible, yield: false), immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(4, coordinator.CachedCountFor(LookPreviewDomain.Film));
        Assert.All(films, id => Assert.Equal(1, renderCounts[id]));

        // 面板全关闭时回收底层引擎；内存吃紧时清空全部小图。
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible, filmVisible: false), immediate: true);
        Assert.Equal(1, Volatile.Read(ref evictions));

        Volatile.Write(ref underPressure, true);
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible, filmVisible: true), immediate: true);
        Assert.Equal(0, coordinator.CachedCount);
        Assert.True(Volatile.Read(ref evictions) >= 2);
    }

    [Fact]
    public async Task Coordinator_DebouncesRapidBaselineChanges_AndImmediateBypassesDebounce()
    {
        var renderedSources = new ConcurrentBag<string>();
        using (var debounced = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                renderedSources.Add(req.SourceId);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => { },
            dispatchUi: action => action(),
            debounceMs: 80))
        {
            var settings = new Adjustments();
            var films = new[] { "f0", "f1" };
            var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1" };
            debounced.Sync(MakeFilmOnlyState("photo1.ARW", settings, films, visible), immediate: false);
            debounced.Sync(MakeFilmOnlyState("photo2.ARW", settings, films, visible), immediate: false);
            debounced.Sync(MakeFilmOnlyState("photo3.ARW", settings, films, visible), immediate: false);
            await debounced.CurrentRunTask;

            Assert.Equal(2, debounced.CachedCountFor(LookPreviewDomain.Film));
            Assert.Equal("photo3.ARW", debounced.FilmKey?.SourceId);
            Assert.All(renderedSources, src => Assert.Equal("photo3.ARW", src));
        }

        var immediateCount = 0;
        using var immediateCoord = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                Interlocked.Increment(ref immediateCount);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => { },
            dispatchUi: action => action(),
            debounceMs: 5_000);

        var sw = System.Diagnostics.Stopwatch.StartNew();
        immediateCoord.Sync(MakeFilmOnlyState("photo-open.ARW", new Adjustments(), ["f0", "f1"], new HashSet<string> { "f0", "f1" }), immediate: true);
        await immediateCoord.CurrentRunTask;
        sw.Stop();

        Assert.Equal(2, Volatile.Read(ref immediateCount));
        Assert.True(sw.ElapsedMilliseconds < 2_500, $"Expected immediate sync to bypass 5000ms debounce, took {sw.ElapsedMilliseconds}ms");
    }

    [Fact]
    public async Task Coordinator_DropsStaleInFlightAndQueuedUiUpdatesOnPhotoSwitch()
    {
        var enteredSecond = new ManualResetEventSlim(false);
        var releaseStale = new ManualResetEventSlim(false);
        var sawCancellation = false;
        var delivered = new ConcurrentQueue<(LookPreviewItemId Item, string Image)>();
        var deferredUi = new ConcurrentQueue<Action>();
        var resets = new ConcurrentBag<LookPreviewDomain>();

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, token) =>
            {
                if (req.SourceId == "photoA.ARW" && req.ItemId == "f1")
                {
                    enteredSecond.Set();
                    releaseStale.Wait(TimeSpan.FromSeconds(5));
                    sawCancellation = token.IsCancellationRequested;
                    // 故意不抛取消异常，验证迟到返回值也被拦下。
                    return "STALE-PHOTO-A";
                }
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (item, img) => delivered.Enqueue((item, img)),
            onPreviewCleared: _ => { },
            onDomainReset: domain => resets.Add(domain),
            dispatchUi: action => deferredUi.Enqueue(action),
            debounceMs: 0);

        var settings = new Adjustments();
        var films = new[] { "f0", "f1" };
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1" };

        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", settings, films, visible), immediate: true);
        var taskA = coordinator.CurrentRunTask;
        Assert.True(enteredSecond.Wait(TimeSpan.FromSeconds(5)));

        // 在 f0 的 UI 回调仍积压在 deferredUi、f1 正在渲染时立刻清空换图。
        coordinator.Clear();
        Assert.Equal(0, coordinator.CachedCount);
        while (deferredUi.TryDequeue(out var action)) action();
        Assert.Empty(delivered);
        Assert.Contains(LookPreviewDomain.Film, resets);

        releaseStale.Set();
        await taskA;
        Assert.True(sawCancellation);
        while (deferredUi.TryDequeue(out var action)) action();
        Assert.Empty(delivered);

        coordinator.Sync(MakeFilmOnlyState("photoB.ARW", settings, films, visible), immediate: true);
        await coordinator.CurrentRunTask;
        while (deferredUi.TryDequeue(out var action)) action();

        Assert.Equal(2, delivered.Count);
        Assert.All(delivered, d => Assert.StartsWith("photoB.ARW:", d.Image, StringComparison.Ordinal));
    }

    [Fact]
    public async Task Coordinator_ClearsImmediatelyOnHdrEntryAndMidBatchMemoryPressure()
    {
        var underPressure = false;
        var resets = new ConcurrentBag<LookPreviewDomain>();
        var evictions = 0;

        using (var coord = new LookPreviewCoordinator<string>(
            renderItem: (req, _) => $"{req.SourceId}:{req.ItemId}",
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: d => resets.Add(d),
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref evictions)))
        {
            var sdr = new Adjustments();
            var films = new[] { "f0", "f1" };
            var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1" };
            coord.Sync(MakeFilmOnlyState("photoA.ARW", sdr, films, visible), immediate: true);
            await coord.CurrentRunTask;
            Assert.Equal(2, coord.CachedCount);

            // 切进 HDR（两键为 null）：立即清空并回收引擎。
            var hdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } };
            coord.Sync(MakeFilmOnlyState("photoA.ARW", hdr, films, visible, filmVisible: false), immediate: true);
            Assert.Equal(0, coord.CachedCount);
            Assert.Null(coord.FilmKey);
            Assert.Contains(LookPreviewDomain.Film, resets);
            Assert.True(Volatile.Read(ref evictions) >= 1);
        }

        // 算到一半内存吃紧：立即中止、清空缓存并回收资源。
        var midCalls = 0;
        var midResets = 0;
        var midEvictions = 0;
        using var midCoord = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                if (Interlocked.Increment(ref midCalls) == 2)
                    Volatile.Write(ref underPressure, true);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => Interlocked.Increment(ref midResets),
            dispatchUi: action => action(),
            isUnderMemoryPressure: () => Volatile.Read(ref underPressure),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref midEvictions));

        var manyFilms = Enumerable.Range(0, 6).Select(i => $"f{i}").ToArray();
        midCoord.Sync(MakeFilmOnlyState("photoA.ARW", new Adjustments(), manyFilms, new HashSet<string>(manyFilms)), immediate: true);
        await midCoord.CurrentRunTask;

        Assert.Equal(2, Volatile.Read(ref midCalls));
        Assert.Equal(0, midCoord.CachedCount);
        Assert.Null(midCoord.FilmKey);
        Assert.True(Volatile.Read(ref midResets) >= 1);
        Assert.True(Volatile.Read(ref midEvictions) >= 1);
    }

    [Fact]
    public async Task Coordinator_SkipsAllWorkWhenPanelClosed_AndReusesMasterRecipeCacheOnSameKeySync()
    {
        var renderCalls = 0;
        var resets = 0;
        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                Interlocked.Increment(ref renderCalls);
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => Interlocked.Increment(ref resets),
            dispatchUi: action => action(),
            debounceMs: 0);

        var settings = new Adjustments();
        var closedState = new LookPreviewSyncState(
            MasterRecipeKey: LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", settings, isRaw: true),
            BaseSettings: settings,
            MasterPanelVisible: false,
            VisibleMasterRecipeIds: null,
            FilmKey: LookPreviewPlanner.MakeFilmKey("photoA.ARW", settings, isRaw: true),
            FilmPanelVisible: false,
            OrderedFilmIds: ["f0", "f1"],
            VisibleFilmIds: new HashSet<string> { "f0", "f1" },
            YieldForPriorityWork: false,
            IsRaw: true);

        coordinator.Sync(closedState, immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(0, Volatile.Read(ref renderCalls));
        Assert.Equal(0, coordinator.CachedCount);

        // 打开大师配方面板渲染 13 项，随后切配方/改强度/对比度（同基线键）再次同步不得重算。
        coordinator.Sync(closedState with { MasterPanelVisible = true }, immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(MasterRecipe.All.Count, Volatile.Read(ref renderCalls));

        var edited = settings.Clone();
        edited.ApplyMasterRecipe(MasterRecipe.All[2]);
        edited.Set(Parameter.Strength, 0.5);
        edited.Set(Parameter.Contrast, 1.2);
        var sameMasterKey = LookPreviewPlanner.MakeMasterRecipeKey("photoA.ARW", edited, isRaw: true)!;
        Assert.Equal(closedState.MasterRecipeKey, sameMasterKey);

        coordinator.Sync(closedState with { MasterRecipeKey = sameMasterKey, BaseSettings = edited, MasterPanelVisible = true }, immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(MasterRecipe.All.Count, Volatile.Read(ref renderCalls));
        Assert.Equal(0, Volatile.Read(ref resets));
    }

    [Fact]
    public async Task Coordinator_EvictsResourcesOnDispose_AndReleasesGateWhenSessionDisposeThrows()
    {
        var evictions = 0;
        var throwOnFirstDispose = true;
        var secondRunRendered = 0;

        var coordinator = new LookPreviewCoordinator<string>(
            createSession: _ => new ThrowingDisposeSession(
                render: (req, _) =>
                {
                    if (!Volatile.Read(ref throwOnFirstDispose))
                        Interlocked.Increment(ref secondRunRendered);
                    return $"{req.SourceId}:{req.ItemId}";
                },
                shouldThrowOnDispose: () =>
                {
                    var should = Volatile.Read(ref throwOnFirstDispose);
                    Volatile.Write(ref throwOnFirstDispose, false);
                    return should;
                }),
            onPreviewReady: (_, _) => { },
            onPreviewCleared: _ => { },
            onDomainReset: _ => { },
            dispatchUi: action => action(),
            debounceMs: 0,
            onEvictResources: () => Interlocked.Increment(ref evictions));

        var s = new Adjustments();
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s, ["f0"], new HashSet<string> { "f0" }), immediate: true);
        await Assert.ThrowsAsync<InvalidOperationException>(() => coordinator.CurrentRunTask);

        // 即使前一次 session.Dispose() 抛出异常，锁也必须已释放，后续同步不会卡死。
        coordinator.Sync(MakeFilmOnlyState("photoB.ARW", s, ["f0"], new HashSet<string> { "f0" }), immediate: true);
        var completed = await Task.WhenAny(coordinator.CurrentRunTask, Task.Delay(TimeSpan.FromSeconds(5)));
        Assert.Same(coordinator.CurrentRunTask, completed);
        Assert.Equal(1, Volatile.Read(ref secondRunRendered));

        var beforeDisposeEvictions = Volatile.Read(ref evictions);
        coordinator.Dispose();
        Assert.Equal(beforeDisposeEvictions + 1, Volatile.Read(ref evictions));
    }

    [Fact]
    public async Task LivePreviewSwitchOff_BlocksAllWorkDropsInFlight_AndReEnableRendersImmediately()
    {
        var renderCount = 0;
        var entered = new ManualResetEventSlim(false);
        var release = new ManualResetEventSlim(false);
        var delivered = new ConcurrentDictionary<LookPreviewItemId, string>();
        var blockFirst = true;

        using var coordinator = new LookPreviewCoordinator<string>(
            renderItem: (req, _) =>
            {
                Interlocked.Increment(ref renderCount);
                if (Volatile.Read(ref blockFirst) && req.ItemId == "f0")
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(5));
                    // 故意忽略取消并返回，验证关开关后算完也不会再出现。
                    return "SHOULD-BE-DROPPED";
                }
                return $"{req.SourceId}:{req.ItemId}";
            },
            onPreviewReady: (item, img) => delivered[item] = img,
            onPreviewCleared: item => delivered.TryRemove(item, out _),
            onDomainReset: domain =>
            {
                foreach (var k in delivered.Keys.Where(k => k.Domain == domain).ToArray())
                    delivered.TryRemove(k, out _);
            },
            dispatchUi: action => action(),
            debounceMs: 0);

        var s0 = new Adjustments();
        var films = new[] { "f0", "f1", "f2" };
        var visible = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "f0", "f1" };

        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s0, films, visible), immediate: true);
        var inFlight = coordinator.CurrentRunTask;
        Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));

        // 正在算时关开关：清空并传两栏不可见，释放后那张算完也不能出现。
        coordinator.Clear();
        release.Set();
        await inFlight;
        Assert.Empty(delivered);
        Assert.Equal(0, coordinator.CachedCount);

        var callsAfterOff = Volatile.Read(ref renderCount);
        Volatile.Write(ref blockFirst, false);

        // 关开关后改参数、换照片、滚动、让路恢复：计算次数严格保持 0。
        var s1 = s0.Clone();
        s1.Set(Parameter.Exposure, 0.6);
        coordinator.Sync(MakeFilmOnlyState("photoA.ARW", s1, films, new HashSet<string> { "f1", "f2" }, filmVisible: false), immediate: true);
        await coordinator.CurrentRunTask;
        coordinator.Sync(MakeFilmOnlyState("photoB.ARW", s1, films, visible, filmVisible: false), immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal(callsAfterOff, Volatile.Read(ref renderCount));
        Assert.Empty(delivered);

        // 重新打开开关：可见项立刻出图。
        coordinator.Sync(MakeFilmOnlyState("photoB.ARW", s1, films, visible, filmVisible: true), immediate: true);
        await coordinator.CurrentRunTask;
        Assert.Equal("photoB.ARW:f0", delivered[new LookPreviewItemId(LookPreviewDomain.Film, "f0")]);
        Assert.Equal("photoB.ARW:f1", delivered[new LookPreviewItemId(LookPreviewDomain.Film, "f1")]);
    }

    private sealed class TrackingSession(Func<LookPreviewRenderRequest, CancellationToken, string?> render)
        : ILookPreviewBatchSession<string>
    {
        public string? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken) =>
            render(request, cancellationToken);

        public void Dispose() { }
    }

    private sealed class ThrowingDisposeSession(
        Func<LookPreviewRenderRequest, CancellationToken, string?> render,
        Func<bool> shouldThrowOnDispose)
        : ILookPreviewBatchSession<string>
    {
        public string? Render(LookPreviewRenderRequest request, CancellationToken cancellationToken) =>
            render(request, cancellationToken);

        public void Dispose()
        {
            if (shouldThrowOnDispose())
                throw new InvalidOperationException("simulated session dispose failure");
        }
    }
}
