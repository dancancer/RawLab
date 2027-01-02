using System.Windows;
using System.Windows.Media;

namespace RawLab.Windows;

// 归一化坐标点（X 与 Height 均在 0..1 范围），供折线与交点计算共用。
internal readonly record struct HistogramCurvePoint(double X, double Height);

// 将 3×256 直方图计数整理为实心绘制用的平滑曲线（0..1）与各重叠区域下/上包络。
internal sealed class SolidHistogramCurves
{
    public double Peak { get; }
    public double[] Red { get; }
    public double[] Green { get; }
    public double[] Blue { get; }
    public bool IsEmpty => Peak <= 0.0;

    private SolidHistogramCurves(double peak, double[] red, double[] green, double[] blue)
    {
        Peak = peak;
        Red = red;
        Green = green;
        Blue = blue;
    }

    public double[] Channel(int index) => index switch
    {
        0 => Red,
        1 => Green,
        _ => Blue,
    };

    public static SolidHistogramCurves Compute(uint[]? bins)
    {
        if (bins == null || bins.Length < 768)
            return new SolidHistogramCurves(0.0, new double[256], new double[256], new double[256]);
        var raw = new double[768];
        for (var i = 0; i < 768; i++)
            raw[i] = bins[i];
        return Compute(raw);
    }

    // 1. 非数字、负数、无穷大当作 0；
    // 2. 每个通道第 2..253 级单独做 [1,2,3,2,1]/9 平滑，越界以第 2/253 级补齐，第 0、1、254、255 级不动；
    // 3. 以平滑后三通道第 2..253 级最大值为基准，全 0 时退回全部 256 级最大值，仍为 0 则不画；
    // 4. 高度 = 值 / (基准 * 1.04)，钳制在 [0, 1]。
    public static SolidHistogramCurves Compute(ReadOnlySpan<double> rawBins)
    {
        if (rawBins.Length < 768)
            return new SolidHistogramCurves(0.0, new double[256], new double[256], new double[256]);

        var smoothed = new[] { new double[256], new double[256], new double[256] };
        var peakInterior = 0.0;
        var peakAny = 0.0;

        for (var ch = 0; ch < 3; ch++)
        {
            var offset = ch * 256;
            var dst = smoothed[ch];
            dst[0] = SanitizeBin(rawBins[offset + 0]);
            dst[1] = SanitizeBin(rawBins[offset + 1]);
            dst[254] = SanitizeBin(rawBins[offset + 254]);
            dst[255] = SanitizeBin(rawBins[offset + 255]);

            for (var bin = 2; bin <= 253; bin++)
            {
                var v = (SanitizeBin(rawBins[offset + Math.Clamp(bin - 2, 2, 253)]) +
                         2.0 * SanitizeBin(rawBins[offset + Math.Clamp(bin - 1, 2, 253)]) +
                         3.0 * SanitizeBin(rawBins[offset + bin]) +
                         2.0 * SanitizeBin(rawBins[offset + Math.Clamp(bin + 1, 2, 253)]) +
                         SanitizeBin(rawBins[offset + Math.Clamp(bin + 2, 2, 253)])) / 9.0;
                dst[bin] = v;
                if (v > peakInterior) peakInterior = v;
            }
            for (var bin = 0; bin < 256; bin++)
            {
                if (dst[bin] > peakAny) peakAny = dst[bin];
            }
        }

        var peak = peakInterior > 0.0 ? peakInterior : peakAny;
        if (peak <= 0.0)
            return new SolidHistogramCurves(0.0, new double[256], new double[256], new double[256]);

        var invScale = 1.0 / (peak * 1.04);
        for (var ch = 0; ch < 3; ch++)
        {
            var dst = smoothed[ch];
            for (var bin = 0; bin < 256; bin++)
                dst[bin] = Math.Clamp(dst[bin] * invScale, 0.0, 1.0);
        }
        return new SolidHistogramCurves(peak, smoothed[0], smoothed[1], smoothed[2]);
    }

