using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class CloseMissingPhotoWpfTests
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

    private static string WriteTestPng(string directory, string name, byte seed = 0)
    {
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, name);
        const int w = 24, h = 16, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = (byte)((80 + seed * 37) & 0xFF);
            pixels[i + 1] = (byte)((120 + seed * 53) & 0xFF);
            pixels[i + 2] = (byte)((170 + seed * 71) & 0xFF);
            pixels[i + 3] = 255;
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
        bmp.Freeze();
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    private static Dictionary<string, byte[]> SnapshotEditsDirectory(string directory)
    {
        var result = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        if (!Directory.Exists(directory)) return result;
        foreach (var file in Directory.GetFiles(directory))
        {
            if (file.EndsWith("-shm", StringComparison.OrdinalIgnoreCase) ||
                file.EndsWith("-wal", StringComparison.OrdinalIgnoreCase) ||
                file.EndsWith(".lock", StringComparison.OrdinalIgnoreCase)) continue;
            // 常驻句柄打开期间 writes 先在 WAL，关闭句柄后 checkpoint 合入 edits.db；.edits.notify 与 edits.json 反映逻辑写入序号。
            if (string.Equals(Path.GetFileName(file), "edits.db", StringComparison.OrdinalIgnoreCase)) continue;
            using var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var ms = new MemoryStream();
            stream.CopyTo(ms);
            result[Path.GetFileName(file)] = ms.ToArray();
        }
        return result;
    }

    private static void AssertSnapshotsEqual(Dictionary<string, byte[]> expected, Dictionary<string, byte[]> actual)
    {
        Assert.Equal(expected.Count, actual.Count);
        foreach (var (name, bytes) in expected)
        {
            Assert.True(actual.TryGetValue(name, out var actualBytes), $"编辑库缺少文件：{name}");
            Assert.Equal(bytes, actualBytes);
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void DeletedPhotoWithoutUnsavedEdits_ClosesDirectlyWithoutPrompt() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-missing-clean-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoA = WriteTestPng(Path.Combine(root, "photos"), "a.png");
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1200, 760));

                window.OpenFile(photoA);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));
                Assert.True(window.ExactReady);

                window.Settings.Set(Parameter.Exposure, 0.4);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var baseline = SnapshotEditsDirectory(window.Paths.EditsDirectory);

                File.Delete(photoA);
                var prompts = 0;
                window.ConfirmUnsavedDepartureForTests = _ => { prompts++; return false; };

                // 无未保存修改：走完整关闭退出链路（含 PrepareUpdateQuitAsync），不弹确认框
                window.Close();
                PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(10));
                Assert.True(window.CloseFinished);
                Assert.Equal(0, prompts);
                AssertSnapshotsEqual(baseline, SnapshotEditsDirectory(window.Paths.EditsDirectory));
            }
            finally
            {
                if (window != null && !window.CloseFinished)
                {
                    window.FinishCloseForTests();
                    PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(5));
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void DeletedPhotoWithUnsavedEdits_ClosePromptSupportsCancelRetryAndDiscardWithoutMutatingStore() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-missing-close-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoA = WriteTestPng(Path.Combine(root, "photos"), "a.png");
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1200, 760));

                window.OpenFile(photoA);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));
                Assert.True(window.ExactReady);

                window.Settings.Set(Parameter.Exposure, 0.4);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var baseline = SnapshotEditsDirectory(window.Paths.EditsDirectory);

                File.Delete(photoA);
                window.Settings.Set(Parameter.Exposure, 1.2);
                window.MarkEditedForTests();
                PumpUntil(() => !window.HasPendingBackgroundSave, TimeSpan.FromSeconds(10));
                Assert.False(window.SaveEditsForTests());
                Assert.True(window.EditDirty);

                var prompts = new List<UnsavedDeparturePrompt>();
                var nextChoice = false;
                window.ConfirmUnsavedDepartureForTests = prompt =>
                {
                    prompts.Add(prompt);
                    return nextChoice;
                };

                // 第一次关闭（走完整 PrepareUpdateQuitAsync -> WindowClosing），选“取消”
                nextChoice = false;
                window.Close();
                PumpUntil(() => prompts.Count == 1, TimeSpan.FromSeconds(10));
                Assert.Single(prompts);
                Assert.Equal(Loc.Text("调整没有保存"), prompts[0].Title);
                Assert.Equal(Loc.Text("不保存并关闭"), prompts[0].ConfirmButtonText);
                Assert.Equal(Loc.Text("取消"), prompts[0].CancelButtonText);
                Assert.True(prompts[0].Closing);
                Assert.Contains(Loc.Text("照片可能被移走、删除，或所在的硬盘已断开。"), prompts[0].Message);
                Assert.True(prompts[0].Message.Length > Loc.Text("照片可能被移走、删除，或所在的硬盘已断开。").Length + 4,
                    "确认框正文应带上具体错误原因");
                Assert.False(window.CloseFinished);
                Assert.False(window.ClosingFlag);
                Assert.True(window.EditDirty);
                Assert.Equal(1.2, window.Settings[Parameter.Exposure], 6);
                AssertSnapshotsEqual(baseline, SnapshotEditsDirectory(window.Paths.EditsDirectory));

                // 再次关闭，选“不保存并关闭”
                nextChoice = true;
                window.Close();
                PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(10));
                Assert.True(window.CloseFinished);
                Assert.Equal(2, prompts.Count);
                AssertSnapshotsEqual(baseline, SnapshotEditsDirectory(window.Paths.EditsDirectory));
            }
            finally
            {
                if (window != null && !window.CloseFinished)
                {
                    window.FinishCloseForTests();
                    PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(5));
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void DeletedPhotoWithUnsavedEdits_SwitchPhotoPromptAndBusyCloseWaitWorkWithoutDoublePrompt() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-missing-switch-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photosDir = Path.Combine(root, "photos");
                var photoA = WriteTestPng(photosDir, "a.png", seed: 1);
                var photoB = WriteTestPng(photosDir, "b.png", seed: 2);
                var photoC = WriteTestPng(photosDir, "c.png", seed: 3);

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1200, height: 760);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1200, 760));

                window.LibraryInstance.Add(photosDir);
                var rootFolder = window.LibraryInstance.Roots.Single();
                var browseTask = window.BrowseFolderForTests(rootFolder, reload: true);
                PumpUntil(() => browseTask.IsCompleted, TimeSpan.FromSeconds(15));
                browseTask.GetAwaiter().GetResult();
                // 避免删图后 200ms 定时刷新把目录顺序清空，确保稳定复现相邻切图路径
                window.PhotoFolderRefreshTimer.Stop();
                window.PhotoFolderRefreshTimer.Interval = TimeSpan.FromMinutes(10);

                window.OpenFile(photoA);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));
                window.Settings.Set(Parameter.Exposure, 0.4);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var baselineA = SnapshotEditsDirectory(window.Paths.EditsDirectory);

                File.Delete(photoA);
                window.Settings.Set(Parameter.Exposure, 1.3);
                window.MarkEditedForTests();
                PumpUntil(() => !window.HasPendingBackgroundSave, TimeSpan.FromSeconds(10));
                Assert.False(window.SaveEditsForTests());

                var prompts = new List<UnsavedDeparturePrompt>();
                var nextChoice = false;
                var reentrantTested = false;
                window.ConfirmUnsavedDepartureForTests = prompt =>
                {
                    prompts.Add(prompt);
                    if (!reentrantTested)
                    {
                        reentrantTested = true;
                        // 确认框显示期间再次尝试切换照片，不得连弹两次
                        window.OpenFile(photoC);
                    }
                    return nextChoice;
                };

                // 切换照片（OpenFile）：先选“取消”
                nextChoice = false;
                window.OpenFile(photoB);
                Assert.Single(prompts);
                Assert.Equal(Loc.Text("不保存并继续"), prompts[0].ConfirmButtonText);
                Assert.False(prompts[0].Closing);
                Assert.Equal(photoA, window.CurrentFile, ignoreCase: true);
                Assert.True(window.EditDirty);
                AssertSnapshotsEqual(baselineA, SnapshotEditsDirectory(window.Paths.EditsDirectory));

                // 再次切换照片：选“不保存并继续”
                nextChoice = true;
                window.OpenFile(photoB);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy &&
                    StringComparer.OrdinalIgnoreCase.Equals(window.CurrentFile, photoB), TimeSpan.FromSeconds(30));
                Assert.Equal(2, prompts.Count);
                Assert.Equal(photoB, window.CurrentFile, ignoreCase: true);
                Assert.False(window.EditDirty);
                AssertSnapshotsEqual(baselineA, SnapshotEditsDirectory(window.Paths.EditsDirectory));

                // 相邻切图 StepAdjacentPhoto：保存失败后只弹一次，选“不保存并继续”后切到 photoC
                window.Settings.Set(Parameter.Exposure, 0.6);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var baselineB = SnapshotEditsDirectory(window.Paths.EditsDirectory);

                File.Delete(photoB);
                window.Settings.Set(Parameter.Exposure, 1.5);
                window.MarkEditedForTests();
                PumpUntil(() => !window.HasPendingBackgroundSave, TimeSpan.FromSeconds(10));
                Assert.False(window.SaveEditsForTests());

                prompts.Clear();
                nextChoice = true;
                Assert.True(window.StepAdjacentPhoto(1));
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy &&
                    StringComparer.OrdinalIgnoreCase.Equals(window.CurrentFile, photoC), TimeSpan.FromSeconds(30));
                Assert.Single(prompts);
                Assert.Equal(Loc.Text("不保存并继续"), prompts[0].ConfirmButtonText);
                Assert.Equal(photoC, window.CurrentFile, ignoreCase: true);
                AssertSnapshotsEqual(baselineB, SnapshotEditsDirectory(window.Paths.EditsDirectory));

                // 正在导出时关闭：选“不保存并关闭”后等待导出结束再关，不再二次弹框
                window.Settings.Set(Parameter.Exposure, 0.7);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                var baselineC = SnapshotEditsDirectory(window.Paths.EditsDirectory);

                File.Delete(photoC);
                window.Settings.Set(Parameter.Exposure, 1.6);
                window.MarkEditedForTests();
                PumpUntil(() => !window.HasPendingBackgroundSave, TimeSpan.FromSeconds(10));
                Assert.False(window.SaveEditsForTests());

                prompts.Clear();
                window.ForegroundBusy = true;
                nextChoice = true;
                window.UpdateQuitApproved = true;
                window.Close();
                Assert.Single(prompts);
                Assert.Equal(Loc.Text("不保存并关闭"), prompts[0].ConfirmButtonText);
                Assert.True(window.ClosingFlag);
                Assert.False(window.CloseFinished);

                window.ForegroundBusy = false;
                window.FinishCloseForTests();
                PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(10));
                Assert.True(window.CloseFinished);
                Assert.Single(prompts);
                AssertSnapshotsEqual(baselineC, SnapshotEditsDirectory(window.Paths.EditsDirectory));
            }
            finally
            {
                if (window != null && !window.CloseFinished)
                {
                    window.ForegroundBusy = false;
                    window.FinishCloseForTests();
                    PumpUntil(() => window.CloseFinished, TimeSpan.FromSeconds(5));
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}
