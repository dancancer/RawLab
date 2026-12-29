using System.Runtime.InteropServices;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
    public PreviewFrame RenderPreview(string path, Adjustments settings, string? lut, int edge, bool interactive, bool compare, bool clipping, Action? renderStarted = null, Func<bool>? shouldCancel = null, bool progressiveStage1 = false, CaptureSharpeningSettings? baselineCaptureSharpening = null, DenoiseSettings? baselineWaveletDenoise = null)
    {
        if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
        ValidateHDRRender(settings);
        settings = PrepareInputSettings(path, settings);
        var (previousCallback, previousHandle, ticketHandle) = PushPreviewCancellation(shouldCancel);
        try
        {
            if (shouldCancel != null)
                Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, cancellationCallback,
                    GCHandle.ToIntPtr(ticketHandle)), session);

            var (rawStamp, lutStamp, photoSwitched, fileReplaced) = UpdatePreviewSourceStamp(path, lut);
            var sourceFingerprint = ProbePreviewSourceFingerprint(path, settings);
            var preparedRecipe = settings.IsHDREditing ? (PreparedRecipeSettings?)null : PrepareRecipe(path, settings);
            var isRaster = PhotoInput.IsRaster(path);
            var effectiveCaptureSharpening = !isRaster && settings.Processing.SupportsRawFrontEndV4 ? settings.CaptureSharpening : CaptureSharpeningSettings.Default;
            var effectiveRawDetail = effectiveCaptureSharpening.Enabled;
            var neutralCaptureSharpening = NeutralReference.ResolveNeutralCaptureSharpening(path, settings, baselineCaptureSharpening);
            var neutralWaveletDenoise = NeutralReference.ResolveNeutralWaveletDenoise(path, settings, baselineWaveletDenoise);
            var (previewInputProfilePath, previewIncludeInputProfile) = ResolveInputProfile(path, preparedRecipe?.Settings ?? settings, isExport: false, outputPath: null, out var inputProfileDegraded);
            var effectiveInputProfile = !isRaster && !PhotoInput.IsX3f(path) && !settings.IsHDREditing && settings.Processing.SupportsRawFrontEndV4 && !inputProfileDegraded
                ? settings.InputProfile
                : null;
            var editState = preparedRecipe is { } resolved
                ? CanonicalEditRecipe.EncodeState(resolved.Settings, isRaster, lutPath: lut, inputProfilePath: previewInputProfilePath, includeInputProfile: previewIncludeInputProfile)
                : null;
            var key = new PreviewKey(editState, settings.HDR, settings.ProRAWDecodeVersion, gpuMode, rawStamp, lutStamp, sourceFingerprint, effectiveRawDetail, effectiveCaptureSharpening, neutralCaptureSharpening, neutralWaveletDenoise);
            var fingerprintChanged = lastSourceFingerprint != sourceFingerprint;
            lastSourceFingerprint = sourceFingerprint;
            var cacheEdge = settings.IsHDREditing && sourceFingerprint != null ? HDRPreviewEdge(edge) : edge;
            var cacheKey = (key, cacheEdge);
            var resized = lastPreviewEdge > 0 && lastPreviewEdge != cacheEdge;
            lastPreviewEdge = cacheEdge;
            if (fileReplaced || photoSwitched || resized)
                EvictGpuDisplayCaches(clearAll: fileReplaced || photoSwitched || resized);

            var referenceKey = (Reference: new NeutralReferenceKey(rawStamp, isRaster, settings.Processing,
                settings.Geometry, settings.Lens, cacheEdge, settings.IsHDREditing, settings.X3fMode, NeutralReference.HDRCameraSettings(settings.IsHDREditing ? settings.HDR : null), neutralCaptureSharpening.Enabled, effectiveInputProfile, neutralCaptureSharpening, NeutralReference.ResolveNeutralExposureMode(path, settings), neutralWaveletDenoise), GpuMode: gpuMode, ProRAWDecodeVersion: settings.ProRAWDecodeVersion);
            var keepInteractiveOriginal = interactive && compare && !fingerprintChanged && original is { } existingOriginal &&
                existingOriginal.Key.GpuMode == referenceKey.GpuMode &&
                existingOriginal.Key.ProRAWDecodeVersion == referenceKey.ProRAWDecodeVersion &&
                existingOriginal.Key.Reference with { Edge = cacheEdge } == referenceKey.Reference;
            if (!keepInteractiveOriginal && (original?.Key != referenceKey || fingerprintChanged))
            {
                var oldOriginal = original;
                original = null;
                ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
            }

            return RenderPreviewCore(path, settings, lut, edge, interactive, compare, clipping, cacheKey, referenceKey, neutralCaptureSharpening, neutralWaveletDenoise, inputProfileDegraded, renderStarted, shouldCancel, progressiveStage1);
        }
        finally
        {
            PopPreviewCancellation(shouldCancel, previousCallback, previousHandle, ticketHandle);
        }
    }

    private (Native.CancellationCallback? PreviousCallback, GCHandle PreviousHandle, GCHandle TicketHandle) PushPreviewCancellation(Func<bool>? shouldCancel)
    {
        var previousCallback = cancellationCallback;
        var previousHandle = cancellationHandle;
        var ticketHandle = default(GCHandle);
        if (shouldCancel != null)
        {
            ticketHandle = GCHandle.Alloc(shouldCancel);
            cancellationHandle = ticketHandle;
            cancellationCallback = static context =>
            {
                try
                {
                    return GCHandle.FromIntPtr(context).Target is Func<bool> predicate && predicate() ? 1 : 0;
                }
                catch
                {
                    return 0;
                }
            };
        }
        return (previousCallback, previousHandle, ticketHandle);
    }

    private void PopPreviewCancellation(
        Func<bool>? shouldCancel,
        Native.CancellationCallback? previousCallback,
        GCHandle previousHandle,
        GCHandle ticketHandle)
    {
        if (shouldCancel == null) return;
        if (!session.IsInvalid && !session.IsClosed)
        {
            if (previousCallback != null)
            {
                var ptr = previousHandle.IsAllocated ? GCHandle.ToIntPtr(previousHandle) : IntPtr.Zero;
                _ = Native.sony2fuji_session_set_cancellation_callback(session, previousCallback, ptr);
            }
            else
            {
                _ = Native.sony2fuji_session_set_cancellation_callback(session, null, IntPtr.Zero);
            }
        }
        cancellationCallback = previousCallback;
        cancellationHandle = previousHandle;
        if (ticketHandle.IsAllocated) ticketHandle.Free();
    }

    private (OriginalIdentity Raw, OriginalIdentity? Lut, bool PhotoSwitched, bool FileReplaced) UpdatePreviewSourceStamp(string path, string? lut)
    {
        var rawStamp = OriginalIdentity.Read(path);
        var lutStamp = lut == null ? null : OriginalIdentity.Read(lut);
        var photoSwitched = sourceStamp is { } previousForSwitch && previousForSwitch.Raw.Path != rawStamp.Path;
        var fileReplaced = sourceStamp is { } previous &&
            ((previous.Raw.Path == rawStamp.Path && previous.Raw != rawStamp) ||
             (previous.Lut?.Path == lutStamp?.Path && previous.Lut != lutStamp));
        if (fileReplaced)
        {
            if (sourceStamp!.Value.Raw != rawStamp) { Native.sony2fuji_release_buffer(ref displayInput); inputStamp = null; }
            RecreateSession();
            lensStamp = null;
            lastGeometryRenderSize = null;
        }
        sourceStamp = (rawStamp, lutStamp);
        return (rawStamp, lutStamp, photoSwitched, fileReplaced);
    }

    private static string? ProbePreviewSourceFingerprint(string path, Adjustments settings)
    {
        if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var gainMapInfo) == HDRProbeState.Supported)
            return gainMapInfo!.CacheIdentity;
        if (settings.IsHDREditing && PhotoInput.IsRaw(path) &&
            PhotoInput.ProbeCameraRaw(path, out var cameraInfo, settings.Processing.Version) == HDRProbeState.Supported)
            return cameraInfo!.CacheIdentity;
        return null;
    }

    private PreviewFrame RenderPreviewCore(
        string path,
        Adjustments settings,
        string? lut,
        int edge,
        bool interactive,
        bool compare,
        bool clipping,
        (PreviewKey Key, int Edge) cacheKey,
        (NeutralReferenceKey Reference, int GpuMode, int? ProRAWDecodeVersion) referenceKey,
        CaptureSharpeningSettings neutralCaptureSharpening,
        DenoiseSettings neutralWaveletDenoise,
        bool inputProfileDegraded,
        Action? renderStarted,
        Func<bool>? shouldCancel,
        bool progressiveStage1)
    {
        if (progressiveStage1)
        {
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            renderStarted?.Invoke();
            var fastResult = Render(path, settings, lut, edge, interactive: true, statistics: false, clipping: false, viewportPreview: true)!;
            if (fastResult.CaptureSharpeningReport != null)
                fastResult = fastResult with { CaptureSharpeningReport = null };
            ReplaceInteractiveDisplayResource(fastResult.DisplayResource as DxgiDisplayResource);
            return new PreviewFrame(fastResult, fastResult, inputProfileDegraded);
        }
        PreviewFrame? cached = null;
        if (!settings.ActiveAIDenoise && !inputProfileDegraded)
        {
            previewCache.TryGet(cacheKey, out cached);
            if (cached != null) TouchMirrorCacheEntry(cacheKey);
        }
        if (cached != null && !compare)
        {
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            return WithClippingMask(ReferenceEquals(cached.Neutral, cached.Result) ? cached : new(cached.Result, cached.Result), clipping, shouldCancel);
        }
        if (cached != null && !ReferenceEquals(cached.Neutral, cached.Result))
        {
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            var oldOriginal = original;
            original = (referenceKey, cached.Neutral);
            ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
            return WithClippingMask(cached, clipping, shouldCancel);
        }
        var neutral = compare ? original?.Frame : null;
        if (cached == null || (compare && neutral == null)) renderStarted?.Invoke();
        if (compare && neutral == null)
        {
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            neutral = RenderNeutralReference(path, settings, neutralCaptureSharpening, neutralWaveletDenoise, edge, shouldCancel);
            if (neutral.Histogram.Length == 768)
            {
                var oldOriginal = original;
                original = (referenceKey, neutral);
                ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
            }
        }
        if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
        var result = cached?.Result ?? Render(path, settings, lut, edge, interactive, clipping: false, viewportPreview: true)!;
        var frame = new PreviewFrame(neutral ?? result, result, inputProfileDegraded);
        if (!interactive && !inputProfileDegraded && !settings.ActiveAIDenoise && result.Histogram.Length == 768 && (!compare || neutral?.Histogram.Length == 768))
        {
            SetMirrorCacheAndSync(cacheKey, frame);
        }
        else if (interactive)
        {
            ReplaceInteractiveDisplayResource(result.DisplayResource as DxgiDisplayResource);
        }
        return WithClippingMask(frame, clipping, shouldCancel);
    }

    internal static bool RawCacheDiffersFromNeutral(string path, Adjustments settings, Adjustments neutralSettings)
    {
        if (PhotoInput.IsRaster(path) || settings.IsHDREditing) return false;
        var recipeTintOffset = settings.MasterRecipeID != null &&
            settings[Parameter.Tint] * settings[Parameter.Strength] != 0;
        var captureSharpeningDiffers = !PhotoInput.IsX3f(path) &&
            settings.Processing.SupportsRawFrontEndV4 &&
            settings.CaptureSharpening != neutralSettings.CaptureSharpening;
        return !settings.CameraWhiteBalance ||
            recipeTintOffset ||
            settings.ExposureMode != neutralSettings.ExposureMode ||
            settings.ActiveAIDenoise ||
            captureSharpeningDiffers;
    }

    private RenderedImage RenderNeutralReference(string path, Adjustments settings, CaptureSharpeningSettings neutralCaptureSharpening, DenoiseSettings neutralWaveletDenoise, int edge, Func<bool>? shouldCancel)
    {
        var neutralSettings = NeutralReference.Settings(path, settings, neutralCaptureSharpening, neutralWaveletDenoise);
        if (!RawCacheDiffersFromNeutral(path, settings, neutralSettings))
            return Render(path, neutralSettings, null, edge, clipping: false, viewportPreview: true)!;
        // Isolate neutral decode onto an ephemeral engine so custom-WB / exposure-mode / AI-denoise /
        // capture-sharpening renders do not evict the active engine's decoded RAW cache; disable DXGI
        // surface ownership so neutral stays valid after neutralEngine is disposed.
        using var neutralEngine = new RenderEngine(
            gpuMode: gpuMode,
            lensDatabase: lensDatabase,
            statisticsAnalyzer: statisticsAnalyzer,
            aiModelDirectory: aiModelDirectory,
            aiCacheDirectory: aiCacheDirectory,
            aiBackend: aiBackendOverride,
            aiDeviceID: aiDeviceID,
            aiDiagnostics: aiDiagnosticStore,
            appPaths: appPaths);
        return neutralEngine.RenderNeutralIsolated(path, neutralSettings, edge, shouldCancel);
    }

    private RenderedImage RenderNeutralIsolated(string path, Adjustments neutralSettings, int edge, Func<bool>? shouldCancel)
    {
        var (previousCallback, previousHandle, ticketHandle) = PushPreviewCancellation(shouldCancel);
        try
        {
            if (shouldCancel != null)
                Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, cancellationCallback,
                    GCHandle.ToIntPtr(ticketHandle)), session);
            return Render(path, neutralSettings, null, edge, interactive: false, statistics: true, clipping: false, viewportPreview: true, allowSurface: false)!;
        }
        finally
        {
            PopPreviewCancellation(shouldCancel, previousCallback, previousHandle, ticketHandle);
        }
    }

    private static PreviewFrame WithClippingMask(PreviewFrame preview, bool clipping, Func<bool>? shouldCancel)
    {
        if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
        if (!clipping || preview.Result.Histogram.Length != 768) return preview;
        var masked = preview.Result with { Clipping = CreateClippingMask(preview.Result.Image) };
        return new(ReferenceEquals(preview.Neutral, preview.Result) ? masked : preview.Neutral, masked, preview.InputProfileDegraded);
    }

    internal static BitmapSource CreateClippingMask(BitmapSource image)
    {
        var (pixels, width, height, stride) = ExtractBGRA8Preview(image);
        var pin = GCHandle.Alloc(pixels, GCHandleType.Pinned);
        Native.Buffer mask = default;
        try
        {
            var buffer = new Native.Buffer
            {
                Data = pin.AddrOfPinnedObject(), Size = (nuint)pixels.Length, Width = (uint)width, Height = (uint)height,
                Stride = (uint)stride, PixelFormat = Native.PixelFormatBgra8
            };
            Native.CheckWithoutSession(AnalyzeStatistics(ref buffer, true, new uint[768], out _, out _, out mask));
            return Bitmap(mask, opaque: false);
        }
        finally
        {
            Native.sony2fuji_release_buffer(ref mask);
            pin.Free();
        }
    }

    internal static (byte[] Bgra8, int Width, int Height, int Stride) ExtractBGRA8Preview(BitmapSource image)
    {
        var bgra = image.Format == PixelFormats.Bgra32 || image.Format == PixelFormats.Pbgra32
            ? image
            : new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var width = bgra.PixelWidth;
        var height = bgra.PixelHeight;
        var stride = checked(width * 4);
        var pixels = new byte[checked(stride * height)];
        bgra.CopyPixels(pixels, stride, 0);
        return (pixels, width, height, stride);
    }

    internal static unsafe BitmapSource? RenderSharpenMaskPreview(
        byte[] bgra8, int width, int height, int stride, double radius, double masking)
    {
        if (width <= 0 || height <= 0 || stride < width * 4 || bgra8.Length < checked(stride * height))
            return null;
        Native.Buffer outMask = default;
        try
        {
            fixed (byte* ptr = bgra8)
            {
                var src = new Native.Buffer
                {
                    Data = (IntPtr)ptr,
                    Size = (nuint)bgra8.Length,
                    Width = (uint)width,
                    Height = (uint)height,
                    Stride = (uint)stride,
                    PixelFormat = Native.PixelFormatBgra8
                };
                Native.CheckWithoutSession(Native.sony2fuji_render_sharpen_mask_preview(
                    ref src, (float)radius, (float)masking, out outMask));
            }
            if (outMask.Data == IntPtr.Zero || outMask.Width == 0 || outMask.Height == 0)
                return null;
            return Bitmap(outMask);
        }
        finally
        {
            Native.sony2fuji_release_buffer(ref outMask);
        }
    }

    internal void TrackDisplayResource(DxgiDisplayResource? resource) =>
        DisplayCoordinator.Track(resource);

    private void TrackPreviewFrameForDisplayLifecycle((PreviewKey Key, int Edge) cacheKey, PreviewFrame frame) =>
        DisplayCoordinator.Set(cacheKey, frame);

    private void TouchMirrorCacheEntry((PreviewKey Key, int Edge) cacheKey) =>
        DisplayCoordinator.Touch(cacheKey);

    private void SetMirrorCacheAndSync((PreviewKey Key, int Edge) cacheKey, PreviewFrame frame) =>
        DisplayCoordinator.Set(cacheKey, frame);

    private void EvictGpuDisplayCaches(bool clearAll)
    {
        DisplayCoordinator.EvictGpuCaches(clearAll);
        if (clearAll) surfacePool.Clear();
    }

    private void ReplaceInteractiveDisplayResource(DxgiDisplayResource? next) =>
        DisplayCoordinator.ReplaceInteractive(next);

    internal void ReleaseDisplayResourceIfUnreferenced(IDisposable? candidate) =>
        DisplayCoordinator.ReleaseIfUnreferenced(candidate);

    private void ForceDisposeAllDisplayResources() =>
        DisplayCoordinator.ForceDisposeAll();

    internal sealed class PreviewDisplayCoordinator<TKey> : IDisposable where TKey : notnull
    {
        private readonly PreviewRevisionCache<TKey, PreviewFrame> cache;
        private readonly int maxEntries;
        private readonly long maxBytes;
        private readonly Func<DxgiDisplayResource?>? getOriginal;
        private readonly object gate = new();
        private readonly List<TKey> lruOrder = new();
        private readonly Dictionary<TKey, PreviewFrame> mirror = new();
        private readonly HashSet<DxgiDisplayResource> owned = new();
        private DxgiDisplayResource? interactiveResource;

        public PreviewDisplayCoordinator(
            PreviewRevisionCache<TKey, PreviewFrame> cache,
            int maxEntries = MaxCachedPreviewEntries,
            long maxBytes = MaxCachedPreviewBytes,
            Func<DxgiDisplayResource?>? getOriginal = null)
        {
            this.cache = cache;
            this.maxEntries = Math.Max(1, maxEntries);
            this.maxBytes = Math.Max(1, maxBytes);
            this.getOriginal = getOriginal;
        }

        public void Track(DxgiDisplayResource? resource)
        {
            if (resource == null) return;
            lock (gate) owned.Add(resource);
        }

        public void Touch(TKey cacheKey)
        {
            lock (gate)
            {
                if (!mirror.ContainsKey(cacheKey)) return;
                lruOrder.Remove(cacheKey);
                lruOrder.Add(cacheKey);
            }
        }

        public void Set(TKey cacheKey, PreviewFrame frame)
        {
            cache.Set(cacheKey, frame);
            List<DxgiDisplayResource> evicted = new();
            lock (gate)
            {
                if (frame.Result.DisplayResource is DxgiDisplayResource r1) owned.Add(r1);
                if (frame.Neutral.DisplayResource is DxgiDisplayResource r2) owned.Add(r2);

                if (mirror.TryGetValue(cacheKey, out var previousFrame))
                {
                    CollectResources(previousFrame, evicted);
                    lruOrder.Remove(cacheKey);
                }
                mirror[cacheKey] = frame;
                lruOrder.Add(cacheKey);

                long total = 0;
                foreach (var item in mirror.Values) total += FrameBytes(item);
                while (lruOrder.Count > 0 && (lruOrder.Count > maxEntries || total > maxBytes))
                {
                    var oldest = lruOrder[0];
                    lruOrder.RemoveAt(0);
                    if (mirror.Remove(oldest, out var removed))
                    {
                        total -= FrameBytes(removed);
                        CollectResources(removed, evicted);
                    }
                }
            }
            foreach (var resource in evicted) ReleaseIfUnreferenced(resource);
        }

        public void EvictGpuCaches(bool clearAll)
        {
            List<DxgiDisplayResource> toCheck = new();
            bool hasGpuEntry = false;
            lock (gate)
            {
                foreach (var frame in mirror.Values)
                {
                    if (frame.Result.DisplayResource is DxgiDisplayResource || frame.Neutral.DisplayResource is DxgiDisplayResource)
                    {
                        hasGpuEntry = true;
                        break;
                    }
                }
                if (clearAll && hasGpuEntry)
                {
                    foreach (var frame in mirror.Values) CollectResources(frame, toCheck);
                    mirror.Clear();
                    lruOrder.Clear();
                }
                if (interactiveResource != null)
                {
                    toCheck.Add(interactiveResource);
                    interactiveResource = null;
                }
            }
            if (clearAll && hasGpuEntry) cache.Clear();
            foreach (var resource in toCheck) ReleaseIfUnreferenced(resource);
        }

        public void ReplaceInteractive(DxgiDisplayResource? next)
        {
            DxgiDisplayResource? prev;
            lock (gate)
            {
                if (next != null) owned.Add(next);
                prev = interactiveResource;
                interactiveResource = next;
            }
            if (prev != null && !ReferenceEquals(prev, next))
                ReleaseIfUnreferenced(prev);
        }

        public void ReleaseIfUnreferenced(IDisposable? candidate)
        {
            if (candidate is not DxgiDisplayResource resource) return;
            bool stillReferenced = false;
            var originalResource = getOriginal?.Invoke();
            lock (gate)
            {
                if (ReferenceEquals(originalResource, resource) ||
                    ReferenceEquals(interactiveResource, resource))
                {
                    stillReferenced = true;
                }
                else
                {
                    foreach (var frame in mirror.Values)
                    {
                        if (ReferenceEquals(frame.Result.DisplayResource, resource) ||
                            ReferenceEquals(frame.Neutral.DisplayResource, resource))
                        {
                            stillReferenced = true;
                            break;
                        }
                    }
                }
                if (!stillReferenced) owned.Remove(resource);
            }
            if (!stillReferenced) resource.ReleaseEngine();
        }

        public void ForceDisposeAll()
        {
            List<DxgiDisplayResource> all;
            lock (gate)
            {
                all = new List<DxgiDisplayResource>(owned);
                owned.Clear();
                mirror.Clear();
                lruOrder.Clear();
                interactiveResource = null;
            }
            cache.Clear();
            foreach (var resource in all) resource.ForceDispose();
        }

        public void Dispose() => ForceDisposeAll();

        private static void CollectResources(PreviewFrame frame, List<DxgiDisplayResource> target)
        {
            var r1 = frame.Result.DisplayResource as DxgiDisplayResource;
            if (r1 != null) target.Add(r1);
            if (frame.Neutral.DisplayResource is DxgiDisplayResource r2 && !ReferenceEquals(r2, r1))
                target.Add(r2);
        }
    }
}