    // 计算两条曲线的逐段下包络（含区间内直线交点），防止交叉处露出彩色碎片。
    public List<HistogramCurvePoint> PairMinPoints(double[] a, double[] b)
    {
        if (IsEmpty) return [];
        var pts = new List<HistogramCurvePoint>(272) { new(0.0, Math.Min(a[0], b[0])) };
        for (var i = 0; i < 255; i++)
        {
            var d0 = a[i] - b[i];
            var d1 = a[i + 1] - b[i + 1];
            if (d0 * d1 < 0.0)
            {
                var t = d0 / (d0 - d1);
                var y = a[i] + (a[i + 1] - a[i]) * t;
                pts.Add(new HistogramCurvePoint((i + t) / 255.0, y));
            }
            pts.Add(new HistogramCurvePoint((i + 1) / 255.0, Math.Min(a[i + 1], b[i + 1])));
        }
        return pts;
    }

    // 计算三条曲线的逐段下包络（isUpper=false）或上包络（isUpper=true，供高对比度轮廓线使用）。
    public List<HistogramCurvePoint> TripleEnvelopePoints(bool isUpper)
    {
        if (IsEmpty) return [];
        static double Combine(double r, double g, double b, bool upper) =>
            upper ? Math.Max(r, Math.Max(g, b)) : Math.Min(r, Math.Min(g, b));

        var pts = new List<HistogramCurvePoint>(288) { new(0.0, Combine(Red[0], Green[0], Blue[0], isUpper)) };
        Span<double> ts = stackalloc double[3];
        for (var i = 0; i < 255; i++)
        {
            var count = 0;
            AddCrossing(Red, Green, i, ts, ref count);
            AddCrossing(Red, Blue, i, ts, ref count);
            AddCrossing(Green, Blue, i, ts, ref count);
            if (count > 1)
            {
                if (ts[0] > ts[1]) (ts[0], ts[1]) = (ts[1], ts[0]);
                if (count == 3)
                {
                    if (ts[1] > ts[2]) (ts[1], ts[2]) = (ts[2], ts[1]);
                    if (ts[0] > ts[1]) (ts[0], ts[1]) = (ts[1], ts[0]);
                }
            }
            for (var k = 0; k < count; k++)
            {
                var t = ts[k];
                var rv = Red[i] + (Red[i + 1] - Red[i]) * t;
                var gv = Green[i] + (Green[i + 1] - Green[i]) * t;
                var bv = Blue[i] + (Blue[i + 1] - Blue[i]) * t;
                pts.Add(new HistogramCurvePoint((i + t) / 255.0, Combine(rv, gv, bv, isUpper)));
            }
            pts.Add(new HistogramCurvePoint((i + 1) / 255.0, Combine(Red[i + 1], Green[i + 1], Blue[i + 1], isUpper)));
        }
        return pts;
    }

    private static double SanitizeBin(double v) => double.IsFinite(v) && v > 0.0 ? v : 0.0;

    private static void AddCrossing(double[] a, double[] b, int i, Span<double> ts, ref int count)
    {
        var d0 = a[i] - b[i];
        var d1 = a[i + 1] - b[i + 1];
        if (d0 * d1 < 0.0) ts[count++] = d0 / (d0 - d1);
    }
}

internal sealed class FrozenHistogramGeometries
{
    public required StreamGeometry Red { get; init; }
    public required StreamGeometry Green { get; init; }
    public required StreamGeometry Blue { get; init; }
    public required StreamGeometry RedGreen { get; init; }
    public required StreamGeometry RedBlue { get; init; }
    public required StreamGeometry GreenBlue { get; init; }
    public required StreamGeometry All { get; init; }
    public required StreamGeometry Outline { get; init; }
}

// 缓存曲线与冻结好的 StreamGeometry：仅在数据引用或控件尺寸变化时重建，指示线移动触发的 InvalidateVisual 不重算。
internal sealed class HistogramRenderCache
{
    private uint[]? cachedBins;
    private SolidHistogramCurves? cachedCurves;
    private List<HistogramCurvePoint>? cachedRg;
    private List<HistogramCurvePoint>? cachedRb;
    private List<HistogramCurvePoint>? cachedGb;
    private List<HistogramCurvePoint>? cachedRgb;
    private List<HistogramCurvePoint>? cachedUpper;
    private double cachedWidth = -1;
    private double cachedHeight = -1;
    private FrozenHistogramGeometries? cachedGeometries;

    public int CurveComputeCount { get; private set; }
    public int GeometryBuildCount { get; private set; }

