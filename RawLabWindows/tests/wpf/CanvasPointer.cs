using System.Windows;
using System.Windows.Input;

namespace RawLab.Windows.Tests;

/// <summary>把鼠标事件直接交给画布，走它真正的事件处理；不碰系统鼠标。</summary>
internal sealed class CanvasPointer
{
    private readonly PhotoCanvas canvas;
    private Point at;

    internal CanvasPointer(PhotoCanvas canvas)
    {
        this.canvas = canvas;
        canvas.PointerPositionOverrideForTests = _ => at;
        // 释放捕获时 WPF 同步触发 LostMouseCapture；没有桌面会话拿不到捕获时，按同样的顺序触发。
        canvas.ReleaseMouseCaptureOverride = () =>
        {
            if (canvas.IsMouseCaptured) canvas.ReleaseMouseCapture();
            else LoseCapture();
        };
    }

    internal void Down(MouseButton button, Point point) => Button(Mouse.MouseDownEvent, button, point);
    internal void Up(MouseButton button, Point point) => Button(Mouse.MouseUpEvent, button, point);
    internal void Move(Point point)
    {
        at = point;
        canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, Environment.TickCount) { RoutedEvent = Mouse.MouseMoveEvent });
    }
    internal void Wheel(int delta) =>
        canvas.RaiseEvent(new MouseWheelEventArgs(Mouse.PrimaryDevice, Environment.TickCount, delta) { RoutedEvent = Mouse.MouseWheelEvent });
    internal void Leave() =>
        canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, Environment.TickCount) { RoutedEvent = Mouse.MouseLeaveEvent });
    internal void LoseCapture() =>
        canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, Environment.TickCount) { RoutedEvent = Mouse.LostMouseCaptureEvent });

    internal void Click(MouseButton button, Point point)
    {
        Down(button, point);
        Up(button, point);
    }

    internal void Drag(MouseButton button, Point from, Point to)
    {
        Down(button, from);
        for (var i = 1; i <= 4; i++) Move(from + (to - from) * (i / 4.0));
        Up(button, to);
    }

    private void Button(RoutedEvent routed, MouseButton button, Point point)
    {
        at = point;
        canvas.RaiseEvent(new MouseButtonEventArgs(Mouse.PrimaryDevice, Environment.TickCount, button) { RoutedEvent = routed });
    }
}
