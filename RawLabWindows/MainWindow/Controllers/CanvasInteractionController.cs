using System.Windows;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed class CanvasInteractionController
{
    internal sealed record Host(
        Func<string?> GetFile,
        Func<string?> GetLut,
        Func<Adjustments> GetSettings,
        Func<long> GetOpenRevision,
        Func<long> GetEditRevision,
        Func<OriginalIdentity?> GetCurrentViewSource,
        Func<bool> IsClosing,
        Func<bool> IsExporting,
        Func<bool> IsReady,
        Func<bool> IsSyncing,
        Func<bool> IsRenderFailed,
        Func<bool> IsLookAvailable,
        Func<bool> IsPreviewResizeEnabled,
        Func<bool> IsSchedulerBusy,
        Func<RenderedImage?> GetResult,
        Func<bool> IsComparing,
        Func<bool> IsShowingInspector,
        Func<EditorToolMode> GetToolMode,
        Func<EditorAdjustmentGroup?> GetExpandedGroup,
        Func<bool> HasEditGesture,
        Func<bool> IsDraggingOrInteracting,
        Action<bool> SetInteracting,
        Action ClearEditGesture,
        Action BeginEditGesture,
        Action CancelEditGesture,
        Action MarkEdited,
        Action RefreshControls,
        Action RefreshViewingFrames,
        Action RefreshHDRPresentation,
        Action UpdateBusy,
        Action Schedule,
        Action Pump,
        Action ClearTransferNoticesOnUserEdit,
        Action<RenderWork> SubmitWork,
        Func<bool> SaveEdits,
        Action StopEditSaveTimer,
        Func<SavedEdit> CaptureCurrentEdit,
        Func<AdjustmentSnapshot, AdjustmentOutcome> CommitCurrentEdit,
        Action<PhotoEditState> CompleteTransformCommit,
        Action<string, string, bool> SetSaveNotice,
        Action<Func<string>, bool> SetStatus,
        Func<string?> GetSaveNoticeTooltip,
        Action CancelViewingInput,
        Action ClearSharpenMaskPreview,
        Action EndHoldingBefore,
        Action RefreshInspection,
        Action ResetHslPointer,
        Action<bool> SetResultCanvasHslTargetEnabled,
        Func<bool> GetResultCanvasHslTargetEnabled,
        Func<bool> GetResultCanvasPointColorProbeEnabled,
        Func<bool> GetResultCanvasWbProbeEnabled,
        Action<bool> SetViewEnabled,
        Action FitViewport,
        Action RefreshComparisonLayout,
        Action EndTransformUi,
        Action HandleExternalEditsFileChange);

    private readonly TransformDraft transform = new();
    private long transformGeneration;
    private EditorEditSource? transformSource;
    private bool transformSaveFailed;
    private bool transformPreviewReady, savedTransformCompare;

    private readonly InspectionSessionState inspection = new();
    private (double X, double Y)? liveReferenceOutputPointOverride;
    private bool inspectionBodyCollapsed;
    private (int Width, int Height)? sourceNativeSize;
    private readonly InspectionOverlayCache inspectionOverlayCache = new(maxEntries: 4);
    private FocusPointInfo? cachedFocusPointInfo;
    private string? cachedFocusPointFile;
    private long cachedFocusPointOpenRevision = -1;
    private long focusPointGeneration;
    private bool focusPointLoading;

    private readonly CanvasProbeCoordinator canvasProbes = new();
    private readonly HslTargetInteraction hslTarget = new();
    private readonly CurveTargetInteraction curveTarget = new();
    private bool hslHistoryActive;
    private bool curveHistoryActive;
    private int hslTargetAxis;
    private ToneCurveChannel curveTargetChannel;
    private Point? hslTargetPoint, curveTargetPoint;
    private HslTargetAvailability? hslTargetNotice, curveTargetNotice;
    private RenderWork? hslAcceptedWork;
    private AdjustmentSnapshot? hslAcceptedSettings;
    private HslTargetRevision? hslAcceptedRevision;

    private string? pointColorProbeNotice;
    private bool wbProbeSampling;
    private ulong wbProbeToken;
    private string? wbProbeNotice;

    internal TransformDraft Transform => transform;
    internal long TransformGeneration { get => transformGeneration; set => transformGeneration = value; }
    internal EditorEditSource? TransformSource { get => transformSource; set => transformSource = value; }
    internal bool TransformSaveFailed { get => transformSaveFailed; set => transformSaveFailed = value; }
    internal bool TransformPreviewReady { get => transformPreviewReady; set => transformPreviewReady = value; }
    internal bool SavedTransformCompare { get => savedTransformCompare; set => savedTransformCompare = value; }

    internal InspectionSessionState Inspection => inspection;
    internal bool InspectionBodyCollapsed { get => inspectionBodyCollapsed; set => inspectionBodyCollapsed = value; }
    internal (int Width, int Height)? SourceNativeSize { get => sourceNativeSize; set => sourceNativeSize = value; }
    internal InspectionOverlayCache InspectionOverlayCache => inspectionOverlayCache;
    internal FocusPointInfo? CachedFocusPointInfo => cachedFocusPointInfo;
    internal long CachedFocusPointOpenRevision => cachedFocusPointOpenRevision;
    internal bool FocusPointLoading => focusPointLoading;

    internal CanvasProbeCoordinator CanvasProbes => canvasProbes;
    internal HslTargetInteraction HslTarget => hslTarget;
    internal CurveTargetInteraction CurveTarget => curveTarget;
    internal bool HslHistoryActive { get => hslHistoryActive; set => hslHistoryActive = value; }
    internal bool CurveHistoryActive { get => curveHistoryActive; set => curveHistoryActive = value; }
    internal int HslTargetAxis { get => hslTargetAxis; set => hslTargetAxis = value; }
    internal ToneCurveChannel CurveTargetChannel { get => curveTargetChannel; set => curveTargetChannel = value; }
    internal Point? HslTargetPoint { get => hslTargetPoint; set => hslTargetPoint = value; }
    internal Point? CurveTargetPoint { get => curveTargetPoint; set => curveTargetPoint = value; }
    internal HslTargetAvailability? HslTargetNotice { get => hslTargetNotice; set => hslTargetNotice = value; }
    internal HslTargetAvailability? CurveTargetNotice { get => curveTargetNotice; set => curveTargetNotice = value; }
    internal RenderWork? HslAcceptedWork { get => hslAcceptedWork; set => hslAcceptedWork = value; }
    internal AdjustmentSnapshot? HslAcceptedSettings { get => hslAcceptedSettings; set => hslAcceptedSettings = value; }
    internal HslTargetRevision? HslAcceptedRevision { get => hslAcceptedRevision; set => hslAcceptedRevision = value; }

    internal string? PointColorProbeNotice { get => pointColorProbeNotice; set => pointColorProbeNotice = value; }
    internal bool WbProbeSampling { get => wbProbeSampling; set => wbProbeSampling = value; }
    internal ulong WbProbeToken { get => wbProbeToken; set => wbProbeToken = value; }
    internal string? WbProbeNotice { get => wbProbeNotice; set => wbProbeNotice = value; }

    internal GeometrySettings PreviewGeometry(Adjustments settings) =>
        transform.Active ? transform.PreviewGeometry : settings.Geometry;

    internal LensSettings PreviewLens(Adjustments settings) =>
        transform.Active ? transform.Lens : settings.Lens;

    internal bool CanApplyTransform(
        bool schedulerBusy,
        bool previewResizeEnabled,
        RenderedImage? result,
        bool renderFailed,
        bool lookAvailable,
        bool exporting,
        bool geometryHasInvalidInput) =>
        transform.Dirty && transformPreviewReady && !schedulerBusy && !previewResizeEnabled &&
        result != null && !renderFailed && lookAvailable && !exporting &&
        (transform.Tool != TransformTool.Geometry || !geometryHasInvalidInput);

    internal void ResetForNewSource()
    {
        inspection.ResetForNewSource();
        liveReferenceOutputPointOverride = null;
        sourceNativeSize = null;
        inspectionOverlayCache.Clear();
        ClearFocusPointCache();
    }

    internal void ClearFocusPointCache()
    {
        Interlocked.Increment(ref focusPointGeneration);
        cachedFocusPointInfo = null;
        cachedFocusPointFile = null;
        cachedFocusPointOpenRevision = -1;
        focusPointLoading = false;
    }

    internal void RequestFocusPointInspection(
        string? file,
        long openRevision,
        Func<string?> getCurrentFile,
        Func<long> getCurrentOpenRevision,
        Func<bool> isClosing,
        Action<Action> dispatchUi,
        Action onCompleted,
        Func<string, FocusPointInfo>? inspectHook = null)
    {
        if (string.IsNullOrEmpty(file))
        {
            ClearFocusPointCache();
            return;
        }
        if (!focusPointLoading &&
            cachedFocusPointOpenRevision == openRevision &&
            StringComparer.OrdinalIgnoreCase.Equals(cachedFocusPointFile, file) &&
            cachedFocusPointInfo != null)
        {
            return;
        }
        if (focusPointLoading &&
            cachedFocusPointOpenRevision == openRevision &&
            StringComparer.OrdinalIgnoreCase.Equals(cachedFocusPointFile, file))
        {
            return;
        }

        var generation = Interlocked.Increment(ref focusPointGeneration);
        cachedFocusPointFile = file;
        cachedFocusPointOpenRevision = openRevision;
        cachedFocusPointInfo = null;
        focusPointLoading = true;
        var inspector = inspectHook ?? InspectionNative.InspectRawFocusPoint;
        _ = Task.Run(() => inspector(file))
            .ContinueWith(task => dispatchUi(() =>
            {
                if (isClosing() ||
                    Volatile.Read(ref focusPointGeneration) != generation ||
                    getCurrentOpenRevision() != openRevision ||
                    !StringComparer.OrdinalIgnoreCase.Equals(getCurrentFile(), file))
                {
                    return;
                }
                cachedFocusPointOpenRevision = openRevision;
                cachedFocusPointFile = file;
                cachedFocusPointInfo = task.IsCompletedSuccessfully
                    ? task.Result
                    : new FocusPointInfo(Available: false, Status: FocusPointStatus.Unavailable);
                focusPointLoading = false;
                onCompleted();
            }), TaskScheduler.Default);
    }

    internal FocusPointProjection? ActiveFocusPointProjection(
        string? file,
        long openRevision,
        RenderedImage? result,
        Adjustments settings,
        RenderEngine? engine)
    {
        if (!inspection.FocusPointOverlayEnabled ||
            string.IsNullOrEmpty(file) ||
            result == null ||
            (transform.Active && transform.Tool == TransformTool.Geometry) ||
            inspection.Overlay.IsActive() ||
            cachedFocusPointOpenRevision != openRevision ||
            !StringComparer.OrdinalIgnoreCase.Equals(cachedFocusPointFile, file) ||
            cachedFocusPointInfo is not { Available: true } info)
        {
            return null;
        }
        var geometry = PreviewGeometry(settings);
        return engine != null
            ? engine.ProjectFocusPoint(info, file, geometry)
            : InspectionNative.ProjectFocusPoint(info, geometry);
    }

    internal FocusPointStatus? FocusPointUnavailableStatus(
        string? file,
        long openRevision,
        RenderedImage? result,
        Adjustments settings,
        RenderEngine? engine)
    {
        if (!inspection.FocusPointOverlayEnabled ||
            string.IsNullOrEmpty(file) ||
            result == null ||
            (transform.Active && transform.Tool == TransformTool.Geometry) ||
            inspection.Overlay.IsActive() ||
            focusPointLoading ||
            cachedFocusPointOpenRevision != openRevision ||
            !StringComparer.OrdinalIgnoreCase.Equals(cachedFocusPointFile, file) ||
            cachedFocusPointInfo is not { } info)
        {
            return null;
        }
        if (!info.Available)
        {
            return info.Status == FocusPointStatus.Available ? FocusPointStatus.Unavailable : info.Status;
        }
        var projection = ActiveFocusPointProjection(file, openRevision, result, settings, engine);
        if (projection is { Visible: false })
        {
            return FocusPointStatus.OutsideCrop;
        }
        return null;
    }

    internal void ClearReferenceInspectionHover()
    {
        liveReferenceOutputPointOverride = null;
    }

    internal (int Width, int Height)? EffectiveInspectionSourceSize(RenderedImage? result, Adjustments settings)
    {
        if (sourceNativeSize is { } size) return size;
        if (result is { } r)
        {
            var w = r.NativeWidth > 0 ? r.NativeWidth : r.PixelWidth;
            var h = r.NativeHeight > 0 ? r.NativeHeight : r.PixelHeight;
            return GeometryCoordinateMapper.InferSourceSize(w, h, settings.Geometry);
        }
        return null;
    }

    internal bool UpdateInspectionHover(Point? normPoint)
    {
        (double X, double Y)? next = normPoint is { } p ? (p.X, p.Y) : null;
        if (inspection.LiveOutputPoint == next && liveReferenceOutputPointOverride == null) return false;
        liveReferenceOutputPointOverride = null;
        inspection.LiveOutputPoint = next;
        return true;
    }

    internal bool UpdateReferenceInspectionHover(
        Point? refNormPoint,
        ReferenceSourceKind? referenceSource,
        (int Width, int Height)? referenceSourceSize,
        GeometrySettings? referenceGeometry,
        RenderedImage? result,
        Adjustments settings)
    {
        if (refNormPoint is not { } rp)
        {
            if (inspection.LiveOutputPoint == null && liveReferenceOutputPointOverride == null) return false;
            liveReferenceOutputPointOverride = null;
            inspection.LiveOutputPoint = null;
            return true;
        }
        if (referenceSource is { Kind: ReferenceSourceKindType.Snapshot })
        {
            (double X, double Y)? nextOverride = (rp.X, rp.Y);
            var nextActive = ActiveOutputPointFromReference(rp.X, rp.Y, referenceSource, referenceSourceSize, referenceGeometry, result, settings);
            if (liveReferenceOutputPointOverride == nextOverride && inspection.LiveOutputPoint == nextActive)
                return false;
            liveReferenceOutputPointOverride = nextOverride;
            inspection.LiveOutputPoint = nextActive;
            return true;
        }
        return UpdateInspectionHover(refNormPoint);
    }

    internal (double X, double Y)? InspectionDisplayPoint(InspectionAnchor anchor, RenderedImage? result, Adjustments settings)
    {
        if (EffectiveInspectionSourceSize(result, settings) is not { } srcSize) return null;
        return GeometryCoordinateMapper.SourceNormToOutputNorm(anchor.SourceX, anchor.SourceY, srcSize.Width, srcSize.Height, settings.Geometry);
    }

    internal (double X, double Y)? InspectionReferenceDisplayPoint(
        InspectionAnchor anchor,
        ReferenceSourceKind? referenceSource,
        (int Width, int Height)? referenceSourceSize,
        GeometrySettings? referenceGeometry,
        RenderedImage? result,
        Adjustments settings)
    {
        if (referenceSource == null) return null;
        if (referenceSource.Kind == ReferenceSourceKindType.Snapshot)
        {
            if ((referenceSourceSize ?? EffectiveInspectionSourceSize(result, settings)) is not { } refSize ||
                referenceGeometry is not { } refGeom)
                return null;
            return GeometryCoordinateMapper.SourceNormToOutputNorm(anchor.SourceX, anchor.SourceY, refSize.Width, refSize.Height, refGeom);
        }
        if (InspectionDisplayPoint(anchor, result, settings) is not { } activeOut)
            return null;
        if (!double.IsFinite(activeOut.X) || !double.IsFinite(activeOut.Y) ||
            activeOut.X < 0.0 || activeOut.X > 1.0 || activeOut.Y < 0.0 || activeOut.Y > 1.0)
            return null;
        return activeOut;
    }

    internal (double X, double Y)? InspectionReferenceOutputPoint(
        double activeOutX,
        double activeOutY,
        ReferenceSourceKind? referenceSource,
        (int Width, int Height)? referenceSourceSize,
        GeometrySettings? referenceGeometry,
        RenderedImage? result,
        Adjustments settings)
    {
        if (referenceSource == null) return null;
        if (!double.IsFinite(activeOutX) || !double.IsFinite(activeOutY) ||
            activeOutX < 0.0 || activeOutX > 1.0 || activeOutY < 0.0 || activeOutY > 1.0)
            return null;
        if (referenceSource.Kind != ReferenceSourceKindType.Snapshot)
            return (activeOutX, activeOutY);
        if (EffectiveInspectionSourceSize(result, settings) is not { } activeSize ||
            referenceGeometry is not { } refGeom)
            return null;
        var refSize = referenceSourceSize ?? activeSize;
        if (GeometryCoordinateMapper.OutputNormToSourceNorm(activeOutX, activeOutY, activeSize.Width, activeSize.Height, settings.Geometry) is not { } src)
            return null;
        if (GeometryCoordinateMapper.SourceNormToOutputNorm(src.X, src.Y, refSize.Width, refSize.Height, refGeom) is not { } refOut)
            return null;
        if (!double.IsFinite(refOut.X) || !double.IsFinite(refOut.Y) ||
            refOut.X < 0.0 || refOut.X > 1.0 || refOut.Y < 0.0 || refOut.Y > 1.0)
            return null;
        return refOut;
    }

    internal (double X, double Y)? ActiveOutputPointFromReference(
        double refOutX,
        double refOutY,
        ReferenceSourceKind? referenceSource,
        (int Width, int Height)? referenceSourceSize,
        GeometrySettings? referenceGeometry,
        RenderedImage? result,
        Adjustments settings)
    {
        if (!double.IsFinite(refOutX) || !double.IsFinite(refOutY) ||
            refOutX < 0.0 || refOutX > 1.0 || refOutY < 0.0 || refOutY > 1.0)
            return null;
        if (referenceSource is not { Kind: ReferenceSourceKindType.Snapshot })
            return (refOutX, refOutY);
        if (EffectiveInspectionSourceSize(result, settings) is not { } activeSize ||
            referenceGeometry is not { } refGeom)
            return null;
        var refSize = referenceSourceSize ?? activeSize;
        if (GeometryCoordinateMapper.OutputNormToSourceNorm(refOutX, refOutY, refSize.Width, refSize.Height, refGeom) is not { } src)
            return null;
        if (GeometryCoordinateMapper.SourceNormToOutputNorm(src.X, src.Y, activeSize.Width, activeSize.Height, settings.Geometry) is not { } activeOut)
            return null;
        if (!double.IsFinite(activeOut.X) || !double.IsFinite(activeOut.Y) ||
            activeOut.X < 0.0 || activeOut.X > 1.0 || activeOut.Y < 0.0 || activeOut.Y > 1.0)
            return null;
        return activeOut;
    }

    internal (double X, double Y)? InspectionReferenceLiveOutputPoint(
        ReferenceSourceKind? referenceSource,
        (int Width, int Height)? referenceSourceSize,
        GeometrySettings? referenceGeometry,
        RenderedImage? result,
        Adjustments settings)
    {
        if (transform.Active && transform.Tool == TransformTool.Geometry) return null;
        if (referenceSource == null) return null;
        if (referenceSource.Kind == ReferenceSourceKindType.Snapshot && liveReferenceOutputPointOverride is { } overridePt)
            return overridePt;
        if (inspection.LiveOutputPoint is { } live)
            return InspectionReferenceOutputPoint(live.X, live.Y, referenceSource, referenceSourceSize, referenceGeometry, result, settings);
        return null;
    }

    internal InspectionColorSample? SampleInspectionReference(RenderedImage? referenceFrame, double outX, double outY) =>
        referenceFrame?.Image is { } image ? InspectionOverlayRenderer.SampleBitmap(image, outX, outY) : null;

    internal InspectionColorSample? SampleInspectionReferenceLive(
        ReferenceSourceKind? referenceSource,
        RenderedImage? referenceFrame,
        GeometrySettings? referenceGeometry,
        (int Width, int Height)? referenceSourceSize,
        RenderedImage? result,
        Adjustments settings)
    {
        if (transform.Active && transform.Tool == TransformTool.Geometry) return null;
        if (referenceSource == null || referenceFrame?.Image is not { } refImage) return null;

        if (inspection.LiveOutputPoint != null || liveReferenceOutputPointOverride != null)
        {
            return InspectionReferenceLiveOutputPoint(referenceSource, referenceSourceSize, referenceGeometry, result, settings) is { } liveRefPt
                ? InspectionOverlayRenderer.SampleBitmap(refImage, liveRefPt.X, liveRefPt.Y)
                : null;
        }

        if (inspection.SelectedAnchorId is { } selectedId)
        {
            var anchor = inspection.Anchors.FirstOrDefault(a => a.Id == selectedId);
            if (anchor.Id == selectedId &&
                InspectionReferenceDisplayPoint(anchor, referenceSource, referenceSourceSize, referenceGeometry, result, settings) is { } refPt)
                return InspectionOverlayRenderer.SampleBitmap(refImage, refPt.X, refPt.Y);
        }
        return null;
    }

    internal InspectionColorSample? SampleInspectionLive(bool showingBefore, RenderedImage? reference, RenderedImage? result, Adjustments settings)
    {
        if (transform.Active && transform.Tool == TransformTool.Geometry) return null;
        var targetImage = showingBefore ? reference?.Image : result?.Image;
        if (targetImage == null) return null;

        if (inspection.LiveOutputPoint is { } live)
            return InspectionOverlayRenderer.SampleBitmap(targetImage, live.X, live.Y);

        if (inspection.SelectedAnchorId is { } selectedId)
        {
            var anchor = inspection.Anchors.FirstOrDefault(a => a.Id == selectedId);
            if (anchor.Id == selectedId && InspectionDisplayPoint(anchor, result, settings) is { } outPt)
                return InspectionOverlayRenderer.SampleBitmap(targetImage, outPt.X, outPt.Y);
        }
        return null;
    }

    internal BitmapSource? EnsureInspectionOverlayBitmap(
        BitmapSource? baseBitmap,
        long openRevision,
        Func<long> getCurrentOpenRevision,
        Func<bool> isClosing,
        Action<Action> dispatchUi,
        Action refreshViewingFrames)
    {
        if (baseBitmap == null || inspection.Overlay == InspectionOverlayMode.None || (transform.Active && transform.Tool == TransformTool.Geometry))
            return baseBitmap;
        var mode = inspection.Overlay;
        if (mode == InspectionOverlayMode.NeutralGray50)
            return InspectionOverlayRenderer.CreateOverlayBitmap(baseBitmap, InspectionOverlayMode.NeutralGray50);

        if (inspectionOverlayCache.TryGet(baseBitmap, mode, out var cached))
            return cached;

        if (inspectionOverlayCache.TryBeginRender(baseBitmap, mode))
        {
            var capturedRevision = openRevision;
            _ = Task.Run(() => InspectionOverlayRenderer.CreateOverlayBitmap(baseBitmap, mode))
                .ContinueWith(task => dispatchUi(() =>
                {
                    if (!isClosing() && getCurrentOpenRevision() == capturedRevision && task.IsCompletedSuccessfully)
                    {
                        inspectionOverlayCache.CompleteRender(baseBitmap, mode, task.Result);
                        refreshViewingFrames();
                    }
                    else
                    {
                        inspectionOverlayCache.CancelRender(baseBitmap, mode);
                    }
                }), TaskScheduler.Default);
        }
        return baseBitmap;
    }

    internal static string OverlayModeTitle(InspectionOverlayMode mode) => mode switch
    {
        InspectionOverlayMode.SketchLuminance => Loc.Text("素描明度"),
        InspectionOverlayMode.WarmCoolBW => Loc.Text("冷暖反差黑白"),
        InspectionOverlayMode.OversaturationHeatmap => Loc.Text("过饱和熔断热力图"),
        InspectionOverlayMode.SkinHueAmplification => Loc.Text("肤色色相放大"),
        InspectionOverlayMode.NeutralGray50 => Loc.Text("50% 中性灰"),
        _ => Loc.Text("关闭观察层"),
    };

    internal void ActivateCanvasProbe(
        CanvasProbeMode mode,
        Action<CanvasProbeMode> cleanupDeactivatedProbe,
        Action endHoldingBefore,
        Action refreshInspection)
    {
        var transition = canvasProbes.Activate(mode);
        if (transition.Changed && transition.PreviousMode != CanvasProbeMode.None)
            cleanupDeactivatedProbe(transition.PreviousMode);
        endHoldingBefore();
        inspection.PinModeEnabled = false;
        refreshInspection();
    }

    internal void CancelAllCanvasProbes(
        bool includeInspectionPin,
        Action<CanvasProbeMode> cleanupDeactivatedProbe,
        Action refreshInspection)
    {
        var transition = canvasProbes.CancelAll();
        if (transition.Changed)
            cleanupDeactivatedProbe(transition.PreviousMode);
        if (includeInspectionPin && inspection.PinModeEnabled)
        {
            inspection.PinModeEnabled = false;
            refreshInspection();
        }
    }

    internal void CancelCanvasProbeInputs(
        Action<CanvasProbeMode> cleanupDeactivatedProbe,
        Action cancelHslTarget,
        Action cancelCurveTarget)
    {
        var transition = canvasProbes.CancelTransient();
        if (transition.Changed)
        {
            cleanupDeactivatedProbe(transition.PreviousMode);
            return;
        }
        switch (canvasProbes.ActiveMode)
        {
            case CanvasProbeMode.HslTarget:
                cancelHslTarget();
                break;
            case CanvasProbeMode.CurveTarget:
                cancelCurveTarget();
                break;
        }
    }

    internal void DeactivateCanvasProbeForTool(EditorAdjustmentTool tool, Action<CanvasProbeMode> cleanupDeactivatedProbe)
    {
        var transition = canvasProbes.DeactivateForTool(tool);
        if (transition.Changed)
            cleanupDeactivatedProbe(transition.PreviousMode);
    }

    internal bool TryHandleCanvasProbeEscape(Action<CanvasProbeMode> cleanupDeactivatedProbe)
    {
        if (!canvasProbes.TryConsumeEscape(out var transition)) return false;
        cleanupDeactivatedProbe(transition.PreviousMode);
        return true;
    }

    internal void ResetWbProbeState()
    {
        wbProbeSampling = false;
        wbProbeNotice = null;
        ++wbProbeToken;
    }

    internal bool CanUsePointColorProbe(string? file, Adjustments settings, bool closing, bool exporting, RenderedImage? result) =>
        file != null && !settings.IsHDREditing && !closing && !exporting && !transform.Active &&
        result?.Image != null &&
        settings.PointColor.Swatches.Count < AdjustmentFieldSpec.SubFields.PointColor.MaxSwatches;

    internal bool CanUseWbProbe(string? file, Adjustments settings, bool closing, bool exporting) =>
        file != null && !settings.IsHDREditing && !closing && !exporting && !transform.Active &&
        (PhotoInput.IsRaster(file) ? settings.MasterRecipeID == null : settings.AsShot != null) &&
        !PhotoInput.IsNormalX3f(file, settings);

    internal bool BeginTransform(
        TransformTool tool,
        Host host,
        Func<bool> resolveTransformDraft,
        Action<TransformTool> startTransformUi)
    {
        var file = host.GetFile();
        if (file == null || host.IsExporting() || (transform.Active && transform.Tool == tool)) return false;
        host.CancelViewingInput();
        host.ClearSharpenMaskPreview();
        if (!resolveTransformDraft()) return false;
        if (!host.SaveEdits())
        {
            var detail = host.GetSaveNoticeTooltip();
            host.SetStatus(() => string.IsNullOrWhiteSpace(detail)
                ? Loc.Text("调整未保存 · 重试")
                : Loc.Text("调整未保存 · 重试") + " · " + detail, true);
            return false;
        }
        try
        {
            transformSource = new(
                file,
                host.GetOpenRevision(),
                host.GetEditRevision(),
                host.CaptureCurrentEdit(),
                host.GetLut());
        }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error))
        {
            var detail = AdjustmentTransferPresentation.Detail(error);
            host.SetSaveNotice("调整未保存 · 重试", detail, true);
            host.SetStatus(() => Loc.Text("调整未保存 · 重试") + " · " + detail, true);
            return false;
        }
        transformSaveFailed = false;
        savedTransformCompare = host.IsComparing();
        var settings = host.GetSettings();
        transform.Begin(settings.Geometry, settings.Lens, tool);
        ++transformGeneration;
        transformPreviewReady = false;
        host.ClearTransferNoticesOnUserEdit();
        host.SetViewEnabled(false);
        startTransformUi(tool);
        host.FitViewport();
        host.SetInteracting(false);
        host.RefreshControls();
        host.Schedule();
        return true;
    }

    internal void UpdateGeometryDraft(
        GeometrySettings value,
        bool dragging,
        Host host,
        Action refreshCropDraft,
        Action<int, int> setGeometryCanvasSize)
    {
        if (!host.IsReady() || host.IsSyncing() || host.IsExporting() ||
            !transform.Active || transform.Tool != TransformTool.Geometry) return;
        var previous = transform.PreviewGeometry;
        transform.Update(value);
        refreshCropDraft();
        if (previous != transform.PreviewGeometry)
        {
            ++transformGeneration;
            transformPreviewReady = false;
            host.ClearTransferNoticesOnUserEdit();
            refreshCropDraft();
            host.SetInteracting(dragging);
            host.Schedule();
        }
        else if (host.IsDraggingOrInteracting() && !dragging)
        {
            host.SetInteracting(false);
            host.Schedule();
        }
        if (transformPreviewReady && host.GetResult() is { } result)
            setGeometryCanvasSize(result.NativeWidth, result.NativeHeight);
        host.RefreshControls();
    }

    internal void UpdateLensDraft(LensSettings value, Host host)
    {
        if (!host.IsReady() || host.IsSyncing() || host.IsExporting() ||
            !transform.Active || transform.Tool != TransformTool.Lens) return;
        var file = host.GetFile();
        if (file != null && LibraryEntry.IsRaster(file))
            value = value with { Distortion = false, Tca = false, Vignetting = false, AutoCrop = false, Manual = false, ProfileId = null, FocalLength = null, CropFactor = null };
        transform.Update(value);
        ++transformGeneration;
        transformPreviewReady = false;
        host.ClearTransferNoticesOnUserEdit();
        host.SetInteracting(false);
        host.RefreshControls();
        host.Schedule();
    }

    internal bool ApplyTransformDraft(Host host, Func<bool> commitGeometryInputs, Func<bool> hasInvalidGeometryInput)
    {
        if (!transform.Active) return true;
        if (transform.Tool == TransformTool.Geometry && !commitGeometryInputs()) return false;
        if (!CanApplyTransform(host.IsSchedulerBusy(), host.IsPreviewResizeEnabled(), host.GetResult(),
            host.IsRenderFailed(), host.IsLookAvailable(), host.IsExporting(), hasInvalidGeometryInput())) return false;
        try
        {
            var file = host.GetFile();
            if (file == null || transformSource == null ||
                !transformSource.Matches(file, host.GetOpenRevision(), host.GetEditRevision(), host.CaptureCurrentEdit(), host.GetLut()))
                throw new InvalidOperationException(Loc.Text("原始文件已被替换，请重新选择照片。"));
            var settings = host.GetSettings();
            var candidate = settings.Capture();
            candidate = settings.IsHDREditing
                ? candidate with { HDR = candidate.HDR! with { Geometry = transform.Geometry }, Lens = transform.Lens }
                : candidate with { Geometry = transform.Geometry, Lens = transform.Lens };
            host.StopEditSaveTimer();
            var outcome = host.CommitCurrentEdit(candidate);
            (settings.Geometry, settings.Lens) = transform.Apply();
            host.CompleteTransformCommit(outcome.Saved!);
        }
        catch (Exception error)
        {
            transformSaveFailed = true;
            host.SetSaveNotice("调整未保存 · 重试", AdjustmentTransferPresentation.Detail(error), true);
            return false;
        }
        // 只有候选已落盘，才能提升草稿；不再排队保存旧 committed。
        host.ClearTransferNoticesOnUserEdit();
        EndTransform(host);
        host.SetSaveNotice("调整已保存", "", false);
        host.RefreshControls();
        host.Schedule();
        return true;
    }

    internal void CancelTransformDraft(Host host, Func<bool> hasUnsavedManualDraft)
    {
        if (!transform.Active) return;
        if (transformSaveFailed) host.SetSaveNotice("已放弃未保存的修改", "", false);
        transform.Cancel();
        EndTransform(host);
        host.ClearTransferNoticesOnUserEdit();
        host.RefreshControls();
        host.Schedule();
        if (!hasUnsavedManualDraft()) host.HandleExternalEditsFileChange();
    }

    internal void EndTransform(Host host)
    {
        ++transformGeneration;
        transformPreviewReady = false;
        host.SetInteracting(false);
        host.ClearSharpenMaskPreview();
        transformSource = null;
        transformSaveFailed = false;
        host.EndTransformUi();
        host.SetViewEnabled(savedTransformCompare);
        host.RefreshComparisonLayout();
        host.FitViewport();
    }

    private bool ValidateProbeWorkReady(Host host, out RenderWork work, out HslTargetRevision revision)
    {
        work = default!;
        revision = default!;
        var file = host.GetFile();
        if (file == null || host.IsClosing() || host.IsExporting() || host.IsSchedulerBusy() ||
            host.IsPreviewResizeEnabled() || host.IsRenderFailed() || transform.Active ||
            hslAcceptedWork is not { } acceptedWork || hslAcceptedRevision is not { } acceptedRevision ||
            hslAcceptedSettings?.SameAs(host.GetSettings().Capture()) != true ||
            acceptedWork.OpenRevision != host.GetOpenRevision() || acceptedWork.File != file ||
            acceptedWork.Lut != host.GetLut() || host.GetCurrentViewSource() is not { } source ||
            acceptedWork.Source?.SameFile(source) != true)
            return false;
        work = acceptedWork;
        revision = acceptedRevision;
        return true;
    }

    private bool ValidateProbeAcceptance(RenderWork work, HslTargetRevision probeRevision, AdjustmentSnapshot probeBefore, Host host) =>
        hslAcceptedRevision == probeRevision &&
        host.GetFile() == work.File &&
        host.GetOpenRevision() == work.OpenRevision &&
        host.GetCurrentViewSource() is { } source &&
        work.Source?.SameFile(source) == true &&
        host.GetLut() == work.Lut &&
        !transform.Active &&
        probeBefore.SameAs(host.GetSettings().Capture());

    internal void BeginHslTarget(Point point, double? keyDelta, Host host, Action refreshHslTarget)
    {
        CancelHslTarget(false, host, refreshHslTarget);
        if (!canvasProbes.IsHslTarget || !host.GetResultCanvasHslTargetEnabled() || !ValidateProbeWorkReady(host, out var work, out var revision))
        {
            hslTargetNotice = HslTargetAvailability.Stale;
            refreshHslTarget();
            return;
        }
        var before = host.GetSettings().Capture();
        var token = hslTarget.Begin(host.GetSettings().EditingHsl, hslTargetAxis, revision);
        hslTargetPoint = point;
        if (keyDelta is { } delta) { hslTarget.Move(delta); hslTarget.End(); }
        host.SubmitWork(work with { Probe = new(token, hslTargetAxis, revision, before, point) });
        refreshHslTarget();
        host.UpdateBusy();
        host.Pump();
    }

    internal void AcceptHslTarget(RenderWork work, HslTargetSample sample, bool current, Host host, Action refreshHslTarget)
    {
        if (work.Probe is not { } probe || !hslTarget.Matches(probe.Token)) return;
        if (!current || !canvasProbes.IsHslTarget || probe.Axis != hslTargetAxis ||
            !ValidateProbeAcceptance(work, probe.Revision, probe.Before, host))
        {
            CancelHslTarget(true, host, refreshHslTarget);
            hslTargetNotice = HslTargetAvailability.Stale;
            refreshHslTarget();
            return;
        }
        var next = hslTarget.Accept(sample, probe.Token, hslAcceptedRevision);
        hslTargetNotice = next == null ? hslTarget.Selection?.Availability ?? HslTargetAvailability.Stale : null;
        if (next != null)
        {
            host.BeginEditGesture();
            hslHistoryActive = host.HasEditGesture();
            if (!hslHistoryActive)
            {
                CancelHslTarget(true, host, refreshHslTarget);
                hslTargetNotice = HslTargetAvailability.Failed;
            }
            else
            {
                host.SetInteracting(true);
                host.GetSettings().EditingHsl = next;
                host.MarkEdited();
                host.RefreshControls();
                host.Schedule();
                if (!hslTarget.Dragging) EndHslTarget(host, refreshHslTarget);
            }
        }
        refreshHslTarget();
    }

    internal void MoveHslTarget(double delta, Host host)
    {
        var next = hslTarget.Move(delta);
        if (next == null || !hslHistoryActive) return;
        host.GetSettings().EditingHsl = next;
        host.SetInteracting(true);
        host.MarkEdited();
        host.RefreshControls();
        host.Schedule();
    }

    internal void EndHslTarget(Host host, Action refreshHslTarget)
    {
        hslTarget.End();
        if (hslHistoryActive)
        {
            hslHistoryActive = false;
            host.SetInteracting(false);
            try { host.MarkEdited(); host.RefreshControls(); host.Schedule(); }
            finally { host.ClearEditGesture(); }
        }
        refreshHslTarget();
    }

    internal void CancelHslTarget(bool pointer, Host host, Action refreshHslTarget)
    {
        if (pointer) host.ResetHslPointer();
        hslTarget.Cancel();
        hslTargetPoint = null;
        hslTargetNotice = null;
        var active = hslHistoryActive;
        hslHistoryActive = false;
        if (active) host.CancelEditGesture();
        refreshHslTarget();
    }

    internal void KeyHslTarget(double delta, Host host, Action refreshHslTarget)
    {
        if (hslTarget.Dragging || hslTargetPoint is not { } point) return;
        if (hslTarget.Waiting) { hslTarget.AccumulateReleased(delta); return; }
        BeginHslTarget(point, delta, host, refreshHslTarget);
    }

    internal void BeginCurveTarget(Point point, double? keyDelta, Host host, Action refreshCurveTarget)
    {
        CancelCurveTarget(false, host, refreshCurveTarget);
        if (!canvasProbes.IsCurveTarget || !host.GetResultCanvasHslTargetEnabled() || !ValidateProbeWorkReady(host, out var work, out var revision))
        {
            curveTargetNotice = HslTargetAvailability.Stale;
            refreshCurveTarget();
            return;
        }
        var settings = host.GetSettings();
        var before = settings.Capture();
        var curve = settings.EditingCurve;
        var sampledCurve = ToneCurveSampling.Samples(curve, curveTargetChannel);
        Func<double, double>? parametricEval = curveTargetChannel == ToneCurveChannel.Rgb && !curve.Parametric.IsIdentity
            ? x => ToneCurveSampling.SampleParametricValue(curve, x)
            : null;
        var token = curveTarget.Begin(curve, curveTargetChannel, revision, sampledCurve, settings.IsHDREditing, parametricEval);
        curveTargetPoint = point;
        if (keyDelta is { } delta) { curveTarget.Move(delta); curveTarget.End(); }
        host.SubmitWork(work with { Probe = new(token, (int)curveTargetChannel, revision, before, point) });
        refreshCurveTarget();
        host.UpdateBusy();
        host.Pump();
    }

    internal void AcceptCurveTarget(RenderWork work, HslTargetSample sample, bool current, Host host, Action refreshCurveTarget)
    {
        if (work.Probe is not { } probe || !curveTarget.Matches(probe.Token)) return;
        if (!current || !canvasProbes.IsCurveTarget || probe.Axis != (int)curveTargetChannel ||
            !ValidateProbeAcceptance(work, probe.Revision, probe.Before, host))
        {
            CancelCurveTarget(true, host, refreshCurveTarget);
            curveTargetNotice = HslTargetAvailability.Stale;
            refreshCurveTarget();
            return;
        }
        var next = curveTarget.Accept(sample, probe.Token, hslAcceptedRevision);
        curveTargetNotice = next == null ? curveTarget.Selection?.Availability ?? HslTargetAvailability.Stale : null;
        if (next != null)
        {
            host.BeginEditGesture();
            curveHistoryActive = host.HasEditGesture();
            if (!curveHistoryActive)
            {
                CancelCurveTarget(true, host, refreshCurveTarget);
                curveTargetNotice = HslTargetAvailability.Failed;
            }
            else
            {
                host.SetInteracting(true);
                host.GetSettings().EditingCurve = next;
                host.MarkEdited();
                host.RefreshControls();
                host.Schedule();
                if (!curveTarget.Dragging) EndCurveTarget(host, refreshCurveTarget);
            }
        }
        refreshCurveTarget();
    }

    internal void MoveCurveTarget(double delta, Host host)
    {
        var next = curveTarget.Move(delta);
        if (next == null || !curveHistoryActive) return;
        host.GetSettings().EditingCurve = next;
        host.SetInteracting(true);
        host.MarkEdited();
        host.RefreshControls();
        host.Schedule();
    }

    internal void EndCurveTarget(Host host, Action refreshCurveTarget)
    {
        curveTarget.End();
        if (curveHistoryActive)
        {
            curveHistoryActive = false;
            host.SetInteracting(false);
            try { host.MarkEdited(); host.RefreshControls(); host.Schedule(); }
            finally { host.ClearEditGesture(); }
        }
        refreshCurveTarget();
    }

    internal void CancelCurveTarget(bool pointer, Host host, Action refreshCurveTarget)
    {
        if (pointer) host.ResetHslPointer();
        curveTarget.Cancel();
        curveTargetPoint = null;
        curveTargetNotice = null;
        var active = curveHistoryActive;
        curveHistoryActive = false;
        if (active) host.CancelEditGesture();
        refreshCurveTarget();
    }

    internal void KeyCurveTarget(double delta, Host host, Action refreshCurveTarget)
    {
        if (curveTarget.Dragging || curveTargetPoint is not { } point) return;
        if (curveTarget.Waiting) { curveTarget.AccumulateReleased(delta); return; }
        BeginCurveTarget(point, delta, host, refreshCurveTarget);
    }

    internal void BeginWbProbe(Point point, Host host, Action refreshWbProbe)
    {
        if (!canvasProbes.IsWhiteBalance || !host.GetResultCanvasWbProbeEnabled() ||
            !ValidateProbeWorkReady(host, out var work, out var revision))
        {
            wbProbeNotice = Loc.Text("预览已变化，请重新取色。");
            refreshWbProbe();
            return;
        }
        var token = ++wbProbeToken;
        wbProbeSampling = true;
        wbProbeNotice = null;
        var before = host.GetSettings().Capture();
        host.SubmitWork(work with { WbProbe = new(token, revision, before, point) });
        refreshWbProbe();
        host.UpdateBusy();
        host.Pump();
    }

    internal void AcceptWbProbe(RenderWork work, RenderEngine.WbProbeSample? sample, bool current, Host host, Action refreshWbProbe)
    {
        if (work.WbProbe is not { } probe || probe.Token != wbProbeToken) return;
        wbProbeSampling = false;
        if (!current || !canvasProbes.IsWhiteBalance || !ValidateProbeAcceptance(work, probe.Revision, probe.Before, host))
        {
            wbProbeNotice = Loc.Text("预览已变化，请重新取色。");
            refreshWbProbe();
            return;
        }
        if (sample == null || sample.Availability == Native.WbProbeAvailability.Unavailable)
        {
            wbProbeNotice = Loc.Text("取色失败，请重试。");
            refreshWbProbe();
            return;
        }
        if (sample.Availability == Native.WbProbeAvailability.Overexposed)
        {
            wbProbeNotice = Loc.Text("此像素不可取样。");
            refreshWbProbe();
            return;
        }
        if (sample.Availability == Native.WbProbeAvailability.Outside)
        {
            wbProbeNotice = Loc.Text("请在调整后的照片区域取色。");
            refreshWbProbe();
            return;
        }
        host.BeginEditGesture();
        if (!host.HasEditGesture())
        {
            wbProbeNotice = Loc.Text("取色失败，请重试。");
            refreshWbProbe();
            return;
        }
        try
        {
            var settings = host.GetSettings();
            if (PhotoInput.IsRaster(host.GetFile()!))
                settings.SetRelativeWhiteBalance(sample.Temperature, sample.Tint);
            else
            {
                settings.Set(Parameter.Temperature, sample.Temperature);
                settings.Set(Parameter.Tint, sample.Tint);
            }
            canvasProbes.Deactivate(CanvasProbeMode.WhiteBalance);
            wbProbeNotice = null;
            host.MarkEdited();
            host.RefreshControls();
            host.Schedule();
        }
        finally
        {
            host.ClearEditGesture();
        }
    }

    internal void SamplePointColorAt(Point normPoint, Host host, Action refreshPointColorPanel, Action<int> selectSwatch)
    {
        var file = host.GetFile();
        var settings = host.GetSettings();
        if (!canvasProbes.IsPointColor || !host.GetResultCanvasPointColorProbeEnabled() ||
            file == null || host.IsClosing() || host.IsExporting() ||
            transform.Active || host.IsRenderFailed() ||
            host.GetResult()?.Image is not { } bitmap)
        {
            pointColorProbeNotice = Loc.Text("预览已变化，请重新取色。");
            refreshPointColorPanel();
            return;
        }
        if (settings.PointColor.Swatches.Count >= AdjustmentFieldSpec.SubFields.PointColor.MaxSwatches)
        {
            canvasProbes.Deactivate(CanvasProbeMode.PointColor);
            pointColorProbeNotice = null;
            refreshPointColorPanel();
            return;
        }
        var sample = InspectionOverlayRenderer.SampleBitmap(bitmap, normPoint.X, normPoint.Y);
        if (sample is not { } s)
        {
            pointColorProbeNotice = Loc.Text("此像素不可取样。");
            refreshPointColorPanel();
            return;
        }
        var swatch = InspectionNative.SwatchFromSample(s);
        var updated = settings.PointColor.Swatches.ToList();
        updated.Add(swatch);
        canvasProbes.Deactivate(CanvasProbeMode.PointColor);
        pointColorProbeNotice = null;
        settings.PointColor = new PointColorSettings(updated);
        host.SetInteracting(false);
        host.MarkEdited();
        host.RefreshControls();
        selectSwatch(updated.Count - 1);
        host.Schedule();
    }
}
