using System.Windows;
using System.Windows.Media;

namespace RawLab.Windows;

/// <summary>曲线画布的淡淡直方图衬底与分通道偏色角渐变缓存：数据、通道和尺寸未变时零重算。</summary>
internal sealed class ToneCurveHistogramBackdrop
{
    private static readonly Brush BrushRed = CreateFrozenBrush(255, 204, 78, 70);
    private static readonly Brush BrushGreen = CreateFrozenBrush(255, 84, 166, 92);
    private static readonly Brush BrushBlue = CreateFrozenBrush(255, 70, 122, 204);
    private static readonly Brush BrushSoftGray = CreateFrozenBrush(115, 170, 170, 176);
    private static readonly Brush BrushCoreGray = CreateFrozenBrush(115, 196, 196, 202);

    private readonly HistogramRenderCache geometryCache = new();
    private ToneCurveChannel? cachedTintChannel;
    private Rect cachedTintRect;
    private StreamGeometry? cachedUpperTri;
    private StreamGeometry? cachedLowerTri;
    private LinearGradientBrush? cachedUpperBrush;
    private LinearGradientBrush? cachedLowerBrush;

    public int HistogramComputeCount => geometryCache.CurveComputeCount;
    public int HistogramGeometryBuildCount => geometryCache.GeometryBuildCount;

    public void InvalidateBins() => geometryCache.InvalidateBins();

    public void DrawBackdrop(DrawingContext dc, uint[]? bins, ToneCurveChannel channel, Rect plotRect)
    {
        if (bins is not { Length: >= 768 } || plotRect.Width <= 0 || plotRect.Height <= 0)
            return;
        var geoms = geometryCache.GetGeometries(bins, plotRect.Width, plotRect.Height);
        if (geoms == null) return;

        dc.PushTransform(new TranslateTransform(plotRect.X, plotRect.Y));
        try
        {
            switch (channel)
            {
                case ToneCurveChannel.Red:
                    dc.PushOpacity(0.20);
                    dc.DrawGeometry(BrushRed, null, geoms.Red);
                    dc.Pop();
                    break;
                case ToneCurveChannel.Green:
                    dc.PushOpacity(0.20);
                    dc.DrawGeometry(BrushGreen, null, geoms.Green);
                    dc.Pop();
                    break;
                case ToneCurveChannel.Blue:
                    dc.PushOpacity(0.22);
                    dc.DrawGeometry(BrushBlue, null, geoms.Blue);
                    dc.Pop();
                    break;
                default:
                    dc.PushOpacity(0.20);
                    dc.DrawGeometry(BrushSoftGray, null, geoms.Red);
                    dc.DrawGeometry(BrushSoftGray, null, geoms.Green);
                    dc.DrawGeometry(BrushSoftGray, null, geoms.Blue);
                    dc.DrawGeometry(BrushCoreGray, null, geoms.All);
                    dc.Pop();
                    break;
            }
        }
        finally
        {
            dc.Pop();
        }
    }

    public void DrawCornerTint(DrawingContext dc, ToneCurveChannel channel, Rect plotRect)
    {
        if (channel == ToneCurveChannel.Rgb || plotRect.Width <= 0 || plotRect.Height <= 0)
            return;

        if (cachedTintChannel != channel || cachedTintRect != plotRect ||
            cachedUpperTri == null || cachedLowerTri == null ||
            cachedUpperBrush == null || cachedLowerBrush == null)
        {
            var (topLeft, bottomRight) = channel switch
            {
                ToneCurveChannel.Red => (Color.FromArgb(41, 235, 71, 66), Color.FromArgb(41, 51, 199, 214)),
                ToneCurveChannel.Green => (Color.FromArgb(41, 66, 209, 92), Color.FromArgb(41, 219, 71, 199)),
                _ => (Color.FromArgb(41, 71, 133, 245), Color.FromArgb(41, 235, 204, 56)),
            };
            var center = new Point(plotRect.Left + plotRect.Width * 0.5, plotRect.Top + plotRect.Height * 0.5);

            var upper = new StreamGeometry();
            using (var ctx = upper.Open())
            {
                ctx.BeginFigure(plotRect.TopLeft, isFilled: true, isClosed: true);
                ctx.LineTo(plotRect.TopRight, isStroked: false, isSmoothJoin: false);
                ctx.LineTo(plotRect.BottomLeft, isStroked: false, isSmoothJoin: false);
            }
            upper.Freeze();

            var lower = new StreamGeometry();
            using (var ctx = lower.Open())
            {
                ctx.BeginFigure(plotRect.BottomRight, isFilled: true, isClosed: true);
                ctx.LineTo(plotRect.BottomLeft, isStroked: false, isSmoothJoin: false);
                ctx.LineTo(plotRect.TopRight, isStroked: false, isSmoothJoin: false);
            }
            lower.Freeze();

            var upperGrad = new LinearGradientBrush(topLeft, Colors.Transparent, plotRect.TopLeft, center)
            {
                MappingMode = BrushMappingMode.Absolute,
            };
            upperGrad.Freeze();

            var lowerGrad = new LinearGradientBrush(bottomRight, Colors.Transparent, plotRect.BottomRight, center)
            {
                MappingMode = BrushMappingMode.Absolute,
            };
            lowerGrad.Freeze();

            cachedTintChannel = channel;
            cachedTintRect = plotRect;
            cachedUpperTri = upper;
            cachedLowerTri = lower;
            cachedUpperBrush = upperGrad;
            cachedLowerBrush = lowerGrad;
        }

        dc.DrawGeometry(cachedUpperBrush, null, cachedUpperTri);
        dc.DrawGeometry(cachedLowerBrush, null, cachedLowerTri);
    }

    private static SolidColorBrush CreateFrozenBrush(byte a, byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        brush.Freeze();
        return brush;
    }
}
