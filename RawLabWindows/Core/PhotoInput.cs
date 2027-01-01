using System.IO;

namespace RawLab.Windows;

public static class ExposureModeOrder
{
    public static readonly int[] DisplayToMode = [0, 3, 2, 1];

    public static int ModeForDisplayIndex(int index) =>
        index >= 0 && index < DisplayToMode.Length ? DisplayToMode[index] : 3;

    public static int DisplayIndexForMode(int mode)
    {
        var idx = Array.IndexOf(DisplayToMode, mode);
        return idx >= 0 ? idx : 1;
    }
}

internal static class PhotoInput
{
    internal static readonly HashSet<string> RawExtensions = new("arw arq dng nef nrw cr2 cr3 crw raf rw2 rwl orf pef srw raw 3fr fff iiq mos srf sr2 mrw kdc dcr erf x3f".Split(' '),StringComparer.OrdinalIgnoreCase);
    internal static readonly HashSet<string> RasterExtensions = new("jpg jpeg png tif tiff heic heif hif".Split(' '),StringComparer.OrdinalIgnoreCase);

    internal static bool TryDetectFileKind(string? path, out Native.FileKind kind, out Native.FileContainer container)
    {
        kind = Native.FileKind.Unknown;
        container = Native.FileContainer.Unknown;
        if (string.IsNullOrWhiteSpace(path)) return false;
        try
        {
            return Native.sony2fuji_detect_file_kind(path, null, null, out kind, out container) == Native.StatusOk;
        }
        catch (DllNotFoundException) { return false; }
        catch (EntryPointNotFoundException) { return false; }
        catch (BadImageFormatException) { return false; }
    }

    internal static bool HasKnownImageExtension(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return false;
        var ext = Path.GetExtension(path).TrimStart('.');
        return ext.Length > 0 && (RawExtensions.Contains(ext) || RasterExtensions.Contains(ext));
    }

    internal static bool IsSupportedImage(string path)
    {
        if (HasKnownImageExtension(path)) return true;
        return TryDetectFileKind(path, out var kind, out _) &&
            kind is Native.FileKind.Raw or Native.FileKind.Raster;
    }

    internal static bool IsDirectoryImageCandidate(string path)
    {
        if (HasKnownImageExtension(path)) return true;
        if (string.IsNullOrWhiteSpace(path) || !string.IsNullOrEmpty(Path.GetExtension(path))) return false;
        return TryDetectFileKind(path, out var kind, out _) &&
            kind is Native.FileKind.Raw or Native.FileKind.Raster;
    }

    internal static bool IsRaw(string path)
    {
        if (TryDetectFileKind(path, out var kind, out _) && kind != Native.FileKind.Unknown)
            return kind == Native.FileKind.Raw;
        return RawExtensions.Contains(Path.GetExtension(path).TrimStart('.'));
    }

    internal static bool IsX3f(string? path)
    {
        var hasX3fExt = string.Equals(Path.GetExtension(path), ".x3f", StringComparison.OrdinalIgnoreCase);
        if (TryDetectFileKind(path, out var kind, out var container) && kind != Native.FileKind.Unknown)
        {
            if (kind == Native.FileKind.Raster) return false;
            return container == Native.FileContainer.X3f || hasX3fExt;
        }
        return hasX3fExt;
    }

    internal static bool IsNormalX3f(string? path, Adjustments settings) => IsX3f(path) && settings.X3fMode == X3fMode.Normal;

    internal static bool IsRaster(string path)
    {
        if (TryDetectFileKind(path, out var kind, out _) && kind != Native.FileKind.Unknown)
            return kind == Native.FileKind.Raster;
        return RasterExtensions.Contains(Path.GetExtension(path).TrimStart('.'));
    }

