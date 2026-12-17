using System;
using System.Collections.Generic;
using System.Globalization;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal static class ScopeLocusOverlay
{
    private static readonly Color LiveColor = Color.FromRgb(80, 210, 255);
    private static readonly Color SelectedColor = Color.FromRgb(255, 205, 65);
    private static readonly Typeface BadgeTypeface = new(new FontFamily("Segoe UI"), FontStyles.Normal, FontWeights.Bold, FontStretches.Normal);

    internal static void DrawMarker(
        DrawingContext dc,
        Point center,
        Rect plotRect,
        ToneCurveScopeLocus locus,
        double dpiScale,
        bool compact = false)
    {
        if (!double.IsFinite(center.X) || !double.IsFinite(center.Y))
        {
            return;
        }
        var clamped = new Point(
            Math.Clamp(center.X, plotRect.Left, plotRect.Right),
            Math.Clamp(center.Y, plotRect.Top, plotRect.Bottom));

        if (locus.IsLive)
        {
            var guidePen = new Pen(new SolidColorBrush(Color.FromArgb(145, LiveColor.R, LiveColor.G, LiveColor.B)), 0.9)
            {
                DashStyle = new DashStyle([3, 3], 0),
            };
            dc.DrawLine(guidePen, new Point(clamped.X, plotRect.Top), new Point(clamped.X, plotRect.Bottom));
            dc.DrawLine(guidePen, new Point(plotRect.Left, clamped.Y), new Point(plotRect.Right, clamped.Y));

            var radius = compact ? 4.2 : 5.2;
            dc.DrawEllipse(
                new SolidColorBrush(Color.FromArgb(64, LiveColor.R, LiveColor.G, LiveColor.B)),
                new Pen(new SolidColorBrush(LiveColor), 1.5),
                clamped,
                radius,
                radius);
            return;
        }

        if (locus.IsSelected && !compact)
        {
            var guidePen = new Pen(new SolidColorBrush(Color.FromArgb(165, SelectedColor.R, SelectedColor.G, SelectedColor.B)), 0.9)
            {
                DashStyle = new DashStyle([3, 3], 0),
            };
            dc.DrawLine(guidePen, new Point(clamped.X, plotRect.Top), new Point(clamped.X, plotRect.Bottom));
            dc.DrawLine(guidePen, new Point(plotRect.Left, clamped.Y), new Point(plotRect.Right, clamped.Y));
        }

        var badgeRadius = compact
            ? (locus.IsSelected ? 5.8 : 5.0)
            : (locus.IsSelected ? 7.2 : 6.2);
        var fill = locus.IsSelected
            ? new SolidColorBrush(SelectedColor)
            : new SolidColorBrush(Color.FromArgb(232, 32, 34, 38));
        var border = new Pen(locus.IsSelected ? Brushes.Black : Brushes.White, 1.2);
        dc.DrawEllipse(fill, border, clamped, badgeRadius, badgeRadius);

        if (locus.AnchorNumber is { } num)
        {
            var text = new FormattedText(
                num.ToString(CultureInfo.InvariantCulture),
                CultureInfo.InvariantCulture,
                FlowDirection.LeftToRight,
                BadgeTypeface,
                compact ? 7.5 : (locus.IsSelected ? 9.2 : 8.6),
                locus.IsSelected ? Brushes.Black : Brushes.White,
                dpiScale);
            dc.DrawText(text, new Point(clamped.X - text.Width / 2.0, clamped.Y - text.Height / 2.0));
        }
    }

    internal static void DrawAllMarkers(
        DrawingContext dc,
        IReadOnlyList<ToneCurveScopeLocus> loci,
        Func<ToneCurveScopeLocus, Point?> pointSelector,
        Rect plotRect,
        double dpiScale,
        bool compact = false)
    {
        if (loci.Count == 0)
        {
            return;
        }
        foreach (var locus in loci)
        {
            if (locus.IsLive || locus.IsSelected) continue;
            if (pointSelector(locus) is { } pt)
            {
                DrawMarker(dc, pt, plotRect, locus, dpiScale, compact);
            }
        }
        foreach (var locus in loci)
        {
            if (locus.IsLive || !locus.IsSelected) continue;
            if (pointSelector(locus) is { } pt)
            {
                DrawMarker(dc, pt, plotRect, locus, dpiScale, compact);
            }
        }
        foreach (var locus in loci)
        {
            if (!locus.IsLive) continue;
            if (pointSelector(locus) is { } pt)
            {
                DrawMarker(dc, pt, plotRect, locus, dpiScale, compact);
            }
        }
    }
}

