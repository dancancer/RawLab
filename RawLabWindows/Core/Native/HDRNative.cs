using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace RawLab.Windows;

internal sealed class HDRPairOwner : IDisposable
{
    private Native.HDRImagePair pair;
    private readonly Action<Native.HDRImagePair>? release;
    private int released;
    internal ref Native.HDRImagePair Pair => ref pair;
    internal HDRPairOwner(Native.HDRImagePair pair, Action<Native.HDRImagePair>? release = null)
    {
        this.pair = pair;
        this.release = release;
    }
    public void Dispose()
    {
        if (Interlocked.Exchange(ref released, 1) != 0) return;
        if (release != null) release(pair);
        else Native.sony2fuji_hdr_release_pair(ref pair);
    }
}

internal static class HDRNative
{
    internal const int StatusOk = 0;
    internal const int StatusUnsupported = 2;
    internal const int StatusOutOfMemory = Native.StatusOutOfMemory;
    internal const int StatusCancelled = 7;
    internal const uint ReasonOutOfMemory = 10;
    internal const uint ReasonNotHDR = 16;
    internal const uint ReasonUnsupportedGpu = 13;
    internal const uint PixelRGB32FLinear = 1;
    internal const uint LinearSRGB = 1;
    internal const uint DisplayFalseColor = 2;
    internal const uint DisplayBgra8Srgb = 16;
    internal const uint ContainerCameraRaw = 3;
    internal const uint ContainerProRAW = 4;
    private const uint CameraSourceBayer = 1;
    private const uint CameraSourceCaptureSharpening = 2;
    internal const uint ColorSrgb = 1;
    internal const uint HeadroomUnknown = 0;
    internal const uint ReasonUnsupportedRaw = 17;
    internal const uint ReasonCameraAI = 20;
    internal const uint OutputJpeg = 0;
    internal const uint OutputPng = 1;
    internal const uint OutputDng = 4;
    internal const uint MetadataIsoXmp = 1;
    internal const uint MetadataIncludeLocation = 4;
    internal const uint MetadataIncludeSerialNumbers = 8;
    internal const int ProRAWDecodeVersion = 2;

    internal static string TemporaryRoot => AppPaths.Default.HdrCacheDirectory;

    private static string EnsureTemporaryRoot(string? temporaryRoot = null)
    {
        var root = temporaryRoot ?? TemporaryRoot;
        Directory.CreateDirectory(root);
        return root;
    }

    internal delegate bool MemoryShortfallReader(out ulong neededBytes, out ulong availableBytes);
    internal delegate bool MemoryPairFormatter(ulong neededBytes, ulong availableBytes, out string neededLabel, out string availableLabel);

    internal static HDRSourceException CreateException(
        int status,
        Native.HDRDiagnostic diagnostic,
        MemoryShortfallReader? readShortfall = null,
        MemoryPairFormatter? formatPair = null)
    {
        if (diagnostic.Reason != ReasonOutOfMemory)
            return new HDRSourceException(status, diagnostic.Reason, diagnostic.Field);
        var reader = readShortfall ?? TryReadNativeMemoryShortfall;
        if (!reader(out var needed, out var available))
            return new HDRSourceException(status, diagnostic.Reason, diagnostic.Field);
        var formatter = formatPair ?? TryFormatNativeMemoryPair;
        if (!formatter(needed, available, out var neededLabel, out var availableLabel) ||
            string.IsNullOrEmpty(neededLabel) || string.IsNullOrEmpty(availableLabel))
            return new HDRSourceException(status, diagnostic.Reason, diagnostic.Field, needed, available);
        return new HDRSourceException(status, diagnostic.Reason, diagnostic.Field, needed, available, neededLabel, availableLabel);
    }

    private static bool TryReadNativeMemoryShortfall(out ulong neededBytes, out ulong availableBytes)
    {
        neededBytes = 0;
        availableBytes = 0;
        try
        {
            return Native.sony2fuji_hdr_get_last_memory_shortfall(out neededBytes, out availableBytes) != 0;
        }
        catch (EntryPointNotFoundException) { return false; }
        catch (DllNotFoundException) { return false; }
    }

