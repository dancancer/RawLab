namespace RawLab.Windows;

/// <summary>大师配方与胶片外观共用的有界 LRU 小图缓存与状态跟踪器。</summary>
public sealed class LookPreviewCache<TImage> where TImage : class
{
    private struct Entry
    {
        public TImage Image;
        public ulong LastUsed;
        public bool Stale;
    }

    private readonly Dictionary<LookPreviewItemId, Entry> entries = new();
    private readonly HashSet<string> failedMasterRecipeIds = new(StringComparer.Ordinal);
    private readonly HashSet<string> failedFilmIds = new(StringComparer.OrdinalIgnoreCase);
    private ulong clock;

    public LookPreviewCache(int maxEntries = LookPreviewPlanner.DefaultMaxCachedEntries)
    {
        MaxEntries = Math.Max(1, maxEntries);
    }

    public int MaxEntries { get; }
    public MasterRecipePreviewKey? MasterRecipeKey { get; private set; }
    public FilmLookPreviewKey? FilmKey { get; private set; }
    public ulong MasterRecipeGeneration { get; private set; }
    public ulong FilmGeneration { get; private set; }
    public int TotalCount => entries.Count;

    public int CountFor(LookPreviewDomain domain)
    {
        var count = 0;
        foreach (var item in entries.Keys)
        {
            if (item.Domain == domain) count++;
        }
        return count;
    }

    public bool TryGetImage(LookPreviewItemId item, out TImage? image)
    {
        if (entries.TryGetValue(item, out var entry))
        {
            image = entry.Image;
            return true;
        }
        image = null;
        return false;
    }

    public bool HasImage(LookPreviewItemId item) => entries.ContainsKey(item);

    public bool HasFailed(LookPreviewItemId item) => item.Domain == LookPreviewDomain.MasterRecipe
        ? failedMasterRecipeIds.Contains(item.ItemId)
        : failedFilmIds.Contains(item.ItemId);

    public IReadOnlyList<KeyValuePair<LookPreviewItemId, TImage>> SnapshotImages(LookPreviewDomain? domain = null)
    {
        var list = new List<KeyValuePair<LookPreviewItemId, TImage>>(entries.Count);
        foreach (var (key, entry) in entries)
        {
            if (domain == null || key.Domain == domain.Value)
                list.Add(new KeyValuePair<LookPreviewItemId, TImage>(key, entry.Image));
        }
        return list;
    }

    public bool Clear()
    {
        var hadContent = MasterRecipeKey != null || FilmKey != null || entries.Count > 0;
        unchecked
        {
            MasterRecipeGeneration++;
            FilmGeneration++;
        }
        MasterRecipeKey = null;
        FilmKey = null;
        entries.Clear();
        entries.TrimExcess();
        failedMasterRecipeIds.Clear();
        failedFilmIds.Clear();
        return hadContent;
    }

    public bool ClearDomain(LookPreviewDomain domain)
    {
        var hadContent = false;
        if (domain == LookPreviewDomain.MasterRecipe)
        {
            hadContent = MasterRecipeKey != null;
            unchecked { MasterRecipeGeneration++; }
            MasterRecipeKey = null;
            failedMasterRecipeIds.Clear();
        }
        else
        {
            hadContent = FilmKey != null;
            unchecked { FilmGeneration++; }
            FilmKey = null;
            failedFilmIds.Clear();
        }

        List<LookPreviewItemId>? toRemove = null;
        foreach (var key in entries.Keys)
        {
            if (key.Domain == domain)
                (toRemove ??= new List<LookPreviewItemId>()).Add(key);
        }
        if (toRemove != null)
        {
            hadContent = true;
            for (var i = 0; i < toRemove.Count; i++)
                entries.Remove(toRemove[i]);
        }
        return hadContent;
    }

    public void CancelInFlight(LookPreviewDomain? domain = null)
    {
        unchecked
        {
            if (domain is null or LookPreviewDomain.MasterRecipe)
                MasterRecipeGeneration++;
            if (domain is null or LookPreviewDomain.Film)
                FilmGeneration++;
        }
    }

