using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Xml.Linq;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
[Trait("Category", "WpfModel")]
[Trait("Suite", "editor-shell")]
public sealed class ToneCurveEventWiringWpfTests
{
    // 仅“锐化 -> 边缘蒙版”滑杆需要按住 Alt 拖动时实时预览锐化蒙版；其余顶层标量 ParameterRow 无蒙版预览语义。
    private static readonly IReadOnlyDictionary<string, string> AllowedUnsubscribedEvents =
        new Dictionary<string, string>(StringComparer.Ordinal)
        {
            ["LookStrengthRow.AltDraggingChanged"] = "外观强度滑杆无按住 Alt 预览蒙版语义",
            ["OrdinaryParameter.AltDraggingChanged"] = "通用标量滑杆无按住 Alt 预览蒙版语义（仅 SharpenMaskingRow 使用）",
            ["SharpenRadiusRow.AltDraggingChanged"] = "锐化半径滑杆无按住 Alt 预览蒙版语义（仅 SharpenMaskingRow 使用）",
            ["SharpenDetailRow.AltDraggingChanged"] = "锐化细节滑杆无按住 Alt 预览蒙版语义（仅 SharpenMaskingRow 使用）",
            ["HdrLookStrengthRow.AltDraggingChanged"] = "HDR 外观强度滑杆无按住 Alt 预览蒙版语义",
        };

    [StaFact]
    public void CurvePanelOperationsUpdateSettingsRenderUndoAndPersistAcrossReopen() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-curve-hotfix-" + Guid.NewGuid().ToString("N"));
            var stateDir = Path.Combine(root, "state");
            var editsDir = Path.Combine(root, "edits");
            var photosDir = Path.Combine(root, "photos");
            Directory.CreateDirectory(photosDir);
            var photoPath = Path.Combine(photosDir, "bayer-demosaic.dng");
            File.Copy(TestInputs.AiWindowRaw(), photoPath, overwrite: true);

