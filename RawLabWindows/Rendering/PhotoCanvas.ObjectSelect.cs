using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public sealed partial class PhotoCanvas
{
    // 与 Mac 版 ObjectSelectCanvas 一致的手势阈值（单位：WPF 逻辑像素）。
    private const double ObjectSelectClickDistance = 4.0;
    private const double ObjectSelectMinimumBoxSide = 24.0;
    private const double ObjectSelectPointHitRadius = 12.0;

    private sealed class ObjectSelectDragState(Point start)
    {
        internal Point Start { get; } = start;
        internal Point End { get; set; } = start;
        /// <summary>离开过起点后就不再算单击。</summary>
        internal bool Moved { get; set; }
    }

    private bool objectSelectActive;
    private ObjectPrompt objectSelectPrompt = ObjectPrompt.Empty;
    private BitmapSource? objectSelectOverlayBitmap;
    private ObjectSelectDragState? objectSelectDrag;

    internal bool ObjectSelectActive => objectSelectActive;
    internal bool ObjectSelectDragActive => objectSelectDrag != null;
    internal BitmapSource? ObjectSelectOverlayBitmapForTests => objectSelectOverlayBitmap;

    internal event Action<ObjectBox>? ObjectSelectBoxDrawn;
    internal event Action<double, double, int?>? ObjectSelectClicked;

    internal void SetObjectSelectState(bool active, ObjectPrompt prompt)
    {
        var activeChanged = objectSelectActive != active;
        objectSelectActive = active;
        objectSelectPrompt = prompt;
        if (!active)
        {
            if (objectSelectDrag != null)
            {
                objectSelectDrag = null;
                ReleasePointerCapture();
            }
            objectSelectOverlayBitmap = null;
        }
        else if (activeChanged)
        {
            pendingZoomClick = false;
            CancelHold();
            CancelLocalDrag();
            if (!GeometryEditing) UpdateCanvasCursor(lastHoverCanvasPoint);
        }
        DrawMaskOverlayVisual();
        DrawLocalOverlay();
    }

    internal void SetObjectSelectOverlayBitmap(BitmapSource? bitmap)
    {
        if (ReferenceEquals(objectSelectOverlayBitmap, bitmap)) return;
        objectSelectOverlayBitmap = bitmap;
        DrawMaskOverlayVisual();
    }

    /// <summary>
    /// 单独取消物体框选拖动，绝不走 CancelLocalDrag：后者会发 LocalDragCancelled 撤销正在进行的滑块调整。
    /// </summary>
    internal bool CancelObjectSelectDrag()
    {
        if (objectSelectDrag == null) return false;
        objectSelectDrag = null;
        ReleasePointerCapture();
        DrawLocalOverlay();
        return true;
    }

    private bool HandleObjectSelectDown(Point point)
    {
        if (!objectSelectActive) return false;
        // 从照片外面开始拖也算：贴着照片边的物体需要这样才能圈完整。
        objectSelectDrag = new ObjectSelectDragState(point);
        CaptureMouse();
        DrawLocalOverlay();
        return true;
    }

    private bool HandleObjectSelectMove(Point point)
    {
        if (objectSelectDrag is not { } drag) return false;
        UpdateObjectSelectDrag(drag, point);
        DrawLocalOverlay();
        return true;
    }

    private bool HandleObjectSelectUp(Point point)
    {
        if (objectSelectDrag is not { } drag) return false;
        UpdateObjectSelectDrag(drag, point);
        // 释放鼠标捕获会同步触发 LostMouseCapture；先结束拖动再释放，避免把刚画完的框当成中断清掉。
        objectSelectDrag = null;
        ReleasePointerCapture();
        DrawLocalOverlay();

        if (drag.Moved)
        {
            if (!TryClipObjectSelectBox(drag, out var box) ||
                Math.Min(box.Width, box.Height) < ObjectSelectMinimumBoxSide)
                return true;

            Span<Point> corners =
            [
                new Point(box.Left, box.Top),
                new Point(box.Right, box.Top),
                new Point(box.Right, box.Bottom),
                new Point(box.Left, box.Bottom)
            ];
            double minX = double.PositiveInfinity, minY = double.PositiveInfinity;
            double maxX = double.NegativeInfinity, maxY = double.NegativeInfinity;
            for (var i = 0; i < corners.Length; i++)
            {
                var src = CanvasToSourceNorm(corners[i]);
                if (!double.IsFinite(src.SrcX) || !double.IsFinite(src.SrcY)) return true;
                minX = Math.Min(minX, src.SrcX);
                minY = Math.Min(minY, src.SrcY);
                maxX = Math.Max(maxX, src.SrcX);
                maxY = Math.Max(maxY, src.SrcY);
            }
            ObjectSelectBoxDrawn?.Invoke(new ObjectBox(minX, minY, maxX, maxY));
            return true;
        }

        if (!ImageBounds.Contains(drag.Start)) return true;
        var clicked = CanvasToSourceNorm(drag.Start);
        if (!double.IsFinite(clicked.SrcX) || !double.IsFinite(clicked.SrcY)) return true;

        int? hit = null;
        var bestDistance = ObjectSelectPointHitRadius;
        for (var i = 0; i < objectSelectPrompt.Points.Count; i++)
        {
            var pt = objectSelectPrompt.Points[i];
            var view = SourceNormToCanvas(pt.X, pt.Y);
            var distance = (view - drag.Start).Length;
            if (distance <= bestDistance)
            {
                bestDistance = distance;
                hit = i;
            }
        }
        ObjectSelectClicked?.Invoke(clicked.SrcX, clicked.SrcY, hit);
        return true;
    }

    private static void UpdateObjectSelectDrag(ObjectSelectDragState drag, Point point)
    {
        drag.End = point;
        if ((point - drag.Start).Length >= ObjectSelectClickDistance)
            drag.Moved = true;
    }

    private bool TryClipObjectSelectBox(ObjectSelectDragState drag, out Rect clipped)
    {
        var raw = new Rect(
            Math.Min(drag.Start.X, drag.End.X),
            Math.Min(drag.Start.Y, drag.End.Y),
            Math.Abs(drag.End.X - drag.Start.X),
            Math.Abs(drag.End.Y - drag.Start.Y));
        raw.Intersect(ImageBounds);
        if (raw.IsEmpty || raw.Width <= 0 || raw.Height <= 0)
        {
            clipped = Rect.Empty;
            return false;
        }
        clipped = raw;
        return true;
    }

    private void DrawObjectSelectOverlay(DrawingContext dc)
    {
        dc.PushClip(new RectangleGeometry(ImageBounds));
        try
        {
            if (objectSelectDrag is { Moved: true } drag)
            {
                if (TryClipObjectSelectBox(drag, out var box))
                {
                    DrawObjectSelectQuad(dc, [
                        new Point(box.Left, box.Top),
                        new Point(box.Right, box.Top),
                        new Point(box.Right, box.Bottom),
                        new Point(box.Left, box.Bottom)
                    ]);
                }
            }
            else if (objectSelectPrompt.Box is { } box)
            {
                DrawObjectSelectQuad(dc, [
                    SourceNormToCanvas(box.X0, box.Y0),
                    SourceNormToCanvas(box.X1, box.Y0),
                    SourceNormToCanvas(box.X1, box.Y1),
                    SourceNormToCanvas(box.X0, box.Y1)
                ]);
            }

            foreach (var point in objectSelectPrompt.Points)
                DrawObjectSelectPoint(dc, SourceNormToCanvas(point.X, point.Y), point.Add);
        }
        finally
        {
            dc.Pop();
        }
    }

    private static void DrawObjectSelectQuad(DrawingContext dc, ReadOnlySpan<Point> corners)
    {
        if (corners.Length != 4) return;
        var geo = new StreamGeometry();
        using (var ctx = geo.Open())
        {
            ctx.BeginFigure(corners[0], isFilled: false, isClosed: true);
            ctx.LineTo(corners[1], isStroked: true, isSmoothJoin: false);
            ctx.LineTo(corners[2], isStroked: true, isSmoothJoin: false);
            ctx.LineTo(corners[3], isStroked: true, isSmoothJoin: false);
        }
        geo.Freeze();
        var shadowPen = new Pen(new SolidColorBrush(Color.FromArgb(153, 0, 0, 0)), 3.0);
        var whitePen = new Pen(Brushes.White, 1.5);
        dc.DrawGeometry(null, shadowPen, geo);
        dc.DrawGeometry(null, whitePen, geo);
    }

    private static void DrawObjectSelectPoint(DrawingContext dc, Point center, bool add)
    {
        var fill = add ? Brushes.White : Brushes.Black;
        var ink = add ? Brushes.Black : Brushes.White;
        dc.DrawEllipse(fill, new Pen(ink, 1.5), center, 8.0, 8.0);
        dc.DrawRectangle(ink, null, new Rect(center.X - 4.5, center.Y - 1.0, 9.0, 2.0));
        if (add) dc.DrawRectangle(ink, null, new Rect(center.X - 1.0, center.Y - 4.5, 2.0, 9.0));
    }
}
