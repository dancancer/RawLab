using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record CaptureSharpeningMaskKey(
    long OpenRevision,
    CaptureSharpeningSettings CaptureSharpening,
    GeometrySettings Geometry,
    int RawNoiseReduction,
    bool IsHDREditing);

internal sealed partial class PreviewRenderCoordinator
{
    private (CaptureSharpeningMaskKey Key, BitmapSource Mask)? captureSharpeningMaskOverlay;
    private bool captureSharpeningMaskPreviewActive;
    private int captureSharpeningMaskInFlight;
    private long captureSharpeningMaskRequestEpoch;
    private CaptureSharpeningMaskKey? captureSharpeningMaskTarget;

    private RenderEngine? captureSharpeningMaskEngine;
    private readonly object captureSharpeningMaskEngineGate = new();
    private readonly object captureSharpeningMaskWorkerGate = new();
    private Task captureSharpeningMaskWorkerTask = Task.CompletedTask;
    private Func<RenderEngine, BitmapSource?>? pendingCaptureSharpeningMaskRender;
    private TaskCompletionSource<BitmapSource?>? pendingCaptureSharpeningMaskCompletion;
    private (AppPaths AppPaths, string? ResolvedModel, AIDiagnosticStore AiDiagnostics, int GpuMode, string AiDeviceID) pendingCaptureSharpeningMaskSpec;
    private long pendingCaptureSharpeningMaskEpoch;
    private bool captureSharpeningMaskDisposeRequested;

    internal static CaptureSharpeningMaskKey CreateCaptureSharpeningMaskKey(long openRevision, Adjustments settings) =>
        new(
            openRevision,
            settings.CaptureSharpening,
            settings.IsHDREditing ? (settings.HDR?.Geometry ?? settings.Geometry) : settings.Geometry,
            settings.IsHDREditing ? (settings.HDR?.CameraSettings.FbddLevel ?? 0) : 0,
            settings.IsHDREditing);

    internal static NeutralReferenceKey CreateNeutralReferenceKey(
        OriginalIdentity source,
        string file,
        Adjustments settings,
        int edge,
        CaptureSharpeningSettings? baselineCaptureSharpening = null,
        DenoiseSettings? baselineWaveletDenoise = null)
    {
        var isRaster = PhotoInput.IsRaster(file);
        var neutralCs = NeutralReference.ResolveNeutralCaptureSharpening(file, settings, baselineCaptureSharpening);
        var neutralWavelet = NeutralReference.ResolveNeutralWaveletDenoise(file, settings, baselineWaveletDenoise);
        return new(
            source,
            isRaster,
            settings.Processing,
            settings.Geometry,
            settings.Lens,
            edge,
            settings.IsHDREditing,
            settings.X3fMode,
            NeutralReference.HDRCameraSettings(settings.IsHDREditing ? settings.HDR : null),
            neutralCs.Enabled,
            CaptureSharpening: neutralCs,
            ExposureMode: NeutralReference.ResolveNeutralExposureMode(file, settings),
            WaveletDenoise: neutralWavelet);
    }

    internal (CaptureSharpeningMaskKey Key, BitmapSource Mask)? CaptureSharpeningMaskOverlay
    {
        get => captureSharpeningMaskOverlay;
        set => captureSharpeningMaskOverlay = value;
    }

    internal bool CaptureSharpeningMaskPreviewActive
    {
        get => captureSharpeningMaskPreviewActive;
        set => captureSharpeningMaskPreviewActive = value;
    }

    internal int CaptureSharpeningMaskInFlight
    {
        get => captureSharpeningMaskInFlight;
        set => captureSharpeningMaskInFlight = value;
    }

    internal bool CaptureSharpeningMaskPending => captureSharpeningMaskInFlight > 0;

    internal long CaptureSharpeningMaskRequestEpoch
    {
        get => Volatile.Read(ref captureSharpeningMaskRequestEpoch);
        set => Volatile.Write(ref captureSharpeningMaskRequestEpoch, value);
    }

    internal long AdvanceCaptureSharpeningMaskEpoch() => Interlocked.Increment(ref captureSharpeningMaskRequestEpoch);

    internal void SetCaptureSharpeningMaskTarget(CaptureSharpeningMaskKey? target) =>
        captureSharpeningMaskTarget = target;