internal abstract class ScopePlotBase : FrameworkElement
{
    protected static readonly Brush PlotBackground = CreateFrozenBrush(Color.FromRgb(13, 15, 19));
    protected static readonly Pen FramePen = CreateFrozenPen(Color.FromRgb(42, 46, 54), 1.0);
    protected static readonly Pen GridPen = CreateFrozenPen(Color.FromArgb(46, 255, 255, 255), 0.75);
    protected static readonly Pen DashedGridPen = new Pen(CreateFrozenBrush(Color.FromArgb(32, 255, 255, 255)), 0.75) { DashStyle = new DashStyle([3, 3], 0) };
    protected static readonly Brush AxisLabelBrush = CreateFrozenBrush(Color.FromRgb(142, 148, 160));
    protected static readonly Typeface LabelTypeface = new(new FontFamily("Segoe UI"), FontStyles.Normal, FontWeights.Medium, FontStretches.Normal);

    protected ScopePlotBase()
    {
        SnapsToDevicePixels = true;
        ClipToBounds = true;
        IsHitTestVisible = false;
    }

    private static SolidColorBrush CreateFrozenBrush(Color color)
    {
        var b = new SolidColorBrush(color);
        b.Freeze();
        return b;
    }

    private static Pen CreateFrozenPen(Color color, double thickness)
    {
        var p = new Pen(CreateFrozenBrush(color), thickness);
        p.Freeze();
        return p;
    }
}

internal sealed class LumaWaveformScopePlot : ScopePlotBase
{
    private static readonly string[] IreLabels = ["100", "75", "50", "25", "0"];
    private static readonly Pen MedianPen = new Pen(new SolidColorBrush(Color.FromArgb(148, 210, 236, 220)), 1.0) { DashStyle = new DashStyle([3, 3], 0) };

    private BitmapSource? traceBitmap;
    private ScopeWaveformColumnStats[] stats = [];
    private IReadOnlyList<ToneCurveScopeLocus> loci = [];

    internal void Update(BitmapSource? bitmap, ScopeWaveformColumnStats[] colStats, IReadOnlyList<ToneCurveScopeLocus> scopeLoci)
    {
        traceBitmap = bitmap;
        stats = colStats;
        loci = scopeLoci;
        InvalidateVisual();
    }

    protected override void OnRender(DrawingContext dc)
    {
        var width = ActualWidth;
        var height = ActualHeight;
        if (width < 48 || height < 24)
        {
            return;
        }

        const double gutterLeft = 24;
        const double padRight = 5;
        const double padY = 6;
        var plotRect = new Rect(gutterLeft, padY, Math.Max(12, width - gutterLeft - padRight), Math.Max(12, height - padY * 2));
        var dpiScale = VisualTreeHelper.GetDpi(this).PixelsPerDip;

        dc.DrawRoundedRectangle(PlotBackground, FramePen, new Rect(0, 0, width, height), 4, 4);

        for (var i = 0; i <= 4; i++)
        {
            var t = i / 4.0;
            var y = plotRect.Top + t * plotRect.Height;
            dc.DrawLine(i is 0 or 4 ? GridPen : DashedGridPen, new Point(plotRect.Left, y), new Point(plotRect.Right, y));

            if (i is 0 or 2 or 4)
            {
                var text = new FormattedText(
                    IreLabels[i],
                    CultureInfo.InvariantCulture,
                    FlowDirection.LeftToRight,
                    LabelTypeface,
                    8.5,
                    AxisLabelBrush,
                    dpiScale);
                dc.DrawText(text, new Point(gutterLeft - 4 - text.Width, Math.Clamp(y - text.Height / 2.0, 1, height - text.Height - 1)));
            }
        }

        if (traceBitmap != null)
        {
            dc.DrawImage(traceBitmap, plotRect);
        }

        if (stats.Length >= 2)
        {
            var geometry = new StreamGeometry();
            using (var ctx = geometry.Open())
            {
                for (var i = 0; i < stats.Length; i++)
                {
                    var x = plotRect.Left + ((i + 0.5) / stats.Length) * plotRect.Width;
                    var y = plotRect.Bottom - Math.Clamp((double)stats[i].P50Luma, 0.0, 1.0) * plotRect.Height;
                    var pt = new Point(x, y);
                    if (i == 0) ctx.BeginFigure(pt, false, false);
                    else ctx.LineTo(pt, true, false);
                }
            }
            geometry.Freeze();
            dc.DrawGeometry(null, MedianPen, geometry);
        }

        ScopeLocusOverlay.DrawAllMarkers(
            dc,
            loci,
            locus => new Point(
                plotRect.Left + Math.Clamp((double)locus.Probe.WaveformX, 0.0, 1.0) * plotRect.Width,
                plotRect.Bottom - Math.Clamp((double)locus.Probe.WaveformY, 0.0, 1.0) * plotRect.Height),
            plotRect,
            dpiScale);
    }
}

