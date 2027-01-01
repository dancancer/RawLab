using System.IO;
using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private int RequestedAIBackend => WorkspaceLibraryController.RequestedAIBackendForGpuIndex(GpuMode.SelectedIndex);

    private Adjustments AIWorkSettings
    {
        get
        {
            var snapshot = documentController.Settings.Clone();
            snapshot.Lens = PreviewLens;
            return snapshot;
        }
    }

    private bool HDRCameraAICandidate => documentController.File != null && PhotoInput.IsHDRCameraAICandidate(previewController.HdrSource);
    private string? ResolveAIModelDirectory() => workspaceController.ResolveAIModelDirectory(documentController.Paths);
    private bool HasAIModel => workspaceController.HasAIModel(documentController.Paths);

    private bool CanRemoveDownloadedAIModel => workspaceController.CanRemoveDownloadedAIModel(
        previewController.Scheduler.Busy,
        documentController.Exporting,
        documentController.AutoAdjusting,
        inspectorController.TransferPreparing,
        documentController.Closing);

    private bool CanStartAI => workspaceController.CanStartAI(
        documentController.File,
        documentController.Settings,
        previewController.HdrSource,
        documentController.Paths,
        RequestedGpuMode,
        documentController.Exporting,
        canvasController.Transform.Active,
        documentController.Closing);

    private AIModelPackageManager CreateAIModelManagerCore(AppPaths paths) =>
        new(
            AIModelPackageStore.CreateForAppPaths(paths),
            isRuntimeSupported: () => RenderEngine.AIAvailable,
            isHardwareAvailable: () => RenderEngine.AIHardwareAvailable,
            overrideProvider: () => AIModelPackageStore.ResolvedOverrideDirectory,
            bundledProvider: () => RenderEngine.BundledAIModel,
            dispatch: action =>
            {
                if (Dispatcher.HasShutdownStarted) return;
                if (Dispatcher.CheckAccess()) action();
                else Dispatcher.BeginInvoke(action);
            });

    private void AttachAIModelManager(AIModelPackageManager manager)
    {
        manager.StateChanged += OnAIModelStateChanged;
        manager.InstallStateChanged += OnAIModelInstallStateChanged;
    }

    private void DetachAIModelManager(AIModelPackageManager? manager)
    {
        if (manager == null) return;
        manager.StateChanged -= OnAIModelStateChanged;
        manager.InstallStateChanged -= OnAIModelInstallStateChanged;
    }

    private void RebindAIModelManagerForTests(AppPaths isolatedPaths)
    {
        DetachAIModelManager(workspaceController.AiModelManager);
        workspaceController.AiModelManager.CancelDownload();
        workspaceController.AiModelManager = CreateAIModelManagerCore(isolatedPaths);
        AttachAIModelManager(workspaceController.AiModelManager);
        RefreshAIControls();
    }

    private void OnAIModelStateChanged(AIModelPackageState _)
    {
        if (!documentController.Closing) RefreshControls();
    }

    private void OnAIModelInstallStateChanged()
    {
        if (documentController.Closing) return;
        var installed = HasAIModel;
        if (!previewController.Scheduler.Busy && !documentController.Exporting && previewController.Engine != null &&
            !string.Equals(previewController.Engine.CurrentAIModelDirectory, ResolveAIModelDirectory(), StringComparison.OrdinalIgnoreCase))
        {
            previewController.DisposeEngine();
        }
        workspaceController.PhotoPreviewsInstance?.RefreshAll();
        if (installed)
        {
            if (documentController.Settings.ActiveAIDenoise && documentController.File != null &&
                workspaceController.AiJob.State.Status != AIDenoiseStatus.Ready && !workspaceController.AiJob.State.IsRunning)
            {
                workspaceController.AiJob.Reset();
                Schedule();
            }
        }
        else
        {
            if (!workspaceController.AiJob.State.IsRunning) workspaceController.AiJob.Reset();
        }
        RefreshControls();
    }

    private bool AIResultReady => workspaceController.IsAIResultReady(
        documentController.File,
        documentController.Settings,
        PreviewLens,
        CurrentViewSource,
        RequestedAIBackend);

    private bool AIBlocksOutput => workspaceController.IsAIBlocked(
        documentController.File,
        documentController.Settings,
        PreviewLens,
        CurrentViewSource,
        RequestedAIBackend);

    private void InitializeAI()
    {
        workspaceController.AiJob.Changed += () =>
        {
            if (Dispatcher.HasShutdownStarted) return;
            Dispatcher.BeginInvoke(new Action(() =>
            {
                if (documentController.Closing) FinishClose();
                else RefreshControls();
            }));
        };
        DenoiseEditor.AIChanged += SetAIEnabled;
        DenoiseEditor.AIModeChanged += mode =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            if (documentController.Settings.AIDenoiseMode == mode) return;
            documentController.Settings.AIDenoiseMode = mode;
            MarkEdited();
            RefreshControls();
            if (documentController.Settings.ActiveAIDenoise) RequestAI(true);
        };
        DenoiseEditor.AIStrengthChanged += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.AIDenoiseStrength = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        DenoiseEditor.AICancelRequested += () =>
        {
            workspaceController.AiManuallyRequested = false;
            workspaceController.AiJob.Cancel();
            RefreshControls();
            Schedule();
        };
        DenoiseEditor.AIRetryRequested += RetryAI;
        DenoiseEditor.AIDiagnosticsRequested += async () => await ExportAIDiagnostics(this, workspaceController.AiJob.State.DiagnosticPath);
        DenoiseEditor.AIModelDownloadRequested += () => workspaceController.AiModelManager.StartDownload();
        DenoiseEditor.AIModelCancelRequested += () => workspaceController.AiModelManager.CancelDownload();
        DenoiseEditor.AIModelLicenseRequested += ShowAIModelLicenses;
    }

    private void ShowAIModelLicenses()
    {
        var dialog = new AIModelLicenseWindow(workspaceController.AiModelManager.Store.InstalledPackageDirectory()) { Owner = this };
        dialog.ShowDialog();
    }

    private bool RemoveDownloadedAIModelCore()
    {
        if (!CanRemoveDownloadedAIModel) return false;
        if (!previewController.Scheduler.Busy && !documentController.Exporting && previewController.Engine != null)
            previewController.DisposeEngine();
        workspaceController.AiModelManager.RemoveDownloadedModel();
        return true;
    }

    private void RefreshAIControls()
    {
        var settings = documentController.Settings;
        var visible = settings.ActiveAIDenoise || (RenderEngine.AIAvailable && (!settings.IsHDREditing || HDRCameraAICandidate));
        DenoiseEditor.RefreshAI(
            visible,
            settings.ActiveAIDenoise,
            CanStartAI,
            workspaceController.AiJob.State,
            PhotoInput.HDRCameraAIUnavailableHint(settings.HDR, RequestedGpuMode) ??
                (!RenderEngine.AIHardwareAvailable
                    ? Loc.Text("AI 降噪需要支持 DirectML 的 D3D12 硬件显卡。")
                    : !RenderEngine.GetAIDevices().IsAvailable(workspaceController.AiPreference.DeviceID)
                        ? Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。")
                        : null),
            GpuMode.SelectedIndex == 1,
            settings.AIDenoiseStrength,
            workspaceController.AiModelManager.State,
            !documentController.Exporting && RenderEngine.AIModelDownloadSupported,
            settings.AIDenoiseMode);
    }

    private void ResetAITask() => workspaceController.ResetAITask();
    private bool HasPendingAIReset(EditorResetScope scope) => workspaceController.HasPendingAIReset(scope);

    private void SetAIEnabled(bool enabled)
    {
        if (enabled) { RequestAI(true); return; }
        ResetAITask();
        documentController.Settings.ActiveAIDenoise = false;
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private WorkspaceLibraryController.AiExecutionHost? aiExecutionHost;
    private WorkspaceLibraryController.AiExecutionHost AiExecutionHost => aiExecutionHost ??= new(
        GetFile: () => documentController.File,
        GetLut: () => documentController.Lut,
        GetSettings: () => documentController.Settings,
        GetAIWorkSettings: () => AIWorkSettings,
        GetOpenRevision: () => documentController.OpenRevision,
        GetEditRevision: () => documentController.EditRevision,
        IsClosing: () => documentController.Closing,
        IsExporting: () => documentController.Exporting,
        CanStartAI: () => CanStartAI,
        GetRequestedAIBackend: () => RequestedAIBackend,
        GetCurrentViewSource: () => CurrentViewSource,
        ApplyProbeResult: (path, revision, source) => previewController.ViewSourceState.ApplyProbeResult(path, revision, source),
        CaptureCurrentEdit: CaptureCurrentEdit,
        IsTransformActive: () => canvasController.Transform.Active,
        UpdateTransformSource: (path, openRev, editRev, edit, look) =>
            canvasController.TransformSource = new(path, openRev, editRev, edit, look),
        SetExactReady: value => documentController.ExactReady = value,
        SetPreviewDeferred: value => previewController.PreviewDeferred = value,
        MarkEdited: () => MarkEdited(),
        RefreshControls: RefreshControls,
        Schedule: () => Schedule(),
        ClearPendingAllReset: ClearPendingAllReset,
        FinishClose: FinishClose,
        Report: Report);

    private void ReconcileAI() => workspaceController.ReconcileAI(AiExecutionHost);
    private void RequestAI(bool explicitRequest) => workspaceController.RequestAI(explicitRequest, AiExecutionHost);
    private void RetryPreview()
    {
        previewController.LookAvailability.Invalidate();
        if (AIAwaitsRetry && CanStartAI) RetryAI();
        else Schedule();
    }
    private bool AIAwaitsRetry => documentController.Settings.ActiveAIDenoise &&
        workspaceController.AiJob.State.Status is AIDenoiseStatus.Failed or AIDenoiseStatus.Cancelled;
    /// <summary>已有画面、只差 AI 降噪，而它现在又启动不了时，“重试”什么也做不了。</summary>
    private bool CanRetryPreview => !AIAwaitsRetry || CanStartAI || previewController.Result == null || previewController.FailedWithoutAI;
    private void RetryAI()
    {
        developingStatusPending = true; // 重试期间状态栏不能还写着上一次的失败
        RequestAI(true);
    }
    private void AIResultUnavailable() => workspaceController.AIResultUnavailable(AiExecutionHost);
    private bool HandleAIFailure(Exception error) => workspaceController.HandleAIFailure(error, AiExecutionHost);

    private async Task<bool> ExportAIDiagnostics(Window owner, string? report)
    {
        try
        {
            report ??= workspaceController.AiDiagnostics.Latest();
            if (report == null) throw new IOException(Loc.Text("暂无可导出的 AI 诊断。"));
            var dialog = new Microsoft.Win32.SaveFileDialog
            {
                Title = Loc.Text("导出 AI 诊断包…"),
                Filter = "ZIP (*.zip)|*.zip",
                DefaultExt = ".zip",
                AddExtension = true,
                FileName = "RawLab-AI-diagnostic-" + DateTime.Now.ToString("yyyyMMdd-HHmmss") + ".zip"
            };
            if (dialog.ShowDialog(owner) != true) return false;
            var destination = dialog.FileName;
            await Task.Run(() => workspaceController.AiDiagnostics.Export(report, destination));
            SetStatus(() => Loc.Text("AI 诊断包已导出，可手动发送给开发者。"));
            return true;
        }
        catch (Exception error)
        {
            MessageBox.Show(owner, Loc.Text("无法导出 AI 诊断包。") + "\n" + error.Message, Loc.Text("导出 AI 诊断包…"));
            return false;
        }
    }
}
