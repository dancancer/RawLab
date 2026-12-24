namespace RawLab.Windows;

internal sealed partial class PreviewRenderCoordinator
{
    private RenderWork? latestPreview;

    /// <summary>外观、几何、镜头等输入仍是当前的。渲染完成时不满足就会丢弃那一帧。</summary>
    private static bool HasCurrentInputs(RenderWork work, Host host)
    {
        var settings = host.GetSettings();
        return work.Lut == host.GetLut() &&
            work.Settings.IsHDREditing == settings.IsHDREditing &&
            work.Settings.ActiveAIDenoise == settings.ActiveAIDenoise &&
            work.Settings.X3fMode == settings.X3fMode &&
            (!work.Settings.ActiveAIDenoise || (host.IsAIResultReady() && work.AIIdentity == host.GetAiJob().Identity)) &&
            work.Settings.Geometry == host.GetPreviewGeometry() &&
            work.Settings.Lens == host.GetPreviewLens() &&
            work.TransformGeneration == host.GetTransformGeneration();
    }

    /// <summary>照片只有蒙版变了时调用：改动不影响画面，已有或正在渲染的那一帧可以沿用。</summary>
    internal bool CoversMaskChange(Host host)
    {
        if (latestPreview is not { } latest || latest.OpenRevision != host.GetOpenRevision() ||
            !HasCurrentInputs(latest, host) ||
            !latest.Settings.LocalMasks.RendersSamePixels(host.GetSettings().LocalMasks)) return false;
        // 拖动中的预览帧还欠一次正式渲染，松手时不能跳过；打开照片的预览帧之后会自动补上正式渲染。
        return host.GetExactReady() || host.IsInteracting() ||
            (scheduler.Busy && (!latest.Interactive || latest.Refine));
    }
}
