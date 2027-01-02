using System.Diagnostics;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "WpfModel")]
[Trait("Suite", "editor-shell")]
public sealed class HistogramViewWpfTests
{
    private static uint[] MakeCanonicalBins()
    {
        var bins = new uint[768];
        for (var i = 0; i < 256; i++)
        {
            bins[i] = (uint)(Math.Max(0, 900 - 12 * Math.Abs(i - 70)) + (i % 3 == 0 ? 60 : 0));
            bins[256 + i] = (uint)(Math.Max(0, 800 - 9 * Math.Abs(i - 110)) + (i % 4 == 1 ? 45 : 0));
            bins[512 + i] = (uint)(Math.Max(0, 700 - 7 * Math.Abs(i - 160)) + (i % 5 == 2 ? 80 : 0));
        }
        bins[0] = 40000; bins[256] = 25000; bins[512] = 12000;
        bins[1] = 300;
        bins[512 + 254] = 2500;
        bins[255] = 5000; bins[256 + 255] = 9000; bins[512 + 255] = 20000;
        return bins;
    }

    private static (byte R, byte G, byte B) BlendOverBackdrop(int r, int g, int b, int bg = 22)
    {
        byte Mix(int fg) => (byte)Math.Clamp((int)Math.Round(fg * 0.94 + bg * 0.06), 0, 255);
        return (Mix(r), Mix(g), Mix(b));
    }

    private static byte[] RenderToBgra(FrameworkElement element, double dipW, double dipH, double dpi = 192.0)
    {
        element.Measure(new Size(dipW, dipH));
        element.Arrange(new Rect(0, 0, dipW, dipH));
        element.UpdateLayout();
        var pxW = (int)Math.Round(dipW * dpi / 96.0);
        var pxH = (int)Math.Round(dipH * dpi / 96.0);
        var rtb = new RenderTargetBitmap(pxW, pxH, dpi, dpi, PixelFormats.Pbgra32);
        rtb.Render(element);
        var pixels = new byte[pxW * pxH * 4];
        rtb.CopyPixels(pixels, pxW * 4, 0);
        return pixels;
    }

    private static (byte R, byte G, byte B) ReadPixel(byte[] bgra, int width, int x, int y)
    {
        var off = (y * width + x) * 4;
        return (bgra[off + 2], bgra[off + 1], bgra[off]);
    }

    private static void AssertPixelNear(byte[] bgra, int width, int x, int y, (byte R, byte G, byte B) expected, string label, int tol = 4)
    {
        var actual = ReadPixel(bgra, width, x, y);
        Assert.True(
            Math.Abs(actual.R - expected.R) <= tol &&
            Math.Abs(actual.G - expected.G) <= tol &&
            Math.Abs(actual.B - expected.B) <= tol,
            $"{label} at ({x},{y}): got ({actual.R},{actual.G},{actual.B}), expected ({expected.R},{expected.G},{expected.B}) tol={tol}");
    }

