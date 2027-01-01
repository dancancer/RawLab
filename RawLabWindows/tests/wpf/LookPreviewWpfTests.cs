using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
[Trait("Category", "WpfModel")]
[Trait("Suite", "editor-shell")]
public sealed class LookPreviewWpfTests
{
    private static void Pump(Dispatcher dispatcher, int ms = 40)
    {
        var frame = new DispatcherFrame();
        var timer = new DispatcherTimer(DispatcherPriority.Background, dispatcher) { Interval = TimeSpan.FromMilliseconds(ms) };
        timer.Tick += (_, _) => { timer.Stop(); frame.Continue = false; };
        timer.Start();
        Dispatcher.PushFrame(frame);
    }

    private static void PumpUntil(Dispatcher dispatcher, Func<bool> condition, int timeoutMs = 20_000)
    {
        var deadline = DateTime.UtcNow.AddMilliseconds(timeoutMs);
        while (!condition() && DateTime.UtcNow < deadline)
            Pump(dispatcher, 30);
    }

    private static BitmapSource CreateRichTestBitmap(int width = 640, int height = 420)
    {
        var pixels = new byte[width * height * 3];
        for (var y = 0; y < height; y++)
        {
            for (var x = 0; x < width; x++)
            {
                var p = (y * width + x) * 3;
                var fx = x / (double)(width - 1);
                var fy = y / (double)(height - 1);
                if (fy < 0.48)
                {
                    pixels[p] = (byte)Math.Clamp(45 + fx * 125 + fy * 65, 0, 255);
                    pixels[p + 1] = (byte)Math.Clamp(110 + fx * 55 + fy * 75, 0, 255);
                    pixels[p + 2] = (byte)Math.Clamp(190 + (1 - fy) * 55, 0, 255);
                }
                else
                {
                    var stripe = ((x / 36 + y / 36) % 2 == 0) ? 20 : -14;
                    pixels[p] = (byte)Math.Clamp(135 + fx * 75 + stripe, 0, 255);
                    pixels[p + 1] = (byte)Math.Clamp(95 + (1 - fy) * 70 + stripe, 0, 255);
                    pixels[p + 2] = (byte)Math.Clamp(62 + (1 - fx) * 45 + stripe, 0, 255);
                }
            }
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Rgb24, null, pixels, width * 3);
        bmp.Freeze();
        return bmp;
    }

    private static string WriteEncodedBitmap(string path, BitmapSource bmp, BitmapEncoder encoder)
    {
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        encoder.Save(fs);
        return path;
    }

    private static byte[] ToBgraBytes(BitmapSource source)
    {
        var converted = source.Format == PixelFormats.Bgra32
            ? source
            : new FormatConvertedBitmap(source, PixelFormats.Bgra32, null, 0);
        var stride = converted.PixelWidth * 4;
        var bytes = new byte[stride * converted.PixelHeight];
        converted.CopyPixels(bytes, stride, 0);
        return bytes;
    }