    /// <summary>同步大师配方基线键：同一张照片仅改参数时保留旧图并标为待更新，换照片或清空时立即清掉旧图。</summary>
    public LookPreviewKeySyncResult SyncMasterRecipeKey(MasterRecipePreviewKey? nextKey)
    {
        if (nextKey == null)
        {
            var had = ClearDomain(LookPreviewDomain.MasterRecipe);
            return new LookPreviewKeySyncResult(had, had);
        }
        if (MasterRecipeKey == nextKey)
            return new LookPreviewKeySyncResult(false, false);

        var sameSource = MasterRecipeKey != null
            && string.Equals(MasterRecipeKey.SourceId, nextKey.SourceId, StringComparison.Ordinal);
        MasterRecipeKey = nextKey;
        unchecked { MasterRecipeGeneration++; }
        failedMasterRecipeIds.Clear();

        if (sameSource)
        {
            MarkDomainStale(LookPreviewDomain.MasterRecipe);
            return new LookPreviewKeySyncResult(true, false);
        }

        var removedAny = RemoveDomainEntries(LookPreviewDomain.MasterRecipe);
        return new LookPreviewKeySyncResult(true, removedAny);
    }

    /// <summary>同步胶片外观基线键：同一张照片仅改参数时保留旧图并标为待更新，换照片或清空时立即清掉旧图。</summary>
    public LookPreviewKeySyncResult SyncFilmKey(FilmLookPreviewKey? nextKey)
    {
        if (nextKey == null)
        {
            var had = ClearDomain(LookPreviewDomain.Film);
            return new LookPreviewKeySyncResult(had, had);
        }
        if (FilmKey == nextKey)
            return new LookPreviewKeySyncResult(false, false);

        var sameSource = FilmKey != null
            && string.Equals(FilmKey.SourceId, nextKey.SourceId, StringComparison.Ordinal);
        FilmKey = nextKey;
        unchecked { FilmGeneration++; }
        failedFilmIds.Clear();

        if (sameSource)
        {
            MarkDomainStale(LookPreviewDomain.Film);
            return new LookPreviewKeySyncResult(true, false);
        }

        var removedAny = RemoveDomainEntries(LookPreviewDomain.Film);
        return new LookPreviewKeySyncResult(true, removedAny);
    }

    /// <summary>外观被删除、重命名或替换时，立即作废对应胶片小图并返回实际移除的条目。</summary>
    public IReadOnlyList<LookPreviewItemId> InvalidateFilmItems(IEnumerable<string> ids)
    {
        ArgumentNullException.ThrowIfNull(ids);
        List<LookPreviewItemId>? removed = null;
        var touched = false;
        foreach (var id in ids)
        {
            touched = true;
            var item = new LookPreviewItemId(LookPreviewDomain.Film, id);
            failedFilmIds.Remove(id);
            if (entries.Remove(item))
                (removed ??= new List<LookPreviewItemId>()).Add(item);
        }
        if (touched)
            unchecked { FilmGeneration++; }
        return removed ?? (IReadOnlyList<LookPreviewItemId>)Array.Empty<LookPreviewItemId>();
    }

    /// <summary>标记当前可见项为最近使用，防止滚动或两面板同开时被 LRU 提前淘汰。</summary>
    public void TouchVisible(IEnumerable<LookPreviewItemId> items)
    {
        ArgumentNullException.ThrowIfNull(items);
        foreach (var item in items)
        {
            if (entries.TryGetValue(item, out var entry))
            {
                unchecked { clock++; }
                entry.LastUsed = clock;
                entries[item] = entry;
            }
        }
    }

