using System.IO;

namespace RawLab.Windows;

internal enum ThumbnailPriority
{
    Visible = 0,
    Prefetch = 1
}

internal interface IThumbnailCacheOwner
{
    void EvictCachedThumbnail();
}

internal sealed class ThumbnailWorkHandle
{
    private readonly Action<ThumbnailPriority, long, int>? promote;

    internal ThumbnailWorkHandle(Action<ThumbnailPriority, long, int>? promote)
    {
        this.promote = promote;
    }

    internal static ThumbnailWorkHandle Completed { get; } = new(null);

    internal void Promote(ThumbnailPriority priority, long generation, int orderInBatch) =>
        promote?.Invoke(priority, generation, orderInBatch);
}

internal sealed class ThumbnailWorkQueue
{
    private abstract class QueuedWork
    {
        private CancellationTokenRegistration registration;
        private bool hasRegistration;
        internal ThumbnailPriority Priority;
        internal long Generation;
        internal int OrderInBatch;
        internal long Sequence;
        internal bool Started;
        internal bool Removed;
        internal abstract void Execute();
        internal abstract void CancelCompletion();

        internal void SetRegistrationLocked(CancellationTokenRegistration value)
        {
            registration = value;
            hasRegistration = true;
        }

        internal CancellationTokenRegistration TakeRegistrationLocked()
        {
            if (!hasRegistration) return default;
            var taken = registration;
            registration = default;
            hasRegistration = false;
            return taken;
        }
    }

    private sealed class QueuedWork<T> : QueuedWork
    {
        private readonly Func<CancellationToken, T> work;
        private readonly CancellationToken token;
        internal readonly TaskCompletionSource<T> Completion = new(TaskCreationOptions.RunContinuationsAsynchronously);

        internal QueuedWork(
            Func<CancellationToken, T> work,
            ThumbnailPriority priority,
            long generation,
            int orderInBatch,
            long sequence,
            CancellationToken token)
        {
            this.work = work;
            Priority = priority;
            Generation = generation;
            OrderInBatch = orderInBatch;
            Sequence = sequence;
            this.token = token;
        }

        internal override void Execute()
        {
            if (token.IsCancellationRequested)
            {
                Completion.TrySetCanceled(token);
                return;
            }
            try
            {
                var result = work(token);
                Completion.TrySetResult(result);
            }
            catch (OperationCanceledException ex)
            {
                Completion.TrySetCanceled(ex.CancellationToken.IsCancellationRequested ? ex.CancellationToken : token);
            }
            catch (Exception ex)
            {
                Completion.TrySetException(ex);
            }
        }

        internal override void CancelCompletion()
        {
            Completion.TrySetCanceled(token.IsCancellationRequested ? token : new CancellationToken(true));
        }
    }

    private readonly object gate = new();
    private readonly List<QueuedWork> pending = [];
    private readonly int maxConcurrency;
    private int activeWorkers;
    private long nextSequence;

    internal ThumbnailWorkQueue(int maxConcurrency = 4)
    {
        this.maxConcurrency = Math.Max(1, maxConcurrency);
    }

    internal int MaxConcurrency => maxConcurrency;
    internal int ActiveWorkers { get { lock (gate) return activeWorkers; } }
    internal int PendingCount { get { lock (gate) return pending.Count; } }