    internal static bool TryFormatNativeMemoryPair(
        ulong neededBytes,
        ulong availableBytes,
        out string neededLabel,
        out string availableLabel)
    {
        neededLabel = "";
        availableLabel = "";
        try
        {
            var neededBuf = new byte[64];
            var availableBuf = new byte[64];
            var formatStatus = Native.sony2fuji_hdr_format_memory_pair(
                neededBytes, availableBytes,
                neededBuf, (uint)neededBuf.Length,
                availableBuf, (uint)availableBuf.Length);
            if (formatStatus != StatusOk) return false;
            neededLabel = Native.Text(neededBuf);
            availableLabel = Native.Text(availableBuf);
            return !string.IsNullOrEmpty(neededLabel) && !string.IsNullOrEmpty(availableLabel);
        }
        catch (EntryPointNotFoundException) { return false; }
        catch (DllNotFoundException) { return false; }
    }

    internal static Native.HDRDiagnostic Diagnostic() => new() {
        Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRDiagnostic>()
    };
    private static Native.HDRSourceInfo SourceInfo() => new() {
        Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRSourceInfo>(), SourceSha256 = new byte[32]
    };
    private static Native.HDRImagePair Pair() => new() {
        Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRImagePair>(), SourceSha256 = new byte[32]
    };

    internal static HDRProbeState Probe(string path, out HDRSourceInfo? info)
    {
        var native = SourceInfo(); var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_probe(path, ref native, ref diagnostic);
        if (status == StatusOk)
        {
            info = new(HDRProbeState.Supported, native.Width, native.Height, native.Orientation, native.Container,
                native.Protocol, native.ColorDescription, native.ContentHeadroom, native.HeadroomKind,
                native.SourceSha256?.ToArray() ?? []);
            return HDRProbeState.Supported;
        }
        if (status == StatusUnsupported && diagnostic.Reason == ReasonNotHDR)
        {
            info = null;
            return HDRProbeState.NotHDR;
        }
        throw CreateException(status, diagnostic);
    }

    internal static HDRProbeState ProbeCameraRaw(string path, out HDRSourceInfo? info, int processingVersion = 3)
    {
        var effectiveVersion = Math.Clamp(processingVersion, 1, ProcessingIdentity.MaxSupportedVersion);
        var native = SourceInfo(); var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_probe_camera_raw_with_processing(path, effectiveVersion, ref native, ref diagnostic);
        if (status == StatusOk)
        {
            info = new(HDRProbeState.Supported, native.Width, native.Height, native.Orientation, native.Container,
                native.Protocol, native.ColorDescription, native.ContentHeadroom, native.HeadroomKind,
                native.SourceSha256?.ToArray() ?? []) {
                CameraStamp = HDRFileStamp.Read(path),
                SupportsBayerDevelopment = (native.CameraCapabilities & CameraSourceBayer) != 0,
                SupportsRawDetail = native.Container != ContainerProRAW && (native.CameraCapabilities & CameraSourceCaptureSharpening) != 0,
                CameraProcessingVersion = effectiveVersion
            };
            return HDRProbeState.Supported;
        }
        if (status == StatusUnsupported && diagnostic.Reason == ReasonUnsupportedRaw)
        {
            info = null;
            return HDRProbeState.NotHDR;
        }
        throw CreateException(status, diagnostic);
    }

    internal static HDRProbeState ProbeProRAW(string path, out HDRSourceInfo? info)
    {
        var native = SourceInfo(); var diagnostic = Diagnostic();
        try
        {
            var status = Native.sony2fuji_hdr_probe_proraw(path, ref native, ref diagnostic);
            if (status == StatusOk)
            {
                info = new(HDRProbeState.Supported, native.Width, native.Height, native.Orientation, native.Container,
                    native.Protocol, native.ColorDescription, native.ContentHeadroom, native.HeadroomKind,
                    native.SourceSha256?.ToArray() ?? []) { CameraStamp = HDRFileStamp.Read(path) };
                return HDRProbeState.Supported;
            }
            if (status == StatusUnsupported && diagnostic.Reason == ReasonUnsupportedRaw)
            {
                info = null;
                return HDRProbeState.NotHDR;
            }
            throw CreateException(status, diagnostic);
        }
        catch (EntryPointNotFoundException)
        {
            info = null;
            return HDRProbeState.NotHDR;
        }
    }