    [Fact]
    public void CanonicalCurvesCrossingsEdgeCasesAndCacheBehavior()
    {
        var bins = MakeCanonicalBins();
        long sumR = 0, sumG = 0, sumB = 0;
        for (var i = 0; i < 256; i++)
        {
            sumR += bins[i];
            sumG += bins[256 + i];
            sumB += bins[512 + i];
        }
        Assert.Equal(117588L, sumR);
        Assert.Equal(107992L, sumG);
        Assert.Equal(108433L, sumB);

        var curves = SolidHistogramCurves.Compute(bins);
        Assert.False(curves.IsEmpty);
        Assert.InRange(curves.Peak, 909.333333 - 1e-5, 909.333333 + 1e-5);

        (int Bin, double R, double G, double B)[] expected =
        [
            (0, 1.000000, 1.000000, 1.000000),
            (1, 0.317223, 0.047583, 0.000000),
            (2, 0.108561, 0.000000, 0.056395),
            (3, 0.124069, 0.005287, 0.028198),
            (40, 0.592150, 0.190334, 0.009399),
            (70, 0.961538, 0.475835, 0.083418),
            (90, 0.719039, 0.666169, 0.231455),
            (110, 0.465261, 0.848043, 0.379493),
            (128, 0.236860, 0.685202, 0.522126),
            (160, 0.021148, 0.380668, 0.743007),
            (200, 0.021148, 0.011514, 0.453512),
            (252, 0.021148, 0.015861, 0.088235),
            (253, 0.014099, 0.031722, 0.073901),
            (254, 0.000000, 0.000000, 1.000000),
            (255, 1.000000, 1.000000, 1.000000),
        ];
        foreach (var e in expected)
        {
            Assert.InRange(curves.Red[e.Bin], e.R - 1e-5, e.R + 1e-5);
            Assert.InRange(curves.Green[e.Bin], e.G - 1e-5, e.G + 1e-5);
            Assert.InRange(curves.Blue[e.Bin], e.B - 1e-5, e.B + 1e-5);
        }

        // 红绿在第 92、93 级之间交叉：位置 92.307692，高度 0.689757。
        var rgPts = curves.PairMinPoints(curves.Red, curves.Green);
        var crossing = rgPts.FirstOrDefault(p => p.X * 255.0 > 92.01 && p.X * 255.0 < 92.99);
        Assert.NotEqual(default, crossing);
        Assert.InRange(crossing.X * 255.0, 92.307692 - 1e-5, 92.307692 + 1e-5);
        Assert.InRange(crossing.Height, 0.689757 - 1e-5, 0.689757 + 1e-5);

        // 全黑照片：三个通道仅第 0 级 = 1000。
        var black = new uint[768];
        black[0] = 1000; black[256] = 1000; black[512] = 1000;
        var blackCurves = SolidHistogramCurves.Compute(black);
        Assert.InRange(blackCurves.Peak, 1000.0 - 1e-5, 1000.0 + 1e-5);
        for (var c = 0; c < 3; c++)
        {
            Assert.InRange(blackCurves.Channel(c)[0], 0.961538 - 1e-5, 0.961538 + 1e-5);
            for (var b = 1; b < 256; b++) Assert.Equal(0.0, blackCurves.Channel(c)[b]);
        }

        // 边上补齐：仅红[2]=90、红[253]=90 -> 定高度 60。
        var edge = new uint[768];
        edge[2] = 90; edge[253] = 90;
        var edgeCurves = SolidHistogramCurves.Compute(edge);
        Assert.InRange(edgeCurves.Peak, 60.0 - 1e-5, 60.0 + 1e-5);
        Assert.InRange(edgeCurves.Red[2], 0.961538 - 1e-5, 0.961538 + 1e-5);
        Assert.InRange(edgeCurves.Red[3], 0.480769 - 1e-5, 0.480769 + 1e-5);
        Assert.InRange(edgeCurves.Red[4], 0.160256 - 1e-5, 0.160256 + 1e-5);
        Assert.Equal(0.0, edgeCurves.Red[5]);
        Assert.Equal(0.0, edgeCurves.Red[250]);
        Assert.InRange(edgeCurves.Red[251], 0.160256 - 1e-5, 0.160256 + 1e-5);
        Assert.InRange(edgeCurves.Red[252], 0.480769 - 1e-5, 0.480769 + 1e-5);
        Assert.InRange(edgeCurves.Red[253], 0.961538 - 1e-5, 0.961538 + 1e-5);

        // 全是 0：不画。
        Assert.True(SolidHistogramCurves.Compute(new uint[768]).IsEmpty);

        // 非数字、负数、无穷大按 0 处理。
        var bad = new double[768];
        bad[10] = double.NaN;
        bad[20] = -500;
        bad[30] = double.PositiveInfinity;
        bad[40] = double.NegativeInfinity;
        bad[100] = 90;
        var clean = SolidHistogramCurves.Compute(bad);
        Assert.False(clean.IsEmpty);
        Assert.Equal(0.0, clean.Red[10]);
        Assert.Equal(0.0, clean.Red[20]);
        Assert.Equal(0.0, clean.Red[30]);
        Assert.Equal(0.0, clean.Red[40]);
        Assert.True(clean.Red[100] > 0.9);

        // 缓存校验：同一组 Bins 与相同尺寸重复渲染（例如亮度指示线移动）不重算曲线也不重建几何，且所有几何均已冻结。
        var cache = new HistogramRenderCache();
        var g1 = cache.GetGeometries(bins, 310, 68);
        Assert.NotNull(g1);
        Assert.True(g1!.Red.IsFrozen && g1.Green.IsFrozen && g1.Blue.IsFrozen &&
                    g1.RedGreen.IsFrozen && g1.RedBlue.IsFrozen && g1.GreenBlue.IsFrozen &&
                    g1.All.IsFrozen && g1.Outline.IsFrozen);
        Assert.Equal(1, cache.CurveComputeCount);
        Assert.Equal(1, cache.GeometryBuildCount);

        var g2 = cache.GetGeometries(bins, 310, 68);
        Assert.Same(g1, g2);
        Assert.Equal(1, cache.CurveComputeCount);
        Assert.Equal(1, cache.GeometryBuildCount);

        // 尺寸变化仅重建几何，不重算曲线。
        var g3 = cache.GetGeometries(bins, 280, 68);
        Assert.NotSame(g1, g3);
        Assert.Equal(1, cache.CurveComputeCount);
        Assert.Equal(2, cache.GeometryBuildCount);
    }

