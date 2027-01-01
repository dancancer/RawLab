using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class AutoAdjustWpfTests
{
    private static void PumpUntil(Func<bool> condition, TimeSpan timeout, string label = "condition")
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
        Assert.True(condition(), "Timed out waiting for: " + label);
    }

    private static void WaitReady(MainWindow window)
    {
        PumpUntil(() => !window.AutoAdjusting && !window.SchedulerBusy && window.CurrentResult != null && window.ExactReady && !window.HasPendingBackgroundSave,
            TimeSpan.FromSeconds(45), "window ready");
    }

    private static void CloseQuietly(MainWindow? window)
    {
        if (window == null) return;
        try
        {
            if (!window.CloseFinished)
            {
                window.UpdateQuitApproved = true;
                window.Close();
                PumpUntil(() => window.CloseFinished || !window.IsLoaded, TimeSpan.FromSeconds(15), "window close");
            }
        }
        catch { }
    }

    private static string WriteDarkGreenJpeg(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        const int w = 240, h = 180, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var fx = (double)x / (w - 1);
                var baseVal = 0.03 + 0.22 * fx;
                var idx = y * stride + x * 4;
                pixels[idx + 0] = (byte)Math.Clamp((int)Math.Round(baseVal * 0.90 * 255.0), 0, 255); // B
                pixels[idx + 1] = (byte)Math.Clamp((int)Math.Round(baseVal * 1.12 * 255.0), 0, 255); // G
                pixels[idx + 2] = (byte)Math.Clamp((int)Math.Round(baseVal * 0.90 * 255.0), 0, 255); // R
                pixels[idx + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var enc = new JpegBitmapEncoder { QualityLevel = 95 };
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    private static string WriteFineTexturedJpeg(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        const int w = 1200, h = 900, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            var fy = (double)y / (h - 1);
            for (var x = 0; x < w; x++)
            {
                var fx = (double)x / (w - 1);
                var stripe = (x % 3) == 0 ? 1.0 : 0.0;
                var checker = (((x / 2) + (y / 2)) & 1) == 0 ? 1.0 : 0.0;
                var fineDot = (x % 5) == 1 && (y % 5) == 2 ? 1.0 : 0.0;
                var baseVal = 0.05 + 0.16 * fx + 0.10 * fy;
                var r = Math.Clamp(baseVal * (0.72 + 0.65 * stripe) + 0.55 * fineDot, 0.0, 1.0);
                var g = Math.Clamp(baseVal * (0.88 + 0.55 * checker) + 0.12 * stripe, 0.0, 1.0);
                var b = Math.Clamp(baseVal * (0.66 + 0.70 * (1.0 - checker)) + 0.35 * fineDot, 0.0, 1.0);
                var idx = y * stride + x * 4;
                pixels[idx + 0] = (byte)Math.Round(b * 255.0);
                pixels[idx + 1] = (byte)Math.Round(g * 255.0);
                pixels[idx + 2] = (byte)Math.Round(r * 255.0);
                pixels[idx + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var enc = new JpegBitmapEncoder { QualityLevel = 92 };
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    private static JsonElement RunCliAutoAdjust(string photoPath)
    {
        var cli = TestInputs.Cli();
        var psi = new ProcessStartInfo(cli)
        {
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = System.Text.Encoding.UTF8,
            StandardErrorEncoding = System.Text.Encoding.UTF8,
            UseShellExecute = false,
            CreateNoWindow = true,
        };
        psi.ArgumentList.Add("--auto-adjust");
        psi.ArgumentList.Add(photoPath);
        using var proc = Process.Start(psi) ?? throw new InvalidOperationException("Failed to start sony2fuji CLI");
        var stdout = proc.StandardOutput.ReadToEnd();
        var stderr = proc.StandardError.ReadToEnd();
        Assert.True(proc.WaitForExit(30000), "CLI --auto-adjust timed out");
        Assert.True(proc.ExitCode == 0, $"CLI --auto-adjust failed (exit={proc.ExitCode}): {stderr}");
        using var doc = JsonDocument.Parse(stdout);
        return doc.RootElement.Clone();
    }

    private static void AssertMatchesCliAutoAdjust(Adjustments settings, JsonElement cliRoot, bool isRaw)
    {
        var edits = cliRoot.GetProperty("edits");
        var expectedExposure = edits.TryGetProperty("exposure", out var expObj) && expObj.TryGetProperty("ev", out var evEl)
            ? evEl.GetDouble() : 0.0;
        var expectedContrast = edits.TryGetProperty("tone", out var toneObj) && toneObj.TryGetProperty("contrast", out var cEl)
            ? cEl.GetDouble() : 1.0;
        var expectedHighlights = edits.TryGetProperty("tone", out toneObj) && toneObj.TryGetProperty("highlights", out var hEl)
            ? hEl.GetDouble() : 0.0;
        var expectedShadows = edits.TryGetProperty("tone", out toneObj) && toneObj.TryGetProperty("shadows", out var sEl)
            ? sEl.GetDouble() : 0.0;
        var expectedBlack = edits.TryGetProperty("tone", out toneObj) && toneObj.TryGetProperty("black_point", out var bEl)
            ? Math.Round(bEl.GetDouble() * 100.0, MidpointRounding.AwayFromZero) : 0.0;
        var expectedWhite = edits.TryGetProperty("tone", out toneObj) && toneObj.TryGetProperty("white_point", out var wEl)
            ? Math.Round(wEl.GetDouble() * 100.0, MidpointRounding.AwayFromZero) : 0.0;
        var expectedVibrance = edits.TryGetProperty("color", out var colObj) && colObj.TryGetProperty("vibrance", out var vEl)
            ? Math.Round(vEl.GetDouble() * 100.0, MidpointRounding.AwayFromZero) : 0.0;

        Assert.Equal(expectedExposure, settings[Parameter.Exposure], 6);
        Assert.Equal(expectedContrast, settings[Parameter.Contrast], 6);
        Assert.Equal(expectedHighlights, settings[Parameter.Highlights], 6);
        Assert.Equal(expectedShadows, settings[Parameter.Shadows], 6);
        Assert.Equal(expectedBlack, settings.ToneControls.BlackPoint, 6);
        Assert.Equal(expectedWhite, settings.ToneControls.WhitePoint, 6);
        Assert.Equal(expectedVibrance, settings.ToneControls.Vibrance, 6);

        if (edits.TryGetProperty("white_balance", out var wbObj))
        {
            var mode = wbObj.GetProperty("mode").GetString();
            if (mode == "temperature")
            {
                Assert.False(settings.CameraWhiteBalance);
                Assert.Equal(wbObj.GetProperty("temperature_kelvin").GetDouble(), settings[Parameter.Temperature], 6);
                Assert.Equal(wbObj.GetProperty("tint").GetDouble(), settings[Parameter.Tint], 6);
            }
            else if (mode == "relative")
            {
                Assert.True(settings.CameraWhiteBalance);
                Assert.Equal(wbObj.GetProperty("relative_temperature").GetDouble(), settings[Parameter.Temperature], 6);
                var expectedTint = wbObj.GetProperty("relative_tint").GetDouble();
                if (!isRaw && DisplayV5RelativeWhiteBalance.UsesRelativeSlider(settings, isRaw: false))
                    expectedTint = Math.Clamp(expectedTint, DisplayV5RelativeWhiteBalance.SliderMin, DisplayV5RelativeWhiteBalance.SliderMax);
                Assert.Equal(expectedTint, settings[Parameter.Tint], 6);
            }
        }
        else if (isRaw)
        {
            Assert.True(settings.CameraWhiteBalance);
        }
        else
        {
            Assert.Equal(6500.0, settings[Parameter.Temperature], 6);
            Assert.Equal(0.0, settings[Parameter.Tint], 6);
        }
    }

    private static BitmapSource RenderElementToBitmap(FrameworkElement element)
    {
        element.UpdateLayout();
        var w = Math.Max(1, (int)Math.Ceiling(element.ActualWidth));
        var h = Math.Max(1, (int)Math.Ceiling(element.ActualHeight));
        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            var bg = element.TryFindResource("Surface") as Brush ?? new SolidColorBrush(Color.FromRgb(0x27, 0x27, 0x29));
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(element), null, new Rect(0, 0, w, h));
        }
        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void AutoAdjustMatchesCliForRawAndJpegSupportsUndoRepeatabilityAndLeavesNonBasicControlsUntouched() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-auto-adjust-cli-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var rawPath = TestInputs.Raw();
                var jpegPath = WriteDarkGreenJpeg(Path.Combine(root, "dark-green.jpg"));

                var cliRaw = RunCliAutoAdjust(rawPath);
                var cliJpeg = RunCliAutoAdjust(jpegPath);

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1280, height: 820);
                window.GpuMode.SelectedIndex = 1; // CPU 模式确保虚拟机稳定
                window.Show();

                // 1. RAW：界面按钮位置、样式、CLI 对齐。
                window.OpenFile(rawPath);
                WaitReady(window);
                Assert.True(window.AutoAdjustButton.IsEnabled && window.MenuAutoAdjust.IsEnabled);
                Assert.Equal(Loc.Text("自动调整"), AutomationProperties.GetName(window.AutoAdjustButton));
                Assert.True(ToolTipService.GetShowOnDisabled(window.AutoAdjustButton));
                // 魔法棒在 ResetAllButton 左边，且尺寸一致。
                var wandPos = window.AutoAdjustButton.TranslatePoint(new Point(0, 0), window.DockHeader);
                var resetPos = window.ResetAllButton.TranslatePoint(new Point(0, 0), window.DockHeader);
                Assert.True(wandPos.X < resetPos.X, "AutoAdjustButton should sit to the left of ResetAllButton");
                Assert.InRange(Math.Abs(window.AutoAdjustButton.ActualWidth - window.ResetAllButton.ActualWidth), 0, 1.5);
                Assert.InRange(Math.Abs(window.AutoAdjustButton.ActualHeight - window.ResetAllButton.ActualHeight), 0, 1.5);

                window.AutoAdjustButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                WaitReady(window);
                AssertMatchesCliAutoAdjust(window.Settings, cliRaw, isRaw: true);
                var txAfterRaw = window.AdjustmentSessionInstance!.Transactions.Count;
                Assert.Equal(1, txAfterRaw);

                // 2. JPEG：CLI 对齐 + 撤销/重做 + 连按两次不加步 + 不动非基础项。
                window.OpenFile(jpegPath);
                WaitReady(window);
                var baselineNeutral = window.Settings.Capture();
                window.AutoAdjustButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                WaitReady(window);
                AssertMatchesCliAutoAdjust(window.Settings, cliJpeg, isRaw: false);
                var fromNeutral = window.Settings.Capture();
                Assert.True(window.Settings[Parameter.Exposure] > 0 && window.Settings[Parameter.Tint] > 0);

                var txAfterFirst = window.AdjustmentSessionInstance!.Transactions.Count;
                Assert.Equal(txAfterRaw + 1, txAfterFirst);

                // 连按两次：结果相同，第二次不增加撤销步骤。
                window.AutoAdjustButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                WaitReady(window);
                Assert.True(window.Settings.Capture().SameAs(fromNeutral));
                Assert.Equal(txAfterFirst, window.AdjustmentSessionInstance!.Transactions.Count);

                // 一步撤销回到原样。
                window.RunPhotoHistoryForTests(undo: true);
                WaitReady(window);
                Assert.True(window.Settings.Capture().SameAs(baselineNeutral));

                // 先改一批基础项与非基础项（保留未保存草稿以测自动调整前先存成独立一步）。
                var custom = window.Settings.Clone();
                custom.Set(Parameter.Exposure, -1.5);
                custom.Set(Parameter.Contrast, 1.35);
                custom.Set(Parameter.Highlights, -0.4);
                custom.Set(Parameter.Shadows, -0.2);
                custom.SetTone(ToneControlParameter.BlackPoint, 25);
                custom.SetTone(ToneControlParameter.WhitePoint, -20);
                custom.SetTone(ToneControlParameter.Vibrance, -30);
                custom.SetRelativeWhiteBalance(4200, -45);
                custom.Set(Parameter.Saturation, 1.25);
                custom.Set(Parameter.Strength, 0.65);
                custom.Set(Parameter.ToneCurve, 0.3);
                custom.Curve = new ToneCurveSettings(
                    ToneCurveMode.Custom,
                    [new ToneCurvePoint(0, 0), new ToneCurvePoint(0.5, 0.62), new ToneCurvePoint(1, 1)]);
                custom.LocalMasks = new LocalMaskStackSettings(
                [
                    new LocalMaskLayer(id: "l2", name: "Keep", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient, "g2")]),
                ]);
                custom.Geometry = new GeometrySettings(CropWidth: 0.85, StraightenDegrees: -1.5);
                custom.Denoise = new DenoiseSettings(Enabled: true, Luma: 18, Chroma: 42, Coarse: 55);
                custom.ApplySharpenV2Edit(amount: 0.5, radius: 1.3, detail: 35, masking: 20, luminanceV2: true);
                window.Settings = custom;
                // 故意只标记编辑，不手动 SaveEdits，让 AutoAdjust 自动先落盘成独立一步。
                window.MarkEditedForTests();
                var beforeAuto = window.Settings.Capture();
                var txBeforeCustomAuto = window.AdjustmentSessionInstance!.Transactions.Count;

                window.AutoAdjustButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                WaitReady(window);
                var afterAuto = window.Settings;

                // 基础八项回到与从原片算出的相同数值（不叠加当前滑杆）。
                Assert.Equal(fromNeutral.Values[(int)Parameter.Exposure], afterAuto[Parameter.Exposure]);
                Assert.Equal(fromNeutral.Values[(int)Parameter.Contrast], afterAuto[Parameter.Contrast]);
                Assert.Equal(fromNeutral.Values[(int)Parameter.Highlights], afterAuto[Parameter.Highlights]);
                Assert.Equal(fromNeutral.Values[(int)Parameter.Shadows], afterAuto[Parameter.Shadows]);
                Assert.Equal(fromNeutral.Values[(int)Parameter.Temperature], afterAuto[Parameter.Temperature]);
                Assert.Equal(fromNeutral.Values[(int)Parameter.Tint], afterAuto[Parameter.Tint]);
                Assert.Equal(fromNeutral.ToneControls, afterAuto.ToneControls);

                // 非基础项完全没动。
                Assert.Equal(beforeAuto.Values[(int)Parameter.Saturation], afterAuto[Parameter.Saturation]);
                Assert.Equal(beforeAuto.Values[(int)Parameter.Strength], afterAuto[Parameter.Strength]);
                Assert.Equal(beforeAuto.Values[(int)Parameter.ToneCurve], afterAuto[Parameter.ToneCurve]);
                Assert.Equal(beforeAuto.Values[(int)Parameter.Sharpening], afterAuto[Parameter.Sharpening]);
                Assert.Equal(beforeAuto.Curve, afterAuto.Curve);
                Assert.Equal(beforeAuto.LocalMasks, afterAuto.LocalMasks);
                Assert.Equal(beforeAuto.Geometry, afterAuto.Geometry);
                Assert.Equal(beforeAuto.Denoise, afterAuto.Denoise);
                Assert.Equal(beforeAuto.SharpenV2, afterAuto.SharpenV2);

                // 先存草稿 + 自动调整本身，撤销一步回到 beforeAuto。
                Assert.True(window.AdjustmentSessionInstance!.Transactions.Count >= txBeforeCustomAuto + 1);
                window.RunPhotoHistoryForTests(undo: true);
                WaitReady(window);
                Assert.True(window.Settings.Capture().SameAs(beforeAuto));
                window.RunPhotoHistoryForTests(undo: false);
                WaitReady(window);
                Assert.True(window.Settings.Capture().SameAs(afterAuto.Capture()));
            }
            finally
            {
                CloseQuietly(window);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void AutoAdjustCancellationDiscardGuardsSpinnerAndErrorReportingWork() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-auto-adjust-cancel-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photoA = WriteDarkGreenJpeg(Path.Combine(root, "a.jpg"));
                var photoB = WriteDarkGreenJpeg(Path.Combine(root, "b.jpg"));
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1280, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(photoA);
                WaitReady(window);

                var initialWidth = window.AutoAdjustButton.ActualWidth;

                // 1. 估算中状态：转圈替换图标不跳宽度、按钮与导出禁用、读屏状态正确；换图真实触发取消并作废结果。
                var entered = new ManualResetEventSlim(false);
                var release = new ManualResetEventSlim(false);
                var sawCancelOnSwitch = false;
                window.AutoAdjustOperationForTests = (_, _, ct) =>
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                    sawCancelOnSwitch = ct.IsCancellationRequested;
                    return new AutoAdjustEstimate(1.8, AutoAdjustWhiteBalanceEstimate.Relative(7600, 20), 0.1, -0.3, 0.2, -0.1, 0.1, 0.2);
                };

                window.TriggerAutoAdjustForTests();
                Assert.True(window.AutoAdjusting);
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.False(window.MenuAutoAdjust.IsEnabled);
                Assert.False(window.ExportButton.IsEnabled);
                Assert.Equal(0.0, window.AutoAdjustIcon.Opacity);
                Assert.Equal(Visibility.Visible, window.AutoAdjustSpinner.Visibility);
                Assert.Equal(Loc.Text("正在自动调整…"), AutomationProperties.GetItemStatus(window.AutoAdjustButton));
                window.UpdateLayout();
                Assert.InRange(Math.Abs(window.AutoAdjustButton.ActualWidth - initialWidth), 0, 0.5);
                Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));

                window.OpenFile(photoB);
                Assert.False(window.AutoAdjusting);
                release.Set();
                WaitReady(window);
                Assert.True(sawCancelOnSwitch, "Photo switch must trigger cancellation callback");
                Assert.Equal(0.0, window.Settings[Parameter.Exposure]);
                Assert.Equal(6500.0, window.Settings[Parameter.Temperature]);

                // 2. 估算到一半用户改滑杆：取消并作废结果。
                entered.Reset();
                release.Reset();
                var sawCancelOnEdit = false;
                window.AutoAdjustOperationForTests = (_, _, ct) =>
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                    sawCancelOnEdit = ct.IsCancellationRequested;
                    return new AutoAdjustEstimate(1.5, AutoAdjustWhiteBalanceEstimate.Unavailable, 0, 0, 0, 0, 0, 0);
                };
                window.TriggerAutoAdjustForTests();
                Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
                window.Settings.Set(Parameter.Exposure, -0.75);
                window.MarkEditedForTests();
                release.Set();
                WaitReady(window);
                Assert.True(sawCancelOnEdit, "Editing a slider must cancel in-flight auto-adjust");
                Assert.Equal(-0.75, window.Settings[Parameter.Exposure]);

                // 3. 估算到一半开始导出：取消并作废结果。
                entered.Reset();
                release.Reset();
                var sawCancelOnExport = false;
                window.AutoAdjustOperationForTests = (_, _, ct) =>
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                    sawCancelOnExport = ct.IsCancellationRequested;
                    return new AutoAdjustEstimate(1.9, AutoAdjustWhiteBalanceEstimate.Unavailable, 0, 0, 0, 0, 0, 0);
                };
                window.TriggerAutoAdjustForTests();
                Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
                window.ForegroundBusy = true;
                window.RefreshControlsForTests();
                release.Set();
                PumpUntil(() => !window.AutoAdjusting, TimeSpan.FromSeconds(5), "export discard");
                window.ForegroundBusy = false;
                window.RefreshControlsForTests();
                WaitReady(window);
                Assert.True(sawCancelOnExport, "Starting export must cancel in-flight auto-adjust");
                Assert.Equal(-0.75, window.Settings[Parameter.Exposure]);

                // 4. WB_UNAVAILABLE 保持白平衡不动。
                window.Settings.SetRelativeWhiteBalance(7200, 15);
                window.MarkEditedForTests();
                WaitReady(window);
                window.AutoAdjustOperationForTests = (_, _, _) =>
                    new AutoAdjustEstimate(0.5, AutoAdjustWhiteBalanceEstimate.Unavailable, 0.05, 0, 0, 0, 0, 0);
                window.TriggerAutoAdjustForTests();
                WaitReady(window);
                Assert.Equal(0.5, window.Settings[Parameter.Exposure]);
                Assert.Equal(7200.0, window.Settings[Parameter.Temperature]);
                Assert.Equal(15.0, window.Settings[Parameter.Tint]);

                // 5. 四种不支持门控：HDR、处理版本 v1/v2、伪红外 X3F。
                window.AutoAdjustOperationForTests = null;
                window.Settings.Processing = ProcessingIdentity.C5;
                window.RefreshControlsForTests();
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.Equal(Loc.Text("自动调整仅支持处理版本 v3 及以上。"), window.AutoAdjustButton.ToolTip);

                window.Settings.Processing = ProcessingIdentity.Legacy;
                window.RefreshControlsForTests();
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.Equal(Loc.Text("自动调整仅支持处理版本 v3 及以上。"), window.AutoAdjustButton.ToolTip);

                window.Settings.Processing = ProcessingIdentity.V5;
                window.Settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
                window.RefreshControlsForTests();
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.Equal(Loc.Text("HDR 模式暂不支持自动调整。"), window.AutoAdjustButton.ToolTip);
                window.Settings.HDR = null;

                var fakeX3f = Path.Combine(root, "sample.x3f");
                File.WriteAllText(fakeX3f, "FOVb");
                var prevFile = window.CurrentFile;
                window.CurrentFile = fakeX3f;
                window.Settings.X3fMode = X3fMode.Legacy;
                window.RefreshControlsForTests();
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.Equal(Loc.Text("伪红外模式暂不支持自动调整。"), window.AutoAdjustButton.ToolTip);
                window.Settings.X3fMode = X3fMode.Normal;
                window.CurrentFile = prevFile;
                window.RefreshControlsForTests();
                Assert.True(window.AutoAdjustButton.IsEnabled);

                // 6. 云盘照片下载中、助手接管、内容变化询问框开着时按钮均不可用。
                var cloudEntered = new ManualResetEventSlim(false);
                var cloudRelease = new ManualResetEventSlim(false);
                window.IsCloudOnlyPhotoForTests = p => p.EndsWith("a.jpg", StringComparison.OrdinalIgnoreCase);
                window.MaterializeCloudOnlyPhotoForTests = (_, ct) =>
                {
                    cloudEntered.Set();
                    cloudRelease.Wait(TimeSpan.FromSeconds(10));
                    ct.ThrowIfCancellationRequested();
                };
                window.OpenFile(photoA);
                Assert.True(cloudEntered.Wait(TimeSpan.FromSeconds(5)));
                Assert.True(window.CloudOpenPendingForTests);
                Assert.False(window.AutoAdjustButton.IsEnabled);
                window.IsCloudOnlyPhotoForTests = null;
                window.MaterializeCloudOnlyPhotoForTests = null;
                window.OpenFile(photoB);
                cloudRelease.Set();
                WaitReady(window);
                Assert.True(window.AutoAdjustButton.IsEnabled);

                // 助手接管：禁用按钮并取消在途估算。
                entered.Reset();
                release.Reset();
                var sawCancelOnTakeover = false;
                window.AutoAdjustOperationForTests = (_, _, ct) =>
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                    sawCancelOnTakeover = ct.IsCancellationRequested;
                    return new AutoAdjustEstimate(1.7, AutoAdjustWhiteBalanceEstimate.Unavailable, 0, 0, 0, 0, 0, 0);
                };
                window.TriggerAutoAdjustForTests();
                Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
                window.AgentController.BeginNativeAssistantSession("auto-adjust-test", "Assistant");
                PumpUntil(() => window.IsAgentTakeoverLocked && !window.AutoAdjustButton.IsEnabled, TimeSpan.FromSeconds(5), "agent takeover lock");
                release.Set();
                PumpUntil(() => !window.AutoAdjusting, TimeSpan.FromSeconds(5), "takeover cancel");
                Assert.True(sawCancelOnTakeover, "Agent takeover must cancel in-flight auto-adjust");
                window.AgentController.EndNativeAssistantSession();
                PumpUntil(() => !window.IsAgentTakeoverLocked && window.AutoAdjustButton.IsEnabled, TimeSpan.FromSeconds(5), "agent takeover release");

                // 内容变化询问框打开时禁用按钮。
                var sawDisabledDuringContentPrompt = false;
                var rewritten = WriteDarkGreenJpeg(Path.Combine(root, "content-changed.jpg"));
                window.OpenFile(rewritten);
                WaitReady(window);
                window.Settings.Set(Parameter.Exposure, 0.3);
                window.MarkEditedForTests();
                Assert.True(window.SaveEditsForTests());
                WaitReady(window);
                // 修改文件内容以触发“内容变了”询问框。
                _ = WriteFineTexturedJpeg(rewritten);
                window.ConfirmContentChangedDecisionForTests = _ =>
                {
                    sawDisabledDuringContentPrompt = !window.AutoAdjustButton.IsEnabled;
                    return new PhotoContentChangedDecision(AdoptPrevious: false, ApplyToRemaining: false);
                };
                window.OpenFile(rewritten);
                WaitReady(window);
                window.ConfirmContentChangedDecisionForTests = null;
                Assert.True(sawDisabledDuringContentPrompt, "Content-changed prompt must disable AutoAdjustButton while open");
                window.OpenFile(photoB);
                WaitReady(window);

                // 7. 失败时走现有报错方式，文字带“无法自动调整：”。
                window.AutoAdjustOperationForTests = (_, _, _) => throw new IOException("disk read error");
                window.TriggerAutoAdjustForTests();
                PumpUntil(() => !window.AutoAdjusting, TimeSpan.FromSeconds(5), "failure settled");
                Assert.Contains(Loc.Format("无法自动调整：{0}", "disk read error"), window.Status.Text);

                // 8. 关窗口取消回调真实触发且不报错。
                entered.Reset();
                release.Reset();
                var sawCancelOnClose = false;
                window.AutoAdjustOperationForTests = (_, _, ct) =>
                {
                    entered.Set();
                    release.Wait(TimeSpan.FromSeconds(10));
                    sawCancelOnClose = ct.IsCancellationRequested;
                    ct.ThrowIfCancellationRequested();
                    return new AutoAdjustEstimate(1.0, AutoAdjustWhiteBalanceEstimate.Unavailable, 0, 0, 0, 0, 0, 0);
                };
                window.TriggerAutoAdjustForTests();
                Assert.True(entered.Wait(TimeSpan.FromSeconds(5)));
                window.UpdateQuitApproved = true;
                window.Close();
                release.Set();
                PumpUntil(() => window.CloseFinished || !window.IsLoaded, TimeSpan.FromSeconds(15), "close after cancel");
                Assert.True(sawCancelOnClose, "Closing window must signal cancellation callback");
                window = null;
            }
            finally
            {
                CloseQuietly(window);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void RasterAndHdrContainerInSdrAlwaysEstimateAtFullSizeIndependentOfPreviewEdge()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-auto-adjust-fullsize-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var textured = WriteFineTexturedJpeg(Path.Combine(root, "fine-textured.jpg"));
            var settings = PhotoInput.PrepareDefaultSettings(textured);

            using var cold = new RenderEngine(gpuMode: 0);
            var estCold = cold.EstimateAutoAdjust(textured, settings);

            using var engineA = new RenderEngine(gpuMode: 0);
            _ = engineA.Render(textured, settings, null, edge: 380, viewportPreview: true);
            var estA = engineA.EstimateAutoAdjust(textured, settings);

            using var engineB = new RenderEngine(gpuMode: 0);
            _ = engineB.Render(textured, settings, null, edge: 720, viewportPreview: true);
            var estB = engineB.EstimateAutoAdjust(textured, settings);

            Assert.Equal(estCold, estA);
            Assert.Equal(estCold, estB);

            // HDR 容器按普通 SDR 照片编辑时，同样按原尺寸估算且与预览长边无关。
            var hdrFixture = Path.Combine(TestInputs.Repo(), "lutools", "tests", "fixtures", "hdr", "apple-legacy-macos26.jpg");
            if (File.Exists(hdrFixture))
            {
                var hdrAsSdr = PhotoInput.PrepareDefaultSettings(hdrFixture);
                hdrAsSdr.HDR = null;
                using var hdrCold = new RenderEngine(gpuMode: 0);
                var estHdrCold = hdrCold.EstimateAutoAdjust(hdrFixture, hdrAsSdr);

                using var hdrPreviewA = new RenderEngine(gpuMode: 0);
                _ = hdrPreviewA.Render(hdrFixture, hdrAsSdr, null, edge: 256, viewportPreview: true);
                var estHdrA = hdrPreviewA.EstimateAutoAdjust(hdrFixture, hdrAsSdr);

                using var hdrPreviewB = new RenderEngine(gpuMode: 0);
                _ = hdrPreviewB.Render(hdrFixture, hdrAsSdr, null, edge: 720, viewportPreview: true);
                var estHdrB = hdrPreviewB.EstimateAutoAdjust(hdrFixture, hdrAsSdr);

                Assert.Equal(estHdrCold, estHdrA);
                Assert.Equal(estHdrCold, estHdrB);
            }
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void CaptureAutoAdjustInspectorScreenshotsWhenRequested()
    {
        var outDir = Environment.GetEnvironmentVariable("RAWLAB_225_SCREENSHOT_DIR");
        if (string.IsNullOrWhiteSpace(outDir))
            return;

        WpfTestHost.Run(() =>
        {
            var prevLang = Loc.Preference;
            var root = Path.Combine(Path.GetTempPath(), "rawlab-225-shots-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                Loc.Initialize("zh-Hans");
                var jpegPath = WriteDarkGreenJpeg(Path.Combine(root, "ordinary.jpg"));
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1280, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(jpegPath);
                WaitReady(window);
                window.UpdateLayout();

                Directory.CreateDirectory(outDir);
                SavePng(RenderElementToBitmap(window.AdjustmentPanel), Path.Combine(outDir, "inspector-sdr.png"));

                window.Settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
                window.RefreshControlsForTests();
                window.UpdateLayout();
                Assert.False(window.AutoAdjustButton.IsEnabled);
                Assert.Equal(Loc.Text("HDR 模式暂不支持自动调整。"), window.AutoAdjustButton.ToolTip);
                SavePng(RenderElementToBitmap(window.AdjustmentPanel), Path.Combine(outDir, "inspector-hdr-disabled.png"));
            }
            finally
            {
                CloseQuietly(window);
                Loc.Initialize(prevLang);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
    }

    private static void SavePng(BitmapSource bmp, string path)
    {
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        Assert.True(new FileInfo(path).Length > 2048, "Screenshot PNG too small: " + path);
    }
}
