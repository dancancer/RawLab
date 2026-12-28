using System.IO;
using System.Reflection;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Automation.Provider;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed partial class ObjectSelectWpfTests
{
    private static Button TipButton(MainWindow window, string id) =>
        WpfTestHost.Descendants<Button>(window.ObjectPanTip).Single(b => AutomationProperties.GetAutomationId(b) == "mask.object.panTip." + id);

    private static CheckBox OverlaySwitch(MainWindow window) =>
        WpfTestHost.Descendants<CheckBox>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.showOverlay");

    private static void Invoke(Button button)
    {
        ((IInvokeProvider)UIElementAutomationPeer.CreatePeerForElement(button).GetPattern(PatternInterface.Invoke)).Invoke();
        Editor.Pump(30);
    }

    private static bool Space(MainWindow window, RoutedEvent routed, bool repeated = false)
    {
        var target = (UIElement)Keyboard.FocusedElement;
        var args = new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(target)!, Environment.TickCount, Key.Space) { RoutedEvent = routed };
        // WPF 只在自己的键盘处理里标记重复按键，没有公开的写法。
        if (repeated) typeof(KeyEventArgs).GetMethod("SetRepeat", BindingFlags.Instance | BindingFlags.NonPublic)!.Invoke(args, [true]);
        Assert.Equal(repeated, args.IsRepeat);
        window.ModifierKeysOverrideForTests = ModifierKeys.None;
        window.SpaceKeyHeldOverrideForTests = routed == Keyboard.PreviewKeyDownEvent;
        target.RaiseEvent(args);
        return args.Handled;
    }

    // 点一下控件，焦点按 WPF 自己的规则走。
    private static void ClickForFocus(UIElement control)
    {
        foreach (var routed in new[] { Mouse.MouseDownEvent, Mouse.MouseUpEvent })
            control.RaiseEvent(new MouseButtonEventArgs(Mouse.PrimaryDevice, Environment.TickCount, MouseButton.Left) { RoutedEvent = routed });
        if (control.IsMouseCaptured) control.ReleaseMouseCapture();
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void ZoomedPhotoMovesInTheObjectToolAndTheNextStepsLandRight() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var canvas = window.ResultCanvas;
        var pointer = new CanvasPointer(canvas);
        editor.OpenObjectTool();
        canvas.Viewport!.Magnify(3);
        window.UpdateLayout();
        var state = window.ObjectSelectStateForTests;
        var middle = new Point(canvas.ActualWidth / 2, canvas.ActualHeight / 2);

        void SpaceDrag(string when, Vector by)
        {
            var before = canvas.ImageBounds;
            var steps = state.Prompt;
            pointer.Move(middle);
            Assert.True(Space(window, Keyboard.PreviewKeyDownEvent), when);
            pointer.Drag(MouseButton.Left, middle, middle + by);
            Assert.True(Space(window, Keyboard.PreviewKeyUpEvent), when);
            Assert.False(canvas.SpacePanActive, when);
            Assert.True((canvas.ImageBounds.TopLeft - before.TopLeft - by).Length < 1e-6, when);
            Assert.Equal(before.Size, canvas.ImageBounds.Size);
            Assert.Same(steps, state.Prompt);
        }

        SpaceDrag("just opened", new(60, 40));

        // 点过开关后焦点留在开关上；空格移动照片，开关不变。
        var eye = OverlaySwitch(window);
        ClickForFocus(eye);
        Assert.True(eye.IsKeyboardFocused);
        var shown = eye.IsChecked;
        SpaceDrag("after the switch", new(-50, -30));
        Assert.Equal(shown, eye.IsChecked);

        // 指针不在照片上、或照片没有放大时，空格照常归开关。
        eye.Focus();
        pointer.Leave();
        Assert.False(Space(window, Keyboard.PreviewKeyDownEvent));
        // 空格先在别处按下、一直没松开，指针再移到照片上，仍然是开关的。
        pointer.Move(middle);
        Assert.False(Space(window, Keyboard.PreviewKeyDownEvent, repeated: true));
        Assert.False(canvas.SpacePanActive);
        canvas.Viewport.Fit();
        pointer.Move(middle);
        Assert.False(Space(window, Keyboard.PreviewKeyDownEvent));
        Assert.False(canvas.SpacePanActive);
        canvas.Viewport.Magnify(3);
        window.UpdateLayout();

        // 框和点跟着照片走，移动后画的框、点的点都落在看到的位置。
        void DragBox(double x0, double y0, double x1, double y1)
        {
            pointer.Drag(MouseButton.Left, editor.CanvasAt(x0, y0), editor.CanvasAt(x1, y1));
            var box = state.Prompt.Box!.Value;
            Assert.Equal(x0, box.X0, 4);
            Assert.Equal(y0, box.Y0, 4);
            Assert.Equal(x1, box.X1, 4);
            Assert.Equal(y1, box.Y1, 4);
        }
        DragBox(0.40, 0.42, 0.55, 0.58);
        WpfTestHost.PumpUntil(() => state.Selection != null && !state.IsFinding);
        pointer.Click(MouseButton.Left, editor.CanvasAt(0.45, 0.5));
        WpfTestHost.PumpUntil(() => state.Prompt.Points.Count == 1 && !state.IsFinding);

        var old = canvas.ImageBounds;
        pointer.Drag(MouseButton.Middle, middle, middle + new Vector(70, -45));
        Assert.True((canvas.ImageBounds.TopLeft - old.TopLeft - new Vector(70, -45)).Length < 1e-6);
        Assert.Single(state.Prompt.Points);
        SpaceDrag("with a point", new(20, 25));

        // 点在已有的点上会撤掉它，说明那个点随照片移到了新位置。
        pointer.Click(MouseButton.Left, editor.CanvasAt(0.45, 0.5));
        Assert.Empty(state.Prompt.Points);
        pointer.Click(MouseButton.Left, editor.CanvasAt(0.5, 0.48));
        var point = Assert.Single(state.Prompt.Points);
        Assert.Equal(0.5, point.X, 4);
        Assert.Equal(0.48, point.Y, 4);
        DragBox(0.45, 0.4, 0.6, 0.55);

        // 工具关了以后，空格又归按着焦点的控件。
        window.CancelObjectSelectForTests();
        eye.Focus();
        pointer.Move(middle);
        Assert.False(Space(window, Keyboard.PreviewKeyDownEvent));
    });

    // 提示里两种办法都说了，有人会一起用：照片停在移到的地方，不会因为松开空格又缩回去。
    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void SpaceTogetherWithTheMiddleButtonKeepsTheZoom() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();
        window.ResultCanvas.Viewport!.Magnify(3);
        window.SetComparisonMode(true, false);
        editor.Settle();
        foreach (var canvas in new[] { window.ResultCanvas, window.NeutralCanvas })
        {
            var pointer = new CanvasPointer(canvas);
            var middle = new Point(canvas.ActualWidth / 2, canvas.ActualHeight / 2);
            void Check(string when, Vector by, Action steps)
            {
                var before = canvas.ImageBounds;
                pointer.Move(middle);
                steps();
                Assert.False(canvas.SpacePanActive || canvas.MiddlePanActive, $"{canvas.Name} {when}");
                Assert.True(before.Size == canvas.ImageBounds.Size, $"{canvas.Name} {when}: zoomed from {before} to {canvas.ImageBounds}");
                Assert.True((canvas.ImageBounds.TopLeft - before.TopLeft - by).Length < 1e-6, $"{canvas.Name} {when}: moved to {canvas.ImageBounds}");
            }
            Check("middle drag while space is held", new(30, 20), () =>
            {
                Assert.True(Space(window, Keyboard.PreviewKeyDownEvent));
                pointer.Drag(MouseButton.Middle, middle, middle + new Vector(30, 20));
                Assert.True(Space(window, Keyboard.PreviewKeyUpEvent));
            });
            Check("space tapped during a middle drag", new(-30, -20), () =>
            {
                pointer.Down(MouseButton.Middle, middle);
                pointer.Move(middle - new Vector(15, 10));
                Assert.True(Space(window, Keyboard.PreviewKeyDownEvent));
                Assert.True(Space(window, Keyboard.PreviewKeyUpEvent));
                pointer.Move(middle - new Vector(30, 20));
                pointer.Up(MouseButton.Middle, middle - new Vector(30, 20));
            });
            pointer.Leave();
        }

        // 单独敲一下空格照旧切换缩放。
        var zoomed = window.ResultCanvas.ImageBounds.Size;
        Assert.True(Space(window, Keyboard.PreviewKeyDownEvent));
        Assert.True(Space(window, Keyboard.PreviewKeyUpEvent));
        Assert.NotEqual(zoomed, window.ResultCanvas.ImageBounds.Size);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void SpaceMovesThePhotoOverTheSecondCanvasToo() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var second = window.NeutralCanvas;
        editor.OpenObjectTool();
        window.ResultCanvas.Viewport!.Magnify(3);
        window.SetComparisonMode(true, false);
        editor.Settle();
        Assert.True(window.ObjectSelectStateForTests.IsOpen && second.IsVisible);
        var pointer = new CanvasPointer(second);
        var middle = new Point(second.ActualWidth / 2, second.ActualHeight / 2);
        var before = second.ImageBounds;
        var eye = OverlaySwitch(window);
        ClickForFocus(eye);
        var shown = eye.IsChecked;

        pointer.Move(middle);
        Assert.True(Space(window, Keyboard.PreviewKeyDownEvent));
        pointer.Drag(MouseButton.Left, middle, middle + new Vector(30, 20));
        Assert.True(Space(window, Keyboard.PreviewKeyUpEvent));
        Assert.True((second.ImageBounds.TopLeft - before.TopLeft - new Vector(30, 20)).Length < 1e-6);
        Assert.Equal(before.Size, second.ImageBounds.Size);
        Assert.Equal(shown, eye.IsChecked);

        eye.Focus();
        pointer.Leave();
        new CanvasPointer(window.ResultCanvas).Leave();  // 测试机的真实鼠标可能正停在另一张照片上
        Assert.True(eye.IsKeyboardFocused);
        Assert.False(Space(window, Keyboard.PreviewKeyDownEvent));
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void PanTipComesWithTheToolUntilItIsTurnedOff() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var tip = window.ObjectPanTip;
        Assert.False(tip.IsVisible);

        // 一打开就在，没有放大也在；不拿走键盘焦点。
        editor.OpenObjectTool();
        Assert.True(tip.IsVisible);
        Assert.False(window.ResultCanvas.Viewport!.IsZoomed);
        Assert.True(window.ResultCanvas.IsKeyboardFocused);
        Assert.Contains(WpfTestHost.Descendants<TextBlock>(tip), t => t.Text == Loc.Text("放大后想移动照片：按住空格键或鼠标中键拖动。"));

        // 关掉后这一次不再出现，下次打开又有。
        Invoke(TipButton(window, "close"));
        Assert.False(tip.IsVisible);
        Assert.True(window.ResultCanvas.IsKeyboardFocused);
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        window.RefreshControlsForTests();
        Assert.False(tip.IsVisible);
        window.CancelObjectSelectForTests();

        // 随工具一起消失：Esc、完成、换工具、换照片。
        editor.OpenObjectTool();
        Assert.True(tip.IsVisible);
        editor.Press(Key.Escape);
        Assert.False(tip.IsVisible);
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        Assert.True(tip.IsVisible);
        window.FinishObjectSelectForTests();
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen);
        Assert.False(tip.IsVisible);
        editor.OpenObjectTool();
        window.MaskEditor.ActivateComponentKind(LocalMaskComponentKind.LinearGradient);
        Assert.False(tip.IsVisible);
        Assert.True(window.SaveEditsForTests());
        editor.OpenObjectTool();
        editor.Open("b.png");
        Assert.False(tip.IsVisible);

        // 「不再提醒」以后，这台设备上不再出现；不写进照片的编辑记录，别的界面偏好改动不会把它冲掉。
        editor.OpenObjectTool();
        Assert.True(tip.IsVisible);
        var beforeSettings = window.Settings;
        Invoke(TipButton(window, "never"));
        Assert.Equal(beforeSettings, window.Settings);
        Assert.False(tip.IsVisible);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        window.CancelObjectSelectForTests();
        editor.OpenObjectTool();
        Assert.False(tip.IsVisible);
        var stored = new InspectorPreferenceStore(window.Paths.InspectorPreferencesPath);
        stored.SavePhotoMargins(true);
        stored.SaveMode(InspectorExpansionMode.MultiByType);

        using var restarted = new Editor();
        restarted.Window.InspectorPreferenceStoreInstance = new InspectorPreferenceStore(window.Paths.InspectorPreferencesPath);
        restarted.OpenObjectTool();
        Assert.False(restarted.Window.ObjectPanTip.IsVisible);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void PanTipWaitsForTheModel() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var state = window.ObjectSelectStateForTests;
        editor.Core.Directory = null;
        WpfTestHost.Click(editor.FindButton("mask.object.select"));
        WpfTestHost.PumpUntil(() => state.GetHint(slow: false) == ObjectSelectState.Hint.ModelMissing);
        Assert.False(window.ObjectPanTip.IsVisible);
        window.CancelObjectSelectForTests();

        editor.Core.Directory = "/model";
        editor.Core.OpenFailure = ObjectMaskFailure.DeviceMissing;
        WpfTestHost.Click(editor.FindButton("mask.object.select"));
        WpfTestHost.PumpUntil(() => state.Notice == ObjectSelectState.NoticeKind.DeviceMissing);
        Assert.False(window.ObjectPanTip.IsVisible);
        window.CancelObjectSelectForTests();

        editor.Core.OpenFailure = ObjectMaskFailure.Unsupported;
        WpfTestHost.Click(editor.FindButton("mask.object.select"));
        WpfTestHost.PumpUntil(() => !state.IsOpen);
        Assert.False(window.ObjectPanTip.IsVisible);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void PanTipStandsClearOfNoticesAndLetsClicksBesideItThrough() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.Width = window.MinWidth;
        editor.OpenObjectTool();
        editor.Press(Key.I);
        editor.Press(Key.G, ModifierKeys.Shift);
        window.UpdateLayout();
        var tip = window.ObjectPanTip;
        Rect Place(FrameworkElement element) => new(element.TranslatePoint(new Point(), window.PhotoArea), element.RenderSize);
        Assert.True(tip.IsVisible && window.InfoOverlay.IsVisible && window.InspectionOverlayChip.IsVisible);
        var card = Place(tip);
        Assert.True(new Rect(window.PhotoArea.RenderSize).Contains(card));
        foreach (var other in new FrameworkElement[] { window.InfoOverlay, window.InspectionOverlayChip })
            Assert.False(card.IntersectsWith(Place(other)), other.Name);

        // 提示左右、上下紧挨着的地方都还是照片画布。
        foreach (var beside in new[]
                 {
                     new Point(card.Left - 3, card.Top + card.Height / 2), new Point(card.Right + 3, card.Top + card.Height / 2),
                     new Point(card.Left + card.Width / 2, card.Bottom + 3), new Point(card.Left + card.Width / 2, card.Top - 3)
                 })
            Assert.Same(window.ResultCanvas, window.PhotoArea.InputHitTest(beside));
        Assert.NotSame(window.ResultCanvas, window.PhotoArea.InputHitTest(new Point(card.Left + 12, card.Top + card.Height / 2)));

        string Name(UIElement element) => UIElementAutomationPeer.CreatePeerForElement(element).GetName();
        Assert.Equal(Loc.Text("不再提醒"), Name(TipButton(window, "never")));
        Assert.Equal(Loc.Text("关闭提示"), Name(TipButton(window, "close")));
        // 点按钮或按 Tab 都不会把键盘焦点从照片上带走。
        Assert.False(TipButton(window, "never").Focusable);
        Assert.False(TipButton(window, "close").Focusable);

        // 单独出现时贴着上边缘。
        editor.Press(Key.G, ModifierKeys.Shift);
        while (window.InfoOverlay.IsVisible) editor.Press(Key.I);
        window.UpdateLayout();
        Assert.InRange(Place(tip).Top, 10, 24);
    });
}