    [StaFact]
    public void SolidHistogramPixelsHighContrastOutlineCursorAndHdr()
    {
        var bins = MakeCanonicalBins();
        var view = new HistogramView { Bins = bins };
        var host = new Border
        {
            Width = 310,
            Height = 68,
            Background = new SolidColorBrush(Color.FromRgb(22, 22, 22)),
            Child = view,
        };
        host.Resources["HistogramOutline"] = Brushes.Transparent;

        var pixels = RenderToBgra(host, 310, 68, dpi: 192.0);
        const int w = 620;

        // 单色、两色、三色、空白像素校验。
        var x70 = (int)Math.Round(70.0 / 255.0 * w);
        AssertPixelNear(pixels, w, x70, 30, BlendOverBackdrop(204, 78, 70), "single red");
        AssertPixelNear(pixels, w, x70, 100, BlendOverBackdrop(206, 182, 84), "red+green");
        AssertPixelNear(pixels, w, x70, 130, BlendOverBackdrop(158, 158, 162), "all three");

        var x110 = (int)Math.Round(110.0 / 255.0 * w);
        AssertPixelNear(pixels, w, x110, 40, BlendOverBackdrop(84, 166, 92), "single green");

        var x160 = (int)Math.Round(160.0 / 255.0 * w);
        AssertPixelNear(pixels, w, x160, 60, BlendOverBackdrop(70, 122, 204), "single blue");
        AssertPixelNear(pixels, w, x160, 105, BlendOverBackdrop(84, 174, 186), "green+blue");

        var x220 = (int)Math.Round(220.0 / 255.0 * w);
        AssertPixelNear(pixels, w, x220, 15, (22, 22, 22), "empty background", tol: 1);

        // 亮度指示线盖在直方图上方，白色线条清晰可见。
        view.SetLuminanceCursor(0.5);
        var cursorPixels = RenderToBgra(host, 310, 68, dpi: 192.0);
        var midPx = ReadPixel(cursorPixels, w, 310, 68);
        Assert.True(midPx.R > 220 && midPx.G > 220 && midPx.B > 220, $"expected white cursor, got {midPx}");
        view.SetLuminanceCursor(null);

        // 高对比度轮廓线：设为纯白时沿三条曲线最高处绘制（bin 70 最高约 0.9615 -> y ≈ 5 px）。
        host.Resources["HistogramOutline"] = Brushes.White;
        var hcPixels = RenderToBgra(host, 310, 68, dpi: 192.0);
        var foundWhiteOutline = false;
        for (var y = 2; y <= 10; y++)
        {
            var p = ReadPixel(hcPixels, w, x70, y);
            if (p.R > 235 && p.G > 235 && p.B > 235)
            {
                foundWhiteOutline = true;
                break;
            }
        }
        Assert.True(foundWhiteOutline, "expected high-contrast white outline along upper envelope at bin 70");
        host.Resources["HistogramOutline"] = Brushes.Transparent;

        // 全 0 统计不绘制任何曲线。
        view.Bins = new uint[768];
        view.InvalidateVisual();
        var zeroPixels = RenderToBgra(host, 310, 68, dpi: 192.0);
        AssertPixelNear(zeroPixels, w, x70, 100, (22, 22, 22), "all zero empty", tol: 1);

        // HDR 亮度直方图保持单色浅灰实心不动。
        var hdr = new uint[256];
        for (var i = 0; i < 256; i++) hdr[i] = 100;
        view.SetHdrStatistics(hdr, 2.0f);
        var hdrPixels = RenderToBgra(host, 310, 68, dpi: 192.0);
        var hdrPx = ReadPixel(hdrPixels, w, 100, 68);
        Assert.True(hdrPx.R > 190 && Math.Abs(hdrPx.R - hdrPx.G) <= 2 && Math.Abs(hdrPx.G - hdrPx.B) <= 2,
            $"expected monochrome light gray HDR bar, got {hdrPx}");
        view.SetHdrStatistics(null, 1.0f);

        // 性能记录：100 次 2x RenderTargetBitmap 绘制平均耗时。
        view.Bins = bins;
        view.InvalidateVisual();
        var sw = Stopwatch.StartNew();
        const int iters = 100;
        for (var i = 0; i < iters; i++)
        {
            var rtb = new RenderTargetBitmap(620, 136, 192, 192, PixelFormats.Pbgra32);
            rtb.Render(host);
        }
        sw.Stop();
        var avgMs = sw.Elapsed.TotalMilliseconds / iters;
        Console.WriteLine($"[windows-histogram-bench] 620x136 @2x avg={avgMs:F3} ms/frame over {iters} iters");
        Assert.True(avgMs < 25.0, $"HistogramView render too slow: {avgMs:F3} ms/frame");
    }

