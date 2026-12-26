using System.Windows;
using System.Windows.Input;

namespace RawLab.Windows;

public sealed partial class PhotoCanvas
{
    // WPF 没有自带抓紧的手形指针。
    private static readonly Lazy<Cursor> ClosedHand = new(() =>
    {
        using var stream = Application.GetResourceStream(new Uri("/RawLab;component/Resources/Cursors/ClosedHand.cur", UriKind.Relative)).Stream;
        return new Cursor(stream, scaleWithDpi: true);
    });

    /// <summary>正在移动照片时按住的键：按住空格用左键，或者直接用中键。</summary>
    private MouseButton? panButton;
    private Point? pointerPoint;

    internal static Cursor ClosedHandCursor => ClosedHand.Value;
    internal bool MiddlePanActive => panButton == MouseButton.Middle;
    /// <summary>指针就在照片上，没有隔着按钮或提示。</summary>
    internal bool PointerOverPhoto => pointerPoint is { } point && VisibleImageBounds.Contains(point);
    internal Func<MouseEventArgs, Point>? PointerPositionOverrideForTests { get; set; }

    private bool LeftDragActive =>
        drag != null || draggingDivider || hslPointerOrigin != null || objectSelectDrag != null || localDragKind != LocalDragKind.None;

    private Point PositionOf(MouseEventArgs e) => PointerPositionOverrideForTests?.Invoke(e) ?? e.GetPosition(this);

    private void BeginPan(MouseButton button, Point point)
    {
        pressOrigin = point;
        drag = point;
        panning = false;
        panButton = button;
        CaptureMouse();
        UpdateCanvasCursor(point);
        DrawLocalOverlay();
    }

    private void MovePan(Point point)
    {
        localHoverCanvasPoint = lastHoverCanvasPoint;
        HandleInspectionMove(point);
        if (drag is not { } last) return;
        panning |= Math.Abs(point.X - pressOrigin.X) > SystemParameters.MinimumHorizontalDragDistance ||
                   Math.Abs(point.Y - pressOrigin.Y) > SystemParameters.MinimumVerticalDragDistance;
        if (!panning) return;
        if (panButton == MouseButton.Left) SpacePanDragged?.Invoke();
        if (Viewport?.IsZoomed == true) Viewport.Move(point - last, ImageBounds.Size);
        drag = point;
    }

    private void HandlePanButtonDown(object sender, MouseButtonEventArgs e)
    {
        // 左键有自己的处理。别的键会打开菜单，先把这次移动收好。
        if (e.ChangedButton == MouseButton.Left) return;
        if (e.ChangedButton != MouseButton.Middle)
        {
            EndMiddlePan();
            return;
        }
        if (panButton == null && image != null && !GeometryEditing && !LeftDragActive && e.LeftButton == MouseButtonState.Released)
            BeginPan(MouseButton.Middle, PositionOf(e));
        e.Handled = true;
    }

    private void HandlePanButtonUp(object sender, MouseButtonEventArgs e)
    {
        if (e.ChangedButton != MouseButton.Middle) return;
        EndMiddlePan();
        e.Handled = true;
    }

    private void EndMiddlePan()
    {
        if (!MiddlePanActive) return;
        ReleasePointerCapture();
        ResetMiddlePan();
    }

    // 中键拖动期间没有别的操作。只收自己的状态，不走 CancelPointer，否则没移动的一下中键也会取消目标调整、结束查看调整前。
    private bool ResetMiddlePan()
    {
        if (!MiddlePanActive) return false;
        panButton = null;
        drag = null;
        panning = false;
        UpdateCanvasCursor(lastHoverCanvasPoint);
        DrawLocalOverlay();
        return true;
    }
}
