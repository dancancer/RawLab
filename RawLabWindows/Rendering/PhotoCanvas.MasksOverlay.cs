using System.Windows;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed partial class PhotoCanvas
{
    private void DrawLocalOverlay()
    {
        using var dc = localOverlayVisual.RenderOpen();
        if (ImageBounds.IsEmpty || GeometryEditing || ComparisonEnabled)
            return;

        if (objectSelectActive)
        {
            DrawObjectSelectOverlay(dc);
            return;
        }

        if (localEditMode == LocalCanvasEditMode.LocalMasks)
            DrawLocalMaskOverlay(dc);
        else if (localEditMode == LocalCanvasEditMode.SpotHeal)
            DrawSpotHealOverlay(dc);
    }

    private void DrawLocalMaskOverlay(DrawingContext dc)
    {
        var primaryPen = new Pen(Brushes.White, 1.5);
        var shadowPen = new Pen(new SolidColorBrush(Color.FromArgb(170, 0, 0, 0)), 3.0);
        var comp = ActiveMaskComponent;
        if (comp?.Kind == LocalMaskComponentKind.LinearGradient && comp.Linear is { } lin)
        {
            var p0 = SourceNormToCanvas(lin.Start.X, lin.Start.Y);
            var p1 = SourceNormToCanvas(lin.End.X, lin.End.Y);
            var mid = new Point((p0.X + p1.X) * 0.5, (p0.Y + p1.Y) * 0.5);
            dc.DrawLine(shadowPen, p0, p1);
            dc.DrawLine(primaryPen, p0, p1);
            DrawHandle(dc, p0, Brushes.White, 5);
            DrawHandle(dc, mid, Brushes.HotPink, 4.5);
            DrawHandle(dc, p1, Brushes.White, 5);
        }
        else if (comp?.Kind == LocalMaskComponentKind.RadialGradient && comp.Radial is { } rad)
        {
            DrawRadialMaskOverlay(dc, primaryPen, shadowPen, rad);
        }
        else if (comp?.Kind is LocalMaskComponentKind.Brush or LocalMaskComponentKind.Raster)
        {
            DrawBrushMaskOverlay(dc, shadowPen);
        }
    }

    private void DrawRadialMaskOverlay(DrawingContext dc, Pen primaryPen, Pen shadowPen, LocalMaskRadialParams rad)
    {
        var (outW, outH) = CurrentOutputPixelSize();
        var pts = LocalMaskCanvasMath.ProjectRadialEllipsePoints(rad, outW, outH, localGeometry, 48);
        if (pts.Count >= 3)
        {
            var geo = new StreamGeometry();
            using (var ctx = geo.Open())
            {
                ctx.BeginFigure(new Point(ImageBounds.X + pts[0].OutX * ImageBounds.Width, ImageBounds.Y + pts[0].OutY * ImageBounds.Height), false, true);
                for (var i = 1; i < pts.Count; i++)
                    ctx.LineTo(new Point(ImageBounds.X + pts[i].OutX * ImageBounds.Width, ImageBounds.Y + pts[i].OutY * ImageBounds.Height), true, false);
            }
            geo.Freeze();
            dc.DrawGeometry(null, shadowPen, geo);
            dc.DrawGeometry(null, primaryPen, geo);
        }
        var rot = rad.RotationDeg * Math.PI / 180.0;
        var cos = Math.Cos(rot);
        var sin = Math.Sin(rot);
        DrawHandle(dc, SourceNormToCanvas(rad.Center.X, rad.Center.Y), Brushes.HotPink, 5);
        DrawHandle(dc, SourceNormToCanvas(rad.Center.X + rad.RadiusX * cos, rad.Center.Y + rad.RadiusX * sin), Brushes.White, 4);
        DrawHandle(dc, SourceNormToCanvas(rad.Center.X - rad.RadiusY * sin, rad.Center.Y + rad.RadiusY * cos), Brushes.White, 4);
        DrawHandle(dc, SourceNormToCanvas(rad.Center.X + (rad.RadiusX + 0.06) * cos, rad.Center.Y + (rad.RadiusX + 0.06) * sin), Brushes.Gold, 4);
    }

    private void DrawBrushMaskOverlay(DrawingContext dc, Pen shadowPen)
    {
        if (showMaskOverlay && activeBrushPoints.Count >= 1)
        {
            var p0 = SourceNormToCanvas(activeBrushPoints[0].X, activeBrushPoints[0].Y);
            var rPx = Math.Max(2.0, ProjectRadiusPx(activeBrushPoints[0].X, activeBrushPoints[0].Y, brushToolRadius));
            var innerR = Math.Max(1.0, rPx * Math.Max(0.0, 1.0 - brushToolFeather / 100.0));
            var midR = (innerR + rPx) * 0.5;
            var flowScale = Math.Clamp((brushToolFlow / 100.0) * Math.Max(0.15, brushToolDensity / 100.0), 0.08, 1.0);
            var baseColor = brushToolErase
                ? Color.FromRgb(56, 189, 248)
                : Color.FromRgb(255, 38, 191);
            var strokeGeo = new StreamGeometry();
            using (var ctx = strokeGeo.Open())
            {
                ctx.BeginFigure(p0, false, false);
                if (activeBrushPoints.Count == 1)
                {
                    ctx.LineTo(new Point(p0.X + 0.01, p0.Y), true, false);
                }
                else
                {
                    for (var i = 1; i < activeBrushPoints.Count; i++)
                        ctx.LineTo(SourceNormToCanvas(activeBrushPoints[i].X, activeBrushPoints[i].Y), true, false);
                }
            }
            strokeGeo.Freeze();
            dc.PushClip(new RectangleGeometry(ImageBounds));
            dc.PushOpacity((brushToolErase ? 0.40 : 0.52) * flowScale);
            var outerPen = new Pen(new SolidColorBrush(Color.FromArgb(60, baseColor.R, baseColor.G, baseColor.B)), rPx * 2.0)
            { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round, LineJoin = PenLineJoin.Round };
            var midPen = new Pen(new SolidColorBrush(Color.FromArgb(90, baseColor.R, baseColor.G, baseColor.B)), midR * 2.0)
            { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round, LineJoin = PenLineJoin.Round };
            var innerPen = new Pen(new SolidColorBrush(Color.FromArgb(150, baseColor.R, baseColor.G, baseColor.B)), innerR * 2.0)
            { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round, LineJoin = PenLineJoin.Round };
            dc.DrawGeometry(null, outerPen, strokeGeo);
            dc.DrawGeometry(null, midPen, strokeGeo);
            dc.DrawGeometry(null, innerPen, strokeGeo);
            dc.Pop();
            dc.Pop();
        }
        if (!SpacePanActive && panButton == null && localHoverCanvasPoint is { } hover && ImageBounds.Contains(hover))
        {
            var hoverSrc = CanvasToSourceNorm(hover);
            var rPx = ProjectRadiusPx(hoverSrc.SrcX, hoverSrc.SrcY, brushToolRadius);
            var ringPen = new Pen(brushToolErase ? Brushes.LightSkyBlue : Brushes.White, 1.5);
            if (brushToolErase) ringPen.DashStyle = DashStyles.Dash;
            dc.DrawEllipse(null, shadowPen, hover, rPx, rPx);
            dc.DrawEllipse(null, ringPen, hover, rPx, rPx);
        }
    }

    private void DrawSpotHealOverlay(DrawingContext dc)
    {
        var shadowPen = new Pen(new SolidColorBrush(Color.FromArgb(170, 0, 0, 0)), 2.5);
        for (var i = 0; i < spotHealSettings.Items.Count; i++)
        {
            var item = spotHealSettings.Items[i];
            var selected = i == selectedSpotIndex;
            var pen = new Pen(selected ? Brushes.Gold : Brushes.White, selected ? 2.0 : 1.2);
            if (!item.Enabled) pen.DashStyle = DashStyles.Dot;

            var tgtPt = SourceNormToCanvas(item.Target.X, item.Target.Y);
            var rPx = ProjectRadiusPx(item.Target.X, item.Target.Y, item.Radius);
            dc.DrawEllipse(null, shadowPen, tgtPt, rPx, rPx);
            dc.DrawEllipse(null, pen, tgtPt, rPx, rPx);

            if (item.Shape == SpotHealShape.Stroke && item.Points is { Count: >= 2 })
            {
                var geo = new StreamGeometry();
                using (var ctx = geo.Open())
                {
                    ctx.BeginFigure(SourceNormToCanvas(item.Points[0].X, item.Points[0].Y), false, false);
                    for (var k = 1; k < item.Points.Count; k++)
                        ctx.LineTo(SourceNormToCanvas(item.Points[k].X, item.Points[k].Y), true, false);
                }
                geo.Freeze();
                dc.DrawGeometry(null, pen, geo);
            }

            if (item.SourceMode == SpotHealSourceMode.Manual && item.Source is { } srcPt)
            {
                var cSrc = SourceNormToCanvas(srcPt.X, srcPt.Y);
                var srcPen = new Pen(Brushes.Cyan, 1.4) { DashStyle = DashStyles.Dash };
                dc.DrawLine(srcPen, cSrc, tgtPt);
                dc.DrawEllipse(null, srcPen, cSrc, rPx, rPx);
                DrawHandle(dc, cSrc, Brushes.Cyan, 4);
            }
        }

        if (activeSpotPoints.Count >= 2)
        {
            var geo = new StreamGeometry();
            using (var ctx = geo.Open())
            {
                ctx.BeginFigure(SourceNormToCanvas(activeSpotPoints[0].X, activeSpotPoints[0].Y), false, false);
                for (var i = 1; i < activeSpotPoints.Count; i++)
                    ctx.LineTo(SourceNormToCanvas(activeSpotPoints[i].X, activeSpotPoints[i].Y), true, false);
            }
            geo.Freeze();
            dc.DrawGeometry(null, new Pen(Brushes.Gold, 2.0), geo);
        }

        if (!SpacePanActive && panButton == null && localHoverCanvasPoint is { } hover && ImageBounds.Contains(hover))
        {
            var hoverSrc = CanvasToSourceNorm(hover);
            var rPx = ProjectRadiusPx(hoverSrc.SrcX, hoverSrc.SrcY, spotToolRadius);
            dc.DrawEllipse(null, shadowPen, hover, rPx, rPx);
            dc.DrawEllipse(null, new Pen(Brushes.White, 1.5), hover, rPx, rPx);
        }
    }

    private static void DrawHandle(DrawingContext dc, Point center, Brush fill, double radius)
    {
        dc.DrawEllipse(fill, new Pen(Brushes.Black, 1.2), center, radius, radius);
    }
}
