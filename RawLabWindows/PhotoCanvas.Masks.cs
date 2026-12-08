using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal enum LocalCanvasEditMode
{
    None,
    LocalMasks,
    SpotHeal
}

public sealed partial class PhotoCanvas
{
    private readonly DrawingVisual maskOverlayDrawing = new();
    private readonly DrawingVisual localOverlayVisual = new();

    private BitmapSource? maskOverlayBitmap;
    private LocalCanvasEditMode localEditMode = LocalCanvasEditMode.None;
    private bool showMaskOverlay;
    private bool maskRangeEyedropperEnabled;

    private LocalMaskStackSettings localMaskStack = new();
    private int selectedMaskLayerIndex = -1;
    private int selectedMaskComponentIndex = -1;
    private double brushToolRadius = 0.05;
    private double brushToolFeather = 50.0;
    private double brushToolFlow = 100.0;
    private double brushToolDensity = 100.0;
    private bool brushToolErase;
    private bool brushToolAutoMask;

    private SpotHealSettings spotHealSettings = new();
    private int selectedSpotIndex = -1;
    private SpotHealMode spotToolMode = SpotHealMode.Heal;
    private SpotHealSourceMode spotToolSourceMode = SpotHealSourceMode.Auto;
    private double spotToolRadius = 0.02;
    private double spotToolFeather = 50.0;
    private double spotToolOpacity = 100.0;

    private GeometrySettings localGeometry = new();
    private Point? localHoverCanvasPoint;

    private enum LocalDragKind
    {
        None,
        LinearStart,
        LinearEnd,
        LinearMove,
        RadialCenter,
        RadialRadiusX,
        RadialRadiusY,
        RadialRotate,
        BrushStroke,
        SpotTarget,
        SpotSource,
        NewSpot
    }

    private LocalDragKind localDragKind = LocalDragKind.None;
    private Point localDragStartCanvas;
    private (double X, double Y) localDragStartSource;
    private LocalMaskLinearParams? localDragInitialLinear;
    private LocalMaskRadialParams? localDragInitialRadial;
    private readonly List<LocalMaskPoint> activeBrushPoints = [];
    private readonly List<SpotHealPoint> activeSpotPoints = [];
    private int dragSpotItemIndex = -1;

    internal event Action<LocalMaskStackSettings, bool>? MaskStackChangedFromCanvas;
    internal event Action<SpotHealSettings, int, bool>? SpotHealChangedFromCanvas;
    internal event Action<int>? SpotSelectionChangedFromCanvas;
    internal event Action<Point>? MaskRangeEyedropperClicked;
    internal event Action? MaskRangeEyedropperCancelled;
    internal event Action? MaskRangeEyedropperRejected;

    internal bool MaskRangeEyedropperEnabled
    {
        get => maskRangeEyedropperEnabled;
        set
        {
            if (maskRangeEyedropperEnabled == value) return;
            maskRangeEyedropperEnabled = value;
            if (value) CancelLocalDrag();
            if (!GeometryEditing) UpdateCanvasCursor(lastHoverCanvasPoint);
            DrawLocalOverlay();
        }
    }

    internal void SetLocalOverlayState(
        LocalCanvasEditMode mode,
        bool overlayVisible,
        LocalMaskStackSettings masks,
        int layerIndex,
        int componentIndex,
        SpotHealSettings spotHeal,
        int spotIndex,
        GeometrySettings geometry,
        double brushRadius,
        double brushFeather,
        double brushFlow,
        double brushDensity,
        bool brushErase,
        bool brushAutoMask,
        SpotHealMode spotMode,
        SpotHealSourceMode spotSourceMode,
        double spotRadius,
        double spotFeather,
        double spotOpacity)
    {
        var modeChanged = localEditMode != mode;
        if (modeChanged)
        {
            CancelLocalDrag();
            if (mode != LocalCanvasEditMode.None)
            {
                pendingZoomClick = false;
                CancelHold();
            }
        }
        localEditMode = mode;
        if (modeChanged && !GeometryEditing)
            UpdateCanvasCursor(lastHoverCanvasPoint);
        showMaskOverlay = overlayVisible;
        localMaskStack = masks.Copy();
        selectedMaskLayerIndex = layerIndex;
        selectedMaskComponentIndex = componentIndex;
        spotHealSettings = spotHeal.Copy();
        selectedSpotIndex = spotIndex;
        localGeometry = geometry;
        brushToolRadius = brushRadius;
        brushToolFeather = brushFeather;
        brushToolFlow = brushFlow;
        brushToolDensity = brushDensity;
        brushToolErase = brushErase;
        brushToolAutoMask = brushAutoMask;
        spotToolMode = spotMode;
        spotToolSourceMode = spotSourceMode;
        spotToolRadius = spotRadius;
        spotToolFeather = spotFeather;
        spotToolOpacity = spotOpacity;
        DrawMaskOverlayVisual();
        DrawLocalOverlay();
    }