    internal static bool IsHDRContainer(string path)
    {
        if (TryDetectFileKind(path, out var kind, out var container) && kind != Native.FileKind.Unknown)
            return container is Native.FileContainer.Jpeg or Native.FileContainer.Heif;
        var ext = Path.GetExtension(path).TrimStart('.');
        return ext.Equals("heic", StringComparison.OrdinalIgnoreCase) ||
            ext.Equals("heif", StringComparison.OrdinalIgnoreCase) ||
            ext.Equals("hif", StringComparison.OrdinalIgnoreCase) ||
            ext.Equals("jpg", StringComparison.OrdinalIgnoreCase) ||
            ext.Equals("jpeg", StringComparison.OrdinalIgnoreCase);
    }

    internal static HDRProbeState ProbeHDR(string path, out HDRSourceInfo? info)
    {
        if (!IsHDRContainer(path)) { info = null; return HDRProbeState.NotHDR; }
        return PhotoProbeCache.Shared.GetOrProbe(path, cameraRaw: false, processingVersion: 0,
            static (string resolved, out HDRSourceInfo? probed, int _) => HDRNative.Probe(resolved, out probed),
            out info);
    }

    internal static HDRProbeState ProbeCameraRaw(string path, out HDRSourceInfo? info, int processingVersion = 3)
    {
        if (!IsRaw(path)) { info = null; return HDRProbeState.NotHDR; }
        var effectiveVersion = Math.Clamp(processingVersion, 1, ProcessingIdentity.MaxSupportedVersion);
        return PhotoProbeCache.Shared.GetOrProbe(path, cameraRaw: true, effectiveVersion,
            ProbeCameraRawUncached, out info);
    }

    private static HDRProbeState ProbeCameraRawUncached(string path, out HDRSourceInfo? info, int processingVersion)
    {
        if (Path.GetExtension(path).Equals(".dng", StringComparison.OrdinalIgnoreCase) ||
            (TryDetectFileKind(path, out _, out var container) && container == Native.FileContainer.Dng))
        {
            try
            {
                if (HDRNative.ProbeProRAW(path, out info) == HDRProbeState.Supported)
                    return HDRProbeState.Supported;
            }
            catch (EntryPointNotFoundException) { }
            catch (DllNotFoundException) { }
            catch (BadImageFormatException) { }
        }
        try { return HDRNative.ProbeCameraRaw(path, out info, processingVersion); }
        catch (EntryPointNotFoundException) { info = null; return HDRProbeState.NotHDR; }
    }

    internal static Adjustments PrepareInputSettings(string path,Adjustments value)
    {
        if(!IsRaster(path))return value;
        var prepared=value.Clone();
        prepared.ExposureMode=2;
        if (!prepared.IsHDREditing) {
            var keepRasterRelativeWb = prepared.CameraWhiteBalance && prepared.AsShot == null && !prepared.IsLegacyMasterRecipeActive;
            if (keepRasterRelativeWb) prepared.ClearAsShotWhiteBalance();
            else { prepared.ResolveWhiteBalance(null); prepared.ResetWhiteBalance(); }
        }
        prepared.InputProfile = null;
        prepared.CaptureSharpening = CaptureSharpeningSettings.Default;
        prepared.Lens = new(
            Distortion: false,
            Tca: false,
            AutoCrop: false,
            DefringePurpleAmount: value.Lens.DefringePurpleAmount,
            DefringePurpleHue: value.Lens.DefringePurpleHue,
            DefringeGreenAmount: value.Lens.DefringeGreenAmount,
            DefringeGreenHue: value.Lens.DefringeGreenHue);
        return prepared;
    }

    internal static bool IsHDRCameraAICandidate(HDRSourceInfo? info) =>
        info?.SupportsBayerDevelopment == true;

    internal static string? HDRCameraAIUnavailableHint(HDRSettings? settings, int gpuMode)
    {
        if (settings?.Mode != HDRMode.Hdr) return null;
        if (settings.CameraSettings.CameraProfile != null) return Loc.Text("请先清除 HDR 相机配置，再使用 AI 降噪。");
        if (settings.CameraSettings.FbddLevel != 0) return Loc.Text("请先关闭 FBDD，再使用 HDR AI 降噪。");
        return gpuMode == 2 ? Loc.Text("HDR 编辑目前使用 CPU。请将 GPU 模式设为自动或关闭。") : null;
    }

