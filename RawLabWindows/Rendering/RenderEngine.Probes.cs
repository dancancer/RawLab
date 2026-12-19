using System.IO;
using System.Runtime.InteropServices;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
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

    internal HslTargetSample SampleHsl(string path, Adjustments settings, string? lut, int edge, bool interactive, HslTargetRevision revision, double x, double y)
    {
        BeginAIOperation("hsl_probe", path);
        try { return SampleHslCore(path, settings, lut, edge, interactive, revision, x, y); }
        catch (Exception error) when (settings.ActiveAIDenoise && error is not OperationCanceledException && error is not AINotReadyException)
        { CaptureAIFailure(error); throw; }
    }

    private HslTargetSample SampleHslCore(string path, Adjustments settings, string? lut, int edge, bool interactive, HslTargetRevision revision, double x, double y)
    {
        if (!double.IsFinite(x) || !double.IsFinite(y)) return HslTargetSample.Unavailable(revision, HslTargetAvailability.Nonfinite);
        if (x < 0 || x > 1 || y < 0 || y > 1) return HslTargetSample.Unavailable(revision, HslTargetAvailability.Outside);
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
            using var hdrSource = AcquireHDRSource(path, sourceInfo, false, hdrEdge, settings);
            var hdrProbe = HDRNative.CreateHslProbe(session, hdrSource.Owner, hdr, hdrEdge, revision, commitTracker, interactive);
            try { return ReadHslProbe(hdrProbe, revision, x, y); }
            finally { Native.sony2fuji_hsl_probe_destroy(hdrProbe); }
        }
        using var source = PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var info) == HDRProbeState.Supported
            ? HDRSourceCache.Acquire(path, info!, false, hdrEdge, session,
                temporaryRoot: appPaths.HdrCacheDirectory, cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
                commitTracker: commitTracker) : null;
        using var input = source == null ? null : new HDRSdrInput(HDRDisplay.CopySDROnly(source.Owner.Pair).SDR);
        var (options, _) = PrepareAndCommitSdr(path, settings, lut, edge, interactive, null, null, true, input?.Buffer);
        IntPtr probe = IntPtr.Zero;
        try {
            aiNativeOperationStarted = true;
            var status = Native.sony2fuji_session_create_hsl_probe_committed(session, ref options, revision.Source, revision.Request, out probe);
            if (settings.AIDenoiseEnabled) CheckAI(status); else Native.Check(status, session);
            return ReadHslProbe(probe, revision, x, y);
        } finally { if (probe != IntPtr.Zero) Native.sony2fuji_hsl_probe_destroy(probe); }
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

    public static BitmapSource? Thumbnail(string path, AppPaths? appPaths = null) => ReadEmbeddedPreview(path, 180, appPaths).Image;

    public static EmbeddedPreview ReadEmbeddedPreview(string path, int edge = 1600, AppPaths? appPaths = null)
    {
        if (edge <= 0) return new(null, 0, 0);
        var paths = appPaths ?? AppPaths.Default;
        Native.Buffer buffer = default;
        return ReadEmbeddedPreviewCore(() =>
        {
            if (LibraryEntry.IsRaster(path))
            {
                if (Native.sony2fuji_load_display_preview(path, (uint)edge, ref buffer, out var sourceWidth, out var sourceHeight) == 0)
                    return new(Bitmap(buffer), checked((int)sourceWidth), checked((int)sourceHeight));
                if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out _) == HDRProbeState.Supported)
                {
                    using var decoded = HDRNative.Decode(path, HDRIntent.Preview, checked((uint)Math.Clamp(edge, 1, 65535)),
                        temporaryRoot: paths.HdrCacheDirectory, cameraProfileDirectory: paths.HdrCameraProfilesDirectory);
                    var pair = HDRDisplay.CopySDROnly(decoded.Pair);
                    return new(pair.SDRBitmap, pair.SDR.Width, pair.SDR.Height);
                }
                return new(null, 0, 0);
            }
            if (Native.rawlab_preview(path, out buffer, out var kind, out var flip, out var width, out var height) != 0) return new(null, width, height);
            var bytes = new byte[checked((int)buffer.Size)]; Marshal.Copy(buffer.Data, bytes, 0, bytes.Length);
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