    internal void SetMaskOverlayBitmap(BitmapSource? bitmap)
    {
        if (ReferenceEquals(maskOverlayBitmap, bitmap)) return;
        maskOverlayBitmap = bitmap;
        DrawMaskOverlayVisual();
    }

    internal void ClearMaskOverlayBitmap()
    {
        if (maskOverlayBitmap == null) return;
        maskOverlayBitmap = null;
        DrawMaskOverlayVisual();
    }

    private void DrawMaskOverlayVisual()
    {
        using var dc = maskOverlayDrawing.RenderOpen();
        if (!showMaskOverlay || maskOverlayBitmap == null || localEditMode == LocalCanvasEditMode.SpotHeal)
            return;
        dc.DrawImage(maskOverlayBitmap, new Rect(0, 0, 1, 1));
    }

    private (int OutW, int OutH) CurrentOutputPixelSize()
    {
        if (image != null)
        {
            var sz = ImagePixelSize(image);
            if (sz.Width > 0 && sz.Height > 0)
                return (Math.Max(1, (int)Math.Round(sz.Width)), Math.Max(1, (int)Math.Round(sz.Height)));
        }
        if (!ImageBounds.IsEmpty && ImageBounds.Width > 0 && ImageBounds.Height > 0)
            return (Math.Max(1, (int)Math.Round(ImageBounds.Width)), Math.Max(1, (int)Math.Round(ImageBounds.Height)));
        return (1600, 1067);
    }

    private Point SourceNormToCanvas(double sx, double sy)
    {
        var (outW, outH) = CurrentOutputPixelSize();
        var (ox, oy) = LocalMaskCanvasMath.SourceNormToOutputNorm(sx, sy, outW, outH, localGeometry);
        return new Point(ImageBounds.X + ox * ImageBounds.Width, ImageBounds.Y + oy * ImageBounds.Height);
    }

    private (double SrcX, double SrcY) CanvasToSourceNorm(Point canvasPt)
    {
        var ox = (canvasPt.X - ImageBounds.X) / Math.Max(1.0, ImageBounds.Width);
        var oy = (canvasPt.Y - ImageBounds.Y) / Math.Max(1.0, ImageBounds.Height);
        var (outW, outH) = CurrentOutputPixelSize();
        return LocalMaskCanvasMath.OutputNormToSourceNorm(ox, oy, outW, outH, localGeometry);
    }

    private double ProjectRadiusPx(double srcX, double srcY, double srcRadiusNorm)
    {
        var (outW, outH) = CurrentOutputPixelSize();
        return LocalMaskCanvasMath.ProjectSourceNormRadiusToCanvas(
            srcX, srcY, srcRadiusNorm, outW, outH, localGeometry, ImageBounds.Width, ImageBounds.Height);
    }

    private LocalMaskComponent? ActiveMaskComponent =>
        selectedMaskLayerIndex >= 0 && selectedMaskLayerIndex < localMaskStack.Layers.Count &&
        selectedMaskComponentIndex >= 0 && selectedMaskComponentIndex < localMaskStack.Layers[selectedMaskLayerIndex].Components.Count
            ? localMaskStack.Layers[selectedMaskLayerIndex].Components[selectedMaskComponentIndex]
            : null;

