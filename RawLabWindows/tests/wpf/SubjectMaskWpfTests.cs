using System.Diagnostics;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class SubjectMaskWpfTests
{
    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-subject-" + Guid.NewGuid().ToString("N"));
        internal readonly MainWindow Window;
        internal readonly List<(CancellationToken Token, TaskCompletionSource<SubjectMaskDetection> Result)> Detections = [];

        internal Editor(bool open = true)
        {
            Directory.CreateDirectory(root);
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1200, height: 800);
            Window.GpuMode.SelectedIndex = 1;
            var image = BitmapSource.Create(240, 160, 96, 96, PixelFormats.Pbgra32, null, Enumerable.Repeat((byte)255, 240 * 160 * 4).ToArray(), 240 * 4);
            image.Freeze();
            foreach (var name in new[] { "a.png", "b.png" })
            {
                var encoder = new PngBitmapEncoder();
                encoder.Frames.Add(BitmapFrame.Create(image));
                using var stream = File.Create(Photo(name));
                encoder.Save(stream);
            }
            var rendered = new RenderedImage(image, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 240, NativeHeight: 160);
            Window.RenderPreviewHook = (_, _, _, _, _, _, _) => new PreviewFrame(rendered, rendered);
            Window.DetectSubjectHook = (_, _, token) =>
            {
                Detections.Add((token, new()));
                return Detections[^1].Result.Task;
            };
            Window.Show();
            if (open) Open("a.png");
        }

        internal string Photo(string name) => Path.Combine(root, name);

        internal void Open(string name)
        {
            Window.OpenFile(Photo(name));
            Settle();
        }

        internal void Settle() => WpfTestHost.PumpUntil(() => Window.ExactReady && !Window.SchedulerBusy && !Window.PreviewResizeTimer.IsEnabled);

        internal static void Pump(int milliseconds)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => clock.ElapsedMilliseconds >= milliseconds);
        }

        internal void Press(Key key)
        {
            Window.ModifierKeysOverrideForTests = ModifierKeys.None;
            Window.ResultCanvas.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(Window.ResultCanvas)!, Environment.TickCount, key)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });
            Window.ModifierKeysOverrideForTests = null;
        }

        internal void Stroke()
        {
            var canvas = Window.ResultCanvas;
            Point At(double x) => new(canvas.ImageBounds.X + canvas.ImageBounds.Width * x, canvas.ImageBounds.Y + canvas.ImageBounds.Height * 0.5);
            Assert.True(canvas.HandleLocalDown(At(0.2)));
            canvas.HandleLocalMove(At(0.5));
            Assert.True(canvas.HandleLocalUp(At(0.5)));
        }

        internal IReadOnlyList<LocalMaskLayer> Layers => Window.Settings.LocalMasks.Layers;
        internal void Select() => Window.SubjectMaskForTests.Select();
        internal void Find() => Detections[^1].Result.SetResult(new(SubjectMaskOutcome.Ok, Raster: ImageMaskBrushTests.Raster));

        public void Dispose()
        {
            Window.UpdateQuitApproved = true;
            Window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void TheSubjectIsOneSavedLayerAndOneUndoStep() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();
        var button = WpfTestHost.Descendants<Button>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.subject.select");
        Assert.True(button.IsVisible && button.IsEnabled);
        WpfTestHost.Click(button);
        Assert.False(button.IsVisible);

        // 识别期间改的曝光自成一步，撤销图层时不能一起撤掉。
        window.Settings.Set(Parameter.Exposure, 0.4);
        window.MarkEditedForTests();
        editor.Find();
        WpfTestHost.PumpUntil(() => editor.Layers.Count == 1);
        Assert.Equal(Loc.Text("主体"), editor.Layers[0].Name);
        Assert.Equal((0, 0), (window.MaskEditor.SelectedLayerIndex, window.MaskEditor.SelectedComponentIndex));
        Assert.Equal(ImageMaskBrushTests.Raster.Data, editor.Layers[0].Components[0].Raster!.Data);
        WpfTestHost.PumpUntil(() => !window.EditDirty && !window.HasPendingBackgroundSave);
        Assert.Equal(window.Settings.LocalMasks, window.EditStoreInstance!.ReadState(editor.Photo("a.png")).Edit!.Settings.LocalMasks);

        window.RunPhotoHistoryForTests(undo: true);
        Assert.Empty(editor.Layers);
        Assert.Equal(0.4, window.Settings[Parameter.Exposure]);
        window.RunPhotoHistoryForTests(undo: false);
        Assert.Single(editor.Layers);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void TheResultKeepsALayerTheClosedPanelHasNotSeen() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();
        editor.Select();
        window.SelectToolForTests(EditorAdjustmentTool.Hsl);
        editor.Settle();
        window.Settings.LocalMasks = new([new LocalMaskLayer(id: "restored")]);
        window.RefreshControlsForTests();
        editor.Find();
        WpfTestHost.PumpUntil(() => !window.SubjectMaskForTests.IsDetecting);
        Assert.Equal(["restored", Loc.Text("主体")], editor.Layers.Select((layer, i) => i == 0 ? layer.Id : layer.Name));
    });

    // 按过 Esc 或看过对比以后，只要面板还开着，选好的主体就要马上看得到，接着就能画。
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void TheNewLayerIsShownAndCanBePainted() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();
        var button = WpfTestHost.Descendants<Button>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.subject.select");
        void ShownAfter(string what, params Key[] keys)
        {
            foreach (var detecting in new[] { false, true })
            {
                var layers = editor.Layers.Count;
                if (detecting) WpfTestHost.Click(button);
                foreach (var key in keys)
                {
                    editor.Press(key);
                    editor.Settle();
                }
                if (!detecting)
                {
                    Assert.True(button.IsVisible && button.IsEnabled, what);
                    WpfTestHost.Click(button);
                }
                editor.Find();
                var clock = Stopwatch.StartNew();
                WpfTestHost.PumpUntil(() => window.ResultCanvas.MaskOverlayBitmapForTests != null && editor.Layers.Count == layers + 1 || clock.ElapsedMilliseconds > 5000);
                Assert.True(window.ResultCanvas.MaskOverlayBitmapForTests != null, what);
                editor.Stroke();
                Assert.Single(editor.Layers[layers].Components[1].Brush!.Strokes);
                Assert.True(window.SaveEditsForTests());
            }
        }
        ShownAfter("Esc", Key.Escape, Key.Escape);
        ShownAfter("comparison", Key.Y, Key.Y);
        ShownAfter("comparison closed with Esc", Key.Y, Key.Escape);
    });

    // 识别期间去了别处，结果到了不能把手里的工具换掉。
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void AResultElsewhereKeepsTheTool() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        void KeepsTool(string what, Action leave)
        {
            var layers = editor.Layers.Count;
            WpfTestHost.Click(window.LocalMaskToolButton);
            editor.Settle();
            Assert.True(window.ToolMode == EditorToolMode.LocalMasks, what);
            editor.Select();
            leave();
            editor.Settle();
            var tool = (window.ToolMode, window.CurrentToolForTests, window.ExpandedGroup);
            Assert.True(tool.ToolMode != EditorToolMode.LocalMasks, what);
            editor.Find();
            WpfTestHost.PumpUntil(() => editor.Layers.Count == layers + 1);
            editor.Settle();
            Assert.True(tool == (window.ToolMode, window.CurrentToolForTests, window.ExpandedGroup), what);
        }
        KeepsTool("light", () => window.SelectGroupForTests(EditorAdjustmentGroup.Light));
        KeepsTool("healing", window.ToggleSpotHealShortcut);
        KeepsTool("presets", window.ShowQuickPresets);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void TheResultWaitsForDragsSlidersNamesNumbersDialogsAndSaves() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Settle();
        void WaitsDuring(string what, Action begin, Action end)
        {
            var before = editor.Layers.Count;
            begin();
            editor.Select();
            Assert.True(window.SubjectMaskForTests.IsDetecting, what);
            editor.Find();
            Editor.Pump(350);
            Assert.True(editor.Layers.Count == before, what);
            end();
            WpfTestHost.PumpUntil(() => editor.Layers.Count == before + 1);
            Assert.True(window.SaveEditsForTests());
            window.RunPhotoHistoryForTests(undo: true);
            Assert.True(editor.Layers.Count == before, what);
        }

        var canvas = window.ResultCanvas;
        Point At(double x) => new(canvas.ImageBounds.X + canvas.ImageBounds.Width * x, canvas.ImageBounds.Y + canvas.ImageBounds.Height * 0.5);
        WaitsDuring("brush stroke", () => { Assert.True(canvas.HandleLocalDown(At(0.2))); canvas.HandleLocalMove(At(0.5)); }, () => canvas.HandleLocalUp(At(0.5)));
        Assert.Single(editor.Layers[0].Components[0].Brush!.Strokes);
        WaitsDuring("name", () => WpfTestHost.Click(WpfTestHost.Descendants<Button>(window.MaskEditor).Single(b => (string?)b.Content == Loc.Text("重命名"))), () =>
        {
            var box = WpfTestHost.Descendants<TextBox>(window.MaskEditor).Single(b => AutomationProperties.GetName(b) == Loc.Text("图层名称"));
            box.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(box)!, Environment.TickCount, Key.Enter) { RoutedEvent = Keyboard.KeyDownEvent });
        });
        var exposure = WpfTestHost.Descendants<ParameterRow>(window.MaskEditor).First(row => AutomationProperties.GetName(row.Number) == Loc.Text("曝光"));
        WaitsDuring("typed number", () => exposure.Number.Text = "0.5", () => Assert.True(exposure.Commit()));
        Assert.Equal(0.5, Assert.Single(editor.Layers).Adjustments.ExposureEv);
        using var saved = new ManualResetEventSlim();
        void HoldSave(PhotoEditState _) => saved.Wait(TimeSpan.FromSeconds(10));
        WaitsDuring("save", () =>
        {
            window.EditStoreInstance!.Changed += HoldSave;
            window.Settings.Set(Parameter.Exposure, 0.4);
            window.MarkEditedForTests();
        }, () => { window.EditStoreInstance!.Changed -= HoldSave; saved.Set(); });
        Assert.Equal(0.4, window.Settings[Parameter.Exposure]);
        WaitsDuring("slider", () => window.Interacting = true, () => window.Interacting = false);
        WaitsDuring("disabled window", () => window.IsEnabled = false, () => window.IsEnabled = true);
        WaitsDuring("dialog", System.Windows.Interop.ComponentDispatcher.PushModal, System.Windows.Interop.ComponentDispatcher.PopModal);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ARefusedUnfocusedNumberDoesNotHoldBackTheResult() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Settle();
        window.UpdateLayout();

        var button = WpfTestHost.Descendants<Button>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.subject.select");
        var exposure = WpfTestHost.Descendants<ParameterRow>(window.MaskEditor).First(row => AutomationProperties.GetName(row.Number) == Loc.Text("曝光"));
        var feather = WpfTestHost.Descendants<ParameterRow>(window.MaskEditor).Single(row => AutomationProperties.GetAutomationId(row) == "mask.raster.feather");

        static void WaitLayers(Editor e, int expected)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => e.Layers.Count == expected || clock.ElapsedMilliseconds > 5000);
            Assert.Equal(expected, e.Layers.Count);
        }

        static void SendKey(UIElement target, Key key) =>
            target.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(target)!, Environment.TickCount, key)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });

        // 1. 蒙版曝光输入被步进拒绝的数值，焦点移到“选择主体”按钮后，点击即可立即落入新图层。
        Assert.True(exposure.Number.Focus());
        exposure.Number.Text = "0.33";
        Assert.True(button.Focus());
        Assert.True(exposure.HasPendingInput);
        Assert.True(exposure.HasInvalidInput);
        Assert.False(exposure.Number.IsKeyboardFocused);

        WpfTestHost.Click(button);
        editor.Find();
        WaitLayers(editor, 2);
        Assert.Equal(SubjectMaskPhase.Idle, window.SubjectMaskForTests.Phase);
        Assert.False(exposure.HasPendingInput);

        // 2. 图像蒙版边缘羽化输入被拒绝的数值并通过 Tab 离开，仍不阻塞下一次选择主体。
        window.UpdateLayout();
        Assert.True(feather.IsVisible);
        Assert.True(feather.Number.Focus());
        feather.Number.Text = "12.5";
        Assert.True(feather.Number.MoveFocus(new TraversalRequest(FocusNavigationDirection.Next)));
        Assert.True(feather.HasPendingInput);
        Assert.True(feather.HasInvalidInput);
        Assert.False(feather.Number.IsKeyboardFocused);

        WpfTestHost.Click(button);
        editor.Find();
        WaitLayers(editor, 3);
        Assert.False(feather.HasPendingInput);

        // 3. 被拒输入框按 Enter 仍保焦点，失焦后重新获得焦点时会继续等待，改回有效值按 Enter 落回旧图层。
        Assert.True(exposure.Number.Focus());
        exposure.Number.Text = "0.33";
        SendKey(exposure.Number, Key.Enter);
        Assert.True(exposure.HasPendingInput && exposure.HasInvalidInput && exposure.Number.IsKeyboardFocused);
        Assert.True(button.Focus());
        Assert.False(exposure.Number.IsKeyboardFocused);

        WpfTestHost.Click(button);
        Assert.True(exposure.Number.Focus());
        Assert.True(exposure.Number.IsKeyboardFocused);
        editor.Find();
        Editor.Pump(350);
        Assert.Equal(3, editor.Layers.Count);
        exposure.Number.Text = "0.35";
        SendKey(exposure.Number, Key.Enter);
        WaitLayers(editor, 4);
        Assert.Equal(0.35, editor.Layers[2].Adjustments.ExposureEv);

        // 4. 识别期间切到其他分组并在数值框留下被拒且失焦的输入，同样不能阻塞主体图层落地；切照片后会清空。
        WpfTestHost.Click(button);
        window.SelectToolForTests(EditorAdjustmentTool.Exposure);
        editor.Settle();
        window.UpdateLayout();
        var globalExposure = window.GetParameterRowForTests(EditorAdjustmentTool.Exposure);
        Assert.True(globalExposure.IsVisible);
        Assert.True(globalExposure.Number.Focus());
        globalExposure.Number.Text = "99";
        Assert.True(window.ResultCanvas.Focus());
        Assert.True(globalExposure.HasPendingInput && globalExposure.HasInvalidInput && !globalExposure.Number.IsKeyboardFocused);

        editor.Find();
        WaitLayers(editor, 5);
        editor.Open("b.png");
        Assert.False(globalExposure.HasPendingInput);
        Assert.False(globalExposure.HasInvalidInput);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void TheButtonIsOffWhereAMaskCannotBeAdded() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor(open: false);
        var window = editor.Window;
        bool Offered()
        {
            window.RefreshControlsForTests();
            return window.SubjectMaskForTests.CanSelect;
        }
        Assert.False(Offered());
        editor.Open("a.png");
        Assert.True(Offered());

        void OffDuring(string what, Action begin, Action end)
        {
            begin();
            Assert.False(Offered(), what);
            end();
            editor.Settle();
            Assert.True(Offered(), what);
        }
        OffDuring("comparison", () => window.SetComparisonMode(true, false), () => window.SetComparisonMode(false, false));
        OffDuring("crop", () => window.BeginTransformForTests(TransformTool.Geometry), window.CancelTransformDraftForTests);
        OffDuring("picking", () =>
        {
            window.SelectToolForTests(EditorAdjustmentTool.Hsl);
            window.SetHslTargetModeForTests(true, 0);
        }, () => window.SetHslTargetModeForTests(false, 0));
        OffDuring("export", () => window.ForegroundBusy = true, () => window.ForegroundBusy = false);
        OffDuring("HDR editing", () => window.Settings.HDR = new HDRSettings { Mode = HDRMode.Hdr }, () => window.Settings.HDR = null);
        OffDuring("full stack", () => window.Settings.LocalMasks = new(Enumerable.Range(0, LocalMaskLimits.MaxLayers)
            .Select(i => new LocalMaskLayer(id: $"m{i}"))), () => window.Settings.LocalMasks = new());
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void AnotherPhotoStopsTheDetectionAndShowsItsMaskAreaAgain() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.SelectLocalCategory();
        var eye = WpfTestHost.Descendants<CheckBox>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.showOverlay");
        eye.IsChecked = false;
        window.RefreshControlsForTests();
        Assert.False(eye.IsChecked);

        editor.Select();
        editor.Open("b.png");
        Assert.True(editor.Detections[0].Token.IsCancellationRequested);
        Assert.True(eye.IsChecked);
        editor.Find();
        Editor.Pump(200);
        Assert.Empty(editor.Layers);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ANewDetectionStartsAfterTheCancelledOneHasStopped() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        editor.Select();
        editor.Window.SubjectMaskForTests.Cancel();
        editor.Select();
        Editor.Pump(200);
        Assert.Single(editor.Detections);
        editor.Detections[0].Result.SetResult(new(SubjectMaskOutcome.Cancelled));
        WpfTestHost.PumpUntil(() => editor.Detections.Count == 2);
        editor.Find();
        WpfTestHost.PumpUntil(() => editor.Layers.Count == 1);
    });

    [StaFact]
    [Trait("Category", "Native")]
    [Trait("Suite", "editing")]
    public void AnAiGpuThatIsGoneIsNamedAsTheReason() => WpfTestHost.Run(() =>
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        using var editor = new Editor();
        var window = editor.Window;
        window.DetectSubjectHook = null;
        window.AiPreferenceValue = new AIGpuPreference("adapter-that-is-gone", "Old GPU");
        editor.Select();
        WpfTestHost.PumpUntil(() => !window.SubjectMaskForTests.IsDetecting);
        Assert.Equal(SubjectMaskNative.IsAvailable() ? SubjectMaskNotice.DeviceMissing : SubjectMaskNotice.Unsupported, window.SubjectMaskForTests.Notice);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ClosingWaitsUntilTheDetectionHasStopped() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.Select();
        window.UpdateQuitApproved = true;
        window.Close();
        Assert.True(editor.Detections[0].Token.IsCancellationRequested);
        Editor.Pump(300);
        Assert.False(window.CloseFinished);
        editor.Detections[0].Result.SetResult(new(SubjectMaskOutcome.Cancelled));
        WpfTestHost.PumpUntil(() => window.CloseFinished);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DownloadedModelsAreRemovedInTheSettings() => WpfTestHost.Run(() =>
    {
        long used = 82_000_000;
        bool inUse = true, confirm = false, fails = false;
        var questions = new List<string>();
        var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-subject-" + Guid.NewGuid().ToString("N"));
        var paths = TestWindowState.CreateIsolatedPaths(root);
        var window = new SettingsWindow(0, new AIGpuPreference(), new AIDeviceInventory(), false, null, false,
            languagePreferencePath: paths.LanguagePreferencePath, usageAnalytics: TestWindowState.CreateDisabledAnalytics(paths), appPaths: paths)
        {
            SubjectModels = new(() => used, () =>
            {
                if (fails) throw new AIModelPackageException(AIModelPackageErrorCode.RemoveFailed);
                used = 0;
            }, () => inUse),
            ConfirmRemoveSubjectModels = message => { questions.Add(message); return confirm; }
        };
        try
        {
            window.SelectedCategoryIndex = 1;
            window.Show();
            var remove = Find<Button>("settings.subjectModel.remove");
            var status = Find<TextBlock>("settings.subjectModel.status");
            T Find<T>(string id) where T : FrameworkElement => WpfTestHost.Descendants<T>(window).Single(e => AutomationProperties.GetAutomationId(e) == id);
            Assert.True(remove.IsVisible && !remove.IsEnabled);
            Assert.Equal("82 MB", status.Text);
            inUse = false;
            window.SimulateActivatedForTests();
            Assert.True(remove.IsEnabled);

            WpfTestHost.Click(remove);
            Assert.Equal((82_000_000, 1), (used, questions.Count));
            Assert.Contains("82 MB", questions[0]);
            (confirm, fails) = (true, true);
            WpfTestHost.Click(remove);
            Assert.Equal(Loc.Text("无法删除已下载的模型文件，请重试。"), status.Text);
            fails = false;
            window.ConfirmRemoveSubjectModels = _ => inUse = true;
            WpfTestHost.Click(remove);
            Assert.Equal(82_000_000, used);
            inUse = false;
            window.SimulateActivatedForTests();
            window.ConfirmRemoveSubjectModels = _ => true;
            WpfTestHost.Click(remove);
            Assert.Equal(0, used);
            Assert.False(remove.IsVisible);
        }
        finally
        {
            window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void FullStackOrSixteenLayersStopsWithoutWaitingAndSaysSo() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var fullText = Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。");

        // 1. 蒙版像素额度已满（与“选择物体”相同）：点击“选择主体”立即提示已达上限，不启动识别。
        var bigRaster = new LocalMaskRasterParams(2048, 2048, new string('A', 12));
        window.Settings.LocalMasks = new([
            new LocalMaskLayer(id: "r0", components: [new(LocalMaskComponentKind.Raster, id: "c0", raster: bigRaster)]),
            new LocalMaskLayer(id: "r1", components: [new(LocalMaskComponentKind.Raster, id: "c1", raster: bigRaster)])
        ]);
        window.RefreshControlsForTests();
        editor.Select();
        Assert.Empty(editor.Detections);
        Assert.Equal(SubjectMaskPhase.Idle, window.SubjectMaskForTests.Phase);
        Assert.Equal(fullText, window.SubjectMaskForTests.NoticeText());

        // 2. 识别进行中图层涨到 16 层且窗口正处于交互/对比状态（CanWrite == false）：结果到达后不再无限等待，立即结束并提示已满。
        window.Settings.LocalMasks = new(Enumerable.Range(0, LocalMaskLimits.MaxLayers - 1)
            .Select(i => new LocalMaskLayer(id: $"m{i}")));
        window.RefreshControlsForTests();
        editor.Select();
        Assert.Single(editor.Detections);
        Assert.Equal(SubjectMaskPhase.Detecting, window.SubjectMaskForTests.Phase);

        window.Settings.LocalMasks = new(Enumerable.Range(0, LocalMaskLimits.MaxLayers)
            .Select(i => new LocalMaskLayer(id: $"m{i}")));
        window.Interacting = true;
        window.RefreshControlsForTests();
        editor.Find();
        var clock = Stopwatch.StartNew();
        WpfTestHost.PumpUntil(() => window.SubjectMaskForTests.Phase == SubjectMaskPhase.Idle || clock.ElapsedMilliseconds > 1500);
        window.Interacting = false;
        Assert.Equal(SubjectMaskPhase.Idle, window.SubjectMaskForTests.Phase);
        Assert.Equal(LocalMaskLimits.MaxLayers, editor.Layers.Count);
        Assert.Equal(fullText, window.SubjectMaskForTests.NoticeText());
    });

    [StaTheory]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [InlineData(true)]
    [InlineData(false)]
    public void ASubjectThatStillFitsANearlyFullStackIsAdded(bool pixels) => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        static LocalMaskLayer Image(int i, int side, int characters) => new(id: $"r{i}",
            components: [new(LocalMaskComponentKind.Raster, id: $"c{i}", raster: new(side, side, new string('A', characters)))]);
        window.Settings.LocalMasks = pixels
            ? new([Image(0, 2048, 12), Image(1, 1600, 12), Image(2, 1200, 12)])
            : new([Image(0, 512, 260_000), Image(1, 512, 260_000), Image(2, 512, 120_000)]);
        window.RefreshControlsForTests();
        Assert.False(window.Settings.LocalMasks.HasRoomForObjectMask()); // 连最小的物体蒙版都不留余量了

        editor.Select();
        editor.Find();
        WpfTestHost.PumpUntil(() => window.SubjectMaskForTests.Phase == SubjectMaskPhase.Idle);
        Assert.Equal((4, ""), (editor.Layers.Count, window.SubjectMaskForTests.NoticeText()));
    });
}