internal sealed class RGBParadeScopePlot : ScopePlotBase
{
    private static readonly (string Label, Brush Color)[] Channels =
    [
        ("R", new SolidColorBrush(Color.FromRgb(242, 112, 106))),
        ("G", new SolidColorBrush(Color.FromRgb(106, 214, 130))),
        ("B", new SolidColorBrush(Color.FromRgb(116, 168, 248))),
    ];

    private BitmapSource? traceBitmap;
    private IReadOnlyList<ToneCurveScopeLocus> loci = [];

    internal void Update(BitmapSource? bitmap, IReadOnlyList<ToneCurveScopeLocus> scopeLoci)
    {
        traceBitmap = bitmap;
        loci = scopeLoci;
        InvalidateVisual();
    }

    protected override void OnRender(DrawingContext dc)
    {
        var width = ActualWidth;
        var height = ActualHeight;
        if (width < 48 || height < 24)
        {
            return;
        }

        const double padX = 4;
        const double padTop = 13;
        const double padBottom = 4;
        var plotRect = new Rect(padX, padTop, Math.Max(12, width - padX * 2), Math.Max(12, height - padTop - padBottom));
        var thirdWidth = plotRect.Width / 3.0;
        var dpiScale = VisualTreeHelper.GetDpi(this).PixelsPerDip;

        dc.DrawRoundedRectangle(PlotBackground, FramePen, new Rect(0, 0, width, height), 4, 4);

        for (var i = 0; i <= 4; i++)
        {
            var y = plotRect.Top + (i / 4.0) * plotRect.Height;
            dc.DrawLine(i is 0 or 4 ? GridPen : DashedGridPen, new Point(plotRect.Left, y), new Point(plotRect.Right, y));
        }

        for (var ch = 0; ch < 3; ch++)
        {
            var xLeft = plotRect.Left + ch * thirdWidth;
            if (ch > 0)
            {
                dc.DrawLine(GridPen, new Point(xLeft, plotRect.Top), new Point(xLeft, plotRect.Bottom));
            }
            var label = new FormattedText(
                Channels[ch].Label,
                CultureInfo.InvariantCulture,
                FlowDirection.LeftToRight,
                LabelTypeface,
                8.5,
                Channels[ch].Color,
                dpiScale);
            dc.DrawText(label, new Point(xLeft + (thirdWidth - label.Width) / 2.0, 1));
        }

        if (traceBitmap != null)
        {
            dc.DrawImage(traceBitmap, plotRect);
        }

        for (var ch = 0; ch < 3; ch++)
        {
            var subRect = new Rect(plotRect.Left + ch * thirdWidth, plotRect.Top, thirdWidth, plotRect.Height);
            var channelIndex = ch;
            ScopeLocusOverlay.DrawAllMarkers(
                dc,
                loci,
                locus =>
                {
                    var chY = channelIndex switch
                    {
                        0 => locus.Probe.ParadeR,
                        1 => locus.Probe.ParadeG,
                        _ => locus.Probe.ParadeB,
                    };
                    return new Point(
                        subRect.Left + Math.Clamp((double)locus.Probe.ParadeX, 0.0, 1.0) * subRect.Width,
                        subRect.Bottom - Math.Clamp((double)chY, 0.0, 1.0) * subRect.Height);
                },
                subRect,
                dpiScale,
                compact: true);
        }
    }
}

internal sealed class VectorscopeScopePlot : ScopePlotBase
{
    private static readonly Color[] TargetColors =
    [
        Color.FromRgb(242, 97, 92),
        Color.FromRgb(235, 217, 89),
        Color.FromRgb(102, 224, 117),
        Color.FromRgb(99, 214, 219),
        Color.FromRgb(107, 158, 250),
        Color.FromRgb(219, 115, 224),
    ];

    private static readonly Pen OuterRingPen = new(new SolidColorBrush(Color.FromArgb(60, 255, 255, 255)), 1.0);
    private static readonly Pen InnerRingPen = new(new SolidColorBrush(Color.FromArgb(36, 255, 255, 255)), 0.85) { DashStyle = new DashStyle([3, 3], 0) };
    private static readonly Pen AxisPen = new(new SolidColorBrush(Color.FromArgb(34, 255, 255, 255)), 0.8);
    private static readonly Pen SkinLinePen = new(new SolidColorBrush(Color.FromArgb(150, 240, 178, 128)), 1.1) { DashStyle = new DashStyle([3, 2], 0) };