    private bool HandleLocalDown(Point point)
    {
        if (GeometryEditing || ComparisonEnabled || ImageBounds.IsEmpty)
            return false;

        if (maskRangeEyedropperEnabled)
        {
            if (ImageBounds.Contains(point))
            {
                var norm = new Point(
                    Math.Clamp((point.X - ImageBounds.X) / Math.Max(1.0, ImageBounds.Width), 0.0, 1.0),
                    Math.Clamp((point.Y - ImageBounds.Y) / Math.Max(1.0, ImageBounds.Height), 0.0, 1.0));
                MaskRangeEyedropperClicked?.Invoke(norm);
            }
            else
            {
                MaskRangeEyedropperRejected?.Invoke();
            }
            return true;
        }

        if (localEditMode == LocalCanvasEditMode.LocalMasks)
            return BeginLocalMaskDown(point);

        if (localEditMode == LocalCanvasEditMode.SpotHeal)
            return BeginSpotHealDown(point);

        return false;
    }

    private bool BeginLocalMaskDown(Point point)
    {
        var comp = ActiveMaskComponent;
        if (comp == null) return false;

        var src = CanvasToSourceNorm(point);
        if (comp.Kind == LocalMaskComponentKind.LinearGradient && comp.Linear is { } lin)
        {
            var pStart = SourceNormToCanvas(lin.Start.X, lin.Start.Y);
            var pEnd = SourceNormToCanvas(lin.End.X, lin.End.Y);
            var pMid = new Point((pStart.X + pEnd.X) * 0.5, (pStart.Y + pEnd.Y) * 0.5);
            localDragInitialLinear = lin;
            localDragStartCanvas = point;
            localDragStartSource = src;

            if ((point - pStart).Length <= 14) localDragKind = LocalDragKind.LinearStart;
            else if ((point - pEnd).Length <= 14) localDragKind = LocalDragKind.LinearEnd;
            else if ((point - pMid).Length <= 14) localDragKind = LocalDragKind.LinearMove;
            else if (ImageBounds.Contains(point))
            {
                localDragKind = LocalDragKind.LinearEnd;
                var nextLin = lin with
                {
                    Start = LocalMaskPoint.Canonicalize(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)),
                    End = LocalMaskPoint.Canonicalize(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3))
                };
                localDragInitialLinear = nextLin;
                ApplyLinearUpdate(nextLin, commit: false);
            }
            else return false;

