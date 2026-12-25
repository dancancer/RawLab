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
    private int previews, cancelled;

    private PhotoCanvas Canvas(LocalMaskComponent? mask = null, bool erase = false, SpotHealSettings? heal = null)
    {
        var canvas = new PhotoCanvas { Viewport = new Viewport() };
        canvas.SetImage(BitmapSource.Create(400, 200, 96, 96, PixelFormats.Gray8, null, new byte[400 * 200], 400), null);
        canvas.Measure(new Size(400, 200));
        canvas.Arrange(new Rect(0, 0, 400, 200));
        canvas.UpdateLayout();
        Show(canvas, mask == null ? LocalCanvasEditMode.SpotHeal : LocalCanvasEditMode.LocalMasks,
            mask == null ? new() : new([new LocalMaskLayer(components: [mask])]), 0, 0, heal ?? new(), 0, erase);
        // 没有桌面会话就拿不到真正的捕获；按 WPF 的顺序，在释放时同步触发 LostMouseCapture。
        canvas.ReleaseMouseCaptureOverride = () => LoseCapture(canvas);
        canvas.MaskStackChangedFromCanvas += (next, commit) => { if (commit) masks.Add(next.Layers[0].Components[0]); else previews++; };
        canvas.SpotHealChangedFromCanvas += (next, _, commit) => { if (commit) spots.Add(next); else previews++; };
        canvas.LocalDragCancelled += () => cancelled++;
        return canvas;
    }

    private static void Show(PhotoCanvas canvas, LocalCanvasEditMode mode, LocalMaskStackSettings masks, int layer, int component,
        SpotHealSettings heal, int spot, bool erase = false, double radius = 0.05) =>
        canvas.SetLocalOverlayState(mode, false, masks, layer, component, heal, spot, new(),
            radius, 50, 100, 100, erase, false, SpotHealMode.Heal, SpotHealSourceMode.Auto, 0.02, 50, 100);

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

    // 在 (x, y) 按下，再依次移动到偏离按下处若干像素的位置，最后在那里松开。
    private static void Press(PhotoCanvas canvas, double x, double y, params double[] offsets)
    {
        var at = new Point(canvas.ImageBounds.X + canvas.ImageBounds.Width * x, canvas.ImageBounds.Y + canvas.ImageBounds.Height * y);
        Assert.True(canvas.HandleLocalDown(at));
        foreach (var offset in offsets) canvas.HandleLocalMove(at + new Vector(offset, 0));
        Assert.True(canvas.HandleLocalUp(at + new Vector(offsets[^1], 0)));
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

    [StaFact]
    [Trait("Category", "Model")]
    public void ChangingTheToolOrTheTargetHalfwayCancelsTheGesture()
    {
        var other = new LocalMaskLayer(id: "other", components: [new(LocalMaskComponentKind.Brush, id: "other")]);
        var expected = 0;
        foreach (var kind in new[] { LocalMaskComponentKind.Brush, LocalMaskComponentKind.LinearGradient, LocalMaskComponentKind.RadialGradient })
        {
            var layer = new LocalMaskLayer(id: "layer", components: [Mask(kind), new(kind, id: "second")]);
            void During(Action<PhotoCanvas> change, bool cancels)
            {
                var canvas = Canvas(Mask(kind));
                Show(canvas, LocalCanvasEditMode.LocalMasks, new([layer, other]), 0, 0, new(), -1);
                var saved = masks.Count;
                Assert.Equal(!cancels, Drag(canvas, new(0.5, 0.5), new(0.7, 0.6), change));
                Assert.Equal(cancels ? ++expected : expected, cancelled);
                Assert.Equal(cancels ? saved : saved + 1, masks.Count);
            }
            During(canvas => Show(canvas, LocalCanvasEditMode.None, new([layer, other]), 0, 0, new(), -1), cancels: true);
            During(canvas => Show(canvas, LocalCanvasEditMode.SpotHeal, new([layer, other]), 0, 0, new(), -1), cancels: true);
            During(canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new([layer, other]), 1, 0, new(), -1), cancels: true);
            During(canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new([layer, other]), 0, 1, new(), -1), cancels: true);
            // 撤销或外部更新拿走了图层，同一个序号上换成了别的图层。
            During(canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new([other]), 0, 0, new(), -1), cancels: true);
            During(canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new([other, layer]), 0, 0, new(), -1), cancels: true);
            During(canvas => canvas.MaskRangeEyedropperEnabled = true, cancels: true);
            During(canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new([layer]), 0, 0, new(), -1, radius: 0.1), cancels: false);
        }

        var kept = new SpotHealItem(id: "kept", target: new(0.8, 0.8));
        var spot = OneSpot().Items[0];
        void DuringSpot(Point from, Action<PhotoCanvas> change, bool cancels)
        {
            var canvas = Canvas(heal: new([kept, spot]));
            var saved = spots.Count;
            Assert.Equal(!cancels, Drag(canvas, from, new(0.5, 0.6), change));
            Assert.Equal(cancels ? ++expected : expected, cancelled);
            Assert.Equal(cancels ? saved : saved + 1, spots.Count);
        }
        foreach (var from in new[] { new Point(0.3, 0.3), new Point(0.1, 0.5) })
        {
            DuringSpot(from, canvas => Show(canvas, LocalCanvasEditMode.None, new(), -1, -1, new([kept, spot]), 1), cancels: true);
            DuringSpot(from, canvas => Show(canvas, LocalCanvasEditMode.LocalMasks, new(), -1, -1, new([kept, spot]), 1), cancels: true);
        }
        DuringSpot(new(0.3, 0.3), canvas => Show(canvas, LocalCanvasEditMode.SpotHeal, new(), -1, -1, new([kept, spot]), 0), cancels: true);
        DuringSpot(new(0.3, 0.3), canvas => Show(canvas, LocalCanvasEditMode.SpotHeal, new(), -1, -1, new([kept]), 0), cancels: true);
        DuringSpot(new(0.3, 0.3), canvas => Show(canvas, LocalCanvasEditMode.SpotHeal, new(), -1, -1, new([spot]), 0), cancels: true);
        // 新污点还不属于任何污点，列表变了照样加进去。
        DuringSpot(new(0.1, 0.5), canvas => Show(canvas, LocalCanvasEditMode.SpotHeal, new(), -1, -1, new([kept]), 0), cancels: false);
        Assert.Equal(["kept", spots[^1].Items[1].Id], spots[^1].Items.Select(item => item.Id));
    }

    [StaFact]
    [Trait("Category", "Model")]
    public void PanelEditsAreMadeWithoutThePreviewOfTheCancelledGesture()
    {
        static LocalMaskStackSettings Stack(double endX) => new([
            new LocalMaskLayer(id: "sky", components: [new(LocalMaskComponentKind.LinearGradient, id: "linear", linear: new() { End = new(endX, 0.5) })])]);
        var panel = new MaskPanel();
        panel.Refresh(Stack(0.9), "photo", hdrEditing: false);
        LocalMaskStackSettings? committed = null;
        panel.SelectionChanging += () => panel.Refresh(Stack(0.75), "photo", hdrEditing: false);
        panel.StackChanged += (next, commit) => committed = commit ? next : null;
        panel.ActivateComponentKind(LocalMaskComponentKind.RadialGradient);
        Assert.Equal(2, committed!.Layers.Count);
        Assert.Equal(Stack(0.75).Layers[0], committed.Layers[0]);
    }

    [StaFact]
    [Trait("Category", "Model")]
    public void ClickingWithoutDraggingLeavesGradientsAndSpotsUnchanged()
    {
        // 空白处的单击，手抖 3 像素也还是单击；按在手柄边上不动，手柄不能跳到鼠标下面。
        Press(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), 0.1, 0.1, 0);
        Press(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), 0.1, 0.1, 1, 3);
        foreach (var x in new[] { 0.26, 0.51, 0.76 }) Press(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), x, 0.52, 0);
        foreach (var x in new[] { 0.51, 0.76, 0.82 }) Press(Canvas(Mask(LocalMaskComponentKind.RadialGradient)), x, 0.52, 0);
        foreach (var x in new[] { 0.31, 0.71 }) Press(Canvas(heal: ManualSpot()), x, 0.32, 0);
        Assert.Equal(0, previews);
        Assert.Empty(masks);
        Assert.Empty(spots);

        // 拖够 4 像素就开始画新渐变，再拖回来得到的短渐变也算数；手柄挪 1 像素就算拖动。
        Press(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), 0.1, 0.1, 2, 4, 1);
        Assert.Equal(2, previews);
        Assert.Equal(0.1, Assert.Single(masks).Linear!.Start.X, 3);
        Assert.Equal(0.1 + 1.0 / 400, masks[0].Linear!.End.X, 4);
        Press(Canvas(Mask(LocalMaskComponentKind.LinearGradient)), 0.75, 0.5, 1);
        Assert.Equal(0.75 + 1.0 / 400, masks[1].Linear!.End.X, 4);
    }

    [StaFact]
    [Trait("Category", "Model")]
    public void MovingADrawnSpotMovesTheHealedStroke()
    {
        static SpotHealSettings Drawn() => new([new SpotHealItem(id: "spot", shape: SpotHealShape.Stroke, target: new(0.3, 0.4),
            points: [new(0.3, 0.4), new(0.5, 0.3), new(0.7, 0.4)])]);
        void AssertMoved(Point to, params SpotHealPoint[] expected)
        {
            Assert.True(Drag(Canvas(heal: Drawn()), new(0.3, 0.4), to));
            var item = Assert.Single(spots[^1].Items);
            Assert.Equal(to.X, item.Target.X, 3);
            Assert.Equal(to.Y, item.Target.Y, 3);
            Assert.Equal(expected.Length, item.Points!.Count);
            for (var i = 0; i < expected.Length; i++)
            {
                Assert.Equal(expected[i].X, item.Points[i].X, 3);
                Assert.Equal(expected[i].Y, item.Points[i].Y, 3);
            }
        }

        AssertMoved(new(0.5, 0.7), new(0.5, 0.7), new(0.7, 0.6), new(0.9, 0.7));
        AssertMoved(new(0.6, 0.1), new(0.6, 0.1), new(0.8, 0), new(1, 0.1));
    }
}
