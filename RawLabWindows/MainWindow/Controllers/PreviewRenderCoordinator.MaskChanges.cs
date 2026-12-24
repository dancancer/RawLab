namespace RawLab.Windows;

internal sealed partial class PreviewRenderCoordinator
{
    private RenderWork? latestPreview;

    /// <summary>照片只有蒙版变了时调用：改动不影响画面，已有或正在渲染的那一帧可以沿用。</summary>
    internal bool CoversMaskChange(Host host)
    {
        if (latestPreview is not { } latest || latest.OpenRevision != host.GetOpenRevision() ||
            !latest.Settings.LocalMasks.RendersSamePixels(host.GetSettings().LocalMasks)) return false;
        // 拖动中的预览帧还欠一次正式渲染，松手时不能跳过；打开照片的预览帧之后会自动补上正式渲染。
        return host.GetExactReady() || host.IsInteracting() ||
            (scheduler.Busy && (!latest.Interactive || latest.Refine));
    }
}
