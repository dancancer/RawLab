using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
public sealed class PhotoCanvasPanTests
{
    private static readonly Point Center = new(200, 100);
    private readonly List<string> events = [];

    private (PhotoCanvas Canvas, CanvasPointer Pointer) Canvas(string mode)
    {
        var canvas = new PhotoCanvas { Viewport = new Viewport() };
        canvas.SetImage(BitmapSource.Create(400, 200, 96, 96, PixelFormats.Gray8, null, new byte[400 * 200], 400), null);
        canvas.Measure(new Size(400, 200));
        canvas.Arrange(new Rect(0, 0, 400, 200));
        canvas.UpdateLayout();
        canvas.Viewport.Magnify(3);

        void Local(LocalCanvasEditMode local, LocalMaskComponentKind? kind)
        {
            LocalMaskStackSettings masks = kind is { } k ? new([new LocalMaskLayer(components: [new LocalMaskComponent(k, id: "mask")])]) : new();
            canvas.SetLocalOverlayState(local, false, masks, 0, 0, new(), 0, new(),
                0.05, 50, 100, 100, false, false, SpotHealMode.Heal, SpotHealSourceMode.Auto, 0.02, 50, 100);
        }
        switch (mode)
        {
            case "object": canvas.SetObjectSelectState(true, ObjectPrompt.Empty); break;
            case "brush": Local(LocalCanvasEditMode.LocalMasks, LocalMaskComponentKind.Brush); break;
            case "linear": Local(LocalCanvasEditMode.LocalMasks, LocalMaskComponentKind.LinearGradient); break;
            case "radial": Local(LocalCanvasEditMode.LocalMasks, LocalMaskComponentKind.RadialGradient); break;
            case "heal": Local(LocalCanvasEditMode.SpotHeal, null); break;
            case "eyedropper": canvas.MaskRangeEyedropperEnabled = true; break;
            case "white balance": canvas.WbProbeEnabled = true; break;
            case "point color": canvas.PointColorProbeEnabled = true; break;
            case "target": canvas.HslTargetEnabled = true; break;
            case "pin": canvas.InspectionPinMode = true; break;
        }

        canvas.ObjectSelectBoxDrawn += _ => events.Add("box");
        canvas.ObjectSelectClicked += (_, _, _) => events.Add("point");
        canvas.MaskStackChangedFromCanvas += (_, commit) => events.Add(commit ? "mask" : "mask preview");
        canvas.SpotHealChangedFromCanvas += (_, _, _) => events.Add("spot");
        canvas.SpotSelectionChangedFromCanvas += _ => events.Add("spot selection");
        canvas.LocalDragCancelled += () => events.Add("cancelled");
        canvas.MaskRangeEyedropperClicked += _ => events.Add("range");
        canvas.MaskRangeEyedropperRejected += () => events.Add("range rejected");
        canvas.WbProbeClicked += _ => events.Add("white balance");
        canvas.WbProbeRejected += () => events.Add("white balance rejected");
        canvas.PointColorProbeClicked += _ => events.Add("point color");
        canvas.PointColorProbeRejected += () => events.Add("point color rejected");
        canvas.HslTargetStarted += _ => events.Add("target");
        canvas.HslTargetRejected += () => events.Add("target rejected");
        canvas.InspectionPinRequested += _ => events.Add("pin");
        return (canvas, new CanvasPointer(canvas));
    }

    [StaTheory]
    [InlineData("plain")]
    [InlineData("object")]
    [InlineData("brush")]
    [InlineData("linear")]
    [InlineData("radial")]
    [InlineData("heal")]
    [InlineData("eyedropper")]
    [InlineData("white balance")]
    [InlineData("point color")]
    [InlineData("target")]
    [InlineData("pin")]
    [Trait("Category", "Model")]
    public void MiddleButtonOnlyMovesThePhoto(string mode)
    {
        var (canvas, pointer) = Canvas(mode);
        pointer.Move(Center);
        var cursor = canvas.Cursor;
        var before = canvas.ImageBounds;

        // 只按一下什么都不做：不缩放、不结束正在看的调整前、不取消目标调整。
        void Unwanted() => events.Add("ended something");
        canvas.HoldEnded += Unwanted;
        canvas.HslTargetCancelled += Unwanted;
        pointer.Click(MouseButton.Middle, Center);
        canvas.HoldEnded -= Unwanted;
        canvas.HslTargetCancelled -= Unwanted;
        Assert.Equal(before, canvas.ImageBounds);
        Assert.Empty(events);

        pointer.Down(MouseButton.Middle, Center);
        Assert.True(canvas.MiddlePanActive);
        Assert.Same(PhotoCanvas.ClosedHandCursor, canvas.Cursor);
        pointer.Move(Center + new Vector(30, 10));
        pointer.Move(Center + new Vector(60, 25));
        Assert.Same(PhotoCanvas.ClosedHandCursor, canvas.Cursor);
        pointer.Up(MouseButton.Middle, Center + new Vector(60, 25));
        Assert.False(canvas.MiddlePanActive);
        Assert.Same(cursor, canvas.Cursor);
        Assert.Equal(before.X + 60, canvas.ImageBounds.X, 6);
        Assert.Equal(before.Y + 25, canvas.ImageBounds.Y, 6);
        Assert.Equal(before.Size, canvas.ImageBounds.Size);

        // 松开以后再移动指针，照片不跟着走。
        var after = canvas.ImageBounds;
        pointer.Move(Center);
        Assert.Equal(after, canvas.ImageBounds);
        Assert.Empty(events);
    }

