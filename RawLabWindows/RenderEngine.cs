using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;
internal sealed record RenderedImage(
    BitmapSource? Image,
    BitmapSource? Clipping,
    uint[] Histogram,
    double Shadows,
    double Highlights,
    float Baseline,
    (double Temperature,double Tint)? WhiteBalance,
    int Backend,
    LensInfo? Lens = null,
    int NativeWidth = 0,
    int NativeHeight = 0,
    HDRRenderedPair? HDR = null,
    Native.GpuFallbackReason FallbackReason = Native.GpuFallbackReason.None,
    string? GpuError = null,
    bool SupportsRawDetail = false)
{
    private Func<BitmapSource>? lazyImageFactory;
    private BitmapSource? materializedImage = Image;
    private ImageSource? explicitDisplayImage;
    private IDisposable? displayResource;
    private DxgiDisplayResource? displaySurfaceResource;

    public BitmapSource Image
    {
        get
        {
            var current = Volatile.Read(ref materializedImage);
            if (current != null) return current;
            var factory = lazyImageFactory ?? throw new InvalidOperationException("RenderedImage has no image backing.");
            var created = factory();
            Interlocked.CompareExchange(ref materializedImage, created, null);
            return Volatile.Read(ref materializedImage)!;
        }
        init => materializedImage = value;
    }

    public ImageSource DisplayImage
    {
        get => explicitDisplayImage ?? displaySurfaceResource?.GetDisplayImage() ?? Image;
        init => explicitDisplayImage = value;
    }

    public int PixelWidth { get; init; } = Image?.PixelWidth ?? 0;
    public int PixelHeight { get; init; } = Image?.PixelHeight ?? 0;

    public IDisposable? DisplayResource
    {
        get => displayResource;
        init
        {
            displayResource = value;
            displaySurfaceResource = value as DxgiDisplayResource;
        }
    }

    internal static RenderedImage FromDisplaySurface(
        DxgiDisplayResource displayResource,
        BitmapSource? clipping,
        uint[] histogram,
        double shadows,
        double highlights,
        float baseline,
        (double Temperature, double Tint)? whiteBalance,
        int backend,
        LensInfo? lens = null,
        int nativeWidth = 0,
        int nativeHeight = 0,
        HDRRenderedPair? hdr = null,
        Native.GpuFallbackReason fallbackReason = Native.GpuFallbackReason.None,
        string? gpuError = null,
        bool supportsRawDetail = false)
    {
        return new RenderedImage(
            null,
            clipping,
            histogram,
            shadows,
            highlights,
            baseline,
            whiteBalance,
            backend,
            lens,
            nativeWidth,
            nativeHeight,
            hdr,
            fallbackReason,
            gpuError,
            supportsRawDetail)
        {
            lazyImageFactory = () => displayResource.FallbackImage,
            PixelWidth = displayResource.PixelWidth,
            PixelHeight = displayResource.PixelHeight,
            DisplayResource = displayResource
        };
    }
}
internal sealed record PreviewFrame(RenderedImage Neutral,RenderedImage Result,bool InputProfileDegraded=false);
internal sealed record EmbeddedPreview(BitmapSource? Image,int Width,int Height);
internal sealed partial class RenderEngine : IDisposable
{
    private const long MaxCachedPreviewBytes = 256L * 1024 * 1024;
    private const int MaxCachedPreviewEntries = 16;

