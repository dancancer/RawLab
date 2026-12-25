using System.Diagnostics;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

// 同时挂在 agent-hot-reload 下：托管检查只跑这一组打开编辑窗口的测试，窗口和画布之间的接线也要在那里验证。
[Collection("Wpf")]
public sealed class MaskDragWpfTests
{
    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-mask-drag-" + Guid.NewGuid().ToString("N"));
        internal readonly MainWindow Window;
        internal readonly string Photo;

        internal Editor()
        {
            Directory.CreateDirectory(root);
            Photo = Path.Combine(root, "photo.png");
            var image = BitmapSource.Create(240, 160, 96, 96, PixelFormats.Pbgra32, null,
                Enumerable.Repeat((byte)255, 240 * 160 * 4).ToArray(), 240 * 4);
            image.Freeze();
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(image));
            using (var stream = File.Create(Photo)) encoder.Save(stream);
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1200, height: 800);
            Window.GpuMode.SelectedIndex = 1;
            var rendered = new RenderedImage(image, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 240, NativeHeight: 160);
            Window.RenderPreviewHook = (_, _, _, _, _, _, _) => new PreviewFrame(rendered, rendered);
            // 真实鼠标松开时会同步触发 LostMouseCapture；测试里没有真正的捕获，按同样的顺序触发。
            Window.ResultCanvas.ReleaseMouseCaptureOverride = () =>
                Window.ResultCanvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });
            Window.Show();
            Window.OpenFile(Photo);
            WpfTestHost.PumpUntil(() => Window.ExactReady && !Window.SchedulerBusy);
        }

        private static void Pump(int milliseconds)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => clock.ElapsedMilliseconds >= milliseconds);
        }

        // 停在松开鼠标之前，返回鼠标所在的画布位置。
        internal Point PressAndMove(Point from, Point to)
        {
            var bounds = Window.ResultCanvas.ImageBounds;
            Point At(double part) => new(
                bounds.X + bounds.Width * (from.X + (to.X - from.X) * part),
                bounds.Y + bounds.Height * (from.Y + (to.Y - from.Y) * part));
            Assert.True(Window.ResultCanvas.HandleLocalDown(At(0)));
            for (var i = 1; i <= 4; i++)
            {
                Window.ResultCanvas.HandleLocalMove(At(i / 4.0));
                Pump(5);
            }
            return At(1);
        }

        internal void Drag(Point from, Point to) => Assert.True(Window.ResultCanvas.HandleLocalUp(PressAndMove(from, to)));

        internal void PressEscape()
        {
            var canvas = Window.ResultCanvas;
            canvas.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(canvas)!, Environment.TickCount, Key.Escape)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });
        }

        internal LocalMaskComponent Mask => Window.Settings.LocalMasks.Layers[^1].Components[0];

        // 没有未完的操作，当前的蒙版和污点已经写进编辑库。
        internal void AssertSaved(string step)
        {
            Assert.True(Window.EditGestureInstance == null && !Window.Interacting, step);
            Assert.True(Window.SaveEditsForTests(), step);
            var stored = Window.EditStoreInstance!.ReadState(Photo).Edit!.Settings;
            Assert.True(Window.Settings.LocalMasks.Equals(stored.LocalMasks ?? new()) && Window.Settings.SpotHeal.Equals(stored.SpotHeal ?? new()), step);
        }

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
    [Trait("Suite", "agent-hot-reload")]
    public void ReleasingTheMouseSavesTheGesture() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Drag(new(0.2, 0.3), new(0.6, 0.3));
        Assert.Single(editor.Mask.Brush!.Strokes);
        editor.AssertSaved("stroke");

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient);
        editor.Drag(new(0.75, 0.5), new(0.8, 0.8));
        Assert.Equal(0.8, editor.Mask.Linear!.End.Y, 2);
        editor.AssertSaved("linear gradient");

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
        editor.Drag(new(0.5, 0.5), new(0.6, 0.6));
        Assert.Equal(0.6, editor.Mask.Radial!.Center.X, 2);
        editor.AssertSaved("radial gradient");

        window.ToggleSpotHealShortcut();
        editor.Drag(new(0.2, 0.2), new(0.4, 0.2));
        Assert.Single(window.Settings.SpotHeal.Items);
        editor.AssertSaved("spot");
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void SpotsAreSelectedWhenAddedAndStayWhereTheyAreDropped() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.ToggleSpotHealShortcut();
        Assert.Equal(EditorToolMode.SpotHeal, window.ToolMode);

        editor.Drag(new(0.2, 0.3), new(0.2, 0.3));
        editor.Drag(new(0.5, 0.7), new(0.5, 0.7));
        Assert.Equal(2, window.Settings.SpotHeal.Items.Count);
        Assert.Equal(1, window.SpotHealEditor.SelectedIndex);
        editor.Drag(new(0.5, 0.7), new(0.8, 0.7));
        Assert.Equal(2, window.Settings.SpotHeal.Items.Count);
        Assert.Equal(0.8, window.Settings.SpotHeal.Items[1].Target.X, 2);
        editor.AssertSaved("moved spot");
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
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
            foreach (var interrupt in new[] { editor.PressEscape, canvas.ReleaseMouseCaptureOverride! })
            {
                var end = editor.PressAndMove(new(fromX, fromY), new(toX, toY));
                interrupt();
                canvas.HandleLocalMove(end);
                Assert.False(canvas.HandleLocalUp(end), drag);
                Assert.True(masks.Equals(window.Settings.LocalMasks) && spots.Equals(window.Settings.SpotHeal), drag);
                editor.AssertSaved(drag);
                Assert.True(lastStep == LastStep(), drag);
            }
        }

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
        editor.Drag(new(0.2, 0.3), new(0.6, 0.3));
        AssertCancelled("stroke", 0.2, 0.5, 0.6, 0.5);
        var erase = WpfTestHost.Descendants<CheckBox>(window.MaskEditor).Single(box => Equals(box.Content, Loc.Text("擦除")));
        erase.IsChecked = true;
        AssertCancelled("erasing stroke", 0.2, 0.3, 0.6, 0.3);
        erase.IsChecked = false;

        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient);
        AssertCancelled("linear end", 0.75, 0.5, 0.8, 0.8);
        AssertCancelled("linear move", 0.5, 0.5, 0.6, 0.7);
        AssertCancelled("new linear", 0.1, 0.1, 0.6, 0.2);
        window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
        AssertCancelled("radial center", 0.5, 0.5, 0.6, 0.6);

        window.ToggleSpotHealShortcut();
        AssertCancelled("new spot", 0.2, 0.2, 0.4, 0.2);
        editor.Drag(new(0.3, 0.6), new(0.5, 0.6));
        AssertCancelled("spot", 0.3, 0.6, 0.3, 0.8);
        WpfTestHost.Descendants<ComboBox>(window.SpotHealEditor)
            .Single(box => AutomationProperties.GetAutomationId(box) == "spotHeal.sourceMode").SelectedIndex = (int)SpotHealSourceMode.Manual;
        var source = window.Settings.SpotHeal.Items[0].Source!.Value;
        AssertCancelled("spot source", source.X, source.Y, 0.7, 0.2);
    });
}
