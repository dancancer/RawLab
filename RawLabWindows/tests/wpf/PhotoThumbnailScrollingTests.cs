using System.Collections.Concurrent;
using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class PhotoThumbnailCacheAndQueueTests
{
    private sealed class TrackingOwner : IThumbnailCacheOwner
    {
        public int EvictionCount { get; private set; }
        public void EvictCachedThumbnail() => EvictionCount++;
    }

    [Fact]
    public void BoundedLruCache_PinsActiveItems_EvictsInactiveLru_AndInvalidatesOnChange()
    {
        var pressure = false;
        var cache = new PhotoThumbnailCache<string>(
            maxEntries: 3,
            maxBytes: 300,
            measureBytes: static s => s.Length * 10L,
            isUnderMemoryPressure: () => pressure);

        var id1 = new OriginalIdentity(@"C:\Photos\p1.arw", 100, 1, 1);
        var id2 = new OriginalIdentity(@"C:\Photos\p2.arw", 100, 1, 1);
        var id3 = new OriginalIdentity(@"C:\Photos\p3.arw", 100, 1, 1);
        var id4 = new OriginalIdentity(@"C:\Photos\p4.arw", 100, 1, 1);

        var owner1 = new TrackingOwner();
        var owner2 = new TrackingOwner();
        var owner3 = new TrackingOwner();
        var owner4 = new TrackingOwner();

        // Pin p1 as active; p2 and p3 become inactive.
        cache.StoreUnedited(id1.Path, id1, "thumb-1", owner1, active: true);
        cache.StoreUnedited(id2.Path, id2, "thumb-2", owner2, active: false);
        cache.StoreUnedited(id3.Path, id3, "thumb-3", owner3, active: false);
        Assert.Equal(3, cache.Count);

        // Touch p2 so p3 becomes the oldest inactive entry.
        Assert.True(cache.TryGetUnedited(id2.Path, id2, out var hit2));
        Assert.Equal("thumb-2", hit2);
        Assert.Equal(1, cache.HitCount);

        // Storing p4 exceeds maxEntries=3: pinned p1 and touched p2 stay; p3 is evicted.
        cache.StoreUnedited(id4.Path, id4, "thumb-4", owner4, active: false);
        Assert.Equal(3, cache.Count);
        Assert.Equal(0, owner1.EvictionCount);
        Assert.Equal(0, owner2.EvictionCount);
        Assert.Equal(1, owner3.EvictionCount);
        Assert.False(cache.TryGetUnedited(id3.Path, id3, out _));
        Assert.True(cache.TryGetUnedited(id1.Path, id1, out _));

        // Adjusted cache entry is invalidated without dropping unedited base entry.
        cache.StoreAdjusted(id1.Path, id1, "rev-a", "adj-1a", owner1, active: true);
        Assert.True(cache.TryGetAdjusted(id1.Path, id1, "rev-a", out var adjHit));
        Assert.Equal("adj-1a", adjHit);
        cache.InvalidateAdjusted(id1.Path);
        Assert.False(cache.TryGetAdjusted(id1.Path, id1, "rev-a", out _));
        Assert.True(cache.TryGetUnedited(id1.Path, id1, out _));

        // File replacement (OriginalIdentity mismatch) evicts stale cached thumbnail.
        var id2Replaced = new OriginalIdentity(@"C:\Photos\p2.arw", 250, 2, 1);
        Assert.False(cache.TryGetUnedited(id2Replaced.Path, id2Replaced, out _));
        Assert.Equal(1, owner2.EvictionCount);

        // Memory pressure when deactivating trims all inactive items while preserving active p1.
        pressure = true;
        cache.SetOwnerActive(id4.Path, owner4, active: false);
        Assert.Equal(1, cache.Count);
        Assert.Equal(1, owner4.EvictionCount);
        Assert.True(cache.TryGetUnedited(id1.Path, id1, out _));

        // Directory invalidation clears remaining matching entries.
        cache.SetOwnerActive(id1.Path, owner1, active: false);
        cache.InvalidateDirectory(@"C:\Photos");
        Assert.Equal(0, cache.Count);
        Assert.Equal(1, owner1.EvictionCount);
    }

    [Fact]
    public async Task WorkQueue_PrioritizesVisibleThenLatestGenerationTopToBottom_AndCancelsPendingInPlace()
    {
        var queue = new ThumbnailWorkQueue(maxConcurrency: 1);
        using var blockerEntered = new ManualResetEventSlim(false);
        using var releaseBlocker = new ManualResetEventSlim(false);
        var executionOrder = new ConcurrentQueue<string>();

        // Occupy the single worker so queued items accumulate deterministically.
        var blocker = queue.EnqueueAsync(
            _ =>
            {
                blockerEntered.Set();
                releaseBlocker.Wait(TimeSpan.FromSeconds(10));
                return "blocker";
            },
            ThumbnailPriority.Visible,
            generation: 1,
            orderInBatch: 0,
            CancellationToken.None,
            out _);

        Assert.True(blockerEntered.Wait(TimeSpan.FromSeconds(5)));

        using var cancelledCts = new CancellationTokenSource();
        var oldCancelled = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("cancelled-old");
                return "cancelled-old";
            },
            ThumbnailPriority.Visible,
            generation: 1,
            orderInBatch: 1,
            cancelledCts.Token,
            out _);

        var oldVisible = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("gen1-vis");
                return "gen1-vis";
            },
            ThumbnailPriority.Visible,
            generation: 1,
            orderInBatch: 2,
            CancellationToken.None,
            out _);

        var prefetchPromoted = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("promoted-to-gen3-order0");
                return "promoted";
            },
            ThumbnailPriority.Prefetch,
            generation: 1,
            orderInBatch: 9,
            CancellationToken.None,
            out var promoteHandle);

        var gen2Prefetch = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("gen2-prefetch");
                return "gen2-prefetch";
            },
            ThumbnailPriority.Prefetch,
            generation: 2,
            orderInBatch: 0,
            CancellationToken.None,
            out _);

        var gen2VisSecond = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("gen2-vis-1");
                return "gen2-vis-1";
            },
            ThumbnailPriority.Visible,
            generation: 2,
            orderInBatch: 1,
            CancellationToken.None,
            out _);

        var gen2VisFirst = queue.EnqueueAsync(
            _ =>
            {
                executionOrder.Enqueue("gen2-vis-0");
                return "gen2-vis-0";
            },
            ThumbnailPriority.Visible,
            generation: 2,
            orderInBatch: 0,
            CancellationToken.None,
            out _);

        // Cancel scrolled-past item and promote prefetch item into latest generation 3.
        cancelledCts.Cancel();
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => oldCancelled);
        promoteHandle.Promote(ThumbnailPriority.Visible, generation: 3, orderInBatch: 0);

        releaseBlocker.Set();
        await Task.WhenAll(blocker, oldVisible, prefetchPromoted, gen2Prefetch, gen2VisSecond, gen2VisFirst);

        Assert.Equal(
            ["promoted-to-gen3-order0", "gen2-vis-0", "gen2-vis-1", "gen1-vis", "gen2-prefetch"],
            executionOrder.ToArray());
    }

    [Fact]
    public async Task WorkQueue_ConcurrentEnqueueExecuteAndCancel_DisposesRegistrationsOnLiveTokens()
    {
        var queue = new ThumbnailWorkQueue(maxConcurrency: 4);
        using var liveCts = new CancellationTokenSource();

        static (Task<int> Task, WeakReference ClosureWeakRef) EnqueueWithSentinel(ThumbnailWorkQueue q, CancellationToken token, int index)
        {
            var sentinel = new object();
            var weak = new WeakReference(sentinel);
            var task = q.EnqueueAsync(
                _ =>
                {
                    GC.KeepAlive(sentinel);
                    return index;
                },
                index % 2 == 0 ? ThumbnailPriority.Visible : ThumbnailPriority.Prefetch,
                generation: index / 8,
                orderInBatch: index % 8,
                token,
                out _);
            return (task, weak);
        }

        var tracked = new WeakReference[256];
        var tasks = new Task<int>[tracked.Length];
        for (var i = 0; i < tracked.Length; i++)
        {
            (tasks[i], tracked[i]) = EnqueueWithSentinel(queue, liveCts.Token, i);
        }
        await Task.WhenAll(tasks);

        // Also stress concurrent enqueue + cancel races with short-lived tokens.
        var raceTasks = new Task[256];
        for (var i = 0; i < raceTasks.Length; i++)
        {
            var cts = new CancellationTokenSource();
            var idx = i;
            raceTasks[i] = Task.Run(async () =>
            {
                try
                {
                    var t = queue.EnqueueAsync(
                        ct =>
                        {
                            ct.ThrowIfCancellationRequested();
                            return idx;
                        },
                        ThumbnailPriority.Visible,
                        generation: idx,
                        orderInBatch: 0,
                        cts.Token,
                        out _);
                    if (idx % 2 == 0) cts.Cancel();
                    await t;
                }
                catch (OperationCanceledException) { }
                finally { cts.Dispose(); }
            });
        }
        await Task.WhenAll(raceTasks);

        // Drop Task references while liveCts remains alive & uncancelled:
        // any leaked CancellationTokenRegistration on liveCts would root its work closure sentinel.
        Array.Clear(tasks);
        for (var attempt = 0; attempt < 3; attempt++)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
            GC.Collect();
            if (tracked.All(w => !w.IsAlive)) break;
            await Task.Delay(10);
        }
        Assert.DoesNotContain(tracked, static w => w.IsAlive);
        GC.KeepAlive(liveCts);
    }

    [Fact]
    public void CacheOwnerTracking_InvalidateAdjustedEvictsInactiveRemovesEmptyNodes_AndSetOwnerActiveReportsRetention()
    {
        var pressure = false;
        var cache = new PhotoThumbnailCache<string>(
            maxEntries: 4,
            maxBytes: 400,
            measureBytes: static s => s.Length * 10L,
            isUnderMemoryPressure: () => pressure);

        var idAdjustedOnly = new OriginalIdentity(@"C:\Photos\adj-only.arw", 100, 1, 1);
        var idBoth = new OriginalIdentity(@"C:\Photos\both.arw", 100, 1, 1);
        var untrackedOwner = new TrackingOwner();
        var inactiveAdjOnlyOwner = new TrackingOwner();
        var activeBothOwner = new TrackingOwner();
        var inactiveBothOwner = new TrackingOwner();

        // Untracked path returns false from SetOwnerActive(..., false) and IsOwnerRetained.
        Assert.False(cache.SetOwnerActive(@"C:\Photos\missing.arw", untrackedOwner, active: false));
        Assert.False(cache.IsOwnerRetained(@"C:\Photos\missing.arw", untrackedOwner));

        // Node with only AdjustedImage (UneditedImage == null): InvalidateAdjusted removes 0-byte node and evicts inactive owner.
        cache.StoreAdjusted(idAdjustedOnly.Path, idAdjustedOnly, "rev-1", "adj-img", inactiveAdjOnlyOwner, active: false);
        Assert.True(cache.IsOwnerRetained(idAdjustedOnly.Path, inactiveAdjOnlyOwner));
        Assert.Equal(1, cache.Count);

        // Node with both UneditedImage and AdjustedImage: InvalidateAdjusted keeps UneditedImage & active owner, but evicts inactive owner.
        cache.StoreUnedited(idBoth.Path, idBoth, "base-img", activeBothOwner, active: true);
        cache.StoreAdjusted(idBoth.Path, idBoth, "rev-1", "adj-both", inactiveBothOwner, active: false);
        Assert.True(cache.IsOwnerRetained(idBoth.Path, activeBothOwner));
        Assert.True(cache.IsOwnerRetained(idBoth.Path, inactiveBothOwner));

        cache.InvalidateAdjusted();

        Assert.Equal(1, cache.Count);
        Assert.Equal("base-img".Length * 10L, cache.TotalBytes);
        Assert.Equal(1, inactiveAdjOnlyOwner.EvictionCount);
        Assert.False(cache.IsOwnerRetained(idAdjustedOnly.Path, inactiveAdjOnlyOwner));
        Assert.Equal(0, activeBothOwner.EvictionCount);
        Assert.True(cache.IsOwnerRetained(idBoth.Path, activeBothOwner));
        Assert.Equal(1, inactiveBothOwner.EvictionCount);
        Assert.False(cache.IsOwnerRetained(idBoth.Path, inactiveBothOwner));

        // Deactivating under memory pressure trims node and returns false so caller drops untracked bitmap immediately.
        pressure = true;
        Assert.False(cache.SetOwnerActive(idBoth.Path, activeBothOwner, active: false));
        Assert.Equal(0, cache.Count);
        Assert.Equal(0, cache.TotalBytes);
        Assert.Equal(1, activeBothOwner.EvictionCount);
    }
}