    private BitmapSource? traceBitmap;
    private ScopeVectorscopeTarget[] targets = [];
    private ScopePointF skinLineStart;
    private ScopePointF skinLineEnd;
    private IReadOnlyList<ToneCurveScopeLocus> loci = [];

    internal void Update(
        BitmapSource? bitmap,
        ScopeVectorscopeTarget[] nextTargets,
        ScopePointF nextSkinStart,
        ScopePointF nextSkinEnd,
        IReadOnlyList<ToneCurveScopeLocus> scopeLoci)
    {
        traceBitmap = bitmap;
        targets = nextTargets;
        skinLineStart = nextSkinStart;
        skinLineEnd = nextSkinEnd;
        loci = scopeLoci;
        InvalidateVisual();
    }

    protected override void OnRender(DrawingContext dc)
    {
        var width = ActualWidth;
        var height = ActualHeight;
        if (width < 48 || height < 48)
        {
            return;
        }

        dc.DrawRoundedRectangle(PlotBackground, FramePen, new Rect(0, 0, width, height), 4, 4);

        var side = Math.Max(24.0, Math.Min(width - 36.0, height - 22.0));
        var scopeRect = new Rect((width - side) / 2.0, (height - side) / 2.0, side, side);
        var center = new Point(scopeRect.Left + side / 2.0, scopeRect.Top + side / 2.0);
        var dpiScale = VisualTreeHelper.GetDpi(this).PixelsPerDip;

        if (traceBitmap != null)
        {
            var clip = new EllipseGeometry(center, side / 2.0, side / 2.0);
            dc.PushClip(clip);
            dc.DrawImage(traceBitmap, scopeRect);
            dc.Pop();
        }

        dc.DrawEllipse(null, OuterRingPen, center, side / 2.0, side / 2.0);
        var r75 = side * 0.375;
        dc.DrawEllipse(null, InnerRingPen, center, r75, r75);

        dc.DrawLine(AxisPen, new Point(scopeRect.Left, center.Y), new Point(scopeRect.Right, center.Y));
        dc.DrawLine(AxisPen, new Point(center.X, scopeRect.Top), new Point(center.X, scopeRect.Bottom));

        if (skinLineStart != skinLineEnd)
        {
            var s0 = new Point(scopeRect.Left + skinLineStart.X * side, scopeRect.Top + skinLineStart.Y * side);
            var s1 = new Point(scopeRect.Left + skinLineEnd.X * side, scopeRect.Top + skinLineEnd.Y * side);
            dc.DrawLine(SkinLinePen, s0, s1);
        }

        for (var i = 0; i < targets.Length; i++)
        {
            var target = targets[i];
            var color = i < TargetColors.Length ? TargetColors[i] : Colors.White;
            var p75 = new Point(scopeRect.Left + target.X75 * side, scopeRect.Top + target.Y75 * side);
            var p100 = new Point(scopeRect.Left + target.X100 * side, scopeRect.Top + target.Y100 * side);

            dc.DrawRectangle(null, new Pen(new SolidColorBrush(Color.FromArgb(195, color.R, color.G, color.B)), 1.0), new Rect(p75.X - 3, p75.Y - 3, 6, 6));
            dc.DrawRectangle(null, new Pen(new SolidColorBrush(Color.FromArgb(120, color.R, color.G, color.B)), 0.8), new Rect(p100.X - 1.5, p100.Y - 1.5, 3, 3));

            var dx = p75.X - center.X;
            var dy = p75.Y - center.Y;
            var len = Math.Max(1.0, Math.Sqrt(dx * dx + dy * dy));
            var labelPos = new Point(p100.X + (dx / len) * 8.5, p100.Y + (dy / len) * 8.5);
            var label = new FormattedText(
                target.Label,
                CultureInfo.InvariantCulture,
                FlowDirection.LeftToRight,
                LabelTypeface,
                8.0,
                new SolidColorBrush(Color.FromArgb(205, color.R, color.G, color.B)),
                dpiScale);
            dc.DrawText(label, new Point(
                Math.Clamp(labelPos.X - label.Width / 2.0, 2, width - label.Width - 2),
                Math.Clamp(labelPos.Y - label.Height / 2.0, 1, height - label.Height - 1)));
        }

        ScopeLocusOverlay.DrawAllMarkers(
            dc,
            loci,
            locus => new Point(
                scopeRect.Left + Math.Clamp((double)locus.Probe.VectorscopeX, 0.0, 1.0) * side,
                scopeRect.Top + Math.Clamp((double)locus.Probe.VectorscopeY, 0.0, 1.0) * side),
            scopeRect,
            dpiScale);
    }
}
