using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class ProcessingV4UiTests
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
        Assert.True(condition(), "Timed out waiting for WPF dispatcher condition.");
    }

    private static string ResolveTestRaw(string tempDir)
    {
        Directory.CreateDirectory(tempDir);
        var fromEnv = Environment.GetEnvironmentVariable("RAWLAB_TEST_RAW");
        if (!string.IsNullOrWhiteSpace(fromEnv) && File.Exists(fromEnv))
        {
            var copy = Path.Combine(tempDir, Path.GetFileName(fromEnv));
            File.Copy(fromEnv, copy, overwrite: true);
            return copy;
        }
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null)
        {
            var candidate = Path.Combine(dir.FullName, "lutools", "tests", "fixtures", "bayer-demosaic.dng");
            if (File.Exists(candidate))
            {
                var copy = Path.Combine(tempDir, "bayer-demosaic.dng");
                File.Copy(candidate, copy, overwrite: true);
                return copy;
            }
            dir = dir.Parent;
        }
        throw new FileNotFoundException("Unable to locate RAW fixture for ProcessingV4UiTests.");
    }

    private static void CapturePopupIfRequested(MainWindow window, string fileName, string envVar = "RAWLAB_WP1C_SCREENSHOT_DIR")
    {
        var outDir = Environment.GetEnvironmentVariable(envVar);
        if (string.IsNullOrWhiteSpace(outDir)) return;
        Directory.CreateDirectory(outDir);
        if (window.ProcessingPopup.Child is not FrameworkElement popupChild) return;

        window.ProcessingPopup.IsOpen = false;
        window.ProcessingPopup.Child = null;
        var host = new Border
        {
            Background = new SolidColorBrush(Color.FromRgb(0x16, 0x16, 0x16)),
            Padding = new Thickness(16),
            Resources = window.Resources,
            Child = popupChild
        };
        try
        {
            TextElement.SetFontFamily(host, window.FontFamily);
            TextElement.SetFontSize(host, window.FontSize);
            TextElement.SetForeground(host, window.Foreground);
            host.Measure(new Size(380, double.PositiveInfinity));
            var width = Math.Max(360, Math.Ceiling(host.DesiredSize.Width));
            var height = Math.Max(200, Math.Ceiling(host.DesiredSize.Height));
            host.Arrange(new Rect(0, 0, width, height));
            host.UpdateLayout();
            const double dpi = 192.0;
            var scale = dpi / 96.0;
            var bitmap = new RenderTargetBitmap(
                (int)Math.Ceiling(width * scale),
                (int)Math.Ceiling(height * scale),
                dpi,
                dpi,
                PixelFormats.Pbgra32);
            bitmap.Render(host);
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(bitmap));
            using var stream = File.Create(Path.Combine(outDir, fileName));
            encoder.Save(stream);
        }
        finally
        {
            host.Child = null;
            window.ProcessingPopup.Child = popupChild;
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ProcessingVersionV4AndRawDetailUiWorkflowAndUndo() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-v4-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var rawPath = ResolveTestRaw(Path.Combine(root, "photos"));
                var winDir = Path.Combine(root, "win-state");
                window = TestWindowState.CreateIsolatedWindow(winDir, width: 1200, height: 800);
                window.GpuMode.SelectedIndex = 1;
                window.Show();

                window.OpenFile(rawPath);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);

                Assert.Equal(ProcessingIdentity.V5, window.Settings.Processing);
                Assert.True(window.Settings.RawDetail);
                Assert.Equal(CaptureSharpeningSettings.AutoDefault, window.Settings.CaptureSharpening);
                Assert.Equal(4, window.ProcessingVersion.SelectedIndex);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.True(window.JumpToCaptureSharpeningButton.IsEnabled);
                Assert.Equal(Loc.Text("在“细节”分组顶部可调节半径、噪点保护与蒙版预览。"), window.RawDetailCaption.Text);
                Assert.StartsWith(Loc.Text("捕获锐化：自动"), window.RawDetailSummaryText.Text);
                CapturePopupIfRequested(window, "1-v4-detail-on.png");

                window.SelectGroupForTests(EditorAdjustmentGroup.Detail);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.SwitchToV4Banner.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.AiDenoiseBanner.Visibility);
                Assert.Equal(true, window.CaptureSharpeningCard.EnabledBox.IsChecked);
                Assert.True(window.CaptureSharpeningCard.EnabledBox.IsEnabled);

                window.CaptureSharpeningCard.EnabledBox.IsChecked = false;
                window.CaptureSharpeningCard.EnabledBox.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && !window.Settings.RawDetail, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.Equal(false, window.CaptureSharpeningCard.EnabledBox.IsChecked);
                Assert.Equal(Loc.Text("捕获锐化：关"), window.RawDetailSummaryText.Text);
                CapturePopupIfRequested(window, "2-v4-detail-off.png");

                window.Settings.AIDenoiseEnabled = true;
                window.RefreshControlsForTests();
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.False(window.CaptureSharpeningCard.EnabledBox.IsEnabled);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.AiDenoiseBanner.Visibility);
                Assert.Equal(Loc.Text("AI 降噪开启时不生效。"), window.RawDetailCaption.Text);
                Assert.Equal(Loc.Text("捕获锐化：AI 降噪开启时跳过"), window.RawDetailSummaryText.Text);
                CapturePopupIfRequested(window, "3-v4-ai-denoise.png");
                window.Settings.AIDenoiseEnabled = false;
                window.RefreshControlsForTests();
                Assert.True(window.CaptureSharpeningCard.EnabledBox.IsEnabled);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.AiDenoiseBanner.Visibility);

                Assert.True(window.SaveEditsForTests());
                window.ProcessingVersion.SelectedIndex = 2;
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.Settings.Processing == ProcessingIdentity.V3, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);
                Assert.True(window.Settings.RawDetail);
                Assert.Equal(Visibility.Collapsed, window.RawDetailPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.SwitchToV4Banner.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.ControlsPanel.Visibility);
                CapturePopupIfRequested(window, "4-v3.png");
                Assert.True(window.SaveEditsForTests());

                window.RunPhotoHistoryForTests(undo: true);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.Settings.Processing == ProcessingIdentity.V5, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);
                Assert.False(window.Settings.RawDetail);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.Equal(false, window.CaptureSharpeningCard.EnabledBox.IsChecked);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.SwitchToV4Banner.Visibility);
            }
            finally
            {
                window?.Close();
                if (Directory.Exists(root))
                    try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void CameraRawHdrProcessingVersionV4AndRawDetailUiWorkflowAndUndo() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-hdr-v4-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var rawPath = ResolveTestRaw(Path.Combine(root, "photos"));
                Assert.Equal(HDRProbeState.Supported, PhotoInput.ProbeCameraRaw(rawPath, out var probedV4, 4));
                Assert.NotNull(probedV4);
                Assert.Equal(4, probedV4!.CameraProcessingVersion);
                Assert.True(probedV4.SupportsRawDetail);

                var winDir = Path.Combine(root, "win-state");
                window = TestWindowState.CreateIsolatedWindow(winDir, width: 1200, height: 800);
                window.GpuMode.SelectedIndex = 1;
                window.Show();

                window.OpenFile(rawPath);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);

                window.ProcessingHdrEditCheck.IsChecked = true;
                window.ProcessingHdrEditCheck.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                PumpUntil(() => window.Settings.IsHDREditing && window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(60));
                Assert.False(window.RenderFailed);

                Assert.Equal(Visibility.Visible, window.HdrProcessingPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.ProcessingVersionPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.SdrProcessingPanel.Visibility);
                Assert.Equal(ProcessingIdentity.V5, window.Settings.Processing);
                Assert.True(window.Settings.RawDetail);
                Assert.Equal(4, window.ProcessingVersion.SelectedIndex);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.Equal(Loc.Text("在“细节”分组顶部可调节半径、噪点保护与蒙版预览。"), window.RawDetailCaption.Text);
                CapturePopupIfRequested(window, "1-cam-hdr-v4-on.png", "RAWLAB_HDR_V4_SCREENSHOT_DIR");

                window.SelectGroupForTests(EditorAdjustmentGroup.Detail);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.Visibility);
                Assert.Equal(true, window.CaptureSharpeningCard.EnabledBox.IsChecked);
                Assert.True(window.CaptureSharpeningCard.EnabledBox.IsEnabled);

                window.CaptureSharpeningCard.EnabledBox.IsChecked = false;
                window.CaptureSharpeningCard.EnabledBox.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && !window.Settings.RawDetail, TimeSpan.FromSeconds(60));
                Assert.False(window.RenderFailed);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.Equal(false, window.CaptureSharpeningCard.EnabledBox.IsChecked);
                Assert.Equal(Loc.Text("捕获锐化：关"), window.RawDetailSummaryText.Text);
                CapturePopupIfRequested(window, "2-cam-hdr-v4-off.png", "RAWLAB_HDR_V4_SCREENSHOT_DIR");

                window.Settings.HDRCameraAIEnabled = true;
                window.RefreshControlsForTests();
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.False(window.CaptureSharpeningCard.EnabledBox.IsEnabled);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.AiDenoiseBanner.Visibility);
                Assert.Equal(Loc.Text("AI 降噪开启时不生效。"), window.RawDetailCaption.Text);
                CapturePopupIfRequested(window, "3-cam-hdr-v4-ai-denoise.png", "RAWLAB_HDR_V4_SCREENSHOT_DIR");
                window.Settings.HDRCameraAIEnabled = false;
                window.RefreshControlsForTests();
                Assert.True(window.CaptureSharpeningCard.EnabledBox.IsEnabled);

                Assert.True(window.SaveEditsForTests());
                window.ProcessingVersion.SelectedIndex = 2;
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.Settings.Processing == ProcessingIdentity.V3, TimeSpan.FromSeconds(60));
                Assert.False(window.RenderFailed);
                Assert.True(window.Settings.RawDetail);
                Assert.Equal(Visibility.Visible, window.ProcessingVersionPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.RawDetailPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.CaptureSharpeningCard.SwitchToV4Banner.Visibility);
                CapturePopupIfRequested(window, "4-cam-hdr-v3.png", "RAWLAB_HDR_V4_SCREENSHOT_DIR");
                Assert.True(window.SaveEditsForTests());

                window.RunPhotoHistoryForTests(undo: true);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.Settings.Processing == ProcessingIdentity.V5, TimeSpan.FromSeconds(60));
                Assert.False(window.RenderFailed);
                Assert.True(window.Settings.IsHDREditing);
                Assert.False(window.Settings.RawDetail);
                Assert.Equal(Visibility.Visible, window.RawDetailPanel.Visibility);
                Assert.Equal(false, window.CaptureSharpeningCard.EnabledBox.IsChecked);
            }
            finally
            {
                window?.Close();
                if (Directory.Exists(root))
                    try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void CaptureSharpeningPanelResetButtonAndTransferScopeUiContract() =>
        WpfTestHost.Run(() =>
        {
            var baseline = new CaptureSharpeningDefaults { Enabled = true, RadiusMode = "fixed", RadiusPx = 1.10 }.ToNewRawSettings();
            var edited = baseline with { Radius = 1.35 };

            var panel = new CaptureSharpeningPanel();
            panel.Refresh(baseline, report: null, isV4: true, aiDenoiseActive: false, canEdit: true,
                showZoomHint: false, maskPreviewActive: false, sourceIdentity: ("a.arw", 1L), baseline: baseline);
            Assert.False(panel.ResetButton.IsEnabled);

            panel.Refresh(edited, report: null, isV4: true, aiDenoiseActive: false, canEdit: true,
                showZoomHint: false, maskPreviewActive: false, sourceIdentity: ("a.arw", 1L), baseline: baseline);
            Assert.True(panel.ResetButton.IsEnabled);

            panel.Refresh(edited, report: null, isV4: true, aiDenoiseActive: true, canEdit: false,
                showZoomHint: false, maskPreviewActive: false, sourceIdentity: ("a.arw", 1L), baseline: baseline);
            Assert.False(panel.ResetButton.IsEnabled);

            var sdrEditor = new AdjustmentScopeEditor("cs-ui", hdr: false, supportsCaptureSharpening: true);
            Assert.NotNull(sdrEditor.CaptureSharpeningCheckBox);
            Assert.NotNull(sdrEditor.CaptureSharpeningQuickCheckBox);
            Assert.False(sdrEditor.CaptureSharpeningCheckBox!.IsChecked == true);
            Assert.False(sdrEditor.SelectedScope.IncludeCaptureSharpening);

            sdrEditor.CaptureSharpeningQuickCheckBox!.IsChecked = true;
            Assert.True(sdrEditor.CaptureSharpeningCheckBox.IsChecked == true);
            Assert.True(sdrEditor.SelectedScope.IncludeCaptureSharpening);

            var hdrEditor = new AdjustmentScopeEditor("cs-hdr", hdr: true, supportsCaptureSharpening: true);
            Assert.Null(hdrEditor.CaptureSharpeningCheckBox);
            Assert.Null(hdrEditor.CaptureSharpeningQuickCheckBox);

            var rasterEditor = new AdjustmentScopeEditor("cs-raster", hdr: false, supportsCaptureSharpening: false);
            Assert.Null(rasterEditor.CaptureSharpeningCheckBox);

            var id = new OriginalIdentity("summary.arw", 1, 2, 3);
            var payload = AdjustmentTransfer.Capture(
                AdjustmentScope.Custom(Array.Empty<AdjustmentField>(), includeCaptureSharpening: true),
                new SavedEdit(id, new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = edited }.Capture(), null),
                new AdjustmentTransferContext(id.Path, IsRaw: true));
            var summaryView = AdjustmentSummaryView.Build(payload, lookName: null, identifier: "cs.summary", showGroups: false);
            var csLine = WpfTestHost.Descendants<TextBlock>(summaryView)
                .FirstOrDefault(tb => AutomationProperties.GetAutomationId(tb) == "cs.summary.capture_sharpening");
            Assert.NotNull(csLine);
            Assert.Contains("1.35", csLine!.Text);

            var dummyMask = BitmapSource.Create(2, 2, 96, 96, PixelFormats.Bgra32, null, new byte[16], 8);
            var coordinator = new PreviewRenderCoordinator();
            var key1 = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(1, new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = edited });
            var key2 = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(1, new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = baseline });
            var keyGeom = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(1, new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = edited, Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8) });
            coordinator.CaptureSharpeningMaskPreviewActive = true;
            coordinator.CaptureSharpeningMaskOverlay = (key1, dummyMask);
            coordinator.SetCaptureSharpeningMaskTarget(key1);
            var resolvedSame = coordinator.ResolveCaptureSharpeningMaskImage(hasPreviewResult: true, out var needRefreshSame);
            Assert.Same(dummyMask, resolvedSame);
            Assert.False(needRefreshSame);

            coordinator.SetCaptureSharpeningMaskTarget(key2);
            var resolvedCsChanged = coordinator.ResolveCaptureSharpeningMaskImage(hasPreviewResult: true, out var needRefreshCsChanged);
            Assert.Same(dummyMask, resolvedCsChanged);
            Assert.True(needRefreshCsChanged);

            coordinator.SetCaptureSharpeningMaskTarget(keyGeom);
            var resolvedGeomChanged = coordinator.ResolveCaptureSharpeningMaskImage(hasPreviewResult: true, out var needRefreshGeomChanged);
            Assert.Null(resolvedGeomChanged);
            Assert.True(needRefreshGeomChanged);
            coordinator.Dispose();
        });

    private static string CreateSyntheticJpeg(string tempDir)
    {
        Directory.CreateDirectory(tempDir);
        var path = Path.Combine(tempDir, "edited-sample.jpg");
        var pixels = new byte[64 * 64 * 4];
        for (var y = 0; y < 64; y++)
            for (var x = 0; x < 64; x++)
            {
                var i = (y * 64 + x) * 4;
                pixels[i] = (byte)(60 + x * 2);
                pixels[i + 1] = (byte)(90 + y * 2);
                pixels[i + 2] = 150;
                pixels[i + 3] = 255;
            }
        var bmp = BitmapSource.Create(64, 64, 96, 96, PixelFormats.Bgra32, null, pixels, 64 * 4);
        var enc = new JpegBitmapEncoder { QualityLevel = 92 };
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void RasterEditedJpegSwitchesV4ToV5UpdatesWhiteBalanceScaleReopensAndUndoes() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-raster-v5-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            MainWindow? reopenedWindow = null;
            try
            {
                var jpegPath = CreateSyntheticJpeg(Path.Combine(root, "photos"));
                var winDir = Path.Combine(root, "win-state");
                var editsDir = Path.Combine(winDir, "Edits");
                window = TestWindowState.CreateIsolatedWindow(winDir, editDirectory: editsDir, width: 1200, height: 800);
                var preStore = window.EditStoreInstance!;
                var preState = preStore.ReadState(jpegPath);
                var v4 = new Adjustments { Processing = ProcessingIdentity.V4, ExposureMode = 2 };
                v4.Set(Parameter.Exposure, 0.5);
                v4.SetRasterWhiteBalance(Parameter.Temperature, 7200.0);
                v4.SetRasterWhiteBalance(Parameter.Tint, 120.0);
                preStore.SaveState(preState.Identity, new SavedEdit(preState.Identity, v4.Capture(), null));

                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.OpenFile(jpegPath);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);

                // 照片处理设置入口与处理版本选择器对普通照片可用，RAW 专属面板保持隐藏
                Assert.True(window.ProcessingSettingsButton.IsEnabled);
                Assert.Equal(Visibility.Visible, window.ProcessingVersionPanel.Visibility);
                Assert.True(window.ProcessingVersion.IsEnabled);
                Assert.Equal(3, window.ProcessingVersion.SelectedIndex);
                Assert.Equal(ProcessingIdentity.V4, window.Settings.Processing);
                Assert.Equal(Visibility.Collapsed, window.RawDetailPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CameraInputProfilePanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.Visibility);
                Assert.False(window.ExposureMode.IsEnabled);

                window.SelectToolForTests(EditorAdjustmentTool.WhiteBalance);
                Assert.Equal("7200", window.WhiteBalanceEditor.TemperatureRow.Number.Text);
                Assert.Equal("120", window.WhiteBalanceEditor.TintRow.Number.Text);

                // 切换到 v5：数值保留，白平衡滑杆刻度与显示切换为 -100..100
                window.ProcessingVersion.SelectedIndex = 4;
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.Settings.Processing == ProcessingIdentity.V5, TimeSpan.FromSeconds(45));
                Assert.False(window.RenderFailed);
                Assert.Equal(0.5, window.Settings[Parameter.Exposure], 6);
                Assert.Equal(7200.0, window.Settings[Parameter.Temperature], 6);
                Assert.Equal(120.0, window.Settings[Parameter.Tint], 6);
                Assert.Equal(
                    DisplayV5RelativeWhiteBalance.FormattedSlider(DisplayV5RelativeWhiteBalance.SliderFromKelvin(7200.0), System.Globalization.CultureInfo.GetCultureInfo(Loc.Language)),
                    window.WhiteBalanceEditor.TemperatureRow.Number.Text);
                Assert.Equal("100", window.WhiteBalanceEditor.TintRow.Number.Text);
                Assert.Equal(Visibility.Collapsed, window.RawDetailPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CameraInputProfilePanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.CaptureSharpeningCard.Visibility);
                Assert.True(window.SaveEditsForTests());

                // 关闭并重开仍是 v5
                window.Close();
                window = null;
                reopenedWindow = TestWindowState.CreateIsolatedWindow(winDir, editDirectory: editsDir, width: 1200, height: 800);
                reopenedWindow.GpuMode.SelectedIndex = 1;
                reopenedWindow.Show();
                reopenedWindow.OpenFile(jpegPath);
                PumpUntil(() => reopenedWindow.ExactReady && !reopenedWindow.SchedulerBusy, TimeSpan.FromSeconds(45));
                Assert.False(reopenedWindow.RenderFailed);
                Assert.Equal(ProcessingIdentity.V5, reopenedWindow.Settings.Processing);
                Assert.Equal(4, reopenedWindow.ProcessingVersion.SelectedIndex);
                Assert.Equal(7200.0, reopenedWindow.Settings[Parameter.Temperature], 6);
                Assert.Equal(120.0, reopenedWindow.Settings[Parameter.Tint], 6);

                // 切回 v4 再撤销一步，确认回到 v5 且白平衡刻度联动
                reopenedWindow.SelectToolForTests(EditorAdjustmentTool.WhiteBalance);
                reopenedWindow.ProcessingVersion.SelectedIndex = 3;
                PumpUntil(() => reopenedWindow.ExactReady && !reopenedWindow.SchedulerBusy && reopenedWindow.Settings.Processing == ProcessingIdentity.V4, TimeSpan.FromSeconds(45));
                Assert.Equal("7200", reopenedWindow.WhiteBalanceEditor.TemperatureRow.Number.Text);
                Assert.Equal("120", reopenedWindow.WhiteBalanceEditor.TintRow.Number.Text);
                Assert.True(reopenedWindow.SaveEditsForTests());

                reopenedWindow.RunPhotoHistoryForTests(undo: true);
                PumpUntil(() => reopenedWindow.ExactReady && !reopenedWindow.SchedulerBusy && reopenedWindow.Settings.Processing == ProcessingIdentity.V5, TimeSpan.FromSeconds(45));
                Assert.Equal(7200.0, reopenedWindow.Settings[Parameter.Temperature], 6);
                Assert.Equal(120.0, reopenedWindow.Settings[Parameter.Tint], 6);
                Assert.Equal(
                    DisplayV5RelativeWhiteBalance.FormattedSlider(DisplayV5RelativeWhiteBalance.SliderFromKelvin(7200.0), System.Globalization.CultureInfo.GetCultureInfo(Loc.Language)),
                    reopenedWindow.WhiteBalanceEditor.TemperatureRow.Number.Text);
            }
            finally
            {
                reopenedWindow?.Close();
                window?.Close();
                if (Directory.Exists(root))
                    try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}