    internal static HDRPairOwner Decode(string path, HDRIntent intent, uint longEdge = 0, HDRSourceInfo? expected = null,
        Native.Session? session = null, HDRCameraDevelopmentSettings? development = null, bool cameraAI = false,
        string? temporaryRoot = null, string? cameraProfileDirectory = null,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null,
        bool rawDetail = true, bool deferSdr = false,
        CaptureSharpeningSettings? captureSharpening = null)
    {
        if (expected == null) {
            var state = PhotoInput.IsRaw(path)
                ? PhotoInput.ProbeCameraRaw(path, out expected)
                : Probe(path, out expected);
            if (state != HDRProbeState.Supported || expected == null)
                throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        }
        if (longEdge > 65535 || expected.IsProRAW && intent == HDRIntent.Preview && (longEdge == 0 || longEdge > 2048))
            throw new ArgumentOutOfRangeException(nameof(longEdge));
        if (development is { IsDefault: false } && (!development.IsValid || !expected.IsCameraRaw || expected.IsProRAW))
            throw new HDRModeException(HDRModeFailure.UnsupportedSource);
        if (expected.IsCameraRaw && expected.CameraStamp is { } stamp && HDRFileStamp.Read(path) != stamp)
            throw new HDRSourceException(1, 9, 1);
        var options = new Native.HDRDecodeOptions {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRDecodeOptions>(), Intent = (uint)intent, LongEdge = longEdge
        };
        var pair = Pair(); var diagnostic = Diagnostic();
        var status = expected.IsProRAW
            ? Native.sony2fuji_hdr_decode_proraw(session, path, ref options, EnsureTemporaryRoot(temporaryRoot), ref pair, ref diagnostic)
            : expected.IsCameraRaw
                ? DecodeCameraRaw()
                : Native.sony2fuji_hdr_decode(path, ref options, ref pair, ref diagnostic);
        int DecodeCameraRaw()
        {
            var editStateJson = BuildCameraRawDecodeJson(expected, development, cameraAI, cameraProfileDirectory, rawDetail, captureSharpening);
            if (session != null)
            {
                commitTracker?.Invalidate();
            }
            return deferSdr && !expected.IsProRAW
                ? Native.sony2fuji_hdr_decode_camera_raw_lazy_json(
                    session, path, ref options, editStateJson, ref pair, ref diagnostic)
                : Native.sony2fuji_hdr_decode_camera_raw_json(
                    session, path, ref options, editStateJson, ref pair, ref diagnostic);
        }
        if (status != StatusOk)
        {
            var failure = status == StatusCancelled ? null : CreateException(status, diagnostic);
            Native.sony2fuji_hdr_release_pair(ref pair);
            if (status == StatusCancelled) throw new OperationCanceledException();
            throw failure!;
        }
        if (expected.IsCameraRaw)
        {
            bool sameStamp;
            try { sameStamp = expected.CameraStamp is not { } expectedStamp || HDRFileStamp.Read(path) == expectedStamp; }
            catch
            {
                Native.sony2fuji_hdr_release_pair(ref pair);
                throw;
            }
            if (!sameStamp)
            {
                Native.sony2fuji_hdr_release_pair(ref pair);
                throw new HDRSourceException(1, 9, 1);
            }
        }
        else if (pair.SourceSha256 == null || !pair.SourceSha256.SequenceEqual(expected.SourceSha256)) {
            Native.sony2fuji_hdr_release_pair(ref pair);
            throw new HDRSourceException(1, 9, 1);
        }
        return new(pair);
    }

    internal static string BuildCameraRawDecodeJson(
        HDRSourceInfo expected,
        HDRCameraDevelopmentSettings? development,
        bool cameraAI,
        string? cameraProfileDirectory = null,
        bool rawDetail = true,
        CaptureSharpeningSettings? captureSharpening = null)
    {
        var camera = development ?? new();
        if (cameraAI && !camera.AllowsAI) throw new HDRSourceException(2, ReasonCameraAI, 11);
        return HDRSettings.ToCameraDevelopmentEditStateJson(
            expected.CameraProcessingVersion, camera, cameraAI, cameraProfileDirectory, rawDetail, captureSharpening);
    }

    private static Native.HDRRenderOptions RenderOptions(HDRIntent intent, uint longEdge = 0) => new()
    {
        Version = 1,
        StructSize = (uint)Marshal.SizeOf<Native.HDRRenderOptions>(),
        Intent = (uint)intent,
        LongEdge = longEdge
    };