public sealed class SidebarThumbnailScrollingTests
{
    private static string CreateTempDirectory(string prefix)
    {
        var dir = Path.Combine(Path.GetTempPath(), $"{prefix}-{Guid.NewGuid():N}");
        Directory.CreateDirectory(dir);
        return dir;
    }

    private static string WriteTestJpeg(string directory, string name, byte r, byte g, byte b, int width = 320, int height = 240)
    {
        var path = Path.Combine(directory, name);
        var pixels = new byte[width * height * 3];
        for (var i = 0; i < pixels.Length; i += 3)
        {
            pixels[i] = r;
            pixels[i + 1] = g;
            pixels[i + 2] = b;
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Rgb24, null, pixels, width * 3);
        bmp.Freeze();
        var encoder = new JpegBitmapEncoder { QualityLevel = 90 };
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var stream = File.Create(path);
        encoder.Save(stream);
        return path;
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void NativeEditStore_ConcurrentThumbnailReadsReuseCachedIndex_AndObserveWrites()
    {
        var root = CreateTempDirectory("rawlab-editstore-thumb-cache");
        try
        {
            var editsDir = Path.Combine(root, "Edits");
            var photosDir = Path.Combine(root, "Photos");
            Directory.CreateDirectory(photosDir);

            var photos = Enumerable.Range(0, 48)
                .Select(i =>
                {
                    var p = Path.Combine(photosDir, $"IMG_{i:D4}.ARW");
                    File.WriteAllBytes(p, [(byte)i, 1, 2, 3]);
                    return p;
                })
                .ToArray();

            using var store = new EditStore(editsDir);
            Assert.True(store.IsNativeSqliteBacked);

            var edited = new Adjustments();
            edited.Set(Parameter.Exposure, 0.75);
            store.Save(photos[3], edited.Capture(), null);

            var opensBefore = store.NativeStoreOpenCount;
            var states1 = new PhotoEditState[photos.Length];
            Parallel.For(0, photos.Length, i => states1[i] = store.ReadState(photos[i]));
            var firstBatchOpens = store.NativeStoreOpenCount - opensBefore;

            // Index lookup + single edited entry read must not open SQLite once per unedited file.
            Assert.True(firstBatchOpens <= 2, $"Expected <= 2 native store opens for 48 concurrent reads, actual={firstBatchOpens}");
            Assert.True(EditedPhotoPreviewKey.IsEdited(states1[3]));
            Assert.All(Enumerable.Range(0, photos.Length).Where(i => i != 3), i => Assert.False(EditedPhotoPreviewKey.IsEdited(states1[i])));

            var opensBeforeSecond = store.NativeStoreOpenCount;
            Parallel.For(0, photos.Length, i => _ = store.ReadState(photos[i]));
            Assert.Equal(0, store.NativeStoreOpenCount - opensBeforeSecond);

            // External process / second EditStore mutation immediately invalidates cached index.
            using (var externalStore = new EditStore(editsDir))
            {
                var extAdj = new Adjustments();
                extAdj.Set(Parameter.Exposure, -0.4);
                externalStore.Save(photos[10], extAdj.Capture(), null);
            }
            Assert.True(EditedPhotoPreviewKey.IsEdited(store.ReadState(photos[10])));
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void SidebarGallery_ScrollingUpAndDownRetainsCachedPreviews_AndPrefetchesBeyondViewport()
    {
        var root = CreateTempDirectory("rawlab-sidebar-scroll");
        try
        {
            var photosDir = Path.Combine(root, "Album");
            Directory.CreateDirectory(photosDir);
            for (var i = 0; i < 60; i++)
                WriteTestJpeg(photosDir, $"DSC_{i:D4}.JPG", (byte)(40 + (i * 3) % 180), 90, 140);

            WpfTestHost.Run(() =>
            {
                LibraryEntry.SharedThumbnailCache.Clear();
                var window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "profile"), width: 1440, height: 920);
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1440, 920));

                window.LibraryInstance.Add(photosDir);
                WpfTestHost.PumpUntil(() =>
                    window.BrowsedFolder is { Photos.Count: 60 } && !window.ReadingFolder &&
                    window.VisibleThumbnails.Count > 0 &&
                    window.VisibleThumbnails.All(entry => entry.Thumbnail != null));

                var folder = window.BrowsedFolder!;
                var initialVisible = window.VisibleThumbnails.ToArray();
                Assert.True(initialVisible.Length >= 8);

                // Wait for overscan prefetch beyond the visible viewport to complete as well.
                WpfTestHost.PumpUntil(() =>
                    folder.Photos.Count(p => p.Thumbnail != null) > initialVisible.Length &&
                    LibraryEntry.ThumbnailQueueForTests.PendingCount == 0 &&
                    LibraryEntry.ThumbnailQueueForTests.ActiveWorkers == 0);

                var gallery = (ListBox)window.FindName("SidebarGallery")!;
                var scroll = WpfTestHost.Descendants<ScrollViewer>(gallery).First();
                Assert.True(scroll.ScrollableHeight > 800);

                // Simulate pulling the scrollbar down and back up multiple times.
                double[] offsets = [400, 900, 1500, 2200, scroll.ScrollableHeight, 1400, 600, 0];
                foreach (var offset in offsets)
                {
                    scroll.ScrollToVerticalOffset(offset);
                    window.UpdateLayout();
                    window.RefreshVisibleThumbnails();
                }

                // Returning to Offset=0 must retain all previously loaded top-of-folder thumbnails immediately.
                Assert.All(initialVisible, entry => Assert.NotNull(entry.Thumbnail));

                window.Close();
            });
        }
        finally
        {
            LibraryEntry.SharedThumbnailCache.Clear();
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    private static double AverageLuminance(BitmapSource bitmap)
    {
        var converted = bitmap.Format == PixelFormats.Bgra32 || bitmap.Format == PixelFormats.Pbgra32
            ? bitmap
            : new FormatConvertedBitmap(bitmap, PixelFormats.Bgra32, null, 0);
        var stride = converted.PixelWidth * 4;
        var pixels = new byte[stride * converted.PixelHeight];
        converted.CopyPixels(pixels, stride, 0);
        long sum = 0;
        var count = 0;
        for (var i = 0; i < pixels.Length; i += 4)
        {
            sum += pixels[i] + pixels[i + 1] + pixels[i + 2];
            count += 3;
        }
        return count > 0 ? (double)sum / count : 0;
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void SidebarGallery_OffscreenEditThroughPrefetchToVisible_UpgradesThumbnail_AndCrossFolderEditsRefreshOnReturn()
    {
        var root = CreateTempDirectory("rawlab-sidebar-offscreen-edit");
        try
        {
            var folderADir = Path.Combine(root, "FolderA");
            var folderBDir = Path.Combine(root, "FolderB");
            Directory.CreateDirectory(folderADir);
            Directory.CreateDirectory(folderBDir);

            var p1Path = WriteTestJpeg(folderADir, "IMG_0000.JPG", 120, 120, 120, width: 160, height: 120);
            var p2Path = WriteTestJpeg(folderADir, "IMG_0001.JPG", 110, 110, 110, width: 160, height: 120);
            for (var i = 2; i < 28; i++)
                WriteTestJpeg(folderADir, $"IMG_{i:D4}.JPG", 100, 100, 100, width: 160, height: 120);
            WriteTestJpeg(folderBDir, "IMG_B001.JPG", 100, 100, 100, width: 160, height: 120);

            WpfTestHost.Run(() =>
            {
                LibraryEntry.SharedThumbnailCache.Clear();
                var window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "profile"), width: 1440, height: 920);
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1440, 920));

                window.LibraryInstance.Add(folderADir);
                window.LibraryInstance.Add(folderBDir);
                WpfTestHost.PumpUntil(() =>
                    window.BrowsedFolder is { Photos.Count: 28 } && !window.ReadingFolder &&
                    window.VisibleThumbnails.Count > 0 &&
                    window.VisibleThumbnails.All(entry => entry.Thumbnail != null));

                var folderAEntry = window.LibraryInstance.Roots[0];
                var folderBEntry = window.LibraryInstance.Roots[1];
                var p1 = folderAEntry.Photos[0];
                var p2 = folderAEntry.Photos[1];
                var store = window.EditStoreInstance!;
                var gallery = (ListBox)window.FindName("SidebarGallery")!;
                var scroll = WpfTestHost.Descendants<ScrollViewer>(gallery).First();

                // 1) Render initial bright adjusted thumbnail (revA: Exposure +2.0) while P1 is visible at Offset=0.
                var revA = new Adjustments();
                revA.Set(Parameter.Exposure, 2.0);
                store.Save(p1Path, revA.Capture(), null);
                WpfTestHost.PumpUntil(() => p1.IsEdited && p1.PreviewNotice == null && p1.Thumbnail != null && AverageLuminance(p1.Thumbnail) > 170);
                var revALuma = AverageLuminance(p1.Thumbnail!);

                // 2) Scroll down a couple of rows so P1 leaves VisibleThumbnails but stays active in overscan behind-rows.
                scroll.ScrollToVerticalOffset(260);
                window.UpdateLayout();
                window.RefreshVisibleThumbnails();
                Assert.DoesNotContain(p1, window.VisibleThumbnails);
                Assert.NotNull(p1.Thumbnail);

                // 3) Edit P1 while in overscan (revB: Exposure -2.5), refresh at Prefetch priority ("预览待更新"),
                //    then scroll back into Visible viewport (Offset=0) and verify upgrade to dark revB.
                var revB = new Adjustments();
                revB.Set(Parameter.Exposure, -2.5);
                store.Save(p1Path, revB.Capture(), null);
                var settleSw = Stopwatch.StartNew();
                WpfTestHost.PumpUntil(() => settleSw.ElapsedMilliseconds >= 80);

                window.RefreshVisibleThumbnails();
                WpfTestHost.PumpUntil(() => p1.PreviewNotice == Loc.Text("预览待更新"));
                Assert.True(AverageLuminance(p1.Thumbnail!) > 170);

                scroll.ScrollToVerticalOffset(0);
                window.UpdateLayout();
                window.RefreshVisibleThumbnails();
                Assert.Contains(p1, window.VisibleThumbnails);
                WpfTestHost.PumpUntil(() =>
                    p1.PreviewNotice == null && p1.Thumbnail != null &&
                    AverageLuminance(p1.Thumbnail) < revALuma - 80);

                // 4) Switch to FolderB, edit P2 in FolderA while FolderA is not browsed, then switch back to FolderA
                //    and verify cross-folder dirty tracking refreshes P2 to IsEdited=true and dark revB.
                _ = window.BrowseFolderForTests(folderBEntry);
                WpfTestHost.PumpUntil(() =>
                    ReferenceEquals(window.BrowsedFolder, folderBEntry) && !window.ReadingFolder &&
                    window.VisibleThumbnails.Count == 1 &&
                    window.VisibleThumbnails.All(entry => entry.Thumbnail != null));

                store.Save(p2Path, revB.Capture(), null);
                settleSw.Restart();
                WpfTestHost.PumpUntil(() => settleSw.ElapsedMilliseconds >= 80);

                _ = window.BrowseFolderForTests(folderAEntry);
                WpfTestHost.PumpUntil(() =>
                    ReferenceEquals(window.BrowsedFolder, folderAEntry) && !window.ReadingFolder &&
                    p2.IsEdited && p2.PreviewNotice == null && p2.Thumbnail != null &&
                    AverageLuminance(p2.Thumbnail) < 80);

                // 5) Clearing cache while P1 is active and then deactivating drops untracked Thumbnail immediately.
                LibraryEntry.SharedThumbnailCache.Clear();
                p1.DeactivateThumbnail();
                Assert.Null(p1.Thumbnail);

                window.Close();
            });
        }
        finally
        {
            LibraryEntry.SharedThumbnailCache.Clear();
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