    internal static Adjustments PrepareHDRInputSettings(string path, Adjustments value)
    {
        if (ProbeHDR(path, out var info) != HDRProbeState.Supported) return value;
        var prepared = value.Clone();
        if (prepared.HDR == null)
            prepared.HDR = HDRSettings.Enabling(null, HDRSettings.FromSdr(prepared), info?.IsHDR == true);
        return prepared;
    }

    internal static X3fMode X3fDefaultMode(string path)
    {
        var status = Native.sony2fuji_x3f_default_mode(path, out var mode);
        Native.CheckWithoutSession(status);
        return mode;
    }

    internal static Adjustments ApplyDefaultCaptureSharpening(string path, Adjustments value, CaptureSharpeningDefaults? captureSharpeningDefaults)
    {
        if (captureSharpeningDefaults == null || IsRaster(path) || IsX3f(path))
            return value;
        var prepared = value.Clone();
        prepared.CaptureSharpening = captureSharpeningDefaults.ToNewRawSettings();
        return prepared;
    }

    internal static Adjustments PrepareDefaultSettings(string path) =>
        PrepareDefaultSettings(path, null);

    internal static Adjustments PrepareDefaultSettings(string path, CaptureSharpeningDefaults? captureSharpeningDefaults)
    {
        var prepared = ApplyDefaultCaptureSharpening(path, PrepareInputSettings(path, new Adjustments()), captureSharpeningDefaults);
        if (IsX3f(path)) prepared.X3fMode = X3fDefaultMode(path);
        prepared = PrepareHDRInputSettings(path, prepared);
        prepared.Denoise = DenoiseSettings.Baseline(prepared.Processing.Version, path, prepared.IsHDREditing);
        return prepared;
    }

    internal static Func<string, X3fMode> CreateBatchX3fModeResolver(
        EditStore? store = null,
        string? storeDirectory = null,
        Func<string, X3fMode>? defaultMode = null)
    {
        var fallback = defaultMode ?? X3fDefaultMode;
        if (store != null)
            return path => store.ReadState(path, allowCloudDownload: true).Edit?.Settings.X3fMode ?? fallback(path);
        var dir = storeDirectory ?? EditStore.DefaultDirectory;
        return path =>
        {
            using var ownedStore = new EditStore(dir);
            return ownedStore.ReadState(path, allowCloudDownload: true).Edit?.Settings.X3fMode ?? fallback(path);
        };
    }

    internal static Adjustments PrepareBatchSettings(string source,string target,Adjustments value,Func<string,X3fMode>? resolveX3fMode = null)
    {
        if (IsRaster(target)) {
            if ((value.AIDenoiseEnabled && !value.IsHDREditing) || value.InputProfile != null || !value.CaptureSharpening.IsLegacyV4Default) {
                var raster = value.Clone();
                if (!value.IsHDREditing) raster.AIDenoiseEnabled = false;
                raster.InputProfile = null;
                raster.CaptureSharpening = CaptureSharpeningSettings.Default;
                return raster;
            }
            return value;
        }
        var prepared = value;
        if (IsRaster(source) && IsRaw(target)) {
            var recipeTint=value.IsLegacyMasterRecipeActive ? value[Parameter.Tint] : (double?)null;
            prepared=PrepareInputSettings(source,value);
            prepared.ExposureMode=3;
            if(recipeTint is {} tint)prepared.Set(Parameter.Tint,tint);
        }
        if (IsX3f(target)) {
            if (ReferenceEquals(prepared, value)) prepared = value.Clone();
            var mode = (resolveX3fMode ?? CreateBatchX3fModeResolver())(target);
            prepared.SelectX3fMode(mode);
            prepared.InputProfile = null;
            prepared.CaptureSharpening = CaptureSharpeningSettings.Default;
        }
        return prepared;
    }
}