    [StaFact]
    [Trait("Category", "Model")]
    public void MiddleButtonDoesNothingDuringALeftDrag()
    {
        var (canvas, pointer) = Canvas("brush");
        var before = canvas.ImageBounds;
        pointer.Down(MouseButton.Left, Center);
        pointer.Move(Center + new Vector(20, 0));
        pointer.Down(MouseButton.Middle, Center + new Vector(20, 0));
        Assert.False(canvas.MiddlePanActive);
        pointer.Move(Center + new Vector(60, 0));
        pointer.Up(MouseButton.Middle, Center + new Vector(60, 0));
        Assert.True(canvas.LocalDragActive);
        pointer.Up(MouseButton.Left, Center + new Vector(60, 0));
        Assert.Equal(before, canvas.ImageBounds);
        Assert.Equal(["mask"], events);

        // 空格拖动和普通的左键拖动也一样，各走各的。
        foreach (var space in new[] { true, false })
        {
            (canvas, pointer) = Canvas("plain");
            before = canvas.ImageBounds;
            canvas.SetSpacePanActive(space);
            pointer.Down(MouseButton.Left, Center);
            pointer.Move(Center + new Vector(20, 0));
            pointer.Click(MouseButton.Middle, Center + new Vector(20, 0));
            Assert.False(canvas.MiddlePanActive);
            pointer.Move(Center + new Vector(50, 0));
            Assert.Equal(before.X + 50, canvas.ImageBounds.X, 6);
            pointer.Up(MouseButton.Left, Center + new Vector(50, 0));
        }
    }

    [StaTheory]
    [InlineData("object")]
    [InlineData("brush")]
    [InlineData("heal")]
    [InlineData("white balance")]
    [InlineData("plain")]
    [Trait("Category", "Model")]
    public void LeftButtonAndWheelDoNothingDuringAMiddleDrag(string mode)
    {
        var (canvas, pointer) = Canvas(mode);
        var before = canvas.ImageBounds;
        pointer.Down(MouseButton.Middle, Center);
        pointer.Move(Center + new Vector(20, 0));
        pointer.Drag(MouseButton.Left, Center + new Vector(20, 0), Center + new Vector(40, 0));
        pointer.Wheel(120);
        Assert.True(canvas.MiddlePanActive);
        pointer.Down(MouseButton.Left, Center + new Vector(40, 0));
        pointer.Move(Center + new Vector(60, 0));
        pointer.Up(MouseButton.Middle, Center + new Vector(60, 0));
        // 左键比中键晚松开，也不算一次点击。
        pointer.Move(Center + new Vector(80, 0));
        pointer.Up(MouseButton.Left, Center + new Vector(80, 0));
        Assert.Equal(before.X + 60, canvas.ImageBounds.X, 6);
        Assert.Equal(before.Size, canvas.ImageBounds.Size);
        Assert.Empty(events);
    }

    [StaTheory]
    [InlineData("lost capture")]
    [InlineData("lost focus")]
    [InlineData("right button")]
    [InlineData("window left")]
    [Trait("Category", "Model")]
    public void InterruptedMiddleDragEndsCleanly(string interruption)
    {
        var (canvas, pointer) = Canvas("object");
        pointer.Move(Center);
        var cursor = canvas.Cursor;
        pointer.Down(MouseButton.Middle, Center);
        pointer.Move(Center + new Vector(20, 0));
        switch (interruption)
        {
            case "lost capture": pointer.LoseCapture(); break;
            case "lost focus":
                canvas.RaiseEvent(new KeyboardFocusChangedEventArgs(Keyboard.PrimaryDevice, Environment.TickCount, canvas, null)
                { RoutedEvent = UIElement.LostKeyboardFocusEvent });
                break;
            case "right button": pointer.Down(MouseButton.Right, Center + new Vector(20, 0)); break;
            case "window left": canvas.CancelPointer(); break;
        }
        Assert.False(canvas.MiddlePanActive);
        Assert.Same(cursor, canvas.Cursor);

        var stopped = canvas.ImageBounds;
        pointer.Move(Center + new Vector(60, 30));
        pointer.Up(MouseButton.Middle, Center + new Vector(60, 30));
        Assert.Equal(stopped, canvas.ImageBounds);
        Assert.Empty(events);

        // 接着画框照常。
        pointer.Drag(MouseButton.Left, Center - new Vector(40, 40), Center + new Vector(40, 40));
        Assert.Equal(stopped, canvas.ImageBounds);
        Assert.Equal(["box"], events);
    }
}
