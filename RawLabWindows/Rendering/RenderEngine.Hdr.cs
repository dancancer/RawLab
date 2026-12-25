using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
    private static bool QueryRawSupportsDetail(Native.Session session)
    {
        var info = new Native.RawSourceInfoV1
        {
            Version = Native.RawSourceInfoVersion,
            StructSize = (uint)Marshal.SizeOf<Native.RawSourceInfoV1>(),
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

        var surfaceHandle = surfacePool.Rent(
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
            var captureSharpeningReport = !raster ? QueryCaptureSharpeningReport(session) : null;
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
                    ?? throw new InvalidOperationException("Failed to read back DXGI shared surface."),
                surfacePool.Return);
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
                raster || normalX3f || options.InteractivePreview != 0 || (!statistics && options.ViewportPreview != 0) ? null : ReadLens(path),
                checked((int)nativeWidth),
                checked((int)nativeHeight),
                fallbackReason: fallbackReason,
                gpuError: string.IsNullOrWhiteSpace(gpuError) ? null : gpuError,
                supportsRawDetail: supportsRawDetail,
                captureSharpeningReport: captureSharpeningReport,
                x3fNotice: LastX3fNotice);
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

    private static int HDRPreviewEdge(int edge) => Math.Clamp(edge <= 0 ? 2000 : edge, 1, 2000);

    private RenderedImage? RenderHDR(string path, Adjustments settings, string? lut, int edge, string? output,
        int? longEdge, ExportFormat? formatOverride, HDRSourceInfo info, bool statistics, bool clipping, OutputSharpening outputSharpening = OutputSharpening.Off, bool interactive = false, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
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
        if (camera is { IsDefault: false } && (!info.IsCameraRaw || info.IsProRAW))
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
        using var source = AcquireHDRSource(path, info, final, edgeValue, settings, deferSdr);
        if (!settings.IsHDREditing && formatOverride == ExportFormat.HdrJpeg)
            throw new InvalidOperationException(Loc.Text("HDR JPEG 需要启用 HDR 编辑。"));
        if (!settings.IsHDREditing)
            return RenderHDRAsSDR(path, settings, lut, edge, output, longEdge, formatOverride, source.Owner, statistics, clipping, effectiveSharpening, interactive, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality);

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
        if (statistics) _ = pair.Statistics;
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
        var captureSharpeningReport = info.IsCameraRaw && !info.IsProRAW ? QueryCaptureSharpeningReport(session) : null;
        return new(image, clippingMask, histogram, shadows, highlights, 0, null, LastBackend,
            NativeWidth: checked((int)pair.OutputNativeWidth), NativeHeight: checked((int)pair.OutputNativeHeight), HDR: pair,
            SupportsRawDetail: info.IsCameraRaw && !info.IsProRAW && info.SupportsRawDetail,
            CaptureSharpeningReport: captureSharpeningReport);
    }

    private RenderedImage? RenderHDRAsSDR(string path, Adjustments settings, string? lut, int edge, string? output,
        int? longEdge, ExportFormat? formatOverride, HDRPairOwner source, bool statistics, bool clipping, OutputSharpening outputSharpening = OutputSharpening.Off, bool interactive = false, TiffCompression tiffCompression = TiffCompression.Deflate, ExportColorSpace exportColorSpace = ExportColorSpace.Srgb, bool includeLocation = false, bool includeSerialNumbers = false, int jpegQuality = ExportJpegQuality.Default)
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
            var (nativeWidth, nativeHeight) = HDRNative.GeometrySize(pair.NativeWidth, pair.NativeHeight, settings.Geometry);
            var bins = statistics || clipping ? new uint[768] : Array.Empty<uint>(); uint shadows = 0, highlights = 0;
            var available = false;
            if (statistics || clipping)
            {
                available = statisticsAnalyzer(ref buffer, clipping, bins, out shadows, out highlights, out mask) == 0;
                if (!available) { bins = []; shadows = highlights = 0; }
            }
            var count = Math.Max(1d, (double)buffer.Width * buffer.Height);
            return new(Bitmap(buffer), !available || mask.Data == IntPtr.Zero ? null : Bitmap(mask, false), bins, shadows / count, highlights / count, 0, null, LastBackend,
                NativeWidth: checked((int)nativeWidth), NativeHeight: checked((int)nativeHeight));
        }
        finally { Native.sony2fuji_release_buffer(ref buffer); Native.sony2fuji_release_buffer(ref mask); }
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
}
