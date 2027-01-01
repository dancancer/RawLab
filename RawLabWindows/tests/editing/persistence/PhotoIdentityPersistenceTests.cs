using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;
using Xunit.Abstractions;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class PhotoIdentityPersistenceTests(ITestOutputHelper output)
{
    private static string CreateTempDir(string prefix)
    {
        var dir = Path.Combine(Path.GetTempPath(), prefix + "-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        return dir;
    }

    private static string WriteSyntheticPng(string path, byte r, byte g, byte b, int width = 32, int height = 24, byte seed = 0)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var y = 0; y < height; y++)
        {
            for (var x = 0; x < width; x++)
            {
                var idx = y * stride + x * 4;
                pixels[idx] = (byte)((b + x + seed) & 0xFF);
                pixels[idx + 1] = (byte)((g + y + seed) & 0xFF);
                pixels[idx + 2] = (byte)((r + x + y + seed) & 0xFF);
                pixels[idx + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        encoder.Save(fs);
        return path;
    }

    private static string WriteDistinctPayloadFile(string path, int totalBytes, int seed)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var data = new byte[totalBytes];
        // 写入头/中/尾各不同字节，确保不同 seed 产生不同内容指纹。
        var rng = new Random(seed);
        rng.NextBytes(data);
        File.WriteAllBytes(path, data);
        return path;
    }

    private static Adjustments MakeExposure(double ev)
    {
        var adj = new Adjustments();
        adj.Set(Parameter.Exposure, ev);
        return adj;
    }

    private static void WaitUntil(Func<bool> condition, TimeSpan timeout, string message)
    {
        var sw = Stopwatch.StartNew();
        while (!condition() && sw.Elapsed < timeout)
            Thread.Sleep(20);
        Assert.True(condition(), message);
    }

    private static void CleanupDir(string root, string editsDir)
    {
        EditStore.SetSessionContentChangedDecision(editsDir, null);
        EditStore.ReleaseNativeStore(editsDir);
        if (Directory.Exists(root))
            Directory.Delete(root, recursive: true);
    }

    // 测试 1：改名、移动、复制、文件夹整体改名、只改修改时间（不手工调补算）
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentity_FollowsRenameMoveCopyFolderRenameAndMtime_ViaAutomaticBackfill()
    {
        var root = CreateTempDir("rawlab-win-id-follow");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var albumA = Path.Combine(root, "AlbumA");
            var albumB = Path.Combine(root, "AlbumB");
            var photo1 = WriteSyntheticPng(Path.Combine(albumA, "orig.png"), 200, 60, 40, seed: 11);
            var backfillDone = new ManualResetEventSlim(false);

            using (var store = new EditStore(editsDir))
            {
                Assert.True(store.IsNativeSqliteBacked);
                store.StartPhotoIdentityBackfill(
                    initialDelay: TimeSpan.FromMilliseconds(20),
                    stepInterval: TimeSpan.FromMilliseconds(15),
                    writeDebounce: TimeSpan.FromMilliseconds(40),
                    onFinished: err => { if (!err) backfillDone.Set(); });

                // 等初始空库补算停下来，再做真实写库，验证保存后会自动再跑一轮补算。
                Assert.True(backfillDone.Wait(TimeSpan.FromSeconds(10)));
                backfillDone.Reset();

                var id = OriginalIdentity.Read(photo1);
                var savedEdit = new SavedEdit(id, MakeExposure(0.85).Capture(), null);
                _ = store.SaveState(id, savedEdit);
                _ = store.CreateSnapshot(photo1, EditSnapshotRendition.Sdr, "Warm Look", savedEdit);

                Assert.True(backfillDone.Wait(TimeSpan.FromSeconds(15)), "保存后后台补算应自动完成");
            }

            // 1) 改名
            var renamed = Path.Combine(albumA, "renamed.png");
            File.Move(photo1, renamed);
            using (var store2 = new EditStore(editsDir))
            {
                var st = store2.ReadState(renamed, allowCloudDownload: true);
                Assert.NotNull(st.Edit);
                Assert.Equal(0.85, st.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.True(EditedPhotoPreviewKey.IsEdited(st));
                var snaps = store2.ListSnapshots(renamed, EditSnapshotRendition.Sdr);
                Assert.Contains(snaps.Snapshots, s => s.Name == "Warm Look");
            }

            // 2) 移动到别的文件夹
            Directory.CreateDirectory(albumB);
            var moved = Path.Combine(albumB, "moved.png");
            File.Move(renamed, moved);
            using (var store3 = new EditStore(editsDir))
            {
                var st = store3.ReadState(moved, allowCloudDownload: true);
                Assert.NotNull(st.Edit);
                Assert.Equal(0.85, st.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.True(EditedPhotoPreviewKey.IsEdited(st));
                Assert.Contains(store3.ListSnapshots(moved, EditSnapshotRendition.Sdr).Snapshots, s => s.Name == "Warm Look");
            }

            // 3) 复制副本
            var copied = Path.Combine(albumB, "copy.png");
            File.Copy(moved, copied);
            using (var store4 = new EditStore(editsDir))
            {
                var st = store4.ReadState(copied, allowCloudDownload: true);
                Assert.NotNull(st.Edit);
                Assert.Equal(0.85, st.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.True(EditedPhotoPreviewKey.IsEdited(st));
                Assert.Contains(store4.ListSnapshots(copied, EditSnapshotRendition.Sdr).Snapshots, s => s.Name == "Warm Look");
            }

            // 4) 文件夹整体改名
            var albumC = Path.Combine(root, "AlbumC");
            Directory.Move(albumB, albumC);
            var inRenamedDir = Path.Combine(albumC, "moved.png");
            using (var store5 = new EditStore(editsDir))
            {
                var st = store5.ReadState(inRenamedDir, allowCloudDownload: true);
                Assert.NotNull(st.Edit);
                Assert.Equal(0.85, st.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.True(EditedPhotoPreviewKey.IsEdited(st));
                Assert.Contains(store5.ListSnapshots(inRenamedDir, EditSnapshotRendition.Sdr).Snapshots, s => s.Name == "Warm Look");
            }

            // 5) 只改修改时间
            var origTime = File.GetLastWriteTimeUtc(inRenamedDir);
            File.SetLastWriteTimeUtc(inRenamedDir, origTime.AddMinutes(7));
            using (var store6 = new EditStore(editsDir))
            {
                var st = store6.ReadState(inRenamedDir, allowCloudDownload: true);
                Assert.NotNull(st.Edit);
                Assert.Equal(0.85, st.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.True(EditedPhotoPreviewKey.IsEdited(st));
            }
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 2：副本各改各的互不影响；重置过的照片移动后不会带回旧调整
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentity_CopiesDivergeIndependently_AndResetDoesNotResurrectAfterMove()
    {
        var root = CreateTempDir("rawlab-win-id-copy-reset");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var dir = Path.Combine(root, "Photos");
            var orig = WriteSyntheticPng(Path.Combine(dir, "a.png"), 50, 140, 210, seed: 22);
            var done = new ManualResetEventSlim(false);

            using (var store = new EditStore(editsDir))
            {
                store.StartPhotoIdentityBackfill(
                    initialDelay: TimeSpan.FromMilliseconds(15),
                    stepInterval: TimeSpan.FromMilliseconds(15),
                    writeDebounce: TimeSpan.FromMilliseconds(35),
                    onFinished: err => { if (!err) done.Set(); });
                Assert.True(done.Wait(TimeSpan.FromSeconds(10)));
                done.Reset();

                store.Save(orig, MakeExposure(0.6).Capture(), null);
                Assert.True(done.Wait(TimeSpan.FromSeconds(15)));

                var copy = Path.Combine(dir, "b.png");
                File.Copy(orig, copy);

                // 副本先继承原片调整
                var copyState = store.ReadState(copy, allowCloudDownload: true);
                Assert.Equal(0.6, copyState.Edit!.Settings.Restore()[Parameter.Exposure], 3);

                // 副本改 -0.5，原片改 +1.1，互不影响
                store.Save(copy, MakeExposure(-0.5).Capture(), null);
                store.Save(orig, MakeExposure(1.1).Capture(), null);
                Assert.Equal(1.1, store.ReadState(orig, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.Equal(-0.5, store.ReadState(copy, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);

                // 重置另一张已调照片，然后移动它：不应复活旧调整
                var resetTarget = WriteSyntheticPng(Path.Combine(dir, "reset.png"), 90, 200, 100, seed: 33);
                done.Reset();
                store.Save(resetTarget, MakeExposure(1.25).Capture(), null);
                Assert.True(done.Wait(TimeSpan.FromSeconds(15)));

                _ = store.ResetToUnmodified(resetTarget);
                var movedReset = Path.Combine(dir, "reset-moved.png");
                File.Move(resetTarget, movedReset);
                var afterMove = store.ReadState(movedReset, allowCloudDownload: true);
                Assert.Null(afterMove.Edit);
            }
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 3：打开后马上改一下再保存不报过期；命令行 1μs 舍入差写入也一样；迁移回执身份变化被忽略且照片正常打开
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentity_SaveAfterOpenAndCliMicrosecondTolerance_AndStaleMigrationReceiptIgnored()
    {
        var root = CreateTempDir("rawlab-win-id-tol");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var photo = WriteSyntheticPng(Path.Combine(root, "Photos", "cli.png"), 120, 110, 200, seed: 44);
            var diskId = OriginalIdentity.Read(photo);

            // 模拟命令行写入：Modified 差 7 ticks (0.7μs <= 1μs) 且无 FileID / Created=0
            var cliId = new OriginalIdentity(diskId.Path, diskId.Length, diskId.Modified + 7, 0);
            Assert.True(cliId.SameFile(diskId));
            Assert.True(diskId.SameFile(cliId));

            // 超过 1μs（如 20 ticks = 2μs）不应被 SameContent 视为同一时间
            var driftedId = new OriginalIdentity(diskId.Path, diskId.Length, diskId.Modified + 20, diskId.Created);
            Assert.False(driftedId.SameFile(diskId));

            using (var store = new EditStore(editsDir))
            {
                // 直接通过原生 upsert 写入命令行风格的记录（差 0.7μs）
                Assert.Equal(Native.StatusOk, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var rawPtr));
                try
                {
                    var cliSaved = new SavedEdit(cliId, MakeExposure(0.4).Capture(), null);
                    var payload = JsonSerializer.Serialize(cliSaved);
                    Assert.Equal(Native.StatusOk, Native.sony2fuji_edits_upsert(rawPtr, diskId.Path, payload));
                }
                finally
                {
                    Native.sony2fuji_store_close(rawPtr);
                }

                // 打开后马上改一下再保存：不抛 AdjustmentOperationExpiredException
                var loaded = store.ReadState(photo, allowCloudDownload: true);
                Assert.NotNull(loaded.Edit);
                Assert.Equal(0.4, loaded.Edit!.Settings.Restore()[Parameter.Exposure], 3);

                var updated = new SavedEdit(loaded.Identity, MakeExposure(0.95).Capture(), null);
                var saved = store.SaveState(loaded.Identity, updated, expectedCurrent: loaded);
                Assert.Equal(0.95, saved.Edit!.Settings.Restore()[Parameter.Exposure], 3);

                // 写入一条身份过期的迁移回执：ReadProcessingMigration 忽略回执，但照片仍可正常 ReadState 打开
                Assert.Equal(Native.StatusOk, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var migPtr));
                try
                {
                    var staleId = diskId with { Modified = diskId.Modified - TimeSpan.TicksPerHour };
                    var before = new SavedEdit(staleId, MakeExposure(0.2).Capture() with { Processing = ProcessingIdentity.Legacy }, null);
                    var after = new SavedEdit(staleId, MakeExposure(0.2).Capture() with { Processing = ProcessingIdentity.V3 }, null);
                    var receipt = new ProcessingMigrationReceipt(staleId, before, after, ProcessingMigrationReceipt.Migrated);
                    Assert.Equal(Native.StatusOk, Native.sony2fuji_edits_upsert_migration(migPtr, diskId.Path, JsonSerializer.Serialize(receipt)));
                }
                finally
                {
                    Native.sony2fuji_store_close(migPtr);
                }

                Assert.Null(store.ReadProcessingMigration(photo));
                var reopen = store.ReadState(photo, allowCloudDownload: true);
                Assert.NotNull(reopen.Edit);
                Assert.Equal(0.95, reopen.Edit!.Settings.Restore()[Parameter.Exposure], 3);
            }
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 4：甲照片开着没调整过，另一连接给它的相同副本存了调整，这时保存甲成功且为用户刚改的值
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentity_WritePathDoesNotPullSiblingCopyEditAndFailSave()
    {
        var root = CreateTempDir("rawlab-win-id-sibling");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var dir = Path.Combine(root, "Photos");
            var photoA = WriteSyntheticPng(Path.Combine(dir, "a.png"), 180, 160, 70, seed: 55);
            var photoB = Path.Combine(dir, "b.png");
            File.Copy(photoA, photoB);

            var done = new ManualResetEventSlim(false);
            using var storeA = new EditStore(editsDir);
            using var storeB = new EditStore(editsDir);

            // 甲打开时没有调整
            var beforeA = storeA.ReadState(photoA, allowCloudDownload: true);
            Assert.Null(beforeA.Edit);

            // 另一个连接给相同副本乙存了调整并补算指纹
            storeB.StartPhotoIdentityBackfill(
                initialDelay: TimeSpan.FromMilliseconds(15),
                stepInterval: TimeSpan.FromMilliseconds(15),
                writeDebounce: TimeSpan.FromMilliseconds(35),
                onFinished: err => { if (!err) done.Set(); });
            Assert.True(done.Wait(TimeSpan.FromSeconds(10)));
            done.Reset();

            storeB.Save(photoB, MakeExposure(-1.2).Capture(), null);
            Assert.True(done.Wait(TimeSpan.FromSeconds(15)));

            // 这时保存甲（带着 expectedCurrent = beforeA）：写路径只按位置取，不拉副本的 -1.2，应成功保存甲的 +0.7
            var userEditA = new SavedEdit(beforeA.Identity, MakeExposure(0.7).Capture(), null);
            var savedA = storeA.SaveState(beforeA.Identity, userEditA, expectedCurrent: beforeA);
            Assert.NotNull(savedA.Edit);
            Assert.Equal(0.7, savedA.Edit!.Settings.Restore()[Parameter.Exposure], 3);
            Assert.Equal(0.7, storeA.ReadState(photoA, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);
            Assert.Equal(-1.2, storeB.ReadState(photoB, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 7：补算只用一个句柄、会停、导出时暂停、保存后再跑、收尾时来的保存不漏
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentityBackfill_SingleHandleStopsPausesWakesAfterSaveAndDoesNotMissEndOfPassWrite()
    {
        var root = CreateTempDir("rawlab-win-id-backfill");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var dir = Path.Combine(root, "Photos");
            var photos = Enumerable.Range(0, 6)
                .Select(i => WriteSyntheticPng(Path.Combine(dir, $"p{i}.png"), (byte)(30 + i * 30), 100, 150, seed: (byte)(i + 1)))
                .ToArray();

            using var store = new EditStore(editsDir);
            var openCountAtStart = store.NativeStoreOpenCount;
            Assert.Equal(1, openCountAtStart);

            // 先写前 3 张
            for (var i = 0; i < 3; i++)
                store.Save(photos[i], MakeExposure(0.1 * (i + 1)).Capture(), null);

            var stepCount = 0;
            var finishedCount = 0;
            var firstPassDone = new ManualResetEventSlim(false);
            var secondPassDone = new ManualResetEventSlim(false);
            var injectedEndOfPassWrite = 0;

            store.StartPhotoIdentityBackfill(
                initialDelay: TimeSpan.FromMilliseconds(20),
                stepInterval: TimeSpan.FromMilliseconds(20),
                writeDebounce: TimeSpan.FromMilliseconds(40),
                maxItemsPerStep: 2,
                onStep: (step, onMain) =>
                {
                    Assert.False(onMain);
                    Interlocked.Increment(ref stepCount);
                    // 收尾这一步刚返回 done_for_session 时立刻写第 4 张，验证不会漏掉！
                    if (step.DoneForSession && Interlocked.Exchange(ref injectedEndOfPassWrite, 1) == 0)
                    {
                        store.Save(photos[3], MakeExposure(0.4).Capture(), null);
                    }
                },
                onFinished: stoppedByError =>
                {
                    Assert.False(stoppedByError);
                    var n = Interlocked.Increment(ref finishedCount);
                    if (n == 1) firstPassDone.Set();
                    else if (n >= 2) secondPassDone.Set();
                });

            // 初始 3 张 + 收尾期间保存的第 4 张应连贯跑完才触发第一次 finish
            Assert.True(firstPassDone.Wait(TimeSpan.FromSeconds(15)));
            Assert.Equal(1, Volatile.Read(ref injectedEndOfPassWrite));
            Assert.False(store.IsPhotoIdentityBackfillActive);
            Assert.Equal(openCountAtStart, store.NativeStoreOpenCount);

            // 验证第 4 张确实已经记下指纹（改名后仍能认出来）
            var renamed4 = Path.Combine(dir, "p3-renamed.png");
            File.Move(photos[3], renamed4);
            Assert.Equal(0.4, store.ReadState(renamed4, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);

            // 暂停期间保存第 5 张：暂停时不跑，恢复后跑完
            var stepsBeforePause = Volatile.Read(ref stepCount);
            store.SetPhotoIdentityBackfillPaused(true);
            store.Save(photos[4], MakeExposure(0.5).Capture(), null);
            Thread.Sleep(180);
            Assert.Equal(stepsBeforePause, Volatile.Read(ref stepCount));

            store.SetPhotoIdentityBackfillPaused(false);
            Assert.True(secondPassDone.Wait(TimeSpan.FromSeconds(15)), "恢复后应补完第 5 张");
            Assert.True(Volatile.Read(ref stepCount) > stepsBeforePause);
            Assert.False(store.IsPhotoIdentityBackfillActive);
            Assert.Equal(openCountAtStart, store.NativeStoreOpenCount);

            var renamed5 = Path.Combine(dir, "p4-renamed.png");
            File.Move(photos[4], renamed5);
            Assert.Equal(0.5, store.ReadState(renamed5, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 8（存储层）：每日备份启动一次、同一天不重复、跨天第一次保存再来一次；恢复提示只出现一次
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void StoreDailyBackup_RunsOncePerDayAndOnRolloverSave_AndRecoveryNoticeTakenOnce()
    {
        var root = CreateTempDir("rawlab-win-backup");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var photo = WriteSyntheticPng(Path.Combine(root, "Photos", "b.png"), 70, 90, 180, seed: 66);
            var currentDay = new DateTime(2027, 1, 2, 10, 0, 0);
            var executions = 0;
            var executedSignal = new ManualResetEventSlim(false);
            StoreBackupOutcome? lastOutcome = null;

            using (var store = new EditStore(editsDir))
            {
                store.Save(photo, MakeExposure(0.5).Capture(), null);
                store.StartDailyBackup(
                    dateProvider: () => currentDay,
                    onExecuted: (outcome, onMain) =>
                    {
                        Assert.False(onMain);
                        lastOutcome = outcome;
                        Interlocked.Increment(ref executions);
                        executedSignal.Set();
                    });

                // 1) 启动时跑一次
                Assert.True(executedSignal.Wait(TimeSpan.FromSeconds(10)));
                Assert.Equal(1, Volatile.Read(ref executions));
                Assert.NotNull(lastOutcome);
                Assert.Equal("created", lastOutcome!.Edits.Status);

                // 2) 同一天再保存不重复执行
                executedSignal.Reset();
                store.Save(photo, MakeExposure(0.8).Capture(), null);
                Assert.False(executedSignal.Wait(TimeSpan.FromMilliseconds(250)));
                Assert.Equal(1, Volatile.Read(ref executions));

                // 3) 跨天后第一次保存再执行一次
                currentDay = currentDay.AddDays(1);
                store.Save(photo, MakeExposure(1.1).Capture(), null);
                Assert.True(executedSignal.Wait(TimeSpan.FromSeconds(10)));
                Assert.Equal(2, Volatile.Read(ref executions));
            }

            // 模拟编辑库损坏：保留备份，把 edits.db 写坏，重开应自动从备份恢复且 OpenNativeStoreWithRecovery 不误删
            EditStore.ReleaseNativeStore(editsDir);
            var dbPath = Path.Combine(editsDir, "edits.db");
            foreach (var f in new[] { dbPath + "-wal", dbPath + "-shm" })
                if (File.Exists(f)) File.Delete(f);
            File.WriteAllText(dbPath, "NOT A VALID SQLITE DATABASE HEADER");

            using (var recovered = new EditStore(editsDir))
            {
                var notice1 = recovered.TakeRecoveryNotice();
                Assert.NotNull(notice1);
                Assert.True(notice1!.RecoveredFromBackup);
                Assert.False(string.IsNullOrWhiteSpace(notice1.BackupDate));
                Assert.False(string.IsNullOrWhiteSpace(notice1.QuarantinedFile));

                // 恢复提示只出现一次
                Assert.Null(recovered.TakeRecoveryNotice());

                // 恢复后的编辑记录仍在
                var restored = recovered.ReadState(photo, allowCloudDownload: true);
                Assert.NotNull(restored.Edit);
            }
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 9：常驻句柄共用、跨连接可见、释放后可删临时目录
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ResidentHandle_SharedAcrossStores_SeesExternalWrite_AndAllowsTempDirDeleteAfterRelease()
    {
        var root = CreateTempDir("rawlab-win-resident");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var photo = WriteSyntheticPng(Path.Combine(root, "Photos", "r.png"), 100, 120, 140, seed: 77);
            using (var store1 = new EditStore(editsDir))
            using (var store2 = new EditStore(editsDir))
            {
                Assert.Equal(1, store1.NativeStoreOpenCount);
                Assert.Equal(1, store2.NativeStoreOpenCount);

                // 先读一遍缓存下空状态
                Assert.Null(store1.ReadState(photo).Edit);

                // 模拟另一个进程通过独立原生句柄写入编辑
                Assert.Equal(Native.StatusOk, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var externalPtr));
                try
                {
                    var extEdit = new SavedEdit(OriginalIdentity.Read(photo), MakeExposure(-0.75).Capture(), null);
                    Assert.Equal(Native.StatusOk, Native.sony2fuji_edits_upsert(externalPtr, extEdit.Identity.Path, JsonSerializer.Serialize(extEdit)));
                }
                finally
                {
                    Native.sony2fuji_store_close(externalPtr);
                }

                // 常驻句柄这边通过 .edits.notify + notify_seq 立即看到外部写入，且不再多开句柄
                Assert.True(store1.HasExternalChangeSinceLastWrite(out _));
                var seen = store1.ReadState(photo, allowCloudDownload: true);
                Assert.NotNull(seen.Edit);
                Assert.Equal(-0.75, seen.Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.Equal(1, store1.NativeStoreOpenCount);
            }

            // 全部 Dispose 释放后，Windows 上应能立刻删除临时目录（无锁残留）
            Directory.Delete(root, recursive: true);
            Assert.False(Directory.Exists(root));
        }
        finally
        {
            if (Directory.Exists(root))
                CleanupDir(root, editsDir);
        }
    }

    // 测试 9b：同线程嵌套拿第二份租约时，另一线程同时关闭句柄不会互相等死
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ResidentHandle_NestedLeaseDuringReleaseDoesNotDeadlock()
    {
        var root = CreateTempDir("rawlab-win-nested-lease");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            var photo = WriteSyntheticPng(Path.Combine(root, "Photos", "n.png"), 90, 130, 170, seed: 79);
            using var store = new EditStore(editsDir);
            store.Save(photo, MakeExposure(0.3).Capture(), null);

            var outerHeld = new ManualResetEventSlim(false);
            var releaseStarted = new ManualResetEventSlim(false);
            Exception? holderError = null;
            Exception? releaserError = null;

            var holder = new Thread(() =>
            {
                try
                {
                    using var outer = store.AcquireHandleLeaseForTests();
                    outerHeld.Set();
                    Assert.True(releaseStarted.Wait(TimeSpan.FromSeconds(2)));
                    // 给关闭线程一点时间进入 closing = true 并等待 activeLeases 归零
                    Thread.Sleep(120);
                    using var inner = store.AcquireHandleLeaseForTests();
                    Assert.NotNull(inner);
                }
                catch (Exception ex) { holderError = ex; }
            });

            var releaser = new Thread(() =>
            {
                try
                {
                    Assert.True(outerHeld.Wait(TimeSpan.FromSeconds(2)));
                    releaseStarted.Set();
                    EditStore.ReleaseNativeStore(editsDir);
                }
                catch (Exception ex) { releaserError = ex; }
            });

            holder.Start();
            releaser.Start();

            Assert.True(holder.Join(TimeSpan.FromSeconds(2)), "持租约线程嵌套再拿租约时发生死锁超时");
            Assert.True(releaser.Join(TimeSpan.FromSeconds(2)), "释放句柄线程等待租约归还超时");
            Assert.Null(holderError);
            Assert.Null(releaserError);

            // 释放后再次读取仍可正常重开并读回之前保存的记录
            var reloaded = store.ReadState(photo, allowCloudDownload: true);
            Assert.NotNull(reloaded.Edit);
            Assert.Equal(0.3, reloaded.Edit!.Settings.Restore()[Parameter.Exposure], 3);
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }

    // 测试 9c：Dispose 后读取不复活常驻句柄；RebindStore 自动释放旧库；CreateBatchX3fModeResolver 不泄漏句柄
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DisposedStore_DoesNotResurrectResidentHandle_AndRebindDisposesPreviousStore()
    {
        var root1 = CreateTempDir("rawlab-win-disposed-read");
        var root2 = CreateTempDir("rawlab-win-rebind-dispose");
        var root3 = CreateTempDir("rawlab-win-x3f-resolver");
        try
        {
            // 1) Dispose 之后若晚到的后台任务再读，走临时句柄用完即关，目录立即可删
            var edits1 = Path.Combine(root1, "Edits");
            var photo1 = WriteSyntheticPng(Path.Combine(root1, "Photos", "a.png"), 60, 80, 120, seed: 83);
            var store1 = new EditStore(edits1);
            store1.Save(photo1, MakeExposure(0.45).Capture(), null);
            store1.Dispose();
            var afterDispose = store1.ReadState(photo1, allowCloudDownload: true);
            Assert.NotNull(afterDispose.Edit);
            Assert.Equal(0.45, afterDispose.Edit!.Settings.Restore()[Parameter.Exposure], 3);
            Directory.Delete(root1, recursive: true);
            Assert.False(Directory.Exists(root1));

            // 2) EditorPersistenceCoordinator.RebindStore 换库时自动 Dispose 旧实例
            var edits2a = Path.Combine(root2, "A", "Edits");
            var edits2b = Path.Combine(root2, "B", "Edits");
            var oldStore = new EditStore(edits2a);
            using var newStore = new EditStore(edits2b);
            var coordinator = new EditorPersistenceCoordinator(oldStore, () => newStore);
            coordinator.RebindStore(newStore);
            Directory.Delete(Path.Combine(root2, "A"), recursive: true);
            Assert.False(Directory.Exists(Path.Combine(root2, "A")));

            // 3) PhotoInput.CreateBatchX3fModeResolver 未传 store 时不泄漏常驻句柄
            var edits3 = Path.Combine(root3, "Edits");
            var photo3 = WriteSyntheticPng(Path.Combine(root3, "Photos", "c.png"), 100, 90, 80, seed: 85);
            var resolver = PhotoInput.CreateBatchX3fModeResolver(storeDirectory: edits3, defaultMode: _ => X3fMode.Normal);
            Assert.Equal(X3fMode.Normal, resolver(photo3));
            Directory.Delete(root3, recursive: true);
            Assert.False(Directory.Exists(root3));
        }
        finally
        {
            EditStore.ReleaseNativeStoresUnder(root1);
            EditStore.ReleaseNativeStoresUnder(root2);
            EditStore.ReleaseNativeStoresUnder(root3);
            if (Directory.Exists(root1)) Directory.Delete(root1, recursive: true);
            if (Directory.Exists(root2)) Directory.Delete(root2, recursive: true);
            if (Directory.Exists(root3)) Directory.Delete(root3, recursive: true);
        }
    }

    // 测试 10：速度基准（3000 条等大小编辑认新图 <= 30ms；2000 张不在候选里的照片 ReadStates <= 1s）
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PhotoIdentity_PerformanceBenchmarks()
    {
        var root = CreateTempDir("rawlab-win-perf");
        var editsDir = Path.Combine(root, "Edits");
        try
        {
            const int sameSizeCount = 3000;
            const int payloadSize = 4096;
            var dirA = Path.Combine(root, "SameSize");
            Directory.CreateDirectory(dirA);

            // 直接批量写入 3000 条等大小编辑记录（无需创建 3000 个真实磁盘文件，每条都带相同 Length=4096）
            using var store = new EditStore(editsDir);
            var baseSettings = MakeExposure(0.35).Capture();
            var baseTicks = DateTime.UtcNow.Ticks;

            Assert.Equal(Native.StatusOk, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var seedPtr));
            try
            {
                for (var i = 0; i < sameSizeCount; i++)
                {
                    var fakePath = Path.Combine(dirA, $"IMG_{i:D5}.ARW");
                    var fakeId = new OriginalIdentity(fakePath, payloadSize, baseTicks + i * 1000L, baseTicks);
                    var rec = new SavedEdit(fakeId, baseSettings, null);
                    Assert.Equal(Native.StatusOk, Native.sony2fuji_edits_upsert(seedPtr, fakePath, JsonSerializer.Serialize(rec)));
                }
            }
            finally
            {
                Native.sony2fuji_store_close(seedPtr);
            }

            // 预热索引，再测 3 张彼此不同的同大小新照片（各冷查一次）取中位数（要求 <= 30ms），避免虚拟机单次抖动
            var warmupProbe = WriteDistinctPayloadFile(Path.Combine(dirA, "NEW_PROBE_WARMUP.ARW"), payloadSize, seed: 99999);
            var probes = new[]
            {
                WriteDistinctPayloadFile(Path.Combine(dirA, "NEW_PROBE_1.ARW"), payloadSize, seed: 100001),
                WriteDistinctPayloadFile(Path.Combine(dirA, "NEW_PROBE_2.ARW"), payloadSize, seed: 100002),
                WriteDistinctPayloadFile(Path.Combine(dirA, "NEW_PROBE_3.ARW"), payloadSize, seed: 100003)
            };
            _ = store.ReadState(warmupProbe, allowCloudDownload: false); // 预热索引

            var resolveSamples = new double[probes.Length];
            for (var i = 0; i < probes.Length; i++)
            {
                var swResolve = Stopwatch.StartNew();
                var res = store.ReadState(probes[i], allowCloudDownload: false);
                swResolve.Stop();
                Assert.Null(res.Edit);
                resolveSamples[i] = swResolve.Elapsed.TotalMilliseconds;
            }
            var sortedSamples = resolveSamples.OrderBy(x => x).ToArray();
            var medianResolveMs = sortedSamples[sortedSamples.Length / 2];
            var resolveMsg =
                $"[Perf] 3000 same-size edits -> resolve new photo: median={medianResolveMs:F2} ms " +
                $"(samples: {string.Join(", ", resolveSamples.Select(x => $"{x:F2} ms"))})";
            output.WriteLine(resolveMsg);
            Console.WriteLine(resolveMsg);
            Assert.True(medianResolveMs <= 30.0,
                $"3000 条等大小编辑时认新照片中位耗时 {medianResolveMs:F2} ms，超过 30 ms 上限");

            // 2000 张没调过、大小不在候选集合里的照片：ReadStates 一共 <= 1s
            var dirB = Path.Combine(root, "Unedited2000");
            Directory.CreateDirectory(dirB);
            var unedited = new string[2000];
            var smallBytes = new byte[1234]; // != 4096，不在 candidate_sizes
            for (var i = 0; i < unedited.Length; i++)
            {
                var p = Path.Combine(dirB, $"U_{i:D4}.JPG");
                File.WriteAllBytes(p, smallBytes);
                unedited[i] = p;
            }

            // 先确保索引已缓存
            _ = store.ReadState(unedited[0], allowCloudDownload: false);
            var swBatch = Stopwatch.StartNew();
            var states = store.ReadStates(unedited, allowCloudDownload: false);
            swBatch.Stop();
            Assert.Equal(2000, states.Count);
            Assert.All(states, s => Assert.Null(s.Edit));
            var batchMsg = $"[Perf] 2000 unedited non-candidate photos ReadStates: {swBatch.Elapsed.TotalMilliseconds:F2} ms";
            output.WriteLine(batchMsg);
            Console.WriteLine(batchMsg);
            Assert.True(swBatch.Elapsed.TotalMilliseconds <= 1000.0,
                $"2000 张未调且大小不在候选里的照片 ReadStates 耗时 {swBatch.Elapsed.TotalMilliseconds:F2} ms，超过 1000 ms 上限");
        }
        finally
        {
            CleanupDir(root, editsDir);
        }
    }
}
