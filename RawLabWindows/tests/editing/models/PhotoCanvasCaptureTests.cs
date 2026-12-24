using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
public sealed class PhotoCanvasCaptureTests
{
    private readonly List<LocalMaskComponent> masks = [];
    private readonly List<SpotHealSettings> spots = [];
    private int cancelled;

    private PhotoCanvas Canvas(LocalMaskComponent? mask = null, bool erase = false, SpotHealSettings? heal = null)
    {
        var canvas = new PhotoCanvas { Viewport = new Viewport() };
        canvas.SetImage(BitmapSource.Create(400, 200, 96, 96, PixelFormats.Gray8, null, new byte[400 * 200], 400), null);
        canvas.Measure(new Size(400, 200));
        canvas.Arrange(new Rect(0, 0, 400, 200));
        canvas.UpdateLayout();
        canvas.SetLocalOverlayState(mask == null ? LocalCanvasEditMode.SpotHeal : LocalCanvasEditMode.LocalMasks, false,
            mask == null ? new() : new([new LocalMaskLayer(components: [mask])]), 0, 0, heal ?? new(), 0, new(),
            0.05, 50, 100, 100, erase, false, SpotHealMode.Heal, SpotHealSourceMode.Auto, 0.02, 50, 100);
        // 没有桌面会话就拿不到真正的捕获；按 WPF 的顺序，在释放时同步触发 LostMouseCapture。
        canvas.ReleaseMouseCaptureOverride = () => LoseCapture(canvas);
        canvas.MaskStackChangedFromCanvas += (next, commit) => { if (commit) masks.Add(next.Layers[0].Components[0]); };
        canvas.SpotHealChangedFromCanvas += (next, _, commit) => { if (commit) spots.Add(next); };
        canvas.LocalDragCancelled += () => cancelled++;
        return canvas;
    }

    private static void LoseCapture(PhotoCanvas canvas) =>
        canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });

    private static bool Drag(PhotoCanvas canvas, Point from, Point to, Action<PhotoCanvas>? interrupt = null)
    {
        var bounds = canvas.ImageBounds;
        Point At(double part) => new(
            bounds.X + bounds.Width * (from.X + (to.X - from.X) * part),
            bounds.Y + bounds.Height * (from.Y + (to.Y - from.Y) * part));
        Assert.True(canvas.HandleLocalDown(At(0)));
        for (var i = 1; i <= 4; i++) canvas.HandleLocalMove(At(i / 4.0));
        interrupt?.Invoke(canvas);
        return canvas.HandleLocalUp(At(1));
    }

    private static LocalMaskComponent Mask(LocalMaskComponentKind kind) => new(kind, id: "mask");
    private static SpotHealSettings OneSpot() => new([new SpotHealItem(id: "spot", target: new(0.3, 0.3))]);
    private static SpotHealSettings ManualSpot() =>
        new([new SpotHealItem(id: "spot", sourceMode: SpotHealSourceMode.Manual, target: new(0.3, 0.3), source: new(0.7, 0.3))]);

    [StaFact]
    [Trait("Category", "Model")]
    public void ReleasingTheMouseKeepsTheGesture()
    {
        foreach (var erase in new[] { false, true })
        {
            Assert.True(Drag(Canvas(Mask(LocalMaskComponentKind.Brush), erase), new(0.2, 0.5), new(0.6, 0.5)));
            var stroke = Assert.Single(masks[^1].Brush!.Strokes);
            Assert.Equal(erase, stroke.Erase);
            Assert.Equal(0.2, stroke.Points[0].X, 3);
            Assert.Equal(0.6, stroke.Points[^1].X, 3);
        }

        Assert.True(Drag(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), new(0.1, 0.1), new(0.4, 0.2)));
        Assert.Equal(0.1, masks[^1].Linear!.Start.X, 3);
        Assert.Equal(0.4, masks[^1].Linear!.End.X, 3);
        Assert.True(Drag(Canvas(Mask(LocalMaskComponentKind.RadialGradient)), new(0.5, 0.5), new(0.4, 0.3)));
        Assert.Equal(0.4, masks[^1].Radial!.Center.X, 3);
        Assert.Equal(4, masks.Count);

        Assert.True(Drag(Canvas(), new(0.3, 0.3), new(0.3, 0.3)));
        Assert.Equal(SpotHealShape.Circle, Assert.Single(spots[^1].Items).Shape);
        Assert.True(Drag(Canvas(), new(0.3, 0.3), new(0.7, 0.3)));
        Assert.Equal(SpotHealShape.Stroke, Assert.Single(spots[^1].Items).Shape);
        Assert.True(Drag(Canvas(heal: OneSpot()), new(0.3, 0.3), new(0.6, 0.3)));
        Assert.Equal(0.6, Assert.Single(spots[^1].Items).Target.X, 3);
        Assert.Equal(3, spots.Count);
        Assert.Equal(0, cancelled);
    }

    [StaFact]
    [Trait("Category", "Model")]
    public void LosingTheCaptureHalfwayCancelsTheGesture()
    {
        var expected = 0;
        foreach (var interrupt in new Action<PhotoCanvas>[] { LoseCapture, canvas => Assert.True(canvas.CancelLocalDrag()) })
        {
            foreach (var kind in new[] { LocalMaskComponentKind.Brush, LocalMaskComponentKind.LinearGradient, LocalMaskComponentKind.RadialGradient })
                Assert.False(Drag(Canvas(Mask(kind)), new(0.5, 0.5), new(0.7, 0.6), interrupt));
            Assert.False(Drag(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), new(0.1, 0.1), new(0.4, 0.2), interrupt));
            Assert.False(Drag(Canvas(), new(0.3, 0.3), new(0.7, 0.3), interrupt));
            Assert.False(Drag(Canvas(heal: OneSpot()), new(0.3, 0.3), new(0.6, 0.3), interrupt));
            Assert.False(Drag(Canvas(heal: ManualSpot()), new(0.7, 0.3), new(0.6, 0.6), interrupt));
            // 窗口靠这个通知撤回已经预览的改动，每次拖动只通知一次。
            Assert.Equal(expected += 7, cancelled);
        }
        Assert.Empty(masks);
        Assert.Empty(spots);
        Assert.False(Canvas(Mask(LocalMaskComponentKind.Brush)).CancelLocalDrag());
        Assert.Equal(expected, cancelled);
    }
}
