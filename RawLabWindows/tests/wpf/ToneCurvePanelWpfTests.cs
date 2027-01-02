using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
[Trait("Category", "WpfModel")]
[Trait("Suite", "editor-shell")]
public sealed class ToneCurvePanelWpfTests
{
    [Fact]
    public void ToneCurveModelAndLightroomVectorsPass() => ToneCurveChecks.Run();

    private static Point CanvasPt(ToneCurveCanvas canvas, double nx, double ny)
    {
        var w = Math.Max(1.0, canvas.ActualWidth - ToneCurveCanvas.PlotInset * 2.0);
        var h = Math.Max(1.0, canvas.ActualHeight - ToneCurveCanvas.PlotInset * 2.0);
        return new Point(ToneCurveCanvas.PlotInset + nx * w, ToneCurveCanvas.PlotInset + (1.0 - ny) * h);
    }

    private static byte[] ExtractPixels(BitmapSource image)
    {
        var converted = new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var bytes = new byte[converted.PixelWidth * converted.PixelHeight * 4];
        converted.CopyPixels(bytes, converted.PixelWidth * 4, 0);
        return bytes;
    }

    private static byte[] RenderElementBgra(FrameworkElement element, double width, double height, double dpi = 192.0)
    {
        element.Measure(new Size(width, height));
        element.Arrange(new Rect(0, 0, width, height));
        element.UpdateLayout();
        var pxW = Math.Max(1, (int)Math.Round(width * dpi / 96.0));
        var pxH = Math.Max(1, (int)Math.Round(height * dpi / 96.0));
        var rtb = new RenderTargetBitmap(pxW, pxH, dpi, dpi, PixelFormats.Pbgra32);
        rtb.Render(element);
        var pixels = new byte[pxW * pxH * 4];
        rtb.CopyPixels(pixels, pxW * 4, 0);
        return pixels;
    }

    private static string WriteGradientPng(string directory, string name)
    {
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, name);
        const int w = 48, h = 32, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var off = y * stride + x * 4;
                var v = (byte)Math.Clamp((x * 255) / (w - 1), 0, 255);
                pixels[off] = (byte)Math.Clamp(v - 15, 0, 255);
                pixels[off + 1] = v;
                pixels[off + 2] = (byte)Math.Clamp(v + 15, 0, 255);
                pixels[off + 3] = 255;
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

