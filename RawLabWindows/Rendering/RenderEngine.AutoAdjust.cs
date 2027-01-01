using System.IO;
using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
    /// <summary>以原片为起点估算自动调整建议值，不渲染、不依赖当前滑杆或外观，也不改动预览缓存。</summary>
    internal AutoAdjustEstimate EstimateAutoAdjust(
        string path,
        Adjustments settings,
        Native.AutoAdjustScene scene = Native.AutoAdjustScene.Auto,
        CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        if (AutoAdjustLogic.DisabledReason(path, settings) is { } disabledReason)
            throw new AutoAdjustUnsupportedException(disabledReason);

        if (PhotoInput.IsHDRContainer(path) && PhotoInput.ProbeHDR(path, out var hdrInfo) == HDRProbeState.Supported && hdrInfo != null)
            return EstimateAutoAdjustHdrContainerAsSdr(path, settings, hdrInfo, scene, cancellationToken);

        var isRaster = LibraryEntry.IsRaster(path);
        var activeSettings = isRaster ? PrepareInputSettings(path, settings) : settings;
        var options = BuildRenderOptions(path, edge: 0, output: null, longEdge: null, interactive: false, viewportPreview: false);
        var (inputProfilePath, includeInputProfile) = isRaster
            ? ((string?)null, false)
            : ResolveInputProfile(path, activeSettings, isExport: false, outputPath: null, out _);
        var editStateJson = CanonicalEditRecipe.EncodeState(
            activeSettings,
            isRaster,
            includeDenoise: false,
            outputSharpening: OutputSharpening.Off,
            lutPath: null,
            inputProfilePath: inputProfilePath,
            includeInputProfile: includeInputProfile);

        Native.Buffer tempDisplay = default;
        try
        {
            if (isRaster)
            {
                var info = new FileInfo(path);
                var stamp = new Stamp(info.FullName, info.Length, info.LastWriteTimeUtc.Ticks);
                if (inputStamp == stamp && displayInput.Data != IntPtr.Zero)
                {
                    SetInput(ref options, displayInput);
                }
                else
                {
                    cancellationToken.ThrowIfCancellationRequested();
                    var loadStatus = Native.sony2fuji_load_display_image(path, ref tempDisplay);
                    if (loadStatus == Native.StatusCancelled || cancellationToken.IsCancellationRequested)
                        throw new OperationCanceledException(cancellationToken);
                    if (loadStatus != Native.StatusOk)
                        throw new InvalidOperationException(Loc.Format("无法自动调整：{0}", Native.FormatErrorMessage(loadStatus, null)));
                    SetInput(ref options, tempDisplay);
                }
            }

            return RunEstimateAutoAdjustNative(ref options, editStateJson, scene, cancellationToken);
        }
        finally
        {
            if (tempDisplay.Data != IntPtr.Zero)
                Native.sony2fuji_release_buffer(ref tempDisplay);
        }
    }

    private AutoAdjustEstimate EstimateAutoAdjustHdrContainerAsSdr(
        string path,
        Adjustments settings,
        HDRSourceInfo info,
        Native.AutoAdjustScene scene,
        CancellationToken cancellationToken)
    {
        cancellationToken.ThrowIfCancellationRequested();
        // HDR 容器按普通照片编辑时，走与导出一致的原尺寸解码路径，不动预览缓存。
        using var decoded = HDRNative.Decode(
            path,
            HDRIntent.Final,
            longEdge: 0,
            expected: info,
            session: session,
            temporaryRoot: appPaths.HdrCacheDirectory,
            cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
            commitTracker: commitTracker);
        cancellationToken.ThrowIfCancellationRequested();
        var pair = HDRDisplay.CopySDROnly(decoded.Pair);
        using var input = new HDRSdrInput(pair.SDR);

        var activeSettings = PrepareInputSettings(path, settings);
        var options = BuildRenderOptions(path, edge: 0, output: null, longEdge: null, interactive: false, viewportPreview: false);
        SetInput(ref options, input.Buffer);
        var editStateJson = CanonicalEditRecipe.EncodeState(
            activeSettings,
            isRaster: true,
            includeDenoise: false,
            outputSharpening: OutputSharpening.Off,
            lutPath: null,
            inputProfilePath: null,
            includeInputProfile: false);

        return RunEstimateAutoAdjustNative(ref options, editStateJson, scene, cancellationToken);
    }

    private AutoAdjustEstimate RunEstimateAutoAdjustNative(
        ref Native.RenderOptions options,
        string editStateJson,
        Native.AutoAdjustScene scene,
        CancellationToken cancellationToken)
    {
        cancellationToken.ThrowIfCancellationRequested();
        var result = Native.AutoAdjustResultV1.Create();
        try
        {
            SetCancellation(cancellationToken);
            var status = Native.sony2fuji_session_estimate_auto_adjust_json(
                session,
                ref options,
                editStateJson,
                scene,
                ref result);
            if (status == Native.StatusCancelled || cancellationToken.IsCancellationRequested)
                throw new OperationCanceledException(cancellationToken);

            var x3fDetail = Marshal.PtrToStringUTF8(Native.sony2fuji_session_x3f_error(session));
            if (status == Native.StatusUnsupported)
            {
                if (!string.IsNullOrWhiteSpace(x3fDetail))
                    throw new InvalidOperationException(Loc.Format("无法自动调整：{0}", x3fDetail));
                throw new AutoAdjustUnsupportedException(Loc.Text("画面几乎全黑或暂不支持自动调整。"));
            }
            if (status != Native.StatusOk)
            {
                var detail = !string.IsNullOrWhiteSpace(x3fDetail)
                    ? x3fDetail
                    : Native.FormatErrorMessage(
                        status,
                        null,
                        (Native.UnsupportedReason)Native.sony2fuji_session_get_unsupported_reason(session),
                        Marshal.PtrToStringUTF8(Native.sony2fuji_session_get_gpu_error(session)));
                throw new InvalidOperationException(Loc.Format("无法自动调整：{0}", detail));
            }
            return AutoAdjustLogic.FromNative(in result);
        }
        finally
        {
            ClearCancellation();
        }
    }
}
