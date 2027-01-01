using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;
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
    private sealed record PreviewKey(string? EditState,HDRSettings? HDR,int? ProRAWDecodeVersion,int Mode,OriginalIdentity Raw,OriginalIdentity? Lut,string? SourceFingerprint,bool EffectiveRawDetail = true,CaptureSharpeningSettings? EffectiveCaptureSharpening = null,CaptureSharpeningSettings? NeutralCaptureSharpening = null,DenoiseSettings? NeutralWaveletDenoise = null);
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
    private readonly DxgiSharedSurfacePool surfacePool = new();
    private PreviewDisplayCoordinator<(PreviewKey Key, int Edge)>? displayCoordinatorField;
    private PreviewDisplayCoordinator<(PreviewKey Key, int Edge)> DisplayCoordinator =>
        displayCoordinatorField ??= new(previewCache, MaxCachedPreviewEntries, MaxCachedPreviewBytes, () => original?.Frame.DisplayResource as DxgiDisplayResource);
    private int lastPreviewEdge;
    private (GeometrySizeKey Key, int Width, int Height)? lastGeometryRenderSize;
    internal int CurrentGpuMode => gpuMode;
    internal Native.Session Session => session;
    internal Native.CancellationCallback? CancellationCallback { get => cancellationCallback; set => cancellationCallback = value; }
    internal bool HasOriginal => original != null;
    internal long CachedPreviewBytes => previewCache.TotalBytes;
    private static long ImageBytes(RenderedImage value)=>(long)value.PixelWidth*value.PixelHeight*4*(value.Clipping==null ? 1 : 2) +
        (value.HDR is { } pair ? (long)pair.HDR.RGB.Length * sizeof(float) + (long)pair.SDR.RGB.Length * sizeof(float) : 0);
    private static long FrameBytes(PreviewFrame frame)=>ImageBytes(frame.Result)+
        (ReferenceEquals(frame.Neutral,frame.Result) ? 0 : ImageBytes(frame.Neutral));
    public int LastBackend => Native.sony2fuji_session_get_last_backend(session);
    internal Native.GpuFallbackReason LastFallbackReason => (Native.GpuFallbackReason)Native.sony2fuji_session_get_gpu_fallback_reason(session);
    internal string? LastGpuError => Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_gpu_error(session));
    // 渲染成功后为空，或说明相机白平衡没有校准数据、换用了哪一种；只写进诊断记录。
    internal string? LastX3fNotice => Marshal.PtrToStringUTF8(Native.sony2fuji_session_x3f_error(session));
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
        surfacePool.Dispose();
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
    public RenderedImage? Render(string path, Adjustments settings, string? lut, int edge, bool interactive = false, string? output = null, bool statistics = true, bool clipping = true, int? longEdge = null, bool viewportPreview = false, ExportFormat? formatOverride = null, OutputSharpening outputSharpening = OutputSharpening.Off, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default, bool allowSurface = true)
    {
        BeginAIOperation(output==null ? "preview" : "export",path);
        try{return RenderCore(path,settings,lut,edge,interactive,output,statistics,clipping,longEdge,viewportPreview,formatOverride,outputSharpening,tiffCompression,exportColorSpace,includeLocation,includeSerialNumbers,jpegQuality,allowSurface);}
        catch(Exception error) when(settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        {CaptureAIFailure(error);throw;}
    }
    private RenderedImage? RenderCore(string path,Adjustments settings,string? lut,int edge,bool interactive,string? output,bool statistics,bool clipping,int? longEdge,bool viewportPreview,ExportFormat? formatOverride,OutputSharpening outputSharpening,TiffCompression tiffCompression,ExportColorSpace exportColorSpace,bool includeLocation,bool includeSerialNumbers,int jpegQuality,bool allowSurface = true)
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
        if (output == null && allowSurface)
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
                var analysis=statisticsAnalyzer(ref buffer,clipping,bins,out shadows,out highlights,out mask);
                statisticsAvailable=analysis==0 && Enumerable.Range(0,3).All(c=>bins.Skip(c*256).Take(256).Sum(v=>(long)v)==(long)buffer.Width*buffer.Height);
                if(!statisticsAvailable){bins=Array.Empty<uint>();shadows=highlights=0;}
            }
            float baseline=0,temperature=0,tint=0;
            var raster=LibraryEntry.IsRaster(path);
            if(!raster)Native.Check(Native.sony2fuji_session_get_raw_exposure(session,out baseline,out _), session);
            var calibrated = !raster && Native.sony2fuji_session_get_effective_raw_white_balance(session,out temperature,out tint) == 0;
            var supportsRawDetail = !raster && QueryRawSupportsDetail(session);
            var captureSharpeningReport = !raster ? QueryCaptureSharpeningReport(session) : null;
            var normalX3f = !raster && Native.sony2fuji_is_normal_x3f(path,settings.X3fMode) != 0;
            var count = (double)buffer.Width * buffer.Height;
            var fallbackReason = LastFallbackReason;
            var gpuError = LastGpuError;
            if (gpuMode != 0 && LastBackend != 3 && (fallbackReason != Native.GpuFallbackReason.None || !string.IsNullOrWhiteSpace(gpuError)))
                Trace.WriteLine($"GPU fell back to CPU (mode={gpuMode}, reason={fallbackReason}, detail={gpuError})");
            return new(Bitmap(buffer),!statisticsAvailable || mask.Data==IntPtr.Zero ? null : Bitmap(mask,false),bins,shadows/count,highlights/count,baseline,
                calibrated ? ((double)temperature,(double)tint) : null,LastBackend,raster || normalX3f || interactive || (!statistics && viewportPreview) ? null : ReadLens(path),checked((int)nativeWidth),checked((int)nativeHeight),
                FallbackReason: fallbackReason, GpuError: string.IsNullOrWhiteSpace(gpuError) ? null : gpuError,
                SupportsRawDetail: supportsRawDetail,
                CaptureSharpeningReport: captureSharpeningReport,
                X3fNotice: LastX3fNotice);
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
            !settings.Processing.SupportsRawFrontEndV4 || settings.InputProfile is not { IsValid: true } ip)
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
    internal sealed record Stage4RangeSample(
        HslTargetAvailability Availability,
        double HueDeg,
        double Saturation,
        double Brightness,
        double Rec709Luminance);

    internal static Stage4RangeSample ConvertLinearStage4Rgb(float rLin, float gLin, float bLin)
    {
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
    internal PreparedRecipeSettings PrepareRecipe(string path, Adjustments settings)
    {
        if (LibraryEntry.IsRaster(path)) return new(PrepareInputSettings(path, settings), null);
        if (settings.MasterRecipeID == null) return new(settings, null);
        if (settings.IsOverlayRecipeActive && !settings.CameraWhiteBalance)
            return new(settings, null);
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
            CustomWb = settings.IsOverlayRecipeActive ? 0 : (settings.CameraWhiteBalance ? 0 : 1),
            Temperature = settings.IsOverlayRecipeActive ? 6500f : (float)settings[Parameter.Temperature],
            Tint = settings.IsOverlayRecipeActive ? (float)settings.RecipeOverlay!.Tint : (float)settings[Parameter.Tint],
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
}
