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
    internal BitmapSource? MaskOverlayBitmapForTests => maskOverlayBitmap;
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
        NewLinear,
        RadialCenter,
        RadialRadiusX,
        RadialRadiusY,
        RadialRotate,
        BrushStroke,
        SpotTarget,
        SpotSource,
        NewSpot
    }

    // 在空白处按下后，移动够这个距离才算拖动，否则是单击。
    private const double LocalDragThreshold = 4.0;
    private LocalDragKind localDragKind = LocalDragKind.None;
    private bool localDragMoved;
    private Point localDragStartCanvas;
    private Point localDragCanvas;
    private (double X, double Y) localDragStartSource;
    private LocalMaskLinearParams? localDragInitialLinear;
    private LocalMaskRadialParams? localDragInitialRadial;
    private readonly List<LocalMaskPoint> activeBrushPoints = [];
    private readonly List<SpotHealPoint> activeSpotPoints = [];
    private int dragSpotItemIndex = -1;
    internal Action? ReleaseMouseCaptureOverride { get; set; }

    internal event Action<LocalMaskStackSettings, bool>? MaskStackChangedFromCanvas;
    internal event Action<SpotHealSettings, int, bool>? SpotHealChangedFromCanvas;
    internal event Action<int>? SpotSelectionChangedFromCanvas;
    internal event Action? LocalDragCancelled;
    internal bool LocalDragActive => localDragKind != LocalDragKind.None;
    internal LocalCanvasEditMode LocalEditMode => localEditMode;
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
        var dragTarget = LocalDragTarget;
        if (modeChanged && mode != LocalCanvasEditMode.None)
        {
            pendingZoomClick = false;
            CancelHold();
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
        // 工具或拖动的对象换了，松手时就会改到别处，或者根本不提交；和按 Esc 一样结束。
        // 撤回时会再次进入这里，所以要等新状态都写好。
        if (modeChanged || dragTarget != LocalDragTarget) CancelLocalDrag();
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
        if (objectSelectActive)
        {
            if (objectSelectOverlayBitmap != null)
                dc.DrawImage(objectSelectOverlayBitmap, new Rect(0, 0, 1, 1));
            return;
        }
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

    // 拖动会改到的图层和组件，或污点；新污点还不属于任何对象。
    private (string? Owner, string? Item) LocalDragTarget => localDragKind switch
    {
        LocalDragKind.None or LocalDragKind.NewSpot => default,
        LocalDragKind.SpotTarget or LocalDragKind.SpotSource =>
            (null, selectedSpotIndex == dragSpotItemIndex ? spotHealSettings.Items.ElementAtOrDefault(dragSpotItemIndex)?.Id : null),
        _ => (localMaskStack.Layers.ElementAtOrDefault(selectedMaskLayerIndex)?.Id, ActiveMaskComponent?.Id)
    };

    internal bool HandleLocalDown(Point point)
    {
        if (GeometryEditing || ComparisonEnabled || ImageBounds.IsEmpty)
            return false;

        if (HandleObjectSelectDown(point))
            return true;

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

        localDragStartCanvas = localDragCanvas = point;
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
            localDragStartSource = src;

            if ((point - pStart).Length <= 14) localDragKind = LocalDragKind.LinearStart;
            else if ((point - pEnd).Length <= 14) localDragKind = LocalDragKind.LinearEnd;
            else if ((point - pMid).Length <= 14) localDragKind = LocalDragKind.LinearMove;
            else if (ImageBounds.Contains(point))
            {
                localDragKind = LocalDragKind.NewLinear;
                var start = LocalMaskPoint.Canonicalize(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3));
                localDragInitialLinear = lin with { Start = start, End = start };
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

        if (comp.Kind is LocalMaskComponentKind.Brush or LocalMaskComponentKind.Raster)
        {
            if (!ImageBounds.Contains(point)) return false;
            var layer = localMaskStack.Layers[selectedMaskLayerIndex];
            if (comp.Kind == LocalMaskComponentKind.Raster
                ? LocalMaskBrushTarget.IsFull(localMaskStack, selectedMaskLayerIndex, brushToolErase)
                : (comp.Brush?.Strokes.Count ?? 0) >= LocalMaskLimits.MaxBrushStrokesPerComponent ||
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
        activeSpotPoints.Clear();
        activeSpotPoints.Add(new SpotHealPoint(Math.Clamp(src.SrcX, 0, 1), Math.Clamp(src.SrcY, 0, 1)));
        localHoverCanvasPoint = point;
        CaptureMouse();
        DrawLocalOverlay();
        return true;
    }

    internal bool HandleLocalMove(Point point)
    {
        localHoverCanvasPoint = ImageBounds.Contains(point) ? point : null;

        if (HandleObjectSelectMove(point))
            return true;

        if (localDragKind == LocalDragKind.None)
        {
            if (localEditMode != LocalCanvasEditMode.None)
                DrawLocalOverlay();
            return false;
        }
        localDragCanvas = point;
        if (!TrackLocalDrag(point))
        {
            DrawLocalOverlay();
            return true;
        }

        var src = CanvasToSourceNorm(point);
        switch (localDragKind)
        {
            case LocalDragKind.LinearStart when localDragInitialLinear is { } linS:
                ApplyLinearUpdate(linS with { Start = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: false);
                break;
            case LocalDragKind.LinearEnd or LocalDragKind.NewLinear when localDragInitialLinear is { } linE:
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
                // 修复范围按笔迹算，不看手柄位置；笔迹跟着手柄走，和 Mac 一样逐点停在照片边上。
                ApplySpotItemUpdate(dragSpotItemIndex, it => it.With(target: target, points: it.Points?.Select(p => new SpotHealPoint(
                    Math.Clamp(p.X + target.X - it.Target.X, 0, 1),
                    Math.Clamp(p.Y + target.Y - it.Target.Y, 0, 1)))), commit: false);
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

    // 手柄挪动一点就算拖动。拖动一旦开始，再拖回起点也算数。
    private bool TrackLocalDrag(Point point)
    {
        var distance = (point - localDragStartCanvas).Length;
        return localDragMoved |= localDragKind == LocalDragKind.NewLinear ? distance >= LocalDragThreshold : distance > 0;
    }

    internal bool HandleLocalUp(Point point)
    {
        if (HandleObjectSelectUp(point))
            return true;

        if (localDragKind == LocalDragKind.None)
            return false;

        // 单击只对画笔和新污点有意义；没拖动过的手柄和渐变不提交。
        var hasEdit = TrackLocalDrag(point) || localDragKind is LocalDragKind.BrushStroke or LocalDragKind.NewSpot;
        var kind = hasEdit ? localDragKind : LocalDragKind.None;
        var src = CanvasToSourceNorm(point);
        // 释放捕获时 WPF 会同步触发 LostMouseCapture；先结束拖动，待提交的笔触和起点才不会被当成中断的拖动清掉。
        localDragKind = LocalDragKind.None;
        ReleasePointerCapture();

        switch (kind)
        {
            case LocalDragKind.LinearStart when localDragInitialLinear is { } linS:
                ApplyLinearUpdate(linS with { Start = new LocalMaskPoint(Math.Clamp(src.SrcX, -2, 3), Math.Clamp(src.SrcY, -2, 3)) }, commit: true);
                break;
            case LocalDragKind.LinearEnd or LocalDragKind.NewLinear when localDragInitialLinear is { } linE:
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

        ResetLocalDrag();
        DrawLocalOverlay();
        return true;
    }

    private void ReleasePointerCapture()
    {
        if (ReleaseMouseCaptureOverride != null) ReleaseMouseCaptureOverride();
        else if (IsMouseCaptured) ReleaseMouseCapture();
    }

    // 鼠标还没松开就要收尾时，和在当前位置松开一样提交。
    internal bool FinishLocalDrag() => localDragKind != LocalDragKind.None && HandleLocalUp(localDragCanvas);

    // 放弃进行中的拖动。拖动时的预览已经写进设置，由窗口收到通知后还原。
    internal bool CancelLocalDrag()
    {
        if (localDragKind == LocalDragKind.None) return false;
        ResetLocalDrag();
        ReleasePointerCapture();
        LocalDragCancelled?.Invoke();
        DrawLocalOverlay();
        return true;
    }

    private void ResetLocalDrag()
    {
        localDragKind = LocalDragKind.None;
        localDragMoved = false;
        localDragInitialLinear = null;
        localDragInitialRadial = null;
        activeBrushPoints.Clear();
        activeSpotPoints.Clear();
        dragSpotItemIndex = -1;
    }

    private void CommitBrushStroke()
    {
        if (ActiveMaskComponent?.Kind == LocalMaskComponentKind.Raster && activeBrushPoints.Count > 0)
        {
            if (LocalMaskBrushTarget.Paint(localMaskStack, selectedMaskLayerIndex, NewBrushStroke(activeBrushPoints)) is not { } painted) return;
            localMaskStack = painted;
            MaskStackChangedFromCanvas?.Invoke(localMaskStack, true);
            return;
        }
        if (ActiveMaskComponent is not { Kind: LocalMaskComponentKind.Brush, Brush: { } brush } comp) return;
        if (activeBrushPoints.Count == 0) return;

        var layer = localMaskStack.Layers[selectedMaskLayerIndex];
        var remaining = Math.Max(0, LocalMaskLimits.MaxBrushPointsPerLayer - layer.TotalBrushPoints);
        if (remaining == 0 || brush.Strokes.Count >= LocalMaskLimits.MaxBrushStrokesPerComponent) return;

        var cap = Math.Min(LocalMaskLimits.MaxBrushPointsPerStroke, remaining);
        var pts = LocalMaskCanvasMath.DecimateMaskStrokePoints(activeBrushPoints, cap);
        var stroke = NewBrushStroke(pts);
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

    private LocalMaskBrushStroke NewBrushStroke(IEnumerable<LocalMaskPoint> points) => new(
        points, brushToolRadius, brushToolFeather, brushToolFlow, brushToolDensity, brushToolAutoMask, brushToolErase);

    private void CommitNewSpot(Point upPoint)
    {
        if (activeSpotPoints.Count == 0 || spotHealSettings.Items.Count >= SpotHealLimits.MaxItems) return;
        var dragged = (upPoint - localDragStartCanvas).Length >= LocalDragThreshold && activeSpotPoints.Count >= 2;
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
}