            CaptureMouse();
            DrawLocalOverlay();
            return true;
        }

        if (comp.Kind == LocalMaskComponentKind.RadialGradient && comp.Radial is { } rad)
        {
            var pCenter = SourceNormToCanvas(rad.Center.X, rad.Center.Y);
            var (outW, outH) = CurrentOutputPixelSize();
            var rot = rad.RotationDeg * Math.PI / 180.0;
            var cos = Math.Cos(rot);
            var sin = Math.Sin(rot);
            var pRx = SourceNormToCanvas(rad.Center.X + rad.RadiusX * cos, rad.Center.Y + rad.RadiusX * sin);
            var pRy = SourceNormToCanvas(rad.Center.X - rad.RadiusY * sin, rad.Center.Y + rad.RadiusY * cos);
            var pRot = SourceNormToCanvas(rad.Center.X + (rad.RadiusX + 0.06) * cos, rad.Center.Y + (rad.RadiusX + 0.06) * sin);

            localDragInitialRadial = rad;
            localDragStartCanvas = point;
            localDragStartSource = src;

            if ((point - pCenter).Length <= 14) localDragKind = LocalDragKind.RadialCenter;
            else if ((point - pRx).Length <= 14) localDragKind = LocalDragKind.RadialRadiusX;
            else if ((point - pRy).Length <= 14) localDragKind = LocalDragKind.RadialRadiusY;
            else if ((point - pRot).Length <= 14) localDragKind = LocalDragKind.RadialRotate;
            else return false;

            _ = outW;
            _ = outH;
            CaptureMouse();
            DrawLocalOverlay();
            return true;
        }

        if (comp.Kind == LocalMaskComponentKind.Brush)
        {
            if (!ImageBounds.Contains(point)) return false;
            var layer = localMaskStack.Layers[selectedMaskLayerIndex];
            if ((comp.Brush?.Strokes.Count ?? 0) >= LocalMaskLimits.MaxBrushStrokesPerComponent ||
                layer.TotalBrushPoints >= LocalMaskLimits.MaxBrushPointsPerLayer)
                return false;

            localDragKind = LocalDragKind.BrushStroke;
            activeBrushPoints.Clear();
            activeBrushPoints.Add(new LocalMaskPoint(Math.Clamp(src.SrcX, -1, 2), Math.Clamp(src.SrcY, -1, 2)));
            localHoverCanvasPoint = point;
            CaptureMouse();
            DrawLocalOverlay();
            return true;
        }

        return false;
    }

    private bool BeginSpotHealDown(Point point)
    {
        for (var i = 0; i < spotHealSettings.Items.Count; i++)
        {
            var item = spotHealSettings.Items[i];
            if (item.SourceMode == SpotHealSourceMode.Manual && item.Source is { } s)
            {
                var pSrc = SourceNormToCanvas(s.X, s.Y);
                if ((point - pSrc).Length <= 14)
                {
                    dragSpotItemIndex = i;
                    localDragKind = LocalDragKind.SpotSource;
                    selectedSpotIndex = i;
                    SpotSelectionChangedFromCanvas?.Invoke(i);
                    CaptureMouse();
                    DrawLocalOverlay();
                    return true;
                }
            }
            var pTgt = SourceNormToCanvas(item.Target.X, item.Target.Y);
            if ((point - pTgt).Length <= 14)
            {
                dragSpotItemIndex = i;
                localDragKind = LocalDragKind.SpotTarget;
                selectedSpotIndex = i;
                SpotSelectionChangedFromCanvas?.Invoke(i);
                CaptureMouse();
                DrawLocalOverlay();
                return true;
            }
        }

        if (!ImageBounds.Contains(point) || spotHealSettings.Items.Count >= SpotHealLimits.MaxItems)
            return false;

        var src = CanvasToSourceNorm(point);
        if (src.SrcX is < 0 or > 1 || src.SrcY is < 0 or > 1) return false;
        localDragKind = LocalDragKind.NewSpot;
        localDragStartCanvas = point;
        activeSpotPoints.Clear();
        activeSpotPoints.Add(new SpotHealPoint(Math.Clamp(src.SrcX, 0, 1), Math.Clamp(src.SrcY, 0, 1)));
        localHoverCanvasPoint = point;
        CaptureMouse();
        DrawLocalOverlay();
        return true;
    }

    private bool HandleLocalMove(Point point)
    {
        localHoverCanvasPoint = ImageBounds.Contains(point) ? point : null;

        if (localDragKind == LocalDragKind.None)
        {
            if (localEditMode != LocalCanvasEditMode.None)
                DrawLocalOverlay();
            return false;
        }

        var src = CanvasToSourceNorm(point);
        switch (localDragKind)
        {
            case LocalDragKind.LinearStart when localDragInitialLinear is { } linS:
                ApplyLinearUpdate(linS with { Start = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: false);
                break;
            case LocalDragKind.LinearEnd when localDragInitialLinear is { } linE:
                ApplyLinearUpdate(linE with { End = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: false);
                break;
            case LocalDragKind.LinearMove when localDragInitialLinear is { } linM:
            {
                var dx = src.SrcX - localDragStartSource.X;
                var dy = src.SrcY - localDragStartSource.Y;
                ApplyLinearUpdate(linM with
                {
                    Start = new LocalMaskPoint(Math.Clamp(linM.Start.X + dx, -2, 3), Math.Clamp(linM.Start.Y + dy, -2, 3)),
                    End = new LocalMaskPoint(Math.Clamp(linM.End.X + dx, -2, 3), Math.Clamp(linM.End.Y + dy, -2, 3))
                }, commit: false);
                break;
            }
            case LocalDragKind.RadialCenter when localDragInitialRadial is { } radC:
                ApplyRadialUpdate(radC with { Center = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: false);
                break;
            case LocalDragKind.RadialRadiusX when localDragInitialRadial is { } radX:
            {
                var dist = double.Hypot(src.SrcX - radX.Center.X, src.SrcY - radX.Center.Y);
                ApplyRadialUpdate(radX with { RadiusX = Math.Clamp(dist, 0.0001, 4.0) }, commit: false);
                break;
            }
            case LocalDragKind.RadialRadiusY when localDragInitialRadial is { } radY:
            {
                var dist = double.Hypot(src.SrcX - radY.Center.X, src.SrcY - radY.Center.Y);
                ApplyRadialUpdate(radY with { RadiusY = Math.Clamp(dist, 0.0001, 4.0) }, commit: false);
                break;
            }
            case LocalDragKind.RadialRotate when localDragInitialRadial is { } radR:
            {
                var deg = Math.Atan2(src.SrcY - radR.Center.Y, src.SrcX - radR.Center.X) * (180.0 / Math.PI);
                ApplyRadialUpdate(radR with { RotationDeg = Math.Clamp(deg, -180.0, 180.0) }, commit: false);
                break;
            }
            case LocalDragKind.BrushStroke:
            {
                var pt = new LocalMaskPoint(Math.Clamp(src.SrcX, -1, 2), Math.Clamp(src.SrcY, -1, 2));
                var last = activeBrushPoints[^1];
                var spacing = Math.Max(0.002, brushToolRadius * 0.25);
                if (double.Hypot(pt.X - last.X, pt.Y - last.Y) >= spacing)
                    activeBrushPoints.Add(pt);
                break;
            }
            case LocalDragKind.SpotTarget when dragSpotItemIndex >= 0 && dragSpotItemIndex < spotHealSettings.Items.Count:
            {
                var target = new SpotHealPoint(Math.Clamp(src.SrcX, 0, 1), Math.Clamp(src.SrcY, 0, 1));
                ApplySpotItemUpdate(dragSpotItemIndex, it => it.With(target: target), commit: false);
                break;
            }
            case LocalDragKind.SpotSource when dragSpotItemIndex >= 0 && dragSpotItemIndex < spotHealSettings.Items.Count:
            {
                var sourcePt = new SpotHealPoint(Math.Clamp(src.SrcX, 0, 1), Math.Clamp(src.SrcY, 0, 1));
                ApplySpotItemUpdate(dragSpotItemIndex, it => it.With(source: sourcePt), commit: false);
                break;
            }
            case LocalDragKind.NewSpot:
            {
                var pt = new SpotHealPoint(Math.Clamp(src.SrcX, 0, 1), Math.Clamp(src.SrcY, 0, 1));
                var last = activeSpotPoints[^1];
                var spacing = Math.Max(0.002, spotToolRadius * 0.25);
                if (double.Hypot(pt.X - last.X, pt.Y - last.Y) >= spacing)
                    activeSpotPoints.Add(pt);
                break;
            }
        }

        DrawLocalOverlay();
        return true;
    }

    private bool HandleLocalUp(Point point)
    {
        if (localDragKind == LocalDragKind.None)
            return false;

        var kind = localDragKind;
        var src = CanvasToSourceNorm(point);
        if (IsMouseCaptured) ReleaseMouseCapture();

        switch (kind)
        {
            case LocalDragKind.LinearStart when localDragInitialLinear is { } linS:
                ApplyLinearUpdate(linS with { Start = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: true);
                break;
            case LocalDragKind.LinearEnd when localDragInitialLinear is { } linE:
                ApplyLinearUpdate(linE with { End = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: true);
                break;
            case LocalDragKind.LinearMove when localDragInitialLinear is { } linM:
            {
                var dx = src.SrcX - localDragStartSource.X;
                var dy = src.SrcY - localDragStartSource.Y;
                ApplyLinearUpdate(linM with
                {
                    Start = new LocalMaskPoint(Math.Clamp(linM.Start.X + dx, -2, 3), Math.Clamp(linM.Start.Y + dy, -2, 3)),
                    End = new LocalMaskPoint(Math.Clamp(linM.End.X + dx, -2, 3), Math.Clamp(linM.End.Y + dy, -2, 3))
                }, commit: true);
                break;
            }
            case LocalDragKind.RadialCenter when localDragInitialRadial is { } radC:
                ApplyRadialUpdate(radC with { Center = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: true);
                break;
            case LocalDragKind.RadialRadiusX when localDragInitialRadial is { } radX:
                ApplyRadialUpdate(radX with { RadiusX = Math.Clamp(double.Hypot(src.SrcX - radX.Center.X, src.SrcY - radX.Center.Y), 0.0001, 4.0) }, commit: true);
                break;
            case LocalDragKind.RadialRadiusY when localDragInitialRadial is { } radY:
                ApplyRadialUpdate(radY with { RadiusY = Math.Clamp(double.Hypot(src.SrcX - radY.Center.X, src.SrcY - radY.Center.Y), 0.0001, 4.0) }, commit: true);
                break;
            case LocalDragKind.RadialRotate when localDragInitialRadial is { } radR:
                ApplyRadialUpdate(radR with { RotationDeg = Math.Clamp(Math.Atan2(src.SrcY - radR.Center.Y, src.SrcX - radR.Center.X) * (180.0 / Math.PI), -180.0, 180.0) }, commit: true);
                break;
            case LocalDragKind.BrushStroke:
                CommitBrushStroke();
                break;
            case LocalDragKind.SpotTarget:
            case LocalDragKind.SpotSource:
                SpotHealChangedFromCanvas?.Invoke(spotHealSettings, selectedSpotIndex, true);
                break;
            case LocalDragKind.NewSpot:
                CommitNewSpot(point);
                break;
        }

        CancelLocalDrag();
        DrawLocalOverlay();
        return true;
    }

    private void CancelLocalDrag()
    {
        localDragKind = LocalDragKind.None;
        localDragInitialLinear = null;
        localDragInitialRadial = null;
        activeBrushPoints.Clear();
        activeSpotPoints.Clear();
        dragSpotItemIndex = -1;
    }

    private void CommitBrushStroke()
    {
        if (ActiveMaskComponent is not { Kind: LocalMaskComponentKind.Brush, Brush: { } brush } comp) return;
        if (activeBrushPoints.Count == 0) return;

        var layer = localMaskStack.Layers[selectedMaskLayerIndex];
        var remaining = Math.Max(0, LocalMaskLimits.MaxBrushPointsPerLayer - layer.TotalBrushPoints);
        if (remaining == 0 || brush.Strokes.Count >= LocalMaskLimits.MaxBrushStrokesPerComponent) return;

        var cap = Math.Min(LocalMaskLimits.MaxBrushPointsPerStroke, remaining);
        var pts = LocalMaskCanvasMath.DecimateMaskStrokePoints(activeBrushPoints, cap);
        var stroke = new LocalMaskBrushStroke(
            pts,
            brushToolRadius,
            brushToolFeather,
            brushToolFlow,
            brushToolDensity,
            brushToolAutoMask,
            brushToolErase);
        stroke.Validate();

        var nextStrokes = brush.Strokes.Concat([stroke]).ToList();
        var nextComp = comp.With(brush: new LocalMaskBrushParams(nextStrokes));
        var comps = layer.Components.ToList();
        comps[selectedMaskComponentIndex] = nextComp;
        var layers = localMaskStack.Layers.ToList();
        layers[selectedMaskLayerIndex] = layer.With(components: comps);
        localMaskStack = new LocalMaskStackSettings(layers);
        MaskStackChangedFromCanvas?.Invoke(localMaskStack, true);
    }

    private void CommitNewSpot(Point upPoint)
    {
        if (activeSpotPoints.Count == 0 || spotHealSettings.Items.Count >= SpotHealLimits.MaxItems) return;
        var dragged = (upPoint - localDragStartCanvas).Length >= 4.0 && activeSpotPoints.Count >= 2;
        var target = activeSpotPoints[0];
        var manualSource = spotToolSourceMode == SpotHealSourceMode.Manual
            ? new SpotHealPoint(Math.Clamp(target.X + Math.Max(0.04, spotToolRadius * 2.2), 0.0, 1.0), target.Y)
            : (SpotHealPoint?)null;

        SpotHealItem item;
        if (dragged)
        {
            var remaining = Math.Max(0, SpotHealLimits.MaxTotalStrokePoints - spotHealSettings.TotalStrokePoints);
            if (remaining < 2)
            {
                item = new SpotHealItem(
                    id: Guid.NewGuid().ToString("N")[..12],
                    mode: spotToolMode,
                    shape: SpotHealShape.Circle,
                    sourceMode: spotToolSourceMode,
                    enabled: true,
                    radius: spotToolRadius,
                    feather: spotToolFeather,
                    opacity: spotToolOpacity,
                    target: target,
                    source: manualSource);
            }
            else
            {
                var pts = LocalMaskCanvasMath.DecimateSpotStrokePoints(activeSpotPoints, Math.Min(SpotHealLimits.MaxStrokePointsPerItem, remaining));
                item = new SpotHealItem(
                    id: Guid.NewGuid().ToString("N")[..12],
                    mode: spotToolMode,
                    shape: SpotHealShape.Stroke,
                    sourceMode: spotToolSourceMode,
                    enabled: true,
                    radius: spotToolRadius,
                    feather: spotToolFeather,
                    opacity: spotToolOpacity,
                    target: pts[0],
                    source: manualSource,
                    points: pts);
            }
        }
        else
        {
            item = new SpotHealItem(
                id: Guid.NewGuid().ToString("N")[..12],
                mode: spotToolMode,
                shape: SpotHealShape.Circle,
                sourceMode: spotToolSourceMode,
                enabled: true,
                radius: spotToolRadius,
                feather: spotToolFeather,
                opacity: spotToolOpacity,
                target: target,
                source: manualSource);
        }

        item.Validate();
        var items = spotHealSettings.Items.Concat([item]).ToList();
        spotHealSettings = new SpotHealSettings(items);
        selectedSpotIndex = items.Count - 1;
        SpotHealChangedFromCanvas?.Invoke(spotHealSettings, selectedSpotIndex, true);
    }

    private void ApplyLinearUpdate(LocalMaskLinearParams nextLinear, bool commit)
    {
        if (ActiveMaskComponent is not { Kind: LocalMaskComponentKind.LinearGradient } comp) return;
        var layer = localMaskStack.Layers[selectedMaskLayerIndex];
        var comps = layer.Components.ToList();
        comps[selectedMaskComponentIndex] = comp.With(linear: nextLinear);
        var layers = localMaskStack.Layers.ToList();
        layers[selectedMaskLayerIndex] = layer.With(components: comps);
        localMaskStack = new LocalMaskStackSettings(layers);
        MaskStackChangedFromCanvas?.Invoke(localMaskStack, commit);
    }

    private void ApplyRadialUpdate(LocalMaskRadialParams nextRadial, bool commit)
    {
        if (ActiveMaskComponent is not { Kind: LocalMaskComponentKind.RadialGradient } comp) return;
        var layer = localMaskStack.Layers[selectedMaskLayerIndex];
        var comps = layer.Components.ToList();
        comps[selectedMaskComponentIndex] = comp.With(radial: nextRadial);
        var layers = localMaskStack.Layers.ToList();
        layers[selectedMaskLayerIndex] = layer.With(components: comps);
        localMaskStack = new LocalMaskStackSettings(layers);
        MaskStackChangedFromCanvas?.Invoke(localMaskStack, commit);
    }

    private void ApplySpotItemUpdate(int index, Func<SpotHealItem, SpotHealItem> update, bool commit)
    {
        var items = spotHealSettings.Items.ToList();
        items[index] = update(items[index]);
        items[index].Validate();
        spotHealSettings = new SpotHealSettings(items);
        SpotHealChangedFromCanvas?.Invoke(spotHealSettings, index, commit);
    }

    private void DrawLocalOverlay()
    {
        using var dc = localOverlayVisual.RenderOpen();
        if (ImageBounds.IsEmpty || GeometryEditing || ComparisonEnabled)
            return;

        if (localEditMode == LocalCanvasEditMode.LocalMasks)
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
            else if (comp?.Kind == LocalMaskComponentKind.Brush)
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
                if (!SpacePanActive && localHoverCanvasPoint is { } hover && ImageBounds.Contains(hover))
                {
                    var hoverSrc = CanvasToSourceNorm(hover);
                    var rPx = ProjectRadiusPx(hoverSrc.SrcX, hoverSrc.SrcY, brushToolRadius);
                    var ringPen = new Pen(brushToolErase ? Brushes.LightSkyBlue : Brushes.White, 1.5);
                    if (brushToolErase) ringPen.DashStyle = DashStyles.Dash;
                    dc.DrawEllipse(null, shadowPen, hover, rPx, rPx);
                    dc.DrawEllipse(null, ringPen, hover, rPx, rPx);
                }
            }
        }
        else if (localEditMode == LocalCanvasEditMode.SpotHeal)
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

            if (!SpacePanActive && localHoverCanvasPoint is { } hover && ImageBounds.Contains(hover))
            {
                var hoverSrc = CanvasToSourceNorm(hover);
                var rPx = ProjectRadiusPx(hoverSrc.SrcX, hoverSrc.SrcY, spotToolRadius);
                dc.DrawEllipse(null, shadowPen, hover, rPx, rPx);
                dc.DrawEllipse(null, new Pen(Brushes.White, 1.5), hover, rPx, rPx);
            }
        }
    }

    private static void DrawHandle(DrawingContext dc, Point center, Brush fill, double radius)
    {
        dc.DrawEllipse(fill, new Pen(Brushes.Black, 1.2), center, radius, radius);
    }
}
