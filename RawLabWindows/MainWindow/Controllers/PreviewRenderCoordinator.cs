using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record HslProbeWork(ulong Token, int Axis, HslTargetRevision Revision, AdjustmentSnapshot Before, Point Point);

internal sealed record WbProbeWork(ulong Token, HslTargetRevision Revision, AdjustmentSnapshot Before, Point Point);

internal sealed record RenderWork(
    string File,
    Adjustments Settings,
    string? Lut,
    int Edge,
    bool Interactive,
    int GpuMode,
    bool Compare,
    bool Refine,
    long TransformGeneration,
    long OpenRevision,
    OriginalIdentity? Source,
    AIDenoiseIdentity? AIIdentity,
    HslProbeWork? Probe = null,
    long SourceGeneration = 0,
    long LookGeneration = 0,
    WbProbeWork? WbProbe = null,
    bool LookDegraded = false,
    int? ReferenceEdge = null,
    CaptureSharpeningSettings? BaselineCaptureSharpening = null,
    bool AiDegraded = false,
    DenoiseSettings? BaselineWaveletDenoise = null);

internal sealed record EmbeddedWork(string Path, long Revision);

internal readonly record struct ViewingFrameDisplays(
    ImageSource? NeutralDisplay,
    BitmapSource? NeutralClipping,
    ImageSource? ResultDisplay,
    BitmapSource? ResultClipping,
    ImageSource? ComparisonDisplay,
    BitmapSource? ComparisonClipping,
    bool ShowingBefore,
    RenderedImage? ShownForHistogram,
    bool NeedSharpenMaskRefresh,
    bool NeedCaptureSharpeningMaskRefresh = false);

internal sealed partial class PreviewRenderCoordinator : IDisposable
{
    internal sealed record Host(
        Func<string?> GetFile,
        Func<string?> GetLut,
        Func<Adjustments> GetSettings,
        Func<long> GetOpenRevision,
        Func<long> GetEditRevision,
        Func<bool> IsReady,
        Func<bool> IsSyncing,
        Action<bool> SetSyncing,
        Func<bool> IsInteracting,
        Func<bool> IsClosing,
        Func<bool> IsExporting,
        Func<bool> IsTransformActive,
        Func<long> GetTransformGeneration,
        Func<TransformTool> GetTransformTool,
        Func<bool> IsPreviewResizeEnabled,
        Action StopPreviewResize,
        Action StartPreviewResize,
        Func<bool> GetExactReady,
        Action<bool> SetExactReady,
        Func<bool> GetRenderFailed,
        Action<bool> SetRenderFailed,
        Func<bool> GetAutoExposing,
        Action<bool> SetAutoExposing,
        Func<AppPaths> GetAppPaths,
        Func<AIDiagnosticStore> GetAiDiagnostics,
        Func<AIGpuPreference> GetAiPreference,
        Func<AIDenoiseJob> GetAiJob,
        Func<int> GetRequestedGpuMode,
        Func<int> GetRequestedAIBackend,
        Func<string?> ResolveAIModelDirectory,
        Func<bool> IsAIResultReady,
        Action ReconcileAI,
        Func<Exception, bool> HandleAIFailure,
        Func<GeometrySettings> GetPreviewGeometry,
        Func<LensSettings> GetPreviewLens,
        Action<bool> SetTransformPreviewReady,
        Action<int, int> SetGeometryCanvasSize,
        Action RefreshCropDraft,
        Func<(RenderWork? Work, AdjustmentSnapshot? Settings, HslTargetRevision? Revision)> GetHslAccepted,
        Action<RenderWork?, AdjustmentSnapshot?, HslTargetRevision?> SetHslAccepted,
        Action<(int Width, int Height)> SetSourceNativeSize,
        Action<string> CacheCurrentPhotoPreview,
        Action<string?> SetAcceptedPhotoPreviewResources,
        Func<int> GetViewportSourceWidth,
        Action<int, int> SetViewportSourceSize,
        Func<int> GetCanvasPreviewLongEdge,
        Func<bool> GetIsReferenceCurrent,
        Func<bool> IsInspectionNeedsReference,
        Action RefreshViewingFrames,
        Action RefreshRenderLabels,
        Action RefreshControls,
        Action UpdateBusy,
        Action<Exception> Report,
        Action<Func<string>, bool> SetStatus,
        Action RenderScheduled,
        Func<long, long, bool, Func<string>, Func<string>> DeliverRenderNotices,
        Action AfterRenderFailure,
        Action ClearPendingAllReset,
        Action QueuePendingReset,
        Action CancelProcessingMigration,
        Action TryFinishPendingProcessingMigration,
        Action<string, long, bool> RefreshOpenViewSourceAsync,
        Action<string> RecordPhotoImport,
        Action<RenderedImage> RecordExactPreviewBreadcrumb,
        Action<Exception> RecordPreviewError,
        Action ClearAiNotReady,
        Action CancelCanvasProbeInputs,
        Action FinishClose,
        Action<Action> DispatchUi,
        Action<RenderWork, HslTargetSample, bool> AcceptProbeResult,
        Action<RenderWork, RenderEngine.WbProbeSample?, bool> AcceptWbProbeResult,
        Action MarkEdited,
        Func<bool> PrepareAdjustmentCommand,
        Func<CaptureSharpeningSettings?>? GetBaselineCaptureSharpening = null,
        Func<DenoiseSettings?>? GetBaselineWaveletDenoise = null);

    private readonly LatestWork<RenderWork> scheduler = new();
    private readonly LatestWork<EmbeddedWork> embeddedScheduler = new();
    private readonly EditorViewState view = new();
    private readonly ViewSourceState viewSourceState = new();
    private readonly LookAvailabilityTracker lookAvailability = new();
    private readonly HDRPresentationCoordinator hdrPresentationCoordinator = new();
    private readonly Dictionary<HDRFloatImage, BitmapSource> hdrFalseColorCache = new(ReferenceEqualityComparer.Instance);
    private readonly HashSet<HDRFloatImage> hdrFalseColorPending = new(ReferenceEqualityComparer.Instance);

    private RenderEngine? engine;
    private RenderEngine? referenceEngine;
    private readonly object referenceEngineGate = new();
    private readonly object referenceWorkerGate = new();
    private Task referenceWorkerTask = Task.CompletedTask;
    private Func<RenderEngine, RenderedImage?>? pendingReferenceRender;
    private TaskCompletionSource<RenderedImage?>? pendingReferenceCompletion;
    private (AppPaths AppPaths, string? ResolvedModel, AIDiagnosticStore AiDiagnostics, int GpuMode, string AiDeviceID) pendingReferenceEngineSpec;
    private long pendingReferenceGeneration;
    private bool referenceDisposeRequested;
    private RenderedImage? result, neutralResult, referenceFrame;
    private long neutralRevision;
    private NeutralReferenceKey? acceptedReference, acceptedAfter;
    private int renderedGpuMode;
    private BitmapSource? openingPreview;
    private int previewLongEdge = 2000, requestedPreviewLongEdge = 2000;
    private bool previewDeferred;
    private bool lookDegraded;
    private long quietViewportRevision = -1;
    private bool referenceLoading;
    private string? referenceError;
    private GeometrySettings? referenceGeometrySettings;
    private (int Width, int Height)? referenceSourceSize;
    private long referenceRenderGeneration;
    private bool clipping;
    private (BitmapSource Source, BitmapSource Mask)? clippingOverlay;
    private bool clippingOverlayPending;
    private (BitmapSource Source, byte[] Bgra8, int Width, int Height, int Stride)? cachedSharpenMaskInput;
    private (BitmapSource Source, BitmapSource Mask, double Radius, double Masking)? sharpenMaskOverlay;
    private bool sharpenMaskPreviewActive;
    private int sharpenMaskInFlight;
    private long sharpenMaskRequestEpoch;
    private bool beforeKeyDown;
    private PhotoPreviewResourceWatch? viewSourceWatch;
    private PhotoPreviewResourceWatch? lookAvailabilityWatch;
    private string? watchedLookPath;