    internal Task<T> EnqueueAsync<T>(
        Func<CancellationToken, T> work,
        ThumbnailPriority priority,
        long generation,
        int orderInBatch,
        CancellationToken cancellation,
        out ThumbnailWorkHandle handle)
    {
        ArgumentNullException.ThrowIfNull(work);
        if (cancellation.IsCancellationRequested)
        {
            handle = ThumbnailWorkHandle.Completed;
            return Task.FromCanceled<T>(cancellation);
        }

        QueuedWork<T> item;
        var startWorker = false;
        lock (gate)
        {
            item = new QueuedWork<T>(work, priority, generation, orderInBatch, ++nextSequence, cancellation);
            pending.Add(item);
            if (activeWorkers < maxConcurrency)
            {
                activeWorkers++;
                startWorker = true;
            }
        }

        if (cancellation.CanBeCanceled)
        {
            var reg = cancellation.Register(() =>
            {
                CancellationTokenRegistration toDispose = default;
                var shouldCancel = false;
                lock (gate)
                {
                    if (!item.Started && !item.Removed)
                    {
                        item.Removed = true;
                        pending.Remove(item);
                        toDispose = item.TakeRegistrationLocked();
                        shouldCancel = true;
                    }
                }
                toDispose.Dispose();
                if (shouldCancel)
                    item.CancelCompletion();
            });

            var disposeNow = false;
            lock (gate)
            {
                if (item.Started || item.Removed)
                    disposeNow = true;
                else
                    item.SetRegistrationLocked(reg);
            }
            if (disposeNow)
                reg.Dispose();
        }

        handle = new ThumbnailWorkHandle((newPriority, newGeneration, newOrder) =>
        {
            lock (gate)
            {
                if (item.Started || item.Removed) return;
                if (newPriority < item.Priority) item.Priority = newPriority;
                if (newGeneration >= item.Generation)
                {
                    item.Generation = newGeneration;
                    item.OrderInBatch = newOrder;
                }
            }
        });

        if (startWorker)
            _ = Task.Run(WorkerLoop);

        return item.Completion.Task;
    }

    private void WorkerLoop()
    {
        while (true)
        {
            QueuedWork? next = null;
            CancellationTokenRegistration regToDispose = default;
            lock (gate)
            {
                if (pending.Count == 0)
                {
                    activeWorkers--;
                    return;
                }
                var bestIndex = 0;
                var best = pending[0];
                for (var i = 1; i < pending.Count; i++)
                {
                    var candidate = pending[i];
                    if (ComesBefore(candidate, best))
                    {
                        best = candidate;
                        bestIndex = i;
                    }
                }
                pending.RemoveAt(bestIndex);
                best.Started = true;
                regToDispose = best.TakeRegistrationLocked();
                next = best;
            }
            regToDispose.Dispose();
            next.Execute();
        }
    }

    private static bool ComesBefore(QueuedWork a, QueuedWork b)
    {
        if (a.Priority != b.Priority) return a.Priority < b.Priority;
        if (a.Generation != b.Generation) return a.Generation > b.Generation;
        if (a.OrderInBatch != b.OrderInBatch) return a.OrderInBatch < b.OrderInBatch;
        return a.Sequence < b.Sequence;
    }
}

internal sealed class PhotoThumbnailCache<TImage> where TImage : class
{
    internal const int DefaultMaxEntries = 512;
    internal const long DefaultMaxBytes = 64L * 1024 * 1024;

    private sealed class CacheNode
    {
        internal required string Key;
        internal required OriginalIdentity Identity;
        internal TImage? UneditedImage;
        internal long UneditedBytes;
        internal TImage? AdjustedImage;
        internal string? AdjustedRevision;
        internal long AdjustedBytes;
        internal LinkedListNode<string>? LruNode;
        internal readonly HashSet<IThumbnailCacheOwner> ActiveOwners = [];
        internal readonly HashSet<IThumbnailCacheOwner> RetainedOwners = [];

        internal long TotalBytes => UneditedBytes + AdjustedBytes;
    }

    private static readonly StringComparer PathComparer =
        OperatingSystem.IsWindows() ? StringComparer.OrdinalIgnoreCase : StringComparer.Ordinal;

    private readonly object gate = new();
    private readonly Dictionary<string, CacheNode> nodes = new(PathComparer);
    private readonly LinkedList<string> lruOrder = new();
    private readonly int maxEntries;
    private readonly long maxBytes;
    private readonly Func<TImage, long> measureBytes;
    private readonly Func<bool> isUnderMemoryPressure;
    private long totalBytes;
    private long hitCount;
    private long missCount;
    private long evictionCount;

