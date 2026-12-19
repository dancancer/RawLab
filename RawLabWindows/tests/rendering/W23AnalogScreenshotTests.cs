using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class W23AnalogScreenshotTests
{
    private static void PumpUi(int rounds = 4)
    {
        for (var i = 0; i < rounds; i++)
        {
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() => frame.Continue = false));
            Dispatcher.PushFrame(frame);
            Thread.Sleep(25);
        }
    }

    private static BitmapSource RenderVisualToBitmap(FrameworkElement element, int width = 0, int height = 0)
    {
        PumpUi();
        FrameworkElement target = element is Window win && win.Content is FrameworkElement content ? content : element;
        var w = width > 0 ? width : (int)Math.Ceiling(Math.Max(1, target.ActualWidth > 0 ? target.ActualWidth : element.ActualWidth));
        var h = height > 0 ? height : (int)Math.Ceiling(Math.Max(1, target.ActualHeight > 0 ? target.ActualHeight : element.ActualHeight));
        if (w <= 0) w = 1000;
        if (h <= 0) h = 720;
        element.UpdateLayout();
        target.UpdateLayout();
        PumpUi();

        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            var bg = target.TryFindResource("WindowSurface") as Brush
                ?? new SolidColorBrush(Color.FromRgb(0x18, 0x1A, 0x1E));
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(target), null, new Rect(0, 0, w, h));
        }

        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    private static void SavePng(BitmapSource bmp, string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        Assert.True(new FileInfo(path).Length > 4096, $"PNG too small: {path}");
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "about")]
    public void CaptureNoticesAndAnalogDarkroomWhenRequested()
    {
        var outDir = Environment.GetEnvironmentVariable("RAWLAB_W23_SCREENSHOT_DIR");
        if (string.IsNullOrWhiteSpace(outDir))
            return;

        WpfTestHost.Run(() =>
        {
            var prevLang = Loc.Preference;
            var root = Path.Combine(Path.GetTempPath(), "rawlab-w23-shots-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                Loc.SetPreference("en", null);
                var notices = AboutWindow.BuildNoticesWindow();
                notices.Show();
                PumpUi(6);
                SavePng(RenderVisualToBitmap(notices), Path.Combine(outDir, "windows-notices.png"));
                notices.Close();

                if (AnalogBridge.IsAvailable)
                {
                    var panel = new AnalogDarkroomPanel { Width = 340 };
                    var scanFilm = new FilmEmulsionSettings(
                        Enabled: true,
                        Stock: "CineStill 800T",
                        OutputMode: "negative_scan",
                        NegativeScan: AnalogNegativeScanPreset.ById("cyan_050_auto_wb_on")!.Settings);
                    panel.Refresh(
                        OpticalDiffusionSettings.Default.ToJsonElement().GetRawText(),
                        scanFilm.ToJsonElement().GetRawText(),
                        35.0,
                        null);

                    var hostWin = new Window
                    {
                        Title = "RawLab · Analog Darkroom",
                        Width = 380,
                        Height = 760,
                        Content = new System.Windows.Controls.ScrollViewer { Content = panel }
                    };
                    hostWin.SetResourceReference(FrameworkElement.StyleProperty, typeof(Window));
                    hostWin.Show();
                    PumpUi(6);
                    SavePng(RenderVisualToBitmap(hostWin), Path.Combine(outDir, "windows-analog-presets.png"));
                    hostWin.Close();
                }
            }
            finally
            {
                Loc.SetPreference(prevLang, null);
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }
}