    private HDRSourceInfo? hdrSource;
    private bool hdrSdrPreview, hdrFalseColor, cameraHDRPreflight, hdrModeSwitching, syncingHdrControls, hdrLookLoading;
    private string? hdrLookError;
    private int hdrPresentationRevision;
    private CancellationTokenSource? hdrPresentationCancellation = new();
    private bool disposed;
    private HDRRenderedPair? hdrPresentationResult, hdrPresentationReference;
    private float hdrPresentationHeadroom = 1;

    internal LatestWork<RenderWork> Scheduler => scheduler;
    internal LatestWork<EmbeddedWork> EmbeddedScheduler => embeddedScheduler;
    internal EditorViewState View => view;
    internal ViewSourceState ViewSourceState => viewSourceState;
    internal LookAvailabilityTracker LookAvailability => lookAvailability;
    internal HDRPresentationCoordinator HdrPresentationCoordinator => hdrPresentationCoordinator;

    internal RenderEngine? Engine { get => engine; set => engine = value; }
    internal RenderedImage? Result { get => result; set => result = value; }
    internal RenderedImage? NeutralResult { get => neutralResult; set => neutralResult = value; }
    internal RenderedImage? ReferenceFrame { get => referenceFrame; set => referenceFrame = value; }
    internal ReferenceSourceKind? ReferenceSource => view.ReferenceSource;
    internal bool IsReferenceViewActive => view.IsReferenceActive;
    internal bool ReferenceLoading { get => referenceLoading; set => referenceLoading = value; }
    internal string? ReferenceError { get => referenceError; set => referenceError = value; }
    internal GeometrySettings? ReferenceGeometrySettings { get => referenceGeometrySettings; set => referenceGeometrySettings = value; }
    internal (int Width, int Height)? ReferenceSourceSize { get => referenceSourceSize; set => referenceSourceSize = value; }
    internal long ReferenceRenderGeneration => Volatile.Read(ref referenceRenderGeneration);
    internal long AdvanceReferenceGeneration() => Interlocked.Increment(ref referenceRenderGeneration);
    internal long NeutralRevision { get => neutralRevision; set => neutralRevision = value; }
    internal NeutralReferenceKey? AcceptedReference { get => acceptedReference; set => acceptedReference = value; }
    internal NeutralReferenceKey? AcceptedAfter { get => acceptedAfter; set => acceptedAfter = value; }
    internal int RenderedGpuMode { get => renderedGpuMode; set => renderedGpuMode = value; }
    internal BitmapSource? OpeningPreview { get => openingPreview; set => openingPreview = value; }
    internal int PreviewLongEdge { get => previewLongEdge; set => previewLongEdge = value; }
    internal int RequestedPreviewLongEdge { get => requestedPreviewLongEdge; set => requestedPreviewLongEdge = value; }
    internal bool PreviewDeferred { get => previewDeferred; set => previewDeferred = value; }
    internal bool LookDegraded => lookDegraded;
    internal void ClearLookDegraded() => lookDegraded = false;
    internal long QuietViewportRevision { get => quietViewportRevision; set => quietViewportRevision = value; }
    internal bool Compare => view.Enabled;
    internal bool Swipe => view.Enabled && view.PreferredMode == ComparisonMode.Wipe;
    internal bool Clipping { get => clipping; set => clipping = value; }
    internal (BitmapSource Source, BitmapSource Mask)? ClippingOverlay { get => clippingOverlay; set => clippingOverlay = value; }
    internal bool ClippingOverlayPending { get => clippingOverlayPending; set => clippingOverlayPending = value; }
    internal (BitmapSource Source, byte[] Bgra8, int Width, int Height, int Stride)? CachedSharpenMaskInput { get => cachedSharpenMaskInput; set => cachedSharpenMaskInput = value; }
    internal (BitmapSource Source, BitmapSource Mask, double Radius, double Masking)? SharpenMaskOverlay { get => sharpenMaskOverlay; set => sharpenMaskOverlay = value; }
    internal bool SharpenMaskPreviewActive { get => sharpenMaskPreviewActive; set => sharpenMaskPreviewActive = value; }
    internal int SharpenMaskInFlight { get => sharpenMaskInFlight; set => sharpenMaskInFlight = value; }
    internal bool SharpenMaskPending => sharpenMaskInFlight > 0;
    internal long SharpenMaskRequestEpoch { get => sharpenMaskRequestEpoch; set => sharpenMaskRequestEpoch = value; }
    internal bool BeforeKeyDown { get => beforeKeyDown; set => beforeKeyDown = value; }

    internal HDRSourceInfo? HdrSource { get => hdrSource; set => hdrSource = value; }
    internal bool HdrSdrPreview { get => hdrSdrPreview; set => hdrSdrPreview = value; }
    internal bool HdrFalseColor { get => hdrFalseColor; set => hdrFalseColor = value; }
    internal bool CameraHDRPreflight { get => cameraHDRPreflight; set => cameraHDRPreflight = value; }
    internal bool HdrModeSwitching { get => hdrModeSwitching; set => hdrModeSwitching = value; }
    internal bool SyncingHdrControls { get => syncingHdrControls; set => syncingHdrControls = value; }
    internal bool HdrLookLoading { get => hdrLookLoading; set => hdrLookLoading = value; }
    internal string? HdrLookError { get => hdrLookError; set => hdrLookError = value; }
    internal Dictionary<HDRFloatImage, BitmapSource> HdrFalseColorCache => hdrFalseColorCache;
    internal HashSet<HDRFloatImage> HdrFalseColorPending => hdrFalseColorPending;
    internal int HdrPresentationRevision => hdrPresentationRevision;
    internal float HdrPresentationHeadroom { get => hdrPresentationHeadroom; set => hdrPresentationHeadroom = value; }

    internal Func<string, EmbeddedPreview> ReadEmbeddedPreviewHook { get; set; } = path => RenderEngine.ReadEmbeddedPreview(path);
    internal Func<string, Adjustments, string?, int, bool, bool, Action?, PreviewFrame>? RenderPreviewHook { get; set; }
    internal Func<Task>? InlineHdrLookPrepared { get; set; }

    internal int RenderEdge(bool proxy) => proxy && previewLongEdge == 0 ? 2000 : previewLongEdge;

    internal OriginalIdentity? CurrentViewSource(string? file, long openRevision) =>
        viewSourceState.Current(file, openRevision);

    internal OriginalIdentity CurrentOrReadViewSource(string? file, long openRevision) =>
        CurrentViewSource(file, openRevision) ?? OriginalIdentity.Read(file ?? throw new InvalidOperationException());

    internal bool IsReferenceCurrent(string? file, long openRevision, Adjustments settings, bool interacting, CaptureSharpeningSettings? baselineCaptureSharpening = null, DenoiseSettings? baselineWaveletDenoise = null)
    {
        var neutralCs = NeutralReference.ResolveNeutralCaptureSharpening(file, settings, baselineCaptureSharpening);
        var neutralWavelet = NeutralReference.ResolveNeutralWaveletDenoise(file, settings, baselineWaveletDenoise);
        return neutralResult != null &&
            neutralRevision == openRevision &&
            acceptedAfter == acceptedReference &&
            NeutralReference.Matches(
                acceptedReference,
                CurrentViewSource(file, openRevision),
                settings.Processing,
                settings.Geometry,
                settings.Lens,
                previewLongEdge,
                settings.IsHDREditing,
                settings.X3fMode,
                NeutralReference.HDRCameraSettings(settings.IsHDREditing ? settings.HDR : null),
                neutralCs.Enabled,
                captureSharpening: neutralCs,
                exposureMode: NeutralReference.ResolveNeutralExposureMode(file, settings),
                waveletDenoise: neutralWavelet);
    }

