using System.Globalization;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed partial class PhotoCanvas
{
    private readonly DrawingVisual inspectionDrawing = new();
    private bool inspectionMonitorEnabled;
    private bool inspectionPinMode;
    private bool pendingInspectionPin;
    private bool inspectionOverlayActive;
    private bool isNeutralOrReferencePane;
    private IReadOnlyList<(int Index, double X, double Y, bool Selected)> inspectionMarkers = [];
    private Point? inspectionLivePoint;
    private FocusPointProjection? focusPointProjection;

    public event Action<Point?>? InspectionHoverChanged;
    public event Action<Point>? InspectionPinRequested;
    public event Action<int, bool>? InspectionAnchorTapped;
    public Func<Point, bool>? InspectionAllowed { get; set; }

    public bool InspectionMonitorEnabled
    {
        get => inspectionMonitorEnabled;
        set
        {
            if (inspectionMonitorEnabled == value) return;
            inspectionMonitorEnabled = value;
            UpdateInspectionCursor();
            DrawInspectionAnchors();
        }
    }

    public bool InspectionPinMode
    {
        get => inspectionPinMode;
        set
        {
            if (inspectionPinMode == value) return;
            inspectionPinMode = value;
            UpdateInspectionCursor();
        }
    }

    public bool InspectionOverlayActive
    {
        get => inspectionOverlayActive;
        set
        {
            if (inspectionOverlayActive == value) return;
            inspectionOverlayActive = value;
            DrawInspectionAnchors();
        }
    }

    public bool IsNeutralOrReferencePane
    {
        get => isNeutralOrReferencePane;
        set
        {
            if (isNeutralOrReferencePane == value) return;
            isNeutralOrReferencePane = value;
            DrawInspectionAnchors();
        }
    }

    internal FocusPointProjection? FocusPointProjectionForTests => focusPointProjection;
    internal DrawingGroup? InspectionDrawingForTests => VisualTreeHelper.GetDrawing(inspectionDrawing);

    public void SetFocusPointProjection(FocusPointProjection? projection)
    {
        if (focusPointProjection == projection) return;
        focusPointProjection = projection;
        DrawInspectionAnchors();
    }

    private bool ShouldDrawFocusPoint() =>
        !isNeutralOrReferencePane &&
        !showingBefore &&
        !comparisonEnabled &&
        !GeometryEditing &&
        !inspectionOverlayActive &&
        image != null &&
        !ImageBounds.IsEmpty &&
        ImageBounds.Width > 0 &&
        ImageBounds.Height > 0 &&
        focusPointProjection is { Visible: true };

    public void SetInspectionMarkers(IReadOnlyList<(int Index, double X, double Y, bool Selected)> markers)
    {
        inspectionMarkers = markers;
        DrawInspectionAnchors();
    }

    internal Point? InspectionLivePointForTests => inspectionLivePoint;

    public void SetInspectionLivePoint(Point? normPoint)
    {
        Point? normalized = normPoint is { } p && double.IsFinite(p.X) && double.IsFinite(p.Y)
            ? new Point(Math.Clamp(p.X, 0.0, 1.0), Math.Clamp(p.Y, 0.0, 1.0))
            : null;
        if (inspectionLivePoint == normalized) return;
        inspectionLivePoint = normalized;
        DrawInspectionAnchors();
    }

    private void UpdateInspectionCursor()
    {
        if (!GeometryEditing)
            UpdateCanvasCursor(lastHoverCanvasPoint);
    }

    private bool HandleInspectionMove(Point point)
    {
        if (HslTargetEnabled || GeometryEditing || panning || draggingDivider ||
            image == null || ImageBounds.Width <= 0 || ImageBounds.Height <= 0 ||
            !VisibleImageBounds.Contains(point) ||
            (InspectionAllowed != null && !InspectionAllowed(point)))
        {
            InspectionHoverChanged?.Invoke(null);
            return false;
        }
        var normX = Math.Clamp((point.X - ImageBounds.X) / ImageBounds.Width, 0.0, 1.0);
        var normY = Math.Clamp((point.Y - ImageBounds.Y) / ImageBounds.Height, 0.0, 1.0);
        InspectionHoverChanged?.Invoke(new Point(normX, normY));
        return false;
    }

    private bool CanPinAt(Point point) =>
        !HslTargetEnabled && !WbProbeEnabled && !PointColorProbeEnabled && !GeometryEditing && !draggingDivider && image != null &&
        ImageBounds.Width > 0 && ImageBounds.Height > 0 &&
        (inspectionPinMode || Keyboard.Modifiers == ModifierKeys.Alt) &&
        VisibleImageBounds.Contains(point) &&
        (InspectionAllowed == null || InspectionAllowed(point));

    internal int? HitTestInspectionMarkerIndex(Point point)
    {
        if (GeometryEditing || inspectionOverlayActive || image == null || ImageBounds.IsEmpty)
            return null;
        foreach (var marker in inspectionMarkers)
        {
            var cx = ImageBounds.X + marker.X * ImageBounds.Width;
            var cy = ImageBounds.Y + marker.Y * ImageBounds.Height;
            var dx = point.X - cx;
            var dy = point.Y - cy;
            if (dx * dx + dy * dy <= 14.0 * 14.0)
                return marker.Index;
        }
        return null;
    }

    private void BeginPendingInspectionPin(Point point)
    {
        var canTapAnchor = !HslTargetEnabled && !WbProbeEnabled && !PointColorProbeEnabled &&
                           !MaskRangeEyedropperEnabled && localEditMode == LocalCanvasEditMode.None &&
                           HitTestInspectionMarkerIndex(point) != null;
        pendingInspectionPin = CanPinAt(point) || canTapAnchor;
    }

    private void CommitInspectionPin(Point point)
    {
        if (HitTestInspectionMarkerIndex(point) is { } markerIndex &&
            !HslTargetEnabled && !WbProbeEnabled && !PointColorProbeEnabled && !MaskRangeEyedropperEnabled)
        {
            InspectionAnchorTapped?.Invoke(markerIndex, Keyboard.Modifiers == ModifierKeys.Alt);
            return;
        }
        if (!CanPinAt(point)) return;
        var normX = Math.Clamp((point.X - ImageBounds.X) / ImageBounds.Width, 0.0, 1.0);
        var normY = Math.Clamp((point.Y - ImageBounds.Y) / ImageBounds.Height, 0.0, 1.0);
        InspectionPinRequested?.Invoke(new Point(normX, normY));
    }

    internal IEnumerable<Rect> ActiveMarkerBounds()
    {
        if (!GeometryEditing && !inspectionOverlayActive && image != null && !ImageBounds.IsEmpty)
        {
            foreach (var marker in inspectionMarkers)
            {
                yield return new Rect(
                    ImageBounds.X + marker.X * ImageBounds.Width - 13,
                    ImageBounds.Y + marker.Y * ImageBounds.Height - 13,
                    26,
                    26);
            }
        }
        if (HslTargetEnabled && hslTargetPoint is { } tp && !ImageBounds.IsEmpty && !VisibleImageBounds.IsEmpty)
        {
            var rect = new Rect(
                ImageBounds.X + tp.X * ImageBounds.Width - 14,
                ImageBounds.Y + tp.Y * ImageBounds.Height - 14,
                28,
                28);
            rect.Intersect(VisibleImageBounds);
            if (!rect.IsEmpty) yield return rect;
        }
        if (ShouldDrawFocusPoint() && focusPointProjection is { } fp && !VisibleImageBounds.IsEmpty)
        {
            var cx = ImageBounds.X + fp.NormX * ImageBounds.Width;
            var cy = ImageBounds.Y + fp.NormY * ImageBounds.Height;
            if (double.IsFinite(cx) && double.IsFinite(cy))
            {
                Rect fpRect;
                if (fp.HasBox && fp.NormWidth > 0 && fp.NormHeight > 0)
                {
                    var w = Math.Max(14.0, fp.NormWidth * ImageBounds.Width);
                    var h = Math.Max(14.0, fp.NormHeight * ImageBounds.Height);
                    fpRect = new Rect(cx - w * 0.5 - 3.0, cy - h * 0.5 - 3.0, w + 6.0, h + 6.0);
                }
                else
                {
                    fpRect = new Rect(cx - 14.0, cy - 14.0, 28.0, 28.0);
                }
                fpRect.Intersect(VisibleImageBounds);
                if (!fpRect.IsEmpty) yield return fpRect;
            }
        }
    }

    private static readonly SolidColorBrush InspectionReticleHaloBrush = CreateFrozenInspectionBrush(Color.FromArgb(216, 0, 0, 0));
    private static readonly SolidColorBrush InspectionReticleStrokeBrush = CreateFrozenInspectionBrush(Color.FromRgb(255, 214, 10));
    private static readonly Pen InspectionReticleHaloPen = CreateFrozenInspectionPen(InspectionReticleHaloBrush, 3.0);
    private static readonly Pen InspectionReticleStrokePen = CreateFrozenInspectionPen(InspectionReticleStrokeBrush, 1.4);

    // Distinct AF green (#3DEB73) matching Mac 2B, visually separated from yellow (#FFD60A) live-sampling reticle.
    private static readonly SolidColorBrush FocusPointHaloBrush = CreateFrozenInspectionBrush(Color.FromArgb(184, 0, 0, 0));
    private static readonly SolidColorBrush FocusPointStrokeBrush = CreateFrozenInspectionBrush(Color.FromRgb(61, 235, 115));
    private static readonly SolidColorBrush FocusPointBoxStrokeBrush = CreateFrozenInspectionBrush(Color.FromArgb(166, 61, 235, 115));
    private static readonly Pen FocusPointBoxHaloPen = CreateFrozenInspectionPen(FocusPointHaloBrush, 2.5, PenLineCap.Square);
    private static readonly Pen FocusPointBoxStrokePen = CreateFrozenInspectionPen(FocusPointBoxStrokeBrush, 1.0, PenLineCap.Square);
    private static readonly Pen FocusPointBracketHaloPen = CreateFrozenInspectionPen(FocusPointHaloBrush, 3.5, PenLineCap.Round);
    private static readonly Pen FocusPointBracketStrokePen = CreateFrozenInspectionPen(FocusPointStrokeBrush, 1.75, PenLineCap.Round);

    private static SolidColorBrush CreateFrozenInspectionBrush(Color color)
    {
        var brush = new SolidColorBrush(color);
        brush.Freeze();
        return brush;
    }

    private static Pen CreateFrozenInspectionPen(Brush brush, double thickness, PenLineCap cap = PenLineCap.Round)
    {
        var pen = new Pen(brush, thickness)
        {
            StartLineCap = cap,
            EndLineCap = cap
        };
        pen.Freeze();
        return pen;
    }

    private static StreamGeometry BuildFocusBracketsGeometry(Rect rect, double leg, double cx, double cy, double crossHalf)
    {
        var geometry = new StreamGeometry();
        using (var ctx = geometry.Open())
        {
            // Top-left
            ctx.BeginFigure(new Point(rect.Left, rect.Top + leg), false, false);
            ctx.LineTo(new Point(rect.Left, rect.Top), true, false);
            ctx.LineTo(new Point(rect.Left + leg, rect.Top), true, false);
            // Top-right
            ctx.BeginFigure(new Point(rect.Right - leg, rect.Top), false, false);
            ctx.LineTo(new Point(rect.Right, rect.Top), true, false);
            ctx.LineTo(new Point(rect.Right, rect.Top + leg), true, false);
            // Bottom-right
            ctx.BeginFigure(new Point(rect.Right, rect.Bottom - leg), false, false);
            ctx.LineTo(new Point(rect.Right, rect.Bottom), true, false);
            ctx.LineTo(new Point(rect.Right - leg, rect.Bottom), true, false);
            // Bottom-left
            ctx.BeginFigure(new Point(rect.Left + leg, rect.Bottom), false, false);
            ctx.LineTo(new Point(rect.Left, rect.Bottom), true, false);
            ctx.LineTo(new Point(rect.Left, rect.Bottom - leg), true, false);
            // Center crosshair
            ctx.BeginFigure(new Point(cx - crossHalf, cy), false, false);
            ctx.LineTo(new Point(cx + crossHalf, cy), true, false);
            ctx.BeginFigure(new Point(cx, cy - crossHalf), false, false);
            ctx.LineTo(new Point(cx, cy + crossHalf), true, false);
        }
        geometry.Freeze();
        return geometry;
    }

    private void DrawFocusPointOverlay(DrawingContext dc)
    {
        if (!ShouldDrawFocusPoint() || focusPointProjection is not { } fp)
            return;

        var cx = ImageBounds.X + fp.NormX * ImageBounds.Width;
        var cy = ImageBounds.Y + fp.NormY * ImageBounds.Height;
        if (!double.IsFinite(cx) || !double.IsFinite(cy))
            return;

        dc.PushClip(new RectangleGeometry(ImageBounds));
        try
        {
            if (fp.HasBox && fp.NormWidth > 0 && fp.NormHeight > 0)
            {
                var w = Math.Max(14.0, fp.NormWidth * ImageBounds.Width);
                var h = Math.Max(14.0, fp.NormHeight * ImageBounds.Height);
                var rect = new Rect(cx - w * 0.5, cy - h * 0.5, w, h);
                var corner = Math.Max(4.0, Math.Min(14.0, Math.Min(w, h) * 0.28));

                dc.DrawRectangle(null, FocusPointBoxHaloPen, rect);
                dc.DrawRectangle(null, FocusPointBoxStrokePen, rect);

                var crossHalf = Math.Min(4.0, Math.Min(w, h) * 0.2);
                var brackets = BuildFocusBracketsGeometry(rect, corner, cx, cy, crossHalf);
                dc.DrawGeometry(null, FocusPointBracketHaloPen, brackets);
                dc.DrawGeometry(null, FocusPointBracketStrokePen, brackets);
            }
            else
            {
                const double side = 22.0;
                var rect = new Rect(cx - side * 0.5, cy - side * 0.5, side, side);
                var reticle = BuildFocusBracketsGeometry(rect, 6.0, cx, cy, 5.0);
                dc.DrawGeometry(null, FocusPointBracketHaloPen, reticle);
                dc.DrawGeometry(null, FocusPointBracketStrokePen, reticle);
                dc.DrawEllipse(FocusPointStrokeBrush, null, new Point(cx, cy), 1.75, 1.75);
            }
        }
        finally
        {
            dc.Pop();
        }
    }

    private void DrawInspectionAnchors()
    {
        using var dc = inspectionDrawing.RenderOpen();
        if (GeometryEditing || inspectionOverlayActive || image == null || ImageBounds.IsEmpty)
            return;

        DrawFocusPointOverlay(dc);

        if (inspectionMonitorEnabled && inspectionLivePoint is { } lp)
        {
            var lx = ImageBounds.X + lp.X * ImageBounds.Width;
            var ly = ImageBounds.Y + lp.Y * ImageBounds.Height;
            var center = new Point(lx, ly);
            const double outerRadius = 6.5;
            const double tickInner = 3.5;
            const double tickOuter = 11.0;
            const double centerDotRadius = 1.1;
            const double haloDotExtra = (3.0 - 1.4) * 0.5;

            dc.DrawEllipse(null, InspectionReticleHaloPen, center, outerRadius, outerRadius);
            dc.DrawLine(InspectionReticleHaloPen, new Point(lx - tickOuter, ly), new Point(lx - tickInner, ly));
            dc.DrawLine(InspectionReticleHaloPen, new Point(lx + tickInner, ly), new Point(lx + tickOuter, ly));
            dc.DrawLine(InspectionReticleHaloPen, new Point(lx, ly - tickOuter), new Point(lx, ly - tickInner));
            dc.DrawLine(InspectionReticleHaloPen, new Point(lx, ly + tickInner), new Point(lx, ly + tickOuter));
            dc.DrawEllipse(InspectionReticleHaloBrush, null, center, centerDotRadius + haloDotExtra, centerDotRadius + haloDotExtra);

            dc.DrawEllipse(null, InspectionReticleStrokePen, center, outerRadius, outerRadius);
            dc.DrawLine(InspectionReticleStrokePen, new Point(lx - tickOuter, ly), new Point(lx - tickInner, ly));
            dc.DrawLine(InspectionReticleStrokePen, new Point(lx + tickInner, ly), new Point(lx + tickOuter, ly));
            dc.DrawLine(InspectionReticleStrokePen, new Point(lx, ly - tickOuter), new Point(lx, ly - tickInner));
            dc.DrawLine(InspectionReticleStrokePen, new Point(lx, ly + tickInner), new Point(lx, ly + tickOuter));
            dc.DrawEllipse(InspectionReticleStrokeBrush, null, center, centerDotRadius, centerDotRadius);
        }

        if (inspectionMarkers.Count == 0)
            return;

        var dpi = VisualTreeHelper.GetDpi(this).PixelsPerDip;
        var typeface = new Typeface(SystemFonts.MessageFontFamily, FontStyles.Normal, FontWeights.Bold, FontStretches.Normal);
        foreach (var marker in inspectionMarkers)
        {
            var cx = ImageBounds.X + marker.X * ImageBounds.Width;
            var cy = ImageBounds.Y + marker.Y * ImageBounds.Height;
            var center = new Point(cx, cy);
            var fill = marker.Selected ? Brushes.Gold : new SolidColorBrush(Color.FromArgb(200, 16, 16, 18));
            var stroke = new Pen(marker.Selected ? Brushes.Black : Brushes.White, 1.5);
            dc.DrawEllipse(fill, stroke, center, 10, 10);

            var label = new FormattedText(
                marker.Index.ToString(CultureInfo.InvariantCulture),
                CultureInfo.InvariantCulture,
                FlowDirection.LeftToRight,
                typeface,
                10,
                marker.Selected ? Brushes.Black : Brushes.White,
                dpi);
            dc.DrawText(label, new Point(cx - label.Width / 2.0, cy - label.Height / 2.0));
        }
    }
}
