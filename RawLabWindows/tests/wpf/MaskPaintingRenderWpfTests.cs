using System.ComponentModel;
using System.Diagnostics;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Xunit;
using Xunit.Abstractions;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class MaskPaintingRenderWpfTests(ITestOutputHelper output)
{
    private sealed record PhotoRender(LocalMaskStackSettings Masks, bool Interactive);

    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-mask-paint-" + Guid.NewGuid().ToString("N"));
        private readonly List<PhotoRender> renders = [];
        internal readonly ManualResetEventSlim Gate = new(true);
        internal volatile bool RenderFails;
        internal readonly MainWindow Window;
        internal readonly string Photo;

        internal Editor()
        {
            Directory.CreateDirectory(root);
            Photo = Path.Combine(root, "photo.png");
            var image = Frame(240, 160);
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(image));
            using (var stream = File.Create(Photo)) encoder.Save(stream);
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1200, height: 800);
            Window.GpuMode.SelectedIndex = 1;
            var rendered = new RenderedImage(image, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 240, NativeHeight: 160);
            Window.RenderPreviewHook = (_, settings, _, _, interactive, _, _) =>
            {
                lock (renders) renders.Add(new(settings.LocalMasks, interactive));
                Thread.Sleep(20);
                Gate.Wait();
                if (RenderFails) throw new InvalidOperationException("render failed");
                return new PreviewFrame(rendered, rendered);
            };
            // 真实鼠标松开时会同步触发 LostMouseCapture；测试里没有真正的捕获，按同样的顺序触发。
            Window.ResultCanvas.ReleaseMouseCaptureOverride = () =>
                Window.ResultCanvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });
            Window.Show();
        }

        private static BitmapSource Frame(int width, int height)
        {
            var image = BitmapSource.Create(width, height, 96, 96, PixelFormats.Pbgra32, null,
                Enumerable.Repeat((byte)255, width * height * 4).ToArray(), width * 4);
            image.Freeze();
            return image;
        }

        internal void Settle() =>
            WpfTestHost.PumpUntil(() => Window.ExactReady && !Window.SchedulerBusy && !Window.PreviewResizeTimer.IsEnabled);

        internal void Pump(int milliseconds)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => clock.ElapsedMilliseconds >= milliseconds);
        }

        internal PhotoRender[] RendersDuring(Action edit)
        {
            lock (renders) renders.Clear();
            edit();
            Pump(60);
            Settle();
            lock (renders) return [.. renders];
        }

        internal void OpenWithBrushLayer()
        {
            Window.OpenFile(Photo);
            Settle();
            Window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
            Assert.Equal(EditorToolMode.LocalMasks, Window.ToolMode);
            Settle();
            Assert.Single(Window.Settings.LocalMasks.Layers);
        }

        internal void Paint(double y) => Drag(0.2, 0.6, y);

        internal void Drag(double from, double to, double y)
        {
            var end = PressAndMove(new(from, y), new(to, y));
            Assert.True(Window.ResultCanvas.HandleLocalUp(end));
        }

        // 停在松开鼠标之前，返回鼠标所在的画布位置。
        internal Point PressAndMove(Point from, Point to)
        {
            var bounds = Window.ResultCanvas.ImageBounds;
            Point At(double part) => new(
                bounds.X + bounds.Width * (from.X + (to.X - from.X) * part),
                bounds.Y + bounds.Height * (from.Y + (to.Y - from.Y) * part));
            Assert.True(Window.ResultCanvas.HandleLocalDown(At(0)));
            for (var i = 1; i <= 8; i++)
            {
                Window.ResultCanvas.HandleLocalMove(At(i / 8.0));
                Pump(5);
            }
            return At(1);
        }

        internal void PressEscape() => PressKey(Key.Escape);

        internal void PressKey(Key key, ModifierKeys modifiers = ModifierKeys.None)
        {
            var canvas = Window.ResultCanvas;
            Window.ModifierKeysOverrideForTests = modifiers;
            canvas.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(canvas)!, Environment.TickCount, key)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });
            Window.ModifierKeysOverrideForTests = null;
        }

        internal Guid? LastStep => Window.TransferSessionForTests.PhotoHistoryID(Photo, undo: true);

        // 没有未完的操作，设置、画布和已保存的调整都是这一份。
        internal void AssertSaved(LocalMaskStackSettings masks, SpotHealSettings spots, string step)
        {
            Assert.True(Window.EditGestureInstance == null && !Window.Interacting && !Window.ResultCanvas.LocalDragActive, step);
            Assert.True(masks.Equals(Window.Settings.LocalMasks) && spots.Equals(Window.Settings.SpotHeal), step);
            Assert.True(Window.SaveEditsForTests(), step);
            var stored = Window.EditStoreInstance!.ReadState(Photo).Edit!.Settings;
            Assert.True(masks.Equals(stored.LocalMasks) && spots.Equals(stored.SpotHeal ?? new()), step);
        }

        // 画布上红色蒙版区域在 (x, y) 处的不透明度；没有显示时为空。
        internal int? MaskAreaAt(double x, double y)
        {
            if (Window.ResultCanvas.MaskOverlayBitmapForTests is not { } area) return null;
            var pixel = new byte[4];
            new FormatConvertedBitmap(area, PixelFormats.Bgra32, null, 0).CopyPixels(
                new Int32Rect((int)(x * area.PixelWidth), (int)(y * area.PixelHeight), 1, 1), pixel, 4, 0);
            return pixel[3];
        }

        internal void SaveOutside(LocalMaskStackSettings masks)
        {
            var saved = Window.CurrentEditRecord!;
            new EditStore(Window.Paths.EditsDirectory).SaveState(saved.Identity,
                saved.Edit! with { Settings = saved.Edit.Settings with { LocalMasks = masks } });
            Window.HandleExternalEditsFileChangeForTests();
        }

        internal int Strokes => Window.Settings.LocalMasks.Layers.Sum(l => l.Components.Sum(c => c.Brush?.Strokes.Count ?? 0));

        internal LocalMaskStackSettings WithLayer(Func<LocalMaskLayer, LocalMaskLayer> edit) =>
            new([edit(Window.Settings.LocalMasks.Layers[0])]);

        internal LocalMaskStackSettings Exposed(double ev) => WithLayer(l => l.With(adjustments: new(ExposureEv: ev)));

        public void Dispose()
        {
            Gate.Set();
            Window.UpdateQuitApproved = true;
            Window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PaintingRendersThePhotoOnlyWhenTheLayerHasAnEffect() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenWithBrushLayer();
        PhotoRender[] Undo() => editor.RendersDuring(() => window.RunPhotoHistoryForTests(undo: true));
        PhotoRender[] Redo() => editor.RendersDuring(() => window.RunPhotoHistoryForTests(undo: false));
        void Save() => Assert.True(window.SaveEditsForTests());
        void AssertRendered(PhotoRender[] renders)
        {
            Assert.NotEmpty(renders);
            Assert.Equal(window.Settings.LocalMasks, renders[^1].Masks);
            Assert.False(renders[^1].Interactive);
        }

        // 图层还没有调整：照片不渲染，也不会挡住导出；保存和撤销照常。
        var exportStaysReady = false;
        var idle = editor.RendersDuring(() =>
        {
            editor.Paint(0.3);
            exportStaysReady = window.ExactReady && window.ExportPng.IsEnabled;
        });
        output.WriteLine($"photo renders for one stroke, layer without effect: {idle.Length}");
        Assert.Empty(idle);
        Assert.True(exportStaysReady);
        Assert.Equal(1, editor.Strokes);
        Save();
        Assert.Equal(window.Settings.LocalMasks,
            window.EditStoreInstance!.ReadState(editor.Photo).Edit!.Settings.LocalMasks);
        Assert.Empty(Undo());
        Assert.Equal(0, editor.Strokes);
        Assert.Empty(Redo());
        Assert.Equal(1, editor.Strokes);

        // 沿用的画面仍然可以取色：目标调整不能把它当成过期画面。
        window.SelectToolForTests(EditorAdjustmentTool.Hsl);
        window.SetHslTargetModeForTests(true, 0);
        window.BeginHslTargetForTests(new Point(0.5, 0.5));
        Assert.True(window.SchedulerBusy && window.HslTargetNotice != HslTargetAvailability.Stale);
        window.CancelHslTargetForTests();
        window.SetHslTargetModeForTests(false, 0);
        WpfTestHost.PumpUntil(() => !window.SchedulerBusy);
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Settle();

        // 之后打开调整，以及跨过有效果和没效果两种状态的撤销，都要渲染已画的笔触。
        AssertRendered(editor.RendersDuring(() => window.ApplyMaskStackEditForTests(editor.Exposed(1.5), commit: true)));
        Save();
        AssertRendered(Undo());
        AssertRendered(Redo());
        var active = editor.RendersDuring(() => editor.Paint(0.5));
        output.WriteLine($"photo renders for one stroke, layer with effect: {active.Length}");
        AssertRendered(active);
        AssertRendered(editor.RendersDuring(() =>
            window.ApplyMaskStackEditForTests(editor.WithLayer(l => l.With(enabled: false)), commit: true)));
        Assert.Empty(editor.RendersDuring(() => editor.Paint(0.7)));
        AssertRendered(editor.RendersDuring(() =>
            window.ApplyMaskStackEditForTests(editor.WithLayer(l => l.With(enabled: true)), commit: true)));
        Assert.Equal(3, editor.Strokes);

        // 撤销的那一步还改了别的参数时照常渲染。
        Save();
        editor.RendersDuring(() =>
        {
            window.Settings.Set(Parameter.Exposure, 0.4);
            window.MarkEditedForTests();
            window.ScheduleForTests();
        });
        Save();
        AssertRendered(Undo());

        // 滑杆拖到有效果再拖回零松手：最后留下的必须是正式渲染，不是拖动中的预览帧。
        window.ApplyMaskStackEditForTests(editor.Exposed(0), commit: true);
        editor.Settle();
        AssertRendered(editor.RendersDuring(() =>
        {
            window.ApplyMaskStackEditForTests(editor.Exposed(2), commit: false);
            window.ApplyMaskStackEditForTests(editor.Exposed(0), commit: false);
            window.ApplyMaskStackEditForTests(editor.Exposed(0), commit: true);
        }));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void MaskAreaShowsTheCurrentMasksWhenThePhotoIsNotRenderedAgain() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenWithBrushLayer();
        // 每次改动都会先清掉旧的区域，所以等到的一定是按改动后的蒙版画的。
        void AssertShown(string edit, Action change, Func<bool> shown)
        {
            var renders = editor.RendersDuring(change).Length;
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => shown() || clock.ElapsedMilliseconds > 5000);
            output.WriteLine($"{edit}: photo renders {renders}, mask area {(shown() ? "shown" : "missing")} after {clock.ElapsedMilliseconds} ms");
            Assert.True(renders == 0, edit);
            Assert.True(shown(), edit);
            Assert.True(window.SaveEditsForTests());
        }
        bool Painted(params double[] rows) => new[] { 0.3, 0.5, 0.7 }.All(y => editor.MaskAreaAt(0.4, y) is { } alpha && alpha > 0 == rows.Contains(y));

        AssertShown("first stroke", () => editor.Paint(0.3), () => Painted(0.3));
        var full = editor.MaskAreaAt(0.4, 0.3);
        AssertShown("second stroke", () => editor.Paint(0.7), () => Painted(0.3, 0.7));
        AssertShown("opacity", () =>
        {
            var opacity = WpfTestHost.Descendants<ParameterRow>(window.MaskEditor)
                .Single(row => AutomationProperties.GetAutomationId(row) == "mask.component.opacity");
            opacity.Number.Text = "50";
            Assert.True(opacity.Commit());
        }, () => Painted(0.3, 0.7) && editor.MaskAreaAt(0.4, 0.3) < full);
        AssertShown("rename", () => window.ApplyMaskStackEditForTests(editor.WithLayer(l => l.With(name: "Sky")), commit: true), () => Painted(0.3, 0.7));
        AssertShown("undo", () => { for (var i = 0; i < 3; i++) window.RunPhotoHistoryForTests(undo: true); }, () => Painted(0.3));
        AssertShown("redo", () => window.RunPhotoHistoryForTests(undo: false), () => Painted(0.3, 0.7));
        AssertShown("outside change", () => editor.SaveOutside(editor.WithLayer(l => l.With(components: [
            l.Components[0].With(brush: new LocalMaskBrushParams([
                new LocalMaskBrushStroke([new LocalMaskPoint(0.2, 0.5), new LocalMaskPoint(0.6, 0.5)], radius: 0.05)
            ]))
        ]))), () => Painted(0.5));

        // 撤销和重做增减了图层，选中的图层跟着换，区域和画笔都要落在新选中的图层上。
        AssertShown("new gradient layer", () => window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient), () => editor.MaskAreaAt(0.4, 0.5) != null);
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);
        AssertShown("gradient drag", () => editor.Drag(0.1, 0.9, 0.5), () => editor.MaskAreaAt(0.05, 0.5) > editor.MaskAreaAt(0.95, 0.5));
        AssertShown("cancelled gradient drag", () =>
        {
            editor.PressAndMove(new(0.9, 0.2), new(0.1, 0.2));
            editor.PressEscape();
        }, () => editor.MaskAreaAt(0.05, 0.5) > editor.MaskAreaAt(0.95, 0.5));
        AssertShown("undo the new layer", () => { for (var i = 0; i < 2; i++) window.RunPhotoHistoryForTests(undo: true); }, () => Painted(0.5));
        AssertShown("stroke after undo", () => editor.Paint(0.3), () => Painted(0.3, 0.5));
        while (window.Settings.LocalMasks.Layers.Count > 0) window.RunPhotoHistoryForTests(undo: true);
        Assert.Null(window.ResultCanvas.MaskOverlayBitmapForTests);
        AssertShown("redo the first layer", () => { for (var i = 0; i < 2; i++) window.RunPhotoHistoryForTests(undo: false); }, () => Painted(0.3));
        AssertShown("stroke after redo", () => editor.Paint(0.7), () => Painted(0.3, 0.7));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void SpotsAreSelectedWhenAddedAndStayWhereTheyAreDropped() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.OpenFile(editor.Photo);
        editor.Settle();
        window.ToggleSpotHealShortcut();
        Assert.Equal(EditorToolMode.SpotHeal, window.ToolMode);

        editor.Drag(0.2, 0.2, 0.3);
        editor.Drag(0.5, 0.5, 0.7);
        Assert.Equal(2, window.Settings.SpotHeal.Items.Count);
        Assert.Equal(1, window.SpotHealEditor.SelectedIndex);
        editor.Drag(0.5, 0.8, 0.7);
        Assert.Equal(2, window.Settings.SpotHeal.Items.Count);
        Assert.Equal(0.8, window.Settings.SpotHeal.Items[1].Target.X, 2);
        Assert.True(window.SaveEditsForTests());
        Assert.Equal(window.Settings.SpotHeal, window.EditStoreInstance!.ReadState(editor.Photo).Edit!.Settings.SpotHeal);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void EscapeOrALostCaptureDuringADragLeavesTheEditAsItWas() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var canvas = window.ResultCanvas;
        void AssertCancelled(string drag, double fromX, double fromY, double toX, double toY)
        {
            Assert.True(window.SaveEditsForTests());
            var masks = window.Settings.LocalMasks;
            var spots = window.Settings.SpotHeal;
            Guid? LastStep() => window.TransferSessionForTests.PhotoHistoryID(editor.Photo, undo: true);
            var lastStep = LastStep();
            void AssertUnchanged()
            {
                Assert.True(masks.Equals(window.Settings.LocalMasks) && spots.Equals(window.Settings.SpotHeal), drag);
                Assert.True(window.EditGestureInstance == null && !window.Interacting, drag);
            }
            foreach (var interrupt in new[] { editor.PressEscape, canvas.ReleaseMouseCaptureOverride! })
            {
                var end = editor.PressAndMove(new(fromX, fromY), new(toX, toY));
                interrupt();
                AssertUnchanged();
                canvas.HandleLocalMove(end);
                Assert.False(canvas.HandleLocalUp(end), drag);
                AssertUnchanged();
                Assert.True(window.SaveEditsForTests());
                var stored = window.EditStoreInstance!.ReadState(editor.Photo).Edit!.Settings;
                Assert.True(masks.Equals(stored.LocalMasks) && spots.Equals(stored.SpotHeal ?? new()), drag);
                Assert.True(lastStep == LastStep(), drag);
            }
        }

        editor.OpenWithBrushLayer();
        editor.Paint(0.3);
        AssertCancelled("stroke", 0.2, 0.5, 0.6, 0.5);
        var erase = WpfTestHost.Descendants<CheckBox>(window.MaskEditor).Single(box => Equals(box.Content, Loc.Text("擦除")));
        erase.IsChecked = true;
        AssertCancelled("erasing stroke", 0.2, 0.3, 0.6, 0.3);
        erase.IsChecked = false;

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient);
        AssertCancelled("linear start", 0.25, 0.5, 0.1, 0.2);
        AssertCancelled("linear end", 0.75, 0.5, 0.8, 0.8);
        AssertCancelled("linear move", 0.5, 0.5, 0.6, 0.7);
        AssertCancelled("new linear", 0.1, 0.1, 0.6, 0.2);

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
        AssertCancelled("radial center", 0.5, 0.5, 0.6, 0.6);
        AssertCancelled("radial radius x", 0.75, 0.5, 0.9, 0.5);
        AssertCancelled("radial radius y", 0.5, 0.75, 0.5, 0.9);
        AssertCancelled("radial rotation", 0.81, 0.5, 0.7, 0.7);

        window.ToggleSpotHealShortcut();
        Assert.Equal(EditorToolMode.SpotHeal, window.ToolMode);
        AssertCancelled("new spot", 0.2, 0.2, 0.4, 0.2);
        editor.Drag(0.3, 0.5, 0.6);
        AssertCancelled("spot", 0.3, 0.6, 0.3, 0.8);
        WpfTestHost.Descendants<ComboBox>(window.SpotHealEditor)
            .Single(box => AutomationProperties.GetAutomationId(box) == "spotHeal.sourceMode").SelectedIndex = (int)SpotHealSourceMode.Manual;
        var source = window.Settings.SpotHeal.Items[0].Source!.Value;
        AssertCancelled("spot source", source.X, source.Y, 0.7, 0.2);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ChangingTheToolOrTheSelectionDuringADragEndsItLikeEscape() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.OpenFile(editor.Photo);
        editor.Settle();
        var masks = new LocalMaskStackSettings([
            new LocalMaskLayer("sky", components: [new(LocalMaskComponentKind.LinearGradient, id: "linear"), new(LocalMaskComponentKind.RadialGradient, id: "radial")]),
            new LocalMaskLayer("face", components: [new(LocalMaskComponentKind.Brush, id: "brush")])]);
        var spots = new SpotHealSettings([new SpotHealItem(id: "first", target: new(0.3, 0.3)), new SpotHealItem(id: "second", target: new(0.7, 0.7))]);
        void AssertEnds(string name, EditorToolMode tool, int layer, int component, Point from, Point to, Action change)
        {
            window.SetInspectorExpansionModeForTests(InspectorExpansionMode.Exclusive);
            if (window.ToolMode != tool) editor.PressKey(tool == EditorToolMode.SpotHeal ? Key.Q : Key.K);
            Assert.Equal(tool, window.ToolMode);
            window.ApplyMaskStackEditForTests(masks, commit: true);
            window.ApplySpotHealEditForTests(spots, commit: true);
            if (tool == EditorToolMode.LocalMasks) window.MaskEditor.SelectLayerAndComponent(layer, component);
            editor.AssertSaved(masks, spots, name);
            var step = editor.LastStep;
            var end = editor.PressAndMove(from, to);
            change();
            window.ResultCanvas.HandleLocalMove(end);
            Assert.False(window.ResultCanvas.HandleLocalUp(end), name);
            editor.AssertSaved(masks, spots, name);
            Assert.True(step == editor.LastStep, name);
        }

        void ShiftM() => editor.PressKey(Key.M, ModifierKeys.Shift);
        foreach (var (name, change) in new (string, Action)[]
        {
            ("K", () => editor.PressKey(Key.K)), ("Shift+M", ShiftM), ("W", () => editor.PressKey(Key.W)), ("Q", () => editor.PressKey(Key.Q)),
            ("component", () => window.MaskEditor.SelectLayerAndComponent(0, 1)), ("layer", () => window.MaskEditor.SelectLayerAndComponent(1, 0)),
            ("quick presets", () => { window.ShowQuickPresets(); window.CloseQuickPresets(); }),
        })
        {
            AssertEnds("gradient, " + name, EditorToolMode.LocalMasks, 0, 0, new(0.75, 0.5), new(0.8, 0.8), change);
            AssertEnds("new gradient, " + name, EditorToolMode.LocalMasks, 0, 0, new(0.1, 0.1), new(0.4, 0.2), change);
        }
        AssertEnds("radial, M", EditorToolMode.LocalMasks, 0, 1, new(0.5, 0.5), new(0.6, 0.6), () => editor.PressKey(Key.M));
        AssertEnds("stroke, M", EditorToolMode.LocalMasks, 1, 0, new(0.2, 0.5), new(0.6, 0.5), () => editor.PressKey(Key.M));
        AssertEnds("stroke, W", EditorToolMode.LocalMasks, 1, 0, new(0.2, 0.5), new(0.6, 0.5), () => editor.PressKey(Key.W));
        foreach (var from in new[] { new Point(0.3, 0.3), new Point(0.2, 0.8) })
        {
            AssertEnds("spot, W", EditorToolMode.SpotHeal, 0, 0, from, new(0.5, 0.4), () => editor.PressKey(Key.W));
            AssertEnds("spot, K", EditorToolMode.SpotHeal, 0, 0, from, new(0.5, 0.4), () => editor.PressKey(Key.K));
        }
        AssertEnds("spot, other spot", EditorToolMode.SpotHeal, 0, 0, new(0.3, 0.3), new(0.5, 0.4), () => window.SpotHealEditor.SelectItem(1));

        // 快捷键没找到这种组件就新建图层；新图层照常保存，渐变退回原处，不能带着拖到一半的样子一起保存。
        editor.PressKey(Key.K);
        var linear = new LocalMaskStackSettings([new LocalMaskLayer("sky", components: [new(LocalMaskComponentKind.LinearGradient, id: "linear")])]);
        window.ApplyMaskStackEditForTests(linear, commit: true);
        var last = editor.PressAndMove(new(0.75, 0.5), new(0.8, 0.8));
        ShiftM();
        Assert.False(window.ResultCanvas.HandleLocalUp(last));
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);
        Assert.Equal(LocalMaskComponentKind.RadialGradient, window.MaskEditor.SelectedComponentKind);
        editor.AssertSaved(new([linear.Layers[0], window.Settings.LocalMasks.Layers[1]]), spots, "new layer");
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void UndoOrAnotherEditDuringADragNeverSplitsItOrMovesItToAnotherLayer() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var canvas = window.ResultCanvas;
        editor.OpenWithBrushLayer();
        var one = window.Settings.LocalMasks;
        var two = new LocalMaskStackSettings([one.Layers[0], new LocalMaskLayer("added", components: [new(LocalMaskComponentKind.Brush, id: "added")])]);
        Assert.True(window.SaveEditsForTests());
        window.ApplyMaskStackEditForTests(two, commit: true);
        window.MaskEditor.SelectLayerAndComponent(1, 0);
        Assert.True(window.SaveEditsForTests());

        // 和 Mac 一样，没松手时不能撤销；笔触留在起笔的图层上。
        var end = editor.PressAndMove(new(0.2, 0.5), new(0.6, 0.5));
        editor.PressKey(Key.Z, ModifierKeys.Control);
        Assert.True(canvas.HandleLocalUp(end));
        Assert.Equal([0, 1], window.Settings.LocalMasks.Layers.Select(layer => layer.Components[0].Brush?.Strokes.Count ?? 0));
        Assert.True(window.SaveEditsForTests());
        editor.PressKey(Key.Z, ModifierKeys.Control);
        editor.AssertSaved(two, new(), "undo after the stroke");

        // 外部更新拿走了正在画的图层，这一笔作废，不能落到剩下的图层上。
        window.MaskEditor.SelectLayerAndComponent(1, 0);
        end = editor.PressAndMove(new(0.2, 0.5), new(0.6, 0.5));
        editor.SaveOutside(one);
        Assert.False(canvas.HandleLocalUp(end));
        editor.AssertSaved(one, new(), "layer removed outside");

        // 拖动污点时按 ]：半径和位置一起保存成一步，按 Esc 一起撤回。
        editor.PressKey(Key.Q);
        editor.Drag(0.3, 0.3, 0.3);
        Assert.True(window.SaveEditsForTests());
        var spots = window.Settings.SpotHeal;
        var step = editor.LastStep;
        end = editor.PressAndMove(new(0.3, 0.3), new(0.5, 0.6));
        editor.PressKey(Key.OemCloseBrackets);
        Assert.NotEqual(spots.Items[0].Radius, window.Settings.SpotHeal.Items[0].Radius);
        editor.PressEscape();
        Assert.False(canvas.HandleLocalUp(end));
        editor.AssertSaved(one, spots, "bracket, then Escape");
        Assert.Equal(step, editor.LastStep);

        end = editor.PressAndMove(new(0.3, 0.3), new(0.5, 0.6));
        editor.PressKey(Key.OemCloseBrackets);
        Assert.True(canvas.HandleLocalUp(end));
        Assert.Equal(0.5, window.Settings.SpotHeal.Items[0].Target.X, 2);
        Assert.NotEqual(spots.Items[0].Radius, window.Settings.SpotHeal.Items[0].Radius);
        editor.AssertSaved(one, window.Settings.SpotHeal, "bracket, then release");
        editor.PressKey(Key.Z, ModifierKeys.Control);
        editor.AssertSaved(one, spots, "undo takes back both");
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void CancellingOrResettingMasksRendersThePhotoOnlyWhenItChanged() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenWithBrushLayer();
        foreach (var ev in new[] { 0.0, 1.0 })
        {
            var masks = new LocalMaskStackSettings([new LocalMaskLayer("sky",
                components: [new(LocalMaskComponentKind.LinearGradient, id: "linear")], adjustments: new(ExposureEv: ev))]);
            window.ApplyMaskStackEditForTests(masks, commit: true);
            editor.Settle();
            var escaped = editor.RendersDuring(() =>
            {
                editor.PressAndMove(new(0.75, 0.5), new(0.8, 0.8));
                editor.PressEscape();
            });
            Assert.Equal(masks, window.Settings.LocalMasks);
            Assert.True(window.ExportPng.IsEnabled);
            // 有效果时，屏幕上已经是移动过的渐变，必须再渲染一张正式的。
            if (ev == 0) Assert.Empty(escaped);
            else Assert.True(escaped[^1] is { Interactive: false } last && last.Masks.Equals(masks));

            var reset = editor.RendersDuring(() => window.RequestResetForTests(new(EditorResetKind.LocalMasks)));
            Assert.Empty(window.Settings.LocalMasks.Layers);
            Assert.True(window.ExportPng.IsEnabled);
            if (ev == 0) Assert.Empty(reset);
            else Assert.True(reset[^1] is { Interactive: false } && reset[^1].Masks.IsDefault);
        }

        // 上一次渲染失败，屏幕上那张不能用，没有效果的蒙版也要重新渲染。
        var idle = new LocalMaskStackSettings([new LocalMaskLayer("sky", components: [new(LocalMaskComponentKind.LinearGradient, id: "linear")])]);
        window.ApplyMaskStackEditForTests(idle, commit: true);
        editor.Settle();
        editor.RenderFails = true;
        window.ScheduleForTests();
        WpfTestHost.PumpUntil(() => !window.SchedulerBusy);
        Assert.False(window.ExactReady);
        editor.RenderFails = false;
        Assert.NotEmpty(editor.RendersDuring(() =>
        {
            editor.PressAndMove(new(0.75, 0.5), new(0.8, 0.8));
            editor.PressEscape();
        }));
        Assert.False(window.RenderFailed);

        // 取消的是曝光这样的参数，照片必须退回去。
        Assert.False(Assert.Single(editor.RendersDuring(() =>
        {
            window.BeginEditGestureForTests();
            window.Settings.Set(Parameter.Exposure, 0.7);
            window.CancelEditGestureForTests();
        })).Interactive);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void MaskChangeRendersAgainWhenTheLastRenderCannotBeUsed() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenWithBrushLayer();
        Assert.True(window.SaveEditsForTests());
        void AssertExportUnlocks()
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => window.ExactReady && !window.SchedulerBusy || clock.ElapsedMilliseconds > 5000);
            Assert.True(window.ExactReady && window.ExportPng.IsEnabled);
        }

        // 镜头草稿还在渲染时接受了只改蒙版的外部更新：草稿那一帧会被丢弃，不能拿它顶替。
        editor.Gate.Reset();
        window.BeginTransformForTests(TransformTool.Lens);
        editor.SaveOutside(editor.WithLayer(l => l.With(name: "Renamed outside")));
        Assert.True(window.HasActiveExternalReloadBannerForTests && window.SchedulerBusy);
        window.ReloadExternalUpdateForTests();
        editor.Gate.Set();
        AssertExportUnlocks();
        Assert.Equal("Renamed outside", window.Settings.LocalMasks.Layers[0].Name);

        // 上一次渲染失败了，再改一次蒙版就重试。
        editor.RenderFails = true;
        window.ScheduleForTests();
        WpfTestHost.PumpUntil(() => !window.SchedulerBusy);
        Assert.False(window.ExactReady);
        editor.RenderFails = false;
        window.ApplyMaskStackEditForTests(editor.WithLayer(l => l.With(name: "Sky")), commit: true);
        AssertExportUnlocks();
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DevelopingIndicatorIgnoresInteractionAndShortRenders() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        bool Shown() => window.BusyIndicator.Visibility == Visibility.Visible;
        string[] developing = [Loc.Text("正在显影…"), Loc.Text("正在生成交互预览…")];
        (int Bar, int Text) FlashesDuring(Action work)
        {
            int bar = 0, text = 0;
            var visibility = DependencyPropertyDescriptor.FromProperty(UIElement.VisibilityProperty, typeof(Grid));
            var status = DependencyPropertyDescriptor.FromProperty(TextBlock.TextProperty, typeof(TextBlock));
            EventHandler onBar = (_, _) => { if (Shown()) bar++; };
            EventHandler onStatus = (_, _) => { if (developing.Contains(window.Status.Text)) text++; };
            visibility.AddValueChanged(window.BusyIndicator, onBar);
            status.AddValueChanged(window.Status, onStatus);
            try { work(); }
            finally
            {
                visibility.RemoveValueChanged(window.BusyIndicator, onBar);
                status.RemoveValueChanged(window.Status, onStatus);
            }
            return (bar, text);
        }

        // 打开照片立即提示。
        editor.Gate.Reset();
        window.OpenFile(editor.Photo);
        Assert.True(Shown());
        editor.Gate.Set();
        editor.Settle();
        Assert.False(Shown());
        editor.OpenWithBrushLayer();
        window.ApplyMaskStackEditForTests(editor.Exposed(1.5), commit: true);
        editor.Settle();

        // 边改边渲染，以及随后很快完成的正式渲染，进度条和状态文字都不闪。
        var painting = FlashesDuring(() => { editor.Paint(0.4); editor.Settle(); editor.Paint(0.6); editor.Settle(); });
        output.WriteLine($"indicator flashes while painting two strokes: bar {painting.Bar}, status text {painting.Text}");
        var dragging = FlashesDuring(() =>
        {
            for (var i = 1; i <= 10; i++)
            {
                window.ApplyMaskStackEditForTests(editor.Exposed(1.5 + 0.1 * i), commit: false);
                editor.Pump(30);
            }
            window.ApplyMaskStackEditForTests(editor.Exposed(2.5), commit: true);
            editor.Settle();
        });
        output.WriteLine($"indicator flashes while dragging a slider: bar {dragging.Bar}, status text {dragging.Text}");
        Assert.Equal((0, 0), painting);
        Assert.Equal((0, 0), dragging);

        // 普通重渲染满约 350 毫秒才提示；导出按钮从头到尾看真实状态。
        void AssertShownOnlyAfterDelay(Action schedule)
        {
            var clock = Stopwatch.StartNew();
            schedule();
            Assert.False(Shown());
            Assert.True(window.SchedulerBusy);
            Assert.False(window.ExportPng.IsEnabled);
            WpfTestHost.PumpUntil(Shown);
            Assert.True(clock.ElapsedMilliseconds >= 340, clock.ElapsedMilliseconds.ToString());
            Assert.Equal(developing[0], window.Status.Text);
            Assert.False(window.ExportPng.IsEnabled);
            editor.Gate.Set();
            editor.Settle();
            Assert.False(Shown());
            Assert.True(window.ExportPng.IsEnabled);
        }
        editor.Gate.Reset();
        AssertShownOnlyAfterDelay(() => window.ScheduleForTests());

        // 拖动期间渲染再慢也不提示；松手后重新计时。
        editor.Gate.Reset();
        Assert.Equal((0, 0), FlashesDuring(() =>
        {
            for (var i = 1; i <= 12; i++)
            {
                window.ApplyMaskStackEditForTests(editor.Exposed(0.1 * i), commit: false);
                editor.Pump(50);
            }
        }));
        Assert.True(window.SchedulerBusy);
        AssertShownOnlyAfterDelay(() => window.ApplyMaskStackEditForTests(editor.Exposed(1.3), commit: true));
    });
}
