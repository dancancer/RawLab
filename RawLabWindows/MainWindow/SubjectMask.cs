using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly SemaphoreSlim subjectDetectionGate = new(1, 1);
    private SubjectMaskState? subjectMask;
    private SubjectMaskModels? subjectModels;
    private (string? File, long OpenRevision) maskAreaPhoto;

    internal Func<SubjectMaskPhoto, SubjectMaskLevel, CancellationToken, Task<SubjectMaskDetection>>? DetectSubjectHook { get; set; }
    internal SubjectMaskState SubjectMaskForTests => SubjectMask;
    internal void SetSubjectModelsForTests(SubjectMaskModels models) => subjectModels = models;

    private SubjectMaskState SubjectMask => subjectMask ??= new(new(
        Photo: SubjectMaskPhotoNow,
        LensMark: photo => SubjectMaskLensMark.Of(new Adjustments { Lens = photo.Lens, X3fMode = photo.X3fMode }, photo.Path),
        CanSelect: () => CanSelectSubject,
        CanWrite: () => CanAddSubjectLayer,
        Detect: DetectOneSubjectAtATimeAsync,
        Download: DownloadSubjectModelAsync,
        DownloadBytes: level => SubjectModels.DownloadBytes(level),
        AddLayer: AddSubjectLayer,
        Pause: () => Task.Delay(100),
        Log: message => workspaceController.AiDiagnostics.Capture(new InvalidOperationException(message),
            new("subject_mask", workspaceController.AiPreference.DeviceID, RequestedAIBackend, documentController.File,
                Devices: RenderEngine.GetAIDevices().JSON, ModelDirectory: documentController.Paths.SubjectMaskModelDirectory)),
        Changed: SubjectMaskChanged,
        // 主体蒙版有多大要识别完才知道，还有余量就先识别；真放不下时 AddLayer 会说明。
        HasRoom: () => documentController.Settings.LocalMasks.Layers.Count < LocalMaskLimits.MaxLayers &&
            documentController.Settings.LocalMasks.FreeRasterBudget() is { Pixels: > 0, Characters: > 0 }));

    /// <summary>目录里要有档位名，得先能调用原生库，所以用到时才建。</summary>
    private SubjectMaskModels SubjectModels => subjectModels ??= SubjectMaskModels.Create(documentController.Paths.SubjectMaskModelDirectory);

    private SubjectMaskPhoto? SubjectMaskPhotoNow() =>
        documentController.File is { } file && !documentController.Settings.IsHDREditing
            ? new(file, documentController.OpenRevision, documentController.Settings.Lens, documentController.Settings.X3fMode)
            : null;

    private bool CanStartMaskSelection =>
        CanUseMaskRangeEyedropper && documentController.Ready && !previewController.Compare && !IsAgentTakeoverLocked &&
        !canvasController.CanvasProbes.AnyActive && inspectorController.PendingAllReset == null;

    private bool IsSubjectMaskBusy => subjectMask is { Phase: not SubjectMaskPhase.Idle };

    private bool CanSelectSubject =>
        CanStartMaskSelection && !IsObjectSelectOpen &&
        documentController.Settings.LocalMasks.Layers.Count < LocalMaskLimits.MaxLayers;

    private bool CanSelectObject =>
        CanStartMaskSelection && !IsSubjectMaskBusy && !IsObjectSelectOpen && !objectSelectUnsupported &&
        documentController.Settings.LocalMasks.Layers.Count < LocalMaskLimits.MaxLayers;

    /// <summary>
    /// 拖动、改名、对话框或上一次保存没有结束时写入，会和那次调整合成一步撤销，或者被它盖掉。
    /// 新图层会被选中，参数栏跟着换成它的，输入了一半的数字就丢了。
    /// </summary>
    private bool CanWriteDetectedMask =>
        CanStartMaskSelection && IsEnabled && !documentController.Interacting && documentController.EditGesture == null &&
        !documentController.HasPendingEditSaves && !documentController.Syncing && !ResultCanvas.LocalDragActive &&
        !ResultCanvas.ObjectSelectDragActive && !MaskEditor.IsRenaming &&
        !ParameterRows(AdjustmentPanel).Any(HasActiveNumberInput) && !System.Windows.Interop.ComponentDispatcher.IsThreadModal;

    private bool CanAddSubjectLayer => CanWriteDetectedMask && !IsObjectSelectOpen;

    // 被拒绝且已失焦的输入框仍会保持 HasPendingInput，但用户已经离开，不能让它一直拦住识别结果。
    private static bool HasActiveNumberInput(ParameterRow row) =>
        row.HasPendingInput && (row.Number.IsKeyboardFocused || !row.HasInvalidInput);

    private bool AIWorkStopped =>
        workspaceController.AiJob.Completion.IsCompleted && subjectMask?.IsDetecting != true &&
        !IsObjectSelectQueueBusy && !IsObjectOverlayBusy;

    private void StopAIWork()
    {
        ResetAITask();
        subjectMask?.Cancel();
        StopObjectSelectForClose();
    }

    private void SubjectMaskChanged()
    {
        if (!documentController.Closing) RefreshObjectSelectUi();
        // 关闭窗口时要等识别真正停下，它还占着显卡。
        else Dispatcher.BeginInvoke(() => { if (documentController.Closing) FinishClose(); });
    }

    /// <summary>照片、镜头设置或蒙版可能变了时调用。</summary>
    private void SyncSubjectMask()
    {
        var photo = (documentController.File, documentController.OpenRevision);
        if (photo != maskAreaPhoto)
        {
            // 上一张照片隐藏了蒙版区域；沿用下去，新照片看上去就像没有蒙版。
            maskAreaPhoto = photo;
            showMaskOverlay = true;
            MaskEditor.SetOverlayChecked(true);
        }
        SubjectMask.Sync(documentController.Settings.LocalMasks);
        SyncObjectSelect();
    }

    private async Task<SubjectMaskDetection> DetectOneSubjectAtATimeAsync(SubjectMaskPhoto photo, SubjectMaskLevel limit, CancellationToken token)
    {
        // 取消后马上再点，上一次可能还没停下；两次同时运行要两份显存。
        await subjectDetectionGate.WaitAsync(token);
        try { return await (DetectSubjectHook ?? DetectSubjectAsync)(photo, limit, token); }
        finally { subjectDetectionGate.Release(); }
    }

    private async Task<SubjectMaskDetection> DetectSubjectAsync(SubjectMaskPhoto photo, SubjectMaskLevel limit, CancellationToken token)
    {
        var settings = documentController.Settings.Clone();
        var gpuMode = RequestedGpuMode;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        return await Task.Run(async () =>
        {
            if (!SubjectMaskNative.IsAvailable()) return new(SubjectMaskOutcome.Unsupported);
            var picture = await RenderSubjectPictureAsync(photo.Path, settings, gpuMode, aiBackend, aiDevice, token).ConfigureAwait(false);
            var found = SubjectMaskNative.Detect(picture, limit, SubjectModels.Directories(), aiDevice, token);
            // 核心只报失败。记下的显卡列表可能过时，要重新查一次才知道是不是显卡不在了。
            return found.Outcome == SubjectMaskOutcome.Failed && aiDevice.Length > 0 && !RenderEngine.GetAIDevices(refresh: true).IsAvailable(aiDevice)
                ? found with { Outcome = SubjectMaskOutcome.DeviceMissing }
                : found;
        }, token);
    }

    private async Task<SubjectMaskPicture> RenderSubjectPictureAsync(
        string file, Adjustments settings, int gpuMode, int aiBackend, string aiDevice, CancellationToken token)
    {
        await localMaskOverlayGate.WaitAsync(token).ConfigureAwait(false);
        try
        {
            // 用完就关掉：识别要占 1 GB 以上显存。
            using var engine = CreateRenderEngine(gpuMode: gpuMode, aiBackend: aiBackend, aiDeviceID: aiDevice);
            return engine.RenderSubjectPicture(file, settings, token);
        }
        finally { localMaskOverlayGate.Release(); }
    }

    private Task DownloadSubjectModelAsync(SubjectMaskLevel level, CancellationToken token, Action<AIModelInstallPhase> report) =>
        SubjectModels.DownloadAsync(level, token, step =>
        {
            if (!Dispatcher.HasShutdownStarted) Dispatcher.BeginInvoke(() => report(step));
        });

    private bool AddSubjectLayer(LocalMaskRasterParams raster, SubjectMaskTarget target)
    {
        // 先落盘未保存改动，确保新图层单独占一步撤销。
        if (!SaveEdits()) return false;
        // 不在蒙版工具里时面板没有跟着刷新，手上可能还是旧的图层。
        RefreshLocalSubEditors(EditorToolMode.LocalMasks);
        var background = target == SubjectMaskTarget.Background;
        return MaskEditor.AddImageLayer(Loc.Text(background ? "背景" : "主体"), raster, inverted: background);
    }

    private SettingsWindow.SubjectModelActions SubjectModelSettings => new(
        UsedBytes: () => SubjectModels.UsedBytes(),
        Remove: () => SubjectModels.Remove(),
        InUse: () => subjectMask?.UsesModels == true);
}