    internal RenderEngine CreateRenderEngine(
        AppPaths appPaths,
        string? modelDirectory,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode = 1,
        int? aiBackend = null,
        string aiDeviceID = "") =>
        new(
            gpuMode: gpuMode,
            aiModelDirectory: modelDirectory,
            aiBackend: aiBackend,
            aiDeviceID: aiDeviceID,
            aiDiagnostics: aiDiagnostics,
            appPaths: appPaths);

    internal RenderEngine EnsureRenderEngine(
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID)
    {
        if (engine != null && !string.Equals(engine.CurrentAIModelDirectory, resolvedModel, StringComparison.OrdinalIgnoreCase))
        {
            engine.Dispose();
            engine = null;
        }
        var active = engine ??= CreateRenderEngine(appPaths, resolvedModel, aiDiagnostics, gpuMode: gpuMode, aiDeviceID: aiDeviceID);
        active.SetGpuMode(gpuMode);
        active.SetAIDevice(aiDeviceID);
        return active;
    }

    internal void DisposeEngine()
    {
        CancelAdjacentPrefetch();
        WarmSessionEntry<RenderEngine, PreviewFrame>[] detached;
        lock (nativeRenderGate)
        {
            engine?.Dispose();
            engine = null;
            lock (warmSessionGate)
            {
                Volatile.Write(ref warmSessionEpoch, warmSessionEpoch + 1);
                activeWarmSession = null;
                detached = warmSessions.DetachAll();
            }
        }
        foreach (var entry in detached)
            entry.Engine.Dispose();
    }

    internal RenderEngine EnsureReferenceEngine(
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID)
    {
        lock (referenceEngineGate)
        {
            return EnsureReferenceEngineLocked(appPaths, resolvedModel, aiDiagnostics, gpuMode, aiDeviceID);
        }
    }

    private RenderEngine EnsureReferenceEngineLocked(
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID)
    {
        if (referenceEngine != null && !string.Equals(referenceEngine.CurrentAIModelDirectory, resolvedModel, StringComparison.OrdinalIgnoreCase))
        {
            referenceEngine.Dispose();
            referenceEngine = null;
        }
        var active = referenceEngine ??= CreateRenderEngine(appPaths, resolvedModel, aiDiagnostics, gpuMode: gpuMode, aiDeviceID: aiDeviceID);
        active.SetGpuMode(gpuMode);
        active.SetAIDevice(aiDeviceID);
        return active;
    }

