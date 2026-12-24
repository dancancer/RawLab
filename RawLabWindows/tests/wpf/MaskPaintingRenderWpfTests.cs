using System.ComponentModel;
using System.Diagnostics;
using System.Windows;
using System.Windows.Controls;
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
                return new PreviewFrame(rendered, rendered);
            };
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

        internal void Paint(double y)
        {
            var bounds = Window.ResultCanvas.ImageBounds;
            Point At(double x) => new(bounds.X + bounds.Width * x, bounds.Y + bounds.Height * y);
            Assert.True(Window.ResultCanvas.HandleLocalDown(At(0.2)));
            for (var i = 1; i <= 8; i++)
            {
                Window.ResultCanvas.HandleLocalMove(At(0.2 + 0.05 * i));
                Pump(5);
            }
            Assert.True(Window.ResultCanvas.HandleLocalUp(At(0.6)));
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