    [StaFact]
    public void AltSlowDragDoesNotActivateMenuOrDropCaptureAndNativeInsertionNeverJumps() =>
        WpfTestHost.Run(() =>
        {
            _ = Application.Current ?? TestWindowState.CreateApplication();
            var prevLang = Loc.Preference;
            Window? hostWindow = null;
            HwndSource? fallbackSource = null;
            try
            {
                Loc.Initialize("zh-Hans");
                var mainMenu = new Menu { IsMainMenu = true };
                var fileMenuItem = new MenuItem { Header = "_File" };
                fileMenuItem.Items.Add(new MenuItem { Header = "Open" });
                mainMenu.Items.Add(fileMenuItem);

                var panel = new ToneCurvePanel { Width = 340 };
                var root = new DockPanel();
                DockPanel.SetDock(mainMenu, Dock.Top);
                root.Children.Add(mainMenu);
                root.Children.Add(panel);

                hostWindow = new Window
                {
                    Width = 400,
                    Height = 640,
                    WindowStyle = WindowStyle.None,
                    ShowInTaskbar = false,
                    Left = -10000,
                    Top = -10000,
                    Content = root,
                };
                EditorAppearance.Apply(hostWindow.Resources);
                hostWindow.PreviewKeyDown += (_, e) => _ = panel.HandleWindowDragModifierKey(e, isDown: true);
                hostWindow.PreviewKeyUp += (_, e) => _ = panel.HandleWindowDragModifierKey(e, isDown: false);
                hostWindow.Show();
                hostWindow.UpdateLayout();

                var bins = new uint[768];
                for (var i = 0; i < 256; i++)
                {
                    bins[i] = (uint)(200 + i);
                    bins[256 + i] = (uint)(450 - Math.Abs(i - 128));
                    bins[512 + i] = (uint)(320 - i / 2);
                }
                panel.SetHistogramBins(bins);

                ToneCurveSettings current = new(
                    ToneCurveMode.Custom,
                    ToneCurvePointPresets.MediumContrastShape.Points,
                    parametric: new ToneCurveParametric(20, 0, -25, 0));
                var legacyPct = 0.0;
                panel.Changed += (next, nextLegacy, _) =>
                {
                    current = next;
                    legacyPct = nextLegacy;
                };
                panel.Refresh(current, legacyPct, "photo-native", hdr: false);
                hostWindow.UpdateLayout();

                // 渲染一次触发直方图缓存构建
                _ = RenderElementBgra(panel.CanvasControl, panel.CanvasControl.ActualWidth, panel.CanvasControl.ActualHeight, 96);
                Assert.Equal(1, panel.CanvasControl.HistogramComputeCountForTests);

                // 即使同时存在非零参数曲线，在点曲线页点击空白处也精准落在点曲线自身样条上，总显示曲线零跳变
                var canvas = panel.CanvasControl;
                var captured = false;
                canvas.CaptureMouseOverride = () => { captured = true; return true; };
                canvas.ReleaseMouseCaptureOverride = () => captured = false;

                var beforeSamples = panel.SelectTabAndSampleTotalForTest(current);
                var insertX = 0.375;
                var expectedPointY = ToneCurveSampling.SampledPointCurveValue(current, insertX, ToneCurveChannel.Rgb);
                Assert.True(canvas.HandleLeftButtonDown(CanvasPt(canvas, insertX, 0.85), clickCount: 1, fine: false, nowMsOverride: 1000));
                Assert.True(canvas.HandleLeftButtonUp(CanvasPt(canvas, insertX, 0.85), fine: false));
                Assert.Equal(7, current.Points.Count);
                var insertedPoint = current.Points.Single(p => Math.Abs(p.X - insertX) < 1e-12);
                Assert.InRange(insertedPoint.Y, expectedPointY - 1e-9, expectedPointY + 1e-9);

                var afterSamples = ToneCurveSampling.SampledDisplayPoints(current, ToneCurveChannel.Rgb, includeParametric: true);
                var maxDiff = beforeSamples.Zip(afterSamples, (a, b) => Math.Abs(a.Y - b.Y)).Max();
                Assert.True(maxDiff < 1e-3, $"On-curve point insertion must not jump sampled curve: maxDiff={maxDiff}");

                // 曲线点变化但直方图数据与尺寸未变时，绝不重算直方图
                _ = RenderElementBgra(canvas, canvas.ActualWidth, canvas.ActualHeight, 96);
                Assert.Equal(1, canvas.HistogramComputeCountForTests);

                // 拖动过程中按下并松开 Alt：只切换 0.25x 慢速，不激活顶部菜单栏、不抢焦点、不丢捕获
                current = ToneCurveSettings.Identity.Inserting(0.40, 0.40);
                panel.Refresh(current, 0, "photo-alt", hdr: false);
                hostWindow.UpdateLayout();

                var presentationSource = PresentationSource.FromVisual(hostWindow)
                    ?? (fallbackSource = new HwndSource(new HwndSourceParameters("alt-test") { Width = 1, Height = 1 }));

                Assert.True(canvas.HandleLeftButtonDown(CanvasPt(canvas, 0.40, 0.40), clickCount: 1, fine: false, nowMsOverride: 2000));
                Assert.True(captured && canvas.IsDragging);
                Assert.True(canvas.HandlePointerMove(CanvasPt(canvas, 0.50, 0.60)));
                Assert.InRange(current.Points[1].Y, 0.60 - 1e-9, 0.60 + 1e-9);

                var altPreviewDown = new KeyEventArgs(Keyboard.PrimaryDevice, presentationSource, Environment.TickCount, Key.LeftAlt)
                {
                    RoutedEvent = Keyboard.PreviewKeyDownEvent,
                };
                hostWindow.RaiseEvent(altPreviewDown);
                Assert.True(altPreviewDown.Handled);
                Assert.True(canvas.IsDragging && captured && canvas.IsFineDragActive);
                Assert.False(mainMenu.IsKeyboardFocusWithin);
                Assert.False(fileMenuItem.IsSubmenuOpen);
                Assert.InRange(current.Points[1].Y, 0.60 - 1e-9, 0.60 + 1e-9);

                Assert.True(canvas.HandlePointerMove(CanvasPt(canvas, 0.50, 0.80)));
                Assert.InRange(current.Points[1].Y, 0.65 - 1e-9, 0.65 + 1e-9);

                var altPreviewUp = new KeyEventArgs(Keyboard.PrimaryDevice, presentationSource, Environment.TickCount, Key.LeftAlt)
                {
                    RoutedEvent = Keyboard.PreviewKeyUpEvent,
                };
                hostWindow.RaiseEvent(altPreviewUp);
                Assert.True(altPreviewUp.Handled);
                Assert.True(canvas.IsDragging && captured && !canvas.IsFineDragActive);
                Assert.False(mainMenu.IsKeyboardFocusWithin);
                Assert.False(fileMenuItem.IsSubmenuOpen);

                Assert.True(canvas.HandlePointerMove(CanvasPt(canvas, 0.50, 0.75)));
                Assert.InRange(current.Points[1].Y, 0.60 - 1e-9, 0.60 + 1e-9);
                Assert.True(canvas.HandleLeftButtonUp(CanvasPt(canvas, 0.50, 0.75)));
                Assert.False(canvas.IsDragging);
            }
            finally
            {
                fallbackSource?.Dispose();
                hostWindow?.Close();
                Loc.Initialize(prevLang);
            }
        });