    public void InvalidateBins()
    {
        cachedBins = null;
        cachedCurves = null;
        cachedGeometries = null;
    }

    public FrozenHistogramGeometries? GetGeometries(uint[]? bins, double width, double height)
    {
        if (bins == null || bins.Length < 768 || width <= 0 || height <= 0)
            return null;

        if (!ReferenceEquals(cachedBins, bins) || cachedCurves == null)
        {
            cachedBins = bins;
            cachedCurves = SolidHistogramCurves.Compute(bins);
            CurveComputeCount++;
            cachedGeometries = null;
            if (!cachedCurves.IsEmpty)
            {
                cachedRg = cachedCurves.PairMinPoints(cachedCurves.Red, cachedCurves.Green);
                cachedRb = cachedCurves.PairMinPoints(cachedCurves.Red, cachedCurves.Blue);
                cachedGb = cachedCurves.PairMinPoints(cachedCurves.Green, cachedCurves.Blue);
                cachedRgb = cachedCurves.TripleEnvelopePoints(isUpper: false);
                cachedUpper = cachedCurves.TripleEnvelopePoints(isUpper: true);
            }
            else
            {
                cachedRg = cachedRb = cachedGb = cachedRgb = cachedUpper = null;
            }
        }

        if (cachedCurves.IsEmpty)
            return null;

        if (cachedGeometries != null && cachedWidth == width && cachedHeight == height)
            return cachedGeometries;

        cachedWidth = width;
        cachedHeight = height;
        cachedGeometries = new FrozenHistogramGeometries
        {
            Red = BuildChannelArea(cachedCurves.Red, width, height),
            Green = BuildChannelArea(cachedCurves.Green, width, height),
            Blue = BuildChannelArea(cachedCurves.Blue, width, height),
            RedGreen = BuildPointsArea(cachedRg!, width, height),
            RedBlue = BuildPointsArea(cachedRb!, width, height),
            GreenBlue = BuildPointsArea(cachedGb!, width, height),
            All = BuildPointsArea(cachedRgb!, width, height),
            Outline = BuildOutlinePolyline(cachedUpper!, width, height),
        };
        GeometryBuildCount++;
        return cachedGeometries;
    }

    private static StreamGeometry BuildChannelArea(double[] heights, double width, double height)
    {
        var geom = new StreamGeometry();
        var pts = new Point[257];
        var xStep = width / 255.0;
        for (var i = 0; i < 256; i++)
            pts[i] = new Point(i * xStep, (1.0 - heights[i]) * height);
        pts[256] = new Point(width, height);
        using (var ctx = geom.Open())
        {
            ctx.BeginFigure(new Point(0, height), isFilled: true, isClosed: true);
            ctx.PolyLineTo(pts, isStroked: false, isSmoothJoin: false);
        }
        geom.Freeze();
        return geom;
    }

    private static StreamGeometry BuildPointsArea(List<HistogramCurvePoint> points, double width, double height)
    {
        var geom = new StreamGeometry();
        var pts = new Point[points.Count + 1];
        for (var i = 0; i < points.Count; i++)
            pts[i] = new Point(points[i].X * width, (1.0 - points[i].Height) * height);
        pts[points.Count] = new Point(width, height);
        using (var ctx = geom.Open())
        {
            ctx.BeginFigure(new Point(0, height), isFilled: true, isClosed: true);
            ctx.PolyLineTo(pts, isStroked: false, isSmoothJoin: false);
        }
        geom.Freeze();
        return geom;
    }

    private static StreamGeometry BuildOutlinePolyline(List<HistogramCurvePoint> points, double width, double height)
    {
        var geom = new StreamGeometry();
        if (points.Count == 0)
        {
            geom.Freeze();
            return geom;
        }
        var rest = new Point[points.Count - 1];
        for (var i = 1; i < points.Count; i++)
            rest[i - 1] = new Point(points[i].X * width, (1.0 - points[i].Height) * height);
        using (var ctx = geom.Open())
        {
            ctx.BeginFigure(new Point(points[0].X * width, (1.0 - points[0].Height) * height), isFilled: false, isClosed: false);
            ctx.PolyLineTo(rest, isStroked: true, isSmoothJoin: true);
        }
        geom.Freeze();
        return geom;
    }
}
