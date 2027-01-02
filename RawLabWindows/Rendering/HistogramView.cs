using System.Windows;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed class HistogramView : FrameworkElement
{
    private const double SolidHistogramOpacity = 0.94;

    private readonly HistogramRenderCache renderCache = new();
    private uint[]? bins;
    private uint[]? hdrBins;
    private float hdrHeadroom = 1;
    internal double? LuminanceCursor { get; private set; }

    internal void SetLuminanceCursor(double? value)
    {
        var next = value is { } v && double.IsFinite(v) ? Math.Clamp(v, 0.0, 1.0) : (double?)null;
        if (LuminanceCursor == next) return;
        LuminanceCursor = next;
        InvalidateVisual();
    }

    internal void SetHdrStatistics(uint[]? bins, float headroom)
    {
        if (ReferenceEquals(hdrBins, bins) && hdrHeadroom == headroom) return;
        hdrBins = bins;
        hdrHeadroom = headroom;
        InvalidateVisual();
    }

    private static readonly DependencyProperty OutlineBrushProperty = DependencyProperty.Register(
        "OutlineBrush",
        typeof(Brush),
        typeof(HistogramView),
        new FrameworkPropertyMetadata(Brushes.Transparent, FrameworkPropertyMetadataOptions.AffectsRender));

    // 统一实心 7 色表：单通道、两通道重叠、三通道重叠。
    private static readonly Brush BrushRed = CreateFrozenBrush(204, 78, 70);
    private static readonly Brush BrushGreen = CreateFrozenBrush(84, 166, 92);
    private static readonly Brush BrushBlue = CreateFrozenBrush(70, 122, 204);
    private static readonly Brush BrushRedGreen = CreateFrozenBrush(206, 182, 84);
    private static readonly Brush BrushRedBlue = CreateFrozenBrush(182, 92, 170);
    private static readonly Brush BrushGreenBlue = CreateFrozenBrush(84, 174, 186);
    private static readonly Brush BrushAll = CreateFrozenBrush(158, 158, 162);

    private static readonly Pen HdrBlackPen = CreateFrozenPen(Brushes.Black, 5);
    private static readonly Pen HdrWhitePen = CreateFrozenPen(Brushes.White, 2);
    private static readonly Pen HdrScreenPen = CreateFrozenPen(Brushes.Yellow, 2, DashStyles.Dash);
    private static readonly Pen CursorBlackPen = CreateFrozenPen(Brushes.Black, 3.0);
    private static readonly Pen CursorWhitePen = CreateFrozenPen(Brushes.White, 1.2);

    private static Brush CreateFrozenBrush(byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromRgb(r, g, b));
        brush.Freeze();
        return brush;
    }

    private static Pen CreateFrozenPen(Brush brush, double thickness, DashStyle? dashStyle = null)
    {
        var pen = new Pen(brush, thickness);
        if (dashStyle != null) pen.DashStyle = dashStyle;
        pen.Freeze();
        return pen;
    }

    public HistogramView() => SetResourceReference(OutlineBrushProperty, "HistogramOutline");

    protected override Size MeasureOverride(Size availableSize) =>
        new(Math.Min(200, availableSize.Width), Math.Min(105, availableSize.Height));

    public uint[]? Bins
    {
        get => bins;
        set
        {
            if (ReferenceEquals(bins, value)) return;
            bins = value;
            renderCache.InvalidateBins();
        }
    }

    protected override void OnRender(DrawingContext dc)
    {
        if (hdrBins is { Length: 256 } hdr)
        {
            uint maximum = 1;
            for (var i = 0; i < 256; i++) if (hdr[i] > maximum) maximum = hdr[i];
            for (var i = 0; i < 256; i++) dc.DrawRectangle(Brushes.LightGray, null,
                new Rect(i * ActualWidth / 256, ActualHeight * (1 - hdr[i] / (double)maximum), ActualWidth / 256 + .2, ActualHeight * hdr[i] / maximum));
            var reference = ActualWidth / 2;
            var screen = Math.Clamp((Math.Log2(Math.Max(1, hdrHeadroom)) + 8) / 16 * ActualWidth, 0, ActualWidth);
            dc.DrawLine(HdrBlackPen, new Point(reference, 0), new Point(reference, ActualHeight));
            dc.DrawLine(HdrWhitePen, new Point(reference, 0), new Point(reference, ActualHeight));
            dc.DrawLine(HdrBlackPen, new Point(screen, 0), new Point(screen, ActualHeight));
            dc.DrawLine(HdrScreenPen, new Point(screen, 0), new Point(screen, ActualHeight));
            DrawLuminanceCursor(dc);
            return;
        }

        var geoms = renderCache.GetGeometries(bins, ActualWidth, ActualHeight);
        if (geoms != null)
        {
            // 先全部不透明绘制冻结几何，再由单个 PushOpacity 统一做 94% 混合，避免叠色变深。
            dc.PushOpacity(SolidHistogramOpacity);
            try
            {
                dc.DrawGeometry(BrushRed, null, geoms.Red);
                dc.DrawGeometry(BrushGreen, null, geoms.Green);
                dc.DrawGeometry(BrushBlue, null, geoms.Blue);
                dc.DrawGeometry(BrushRedGreen, null, geoms.RedGreen);
                dc.DrawGeometry(BrushRedBlue, null, geoms.RedBlue);
                dc.DrawGeometry(BrushGreenBlue, null, geoms.GreenBlue);
                dc.DrawGeometry(BrushAll, null, geoms.All);
            }
            finally
            {
                dc.Pop();
            }

            // 高对比度模式下沿三条曲线最高处画一条连续折线轮廓（常规主题下资源透明，跳过绘制）。
            var outline = (Brush)GetValue(OutlineBrushProperty);
            if (outline is not SolidColorBrush { Color.A: 0 })
            {
                var pen = new Pen(outline, 2) { LineJoin = PenLineJoin.Round };
                pen.Freeze();
                dc.DrawGeometry(null, pen, geoms.Outline);
            }
        }

        DrawLuminanceCursor(dc);
    }

    private void DrawLuminanceCursor(DrawingContext dc)
    {
        if (LuminanceCursor is not { } cursor || ActualWidth <= 0 || ActualHeight <= 0) return;
        var x = Math.Clamp(cursor, 0.0, 1.0) * ActualWidth;
        dc.DrawLine(CursorBlackPen, new Point(x, 0), new Point(x, ActualHeight));
        dc.DrawLine(CursorWhitePen, new Point(x, 0), new Point(x, ActualHeight));
        var triangle = new StreamGeometry();
        using (var ctx = triangle.Open())
        {
            ctx.BeginFigure(new Point(x, 5), true, true);
            ctx.LineTo(new Point(x - 4, 0), true, false);
            ctx.LineTo(new Point(x + 4, 0), true, false);
        }
        triangle.Freeze();
        dc.DrawGeometry(Brushes.Gold, null, triangle);
    }
}