    internal delegate int StatisticsAnalyzer(ref Native.Buffer buffer,bool clipping,uint[] bins,out uint shadows,out uint highlights,out Native.Buffer mask);
    private readonly object sessionHandleLock = new();
    private bool disposed;
    private Native.Session session = new();
    private readonly ParamsBinaryTlv.SessionCommitTracker commitTracker = new();
    private int gpuMode;
    private GCHandle cancellationHandle;
    private Native.CancellationCallback? cancellationCallback;
    private readonly StatisticsAnalyzer statisticsAnalyzer;
    private sealed record Stamp(string Path,long Length,long Time,long Created=0);
    // EditState 是 SDR 渲染实际交给 sony2fuji_session_render 的规范编辑状态 JSON，新增编辑字段无需在此逐项登记；
    // HDR 编辑走 HDRNative.Render、不消费该 JSON（为 null），由 HDR、SourceFingerprint 与 EffectiveRawDetail 参与键。
    private sealed record PreviewKey(string? EditState,HDRSettings? HDR,int? ProRAWDecodeVersion,int Mode,OriginalIdentity Raw,OriginalIdentity? Lut,string? SourceFingerprint,bool EffectiveRawDetail = true);
    private sealed record GeometrySizeKey(OriginalIdentity Raw,ProcessingIdentity Processing,GeometrySettings Geometry,LensSettings Lens,X3fMode X3fMode,int? ProRAWDecodeVersion,int Edge);
    private readonly string lensDatabase;
    private readonly AppPaths appPaths;
    private Stamp? lensStamp;
    private LensCandidate[] lensCandidates = [];
    private string? lastSourceFingerprint;
    private (OriginalIdentity Raw,OriginalIdentity? Lut)? sourceStamp;
    private ((NeutralReferenceKey Reference, int GpuMode, int? ProRAWDecodeVersion) Key, RenderedImage Frame)? original;
    private readonly PreviewRevisionCache<(PreviewKey Key, int Edge), PreviewFrame> previewCache =
        new(MaxCachedPreviewBytes, FrameBytes, maximumEntries: MaxCachedPreviewEntries);
    private PreviewDisplayCoordinator<(PreviewKey Key, int Edge)>? displayCoordinatorField;
    private PreviewDisplayCoordinator<(PreviewKey Key, int Edge)> DisplayCoordinator =>
        displayCoordinatorField ??= new(previewCache, MaxCachedPreviewEntries, MaxCachedPreviewBytes, () => original?.Frame.DisplayResource as DxgiDisplayResource);
    private int lastPreviewEdge;
    private (GeometrySizeKey Key, int Width, int Height)? lastGeometryRenderSize;
    internal int CurrentGpuMode => gpuMode;
    internal Native.Session Session => session;
    internal Native.CancellationCallback? CancellationCallback { get => cancellationCallback; set => cancellationCallback = value; }
    internal bool HasOriginal => original != null;
    // The optional result cache is separate from the active comparison image.
    internal long CachedPreviewBytes => previewCache.TotalBytes;
    private static long ImageBytes(RenderedImage value)=>(long)value.PixelWidth*value.PixelHeight*4*(value.Clipping==null ? 1 : 2) +
        (value.HDR is { } pair ? (long)pair.HDR.RGB.Length * sizeof(float) + (long)pair.SDR.RGB.Length * sizeof(float) : 0);
    private static long FrameBytes(PreviewFrame frame)=>ImageBytes(frame.Result)+
        (ReferenceEquals(frame.Neutral,frame.Result) ? 0 : ImageBytes(frame.Neutral));
    public int LastBackend => Native.sony2fuji_session_get_last_backend(session);
    internal Native.GpuFallbackReason LastFallbackReason => (Native.GpuFallbackReason)Native.sony2fuji_session_get_gpu_fallback_reason(session);
    internal string? LastGpuError => Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_gpu_error(session));
    public RenderEngine(int gpuMode=1, string? lensDatabase=null,StatisticsAnalyzer? statisticsAnalyzer=null,string? aiModelDirectory=null,string? aiCacheDirectory=null,int? aiBackend=null,
        string aiDeviceID="",AIDiagnosticStore? aiDiagnostics=null,AppPaths? appPaths=null)
    {
        this.appPaths=appPaths ?? AppPaths.Default;
        this.statisticsAnalyzer=statisticsAnalyzer ?? AnalyzeStatistics;
        this.lensDatabase = lensDatabase ?? Path.Combine(AppContext.BaseDirectory,"Lensfun");
        this.aiModelDirectory=aiModelDirectory ?? ResolveAIModelDirectory(this.appPaths);
        this.aiCacheDirectory=aiCacheDirectory ?? this.appPaths.DualDnCacheDirectory;
        aiBackendOverride=aiBackend;
        this.aiDeviceID=aiDeviceID;aiDiagnosticStore=aiDiagnostics ?? (appPaths != null ? new(this.appPaths.AiDiagnosticsDirectory) : AIDiagnosticStore.Default);
        try { InitializeSession(); SetGpuMode(gpuMode); }
        catch { session.Dispose(); throw; }
    }
    private void InitializeSession() => Native.Check(Native.sony2fuji_session_set_lens_database(session,lensDatabase), session);
    public void SetGpuMode(int mode) { var config=new Native.GpuConfig{Version=1,StructSize=12,Mode=mode};Native.Check(Native.sony2fuji_session_set_gpu_config(session,ref config), session);gpuMode=mode; }
    private void RecreateSession()
    {
        lock (sessionHandleLock)
        {
            if (disposed) throw new ObjectDisposedException(nameof(RenderEngine));
            commitTracker.Invalidate();
            session.Dispose();
            session = new();
            try
            {
                InitializeSession();
                SetGpuMode(gpuMode);
                if (cancellationCallback != null && cancellationHandle.IsAllocated)
                    Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, cancellationCallback,
                        GCHandle.ToIntPtr(cancellationHandle)), session);
            }
            catch
            {
                session.Dispose();
                throw;
            }
        }
    }

    internal FocusPointProjection? ProjectFocusPoint(FocusPointInfo info, string? inputPath, GeometrySettings geometry)
    {
        lock (sessionHandleLock)
        {
            if (disposed || session.IsInvalid || session.IsClosed)
                return InspectionNative.ProjectFocusPoint(info, geometry);
            var addedRef = false;
            try
            {
                session.DangerousAddRef(ref addedRef);
                return InspectionNative.ProjectFocusPoint(session.DangerousGetHandle(), inputPath, info, geometry);
            }
            catch (ObjectDisposedException)
            {
                return InspectionNative.ProjectFocusPoint(info, geometry);
            }
            finally
            {
                if (addedRef) session.DangerousRelease();
            }
        }
    }
    internal void SetCancellation(CancellationToken token)
    {
        ClearCancellation();
        if (!token.CanBeCanceled) return;
        var state = new CancellationState(token);
        cancellationHandle = GCHandle.Alloc(state);
        cancellationCallback = static context => ((CancellationState)GCHandle.FromIntPtr(context).Target!).Token.IsCancellationRequested ? 1 : 0;
        Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, cancellationCallback,
            GCHandle.ToIntPtr(cancellationHandle)), session);
    }
    private void ClearCancellation()
    {
        if (!session.IsInvalid && !session.IsClosed)
            Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, null, IntPtr.Zero), session);
        cancellationCallback = null;
        if (cancellationHandle.IsAllocated) cancellationHandle.Free();
    }
    private sealed record CancellationState(CancellationToken Token);
    public void Dispose()
    {
        ClearCancellation();
        ForceDisposeAllDisplayResources();
        previewCache.Clear();
        original = null;
        lastGeometryRenderSize = null;
        Native.sony2fuji_release_buffer(ref displayInput);
        inputStamp = null;
        lock (sessionHandleLock)
        {
            if (disposed) return;
            disposed = true;
            session.Dispose();
        }
    }
    public double AutoExposure(string path, Adjustments settings)
    {
        BeginAIOperation("auto_exposure",path);
        try{return AutoExposureCore(path,settings);}
        catch(Exception error) when(settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        {CaptureAIFailure(error);throw;}
    }

    internal Native.ProcessingMigrationResult MigrateProcessing(string path, Adjustments settings, string? lut,
        CancellationToken cancellationToken)
    {
        if (settings.IsHDREditing || settings.HDR != null || settings.ActiveAIDenoise || settings.MasterRecipeID != null ||
            settings.Processing.Version is not (1 or 2))
            throw new InvalidOperationException(Loc.Text("此照片的调整保留原处理版本。"));
        cancellationToken.ThrowIfCancellationRequested();
        var (options, editStateJson) = PrepareExecution(path, settings, lut, 0, false, null, null, false);
        try
        {
            SetCancellation(cancellationToken);
            var result = new Native.ProcessingMigrationResult {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.ProcessingMigrationResult>()
            };
            var status = Native.sony2fuji_session_migrate_processing_json(session, ref options, editStateJson, ref result);
            commitTracker.Invalidate();
            if (status == 7) throw new OperationCanceledException(cancellationToken);
            Native.Check(status, session);
            return result;
        }
        finally { ClearCancellation(); }
    }

    internal static void ValidateHDRRender(Adjustments settings, bool? sourceIsProRAW = null) =>
        settings.RequireActiveHDRDecodeVersion(sourceIsProRAW);

    private double AutoExposureCore(string path, Adjustments settings)
    {
        if (settings.HDR is { Mode: HDRMode.Hdr } hdr)
        {
            ValidateHDRRender(settings);
            if (gpuMode == 2)
                throw new HDRSourceException(HDRNative.StatusUnsupported, HDRNative.ReasonUnsupportedGpu, 6);
            HDRSourceInfo? sourceInfo;
            var probe = PhotoInput.IsRaw(path) ? PhotoInput.ProbeCameraRaw(path, out sourceInfo, settings.Processing.Version)
                : PhotoInput.ProbeHDR(path, out sourceInfo);
            if (probe != HDRProbeState.Supported || sourceInfo == null)
                throw new HDRModeException(HDRModeFailure.UnsupportedSource);
            ValidateHDRRender(settings, sourceInfo.IsProRAW);
            using var source = AcquireHDRSource(path,sourceInfo,false,1280,settings);
            return HDRNative.EstimateAutoExposure(source.Owner, hdr);
        }
        if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var info) == HDRProbeState.Supported)
            return AutoExposureHDRSource(path, settings, info!);
        var (options, editStateJson) = PrepareExecution(path, settings, null, 0, false, null, null, false, includeDenoise: false);
        aiNativeOperationStarted = true;
        var status = Native.sony2fuji_session_estimate_auto_exposure_json(session, ref options, editStateJson, out var ev);
        commitTracker.Invalidate();
        if (settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);
        return ev;
    }

    private double AutoExposureHDRSource(string path, Adjustments settings, HDRSourceInfo info)
    {
        using var source = HDRSourceCache.Acquire(path, info, false, 256, session,
            temporaryRoot: appPaths.HdrCacheDirectory, cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
            commitTracker: commitTracker);
        var pair = HDRDisplay.CopySDROnly(source.Owner.Pair);
        using var input = new HDRSdrInput(pair.SDR);
        var (options, editStateJson) = PrepareExecution(path, settings, null, 256, false, null, null, true, input.Buffer);
        var status = Native.sony2fuji_session_estimate_auto_exposure_json(session, ref options, editStateJson, out var ev);
        commitTracker.Invalidate();
        if (settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);
        return ev;
    }
    public PreviewFrame RenderPreview(string path,Adjustments settings,string? lut,int edge,bool interactive,bool compare,bool clipping,Action? renderStarted=null,Func<bool>? shouldCancel=null)
    {
        if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
        ValidateHDRRender(settings);
        settings=PrepareInputSettings(path,settings);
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
        try
        {
            if (shouldCancel != null)
                Native.Check(Native.sony2fuji_session_set_cancellation_callback(session, cancellationCallback,
                    GCHandle.ToIntPtr(ticketHandle)), session);
            var rawStamp=OriginalIdentity.Read(path);var lutStamp=lut==null ? null : OriginalIdentity.Read(lut);
            var photoSwitched = sourceStamp is {} previousForSwitch && previousForSwitch.Raw.Path != rawStamp.Path;
            var fileReplaced = sourceStamp is {} previous &&
                ((previous.Raw.Path==rawStamp.Path && previous.Raw!=rawStamp) ||
                 (previous.Lut?.Path==lutStamp?.Path && previous.Lut!=lutStamp));
            // Replaced files must invalidate the native decoded data as well as WPF frames.
            if(fileReplaced)
            {
                if(sourceStamp!.Value.Raw!=rawStamp){Native.sony2fuji_release_buffer(ref displayInput);inputStamp=null;}
                RecreateSession();lensStamp=null;
                lastGeometryRenderSize = null;
            }
            sourceStamp=(rawStamp,lutStamp);
            string? sourceFingerprint = null;
            if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var gainMapInfo) == HDRProbeState.Supported)
                sourceFingerprint = gainMapInfo!.CacheIdentity;
            else if (settings.IsHDREditing && PhotoInput.IsRaw(path) &&
                PhotoInput.ProbeCameraRaw(path, out var cameraInfo, settings.Processing.Version) == HDRProbeState.Supported)
                sourceFingerprint = cameraInfo!.CacheIdentity;
            var preparedRecipe = settings.IsHDREditing ? (PreparedRecipeSettings?)null : PrepareRecipe(path, settings);
            var isRaster = PhotoInput.IsRaster(path);
            var effectiveRawDetail = !isRaster && settings.Processing.Version == 4 ? settings.RawDetail : true;
            var (previewInputProfilePath, previewIncludeInputProfile) = ResolveInputProfile(path, preparedRecipe?.Settings ?? settings, isExport: false, outputPath: null, out var inputProfileDegraded);
            var effectiveInputProfile = !isRaster && !PhotoInput.IsX3f(path) && !settings.IsHDREditing && settings.Processing.Version == 4 && !inputProfileDegraded
                ? settings.InputProfile
                : null;
            // 与 PrepareExecution 为预览生成的编码一致：同一已解析配方设置、栅格判定和 LUT 路径。
            var editState = preparedRecipe is { } resolved
                ? CanonicalEditRecipe.EncodeState(resolved.Settings, isRaster, lutPath: lut, inputProfilePath: previewInputProfilePath, includeInputProfile: previewIncludeInputProfile)
                : null;
            var key=new PreviewKey(editState,settings.HDR,settings.ProRAWDecodeVersion,gpuMode,rawStamp,lutStamp,sourceFingerprint,effectiveRawDetail);
            var fingerprintChanged = lastSourceFingerprint != sourceFingerprint;
            lastSourceFingerprint = sourceFingerprint;
            // HDR previews have a 2000px ceiling, including the viewport's native-size request.
            var cacheEdge=settings.IsHDREditing && sourceFingerprint!=null ? HDRPreviewEdge(edge) : edge;
            var cacheKey = (key, cacheEdge);
            var resized = lastPreviewEdge > 0 && lastPreviewEdge != cacheEdge;
            lastPreviewEdge = cacheEdge;
            if (fileReplaced || photoSwitched || resized)
            {
                EvictGpuDisplayCaches(clearAll: fileReplaced || photoSwitched || resized);
            }
            var referenceKey=(new NeutralReferenceKey(rawStamp,isRaster,settings.Processing,
                settings.Geometry,settings.Lens,cacheEdge,settings.IsHDREditing,settings.X3fMode,NeutralReference.HDRCameraSettings(settings.IsHDREditing ? settings.HDR : null),effectiveRawDetail,effectiveInputProfile),gpuMode,settings.ProRAWDecodeVersion);
            if(original?.Key!=referenceKey || fingerprintChanged)
            {
                var oldOriginal = original;
                original=null;
                ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
            }
            // AI 模型或磁盘结果可在 WPF 帧之外变化，必须经过 native 的完整性与身份检查。
            PreviewFrame? cached = null;
            if(!settings.ActiveAIDenoise && !inputProfileDegraded)
            {
                previewCache.TryGet(cacheKey, out cached);
                if (cached != null) TouchMirrorCacheEntry(cacheKey);
            }
            if(cached!=null && !compare)
            {
                if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
                return WithMask(ReferenceEquals(cached.Neutral,cached.Result) ? cached : new(cached.Result,cached.Result));
            }
            if(cached!=null && !ReferenceEquals(cached.Neutral,cached.Result))
            {
                if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
                var oldOriginal = original;
                original=(referenceKey,cached.Neutral);
                ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
                return WithMask(cached);
            }
            var neutral=compare ? original?.Frame : null;
            if(cached==null || (compare && neutral==null))renderStarted?.Invoke();
            if(compare && neutral==null)
            {
                if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
                neutral=Render(path,NeutralReference.Settings(path,settings),null,edge,clipping:false,viewportPreview:true)!;
                if(neutral.Histogram.Length==768)
                {
                    var oldOriginal = original;
                    original=(referenceKey,neutral);
                    ReleaseDisplayResourceIfUnreferenced(oldOriginal?.Frame.DisplayResource);
                }
            }
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            var result=cached?.Result ?? Render(path,settings,lut,edge,interactive,clipping:false,viewportPreview:true)!;
            var frame=new PreviewFrame(neutral ?? result,result,inputProfileDegraded);
            if(!interactive && !inputProfileDegraded && !settings.ActiveAIDenoise && result.Histogram.Length==768 && (!compare || neutral?.Histogram.Length==768))
            {
                SetMirrorCacheAndSync(cacheKey, frame);
            }
            else if (interactive)
            {
                ReplaceInteractiveDisplayResource(result.DisplayResource as DxgiDisplayResource);
            }
            return WithMask(frame);
        }
        finally
        {
            if (shouldCancel != null)
            {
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
        }

        PreviewFrame WithMask(PreviewFrame preview)
        {
            if (shouldCancel?.Invoke() == true) throw new OperationCanceledException();
            if (!clipping || preview.Result.Histogram.Length != 768) return preview;
            var masked = preview.Result with { Clipping = CreateClippingMask(preview.Result.Image) };
            return new(ReferenceEquals(preview.Neutral, preview.Result) ? masked : preview.Neutral, masked, preview.InputProfileDegraded);
        }
    }

    internal static BitmapSource CreateClippingMask(BitmapSource image)
    {
        // 高光/黑位分类与 HDR 路径、完整渲染共用核心 sony2fuji_analyze_image 的遮罩，不在 C# 重算。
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
                    PixelFormat = 3 // SONY2FUJI_PIXEL_BGRA8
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
    public RenderedImage? Render(string path, Adjustments settings, string? lut, int edge, bool interactive = false, string? output = null, bool statistics = true, bool clipping = true, int? longEdge = null, bool viewportPreview = false, ExportFormat? formatOverride = null, OutputSharpening outputSharpening = OutputSharpening.Off, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        BeginAIOperation(output==null ? "preview" : "export",path);
        try{return RenderCore(path,settings,lut,edge,interactive,output,statistics,clipping,longEdge,viewportPreview,formatOverride,outputSharpening,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality);}
        catch(Exception error) when(settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        {CaptureAIFailure(error);throw;}
    }
    private RenderedImage? RenderCore(string path,Adjustments settings,string? lut,int edge,bool interactive,string? output,bool statistics,bool clipping,int? longEdge,bool viewportPreview,ExportFormat? formatOverride,OutputSharpening outputSharpening,TiffCompression tiffCompression,ExportColorSpace exportColorSpace,bool includeLocation,bool includeSerialNumbers,int jpegQuality)
    {
        var requestedFormat = output == null ? (ExportFormat?)null : formatOverride ?? ExportFormatExtensions.FromPath(output);
        if (output != null && settings.IsHDREditing && requestedFormat == ExportFormat.Tiff)
            throw new InvalidOperationException(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"));
        if (output != null && formatOverride == ExportFormat.HdrJpeg &&
            (settings.HDR is not { Mode: HDRMode.Hdr } ||
             !(PhotoInput.IsHDRContainer(path) || PhotoInput.IsRaw(path))))
            throw new InvalidOperationException(Loc.Text("HDR JPEG 需要启用 HDR 编辑。"));
        ValidateHDRRender(settings);
        if (settings.IsHDREditing && settings.ProRAWDecodeVersion == HDRNative.ProRAWDecodeVersion)
        {
            var proRAW = false;
            if (PhotoInput.IsRaw(path) && PhotoInput.ProbeCameraRaw(path, out var proRAWInfo) == HDRProbeState.Supported)
                proRAW = proRAWInfo?.IsProRAW == true;
            if (!proRAW) throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        }
        if (PhotoInput.IsHDRContainer(path))
        {
            var probe = PhotoInput.ProbeHDR(path, out var info);
            if (probe == HDRProbeState.Supported) return RenderHDR(path, settings, lut, edge, output, longEdge, formatOverride,info!,statistics,clipping,outputSharpening,interactive,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality);
            if (settings.IsHDREditing) throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        }
        else if (settings.IsHDREditing && PhotoInput.IsRaw(path))
        {
            var probe = PhotoInput.ProbeCameraRaw(path, out var info, settings.Processing.Version);
            if (probe == HDRProbeState.Supported) return RenderHDR(path, settings, lut, edge, output, longEdge, formatOverride, info!, statistics, clipping,outputSharpening,interactive,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality);
            throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        }
        var format=output==null ? (ExportFormat?)null : formatOverride ?? ExportFormatExtensions.FromPath(output);
        var effectiveSharpening = output == null || format == ExportFormat.RenderedDng ? OutputSharpening.Off : outputSharpening;
        var effectiveCompression = output != null && format == ExportFormat.Tiff ? tiffCompression : TiffCompression.Deflate;
        var effectiveColorSpace = output != null && format is { } outFmt && outFmt.SupportsExportColorSpace()
            ? exportColorSpace
            : ExportColorSpace.Srgb;
        var effectiveJpegQuality = output != null && format is { } fmtQ && fmtQ.SupportsJpegQuality()
            ? ExportJpegQuality.Clamp(jpegQuality)
            : ExportJpegQuality.Default;
        var effectiveIncludeLocation = output != null && format != ExportFormat.RenderedDng && includeLocation;
        var effectiveIncludeSerials = output != null && format != ExportFormat.RenderedDng && includeSerialNumbers;
        var (options, _) = PrepareAndCommitSdr(path, settings, lut, edge, interactive, output, longEdge, viewportPreview,
            outputSharpening: effectiveSharpening, outputFormat: format, tiffCompression: effectiveCompression, exportColorSpace: effectiveColorSpace,
            includeLocation: effectiveIncludeLocation, includeSerialNumbers: effectiveIncludeSerials, jpegQuality: effectiveJpegQuality);
        if (output == null)
        {
            var rawStamp = OriginalIdentity.Read(path);
            var geomKey = new GeometrySizeKey(rawStamp, settings.Processing, settings.Geometry, settings.Lens, settings.X3fMode, settings.ProRAWDecodeVersion, edge);
            if (TryRenderSdrSurface(path, settings, geomKey, edge, ref options, statistics, clipping, out var surfaceRendered))
            {
                return surfaceRendered;
            }
        }
        Native.Buffer buffer = default, mask = default;
        try
        {
            aiNativeOperationStarted=true;
            var status = Native.sony2fuji_session_render_committed(session, ref options, out buffer, IntPtr.Zero);
            if (output != null && (status == 6 || (status == 3 && format != ExportFormat.RenderedDng)))
                throw new OutputWriteException(Loc.Text("无法写入成片，请检查输出位置和剩余空间。"));
            if(settings.AIDenoiseEnabled)CheckAI(status);else Native.Check(status,session);
            if (output != null) {
                if (format != ExportFormat.RenderedDng && format != ExportFormat.Tiff)
                {
                    try { ExportMetadata.Preserve(path, output, effectiveColorSpace, effectiveIncludeLocation, effectiveIncludeSerials); }
                    catch (IOException error) { throw new OutputWriteException(Loc.Text("无法完成成片元数据写入：") + error.Message, error); }
                }
                return null;
            }
            Native.Check(Native.sony2fuji_session_get_geometry_size(session,out var nativeWidth,out var nativeHeight), session);
            var geomRawStamp = OriginalIdentity.Read(path);
            var geomKey = new GeometrySizeKey(geomRawStamp, settings.Processing, settings.Geometry, settings.Lens, settings.X3fMode, settings.ProRAWDecodeVersion, edge);
            lastGeometryRenderSize = (geomKey, checked((int)buffer.Width), checked((int)buffer.Height));
            var bins = statistics || clipping ? new uint[768] : Array.Empty<uint>();
            uint shadows=0,highlights=0;
            var statisticsAvailable=false;
            if(statistics || clipping)
            {
                // 显示像素已在 CPU；统计失败只清空统计，不丢弃成功的照片或改变照片 GPU 模式。
                var analysis=statisticsAnalyzer(ref buffer,clipping,bins,out shadows,out highlights,out mask);
                statisticsAvailable=analysis==0 && Enumerable.Range(0,3).All(c=>bins.Skip(c*256).Take(256).Sum(v=>(long)v)==(long)buffer.Width*buffer.Height);
                if(!statisticsAvailable){bins=Array.Empty<uint>();shadows=highlights=0;}
            }
            float baseline=0,temperature=0,tint=0;
            var raster=LibraryEntry.IsRaster(path);
            if(!raster)Native.Check(Native.sony2fuji_session_get_raw_exposure(session,out baseline,out _), session);
            var calibrated = !raster && Native.sony2fuji_session_get_effective_raw_white_balance(session,out temperature,out tint) == 0;
            var supportsRawDetail = !raster && QueryRawSupportsDetail(session);
            var normalX3f = !raster && Native.sony2fuji_is_normal_x3f(path,settings.X3fMode) != 0;
            var count = (double)buffer.Width * buffer.Height;
            var fallbackReason = LastFallbackReason;
            var gpuError = LastGpuError;
            if (gpuMode != 0 && LastBackend != 3 && (fallbackReason != Native.GpuFallbackReason.None || !string.IsNullOrWhiteSpace(gpuError)))
                Trace.WriteLine($"GPU fell back to CPU (mode={gpuMode}, reason={fallbackReason}, detail={gpuError})");
            // Statistics consume RGBA before the private output buffers are swizzled for WPF.
            return new(Bitmap(buffer),!statisticsAvailable || mask.Data==IntPtr.Zero ? null : Bitmap(mask,false),bins,shadows/count,highlights/count,baseline,
                calibrated ? ((double)temperature,(double)tint) : null,LastBackend,raster || normalX3f ? null : ReadLens(path),checked((int)nativeWidth),checked((int)nativeHeight),
                FallbackReason: fallbackReason, GpuError: string.IsNullOrWhiteSpace(gpuError) ? null : gpuError,
                SupportsRawDetail: supportsRawDetail);
        }
        finally { Native.sony2fuji_release_buffer(ref buffer); Native.sony2fuji_release_buffer(ref mask); }
    }

    private static bool QueryRawSupportsDetail(Native.Session session)
    {
        var info = new Native.RawSourceInfoV1
        {
            Version = Native.RawSourceInfoVersion,
            StructSize = (uint)System.Runtime.InteropServices.Marshal.SizeOf<Native.RawSourceInfoV1>(),
        };
        return Native.sony2fuji_session_get_raw_source_info(session, ref info) == 0 &&
               (info.Capabilities & Native.RawCapCaptureSharpening) != 0;
    }

    internal static (int Width, int Height) ComputePreviewTargetSize(uint nativeWidth, uint nativeHeight, int previewEdge)
    {
        if (nativeWidth == 0 || nativeHeight == 0) return (0, 0);
        if (previewEdge <= 0) return (checked((int)nativeWidth), checked((int)nativeHeight));
        uint maxDim = Math.Max(nativeWidth, nativeHeight);
        if (maxDim <= (uint)previewEdge) return (checked((int)nativeWidth), checked((int)nativeHeight));
        uint targetW = (nativeWidth * (uint)previewEdge + maxDim / 2u) / maxDim;
        uint targetH = (nativeHeight * (uint)previewEdge + maxDim / 2u) / maxDim;
        return (Math.Max(1, checked((int)targetW)), Math.Max(1, checked((int)targetH)));
    }

    private bool TryQuerySurfaceCaps(out Native.GpuSurfaceCaps caps)
    {
        caps = new Native.GpuSurfaceCaps
        {
            Version = Native.GpuSurfaceCapsVersion,
            StructSize = (uint)Marshal.SizeOf<Native.GpuSurfaceCaps>()
        };
        if (gpuMode == 0) return false;
        try
        {
            var status = Native.sony2fuji_gpu_query_surface_caps((uint)gpuMode, ref caps);
            return status == Native.StatusOk &&
                (caps.SupportedSurfaceKinds & (1u << (int)Native.GpuSurfaceKind.D3d11SharedHandle)) != 0;
        }
        catch (DllNotFoundException) { return false; }
        catch (EntryPointNotFoundException) { return false; }
        catch (BadImageFormatException) { return false; }
    }

    private bool TryRenderSdrSurface(
        string path,
        Adjustments settings,
        GeometrySizeKey geomKey,
        int edge,
        ref Native.RenderOptions options,
        bool statistics,
        bool clipping,
        out RenderedImage? rendered)
    {
        rendered = null;
        if (!TryQuerySurfaceCaps(out var caps)) return false;

        int targetWidth = 0, targetHeight = 0;
        if (lastGeometryRenderSize is { } cachedSize && cachedSize.Key == geomKey)
        {
            targetWidth = cachedSize.Width;
            targetHeight = cachedSize.Height;
        }
        else if (Native.sony2fuji_session_get_geometry_size(session, out var nw, out var nh) == 0 && nw > 0 && nh > 0)
        {
            (targetWidth, targetHeight) = ComputePreviewTargetSize(nw, nh, edge);
        }

        if (targetWidth <= 0 || targetHeight <= 0) return false;

        var surfaceHandle = DxgiSharedSurfaceHandle.TryCreate(
            targetWidth, targetHeight, Native.PixelFormatBgra8, caps.AdapterLuidLow, caps.AdapterLuidHigh);
        if (surfaceHandle == null) return false;

        Native.ImageStatsResult statsResult = default;
        bool releaseStatsMask = false;
        try
        {
            aiNativeOperationStarted = true;
            var surfaceDesc = surfaceHandle.ToGpuSurfaceDesc();
            int status;
            if (statistics || clipping)
            {
                statsResult = new Native.ImageStatsResult
                {
                    Version = Native.ImageStatsResultVersion,
                    StructSize = (uint)Marshal.SizeOf<Native.ImageStatsResult>(),
                    Flags = Native.StatsHistogramFlag | (clipping ? Native.StatsClippingFlag : 0u),
                    Bins = new uint[768]
                };
                releaseStatsMask = true;
                status = Native.sony2fuji_session_render_surface_committed_with_stats(
                    session, ref options, ref surfaceDesc, ref statsResult, IntPtr.Zero);
            }
            else
            {
                status = Native.sony2fuji_session_render_surface_committed(
                    session, ref options, ref surfaceDesc, IntPtr.Zero, IntPtr.Zero);
            }

            if (status == Native.StatusUnsupported || status == Native.StatusInvalidArgument)
            {
                surfaceHandle.Dispose();
                return false;
            }
            if (settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);

            Native.Check(Native.sony2fuji_session_get_geometry_size(session, out var nativeWidth, out var nativeHeight), session);
            lastGeometryRenderSize = (geomKey, targetWidth, targetHeight);

            var bins = statistics || clipping ? (statsResult.Bins ?? new uint[768]) : Array.Empty<uint>();
            uint shadows = 0, highlights = 0;
            bool statisticsAvailable = false;
            if (statistics || clipping)
            {
                shadows = statsResult.Shadows;
                highlights = statsResult.Highlights;
                long expectedPixels = (long)targetWidth * targetHeight;
                statisticsAvailable = bins.Length == 768 &&
                    Enumerable.Range(0, 3).All(c => bins.Skip(c * 256).Take(256).Sum(v => (long)v) == expectedPixels);
                if (!statisticsAvailable)
                {
                    bins = Array.Empty<uint>();
                    shadows = highlights = 0;
                }
            }

            float baseline = 0, temperature = 0, tint = 0;
            var raster = LibraryEntry.IsRaster(path);
            if (!raster) Native.Check(Native.sony2fuji_session_get_raw_exposure(session, out baseline, out _), session);
            var calibrated = !raster && Native.sony2fuji_session_get_effective_raw_white_balance(session, out temperature, out tint) == 0;
            var supportsRawDetail = !raster && QueryRawSupportsDetail(session);
            var normalX3f = !raster && Native.sony2fuji_is_normal_x3f(path, settings.X3fMode) != 0;
            var count = (double)targetWidth * targetHeight;
            var fallbackReason = LastFallbackReason;
            var gpuError = LastGpuError;
            if (gpuMode != 0 && LastBackend != 3 && (fallbackReason != Native.GpuFallbackReason.None || !string.IsNullOrWhiteSpace(gpuError)))
                Trace.WriteLine($"GPU fell back to CPU (mode={gpuMode}, reason={fallbackReason}, detail={gpuError})");

            BitmapSource? maskBitmap = statisticsAvailable && statsResult.ClippingComputed != 0 && statsResult.ClippingMask.Data != IntPtr.Zero
                ? Bitmap(statsResult.ClippingMask, false)
                : null;

            var displayResource = new DxgiDisplayResource(
                surfaceHandle,
                () => surfaceHandle.CreateReadbackBitmap()
                    ?? throw new InvalidOperationException("Failed to read back DXGI shared surface."));
            TrackDisplayResource(displayResource);

            rendered = RenderedImage.FromDisplaySurface(
                displayResource,
                maskBitmap,
                bins,
                shadows / count,
                highlights / count,
                baseline,
                calibrated ? ((double)temperature, (double)tint) : null,
                LastBackend,
                raster || normalX3f ? null : ReadLens(path),
                checked((int)nativeWidth),
                checked((int)nativeHeight),
                fallbackReason: fallbackReason,
                gpuError: string.IsNullOrWhiteSpace(gpuError) ? null : gpuError,
                supportsRawDetail: supportsRawDetail);
            return true;
        }
        catch
        {
            surfaceHandle.Dispose();
            throw;
        }
        finally
        {
            if (releaseStatsMask)
                Native.sony2fuji_release_buffer(ref statsResult.ClippingMask);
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

    private void EvictGpuDisplayCaches(bool clearAll) =>
        DisplayCoordinator.EvictGpuCaches(clearAll);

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

    private static int HDRPreviewEdge(int edge) => Math.Clamp(edge <= 0 ? 2000 : edge, 1, 2000);
    private RenderedImage? RenderHDR(string path, Adjustments settings, string? lut, int edge, string? output,
        int? longEdge, ExportFormat? formatOverride,HDRSourceInfo info,bool statistics,bool clipping,OutputSharpening outputSharpening = OutputSharpening.Off, bool interactive = false, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        ValidateHDRRender(settings, info.IsProRAW);
        var final = output != null;
        var format = output == null
            ? (ExportFormat?)null
            : formatOverride ?? (settings.IsHDREditing
                ? (Path.GetExtension(output).Equals(".dng", StringComparison.OrdinalIgnoreCase) ? ExportFormat.RenderedDng : ExportFormat.HdrJpeg)
                : ExportFormatExtensions.FromPath(output));
        if (final && settings.IsHDREditing &&
            (format == ExportFormat.Tiff || (formatOverride == null && ExportFormatExtensions.FromPath(output!) == ExportFormat.Tiff)))
            throw new InvalidOperationException(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"));
        var effectiveSharpening = final && format != ExportFormat.RenderedDng ? outputSharpening : OutputSharpening.Off;
        var effectiveJpegQuality = final && format is { } fmtQ && fmtQ.SupportsJpegQuality()
            ? (uint)ExportJpegQuality.Clamp(jpegQuality)
            : (uint)ExportJpegQuality.Default;
        var camera = settings.IsHDREditing ? settings.HDR!.CameraDevelopment : null;
        if (camera is { IsDefault:false } && (!info.IsCameraRaw || info.IsProRAW))
            throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        if (final && info.IsProRAW && format is (ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg))
        {
            using var stream = File.OpenRead(path);
            var digest = SHA256.HashData(stream);
            HDRNative.ExportProRAW(session, path, settings.HDR!, output!, digest, format!.Value == ExportFormat.HdrJpeg,
                checked((uint)Math.Clamp(longEdge ?? 0, 0, 65535)), quality: effectiveJpegQuality,
                temporaryRoot: appPaths.HdrCacheDirectory, outputSharpening: effectiveSharpening,
                commitTracker: commitTracker,
                includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers);
            return null;
        }
        var edgeValue = (uint)HDRPreviewEdge(edge);
        if (final && settings.IsHDREditing && format == ExportFormat.HdrJpeg && !info.IsCameraRaw && !info.IsProRAW)
        {
            var exportEdge = checked((uint)Math.Clamp(longEdge ?? 0, 0, 65535));
            var isIdentity = settings.HDR!.IsIdentity && longEdge == null && effectiveSharpening == OutputSharpening.Off;
            HDRNative.ExecuteRasterHdrExportWithStreamingFallback(
                runInMemory: () =>
                {
                    using var rasterSource = AcquireHDRSource(path, info, true, edgeValue, settings, false);
                    var sha256 = rasterSource.Owner.Pair.SourceSha256 ?? [];
                    if (isIdentity)
                        HDRNative.ExportHDR(rasterSource.Owner, path, output!, sha256, quality: effectiveJpegQuality,
                            includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers);
                    else
                        HDRNative.RenderAndExportHDR(session, rasterSource.Owner, settings.HDR!, HDRIntent.Final,
                            exportEdge, appPaths.HdrLooksDirectory, effectiveSharpening, path, output!, sha256,
                            quality: effectiveJpegQuality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                            commitTracker: commitTracker);
                },
                clearCacheAndStream: () =>
                {
                    HDRSourceCache.Clear();
                    var digest = info.SourceSha256 is { Length: 32 } ? info.SourceSha256 : new byte[32];
                    HDRNative.ExportRasterStream(session, path, settings.HDR!, output!, digest, keepHdr: true,
                        longEdge: exportEdge, lookDirectory: appPaths.HdrLooksDirectory, quality: effectiveJpegQuality,
                        temporaryRoot: appPaths.HdrCacheDirectory, outputSharpening: effectiveSharpening,
                        commitTracker: commitTracker, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers);
                });
            return null;
        }
        var deferSdr = final && settings.IsHDREditing && info.IsCameraRaw && !info.IsProRAW;
        using var source = AcquireHDRSource(path,info,final,edgeValue,settings,deferSdr);
        if (!settings.IsHDREditing && formatOverride == ExportFormat.HdrJpeg)
            throw new InvalidOperationException(Loc.Text("HDR JPEG 需要启用 HDR 编辑。"));
        if (!settings.IsHDREditing)
            return RenderHDRAsSDR(path, settings, lut, edge, output, longEdge, formatOverride, source.Owner,statistics,clipping,effectiveSharpening,interactive,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality);

        if (output != null)
        {
            var metadataSource = info.IsCameraRaw ? null : path;
            var sha256 = source.Owner.Pair.SourceSha256 ?? [];
            var exportEdge = final ? checked((uint)Math.Clamp(longEdge ?? 0, 0, 65535)) : edgeValue;
            var isIdentity = settings.HDR!.IsIdentity && longEdge == null && effectiveSharpening == OutputSharpening.Off;
            if (format == ExportFormat.HdrJpeg)
            {
                if (isIdentity)
                    HDRNative.ExportHDR(source.Owner, metadataSource, output, sha256, quality: effectiveJpegQuality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers);
                else
                    HDRNative.RenderAndExportHDR(session, source.Owner, settings.HDR!, final ? HDRIntent.Final : HDRIntent.Preview,
                        exportEdge, appPaths.HdrLooksDirectory, effectiveSharpening, metadataSource, output, sha256,
                        quality: effectiveJpegQuality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, commitTracker: commitTracker);
            }
            else
            {
                if (isIdentity)
                    HDRNative.ExportSDR(source.Owner, format!.Value, metadataSource, output, sha256, quality: effectiveJpegQuality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers);
                else
                    HDRNative.RenderAndExportSDR(session, source.Owner, settings.HDR!, final ? HDRIntent.Final : HDRIntent.Preview,
                        exportEdge, appPaths.HdrLooksDirectory, effectiveSharpening, format!.Value, metadataSource, output, sha256,
                        quality: effectiveJpegQuality, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, commitTracker: commitTracker);
            }
            return null;
        }
        using var rendered = HDRNative.Render(session, source.Owner, settings.HDR!, final ? HDRIntent.Final : HDRIntent.Preview,
            final ? checked((uint)Math.Clamp(longEdge ?? 0, 0, 65535)) : edgeValue, appPaths.HdrLooksDirectory, effectiveSharpening,
            commitTracker, interactive && !final);
        var pair = HDRDisplay.CopyPair(rendered.Pair);
        if(statistics)_ = pair.Statistics;
        BitmapSource image;
        uint[] histogram = [];
        double shadows = 0, highlights = 0;
        BitmapSource? clippingMask = null;
        if (statistics || clipping)
        {
            (image, histogram, shadows, highlights, clippingMask) = HDRDisplay.RenderSDRWithStatistics(pair.SDR, clipping);
            pair.SeedSDRBitmap(image);
        }
        else
        {
            image = pair.SDRBitmap;
        }
        return new(image, clippingMask, histogram, shadows, highlights, 0, null, LastBackend,
            NativeWidth: checked((int)pair.OutputNativeWidth), NativeHeight: checked((int)pair.OutputNativeHeight), HDR: pair,
            SupportsRawDetail: info.IsCameraRaw && !info.IsProRAW && info.SupportsRawDetail);
    }

    private RenderedImage? RenderHDRAsSDR(string path, Adjustments settings, string? lut, int edge, string? output,
        int? longEdge, ExportFormat? formatOverride, HDRPairOwner source,bool statistics,bool clipping,OutputSharpening outputSharpening = OutputSharpening.Off, bool interactive = false, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        var pair = HDRDisplay.CopySDROnly(source.Pair);
        using var input = new HDRSdrInput(pair.SDR);
        var format = output == null ? (ExportFormat?)null : formatOverride ?? ExportFormatExtensions.FromPath(output);
        var effectiveSharpening = (output == null || format == ExportFormat.RenderedDng) ? OutputSharpening.Off : outputSharpening;
        var effectiveCompression = output != null && format == ExportFormat.Tiff ? tiffCompression : TiffCompression.Deflate;
        var effectiveColorSpace = output != null && format is { } outFmt && outFmt.SupportsExportColorSpace()
            ? exportColorSpace
            : ExportColorSpace.Srgb;
        var effectiveJpegQuality = output != null && format is { } fmtQ && fmtQ.SupportsJpegQuality()
            ? ExportJpegQuality.Clamp(jpegQuality)
            : ExportJpegQuality.Default;
        var effectiveIncludeLocation = output != null && format != ExportFormat.RenderedDng && includeLocation;
        var effectiveIncludeSerials = output != null && format != ExportFormat.RenderedDng && includeSerialNumbers;
        var (options, _) = PrepareAndCommitSdr(path, settings, lut, edge, interactive && output == null, output, longEdge, output == null, input.Buffer,
            outputSharpening: effectiveSharpening, outputFormat: format, tiffCompression: effectiveCompression, exportColorSpace: effectiveColorSpace,
            includeLocation: effectiveIncludeLocation, includeSerialNumbers: effectiveIncludeSerials, jpegQuality: effectiveJpegQuality);
        Native.Buffer buffer = default, mask = default;
        try
        {
            var status = Native.sony2fuji_session_render_committed(session, ref options, out buffer, IntPtr.Zero);
            if (output != null && (status == 6 || status == 3 && format != ExportFormat.RenderedDng))
                throw new OutputWriteException(Loc.Text("无法写入成片，请检查输出位置和剩余空间。"));
            Native.Check(status, session);
            if (output != null)
            {
                if (HDRNative.Probe(path, out var currentSource) != HDRProbeState.Supported || currentSource == null ||
                    !currentSource.SourceSha256.SequenceEqual(pair.SourceSha256))
                    throw new HDRSourceException(1, 9, 1);
                if (format != ExportFormat.RenderedDng && format != ExportFormat.Tiff)
                    ExportMetadata.Preserve(path, output, effectiveColorSpace, effectiveIncludeLocation, effectiveIncludeSerials);
                return null;
            }
            var (nativeWidth,nativeHeight)=HDRNative.GeometrySize(pair.NativeWidth,pair.NativeHeight,settings.Geometry);
            var bins = statistics || clipping ? new uint[768] : Array.Empty<uint>(); uint shadows = 0, highlights = 0;
            var available = false;
            if(statistics || clipping) {
                available = statisticsAnalyzer(ref buffer, clipping, bins, out shadows, out highlights, out mask) == 0;
                if (!available) {bins = [];shadows=highlights=0;}
            }
            var count = Math.Max(1d, (double)buffer.Width * buffer.Height);
            return new(Bitmap(buffer), !available || mask.Data==IntPtr.Zero ? null : Bitmap(mask,false), bins, shadows / count, highlights / count, 0, null, LastBackend,
                NativeWidth: checked((int)nativeWidth), NativeHeight: checked((int)nativeHeight));
        }
        finally { Native.sony2fuji_release_buffer(ref buffer); Native.sony2fuji_release_buffer(ref mask); }
    }

    private static Native.RenderOptions BuildRenderOptions(string path, int edge, string? output, int? longEdge, bool interactive, bool viewportPreview, ExportFormat? formatOverride = null, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
    {
        if (longEdge is { } requested && !ExportSize.IsValid(requested))
            throw new ArgumentOutOfRangeException(nameof(longEdge), Loc.Text("导出长边必须为 1-65535 像素。"));
        var limitedFinal = output != null && longEdge.HasValue;
        uint privacyFlags = Native.MetadataPrivacyFlags.None;
        if (output != null)
        {
            if (includeLocation) privacyFlags |= Native.MetadataPrivacyFlags.IncludeLocation;
            if (includeSerialNumbers) privacyFlags |= Native.MetadataPrivacyFlags.IncludeSerialNumbers;
        }
        return new Native.RenderOptions
        {
            Version = 1,
            StructSize = (uint)Marshal.SizeOf<Native.RenderOptions>(),
            InputPath = path,
            Intent = output != null || edge == 0 ? 1 : 0,
            SizeMode = limitedFinal ? 4 : 3,
            LongEdge = limitedFinal ? (uint)longEdge!.Value : 0,
            PreviewLongEdge = (uint)edge,
            InteractivePreview = interactive && edge > 0 && output == null ? 1 : 0,
            ViewportPreview = viewportPreview && edge > 0 && output == null ? 1 : 0,
            OutputTarget = output == null ? 1 : 0,
            OutputFormat = output == null ? 3 : (formatOverride ?? ExportFormatExtensions.FromPath(output)).NativeValue(),
            OutputPath = output,
            JpegQuality = (uint)ExportJpegQuality.Clamp(jpegQuality),
            MetadataPrivacyFlags = privacyFlags
        };
    }

    internal static unsafe JpegSizeEstimate? EstimateJpegFileSize(
        BitmapSource? previewBitmap,
        int nativeWidth,
        int nativeHeight,
        int? longEdge,
        int jpegQuality,
        ExportColorSpace colorSpace,
        bool isHdr)
    {
        if (!Native.IsNativeLibraryAvailable() || nativeWidth <= 0 || nativeHeight <= 0)
            return null;
        var config = Native.JpegSizeEstimateConfigV1.Create();
        config.NativeWidth = checked((uint)nativeWidth);
        config.NativeHeight = checked((uint)nativeHeight);
        config.LongEdge = longEdge is { } edge && edge > 0 ? checked((uint)Math.Clamp(edge, 1, 65500)) : 0u;
        config.JpegQuality = checked((uint)ExportJpegQuality.Clamp(jpegQuality));
        config.ColorSpace = checked((uint)colorSpace.NativeColorSpace());
        config.Codec = (uint)(isHdr ? Native.JpegEstimateCodec.HdrJpeg : Native.JpegEstimateCodec.SdrJpeg);

        var result = Native.JpegSizeEstimateResultV1.Create();
        if (previewBitmap == null)
        {
            var status = Native.sony2fuji_estimate_jpeg_file_size(IntPtr.Zero, ref config, ref result);
            if (status != Native.StatusOk) return null;
            return new JpegSizeEstimate(
                checked((int)result.OutputWidth),
                checked((int)result.OutputHeight),
                result.EstimatedBytes,
                result.MinBytes,
                result.MaxBytes,
                result.UsedImageSample != 0);
        }

        var bgra = previewBitmap.Format == PixelFormats.Bgra32 || previewBitmap.Format == PixelFormats.Pbgra32
            ? previewBitmap
            : new FormatConvertedBitmap(previewBitmap, PixelFormats.Bgra32, null, 0);
        var w = bgra.PixelWidth;
        var h = bgra.PixelHeight;
        if (w <= 0 || h <= 0) return null;
        var stride = checked(w * 4);
        var pixels = new byte[checked(stride * h)];
        bgra.CopyPixels(pixels, stride, 0);
        fixed (byte* ptr = pixels)
        {
            var buffer = new Native.Buffer
            {
                Data = (IntPtr)ptr,
                Size = (nuint)pixels.Length,
                Width = checked((uint)w),
                Height = checked((uint)h),
                Stride = checked((uint)stride),
                PixelFormat = Native.PixelFormatBgra8,
            };
            var status = Native.sony2fuji_estimate_jpeg_file_size((IntPtr)(&buffer), ref config, ref result);
            if (status != Native.StatusOk) return null;
            return new JpegSizeEstimate(
                checked((int)result.OutputWidth),
                checked((int)result.OutputHeight),
                result.EstimatedBytes,
                result.MinBytes,
                result.MaxBytes,
                result.UsedImageSample != 0);
        }
    }

    internal static (int Width, int Height)? ProbeNativeDimensions(string path, Adjustments settings)
    {
        if (string.IsNullOrEmpty(path) || !File.Exists(path))
            return null;
        if (LibraryEntry.IsRaster(path))
        {
            try
            {
                using var stream = File.OpenRead(path);
                var frame = BitmapDecoder.Create(stream, BitmapCreateOptions.DelayCreation, BitmapCacheOption.None).Frames[0];
                if (frame.PixelWidth > 0 && frame.PixelHeight > 0)
                {
                    var (w, h) = HDRNative.GeometrySize((uint)frame.PixelWidth, (uint)frame.PixelHeight, settings.Geometry);
                    if (w > 0 && h > 0) return ((int)w, (int)h);
                    return (frame.PixelWidth, frame.PixelHeight);
                }
            }
            catch { }
        }
        if (PhotoInput.IsRaw(path))
        {
            try
            {
                if (PhotoInput.ProbeCameraRaw(path, out var info, settings.Processing.Version) == HDRProbeState.Supported && info != null)
                {
                    var swap = info.Orientation >= 5;
                    var ow = swap ? info.Height : info.Width;
                    var oh = swap ? info.Width : info.Height;
                    var (w, h) = HDRNative.GeometrySize(ow, oh, settings.Geometry);
                    if (w > 0 && h > 0) return ((int)w, (int)h);
                }
            }
            catch { }
        }
        try
        {
            if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var hdrInfo) == HDRProbeState.Supported && hdrInfo != null)
            {
                var swap = hdrInfo.Orientation >= 5;
                var ow = swap ? hdrInfo.Height : hdrInfo.Width;
                var oh = swap ? hdrInfo.Width : hdrInfo.Height;
                var (w, h) = HDRNative.GeometrySize(ow, oh, settings.Geometry);
                if (w > 0 && h > 0) return ((int)w, (int)h);
            }
        }
        catch { }
        if (Native.IsNativeLibraryAvailable())
        {
            Native.Buffer tmp = default;
            try
            {
                if (Native.rawlab_preview(path, out tmp, out _, out var flip, out var rw, out var rh) == 0 && rw > 0 && rh > 0)
                {
                    var swap = flip == 5 || flip == 6 || flip == 7 || flip == 8 || flip == 90 || flip == 270;
                    var ow = (uint)(swap ? rh : rw);
                    var oh = (uint)(swap ? rw : rh);
                    var (w, h) = HDRNative.GeometrySize(ow, oh, settings.Geometry);
                    if (w > 0 && h > 0) return ((int)w, (int)h);
                }
            }
            catch { }
            finally
            {
                Native.sony2fuji_release_buffer(ref tmp);
            }
        }
        return null;
    }

    internal ParamsBinaryTlv.SessionCommitTracker CommitTracker => commitTracker;

    private (Native.RenderOptions Options, string EditStateJson) PrepareExecution(string path, Adjustments settings, string? lut, int edge,
        bool interactive, string? output, int? longEdge, bool viewportPreview, Native.Buffer? inputOverride = null,
        OutputSharpening outputSharpening = OutputSharpening.Off, bool includeDenoise = true)
    {
        var prepared = PrepareRecipe(path, settings);
        settings = prepared.Settings;
        if (inputOverride == null) EnsureInput(path);
        if (settings.AIDenoiseEnabled && Native.sony2fuji_is_normal_x3f(path, settings.X3fMode) != 0)
            throw new AIDenoiseException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
        ConfigureAI(settings.AIDenoiseEnabled);
        var options = BuildRenderOptions(path, edge, output, longEdge, interactive, viewportPreview);
        if (inputOverride is { } display) SetInput(ref options, display); else SetInput(ref options, path);
        var isRaster = inputOverride != null || PhotoInput.IsRaster(path);
        var (inputProfilePath, includeInputProfile) = isRaster
            ? ((string?)null, false)
            : ResolveInputProfile(path, settings, isExport: output != null, outputPath: output, out _);
        var editStateJson = CanonicalEditRecipe.EncodeState(settings, isRaster, includeDenoise, outputSharpening, lut, inputProfilePath: inputProfilePath, includeInputProfile: includeInputProfile);
        return (options, editStateJson);
    }

    private (string? Path, bool Include) ResolveInputProfile(
        string path,
        Adjustments settings,
        bool isExport,
        string? outputPath,
        out bool degraded)
    {
        degraded = false;
        if (PhotoInput.IsRaster(path) || PhotoInput.IsX3f(path) || settings.IsHDREditing ||
            settings.Processing.Version != 4 || settings.InputProfile is not { IsValid: true } ip)
        {
            return (null, false);
        }
        if (ip.IsDngEmbedded)
            return (null, true);
        if (isExport)
        {
            var verified = CameraInputProfileStore.VerifiedPath(ip, appPaths.CameraInputProfilesDirectory);
            if (!string.IsNullOrEmpty(outputPath) &&
                string.Equals(Path.GetFullPath(verified), Path.GetFullPath(outputPath), StringComparison.OrdinalIgnoreCase))
            {
                throw new InvalidOperationException(Loc.Text("无法写入成片，请检查输出位置和剩余空间。"));
            }
            return (verified, true);
        }
        var resolved = CameraInputProfileStore.ResolvePathIfValid(ip, appPaths.CameraInputProfilesDirectory);
        if (resolved == null)
        {
            degraded = true;
            return (null, false);
        }
        return (resolved, true);
    }

    private (Native.RenderOptions Options, Adjustments ResolvedSettings) PrepareAndCommitSdr(
        string path,
        Adjustments settings,
        string? lut,
        int edge,
        bool interactive,
        string? output,
        int? longEdge,
        bool viewportPreview,
        Native.Buffer? inputOverride = null,
        OutputSharpening outputSharpening = OutputSharpening.Off,
        bool includeDenoise = true,
        ExportFormat? outputFormat = null,
        TiffCompression tiffCompression = TiffCompression.Deflate,
        ExportColorSpace exportColorSpace = ExportColorSpace.Srgb,
        bool includeLocation = false,
        bool includeSerialNumbers = false,
        int jpegQuality = ExportJpegQuality.Default)
    {
        var prepared = PrepareRecipe(path, settings);
        settings = prepared.Settings;
        if (inputOverride == null) EnsureInput(path);
        if (settings.AIDenoiseEnabled && Native.sony2fuji_is_normal_x3f(path, settings.X3fMode) != 0)
            throw new AIDenoiseException(Loc.Text("此 X3F 显影模式不支持 AI 降噪。"));
        ConfigureAI(settings.AIDenoiseEnabled);
        var options = BuildRenderOptions(path, edge, output, longEdge, interactive, viewportPreview, outputFormat, includeLocation, includeSerialNumbers, jpegQuality);
        if (inputOverride is { } display) SetInput(ref options, display); else SetInput(ref options, path);
        var isRaster = inputOverride != null || PhotoInput.IsRaster(path);
        var (inputProfilePath, includeInputProfile) = isRaster
            ? ((string?)null, false)
            : ResolveInputProfile(path, settings, isExport: output != null, outputPath: output, out _);
        commitTracker.CommitSdr(session, settings, isRaster, includeDenoise, outputSharpening, lut, interactive, status =>
        {
            if (settings.AIDenoiseEnabled) CheckAI(status);
            else Native.Check(status, session);
        }, outputFormat: outputFormat, tiffCompression: tiffCompression, exportColorSpace: exportColorSpace, inputProfilePath: inputProfilePath, includeInputProfile: includeInputProfile);
        return (options, settings);
    }
    internal sealed record WbProbeSample(Native.WbProbeAvailability Availability, double Temperature, double Tint, uint ValidPixelCount, uint RejectedOverexposedCount);
    internal WbProbeSample SampleWhiteBalance(string path, Adjustments settings, string? lut, int edge, double x, double y, uint windowSize = 3)
    {
        if (!double.IsFinite(x) || !double.IsFinite(y) || x < 0 || x > 1 || y < 0 || y > 1)
            return new(Native.WbProbeAvailability.Outside, 6500, 0, 0, 0);
        BeginAIOperation("wb_probe", path);
        try
        {
            var (options, editStateJson) = PrepareExecution(path, settings, lut, edge, false, null, null, true);
            var query = new Native.WbProbeQuery {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.WbProbeQuery>(),
                NormX = (float)x, NormY = (float)y, WindowSize = windowSize, Reserved = 0
            };
            var result = new Native.WbProbeResult {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.WbProbeResult>(),
                SampledRgb = new float[3], WbMul = new float[3]
            };
            aiNativeOperationStarted = true;
            var status = Native.sony2fuji_session_sample_wb_probe_json(session, ref options, editStateJson, ref query, ref result);
            commitTracker.Invalidate();
            if (settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);
            return new((Native.WbProbeAvailability)result.Availability, result.Temperature, result.Tint, result.ValidPixelCount, result.RejectedOverexposedCount);
        }
        catch (Exception error) when (settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        {
            CaptureAIFailure(error);
            throw;
        }
    }
    internal HslTargetSample SampleHsl(string path,Adjustments settings,string? lut,int edge,bool interactive,HslTargetRevision revision,double x,double y)
    {
        BeginAIOperation("hsl_probe",path);
        try{return SampleHslCore(path,settings,lut,edge,interactive,revision,x,y);}
        catch(Exception error) when(settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        {CaptureAIFailure(error);throw;}
    }
    private HslTargetSample SampleHslCore(string path,Adjustments settings,string? lut,int edge,bool interactive,HslTargetRevision revision,double x,double y)
    {
        if(!double.IsFinite(x) || !double.IsFinite(y))return HslTargetSample.Unavailable(revision,HslTargetAvailability.Nonfinite);
        if(x<0 || x>1 || y<0 || y>1)return HslTargetSample.Unavailable(revision,HslTargetAvailability.Outside);
        var hdrEdge = (uint)HDRPreviewEdge(edge);
        if (settings.HDR is { Mode: HDRMode.Hdr } hdr)
        {
            ValidateHDRRender(settings);
            if (gpuMode == 2)
                throw new HDRSourceException(HDRNative.StatusUnsupported, HDRNative.ReasonUnsupportedGpu, 6);
            HDRSourceInfo? sourceInfo;
            var status = PhotoInput.IsRaw(path) ? PhotoInput.ProbeCameraRaw(path, out sourceInfo, settings.Processing.Version)
                : PhotoInput.ProbeHDR(path, out sourceInfo);
            if (status != HDRProbeState.Supported || sourceInfo == null)
                throw new HDRModeException(HDRModeFailure.UnsupportedSource);
            ValidateHDRRender(settings, sourceInfo.IsProRAW);
            using var hdrSource = AcquireHDRSource(path,sourceInfo,false,hdrEdge,settings);
            var hdrProbe = HDRNative.CreateHslProbe(session, hdrSource.Owner, hdr, hdrEdge, revision, commitTracker, interactive);
            try { return ReadHslProbe(hdrProbe, revision, x, y); }
            finally { Native.sony2fuji_hsl_probe_destroy(hdrProbe); }
        }
        using var source=PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path,out var info)==HDRProbeState.Supported
            ? HDRSourceCache.Acquire(path,info!,false,hdrEdge,session,
                temporaryRoot:appPaths.HdrCacheDirectory,cameraProfileDirectory:appPaths.HdrCameraProfilesDirectory,
                commitTracker:commitTracker) : null;
        using var input=source==null ? null : new HDRSdrInput(HDRDisplay.CopySDROnly(source.Owner.Pair).SDR);
        var (options, _) = PrepareAndCommitSdr(path, settings, lut, edge, interactive, null, null, true, input?.Buffer);
        IntPtr probe = IntPtr.Zero;
        try {
            aiNativeOperationStarted = true;
            var status = Native.sony2fuji_session_create_hsl_probe_committed(session, ref options, revision.Source, revision.Request, out probe);
            if(settings.AIDenoiseEnabled)CheckAI(status);else Native.Check(status,session);
            return ReadHslProbe(probe, revision, x, y);
        } finally { if(probe!=IntPtr.Zero)Native.sony2fuji_hsl_probe_destroy(probe); }
    }

    private static HslTargetSample ReadHslProbe(IntPtr probe, HslTargetRevision revision, double x, double y)
    {
        var query = new Native.HslProbeQuery { Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HslProbeQuery>(),
            SourceRevision = revision.Source, RequestRevision = revision.Request, X = (float)x, Y = (float)y };
        Native.CheckWithoutSession(Native.sony2fuji_hsl_probe_sample(probe, ref query, out var sample));
        if (sample.SourceRevision != revision.Source || sample.RequestRevision != revision.Request)
            return HslTargetSample.Unavailable(revision, HslTargetAvailability.Stale);
        return new(revision, (HslTargetAvailability)sample.Availability,
            sample.Rgb.Select(v => (double)v), sample.Weights.Select(v => (double)v), sample.Quality == 1);
    }

    internal sealed record Stage4RangeSample(
        HslTargetAvailability Availability,
        double HueDeg,
        double Saturation,
        double Brightness,
        double Rec709Luminance);

    internal static Stage4RangeSample ConvertLinearStage4Rgb(float rLin, float gLin, float bLin)
    {
        // sony2fuji_session_create_hsl_probe_json already returns display/sRGB-encoded RGB
        // from PreparedPhotoLook::applyCpuChunk, so clamp directly without re-applying gamma.
        var r = double.IsFinite(rLin) ? Math.Clamp((double)rLin, 0.0, 1.0) : 0.0;
        var g = double.IsFinite(gLin) ? Math.Clamp((double)gLin, 0.0, 1.0) : 0.0;
        var b = double.IsFinite(bLin) ? Math.Clamp((double)bLin, 0.0, 1.0) : 0.0;
        var luma = Math.Clamp(0.2126 * r + 0.7152 * g + 0.0722 * b, 0.0, 1.0);
        var max = Math.Max(r, Math.Max(g, b));
        var min = Math.Min(r, Math.Min(g, b));
        var delta = max - min;
        var hue = 0.0;
        if (delta > 1e-6)
        {
            if (max == r) hue = 60.0 * (((g - b) / delta) % 6.0);
            else if (max == g) hue = 60.0 * ((b - r) / delta + 2.0);
            else hue = 60.0 * ((r - g) / delta + 4.0);
            if (hue < 0.0) hue += 360.0;
            if (hue >= 360.0) hue = 0.0;
        }
        var sat = max > 1e-6 ? Math.Clamp(delta / max, 0.0, 1.0) : 0.0;
        var brightness = Math.Clamp(max, 0.0, 1.0);
        return new Stage4RangeSample(HslTargetAvailability.Available, hue, sat, brightness, luma);
    }

    internal Stage4RangeSample SampleStage4RangeProbe(
        string path,
        Adjustments settings,
        string? lut,
        int edge,
        HslTargetRevision revision,
        double x,
        double y)
    {
        if (!double.IsFinite(x) || !double.IsFinite(y))
            return new Stage4RangeSample(HslTargetAvailability.Nonfinite, 0, 0, 0, 0);
        if (x < 0 || x > 1 || y < 0 || y > 1)
            return new Stage4RangeSample(HslTargetAvailability.Outside, 0, 0, 0, 0);
        if (settings.HDR is { Mode: HDRMode.Hdr })
            return new Stage4RangeSample(HslTargetAvailability.Failed, 0, 0, 0, 0);
        BeginAIOperation("stage4_range_probe", path);
        var hdrEdge = (uint)HDRPreviewEdge(edge);
        using var source = PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var info) == HDRProbeState.Supported
            ? HDRSourceCache.Acquire(path, info!, false, hdrEdge, session,
                temporaryRoot: appPaths.HdrCacheDirectory, cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
                commitTracker: commitTracker) : null;
        using var input = source == null ? null : new HDRSdrInput(HDRDisplay.CopySDROnly(source.Owner.Pair).SDR);
        var prepared = PrepareRecipe(path, settings);
        if (input == null) EnsureInput(path);
        ConfigureAI(prepared.Settings.AIDenoiseEnabled);
        var options = BuildRenderOptions(path, edge, null, null, false, true);
        if (input != null) SetInput(ref options, input.Buffer); else SetInput(ref options, path);
        var isRaster = input != null || PhotoInput.IsRaster(path);
        var (stage4InputProfilePath, stage4IncludeInputProfile) = isRaster
            ? ((string?)null, false)
            : ResolveInputProfile(path, prepared.Settings, isExport: false, outputPath: null, out _);
        var stage4Json = CanonicalEditRecipe.EncodeStage4ProbeState(prepared.Settings, isRaster, inputProfilePath: stage4InputProfilePath, includeInputProfile: stage4IncludeInputProfile);
        IntPtr probe = IntPtr.Zero;
        try
        {
            aiNativeOperationStarted = true;
            var status = Native.sony2fuji_session_create_hsl_probe_json(session, ref options, stage4Json, revision.Source, revision.Request, out probe);
            if (prepared.Settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);
            var sample = ReadHslProbe(probe, revision, x, y);
            if ((sample.Availability is not (HslTargetAvailability.Available or HslTargetAvailability.NearGray)) || sample.Rgb.Count < 3)
                return new Stage4RangeSample(sample.Availability, 0, 0, 0, 0);
            return ConvertLinearStage4Rgb((float)sample.Rgb[0], (float)sample.Rgb[1], (float)sample.Rgb[2]);
        }
        finally
        {
            if (probe != IntPtr.Zero) Native.sony2fuji_hsl_probe_destroy(probe);
        }
    }

    internal BitmapSource? RenderMaskOverlay(
        string path,
        Adjustments settings,
        string? lut,
        int edge,
        bool interactive,
        int layerIndex,
        string? layerId,
        float opacity = 0.55f,
        bool applyGeometry = true)
    {
        if (settings.HDR is { Mode: HDRMode.Hdr } || settings.LocalMasks.IsDefault)
            return null;
        var prepared = PrepareRecipe(path, settings);
        var hdrEdge = (uint)HDRPreviewEdge(edge);
        using var source = PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var info) == HDRProbeState.Supported
            ? HDRSourceCache.Acquire(path, info!, false, hdrEdge, session,
                temporaryRoot: appPaths.HdrCacheDirectory, cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
                commitTracker: commitTracker) : null;
        using var input = source == null ? null : new HDRSdrInput(HDRDisplay.CopySDROnly(source.Owner.Pair).SDR);
        var (options, _) = PrepareAndCommitSdr(path, prepared.Settings, lut, edge, interactive, null, null, true, input?.Buffer);
        var overlayOptions = new Native.MaskOverlayOptionsV1
        {
            Version = Native.MaskOverlayOptionsVersion,
            StructSize = (uint)Marshal.SizeOf<Native.MaskOverlayOptionsV1>(),
            LayerIndex = layerIndex,
            LayerId = string.IsNullOrEmpty(layerId) ? null : layerId,
            Opacity = Math.Clamp(opacity, 0f, 1f),
            TintR = 1.0f,
            TintG = 0.15f,
            TintB = 0.75f,
            ApplyGeometry = applyGeometry ? 1u : 0u,
            Reserved0 = 0u
        };
        Native.Buffer outOverlay = default;
        try
        {
            var status = Native.sony2fuji_session_render_mask_overlay(session, ref options, ref overlayOptions, IntPtr.Zero, out outOverlay);
            Native.Check(status, session);
            if (outOverlay.Data == IntPtr.Zero || outOverlay.Width == 0 || outOverlay.Height == 0)
                return null;
            return Bitmap(outOverlay, opaque: false);
        }
        finally
        {
            Native.sony2fuji_release_buffer(ref outOverlay);
        }
    }
    internal static int AnalyzeStatistics(ref Native.Buffer buffer,bool clipping,uint[] bins,out uint shadows,out uint highlights,out Native.Buffer mask)
    {
        if(clipping)return Native.sony2fuji_analyze_image(ref buffer,0,bins,out shadows,out highlights,out mask);
        mask=default;
        return Native.AnalyzeWithoutMask(ref buffer,0,bins,out shadows,out highlights,IntPtr.Zero);
    }
    private void ApplyProcessingOnly(ProcessingIdentity value, string? aiDenoiseMode = null)
    {
        Native.Check(Native.sony2fuji_apply_params_json(session,
            CanonicalEditRecipe.ProcessingStateJson(ProcessingIdentity.Require(value).Version, aiDenoiseMode: aiDenoiseMode)), session);
        commitTracker.Invalidate();
    }
    internal static bool X3fAvailable => Native.sony2fuji_x3f_available() != 0;
    internal static X3fMode X3fDefaultMode(string path)
    {
        return PhotoInput.X3fDefaultMode(path);
    }
    private LensInfo ReadLens(string path) {
        var file = new FileInfo(path);
        var stamp = new Stamp(file.FullName, file.Length, file.LastWriteTimeUtc.Ticks);
        if (stamp != lensStamp) {
            Native.Check(Native.sony2fuji_session_inspect_lens(session, path, out _, null, 0, out var count), session);
            var profiles = new Native.LensProfile[checked((int)count)];
            Native.Check(Native.sony2fuji_session_inspect_lens(session, path, out _, profiles, count, out _), session);
            lensCandidates = profiles.Select(p => new LensCandidate(Native.Text(p.Id), Native.Text(p.Maker), Native.Text(p.Model), p.HasDistortion != 0, p.HasTca != 0, p.IsMatch != 0)).ToArray();
            lensStamp = stamp;
        }
        Native.Check(Native.sony2fuji_session_get_lens_report_v2(session, out var extended), session);
        var report = extended.Base;
        return new(report.State, Native.Text(report.LensModel), Native.Text(report.Profile.Model), report.AppliedDistortion != 0,
            report.AppliedTca != 0, report.CropScale, lensCandidates, extended.AppliedVignetting != 0);
    }
    // internal：tests 的 AgentRecipeTestTool（Q9 测试工具）经 InternalsVisibleTo 复用同一冻结入口。
    internal PreparedRecipeSettings PrepareRecipe(string path, Adjustments settings)
    {
        if (LibraryEntry.IsRaster(path)) return new(PrepareInputSettings(path, settings), null);
        if (settings.MasterRecipeID == null) return new(settings, null);
        var req = new Native.RecipeWbRequest
        {
            Version = 1,
            StructSize = (uint)Marshal.SizeOf<Native.RecipeWbRequest>(),
            InputPath = path,
            ProcessingVersion = ProcessingIdentity.Require(settings.Processing).Version,
            X3fMode = (int)settings.X3fMode,
            ExposureMode = settings.ExposureMode,
            RecipeActive = 1,
            RecipeStrength = (float)settings[Parameter.Strength],
            CustomWb = settings.CameraWhiteBalance ? 0 : 1,
            Temperature = (float)settings[Parameter.Temperature],
            Tint = (float)settings[Parameter.Tint],
        };
        var status = Native.sony2fuji_session_resolve_recipe_wb(session, ref req, out var res);
        if (status == 2) throw new InvalidOperationException(Loc.Text("此 RAW 无法解析拍摄白平衡，不能应用配方色调。"));
        Native.Check(status, session);
        var prepared = settings.Clone();
        if (res.CameraCalibrated != 0) prepared.ResolveWhiteBalance((res.CameraTemperature, res.CameraTint));
        var whiteBalance = new ResolvedNativeWhiteBalance(
            res.WbMode,
            res.WbMode == 3 ? res.Temperature : 6500f,
            res.WbMode == 3 ? res.Tint : 0f);
        return new(prepared, whiteBalance);
    }
    internal static unsafe BitmapSource Bitmap(Native.Buffer buffer,bool opaque=true)
    {
        // WPF copies these private RGBA8 buffers before their native allocations are freed.
        var pixels=new Span<uint>((void*)buffer.Data,checked((int)buffer.Size/4));
        var keep=new Vector<uint>(0xff00ff00);var red=new Vector<uint>(0xff);var blue=new Vector<uint>(0xff0000);
        var i=0;
        for(;i<=pixels.Length-Vector<uint>.Count;i+=Vector<uint>.Count)
        {
            var v=new Vector<uint>(pixels.Slice(i));
            ((v & keep) | ((v & red)<<16) | ((v & blue)>>16)).CopyTo(pixels.Slice(i));
        }
        for(;i<pixels.Length;i++){var v=pixels[i];pixels[i]=(v&0xff00ff00)|((v&0xff)<<16)|((v&0xff0000)>>16);}
        // Photo output is opaque. Pbgra32 avoids a full-image format conversion on
        // each software-composited pan; translucent diagnostic masks remain straight BGRA.
        var image = BitmapSource.Create((int)buffer.Width,(int)buffer.Height,96,96,opaque ? PixelFormats.Pbgra32 : PixelFormats.Bgra32,null,buffer.Data,checked((int)buffer.Size),(int)buffer.Stride);
        image.Freeze(); return image;
    }
    public static BitmapSource? Thumbnail(string path, AppPaths? appPaths = null)=>ReadEmbeddedPreview(path,180,appPaths).Image;
    public static EmbeddedPreview ReadEmbeddedPreview(string path,int edge=1600,AppPaths? appPaths=null)
    {
        if (edge <= 0) return new(null, 0, 0);
        var paths = appPaths ?? AppPaths.Default;
        Native.Buffer buffer = default;
        return ReadEmbeddedPreviewCore(() =>
        {
            if(LibraryEntry.IsRaster(path))
            {
                if(Native.sony2fuji_load_display_preview(path,(uint)edge,ref buffer,out var sourceWidth,out var sourceHeight)==0)
                    return new(Bitmap(buffer),checked((int)sourceWidth),checked((int)sourceHeight));
                if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out _) == HDRProbeState.Supported)
                {
                    using var decoded = HDRNative.Decode(path, HDRIntent.Preview, checked((uint)Math.Clamp(edge, 1, 65535)),
                        temporaryRoot: paths.HdrCacheDirectory, cameraProfileDirectory: paths.HdrCameraProfilesDirectory);
                    var pair = HDRDisplay.CopySDROnly(decoded.Pair);
                    return new(pair.SDRBitmap, pair.SDR.Width, pair.SDR.Height);
                }
                return new(null,0,0);
            }
            if (Native.rawlab_preview(path,out buffer,out var kind,out var flip,out var width,out var height) != 0) return new(null,width,height);
            var bytes = new byte[checked((int)buffer.Size)]; Marshal.Copy(buffer.Data,bytes,0,bytes.Length);
            return DecodeRawEmbeddedPreview(bytes, (int)buffer.Width, (int)buffer.Height, (int)buffer.Stride, kind, flip, width, height, edge);
        }, path, () => Native.sony2fuji_release_buffer(ref buffer));
    }
    internal static EmbeddedPreview DecodeRawEmbeddedPreview(
        byte[] bytes,
        int bufferWidth,
        int bufferHeight,
        int bufferStride,
        int kind,
        int flip,
        int width,
        int height,
        int edge)
    {
        if (edge <= 0 || bytes.Length == 0) return new(null, 0, 0);
        BitmapSource image;
        var effectiveFlip = flip;
        if (kind == 1)
        {
            TryReadJpegHeaderInfo(bytes, out var exifOrientation, out var sofWidth, out _);
            if (flip == 0 && exifOrientation is >= 2 and <= 8)
                effectiveFlip = ExifOrientationToLibRawFlip(exifOrientation);
            using var stream = new MemoryStream(bytes);
            var bitmap = new BitmapImage();
            bitmap.BeginInit();
            bitmap.CacheOption = BitmapCacheOption.OnLoad;
            if (sofWidth == 0 || sofWidth > edge)
                bitmap.DecodePixelWidth = edge;
            bitmap.StreamSource = stream;
            bitmap.EndInit();
            image = bitmap;
            if (flip == 0 && (effectiveFlip & 4) != 0 && width > 0 && height > 0)
            {
                var rawW = image.PixelWidth;
                var rawH = image.PixelHeight;
                if (rawW == rawH || (width > height) != (rawH > rawW))
                    (width, height) = (height, width);
            }
        }
        else
        {
            image = BitmapSource.Create(bufferWidth, bufferHeight, 96, 96, PixelFormats.Rgb24, null, bytes, bufferStride);
        }
        // LibRaw flip bits: transpose, vertical reflection, horizontal reflection.
        var transforms = new TransformGroup();
        transforms.Children.Add(new ScaleTransform((effectiveFlip & 1) != 0 ? -1 : 1, (effectiveFlip & 2) != 0 ? -1 : 1));
        if ((effectiveFlip & 4) != 0) transforms.Children.Add(new MatrixTransform(0, 1, 1, 0, 0, 0));
        var scale = Math.Min(1, (double)edge / Math.Max(image.PixelWidth, image.PixelHeight));
        transforms.Children.Add(new ScaleTransform(scale, scale));
        image = new TransformedBitmap(image, transforms);
        image = new FormatConvertedBitmap(image, PixelFormats.Pbgra32, null, 0);
        image = new CachedBitmap(image, BitmapCreateOptions.None, BitmapCacheOption.OnLoad);
        image.Freeze();
        return new(image, width, height);
    }
    internal static int TryReadJpegExifOrientation(ReadOnlySpan<byte> bytes)
    {
        TryReadJpegHeaderInfo(bytes, out var orientation, out _, out _);
        return orientation;
    }
    private static void TryReadJpegHeaderInfo(ReadOnlySpan<byte> bytes, out int exifOrientation, out int sofWidth, out int sofHeight)
    {
        exifOrientation = 1;
        sofWidth = 0;
        sofHeight = 0;
        if (bytes.Length < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8) return;
        var foundExif = false;
        var pos = 2;
        while (pos < bytes.Length)
        {
            if (bytes[pos] != 0xFF) return;
            while (pos < bytes.Length && bytes[pos] == 0xFF) pos++;
            if (pos >= bytes.Length) return;
            var marker = bytes[pos++];
            if (marker is 0x00 or 0xD9 or 0xDA) return;
            if (marker == 0x01 || marker is >= 0xD0 and <= 0xD7) continue;
            if (pos + 2 > bytes.Length) return;
            var segLen = (bytes[pos] << 8) | bytes[pos + 1];
            if (segLen < 2) return;
            var payloadStart = pos + 2;
            var payloadLen = segLen - 2;
            if (payloadLen > bytes.Length - payloadStart) return;
            if (!foundExif && marker == 0xE1 && payloadLen >= 14 &&
                bytes[payloadStart] == (byte)'E' &&
                bytes[payloadStart + 1] == (byte)'x' &&
                bytes[payloadStart + 2] == (byte)'i' &&
                bytes[payloadStart + 3] == (byte)'f' &&
                bytes[payloadStart + 4] == 0 &&
                bytes[payloadStart + 5] == 0)
            {
                exifOrientation = ParseTiffExifOrientation(bytes.Slice(payloadStart + 6, payloadLen - 6));
                foundExif = true;
            }
            else if (sofWidth == 0 && marker is >= 0xC0 and <= 0xCF and not (0xC4 or 0xC8 or 0xCC) && payloadLen >= 5)
            {
                sofHeight = (bytes[payloadStart + 1] << 8) | bytes[payloadStart + 2];
                sofWidth = (bytes[payloadStart + 3] << 8) | bytes[payloadStart + 4];
            }
            if (foundExif && sofWidth > 0) return;
            pos = payloadStart + payloadLen;
        }
    }
    private static int ParseTiffExifOrientation(ReadOnlySpan<byte> tiff)
    {
        if (tiff.Length < 10) return 1;
        bool littleEndian;
        if (tiff[0] == (byte)'I' && tiff[1] == (byte)'I') littleEndian = true;
        else if (tiff[0] == (byte)'M' && tiff[1] == (byte)'M') littleEndian = false;
        else return 1;
        if (ReadTiffUInt16(tiff, 2, littleEndian) != 0x002A) return 1;
        var ifdOffset = ReadTiffUInt32(tiff, 4, littleEndian);
        if (ifdOffset < 8 || ifdOffset > (uint)(tiff.Length - 2)) return 1;
        var dirPos = (int)ifdOffset;
        var entryCount = ReadTiffUInt16(tiff, dirPos, littleEndian);
        dirPos += 2;
        for (var i = 0; i < entryCount; i++)
        {
            if (dirPos > tiff.Length - 12) break;
            var tag = ReadTiffUInt16(tiff, dirPos, littleEndian);
            if (tag == 0x0112)
            {
                var type = ReadTiffUInt16(tiff, dirPos + 2, littleEndian);
                var count = ReadTiffUInt32(tiff, dirPos + 4, littleEndian);
                uint val = type switch
                {
                    1 when count == 1 => tiff[dirPos + 8],
                    3 when count == 1 => ReadTiffUInt16(tiff, dirPos + 8, littleEndian),
                    4 when count == 1 => ReadTiffUInt32(tiff, dirPos + 8, littleEndian),
                    _ => 1
                };
                return val is >= 1 and <= 8 ? (int)val : 1;
            }
            dirPos += 12;
        }
        return 1;
    }
    private static ushort ReadTiffUInt16(ReadOnlySpan<byte> data, int offset, bool littleEndian) =>
        littleEndian
            ? (ushort)(data[offset] | (data[offset + 1] << 8))
            : (ushort)((data[offset] << 8) | data[offset + 1]);
    private static uint ReadTiffUInt32(ReadOnlySpan<byte> data, int offset, bool littleEndian) =>
        littleEndian
            ? (uint)(data[offset] | (data[offset + 1] << 8) | (data[offset + 2] << 16) | (data[offset + 3] << 24))
            : (uint)((data[offset] << 24) | (data[offset + 1] << 16) | (data[offset + 2] << 8) | data[offset + 3]);
    internal static int ExifOrientationToLibRawFlip(int orientation) => orientation switch
    {
        2 => 1,
        3 => 3,
        4 => 2,
        5 => 4,
        6 => 6,
        7 => 7,
        8 => 5,
        _ => 0
    };
    internal static EmbeddedPreview ReadEmbeddedPreviewCore(Func<EmbeddedPreview> decode, string path, Action? release = null)
    {
        try
        {
            return PreviewFallback.ExecuteEmbedded(
                decode,
                new EmbeddedPreview(null, 0, 0),
                ex => System.Diagnostics.Trace.WriteLine($"Embedded preview fallback for {path}: {ex.Message}"));
        }
        finally { release?.Invoke(); }
    }
}