    internal static HDRPairOwner Render(Native.Session session, HDRPairOwner source, HDRSettings settings,
        HDRIntent intent, uint longEdge = 0, string? lookDirectory = null, OutputSharpening outputSharpening = OutputSharpening.Off,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null, bool interactive = false)
    {
        if (longEdge > 65535) throw new ArgumentOutOfRangeException(nameof(longEdge));
        var execOptions = RenderOptions(intent, longEdge);
        Native.HDRDiagnostic diagnostic;
        if (commitTracker != null)
        {
            commitTracker.CommitHdr(session, settings, lookDirectory, outputSharpening, interactive, out diagnostic);
        }
        else
        {
            var editStateJson = settings.ToCanonicalEditStateJson(lookDirectory, outputSharpening);
            var applyStatus = Native.sony2fuji_apply_params_json(session, editStateJson);
            if (applyStatus == StatusCancelled) throw new OperationCanceledException();
            if (applyStatus != StatusOk) throw new HDRSourceException(applyStatus, 0, 0);
            diagnostic = Diagnostic();
        }
        var result = Pair();
        var status = Native.sony2fuji_hdr_render_committed(session, ref source.Pair, ref execOptions, ref result, ref diagnostic);
        if (status != StatusOk)
        {
            var failure = status == StatusCancelled ? null : CreateException(status, diagnostic);
            Native.sony2fuji_hdr_release_pair(ref result);
            if (status == StatusCancelled) throw new OperationCanceledException();
            throw failure!;
        }
        return new(result);
    }

    internal static (uint Width, uint Height) GeometrySize(uint width, uint height, GeometrySettings geometry)
    {
        var execOptions = RenderOptions(HDRIntent.Preview);
        var editStateJson = new HDRSettings { Geometry = geometry }.ToCanonicalEditStateJson();
        using var localSession = new Native.Session();
        var applyStatus = Native.sony2fuji_apply_params_json(localSession, editStateJson);
        if (applyStatus == StatusCancelled) throw new OperationCanceledException();
        if (applyStatus != StatusOk) throw new HDRSourceException(applyStatus, 0, 0);
        var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_geometry_size_committed(localSession, width, height, ref execOptions, out var w, out var h, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != 0) throw CreateException(status, diagnostic);
        return (w, h);
    }

