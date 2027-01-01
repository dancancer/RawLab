using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class PhotoIdentityWpfTests
{
    private static void PumpUntil(Func<bool> condition, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (!condition() && DateTime.UtcNow < deadline)
        {
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(
                DispatcherPriority.Background,
                new Action(() => frame.Continue = false));
            Dispatcher.PushFrame(frame);
            Thread.Sleep(15);
        }
    }

    private static string WriteTestPng(string path, byte r, byte g, byte b, byte seed = 0)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        const int w = 24, h = 16, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var idx = y * stride + x * 4;
                pixels[idx] = (byte)((b + x + seed) & 0xFF);
                pixels[idx + 1] = (byte)((g + y + seed) & 0xFF);
                pixels[idx + 2] = (byte)((r + x + y + seed) & 0xFF);
                pixels[idx + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
        bmp.Freeze();
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    private static Adjustments MakeExposure(double ev)
    {
        var adj = new Adjustments();
        adj.Set(Parameter.Exposure, ev);
        return adj;
    }

    private static void CloseWindowQuietly(MainWindow? window)
    {
        if (window == null) return;
        try
        {
            if (!window.CloseFinished)
            {
                window.UpdateQuitApproved = true;
                window.Close();
                PumpUntil(() => window.CloseFinished || !window.IsLoaded, TimeSpan.FromSeconds(10));
            }
        }
        catch { }
    }

    private static void SeedFingerprintedEdit(EditStore store, string photoPath, double ev)
    {
        var done = new ManualResetEventSlim(false);
        store.StartPhotoIdentityBackfill(
            initialDelay: TimeSpan.FromMilliseconds(10),
            stepInterval: TimeSpan.FromMilliseconds(10),
            writeDebounce: TimeSpan.FromMilliseconds(25),
            onFinished: err => { if (!err) done.Set(); });
        Assert.True(done.Wait(TimeSpan.FromSeconds(10)));
        done.Reset();
        store.Save(photoPath, MakeExposure(ev).Capture(), null);
        Assert.True(done.Wait(TimeSpan.FromSeconds(15)));
    }

    private static void OverwriteWithDifferentContent(string photoPath, byte r, byte g, byte b, byte seed)
    {
        var origTime = File.GetLastWriteTimeUtc(photoPath);
        WriteTestPng(photoPath, r, g, b, seed);
        File.SetLastWriteTimeUtc(photoPath, origTime.AddMinutes(5));
    }

    // 测试 5：内容变了——单张两种选择（沿用/不沿用后不再问）、勾选其余也这样处理、窗口不可见旧记录不丢、批量 3 张里 2 张变只问一次
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void ContentChanged_SingleAndBatchPrompts_RememberDecision_AndInvisibleWindowKeepsOldRecord() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-content-changed-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            var profile = Path.Combine(root, "profile");
            var editsDir = Path.Combine(profile, "Edits");
            MainWindow? window = null;
            try
            {
                var dir = Path.Combine(root, "photos");
                var p1 = WriteTestPng(Path.Combine(dir, "p1.png"), 200, 40, 40, seed: 1);
                var p2 = WriteTestPng(Path.Combine(dir, "p2.png"), 40, 200, 40, seed: 2);
                var p3 = WriteTestPng(Path.Combine(dir, "p3.png"), 40, 40, 200, seed: 3);
                var p4 = WriteTestPng(Path.Combine(dir, "p4.png"), 200, 200, 40, seed: 4);

                window = TestWindowState.CreateIsolatedWindow(profile, editDirectory: editsDir, width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                var store = window.EditStoreInstance!;

                SeedFingerprintedEdit(store, p1, 0.7);
                SeedFingerprintedEdit(store, p2, 0.8);
                SeedFingerprintedEdit(store, p3, 0.9);
                SeedFingerprintedEdit(store, p4, 1.0);

                // 替换 p1..p4 内容
                OverwriteWithDifferentContent(p1, 10, 20, 30, seed: 91);
                OverwriteWithDifferentContent(p2, 20, 30, 40, seed: 92);
                OverwriteWithDifferentContent(p3, 30, 40, 50, seed: 93);
                OverwriteWithDifferentContent(p4, 40, 50, 60, seed: 94);

                // A) 窗口不可见、未注入弹窗钩子 -> 视作未选：按无调整打开，旧记录不动，下次再查仍 needs_decision
                window.OpenFile(p1);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(0.0, window.Settings[Parameter.Exposure], 3);
                Assert.True(store.InspectPhotoIdentity(p1, allowCloudDownload: true).NeedsDecision);

                // B) 选“沿用”：恢复旧调整 0.7，再查不再 needs_decision
                var openPrompts = 0;
                window.ConfirmContentChangedDecisionForTests = _ =>
                {
                    openPrompts++;
                    return new PhotoContentChangedDecision(AdoptPrevious: true, ApplyToRemaining: false);
                };
                window.OpenFile(p1);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(1, openPrompts);
                Assert.Equal(0.7, window.Settings[Parameter.Exposure], 3);
                Assert.False(store.InspectPhotoIdentity(p1, allowCloudDownload: true).NeedsDecision);

                // C) 选“不沿用”：按默认打开，再查一次 NeedsDecision == false
                openPrompts = 0;
                window.ConfirmContentChangedDecisionForTests = _ =>
                {
                    openPrompts++;
                    return new PhotoContentChangedDecision(AdoptPrevious: false, ApplyToRemaining: false);
                };
                window.OpenFile(p2);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(1, openPrompts);
                Assert.Equal(0.0, window.Settings[Parameter.Exposure], 3);
                Assert.False(store.InspectPhotoIdentity(p2, allowCloudDownload: true).NeedsDecision);

                // D) 批量 3 张里 2 张内容变了（p3、p4 变了，p5 没变）：只问一次且 count == 2
                var p5 = WriteTestPng(Path.Combine(dir, "p5.png"), 120, 120, 120, seed: 5);
                var batchPromptCount = 0;
                var batchReportedCount = 0;
                window.ConfirmBatchContentChangedDecisionForTests = (count, _) =>
                {
                    batchPromptCount++;
                    batchReportedCount = count;
                    return true; // 沿用
                };

                var outDir = Path.Combine(root, "out");
                Directory.CreateDirectory(outDir);
                window.AddCollectionPhotos([p3, p4, p5]);
                foreach (var photo in window.Collection.Photos)
                    window.Collection.Select(photo.ID, true);

                var reviewTask = window.PrepareCollectionExportAsync([], ExportFormat.Jpeg, null, outDir);
                PumpUntil(() => reviewTask.IsCompleted, TimeSpan.FromSeconds(20));
                var review = reviewTask.GetAwaiter().GetResult();
                Assert.NotNull(review);
                Assert.Equal(1, batchPromptCount);
                Assert.Equal(2, batchReportedCount);
                Assert.Equal(0.9, store.ReadState(p3, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);
                Assert.Equal(1.0, store.ReadState(p4, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);

                // E) 勾选“其余照片也这样处理”：第一张问一次，第二张不再问自动照办
                var p6 = WriteTestPng(Path.Combine(dir, "p6.png"), 150, 50, 90, seed: 6);
                var p7 = WriteTestPng(Path.Combine(dir, "p7.png"), 50, 150, 90, seed: 7);
                SeedFingerprintedEdit(store, p6, 1.2);
                SeedFingerprintedEdit(store, p7, 1.3);
                OverwriteWithDifferentContent(p6, 11, 22, 33, seed: 96);
                OverwriteWithDifferentContent(p7, 44, 55, 66, seed: 97);

                openPrompts = 0;
                window.ConfirmContentChangedDecisionForTests = _ =>
                {
                    openPrompts++;
                    return new PhotoContentChangedDecision(AdoptPrevious: true, ApplyToRemaining: true);
                };
                window.OpenFile(p6);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(1, openPrompts);
                Assert.Equal(1.2, window.Settings[Parameter.Exposure], 3);

                window.OpenFile(p7);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(1, openPrompts); // 第二张不再弹窗
                Assert.Equal(1.3, window.Settings[Parameter.Exposure], 3);
            }
            finally
            {
                CloseWindowQuietly(window);
                EditStore.SetSessionContentChangedDecision(editsDir, null);
                EditStore.ReleaseNativeStoresUnder(root);
                if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
            }
        });

    // 测试 6：云盘“仅在线”——不在 UI 线程读；等待期间改旧照片改动落库；中途换照片不跳回；取不下来留旧照片并可继续保存
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void CloudOnlyOpen_MaterializesOffUiThread_SavesOldPhotoEdits_CancelsOnSwitch_AndKeepsOldOnError() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-cloud-open-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            var profile = Path.Combine(root, "profile");
            var editsDir = Path.Combine(profile, "Edits");
            MainWindow? window = null;
            try
            {
                var dir = Path.Combine(root, "photos");
                var localA = WriteTestPng(Path.Combine(dir, "localA.png"), 180, 90, 60, seed: 10);
                var cloudB = WriteTestPng(Path.Combine(dir, "cloudB.png"), 60, 180, 90, seed: 20);
                var localC = WriteTestPng(Path.Combine(dir, "localC.png"), 90, 60, 180, seed: 30);
                var cloudFail = WriteTestPng(Path.Combine(dir, "cloudFail.png"), 150, 150, 60, seed: 40);

                var uiThreadId = Thread.CurrentThread.ManagedThreadId;
                window = TestWindowState.CreateIsolatedWindow(profile, editDirectory: editsDir, width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1200, 760));

                // 先打开普通照片 A
                window.OpenFile(localA);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(localA, window.CurrentFile);

                // 场景 1：打开云盘照片 B -> 后台取回，等待期间改旧照片 A（保持 EditDirty），下载完成后 A 的改动落库并切到 B
                var materializeStarted = new ManualResetEventSlim(false);
                var allowMaterializeFinish = new ManualResetEventSlim(false);
                var materializeThreadId = 0;

                window.IsCloudOnlyPhotoForTests = p =>
                    StringComparer.OrdinalIgnoreCase.Equals(p, cloudB) ||
                    StringComparer.OrdinalIgnoreCase.Equals(p, cloudFail);
                window.MaterializeCloudOnlyPhotoForTests = (p, token) =>
                {
                    materializeThreadId = Thread.CurrentThread.ManagedThreadId;
                    materializeStarted.Set();
                    Assert.True(allowMaterializeFinish.Wait(TimeSpan.FromSeconds(10)));
                    token.ThrowIfCancellationRequested();
                };

                window.OpenFile(cloudB);
                Assert.True(materializeStarted.Wait(TimeSpan.FromSeconds(5)));
                Assert.NotEqual(uiThreadId, materializeThreadId);
                Assert.True(window.CloudOpenPendingForTests);
                Assert.Equal(localA, window.CurrentFile); // 仍在旧照片

                // 等待期间拖动滑杆改旧照片 A（模拟仍在交互中尚未落库）
                window.Interacting = true;
                window.Settings.Set(Parameter.Exposure, 1.15);
                window.MarkEditedForTests();
                window.Interacting = false;
                Assert.True(window.EditDirty);

                allowMaterializeFinish.Set();
                PumpUntil(() => StringComparer.OrdinalIgnoreCase.Equals(window.CurrentFile, cloudB) && window.ExactReady,
                    TimeSpan.FromSeconds(20));
                Assert.Equal(cloudB, window.CurrentFile);
                // 验证等待期间改的旧照片 A 已保存到库里！
                var savedA = window.EditStoreInstance!.ReadState(localA, allowCloudDownload: true);
                Assert.NotNull(savedA.Edit);
                Assert.Equal(1.15, savedA.Edit!.Settings.Restore()[Parameter.Exposure], 3);

                // 场景 2：中途换普通照片 C -> 挂起的云盘打开作废，放行后不会跳回 cloudB
                window.OpenFile(localA);
                PumpUntil(() => StringComparer.OrdinalIgnoreCase.Equals(window.CurrentFile, localA) && window.ExactReady,
                    TimeSpan.FromSeconds(20));

                materializeStarted.Reset();
                allowMaterializeFinish.Reset();
                window.OpenFile(cloudB);
                Assert.True(materializeStarted.Wait(TimeSpan.FromSeconds(5)));

                // 用户中途改点普通照片 C
                window.OpenFile(localC);
                PumpUntil(() => StringComparer.OrdinalIgnoreCase.Equals(window.CurrentFile, localC) && window.ExactReady,
                    TimeSpan.FromSeconds(20));
                Assert.Equal(localC, window.CurrentFile);

                // 放行旧云盘下载，再泵一下 UI，确认不会跳回 cloudB
                allowMaterializeFinish.Set();
                PumpUntil(() => window.PendingCloudOpenTaskForTests?.IsCompleted != false, TimeSpan.FromSeconds(5));
                Thread.Sleep(80);
                PumpUntil(() => true, TimeSpan.FromMilliseconds(50));
                Assert.Equal(localC, window.CurrentFile);

                // 场景 3：取不下来报错 -> 留在旧照片 C 上，且旧照片 C 仍能继续改并保存
                window.MaterializeCloudOnlyPhotoForTests = (_, _) => throw new IOException("Cloud provider offline");
                window.OpenFile(cloudFail);
                PumpUntil(() => !window.CloudOpenPendingForTests, TimeSpan.FromSeconds(10));
                Assert.Equal(localC, window.CurrentFile);

                window.Settings.Set(Parameter.Exposure, -0.65);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var savedC = window.EditStoreInstance!.ReadState(localC, allowCloudDownload: true);
                Assert.NotNull(savedC.Edit);
                Assert.Equal(-0.65, savedC.Edit!.Settings.Restore()[Parameter.Exposure], 3);
            }
            finally
            {
                CloseWindowQuietly(window);
                EditStore.ReleaseNativeStoresUnder(root);
                if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
            }
        });

    // 测试 8（主窗口恢复横幅）+ 重开对齐账本
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void MainWindow_ShowsOneShotRecoveryBanner_AndAlignsLedgerOnExternalEditReopen() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-recovery-banner-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            var profile = Path.Combine(root, "profile");
            var editsDir = Path.Combine(profile, "Edits");
            MainWindow? window1 = null;
            MainWindow? window2 = null;
            try
            {
                var dir = Path.Combine(root, "photos");
                var photoA = WriteTestPng(Path.Combine(dir, "a.png"), 120, 140, 160, seed: 81);
                var photoB = WriteTestPng(Path.Combine(dir, "b.png"), 160, 140, 120, seed: 82);

                // 先正常写一条编辑并生成一份当日备份
                using (var seed = new EditStore(editsDir))
                {
                    seed.Save(photoA, MakeExposure(0.5).Capture(), null);
                    var backed = new ManualResetEventSlim(false);
                    seed.StartDailyBackup(onExecuted: (_, _) => backed.Set());
                    Assert.True(backed.Wait(TimeSpan.FromSeconds(10)));
                }

                // 破坏 edits.db，再启动主窗口：应自动恢复并显示一次横幅
                EditStore.ReleaseNativeStore(editsDir);
                var dbPath = Path.Combine(editsDir, "edits.db");
                foreach (var f in new[] { dbPath + "-wal", dbPath + "-shm" })
                    if (File.Exists(f)) File.Delete(f);
                File.WriteAllText(dbPath, "CORRUPT_HEADER_DATA");

                window1 = TestWindowState.CreateIsolatedWindow(profile, editDirectory: editsDir, width: 1200, height: 760);
                window1.GpuMode.SelectedIndex = 1;
                PumpUntil(() => window1.StoreRecoveryBannerVisibleForTests, TimeSpan.FromSeconds(10));
                Assert.True(window1.StoreRecoveryBannerVisibleForTests);
                Assert.Contains("编辑库损坏，已用 ", window1.StoreRecoveryBannerTextForTests);

                window1.DismissStoreRecoveryBannerForTests();
                Assert.False(window1.StoreRecoveryBannerVisibleForTests);

                // 重开照片对齐账本测试：打开 A (+0.5) -> 看 B -> 外部改 A 为 +1.2 -> 重开 A -> 改回 +0.5 保存成功
                window1.OpenFile(photoA);
                PumpUntil(() => window1.ExactReady && !window1.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(0.5, window1.Settings[Parameter.Exposure], 3);

                window1.OpenFile(photoB);
                PumpUntil(() => window1.ExactReady && !window1.SchedulerBusy, TimeSpan.FromSeconds(20));

                // 外部连接把 A 改成 +1.2
                Assert.Equal(Native.StatusOk, Native.sony2fuji_store_open(profile, Native.StorePlatformWindows, out var extPtr));
                try
                {
                    var extEdit = new SavedEdit(OriginalIdentity.Read(photoA), MakeExposure(1.2).Capture(), null);
                    var json = System.Text.Json.JsonSerializer.Serialize(extEdit);
                    Assert.Equal(Native.StatusOk, Native.sony2fuji_edits_upsert(extPtr, photoA, json));
                }
                finally
                {
                    Native.sony2fuji_store_close(extPtr);
                }

                window1.OpenFile(photoA);
                PumpUntil(() => window1.ExactReady && !window1.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.Equal(1.2, window1.Settings[Parameter.Exposure], 3);

                window1.Settings.Set(Parameter.Exposure, 0.5);
                window1.MarkEditedForTests();
                Assert.True(window1.SaveEditsForTests());
                Assert.Equal(0.5, window1.EditStoreInstance!.ReadState(photoA, allowCloudDownload: true).Edit!.Settings.Restore()[Parameter.Exposure], 3);

                CloseWindowQuietly(window1);
                window1 = null;

                // 第二次启动新窗口：恢复提示已被消费，不再出现横幅
                window2 = TestWindowState.CreateIsolatedWindow(profile, editDirectory: editsDir, width: 1200, height: 760);
                PumpUntil(() => true, TimeSpan.FromMilliseconds(200));
                Thread.Sleep(150);
                PumpUntil(() => true, TimeSpan.FromMilliseconds(50));
                Assert.False(window2.StoreRecoveryBannerVisibleForTests);
            }
            finally
            {
                CloseWindowQuietly(window1);
                CloseWindowQuietly(window2);
                EditStore.ReleaseNativeStoresUnder(root);
                if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
            }
        });

    // 测试 5b：批量询问框被直接关掉时取消导出与同步（无文件输出、旧记录不动）；窗口不可见仍放行；询问期间拦截助手请求
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void BatchContentChanged_DismissedDialogCancelsExportSyncAndBlocksAgent() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-batch-dismiss-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            var profile = Path.Combine(root, "profile");
            var editsDir = Path.Combine(profile, "Edits");
            MainWindow? window = null;
            try
            {
                var dir = Path.Combine(root, "photos");
                var p0 = WriteTestPng(Path.Combine(dir, "p0.png"), 100, 100, 100, seed: 10);
                var p1 = WriteTestPng(Path.Combine(dir, "p1.png"), 210, 50, 50, seed: 11);
                var p2 = WriteTestPng(Path.Combine(dir, "p2.png"), 50, 210, 50, seed: 12);

                window = TestWindowState.CreateIsolatedWindow(profile, editDirectory: editsDir, width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                var store = window.EditStoreInstance!;

                SeedFingerprintedEdit(store, p1, 0.8);
                SeedFingerprintedEdit(store, p2, 0.9);
                OverwriteWithDifferentContent(p1, 15, 25, 35, seed: 81);
                OverwriteWithDifferentContent(p2, 25, 35, 45, seed: 82);

                // 先打开未变化的 p0，方便验证询问期间助手忙检查生效且同步有来源
                window.OpenFile(p0);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                window.Settings.Set(Parameter.Exposure, 0.4);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());

                // 模拟用户直接关掉批量询问框（返回 null）：批量导出与同步都取消，且询问期间助手被判忙
                var batchBusyBlocked = false;
                var batchPrompts = 0;
                window.ConfirmBatchContentChangedDecisionForTests = (count, _) =>
                {
                    batchPrompts++;
                    Assert.Equal(2, count);
                    var ex = Assert.Throws<AgentRpcException>(() => window.EnsureEditorNotBusyForAgentForTests());
                    Assert.Equal(AgentIpcErrorCode.Busy, ex.Code);
                    batchBusyBlocked = true;
                    return null;
                };

                var outDir = Path.Combine(root, "out");
                Directory.CreateDirectory(outDir);
                window.AddCollectionPhotos([p1, p2]);
                foreach (var photo in window.Collection.Photos)
                    window.Collection.Select(photo.ID, true);

                var reviewTask = window.PrepareCollectionExportAsync([], ExportFormat.Jpeg, null, outDir);
                PumpUntil(() => reviewTask.IsCompleted, TimeSpan.FromSeconds(20));
                Assert.Null(reviewTask.GetAwaiter().GetResult());
                Assert.Equal(1, batchPrompts);
                Assert.True(batchBusyBlocked);
                Assert.Empty(Directory.EnumerateFileSystemEntries(outDir));
                Assert.True(store.InspectPhotoIdentity(p1, allowCloudDownload: true).NeedsDecision);
                Assert.True(store.InspectPhotoIdentity(p2, allowCloudDownload: true).NeedsDecision);

                // 同步调整：关掉询问框后 PrepareAdjustmentTargets 返回 null，不写任何照片
                var payload = window.CopyCurrentAdjustments(AdjustmentScope.All);
                var syncTask = window.PrepareAdjustmentTargets(payload, [p1, p2], AdjustmentHistoryAction.Synchronize);
                PumpUntil(() => syncTask.IsCompleted, TimeSpan.FromSeconds(20));
                Assert.Null(syncTask.GetAwaiter().GetResult());
                Assert.Equal(2, batchPrompts);
                Assert.True(store.InspectPhotoIdentity(p1, allowCloudDownload: true).NeedsDecision);
                Assert.True(store.InspectPhotoIdentity(p2, allowCloudDownload: true).NeedsDecision);

                // 单张打开询问期间同样拦截助手请求，结束后恢复正常
                var singleBusyBlocked = false;
                window.ConfirmContentChangedDecisionForTests = _ =>
                {
                    var ex = Assert.Throws<AgentRpcException>(() => window.EnsureEditorNotBusyForAgentForTests());
                    Assert.Equal(AgentIpcErrorCode.Busy, ex.Code);
                    singleBusyBlocked = true;
                    return null;
                };
                window.OpenFile(p1);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(20));
                Assert.True(singleBusyBlocked);
                window.EnsureEditorNotBusyForAgentForTests(); // 询问结束后不再报忙

                // 窗口不可见且未注入弹窗钩子时，批量检查保持放行（测试/后台场景）
                window.ConfirmBatchContentChangedDecisionForTests = null;
                var headlessTask = window.ResolveBatchContentChangedIfNeededAsync([p1, p2]);
                PumpUntil(() => headlessTask.IsCompleted, TimeSpan.FromSeconds(20));
                Assert.True(headlessTask.GetAwaiter().GetResult());
                Assert.True(store.InspectPhotoIdentity(p1, allowCloudDownload: true).NeedsDecision);
                Assert.True(store.InspectPhotoIdentity(p2, allowCloudDownload: true).NeedsDecision);
            }
            finally
            {
                CloseWindowQuietly(window);
                EditStore.SetSessionContentChangedDecision(editsDir, null);
                EditStore.ReleaseNativeStoresUnder(root);
                if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
            }
        });
}