    [StaFact]
    public void OptionalDumpBinsAndInspectorIfRequested()
    {
        var binsPath = Environment.GetEnvironmentVariable("RAWLAB_HISTOGRAM_BINS_JSON");
        var outDir = Environment.GetEnvironmentVariable("RAWLAB_DUMP_HISTOGRAM_DIR");
        if (string.IsNullOrWhiteSpace(binsPath) || string.IsNullOrWhiteSpace(outDir))
            return;

        Directory.CreateDirectory(outDir);
        using var doc = JsonDocument.Parse(File.ReadAllText(binsPath));

        var view = new HistogramView();
        var host = new Border
        {
            Width = 310,
            Height = 68,
            Background = new SolidColorBrush(Color.FromRgb(23, 23, 23)),
            Child = view,
        };
        host.Resources["HistogramOutline"] = Brushes.Transparent;

        foreach (var prop in doc.RootElement.EnumerateObject())
        {
            var bins = new uint[768];
            var chIdx = 0;
            foreach (var chArr in prop.Value.EnumerateArray())
            {
                var bIdx = 0;
                foreach (var val in chArr.EnumerateArray())
                    bins[chIdx * 256 + bIdx++] = (uint)Math.Max(0, val.GetInt64());
                chIdx++;
            }
            view.Bins = bins;
            view.InvalidateVisual();
            host.Measure(new Size(310, 68));
            host.Arrange(new Rect(0, 0, 310, 68));
            host.UpdateLayout();

            var rtb = new RenderTargetBitmap(620, 136, 192, 192, PixelFormats.Pbgra32);
            rtb.Render(host);
            var enc = new PngBitmapEncoder();
            enc.Frames.Add(BitmapFrame.Create(rtb));
            using var fs = File.Create(Path.Combine(outDir, prop.Name + ".png"));
            enc.Save(fs);
        }

        // 若指定样张路径，则打开真实 MainWindow 截取带实心直方图的调整栏实景图。
        var photoPath = Environment.GetEnvironmentVariable("RAWLAB_DUMP_INSPECTOR_PHOTO");
        if (!string.IsNullOrWhiteSpace(photoPath) && File.Exists(photoPath))
        {
            WpfTestHost.Run(() =>
            {
                Loc.Initialize("zh-Hans");
                var tempRoot = Path.Combine(Path.GetTempPath(), "rawlab-win-hist-shot-" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(tempRoot);
                var win = TestWindowState.CreateIsolatedWindow(tempRoot, width: 1440, height: 900);
                // 无头测试机屏幕可能较矮，保底高度确保内联直方图区正常展开（ShowsInlineHistogram 需要 >=640 DIP）。
                win.MinHeight = 820;
                win.GpuMode.SelectedIndex = 1; // CPU 模式保证无显卡环境稳定出图
                win.Show();
                try
                {
                    win.OpenFile(photoPath);
                    var deadline = DateTime.UtcNow.AddSeconds(25);
                    while (DateTime.UtcNow < deadline && (win.Histogram.Bins == null || win.SchedulerBusy))
                    {
                        var frame = new DispatcherFrame();
                        var timer = new DispatcherTimer(DispatcherPriority.Background, win.Dispatcher) { Interval = TimeSpan.FromMilliseconds(50) };
                        timer.Tick += (_, _) => { timer.Stop(); frame.Continue = false; };
                        timer.Start();
                        Dispatcher.PushFrame(frame);
                    }
                    if (win.FindName("HistogramPanel") is FrameworkElement hp && hp.Visibility != Visibility.Visible &&
                        win.FindName("HistogramInlineButton") is Button histBtn)
                    {
                        histBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    }
                    win.UpdateLayout();
                    {
                        var frame = new DispatcherFrame();
                        var timer = new DispatcherTimer(DispatcherPriority.Background, win.Dispatcher) { Interval = TimeSpan.FromMilliseconds(250) };
                        timer.Tick += (_, _) => { timer.Stop(); frame.Continue = false; };
                        timer.Start();
                        Dispatcher.PushFrame(frame);
                    }
                    Assert.Equal(Visibility.Visible, ((FrameworkElement)win.FindName("HistogramSurface")).Visibility);
                    Assert.Equal(Visibility.Visible, ((FrameworkElement)win.FindName("HistogramPanel")).Visibility);

                    // WPF 渲染子元素时会带入父容器偏移导致裁剪为空白，需先渲染整窗内容再裁剪调整栏区域。
                    var root = (FrameworkElement)win.Content;
                    var rw = Math.Max(1, (int)Math.Round(root.ActualWidth));
                    var rh = Math.Max(1, (int)Math.Round(root.ActualHeight));
                    var fullRtb = new RenderTargetBitmap(rw, rh, 96, 96, PixelFormats.Pbgra32);
                    fullRtb.Render(root);
                    BitmapSource outputBmp = fullRtb;
                    if (win.FindName("AdjustmentPanel") is FrameworkElement panel && panel.ActualWidth > 1 && panel.ActualHeight > 1)
                    {
                        var bounds = panel.TransformToAncestor(root).TransformBounds(new Rect(0, 0, panel.ActualWidth, panel.ActualHeight));
                        var cx = Math.Clamp((int)Math.Floor(bounds.X), 0, rw - 1);
                        var cy = Math.Clamp((int)Math.Floor(bounds.Y), 0, rh - 1);
                        var cw = Math.Clamp((int)Math.Ceiling(bounds.Width), 1, rw - cx);
                        var ch = Math.Clamp((int)Math.Ceiling(bounds.Height), 1, rh - cy);
                        outputBmp = new CroppedBitmap(fullRtb, new Int32Rect(cx, cy, cw, ch));
                    }
                    var enc = new PngBitmapEncoder();
                    enc.Frames.Add(BitmapFrame.Create(outputBmp));
                    using var fs = File.Create(Path.Combine(outDir, "windows-inspector.png"));
                    enc.Save(fs);
                }
                finally
                {
                    win.Close();
                    try { Directory.Delete(tempRoot, recursive: true); } catch { }
                }
            });
        }
    }
}
