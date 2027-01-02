using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed partial class ToneCurveCanvas
{
    private static readonly Brush CardBackground = CreateFrozenBrush(66, 0, 0, 0);
    private static readonly Brush CardBorderBrush = CreateFrozenBrush(26, 255, 255, 255);
    private static readonly Brush GridLineBrush = CreateFrozenBrush(36, 255, 255, 255);
    private static readonly Brush DiagonalBrush = CreateFrozenBrush(77, 255, 255, 255);
    private static readonly Brush CurveShadowBrush = CreateFrozenBrush(115, 0, 0, 0);
    private static readonly Brush PointOutlineBrush = CreateFrozenBrush(217, 0, 0, 0);
    private static readonly Brush BandZoneBrush = CreateFrozenBrush(14, 255, 255, 255);
    private static readonly Brush BandEnvelopeBrush = CreateFrozenBrush(23, 255, 255, 255);
    private static readonly Brush SplitDefaultFill = CreateFrozenBrush(255, 214, 214, 214);
    private static readonly Brush RedStrokeBrush = CreateFrozenBrush(255, 245, 92, 87);
    private static readonly Brush GreenStrokeBrush = CreateFrozenBrush(255, 87, 219, 112);
    private static readonly Brush BlueStrokeBrush = CreateFrozenBrush(255, 97, 158, 250);

    protected override void OnRender(DrawingContext dc)
    {
        var fullRect = new Rect(RenderSize);
        if (fullRect.Width <= 0 || fullRect.Height <= 0) return;

        var highContrast = SystemParameters.HighContrast ||
                           (TryFindResource("HistogramOutline") is SolidColorBrush { Color.A: > 0 });
        var bgBrush = highContrast ? (TryFindResource("CanvasSurface") as Brush ?? CardBackground) : CardBackground;
        var borderBrush = IsKeyboardFocused
            ? (TryFindResource("Accent") as Brush ?? Brushes.Gold)
            : (highContrast ? (TryFindResource("Outline") as Brush ?? CardBorderBrush) : CardBorderBrush);
        dc.DrawRoundedRectangle(bgBrush, new Pen(borderBrush, IsKeyboardFocused ? 1.5 : 1.0), fullRect, 6, 6);

        var plotRect = PlotRect;
        if (plotRect.Width <= 1 || plotRect.Height <= 1) return;

        dc.PushOpacity(IsEnabled ? 1.0 : 0.4);
        try
        {
            if (!IsParametricView && channel != ToneCurveChannel.Rgb)
                backdrop.DrawCornerTint(dc, channel, plotRect);
            if (histogramBins is { Length: >= 768 })
                backdrop.DrawBackdrop(dc, histogramBins, IsParametricView ? ToneCurveChannel.Rgb : channel, plotRect);
            if (IsParametricView && activeBand is { } band)
                DrawParametricBandOverlay(dc, plotRect, band);

            DrawGridAndReference(dc, highContrast);
            DrawSampledCurve(dc, highContrast);
            if (!IsParametricView) DrawControlPointsAndHover(dc, highContrast);
            else DrawParametricSplitTriangles(dc, plotRect);
            DrawScopeLoci(dc);
        }
        finally
        {
            dc.Pop();
        }
    }

    private void DrawParametricBandOverlay(DrawingContext dc, Rect plotRect, ToneCurveParametricBand band)
    {
        var (low, high) = value.Parametric.BandInterval(band);
        var x0 = plotRect.X + low * plotRect.Width;
        var x1 = plotRect.X + high * plotRect.Width;
        dc.DrawRectangle(BandZoneBrush, null, new Rect(x0, plotRect.Y, Math.Max(0, x1 - x0), plotRect.Height));

        var lowCurve = new ToneCurveSettings(value.Mode, value.Points, value.Channels, value.ApplyToLuminosity,
            value.Parametric.SettingBand(band, -100));
        var highCurve = new ToneCurveSettings(value.Mode, value.Points, value.Channels, value.ApplyToLuminosity,
            value.Parametric.SettingBand(band, 100));
        var lower = DisplaySampler(lowCurve, ToneCurveChannel.Rgb, true, EffectiveLegacyPercent, usesExposureStops, 65);
        var upper = DisplaySampler(highCurve, ToneCurveChannel.Rgb, true, EffectiveLegacyPercent, usesExposureStops, 65);
        if (upper.Count < 2 || lower.Count != upper.Count) return;

        var env = new StreamGeometry();
        using (var ctx = env.Open())
        {
            ctx.BeginFigure(CanvasPoint(upper[0]), isFilled: true, isClosed: true);
            for (var i = 1; i < upper.Count; i++)
                ctx.LineTo(CanvasPoint(upper[i]), isStroked: false, isSmoothJoin: false);
            for (var i = lower.Count - 1; i >= 0; i--)
                ctx.LineTo(CanvasPoint(lower[i]), isStroked: false, isSmoothJoin: false);
        }
        dc.DrawGeometry(BandEnvelopeBrush, null, env);
    }

    private void DrawGridAndReference(DrawingContext dc, bool highContrast)
    {
        var gridPen = new Pen(highContrast ? (TryFindResource("Outline") as Brush ?? GridLineBrush) : GridLineBrush, 1.0);
        for (var i = 0; i <= 4; i++)
        {
            var t = i / 4.0;
            dc.DrawLine(gridPen, CanvasPoint(new(t, 0)), CanvasPoint(new(t, 1)));
            dc.DrawLine(gridPen, CanvasPoint(new(0, t)), CanvasPoint(new(1, t)));
        }
        if (IsParametricView)
        {
            var splitPen = new Pen(DiagonalBrush, 1.0) { DashStyle = new DashStyle([2, 3], 0) };
            foreach (var s in new[] { value.Parametric.SplitShadow, value.Parametric.SplitMidtone, value.Parametric.SplitHighlight })
                dc.DrawLine(splitPen, CanvasPoint(new(s, 0)), CanvasPoint(new(s, 1)));
        }
        dc.DrawLine(new Pen(DiagonalBrush, 1.0), CanvasPoint(new(0, 0)), CanvasPoint(new(1, 1)));
    }

    private Brush ResolveCurveStrokeBrush(bool highContrast) => channel switch
    {
        ToneCurveChannel.Red => RedStrokeBrush,
        ToneCurveChannel.Green => GreenStrokeBrush,
        ToneCurveChannel.Blue => BlueStrokeBrush,
        _ => highContrast ? (TryFindResource("Foreground") as Brush ?? Brushes.White) : Brushes.White,
    };

    private void DrawSampledCurve(DrawingContext dc, bool highContrast)
    {
        if (samples.Count < 2) return;
        var geom = new StreamGeometry();
        using (var ctx = geom.Open())
        {
            ctx.BeginFigure(CanvasPoint(samples[0]), isFilled: false, isClosed: false);
            var rest = new Point[samples.Count - 1];
            for (var i = 1; i < samples.Count; i++) rest[i - 1] = CanvasPoint(samples[i]);
            ctx.PolyLineTo(rest, isStroked: true, isSmoothJoin: true);
        }
        var stroke = ResolveCurveStrokeBrush(highContrast);
        dc.DrawGeometry(null, new Pen(CurveShadowBrush, 3.2) { LineJoin = PenLineJoin.Round }, geom);
        dc.DrawGeometry(null, new Pen(stroke, 2.0) { LineJoin = PenLineJoin.Round }, geom);
    }

    private void DrawControlPointsAndHover(DrawingContext dc, bool highContrast)
    {
        var stroke = ResolveCurveStrokeBrush(highContrast);
        var indicator = TryFindResource("Indicator") as Brush ?? Brushes.Gold;
        var pts = value.Mode == ToneCurveMode.Custom
            ? value.Points
            : (Math.Abs(EffectiveLegacyPercent) > 1e-6 ? [] : ToneCurveShape.Identity.Points);
        var activeSel = (value.Mode == ToneCurveMode.Legacy && Math.Abs(EffectiveLegacyPercent) > 1e-6) ? null : selectedPoint;
        var pointOutline = new Pen(PointOutlineBrush, 1.2);

        for (var i = 0; i < pts.Count; i++)
        {
            var isSel = activeSel == i;
            var r = isSel ? 5.5 : 3.8;
            dc.DrawEllipse(isSel ? indicator : stroke, pointOutline, CanvasPoint(pts[i]), r, r);
        }

        if (hoverX is { } hx && double.IsFinite(hx))
        {
            var clampedX = Math.Clamp(hx, 0.0, 1.0);
            var hy = InterpolateSampledY(samples, clampedX);
            var hoverCenter = CanvasPoint(new(clampedX, hy));
            var overlaps = false;
            for (var i = 0; i < pts.Count; i++)
            {
                if ((CanvasPoint(pts[i]) - hoverCenter).Length <= 8.0) { overlaps = true; break; }
            }
            if (!overlaps)
            {
                dc.DrawEllipse(null, new Pen(PointOutlineBrush, 2.6), hoverCenter, 4.0, 4.0);
                dc.DrawEllipse(null, new Pen(stroke, 1.5), hoverCenter, 4.0, 4.0);
            }
        }
    }

    private void DrawParametricSplitTriangles(DrawingContext dc, Rect plotRect)
    {
        var indicator = TryFindResource("Indicator") as Brush ?? Brushes.Gold;
        var outline = new Pen(PointOutlineBrush, 1.0);
        foreach (var split in new[] { ToneCurveParametricSplit.Shadow, ToneCurveParametricSplit.Midtone, ToneCurveParametricSplit.Highlight })
        {
            var sx = plotRect.X + value.Parametric.ValueFor(split) * plotRect.Width;
            var isSel = selectedSplit == split;
            var tri = new StreamGeometry();
            using (var ctx = tri.Open())
            {
                ctx.BeginFigure(new Point(sx, plotRect.Bottom - 3.5), isFilled: true, isClosed: true);
                ctx.LineTo(new Point(sx - 5.2, plotRect.Bottom + 4.8), isStroked: true, isSmoothJoin: false);
                ctx.LineTo(new Point(sx + 5.2, plotRect.Bottom + 4.8), isStroked: true, isSmoothJoin: false);
            }
            dc.DrawGeometry(isSel ? indicator : SplitDefaultFill, outline, tri);
        }
    }

    private void DrawScopeLoci(DrawingContext dc)
    {
        if (scopeLoci.Count == 0) return;
        var dpiScale = VisualTreeHelper.GetDpi(this).PixelsPerDip;
        var typeface = new Typeface(new FontFamily("Segoe UI"), FontStyles.Normal, FontWeights.Bold, FontStretches.Normal);
        var liveColor = Color.FromRgb(80, 210, 255);
        var liveGuidePen = new Pen(new SolidColorBrush(Color.FromArgb(145, liveColor.R, liveColor.G, liveColor.B)), 1.0)
        {
            DashStyle = new DashStyle([3, 3], 0),
        };
        var liveFill = new SolidColorBrush(Color.FromArgb(56, liveColor.R, liveColor.G, liveColor.B));
        var liveStroke = new Pen(new SolidColorBrush(liveColor), 1.5);
        var selectedColor = Color.FromRgb(255, 205, 65);
        var selectedGuidePen = new Pen(new SolidColorBrush(Color.FromArgb(165, selectedColor.R, selectedColor.G, selectedColor.B)), 1.0)
        {
            DashStyle = new DashStyle([3, 3], 0),
        };
        var selectedFill = new SolidColorBrush(selectedColor);
        var normalFill = new SolidColorBrush(Color.FromArgb(230, 32, 34, 38));
        var selectedBorder = new Pen(Brushes.Black, 1.2);
        var normalBorder = new Pen(Brushes.White, 1.2);
        var effectiveCh = IsParametricView ? ToneCurveChannel.Rgb : channel;

        foreach (var locus in scopeLoci)
        {
            var raw = locus.Probe.ToneCurvePointFor(effectiveCh);
            var nx = Math.Clamp((double)raw.X, 0.0, 1.0);
            var ny = Math.Clamp((double)raw.Y, 0.0, 1.0);
            if (!double.IsFinite(nx) || !double.IsFinite(ny)) continue;
            var guide = locus.IsLive ? liveGuidePen : (locus.IsSelected ? selectedGuidePen : null);
            if (guide != null)
            {
                dc.DrawLine(guide, CanvasPoint(new(nx, 0)), CanvasPoint(new(nx, 1)));
                dc.DrawLine(guide, CanvasPoint(new(0, ny)), CanvasPoint(new(1, ny)));
            }
        }

        DrawPinnedLoci(dc, effectiveCh, selectedOnly: false, typeface, dpiScale, selectedFill, normalFill, selectedBorder, normalBorder);
        DrawPinnedLoci(dc, effectiveCh, selectedOnly: true, typeface, dpiScale, selectedFill, normalFill, selectedBorder, normalBorder);

        foreach (var locus in scopeLoci)
        {
            if (!locus.IsLive) continue;
            var raw = locus.Probe.ToneCurvePointFor(effectiveCh);
            var nx = Math.Clamp((double)raw.X, 0.0, 1.0);
            var ny = Math.Clamp((double)raw.Y, 0.0, 1.0);
            if (double.IsFinite(nx) && double.IsFinite(ny))
                dc.DrawEllipse(liveFill, liveStroke, CanvasPoint(new(nx, ny)), 5.5, 5.5);
        }
    }

    private void DrawPinnedLoci(
        DrawingContext dc,
        ToneCurveChannel effectiveCh,
        bool selectedOnly,
        Typeface typeface,
        double dpiScale,
        Brush selectedFill,
        Brush normalFill,
        Pen selectedBorder,
        Pen normalBorder)
    {
        foreach (var locus in scopeLoci)
        {
            if (locus.IsLive || locus.IsSelected != selectedOnly) continue;
            var raw = locus.Probe.ToneCurvePointFor(effectiveCh);
            var nx = Math.Clamp((double)raw.X, 0.0, 1.0);
            var ny = Math.Clamp((double)raw.Y, 0.0, 1.0);
            if (!double.IsFinite(nx) || !double.IsFinite(ny)) continue;
            var center = CanvasPoint(new(nx, ny));
            var radius = locus.IsSelected ? 7.5 : 6.5;
            dc.DrawEllipse(
                locus.IsSelected ? selectedFill : normalFill,
                locus.IsSelected ? selectedBorder : normalBorder,
                center,
                radius,
                radius);

            if (locus.AnchorNumber is { } num)
            {
                var text = new FormattedText(
                    num.ToString(CultureInfo.InvariantCulture),
                    CultureInfo.InvariantCulture,
                    FlowDirection.LeftToRight,
                    typeface,
                    locus.IsSelected ? 9.5 : 9.0,
                    locus.IsSelected ? Brushes.Black : Brushes.White,
                    dpiScale);
                dc.DrawText(text, new Point(center.X - text.Width / 2.0, center.Y - text.Height / 2.0));
            }
        }
    }

    private static SolidColorBrush CreateFrozenBrush(byte a, byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        brush.Freeze();
        return brush;
    }

    internal ContextMenu BuildContextMenu(Point? pointerLocation)
    {
        CancelGesture();
        ReconfigureSessions();
        var menu = new ContextMenu();
        var enabled = IsEnabled;

        if (IsParametricView)
        {
            if (OnResetParametricBands != null)
            {
                var item = new MenuItem
                {
                    Header = Loc.Text("重置四段"),
                    IsEnabled = enabled && !value.Parametric.IsIdentity,
                };
                item.Click += (_, _) => OnResetParametricBands?.Invoke();
                menu.Items.Add(item);
            }
            if (OnResetParametricSplits != null)
            {
                var item = new MenuItem
                {
                    Header = Loc.Text("重置分割点"),
                    IsEnabled = enabled && !value.Parametric.AreSplitsDefault,
                };
                item.Click += (_, _) => OnResetParametricSplits?.Invoke();
                menu.Items.Add(item);
            }
            if (OnResetChannel != null)
            {
                // 参数曲线页的“这条曲线”就是四段加分割点：不碰点曲线和红、绿、蓝。
                var item = new MenuItem
                {
                    Header = Loc.Text("全部重置"),
                    IsEnabled = enabled && (CanResetChannel?.Invoke() ?? false),
                };
                item.Click += (_, _) => OnResetChannel?.Invoke();
                menu.Items.Add(item);
            }
            return menu;
        }

        int? targetDeleteIndex = null;
        if (pointerLocation is { } loc)
        {
            var norm = Normalized(loc);
            var (tolX, tolY) = HitTolerance;
            if (pointSession.HitPointIndex(norm.X, norm.Y, tolX, tolY) is { } hitIdx)
                SetSelectedPointInternal(hitIdx);
            targetDeleteIndex = pointSession.HitInteriorPointIndex(norm.X, norm.Y, tolX, tolY);
        }
        else if (selectedPoint is { } sel && value.Mode == ToneCurveMode.Custom && value.IsInterior(sel))
        {
            targetDeleteIndex = sel;
        }

        var deleteItem = new MenuItem
        {
            Header = Loc.Text("删除控制点"),
            IsEnabled = enabled && allowsPointEditing && targetDeleteIndex.HasValue,
        };
        if (targetDeleteIndex is { } delIdx)
            deleteItem.Click += (_, _) => pointSession.RemovePoint(delIdx);
        menu.Items.Add(deleteItem);

        if (OnResetChannel != null)
        {
            var resetOne = new MenuItem
            {
                Header = Loc.Text("重置这条曲线"),
                IsEnabled = enabled && (CanResetChannel?.Invoke() ?? false),
            };
            resetOne.Click += (_, _) => OnResetChannel?.Invoke();
            menu.Items.Add(resetOne);
        }
        if (OnResetAll != null)
        {
            var resetAll = new MenuItem
            {
                Header = Loc.Text("重置全部曲线"),
                IsEnabled = enabled && (CanResetAll?.Invoke() ?? false),
            };
            resetAll.Click += (_, _) => OnResetAll?.Invoke();
            menu.Items.Add(resetAll);
        }
        return menu;
    }

    internal ContextMenu OpenCanvasContextMenu(Point? pointerLocation)
    {
        var menu = BuildContextMenu(pointerLocation);
        ContextMenu = menu;
        menu.PlacementTarget = this;
        if (pointerLocation is { } loc)
        {
            menu.Placement = PlacementMode.RelativePoint;
            menu.HorizontalOffset = loc.X;
            menu.VerticalOffset = loc.Y;
        }
        else
        {
            menu.Placement = PlacementMode.Center;
        }
        menu.IsOpen = true;
        return menu;
    }
}