    internal PhotoThumbnailCache(
        int maxEntries = DefaultMaxEntries,
        long maxBytes = DefaultMaxBytes,
        Func<TImage, long>? measureBytes = null,
        Func<bool>? isUnderMemoryPressure = null)
    {
        this.maxEntries = Math.Max(1, maxEntries);
        this.maxBytes = Math.Max(1, maxBytes);
        this.measureBytes = measureBytes ?? (_ => 1);
        this.isUnderMemoryPressure = isUnderMemoryPressure ?? (() => false);
    }

    internal int Count { get { lock (gate) return nodes.Count; } }
    internal long TotalBytes { get { lock (gate) return totalBytes; } }
    internal long HitCount => Interlocked.Read(ref hitCount);
    internal long MissCount => Interlocked.Read(ref missCount);
    internal long EvictionCount => Interlocked.Read(ref evictionCount);

    internal static string NormalizeKey(string path)
    {
        try { return Path.GetFullPath(path); }
        catch { return path; }
    }

    internal bool TryGetUnedited(string path, OriginalIdentity expectedIdentity, out TImage? image, IThumbnailCacheOwner? owner = null, bool active = false)
    {
        var key = NormalizeKey(path);
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node))
            {
                if (!node.Identity.SameFile(expectedIdentity))
                {
                    RemoveNodeLocked(node, ref evicted, excludeOwner: owner);
                }
                else if (node.UneditedImage != null)
                {
                    TouchLocked(node);
                    AttachOwnerLocked(node, owner, active);
                    Interlocked.Increment(ref hitCount);
                    image = node.UneditedImage;
                    return true;
                }
            }
        }
        NotifyEvicted(evicted);
        Interlocked.Increment(ref missCount);
        image = null;
        return false;
    }

    internal bool TryGetAdjusted(string path, OriginalIdentity expectedIdentity, string adjustedRevision, out TImage? image, IThumbnailCacheOwner? owner = null, bool active = false)
    {
        var key = NormalizeKey(path);
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node))
            {
                if (!node.Identity.SameFile(expectedIdentity))
                {
                    RemoveNodeLocked(node, ref evicted, excludeOwner: owner);
                }
                else if (node.AdjustedImage != null && string.Equals(node.AdjustedRevision, adjustedRevision, StringComparison.Ordinal))
                {
                    TouchLocked(node);
                    AttachOwnerLocked(node, owner, active);
                    Interlocked.Increment(ref hitCount);
                    image = node.AdjustedImage;
                    return true;
                }
            }
        }
        NotifyEvicted(evicted);
        Interlocked.Increment(ref missCount);
        image = null;
        return false;
    }

    internal void StoreUnedited(string path, OriginalIdentity identity, TImage image, IThumbnailCacheOwner? owner = null, bool active = false)
    {
        ArgumentNullException.ThrowIfNull(identity);
        ArgumentNullException.ThrowIfNull(image);
        var key = NormalizeKey(path);
        var cost = Math.Max(1L, measureBytes(image));
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node) && !node.Identity.SameFile(identity))
            {
                RemoveNodeLocked(node, ref evicted, excludeOwner: owner);
                node = null;
            }
            if (node == null)
            {
                node = new CacheNode { Key = key, Identity = identity };
                node.LruNode = lruOrder.AddFirst(key);
                nodes[key] = node;
            }
            else
            {
                totalBytes -= node.UneditedBytes;
                node.Identity = identity;
                TouchLocked(node);
            }
            node.UneditedImage = image;
            node.UneditedBytes = cost;
            totalBytes += cost;
            AttachOwnerLocked(node, owner, active);
            EvictIfNeededLocked(ref evicted);
        }
        NotifyEvicted(evicted);
    }

    internal void StoreAdjusted(string path, OriginalIdentity identity, string adjustedRevision, TImage image, IThumbnailCacheOwner? owner = null, bool active = false)
    {
        ArgumentNullException.ThrowIfNull(identity);
        ArgumentNullException.ThrowIfNull(image);
        var key = NormalizeKey(path);
        var cost = Math.Max(1L, measureBytes(image));
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node) && !node.Identity.SameFile(identity))
            {
                RemoveNodeLocked(node, ref evicted, excludeOwner: owner);
                node = null;
            }
            if (node == null)
            {
                node = new CacheNode { Key = key, Identity = identity };
                node.LruNode = lruOrder.AddFirst(key);
                nodes[key] = node;
            }
            else
            {
                totalBytes -= node.AdjustedBytes;
                node.Identity = identity;
                TouchLocked(node);
            }
            node.AdjustedImage = image;
            node.AdjustedRevision = adjustedRevision;
            node.AdjustedBytes = cost;
            totalBytes += cost;
            AttachOwnerLocked(node, owner, active);
            EvictIfNeededLocked(ref evicted);
        }
        NotifyEvicted(evicted);
    }

    internal bool IsOwnerRetained(string path, IThumbnailCacheOwner owner)
    {
        var key = NormalizeKey(path);
        lock (gate)
        {
            return nodes.TryGetValue(key, out var node) &&
                (node.UneditedImage != null || node.AdjustedImage != null) &&
                node.RetainedOwners.Contains(owner);
        }
    }

    internal bool SetOwnerActive(string path, IThumbnailCacheOwner owner, bool active)
    {
        var key = NormalizeKey(path);
        List<IThumbnailCacheOwner>? evicted = null;
        var pressure = !active && isUnderMemoryPressure();
        bool retained;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node))
            {
                if (active)
                {
                    if (node.UneditedImage != null || node.AdjustedImage != null)
                    {
                        node.RetainedOwners.Add(owner);
                        node.ActiveOwners.Add(owner);
                        TouchLocked(node);
                    }
                }
                else
                {
                    node.ActiveOwners.Remove(owner);
                }
            }
            if (pressure)
                TrimInactiveLocked(ref evicted);
            else if (!active)
                EvictIfNeededLocked(ref evicted);

            retained = nodes.TryGetValue(key, out var current) &&
                (current.UneditedImage != null || current.AdjustedImage != null) &&
                current.RetainedOwners.Contains(owner);
        }
        NotifyEvicted(evicted);
        return retained;
    }

    internal void DetachOwner(string path, IThumbnailCacheOwner owner)
    {
        var key = NormalizeKey(path);
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node))
            {
                node.ActiveOwners.Remove(owner);
                node.RetainedOwners.Remove(owner);
            }
        }
    }

    internal void InvalidateAdjusted(string? path = null)
    {
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (string.IsNullOrEmpty(path))
            {
                foreach (var node in nodes.Values.ToArray())
                    InvalidateNodeAdjustedLocked(node, ref evicted);
            }
            else
            {
                var key = NormalizeKey(path);
                if (nodes.TryGetValue(key, out var target))
                    InvalidateNodeAdjustedLocked(target, ref evicted);
            }
        }
        NotifyEvicted(evicted);
    }

    private void InvalidateNodeAdjustedLocked(CacheNode node, ref List<IThumbnailCacheOwner>? evicted)
    {
        var hadAdjusted = node.AdjustedImage != null || node.AdjustedBytes != 0;
        totalBytes = Math.Max(0, totalBytes - node.AdjustedBytes);
        node.AdjustedImage = null;
        node.AdjustedRevision = null;
        node.AdjustedBytes = 0;

        if (node.UneditedImage == null)
        {
            RemoveNodeLocked(node, ref evicted, excludeOwner: null);
            return;
        }

        if (!hadAdjusted) return;
        foreach (var owner in node.RetainedOwners.ToArray())
        {
            if (!node.ActiveOwners.Contains(owner))
            {
                node.RetainedOwners.Remove(owner);
                evicted ??= [];
                evicted.Add(owner);
            }
        }
    }

    internal void InvalidateFile(string path)
    {
        var key = NormalizeKey(path);
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            if (nodes.TryGetValue(key, out var node))
                RemoveNodeLocked(node, ref evicted, excludeOwner: null);
        }
        NotifyEvicted(evicted);
    }

    internal void InvalidateDirectory(string directoryPath)
    {
        if (string.IsNullOrWhiteSpace(directoryPath)) return;
        var root = Path.TrimEndingDirectorySeparator(NormalizeKey(directoryPath));
        var prefix = root + Path.DirectorySeparatorChar;
        var altPrefix = root + Path.AltDirectorySeparatorChar;
        var comparison = OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            foreach (var node in nodes.Values.ToArray())
            {
                if (string.Equals(node.Key, root, comparison) ||
                    node.Key.StartsWith(prefix, comparison) ||
                    node.Key.StartsWith(altPrefix, comparison))
                {
                    RemoveNodeLocked(node, ref evicted, excludeOwner: null);
                }
            }
        }
        NotifyEvicted(evicted);
    }

    internal void TrimInactive()
    {
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate) TrimInactiveLocked(ref evicted);
        NotifyEvicted(evicted);
    }

    internal void Clear()
    {
        List<IThumbnailCacheOwner>? evicted = null;
        lock (gate)
        {
            foreach (var node in nodes.Values.ToArray())
                RemoveNodeLocked(node, ref evicted, excludeOwner: null);
            nodes.Clear();
            lruOrder.Clear();
            totalBytes = 0;
        }
        NotifyEvicted(evicted);
    }

    private void TouchLocked(CacheNode node)
    {
        if (node.LruNode != null && node.LruNode != lruOrder.First)
        {
            lruOrder.Remove(node.LruNode);
            lruOrder.AddFirst(node.LruNode);
        }
    }

    private static void AttachOwnerLocked(CacheNode node, IThumbnailCacheOwner? owner, bool active)
    {
        if (owner == null) return;
        node.RetainedOwners.Add(owner);
        if (active) node.ActiveOwners.Add(owner);
    }

    private void TrimInactiveLocked(ref List<IThumbnailCacheOwner>? evicted)
    {
        var cursor = lruOrder.Last;
        while (cursor != null)
        {
            var previous = cursor.Previous;
            if (nodes.TryGetValue(cursor.Value, out var node) && node.ActiveOwners.Count == 0)
                RemoveNodeLocked(node, ref evicted, excludeOwner: null);
            cursor = previous;
        }
    }

    private void EvictIfNeededLocked(ref List<IThumbnailCacheOwner>? evicted)
    {
        var cursor = lruOrder.Last;
        while (cursor != null && (nodes.Count > maxEntries || totalBytes > maxBytes))
        {
            var previous = cursor.Previous;
            if (nodes.TryGetValue(cursor.Value, out var node) && node.ActiveOwners.Count == 0)
            {
                RemoveNodeLocked(node, ref evicted, excludeOwner: null);
                Interlocked.Increment(ref evictionCount);
            }
            cursor = previous;
        }
    }

    private void RemoveNodeLocked(CacheNode node, ref List<IThumbnailCacheOwner>? evicted, IThumbnailCacheOwner? excludeOwner)
    {
        nodes.Remove(node.Key);
        if (node.LruNode != null)
        {
            lruOrder.Remove(node.LruNode);
            node.LruNode = null;
        }
        totalBytes = Math.Max(0, totalBytes - node.TotalBytes);
        foreach (var owner in node.RetainedOwners)
        {
            if (!ReferenceEquals(owner, excludeOwner))
            {
                evicted ??= [];
                evicted.Add(owner);
            }
        }
        node.ActiveOwners.Clear();
        node.RetainedOwners.Clear();
    }

    private static void NotifyEvicted(List<IThumbnailCacheOwner>? evicted)
    {
        if (evicted == null) return;
        foreach (var owner in evicted)
            owner.EvictCachedThumbnail();
    }
}
