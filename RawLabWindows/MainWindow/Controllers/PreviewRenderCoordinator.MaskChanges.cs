namespace RawLab.Windows;

internal sealed partial class PreviewRenderCoordinator
{
    private RenderWork? latestPreview;
    private bool resultWithoutAI;

    /// <summary>最近一次失败与 AI 降噪无关（例如文件读不出来），重新渲染就可能好。</summary>
    internal bool FailedWithoutAI { get; private set; }

    /// <summary>外观、几何、镜头等输入仍是当前的。渲染完成时不满足就会丢弃那一帧。</summary>
    private bool HasCurrentInputs(RenderWork work, Host host)
    {
        var settings = host.GetSettings();
        var aiMatches = work.AiDegraded
            ? settings.ActiveAIDenoise && !host.IsAIResultReady() && IsAwaitingManualAIRetry(work.File, settings, host)
            : work.Settings.ActiveAIDenoise == settings.ActiveAIDenoise &&
              (!work.Settings.ActiveAIDenoise || (host.IsAIResultReady() && work.AIIdentity == host.GetAiJob().Identity));
        return work.Lut == host.GetLut() &&
            work.Settings.IsHDREditing == settings.IsHDREditing &&
            aiMatches &&
            work.Settings.X3fMode == settings.X3fMode &&
            work.Settings.Geometry == host.GetPreviewGeometry() &&
            work.Settings.Lens == host.GetPreviewLens() &&
            work.TransformGeneration == host.GetTransformGeneration();
    }

    private bool IsAwaitingManualAIRetry(string file, Adjustments settings, Host host)
    {
        var aiJob = host.GetAiJob();
        if (aiJob.State.IsRunning || aiJob.State.Status is not (AIDenoiseStatus.Failed or AIDenoiseStatus.Cancelled))
            return false;
        if (CurrentViewSource(file, host.GetOpenRevision()) is not { } source)
            return false;
        try
        {
            var workSettings = settings.Clone();
            workSettings.Lens = host.GetPreviewLens();
            return aiJob.Identity == AIDenoiseIdentity.Read(
                file, workSettings, host.GetRequestedAIBackend(), host.GetAiPreference().DeviceID, source);
        }
        catch (Exception error) when (PreviewFallback.IsFileIdentityFailure(error))
        {
            return false;
        }
    }

    private bool TryHandlePendingAI(string file, Adjustments settings, Host host, out bool degradeFailedAI)
    {
        degradeFailedAI = false;
        if (!settings.ActiveAIDenoise || host.IsAIResultReady()) return false;
        if (!IsAwaitingManualAIRetry(file, settings, host))
        {
            if (CurrentViewSource(file, host.GetOpenRevision()) == null && !host.GetAiJob().State.IsRunning)
                host.RefreshOpenViewSourceAsync(file, host.GetOpenRevision(), true);
            host.SetExactReady(false);
            host.UpdateBusy();
            return true;
        }
        if (result != null && !resultWithoutAI)
        {
            ApplyAiAwaitingRetryFailure(host);
            host.UpdateBusy();
            return true;
        }
        degradeFailedAI = true;
        return false;
    }

    private static string FormatAiFailureStatus(AIDenoiseState state) =>
        Loc.Text("预览未更新") + " · " + (state.Status == AIDenoiseStatus.Cancelled
            ? Loc.Text("AI 降噪已取消。")
            : string.IsNullOrWhiteSpace(state.Error) ? Loc.Text("AI 降噪失败") : state.Error);

    private void ApplyAiAwaitingRetryFailure(Host host)
    {
        FailedWithoutAI = false;
        host.SetExactReady(false);
        host.SetRenderFailed(true);
        host.RefreshRenderLabels();
        var state = host.GetAiJob().State;
        host.SetStatus(() => FormatAiFailureStatus(state), true);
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