    [StaFact]
    public void ContextMenusLayoutHighContrastAccessibilityAndMaskCurveWork() =>
        WpfTestHost.Run(() =>
        {
            _ = Application.Current ?? TestWindowState.CreateApplication();
            var prevLang = Loc.Preference;
            try
            {
                Loc.Initialize("zh-Hans");
                var host = new Border { Width = 340 };
                EditorAppearance.Apply(host.Resources);
                var panel = new ToneCurvePanel();
                host.Child = panel;

                var current = new ToneCurveSettings(
                    ToneCurveMode.Custom,
                    [new(0, 0), new(0.30, 0.40), new(1, 1)],
                    channels: new ToneCurveChannels(
                        new ToneCurveShape(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.65), new(1, 1)]),
                        new(),
                        new()),
                    parametric: new ToneCurveParametric(15, 0, -20, 0, 0.20, 0.50, 0.75));
                var legacy = 0.0;
                panel.Changed += (next, nextLeg, _) => { current = next; legacy = nextLeg; };
                panel.Refresh(current, legacy, "photo-ui", hdr: false);
                host.Measure(new Size(340, 900));
                host.Arrange(new Rect(0, 0, 340, host.DesiredSize.Height));
                host.UpdateLayout();

                // 正方形 1:1 校验（宽 340 与最窄栏宽 240）
                var canvas = panel.CanvasControl;
                Assert.InRange(Math.Abs(canvas.ActualWidth - canvas.ActualHeight), 0, 0.5);
                Assert.InRange(canvas.ActualWidth, 330, 340);

                host.Width = 240;
                host.Measure(new Size(240, 900));
                host.Arrange(new Rect(0, 0, 240, host.DesiredSize.Height));
                host.UpdateLayout();
                Assert.InRange(Math.Abs(canvas.ActualWidth - canvas.ActualHeight), 0, 0.5);
                Assert.True(canvas.ActualWidth <= 240.5);

                // 大字号（>= 20）时输入输出自动叠成两行
                TextElement.SetFontSize(panel, 22);
                host.Measure(new Size(260, 1200));
                host.Arrange(new Rect(0, 0, 260, host.DesiredSize.Height));
                host.UpdateLayout();
                Assert.True(panel.CoordinateBar.IsStackedLayout);
                TextElement.SetFontSize(panel, 12);
                host.Width = 340;
                host.Measure(new Size(340, 900));
                host.Arrange(new Rect(0, 0, 340, host.DesiredSize.Height));
                host.UpdateLayout();

                // 顶栏无障碍名称与“已调整 / 未调整”状态
                Assert.Equal(Loc.Text("已调整"), AutomationProperties.GetItemStatus(panel.HeaderBar.GetTabButton(ToneCurveTab.Parametric)));
                Assert.Equal(Loc.Text("已调整"), AutomationProperties.GetItemStatus(panel.HeaderBar.GetTabButton(ToneCurveTab.Rgb)));
                Assert.Equal(Loc.Text("已调整"), AutomationProperties.GetItemStatus(panel.HeaderBar.GetTabButton(ToneCurveTab.Red)));
                Assert.Equal(Loc.Text("未调整"), AutomationProperties.GetItemStatus(panel.HeaderBar.GetTabButton(ToneCurveTab.Green)));
                Assert.Equal(Loc.Text("目标调整"), AutomationProperties.GetName(panel.HeaderBar.TargetButton));

                // 预设下拉在自定义曲线下展示禁用的“自定义”项；切换到中对比度更新为 6 点
                Assert.Equal(5, panel.PresetCombo.Items.Count);
                var customComboItem = (ComboBoxItem)panel.PresetCombo.SelectedItem!;
                Assert.False(customComboItem.IsEnabled);
                Assert.Equal(Loc.Text("自定义"), customComboItem.Content);

                // 曲线继续变化时下拉条目原样保留（打开着的列表不会被清空），换语言后才换成新文字
                var comboItems = panel.PresetCombo.Items.Cast<object>().ToArray();
                panel.Refresh(current.Inserting(0.60, 0.75), legacy, "photo-ui", hdr: false);
                Assert.True(comboItems.SequenceEqual(panel.PresetCombo.Items.Cast<object>(), ReferenceEqualityComparer.Instance));
                Assert.Same(customComboItem, panel.PresetCombo.SelectedItem);
                panel.Refresh(current, legacy, "photo-ui", hdr: false);
                Loc.Initialize("en");
                panel.RefreshLanguage();
                Assert.Equal(Loc.Text("自定义"), ((ComboBoxItem)panel.PresetCombo.SelectedItem!).Content);
                Assert.NotEqual(customComboItem.Content, ((ComboBoxItem)panel.PresetCombo.SelectedItem!).Content);
                Loc.Initialize("zh-Hans");
                panel.RefreshLanguage();

                // 键盘选点与上下文菜单快捷键（Key.Apps / Shift+F10）
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.Equal(0, canvas.SelectedPoint);
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.Equal(1, canvas.SelectedPoint);
                Assert.True(canvas.HandleKeyInput(Key.Apps, ModifierKeys.None));
                Assert.NotNull(canvas.ContextMenu);
                Assert.True(((MenuItem)canvas.ContextMenu!.Items[0]!).IsEnabled);
                canvas.ContextMenu.IsOpen = false;

                // 切到绿通道（未调整）：右上重置按钮禁用，但右键/Shift+F10 仍能弹出“重置全部曲线”
                panel.SelectTab(ToneCurveTab.Green);
                Assert.False(panel.HeaderBar.ResetButton.IsEnabled);
                Assert.True(panel.HeaderBar.HandleResetContextMenuKey(Key.F10, ModifierKeys.Shift));
                var resetMenu = panel.HeaderBar.ResetContextMenuForTests;
                Assert.False(((MenuItem)resetMenu.Items[0]!).IsEnabled);
                Assert.True(((MenuItem)resetMenu.Items[1]!).IsEnabled);
                resetMenu.IsOpen = false;

                // 参数曲线页右键菜单：重置四段保留分割点，重置分割点保留四段，全部重置只清参数曲线
                panel.SelectTab(ToneCurveTab.Parametric);
                host.UpdateLayout();
                var pMenu1 = canvas.BuildContextMenu(null);
                Assert.Equal(3, pMenu1.Items.Count);
                ((MenuItem)pMenu1.Items[0]!).RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Assert.True(current.Parametric.IsIdentity);
                Assert.InRange(current.Parametric.SplitShadow, 0.20 - 1e-9, 0.20 + 1e-9);

                // 双击底边分割三角复位回默认 0.25
                canvas.CaptureMouseOverride = static () => true;
                canvas.ReleaseMouseCaptureOverride = static () => { };
                var splitPt = CanvasPt(canvas, 0.20, 0.01);
                Assert.True(canvas.HandleLeftButtonDown(splitPt, clickCount: 1, nowMsOverride: 3000));
                Assert.True(canvas.HandleLeftButtonUp(splitPt));
                _ = canvas.HandleLeftButtonDown(splitPt, clickCount: 2, nowMsOverride: 3100);
                Assert.InRange(current.Parametric.SplitShadow, 0.25 - 1e-9, 0.25 + 1e-9);

                // 参数曲线页的“全部重置”：四段和分割点回到默认，点曲线和红色曲线原样保留
                var pointShape = current.Shape(ToneCurveChannel.Rgb);
                var redShape = current.Shape(ToneCurveChannel.Red);
                Assert.False(pointShape.IsIdentity || redShape.IsIdentity);
                panel.Refresh(
                    new ToneCurveSettings(current.Mode, current.Points, current.Channels, current.ApplyToLuminosity, new ToneCurveParametric(10, 0, 0, 0, 0.20, 0.50, 0.75)),
                    legacy, "photo-ui", hdr: false);
                ((MenuItem)canvas.BuildContextMenu(null).Items[2]!).RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Assert.True(current.Parametric.IsDefault);
                Assert.Equal(pointShape, current.Shape(ToneCurveChannel.Rgb));
                Assert.Equal(redShape, current.Shape(ToneCurveChannel.Red));
                Assert.False(((MenuItem)canvas.BuildContextMenu(null).Items[2]!).IsEnabled);

                // HDR 模式下显示 EV 刻度、隐藏预设下拉，输入框按 0.01 / 0.10 EV 步进
                panel.SelectTab(ToneCurveTab.Rgb);
                panel.Refresh(current, 0, "photo-hdr", hdr: true);
                host.UpdateLayout();
                Assert.Equal(Visibility.Visible, panel.ExposureAxis.Visibility);
                Assert.NotEqual(Visibility.Visible, panel.PresetCombo.Parent is UIElement pRow ? pRow.Visibility : Visibility.Collapsed);
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.Equal(1, canvas.SelectedPoint);
                var yBeforeEv = ToneCurveCoordinateBar.NormalizedToHdrEv(current.Points[1].Y);
                Assert.True(panel.CoordinateBar.HandleStepKeyInput(panel.YRow, Key.Up, ModifierKeys.None));
                Assert.InRange(ToneCurveCoordinateBar.NormalizedToHdrEv(current.Points[1].Y), yBeforeEv + 0.01 - 1e-6, yBeforeEv + 0.01 + 1e-6);
                Assert.True(panel.CoordinateBar.HandleStepKeyInput(panel.YRow, Key.Up, ModifierKeys.Shift));
                Assert.InRange(ToneCurveCoordinateBar.NormalizedToHdrEv(current.Points[1].Y), yBeforeEv + 0.11 - 1e-6, yBeforeEv + 0.11 + 1e-6);

                // 高对比度主题下顶栏选中项与未选中项在像素渲染上清晰区分
                EditorAppearance.Apply(
                    host.Resources,
                    high: true,
                    new(Brushes.Black, Brushes.White, Brushes.Cyan, Brushes.Black),
                    1.0);
                panel.Refresh(current, 0, "photo-hc", hdr: false);
                host.UpdateLayout();
                var selectedGlyph = panel.HeaderBar.GetTabGlyph(ToneCurveTab.Rgb);
                var unselectedGlyph = panel.HeaderBar.GetTabGlyph(ToneCurveTab.Parametric);
                Assert.True(selectedGlyph.IsHighContrastActive);
                var selBytes = RenderElementBgra(selectedGlyph, 26, 26, 192);
                var unselBytes = RenderElementBgra(unselectedGlyph, 26, 26, 192);
                Assert.False(selBytes.SequenceEqual(unselBytes));

                // 蒙版局部曲线：常驻正方形白色点曲线 + 0..255 坐标栏，调回直线自动收归 Legacy
                EditorAppearance.Apply(host.Resources);
                var maskPanel = new MaskPanel();
                var maskHost = new Border { Width = 320, Child = maskPanel };
                var maskStack = new LocalMaskStackSettings(
                [
                    new LocalMaskLayer(
                        id: "layer1",
                        name: "Layer 1",
                        components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)])
                ]);
                maskPanel.StackChanged += (nextStack, _) => maskStack = nextStack;
                maskPanel.Refresh(maskStack, "photo-mask", false);
                maskHost.Measure(new Size(320, 1400));
                maskHost.Arrange(new Rect(0, 0, 320, maskHost.DesiredSize.Height));
                maskHost.UpdateLayout();

                var mCanvas = maskPanel.CurveCanvasForTests;
                Assert.Equal(Visibility.Visible, mCanvas.Visibility);
                Assert.InRange(Math.Abs(mCanvas.ActualWidth - mCanvas.ActualHeight), 0, 0.5);
                mCanvas.CaptureMouseOverride = static () => true;
                mCanvas.ReleaseMouseCaptureOverride = static () => { };
                Assert.True(mCanvas.HandleLeftButtonDown(CanvasPt(mCanvas, 0.5, 0.5), clickCount: 1, nowMsOverride: 4000));
                Assert.True(mCanvas.HandlePointerMove(CanvasPt(mCanvas, 0.5, 0.70)));
                Assert.True(mCanvas.HandleLeftButtonUp(CanvasPt(mCanvas, 0.5, 0.70)));
                Assert.Equal(ToneCurveMode.Custom, maskStack.Layers[0].Adjustments.ToneCurve.Mode);
                Assert.Equal(3, maskStack.Layers[0].Adjustments.ToneCurve.Points.Count);
                Assert.Equal("179", maskPanel.CurveCoordinateBarForTests.YRow.Number.Text);

                // 删除中间点回到 2 点直线后，蒙版曲线收归默认 Legacy 模式
                Assert.True(mCanvas.HandleKeyInput(Key.Delete, ModifierKeys.None));
                Assert.Equal(ToneCurveMode.Legacy, maskStack.Layers[0].Adjustments.ToneCurve.Mode);
            }
            finally
            {
                Loc.Initialize(prevLang);
            }
        });

    [StaFact]
    public void MainWindowLegacySCurveSingleStepUndoEscapePhotoSwitchAndDraftCommitWork() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-curve-e2e-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            var prevLang = Loc.Preference;
            MainWindow? window = null;
            try
            {
                Loc.Initialize("zh-Hans");
                var photosDir = Path.Combine(root, "photos");
                var photoA = WriteGradientPng(photosDir, "a.png");
                var photoB = WriteGradientPng(photosDir, "b.png");

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1360, height: 860);
                window.GpuMode.SelectedIndex = 1; // CPU 模式确保无显卡环境逐字节稳定
                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1360, 860));

                // 先为 photoB 存入纯参数曲线编辑记录，稍后验证换照片自动进参数曲线页
                var idB = OriginalIdentity.Read(photoB);
                var settingsB = PhotoInput.PrepareDefaultSettings(photoB);
                settingsB.Curve = new ToneCurveSettings(parametric: new ToneCurveParametric(0, 0, 30, 0));
                window.EditStoreInstance!.SaveState(idB, new SavedEdit(idB, settingsB.Capture(), null));

                // 打开 photoA，写入旧 S 曲线（s_curve = +0.40，pct = +40，mode = legacy）作为初始基线
                var idA = OriginalIdentity.Read(photoA);
                var settingsA = PhotoInput.PrepareDefaultSettings(photoA);
                settingsA.Set(Parameter.ToneCurve, 0.40);
                window.EditStoreInstance.SaveState(idA, new SavedEdit(idA, settingsA.Capture(), null));

                window.OpenFile(photoA);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.ExportPng.IsEnabled);
                var baselinePixels = ExtractPixels(window.CurrentResult!.Image);

                window.SelectGroupForTests(EditorAdjustmentGroup.Light);
                window.SelectToolForTests(EditorAdjustmentTool.ToneCurve);
                window.UpdateLayout();

                var panel = window.CurveEditor;
                var canvas = panel.CanvasControl;
                canvas.CaptureMouseOverride = static () => true;
                canvas.ReleaseMouseCaptureOverride = static () => { };

                Assert.False(panel.IsParametricTab);
                Assert.True(panel.IsTabModified(ToneCurveTab.Rgb));
                Assert.Null(canvas.SelectedPoint);

                // 1) 点在旧 S 曲线 5 个节点之一（x = 0.25）且未移动就松手：不换算、不记撤销
                var legacyShape = ToneCurveShape.FromLegacySCurve(40.0, isHdr: false);
                var node1 = CanvasPt(canvas, 0.25, legacyShape.Points[1].Y);
                Assert.True(canvas.HandleLeftButtonDown(node1, clickCount: 1, nowMsOverride: 1000));
                Assert.True(canvas.HandleLeftButtonUp(node1));
                Assert.Equal(ToneCurveMode.Legacy, window.Settings.Curve.Mode);
                Assert.InRange(window.Settings[Parameter.ToneCurve], 0.40 - 1e-9, 0.40 + 1e-9);
                Assert.Null(window.TransferSessionForTests.PhotoHistoryID(photoA, undo: true));

                // 2) 拖动旧 S 曲线节点中途按 Esc 取消：恢复旧 S 曲线与数值，不记撤销
                Assert.True(canvas.HandleLeftButtonDown(node1, clickCount: 1, nowMsOverride: 2000));
                Assert.True(canvas.HandlePointerMove(CanvasPt(canvas, 0.25, 0.40)));
                Assert.Equal(ToneCurveMode.Custom, window.Settings.Curve.Mode);
                var src = PresentationSource.FromVisual(window);
                if (src != null)
                {
                    window.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, src, Environment.TickCount, Key.Escape)
                    {
                        RoutedEvent = Keyboard.PreviewKeyDownEvent,
                    });
                }
                else
                {
                    canvas.CancelGesture();
                    window.CancelEditGestureForTests();
                }
                Assert.Equal(ToneCurveMode.Legacy, window.Settings.Curve.Mode);
                Assert.InRange(window.Settings[Parameter.ToneCurve], 0.40 - 1e-9, 0.40 + 1e-9);
                Assert.Null(window.TransferSessionForTests.PhotoHistoryID(photoA, undo: true));

                // 3) 真正拖动旧 S 曲线节点并松手：换算为 5 点且清零 s_curve 合并为一步撤销，撤销后模式、数值与画面逐字节恢复
                Assert.True(canvas.HandleLeftButtonDown(node1, clickCount: 1, nowMsOverride: 3000));
                Assert.True(canvas.HandlePointerMove(CanvasPt(canvas, 0.25, 0.36)));
                Assert.True(canvas.HandleLeftButtonUp(CanvasPt(canvas, 0.25, 0.36)));
                var flushTask = window.FlushSaveEditsForTestsAsync();
                WpfTestHost.PumpUntil(() => flushTask.IsCompleted && window.ExactReady && !window.SchedulerBusy);
                Assert.True(flushTask.GetAwaiter().GetResult());

                Assert.Equal(ToneCurveMode.Custom, window.Settings.Curve.Mode);
                Assert.Equal(5, window.Settings.Curve.Points.Count);
                Assert.InRange(window.Settings[Parameter.ToneCurve], -1e-9, 1e-9);
                Assert.NotNull(window.TransferSessionForTests.PhotoHistoryID(photoA, undo: true));
                var convertedPixels = ExtractPixels(window.CurrentResult!.Image);
                Assert.False(baselinePixels.SequenceEqual(convertedPixels));

                // 一步撤销
                window.RunPhotoHistoryForTests(undo: true);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.ExportPng.IsEnabled);
                Assert.Equal(ToneCurveMode.Legacy, window.Settings.Curve.Mode);
                Assert.InRange(window.Settings[Parameter.ToneCurve], 0.40 - 1e-9, 0.40 + 1e-9);
                Assert.Null(window.TransferSessionForTests.PhotoHistoryID(photoA, undo: true));
                var restoredPixels = ExtractPixels(window.CurrentResult!.Image);
                Assert.Equal(baselinePixels, restoredPixels);

                // 重做回 5 点后，验证未回车提交的输入框数字在切换标签页前自动提交
                window.RunPhotoHistoryForTests(undo: false);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.True(canvas.HandleKeyInput(Key.Right, ModifierKeys.Control));
                Assert.Equal(1, canvas.SelectedPoint);
                panel.XRow.Number.Focus();
                panel.XRow.Number.Text = "80";
                Assert.True(panel.XRow.HasPendingInput);
                panel.SelectTab(ToneCurveTab.Red);
                Assert.Equal(ToneCurveChannel.Red, panel.ActiveChannel);
                Assert.InRange(window.Settings.Curve.Points[1].X, 80.0 / 255.0 - 1e-6, 80.0 / 255.0 + 1e-6);

                // 4) 换照片：开启目标工具后换到仅有参数曲线非默认的 photoB，目标工具保持开启且自动对齐到参数曲线默认页；切回 photoA 对齐回白色点曲线页
                panel.HeaderBar.TargetButton.IsChecked = true;
                WpfTestHost.Click(panel.HeaderBar.TargetButton);
                Assert.True(panel.TargetEnabled);
                var flushBeforeSwitch = window.FlushSaveEditsForTestsAsync();
                WpfTestHost.PumpUntil(() => flushBeforeSwitch.IsCompleted);
                window.OpenFile(photoB);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Assert.True(panel.TargetEnabled);
                Assert.True(panel.IsParametricTab);
                Assert.Null(canvas.SelectedPoint);

                window.OpenFile(photoA);
                WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy);
                Assert.True(panel.TargetEnabled);
                Assert.False(panel.IsParametricTab);
                Assert.Equal(ToneCurveChannel.Rgb, panel.ActiveChannel);
            }
            finally
            {
                if (window != null)
                {
                    window.UpdateQuitApproved = true;
                    window.Close();
                }
                Loc.Initialize(prevLang);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}

file static class ToneCurvePanelTestExtensions
{
    public static IReadOnlyList<ToneCurvePoint> SelectTabAndSampleTotalForTest(this ToneCurvePanel panel, ToneCurveSettings current)
    {
        panel.SelectTab(ToneCurveTab.Rgb);
        return ToneCurveSampling.SampledDisplayPoints(current, ToneCurveChannel.Rgb, includeParametric: true);
    }
}