    internal Task<RenderedImage?> ScheduleReferenceRenderAsync(
        long generation,
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID,
        Func<RenderEngine, RenderedImage?> renderWithEngine)
    {
        if (disposed || ReferenceRenderGeneration != generation)
            return Task.FromCanceled<RenderedImage?>(new CancellationToken(canceled: true));

        var tcs = new TaskCompletionSource<RenderedImage?>(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (referenceWorkerGate)
        {
            if (disposed || ReferenceRenderGeneration != generation)
            {
                tcs.TrySetCanceled();
                return tcs.Task;
            }
            pendingReferenceCompletion?.TrySetCanceled();
            pendingReferenceCompletion = tcs;
            pendingReferenceGeneration = generation;
            pendingReferenceEngineSpec = (appPaths, resolvedModel, aiDiagnostics, gpuMode, aiDeviceID);
            pendingReferenceRender = renderWithEngine;
            if (referenceWorkerTask.IsCompleted)
                referenceWorkerTask = Task.Run(RunReferenceWorkerLoop);
        }
        return tcs.Task;
    }

    private void RunReferenceWorkerLoop()
    {
        while (true)
        {
            bool disposeNow;
            Func<RenderEngine, RenderedImage?>? work;
            TaskCompletionSource<RenderedImage?>? tcs;
            long generation;
            (AppPaths AppPaths, string? ResolvedModel, AIDiagnosticStore AiDiagnostics, int GpuMode, string AiDeviceID) spec;

            lock (referenceWorkerGate)
            {
                disposeNow = referenceDisposeRequested;
                referenceDisposeRequested = false;
                work = pendingReferenceRender;
                tcs = pendingReferenceCompletion;
                generation = pendingReferenceGeneration;
                spec = pendingReferenceEngineSpec;
                pendingReferenceRender = null;
                pendingReferenceCompletion = null;

                if (!disposeNow && work == null)
                    return;
            }

            if (disposeNow)
            {
                lock (referenceEngineGate)
                {
                    referenceEngine?.Dispose();
                    referenceEngine = null;
                }
            }

            if (work == null)
                continue;

            if (disposed || ReferenceRenderGeneration != generation)
            {
                tcs?.TrySetCanceled();
                continue;
            }

            try
            {
                RenderedImage? rendered;
                bool canceled = false;
                lock (referenceEngineGate)
                {
                    if (disposed || ReferenceRenderGeneration != generation)
                    {
                        canceled = true;
                        rendered = null;
                    }
                    else
                    {
                        var engine = EnsureReferenceEngineLocked(
                            spec.AppPaths,
                            spec.ResolvedModel,
                            spec.AiDiagnostics,
                            spec.GpuMode,
                            spec.AiDeviceID);
                        rendered = work(engine);
                    }
                }
                if (canceled)
                    tcs?.TrySetCanceled();
                else
                    tcs?.TrySetResult(rendered);
            }
            catch (OperationCanceledException)
            {
                tcs?.TrySetCanceled();
            }
            catch (Exception error)
            {
                tcs?.TrySetException(error);
            }
        }
    }

    internal Task WaitForReferenceWorkerIdleAsync()
    {
        Task current;
        lock (referenceWorkerGate)
            current = referenceWorkerTask;
        return current;
    }

    internal bool HasReferenceEngineForTests
    {
        get
        {
            if (Monitor.TryEnter(referenceEngineGate, 0))
            {
                try { return referenceEngine != null; }
                finally { Monitor.Exit(referenceEngineGate); }
            }
            return true;
        }
    }

    internal void DisposeReferenceEngine()
    {
        AdvanceReferenceGeneration();
        lock (referenceWorkerGate)
        {
            pendingReferenceCompletion?.TrySetCanceled();
            pendingReferenceCompletion = null;
            pendingReferenceRender = null;
            referenceDisposeRequested = false;
        }
        lock (referenceEngineGate)
        {
            referenceEngine?.Dispose();
            referenceEngine = null;
        }
    }

    internal void ClearReferenceView(bool evictCache = true)
    {
        var generation = AdvanceReferenceGeneration();
        if (referenceFrame?.HDR?.HDR is { } oldHdr)
        {
            hdrFalseColorCache.Remove(oldHdr);
            hdrFalseColorPending.Remove(oldHdr);
        }
        view.ClearReference();
        referenceFrame = null;
        referenceLoading = false;
        referenceError = null;
        referenceGeometrySettings = null;
        referenceSourceSize = null;
        if (!evictCache)
        {
            lock (referenceWorkerGate)
            {
                pendingReferenceCompletion?.TrySetCanceled();
                pendingReferenceCompletion = null;
                pendingReferenceRender = null;
            }
            return;
        }

        lock (referenceWorkerGate)
        {
            pendingReferenceCompletion?.TrySetCanceled();
            pendingReferenceCompletion = null;
            pendingReferenceRender = null;
            referenceDisposeRequested = true;
        }

        if (Monitor.TryEnter(referenceEngineGate, 0))
        {
            try
            {
                if (ReferenceRenderGeneration == generation)
                {
                    referenceEngine?.Dispose();
                    referenceEngine = null;
                    lock (referenceWorkerGate)
                    {
                        if (ReferenceRenderGeneration == generation)
                            referenceDisposeRequested = false;
                    }
                }
            }
            finally
            {
                Monitor.Exit(referenceEngineGate);
            }
        }
        else
        {
            lock (referenceWorkerGate)
            {
                if (referenceWorkerTask.IsCompleted && referenceDisposeRequested)
                    referenceWorkerTask = Task.Run(RunReferenceWorkerLoop);
            }
        }
    }

    internal void TrackOpenViewSource(string path, long revision, OriginalIdentity? identity, Action<Action> dispatchUi, Action<string, long> onChanged)
    {
        viewSourceState.SetOpenPhoto(path, revision, identity);
        viewSourceWatch?.Dispose();
        var watch = new PhotoPreviewResourceWatch(() => dispatchUi(() => onChanged(path, revision)));
        watch.Watch([path]);
        viewSourceWatch = watch;
    }

    internal void EnsureLookWatch(string? lookPath, Func<bool> isClosing, Action<Action> dispatchUi, Action refreshControls)
    {
        var canonical = lookPath == null ? null : Path.GetFullPath(lookPath);
        if (ViewSourceState.PathsEqual(watchedLookPath, canonical))
        {
            if (canonical != null && (!lookAvailability.LastKnownAvailable ||
                lookAvailabilityWatch == null || !lookAvailabilityWatch.IsWatchingDirectory(canonical)))
            {
                lookAvailabilityWatch ??= CreateLookWatch(canonical, isClosing, dispatchUi, refreshControls);
                lookAvailabilityWatch.Watch([canonical]);
                lookAvailability.Invalidate(canonical);
            }
            return;
        }
        watchedLookPath = canonical;
        lookAvailability.Invalidate();
        lookAvailabilityWatch?.Dispose();
        lookAvailabilityWatch = null;
        if (canonical == null) return;
        var watch = CreateLookWatch(canonical, isClosing, dispatchUi, refreshControls);
        watch.Watch([canonical]);
        lookAvailabilityWatch = watch;
    }

    private PhotoPreviewResourceWatch CreateLookWatch(string canonical, Func<bool> isClosing, Action<Action> dispatchUi, Action refreshControls) =>
        new(() => dispatchUi(() =>
        {
            if (isClosing() || !ViewSourceState.PathsEqual(watchedLookPath, canonical)) return;
            lookAvailability.Invalidate(canonical);
            refreshControls();
        }));

    internal void DisposeSourceWatches()
    {
        viewSourceWatch?.Dispose();
        viewSourceWatch = null;
        lookAvailabilityWatch?.Dispose();
        lookAvailabilityWatch = null;
        watchedLookPath = null;
    }

    internal void InvalidateHDRFalseColor()
    {
        hdrPresentationRevision++;
        if (hdrPresentationCancellation is { } existing)
        {
            existing.Cancel();
            existing.Dispose();
        }
        hdrPresentationCancellation = disposed ? null : new();
        hdrFalseColorCache.Clear();
        hdrFalseColorPending.Clear();
    }

    internal void PrepareHDRFrames()
    {
        var activeRefHdr = view.IsReferenceActive ? referenceFrame?.HDR : neutralResult?.HDR;
        if (!ReferenceEquals(hdrPresentationResult, result?.HDR) || !ReferenceEquals(hdrPresentationReference, activeRefHdr))
        {
            hdrPresentationResult = result?.HDR;
            hdrPresentationReference = activeRefHdr;
            InvalidateHDRFalseColor();
        }
    }

    internal BitmapSource? HDRPresentationBitmap(
        RenderedImage? frame,
        bool isHdrEditing,
        Action<Action> invokeUiAsync,
        Action refreshViewingFrames,
        Action<Exception> report)
    {
        var image = frame?.HDR?.HDR;
        if (disposed || !hdrFalseColor || !isHdrEditing || image == null) return frame?.Image;
        if (hdrFalseColorCache.TryGetValue(image, out var bitmap)) return bitmap;
        if (hdrFalseColorPending.Add(image))
        {
            var revision = hdrPresentationRevision;
            var headroom = hdrPresentationHeadroom;
            var cancellation = (hdrPresentationCancellation ??= new()).Token;
            _ = Task.Run(() => HDRDisplay.FalseColor(image, headroom, cancellation), cancellation)
                .ContinueWith(task => invokeUiAsync(() =>
                {
                    if (revision != hdrPresentationRevision) return;
                    hdrFalseColorPending.Remove(image);
                    if (task.IsCompletedSuccessfully)
                    {
                        hdrFalseColorCache[image] = task.Result;
                        refreshViewingFrames();
                    }
                    else if (task.Exception != null)
                    {
                        report(task.Exception.GetBaseException());
                    }
                }), TaskScheduler.Default);
        }
        return frame?.Image;
    }

    internal static HDRSettings LoadBundledHDRLook(HDRSettings target, string looksDirectory, bool applyMaster)
    {
        var directory = Path.Combine(AppContext.BaseDirectory, "BundledLooks", "HDR");
        var look = HDRNative.ImportLook(Path.Combine(directory, "HDR Silver.cube"), looksDirectory);
        if (!applyMaster) return target.WithLook(look);
        var payload = AdjustmentPayload.Parse(File.ReadAllText(Path.Combine(directory, "HDR Silver Master.json")));
        if (AdjustmentPayload.HDRLookValue(payload[AdjustmentField.HdrLook]) != look) throw new HDRSourceException(1, 18, 10);
        return HDRAdjustmentTransfer.PrepareSettings(payload, target, hdrLooksDirectory: looksDirectory);
    }

    internal ViewingFrameDisplays ResolveViewingFrameDisplays(
        bool hasFile,
        bool isClosing,
        bool isRenderFailed,
        bool isReferenceCurrent,
        bool isOverlayActive,
        bool isHdrEditing,
        double sharpenRadius,
        double sharpenMasking,
        Func<RenderedImage?, BitmapSource?> getHdrPresentationBitmap,
        Func<BitmapSource?, BitmapSource?> ensureInspectionOverlayBitmap)
    {
        PrepareHDRFrames();
        if (PreviewFallback.ShouldClearOpeningPreview(result != null, hasFile, isClosing))
            openingPreview = null;

        var referenceMode = view.IsReferenceActive;
        var reference = referenceMode ? referenceFrame : (isReferenceCurrent ? neutralResult : null);
        var needReferenceOverlay = Compare || view.HoldingBefore;
        var hdrFalseColorActive = hdrFalseColor && isHdrEditing;
        var neutralFallback = !referenceMode && PreviewFallback.ShouldShowOpeningPlaceholderOnNeutral(isRenderFailed) ? openingPreview : null;

        ImageSource? neutralDisplay = needReferenceOverlay && isOverlayActive
            ? ensureInspectionOverlayBitmap(getHdrPresentationBitmap(reference) ?? neutralFallback)
            : (hdrFalseColorActive && reference?.HDR?.HDR != null ? (ImageSource?)getHdrPresentationBitmap(reference) : reference?.DisplayImage) ?? neutralFallback;

        if (clippingOverlay is { } overlay && !ReferenceEquals(overlay.Source, result?.Image)) clippingOverlay = null;
        if (sharpenMaskOverlay is { } maskEntry && !ReferenceEquals(maskEntry.Source, result?.Image)) sharpenMaskOverlay = null;
        if (cachedSharpenMaskInput is { } cachedInput && !ReferenceEquals(cachedInput.Source, result?.Image)) cachedSharpenMaskInput = null;

        BitmapSource? sharpenMaskImage = sharpenMaskPreviewActive ? sharpenMaskOverlay?.Mask : null;
        BitmapSource? captureMaskImage = ResolveCaptureSharpeningMaskImage(result?.Image != null, out var needCaptureMaskRefresh);
        var showingSharpenMask = sharpenMaskImage != null || captureMaskImage != null;
        ImageSource? resultDisplay = captureMaskImage ?? sharpenMaskImage;
        if (resultDisplay == null)
        {
            resultDisplay = isOverlayActive
                ? ensureInspectionOverlayBitmap(getHdrPresentationBitmap(result) ?? openingPreview)
                : ((hdrFalseColorActive && result?.HDR?.HDR != null ? (ImageSource?)getHdrPresentationBitmap(result) : result?.DisplayImage) ?? openingPreview);
        }

        ImageSource? comparisonDisplay = needReferenceOverlay && isOverlayActive
            ? ensureInspectionOverlayBitmap(getHdrPresentationBitmap(reference))
            : (hdrFalseColorActive && reference?.HDR?.HDR != null ? (ImageSource?)getHdrPresentationBitmap(reference) : reference?.DisplayImage);

        var showingBefore = !referenceMode && view.HoldingBefore && reference != null;
        var shown = showingBefore ? reference : result;
        var needSharpenMaskRefresh = sharpenMaskPreviewActive && !SharpenMaskPending && result?.Image is { } currentMaskSource &&
            (sharpenMaskOverlay is not { } currentMaskOverlay || !ReferenceEquals(currentMaskOverlay.Source, currentMaskSource) ||
             currentMaskOverlay.Radius != sharpenRadius || currentMaskOverlay.Masking != sharpenMasking);

        return new ViewingFrameDisplays(
            NeutralDisplay: neutralDisplay,
            NeutralClipping: referenceMode ? null : reference?.Clipping,
            ResultDisplay: resultDisplay,
            ResultClipping: showingSharpenMask ? null : clippingOverlay?.Mask,
            ComparisonDisplay: comparisonDisplay,
            ComparisonClipping: referenceMode ? null : reference?.Clipping,
            ShowingBefore: showingBefore,
            ShownForHistogram: shown,
            NeedSharpenMaskRefresh: needSharpenMaskRefresh,
            NeedCaptureSharpeningMaskRefresh: needCaptureMaskRefresh);
    }

    internal void ResetForNewSource(BitmapSource? placeholder)
    {
        ClearReferenceView(evictCache: true);
        view.SourceChanged();
        neutralResult = null;
        previewLongEdge = requestedPreviewLongEdge = 2000;
        previewDeferred = false;
        lookDegraded = false;
        openingPreview = placeholder;
        result = null;
        clippingOverlay = null;
        ClearSharpenMaskPreviewState();
        ClearCaptureSharpeningMaskPreviewState(evictWorker: true);
    }

    internal bool ClearSharpenMaskPreviewState()
    {
        var wasActive = sharpenMaskPreviewActive || sharpenMaskOverlay != null;
        sharpenMaskPreviewActive = false;
        ++sharpenMaskRequestEpoch;
        sharpenMaskOverlay = null;
        cachedSharpenMaskInput = null;
        return wasActive;
    }

    internal async void PumpEmbedded(Host host)
    {
        var ticket = embeddedScheduler.Start();
        if (ticket == null) return;
        EmbeddedPreview? preview = null;
        var current = false;
        try
        {
            try { preview = await Task.Run(() => ReadEmbeddedPreviewHook(ticket.Value.Path)); }
            catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
            {
                Trace.WriteLine($"Embedded preview fallback for {ticket.Value.Path}: {ex.Message}");
                preview = null;
            }
        }
        finally { current = embeddedScheduler.Finish(ticket); }
        if (host.IsClosing()) return;
        try
        {
            if (current && ticket.Value.Revision == host.GetOpenRevision() &&
                ticket.Value.Path == host.GetFile() && preview != null &&
                host.GetSettings().Geometry.IsIdentity)
            {
                if (host.GetViewportSourceWidth() == 0) host.SetViewportSourceSize(preview.Width, preview.Height);
                if (result == null && !host.GetRenderFailed() && preview.Image != null)
                {
                    openingPreview = preview.Image;
                    host.RefreshViewingFrames();
                    host.SetStatus(() => Loc.Text("相机内嵌预览 · 正在显影…"), false);
                }
            }
        }
        catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
        {
            Trace.WriteLine($"Embedded preview update error for {ticket.Value.Path}: {ex.Message}");
        }
        PumpEmbedded(host);
    }

    internal void UpdatePreviewSize(int edge, Host host, Action cancelCanvasProbeInputs)
    {
        if (host.IsSyncing() || host.GetFile() == null || host.IsClosing() ||
            (edge == requestedPreviewLongEdge && (edge == previewLongEdge || host.IsPreviewResizeEnabled())))
            return;
        cancelCanvasProbeInputs();
        requestedPreviewLongEdge = edge;
        host.StopPreviewResize();
        if (host.IsExporting()) return;
        if (edge == previewLongEdge) { host.UpdateBusy(); return; }
        if (host.GetSettings().Denoise.Enabled && edge > 0 && previewLongEdge > 0)
        {
            host.StartPreviewResize();
            host.UpdateBusy();
        }
        else
        {
            CommitPreviewSize(host);
        }
    }

    internal void CommitPreviewSize(Host host)
    {
        host.StopPreviewResize();
        previewLongEdge = requestedPreviewLongEdge;
        Schedule(host, initialPreview: result == null, viewportOnly: !previewDeferred);
    }

    internal void ResumePreview(Host host)
    {
        if (host.IsExporting() || host.IsClosing()) return;
        if (previewDeferred || requestedPreviewLongEdge != previewLongEdge) CommitPreviewSize(host);
        else { host.UpdateBusy(); Pump(host); }
    }

    internal void Schedule(Host host, bool initialPreview = false, bool viewportOnly = false)
    {
        var file = host.GetFile();
        if (!host.IsReady() || file == null || host.IsClosing()) return;
        if (host.IsExporting()) { CancelAdjacentPrefetch(); previewDeferred = true; return; }
        host.ReconcileAI();
        var settings = host.GetSettings();
        if (TryHandlePendingAI(file, settings, host, out var degradeFailedAI))
            return;
        previewDeferred = false;
        if (host.IsTransformActive()) { host.SetTransformPreviewReady(false); host.RefreshCropDraft(); }
        if (!settings.Denoise.Enabled && host.IsPreviewResizeEnabled())
        {
            host.StopPreviewResize();
            previewLongEdge = requestedPreviewLongEdge;
        }
        var lut = host.GetLut();
        EnsureLookWatch(settings.IsHDREditing ? null : lut, host.IsClosing, host.DispatchUi, host.RefreshControls);
        var lookAvailable = (!settings.RequiresLutFile || lut != null) && lookAvailability.IsAvailable(settings.IsHDREditing, lut);
        var degradeMissingSdrLook = !settings.IsHDREditing && !lookAvailable;
        lookDegraded = degradeMissingSdrLook;
        var lookGeneration = lookAvailability.Generation;
        host.SetRenderFailed(false);
        var proxy = !degradeFailedAI && (host.IsInteracting() || initialPreview);
        var previewSettings = settings.Clone();
        if (degradeFailedAI) previewSettings.ActiveAIDenoise = false;
        previewSettings.Geometry = host.GetPreviewGeometry();
        previewSettings.Lens = host.GetPreviewLens();
        var openRevision = host.GetOpenRevision();
        var source = CurrentViewSource(file, openRevision);
        var sourceGeneration = viewSourceState.Generation;
        var baselineCs = host.GetBaselineCaptureSharpening?.Invoke();
        var baselineWavelet = host.GetBaselineWaveletDenoise?.Invoke();
        var referenceKey = source == null ? null : CreateNeutralReferenceKey(source, file, previewSettings, previewLongEdge, baselineCs, baselineWavelet);
        if (referenceKey == null ? acceptedReference != null : acceptedReference != referenceKey)
        {
            neutralResult = null;
            acceptedReference = null;
            host.RefreshViewingFrames();
        }
        var quiet = viewportOnly && host.GetExactReady() && !scheduler.Busy && !proxy && !host.IsTransformActive();
        CancelAdjacentPrefetch(unlessMatchingPath: initialPreview && !host.IsInteracting() ? file : null);
        scheduler.Submit(latestPreview = new(
            file,
            previewSettings,
            lut,
            RenderEdge(proxy),
            proxy,
            host.GetRequestedGpuMode(),
            view.NeedsReference || host.IsInspectionNeedsReference(),
            !degradeFailedAI && initialPreview,
            host.GetTransformGeneration(),
            openRevision,
            source,
            previewSettings.ActiveAIDenoise ? host.GetAiJob().Identity : null,
            SourceGeneration: sourceGeneration,
            LookGeneration: lookGeneration,
            LookDegraded: degradeMissingSdrLook,
            ReferenceEdge: previewLongEdge,
            BaselineCaptureSharpening: baselineCs,
            AiDegraded: degradeFailedAI,
            BaselineWaveletDenoise: baselineWavelet));
        quietViewportRevision = quiet ? scheduler.Revision : -1;
        host.SetExactReady(false);
        if (!quiet) host.RenderScheduled();
        host.UpdateBusy();
        Pump(host);
    }

    internal async void Pump(Host host)
    {
        var ticket = scheduler.Start();
        if (ticket == null) return;
        RenderedImage? neutral = null, rendered = null;
        HslTargetSample? hslSample = null;
        RenderEngine.WbProbeSample? wbSample = null;
        Exception? failure = null;
        string? thumbnailResources = null;
        var thumbnailAIBackend = host.GetRequestedAIBackend();
        var thumbnailAIDevice = host.GetAiPreference().DeviceID;
        var appPaths = host.GetAppPaths();
        var aiDiagnostics = host.GetAiDiagnostics();
        var modelDirectory = host.ResolveAIModelDirectory();
        OriginalIdentity? beforeRenderSource = null, afterRenderSource = null;
        var workerLookAvailable = true;
        var usedWarmExactHit = false;
        var wasProgressiveStage1 = false;
        var current = false;
        try
        {
            Action? renderStarted = ticket.Id == quietViewportRevision
                ? () => host.DispatchUi(() =>
                {
                    if (host.IsClosing() || scheduler.Active != ticket || scheduler.Revision != ticket.Id) return;
                    quietViewportRevision = -1;
                    host.SetStatus(() => Loc.Text("正在显影…"), false);
                    host.UpdateBusy();
                })
                : null;
            (neutral, rendered) = await Task.Run(() =>
            {
                var w = ticket.Value;
                Func<bool> shouldCancel = () =>
                    host.IsClosing() ||
                    ((!w.Interactive || w.Refine) && ticket.Id != scheduler.Revision) ||
                    host.GetOpenRevision() != w.OpenRevision;
                if (w.Probe is { } probe)
                {
                    lock (nativeRenderGate)
                    {
                        var activeEngine = EnsureRenderEngine(appPaths, modelDirectory, aiDiagnostics, w.GpuMode, w.AIIdentity?.DeviceID ?? "");
                        var probeLut = (!w.Settings.IsHDREditing && (w.LookDegraded || !LookAvailabilityTracker.ProbeExists(false, w.Lut))) ? null : w.Lut;
                        hslSample = activeEngine.SampleHsl(w.File, w.Settings, probeLut, w.Edge, w.Interactive, probe.Revision, probe.Point.X, probe.Point.Y);
                    }
                    return ((RenderedImage?)null, (RenderedImage?)null);
                }
                if (w.WbProbe is { } wbProbe)
                {
                    lock (nativeRenderGate)
                    {
                        var activeEngine = EnsureRenderEngine(appPaths, modelDirectory, aiDiagnostics, w.GpuMode, w.AIIdentity?.DeviceID ?? "");
                        var probeLut = (!w.Settings.IsHDREditing && (w.LookDegraded || !LookAvailabilityTracker.ProbeExists(false, w.Lut))) ? null : w.Lut;
                        wbSample = activeEngine.SampleWhiteBalance(w.File, w.Settings, probeLut, w.Edge, wbProbe.Point.X, wbProbe.Point.Y);
                    }
                    return ((RenderedImage?)null, (RenderedImage?)null);
                }
                beforeRenderSource = ViewSourceState.TryReadIdentity(w.File);
                workerLookAvailable = (!w.Settings.RequiresLutFile || w.Lut != null) && LookAvailabilityTracker.ProbeExists(w.Settings.IsHDREditing, w.Lut);
                var effectiveDegraded = !w.Settings.IsHDREditing && (w.LookDegraded || !workerLookAvailable);
                var effectiveLut = effectiveDegraded ? null : w.Lut;
                try
                {
                    if (!effectiveDegraded && !w.AiDegraded)
                    {
                        try
                        {
                            thumbnailResources = EditedPhotoPreviewKey.ResourceFingerprint(
                                w.Settings.Capture(),
                                w.Lut,
                                thumbnailAIBackend,
                                thumbnailAIDevice,
                                appPaths.HdrLooksDirectory,
                                appPaths.HdrCameraProfilesDirectory,
                                modelDirectory,
                                appPaths.CameraInputProfilesDirectory);
                        }
                        catch { }
                    }
                    var execution = ExecutePreviewRenderWork(
                        w, beforeRenderSource, effectiveLut, effectiveDegraded, workerLookAvailable,
                        appPaths, modelDirectory, aiDiagnostics, w.AIIdentity?.DeviceID ?? "",
                        renderStarted, shouldCancel);
                    workerLookAvailable = execution.WorkerLookAvailable;
                    usedWarmExactHit = execution.UsedWarmExactHit;
                    wasProgressiveStage1 = execution.WasProgressiveStage1;
                    if (!workerLookAvailable || execution.InputProfileDegraded)
                        thumbnailResources = null;
                    return (execution.Neutral, execution.Result);
                }
                finally
                {
                    afterRenderSource = ViewSourceState.TryReadIdentity(w.File);
                }
            });
        }
        catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex)) { failure = ex; }
        finally { current = scheduler.Finish(ticket); }
        if (host.IsClosing()) { host.FinishClose(); return; }
        var work = ticket.Value;
        var aiJob = host.GetAiJob();
        if (work.Probe is { } probeWork)
        {
            var sample = hslSample ?? HslTargetSample.Unavailable(probeWork.Revision, HslTargetAvailability.Failed);
            host.AcceptProbeResult(work, sample, current);
            if (current && failure != null && work.OpenRevision == host.GetOpenRevision() &&
                work.File == host.GetFile() && work.AIIdentity == aiJob.Identity)
                host.HandleAIFailure(failure);
            host.UpdateBusy();
            Pump(host);
            host.QueuePendingReset();
            return;
        }
        if (work.WbProbe is not null)
        {
            host.AcceptWbProbeResult(work, wbSample, current);
            if (current && failure != null && work.OpenRevision == host.GetOpenRevision() &&
                work.File == host.GetFile() && work.AIIdentity == aiJob.Identity)
                host.HandleAIFailure(failure);
            host.UpdateBusy();
            Pump(host);
            host.QueuePendingReset();
            return;
        }
        try
        {
            var currentFile = host.GetFile();
            var currentOpenRevision = host.GetOpenRevision();
            var currentLut = host.GetLut();
            var currentSettings = host.GetSettings();
            var sameOpenFile = work.OpenRevision == currentOpenRevision && work.File == currentFile;
            if (sameOpenFile)
            {
                if (!work.Settings.IsHDREditing && work.Lut == currentLut && (current || workerLookAvailable))
                    lookAvailability.ApplyWorkerCheck(work.Lut, workerLookAvailable, work.LookGeneration);
                if (current || afterRenderSource != null)
                {
                    var probeOutcome = viewSourceState.ApplyProbeResult(work.File, work.OpenRevision, afterRenderSource, work.SourceGeneration);
                    if (current && failure == null && probeOutcome == ViewSourceProbeOutcome.Stale &&
                        CurrentViewSource(currentFile, currentOpenRevision) == null && beforeRenderSource != null && afterRenderSource != null &&
                        beforeRenderSource.SameFile(afterRenderSource))
                    {
                        viewSourceState.ApplyProbeResult(work.File, work.OpenRevision, afterRenderSource);
                    }
                }
            }
            var effectiveSource = ViewSourceState.ResolveWorkerFrameSource(
                work.Source, beforeRenderSource, afterRenderSource,
                sameOpenFile ? CurrentViewSource(currentFile, currentOpenRevision) : null, sameOpenFile);
            var sameSource = effectiveSource != null;
            var sameRenderInputs = HasCurrentInputs(work, host) &&
                (!(view.NeedsReference || host.IsInspectionNeedsReference()) || work.Compare) &&
                (current || (work.Interactive && host.IsInteracting() && work.Edge == RenderEdge(true)));
            var aiRunning = currentSettings.ActiveAIDenoise && aiJob.State.IsRunning;
            var disposition = PreviewFallback.ResolveMainPreviewDisposition(
                current, sameOpenFile, sameRenderInputs, sameSource, previewDeferred, aiRunning, host.GetRenderFailed(), failure != null);

            if (disposition == MainPreviewDisposition.DegradeWithError)
            {
                ApplyMainPreviewFailure(failure!, host);
            }
            else if (disposition == MainPreviewDisposition.DegradeSourceUnavailable)
            {
                ApplyMainPreviewFailure(null, host);
            }
            else if (disposition == MainPreviewDisposition.PublishFrame)
            {
                if (rendered != null && neutral != null)
                {
                    if (work.Settings.ActiveAIDenoise) host.ClearAiNotReady();
                    var previousResult = result;
                    var previousAcceptedAfter = acceptedAfter;
                    var previousNeutral = neutralResult;
                    var previousNeutralRevision = neutralRevision;
                    var previousAcceptedReference = acceptedReference;
                    var (previousHslWork, previousHslSettings, previousHslRevision) = host.GetHslAccepted();
                    var previousGpuMode = renderedGpuMode;
                    try
                    {
                        var frameSource = effectiveSource!;
                        rendered = NormalizePublishedFrame(
                            rendered, previousResult, previousAcceptedAfter, frameSource, work.Settings, wasProgressiveStage1);
                        result = rendered;
                        resultWithoutAI = work.AiDegraded;
                        var workReferenceEdge = work.ReferenceEdge ?? work.Edge;
                        var workReferenceKey = CreateNeutralReferenceKey(frameSource, work.File, work.Settings, workReferenceEdge, work.BaselineCaptureSharpening, work.BaselineWaveletDenoise);
                        acceptedAfter = workReferenceKey;
                        if (!host.IsTransformActive() && rendered.WhiteBalance is { } whiteBalance)
                            currentSettings.ResolveWhiteBalance(whiteBalance);
                        var acceptedSettings = work.Settings.Clone();
                        if (rendered.WhiteBalance is { } acceptedWhiteBalance)
                            acceptedSettings.ResolveWhiteBalance(acceptedWhiteBalance);
                        host.SetHslAccepted(
                            work with { Source = frameSource },
                            acceptedSettings.Capture(),
                            new((ulong)currentOpenRevision, (ulong)ticket.Id));
                        host.SetSyncing(true);
                        try { host.SetViewportSourceSize(rendered.NativeWidth, rendered.NativeHeight); }
                        finally { host.SetSyncing(false); }
                        if (work.Settings.Geometry.IsIdentity)
                            host.SetSourceNativeSize((
                                rendered.NativeWidth > 0 ? rendered.NativeWidth : rendered.PixelWidth,
                                rendered.NativeHeight > 0 ? rendered.NativeHeight : rendered.PixelHeight));
                        renderedGpuMode = work.GpuMode;
                        if (work.Compare && !wasProgressiveStage1)
                        {
                            neutralResult = neutral;
                            neutralRevision = currentOpenRevision;
                            acceptedReference = workReferenceKey;
                        }
                        else if (work.Source == null || !work.Source.SameFile(frameSource))
                        {
                            neutralResult = null;
                            acceptedReference = null;
                        }
                        host.RefreshViewingFrames();
                        host.RefreshRenderLabels();
                    }
                    catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
                    {
                        result = previousResult;
                        acceptedAfter = previousAcceptedAfter;
                        neutralResult = previousNeutral;
                        neutralRevision = previousNeutralRevision;
                        acceptedReference = previousAcceptedReference;
                        host.SetHslAccepted(previousHslWork, previousHslSettings, previousHslRevision);
                        renderedGpuMode = previousGpuMode;
                        throw;
                    }
                    var effectiveWork = usedWarmExactHit ? work with { Interactive = false, Refine = false } : work;
                    var frameDegraded = !work.Settings.IsHDREditing &&
                        (work.LookDegraded || !workerLookAvailable || (host.GetSettings().RequiresLutFile && currentLut == null) || !lookAvailability.IsAvailable(false, currentLut));
                    lookDegraded = frameDegraded;
                    var exact = current && !effectiveWork.Interactive && !host.IsTransformActive() && !work.AiDegraded;
                    host.SetExactReady(exact);
                    if (frameDegraded || work.AiDegraded)
                    {
                        host.SetAcceptedPhotoPreviewResources(null);
                    }
                    else if (exact && thumbnailResources != null)
                    {
                        host.SetAcceptedPhotoPreviewResources(thumbnailResources);
                        host.CacheCurrentPhotoPreview(thumbnailResources);
                    }
                    if (host.IsTransformActive())
                    {
                        host.SetTransformPreviewReady(current && !effectiveWork.Interactive);
                        if (host.GetTransformTool() == TransformTool.Geometry)
                            host.SetGeometryCanvasSize(rendered.NativeWidth, rendered.NativeHeight);
                        host.RefreshCropDraft();
                    }
                    var isSettledFrame = !WillScheduleNextPreview(
                        effectiveWork, current, failure, currentFile, host.IsInteracting(),
                        host.IsPreviewResizeEnabled(), host.IsSyncing(), host.IsClosing(),
                        host.IsExporting(), host.GetCanvasPreviewLongEdge());
                    if (frameDegraded)
                    {
                        if (work.AiDegraded) host.SetRenderFailed(true);
                        host.SetStatus(() => Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), true);
                    }
                    else if (work.AiDegraded)
                    {
                        ApplyAiAwaitingRetryFailure(host);
                    }
                    else
                    {
                        Func<string> cleanPreviewStatus = () => $"{(effectiveWork.Interactive ? Loc.Text("交互预览") : effectiveWork.Edge == 0 ? Loc.Text("原尺寸") : Loc.Text("预览"))} {rendered.PixelWidth} × {rendered.PixelHeight} · {Path.GetFileName(work.File)}";
                        var status = host.DeliverRenderNotices(work.OpenRevision, host.GetEditRevision(), isSettledFrame, cleanPreviewStatus);
                        host.SetStatus(status, false);
                    }
                    if (current) host.RecordPhotoImport(work.File);
                    if (exact) host.RecordExactPreviewBreadcrumb(rendered);
                    host.RefreshControls();
                    UpdatePreviewSize(host.GetCanvasPreviewLongEdge(), host, host.CancelCanvasProbeInputs);
                    if (exact && isSettledFrame && failure == null)
                        MaybeScheduleAdjacentPrefetch(effectiveWork, host, appPaths, modelDirectory, aiDiagnostics, thumbnailAIDevice);
                }
                else if (current && !previewDeferred && !aiRunning && !host.GetRenderFailed())
                {
                    ApplyMainPreviewFailure(null, host);
                }
            }
            if (current && work.Refine && !usedWarmExactHit && failure == null && !host.GetRenderFailed() &&
                work.File == host.GetFile() && !host.IsInteracting())
                Schedule(host);
        }
        catch (Exception ex) when (PreviewFallback.ShouldDegrade(ex))
        {
            failure = ex;
            if (current) ApplyMainPreviewFailure(ex, host);
        }
        host.UpdateBusy();
        host.TryFinishPendingProcessingMigration();
        Pump(host);
        host.QueuePendingReset();
    }

    internal void ApplyMainPreviewFailure(Exception? failure, Host host)
    {
        FailedWithoutAI = failure is not (AINotReadyException or AIDenoiseException);
        if (failure != null) host.RecordPreviewError(failure);
        Trace.WriteLine($"Main preview fallback for {host.GetFile()}: {failure?.Message ?? "Source unavailable"}");
        var outcome = failure != null
            ? PreviewFallback.DegradeMainPreview(failure, result != null, openingPreview != null)
            : PreviewFallback.DegradeUnavailableSource(result != null, openingPreview != null);
        host.ClearPendingAllReset();
        host.AfterRenderFailure();
        host.SetExactReady(outcome.ExactReady);
        host.SetTransformPreviewReady(outcome.TransformPreviewReady);
        host.SetRenderFailed(outcome.RenderFailed);
        host.RefreshCropDraft();
        host.RefreshRenderLabels();
        host.CancelProcessingMigration();
        if (failure == null)
        {
            host.SetStatus(() => Loc.Text("预览未更新"), true);
            return;
        }
        if (!host.HandleAIFailure(failure))
            host.SetStatus(() => Loc.Text("预览未更新") + " · " + outcome.StatusError, true);
        else if (!host.GetAiJob().State.IsRunning)
        {
            host.SetStatus(() => FormatAiFailureStatus(host.GetAiJob().State), true);
            if (result == null && failure is AIDenoiseException) Schedule(host); // 还没有画面：先不含 AI 降噪打开
        }
    }

    internal async Task ApplyInlineHDRLookAsync(Func<HDRSettings, HDRSettings> load, Host host, Func<Adjustments> stored)
    {
        var settings = stored();
        var file = host.GetFile();
        if (!settings.IsHDREditing || file == null || host.IsExporting() ||
            host.IsClosing() || host.IsTransformActive() || hdrLookLoading ||
            host.GetAiJob().State.IsRunning || !host.PrepareAdjustmentCommand() ||
            settings.HDR is not { Mode: HDRMode.Hdr } hdr) return;
        var opened = host.GetOpenRevision();
        var revision = host.GetEditRevision();
        var applied = false;
        hdrLookLoading = true;
        hdrLookError = null;
        host.RefreshControls();
        try
        {
            var next = await Task.Run(() => load(hdr));
            if (InlineHdrLookPrepared is { } prepared) await prepared();
            if (host.IsClosing() || host.GetFile() != file || opened != host.GetOpenRevision() ||
                revision != host.GetEditRevision() || stored().HDR is not { Mode: HDRMode.Hdr }) return;
            stored().HDR = next;
            hdrLookError = null;
            host.MarkEdited();
            applied = true;
        }
        catch (Exception failure) when (failure is IOException or UnauthorizedAccessException or System.Text.Json.JsonException or AdjustmentTransferException)
        {
            if (!host.IsClosing() && host.GetFile() == file && opened == host.GetOpenRevision())
                hdrLookError = Loc.Text("无法读取外观文件。");
        }
        finally
        {
            if (!host.IsClosing() && opened == host.GetOpenRevision())
            {
                hdrLookLoading = false;
                host.RefreshControls();
                if (applied && host.GetFile() == file) Schedule(host);
            }
        }
    }

    internal bool WillScheduleNextPreview(
        RenderWork work,
        bool current,
        Exception? failure,
        string? currentFile,
        bool interacting,
        bool previewResizeEnabled,
        bool syncing,
        bool isClosing,
        bool exporting,
        int canvasPreviewLongEdge)
    {
        if (!current || work.Interactive) return true;
        if (work.Refine && failure == null && work.File == currentFile && !interacting) return true;
        if (scheduler.Busy || previewResizeEnabled) return true;
        return !syncing && !isClosing && !exporting && currentFile != null && canvasPreviewLongEdge != previewLongEdge;
    }

    internal static string? FormatFallbackToolTip(RenderedImage rendered, int gpuMode)
    {
        if (rendered.HDR != null || rendered.Backend == 3 || gpuMode == 0)
            return null;
        string? reasonText = rendered.FallbackReason switch
        {
            Native.GpuFallbackReason.BasicV3Controls => Loc.Text("已启用基础 v3 色调或对比度控制（需在 CPU 上运行）"),
            Native.GpuFallbackReason.Atmosphere => Loc.Text("已启用清晰度或去朦胧（需在 CPU 上运行）"),
            Native.GpuFallbackReason.Curves => Loc.Text("已启用通道曲线或不受支持的色调曲线（需在 CPU 上运行）"),
            Native.GpuFallbackReason.C5Wavelet => Loc.Text("已启用 C5 小波降噪（需在 CPU 上运行）"),
            Native.GpuFallbackReason.DcpLook => Loc.Text("当前 DCP 外观（.rlook）需要 CPU 显影"),
            Native.GpuFallbackReason.LutContract => Loc.Text("当前 LUT 色彩契约需要 CPU 显影"),
            Native.GpuFallbackReason.Geometry => Loc.Text("当前几何变换在强制 GPU 下不支持"),
            Native.GpuFallbackReason.DisplayInput => Loc.Text("普通显示图像或 Normal X3F 在 CPU 上显影"),
            Native.GpuFallbackReason.GpuDisabled => Loc.Text("Direct3D 11 已被禁用（RAWLAB_DISABLE_D3D11）"),
            Native.GpuFallbackReason.NoAdapter => Loc.Text("未检测到可用的 Direct3D 11 硬件 GPU"),
            Native.GpuFallbackReason.Cooldown => Loc.Text("Direct3D 11 设备正在恢复冷却中"),
            Native.GpuFallbackReason.DeviceError => Loc.Text("Direct3D 11 设备或着色器执行失败"),
            Native.GpuFallbackReason.FilterError => Loc.Text("Direct3D 11 滤镜执行失败"),
            Native.GpuFallbackReason.UnsupportedCapability => Loc.Text("图像尺寸、纹理或缓冲区超出 Direct3D 11 能力限制"),
            Native.GpuFallbackReason.VramBudget => Loc.Text("显存不足，Direct3D 11 各执行层级都放不下"),
            _ => null,
        };
        if (reasonText == null)
            return string.IsNullOrWhiteSpace(rendered.GpuError) ? null : Loc.Format("GPU 已回退至 CPU：{0}", rendered.GpuError);
        return string.IsNullOrWhiteSpace(rendered.GpuError)
            ? Loc.Format("GPU 已回退至 CPU：{0}", reasonText)
            : Loc.Format("GPU 已回退至 CPU：{0}（{1}）", reasonText, rendered.GpuError);
    }

    public void Dispose()
    {
        disposed = true;
        CancelAdjacentPrefetch();
        ClearReferenceView(evictCache: false);
        DisposeReferenceEngine();
        DisposeCaptureSharpeningMaskEngine();
        DisposeSourceWatches();
        if (hdrPresentationCancellation is { } cts)
        {
            hdrPresentationCancellation = null;
            cts.Cancel();
            cts.Dispose();
        }
        hdrFalseColorCache.Clear();
        hdrFalseColorPending.Clear();
        DisposeEngine();
    }
}
