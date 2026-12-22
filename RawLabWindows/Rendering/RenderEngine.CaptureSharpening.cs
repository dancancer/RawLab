using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
    private static CaptureSharpeningReport? QueryCaptureSharpeningReport(Native.Session session)
    {
        try
        {
            var raw = Native.CaptureSharpeningReportV1.Create();
            return Native.sony2fuji_session_get_capture_sharpening_report(session, ref raw) == Native.StatusOk
                ? CaptureSharpeningReport.FromNative(raw)
                : null;
        }
        catch (DllNotFoundException) { return null; }
        catch (EntryPointNotFoundException) { return null; }
        catch (BadImageFormatException) { return null; }
    }

    internal BitmapSource? RenderCaptureSharpeningMaskPreview(
        string path,
        Adjustments settings,
        string? lut,
        double normX0,
        double normY0,
        double normX1,
        double normY1,
        int maxOutputLongEdge)
    {
        if (string.IsNullOrWhiteSpace(path) ||
            PhotoInput.IsRaster(path) ||
            PhotoInput.IsX3f(path) ||
            settings.Processing != ProcessingIdentity.V4 ||
            settings.ActiveAIDenoise)
            return null;

        var clampedEdge = checked((uint)Math.Clamp(maxOutputLongEdge <= 0 ? 1600 : maxOutputLongEdge, 64, 4096));
        var x0 = (float)Math.Clamp(normX0, 0.0, 1.0);
        var y0 = (float)Math.Clamp(normY0, 0.0, 1.0);
        var x1 = (float)Math.Clamp(normX1, 0.0, 1.0);
        var y1 = (float)Math.Clamp(normY1, 0.0, 1.0);
        if (x1 <= x0 || y1 <= y0)
        {
            x0 = 0f;
            y0 = 0f;
            x1 = 1f;
            y1 = 1f;
        }

        if (settings.IsHDREditing)
        {
            var camera = settings.HDR?.CameraDevelopment;
            var decodeJson = HDRSettings.ToCameraDevelopmentEditStateJson(
                settings.Processing.Version,
                camera,
                useAi: false,
                cameraProfileDirectory: appPaths.HdrCameraProfilesDirectory,
                rawDetail: settings.RawDetail,
                captureSharpening: settings.CaptureSharpening,
                geometry: settings.HDR?.Geometry ?? settings.Geometry);
            Native.Check(Native.sony2fuji_apply_params_json(session, decodeJson), session);
            commitTracker.Invalidate();
        }
        else
        {
            _ = PrepareAndCommitSdr(
                path,
                settings,
                lut,
                checked((int)clampedEdge),
                interactive: true,
                output: null,
                longEdge: null,
                viewportPreview: true);
        }

        Native.Buffer mask = default;
        try
        {
            var status = Native.sony2fuji_session_render_capture_sharpening_mask_preview(
                session, path, x0, y0, x1, y1, clampedEdge, out mask);
            if (status == Native.StatusUnsupported || status == Native.StatusCancelled)
                return null;
            Native.Check(status, session);
            if (mask.Data == IntPtr.Zero || mask.Width == 0 || mask.Height == 0)
                return null;
            return Bitmap(mask, opaque: true);
        }
        catch (EntryPointNotFoundException) { return null; }
        finally
        {
            Native.sony2fuji_release_buffer(ref mask);
        }
    }
}