    private static BitmapSource DownscaleToExactSize(BitmapSource source, int targetWidth, int targetHeight)
    {
        if (source.PixelWidth == targetWidth && source.PixelHeight == targetHeight)
            return source;
        var dv = new DrawingVisual();
        RenderOptions.SetBitmapScalingMode(dv, BitmapScalingMode.HighQuality);
        using (var dc = dv.RenderOpen())
            dc.DrawImage(source, new Rect(0, 0, targetWidth, targetHeight));
        var rtb = new RenderTargetBitmap(targetWidth, targetHeight, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    private static (double Mae, double P95) CompareRgb(BitmapSource thumb, BitmapSource full)
    {
        var scaled = DownscaleToExactSize(full, thumb.PixelWidth, thumb.PixelHeight);
        var a = ToBgraBytes(thumb);
        var b = ToBgraBytes(scaled);
        Assert.Equal(a.Length, b.Length);

        var diffs = new int[(a.Length / 4) * 3];
        long sum = 0;
        var k = 0;
        for (var i = 0; i < a.Length; i += 4)
        {
            var db = Math.Abs(a[i] - b[i]);
            var dg = Math.Abs(a[i + 1] - b[i + 1]);
            var dr = Math.Abs(a[i + 2] - b[i + 2]);
            diffs[k++] = db;
            diffs[k++] = dg;
            diffs[k++] = dr;
            sum += db + dg + dr;
        }
        Array.Sort(diffs);
        var mae = sum / (double)diffs.Length;
        var p95 = diffs[(int)Math.Min(diffs.Length - 1, Math.Floor(diffs.Length * 0.95))];
        return (mae, p95);
    }

    private static string ResolveBundledLutPath()
    {
        var dir = Path.Combine(AppContext.BaseDirectory, "LUTs");
        var bundled = Directory.Exists(dir) ? Directory.GetFiles(dir, "*.cube").Order().FirstOrDefault() : null;
        if (!string.IsNullOrEmpty(bundled))
            return bundled;
        var fallback = Path.Combine(TestInputs.Repo(), "lutools", "tests", "fixtures", "golden-flog2-look.cube");
        Assert.True(File.Exists(fallback), $"Missing LUT fixture: {fallback}");
        return fallback;
    }

    private static string ResolveRawFixture()
    {
        var configured = Environment.GetEnvironmentVariable("RAWLAB_TEST_RAW");
        if (!string.IsNullOrWhiteSpace(configured) && File.Exists(configured))
            return Path.GetFullPath(configured);
        var bundled = Path.Combine(TestInputs.Repo(), "lutools", "tests", "fixtures", "bayer-demosaic.dng");
        Assert.True(File.Exists(bundled), $"Missing bundled RAW fixture: {bundled}");
        return bundled;
    }

    private static void SaveVisualPng(Visual element, int width, int height, string path)
    {
        var w = Math.Max(1, width);
        var h = Math.Max(1, height);
        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
            dc.DrawRectangle(new VisualBrush(element) { Stretch = Stretch.None }, null, new Rect(0, 0, w, h));
        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(rtb));
        using var fs = File.Create(path);
        encoder.Save(fs);
    }

    [StaFact]
    public void FilmPreview_MatchesSelectedLookDownscaledPixels_ForRawJpegTiffMaskedStrengthAndHdrSdr() => WpfTestHost.Run(() =>
    {
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-film-pixel-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var rawPath = ResolveRawFixture();
            var richBmp = CreateRichTestBitmap(640, 420);
            var jpegPath = WriteEncodedBitmap(Path.Combine(tempDir, "sample.jpg"), richBmp, new JpegBitmapEncoder { QualityLevel = 95 });
            var tiffPath = WriteEncodedBitmap(Path.Combine(tempDir, "sample.tif"), richBmp, new TiffBitmapEncoder());
            var lutPath = ResolveBundledLutPath();

            using var engine = new RenderEngine(gpuMode: 0);

            void AssertCase(string label, string photoPath, Adjustments baseSettings, bool isRaw, string? lut)
            {
                var thumbSettings = RenderEngine.PrepareInputSettings(
                    photoPath,
                    LookPreviewPlanner.BuildFilmPreviewSettings(baseSettings, isRaw, AnalogBridge.IsAvailable));
                var thumb = engine.Render(
                    photoPath,
                    thumbSettings,
                    lut,
                    LookPreviewPlanner.ThumbnailLongEdge,
                    interactive: true,
                    statistics: false,
                    clipping: false,
                    viewportPreview: true)!.Image;

                var selectedSettings = baseSettings.Clone();
                if (selectedSettings.MasterRecipeID != null)
                    selectedSettings.ClearMasterRecipe(isRaw);
                selectedSettings = RenderEngine.PrepareInputSettings(photoPath, selectedSettings);
                var selected = engine.Render(
                    photoPath,
                    selectedSettings,
                    lut,
                    edge: 1024,
                    interactive: false,
                    statistics: false,
                    clipping: false,
                    viewportPreview: true)!.Image;

                var (mae, p95) = CompareRgb(thumb, selected);
                Console.WriteLine($"[LOOK_PIXEL] {label}: size={thumb.PixelWidth}x{thumb.PixelHeight}, MAE={mae:0.00}, P95={p95:0.00}");
                Assert.True(mae < 3.5, $"{label}: MAE={mae:0.00} exceeded 3.5");
                Assert.True(p95 < 10.0, $"{label}: P95={p95:0.00} exceeded 10.0");
            }

            // 1. RAW 基础显影 + LUT
            var rawBase = new Adjustments();
            rawBase.Set(Parameter.Exposure, 0.25);
            AssertCase("RAW+LUT", rawPath, rawBase, isRaw: true, lutPath);

            // 2. RAW 带径向局部蒙版 + 旋转 + 60% 外观强度（并从大师配方切出）
            var masked = new Adjustments
            {
                Geometry = new GeometrySettings(QuarterTurns: 1),
                LocalMasks = new LocalMaskStackSettings([
                    new LocalMaskLayer(
                        id: "mask-radial",
                        name: "Center",
                        components: [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "r1",
                            radial: new LocalMaskRadialParams(new LocalMaskPoint(0.5, 0.5), RadiusX: 0.35, RadiusY: 0.35, Feather: 40.0))],
                        adjustments: new LocalMaskAdjustments(ExposureEv: 0.55))
                ])
            };
            masked.Set(Parameter.Exposure, -0.2);
            masked.Set(Parameter.Strength, 0.6);
            AssertCase("RAW+Mask+Strength60", rawPath, masked, isRaw: true, lutPath);

            // 3. JPEG 60% 强度 + LUT
            var jpegAdj = new Adjustments();
            jpegAdj.Set(Parameter.Exposure, 0.2);
            jpegAdj.Set(Parameter.Strength, 0.6);
            AssertCase("JPEG+LUT+Strength60", jpegPath, jpegAdj, isRaw: false, lutPath);

            // 4. TIFF + LUT
            AssertCase("TIFF+LUT", tiffPath, jpegAdj, isRaw: false, lutPath);

            // 5. HDR 照片转普通 SDR 编辑模式（样片缺失必须报错，不允许静默跳过）
            var hdrHeic = Path.Combine(TestInputs.Repo(), "lutools", "tests", "fixtures", "hdr", "chart-iso-gainmap.heic");
            Assert.True(File.Exists(hdrHeic), $"Missing HDR fixture: {hdrHeic}");
            var hdrSdr = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Sdr } };
            hdrSdr.Set(Parameter.Strength, 0.6);
            AssertCase("HDR-as-SDR+LUT", hdrHeic, hdrSdr, isRaw: false, lutPath);
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });

    [StaFact]
    public void FilmPreviewPanel_LayoutScrollContextMenuBadgeStaleRetentionAndScreenshotWork() => WpfTestHost.Run(() =>
    {
        Loc.Initialize("zh-Hans");
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-film-wpf-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var rawPath = ResolveRawFixture();
            var secondPhoto = WriteEncodedBitmap(Path.Combine(tempDir, "second.jpg"), CreateRichTestBitmap(480, 320), new JpegBitmapEncoder { QualityLevel = 90 });

            var window = TestWindowState.CreateIsolatedWindow(tempDir, width: 1280, height: 820);
            window.GpuMode.SelectedIndex = 1; // 虚拟机无显卡，用 CPU 确保稳定
            window.Show();
            try
            {
                // 注入一个带兼容角标的自定义导入外观，确保测试右键菜单与角标。
                var lutFixture = ResolveBundledLutPath();
                var customCopy = Path.Combine(tempDir, "UserCustomFilm.cube");
                File.Copy(lutFixture, customCopy, overwrite: true);
                var inspectorField = typeof(MainWindow).GetField("inspectorController", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!;
                var inspector = (InspectorToolController)inspectorField.GetValue(window)!;
                inspector.Films.Add(new FilmEntry("User Custom Film", customCopy, null, CompatibilityMode: 4));

                window.OpenFile(rawPath);
                PumpUntil(window.Dispatcher, () => window.CurrentFile == rawPath && window.CurrentResult != null && !window.SchedulerBusy);

                // 重建胶片列表（含刚才加入的自定义兼容外观），并打开胶片面板。
                typeof(MainWindow).GetMethod("BuildFilms", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!.Invoke(window, null);

                var openSw = Stopwatch.StartNew();
                window.SelectToolForTests(EditorAdjustmentTool.Film);
                window.RefreshControlsForTests();
                window.UpdateLayout();
                Pump(window.Dispatcher, 20);
                window.UpdateLayout();

                var initialVisible = window.VisibleFilmPreviewIdsForTests.ToArray();
                Assert.True(initialVisible.Length >= 3, $"Expected visible film tiles, got {initialVisible.Length}");

                // 记录出图前的卡片高度与 4:3 外框比例。
                var heightsBefore = initialVisible.ToDictionary(id => id, id => window.FilmButtons[id].ActualHeight);
                var firstBtn = window.FilmButtons[initialVisible[0]];
                var firstFrame = Assert.IsType<LookPreviewFrame>(Assert.IsType<StackPanel>(firstBtn.Content).Children[0]);
                var actualRatio = firstFrame.ActualWidth / firstFrame.ActualHeight;
                Console.WriteLine($"[LOOK_LAYOUT] frame={firstFrame.ActualWidth:0.0}x{firstFrame.ActualHeight:0.0}, ratio={actualRatio:0.000}");
                Assert.InRange(actualRatio, LookTileLayout.PreviewAspectRatio - 0.03, LookTileLayout.PreviewAspectRatio + 0.03);

                // 验证自定义外观右键菜单和兼容导入角标完整保留。
                var customBtn = window.FilmButtons[customCopy];
                Assert.NotNull(customBtn.ContextMenu);
                Assert.Contains(customBtn.ContextMenu!.Items.OfType<MenuItem>(), m => AutomationProperties.GetAutomationId(m) == "look.rename.open");
                var customGrid = Assert.IsType<Grid>(Assert.IsType<LookPreviewFrame>(Assert.IsType<StackPanel>(customBtn.Content).Children[0]).Child);
                Assert.Contains(customGrid.Children.OfType<Border>(), b => AutomationProperties.GetName(b) == Loc.Text("兼容导入"));

                // 等待当前可见胶片小图全部出图，并统计耗时。
                PumpUntil(window.Dispatcher, () =>
                    initialVisible.All(id =>
                        window.TryGetFilmPreviewImageForTests(id) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: not null }),
                    timeoutMs: 25_000);
                openSw.Stop();
                Console.WriteLine($"[LOOK_PERF] OpenPanelVisibleReady: count={initialVisible.Length}, elapsedMs={openSw.ElapsedMilliseconds}");

                // 验证出图后所有可见卡片高度纹丝不动。
                window.UpdateLayout();
                foreach (var (id, heightBefore) in heightsBefore)
                    Assert.Equal(heightBefore, window.FilmButtons[id].ActualHeight, precision: 2);

                // 若请求截图，把胶片面板与主窗口渲染为 PNG 供人工检视。
                var screenshotPath = Environment.GetEnvironmentVariable("RAWLAB_FILM_PREVIEW_SCREENSHOT");
                if (!string.IsNullOrWhiteSpace(screenshotPath))
                {
                    Pump(window.Dispatcher, 120);
                    window.UpdateLayout();
                    var root = (FrameworkElement)window.Content;
                    SaveVisualPng(root, (int)Math.Round(root.ActualWidth), (int)Math.Round(root.ActualHeight), screenshotPath);
                    var panelDir = Path.GetDirectoryName(screenshotPath)!;
                    var panelPath = Path.Combine(panelDir, Path.GetFileNameWithoutExtension(screenshotPath) + "-panel.png");
                    var adj = window.AdjustmentPanel;
                    SaveVisualPng(adj, (int)Math.Round(adj.ActualWidth), (int)Math.Round(adj.ActualHeight), panelPath);
                    Console.WriteLine($"[LOOK_SCREENSHOT] saved {screenshotPath} and {panelPath}");
                }

                // 滚动面板后可见项集合发生变化，新滚入项也能渲染出小图。
                Assert.True(window.ToolsScroller.ScrollableHeight > 0, "Expected FilmPanel to be scrollable.");
                window.ToolsScroller.ScrollToVerticalOffset(window.ToolsScroller.ScrollableHeight);
                window.UpdateLayout();
                Pump(window.Dispatcher, 60);
                var scrolledVisible = window.VisibleFilmPreviewIdsForTests.ToArray();
                Assert.NotEmpty(scrolledVisible);
                Assert.False(initialVisible.SequenceEqual(scrolledVisible, StringComparer.OrdinalIgnoreCase),
                    "Visible film items should change after scrolling.");

                PumpUntil(window.Dispatcher, () =>
                    scrolledVisible.All(id =>
                        window.TryGetFilmPreviewImageForTests(id) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: not null }),
                    timeoutMs: 25_000);

                // 同一照片改参数：旧图立即仍然可见（不闪回图标）。
                var beforeImage = window.TryGetFilmPreviewImageForTests(scrolledVisible[0])!.Source;
                window.Settings.Set(Parameter.Exposure, 0.55);
                window.MarkEditedForTests();
                window.RefreshControlsForTests();
                Assert.Same(beforeImage, window.TryGetFilmPreviewImageForTests(scrolledVisible[0])!.Source);

                // 换照片：立刻清掉上一张照片的小图。
                window.OpenFile(secondPhoto);
                var afterSwitchImg = window.TryGetFilmPreviewImageForTests(scrolledVisible[0])!;
                Assert.NotSame(beforeImage, afterSwitchImg.Source);
            }
            finally
            {
                window.Close();
            }
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });

    [StaFact]
    public void FilmPreviewPanel_SliderDragRefreshLatency_DoesNotSlowDownWhenPanelOpen() => WpfTestHost.Run(() =>
    {
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-film-perf-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var rawPath = ResolveRawFixture();
            var window = TestWindowState.CreateIsolatedWindow(tempDir, width: 1280, height: 820);
            window.GpuMode.SelectedIndex = 1;
            window.Show();
            try
            {
                window.OpenFile(rawPath);
                PumpUntil(window.Dispatcher, () => window.CurrentFile == rawPath && window.CurrentResult != null && !window.SchedulerBusy);

                double MeasureSliderDragAvgMs(string phaseLabel)
                {
                    var steps = new[] { 0.1, 0.25, 0.4, 0.55, 0.7, 0.5, 0.3, 0.0 };
                    var samples = new List<double>(steps.Length);
                    window.Interacting = true;
                    try
                    {
                        foreach (var ev in steps)
                        {
                            var beforeResult = window.CurrentResult;
                            var sw = Stopwatch.StartNew();
                            window.Settings.Set(Parameter.Exposure, ev);
                            window.MarkEditedForTests();
                            window.RefreshControlsForTests();
                            window.ScheduleForTests();
                            PumpUntil(window.Dispatcher, () => !window.SchedulerBusy && !ReferenceEquals(window.CurrentResult, beforeResult), timeoutMs: 10_000);
                            sw.Stop();
                            samples.Add(sw.Elapsed.TotalMilliseconds);
                        }
                    }
                    finally
                    {
                        window.Interacting = false;
                        window.RefreshControlsForTests();
                    }
                    var avg = samples.Average();
                    Console.WriteLine($"[LOOK_PERF] SliderDrag({phaseLabel}): avgMs={avg:0.0}, maxMs={samples.Max():0.0}");
                    return avg;
                }

                // 1. 胶片面板关闭
                window.SelectToolForTests(EditorAdjustmentTool.Exposure);
                window.RefreshControlsForTests();
                Pump(window.Dispatcher, 60);
                var closedAvg = MeasureSliderDragAvgMs("panel-closed");

                // 2. 胶片面板打开（且等可见小图先就绪，模拟真实拖动）
                window.SelectToolForTests(EditorAdjustmentTool.Film);
                window.RefreshControlsForTests();
                window.UpdateLayout();
                Pump(window.Dispatcher, 60);
                var visible = window.VisibleFilmPreviewIdsForTests.ToArray();
                PumpUntil(window.Dispatcher, () =>
                    visible.Length > 0 && visible.All(id =>
                        window.TryGetFilmPreviewImageForTests(id) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: not null }),
                    timeoutMs: 25_000);
                var openAvg = MeasureSliderDragAvgMs("panel-open");

                Console.WriteLine($"[LOOK_PERF] SliderDragDelta: closed={closedAvg:0.0}ms, open={openAvg:0.0}ms, diff={openAvg - closedAvg:+0.0;-0.0}ms");
                Assert.True(openAvg < closedAvg * 2.5 + 40.0,
                    $"Slider drag regressed with film panel open: closed={closedAvg:0.0}ms, open={openAvg:0.0}ms");
            }
            finally
            {
                window.Close();
            }
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });

    [StaFact]
    public void LiveLookPreviewSwitch_TogglesBothPanelsPersistsNoUndoOrDirtyAndCapturesScreenshots() => WpfTestHost.Run(() =>
    {
        Loc.Initialize("zh-Hans");
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-live-switch-wpf-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var rawPath = ResolveRawFixture();
            var secondPhoto = WriteEncodedBitmap(Path.Combine(tempDir, "second.jpg"), CreateRichTestBitmap(480, 320), new JpegBitmapEncoder { QualityLevel = 90 });

            var window = TestWindowState.CreateIsolatedWindow(tempDir, width: 1280, height: 820);
            window.GpuMode.SelectedIndex = 1;
            window.Show();
            try
            {
                // 没打开照片时也能切换开关并同步两处按钮。
                Assert.True(window.LiveLookPreviewsEnabledForTests);
                Assert.Equal(Loc.Text("实时预览"), AutomationProperties.GetName(window.FilmLivePreviewToggle));
                Assert.Equal(Loc.Text("实时预览"), AutomationProperties.GetName(window.RecipeLivePreviewToggle));
                Assert.Equal(Loc.Text("用当前照片显示每种外观的效果"), window.FilmLivePreviewToggle.ToolTip);
                Assert.Equal(Loc.Text("用当前照片显示每种外观的效果"), window.RecipeLivePreviewToggle.ToolTip);
                Assert.True(window.FilmLivePreviewToggle.IsChecked);
                Assert.True(window.RecipeLivePreviewToggle.IsChecked);

                window.SetLiveLookPreviewsEnabledForTests(false);
                Assert.False(window.FilmLivePreviewToggle.IsChecked);
                Assert.False(window.RecipeLivePreviewToggle.IsChecked);
                window.SetLiveLookPreviewsEnabledForTests(true);
                Assert.True(window.FilmLivePreviewToggle.IsChecked);
                Assert.True(window.RecipeLivePreviewToggle.IsChecked);

                window.OpenFile(rawPath);
                PumpUntil(window.Dispatcher, () => window.CurrentFile == rawPath && window.CurrentResult != null && !window.SchedulerBusy);

                window.SelectToolForTests(EditorAdjustmentTool.Film);
                window.RefreshControlsForTests();
                window.UpdateLayout();
                Pump(window.Dispatcher, 30);
                var visibleFilms = window.VisibleFilmPreviewIdsForTests.ToArray();
                Assert.NotEmpty(visibleFilms);
                PumpUntil(window.Dispatcher, () =>
                    visibleFilms.All(id => window.TryGetFilmPreviewImageForTests(id) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: not null }),
                    timeoutMs: 25_000);

                var shotDir = Environment.GetEnvironmentVariable("RAWLAB_SWITCH_SCREENSHOT_DIR");
                void CaptureIfRequested(string fileName)
                {
                    if (string.IsNullOrWhiteSpace(shotDir)) return;
                    Pump(window.Dispatcher, 100);
                    window.UpdateLayout();
                    var root = (FrameworkElement)window.Content;
                    SaveVisualPng(root, (int)Math.Round(root.ActualWidth), (int)Math.Round(root.ActualHeight), Path.Combine(shotDir, fileName));
                }

                CaptureIfRequested("windows-films-on.png");

                var heightBeforeOff = window.FilmButtons[visibleFilms[0]].ActualHeight;
                var scrollBeforeOff = window.ToolsScroller.VerticalOffset;
                var dirtyBefore = window.EditDirty;
                var revBefore = window.EditRevision;

                // 通过真实点击关闭胶片栏的开关：两处同步关闭，立刻退回占位，不跳动，不改脏状态，不产生撤销步。
                window.FilmLivePreviewToggle.IsChecked = false;
                window.FilmLivePreviewToggle.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));
                Pump(window.Dispatcher, 40);
                window.UpdateLayout();

                Assert.False(window.LiveLookPreviewsEnabledForTests);
                Assert.False(window.FilmLivePreviewToggle.IsChecked);
                Assert.False(window.RecipeLivePreviewToggle.IsChecked);
                Assert.Equal(dirtyBefore, window.EditDirty);
                Assert.Equal(revBefore, window.EditRevision);
                Assert.Equal(heightBeforeOff, window.FilmButtons[visibleFilms[0]].ActualHeight, precision: 2);
                Assert.Equal(scrollBeforeOff, window.ToolsScroller.VerticalOffset, precision: 2);
                Assert.All(visibleFilms, id =>
                    Assert.Equal(Stretch.Uniform, window.TryGetFilmPreviewImageForTests(id)!.Stretch));
                CaptureIfRequested("windows-films-off.png");

                // 切到大师配方面板：同样无实时小图。
                window.SelectToolForTests(EditorAdjustmentTool.MasterRecipe);
                window.RefreshControlsForTests();
                window.UpdateLayout();
                Pump(window.Dispatcher, 80);
                Assert.Equal(0, window.LookPreviewsForTests?.CachedCount ?? 0);
                Assert.Equal(Stretch.Uniform, window.TryGetMasterRecipePreviewImageForTests(MasterRecipe.All[0].Id)!.Stretch);
                CaptureIfRequested("windows-recipes-off.png");

                // 关闭状态下改参数、换照片、滚动均不触发任何小图计算。
                window.Settings.Set(Parameter.Exposure, 0.4);
                window.RefreshControlsForTests();
                window.ToolsScroller.ScrollToVerticalOffset(40);
                window.UpdateLayout();
                Pump(window.Dispatcher, 120);
                Assert.Equal(0, window.LookPreviewsForTests?.CachedCount ?? 0);

                // 切回原图并从大师配方栏重新打开开关：不滚动、不重开面板立刻出图。
                window.ToolsScroller.ScrollToHome();
                window.Settings.Set(Parameter.Exposure, 0.0);
                window.RefreshControlsForTests();
                PumpUntil(window.Dispatcher, () => !window.SchedulerBusy);

                window.RecipeLivePreviewToggle.IsChecked = true;
                window.RecipeLivePreviewToggle.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));
                Assert.True(window.LiveLookPreviewsEnabledForTests);
                Assert.True(window.FilmLivePreviewToggle.IsChecked);
                Assert.True(window.RecipeLivePreviewToggle.IsChecked);
                PumpUntil(window.Dispatcher, () =>
                    MasterRecipe.All.Take(6).All(r =>
                        window.TryGetMasterRecipePreviewImageForTests(r.Id) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: not null }),
                    timeoutMs: 25_000);
                CaptureIfRequested("windows-recipes-on.png");

                // 关闭并持久化后，用同一份 AppPaths 重建窗口应记住关闭状态。
                window.SetLiveLookPreviewsEnabledForTests(false, persist: true);
                var savedPaths = window.Paths;
                window.OpenFile(secondPhoto);
                Pump(window.Dispatcher, 80);
                Assert.Equal(0, window.LookPreviewsForTests?.CachedCount ?? 0);

                var reopened = new MainWindow(savedPaths, new UsageAnalytics(savedPaths.UsageSettingsPath, new UnavailableUsageAnalyticsTransport()));
                try
                {
                    Assert.False(reopened.LiveLookPreviewsEnabledForTests);
                    Assert.False(reopened.FilmLivePreviewToggle.IsChecked);
                    Assert.False(reopened.RecipeLivePreviewToggle.IsChecked);
                }
                finally
                {
                    reopened.Close();
                }
            }
            finally
            {
                window.Close();
            }
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });

    [StaFact]
    public void ReimportingOverwrittenExternalLut_InvalidatesCachedFilmPreview() => WpfTestHost.Run(() =>
    {
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-film-overwrite-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var rawPath = ResolveRawFixture();
            var customLut = Path.Combine(tempDir, "OverwriteTest.cube");
            // 写入第一版：标准 F-Log2 2x2x2 LUT（保持原色）。
            File.WriteAllText(customLut, """
                # Gamma: FLog2 to ETERNA
                # Gamut: FGamut to ITUR BT709
                TITLE "Identity"
                LUT_3D_SIZE 2
                DOMAIN_MIN 0.0 0.0 0.0
                DOMAIN_MAX 1.0 1.0 1.0
                0.0 0.0 0.0
                1.0 0.0 0.0
                0.0 1.0 0.0
                1.0 1.0 0.0
                0.0 0.0 1.0
                1.0 0.0 1.0
                0.0 1.0 1.0
                1.0 1.0 1.0
                """);

            var window = TestWindowState.CreateIsolatedWindow(tempDir, width: 1280, height: 820);
            window.GpuMode.SelectedIndex = 1;
            window.Show();
            try
            {
                window.OpenFile(rawPath);
                PumpUntil(window.Dispatcher, () => window.CurrentFile == rawPath && window.CurrentResult != null && !window.SchedulerBusy);

                var import1 = window.ImportLookFiles([customLut]);
                PumpUntil(window.Dispatcher, () => import1.IsCompleted);
                Assert.Empty(import1.Result);

                window.SelectToolForTests(EditorAdjustmentTool.Film);
                window.RefreshControlsForTests();
                window.UpdateLayout();
                window.ToolsScroller.ScrollToBottom();
                window.UpdateLayout();
                Pump(window.Dispatcher, 40);

                PumpUntil(window.Dispatcher, () =>
                    window.TryGetFilmPreviewImageForTests(customLut) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: BitmapSource },
                    timeoutMs: 25_000);
                var firstBitmap = Assert.IsAssignableFrom<BitmapSource>(window.TryGetFilmPreviewImageForTests(customLut)!.Source);
                var firstBytes = ToBgraBytes(firstBitmap);

                // 原地覆盖同一路径 LUT 为全暗色，并重新导入。
                File.WriteAllText(customLut, """
                    # Gamma: FLog2 to ETERNA
                    # Gamut: FGamut to ITUR BT709
                    TITLE "Darkened"
                    LUT_3D_SIZE 2
                    DOMAIN_MIN 0.0 0.0 0.0
                    DOMAIN_MAX 1.0 1.0 1.0
                    0.0 0.0 0.0
                    0.15 0.0 0.0
                    0.0 0.15 0.0
                    0.15 0.15 0.0
                    0.0 0.0 0.15
                    0.15 0.0 0.15
                    0.0 0.15 0.15
                    0.15 0.15 0.15
                    """);

                var import2 = window.ImportLookFiles([customLut]);
                PumpUntil(window.Dispatcher, () => import2.IsCompleted);
                Assert.Empty(import2.Result);
                window.UpdateLayout();

                PumpUntil(window.Dispatcher, () =>
                    window.TryGetFilmPreviewImageForTests(customLut) is { Visibility: Visibility.Visible, Stretch: Stretch.UniformToFill, Source: BitmapSource next } &&
                    !ReferenceEquals(next, firstBitmap),
                    timeoutMs: 25_000);
                var secondBitmap = Assert.IsAssignableFrom<BitmapSource>(window.TryGetFilmPreviewImageForTests(customLut)!.Source);
                var secondBytes = ToBgraBytes(secondBitmap);
                Assert.NotSame(firstBitmap, secondBitmap);
                Assert.False(firstBytes.SequenceEqual(secondBytes), "Overwritten LUT re-import must refresh cached film preview pixels.");
            }
            finally
            {
                window.Close();
            }
        }
        finally
        {
            try { Directory.Delete(tempDir, recursive: true); } catch { }
        }
    });
}