    internal bool ClearCaptureSharpeningMaskPreviewState(bool evictWorker = false)
    {
        var wasActive = captureSharpeningMaskPreviewActive || captureSharpeningMaskOverlay != null;
        captureSharpeningMaskPreviewActive = false;
        var epoch = AdvanceCaptureSharpeningMaskEpoch();
        captureSharpeningMaskOverlay = null;
        if (evictWorker)
            EvictCaptureSharpeningMaskWorker(epoch);
        else
            CancelPendingCaptureSharpeningMaskWork();
        return wasActive;
    }

    internal Task<BitmapSource?> ScheduleCaptureSharpeningMaskRenderAsync(
        long epoch,
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID,
        Func<RenderEngine, BitmapSource?> renderWithEngine)
    {
        if (disposed || CaptureSharpeningMaskRequestEpoch != epoch)
            return Task.FromCanceled<BitmapSource?>(new CancellationToken(canceled: true));

        var tcs = new TaskCompletionSource<BitmapSource?>(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (captureSharpeningMaskWorkerGate)
        {
            if (disposed || CaptureSharpeningMaskRequestEpoch != epoch)
            {
                tcs.TrySetCanceled();
                return tcs.Task;
            }
            pendingCaptureSharpeningMaskCompletion?.TrySetCanceled();
            pendingCaptureSharpeningMaskCompletion = tcs;
            pendingCaptureSharpeningMaskEpoch = epoch;
            pendingCaptureSharpeningMaskSpec = (appPaths, resolvedModel, aiDiagnostics, gpuMode, aiDeviceID);
            pendingCaptureSharpeningMaskRender = renderWithEngine;
            if (captureSharpeningMaskWorkerTask.IsCompleted)
                captureSharpeningMaskWorkerTask = Task.Run(RunCaptureSharpeningMaskWorkerLoop);
        }
        return tcs.Task;
    }

    internal void EvictCaptureSharpeningMaskWorker() =>
        EvictCaptureSharpeningMaskWorker(AdvanceCaptureSharpeningMaskEpoch());

    internal void DisposeCaptureSharpeningMaskEngine()
    {
        AdvanceCaptureSharpeningMaskEpoch();
        lock (captureSharpeningMaskWorkerGate)
        {
            pendingCaptureSharpeningMaskCompletion?.TrySetCanceled();
            pendingCaptureSharpeningMaskCompletion = null;
            pendingCaptureSharpeningMaskRender = null;
            captureSharpeningMaskDisposeRequested = false;
        }
        lock (captureSharpeningMaskEngineGate)
        {
            captureSharpeningMaskEngine?.Dispose();
            captureSharpeningMaskEngine = null;
        }
    }

    internal Task WaitForCaptureSharpeningMaskWorkerIdleAsync()
    {
        lock (captureSharpeningMaskWorkerGate)
            return captureSharpeningMaskWorkerTask;
    }

    internal bool HasCaptureSharpeningMaskEngineForTests
    {
        get
        {
            if (Monitor.TryEnter(captureSharpeningMaskEngineGate, 0))
            {
                try { return captureSharpeningMaskEngine != null; }
                finally { Monitor.Exit(captureSharpeningMaskEngineGate); }
            }
            return true;
        }
    }

    private void CancelPendingCaptureSharpeningMaskWork()
    {
        lock (captureSharpeningMaskWorkerGate)
        {
            pendingCaptureSharpeningMaskCompletion?.TrySetCanceled();
            pendingCaptureSharpeningMaskCompletion = null;
            pendingCaptureSharpeningMaskRender = null;
        }
    }

    private void EvictCaptureSharpeningMaskWorker(long epoch)
    {
        lock (captureSharpeningMaskWorkerGate)
        {
            pendingCaptureSharpeningMaskCompletion?.TrySetCanceled();
            pendingCaptureSharpeningMaskCompletion = null;
            pendingCaptureSharpeningMaskRender = null;
            captureSharpeningMaskDisposeRequested = true;
        }

        if (Monitor.TryEnter(captureSharpeningMaskEngineGate, 0))
        {
            try
            {
                if (CaptureSharpeningMaskRequestEpoch == epoch)
                {
                    captureSharpeningMaskEngine?.Dispose();
                    captureSharpeningMaskEngine = null;
                    lock (captureSharpeningMaskWorkerGate)
                    {
                        if (CaptureSharpeningMaskRequestEpoch == epoch)
                            captureSharpeningMaskDisposeRequested = false;
                    }
                }
            }
            finally { Monitor.Exit(captureSharpeningMaskEngineGate); }
        }
        else
        {
            lock (captureSharpeningMaskWorkerGate)
            {
                if (captureSharpeningMaskWorkerTask.IsCompleted && captureSharpeningMaskDisposeRequested)
                    captureSharpeningMaskWorkerTask = Task.Run(RunCaptureSharpeningMaskWorkerLoop);
            }
        }
    }

    private RenderEngine EnsureCaptureSharpeningMaskEngineLocked(
        AppPaths appPaths,
        string? resolvedModel,
        AIDiagnosticStore aiDiagnostics,
        int gpuMode,
        string aiDeviceID)
    {
        if (captureSharpeningMaskEngine != null &&
            !string.Equals(captureSharpeningMaskEngine.CurrentAIModelDirectory, resolvedModel, StringComparison.OrdinalIgnoreCase))
        {
            captureSharpeningMaskEngine.Dispose();
            captureSharpeningMaskEngine = null;
        }
        var active = captureSharpeningMaskEngine ??= CreateRenderEngine(appPaths, resolvedModel, aiDiagnostics, gpuMode: gpuMode, aiDeviceID: aiDeviceID);
        active.SetGpuMode(gpuMode);
        active.SetAIDevice(aiDeviceID);
        return active;
    }

    private void RunCaptureSharpeningMaskWorkerLoop()
    {
        while (true)
        {
            bool disposeNow;
            Func<RenderEngine, BitmapSource?>? work;
            TaskCompletionSource<BitmapSource?>? tcs;
            long epoch;
            (AppPaths AppPaths, string? ResolvedModel, AIDiagnosticStore AiDiagnostics, int GpuMode, string AiDeviceID) spec;

            lock (captureSharpeningMaskWorkerGate)
            {
                disposeNow = captureSharpeningMaskDisposeRequested;
                captureSharpeningMaskDisposeRequested = false;
                work = pendingCaptureSharpeningMaskRender;
                tcs = pendingCaptureSharpeningMaskCompletion;
                epoch = pendingCaptureSharpeningMaskEpoch;
                spec = pendingCaptureSharpeningMaskSpec;
                pendingCaptureSharpeningMaskRender = null;
                pendingCaptureSharpeningMaskCompletion = null;
                if (!disposeNow && work == null)
                    return;
            }

            if (disposeNow)
            {
                lock (captureSharpeningMaskEngineGate)
                {
                    captureSharpeningMaskEngine?.Dispose();
                    captureSharpeningMaskEngine = null;
                }
            }
            if (work == null) continue;
            if (disposed || CaptureSharpeningMaskRequestEpoch != epoch)
            {
                tcs?.TrySetCanceled();
                continue;
            }

            try
            {
                BitmapSource? rendered;
                var canceled = false;
                lock (captureSharpeningMaskEngineGate)
                {
                    if (disposed || CaptureSharpeningMaskRequestEpoch != epoch)
                    {
                        canceled = true;
                        rendered = null;
                    }
                    else
                    {
                        var activeEngine = EnsureCaptureSharpeningMaskEngineLocked(
                            spec.AppPaths,
                            spec.ResolvedModel,
                            spec.AiDiagnostics,
                            spec.GpuMode,
                            spec.AiDeviceID);
                        rendered = work(activeEngine);
                    }
                }
                if (canceled) tcs?.TrySetCanceled();
                else tcs?.TrySetResult(rendered);
            }
            catch (OperationCanceledException) { tcs?.TrySetCanceled(); }
            catch (Exception error) { tcs?.TrySetException(error); }
        }
    }

    internal BitmapSource? ResolveCaptureSharpeningMaskImage(bool hasPreviewResult, out bool needRefresh)
    {
        if (captureSharpeningMaskOverlay is { } entry &&
            (captureSharpeningMaskTarget == null ||
             entry.Key.OpenRevision != captureSharpeningMaskTarget.OpenRevision ||
             entry.Key.Geometry != captureSharpeningMaskTarget.Geometry ||
             entry.Key.IsHDREditing != captureSharpeningMaskTarget.IsHDREditing))
            captureSharpeningMaskOverlay = null;

        var maskImage = captureSharpeningMaskPreviewActive ? captureSharpeningMaskOverlay?.Mask : null;
        needRefresh = captureSharpeningMaskPreviewActive &&
            !CaptureSharpeningMaskPending &&
            hasPreviewResult &&
            captureSharpeningMaskTarget != null &&
            (captureSharpeningMaskOverlay is not { } current || current.Key != captureSharpeningMaskTarget);
        return maskImage;
    }
}