            MainWindow? window = null;
            try
            {
                window = OpenIsolatedPhotoWindow(stateDir, editsDir, photoPath);
                var initialPixels = ExtractPixels(window.CurrentResult!.Image);

                window.SelectGroupForTests(EditorAdjustmentGroup.Light);
                window.SelectToolForTests(EditorAdjustmentTool.ToneCurve);
                window.UpdateLayout();
                Assert.Equal(Visibility.Visible, window.CurveSurface.Visibility);
                Assert.True(window.CurveEditor.IsEnabled);

                var panel = window.CurveEditor;
                var canvas = panel.CanvasControl;
                canvas.CaptureMouseOverride = static () => true;
                canvas.ReleaseMouseCaptureOverride = static () => { };

                // 1) S 曲线滑杆（LegacyChanged）：0.5 -> 0.85（+70%，规范值 +0.70）
                DragSlider(FindRowByNumberId(panel, "curve.legacy.value"), 0.85);

                // 2) 参数曲线滑杆（Changed）：切换到参数曲线并将高光滑杆拖到 0.80（+60）
                WpfTestHost.Click(FindButtonById(panel, "curve.submode.parametric"));
                window.UpdateLayout();
                DragSlider(FindRowByNumberId(panel, "curve.parametric.highlights"), 0.80);

                // 3) 点曲线加点并拖动（Changed）：在绿通道点击“添加控制点”并拖到 Y = 0.25
                WpfTestHost.Click(FindButtonById(panel, "curve.channel.green"));
                window.UpdateLayout();
                WpfTestHost.Click(FindButtonById(panel, "curve.add"));
                window.UpdateLayout();
                DragCanvasPoint(canvas, new Point(0.50, 0.50), new Point(0.50, 0.25), tickMs: 1000);

                // 4) 切到红色通道再直接点击画布加点并拖动（Changed）：(0.35, 0.35) -> (0.35, 0.75)
                WpfTestHost.Click(FindButtonById(panel, "curve.channel.red"));
                window.UpdateLayout();
                DragCanvasPoint(canvas, new Point(0.35, 0.35), new Point(0.35, 0.75), tickMs: 2000);

                FlushAndWaitRender(window);
                var editedPixels = ExtractPixels(window.CurrentResult!.Image);
                var pixelsChanged = !editedPixels.SequenceEqual(initialPixels);
                var undoAvailable = window.TransferSessionForTests.PhotoHistoryID(photoPath, undo: true) != null;

                Assert.True(
                    Math.Abs(window.Settings[Parameter.ToneCurve] - 0.70) < 1e-6 &&
                    Math.Abs(window.Settings.EditingCurve.Parametric.Highlights - 60.0) < 1e-6 &&
                    window.Settings.EditingCurve.Channels.Green.Points.Count == 3 &&
                    window.Settings.EditingCurve.Channels.Red.Points.Count == 3 &&
                    pixelsChanged &&
                    undoAvailable,
                    $"CurveEditor operations ignored: sCurve={window.Settings[Parameter.ToneCurve]:0.##}, " +
                    $"paramHighlights={window.Settings.EditingCurve.Parametric.Highlights:0.#}, " +
                    $"greenPts={window.Settings.EditingCurve.Channels.Green.Points.Count}, " +
                    $"redPts={window.Settings.EditingCurve.Channels.Red.Points.Count}, " +
                    $"pixelsChanged={pixelsChanged}, undoAvailable={undoAvailable}");

                VerifyResetUndoAndReopenPersistence(ref window, stateDir, editsDir, photoPath, editedPixels);
            }
            finally
            {
                CloseWindowCleanly(ref window);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    private static void VerifyResetUndoAndReopenPersistence(
        ref MainWindow? window,
        string stateDir,
        string editsDir,
        string photoPath,
        byte[] editedPixels)
    {
        var activeWindow = window!;
        var panel = activeWindow.CurveEditor;

        // 5) 重置（curve.reset）与一步撤销：重置红色通道后画面更新，撤销后恢复 3 点曲线与逐字节画面
        WpfTestHost.Click(FindButtonById(panel, "curve.reset"));
        FlushAndWaitRender(activeWindow);
        Assert.True(activeWindow.Settings.EditingCurve.Channels.Red.IsIdentity);
        var afterRedResetPixels = ExtractPixels(activeWindow.CurrentResult!.Image);
        Assert.False(afterRedResetPixels.SequenceEqual(editedPixels));

        activeWindow.RunPhotoHistoryForTests(undo: true);
        WaitRender(activeWindow);
        Assert.Equal(3, activeWindow.Settings.EditingCurve.Channels.Red.Points.Count);
        Assert.InRange(activeWindow.Settings.EditingCurve.Channels.Red.Points[1].Y, 0.75 - 1e-6, 0.75 + 1e-6);
        Assert.True(ExtractPixels(activeWindow.CurrentResult!.Image).SequenceEqual(editedPixels));

        // 参数曲线重置（curve.parametric.reset）与一步撤销
        WpfTestHost.Click(FindButtonById(panel, "curve.channel.rgb"));
        WpfTestHost.Click(FindButtonById(panel, "curve.submode.parametric"));
        activeWindow.UpdateLayout();
        WpfTestHost.Click(FindButtonById(panel, "curve.parametric.reset"));
        FlushAndWaitRender(activeWindow);
        Assert.True(activeWindow.Settings.EditingCurve.Parametric.IsDefault);
        Assert.False(ExtractPixels(activeWindow.CurrentResult!.Image).SequenceEqual(editedPixels));

        activeWindow.RunPhotoHistoryForTests(undo: true);
        WaitRender(activeWindow);
        Assert.InRange(activeWindow.Settings.EditingCurve.Parametric.Highlights, 60.0 - 1e-6, 60.0 + 1e-6);
        Assert.True(ExtractPixels(activeWindow.CurrentResult!.Image).SequenceEqual(editedPixels));

        // 6) 保存后关闭窗口并重开同一张照片：曲线设置与渲染画面完整保留
        FlushAndWaitRender(activeWindow);
        var expectedCurve = activeWindow.Settings.EditingCurve;
        var expectedSCurve = activeWindow.Settings[Parameter.ToneCurve];
        CloseWindowCleanly(ref window);

        MainWindow? reopened = null;
        try
        {
            reopened = OpenIsolatedPhotoWindow(stateDir, editsDir, photoPath);
            Assert.Equal(expectedCurve, reopened.Settings.EditingCurve);
            Assert.InRange(reopened.Settings[Parameter.ToneCurve], expectedSCurve - 1e-6, expectedSCurve + 1e-6);
            Assert.True(ExtractPixels(reopened.CurrentResult!.Image).SequenceEqual(editedPixels));
        }
        finally
        {
            CloseWindowCleanly(ref reopened);
        }
    }

    [StaFact]
    public void MainWindowCustomPanelsHaveAllEventsSubscribed() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-panel-events-" + Guid.NewGuid().ToString("N"));
            MainWindow? window = null;
            try
            {
                var xamlPath = Path.Combine(TestInputs.Repo(), "RawLabWindows", "MainWindow", "MainWindow.xaml");
                var doc = XDocument.Load(xamlPath);
                XNamespace xNs = "http://schemas.microsoft.com/winfx/2006/xaml";

                var customElementNames = doc.Descendants()
                    .Where(e => e.Name.NamespaceName.StartsWith("clr-namespace:RawLab.Windows", StringComparison.Ordinal))
                    .Select(e => (string?)e.Attribute(xNs + "Name"))
                    .Where(name => !string.IsNullOrWhiteSpace(name))
                    .Select(name => name!)
                    .ToList();

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"));
                const BindingFlags Flags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
                var missing = new List<string>();
                var observedExemptions = new HashSet<string>(StringComparer.Ordinal);
                var auditedPanels = 0;
                var auditedEvents = 0;

                foreach (var elementName in customElementNames)
                {
                    var field = typeof(MainWindow).GetField(elementName, Flags);
                    Assert.True(field != null, $"MainWindow field '{elementName}' from MainWindow.xaml not found.");
                    var control = field!.GetValue(window);
                    Assert.NotNull(control);
                    if (control is PhotoCanvas)
                        continue;

                    var declaredEvents = GetDeclaredRawLabEvents(control!.GetType());
                    if (declaredEvents.Count == 0)
                        continue;

                    auditedPanels++;
                    foreach (var (declaringType, ev) in declaredEvents)
                    {
                        auditedEvents++;
                        var key = $"{elementName}.{ev.Name}";
                        var backingField = declaringType.GetField(ev.Name, Flags | BindingFlags.DeclaredOnly);
                        Assert.True(backingField != null, $"Event '{key}' has no standard backing delegate field.");
                        var subscribed = backingField!.GetValue(control) is Delegate d && d.GetInvocationList().Length > 0;
                        if (AllowedUnsubscribedEvents.ContainsKey(key))
                        {
                            Assert.False(subscribed, $"Allowlisted event '{key}' is now subscribed; remove it from AllowedUnsubscribedEvents.");
                            observedExemptions.Add(key);
                        }
                        else if (!subscribed)
                        {
                            missing.Add(key);
                        }
                    }
                }

                Assert.True(auditedPanels >= 26, $"Expected >= 26 custom panels/rows with events, audited {auditedPanels}.");
                Assert.True(auditedEvents >= 75, $"Expected >= 75 custom panel events, audited {auditedEvents}.");
                Assert.Equal(AllowedUnsubscribedEvents.Keys.OrderBy(k => k), observedExemptions.OrderBy(k => k));
                Assert.True(missing.Count == 0, "Missing MainWindow event subscriptions: " + string.Join(", ", missing));
            }
            finally
            {
                CloseWindowCleanly(ref window);
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    private static List<(Type DeclaringType, EventInfo Event)> GetDeclaredRawLabEvents(Type controlType)
    {
        const BindingFlags DeclaredFlags = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;
        var result = new List<(Type, EventInfo)>();
        for (var t = controlType; t != null && t.Namespace?.StartsWith("RawLab.Windows", StringComparison.Ordinal) == true; t = t.BaseType)
        {
            foreach (var ev in t.GetEvents(DeclaredFlags))
                result.Add((t, ev));
        }
        return result;
    }

    private static MainWindow OpenIsolatedPhotoWindow(string stateDir, string editsDir, string photoPath)
    {
        var window = TestWindowState.CreateIsolatedWindow(stateDir, editDirectory: editsDir, width: 1360, height: 860);
        window.GpuMode.SelectedIndex = 1; // 仅 CPU 模式保证无显卡环境像素一致
        window.Show();
        WpfTestHost.ArrangeLayout(window, new Size(1360, 860));
        window.OpenFile(photoPath);
        WaitRender(window);
        return window;
    }

    private static void CloseWindowCleanly(ref MainWindow? window)
    {
        if (window == null) return;
        var target = window;
        window = null;
        if (!target.CloseFinished)
        {
            target.UpdateQuitApproved = true;
            target.Close();
            WpfTestHost.PumpUntil(() => target.CloseFinished);
        }
    }

    private static void WaitRender(MainWindow window) =>
        WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.ExportPng.IsEnabled);

    private static void FlushAndWaitRender(MainWindow window)
    {
        var flush = window.FlushSaveEditsForTestsAsync();
        WpfTestHost.PumpUntil(() => flush.IsCompleted && window.ExactReady && !window.SchedulerBusy && window.ExportPng.IsEnabled);
        Assert.True(flush.GetAwaiter().GetResult());
    }

    private static ButtonBase FindButtonById(DependencyObject root, string automationId) =>
        WpfTestHost.Descendants<ButtonBase>(root)
            .Single(b => AutomationProperties.GetAutomationId(b) == automationId);

    private static ParameterRow FindRowByNumberId(DependencyObject root, string numberAutomationId)
    {
        var number = WpfTestHost.Descendants<FrameworkElement>(root)
            .Single(el => AutomationProperties.GetAutomationId(el) == numberAutomationId);
        for (DependencyObject? cur = number; cur != null; cur = VisualTreeHelper.GetParent(cur))
        {
            if (cur is ParameterRow row) return row;
        }
        throw new InvalidOperationException($"ParameterRow parent not found for '{numberAutomationId}'.");
    }

    private static void DragSlider(ParameterRow row, double normalizedPosition)
    {
        row.Slider.RaiseEvent(new DragStartedEventArgs(0, 0) { RoutedEvent = Thumb.DragStartedEvent });
        row.Slider.Value = normalizedPosition;
        row.Slider.RaiseEvent(new DragCompletedEventArgs(0, 0, canceled: false) { RoutedEvent = Thumb.DragCompletedEvent });
    }

    private static void DragCanvasPoint(ToneCurveCanvas canvas, Point fromNorm, Point toNorm, long tickMs)
    {
        var from = CanvasPt(canvas, fromNorm.X, fromNorm.Y);
        var to = CanvasPt(canvas, toNorm.X, toNorm.Y);
        Assert.True(canvas.HandleLeftButtonDown(from, clickCount: 1, fine: false, nowMsOverride: tickMs));
        Assert.True(canvas.HandlePointerMove(to));
        Assert.True(canvas.HandleLeftButtonUp(to));
    }

    private static Point CanvasPt(ToneCurveCanvas canvas, double nx, double ny) =>
        new(12.0 + nx * Math.Max(1.0, canvas.ActualWidth - 24.0),
            12.0 + (1.0 - ny) * Math.Max(1.0, canvas.ActualHeight - 24.0));

    private static byte[] ExtractPixels(BitmapSource image)
    {
        var converted = new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var bytes = new byte[converted.PixelWidth * converted.PixelHeight * 4];
        converted.CopyPixels(bytes, converted.PixelWidth * 4, 0);
        return bytes;
    }
}