    internal static HDRLookSettings ImportLook(string path, string? directory = null)
    {
        if (!Path.GetExtension(path).Equals(".cube", StringComparison.OrdinalIgnoreCase)) throw new HDRSourceException(1, 18, 10);
        directory ??= HDRLookSettings.Directory;
        Directory.CreateDirectory(directory);
        var staging = Path.Combine(directory, $".import-{Guid.NewGuid():N}.cube");
        try {
            using (var source = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read)) {
                if (source.Length is <= 0 or > HDRLookSettings.MaximumBytes) throw new HDRSourceException(1, 18, 10);
                using var copy = File.Open(staging, FileMode.CreateNew, FileAccess.Write, FileShare.None);
                source.CopyTo(copy);
            }
            var info = new Native.HDRLookInfo {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRLookInfo>(),
                DomainMin = new float[3], DomainMax = new float[3], Sha256 = new byte[65]
            };
            var diagnostic = Diagnostic();
            var status = Native.sony2fuji_hdr_probe_look(staging, ref info, ref diagnostic);
            if (status != StatusOk) throw CreateException(status, diagnostic);
            var look = new HDRLookSettings(System.Text.Encoding.ASCII.GetString(info.Sha256, 0, 64), Path.GetFileNameWithoutExtension(path), 1);
            if (!look.IsValid || look.AssetPath(directory) is not { } destination) throw new HDRSourceException(1, 18, 10);
            if (!look.AssetIsAvailable(directory)) File.Move(staging, destination, overwrite: true);
            return look;
        } finally { File.Delete(staging); }
    }

    internal static string RequireAsset(this HDRCameraProfile profile, string? directory = null)
    {
        var path = profile.AssetPathFor(directory);
        return File.Exists(path) ? path : throw new HDRSourceException(3, 21, 11);
    }

    internal static HDRCameraProfile ImportCameraProfile(string path, string? directory = null)
    {
        if (Path.GetExtension(path).ToLowerInvariant() is not (".dcp" or ".rlook"))
            throw new HDRSourceException(1, 21, 11);
        directory ??= HDRCameraProfile.Directory;
        Directory.CreateDirectory(directory);
        var staging = Path.Combine(directory, $".import-{Guid.NewGuid():N}.profile");
        try {
            using (var source = File.OpenRead(path)) {
                if (source.Length is <= 0 or > HDRLookSettings.MaximumBytes) throw new HDRSourceException(1, 21, 11);
                using var copy = File.Open(staging, FileMode.CreateNew, FileAccess.Write, FileShare.None);
                source.CopyTo(copy);
            }
            var info = new Native.HDRCameraProfileInfo {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRCameraProfileInfo>(),
                CameraModel = new byte[64], Sha256 = new byte[65]
            };
            var diagnostic = Diagnostic();
            var status = Native.sony2fuji_hdr_probe_camera_profile(staging, ref info, ref diagnostic);
            if (status != StatusOk) throw CreateException(status, diagnostic);
            var profile = new HDRCameraProfile(Encoding.ASCII.GetString(info.Sha256, 0, 64), Path.GetFileNameWithoutExtension(path));
            if (!profile.IsValid) throw new HDRSourceException(1, 21, 11);
            File.Move(staging, profile.AssetPathFor(directory), overwrite: true);
            return profile;
        } finally { File.Delete(staging); }
    }

    internal static double EstimateAutoExposure(HDRPairOwner source, HDRSettings settings)
    {
        var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_estimate_auto_exposure(ref source.Pair,
            (float)settings.Temperature, (float)settings.Tint, out var exposure, ref diagnostic);
        if (status != StatusOk)
            throw CreateException(status, diagnostic);
        return exposure;
    }

    internal static IntPtr CreateHslProbe(Native.Session session, HDRPairOwner source, HDRSettings settings,
        uint longEdge, HslTargetRevision revision,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null, bool interactive = false)
    {
        var execOptions = RenderOptions(HDRIntent.Preview, longEdge);
        Native.HDRDiagnostic diagnostic;
        if (commitTracker != null)
        {
            commitTracker.CommitHdr(session, settings, null, OutputSharpening.Off, interactive, out diagnostic);
        }
        else
        {
            var editStateJson = settings.ToCanonicalEditStateJson();
            var applyStatus = Native.sony2fuji_apply_params_json(session, editStateJson);
            if (applyStatus == StatusCancelled) throw new OperationCanceledException();
            if (applyStatus != StatusOk) throw new HDRSourceException(applyStatus, 0, 0);
            diagnostic = Diagnostic();
        }
        var status = Native.sony2fuji_hdr_create_hsl_probe_committed(session, ref source.Pair, ref execOptions,
            revision.Source, revision.Request, out var probe, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
        return probe;
    }

    private static uint PrivacyMetadataPolicy(bool includeLocation, bool includeSerialNumbers) =>
        (includeLocation ? MetadataIncludeLocation : 0u) |
        (includeSerialNumbers ? MetadataIncludeSerialNumbers : 0u);

    private static Native.HDRExportConfig MakeExportConfig(string? metadataSourcePath, byte[] sha256, uint quality,
        bool includeLocation, bool includeSerialNumbers)
    {
        var clampedQuality = (uint)ExportJpegQuality.Clamp(checked((int)Math.Clamp(quality, 1u, 100u)));
        return new Native.HDRExportConfig {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRExportConfig>(), JpegQuality = clampedQuality,
            BaseColor = 1, MetadataPolicy = MetadataIsoXmp | PrivacyMetadataPolicy(includeLocation, includeSerialNumbers),
            MetadataSourcePath = metadataSourcePath, SourceSha256 = sha256.ToArray()
        };
    }

    private static Native.HDRSdrExportConfigV2 MakeSdrExportConfig(ExportFormat format, string? metadataSourcePath,
        byte[] sha256, uint quality, bool includeLocation, bool includeSerialNumbers)
    {
        var clampedQuality = (uint)ExportJpegQuality.Clamp(checked((int)Math.Clamp(quality, 1u, 100u)));
        var output = format switch {
            ExportFormat.Jpeg or ExportFormat.SdrJpeg => OutputJpeg,
            ExportFormat.Png => OutputPng,
            ExportFormat.RenderedDng => OutputDng,
            ExportFormat.Tiff => throw new InvalidOperationException(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。")),
            _ => throw new ArgumentOutOfRangeException(nameof(format))
        };
        return new Native.HDRSdrExportConfigV2 {
            Base = new Native.HDRSdrExportConfig {
                Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRSdrExportConfigV2>(), OutputFormat = output,
                Quality = clampedQuality, MetadataSourcePath = metadataSourcePath, SourceSha256 = sha256.ToArray()
            },
            MetadataPolicy = PrivacyMetadataPolicy(includeLocation, includeSerialNumbers)
        };
    }

    internal static void ExportHDR(HDRPairOwner source, string? metadataSourcePath, string destination, byte[] sha256, uint quality = ExportJpegQuality.Default,
        bool includeLocation = false, bool includeSerialNumbers = false)
    {
        var config = MakeExportConfig(metadataSourcePath, sha256, quality, includeLocation, includeSerialNumbers);
        var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_export_jpeg(ref source.Pair, ref config, destination, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
    }

    internal static void ExportSDR(HDRPairOwner source, ExportFormat format, string? metadataSourcePath, string destination,
        byte[] sha256, uint quality = ExportJpegQuality.Default, bool includeLocation = false, bool includeSerialNumbers = false)
    {
        var config = MakeSdrExportConfig(format, metadataSourcePath, sha256, quality, includeLocation, includeSerialNumbers);
        var diagnostic = Diagnostic();
        var status = Native.sony2fuji_hdr_export_sdr_v2(ref source.Pair, ref config, destination, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
    }

    internal static void RenderAndExportHDR(Native.Session session, HDRPairOwner source, HDRSettings settings,
        HDRIntent intent, uint longEdge, string? lookDirectory, OutputSharpening outputSharpening,
        string? metadataSourcePath, string destination, byte[] sha256, uint quality = ExportJpegQuality.Default,
        bool includeLocation = false, bool includeSerialNumbers = false,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null)
    {
        if (longEdge > 65535) throw new ArgumentOutOfRangeException(nameof(longEdge));
        var execOptions = RenderOptions(intent, longEdge);
        var editStateJson = settings.ToCanonicalEditStateJson(lookDirectory, outputSharpening);
        var config = MakeExportConfig(metadataSourcePath, sha256, quality, includeLocation, includeSerialNumbers);
        var diagnostic = Diagnostic();
        commitTracker?.Invalidate();
        var status = Native.sony2fuji_hdr_render_export_jpeg_json(session, ref source.Pair, ref execOptions, editStateJson,
            ref config, destination, IntPtr.Zero, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
    }

    internal static void RenderAndExportSDR(Native.Session session, HDRPairOwner source, HDRSettings settings,
        HDRIntent intent, uint longEdge, string? lookDirectory, OutputSharpening outputSharpening,
        ExportFormat format, string? metadataSourcePath, string destination, byte[] sha256,
        uint quality = ExportJpegQuality.Default, bool includeLocation = false, bool includeSerialNumbers = false,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null)
    {
        if (longEdge > 65535) throw new ArgumentOutOfRangeException(nameof(longEdge));
        var execOptions = RenderOptions(intent, longEdge);
        var editStateJson = settings.ToCanonicalEditStateJson(lookDirectory, outputSharpening);
        var config = MakeSdrExportConfig(format, metadataSourcePath, sha256, quality, includeLocation, includeSerialNumbers);
        var diagnostic = Diagnostic();
        commitTracker?.Invalidate();
        var status = Native.sony2fuji_hdr_render_export_sdr_json_v2(session, ref source.Pair, ref execOptions, editStateJson,
            ref config, destination, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
    }

    internal static Native.HDRStreamResult ExportProRAW(Native.Session session, string sourcePath, HDRSettings settings,
        string destination, byte[] sha256, bool keepHdr, uint longEdge = 0, uint quality = ExportJpegQuality.Default, string? temporaryRoot = null,
        OutputSharpening outputSharpening = OutputSharpening.Off,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null,
        bool includeLocation = false, bool includeSerialNumbers = false)
    {
        if (longEdge > 65535) throw new ArgumentOutOfRangeException(nameof(longEdge));
        if (sha256.Length != 32) throw new ArgumentException("A frozen SHA-256 digest is required.", nameof(sha256));
        var clampedQuality = (uint)ExportJpegQuality.Clamp(checked((int)Math.Clamp(quality, 1u, 100u)));
        var execOptions = RenderOptions(HDRIntent.Final, longEdge);
        var editStateJson = settings.ToCanonicalEditStateJson(outputSharpening: outputSharpening);
        var config = new Native.HDRExportConfig {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRExportConfig>(), JpegQuality = clampedQuality,
            BaseColor = ColorSrgb, MetadataPolicy = MetadataIsoXmp | PrivacyMetadataPolicy(includeLocation, includeSerialNumbers),
            MetadataSourcePath = sourcePath, SourceSha256 = sha256.ToArray()
        };
        var result = new Native.HDRStreamResult {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRStreamResult>()
        };
        var diagnostic = Diagnostic();
        commitTracker?.Invalidate();
        var status = Native.sony2fuji_hdr_export_proraw_json(session, sourcePath, ref execOptions, editStateJson, ref config,
            keepHdr ? 1u : 0u, EnsureTemporaryRoot(temporaryRoot), destination, ref result, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
        return result;
    }

    internal static bool IsOutOfMemory(HDRSourceException ex) =>
        ex.Status == StatusOutOfMemory || ex.Reason == ReasonOutOfMemory;

    internal static void ExecuteRasterHdrExportWithStreamingFallback(
        Action runInMemory,
        Action clearCacheAndStream)
    {
        try
        {
            runInMemory();
        }
        catch (HDRSourceException ex) when (IsOutOfMemory(ex))
        {
            clearCacheAndStream();
        }
    }

    internal static Native.HDRStreamResult ExportRasterStream(Native.Session session, string sourcePath, HDRSettings settings,
        string destination, byte[] sha256, bool keepHdr, uint longEdge = 0, string? lookDirectory = null,
        uint quality = ExportJpegQuality.Default, string? temporaryRoot = null,
        OutputSharpening outputSharpening = OutputSharpening.Off,
        ParamsBinaryTlv.SessionCommitTracker? commitTracker = null,
        bool includeLocation = false, bool includeSerialNumbers = false)
    {
        if (longEdge > 65535) throw new ArgumentOutOfRangeException(nameof(longEdge));
        if (sha256.Length != 32) throw new ArgumentException("A frozen SHA-256 digest is required.", nameof(sha256));
        var clampedQuality = (uint)ExportJpegQuality.Clamp(checked((int)Math.Clamp(quality, 1u, 100u)));
        var execOptions = RenderOptions(HDRIntent.Final, longEdge);
        var editStateJson = settings.ToCanonicalEditStateJson(lookDirectory, outputSharpening);
        var config = new Native.HDRExportConfig {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRExportConfig>(), JpegQuality = clampedQuality,
            BaseColor = ColorSrgb, MetadataPolicy = MetadataIsoXmp | PrivacyMetadataPolicy(includeLocation, includeSerialNumbers),
            MetadataSourcePath = sourcePath, SourceSha256 = sha256.ToArray()
        };
        var result = new Native.HDRStreamResult {
            Version = 1, StructSize = (uint)Marshal.SizeOf<Native.HDRStreamResult>()
        };
        var diagnostic = Diagnostic();
        commitTracker?.Invalidate();
        var status = Native.sony2fuji_hdr_export_raster_stream_json(session, sourcePath, ref execOptions, editStateJson, ref config,
            keepHdr ? 1u : 0u, EnsureTemporaryRoot(temporaryRoot), destination, ref result, ref diagnostic);
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status != StatusOk) throw CreateException(status, diagnostic);
        return result;
    }

    internal static bool TryDisplaySurface(
        ref Native.HDRBuffer hdrPlane,
        IntPtr sdrPlane,
        float displayHeadroom,
        float contentHeadroom,
        uint flags,
        ref Native.GpuSurfaceDesc targetSurface)
    {
        if (!Native.IsNativeLibraryAvailable()) return false;
        try
        {
            var status = Native.sony2fuji_hdr_display_surface(
                ref hdrPlane, sdrPlane, displayHeadroom, contentHeadroom, flags, ref targetSurface);
            return status == StatusOk;
        }
        catch (DllNotFoundException) { return false; }
        catch (EntryPointNotFoundException) { return false; }
        catch (BadImageFormatException) { return false; }
    }
}