    public bool AcceptMasterRecipe(
        TImage image,
        string recipeId,
        ulong generation,
        MasterRecipePreviewKey key,
        IReadOnlySet<LookPreviewItemId>? protectedVisible,
        out List<LookPreviewItemId>? evicted)
    {
        ArgumentNullException.ThrowIfNull(image);
        evicted = null;
        if (MasterRecipeGeneration != generation || MasterRecipeKey != key)
            return false;

        failedMasterRecipeIds.Remove(recipeId);
        Insert(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, recipeId), image, protectedVisible, out evicted);
        return true;
    }

    public bool AcceptFilm(
        TImage image,
        string filmId,
        ulong generation,
        FilmLookPreviewKey key,
        IReadOnlySet<LookPreviewItemId>? protectedVisible,
        out List<LookPreviewItemId>? evicted)
    {
        ArgumentNullException.ThrowIfNull(image);
        evicted = null;
        if (FilmGeneration != generation || FilmKey != key)
            return false;

        failedFilmIds.Remove(filmId);
        Insert(new LookPreviewItemId(LookPreviewDomain.Film, filmId), image, protectedVisible, out evicted);
        return true;
    }

    public bool MarkMasterRecipeFailed(string recipeId, ulong generation, MasterRecipePreviewKey key)
    {
        if (MasterRecipeGeneration != generation || MasterRecipeKey != key)
            return false;
        failedMasterRecipeIds.Add(recipeId);
        entries.Remove(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, recipeId));
        return true;
    }

    public bool MarkFilmFailed(string filmId, ulong generation, FilmLookPreviewKey key)
    {
        if (FilmGeneration != generation || FilmKey != key)
            return false;
        failedFilmIds.Add(filmId);
        entries.Remove(new LookPreviewItemId(LookPreviewDomain.Film, filmId));
        return true;
    }

    /// <summary>选出下一个最该渲染的小图：始终先算任一可见面板的当前可见项，再算邻近项与其余项。</summary>
    public LookPreviewItemId? NextPendingItem(
        bool masterPanelVisible,
        IReadOnlyList<MasterRecipe>? masterRecipes = null,
        IReadOnlySet<string>? visibleMasterRecipeIds = null,
        bool filmPanelVisible = false,
        IReadOnlyList<string>? orderedFilmIds = null,
        IReadOnlySet<string>? visibleFilmIds = null,
        int filmNeighborPadding = LookPreviewPlanner.DefaultFilmNeighborPadding,
        Func<string, bool>? isFilmEligible = null)
    {
        var masterPlan = (masterPanelVisible && MasterRecipeKey != null)
            ? LookPreviewPlanner.PrioritizedMasterRecipes(masterRecipes, visibleMasterRecipeIds)
            : (Visible: (IReadOnlyList<MasterRecipe>)Array.Empty<MasterRecipe>(), Remaining: (IReadOnlyList<MasterRecipe>)Array.Empty<MasterRecipe>());
        var filmPlan = (filmPanelVisible && FilmKey != null && orderedFilmIds != null && visibleFilmIds != null)
            ? LookPreviewPlanner.PrioritizedFilmWindow(orderedFilmIds, visibleFilmIds, filmNeighborPadding)
            : (Visible: (IReadOnlyList<string>)Array.Empty<string>(), Nearby: (IReadOnlyList<string>)Array.Empty<string>());

        for (var i = 0; i < filmPlan.Visible.Count; i++)
        {
            var id = filmPlan.Visible[i];
            if (isFilmEligible != null && !isFilmEligible(id)) continue;
            var item = new LookPreviewItemId(LookPreviewDomain.Film, id);
            if (NeedsRender(item)) return item;
        }
        for (var i = 0; i < masterPlan.Visible.Count; i++)
        {
            var item = new LookPreviewItemId(LookPreviewDomain.MasterRecipe, masterPlan.Visible[i].Id);
            if (NeedsRender(item)) return item;
        }
        for (var i = 0; i < filmPlan.Nearby.Count; i++)
        {
            var id = filmPlan.Nearby[i];
            if (isFilmEligible != null && !isFilmEligible(id)) continue;
            var item = new LookPreviewItemId(LookPreviewDomain.Film, id);
            if (NeedsRender(item)) return item;
        }
        for (var i = 0; i < masterPlan.Remaining.Count; i++)
        {
            var item = new LookPreviewItemId(LookPreviewDomain.MasterRecipe, masterPlan.Remaining[i].Id);
            if (NeedsRender(item)) return item;
        }
        return null;
    }

    public IReadOnlyList<string> PendingIds(
        LookPreviewDomain domain,
        bool masterPanelVisible,
        IReadOnlyList<MasterRecipe>? masterRecipes = null,
        IReadOnlySet<string>? visibleMasterRecipeIds = null,
        bool filmPanelVisible = false,
        IReadOnlyList<string>? orderedFilmIds = null,
        IReadOnlySet<string>? visibleFilmIds = null,
        int filmNeighborPadding = LookPreviewPlanner.DefaultFilmNeighborPadding,
        Func<string, bool>? isFilmEligible = null)
    {
        var result = new List<string>();
        if (domain == LookPreviewDomain.MasterRecipe)
        {
            if (!masterPanelVisible || MasterRecipeKey == null) return result;
            var plan = LookPreviewPlanner.PrioritizedMasterRecipes(masterRecipes, visibleMasterRecipeIds);
            foreach (var recipe in plan.Visible)
            {
                if (NeedsRender(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, recipe.Id)))
                    result.Add(recipe.Id);
            }
            foreach (var recipe in plan.Remaining)
            {
                if (NeedsRender(new LookPreviewItemId(LookPreviewDomain.MasterRecipe, recipe.Id)))
                    result.Add(recipe.Id);
            }
            return result;
        }

        if (!filmPanelVisible || FilmKey == null || orderedFilmIds == null || visibleFilmIds == null)
            return result;
        var filmPlan = LookPreviewPlanner.PrioritizedFilmWindow(orderedFilmIds, visibleFilmIds, filmNeighborPadding);
        foreach (var id in filmPlan.Visible)
        {
            if ((isFilmEligible == null || isFilmEligible(id)) && NeedsRender(new LookPreviewItemId(LookPreviewDomain.Film, id)))
                result.Add(id);
        }
        foreach (var id in filmPlan.Nearby)
        {
            if ((isFilmEligible == null || isFilmEligible(id)) && NeedsRender(new LookPreviewItemId(LookPreviewDomain.Film, id)))
                result.Add(id);
        }
        return result;
    }

    private bool NeedsRender(LookPreviewItemId item)
    {
        if (HasFailed(item)) return false;
        if (!entries.TryGetValue(item, out var entry)) return true;
        return entry.Stale;
    }

    private void MarkDomainStale(LookPreviewDomain domain)
    {
        List<LookPreviewItemId>? keys = null;
        foreach (var key in entries.Keys)
        {
            if (key.Domain == domain)
                (keys ??= new List<LookPreviewItemId>()).Add(key);
        }
        if (keys == null) return;
        for (var i = 0; i < keys.Count; i++)
        {
            var k = keys[i];
            var e = entries[k];
            e.Stale = true;
            entries[k] = e;
        }
    }

    private bool RemoveDomainEntries(LookPreviewDomain domain)
    {
        List<LookPreviewItemId>? keys = null;
        foreach (var key in entries.Keys)
        {
            if (key.Domain == domain)
                (keys ??= new List<LookPreviewItemId>()).Add(key);
        }
        if (keys == null) return false;
        for (var i = 0; i < keys.Count; i++)
            entries.Remove(keys[i]);
        return true;
    }

    private void Insert(
        LookPreviewItemId item,
        TImage image,
        IReadOnlySet<LookPreviewItemId>? protectedVisible,
        out List<LookPreviewItemId>? evicted)
    {
        evicted = null;
        unchecked { clock++; }
        entries[item] = new Entry { Image = image, LastUsed = clock, Stale = false };
        while (entries.Count > MaxEntries)
        {
            var victim = FindEvictionVictim(item, protectedVisible);
            if (victim == null) break;
            entries.Remove(victim.Value);
            (evicted ??= new List<LookPreviewItemId>()).Add(victim.Value);
        }
    }

    private LookPreviewItemId? FindEvictionVictim(
        LookPreviewItemId protectedCurrent,
        IReadOnlySet<LookPreviewItemId>? protectedVisible)
    {
        LookPreviewItemId? unprotectedVictim = null;
        var unprotectedMin = ulong.MaxValue;
        LookPreviewItemId? fallbackVictim = null;
        var fallbackMin = ulong.MaxValue;

        foreach (var (key, entry) in entries)
        {
            if (key == protectedCurrent) continue;
            if (entry.LastUsed < fallbackMin)
            {
                fallbackMin = entry.LastUsed;
                fallbackVictim = key;
            }
            if ((protectedVisible == null || !protectedVisible.Contains(key)) && entry.LastUsed < unprotectedMin)
            {
                unprotectedMin = entry.LastUsed;
                unprotectedVictim = key;
            }
        }
        return unprotectedVictim ?? fallbackVictim;
    }
}
