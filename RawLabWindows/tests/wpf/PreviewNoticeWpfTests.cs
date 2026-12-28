using System.ComponentModel;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class PreviewNoticeWpfTests
{
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void SwitchingPhotosShowsTheNoticeOnlyAfterARealFailure() => RunWindow(null, (window, root, notices) =>
    {
        using var firstRough = new ManualResetEventSlim();
        using var exact = new ManualResetEventSlim();
        var fail = false;
        window.RenderPreviewHook = (file, _, _, _, interactive, _, _) =>
        {
            if (Path.GetFileName(file) == "first.png")
            {
                firstRough.Wait(TimeSpan.FromSeconds(30));
                throw new OperationCanceledException();
            }
            if (!interactive) exact.Wait(TimeSpan.FromSeconds(30));
            if (Volatile.Read(ref fail)) throw new InvalidDataException("Fixture: decode failed");
            return Frame();
        };

        // 第一张没显影完就切走，它的取消结果不能算到第二张头上
        window.OpenFile(Photo(root, "first.png"));
        WpfTestHost.PumpUntil(() => window.SchedulerHasActive);
        window.OpenFile(Photo(root, "second.png"));
        firstRough.Set();
        WpfTestHost.PumpUntil(() => window.CurrentResult != null);
        Assert.True(window.SchedulerBusy);
        Assert.False(window.ExactReady);
        exact.Set();
        WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
        Assert.Empty(notices);

        Volatile.Write(ref fail, true);
        window.ScheduleForTests();
        WpfTestHost.PumpUntil(() => window.CanvasErrorBanner.Visibility == Visibility.Visible);
        Assert.Equal(Visibility.Visible, window.RetryButton.Visibility);

        Volatile.Write(ref fail, false);
        exact.Reset();
        WpfTestHost.Click(window.RetryButton);
        Assert.Equal(Visibility.Collapsed, window.CanvasErrorBanner.Visibility);
        notices.Clear();
        exact.Set();
        WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
        Assert.Empty(notices);
    });

    [StaTheory]
    [InlineData(false)]
    [InlineData(true)]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void AutomaticAIRepreparationIsNotShownAsAFailure(bool pictureShown)
    {
        using var release = new ManualResetEventSlim(true);
        var started = 0;
        var failPreparation = false;
        var job = new AIDenoiseJob((_, _, progress) =>
        {
            Interlocked.Increment(ref started);
            release.Wait(TimeSpan.FromSeconds(30));
            progress.Token.ThrowIfCancellationRequested();
            if (Volatile.Read(ref failPreparation)) throw new InvalidOperationException("Fixture: model failed");
        });
        RunWindow(job, (window, root, notices) =>
        {
            var notReady = !pictureShown;
            window.RenderPreviewHook = (_, _, _, _, _, _, _) =>
            {
                if (!Volatile.Read(ref notReady)) return Frame();
                Volatile.Write(ref notReady, false);
                release.Reset();
                throw new AINotReadyException("Fixture: AI result was dropped");
            };
            var photo = Photo(root, "ai.png");
            var identity = OriginalIdentity.Read(photo);
            new EditStore(window.Paths.EditsDirectory).SaveState(
                identity, new SavedEdit(identity, new Adjustments { AIDenoiseEnabled = true }.Capture(), null));
            window.OpenFile(photo);
            if (pictureShown)
            {
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Volatile.Write(ref notReady, true);
                window.ScheduleForTests();
            }
            WpfTestHost.PumpUntil(() => started == 2 && job.State.IsRunning && !window.SchedulerBusy);
            window.RefreshControlsForTests();
            Assert.Equal(pictureShown, window.CurrentResult != null);
            Assert.Equal(Visibility.Visible, window.BusyIndicator.Visibility);
            Assert.Equal(Loc.Text("正在显影…"), AutomationProperties.GetItemStatus(window.BusyIndicator));
            if (!pictureShown) Assert.Equal(Loc.Text("正在显影…"), window.CanvasStatusTitle.Text);
            Assert.Empty(notices);

            // 重新准备也失败了才是真的失败；原本没画面的照片也会先不含 AI 降噪打开，并给出与稍后失败一致的横幅提示
            Volatile.Write(ref failPreparation, true);
            release.Set();
            WpfTestHost.PumpUntil(() => window.RetryButton.Visibility == Visibility.Visible && !window.SchedulerBusy);
            Assert.Equal(AIDenoiseStatus.Failed, job.State.Status);
            Assert.NotNull(window.CurrentResult);
            Assert.Equal(Visibility.Collapsed, window.CanvasEmptyStatus.Visibility);
            Assert.Equal(Visibility.Visible, window.CanvasErrorBanner.Visibility);
        });
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void FailedAIPreparationOnOpenWithoutCameraPreviewOpensPhotoWithoutAIAndMatchesLaterFailure()
    {
        var failPreparation = false;
        var job = new AIDenoiseJob((_, _, progress) =>
        {
            progress.Token.ThrowIfCancellationRequested();
            if (Volatile.Read(ref failPreparation)) throw new InvalidOperationException("Fixture: model failed");
        });
        RunWindow(job, (window, root, _) =>
        {
            var failRender = false;
            bool? lastRenderedAI = null;
            window.RenderPreviewHook = (_, settings, _, _, _, _, _) =>
            {
                if (Volatile.Read(ref failRender)) throw new AIDenoiseException("Fixture: model failed");
                lastRenderedAI = settings.ActiveAIDenoise;
                return Frame();
            };
            string SaveAiPhoto(string name)
            {
                var path = Photo(root, name);
                var id = OriginalIdentity.Read(path);
                new EditStore(window.Paths.EditsDirectory).SaveState(
                    id, new SavedEdit(id, new Adjustments { AIDenoiseEnabled = true }.Capture(), null));
                return path;
            }

            // 对照组：照片已打开后 AI 稍后失败
            var laterPhoto = SaveAiPhoto("later.png");
            window.OpenFile(laterPhoto);
            WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
            Assert.Equal(true, lastRenderedAI);
            Volatile.Write(ref failRender, true);
            window.ScheduleForTests();
            WpfTestHost.PumpUntil(() => window.RenderFailed && !window.SchedulerBusy);
            var laterBannerVisible = window.CanvasErrorBanner.Visibility;
            var laterRetryVisible = window.RetryButton.Visibility;
            var laterItemStatus = AutomationProperties.GetItemStatus(window.BusyIndicator);
            var laterStatus = window.Status.Text;

            // 打开无相机预览的照片时 AI 准备直接失败：不能一直停在“正在显影…”，必须不含 AI 降噪打开并显示同一提示
            Volatile.Write(ref failRender, false);
            Volatile.Write(ref failPreparation, true);
            lastRenderedAI = null;
            var openPhoto = SaveAiPhoto("open.png");
            window.OpenFile(openPhoto);
            WpfTestHost.PumpUntil(() => job.State.Status == AIDenoiseStatus.Failed);
            var waitOpen = System.Diagnostics.Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => (window.CurrentResult != null && !window.SchedulerBusy) || waitOpen.ElapsedMilliseconds > 1500);

            Assert.NotNull(window.CurrentResult);
            Assert.Equal(false, lastRenderedAI);
            Assert.True(window.Settings.AIDenoiseEnabled);
            Assert.False(window.ExactReady);
            Assert.False(window.ExportPng.IsEnabled);
            Assert.Equal(Visibility.Collapsed, window.CanvasEmptyStatus.Visibility);
            Assert.Equal(laterBannerVisible, window.CanvasErrorBanner.Visibility);
            Assert.Equal(laterRetryVisible, window.RetryButton.Visibility);
            Assert.Equal(laterItemStatus, AutomationProperties.GetItemStatus(window.BusyIndicator));
            Assert.Equal(laterStatus, window.Status.Text);
        });
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void CanvasNoticeRetryUsesTheSamePathAsTheAIPanelRetry()
    {
        using var release = new ManualResetEventSlim(true);
        var started = 0;
        var failPreparation = false;
        var job = new AIDenoiseJob((_, _, progress) =>
        {
            Interlocked.Increment(ref started);
            release.Wait(TimeSpan.FromSeconds(30));
            progress.Token.ThrowIfCancellationRequested();
            if (Volatile.Read(ref failPreparation)) throw new InvalidOperationException("Fixture: model failed");
        });
        RunWindow(job, (window, root, _) =>
        {
            var savedAiAvail = RenderEngine.AIAvailableProvider;
            var savedAiDev = RenderEngine.AIDeviceAvailableProvider;
            RenderEngine.AIAvailableProvider = () => true;
            RenderEngine.AIDeviceAvailableProvider = _ => true;
            try
            {
                InstallSyntheticAIModel(window);
                var failRender = false;
                window.RenderPreviewHook = (_, _, _, _, _, _, _) =>
                {
                    if (Volatile.Read(ref failRender)) throw new AIDenoiseException("Fixture: GPU lost");
                    return Frame();
                };
                var photo = Path.Combine(root, "ai-retry.dng");
                File.Copy(TestInputs.AiWindowRaw(), photo);
                var identity = OriginalIdentity.Read(photo);
                new EditStore(window.Paths.EditsDirectory).SaveState(
                    identity, new SavedEdit(identity, new Adjustments { AIDenoiseEnabled = true }.Capture(), null));

                window.OpenFile(photo);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Assert.Equal(1, started);

                Volatile.Write(ref failRender, true);
                window.ScheduleForTests();
                WpfTestHost.PumpUntil(() => window.CanvasErrorBanner.Visibility == Visibility.Visible && !window.SchedulerBusy);
                Assert.Equal(AIDenoiseStatus.Failed, job.State.Status);
                window.SelectToolForTests(EditorAdjustmentTool.Denoise);
                window.RefreshControlsForTests();
                Assert.True(((Button)window.DenoiseEditor.FindName("AIRetry")).IsEnabled);

                Volatile.Write(ref failRender, false);
                release.Reset();
                var bannerRetry = WpfTestHost.Descendants<Button>(window.CanvasErrorBanner).Single();
                WpfTestHost.Click(bannerRetry);
                var waitStart = System.Diagnostics.Stopwatch.StartNew();
                WpfTestHost.PumpUntil(() => (started == 2 && job.State.IsRunning) || waitStart.ElapsedMilliseconds > 1500);
                Assert.Equal(2, started);
                Assert.True(job.State.IsRunning);
                Assert.Equal(Visibility.Collapsed, window.CanvasErrorBanner.Visibility);
                Assert.Equal(Loc.Text("正在显影…"), window.Status.Text);

                // 重试又失败，再从面板重试：状态栏同样不能停在上一次的失败上
                Volatile.Write(ref failPreparation, true);
                release.Set();
                WpfTestHost.PumpUntil(() => window.CanvasErrorBanner.Visibility == Visibility.Visible && !window.SchedulerBusy);
                Assert.Contains("Fixture: model failed", window.Status.Text);
                Volatile.Write(ref failPreparation, false);
                release.Reset();
                WpfTestHost.Click((Button)window.DenoiseEditor.FindName("AIRetry"));
                WpfTestHost.PumpUntil(() => started == 3 && job.State.IsRunning);
                Assert.Equal(Loc.Text("正在显影…"), window.Status.Text);

                release.Set();
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Assert.Equal(AIDenoiseStatus.Ready, job.State.Status);
                Assert.Equal(Visibility.Collapsed, window.CanvasErrorBanner.Visibility);
            }
            finally
            {
                RenderEngine.AIAvailableProvider = savedAiAvail;
                RenderEngine.AIDeviceAvailableProvider = savedAiDev;
            }
        });
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void RetryIsOfferedOnlyWhenItCanDoSomething()
    {
        var job = new AIDenoiseJob((_, _, _) => throw new InvalidOperationException("Fixture: model failed"));
        RunWindow(job, (window, root, _) =>
        {
            var failRender = true;
            window.RenderPreviewHook = (_, _, _, _, _, _, _) =>
                Volatile.Read(ref failRender) ? throw new IOException("Fixture: file is locked") : Frame();
            var photo = Photo(root, "no-model.png");
            var identity = OriginalIdentity.Read(photo);
            new EditStore(window.Paths.EditsDirectory).SaveState(
                identity, new SavedEdit(identity, new Adjustments { AIDenoiseEnabled = true }.Capture(), null));

            // AI 启动不了，连不含 AI 的画面也没读出来：重试要能把照片打开
            window.OpenFile(photo);
            WpfTestHost.PumpUntil(() => window.CanvasStatusRetry.Visibility == Visibility.Visible && !window.SchedulerBusy);
            Assert.Null(window.CurrentResult);
            Assert.True(window.CanvasStatusRetry.IsEnabled);
            Volatile.Write(ref failRender, false);
            WpfTestHost.Click(window.CanvasStatusRetry);
            var wait = System.Diagnostics.Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => (window.CurrentResult != null && !window.SchedulerBusy) || wait.ElapsedMilliseconds > 3000);
            Assert.NotNull(window.CurrentResult);

            // 画面已在，只差启动不了的 AI：和面板里的重试一样不可点
            window.RefreshControlsForTests();
            Assert.Equal(Visibility.Visible, window.CanvasErrorBanner.Visibility);
            Assert.False(WpfTestHost.Descendants<Button>(window.CanvasErrorBanner).Single().IsEnabled);
            Assert.False(window.RetryButton.IsEnabled);
        });
    }

    [StaTheory]
    [InlineData(true)]
    [InlineData(false)]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void PhotoOpensWithoutAIWhenItsFirstRenderCannotUseTheResult(bool neverReady)
    {
        RunWindow(new AIDenoiseJob((_, _, _) => { }), (window, root, _) =>
        {
            window.RenderPreviewHook = (_, settings, _, _, _, _, _) =>
                !settings.ActiveAIDenoise ? Frame()
                : neverReady ? throw new AINotReadyException("Fixture: AI result was dropped")
                : throw new AIDenoiseException("Fixture: GPU lost");
            window.OpenFile(SaveAIPhoto(window, root, "first-render.png", null));
            var wait = System.Diagnostics.Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => (window.CurrentResult != null && !window.SchedulerBusy) || wait.ElapsedMilliseconds > 4000);
            Assert.NotNull(window.CurrentResult);
            Assert.False(window.ExactReady);
            Assert.False(window.ExportPng.IsEnabled);
            Assert.True(window.SaveEditsForTests());
            var cache = window.PhotoPreviewCacheDirectory;
            Assert.True(cache == null || !Directory.Exists(cache) || Directory.GetFiles(cache, "*", SearchOption.AllDirectories).Length == 0);
        });
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void PhotoOpenedWithoutAIStillFollowsEditsAndARestoredLook()
    {
        RunWindow(new AIDenoiseJob((_, _, _) => throw new InvalidOperationException("Fixture: model failed")), (window, root, _) =>
        {
            var rendered = 0;
            var exposure = -1.0;
            var failRender = false;
            window.RenderPreviewHook = (_, settings, _, _, _, _, _) =>
            {
                Interlocked.Increment(ref rendered);
                if (Volatile.Read(ref failRender)) throw new IOException("Fixture: file is locked");
                exposure = settings[Parameter.Exposure];
                return Frame();
            };
            void Settle(Func<bool> done)
            {
                var wait = System.Diagnostics.Stopwatch.StartNew();
                WpfTestHost.PumpUntil(() => (done() && !window.SchedulerBusy) || wait.ElapsedMilliseconds > 3000);
            }
            void Expose(double value)
            {
                window.SelectToolForTests(EditorAdjustmentTool.Exposure);
                var row = window.GetParameterRowForTests(EditorAdjustmentTool.Exposure);
                row.Number.Text = value.ToString(System.Globalization.CultureInfo.InvariantCulture);
                row.Commit();
            }
            var look = Path.Combine(root, "looks", "x.cube");
            Directory.CreateDirectory(Path.GetDirectoryName(look)!);
            window.OpenFile(SaveAIPhoto(window, root, "live.png", look));
            Settle(() => window.CurrentResult != null);
            Assert.Equal(Visibility.Visible, window.LookDegradedBanner.Visibility);

            File.WriteAllText(look, "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n");
            Settle(() => window.LookDegradedBanner.Visibility == Visibility.Collapsed);
            window.ScheduleForTests();
            Settle(() => window.LookDegradedBanner.Visibility == Visibility.Collapsed);
            Assert.Equal(Visibility.Collapsed, window.LookDegradedBanner.Visibility);

            Expose(0.5);
            Settle(() => exposure == 0.5);
            Assert.Equal(0.5, exposure);
            Assert.False(window.ExportPng.IsEnabled);
            Assert.False(window.CanvasErrorRetry.IsEnabled);

            // 不含 AI 的渲染自己失败了：重试又有用了
            Volatile.Write(ref failRender, true);
            Expose(0.7);
            Settle(() => window.Status.Text.Contains("file is locked"));
            Assert.True(window.CanvasErrorRetry.IsEnabled);
            Volatile.Write(ref failRender, false);
            WpfTestHost.Click(window.CanvasErrorRetry);
            Settle(() => exposure == 0.7);
            Assert.Equal(0.7, exposure);
            Assert.False(window.CanvasErrorRetry.IsEnabled);

            var settled = rendered;
            var idle = System.Diagnostics.Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => idle.ElapsedMilliseconds > 800);
            Assert.Equal(settled, rendered);
        });
    }

    private static string SaveAIPhoto(MainWindow window, string root, string name, string? look)
    {
        var path = Photo(root, name);
        var identity = OriginalIdentity.Read(path);
        new EditStore(window.Paths.EditsDirectory).SaveState(
            identity, new SavedEdit(identity, new Adjustments { AIDenoiseEnabled = true }.Capture(), look));
        return path;
    }

    private static void InstallSyntheticAIModel(MainWindow window)
    {
        var manifestBytes = Encoding.UTF8.GetBytes("{\"version\":1}");
        var manifestSha = Convert.ToHexString(SHA256.HashData(manifestBytes)).ToLowerInvariant();
        var descriptor = new AIModelPackageDescriptor(
            SchemaVersion: 1,
            Platform: "windows-x64",
            Url: "https://example.invalid/test.tar.gz",
            ArchiveName: "test.tar.gz",
            ArchiveSha256: new string('a', 64),
            ArchiveBytes: 64,
            ManifestSha256: manifestSha,
            UnpackedBytes: (ulong)manifestBytes.Length,
            Entries: [new AIModelArchiveEntry("manifest.json", AIModelArchiveEntryKind.File, (ulong)manifestBytes.Length, manifestSha)]);
        var installedDir = Path.Combine(window.Paths.DualDnModelDirectory, manifestSha);
        Directory.CreateDirectory(installedDir);
        File.WriteAllBytes(Path.Combine(installedDir, "manifest.json"), manifestBytes);
        var store = new AIModelPackageStore(window.Paths.DualDnModelDirectory, descriptor, allowLoopbackHttp: false);
        var manager = new AIModelPackageManager(
            store,
            isRuntimeSupported: () => true,
            isHardwareAvailable: () => true,
            overrideProvider: () => installedDir,
            dispatch: action =>
            {
                if (window.Dispatcher.HasShutdownStarted) return;
                if (window.Dispatcher.CheckAccess()) action();
                else window.Dispatcher.BeginInvoke(action);
            });
        window.SetAIModelManagerForTests(manager);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void LibraryPreviewReplacedByANewerEditIsNotShownAsAFailure() => WpfTestHost.Run(() =>
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-library-notice-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var paths = TestWindowState.CreateIsolatedPaths(root);
            var store = new EditStore(paths.EditsDirectory);
            var photo = Path.Combine(root, "photo.png");
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(Frame().Result.Image));
            using (var stream = File.Create(photo)) encoder.Save(stream);
            void Save(double exposure)
            {
                var settings = new Adjustments();
                settings.Set(Parameter.Exposure, exposure);
                store.Save(photo, settings.Capture(), null);
            }
            Action? duringRender = () => Save(1);
            var previews = new EditedPhotoPreviews(store, paths.EditedPhotoPreviewCacheDirectory, paths,
                (_, _, _, _) => new HookedSession(() => duringRender?.Invoke()), () => false);
            var entry = new LibraryEntry(photo, false);
            void Load()
            {
                var load = entry.LoadThumbnail(previews, _ => null, 2, "", refresh: true);
                WpfTestHost.PumpUntil(() => load.IsCompleted);
            }

            Save(.5);
            Load();
            Assert.Equal(Loc.Text("原始预览"), entry.PreviewNotice);

            duringRender = () => throw new InvalidDataException("Fixture: decode failed");
            Load();
            Assert.Equal(Loc.Text("预览未更新"), entry.PreviewNotice);

            duringRender = null;
            Load();
            Assert.Null(entry.PreviewNotice);
            entry.ReleaseThumbnail();
            _ = previews.DisposeAsync();
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch (IOException) { }
        }
    });

    private sealed class HookedSession(Action render) : EditedPhotoPreviews.IPreviewRenderSession
    {
        public void SetCancellation(CancellationToken token) { }
        public void PrepareAI(string path, Adjustments settings, AIPreparation progress) { }
        public BitmapSource RenderThumbnail(string path, Adjustments settings, string? look, int edge,
            bool interactive, bool statistics, bool clipping, bool viewportPreview)
        {
            render();
            return Frame().Result.Image;
        }
        public void Dispose() { }
    }

    private static void RunWindow(AIDenoiseJob? job, Action<MainWindow, string, List<string>> body) => WpfTestHost.Run(() =>
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-preview-notice-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), aiJob: job, width: 1200, height: 800);
        var notices = new List<string>();
        var visibility = DependencyPropertyDescriptor.FromProperty(UIElement.VisibilityProperty, typeof(UIElement));
        FrameworkElement[] parts = [window.CanvasErrorBanner, window.RetryButton, window.CanvasStatusRetry];
        void Record(object? sender, EventArgs _)
        {
            if (sender is FrameworkElement { Visibility: Visibility.Visible } part) notices.Add(part.Name);
        }
        try
        {
            window.ReadEmbeddedPreviewHook = _ => new EmbeddedPreview(null, 0, 0);
            window.Show();
            foreach (var part in parts) visibility.AddValueChanged(part, Record);
            body(window, root, notices);
        }
        finally
        {
            foreach (var part in parts) visibility.RemoveValueChanged(part, Record);
            window.ResetAITaskForTests();
            window.Close();
            try { Directory.Delete(root, recursive: true); } catch (IOException) { }
        }
    });

    private static string Photo(string root, string name)
    {
        var path = Path.Combine(root, name);
        File.WriteAllBytes(path, [1, 2, 3, 4]);
        return path;
    }

    private static PreviewFrame Frame()
    {
        var bitmap = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Pbgra32, null, new byte[16 * 16 * 4], 16 * 4);
        bitmap.Freeze();
        var image = new RenderedImage(bitmap, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 16, NativeHeight: 16);
        return new PreviewFrame(image, image);
    }
}
